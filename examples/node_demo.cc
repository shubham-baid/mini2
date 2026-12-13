#include "dsm/node.h"

#include <iostream>
#include <utility>

namespace {
int fail(const dsm::Status& status) {
    std::cerr << status.message() << '\n';
    return 1;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) {
        std::cerr << "Usage: node_demo <config> [region-name]\n";
        return 1;
    }
    auto started = dsm::Node::start_from_file(argv[1]);
    if (!started.ok()) return fail(started.status());
    auto node = std::move(started.value());
    const std::string name = argc == 3 ? argv[2] : "shared.data";
    const auto owner = node->owner_of(name);
    if (!owner.ok()) return fail(owner.status());
    std::cout << "Self: " << node->self_id() << "; peers: " << node->peer_count()
              << "\nRegion: " << name << "; owner: " << owner.value() << '\n';
    auto created = node->create_region(name, 8);
    if (!created.ok()) return fail(created.status());
    auto region = std::move(created.value());
    const auto written = region.put(0, dsm::Bytes{42, 0, 0, 0, 0, 0, 0, 0});
    if (!written.ok()) return fail(written);
    const auto snapshot = region.get(0, 8);
    if (!snapshot.ok()) return fail(snapshot.status());
    std::cout << "Read first byte: " << static_cast<unsigned>(snapshot.value()[0]) << '\n';
    const auto previous = region.fetch_add(0, 1);
    if (!previous.ok()) return fail(previous.status());
    const auto reopened = node->open_region(name);
    if (!reopened.ok()) return fail(reopened.status());
    const auto current = reopened.value().fetch_add(0, 0);
    if (!current.ok()) return fail(current.status());
    std::cout << "Counter: " << previous.value() << " -> " << current.value() << '\n';
}
