#include "dsm/node.h"

#include <algorithm>
#include <iostream>
#include <limits>
#include <sstream>

namespace {
std::string error(const dsm::Status& status) {
    return "ERR " + std::to_string(static_cast<unsigned>(status.code())) + " " + status.message();
}

std::string invalid() {
    return error({dsm::ErrorCode::invalid_argument, "invalid command; type help"});
}

std::string command(dsm::Node& node, const std::string& line) {
    std::istringstream input(line);
    std::string verb, name;
    input >> verb;
    if (verb == "help")
        return "OK create NAME SIZE | open NAME | put NAME OFFSET BYTE... | "
               "get NAME OFFSET LENGTH | add NAME OFFSET INCREMENT | "
               "fill/check NAME OFFSET LENGTH BYTE | inc NAME COUNT | quit";
    if (!(input >> name)) return invalid();
    if (verb == "create") {
        std::size_t size = 0;
        if (!(input >> size)) return invalid();
        const auto result = node.create_region(name, size);
        if (!result.ok()) return error(result.status());
        return "OK " + std::to_string(result.value().owner()) + " " + std::to_string(result.value().size());
    }
    const auto opened = node.open_region(name);
    if (!opened.ok()) return error(opened.status());
    const auto& region = opened.value();
    if (verb == "open")
        return "OK " + std::to_string(region.owner()) + " " + std::to_string(region.size());
    std::size_t offset = 0;
    if (!(input >> offset)) return invalid();
    if (verb == "inc") {
        // Test helper: one handle, many atomic calls; output every old value.
        if (offset > 1000) return invalid();
        std::ostringstream out;
        out << "OK";
        for (std::size_t i = 0; i < offset; ++i) {
            const auto result = region.fetch_add(0, 1);
            if (!result.ok()) return error(result.status());
            out << ' ' << result.value();
        }
        return out.str();
    }
    if (verb == "put") {
        dsm::Bytes data;
        unsigned byte = 0;
        while (input >> byte) {
            if (byte > 255) return invalid();
            data.push_back(static_cast<std::uint8_t>(byte));
        }
        if (!input.eof()) return invalid();
        const auto result = region.put(offset, data);
        return result.ok() ? "OK" : error(result);
    }
    if (verb == "add") {
        std::uint64_t increment = 0;
        if (!(input >> increment)) return invalid();
        const auto result = region.fetch_add(offset, increment);
        return result.ok() ? "OK " + std::to_string(result.value()) : error(result.status());
    }
    std::size_t size = 0;
    if (!(input >> size)) return invalid();
    if (verb == "fill" || verb == "check") {
        unsigned byte = 0;
        if (!(input >> byte) || byte > 255 || size > 64 * 1024 * 1024) return invalid();
        if (verb == "fill") {
            const auto result = region.put(offset, dsm::Bytes(size, static_cast<std::uint8_t>(byte)));
            return result.ok() ? "OK" : error(result);
        }
        const auto result = region.get(offset, size);
        if (!result.ok()) return error(result.status());
        if (!std::all_of(result.value().begin(), result.value().end(), [byte](auto value) {
                return value == byte;
            }))
            return "ERR data mismatch";
        return "OK";
    }
    if (verb == "get") {
        const auto result = region.get(offset, size);
        if (!result.ok()) return error(result.status());
        std::ostringstream out;
        out << "OK";
        for (const auto byte : result.value()) out << ' ' << static_cast<unsigned>(byte);
        return out.str();
    }
    return invalid();
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3 || (argc == 3 && std::string(argv[2]) != "--verbose")) {
        std::cerr << "Usage: blocking_demo <config> [--verbose]\n";
        return 1;
    }
    auto started = dsm::Node::start_from_file(argv[1], argc == 3);
    if (!started.ok()) {
        std::cerr << started.status().message() << '\n';
        return 1;
    }
    auto node = std::move(started.value());
    std::cout << "READY " << node->self_id() << std::endl;
    for (std::string line; std::getline(std::cin, line);) {
        if (line == "quit") break;
        std::cout << command(*node, line) << std::endl;
    }
}
