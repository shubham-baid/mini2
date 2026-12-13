#include <iostream>
#include <memory>
#include <string>

#include <grpcpp/grpcpp.h>
#include "test.grpc.pb.h"

int main() {
    const std::string server_address = "192.168.10.3:50052";

    auto channel = grpc::CreateChannel(
        server_address,
        grpc::InsecureChannelCredentials()
    );

    std::unique_ptr<networktest::NetworkTest::Stub> stub =
        networktest::NetworkTest::NewStub(channel);

    networktest::PingRequest request;
    request.set_message("Hello from the client PC");

    networktest::PingReply reply;
    grpc::ClientContext context;

    grpc::Status status =
        stub->Ping(&context, request, &reply);

    if (status.ok()) {
        std::cout << "Server replied: "
                  << reply.message()
                  << std::endl;
    } else {
        std::cout << "RPC failed: "
                  << status.error_message()
                  << std::endl;
    }

    return 0;
}