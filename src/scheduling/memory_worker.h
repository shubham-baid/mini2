#pragma once

#include "limits.h"
#include "fair_queue.h"

#include <condition_variable>
#include <functional>
#include <list>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

namespace dsm::detail {

enum class Scheduler { fifo, drr, scrr };
struct SchedulerOptions {
    Scheduler policy = Scheduler::fifo;
    std::uint64_t quantum = 8192;
    bool metrics = false;
};
class Metrics;

// One memory worker and one deadline watcher per owner; no per-request threads.
class MemoryWorker {
public:
    struct Task {
        std::uint64_t id = 0;
        std::uint32_t peer = 0;
        std::uint64_t bytes = 0;
        Deadline enqueued_at;
        Deadline deadline;
        std::function<void()> work;
        std::function<void(ErrorCode, bool)> expire;
        enum { queued, running, finished } phase = queued;
        bool notified = false;
    };
    using Ticket = std::shared_ptr<Task>;
    explicit MemoryWorker(SchedulerOptions options = {}, Metrics* metrics = nullptr);
    ~MemoryWorker();
    Result<Ticket> submit(std::uint32_t peer, std::uint64_t bytes,
                          std::function<void()> job, Deadline deadline = Deadline::max(),
                          std::function<void(ErrorCode, bool)> expire = {});
    void cancel(const Ticket& ticket);
    void stop(); // Reject new jobs, drain accepted jobs, and join the worker.

private:
    void run();
    void watch_deadlines();
    void erase_queued(const Ticket& ticket); // Queue lock held by caller.
    std::mutex mutex_;
    std::condition_variable changed_;
    std::list<Ticket> jobs_; // Common payload storage and FIFO arrival order.
    std::unordered_map<std::uint64_t, std::list<Ticket>::iterator> positions_;
    std::optional<FairQueue> fair_;
    std::uint64_t next_id_ = 1;
    Metrics* metrics_;
    Ticket running_;
    bool stopping_ = false;
    std::thread thread_;
    std::thread timer_;
};

}  // namespace dsm::detail
