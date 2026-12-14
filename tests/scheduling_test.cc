#include "scheduling/fair_queue.h"
#include "scheduling/limits.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <vector>

#define CHECK(expression) do { if (!(expression)) { \
    std::cerr << __FILE__ << ':' << __LINE__ << ": " #expression " failed\n"; \
    std::exit(1); } } while (false)

namespace {
using dsm::detail::FairDecision;
using dsm::detail::FairPolicy;
using dsm::detail::FairQueue;
constexpr std::uint64_t KiB = 1024;

void add(FairQueue& queue, std::uint64_t id, std::uint32_t peer, std::uint64_t bytes) {
    CHECK(queue.enqueue({id, peer, bytes}).ok());
}
FairDecision take(FairQueue& queue) {
    auto decision = queue.pop();
    CHECK(decision.has_value());
    return *decision;
}
void backlog(FairQueue& queue) {
    for (unsigned i = 0; i < 8; ++i) add(queue, i + 1, 0, 8 * KiB);
    for (unsigned i = 0; i < 64; ++i) add(queue, i + 100, 1, KiB);
}

void drr_worked_trace() {
    FairQueue queue(FairPolicy::drr, 8 * KiB);
    backlog(queue);
    // Every round gives A one 8 KiB request and B eight 1 KiB requests.
    for (unsigned round = 0; round < 3; ++round) {
        auto large = take(queue);
        CHECK(large.request.id == round + 1);
        CHECK(large.request.peer == 0 && large.credit == 0 && large.visit_ended);
        for (unsigned small = 0; small < 8; ++small) {
            const auto decision = take(queue);
            CHECK(decision.request.id == 100 + 8 * round + small);
            CHECK(decision.credit == (7 - small) * KiB);
            CHECK(decision.visit_ended == (small == 7));
        }
    }
    CHECK(queue.missed_visits() == 0);
    FairQueue tiny(FairPolicy::drr, KiB);
    backlog(tiny);
    for (unsigned i = 0; i < 7; ++i) CHECK(take(tiny).request.peer == 1);
    CHECK(take(tiny).request.id == 1); // A finally accumulated 8 quanta.
    CHECK(tiny.missed_visits() == 7);
}

void drr_carry_reset_and_cancel() {
    FairQueue carry(FairPolicy::drr, 4);
    add(carry, 1, 0, 6); add(carry, 2, 0, 6);
    add(carry, 3, 1, 4); add(carry, 4, 1, 4);
    CHECK(take(carry).request.id == 3); // A has 4, cannot yet send 6.
    auto first = take(carry);
    CHECK(first.request.id == 1 && first.credit == 2);
    CHECK(take(carry).request.id == 4);
    CHECK(take(carry).request.id == 2); // Carries 2 + 4, no extra missed visit.
    CHECK(carry.missed_visits() == 1 && !carry.pop());

    FairQueue idle(FairPolicy::drr, 8);
    add(idle, 1, 0, 3);
    for (unsigned i = 2; i <= 4; ++i) add(idle, i, 1, 8);
    CHECK(take(idle).request.id == 1); // Discard the unused 5 when A empties.
    add(idle, 5, 0, 8); add(idle, 6, 0, 4);
    for (auto expected : {2, 5, 3, 6, 4}) CHECK(take(idle).request.id == unsigned(expected));

    FairQueue canceled(FairPolicy::drr, 8);
    add(canceled, 1, 0, 2); add(canceled, 2, 0, 4); add(canceled, 3, 0, 4);
    add(canceled, 4, 1, 8);
    CHECK(take(canceled).credit == 6);
    CHECK(canceled.cancel(2));
    auto next = take(canceled);
    CHECK(next.request.id == 3 && next.request.peer == 0); // Cancellation spent no credit.
    CHECK(take(canceled).request.id == 4);
    CHECK(!canceled.cancel(2) && !canceled.pop());
}

void scrr_worked_trace() {
    FairQueue queue(FairPolicy::scrr_basic);
    backlog(queue);
    // Literal expected (peer, start tag, C before, C after), in KiB.
    // The initial round's tags are zero, so its clock does not advance.
    const std::array<std::array<unsigned, 4>, 12> expected{{
        {{0,0,0,0}}, {{1,0,0,0}}, {{0,8,0,0}}, {{1,1,0,8}},
        {{0,16,8,8}}, {{1,2,8,8}}, {{1,3,8,8}}, {{1,4,8,8}},
        {{1,5,8,8}}, {{1,6,8,8}}, {{1,7,8,8}}, {{1,8,8,16}}
    }};
    for (const auto& row : expected) {
        const auto decision = take(queue);
        CHECK(decision.request.peer == row[0]);
        CHECK(decision.tag == row[1] * KiB);
        CHECK(decision.clock_before == row[2] * KiB);
        CHECK(decision.clock_after == row[3] * KiB);
    }
    CHECK(take(queue).request.peer == 0);
    // Equality is eligible: B's request tagged C=16 KiB is served this visit too.
    for (unsigned tag = 9; tag <= 16; ++tag) {
        const auto decision = take(queue);
        CHECK(decision.request.peer == 1 && decision.tag == tag * KiB);
        CHECK(decision.visit_ended == (tag == 16));
    }
    CHECK(queue.clock() == 24 * KiB && queue.missed_visits() == 0);
}

void scrr_arrival_idle_and_cancel() {
    FairQueue queue(FairPolicy::scrr_basic);
    add(queue, 1, 0, 8);
    for (unsigned i = 2; i <= 5; ++i) add(queue, i, 1, 1);
    CHECK(take(queue).tag == 0); // A finished at virtual time 8 and became idle.
    add(queue, 6, 0, 1);
    CHECK(take(queue).request.id == 2);
    const auto reactivated = take(queue);
    CHECK(reactivated.request.id == 6 && reactivated.tag == 8);
    CHECK(queue.clock() == 0); // Reactivation joins the RR tail; B still has its visit.
    CHECK(take(queue).request.id == 3 && queue.clock() == 8);
    while (queue.size()) {
        const auto decision = take(queue);
        CHECK(decision.clock_after >= decision.clock_before);
    }
    add(queue, 7, 2, 1);
    CHECK(take(queue).tag == 8); // A fresh peer starts at the current clock.
    CHECK(queue.clock() == 9);

    FairQueue middle(FairPolicy::scrr_basic);
    add(middle, 1, 0, 8); add(middle, 2, 0, 8); add(middle, 3, 0, 8);
    CHECK(middle.cancel(2));
    CHECK(take(middle).tag == 0);
    CHECK(take(middle).tag == 8); // No phantom service for canceled middle request.
    const auto before = middle.clock();
    add(middle, 4, 0, 8); add(middle, 5, 0, 8);
    CHECK(middle.cancel(4) && middle.cancel(5));
    CHECK(middle.clock() == before && !middle.pop());
    add(middle, 6, 0, 1);
    CHECK(take(middle).tag == before); // Canceled tail did not leave future debt.

    FairQueue waiting(FairPolicy::scrr_basic);
    backlog(waiting);
    for (unsigned i = 0; i < 4; ++i) take(waiting);
    CHECK(waiting.clock() == 8 * KiB);
    CHECK(waiting.cancel(104));
    CHECK(waiting.clock() == 8 * KiB);
    CHECK(take(waiting).request.peer == 0);
    CHECK(take(waiting).tag == 2 * KiB); // Keep old arrival clock when retagging.
}

void scrr_membership_changes() {
    FairQueue queue(FairPolicy::scrr_basic);
    add(queue, 1, 0, 8); add(queue, 2, 0, 8);
    add(queue, 3, 1, 1); add(queue, 4, 2, 1); add(queue, 5, 2, 1);
    take(queue); // A visited; B and C still await their current-round visit.
    CHECK(queue.cancel(3)); // Remove unvisited B, without skipping C.
    CHECK(take(queue).request.id == 4 && queue.clock() == 0);
    CHECK(take(queue).request.id == 2 && queue.clock() == 0);
    CHECK(take(queue).request.id == 5 && queue.clock() == 8);

    FairQueue visited(FairPolicy::scrr_basic);
    add(visited, 1, 0, 8); add(visited, 2, 0, 8);
    add(visited, 3, 1, 1); add(visited, 4, 2, 1); add(visited, 5, 2, 1);
    take(visited);
    CHECK(visited.cancel(2)); // Remove A from the next-round ring.
    CHECK(visited.clock() == 0);
    CHECK(take(visited).request.id == 3 && visited.clock() == 0);
    CHECK(take(visited).request.id == 4 && visited.clock() == 0);
    CHECK(take(visited).request.id == 5);
}

void sustained_progress_and_boundaries() {
    for (const auto policy : {FairPolicy::drr, FairPolicy::scrr_basic}) {
        FairQueue queue(policy, 8 * KiB);
        backlog(queue);
        std::uint64_t bytes[2] = {0, 0}, id = 1000;
        for (unsigned i = 0; i < 4000; ++i) {
            const auto decision = take(queue);
            bytes[decision.request.peer] += decision.request.bytes;
            add(queue, id++, decision.request.peer, decision.request.bytes);
            const auto difference = std::max(bytes[0], bytes[1]) - std::min(bytes[0], bytes[1]);
            CHECK(difference <= 3 * 8 * KiB); // Regression bound for this fixed-size fixture.
        }
        CHECK(bytes[0] > 1024 * KiB && bytes[1] > 1024 * KiB);
        FairQueue boundary(policy);
        CHECK(!boundary.pop() && !boundary.cancel(99));
        add(boundary, 1, 17, 0);
        CHECK(boundary.enqueue({1, 99, 4}).code() == dsm::ErrorCode::invalid_argument);
        CHECK(boundary.enqueue({2, 99, dsm::detail::max_request_bytes + 1}).code()
              == dsm::ErrorCode::resource_exhausted);
        CHECK(boundary.size() == 1 && take(boundary).request.bytes == 1);
        add(boundary, 2, 99, dsm::detail::max_request_bytes);
        CHECK(take(boundary).request.bytes == dsm::detail::max_request_bytes);
        CHECK(!boundary.pop());
    }
}

void changing_sizes_and_arrival_clamp() {
    for (const auto policy : {FairPolicy::drr, FairPolicy::scrr_basic}) {
        FairQueue queue(policy, 8);
        add(queue, 1, 0, 8); add(queue, 2, 0, 1); add(queue, 3, 0, 4);
        add(queue, 4, 1, 1); add(queue, 5, 1, 8); add(queue, 6, 1, 2);
        const std::vector<unsigned> ids = policy == FairPolicy::drr
            ? std::vector<unsigned>{1,4,2,3,5,6} : std::vector<unsigned>{1,4,2,5,3,6};
        const std::vector<unsigned> tags{0,0,8,1,9,9};
        unsigned step = 0;
        for (auto id : ids) {
            const auto decision = take(queue);
            CHECK(decision.request.id == id);
            if (policy == FairPolicy::scrr_basic) CHECK(decision.tag == tags[step]);
            ++step;
        }
        CHECK(!queue.pop());
    }
    FairQueue queue(FairPolicy::scrr_basic);
    for (unsigned i = 0; i < 3; ++i) add(queue, i + 1, 0, 8);
    for (unsigned i = 0; i < 3; ++i) add(queue, i + 100, 1, 1);
    for (unsigned i = 0; i < 4; ++i) take(queue);
    CHECK(queue.clock() == 8);
    add(queue, 103, 1, 2); // B's old tail finish is 3; current clock is 8.
    CHECK(take(queue).request.id == 3);
    CHECK(take(queue).tag == 2);
    CHECK(take(queue).tag == 8); // S=max(arrival C=8, previous F=3).

    for (const auto quantum : std::array<std::uint64_t, 2>{0, dsm::detail::max_request_bytes + 1}) {
        bool rejected = false;
        try { FairQueue invalid(FairPolicy::drr, quantum); }
        catch (const std::invalid_argument&) { rejected = true; }
        CHECK(rejected);
    }
}

void repeated_reactivation_cannot_starve_busy_peer() {
    for (const auto policy : {FairPolicy::drr, FairPolicy::scrr_basic}) {
        FairQueue queue(policy, 8 * KiB);
        add(queue, 1, 0, 8 * KiB);
        for (unsigned i = 0; i < 32; ++i) add(queue, 100 + i, 1, KiB);
        unsigned since_small = 0, small = 0;
        std::uint64_t id = 1000;
        for (unsigned i = 0; i < 1000; ++i) {
            const auto selected = take(queue);
            if (selected.request.peer == 1) { since_small = 0; ++small; }
            else CHECK(++since_small <= 2);
            // Peer 0 goes idle after every operation; peer 1 stays backlogged.
            add(queue, id++, selected.request.peer, selected.request.bytes);
        }
        CHECK(small > 500);
    }
}
}  // namespace

int main() {
    drr_worked_trace();
    drr_carry_reset_and_cancel();
    scrr_worked_trace();
    scrr_arrival_idle_and_cancel();
    scrr_membership_changes();
    sustained_progress_and_boundaries();
    changing_sizes_and_arrival_clamp();
    repeated_reactivation_cannot_starve_busy_peer();
    std::cout << "All DRR/SCRR trace, cancellation, and progress tests passed\n";
}
