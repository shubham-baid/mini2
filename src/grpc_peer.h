#pragma once

// Private transport implementation; no gRPC types appear in public headers.
#include "dsm/region.h"
#include "memory.grpc.pb.h"
#include "scheduling/memory_worker.h"
#include "metrics.h"

#include <grpcpp/grpcpp.h>

namespace dsm::detail {

struct Peer {
    PeerId id;
    std::string host;
    std::uint16_t port;
};

PeerId owner_for(const std::string& name, const std::vector<Peer>& peers);

class GrpcPeer : public wire::Memory::CallbackService {
public:
    GrpcPeer(PeerId self, const std::vector<Peer>& peers, RegionRegistry& regions,
             SchedulerOptions options = {}, bool verbose = false);
    ~GrpcPeer() override;
    Status start();
    void shutdown();
    NodeStatistics statistics() const;
    void reset_statistics() { metrics_.reset(); }
    void client_completed(ErrorCode code, Deadline started) { metrics_.client(code, started); }
    Result<wire::Reply> call(PeerId owner, wire::Request request,
                             Deadline deadline = Clock::now() + request_timeout);
    using Completion = std::function<void(Result<wire::Reply>)>;
    void call_async(PeerId owner, wire::Request request, Completion complete,
                    Deadline deadline = Clock::now() + request_timeout);

protected:
    // Overridden by failure tests to delay/drop replies after real execution.
    virtual grpc::Status execute_request(grpc::CallbackServerContext*,
                                         const wire::Request*, wire::Reply*);

private:
    class Incoming;
    grpc::ServerUnaryReactor* Execute(grpc::CallbackServerContext*,
                                     const wire::Request*, wire::Reply*) override;
    Status execute(const wire::Request&, wire::Reply&);
    Status validate(const wire::Request&) const;
    void log_request(const wire::Request&, const wire::Reply* = nullptr,
                     const grpc::Status* = nullptr) const noexcept;
    void finish_incoming(grpc::ServerUnaryReactor*, const wire::Request&,
                         const wire::Reply&, const grpc::Status&);

    PeerId self_;
    const std::vector<Peer>& peers_;
    RegionRegistry& regions_;
    std::string membership_;
    std::vector<std::unique_ptr<wire::Memory::Stub>> stubs_;
    std::unique_ptr<grpc::Server> server_;
    PeerBudget sending_, receiving_;
    SchedulerOptions options_;
    bool verbose_;
    Metrics metrics_;
    MemoryWorker worker_;
};

}  // namespace dsm::detail
