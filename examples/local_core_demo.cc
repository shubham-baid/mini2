#include "dsm/region_registry.h"

#include <iostream>

int main() {
    dsm::RegionRegistry regions;
    const auto created = regions.create("counter", 8);
    if (!created.ok()) {
        std::cerr << created.message() << '\n';
        return 1;
    }
    const auto previous = regions.fetch_add("counter", 0, 42);
    if (!previous.ok()) {
        std::cerr << previous.status().message() << '\n';
        return 1;
    }
    const auto current = regions.fetch_add("counter", 0, 0);
    if (!current.ok()) {
        std::cerr << current.status().message() << '\n';
        return 1;
    }
    std::cout << "Local counter: " << previous.value() << " -> "
              << current.value() << '\n';
}
