#pragma once

#include <array>
#include <charconv>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <stdexcept>
#include <thread>
#ifdef __APPLE__
#include <mach/mach.h>
#include <unistd.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#else
#include <unistd.h>
#endif

namespace bench {
inline unsigned thread_count() {
#ifdef __APPLE__
    thread_act_array_t threads;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) return 0;
    for (unsigned i = 0; i < count; ++i) mach_port_deallocate(mach_task_self(), threads[i]);
    vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(threads), count * sizeof(thread_t));
    return count;
#elif defined(_WIN32)
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    THREADENTRY32 entry{}; entry.dwSize = sizeof(entry);
    unsigned count = 0;
    if (Thread32First(snapshot, &entry)) do {
        if (entry.th32OwnerProcessID == GetCurrentProcessId()) ++count;
    } while (Thread32Next(snapshot, &entry));
    CloseHandle(snapshot);
    return count;
#else
    std::ifstream input("/proc/self/status");
    for (std::string key; input >> key;) {
        if (key == "Threads:") { unsigned count = 0; input >> count; return count; }
        std::string ignored; std::getline(input, ignored);
    }
    return 0;
#endif
}
inline std::string host() {
    char name[256]{};
#ifdef _WIN32
    DWORD size = sizeof(name); GetComputerNameA(name, &size);
#else
    gethostname(name, sizeof(name) - 1);
#endif
    return name;
}
inline std::string csv_field(const std::string& value) {
    if (value.find_first_of(",\"\r\n") == std::string::npos) return value;
    std::string escaped = "\"";
    for (char c : value) { if (c == '"') escaped += '"'; escaped += c; }
    return escaped + '"';
}
using Row = std::map<std::string, std::string>;
inline const std::string columns =
    "schema,run_id,row_type,source_peer,node_id,owner_id,api_mode,workload,role,node_policy,owner_policy,quantum,window,bytes,compute_rounds,ops_target,duration_s,warmup_s,phase_s,burst,period_us,rate,job_s,drain_s,cpu_s,cpu_pct,threads_start,threads_end,offered,submitted,completed,completed_bytes,throughput_mib_s,ops_per_s,rejected,missed_late,missed_window,errors,arrival_lag_mean_us,arrival_lag_max_us,start_lag_us,latency_samples,latency_p50_us,latency_p95_us,latency_p99_us,latency_overflow,verified,queue_peak_ops,queue_peak_bytes,selections,selection_cpu_ns,queue_wait_ns,missed_drr_visits,owner_executed_ops,owner_executed_bytes,owner_rejected,owner_skipped,build,host,hardware_threads,compiler";
inline std::string numeric(double value) {
    std::ostringstream out; out << std::setprecision(12) << value; return out.str();
}
inline void write_csv(const std::string& path, Row row) {
    row["schema"] = "1"; row["host"] = host();
    row["hardware_threads"] = std::to_string(std::thread::hardware_concurrency());
#ifdef NDEBUG
    row["build"] = "Release";
#else
    row["build"] = "Debug";
#endif
#ifdef _MSC_VER
    row["compiler"] = "MSVC " + std::to_string(_MSC_VER);
#else
    row["compiler"] = __VERSION__;
#endif
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent);
    const bool existing = std::filesystem::exists(path) && std::filesystem::file_size(path) != 0;
    if (existing) {
        std::ifstream input(path); std::string header; std::getline(input, header);
        if (header != columns) throw std::runtime_error("CSV header mismatch: " + path);
    }
    std::ofstream output(path, std::ios::app);
    if (!output) throw std::runtime_error("cannot write CSV: " + path);
    if (!existing) output << columns << '\n';
    std::istringstream header(columns);
    bool first = true;
    for (std::string key; std::getline(header, key, ',');) {
        if (!first) output << ',';
        first = false; output << csv_field(row[key]);
    }
    output << '\n';
    if (!output) throw std::runtime_error("CSV write failed: " + path);
}
}  // namespace bench
