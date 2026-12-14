#include "dsm/node.h"
#include "bench_util.h"

#include <algorithm>
#include <chrono>
#include <future>
#include <iostream>
#include <optional>
#include <set>

namespace {
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
using namespace std::chrono_literals;

struct Options {
    std::string command, config, csv, run = "run", mode = "async", workload = "changing", role = "bulk";
    unsigned owner = 0, window = 32, bytes = 65536, compute = 0, ops = 10000, burst = 4, period = 20000, rate = 100000;
    double seconds = 30, warmup = 5, phase = 5;
    bool coordinated = false, bytes_set = false, window_set = false;
};
unsigned integer(const std::string& text) {
    unsigned value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
        throw std::runtime_error("invalid unsigned integer: " + text);
    return value;
}
double positive(const std::string& text) {
    std::size_t end = 0; const auto value = std::stod(text, &end);
    if (end != text.size() || !std::isfinite(value) || value < 0 || value > 86400)
        throw std::runtime_error("invalid duration: " + text);
    return value;
}
Options parse(int argc, char** argv) {
    if (argc < 3) throw std::runtime_error(
        "Usage: dsm_bench serve|api|schedule CONFIG --csv FILE [--owner ID --run-id ID --coordinated]\n"
        "api: --mode blocking|async_wait|async_overlap|async --ops N --bytes N --window N --compute-rounds N\n"
        "schedule: --workload tuned|changing|bursty|equal|overload --role bulk|interactive|equal --seconds N\n"
        "common: --warmup N; schedule: --phase-seconds N --burst N --period-us N --rate N");
    Options o; o.command = argv[1]; o.config = argv[2];
    if (o.command != "serve" && o.command != "api" && o.command != "schedule")
        throw std::runtime_error("unknown benchmark command");
    std::set<std::string> seen;
    for (int i = 3; i < argc; ++i) {
        const std::string key(argv[i]);
        if (!seen.insert(key).second) throw std::runtime_error("duplicate option: " + key);
        if (key == "--coordinated") { o.coordinated = true; continue; }
        if (++i == argc) throw std::runtime_error("missing value: " + key);
        const std::string value(argv[i]);
        if (key == "--csv") o.csv = value;
        else if (key == "--run-id") o.run = value;
        else if (key == "--owner") o.owner = integer(value);
        else if (key == "--mode") o.mode = value;
        else if (key == "--workload") o.workload = value;
        else if (key == "--role") o.role = value;
        else if (key == "--window") { o.window = integer(value); o.window_set = true; }
        else if (key == "--bytes") { o.bytes = integer(value); o.bytes_set = true; }
        else if (key == "--compute-rounds") o.compute = integer(value);
        else if (key == "--ops") o.ops = integer(value);
        else if (key == "--burst") o.burst = integer(value);
        else if (key == "--period-us") o.period = integer(value);
        else if (key == "--rate") o.rate = integer(value);
        else if (key == "--seconds") o.seconds = positive(value);
        else if (key == "--warmup") o.warmup = positive(value);
        else if (key == "--phase-seconds") o.phase = positive(value);
        else throw std::runtime_error("unknown option: " + key);
    }
    if (o.csv.empty()) throw std::runtime_error("--csv is required");
    if (o.command == "api") {
        if (o.mode != "blocking" && o.mode != "async_wait" && o.mode != "async_overlap" && o.mode != "async")
            throw std::runtime_error("unknown API mode");
        if (o.mode != "async") {
            if (o.window_set && o.window != 1) throw std::runtime_error("this API mode requires window 1");
            o.window = 1;
        }
    }
    if (o.command == "schedule") {
        if (o.workload != "tuned" && o.workload != "changing" && o.workload != "bursty" &&
            o.workload != "equal" && o.workload != "overload") throw std::runtime_error("unknown workload");
        if (o.role != "bulk" && o.role != "interactive" && o.role != "equal") throw std::runtime_error("unknown role");
        if (!o.bytes_set) o.bytes = o.workload == "tuned" || o.workload == "equal" ? 8192 :
            o.workload == "overload" ? 1048576 : 65536;
        if (o.role == "interactive" && o.workload != "equal" && o.workload != "overload") o.bytes = 1024;
        o.mode = "async";
    }
    if (!o.window || o.window > 64 || o.bytes < 16 || o.bytes > 1048576 || !o.ops ||
        !o.burst || o.burst > 64 || !o.period || !o.rate || o.rate > 1000000 ||
        o.seconds < 0.001 || o.phase < 0.001 || (o.warmup > 0 && o.warmup < 0.001) || o.compute > 100)
        throw std::runtime_error("invalid size, window, duration, or work setting");
    if (o.command == "api" && std::uint64_t(o.window) * o.bytes > 8 * 1024 * 1024)
        throw std::runtime_error("API comparison window exceeds the 8 MiB peer budget");
    return o;
}
void require(const dsm::Status& status) {
    if (!status.ok()) throw std::runtime_error(std::to_string(unsigned(status.code())) + ": " + status.message());
}
double seconds(Time start, Time end) { return std::chrono::duration<double>(end - start).count(); }
Time after(Time start, double duration) {
    return start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(duration));
}
Time scheduled_time(std::int64_t unix_ms) {
    const auto wall = std::chrono::system_clock::time_point(std::chrono::milliseconds(unix_ms));
    return Clock::now() + std::chrono::duration_cast<Clock::duration>(wall - std::chrono::system_clock::now());
}
Time start_signal(bool coordinated) {
    if (!coordinated) return Clock::now();
    std::string line, verb; std::getline(std::cin, line); std::istringstream input(line);
    std::int64_t unix_ms = 0; std::string extra;
    if (!(input >> verb >> unix_ms) || verb != "start" || (input >> extra))
        throw std::runtime_error("expected start UNIX_MILLISECONDS");
    const auto target = scheduled_time(unix_ms);
    std::this_thread::sleep_until(target);
    return target;
}
void store64(dsm::Bytes& data, std::size_t offset, std::uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) data[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
}
dsm::Bytes payload(std::uint64_t sequence, unsigned peer, unsigned bytes, unsigned rounds) {
    dsm::Bytes data(bytes);
    store64(data, 0, sequence);
    for (std::size_t i = 16; i < bytes; ++i) data[i] = static_cast<std::uint8_t>((sequence * 17 + peer * 31 + i) % 251);
    for (unsigned round = 0; round < rounds; ++round)
        for (std::size_t i = 16; i < bytes; ++i) data[i] = static_cast<std::uint8_t>((data[i] * 33 + i + round) % 251);
    std::uint64_t checksum = 14695981039346656037ULL;
    for (std::size_t i = 16; i < bytes; ++i) { checksum ^= data[i]; checksum *= 1099511628211ULL; }
    store64(data, 8, checksum);
    return data;
}
bench::Row base_row(const Options& o, const dsm::Node& node, const dsm::NodeStatistics& stats) {
    bench::Row row{{"run_id", o.run}, {"node_id", std::to_string(node.self_id())},
        {"node_policy", stats.scheduler}, {"quantum", std::to_string(stats.quantum)}};
    if (o.command == "serve") { row["role"] = "owner"; return row; }
    const bench::Row settings{
        {"owner_id", std::to_string(o.owner)}, {"api_mode", o.command == "api" ? o.mode : "async"},
        {"workload", o.command == "api" ? "fixed_job" : o.workload}, {"role", o.role},
        {"window", std::to_string(o.window)}, {"bytes", std::to_string(o.bytes)},
        {"compute_rounds", std::to_string(o.compute)}, {"warmup_s", bench::numeric(o.warmup)}};
    row.insert(settings.begin(), settings.end());
    if (o.command == "api") row["ops_target"] = std::to_string(o.ops);
    else {
        row["duration_s"] = bench::numeric(o.seconds);
        if (o.workload == "changing") row["phase_s"] = bench::numeric(o.phase);
        if (o.workload == "bursty" || (o.workload == "changing" && o.role == "interactive")) {
            row["burst"] = std::to_string(o.burst); row["period_us"] = std::to_string(o.period);
        }
        if (o.workload == "overload") row["rate"] = std::to_string(o.rate);
    }
    return row;
}
dsm::NodeStatistics statistics(const dsm::Node& node) {
    auto result = node.statistics(); require(result.status());
    if (!result.value().enabled) throw std::runtime_error("benchmark requires metrics=true in this node's config");
    return std::move(result.value());
}
int serve(dsm::Node& node, const Options& o) {
    statistics(node);
    std::cout << "READY " << node.self_id() << std::endl;
    Time start{}; std::clock_t cpu = 0; unsigned threads = 0; bool active = false;
    for (std::string line; std::getline(std::cin, line);) {
        if ((line == "begin" || line.rfind("begin ", 0) == 0) && !active) {
            threads = bench::thread_count(); node.reset_statistics(); start = Clock::now();
            if (line != "begin") {
                std::istringstream input(line.substr(6)); std::int64_t epoch = 0; std::string extra;
                if (!(input >> epoch) || (input >> extra)) throw std::runtime_error("invalid begin timestamp");
                start = scheduled_time(epoch); std::this_thread::sleep_until(start);
            }
            cpu = std::clock();
            active = true; std::cout << "OK begin" << std::endl;
        } else if (line == "end" && active) {
            const auto end = Clock::now(); const auto used = double(std::clock() - cpu) / CLOCKS_PER_SEC;
            const auto stats = statistics(node); auto row = base_row(o, node, stats);
            row["row_type"] = "owner"; row["owner_id"] = std::to_string(node.self_id());
            row["owner_policy"] = stats.scheduler; row["job_s"] = bench::numeric(seconds(start, end));
            row["cpu_s"] = bench::numeric(used); row["cpu_pct"] = bench::numeric(100 * used / seconds(start, end));
            row["threads_start"] = std::to_string(threads); row["threads_end"] = std::to_string(bench::thread_count());
            row["queue_peak_ops"] = std::to_string(stats.peak_queued_operations);
            row["queue_peak_bytes"] = std::to_string(stats.peak_queued_bytes);
            row["selections"] = std::to_string(stats.selections);
            row["selection_cpu_ns"] = std::to_string(stats.selection_cpu_ns);
            row["queue_wait_ns"] = std::to_string(stats.queue_wait_ns);
            row["missed_drr_visits"] = std::to_string(stats.missed_drr_visits);
            bench::write_csv(o.csv, row);
            for (const auto& peer : stats.peers) {
                auto detail = row; detail["row_type"] = "owner_peer";
                detail["source_peer"] = std::to_string(peer.peer);
                detail["owner_executed_ops"] = std::to_string(peer.executed_operations);
                detail["owner_executed_bytes"] = std::to_string(peer.executed_bytes);
                detail["owner_rejected"] = std::to_string(peer.rejected);
                detail["owner_skipped"] = std::to_string(peer.skipped_queued);
                detail["queue_peak_ops"] = std::to_string(peer.peak_queued_operations);
                detail["queue_peak_bytes"] = std::to_string(peer.peak_queued_bytes);
                bench::write_csv(o.csv, detail);
            }
            active = false; std::cout << "OK end" << std::endl;
        } else if (line == "quit") { std::cout << "BYE" << std::endl; return 0; }
        else throw std::runtime_error("owner commands: begin, end, quit");
    }
    return 0;
}

struct Last { std::uint64_t sequence = 0; unsigned bytes = 0; };
struct Slot { std::future<dsm::Status> future; std::uint64_t sequence = 0; unsigned bytes = 0; bool busy = false; };
struct Counts {
    std::uint64_t offered = 0, submitted = 0, completed = 0, bytes = 0, rejected = 0;
    std::uint64_t missed_late = 0, missed_window = 0, errors = 0, lag_sum = 0, lag_max = 0;
    double elapsed = 0, drain = 0, start_lag = 0;
};

class Workload {
public:
    Workload(dsm::Node& node, dsm::Region region, const Options& options)
        : node_(node), region_(std::move(region)), o_(options), slots_(o_.window), last_(o_.window) {
        // Overload stresses admission, rather than timing repeated body generation.
        if (o_.command == "schedule" && o_.workload == "overload")
            overload_body_ = payload(0, node_.self_id(), o_.bytes, o_.compute);
    }
    Counts run(Time start, bool warmup) {
        Counts count;
        const auto stop = after(start, warmup ? o_.warmup : o_.seconds);
        const bool job = o_.command == "api" && !warmup;
        const bool fixed_rate = o_.command == "schedule" &&
            (o_.workload == "overload" || (o_.role == "interactive" && o_.workload != "tuned" && o_.workload != "equal"));
        const auto period = std::chrono::nanoseconds(o_.workload == "overload" ? 1000000000ULL / o_.rate : std::uint64_t(o_.period) * 1000);
        const unsigned burst = o_.workload == "overload" ? 1 : o_.burst;
        const auto window_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(stop - start).count();
        const std::uint64_t events = window_ns > 0 ? (std::uint64_t(window_ns) - 1) / period.count() + 1 : 0;
        std::uint64_t next_event = 0;
        unsigned active = 0;
        Time issuing_end{};
        std::optional<dsm::Bytes> prepared;
        count.start_lag = std::max(0.0, seconds(start, Clock::now()) * 1e6);
        auto finish = [&](unsigned index, dsm::Status status) {
            auto& slot = slots_[index]; slot.busy = false; --active;
            if (status.ok()) {
                ++count.completed; count.bytes += slot.bytes;
                last_[index] = {slot.sequence, slot.bytes};
            } else if (status.code() == dsm::ErrorCode::would_block) {
                ++count.rejected;
                if (o_.command == "api") ++count.errors; // Unequal work invalidates an API comparison.
            } else ++count.errors; // Stop issuing after uncertain mutations; never reuse their slots.
        };
        auto submit = [&](unsigned index, Time intended) {
            auto& slot = slots_[index]; slot.sequence = sequence_++;
            const auto elapsed = std::max(0.0, seconds(start, Clock::now()));
            slot.bytes = size(elapsed);
            auto data = prepared ? std::move(*prepared) : make_payload(slot.sequence, slot.bytes);
            prepared.reset();
            slot.busy = true; ++active; ++count.submitted;
            const auto lag = std::max<std::int64_t>(0, std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - intended).count());
            if (fixed_rate) { count.lag_sum += lag; count.lag_max = std::max(count.lag_max, std::uint64_t(lag)); }
            const auto offset = std::size_t(index) * stride();
            if (o_.command == "api" && o_.mode == "blocking") {
                finish(index, region_.put(offset, data));
            } else {
                slot.future = region_.put_async(offset, std::move(data));
                if (o_.command == "api" && o_.mode == "async_wait") finish(index, slot.future.get());
                else if (o_.command == "api" && o_.mode == "async_overlap") {
                    if ((job && count.submitted < o_.ops) || (!job && Clock::now() < stop))
                        prepared = payload(sequence_, node_.self_id(), o_.bytes, o_.compute);
                    finish(index, slot.future.get());
                }
            }
        };
        for (;;) {
            bool progressed = false;
            for (unsigned i = 0; i < slots_.size(); ++i) {
                auto& slot = slots_[i];
                if (slot.busy && slot.future.wait_for(0s) == std::future_status::ready) {
                    finish(i, slot.future.get()); progressed = true;
                }
            }
            const auto now = Clock::now();
            const bool issuing = count.errors == 0 && (job ? count.submitted < o_.ops : now < stop);
            if (!issuing && issuing_end == Time{}) issuing_end = now;
            if (!issuing && active == 0) break;
            if (issuing && fixed_rate) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(now - start).count();
                const auto event = std::min(events - 1, std::uint64_t(std::max<std::int64_t>(0, elapsed)) / period.count());
                if (event >= next_event) {
                    count.offered += (event - next_event) * burst;
                    count.missed_late += (event - next_event) * burst;
                    const auto intended = start + period * event;
                    for (unsigned n = 0; n < burst; ++n) {
                        ++count.offered;
                        const auto free = std::find_if(slots_.begin(), slots_.end(), [](const auto& slot) { return !slot.busy; });
                        if (free == slots_.end()) ++count.missed_window;
                        else submit(unsigned(free - slots_.begin()), intended);
                    }
                    next_event = event + 1; progressed = true;
                }
            } else if (issuing) {
                for (unsigned i = 0; i < slots_.size() && count.errors == 0; ++i) {
                    if ((job && count.submitted == o_.ops) || (!job && Clock::now() >= stop)) break;
                    if (!slots_[i].busy) { ++count.offered; submit(i, Clock::now()); progressed = true; }
                }
            }
            if (!progressed) std::this_thread::yield();
        }
        if (fixed_rate && next_event < events) {
            const auto remaining = (events - next_event) * burst;
            count.offered += remaining; count.missed_late += remaining;
        }
        const auto end = Clock::now();
        count.elapsed = seconds(start, end);
        count.drain = issuing_end == Time{} ? 0 : seconds(issuing_end, end);
        return count;
    }
    bool verify() {
        for (unsigned i = 0; i < last_.size(); ++i) if (last_[i].bytes) {
            auto read = region_.get(std::size_t(i) * stride(), last_[i].bytes);
            if (!read.ok() || read.value() != make_payload(last_[i].sequence, last_[i].bytes)) return false;
        }
        return true;
    }
private:
    dsm::Bytes make_payload(std::uint64_t sequence, unsigned bytes) const {
        if (overload_body_.empty()) return payload(sequence, node_.self_id(), bytes, o_.compute);
        auto data = overload_body_;
        store64(data, 0, sequence);
        return data;
    }
    unsigned size(double elapsed) const {
        if (o_.command == "api" || o_.workload == "equal" || o_.workload == "overload") return o_.bytes;
        if (o_.role == "interactive") return 1024;
        if (o_.workload == "changing" && unsigned(elapsed / o_.phase) % 2) return 1024;
        return o_.bytes;
    }
    unsigned stride() const { return std::max(o_.bytes, 1024U); }
    dsm::Node& node_;
    dsm::Region region_;
    const Options& o_;
    std::vector<Slot> slots_;
    std::vector<Last> last_;
    dsm::Bytes overload_body_;
    std::uint64_t sequence_ = 1;
};

int client(dsm::Node& node, const Options& o) {
    statistics(node);
    if (node.self_id() == o.owner) throw std::runtime_error("benchmark client must use a remote owner");
    std::string name;
    for (unsigned i = 0; i < 100000; ++i) {
        name = "bench." + o.run + "." + std::to_string(node.self_id()) + "." + std::to_string(i);
        auto owner = node.owner_of(name); require(owner.status());
        if (owner.value() == o.owner) break;
    }
    const auto region_size = std::size_t(o.window) * std::max(o.bytes, 1024U);
    auto region = node.create_region(name, region_size); require(region.status());
    Workload workload(node, std::move(region.value()), o);
    if (o.warmup > 0) {
        const auto warm = workload.run(Clock::now(), true);
        if (warm.errors) throw std::runtime_error("warmup failed");
    }
    node.reset_statistics();
    std::cout << "READY " << node.self_id() << std::endl;
    const auto threads = bench::thread_count();
    const auto start = start_signal(o.coordinated);
    const auto cpu_start = std::clock();
    const auto counts = workload.run(start, false);
    const auto cpu = double(std::clock() - cpu_start) / CLOCKS_PER_SEC;
    const auto stats = statistics(node);
    if (o.coordinated) {
        std::cout << "DONE " << node.self_id() << std::endl;
        std::string command; std::getline(std::cin, command);
        if (command != "verify") throw std::runtime_error("expected verify after owner statistics are saved");
    }
    const bool verified = counts.errors == 0 && workload.verify();
    auto row = base_row(o, node, stats);
    row["row_type"] = "client"; row["source_peer"] = std::to_string(node.self_id());
    row["job_s"] = bench::numeric(counts.elapsed); row["drain_s"] = bench::numeric(counts.drain);
    row["cpu_s"] = bench::numeric(cpu); row["cpu_pct"] = bench::numeric(100 * cpu / counts.elapsed);
    row["threads_start"] = std::to_string(threads); row["threads_end"] = std::to_string(bench::thread_count());
    row["offered"] = std::to_string(counts.offered); row["submitted"] = std::to_string(counts.submitted);
    row["completed"] = std::to_string(counts.completed); row["completed_bytes"] = std::to_string(counts.bytes);
    row["throughput_mib_s"] = bench::numeric(counts.bytes / (1048576.0 * counts.elapsed));
    row["ops_per_s"] = bench::numeric(counts.completed / counts.elapsed);
    row["rejected"] = std::to_string(counts.rejected); row["missed_late"] = std::to_string(counts.missed_late);
    row["missed_window"] = std::to_string(counts.missed_window); row["errors"] = std::to_string(counts.errors);
    row["arrival_lag_mean_us"] = bench::numeric(counts.submitted ? double(counts.lag_sum) / counts.submitted : 0);
    row["arrival_lag_max_us"] = std::to_string(counts.lag_max); row["start_lag_us"] = bench::numeric(counts.start_lag);
    row["latency_samples"] = std::to_string(stats.client_success);
    row["latency_p50_us"] = std::to_string(stats.latency_p50_us);
    row["latency_p95_us"] = std::to_string(stats.latency_p95_us);
    row["latency_p99_us"] = std::to_string(stats.latency_p99_us);
    row["latency_overflow"] = std::to_string(stats.latency_overflow); row["verified"] = verified ? "1" : "0";
    bench::write_csv(o.csv, row);
    std::cout << "FINISHED " << node.self_id() << std::endl;
    return verified ? 0 : 2;
}
}  // namespace

int main(int argc, char** argv) {
    try {
        const auto options = parse(argc, argv);
        auto started = dsm::Node::start_from_file(options.config); require(started.status());
        auto node = std::move(started.value());
        return options.command == "serve" ? serve(*node, options) : client(*node, options);
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
