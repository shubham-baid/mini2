#pragma once

#include "dsm/status.h"

#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>

namespace dsm::detail {

enum class FairPolicy { drr, scrr_basic };

struct FairRequest {
    std::uint64_t id;
    std::uint32_t peer;
    std::uint64_t bytes;
};

struct FairDecision {
    FairRequest request;
    std::uint64_t tag = 0; // SCRR start tag; byte units, not wall-clock time.
    std::uint64_t credit = 0; // DRR credit left after this request.
    std::uint64_t clock_before = 0, clock_after = 0;
    bool visit_ended = false;
};

// Pure, equal-weight policy logic. Caller provides synchronization, admission,
// request IDs, and payload storage. pop() charges a selected request once;
// cancel() removes queued work without charging it. No gRPC or threads here.
class FairQueue {
    struct Entry {
        FairRequest request;
        std::uint64_t arrival_clock = 0, start = 0;
    };
    struct Flow;
    using Ring = std::list<Flow*>;
    struct Flow {
        std::list<Entry> requests;
        std::uint64_t deficit = 0;
        bool credited = false;
        std::uint64_t served_finish = 0, tail_finish = 0;
        int ring = -1;
        Ring::iterator position;
    };
    struct Location { Flow* flow; std::list<Entry>::iterator entry; };
public:
    // Quantum is used only by DRR. Internal caller errors throw invalid_argument.
    explicit FairQueue(FairPolicy policy, std::uint64_t quantum = 8192);
    FairQueue(const FairQueue&) = delete;
    FairQueue& operator=(const FairQueue&) = delete;

    Status enqueue(FairRequest request);
    std::optional<FairDecision> pop();
    bool cancel(std::uint64_t id);
    std::size_t size() const noexcept { return locations_.size(); }
    std::uint64_t clock() const noexcept { return clock_; }
    std::uint64_t missed_visits() const noexcept { return missed_visits_; }

private:
    void remove_flow(Flow& flow);
    void end_scrr_round();
    void retag(Flow& flow);

    FairPolicy policy_;
    std::uint64_t quantum_;
    std::map<std::uint32_t, Flow> flows_; // Stable addresses; fixed membership at integration.
    std::unordered_map<std::uint64_t, Location> locations_;
    // DRR uses ring 0. SCRR has unvisited/current and visited/next-round rings;
    // flipping their roles closes a round without scanning all peers.
    Ring rings_[2];
    int current_ = 0;
    bool round_started_ = false;
    std::uint64_t clock_ = 0, round_max_ = 0, missed_visits_ = 0;
};

}  // namespace dsm::detail
