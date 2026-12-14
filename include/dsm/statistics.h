#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace dsm {
struct PeerStatistics {
    std::uint32_t peer = 0;
    std::uint64_t queued_operations = 0, queued_bytes = 0;
    std::uint64_t peak_queued_operations = 0, peak_queued_bytes = 0;
    std::uint64_t executed_operations = 0, executed_bytes = 0, execution_errors = 0;
    std::uint64_t rejected = 0, skipped_queued = 0;
};

// Opt-in diagnostics (config: metrics=true). Latencies cover successful data
// submissions from async entry through library completion, rounded up to 10 us.
// The blocking put wrapper's initial input copy is outside this interval.
struct NodeStatistics {
    bool enabled = false;
    std::string scheduler;
    std::uint64_t quantum = 0;
    std::uint64_t client_success = 0, client_errors = 0, client_would_block = 0;
    std::uint64_t client_deadlines = 0, latency_overflow = 0;
    std::uint64_t latency_p50_us = 0, latency_p95_us = 0, latency_p99_us = 0;
    std::uint64_t selection_cpu_ns = 0, selections = 0, missed_drr_visits = 0;
    std::uint64_t queue_wait_ns = 0, peak_queued_operations = 0, peak_queued_bytes = 0;
    std::vector<PeerStatistics> peers;
};
}  // namespace dsm
