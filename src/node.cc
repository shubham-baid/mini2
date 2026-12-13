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
#include <utility>

namespace dsm {
namespace detail {

struct NodeState {
    PeerId self;
    std::vector<Peer> peers; // Ascending ID order, independent of file order.
    RegionRegistry regions;
    std::atomic<bool> closed{false};
    // Destroy the listener before the registry and peer list it references.
    std::unique_ptr<GrpcPeer> network;

    NodeState(PeerId self_id, std::vector<Peer> members)
        : self(self_id), peers(std::move(members)) {}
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
    if (!has_self || peers.empty())
        return Status{ErrorCode::invalid_argument, "config needs self and at least one peer"};
    if (std::none_of(peers.begin(), peers.end(), [self](const auto& peer) {
            return peer.id == self;
        }))
        return Status{ErrorCode::invalid_argument, "self ID is not in peer list"};
    std::sort(peers.begin(), peers.end(), [](const auto& a, const auto& b) {
        return a.id < b.id;
    });
    return std::make_shared<detail::NodeState>(self, std::move(peers));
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

}  // namespace

Node::Node(std::shared_ptr<detail::NodeState> state) : state_(std::move(state)) {}

Node::~Node() {
    state_->closed.store(true);
    state_->network->shutdown();
}

Result<std::unique_ptr<Node>> Node::start_from_file(const std::string& path) {
    try {
        std::ifstream input(path);
        if (!input.is_open())
            return Status{ErrorCode::io_error, "could not open config: " + path};
        auto parsed = read_config(input);
        if (!parsed.ok()) return parsed.status();
        auto state = std::move(parsed.value());
        state->network = std::make_unique<detail::GrpcPeer>(state->self, state->peers,
                                                         state->regions);
        const auto listening = state->network->start();
        if (!listening.ok()) return listening;
        return std::unique_ptr<Node>(new Node(std::move(state)));
    } catch (const std::bad_alloc&) {
        return Status{ErrorCode::resource_exhausted, "could not allocate node configuration"};
    } catch (const std::length_error&) {
        return Status{ErrorCode::resource_exhausted, "node configuration is too large"};
    }
}

PeerId Node::self_id() const noexcept { return state_->self; }
std::size_t Node::peer_count() const noexcept { return state_->peers.size(); }

Result<PeerId> Node::owner_of(const std::string& name) const {
    if (name.empty()) return Status{ErrorCode::invalid_argument, "region name is empty"};
    return detail::owner_for(name, state_->peers);
}

Result<Region> Node::create_region(const std::string& name, std::size_t byte_size) {
    if (byte_size == 0)
        return Status{ErrorCode::invalid_argument, "region size must be nonzero"};
    const auto owner = owner_of(name);
    if (!owner.ok()) return owner.status();
    try {
        // Allocate the handle's name before mutating the registry.
        Region handle(state_, name, byte_size, owner.value());
        if (owner.value() == self_id()) {
            const auto created = state_->regions.create(name, byte_size);
            if (!created.ok()) return created;
        } else {
            auto request = request_for(wire::Request::CREATE, name);
            request.set_size(byte_size);
            const auto created = state_->network->call(owner.value(), std::move(request));
            if (!created.ok()) return created.status();
            if (created.value().size() != byte_size)
                return Status{ErrorCode::transport_error,
                              "unexpected created region size; mutation outcome unknown"};
        }
        return handle;
    } catch (const std::bad_alloc&) {
        return allocation_error(true);
    } catch (const std::length_error&) {
        return allocation_error(true);
    }
}

Result<Region> Node::open_region(const std::string& name) {
    try {
        const auto owner = owner_of(name);
        if (!owner.ok()) return owner.status();
        if (owner.value() != self_id()) {
            const auto opened = state_->network->call(owner.value(),
                request_for(wire::Request::OPEN, name));
            if (!opened.ok()) return opened.status();
            if (opened.value().size() == 0 ||
                opened.value().size() > std::numeric_limits<std::size_t>::max())
                return Status{ErrorCode::transport_error, "invalid remote region size"};
            return Region(state_, name, static_cast<std::size_t>(opened.value().size()), owner.value());
        }
        auto info = state_->regions.open(name);
        if (!info.ok()) return info.status();
        return Region(state_, std::move(info.value().name), info.value().byte_size, owner.value());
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
        const auto state = state_.lock();
        if (!state || state->closed.load()) return closed_node();
        if (owner_ == state->self) return state->regions.put(name_, offset, data);
        auto request = request_for(wire::Request::PUT, name_, offset);
        if (!data.empty()) request.set_data(data.data(), data.size());
        const auto result = state->network->call(owner_, std::move(request));
        return result.ok() ? Status{} : result.status();
    } catch (const std::bad_alloc&) {
        return allocation_error(true);
    } catch (const std::length_error&) {
        return allocation_error(true);
    }
}

Result<Bytes> Region::get(std::size_t offset, std::size_t byte_size) const {
    try {
        const auto state = state_.lock();
        if (!state || state->closed.load()) return closed_node();
        if (owner_ == state->self) return state->regions.get(name_, offset, byte_size);
        auto request = request_for(wire::Request::GET, name_, offset);
        request.set_size(byte_size);
        const auto result = state->network->call(owner_, std::move(request));
        if (!result.ok()) return result.status();
        if (result.value().data().size() != byte_size)
            return Status{ErrorCode::transport_error, "unexpected remote snapshot size"};
        return Bytes(result.value().data().begin(), result.value().data().end());
    } catch (const std::bad_alloc&) {
        return allocation_error(false);
    } catch (const std::length_error&) {
        return allocation_error(false);
    }
}

Result<std::uint64_t> Region::fetch_add(std::size_t offset, std::uint64_t increment) const {
    try {
        const auto state = state_.lock();
        if (!state || state->closed.load()) return closed_node();
        if (owner_ == state->self) return state->regions.fetch_add(name_, offset, increment);
        auto request = request_for(wire::Request::FETCH_ADD, name_, offset);
        request.set_increment(increment);
        const auto result = state->network->call(owner_, std::move(request));
        if (!result.ok()) return result.status();
        return result.value().previous();
    } catch (const std::bad_alloc&) {
        return allocation_error(true);
    } catch (const std::length_error&) {
        return allocation_error(true);
    }
}

}  // namespace dsm
