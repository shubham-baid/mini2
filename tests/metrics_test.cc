#include "dsm/node.h"
#include "metrics.h"
#include "test_support.h"

#include <thread>

using namespace std::chrono_literals;

int main() {
    // Counters, bounded histograms, and resets preserve outstanding queue gauges.
    dsm::detail::Metrics disabled;
    disabled.add_peer(7);
    disabled.client(dsm::ErrorCode::ok, dsm::detail::Clock::now());
    CHECK(!disabled.snapshot().enabled && disabled.snapshot().client_success == 0);
    dsm::detail::Metrics metrics(true);
    metrics.add_peer(7);
    metrics.queued(7, 1024, true); metrics.queued(7, 2048, true);
    metrics.queued(7, 1024, false);
    metrics.selected(90, 120, 3); metrics.executed(7, 1024, true);
    metrics.executed(7, 10, false); metrics.rejected(7); metrics.skipped(7);
    metrics.client(dsm::ErrorCode::ok, dsm::detail::Clock::now() - 150us);
    metrics.client(dsm::ErrorCode::would_block, dsm::detail::Clock::now());
    metrics.client(dsm::ErrorCode::deadline_exceeded, dsm::detail::Clock::now());
    auto snapshot = metrics.snapshot();
    CHECK(snapshot.client_success == 1 && snapshot.client_errors == 2);
    CHECK(snapshot.client_would_block == 1 && snapshot.client_deadlines == 1);
    CHECK(snapshot.latency_p99_us >= 150 && snapshot.latency_p99_us % 10 == 0);
    CHECK(snapshot.selection_cpu_ns == 90 && snapshot.queue_wait_ns == 120);
    CHECK(snapshot.missed_drr_visits == 3 && snapshot.selections == 1);
    CHECK(snapshot.peak_queued_operations == 2 && snapshot.peak_queued_bytes == 3072);
    CHECK(snapshot.peers[0].executed_bytes == 1024 && snapshot.peers[0].execution_errors == 1);
    CHECK(snapshot.peers[0].rejected == 1 && snapshot.peers[0].skipped_queued == 1);
    metrics.reset();
    snapshot = metrics.snapshot();
    CHECK(snapshot.client_success == 0 && snapshot.selections == 0);
    CHECK(snapshot.peers[0].queued_operations == 1 && snapshot.peers[0].queued_bytes == 2048);
    CHECK(snapshot.peak_queued_bytes == 2048 && snapshot.peers[0].executed_bytes == 0);
    metrics.queued(7, 2048, false);
    CHECK(metrics.snapshot().peers[0].queued_bytes == 0);
    metrics.client(dsm::ErrorCode::ok, dsm::detail::Clock::now() - 3s);
    CHECK(metrics.snapshot().latency_overflow == 1 && metrics.snapshot().latency_p99_us == 2000010);

    ConfigFiles files;
    for (const std::string policy : {"fifo", "drr", "scrr"}) {
        const auto members = files.member(0) + files.member(1);
        auto owner = dsm::Node::start_from_file(files.write(
            "self=0\nmetrics=true\nscheduler=" + policy + "\n" + members));
        auto client = dsm::Node::start_from_file(files.write("self=1\nmetrics=true\n" + members));
        CHECK(owner.ok() && client.ok());
        std::string name;
        for (unsigned i = 0;; ++i) {
            name = "metrics-" + std::to_string(i);
            if (client.value()->owner_of(name).value() == 0) break;
        }
        auto region = client.value()->create_region(name, 32);
        CHECK(region.ok());
        owner.value()->reset_statistics(); client.value()->reset_statistics();
        auto future = region.value().put_async(0, dsm::Bytes(32, 42));
        CHECK(future.wait_for(3s) == std::future_status::ready);
        const auto before = client.value()->statistics().value();
        CHECK(before.enabled && before.client_success == 1);
        // Delaying future.get must not inflate the operation's recorded latency.
        std::this_thread::sleep_for(20ms);
        CHECK(client.value()->statistics().value().latency_p99_us == before.latency_p99_us);
        CHECK(future.get().ok());
        const auto served = owner.value()->statistics().value();
        CHECK(served.scheduler == policy && served.selections == 1);
        CHECK(served.quantum == (policy == "drr" ? 8192 : 0));
        CHECK(served.peers.size() == 2 && served.peers[1].peer == 1);
        CHECK(served.peers[1].executed_operations == 1 && served.peers[1].executed_bytes == 32);
        CHECK(served.peers[1].queued_operations == 0 && served.peak_queued_bytes == 32);
        CHECK(region.value().get(0, 32).value() == dsm::Bytes(32, 42));
    }
    auto node = dsm::Node::start_from_file(files.write(files.single()));
    CHECK(node.ok());
    auto local = node.value()->create_region("disabled", 8);
    CHECK(local.ok() && local.value().fetch_add(0, 1).ok());
    CHECK(!node.value()->statistics().value().enabled);
    CHECK(node.value()->statistics().value().client_success == 0);
    std::cout << "Metrics tests passed\n";
}
