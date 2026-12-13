#pragma once

#include "dsm/region_registry.h"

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
