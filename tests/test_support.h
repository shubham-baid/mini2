#pragma once

#include "dsm/region.h"
#include "memory.grpc.pb.h"
#include "scheduling/memory_worker.h"
#include <grpcpp/grpcpp.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::cerr << __FILE__ << ':' << __LINE__ << ": " #expression " failed\n"; \
        std::exit(1); \
    } \
} while (false)

inline dsm::detail::SchedulerOptions test_scheduler;
inline std::string test_scheduler_config;

inline void configure_test_scheduler(int argc, char** argv) {
    if (argc == 1) return; // Default suite also verifies old configs without new keys.
    CHECK(argc == 2);
    const std::string policy(argv[1]);
    CHECK(policy == "fifo" || policy == "drr" || policy == "scrr");
    test_scheduler.policy = policy == "drr" ? dsm::detail::Scheduler::drr :
        policy == "scrr" ? dsm::detail::Scheduler::scrr : dsm::detail::Scheduler::fifo;
    test_scheduler_config = "scheduler=" + policy + "\n";
}

// Unique temporary directory: tests do not depend on the working directory,
// write into the source tree, or collide with another test process.
struct ConfigFiles {
    std::filesystem::path directory;
    unsigned next = 0;
    std::vector<int> used_ports;

    ConfigFiles() {
        const auto seed = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned attempt = 0; attempt < 100; ++attempt) {
            directory = std::filesystem::temp_directory_path() /
                ("mini2-node-test-" + std::to_string(seed) + "-" + std::to_string(attempt));
            if (std::filesystem::create_directory(directory)) return;
        }
        CHECK(false);
    }
    ~ConfigFiles() {
        std::error_code ignored;
        std::filesystem::remove_all(directory, ignored);
    }
    std::string write(const std::string& content) {
        const auto path = directory / (std::to_string(next++) + ".conf");
        std::ofstream output(path, std::ios::binary);
        output << test_scheduler_config << content;
        output.close();
        CHECK(output.good());
        return path.string();
    }
    int port() {
        // Ask the OS for an available unprivileged port. Avoid fixed test ports.
        for (unsigned attempt = 0; attempt < 100; ++attempt) {
            int chosen = 0;
            grpc::ServerBuilder builder;
            builder.AddListeningPort("127.0.0.1:0", grpc::InsecureServerCredentials(), &chosen);
            dsm::wire::Memory::Service service;
            builder.RegisterService(&service);
            auto server = builder.BuildAndStart();
            CHECK(server && chosen > 0);
            server->Shutdown();
            server->Wait();
            if (std::find(used_ports.begin(), used_ports.end(), chosen) == used_ports.end()) {
                used_ports.push_back(chosen);
                return chosen;
            }
        }
        CHECK(false);
        return 0;
    }
    std::string member(dsm::PeerId id) {
        return "peer=" + std::to_string(id) + ",127.0.0.1," + std::to_string(port()) + "\n";
    }
    std::string single(dsm::PeerId id = 0) {
        return "self=" + std::to_string(id) + "\n" + member(id);
    }
};

