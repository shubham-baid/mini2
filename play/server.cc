#include <iostream>
#include <memory>
#include <string>

#include <grpcpp/grpcpp.h>
#include "test.grpc.pb.h"

class NetworkTestService final
    : public networktest::NetworkTest::Service {
public:
    grpc::Status Ping(
        grpc::ServerContext* context,
        const networktest::PingRequest* request,
        networktest::PingReply* reply
    ) override {
        std::cout << "Received: "
                  << request->message()
                  << std::endl;

        reply->set_message("gRPC connection is working");

        return grpc::Status::OK;
    }
};

int main() {
    const std::string server_address = "0.0.0.0:50051";

    NetworkTestService service;

    grpc::ServerBuilder builder;

    builder.AddListeningPort(
        server_address,
        grpc::InsecureServerCredentials()
    );

    builder.RegisterService(&service);

    std::unique_ptr<grpc::Server> server(
        builder.BuildAndStart()
    );

    std::cout << "Server listening on "
              << server_address
              << std::endl;

    server->Wait();

    return 0;
}