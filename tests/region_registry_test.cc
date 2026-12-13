#include "dsm/region_registry.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <thread>
#include <vector>

namespace {

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::cerr << __FILE__ << ':' << __LINE__ << ": " #expression " failed\n"; \
        std::exit(1); \
    } \
} while (false)

using dsm::Bytes;
using dsm::ErrorCode;

void creation_and_lookup() {
    dsm::RegionRegistry regions(16);
    CHECK(regions.create("", 8).code() == ErrorCode::invalid_argument);
    CHECK(regions.create("empty", 0).code() == ErrorCode::invalid_argument);
    CHECK(regions.create("huge", 17).code() == ErrorCode::resource_exhausted);
    CHECK(regions.create("huge", std::numeric_limits<std::size_t>::max()).code()
          == ErrorCode::resource_exhausted);
    CHECK(regions.open("huge").status().code() == ErrorCode::not_found);
    CHECK(regions.create("data", 16).ok());
    const auto info = regions.open("data");
    CHECK(info.ok());
    CHECK(info.value().name == "data");
    CHECK(info.value().byte_size == 16);
    CHECK(regions.create("data", 16).code() == ErrorCode::already_exists);
    CHECK(regions.create("data", 8).code() == ErrorCode::already_exists);
    CHECK(regions.get("data", 0, 16).value() == Bytes(16, 0));
    CHECK(regions.open("missing").status().code() == ErrorCode::not_found);
    CHECK(regions.get("missing", 0, 1).status().code() == ErrorCode::not_found);
    CHECK(regions.put("missing", 0, {1}).code() == ErrorCode::not_found);
    CHECK(regions.fetch_add("missing", 0, 1).status().code() == ErrorCode::not_found);
}

void ranges_and_snapshots() {
    dsm::RegionRegistry regions;
    CHECK(regions.create("data", 8).ok());
    CHECK(regions.create("other", 8).ok());
    CHECK(regions.put("data", 0, {1}).ok());
    CHECK(regions.put("data", 7, {8}).ok());
    CHECK(regions.get("data", 0, 1).value() == Bytes{1});
    CHECK(regions.get("data", 7, 1).value() == Bytes{8});
    auto snapshot = regions.get("data", 0, 8);
    CHECK(snapshot.ok());
    CHECK(regions.put("data", 0, Bytes(8, 7)).ok());
    CHECK(snapshot.value().front() == 1);
    CHECK(snapshot.value().back() == 8);
    snapshot.value()[0] = 99;
    CHECK(regions.get("data", 0, 8).value() == Bytes(8, 7));
    CHECK(regions.get("other", 0, 8).value() == Bytes(8, 0));
    CHECK(regions.put("data", 8, {}).ok());
    CHECK(regions.get("data", 8, 0).value().empty());
    CHECK(regions.put("data", 7, {1, 2}).code() == ErrorCode::out_of_bounds);
    CHECK(regions.get("data", 7, 2).status().code() == ErrorCode::out_of_bounds);
    CHECK(regions.put("data", 9, {}).code() == ErrorCode::out_of_bounds);
    CHECK(regions.get("data", 9, 0).status().code() == ErrorCode::out_of_bounds);
    const auto maximum = std::numeric_limits<std::size_t>::max();
    CHECK(regions.get("data", maximum, 2).status().code() == ErrorCode::out_of_bounds);
    CHECK(regions.get("data", 1, maximum).status().code() == ErrorCode::out_of_bounds);
    CHECK(regions.put("data", maximum, {1, 2}).code() == ErrorCode::out_of_bounds);
    CHECK(regions.get("data", 0, 8).value() == Bytes(8, 7));
}

void atomic_values_and_errors() {
    dsm::RegionRegistry regions;
    CHECK(regions.create("counters", 16).ok());
    CHECK(regions.fetch_add("counters", 0, 1).value() == 0);
    CHECK(regions.fetch_add("counters", 0, 41).value() == 1);
    CHECK(regions.fetch_add("counters", 0, 0).value() == 42);
    CHECK(regions.get("counters", 0, 8).value() == Bytes({42, 0, 0, 0, 0, 0, 0, 0}));
    CHECK(regions.put("counters", 8, {0, 1, 0, 0, 0, 0, 0, 0}).ok());
    CHECK(regions.fetch_add("counters", 8, 1).value() == 256);
    CHECK(regions.fetch_add("counters", 1, 1).status().code() == ErrorCode::invalid_alignment);
    CHECK(regions.fetch_add("counters", 16, 1).status().code() == ErrorCode::out_of_bounds);
    CHECK(regions.fetch_add("counters", std::numeric_limits<std::size_t>::max(), 1)
              .status().code() == ErrorCode::out_of_bounds);
    CHECK(regions.put("counters", 0, Bytes(8, 255)).ok());
    CHECK(regions.fetch_add("counters", 0, 1).value()
          == std::numeric_limits<std::uint64_t>::max());
    CHECK(regions.fetch_add("counters", 0, 0).value() == 0);
    CHECK(regions.create("tiny", 7).ok());
    CHECK(regions.fetch_add("tiny", 0, 1).status().code() == ErrorCode::out_of_bounds);
}

void simultaneous_creation() {
    dsm::RegionRegistry regions;
    std::atomic<int> created{0};
    std::atomic<int> duplicates{0};
    std::vector<std::thread> workers;
    for (int i = 0; i < 8; ++i) {
        workers.emplace_back([&] {
            const auto status = regions.create("shared", 8);
            if (status.ok()) ++created;
            else if (status.code() == ErrorCode::already_exists) ++duplicates;
        });
    }
    for (auto& worker : workers) worker.join();
    CHECK(created == 1);
    CHECK(duplicates == 7);
}

void concurrent_increments() {
    dsm::RegionRegistry regions;
    CHECK(regions.create("counter", 8).ok());
    constexpr std::size_t threads = 8;
    constexpr std::size_t increments = 2000;
    std::vector<std::vector<std::uint64_t>> observed(threads);
    std::vector<std::thread> workers;
    for (std::size_t t = 0; t < threads; ++t) {
        workers.emplace_back([&, t] {
            observed[t].reserve(increments);
            for (std::size_t i = 0; i < increments; ++i) {
                const auto result = regions.fetch_add("counter", 0, 1);
                CHECK(result.ok());
                observed[t].push_back(result.value());
            }
        });
    }
    for (auto& worker : workers) worker.join();
    CHECK(regions.fetch_add("counter", 0, 0).value() == threads * increments);
    std::vector<std::uint64_t> all;
    for (const auto& values : observed) all.insert(all.end(), values.begin(), values.end());
    std::sort(all.begin(), all.end());
    for (std::size_t i = 0; i < all.size(); ++i) CHECK(all[i] == i);
}

void concurrent_copies() {
    dsm::RegionRegistry regions;
    constexpr std::size_t size = 256;
    CHECK(regions.create("overlap", size).ok());
    CHECK(regions.create("disjoint", size * 2).ok());
    std::atomic<bool> start{false};
    auto wait_for_start = [&] {
        while (!start.load()) std::this_thread::yield();
    };
    std::vector<std::thread> workers;
    for (unsigned t = 0; t < 2; ++t) {
        workers.emplace_back([&, t] {
            const Bytes data(size, static_cast<std::uint8_t>(t + 1));
            wait_for_start();
            for (int i = 0; i < 1000; ++i) {
                CHECK(regions.put("overlap", 0, data).ok());
                CHECK(regions.put("disjoint", t * size, data).ok());
            }
        });
    }
    workers.emplace_back([&] {
        wait_for_start();
        for (int i = 0; i < 2000; ++i) {
            const auto snapshot = regions.get("overlap", 0, size);
            CHECK(snapshot.ok());
            const auto& bytes = snapshot.value();
            CHECK(bytes.front() <= 2);
            CHECK(std::all_of(bytes.begin(), bytes.end(),
                              [&](auto byte) { return byte == bytes.front(); }));
        }
    });
    start = true;
    for (auto& worker : workers) worker.join();
    CHECK(regions.get("disjoint", 0, size).value() == Bytes(size, 1));
    CHECK(regions.get("disjoint", size, size).value() == Bytes(size, 2));
    const auto overlap = regions.get("overlap", 0, size).value();
    CHECK(overlap == Bytes(size, 1) || overlap == Bytes(size, 2));
}

void result_contract() {
    const dsm::Result<int> success(42);
    CHECK(success.ok());
    CHECK(success.status().ok());
    CHECK(success.value() == 42);
    const dsm::Result<int> failure(dsm::Status{ErrorCode::not_found, "missing"});
    CHECK(!failure.ok());
    CHECK(failure.status().message() == "missing");
    bool threw = false;
    try { (void)failure.value(); }
    catch (const std::logic_error&) { threw = true; }
    CHECK(threw);
}

}  // namespace

int main() {
    result_contract();
    creation_and_lookup();
    ranges_and_snapshots();
    atomic_values_and_errors();
    simultaneous_creation();
    concurrent_increments();
    concurrent_copies();
    std::cout << "All local region registry tests passed\n";
}
