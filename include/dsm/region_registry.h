#pragma once

#include "dsm/status.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace dsm {

using Bytes = std::vector<std::uint8_t>;

struct RegionInfo {
    std::string name;
    std::size_t byte_size;
};

// Local storage core used by Node and Region. Regions are fixed-size,
// zero-filled, and live until destruction.
// All operations are thread-safe. Destruction requires callers to have stopped.
class RegionRegistry {
public:
    explicit RegionRegistry(std::size_t max_region_bytes = 64 * 1024 * 1024)
        : max_region_bytes_(max_region_bytes) {}

    Status create(const std::string& name, std::size_t byte_size);
    Result<RegionInfo> open(const std::string& name) const;
    Status put(const std::string& name, std::size_t offset, const Bytes& data);
    Result<Bytes> get(const std::string& name, std::size_t offset,
                      std::size_t byte_size) const;

    // The eight bytes at offset encode an unsigned 64-bit little-endian value.
    // offset must be divisible by 8. Addition wraps modulo 2^64.
    Result<std::uint64_t> fetch_add(const std::string& name, std::size_t offset,
                                    std::uint64_t increment);

private:
    struct Region {
        explicit Region(std::size_t size) : bytes(size, 0) {}
        Bytes bytes;
        mutable std::mutex mutex;
    };

    Result<std::shared_ptr<Region>> find(const std::string& name) const;

    const std::size_t max_region_bytes_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::shared_ptr<Region>> regions_;
};

}  // namespace dsm
