# Benchmark commands and metrics

Run from the project root. The Python driver starts **real C++ library processes** on temporary loopback ports: one owner and separate sending peers. It generates configs, warms up connections, coordinates the start, drains accepted work, checks data, and saves CSVs. Quit unused demos to reduce background load. No extra Python packages or iPerf installation are required.

Build an optimized binary for measurements (macOS/Linux):

```sh
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --config Release --parallel 2
python3 -B bench/run_local.py --binary build-release/dsm_bench --output build-release/results-smoke --quick
```

On Windows, configure `build-release` with the vcpkg toolchain from the [build guide](../README.md#2-configure-and-compile), build with `--config Release`, and use `python -B bench/run_local.py --binary build-release/Release/dsm_bench.exe --output build-release/results-smoke --quick`.

Each output directory must be **new or empty**. `--quick` uses 50 ms warmup, 250 ms scheduler runs, 64-operation 4 KiB API jobs, one repetition, and at most two bulk peers. It checks the program; it is too short for performance conclusions. A checked local Release sample is saved in [bench/results/local-smoke](results/local-smoke), with combined data, summary, and run metadata. The [repeated local run](results/local-repeated/status.json) was stopped at 62 completed cases: three full repetitions plus part of a fourth. Its metadata records the planned five repetitions. The incomplete case is excluded; the longer 4 KiB follow-up was never started. Two-computer measurement is still pending.

### Comparison A: blocking versus async

```sh
python3 -B bench/run_local.py --binary build-release/dsm_bench --output build-release/results-api --suite api
```

FIFO stays fixed. Each measured job writes the same 10,000 × 64 KiB payloads by default. Use `--api-bytes 4096` to repeat the smoke test's 4 KiB payload size with a longer job. The suite repeats each mode with payload preparation only and with four additional real body-transform passes. All modes calculate the same checksums and do the same useful work; payload preparation is included in job time.

| Mode in CSV | What happens |
|---|---|
| `blocking`, window 1 | Prepare a payload, write it, wait, then prepare the next |
| `async_wait`, window 1 | Submit async, then immediately wait; wrapper comparison |
| `async_overlap`, window 1 | Prepare the next payload while the current write is in flight |
| `async`, windows 8 / 32 | Keep several independent slots in flight; collect ready results and refill |

Compare **completed job time**, throughput, CPU, and latency together. Async modes use one submitting application thread; gRPC has its own runtime threads. The pipelined loop polls ready futures and yields, so CPU cost is part of the result. A rejected or failed API request invalidates that run rather than comparing unequal work. Change job size with `--ops N`.

### Comparison B: DRR versus SCRR-basic

```sh
python3 -B bench/run_local.py --binary build-release/dsm_bench --output build-release/results-scheduler --suite scheduler
```

Async window 32, one owner worker, and the existing limits stay fixed. DRR runs at quanta 1,024 / 8,192 / 65,536 bytes; SCRR-basic has no quantum. Only the owner's policy changes. Default workloads:

| Workload | Traffic and purpose |
|---|---|
| `tuned` | Two busy peers write 8 KiB / 1 KiB continuously; control where 8 KiB DRR should work well |
| `changing` | Eight bulk peers alternate 64 KiB / 1 KiB every 5 s; one interactive peer offers four 1 KiB writes every 20 ms |

Additional cases use the same executable:

```sh
python3 -B bench/run_local.py --binary build-release/dsm_bench --output build-release/results-extra --suite scheduler --workloads bursty,equal,overload --quanta 8192 --quick
```

`bursty` keeps bulk writes at 64 KiB alongside the interactive bursts. `equal` gives every peer continuous 8 KiB writes. `overload` offers 1 MiB writes at a fixed rate (default 100,000/s per peer), counting missed arrivals and admission rejections. Only overload uses a prebuilt checksummed body with a fresh sequence header to reduce payload-generation cost. No case retries rejected writes automatically. Final slot contents are read back and checked outside measurement; this checks final data and owner/client accounting, rather than reading back every intermediate write.

Without `--quick`, defaults are **5 s warmup, 30 s scheduler traffic, five repetitions**; API jobs finish their fixed work count instead of using 30 s. Useful options: `--bulk 8`, `--window 32` (scheduler), `--seconds 30`, `--warmup 5`, `--reps 5`, `--phase-seconds 5`, `--rate 100000` (overload). `--workloads` and `--quanta` accept comma-separated lists. Use `python3 -B bench/run_local.py --help` for options.

For repeated local measurements, add `--seed 275` to shuffle case order reproducibly within each repetition. The seed is saved in `metadata.json`; CSV row order records execution order. Without a seed, the original fixed order is retained. For the API comparison and the two main scheduler workloads together:

```sh
python3 -B bench/run_local.py --binary build-release/dsm_bench --output build-release/results-repeated --suite all --workloads tuned,changing --reps 5 --seconds 30 --warmup 5 --ops 10000 --bulk 8 --window 32 --seed 275
```

### Read the CSVs

Start with `summary.csv`: one row per case/repetition. `combined.csv` contains client, owner, and owner-per-source-peer rows; filter by `row_type` before aggregating. Each case also retains its configs, raw CSVs, and stderr logs. `metadata.json` records run arguments, platform, and binary hash. Blank cells mean not applicable. `node_policy` is that process's own scheduler; `owner_policy` is the measured destination scheduler, filled by the driver from the owner's snapshot.

| Metric | Meaning |
|---|---|
| `job_s`, `drain_s` | Total completed-job time; drain is its final wait after issuing stops |
| `completed_bytes`, `throughput_mib_s` | Successfully acknowledged payload bytes and MiB/s, including drain time |
| `latency_p50/p95/p99_us` | Successful async-entry-to-library-completion latency before promise readiness; includes library queueing/RPC, excludes application payload preparation, the blocking put wrapper's initial input copy, and delayed `future.get()`; total job time includes that copy |
| `cpu_s`, `cpu_pct`, `threads_start/end` | Whole-process CPU and thread-count snapshots; CPU 100% means one busy core and may exceed 100% |
| `owner_selection_cpu_ns_per_op` | Owner worker CPU spent selecting the next request, divided by selections; excludes transport, registry execution, expiry scanning, and diagnostics bookkeeping; platform CPU-clock resolution applies and short Windows measurements can round to zero |
| `owner_peak_queue_ops/bytes` | Peak waiting work across the owner; per-peer peaks are in `owner_peer` rows; excludes running/cleanup reservations |
| `missed_drr_visits` | DRR visits with insufficient credit to serve a request; explains small-quantum overhead |
| `rejected` | Submitted requests returning `would_block`; owner-only admission rejects are separately recorded |
| `missed_late`, `missed_window` | Intended fixed-rate arrivals the generator could not submit on time or fit in its own window; these are not library rejections |
| `arrival_lag_*`, `start_lag_us` | Delay submitting actual fixed-rate requests versus their intended arrival; launch delay from the coordinated start |
| `jain_continuous` | Byte-share fairness among continuously demanding equal-weight peers (1 means equal); blank for one peer, API jobs, and overload |
| `verified`, `errors` | Final data check and unexpected failures; the driver also matches each client's successful count/bytes to the owner's execution count/bytes |

Latency uses a bounded histogram with **10 µs buckets rounded up**, not exact individual samples. `latency_samples` counts successes; failures/rejections are separate. Values above 2 s enter an overflow bucket (`latency_overflow`); do not interpret its 2,000,010 µs marker as an exact tail latency. Warmup, metadata calls, and validation reads are excluded from the saved measurement window.

Check queue peaks before interpreting a scheduler result. Jain fairness describes achieved byte shares, not proof that every queue stayed backlogged. Small local queues and gRPC/CPU costs can hide policy differences. Compare repetitions and matched workloads, report misses/rejects alongside latency, and include cases where DRR performs well. The local sample is execution evidence, not a claim that either scheduler wins. iPerf3 can later provide a separate link-bandwidth baseline; these metrics come from actual library operations.

### Optional library diagnostics

The driver adds `metrics=true` to every generated config. Existing configs default to `false`; it is a local setting and does not affect membership matching. For an application using its own configs:

```cpp
node->reset_statistics();          // Drain previous work first.
// Submit and finish the operations to measure.
auto snapshot = node->statistics(); // Local Result<NodeStatistics>; no RPC.
```

Check `snapshot.ok()` before reading `snapshot.value()`. The snapshot contains the counters above and per-peer owner statistics. Owner byte counters use scheduler charges (put payload, get response allowance, add eight bytes, empty/metadata one unit), not wire bytes. Disabled snapshots have `enabled=false`. Data-call completion metrics cover calls reaching submission; immediate argument-validation failures are outside them. The optional counters/histogram add measurement overhead and stay enabled equally in all benchmark cases. Reset only between drained phases to keep accounting clear.

The C++ executable has `serve`, `api`, and `schedule` roles; the driver handles stdin coordination and config generation. Running it without arguments prints its options. `run_local.py` uses one computer. Use `run_clients.py` for the [two-PC API comparison](../MULTI_PC.md#4-measure-one-api-case-across-two-pcs), and `run_three_pc.py coordinate` on B plus `run_three_pc.py agent` on C for [three-PC scheduling](../MULTI_PC.md#6-compare-drr-and-scrr-across-three-pcs). A remains manually controlled; `collect_results.py` validates both workflows. C's CSV transfers automatically to B.

For three PCs, summary `job_s` and aggregate throughput use B's coordinated start-to-last-DONE interval, including notification overhead and a 1 ms rounding guard. `max_client_job_s` retains the longest local duration; `start_coordination_bound_ms` records the start-control round trip (must be at most 100 ms), and `max_client_start_lag_us` records maximum local start lateness. Local request latency never subtracts clocks from different PCs. See the linked instructions for firewall ports, repeats, collection, and limitations. These workflows have short local process checks; physical multi-PC performance remains to be measured. The current Windows/MSVC process `cpu_s`/`cpu_pct` fields should be omitted from CPU comparisons until their timer is corrected.
