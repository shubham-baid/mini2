#include "dsm/node.h"
#include "grpc_peer.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cctype>
#include <fstream>
#include <limits>
#include <new>
#include <string_view>
#include <system_error>
#include <utility>

namespace dsm {
namespace detail {

struct NodeState {
    PeerId self;
    std::vector<Peer> peers; // Ascending ID order, independent of file order.
    RegionRegistry regions;
    std::atomic<bool> closed{false};
    SchedulerOptions scheduling;
    // Destroy the listener before the registry and peer list it references.
    std::unique_ptr<GrpcPeer> network;

    NodeState(PeerId self_id, std::vector<Peer> members, SchedulerOptions options)
        : self(self_id), peers(std::move(members)), scheduling(options) {}
};

}  // namespace detail
namespace {

std::string_view trim(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())))
        text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
        text.remove_suffix(1);
    return text;
}

bool parse_number(std::string_view text, std::uint32_t& value) {
    text = trim(text);
    if (text.empty()) return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

Status config_error(std::size_t line, const std::string& message) {
    return {ErrorCode::invalid_argument,
            "config line " + std::to_string(line) + ": " + message};
}

Result<std::shared_ptr<detail::NodeState>> read_config(std::istream& input) {
    PeerId self = 0;
    bool has_self = false;
    detail::SchedulerOptions scheduling;
    bool has_scheduler = false, has_quantum = false, has_metrics = false;
    std::vector<detail::Peer> peers;
    std::string line;
    std::size_t line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        const auto text = trim(std::string_view(line).substr(0, line.find('#')));
        if (text.empty()) continue;
        const auto equals = text.find('=');
        if (equals == std::string_view::npos)
            return config_error(line_number, "expected key=value");
        const auto key = trim(text.substr(0, equals));
        const auto value = trim(text.substr(equals + 1));
        if (key == "self") {
            if (has_self || !parse_number(value, self))
                return config_error(line_number, "expected one unsigned self ID");
            has_self = true;
        } else if (key == "scheduler") {
            if (has_scheduler) return config_error(line_number, "duplicate scheduler");
            has_scheduler = true;
            if (value == "fifo") scheduling.policy = detail::Scheduler::fifo;
            else if (value == "drr") scheduling.policy = detail::Scheduler::drr;
            else if (value == "scrr") scheduling.policy = detail::Scheduler::scrr;
            else return config_error(line_number, "scheduler must be fifo, drr, or scrr");
        } else if (key == "drr_quantum") {
            std::uint32_t quantum = 0;
            if (has_quantum || !parse_number(value, quantum) || quantum == 0 ||
                quantum > detail::max_request_bytes)
                return config_error(line_number, "expected one DRR quantum, 1 byte through 1 MiB");
            has_quantum = true;
            scheduling.quantum = quantum;
        } else if (key == "metrics") {
            if (has_metrics || (value != "true" && value != "false"))
                return config_error(line_number, "expected one metrics=true or metrics=false");
            has_metrics = true;
            scheduling.metrics = value == "true";
        } else if (key == "peer") {
            const auto first = value.find(',');
            const auto second = first == std::string_view::npos ? first
                : value.find(',', first + 1);
            if (second == std::string_view::npos ||
                value.find(',', second + 1) != std::string_view::npos)
                return config_error(line_number, "expected peer=id,host,port");
            PeerId id = 0;
            std::uint32_t port = 0;
            const auto host = trim(value.substr(first + 1, second - first - 1));
            if (!parse_number(value.substr(0, first), id) ||
                !parse_number(value.substr(second + 1), port) || port == 0 ||
                port > 65535 || host.empty() ||
                std::any_of(host.begin(), host.end(), [](unsigned char ch) {
                    return std::isspace(ch);
                }))
                return config_error(line_number, "invalid peer ID, host, or port");
            for (const auto& peer : peers) {
                if (peer.id == id)
                    return config_error(line_number, "duplicate peer ID");
                if (peer.host == host && peer.port == port)
                    return config_error(line_number, "duplicate peer endpoint");
            }
            peers.push_back({id, std::string(host), static_cast<std::uint16_t>(port)});
        } else {
            return config_error(line_number, "unknown key");
        }
    }
    if (input.bad()) return Status{ErrorCode::io_error, "could not read config"};
    if (has_quantum && scheduling.policy != detail::Scheduler::drr)
        return Status{ErrorCode::invalid_argument, "drr_quantum requires scheduler=drr"};
    if (!has_self || peers.empty())
        return Status{ErrorCode::invalid_argument, "config needs self and at least one peer"};
    if (std::none_of(peers.begin(), peers.end(), [self](const auto& peer) {
            return peer.id == self;
        }))
        return Status{ErrorCode::invalid_argument, "self ID is not in peer list"};
    std::sort(peers.begin(), peers.end(), [](const auto& a, const auto& b) {
        return a.id < b.id;
    });
    return std::make_shared<detail::NodeState>(self, std::move(peers), scheduling);
}

wire::Request request_for(wire::Request::Operation operation,
                          const std::string& name, std::size_t offset = 0) {
    wire::Request request;
    request.set_operation(operation);
    request.set_name(name);
    request.set_offset(offset);
    return request;
}

Status closed_node() {
    return {ErrorCode::node_closed, "the region's node is closed"};
}

Status allocation_error(bool mutation) {
    return {ErrorCode::resource_exhausted, mutation
        ? "request allocation failed; a sent mutation may have applied"
        : "request allocation failed"};
}

const Status& operation_status(const Status& status) { return status; }
template<class T> const Status& operation_status(const Result<T>& result) { return result.status(); }

template <class T>
std::future<T> ready(T value) {
    std::promise<T> promise;
    auto future = promise.get_future();
    promise.set_value(std::move(value));
    return future;
}

Status check_range(std::size_t capacity, std::size_t offset, std::size_t length) {
    if (offset > capacity || length > capacity - offset)
        return {ErrorCode::out_of_bounds, "access exceeds region bounds"};
    return {};
}

template <class T, class Convert>
std::future<T> submit(const std::shared_ptr<detail::NodeState>& state, PeerId owner,
                      wire::Request request, bool mutation, detail::Deadline deadline, Convert convert) {
    auto promise = std::make_shared<std::promise<T>>();
    auto future = promise->get_future();
    // Retain the node through RPC completion, even if the user closes it.
    state->network->call_async(owner, std::move(request),
        [state, promise, mutation, deadline, convert](Result<wire::Reply> reply) {
            (void)state;
            try {
                auto result = reply.ok() ? convert(std::move(reply.value())) : T(reply.status());
                if (detail::Clock::now() >= deadline)
                    result = T(Status{ErrorCode::deadline_exceeded, mutation
                        ? "deadline exceeded; outcome unknown: the mutation may have applied"
                        : "deadline exceeded"});
                state->network->client_completed(operation_status(result).code(), deadline - detail::request_timeout);
                promise->set_value(std::move(result));
            } catch (const std::bad_alloc&) {
                promise->set_value(T(allocation_error(mutation)));
            } catch (const std::length_error&) {
                promise->set_value(T(allocation_error(mutation)));
            }
        }, deadline);
    return future;
}

}  // namespace

Node::Node(std::shared_ptr<detail::NodeState> state) : state_(std::move(state)) {}

Node::~Node() {
    state_->closed.store(true);
    state_->network->shutdown();
}

Result<std::unique_ptr<Node>> Node::start_from_file(const std::string& path, bool verbose) {
    try {
        std::ifstream input(path);
        if (!input.is_open())
            return Status{ErrorCode::io_error, "could not open config: " + path};
        auto parsed = read_config(input);
        if (!parsed.ok()) return parsed.status();
        auto state = std::move(parsed.value());
        state->network = std::make_unique<detail::GrpcPeer>(state->self, state->peers,
                                                         state->regions, state->scheduling, verbose);
        const auto listening = state->network->start();
        if (!listening.ok()) return listening;
        return std::unique_ptr<Node>(new Node(std::move(state)));
    } catch (const std::bad_alloc&) {
        return Status{ErrorCode::resource_exhausted, "could not allocate node configuration"};
    } catch (const std::length_error&) {
        return Status{ErrorCode::resource_exhausted, "node configuration is too large"};
    } catch (const std::system_error&) {
        return Status{ErrorCode::resource_exhausted, "could not start node worker"};
    }
}

PeerId Node::self_id() const noexcept { return state_->self; }
std::size_t Node::peer_count() const noexcept { return state_->peers.size(); }

Result<NodeStatistics> Node::statistics() const {
    try { return state_->network->statistics(); }
    catch (const std::bad_alloc&) { return allocation_error(false); }
}
void Node::reset_statistics() { state_->network->reset_statistics(); }

Result<PeerId> Node::owner_of(const std::string& name) const {
    if (name.empty()) return Status{ErrorCode::invalid_argument, "region name is empty"};
    return detail::owner_for(name, state_->peers);
}

Result<Region> Node::create_region(const std::string& name, std::size_t byte_size) {
    const auto deadline = detail::Clock::now() + detail::request_timeout;
    if (byte_size == 0)
        return Status{ErrorCode::invalid_argument, "region size must be nonzero"};
    const auto owner = owner_of(name);
    if (!owner.ok()) return owner.status();
    try {
        // Allocate the handle's name before mutating the registry.
        Region handle(state_, name, byte_size, owner.value());
        auto request = request_for(wire::Request::CREATE, name);
        request.set_size(byte_size);
        const auto created = state_->network->call(owner.value(), std::move(request), deadline);
        if (!created.ok()) return created.status();
        if (created.value().size() != byte_size)
            return Status{ErrorCode::transport_error,
                          "unexpected created region size; mutation outcome unknown"};
        return handle;
    } catch (const std::bad_alloc&) {
        return allocation_error(true);
    } catch (const std::length_error&) {
        return allocation_error(true);
    }
}

Result<Region> Node::open_region(const std::string& name) {
    const auto deadline = detail::Clock::now() + detail::request_timeout;
    try {
        const auto owner = owner_of(name);
        if (!owner.ok()) return owner.status();
        const auto opened = state_->network->call(owner.value(),
            request_for(wire::Request::OPEN, name), deadline);
        if (!opened.ok()) return opened.status();
        if (opened.value().size() == 0 ||
            opened.value().size() > std::numeric_limits<std::size_t>::max())
            return Status{ErrorCode::transport_error, "invalid remote region size"};
        return Region(state_, name, static_cast<std::size_t>(opened.value().size()), owner.value());
    } catch (const std::bad_alloc&) {
        return allocation_error(false);
    } catch (const std::length_error&) {
        return allocation_error(false);
    }
}

Region::Region(const std::shared_ptr<detail::NodeState>& state, std::string name,
               std::size_t byte_size, PeerId owner)
    : state_(state), name_(std::move(name)), byte_size_(byte_size), owner_(owner) {}

Status Region::put(std::size_t offset, const Bytes& data) const {
    try {
        return put_async(offset, data).get();
    } catch (const std::bad_alloc&) {
        return allocation_error(true);
    } catch (const std::length_error&) {
        return allocation_error(true);
    }
}

Result<Bytes> Region::get(std::size_t offset, std::size_t byte_size) const {
    return get_async(offset, byte_size).get();
}

Result<std::uint64_t> Region::fetch_add(std::size_t offset, std::uint64_t increment) const {
    return fetch_add_async(offset, increment).get();
}

std::future<Status> Region::put_async(std::size_t offset, Bytes data) const {
    const auto deadline = detail::Clock::now() + detail::request_timeout;
    try {
        const auto state = state_.lock();
        if (!state || state->closed.load()) return ready(closed_node());
        const auto range = check_range(byte_size_, offset, data.size());
        if (!range.ok()) return ready(range);
        if (data.size() > detail::max_request_bytes)
            return ready(Status{ErrorCode::resource_exhausted, "put exceeds 1 MiB transfer limit"});
        auto request = request_for(wire::Request::PUT, name_, offset);
        if (!data.empty()) request.set_data(data.data(), data.size());
        return submit<Status>(state, owner_, std::move(request), true, deadline,
                              [](wire::Reply) { return Status{}; });
    } catch (const std::bad_alloc&) {
        return ready(allocation_error(true));
    } catch (const std::length_error&) {
        return ready(allocation_error(true));
    }
}

std::future<Result<Bytes>> Region::get_async(std::size_t offset, std::size_t byte_size) const {
    const auto deadline = detail::Clock::now() + detail::request_timeout;
    try {
        const auto state = state_.lock();
        if (!state || state->closed.load()) return ready(Result<Bytes>(closed_node()));
        const auto range = check_range(byte_size_, offset, byte_size);
        if (!range.ok()) return ready(Result<Bytes>(range));
        if (byte_size > detail::max_request_bytes)
            return ready(Result<Bytes>(Status{ErrorCode::resource_exhausted,
                                              "get exceeds 1 MiB transfer limit"}));
        auto request = request_for(wire::Request::GET, name_, offset);
        request.set_size(byte_size);
        return submit<Result<Bytes>>(state, owner_, std::move(request), false, deadline,
            [byte_size](wire::Reply reply) -> Result<Bytes> {
                if (reply.data().size() != byte_size)
                    return Status{ErrorCode::transport_error, "unexpected remote snapshot size"};
                return Bytes(reply.data().begin(), reply.data().end());
            });
    } catch (const std::bad_alloc&) {
        return ready(Result<Bytes>(allocation_error(false)));
    } catch (const std::length_error&) {
        return ready(Result<Bytes>(allocation_error(false)));
    }
}

std::future<Result<std::uint64_t>> Region::fetch_add_async(
    std::size_t offset, std::uint64_t increment) const {
    const auto deadline = detail::Clock::now() + detail::request_timeout;
    using CounterResult = Result<std::uint64_t>;
    try {
        const auto state = state_.lock();
        if (!state || state->closed.load()) return ready(CounterResult(closed_node()));
        const auto range = check_range(byte_size_, offset, 8);
        if (!range.ok()) return ready(CounterResult(range));
        if (offset % 8 != 0)
            return ready(CounterResult(Status{ErrorCode::invalid_alignment,
                                              "counter offset must be a multiple of 8"}));
        auto request = request_for(wire::Request::FETCH_ADD, name_, offset);
        request.set_increment(increment);
        return submit<CounterResult>(state, owner_, std::move(request), true, deadline,
            [](wire::Reply reply) -> CounterResult { return reply.previous(); });
    } catch (const std::bad_alloc&) {
        return ready(CounterResult(allocation_error(true)));
    } catch (const std::length_error&) {
        return ready(CounterResult(allocation_error(true)));
    }
}

}  // namespace dsm
