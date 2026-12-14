#pragma once

#include "dsm/region.h"
#include "dsm/statistics.h"

namespace dsm {

class Node {
public:
    // Loads configuration and starts this peer's listener. Other peers may
    // start later. Remote calls have a two-second deadline and no retries.
    // Optional local keys: scheduler=fifo|drr|scrr; drr_quantum applies to DRR;
    // metrics=true enables diagnostics (default false).
    // verbose logs received remote requests/results to stderr for demos;
    // default false. Keep disabled for performance measurements.
    static Result<std::unique_ptr<Node>> start_from_file(const std::string& path,
                                                       bool verbose = false);
    // Closes the listener and rejects new Region calls. Calls already in
    // progress retain their state until they return.
    ~Node();

    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;

    PeerId self_id() const noexcept;
    std::size_t peer_count() const noexcept;
    Result<PeerId> owner_of(const std::string& name) const;
    Result<Region> create_region(const std::string& name, std::size_t byte_size);
    Result<Region> open_region(const std::string& name);
    // Local snapshot; no RPC. Disabled diagnostics report enabled=false.
    Result<NodeStatistics> statistics() const;
    // For separate measurement phases. Drain outstanding work before resetting.
    void reset_statistics();

private:
    explicit Node(std::shared_ptr<detail::NodeState> state);
    std::shared_ptr<detail::NodeState> state_;
};

}  // namespace dsm
