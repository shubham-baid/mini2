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

// Run the real owner operation, then damage or delay exactly one reply.
// These controls exist only in this test executable.
class FaultPeer final : public dsm::detail::GrpcPeer {
public:
    using GrpcPeer::GrpcPeer;
    enum class Fault { unavailable, exhausted, bad_code, short_read, bad_size, delayed };

    ~FaultPeer() override {
        release();
        shutdown(); // Join handlers before destroying their test-only gate.
    }

    void arm(dsm::wire::Request::Operation operation, Fault fault) {
        std::lock_guard<std::mutex> lock(mutex_);
        operation_ = operation;
        fault_ = fault;
        armed_ = true;
        applied_ = released_ = false;
    }
    void wait_applied() {
        std::unique_lock<std::mutex> lock(mutex_);
        CHECK(changed_.wait_for(lock, 5s, [&] { return applied_; }));
    }
    void release() {
        std::lock_guard<std::mutex> lock(mutex_);
        released_ = true;
        changed_.notify_all();
    }
    std::atomic<unsigned> increments{0};

protected:
    grpc::Status execute_request(grpc::CallbackServerContext* context,
                                 const dsm::wire::Request* request,
                                 dsm::wire::Reply* reply) override {
        auto status = GrpcPeer::execute_request(context, request, reply);
        if (!status.ok() || reply->code() != 0) return status;
        if (request->operation() == dsm::wire::Request::FETCH_ADD) ++increments;
        std::unique_lock<std::mutex> lock(mutex_);
        if (!armed_ || request->operation() != operation_) return status;
        armed_ = false;
        applied_ = true;
        changed_.notify_all();
        switch (fault_) {
        case Fault::unavailable:
            return {grpc::StatusCode::UNAVAILABLE, "test: reply lost after execution"};
        case Fault::exhausted:
            return {grpc::StatusCode::RESOURCE_EXHAUSTED, "test: reply allocation failed"};
        case Fault::bad_code:
            reply->set_code(999);
            break;
        case Fault::short_read:
            reply->clear_data();
            break;
        case Fault::bad_size:
            reply->set_size(0);
            break;
        case Fault::delayed:
            changed_.wait(lock, [&] { return released_; });
            break;
        }
        return status;
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    dsm::wire::Request::Operation operation_ = dsm::wire::Request::UNSPECIFIED;
    Fault fault_ = Fault::unavailable;
    bool armed_ = false, applied_ = false, released_ = false;
};

struct Pair {
    ConfigFiles files;
    std::vector<dsm::detail::Peer> members{
        {0, "127.0.0.1", static_cast<std::uint16_t>(files.port())},
        {1, "127.0.0.1", static_cast<std::uint16_t>(files.port())}};
    dsm::RegionRegistry regions;
    FaultPeer owner{1, members, regions, test_scheduler};
    std::unique_ptr<dsm::Node> client;

    Pair() {
        CHECK(dsm::detail::owner_for("counter", members) == 1);
        CHECK(owner.start().ok());
        std::string config = "self=0\n";
        for (const auto& peer : members)
            config += "peer=" + std::to_string(peer.id) + "," + peer.host + "," +
                      std::to_string(peer.port) + "\n";
        auto started = dsm::Node::start_from_file(files.write(config));
        CHECK(started.ok());
        client = std::move(started.value());
    }
    dsm::Region counter() {
        auto created = client->create_region("counter", 16);
        CHECK(created.ok());
        return std::move(created.value());
    }
    std::uint64_t value() {
        auto result = regions.fetch_add("counter", 0, 0);
        CHECK(result.ok());
        return result.value();
    }
};

void lost_and_invalid_replies() {
    Pair pair;
    using Request = dsm::wire::Request;
    using Fault = FaultPeer::Fault;

    // A failed CREATE reply must not be mistaken for a rolled-back create.
    pair.owner.arm(Request::CREATE, Fault::bad_size);
    auto created = pair.client->create_region("counter", 16);
    CHECK(created.status().code() == ErrorCode::transport_error);
    CHECK(created.status().message().find("unknown") != std::string::npos);
    auto opened = pair.client->open_region("counter");
    CHECK(opened.ok());
    const auto region = opened.value();
    CHECK(pair.client->create_region("counter", 16).status().code() == ErrorCode::already_exists);

    pair.owner.arm(Request::PUT, Fault::unavailable);
    const auto put = region.put(8, {7, 8});
    CHECK(put.code() == ErrorCode::peer_unavailable);
    CHECK(put.message().find("may have applied") != std::string::npos);
    const auto bytes = pair.regions.get("counter", 8, 2);
    CHECK(bytes.ok() && bytes.value() == dsm::Bytes({7, 8}));

    unsigned expected = 0;
    for (auto fault : {Fault::unavailable, Fault::exhausted, Fault::bad_code}) {
        pair.owner.arm(Request::FETCH_ADD, fault);
        auto result = region.fetch_add(0, 1);
        const auto code = fault == Fault::unavailable ? ErrorCode::peer_unavailable :
            fault == Fault::exhausted ? ErrorCode::resource_exhausted : ErrorCode::transport_error;
        CHECK(result.status().code() == code);
        CHECK(result.status().message().find("unknown") != std::string::npos);
        CHECK(pair.value() == ++expected);
        CHECK(pair.owner.increments == expected); // No automatic replay.
    }
    pair.owner.arm(Request::GET, Fault::short_read);
    CHECK(region.get(0, 8).status().code() == ErrorCode::transport_error);
    pair.owner.arm(Request::GET, Fault::unavailable);
    const auto read = region.get(0, 8);
    CHECK(read.status().code() == ErrorCode::peer_unavailable);
    CHECK(read.status().message().find("mutation") == std::string::npos);
    pair.owner.arm(Request::OPEN, Fault::bad_size);
    CHECK(pair.client->open_region("counter").status().code() == ErrorCode::transport_error);
    CHECK(region.get(0, 8).ok()); // One failed response does not poison later calls.
}

void deadline_after_mutation() {
    Pair pair;
    const auto region = pair.counter();
    pair.owner.arm(dsm::wire::Request::FETCH_ADD, FaultPeer::Fault::delayed);
    const auto begin = std::chrono::steady_clock::now();
    auto pending = region.fetch_add_async(0, 1);
    pair.owner.wait_applied();
    CHECK(pair.value() == 1);
    CHECK(pending.wait_for(4s) == std::future_status::ready);
    const auto result = pending.get();
    CHECK(result.status().code() == ErrorCode::deadline_exceeded);
    CHECK(result.status().message().find("may have applied") != std::string::npos);
    CHECK(std::chrono::steady_clock::now() - begin < 5s);
    CHECK(pair.owner.increments == 1);
    pair.owner.release();
    CHECK(pair.value() == 1); // Cancellation never rolls back an applied increment.
}

void client_closes_with_call_active() {
    Pair pair;
    const auto region = pair.counter();
    pair.owner.arm(dsm::wire::Request::FETCH_ADD, FaultPeer::Fault::delayed);
    auto pending = region.fetch_add_async(0, 1);
    pair.owner.wait_applied();
    const auto client_port = pair.members[0].port;
    pair.client.reset();
    // The pending call still holds internal state, but new work is closed.
    CHECK(region.get(0, 1).status().code() == ErrorCode::node_closed);
    CHECK(region.put(0, {0}).code() == ErrorCode::node_closed);
    CHECK(region.fetch_add(0, 1).status().code() == ErrorCode::node_closed);
    // Its listener is already released, rather than waiting for pending.get().
    auto replacement = dsm::Node::start_from_file(pair.files.write(
        "self=0\npeer=0,127.0.0.1," + std::to_string(client_port) + "\n"));
    CHECK(replacement.ok());
    pair.owner.release();
    CHECK(pending.wait_for(4s) == std::future_status::ready);
    const auto result = pending.get();
    CHECK(result.ok() && result.value() == 0);
    CHECK(pair.value() == 1 && pair.owner.increments == 1);
    CHECK(region.get(0, 1).status().code() == ErrorCode::node_closed);
}

void owner_shuts_down_with_call_active(bool expire_grace) {
    Pair pair;
    const auto region = pair.counter();
    pair.owner.arm(dsm::wire::Request::FETCH_ADD, FaultPeer::Fault::delayed);
    auto pending = region.fetch_add_async(0, 1);
    pair.owner.wait_applied();
    auto stopping = std::async(std::launch::async, [&] { pair.owner.shutdown(); });
    CHECK(stopping.wait_for(50ms) == std::future_status::timeout);
    // Observe admission closing while the original handler is still alive.
    const auto end = std::chrono::steady_clock::now() + 2s;
    bool refused = false;
    do {
        auto opened = pair.client->open_region("counter");
        if (!opened.ok()) {
            CHECK(opened.status().code() == ErrorCode::peer_unavailable ||
                  opened.status().code() == ErrorCode::deadline_exceeded);
            refused = true;
            break;
        }
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < end);
    CHECK(refused);
    CHECK(stopping.wait_for(0ms) == std::future_status::timeout);
    if (expire_grace) {
        // A canceled RPC may still have a running handler. Shutdown must join
        // it before destroying storage, even after the grace period expires.
        CHECK(pending.wait_for(4s) == std::future_status::ready);
        CHECK(stopping.wait_for(200ms) == std::future_status::timeout);
    }
    pair.owner.release();
    CHECK(stopping.wait_for(4s) == std::future_status::ready);
    stopping.get();
    CHECK(pending.wait_for(4s) == std::future_status::ready);
    const auto result = pending.get();
    if (expire_grace) {
        CHECK(result.status().code() == ErrorCode::deadline_exceeded ||
              result.status().code() == ErrorCode::peer_unavailable ||
              result.status().code() == ErrorCode::transport_error);
    } else {
        CHECK(result.ok() && result.value() == 0);
    }
    CHECK(pair.value() == 1 && pair.owner.increments == 1);
    CHECK(!pair.client->open_region("counter").ok());
    pair.owner.shutdown(); // Safe to call again during destruction.
}

void async_submission_does_not_wait() {
    Pair pair;
    const auto region = pair.counter();
    pair.owner.arm(dsm::wire::Request::FETCH_ADD, FaultPeer::Fault::delayed);
    auto first = region.fetch_add_async(0, 1);
    pair.owner.wait_applied();
    CHECK(first.wait_for(0ms) == std::future_status::timeout);
    std::vector<std::future<dsm::Result<std::uint64_t>>> more;
    for (unsigned i = 0; i < 16; ++i) more.push_back(region.fetch_add_async(0, 1));
    // A remote owner's blocked memory worker does not block this node's worker.
    CHECK(pair.client->create_region("shared.data", 8).ok());
    CHECK(first.wait_for(0ms) == std::future_status::timeout);
    pair.owner.release();
    CHECK(first.get().value() == 0);
    std::vector<std::uint64_t> values;
    for (auto& future : more) {
        auto result = future.get();
        CHECK(result.ok());
        values.push_back(result.value());
    }
    std::sort(values.begin(), values.end());
    for (unsigned i = 0; i < values.size(); ++i) CHECK(values[i] == i + 1);
    CHECK(pair.value() == 17);

    pair.owner.arm(dsm::wire::Request::FETCH_ADD, FaultPeer::Fault::unavailable);
    CHECK(region.fetch_add_async(0, 1).get().status().code() == ErrorCode::peer_unavailable);
    CHECK(pair.value() == 18);

    pair.owner.arm(dsm::wire::Request::FETCH_ADD, FaultPeer::Fault::delayed);
    {
        auto discarded = region.fetch_add_async(0, 1);
        pair.owner.wait_applied();
        CHECK(discarded.wait_for(0ms) == std::future_status::timeout);
    } // Dropping a future neither waits for nor cancels its request.
    pair.owner.release();
    CHECK(pair.value() == 19);
}
}  // namespace

int main(int argc, char** argv) {
    configure_test_scheduler(argc, argv);
    lost_and_invalid_replies();
    deadline_after_mutation();
    client_closes_with_call_active();
    owner_shuts_down_with_call_active(false);
    owner_shuts_down_with_call_active(true);
    async_submission_does_not_wait();
    std::cout << "All failure-handling tests passed\n";
}
