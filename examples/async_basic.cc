#include "dsm/node.h"

#include <iostream>
#include <utility>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: async_basic <config>\n";
        return 1;
    }

    auto started = dsm::Node::start_from_file(argv[1]);
    if (!started.ok()) {
        std::cerr << started.status().message() << '\n';
        return 1;
    }
    auto node = std::move(started.value()); // Keep Node alive until all futures finish.

    auto created = node->create_region("counter", 16); // Creation is blocking.
    if (!created.ok()) {
        std::cerr << created.status().message() << '\n';
        return 1;
    }
    auto region = std::move(created.value());

    // Counter 42 occupies bytes 0-7; ordinary data {7, 8} occupies bytes 8-9.
    // put_async owns the supplied buffer, including this temporary Bytes value.
    auto write = region.put_async(0, dsm::Bytes{42, 0, 0, 0, 0, 0, 0, 0, 7, 8});
    auto written = write.get(); // future.get() waits and retrieves the result once.
    if (!written.ok()) {
        std::cerr << written.message() << '\n';
        return 1;
    }

    // Submit both before waiting: these touch different bytes and are independent.
    // They depend on the initial write, so that write must finish first.
    auto read = region.get_async(8, 2);
    auto increment = region.fetch_add_async(0, 1);

    auto bytes = read.get();
    auto previous = increment.get(); // Collect both results before handling errors.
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
