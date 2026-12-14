#pragma once

#include "dsm/statistics.h"
#include "scheduling/limits.h"

#include <algorithm>
#include <array>
#include <map>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <time.h>
#endif

namespace dsm::detail {
inline std::uint64_t thread_cpu_ns() {
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return 0;
    const auto ticks = [](FILETIME time) {
        return (std::uint64_t(time.dwHighDateTime) << 32) | time.dwLowDateTime;
    };
    return (ticks(kernel) + ticks(user)) * 100;
#else
    timespec time{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time) != 0) return 0;
    return std::uint64_t(time.tv_sec) * 1000000000 + time.tv_nsec;
#endif
}

class Metrics {
public:
    explicit Metrics(bool enabled = false) : enabled(enabled), histogram_(enabled ? 200002 : 0) {}
    const bool enabled;
    void add_peer(std::uint32_t peer) { peers_[peer].peer = peer; }
    void queued(std::uint32_t peer, std::uint64_t bytes, bool add) {
        if (!enabled) return;
        std::lock_guard<std::mutex> lock(mutex_);
        auto& p = peers_.at(peer);
        if (add) { ++p.queued_operations; p.queued_bytes += bytes; ++queued_; bytes_ += bytes; }
        else { --p.queued_operations; p.queued_bytes -= bytes; --queued_; bytes_ -= bytes; }
        p.peak_queued_operations = std::max(p.peak_queued_operations, p.queued_operations);
        p.peak_queued_bytes = std::max(p.peak_queued_bytes, p.queued_bytes);
        totals_.peak_queued_operations = std::max(totals_.peak_queued_operations, queued_);
        totals_.peak_queued_bytes = std::max(totals_.peak_queued_bytes, bytes_);
    }
    void selected(std::uint64_t cpu, std::uint64_t wait, std::uint64_t missed) {
        if (!enabled) return;
        std::lock_guard<std::mutex> lock(mutex_);
        totals_.selection_cpu_ns += cpu; totals_.queue_wait_ns += wait;
        totals_.missed_drr_visits += missed; ++totals_.selections;
    }
    void executed(std::uint32_t peer, std::uint64_t bytes, bool success) {
        if (!enabled) return;
        std::lock_guard<std::mutex> lock(mutex_);
        auto& p = peers_.at(peer);
        if (success) { ++p.executed_operations; p.executed_bytes += bytes; }
        else ++p.execution_errors;
    }
    void rejected(std::uint32_t peer) {
        if (!enabled) return;
        std::lock_guard<std::mutex> lock(mutex_);
        ++peers_.at(peer).rejected;
    }
    void skipped(std::uint32_t peer) {
        if (!enabled) return;
        std::lock_guard<std::mutex> lock(mutex_);
        ++peers_.at(peer).skipped_queued;
    }
    void client(ErrorCode code, Deadline started) {
        if (!enabled) return;
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - started).count();
        const auto bucket = std::min<std::uint64_t>(200001, (std::max<std::int64_t>(0, elapsed) + 9999) / 10000);
        std::lock_guard<std::mutex> lock(mutex_);
        if (code == ErrorCode::ok) {
            ++totals_.client_success; ++histogram_[bucket];
            if (bucket == 200001) ++totals_.latency_overflow;
        } else {
            ++totals_.client_errors;
            if (code == ErrorCode::would_block) ++totals_.client_would_block;
            if (code == ErrorCode::deadline_exceeded) ++totals_.client_deadlines;
        }
    }
    NodeStatistics snapshot() const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto result = totals_;
        result.enabled = enabled;
        for (const auto& item : peers_) result.peers.push_back(item.second);
        auto percentile = [&](unsigned percent) {
            if (!result.client_success) return std::uint64_t{0};
            const auto rank = (result.client_success * percent + 99) / 100;
            std::uint64_t seen = 0;
            for (std::size_t i = 0; i < histogram_.size(); ++i)
                if ((seen += histogram_[i]) >= rank) return std::uint64_t(i * 10);
            return std::uint64_t{0};
        };
        result.latency_p50_us = percentile(50); result.latency_p95_us = percentile(95);
        result.latency_p99_us = percentile(99);
        return result;
    }
    void reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        totals_ = {};
        totals_.peak_queued_operations = queued_; totals_.peak_queued_bytes = bytes_;
        std::fill(histogram_.begin(), histogram_.end(), 0);
        for (auto& item : peers_) {
            auto& p = item.second;
            const auto operations = p.queued_operations, bytes = p.queued_bytes;
            p = {}; p.peer = item.first;
            p.queued_operations = p.peak_queued_operations = operations;
            p.queued_bytes = p.peak_queued_bytes = bytes;
        }
    }
private:
    mutable std::mutex mutex_;
    std::map<std::uint32_t, PeerStatistics> peers_;
    NodeStatistics totals_;
    std::vector<std::uint64_t> histogram_;
    std::uint64_t queued_ = 0, bytes_ = 0;
};
}  // namespace dsm::detail
