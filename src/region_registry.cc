#include "dsm/region_registry.h"

#include <algorithm>
#include <new>
#include <stdexcept>

namespace dsm {
namespace {

Status validate_range(std::size_t capacity, std::size_t offset,
                      std::size_t length) {
    // Subtraction avoids overflow in offset + length.
    if (offset > capacity || length > capacity - offset) {
        return {ErrorCode::out_of_bounds, "access exceeds region bounds"};
    }
    return {};
}

}  // namespace

Status RegionRegistry::create(const std::string& name, std::size_t byte_size) {
    if (name.empty() || byte_size == 0) {
        return {ErrorCode::invalid_argument, "name and region size must be nonempty"};
    }
    if (byte_size > max_region_bytes_) {
        return {ErrorCode::resource_exhausted, "region exceeds configured size limit"};
    }

    // Serialize duplicate checks and insertion, including simultaneous creates.
    std::lock_guard<std::mutex> guard(mutex_);
    if (regions_.find(name) != regions_.end()) {
        return {ErrorCode::already_exists, "region already exists"};
    }
    try {
        regions_.emplace(name, std::make_shared<Region>(byte_size));
    } catch (const std::bad_alloc&) {
        return {ErrorCode::resource_exhausted, "region allocation failed"};
    } catch (const std::length_error&) {
        return {ErrorCode::resource_exhausted, "region size is not representable"};
    }
    return {};
}

Result<std::shared_ptr<RegionRegistry::Region>> RegionRegistry::find(
    const std::string& name) const {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto it = regions_.find(name);
    if (it == regions_.end()) {
        return Status{ErrorCode::not_found, "region does not exist"};
    }
    return it->second;
}

Result<RegionInfo> RegionRegistry::open(const std::string& name) const {
    auto found = find(name);
    if (!found.ok()) return found.status();
    try {
        // Region size never changes, so metadata needs no region lock.
        return RegionInfo{name, found.value()->bytes.size()};
    } catch (const std::bad_alloc&) {
        return Status{ErrorCode::resource_exhausted, "metadata allocation failed"};
    }
}

Status RegionRegistry::put(const std::string& name, std::size_t offset,
                           const Bytes& data) {
    auto found = find(name);
    if (!found.ok()) return found.status();
    auto& region = *found.value();
    const auto range = validate_range(region.bytes.size(), offset, data.size());
    if (!range.ok()) return range;
    std::lock_guard<std::mutex> guard(region.mutex);
    if (!data.empty()) {
        std::copy(data.begin(), data.end(), region.bytes.data() + offset);
    }
    return {};
}

Result<Bytes> RegionRegistry::get(const std::string& name, std::size_t offset,
                                 std::size_t byte_size) const {
    auto found = find(name);
    if (!found.ok()) return found.status();
    auto& region = *found.value();
    const auto range = validate_range(region.bytes.size(), offset, byte_size);
    if (!range.ok()) return range;
    try {
        Bytes snapshot(byte_size);
        std::lock_guard<std::mutex> guard(region.mutex);
        if (byte_size != 0) {
            std::copy_n(region.bytes.data() + offset, byte_size, snapshot.data());
        }
        return snapshot;
    } catch (const std::bad_alloc&) {
        return Status{ErrorCode::resource_exhausted, "snapshot allocation failed"};
    } catch (const std::length_error&) {
        return Status{ErrorCode::resource_exhausted, "snapshot size is not representable"};
    }
}

Result<std::uint64_t> RegionRegistry::fetch_add(const std::string& name,
                                               std::size_t offset,
                                               std::uint64_t increment) {
    auto found = find(name);
    if (!found.ok()) return found.status();
    auto& region = *found.value();
    const auto range = validate_range(region.bytes.size(), offset, 8);
    if (!range.ok()) return range;
    if (offset % 8 != 0) {
        return Status{ErrorCode::invalid_alignment, "counter offset must be a multiple of 8"};
    }
    std::lock_guard<std::mutex> guard(region.mutex);
    std::uint64_t previous = 0;
    for (unsigned i = 0; i < 8; ++i) {
        previous |= static_cast<std::uint64_t>(region.bytes[offset + i]) << (8 * i);
    }
    const std::uint64_t next = previous + increment;
    for (unsigned i = 0; i < 8; ++i) {
        region.bytes[offset + i] = static_cast<std::uint8_t>(next >> (8 * i));
    }
    return previous;
}

}  // namespace dsm
