#include "dsm/node.h"
#include "test_support.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <limits>
#include <thread>
#include <utility>

namespace {

using dsm::ErrorCode;

void config_validation(ConfigFiles& files) {
    const std::string peer = "peer=0,127.0.0.1,50051\n";
    const std::vector<std::string> invalid = {
        "", "# only a comment\n", "self=0\n", peer,
        "self=0\nself=0\n" + peer,
        "self=-1\n" + peer, "self=+0\n" + peer,
        "self=4294967296\n" + peer,
        "self=2\n" + peer, "self=0x\n" + peer,
        "self=0\n" + peer + peer,
        "self=0\n" + peer + "peer=1,127.0.0.1,50051\n",
        "self=0\npeer=-1,host,50051\n",
        "self=0\npeer=4294967296,host,50051\n",
        "self=0\npeer=0,host,0\n",
        "self=0\npeer=0,host,65536\n",
        "self=0\npeer=0,host,4294967296\n",
        "self=0\npeer=0,host,50051x\n",
        "self=0\npeer=0,,50051\n",
        "self=0\npeer=0,two hosts,50051\n",
        "self=0\npeer=0,host\n",
        "self=0\npeer=0,host,50051,extra\n",
        "self=0\n" + peer + "unknown=1\n",
        "self=0\n" + peer + "malformed\n",
    };
    for (const auto& content : invalid) {
        const auto result = dsm::Node::start_from_file(files.write(content));
        CHECK(!result.ok());
        CHECK(result.status().code() == ErrorCode::invalid_argument);
    }
    for (const std::string settings : {
            "metrics=1\n", "metrics=TRUE\n", "metrics=\n", "metrics=true\nmetrics=false\n",
            "scheduler=unknown\n", "scheduler=DRR\n", "scheduler=\n",
            "scheduler=fifo\nscheduler=drr\n", "drr_quantum=8192\n",
            "scheduler=scrr\ndrr_quantum=8192\n", "scheduler=fifo\ndrr_quantum=1\n",
            "scheduler=drr\ndrr_quantum=0\n", "scheduler=drr\ndrr_quantum=-1\n",
            "scheduler=drr\ndrr_quantum=1048577\n", "scheduler=drr\ndrr_quantum=4x\n",
            "scheduler=drr\ndrr_quantum=4294967296\n",
            "scheduler=drr\ndrr_quantum=1\ndrr_quantum=2\n"}) {
        const auto result = dsm::Node::start_from_file(files.write("self=0\n" + peer + settings));
        CHECK(result.status().code() == ErrorCode::invalid_argument);
    }
    for (const std::string settings : {"metrics=true\n", "metrics=false\n", "scheduler=fifo\n", "scheduler=scrr\n",
            "scheduler=drr\n", "drr_quantum=1\nscheduler=drr\n",
            "scheduler = drr\ndrr_quantum = 1048576 # upper boundary\n"}) {
        auto node = dsm::Node::start_from_file(files.write(files.single() + settings));
        CHECK(node.ok());
        auto created = node.value()->create_region("configured", 8);
        CHECK(created.ok() && created.value().fetch_add(0, 1).value() == 0);
    }
    const auto missing = dsm::Node::start_from_file((files.directory / "missing").string());
    CHECK(missing.status().code() == ErrorCode::io_error);

    const auto valid = dsm::Node::start_from_file(files.write(
        " # comment\r\n peer = 0, 127.0.0.1, " + std::to_string(files.port()) +
        " # endpoint\r\n\tself = 0\r\n"));
    CHECK(valid.ok());
    CHECK(valid.value()->self_id() == 0);
    CHECK(valid.value()->peer_count() == 1);
    const auto maximum = dsm::Node::start_from_file(files.write(files.single(4294967295U)));
    CHECK(maximum.ok());
    CHECK(maximum.value()->self_id() == std::numeric_limits<dsm::PeerId>::max());

    const auto bad_line = dsm::Node::start_from_file(files.write("# first line\nbad\n"));
    CHECK(bad_line.status().message().find("line 2") != std::string::npos);
}

void deterministic_owners(ConfigFiles& files) {
    const auto a = files.member(2), b = files.member(17), c = files.member(99);
    auto first = dsm::Node::start_from_file(files.write(
        "self=2\n" + c + a + b));
    auto second = dsm::Node::start_from_file(files.write(
        b + c + "self=17\nscheduler=drr\ndrr_quantum=1024\n" + a));
    auto third = dsm::Node::start_from_file(files.write(
        "self=99\nscheduler=scrr\n" + a + b + c));
    CHECK(first.ok() && second.ok() && third.ok());
    CHECK(first.value()->peer_count() == 3);

    // Fixed expected results pin the hash, sorting, and unsigned byte handling;
    // merely comparing peers could allow the same incorrect hash on all peers.
    const std::vector<std::pair<std::string, dsm::PeerId>> expected = {
        {"counter", 17}, {"shared.data", 99}, {"alpha", 2},
        {"beta", 99}, {"orders", 17}, {"\xc3\xa9", 17},
    };
    for (const auto& item : expected) {
        CHECK(first.value()->owner_of(item.first).value() == item.second);
        CHECK(second.value()->owner_of(item.first).value() == item.second);
        CHECK(third.value()->owner_of(item.first).value() == item.second);
    }
    CHECK(first.value()->owner_of("").status().code() == ErrorCode::invalid_argument);
    CHECK(first.value()->open_region("counter").status().code() == ErrorCode::not_found);
    CHECK(first.value()->create_region("counter", 8).ok());
    CHECK(second.value()->create_region("counter", 8).status().code() == ErrorCode::already_exists);
    CHECK(first.value()->open_region("counter").ok());
    CHECK(first.value()->create_region("alpha", 8).ok());
}

void region_handles(ConfigFiles& files) {
    const auto config = files.write(files.single());
    auto started = dsm::Node::start_from_file(config);
    CHECK(started.ok());
    auto node = std::move(started.value());
    CHECK(node->create_region("", 8).status().code() == ErrorCode::invalid_argument);
    CHECK(node->create_region("empty", 0).status().code() == ErrorCode::invalid_argument);
    CHECK(node->create_region("huge", 64 * 1024 * 1024 + 1).status().code()
          == ErrorCode::resource_exhausted);
    CHECK(node->open_region("missing").status().code() == ErrorCode::not_found);
    auto created = node->create_region("counter", 8);
    CHECK(created.ok());
    auto region = std::move(created.value());
    CHECK(region.name() == "counter" && region.size() == 8 && region.owner() == 0);
    CHECK(region.get(0, 8).value() == dsm::Bytes(8, 0));
    CHECK(region.put(0, {42, 0, 0, 0, 0, 0, 0, 0}).ok());
    CHECK(node->create_region("counter", 8).status().code() == ErrorCode::already_exists);
    auto opened = node->open_region("counter");
    CHECK(opened.ok());
    CHECK(opened.value().get(0, 8).value() == region.get(0, 8).value());
    CHECK(opened.value().fetch_add(0, 1).value() == 42);
    CHECK(region.fetch_add(0, 0).value() == 43);
    CHECK(region.put(8, {1}).code() == ErrorCode::out_of_bounds);
    CHECK(region.fetch_add(1, 1).status().code() == ErrorCode::out_of_bounds);

    // Handles share registry locking and remain usable across copies/threads.
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < 4; ++t) {
        threads.emplace_back([region] {
            for (unsigned i = 0; i < 500; ++i) CHECK(region.fetch_add(0, 1).ok());
        });
    }
    for (auto& thread : threads) thread.join();
    CHECK(region.fetch_add(0, 0).value() == 2043);

    // Independent Nodes do not accidentally share a process-global registry.
    CHECK(dsm::Node::start_from_file(config).status().code() == ErrorCode::io_error);
    auto other = dsm::Node::start_from_file(files.write(files.single()));
    CHECK(other.ok());
    CHECK(other.value()->open_region("counter").status().code() == ErrorCode::not_found);
    CHECK(other.value()->create_region("counter", 8).ok());
    node.reset();
    CHECK(region.put(0, {}).code() == ErrorCode::node_closed);
    CHECK(region.get(0, 8).status().code() == ErrorCode::node_closed);
    CHECK(opened.value().fetch_add(0, 1).status().code() == ErrorCode::node_closed);
    CHECK(other.value()->open_region("counter").value().fetch_add(0, 0).value() == 0);
}

void mismatched_membership(ConfigFiles& files) {
    const auto a = files.member(0), b = files.member(1);
    auto first = dsm::Node::start_from_file(files.write("self=0\n" + a + b));
    auto second = dsm::Node::start_from_file(files.write("self=1\n" + b));
    CHECK(first.ok() && second.ok());
    CHECK(first.value()->owner_of("counter").value() == 1);
    CHECK(first.value()->create_region("counter", 8).status().code()
          == ErrorCode::configuration_mismatch);
    CHECK(second.value()->open_region("counter").status().code() == ErrorCode::not_found);
}

void protocol_validation(ConfigFiles& files) {
    const int port = files.port();
    const auto membership = "0,127.0.0.1," + std::to_string(port) + "\n" +
        "1,127.0.0.1," + std::to_string(files.port()) + "\n";
    const auto split = membership.find('\n') + 1;
    auto node = dsm::Node::start_from_file(files.write("self=0\npeer=" +
        membership.substr(0, split) + "peer=" + membership.substr(split)));
    CHECK(node.ok());
    auto stub = dsm::wire::Memory::NewStub(grpc::CreateChannel(
        "127.0.0.1:" + std::to_string(port), grpc::InsecureChannelCredentials()));
    dsm::wire::Request request;
    request.set_version(1);
    request.set_membership(membership);
    request.set_sender(0);
    request.set_receiver(0);
    request.set_name("shared.data");
    request.set_operation(dsm::wire::Request::CREATE);
    request.set_size(8);
    auto execute = [&] {
        grpc::ClientContext context;
        context.set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(2));
        dsm::wire::Reply reply;
        CHECK(stub->Execute(&context, request, &reply).ok());
        return static_cast<ErrorCode>(reply.code());
    };
    request.set_version(99);
    CHECK(execute() == ErrorCode::configuration_mismatch);
    request.set_version(1);
    request.set_membership("different");
    CHECK(execute() == ErrorCode::configuration_mismatch);
    request.set_membership(membership);
    request.set_sender(99);
    CHECK(execute() == ErrorCode::configuration_mismatch);
    request.set_sender(0);
    request.set_receiver(1);
    CHECK(execute() == ErrorCode::configuration_mismatch);
    request.set_receiver(0);
    request.set_name("counter"); // Actually owned by peer 1.
    CHECK(execute() == ErrorCode::configuration_mismatch);
    request.set_name("");
    CHECK(execute() == ErrorCode::invalid_argument);
    request.set_name("shared.data");
    request.set_operation(dsm::wire::Request::UNSPECIFIED);
    CHECK(execute() == ErrorCode::invalid_argument);
    CHECK(node.value()->open_region("shared.data").status().code() == ErrorCode::not_found);
    request.set_operation(dsm::wire::Request::CREATE);
    CHECK(execute() == ErrorCode::ok);
    request.set_operation(dsm::wire::Request::GET);
    request.set_offset(std::numeric_limits<std::uint64_t>::max());
    request.set_size(8);
    CHECK(execute() == ErrorCode::out_of_bounds);
}

}  // namespace

int main() {
    ConfigFiles files;
    config_validation(files);
    deterministic_owners(files);
    region_handles(files);
    mismatched_membership(files);
    protocol_validation(files);
    std::cout << "All node/config/handle tests passed\n";
}
