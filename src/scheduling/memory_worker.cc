#include "memory_worker.h"
#include "../metrics.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace dsm::detail {

MemoryWorker::MemoryWorker(SchedulerOptions options, Metrics* metrics) : metrics_(metrics) {
    if (options.policy != Scheduler::fifo)
        fair_.emplace(options.policy == Scheduler::drr ? FairPolicy::drr : FairPolicy::scrr_basic,
                      options.quantum);
    thread_ = std::thread([this] { run(); });
    try {
        timer_ = std::thread([this] { watch_deadlines(); });
    } catch (...) {
        stop();
        throw;
    }
}
MemoryWorker::~MemoryWorker() { stop(); }

Result<MemoryWorker::Ticket> MemoryWorker::submit(
    std::uint32_t peer, std::uint64_t bytes, std::function<void()> job, Deadline deadline,
    std::function<void(ErrorCode, bool)> expire) {
    bytes = std::max<std::uint64_t>(1, bytes);
    if (bytes > max_request_bytes)
        return Status{ErrorCode::resource_exhausted, "request cost exceeds 1 MiB"};
    auto ticket = std::make_shared<Task>();
    ticket->deadline = deadline;
    ticket->work = std::move(job);
    ticket->expire = std::move(expire);
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_) return Status{ErrorCode::node_closed, "the node is closed"};
    if (next_id_ == 0) return Status{ErrorCode::resource_exhausted, "request IDs exhausted"};
    ticket->id = next_id_++;
    ticket->peer = peer; ticket->bytes = bytes;
    if (metrics_ && metrics_->enabled) ticket->enqueued_at = Clock::now();
    jobs_.push_back(ticket);
    const auto position = std::prev(jobs_.end());
    try {
        positions_.emplace(ticket->id, position);
        if (fair_) {
            const auto accepted = fair_->enqueue({ticket->id, peer, bytes});
            if (!accepted.ok()) {
                positions_.erase(ticket->id);
                jobs_.erase(position);
                return accepted;
            }
        }
    } catch (...) {
        positions_.erase(ticket->id);
        jobs_.erase(position);
        throw;
    }
    if (metrics_) metrics_->queued(peer, bytes, true);
    changed_.notify_all();
    return ticket;
}

void MemoryWorker::erase_queued(const Ticket& ticket) {
    if (metrics_) metrics_->queued(ticket->peer, ticket->bytes, false);
    const auto found = positions_.find(ticket->id);
    jobs_.erase(found->second);
    positions_.erase(found);
}

void MemoryWorker::cancel(const Ticket& ticket) {
    if (!ticket) return;
    std::function<void()> discarded;
    std::function<void(ErrorCode, bool)> expire;
    bool running = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (ticket->phase == Task::finished || ticket->notified) return;
        ticket->notified = true;
        running = ticket->phase == Task::running;
        if (running) {
            expire = std::move(ticket->expire);
        } else {
            if (metrics_) metrics_->skipped(ticket->peer);
            if (fair_) fair_->cancel(ticket->id);
            erase_queued(ticket);
            ticket->phase = Task::finished;
            discarded = std::move(ticket->work);
            expire = std::move(ticket->expire);
        }
        changed_.notify_all();
    }
    // Never run completion or destroy captured state under the queue lock.
    if (expire) expire(ErrorCode::deadline_exceeded, running);
}

void MemoryWorker::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        changed_.notify_all();
    }
    if (thread_.joinable()) thread_.join();
    if (timer_.joinable()) timer_.join();
}

void MemoryWorker::run() {
    for (;;) {
        Ticket ticket;
        std::function<void()> work;
        std::function<void(ErrorCode, bool)> expire;
        bool expired = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            changed_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
            if (jobs_.empty()) return;
            // Remove expired work before policy selection so it cannot spend
            // DRR credit or advance SCRR tags, even if the watcher runs later.
            const auto now = Clock::now();
            const auto overdue = std::find_if(jobs_.begin(), jobs_.end(), [now](const auto& queued) {
                return queued->deadline <= now;
            });
            expired = overdue != jobs_.end();
            const auto cpu = metrics_ && metrics_->enabled ? thread_cpu_ns() : 0;
            const auto missed = fair_ ? fair_->missed_visits() : 0;
            if (expired) {
                ticket = *overdue;
                if (fair_) fair_->cancel(ticket->id);
            } else if (fair_) {
                const auto selected = fair_->pop();
                ticket = *positions_.at(selected->request.id);
            } else {
                ticket = jobs_.front();
            }
            if (metrics_ && metrics_->enabled) {
                if (expired) metrics_->skipped(ticket->peer);
                else metrics_->selected(thread_cpu_ns() - cpu,
                    std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - ticket->enqueued_at).count(),
                    fair_ ? fair_->missed_visits() - missed : 0);
            }
            erase_queued(ticket);
            work = std::move(ticket->work);
            if (expired) {
                ticket->phase = Task::finished;
                expire = std::move(ticket->expire);
            } else {
                ticket->phase = Task::running;
                running_ = ticket;
            }
        }
        if (expired) {
            if (expire) expire(ErrorCode::deadline_exceeded, false);
            continue;
        }
        work();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ticket->phase = Task::finished;
            running_.reset();
            expire = std::move(ticket->expire);
            changed_.notify_all();
        }
    }
}

void MemoryWorker::watch_deadlines() {
    for (;;) {
        Ticket next;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (stopping_ && jobs_.empty() && !running_) return;
            if (running_ && !running_->notified) next = running_;
            for (const auto& ticket : jobs_)
                if (!next || ticket->deadline < next->deadline) next = ticket;
            if (!next || next->deadline == Deadline::max()) {
                changed_.wait(lock);
                continue;
            }
            if (Clock::now() < next->deadline) {
                changed_.wait_until(lock, next->deadline);
                continue;
            }
        }
        cancel(next);
    }
}

}  // namespace dsm::detail
