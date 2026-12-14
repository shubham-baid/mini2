#include "dsm/node.h"
#include "scheduling/memory_worker.h"
#include "test_support.h"

#include <condition_variable>
#include <future>
#include <limits>
#include <mutex>
#include <numeric>
#include <thread>

namespace {
using dsm::ErrorCode;
using namespace std::chrono_literals;

void fifo_execution() {
    dsm::detail::MemoryWorker worker;
    std::mutex mutex;
    std::condition_variable changed;
    bool started = false, release = false;
    std::vector<unsigned> trace;
    std::thread::id memory_thread;
    CHECK(worker.submit(0, 1, [&] {
        std::unique_lock<std::mutex> lock(mutex);
        memory_thread = std::this_thread::get_id();
        started = true;
        changed.notify_one();
        changed.wait(lock, [&] { return release; });
    }).ok());
    {
        std::unique_lock<std::mutex> lock(mutex);
        CHECK(changed.wait_for(lock, 5s, [&] { return started; }));
    }
    for (unsigned i = 0; i < 100; ++i) {
        CHECK(worker.submit(0, 1, [&, i] {
            CHECK(std::this_thread::get_id() == memory_thread);
            trace.push_back(i);
        }).ok());
    }
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
        changed.notify_one();
    }
    worker.stop(); // Drains queued work, including jobs not yet started.
    std::vector<unsigned> expected(100);
    std::iota(expected.begin(), expected.end(), 0);
    CHECK(trace == expected);
    CHECK(memory_thread != std::this_thread::get_id());
    CHECK(worker.submit(0, 1, [] {}).status().code() == ErrorCode::node_closed);
}

void exercise(const dsm::Region& region, const dsm::Region& other) {
    // An lvalue is copied at submission; caller changes cannot alter the write.
    dsm::Bytes input{1, 2, 3, 4};
    auto written = region.put_async(8, input);
    std::fill(input.begin(), input.end(), 255);
    CHECK(written.get().ok());
    CHECK(other.get(8, 4).value() == dsm::Bytes({1, 2, 3, 4}));
    // A moved buffer can leave scope before the future is consumed.
    std::future<dsm::Status> moved;
    {
        dsm::Bytes temporary{5, 6, 7};
        moved = region.put_async(12, std::move(temporary));
    }
    CHECK(moved.get().ok());
    CHECK(other.get_async(12, 3).get().value() == dsm::Bytes({5, 6, 7}));

    CHECK(region.put(0, dsm::Bytes(8, 0)).ok());
    std::vector<std::future<dsm::Result<std::uint64_t>>> pending;
    for (unsigned i = 0; i < 32; ++i)
        pending.push_back(region.fetch_add_async(0, 1));
    std::vector<std::uint64_t> previous;
    for (auto& future : pending) {
        auto result = future.get();
        CHECK(result.ok());
        previous.push_back(result.value());
    }
    std::sort(previous.begin(), previous.end());
    for (unsigned i = 0; i < previous.size(); ++i) CHECK(previous[i] == i);
    CHECK(other.fetch_add(0, 0).value() == 32);
    CHECK(region.get_async(0, 8).get().value() == region.get(0, 8).value());

    // Validation errors are ready futures, including overflowing ranges.
    auto bad_put = region.put_async(region.size(), {1});
    CHECK(bad_put.wait_for(0s) == std::future_status::ready);
    CHECK(bad_put.get().code() == region.put(region.size(), {1}).code());
    auto bad_get = region.get_async(std::numeric_limits<std::size_t>::max(), 2);
    CHECK(bad_get.wait_for(0s) == std::future_status::ready);
    CHECK(bad_get.get().status().code() == ErrorCode::out_of_bounds);
    auto bad_add = region.fetch_add_async(1, 1);
    CHECK(bad_add.wait_for(0s) == std::future_status::ready);
    CHECK(bad_add.get().status().code() == region.fetch_add(1, 1).status().code());
    CHECK(region.put_async(region.size(), {}).get().ok());
    CHECK(region.get_async(region.size(), 0).get().value().empty());
}

void local_and_remote() {
    ConfigFiles files;
    const auto members = files.member(0) + files.member(1);
    auto first = dsm::Node::start_from_file(files.write("self=0\n" + members));
    auto second = dsm::Node::start_from_file(files.write("self=1\n" + members));
    CHECK(first.ok() && second.ok());
    // Each node exercises both its own owner queue and the remote owner queue.
    for (const std::string name : {"shared.data", "counter"}) {
        auto created = first.value()->create_region(name, 32);
        auto opened = second.value()->open_region(name);
        CHECK(created.ok() && opened.ok());
        exercise(created.value(), opened.value());
        exercise(opened.value(), created.value());
    }
    auto handle = first.value()->open_region("counter");
    CHECK(handle.ok());
    first.value().reset();
    auto closed = handle.value().get_async(0, 1);
    CHECK(closed.wait_for(0s) == std::future_status::ready);
    CHECK(closed.get().status().code() == ErrorCode::node_closed);
    CHECK(handle.value().put_async(0, {}).get().code() == ErrorCode::node_closed);
    CHECK(handle.value().fetch_add_async(0, 1).get().status().code() == ErrorCode::node_closed);
}
}  // namespace

int main(int argc, char** argv) {
    configure_test_scheduler(argc, argv);
    fifo_execution();
    local_and_remote();
    std::cout << "All async API and FIFO tests passed\n";
}
