#include "scheduling/fair_queue.h"

#include <charconv>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3 || (std::string(argv[1]) != "drr" && std::string(argv[1]) != "scrr") ||
        (std::string(argv[1]) == "scrr" && argc != 2)) {
        std::cerr << "Usage: scheduler_trace drr [quantum-bytes] | scrr\n";
        return 1;
    }
    const bool drr = std::string(argv[1]) == "drr";
    std::uint64_t quantum = 8192;
    if (argc == 3) {
        const std::string text(argv[2]);
        const auto result = std::from_chars(text.data(), text.data() + text.size(), quantum);
        if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
            std::cerr << "Invalid quantum\n";
            return 1;
        }
    }
    try {
        using namespace dsm::detail;
        FairQueue queue(drr ? FairPolicy::drr : FairPolicy::scrr_basic, quantum);
        for (unsigned i = 0; i < 8; ++i) {
            const auto status = queue.enqueue({i + 1, 0, 8192});
            if (!status.ok()) { std::cerr << status.message() << '\n'; return 1; }
        }
        for (unsigned i = 0; i < 64; ++i) {
            const auto status = queue.enqueue({i + 100, 1, 1024});
            if (!status.ok()) { std::cerr << status.message() << '\n'; return 1; }
        }
        std::cout << "Policy trace only (no memory/RPC operations); all values are bytes.\n"
                  << "Peer 0: 8 KiB requests; peer 1: 1 KiB requests.\n"
                  << "step peer bytes tag credit C_before C_after visit_end\n";
        for (unsigned step = 1; step <= 30; ++step) {
            const auto selected = queue.pop();
            if (!selected) break;
            const auto& value = *selected;
            std::cout << step << ' ' << value.request.peer << ' ' << value.request.bytes << ' ';
            if (drr) std::cout << "- " << value.credit << " - - ";
            else std::cout << value.tag << " - " << value.clock_before << ' ' << value.clock_after << ' ';
            std::cout << (value.visit_ended ? "yes" : "no") << '\n';
        }
        std::cout << "Missed DRR visits: " << queue.missed_visits() << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
