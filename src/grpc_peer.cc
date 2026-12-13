#include "grpc_peer.h"

#include <grpc/impl/channel_arg_names.h>

#include <algorithm>
#include <chrono>
#include <limits>
#include <new>

namespace dsm::detail {
namespace {
constexpr std::uint32_t protocol_version = 1;
constexpr int max_message_bytes = 65 * 1024 * 1024; // 64 MiB region + metadata.
constexpr auto rpc_timeout = std::chrono::seconds(2);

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

GrpcPeer::GrpcPeer(PeerId self, const std::vector<Peer>& peers, RegionRegistry& regions)
    : self_(self), peers_(peers), regions_(regions) {
    grpc::ChannelArguments args;
    args.SetInt(GRPC_ARG_ENABLE_RETRIES, 0);
    args.SetMaxReceiveMessageSize(max_message_bytes);
    args.SetMaxSendMessageSize(max_message_bytes);
    for (const auto& peer : peers_) {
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

void GrpcPeer::shutdown() {
    if (server_) {
        server_->Shutdown(std::chrono::system_clock::now() + rpc_timeout);
        server_->Wait();
        server_.reset();
    }
}

Result<wire::Reply> GrpcPeer::call(PeerId owner, wire::Request request) {
    const bool mutation = request.operation() == wire::Request::CREATE ||
        request.operation() == wire::Request::PUT ||
        request.operation() == wire::Request::FETCH_ADD;
    const auto peer = std::find_if(peers_.begin(), peers_.end(), [owner](const Peer& p) {
        return p.id == owner;
    });
    if (peer == peers_.end()) return Status{ErrorCode::invalid_argument, "unknown peer"};
    request.set_version(protocol_version);
    request.set_membership(membership_);
    request.set_sender(self_);
    request.set_receiver(owner);
    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() + rpc_timeout);
    wire::Reply reply;
    const auto result = stubs_[static_cast<std::size_t>(peer - peers_.begin())]->Execute(
        &context, request, &reply);
    if (!result.ok()) return transport_status(result, mutation);
    if (reply.code() > static_cast<std::uint32_t>(ErrorCode::configuration_mismatch))
        return Status{ErrorCode::transport_error, mutation
            ? "unknown remote error code; mutation outcome unknown"
            : "unknown remote error code"};
    if (reply.code() != 0)
        return Status{static_cast<ErrorCode>(reply.code()), reply.message()};
    return reply;
}

grpc::Status GrpcPeer::Execute(grpc::ServerContext* context,
                               const wire::Request* request, wire::Reply* reply) {
    if (context->IsCancelled())
        return {grpc::StatusCode::CANCELLED, "request expired before execution"};
    try {
        const auto status = execute(*request, *reply);
        reply->set_code(static_cast<std::uint32_t>(status.code()));
        reply->set_message(status.message());
    } catch (const std::bad_alloc&) {
        return {grpc::StatusCode::RESOURCE_EXHAUSTED, "allocation failed"};
    } catch (const std::length_error&) {
        return {grpc::StatusCode::RESOURCE_EXHAUSTED, "size is not representable"};
    }
    return grpc::Status::OK;
}

Status GrpcPeer::execute(const wire::Request& request, wire::Reply& reply) {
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
