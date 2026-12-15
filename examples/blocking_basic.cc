#include "dsm/node.h"

#include <iostream>
#include <utility>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: blocking_basic <config>\n";
        return 1;
    }

    auto started = dsm::Node::start_from_file(argv[1]);
    if (!started.ok()) {
        std::cerr << started.status().message() << '\n';
        return 1;
    }
    auto node = std::move(started.value()); // Keep Node alive while using its region.

    auto created = node->create_region("counter", 16); // Creation is blocking.
    if (!created.ok()) {
        std::cerr << created.status().message() << '\n';
        return 1;
    }
    auto region = std::move(created.value());

    // Counter 42 occupies bytes 0-7; ordinary data {7, 8} occupies bytes 8-9.
    // put returns its status only after completion; no future is needed.
    auto written = region.put(0, dsm::Bytes{42, 0, 0, 0, 0, 0, 0, 0, 7, 8});
    if (!written.ok()) {
        std::cerr << written.message() << '\n';
        return 1;
    }

    // The read completes before the increment starts, even though independent.
    auto bytes = region.get(8, 2);
    auto previous = region.fetch_add(0, 1);
    if (!bytes.ok()) {
        std::cerr << bytes.status().message() << '\n';
        return 1;
    }
    if (!previous.ok()) {
        std::cerr << previous.status().message() << '\n';
        return 1;
    }

    std::cout << "Read bytes:";
    for (auto byte : bytes.value()) std::cout << ' ' << static_cast<unsigned>(byte);
    std::cout << "\nCounter before increment: " << previous.value() << '\n';
    return 0;
}
