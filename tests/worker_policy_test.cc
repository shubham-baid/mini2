#include "scheduling/memory_worker.h"
#include "test_support.h"

#include <atomic>
#include <future>

namespace {
using namespace std::chrono_literals;
using dsm::detail::MemoryWorker;
using dsm::detail::Scheduler;
using dsm::detail::SchedulerOptions;

struct PausedWorker {
    std::promise<void> entered, release;
    std::shared_future<void> gate = release.get_future().share();
    MemoryWorker worker;
    bool released = false;
    explicit PausedWorker(SchedulerOptions options) : worker(options) {
        auto started = entered.get_future();
        CHECK(worker.submit(99, 1, [this] { entered.set_value(); gate.wait(); }).ok());
        CHECK(started.wait_for(2s) == std::future_status::ready);
    }
    void resume() { if (!released) { released = true; release.set_value(); } }
    void finish() { resume(); worker.stop(); }
    ~PausedWorker() { finish(); }
};

void dispatch_order(SchedulerOptions options) {
    PausedWorker paused(options);
    dsm::RegionRegistry storage;
    CHECK(storage.create("bytes", 36).ok());
    std::vector<unsigned> order;
    for (unsigned i = 0; i < 4; ++i)
        CHECK(paused.worker.submit(0, 8192, [&, i] {
            CHECK(storage.put("bytes", i, {static_cast<std::uint8_t>(10 + i)}).ok());
            order.push_back(i);
        }).ok());
    for (unsigned i = 0; i < 32; ++i)
        CHECK(paused.worker.submit(1, 1024, [&, i] {
            CHECK(storage.put("bytes", 4 + i, {static_cast<std::uint8_t>(100 + i)}).ok());
            order.push_back(100 + i);
        }).ok());
    paused.finish();
    CHECK(order.size() == 36);
    const auto snapshot = storage.get("bytes", 0, 36);
    CHECK(snapshot.ok());
    for (unsigned i = 0; i < 4; ++i) CHECK(snapshot.value()[i] == 10 + i);
    for (unsigned i = 0; i < 32; ++i) CHECK(snapshot.value()[4 + i] == 100 + i);
    std::vector<unsigned> prefix;
    if (options.policy == Scheduler::fifo) prefix = {0,1,2,3,100,101};
    else if (options.policy == Scheduler::scrr)
        prefix = {0,100,1,101,2,102,103,104,105,106,107,108,3};
    else if (options.quantum == 1024) prefix = {100,101,102,103,104,105,106,0,107};
    else prefix = {0,100,101,102,103,104,105,106,107,1};
    CHECK(std::equal(prefix.begin(), prefix.end(), order.begin()));
}

void canceled_work_is_not_executed(SchedulerOptions options) {
    PausedWorker paused(options);
    std::atomic<unsigned> mutations{0}, completed_errors{0};
    auto canceled = paused.worker.submit(0, 8192, [&] { ++mutations; },
        dsm::detail::Deadline::max(), [&](auto code, bool running) {
            CHECK(code == dsm::ErrorCode::deadline_exceeded && !running);
            ++completed_errors;
        });
    CHECK(canceled.ok());
    paused.worker.cancel(canceled.value());
    std::promise<void> expired;
    auto expiry = expired.get_future();
    CHECK(paused.worker.submit(1, 1024, [&] { ++mutations; },
        dsm::detail::Clock::now() + 30ms, [&](auto code, bool running) {
            CHECK(code == dsm::ErrorCode::deadline_exceeded && !running);
            ++completed_errors;
            expired.set_value();
        }).ok());
    CHECK(expiry.wait_for(1s) == std::future_status::ready);
    CHECK(mutations == 0 && completed_errors == 2);
    // Reuse both peer queues after cancellation/expiry, then drain at shutdown.
    CHECK(paused.worker.submit(0, 1, [&] { ++mutations; }).ok());
    CHECK(paused.worker.submit(1, 1, [&] { ++mutations; }).ok());
    paused.finish();
    CHECK(mutations == 2 && completed_errors == 2);
    paused.worker.cancel(canceled.value()); // A stale ticket cannot affect newer work.
    CHECK(paused.worker.submit(0, 1, [] {}).status().code() == dsm::ErrorCode::node_closed);
}
}  // namespace

int main() {
    for (const auto options : {SchedulerOptions{Scheduler::fifo, 8192},
            SchedulerOptions{Scheduler::drr, 8192}, SchedulerOptions{Scheduler::drr, 1024},
            SchedulerOptions{Scheduler::scrr, 8192}}) {
        dispatch_order(options);
        canceled_work_is_not_executed(options);
    }
    std::cout << "All worker policies dispatch correctly, preserve data, and skip canceled work\n";
}
