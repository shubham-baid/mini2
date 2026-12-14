#include "dsm/node.h"

#include <charconv>
#include <chrono>
#include <iostream>
#include <map>
#include <sstream>
#include <variant>

namespace {
std::string error(const dsm::Status& status) {
    return "ERR " + std::to_string(static_cast<unsigned>(status.code())) + " " + status.message();
}
std::string invalid() {
    return error({dsm::ErrorCode::invalid_argument, "invalid command; type help"});
}
bool end(std::istringstream& input) { return (input >> std::ws).eof(); }

template<class T>
bool number(std::istringstream& input, T& value) {
    std::string token;
    if (!(input >> token)) return false;
    const auto parsed = std::from_chars(token.data(), token.data() + token.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == token.data() + token.size();
}

std::string result_text(dsm::Status result) {
    return result.ok() ? "OK" : error(result);
}
std::string result_text(dsm::Result<std::uint64_t> result) {
    return result.ok() ? "OK " + std::to_string(result.value()) : error(result.status());
}
std::string result_text(dsm::Result<dsm::Bytes> result) {
    if (!result.ok()) return error(result.status());
    std::ostringstream output;
    output << "OK";
    for (auto byte : result.value()) output << ' ' << static_cast<unsigned>(byte);
    return output.str();
}

class Console {
    using Pending = std::variant<std::future<dsm::Status>,
        std::future<dsm::Result<dsm::Bytes>>, std::future<dsm::Result<std::uint64_t>>>;
public:
    explicit Console(dsm::Node& node) : node_(node) {}
    bool quitting = false;

    std::string command(const std::string& line) {
        std::istringstream input(line);
        std::string verb, name;
        if (!(input >> verb)) return invalid();
        if (verb == "help" && end(input))
            return "OK create NAME SIZE | open NAME | put NAME OFFSET BYTE... | "
                   "get NAME OFFSET LENGTH | add NAME OFFSET INCREMENT | "
                   "pending | wait ID | wait all | quit";
        if (verb == "pending" && end(input)) {
            std::ostringstream output;
            output << "OK";
            for (auto& item : pending_) {
                const bool ready = std::visit([](auto& future) {
                    return future.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
                }, item.second);
                output << ' ' << item.first << ':' << (ready ? "ready" : "pending");
            }
            return output.str();
        }
        if (verb == "quit" && end(input)) {
            quitting = true;
            return drain() + "BYE";
        }
        if (verb == "wait") {
            if (!(input >> name) || !end(input)) return invalid();
            if (name == "all") {
                const auto count = pending_.size();
                return drain() + "OK waited " + std::to_string(count);
            }
            std::uint64_t id = 0;
            std::istringstream token(name);
            if (!number(token, id)) return invalid();
            const auto found = pending_.find(id);
            if (found == pending_.end())
                return error({dsm::ErrorCode::not_found, "unknown or already collected request ID"});
            return collect(found);
        }
        if (verb != "create" && verb != "open" && verb != "put" &&
            verb != "get" && verb != "add") return invalid();
        if (!(input >> name)) return invalid();
        if (verb == "create" || verb == "open") {
            std::size_t size = 0;
            if (verb == "create" && !number(input, size)) return invalid();
            if (!end(input)) return invalid();
            auto opened = verb == "create" ? node_.create_region(name, size) : node_.open_region(name);
            if (!opened.ok()) return error(opened.status());
            const auto info = "OK " + std::to_string(opened.value().owner()) + " " +
                              std::to_string(opened.value().size());
            regions_.insert_or_assign(name, std::move(opened.value()));
            return info;
        }
        const auto found = regions_.find(name);
        if (found == regions_.end())
            return error({dsm::ErrorCode::not_found, "create or open the region first"});
        const auto& region = found->second;
        std::size_t offset = 0;
        if (!number(input, offset)) return invalid();
        dsm::Bytes bytes;
        std::size_t length = 0;
        std::uint64_t increment = 0;
        if (verb == "put") {
            while (!end(input)) {
                unsigned byte = 0;
                if (!number(input, byte) || byte > 255) return invalid();
                if (bytes.size() == 1024 * 1024)
                    return error({dsm::ErrorCode::resource_exhausted, "put exceeds 1 MiB transfer limit"});
                bytes.push_back(static_cast<std::uint8_t>(byte));
            }
        } else if (verb == "get") {
            if (!number(input, length) || !end(input)) return invalid();
        } else if (!number(input, increment) || !end(input)) return invalid();
        // Bound retained demo results too; completed get futures own their bytes.
        if (pending_.size() == 64)
            return error({dsm::ErrorCode::would_block, "demo has 64 uncollected results; use wait"});
        const auto id = next_++;
        if (verb == "put") pending_.emplace(id, region.put_async(offset, std::move(bytes)));
        else if (verb == "get") pending_.emplace(id, region.get_async(offset, length));
        else pending_.emplace(id, region.fetch_add_async(offset, increment));
        return "SUBMITTED " + std::to_string(id);
    }

    std::string drain() {
        std::string output;
        while (!pending_.empty()) output += collect(pending_.begin()) + '\n';
        return output;
    }
private:
    std::string collect(std::map<std::uint64_t, Pending>::iterator found) {
        const auto output = "RESULT " + std::to_string(found->first) + " " +
            std::visit([](auto& future) { return result_text(future.get()); }, found->second);
        pending_.erase(found);
        return output;
    }
    dsm::Node& node_;
    std::map<std::string, dsm::Region> regions_;
    std::map<std::uint64_t, Pending> pending_;
    std::uint64_t next_ = 1;
};
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3 || (argc == 3 && std::string(argv[2]) != "--verbose")) {
        std::cerr << "Usage: async_demo <config> [--verbose]\n";
        return 1;
    }
    auto started = dsm::Node::start_from_file(argv[1], argc == 3);
    if (!started.ok()) {
        std::cerr << started.status().message() << '\n';
        return 1;
    }
    auto node = std::move(started.value());
    Console console(*node);
    std::cout << "READY " << node->self_id() << std::endl;
    for (std::string line; std::getline(std::cin, line);) {
        std::cout << console.command(line) << std::endl;
        if (console.quitting) return 0;
    }
    // EOF has the same cleanup guarantee as quit; keep Node alive while waiting.
    std::cout << console.drain() << "BYE" << std::endl;
}
