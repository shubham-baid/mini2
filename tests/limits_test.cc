#include "dsm/node.h"
#include "grpc_peer.h"
#include "test_support.h"

#include <atomic>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>

namespace {
using dsm::ErrorCode;
using namespace std::chrono_literals;
using Request = dsm::wire::Request;
using dsm::detail::Clock;
using dsm::detail::max_request_bytes;

class GatePeer final : public dsm::detail::GrpcPeer {
public:
    using GrpcPeer::GrpcPeer;
    ~GatePeer() override { resume(); shutdown(); }
    void pause(Request::Operation operation) {
        std::lock_guard<std::mutex> lock(mutex_);
        operation_ = operation;
        armed_ = true;
        entered_ = released_ = false;
    }
    void wait() {
        std::unique_lock<std::mutex> lock(mutex_);
        CHECK(changed_.wait_for(lock, 5s, [&] { return entered_; }));
    }
    void resume() {
        std::lock_guard<std::mutex> lock(mutex_);
        released_ = true;
        changed_.notify_all();
    }
    std::atomic<unsigned> increments{0};
protected:
    grpc::Status execute_request(grpc::CallbackServerContext* context,
                                 const Request* request, dsm::wire::Reply* reply) override {
        auto status = GrpcPeer::execute_request(context, request, reply);
        if (!status.ok() || reply->code() != 0) return status;
        if (request->operation() == Request::FETCH_ADD) ++increments;
        std::unique_lock<std::mutex> lock(mutex_);
        if (armed_ && request->operation() == operation_) {
            armed_ = false;
            entered_ = true;
            changed_.notify_all();
            changed_.wait(lock, [&] { return released_; });
        }
        return status;
    }
private:
    std::mutex mutex_;
    std::condition_variable changed_;
    Request::Operation operation_ = Request::GET;
    bool armed_ = false, entered_ = false, released_ = false;
};

struct Fixture {
    ConfigFiles files;
    std::vector<dsm::detail::Peer> members{
        {0, "127.0.0.1", static_cast<std::uint16_t>(files.port())},
        {1, "127.0.0.1", static_cast<std::uint16_t>(files.port())},
        {2, "127.0.0.1", static_cast<std::uint16_t>(files.port())}};
    dsm::RegionRegistry storage;
    GatePeer owner{2, members, storage, test_scheduler};
    std::unique_ptr<dsm::Node> client, other;
    std::string name;
    Fixture() {
        CHECK(owner.start().ok());
        std::string peers;
        for (const auto& peer : members)
            peers += "peer=" + std::to_string(peer.id) + "," + peer.host + "," +
                     std::to_string(peer.port) + "\n";
        auto a = dsm::Node::start_from_file(files.write("self=0\n" + peers));
        auto b = dsm::Node::start_from_file(files.write("self=1\n" + peers));
        CHECK(a.ok() && b.ok());
        client = std::move(a.value());
        other = std::move(b.value());
        for (unsigned i = 0; ; ++i) {
            name = "bounded" + std::to_string(i);
            if (dsm::detail::owner_for(name, members) == 2) break;
        }
        CHECK(client->create_region(name, 2 * max_request_bytes).ok());
    }
    dsm::Region region(dsm::Node& node) {
        auto opened = node.open_region(name);
        CHECK(opened.ok());
        return std::move(opened.value());
    }
    Request request(Request::Operation operation, unsigned sender = 0) {
        Request request;
        request.set_version(1);
        request.set_sender(sender);
        request.set_receiver(2);
        request.set_operation(operation);
        request.set_name(name);
        std::string membership;
        for (const auto& peer : members)
            membership += std::to_string(peer.id) + "," + peer.host + "," +
                          std::to_string(peer.port) + "\n";
        request.set_membership(membership);
        return request;
    }
    std::uint64_t value() { return storage.fetch_add(name, 0, 0).value(); }
};

struct RawReply { grpc::Status transport; dsm::wire::Reply reply; };
std::future<RawReply> raw_call(dsm::wire::Memory::Stub& stub, Request request) {
    struct Call {
        grpc::ClientContext context;
        Request request;
        dsm::wire::Reply reply;
        std::promise<RawReply> promise;
    };
    auto call = std::make_shared<Call>();
    call->request = std::move(request);
    call->context.set_deadline(std::chrono::system_clock::now() + 2s);
    auto future = call->promise.get_future();
    stub.async()->Execute(&call->context, &call->request, &call->reply,
        [call](grpc::Status status) {
            call->promise.set_value({std::move(status), std::move(call->reply)});
        });
    return future;
}

void reservation_accounting() {
    dsm::detail::PeerBudget budget;
    budget.add_peer(0);
    budget.add_peer(1);
    std::vector<dsm::detail::PeerBudget::Lease> held;
    for (unsigned i = 0; i < 64; ++i) {
        auto lease = budget.acquire(0, 1);
        CHECK(lease.ok());
        held.push_back(std::move(lease.value()));
    }
    CHECK(budget.acquire(0, 1).status().code() == ErrorCode::would_block);
    CHECK(budget.acquire(1, 1).ok());
    held.pop_back();
    CHECK(budget.acquire(0, 1).ok());
    held.clear();
    for (unsigned i = 0; i < 8; ++i) {
        auto lease = budget.acquire(0, max_request_bytes);
        CHECK(lease.ok());
        held.push_back(std::move(lease.value()));
    }
    CHECK(budget.acquire(0, 1).status().code() == ErrorCode::would_block);
    auto retained_buffer = held.front();
    held.clear();
    CHECK(budget.acquire(0, 8 * max_request_bytes).status().code() == ErrorCode::would_block);
    retained_buffer.reset();
    CHECK(budget.acquire(0, 8 * max_request_bytes).ok());
}

void sender_overload_and_expiry() {
    Fixture fixture;
    const auto region = fixture.region(*fixture.client);
    fixture.owner.pause(Request::GET);
    auto active = region.get_async(0, 1);
    fixture.owner.wait();
    std::vector<std::future<dsm::Result<std::uint64_t>>> queued;
    for (unsigned i = 0; i < 63; ++i) queued.push_back(region.fetch_add_async(0, 1));
    auto rejected = region.fetch_add_async(0, 1);
    CHECK(rejected.wait_for(0ms) == std::future_status::ready);
    CHECK(rejected.get().status().code() == ErrorCode::would_block);
    for (auto& future : queued) {
        CHECK(future.wait_for(4s) == std::future_status::ready);
        CHECK(future.get().status().code() == ErrorCode::deadline_exceeded);
    }
    CHECK(active.get().status().code() == ErrorCode::deadline_exceeded);
    CHECK(fixture.value() == 0 && fixture.owner.increments == 0);
    // Expired queued work releases capacity even while the active handler is held.
    std::future<dsm::Result<std::uint64_t>> recovery;
    const auto end = Clock::now() + 1s;
    for (;;) {
        recovery = region.fetch_add_async(0, 1);
        if (recovery.wait_for(10ms) == std::future_status::timeout) break;
        CHECK(recovery.get().status().code() == ErrorCode::would_block);
        CHECK(Clock::now() < end);
        std::this_thread::yield();
    }
    fixture.owner.resume();
    auto result = recovery.get();
    CHECK(result.ok() && result.value() == 0);
    CHECK(fixture.value() == 1 && fixture.owner.increments == 1);
}

void response_byte_limit() {
    Fixture fixture;
    const auto region = fixture.region(*fixture.client);
    fixture.owner.pause(Request::GET);
    std::vector<std::future<dsm::Result<dsm::Bytes>>> reads;
    reads.push_back(region.get_async(0, max_request_bytes));
    fixture.owner.wait();
    for (unsigned i = 1; i < 8; ++i) reads.push_back(region.get_async(0, max_request_bytes));
    auto rejected = region.get_async(0, 1);
    CHECK(rejected.wait_for(0ms) == std::future_status::ready);
    CHECK(rejected.get().status().code() == ErrorCode::would_block);
    CHECK(region.get_async(0, max_request_bytes + 1).get().status().code() == ErrorCode::resource_exhausted);
    CHECK(region.put_async(0, dsm::Bytes(max_request_bytes + 1)).get().code() == ErrorCode::resource_exhausted);
    fixture.owner.resume();
    for (auto& future : reads) {
        auto result = future.get();
        CHECK(result.ok() && result.value() == dsm::Bytes(max_request_bytes, 0));
    }
    CHECK(region.put(0, {3}).ok());
    CHECK(region.get(0, 1).value() == dsm::Bytes({3}));
}

void sender_put_bytes() {
    Fixture fixture;
    const auto region = fixture.region(*fixture.client);
    fixture.owner.pause(Request::PUT);
    std::vector<std::future<dsm::Status>> writes;
    writes.push_back(region.put_async(0, dsm::Bytes(max_request_bytes, 7)));
    fixture.owner.wait();
    for (unsigned i = 1; i < 8; ++i)
        writes.push_back(region.put_async(0, dsm::Bytes(max_request_bytes, 7)));
    auto rejected = region.put_async(0, {});
    CHECK(rejected.wait_for(0ms) == std::future_status::ready);
    CHECK(rejected.get().code() == ErrorCode::would_block);
    fixture.owner.resume();
    for (auto& future : writes) CHECK(future.get().ok());
    CHECK(region.get(0, max_request_bytes).value() == dsm::Bytes(max_request_bytes, 7));
}

void receiver_isolation_across_connections() {
    Fixture fixture;
    const auto region = fixture.region(*fixture.client);
    const auto other = fixture.region(*fixture.other);
    const auto endpoint = "127.0.0.1:" + std::to_string(fixture.members[2].port);
    auto first = dsm::wire::Memory::NewStub(grpc::CreateChannel(endpoint, grpc::InsecureChannelCredentials()));
    auto second = dsm::wire::Memory::NewStub(grpc::CreateChannel(endpoint, grpc::InsecureChannelCredentials()));
    fixture.owner.pause(Request::FETCH_ADD);
    auto active = region.fetch_add_async(0, 1);
    fixture.owner.wait();
    std::vector<std::future<RawReply>> pending;
    for (unsigned i = 0; i < 80; ++i) {
        auto request = fixture.request(Request::FETCH_ADD);
        request.set_increment(1);
        pending.push_back(raw_call(i % 2 ? *first : *second, std::move(request)));
    }
    unsigned rejects = 0;
    const auto end = Clock::now() + 1s;
    do {
        for (auto& future : pending) {
            if (future.valid() && future.wait_for(0ms) == std::future_status::ready) {
                auto result = future.get();
                CHECK(result.transport.ok());
                CHECK(result.reply.code() == static_cast<unsigned>(ErrorCode::would_block));
                ++rejects;
            }
        }
        std::this_thread::yield();
    } while (rejects < 17 && Clock::now() < end);
    CHECK(rejects == 17); // One running + 63 queued for source 0, across both stubs.
    CHECK(region.fetch_add_async(0, 1).get().status().code() == ErrorCode::would_block);
    auto separate_allowance = other.fetch_add_async(0, 1);
    CHECK(separate_allowance.wait_for(100ms) == std::future_status::timeout);
    fixture.owner.resume();
    CHECK(active.get().ok());
    for (auto& future : pending) if (future.valid()) {
        auto result = future.get();
        CHECK(result.transport.ok() && result.reply.code() == 0);
    }
    CHECK(separate_allowance.get().ok());
    CHECK(fixture.value() == 65 && fixture.owner.increments == 65);
}

void receiver_response_bytes() {
    Fixture fixture;
    const auto region = fixture.region(*fixture.client);
    auto stub = dsm::wire::Memory::NewStub(grpc::CreateChannel(
        "127.0.0.1:" + std::to_string(fixture.members[2].port),
        grpc::InsecureChannelCredentials()));
    fixture.owner.pause(Request::GET);
    auto active = region.get_async(0, max_request_bytes);
    fixture.owner.wait();
    std::vector<std::future<RawReply>> pending;
    for (unsigned i = 0; i < 8; ++i) {
        auto request = fixture.request(Request::GET);
        request.set_size(max_request_bytes);
        pending.push_back(raw_call(*stub, std::move(request)));
    }
    bool rejected = false;
    const auto end = Clock::now() + 1s;
    do {
        for (auto& future : pending) {
            if (future.valid() && future.wait_for(0ms) == std::future_status::ready) {
                auto result = future.get();
                CHECK(result.transport.ok());
                CHECK(result.reply.code() == static_cast<unsigned>(ErrorCode::would_block));
                CHECK(!rejected);
                rejected = true;
            }
        }
        std::this_thread::yield();
    } while (!rejected && Clock::now() < end);
    CHECK(rejected); // One running response + seven reserved responses = 8 MiB.
    auto oversized = fixture.request(Request::GET);
    oversized.set_size(max_request_bytes + 1);
    const auto invalid = raw_call(*stub, oversized).get();
    CHECK(invalid.transport.ok());
    CHECK(invalid.reply.code() == static_cast<unsigned>(ErrorCode::resource_exhausted));
    fixture.owner.resume();
    CHECK(active.get().ok());
    for (auto& future : pending) if (future.valid()) {
        const auto result = future.get();
        CHECK(result.transport.ok() && result.reply.code() == 0);
        CHECK(result.reply.data().size() == max_request_bytes);
    }
    CHECK(region.get(0, max_request_bytes).ok());
}

void local_deadlines_and_shutdown() {
    Fixture fixture;
    auto read = fixture.request(Request::FETCH_ADD, 2);
    read.set_increment(1);
    fixture.owner.pause(Request::FETCH_ADD);
    auto active_promise = std::make_shared<std::promise<dsm::Result<dsm::wire::Reply>>>();
    auto active = active_promise->get_future();
    fixture.owner.call_async(2, read, [active_promise](auto reply) {
        active_promise->set_value(std::move(reply));
    }, Clock::now() + 100ms);
    fixture.owner.wait();
    auto add = fixture.request(Request::FETCH_ADD, 2);
    add.set_increment(1);
    auto queued_promise = std::make_shared<std::promise<dsm::Result<dsm::wire::Reply>>>();
    auto queued = queued_promise->get_future();
    fixture.owner.call_async(2, add, [queued_promise](auto reply) {
        queued_promise->set_value(std::move(reply));
    }, Clock::now() + 100ms);
    auto stopping = std::async(std::launch::async, [&] { fixture.owner.shutdown(); });
    CHECK(stopping.wait_for(20ms) == std::future_status::timeout);
    CHECK(queued.wait_for(1s) == std::future_status::ready);
    CHECK(queued.get().status().code() == ErrorCode::deadline_exceeded);
    CHECK(active.wait_for(1s) == std::future_status::ready);
    const auto active_result = active.get();
    CHECK(active_result.status().code() == ErrorCode::deadline_exceeded);
    CHECK(active_result.status().message().find("unknown") != std::string::npos);
    CHECK(fixture.value() == 1);
    fixture.owner.resume();
    CHECK(stopping.wait_for(2s) == std::future_status::ready);
    stopping.get();
    CHECK(fixture.value() == 1 && fixture.owner.increments == 1);
    CHECK(fixture.owner.call(2, add).status().code() == ErrorCode::node_closed);
}
}  // namespace

int main(int argc, char** argv) {
    configure_test_scheduler(argc, argv);
    reservation_accounting();
    sender_overload_and_expiry();
    response_byte_limit();
    sender_put_bytes();
    receiver_isolation_across_connections();
    receiver_response_bytes();
    local_deadlines_and_shutdown();
    std::cout << "All per-peer overload, deadline, and cleanup tests passed\n";
}
