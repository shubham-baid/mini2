#include "fair_queue.h"
#include "limits.h"

#include <algorithm>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace dsm::detail {

FairQueue::FairQueue(FairPolicy policy, std::uint64_t quantum)
    : policy_(policy), quantum_(quantum) {
    if (policy == FairPolicy::drr && (quantum == 0 || quantum > max_request_bytes))
        throw std::invalid_argument("DRR quantum must be 1 byte through 1 MiB");
}

Status FairQueue::enqueue(FairRequest request) {
    if (locations_.count(request.id))
        return {ErrorCode::invalid_argument, "duplicate queued request ID"};
    request.bytes = std::max<std::uint64_t>(1, request.bytes);
    if (request.bytes > max_request_bytes)
        return {ErrorCode::resource_exhausted, "request cost exceeds 1 MiB"};
    auto& flow = flows_[request.peer];
    const auto start = policy_ == FairPolicy::scrr_basic
        ? std::max(clock_, flow.tail_finish) : 0;
    if (request.bytes > std::numeric_limits<std::uint64_t>::max() - start)
        return {ErrorCode::resource_exhausted, "virtual clock exhausted"};
    flow.requests.push_back({request, clock_, start});
    try {
        locations_.emplace(request.id, Location{&flow, std::prev(flow.requests.end())});
        if (flow.ring < 0) {
            // Rejoin at the RR tail, behind peers already deferred to the next
            // round. Repeated empty/refill must not create priority or starvation.
            const auto ring = policy_ == FairPolicy::scrr_basic && round_started_
                ? current_ ^ 1 : current_;
            rings_[ring].push_back(&flow);
            flow.ring = ring;
            flow.position = std::prev(rings_[ring].end());
        }
    } catch (...) {
        locations_.erase(request.id);
        flow.requests.pop_back();
        throw;
    }
    flow.tail_finish = start + request.bytes;
    return {};
}

void FairQueue::remove_flow(Flow& flow) {
    rings_[flow.ring].erase(flow.position);
    flow.ring = -1;
    flow.deficit = 0; // Idle peers cannot bank DRR allowance.
    flow.credited = false;
}

void FairQueue::end_scrr_round() {
    if (!rings_[current_].empty()) return;
    clock_ = std::max(clock_, round_max_);
    current_ ^= 1;
    round_started_ = false;
    round_max_ = clock_;
}

std::optional<FairDecision> FairQueue::pop() {
    if (locations_.empty()) return std::nullopt;
    auto* flow = rings_[current_].front();
    if (policy_ == FairPolicy::drr) {
        // Original DRR: add credit once per visit, carry an insufficient
        // remainder, and continue visiting until some head request fits.
        while (true) {
            flow = rings_[0].front();
            if (!flow->credited) {
                flow->deficit += quantum_; // Bounded by quantum + max request.
                flow->credited = true;
            }
            if (flow->requests.front().request.bytes <= flow->deficit) break;
            ++missed_visits_;
            flow->credited = false;
            rings_[0].splice(rings_[0].end(), rings_[0], rings_[0].begin());
        }
    }
    const auto entry = flow->requests.front();
    flow->requests.pop_front();
    locations_.erase(entry.request.id);
    FairDecision decision{entry.request, entry.start, 0, clock_, clock_, false};
    if (policy_ == FairPolicy::drr) {
        flow->deficit -= entry.request.bytes;
        decision.credit = flow->deficit;
        if (flow->requests.empty()) {
            remove_flow(*flow);
            decision.credit = 0;
            decision.visit_ended = true;
        } else if (flow->requests.front().request.bytes > flow->deficit) {
            flow->credited = false;
            rings_[0].splice(rings_[0].end(), rings_[0], rings_[0].begin());
            decision.visit_ended = true;
        }
    } else {
        round_started_ = true;
        // SCRR-basic, start-time semantics: S=max(enqueue clock, previous F),
        // F=S+bytes. Always serve one request; stay while the next tag <= C.
        flow->served_finish = entry.start + entry.request.bytes;
        round_max_ = std::max(round_max_, entry.start);
        if (flow->requests.empty()) {
            remove_flow(*flow);
            decision.visit_ended = true;
        } else if (flow->requests.front().start > clock_) {
            const auto next = current_ ^ 1;
            rings_[next].splice(rings_[next].end(), rings_[current_], flow->position);
            flow->ring = next;
            decision.visit_ended = true;
        }
        if (locations_.empty()) {
            // Paper's final-packet finish rule, guarded against clock reversal
            // when the final queue was lagging. No clock reset while idle.
            clock_ = std::max({clock_, round_max_, flow->served_finish});
            round_max_ = clock_;
            round_started_ = false;
        } else {
            end_scrr_round();
        }
        decision.clock_after = clock_;
    }
    return decision;
}

void FairQueue::retag(Flow& flow) {
    auto finish = flow.served_finish;
    for (auto& entry : flow.requests) {
        // Preserve the clock seen at arrival, not today's possibly later C.
        entry.start = std::max(entry.arrival_clock, finish);
        finish = entry.start + entry.request.bytes;
    }
    flow.tail_finish = finish;
}

bool FairQueue::cancel(std::uint64_t id) {
    const auto found = locations_.find(id);
    if (found == locations_.end()) return false;
    auto& flow = *found->second.flow;
    flow.requests.erase(found->second.entry);
    locations_.erase(found);
    if (policy_ == FairPolicy::scrr_basic) retag(flow);
    if (flow.requests.empty()) remove_flow(flow);
    if (policy_ == FairPolicy::scrr_basic) end_scrr_round();
    return true;
}

}  // namespace dsm::detail
