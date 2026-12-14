#include "grpc_peer.h"

#include <grpc/impl/channel_arg_names.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <mutex>
#include <new>
#include <sstream>

namespace dsm::detail {
namespace {
constexpr std::uint32_t protocol_version = 1;

std::string endpoint(const Peer& peer) {
    const auto host = peer.host.find(':') != std::string::npos && peer.host.front() != '['
        ? "[" + peer.host + "]" : peer.host;
    return host + ":" + std::to_string(peer.port);
}

Status transport_status(const grpc::Status& status, bool mutation) {
    ErrorCode code = ErrorCode::transport_error;
    if (status.error_code() == grpc::StatusCode::UNAVAILABLE)
        code = ErrorCode::peer_unavailable;
    else if (status.error_code() == grpc::StatusCode::DEADLINE_EXCEEDED)
        code = ErrorCode::deadline_exceeded;
    else if (status.error_code() == grpc::StatusCode::RESOURCE_EXHAUSTED)
        code = ErrorCode::resource_exhausted;
    auto message = "RPC failed: " + status.error_message();
    if (mutation) message += "; outcome unknown: the mutation may have applied";
    return {code, std::move(message)};
}
// Shared by local completion and gRPC's client callback.
Result<wire::Reply> reply_result(wire::Reply reply, const grpc::Status& status,
                                bool mutation) {
    if (!status.ok()) return transport_status(status, mutation);
    if (reply.code() > static_cast<std::uint32_t>(ErrorCode::would_block))
        return Status{ErrorCode::transport_error, mutation
            ? "unknown remote error code; mutation outcome unknown"
            : "unknown remote error code"};
    if (reply.code() != 0)
        return Status{static_cast<ErrorCode>(reply.code()), reply.message()};
    return reply;
}

std::size_t request_bytes(const wire::Request& request) {
    if (request.operation() == wire::Request::GET)
        return std::max<std::size_t>(1, static_cast<std::size_t>(request.size()));
    if (request.operation() == wire::Request::FETCH_ADD) return 8;
    return std::max<std::size_t>(1, request.data().size());
}

Status timed_out(bool mutation) {
    return {ErrorCode::deadline_exceeded, mutation
        ? "deadline exceeded; outcome unknown: the mutation may have applied"
        : "deadline exceeded"};
}

struct PendingCall {
    // Declared first: release the reservations after all retained buffers.
    PeerBudget::Lease sending, receiving;
    grpc::ClientContext context;
    wire::Request request;
    wire::Reply reply;
    GrpcPeer::Completion complete;
    std::atomic<bool> completed{false};
    PendingCall(wire::Request input, GrpcPeer::Completion done, PeerBudget::Lease lease)
        : sending(std::move(lease)), request(std::move(input)), complete(std::move(done)) {}
    void finish(Result<wire::Reply> result) {
        if (!completed.exchange(true)) complete(std::move(result));
    }
};

}  // namespace

PeerId owner_for(const std::string& name, const std::vector<Peer>& peers) {
    // FNV-1a 64-bit over name bytes, with defined unsigned wraparound.
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char byte : name) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    return peers[hash % peers.size()].id;
}

GrpcPeer::GrpcPeer(PeerId self, const std::vector<Peer>& peers, RegionRegistry& regions,
                   SchedulerOptions options, bool verbose)
    : self_(self), peers_(peers), regions_(regions), options_(options),
      verbose_(verbose), metrics_(options.metrics), worker_(options, &metrics_) {
    grpc::ChannelArguments args;
    args.SetInt(GRPC_ARG_ENABLE_RETRIES, 0);
    args.SetMaxReceiveMessageSize(max_message_bytes);
    args.SetMaxSendMessageSize(max_message_bytes);
    for (const auto& peer : peers_) {
        sending_.add_peer(peer.id);
        receiving_.add_peer(peer.id);
        metrics_.add_peer(peer.id);
        membership_ += std::to_string(peer.id) + "," + peer.host + "," +
            std::to_string(peer.port) + "\n";
        stubs_.push_back(wire::Memory::NewStub(grpc::CreateCustomChannel(
            endpoint(peer), grpc::InsecureChannelCredentials(), args)));
    }
}

Status GrpcPeer::start() {
    const auto self = std::find_if(peers_.begin(), peers_.end(), [this](const Peer& peer) {
        return peer.id == self_;
    });
    grpc::ServerBuilder builder;
    builder.AddChannelArgument(GRPC_ARG_ALLOW_REUSEPORT, 0);
    builder.SetMaxReceiveMessageSize(max_message_bytes);
    builder.SetMaxSendMessageSize(max_message_bytes);
    builder.AddListeningPort(endpoint(*self), grpc::InsecureServerCredentials());
    builder.RegisterService(this);
    server_ = builder.BuildAndStart();
    if (!server_) return {ErrorCode::io_error, "could not listen at " + endpoint(*self)};
    return {};
}

GrpcPeer::~GrpcPeer() { shutdown(); }

NodeStatistics GrpcPeer::statistics() const {
    auto result = metrics_.snapshot();
    result.scheduler = options_.policy == Scheduler::fifo ? "fifo" :
        options_.policy == Scheduler::drr ? "drr" : "scrr";
    result.quantum = options_.policy == Scheduler::drr ? options_.quantum : 0;
    return result;
}

void GrpcPeer::shutdown() {
    if (server_) {
        server_->Shutdown(std::chrono::system_clock::now() + request_timeout);
        server_->Wait();
        server_.reset();
    }
    worker_.stop();
}

Result<wire::Reply> GrpcPeer::call(PeerId owner, wire::Request request, Deadline deadline) {
    auto promise = std::make_shared<std::promise<Result<wire::Reply>>>();
    auto future = promise->get_future();
    call_async(owner, std::move(request), [promise](Result<wire::Reply> result) {
        promise->set_value(std::move(result));
    }, deadline);
    return future.get();
}

void GrpcPeer::call_async(PeerId owner, wire::Request request, Completion complete,
                          Deadline deadline) {
    const bool mutation = request.operation() == wire::Request::CREATE ||
        request.operation() == wire::Request::PUT ||
        request.operation() == wire::Request::FETCH_ADD;
    const auto peer = std::find_if(peers_.begin(), peers_.end(), [owner](const Peer& p) {
        return p.id == owner;
    });
    if (peer == peers_.end()) {
        complete(Status{ErrorCode::invalid_argument, "unknown peer"});
        return;
    }
    request.set_version(protocol_version);
    request.set_membership(membership_);
    request.set_sender(self_);
    request.set_receiver(owner);
    // Sender checks use the same size rules; ownership is checked by the owner.
    if ((request.operation() == wire::Request::GET && request.size() > max_request_bytes) ||
        request.data().size() > max_request_bytes || request.ByteSizeLong() > max_message_bytes) {
        complete(Status{ErrorCode::resource_exhausted, "request exceeds transfer/message limit"});
        return;
    }
    if (Clock::now() >= deadline) {
        complete(Status{ErrorCode::deadline_exceeded, "deadline exceeded before submission"});
        return;
    }
    auto reserved = sending_.acquire(owner, request_bytes(request));
    if (!reserved.ok()) { complete(reserved.status()); return; }
    auto pending = std::make_shared<PendingCall>(std::move(request), std::move(complete),
                                                std::move(reserved.value()));
    auto finish = [pending, mutation, deadline](grpc::Status status) {
        try {
            if (Clock::now() >= deadline) pending->finish(timed_out(mutation));
            else pending->finish(reply_result(std::move(pending->reply), status, mutation));
        } catch (const std::bad_alloc&) {
            pending->finish(Status{ErrorCode::resource_exhausted, mutation
                ? "reply allocation failed; mutation outcome unknown" : "reply allocation failed"});
        } catch (const std::length_error&) {
            pending->finish(Status{ErrorCode::resource_exhausted, mutation
                ? "reply size is not representable; mutation outcome unknown"
                : "reply size is not representable"});
        }
    };
    if (owner == self_) {
        const auto valid = validate(pending->request);
        if (!valid.ok()) { pending->finish(valid); return; }
        auto admitted = receiving_.acquire(self_, request_bytes(pending->request));
        if (!admitted.ok()) { metrics_.rejected(self_); pending->finish(admitted.status()); return; }
        pending->receiving = std::move(admitted.value());
        auto submitted = worker_.submit(self_, request_bytes(pending->request), [this, pending, finish] {
                finish(execute_request(nullptr, &pending->request, &pending->reply));
            }, deadline, [pending, mutation](ErrorCode, bool running) {
                pending->finish(running ? timed_out(mutation) :
                    Status{ErrorCode::deadline_exceeded, "request expired before execution"});
            });
        if (!submitted.ok()) pending->finish(submitted.status());
        return;
    }
    // Preserve the original remaining budget rather than restarting a timeout.
    pending->context.set_deadline(std::chrono::system_clock::now() +
        std::chrono::duration_cast<std::chrono::system_clock::duration>(deadline - Clock::now()));
    stubs_[static_cast<std::size_t>(peer - peers_.begin())]->async()->Execute(
        &pending->context, &pending->request, &pending->reply, std::move(finish));
}

class GrpcPeer::Incoming final : public grpc::ServerUnaryReactor {
public:
    Incoming(GrpcPeer& owner, PeerBudget::Lease lease)
        : lease_(std::move(lease)), owner_(owner) {}
    MemoryWorker::Ticket ticket;
    void OnCancel() override { owner_.worker_.cancel(ticket); }
    void OnDone() override { delete this; } // Reservation lasts through RPC cleanup.
private:
    PeerBudget::Lease lease_;
    GrpcPeer& owner_;
};

void GrpcPeer::log_request(const wire::Request& request, const wire::Reply* reply,
                           const grpc::Status* status) const noexcept {
    if (!verbose_) return; // No formatting, allocation, or log lock by default.
    try {
        const auto bytes = request.operation() == wire::Request::PUT ? request.data().size()
            : request.operation() == wire::Request::FETCH_ADD ? 8 : request.size();
        std::ostringstream line;
        line << (status ? "RESULT" : "RECEIVED") << " owner=" << self_
             << " from=" << request.sender()
             << " op=" << wire::Request::Operation_Name(request.operation())
             << " region=" << std::quoted(request.name())
             << " offset=" << request.offset() << " bytes=" << bytes;
        if (status) {
            if (!status->ok())
                line << " RPC_ERR " << static_cast<int>(status->error_code())
                     << ' ' << std::quoted(status->error_message());
            else if (reply->code() != 0)
                line << " ERR " << reply->code() << ' ' << std::quoted(reply->message());
            else {
                line << " OK";
                if (request.operation() == wire::Request::CREATE ||
                    request.operation() == wire::Request::OPEN) line << " size=" << reply->size();
                else if (request.operation() == wire::Request::GET)
                    line << " returned_bytes=" << reply->data().size();
                else if (request.operation() == wire::Request::FETCH_ADD)
                    line << " previous=" << reply->previous();
            }
        }
        // Keep complete log lines together across callback/worker threads.
        static std::mutex log_mutex;
        std::lock_guard<std::mutex> lock(log_mutex);
        std::cerr << line.str() << std::endl;
    } catch (...) {
        // Optional diagnostics must not change operation results or cleanup.
    }
}

void GrpcPeer::finish_incoming(grpc::ServerUnaryReactor* reactor,
                                const wire::Request& request, const wire::Reply& reply,
                                const grpc::Status& status) {
    log_request(request, &reply, &status);
    reactor->Finish(status);
}

grpc::ServerUnaryReactor* GrpcPeer::Execute(grpc::CallbackServerContext* context,
                                            const wire::Request* request,
                                            wire::Reply* reply) {
    log_request(*request);
    // Reject invalid membership/size and overload before queueing any work.
    Incoming* reactor = nullptr;
    try {
        const auto valid = validate(*request);
        if (!valid.ok()) {
            reply->set_code(static_cast<std::uint32_t>(valid.code()));
            reply->set_message(valid.message());
            auto* rejected = context->DefaultReactor();
            finish_incoming(rejected, *request, *reply, grpc::Status::OK);
            return rejected;
        }
        auto admitted = receiving_.acquire(request->sender(), request_bytes(*request));
        if (!admitted.ok()) {
            metrics_.rejected(request->sender());
            reply->set_code(static_cast<std::uint32_t>(admitted.status().code()));
            reply->set_message(admitted.status().message());
            auto* rejected = context->DefaultReactor();
            finish_incoming(rejected, *request, *reply, grpc::Status::OK);
            return rejected;
        }
        reactor = new Incoming(*this, std::move(admitted.value()));
        const auto remaining = context->deadline() - std::chrono::system_clock::now();
        const auto deadline = Clock::now() + std::chrono::duration_cast<Clock::duration>(
            std::min(remaining, std::chrono::system_clock::duration(request_timeout)));
        auto submitted = worker_.submit(request->sender(), request_bytes(*request),
            [this, context, request, reply, reactor] {
                const auto status = execute_request(context, request, reply);
                finish_incoming(reactor, *request, *reply, status);
            }, deadline, [this, request, reply, reactor](ErrorCode, bool running) {
                // A running handler owns reply/storage until it returns.
                if (!running) finish_incoming(reactor, *request, *reply,
                    {grpc::StatusCode::DEADLINE_EXCEEDED, "request expired before execution"});
            });
        if (submitted.ok()) reactor->ticket = std::move(submitted.value());
        else {
            reply->set_code(static_cast<std::uint32_t>(submitted.status().code()));
            reply->set_message(submitted.status().message());
            finish_incoming(reactor, *request, *reply, grpc::Status::OK);
        }
    } catch (const std::bad_alloc&) {
        auto* failed = reactor ? static_cast<grpc::ServerUnaryReactor*>(reactor)
                               : context->DefaultReactor();
        finish_incoming(failed, *request, *reply,
                        {grpc::StatusCode::RESOURCE_EXHAUSTED, "queue allocation failed"});
        return failed;
    } catch (const std::length_error&) {
        auto* failed = reactor ? static_cast<grpc::ServerUnaryReactor*>(reactor)
                               : context->DefaultReactor();
        finish_incoming(failed, *request, *reply,
                        {grpc::StatusCode::RESOURCE_EXHAUSTED, "queue is too large"});
        return failed;
    }
    return reactor;
}

grpc::Status GrpcPeer::execute_request(grpc::CallbackServerContext* context,
                                       const wire::Request* request, wire::Reply* reply) {
    if (context && (context->IsCancelled() ||
                    std::chrono::system_clock::now() >= context->deadline()))
        return {grpc::StatusCode::CANCELLED, "request expired before execution"};
    try {
        const auto status = execute(*request, *reply);
        metrics_.executed(request->sender(), request_bytes(*request), status.ok());
        reply->set_code(static_cast<std::uint32_t>(status.code()));
        reply->set_message(status.message());
    } catch (const std::bad_alloc&) {
        return {grpc::StatusCode::RESOURCE_EXHAUSTED, "allocation failed"};
    } catch (const std::length_error&) {
        return {grpc::StatusCode::RESOURCE_EXHAUSTED, "size is not representable"};
    }
    return grpc::Status::OK;
}

Status GrpcPeer::validate(const wire::Request& request) const {
    if (request.version() != protocol_version || request.membership() != membership_ ||
        request.receiver() != self_)
        return {ErrorCode::configuration_mismatch, "peer lists or protocol versions differ"};
    if (std::none_of(peers_.begin(), peers_.end(), [&](const Peer& p) {
            return p.id == request.sender();
        }))
        return {ErrorCode::configuration_mismatch, "sender is not a configured peer"};
    if (request.name().empty()) return {ErrorCode::invalid_argument, "empty region name"};
    if (owner_for(request.name(), peers_) != self_)
        return {ErrorCode::configuration_mismatch, "this peer does not own the region"};
    if (request.offset() > std::numeric_limits<std::size_t>::max() ||
        request.size() > std::numeric_limits<std::size_t>::max())
        return {ErrorCode::out_of_bounds, "range is not representable on this peer"};
    if (request.operation() < wire::Request::CREATE ||
        request.operation() > wire::Request::FETCH_ADD)
        return {ErrorCode::invalid_argument, "unknown operation"};
    if (request.operation() != wire::Request::PUT && !request.data().empty())
        return {ErrorCode::invalid_argument, "unexpected payload"};
    if ((request.operation() == wire::Request::GET && request.size() > max_request_bytes) ||
        request.data().size() > max_request_bytes || request.ByteSizeLong() > max_message_bytes)
        return {ErrorCode::resource_exhausted, "request exceeds transfer/message limit"};
    return {};
}

Status GrpcPeer::execute(const wire::Request& request, wire::Reply& reply) {
    const auto offset = static_cast<std::size_t>(request.offset());
    const auto size = static_cast<std::size_t>(request.size());
    switch (request.operation()) {
    case wire::Request::CREATE: {
        const auto status = regions_.create(request.name(), size);
        if (!status.ok()) return status;
        reply.set_size(size);
        return {};
    }
    case wire::Request::OPEN: {
        const auto result = regions_.open(request.name());
        if (!result.ok()) return result.status();
        reply.set_size(result.value().byte_size);
        return {};
    }
    case wire::Request::PUT:
        return regions_.put(request.name(), offset,
            Bytes(request.data().begin(), request.data().end()));
    case wire::Request::GET: {
        const auto result = regions_.get(request.name(), offset, size);
        if (!result.ok()) return result.status();
        if (!result.value().empty()) reply.set_data(result.value().data(), result.value().size());
        return {};
    }
    case wire::Request::FETCH_ADD: {
        const auto result = regions_.fetch_add(request.name(), offset, request.increment());
        if (!result.ok()) return result.status();
        reply.set_previous(result.value());
        return {};
    }
    default:
        return {ErrorCode::invalid_argument, "unknown operation"};
    }
}

}  // namespace dsm::detail
