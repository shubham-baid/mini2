#pragma once

#include "dsm/region_registry.h"

#include <future>
#include <memory>
#include <string>

namespace dsm {

using PeerId = std::uint32_t;

namespace detail { struct NodeState; }

// Copyable handle. Keep the Node alive while using it; operations on a
// closed/expired handle return node_closed. Calls already in progress retain
// their internal state until they return; new calls fail once Node closes.
class Region {
public:
    const std::string& name() const noexcept { return name_; }
    std::size_t size() const noexcept { return byte_size_; }
    PeerId owner() const noexcept { return owner_; }

    Status put(std::size_t offset, const Bytes& data) const;
    Result<Bytes> get(std::size_t offset, std::size_t byte_size) const;
    Result<std::uint64_t> fetch_add(std::size_t offset,
                                    std::uint64_t increment) const;

    // Owns the put buffer. Wait for completion before a dependent operation;
    // overlapping calls have no promised execution order.
    // Put/get transfers are limited to 1 MiB. Full per-peer capacity returns
    // would_block; the two-second deadline includes owner queueing.
    std::future<Status> put_async(std::size_t offset, Bytes data) const;
    std::future<Result<Bytes>> get_async(std::size_t offset, std::size_t byte_size) const;
    std::future<Result<std::uint64_t>> fetch_add_async(
        std::size_t offset, std::uint64_t increment) const;

private:
    friend class Node;
    Region(const std::shared_ptr<detail::NodeState>& state, std::string name,
           std::size_t byte_size, PeerId owner);

    std::weak_ptr<detail::NodeState> state_;
    std::string name_;
    std::size_t byte_size_;
    PeerId owner_;
};

}  // namespace dsm
