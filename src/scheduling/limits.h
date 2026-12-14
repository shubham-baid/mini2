#pragma once

#include "dsm/status.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>

namespace dsm::detail {
using Clock = std::chrono::steady_clock;
using Deadline = Clock::time_point;
inline constexpr auto request_timeout = std::chrono::seconds(2);
inline constexpr std::size_t max_request_bytes = 1024 * 1024;
inline constexpr std::size_t max_pending_operations = 64;
inline constexpr std::size_t max_pending_bytes = 8 * 1024 * 1024;
inline constexpr int max_message_bytes = 2 * 1024 * 1024;

// A reservation outlives queueing/execution and ends at buffer/RPC cleanup.
class PeerBudget {
    struct Usage { std::size_t operations = 0, bytes = 0; };
    struct State {
        std::mutex mutex;
        std::map<std::uint32_t, Usage> peers;
    };
public:
    class Reservation {
    public:
        Reservation(std::shared_ptr<State> state, std::uint32_t peer, std::size_t bytes)
            : state_(std::move(state)), peer_(peer), bytes_(bytes) {}
        ~Reservation() {
            std::lock_guard<std::mutex> lock(state_->mutex);
            auto& usage = state_->peers.at(peer_);
            --usage.operations;
            usage.bytes -= bytes_;
        }
    private:
        std::shared_ptr<State> state_;
        std::uint32_t peer_;
        std::size_t bytes_;
    };
    using Lease = std::shared_ptr<Reservation>;

    void add_peer(std::uint32_t peer) { state_->peers.emplace(peer, Usage{}); }
    Result<Lease> acquire(std::uint32_t peer, std::size_t bytes) {
        std::lock_guard<std::mutex> lock(state_->mutex);
        auto found = state_->peers.find(peer);
        if (found == state_->peers.end())
            return Status{ErrorCode::configuration_mismatch, "unknown peer"};
        auto& usage = found->second;
        if (usage.operations == max_pending_operations || bytes > max_pending_bytes - usage.bytes)
            return Status{ErrorCode::would_block, "peer pending-operation or byte limit reached"};
        auto lease = std::make_shared<Reservation>(state_, peer, bytes);
        ++usage.operations;
        usage.bytes += bytes;
        return lease;
    }
private:
    std::shared_ptr<State> state_ = std::make_shared<State>();
};
}  // namespace dsm::detail
