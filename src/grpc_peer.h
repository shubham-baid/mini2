#pragma once

// Private transport implementation; no gRPC types appear in public headers.
#include "dsm/region.h"
#include "memory.grpc.pb.h"

#include <grpcpp/grpcpp.h>

namespace dsm::detail {

struct Peer {
    PeerId id;
    std::string host;
    std::uint16_t port;
};

PeerId owner_for(const std::string& name, const std::vector<Peer>& peers);

class GrpcPeer : public wire::Memory::Service {
public:
    GrpcPeer(PeerId self, const std::vector<Peer>& peers, RegionRegistry& regions);
    ~GrpcPeer() override;
    Status start();
    void shutdown();
    Result<wire::Reply> call(PeerId owner, wire::Request request);

protected:
    // Overridden by failure tests to delay/drop replies after real execution.
    grpc::Status Execute(grpc::ServerContext*, const wire::Request*, wire::Reply*) override;

private:
    Status execute(const wire::Request&, wire::Reply&);

    PeerId self_;
    const std::vector<Peer>& peers_;
    RegionRegistry& regions_;
    std::string membership_;
    std::vector<std::unique_ptr<wire::Memory::Stub>> stubs_;
    std::unique_ptr<grpc::Server> server_;
};

}  // namespace dsm::detail
