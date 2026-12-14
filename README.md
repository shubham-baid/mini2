# Mini2: Installation and Build Guide

C++17 distributed shared-memory library. Supports local and remote create/open, put/get, and atomic counters through `Node` and `Region`, including **blocking and async data operations**. Each node has a gRPC listener, selectable FIFO/DRR/SCRR scheduling, one memory worker, and one deadline watcher.


## 1. Install dependencies

| Dependency | Purpose |
|---|---|
| C++17 compiler and build tools | Apple Clang/Make, GCC/Make, or MSVC/Visual Studio |
| CMake 3.16+ | Configure, compile, and run CTest |
| gRPC C++ and Protobuf | RPC runtime, `grpc_cpp_plugin`, and `protoc` |
| Python 3 | Standard-library test and benchmark drivers; not a library runtime dependency |

Install gRPC and Protobuf together using the same package manager. CMake generates protocol sources in the build directory; do not copy generated files from `play/`.

### macOS

Install Apple's command-line tools if needed, then dependencies using [Homebrew](https://brew.sh/):

```sh
xcode-select --install
brew install cmake grpc protobuf python
```

### Windows (x64)

Install [Visual Studio/Build Tools](https://learn.microsoft.com/en-us/cpp/build/vscpp-step-0-installation) with **Desktop development with C++**, a Windows SDK, CMake, Git, and Python 3. Open Developer PowerShell for Visual Studio.

Install dependencies using [vcpkg](https://learn.microsoft.com/en-us/vcpkg/get_started/get-started), or use an existing vcpkg installation:

```powershell
git clone https://github.com/microsoft/vcpkg.git "$env:USERPROFILE\vcpkg"
& "$env:USERPROFILE\vcpkg\bootstrap-vcpkg.bat"
& "$env:USERPROFILE\vcpkg\vcpkg.exe" install grpc:x64-windows
```

The gRPC package brings matching Protobuf tools and libraries. See the Windows configure command below.

### Ubuntu / Debian

```sh
sudo apt update
sudo apt install build-essential cmake libgrpc++-dev libprotobuf-dev protobuf-compiler protobuf-compiler-grpc python3
```

## 2. Configure and compile

Run from the project root containing `CMakeLists.txt`.

macOS/Linux:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --config Debug --parallel 4
```

Windows with vcpkg, from the project root:

```powershell
cmake -S . -B build "-DCMAKE_TOOLCHAIN_FILE=$env:USERPROFILE/vcpkg/scripts/buildsystems/vcpkg.cmake" -DVCPKG_TARGET_TRIPLET=x64-windows
cmake --build build --config Debug --parallel 4
```

Visual Studio selects Debug through `--config Debug`. Use a fresh build directory when changing the compiler, generator, or dependency toolchain.

## 3. Run the tests

```sh
ctest --test-dir build -C Debug --output-on-failure
```

Expected: all **21 CTest entries** pass. The suite families below include five repeated under DRR and SCRR (suffixes `_drr` and `_scrr`), alongside their default-FIFO runs.

- `region_registry`: local bounds, snapshots, and concurrent memory access.
- `node`: config/scheduler validation, mixed-policy peers, deterministic ownership, handles, listener conflicts, and protocol/config rejection.
- `failure_handling`: lost/delayed replies, async progress while a reply is held back, discarded futures, and shutdown with calls in progress (including expired shutdown grace).
- `async_operations`: local/remote API equivalence, ready validation errors, owned buffers, pipelined counters, and FIFO execution on one worker.
- `limits_deadlines`: sender/owner overload, byte reservations for writes and reads, per-peer isolation across connections, expired queued mutations, capacity recovery, and local deadlines during shutdown.
- `scheduling_trace`: deterministic DRR/SCRR decisions, byte credits, virtual clocks, size changes, reactivation without starvation, and cancellation without charging skipped work. Needs no network listeners.
- `worker_policies`: executes real memory work in each policy's expected order; checks DRR quantum selection, expired/canceled work, queue reuse, and shutdown. Needs no network listeners.
- `network_two_process`: starts two real peers on temporary loopback ports; checks bidirectional remote access, 400 concurrent increments with unique results, a 5 MiB region accessed in 1 MiB chunks, oversized-transfer rejection, an abruptly killed owner, and a stalled endpoint's deadline.
- `async_two_process`: drives the interactive async console; checks manual result collection, pipelined counters, local/remote memory, invalid commands, and cleanup on quit/EOF.
- `metrics`: checks counters, histogram/reset behavior, remote owner accounting under every policy, and latency independent of when the future is collected.
- `benchmark_csv`: short real-process API and scheduler runs, including overload; checks CSV counts, completed bytes, data verification, and policy labels.

Tests need permission to listen on loopback. They clean up their peer processes automatically. To build without Python/tests, configure with `-DBUILD_TESTING=OFF`.

To run only the failure checks:

```sh
ctest --test-dir build -C Debug -R '^failure_handling' --output-on-failure
```

To run only overload and deadline checks:

```sh
ctest --test-dir build -C Debug -R '^limits_deadlines' --output-on-failure
```

To run just the scheduling logic tests:

```sh
ctest --test-dir build -C Debug -R '^scheduling_trace$' --output-on-failure
```

To check the worker and DRR/SCRR integration matrix:

```sh
ctest --test-dir build -C Debug -R 'worker_policies|_(drr|scrr)$' --output-on-failure
```

## 4. Run two local peers

Open two terminals in the project root.

**Terminal A:**

```sh
./build/peer_demo examples/peer0.conf
```

**Terminal B:**

```sh
./build/peer_demo examples/peer1.conf
```

Wait for `READY 0` and `READY 1`. On Windows with Visual Studio, use `.\build\Debug\peer_demo.exe` with the same config argument.

Enter these commands in order:

| Terminal | Command | Expected reply |
|---|---|---|
| B | `create shared.data 16` | `OK 0 16` (owner 0, size 16) |
| B | `put shared.data 0 1 2 3 4` | `OK` |
| A | `get shared.data 0 4` | `OK 1 2 3 4` |
| A | `create counter 8` | `OK 1 8` (owner 1, size 8) |
| A | `add counter 0 1` | `OK 0` (old value) |
| B | `add counter 0 1` | `OK 1` (old value) |
| A | `get counter 0 8` | `OK 2 0 0 0 0 0 0 0` |

This exercises remote operations in both directions. The console uses the same public APIs as an application and opens handles as needed. `put` accepts decimal bytes, not C++ objects. Type `help` for commands, `open NAME` to inspect a region, and `quit` in each terminal to stop cleanly. Errors are printed as `ERR <code> <message>`.

Memory lives in the owner process. Restarting a peer loses its regions. The console uses blocking APIs; remote calls in both API styles have a two-second deadline and no automatic retries. A failed RPC after sending a mutation can leave its outcome unknown. The transport currently uses trusted-network communication without TLS or authentication.

For example, `add counter 0 1` can increment the counter even if its reply is lost. An error does not undo that increment; blindly retrying can increment twice. Validation errors such as an invalid range reject the operation before modifying memory. API callers inspect `status().code()` on a failed `Result`, or `code()` on a `Status`.

Keep the `Node` alive until its futures finish. Destroying it closes its listener and makes new handle calls return `node_closed`. Accepted local work is drained, and outstanding RPCs retain their state through cleanup. Incoming RPCs get a two-second shutdown grace period, then cancellation; shutdown joins the worker before freeing storage.

### Config files

```text
self=0
peer=0,127.0.0.1,50051
peer=1,127.0.0.1,50052
```

Each config has a different `self` ID and the **same complete peer list**. IDs are unsigned 32-bit integers, ports are 1-65535, and self must appear in the list. Duplicate IDs/endpoints, empty hosts, and unknown keys are rejected. Spaces, `#` comments, and Windows line endings are accepted.

Owner lookup uses a stable hash of the name over peers sorted by ID; file order does not matter. Requests carry the peer list and protocol version, which the owner checks before accessing memory. Startup does not wait for all other peers to be online.

For two computers, replace loopback addresses with their LAN addresses in both configs and allow the configured TCP ports. This milestone was tested with two processes on one computer; two-computer verification remains ahead.

### Select the owner's scheduler

Add the setting to the config of each node whose memory you want to schedule:

| Setting | Behavior |
|---|---|
| `scheduler=fifo` | Arrival order; also the default when omitted |
| `scheduler=drr` | Equal-weight DRR; default quantum 8192 bytes |
| `scheduler=scrr` | Equal-weight SCRR-basic with start tags; no quantum setting |

For DRR, an optional `drr_quantum=1024` changes the quantum to 1 KiB. Valid values are 1 through 1048576 bytes. The key requires `scheduler=drr`; duplicate settings, unknown policies, and invalid quanta return `invalid_argument` at startup.

For example, append this to `examples/peer1.conf` to schedule peer 1's memory with DRR:

```text
scheduler=drr
drr_quantum=8192
```

For SCRR, replace those two lines with `scheduler=scrr`. To use FIFO, use `scheduler=fifo` or omit both settings. Stop the old peer before restarting with the edited config; restarting loses its regions. Then run the same demos:

```sh
# Terminal B: owner of counter
./build/peer_demo examples/peer1.conf
# Terminal A: interactive async client
./build/async_demo examples/peer0.conf
```

Use `create counter 16`, then the async submit/wait commands below. No application API changes are needed. The owner's policy handles incoming and locally submitted requests on the same worker. Each sending peer ID has one fairness queue across its regions and connections; the owner's own requests use its self ID. Scheduling is non-preemptive: a running operation finishes before another is selected.

Scheduler settings are local and excluded from membership checks, so peers may choose different policies while sharing the same peer list. Keep owner settings consistent when comparing policies. Multiple backlogged peer IDs are needed to observe fair scheduling; multiple requests from one console belong to one peer queue. Limits, two-second deadlines, and completion guarantees apply under every policy.

## 5. Other examples and outputs

```sh
./build/local_core_demo
```

Expected: `Local counter: 0 -> 42`.

With no other process occupying peer 0's port:

```sh
./build/node_demo examples/peer0.conf
```

This starts peer 0, exercises its locally owned `shared.data` region, prints `Counter: 42 -> 43`, and exits. A remotely owned name needs its owner running.

### Try async operations

Quit the earlier peer consoles. Start the owner in Terminal B:

```sh
./build/peer_demo examples/peer1.conf
```

In Terminal A, start the async console:

```sh
./build/async_demo examples/peer0.conf
```

Wait for `READY 0`. On Windows, use `.\build\Debug\async_demo.exe` with the same config. Enter:

| Command | Expected reply |
|---|---|
| `create counter 16` | `OK 1 16` |
| `put counter 0 0 0 0 0 0 0 0 0` | `SUBMITTED 1` |
| `wait 1` | `RESULT 1 OK` |
| `add counter 0 1` | `SUBMITTED 2` |
| `add counter 0 1` | `SUBMITTED 3` |
| `pending` | `OK 2:ready 3:ready` (either may still say `pending`) |
| `wait all` | Two result lines containing old values 0 and 1, then `OK waited 2` |
| `get counter 0 8` | `SUBMITTED 4` |
| `wait 4` | `RESULT 4 OK 2 0 0 0 0 0 0 0` |
| `quit` | `BYE` |

If `counter` already exists, use `open counter` instead of `create`. Neither command resets memory. Create/open are blocking and cache the handle; data commands then submit directly through the async APIs. For a single-process test, start the same console with peer 0's port free and use `create shared.data 16` (owner 0).

`wait ID` collects one result; `wait all` collects all results in request-ID order. `pending` checks readiness without collecting anything. Requests start immediately on submission: waiting later only retrieves their results, and the two-second deadline starts at submission. Wait for a write before submitting a dependent read. Overlapping increments can execute in either order, so IDs 2 and 3 may return old values in either order.

`quit` and input EOF collect outstanding results before closing the node. The console stores at most 64 uncollected results, including ready ones; use `wait` to free those entries. Library admission errors also appear in collected results, for example `RESULT 5 ERR 14 ...`. Type `help` for the command list.

| Async call on `Region` | Return type |
|---|---|
| `put_async(offset, Bytes data)` | `std::future<Status>` |
| `get_async(offset, length)` | `std::future<Result<Bytes>>` |
| `fetch_add_async(offset, increment)` | `std::future<Result<uint64_t>>` |

After opening a region:

```cpp
dsm::Bytes batch{1, 2, 3, 4};
auto pending = region.put_async(0, std::move(batch));
// Do independent application work here.
auto status = pending.get(); // Wait for the owner to finish the write.
if (!status.ok()) return status;
```

Async put owns its buffer; moving avoids a caller-side copy. Blocking methods retain their signatures and wait on this same async path. Create/open stay blocking. Local operations use the same owner queue as incoming RPCs, without a loopback RPC. The transport uses the [gRPC callback API](https://grpc.io/docs/languages/cpp/callback/), without creating a thread per request.

Wait for a write before submitting a dependent read: overlapping calls have no promised order. The selected owner policy chooses which queued request runs next. Validation and sender-capacity errors return ready futures; owner rejections arrive in the RPC result. Errors remain `Status`/`Result` values. Dropping a future does not cancel its operation.

### Limits and deadlines

These are fixed defaults; no new configuration or API arguments are needed.

| Limit | Value |
|---|---|
| One put payload or requested get response | 1 MiB |
| Pending operations per peer | 64 |
| Reserved payload/response bytes per peer | 8 MiB |
| Operation deadline | 2 seconds, including preparation after async API entry, queueing, and execution |
| Serialized gRPC request/reply | 2 MiB, allowing data plus metadata |

Senders enforce limits per destination; owners enforce them per sending peer ID across all regions and connections. Count queued, running, and RPC cleanup work. Put reserves payload bytes, get reserves requested response bytes, and fetch-add reserves eight bytes; empty transfers and create/open reserve one unit. Reservations count logical data, not all copies or gRPC/process memory. Caller-owned results retained after completion are outside this budget.

`would_block` (code **14**) means this operation was rejected before execution because that peer's allowance was full. Finish outstanding work and submit again; cleanup can briefly retain a slot after its future is ready. The library does not wait for capacity or retry automatically. Other peers retain their own allowance, and the selected policy controls service order.

An oversized transfer returns `resource_exhausted` (code **6**). Regions can still be up to 64 MiB; access larger data in chunks of at most 1 MiB. Each chunk is a separate operation.

Both local and remote operations use the same original deadline budget. A fixed deadline watcher per node removes expired queued requests even while the memory worker is busy; those mutations do not run. An operation already executing can still apply after the caller receives `deadline_exceeded` (code **11**), so a timeout does not justify blindly retrying a mutation. Accepted unexpired work drains during shutdown; deadlines remain active, and running buffers stay alive until cleanup finishes.

### Inspect DRR and SCRR traces

Both peer demos use the policy selected in their node config. These standalone traces call the same DRR/SCRR core with fixed request costs, without issuing memory operations or RPCs:

```sh
./build/scheduler_trace drr 8192
./build/scheduler_trace drr 1024
./build/scheduler_trace scrr
```

On Windows, use `.\build\Debug\scheduler_trace.exe`. Each trace prints 30 decisions for peer 0's 8 KiB requests and peer 1's 1 KiB requests: peer, byte cost, DRR credit or SCRR tag, clock before/after, and visit end. DRR also reports visits that could not serve a request.

DRR grants a fixed quantum per visit and carries unused credit while backlogged. SCRR-basic uses equal weights and start tags: `S=max(clock at arrival, previous finish)`, `F=S+bytes`. It serves at least one request per visit, continues while the next tag is at most the global clock, and advances that clock between rounds using served start tags. The initial all-zero-tag round leaves the clock at zero. This follows the [SCRR paper, section 3.1](https://www.usenix.org/system/files/nsdi25-sharafzadeh.pdf); DRR follows the [original algorithm](https://web.stanford.edu/class/ee384x/EE384X/papers/DRR.pdf).

Implementation details: SCRR uses two lists for current/next-round visits. Peers activated after a round starts join the RR tail for the next round. Idle transitions keep the clock at least as high as its previous value, the served start-tag peak, and the final finish tag. Cancellation retags remaining requests using their original arrival clocks, so skipped requests create no service debt. No weights, sparse-flow priority, or enhanced SCRR variants are included. Trace output verifies logic; the benchmark below measures actual memory operations.

| Output | macOS/Linux | Windows with Visual Studio |
|---|---|---|
| Library | `build/libdsm.a` | `build/Debug/dsm.lib` |
| Examples/benchmark | `build/local_core_demo`, `build/node_demo`, `build/peer_demo`, `build/async_demo`, `build/scheduler_trace`, `build/dsm_bench` | Same names under `build/Debug`, ending in `.exe` |
| C++ tests | `build/region_registry_test`, `build/node_test`, `build/failure_test`, `build/async_test`, `build/limits_test`, `build/scheduling_test`, `build/worker_policy_test`, `build/metrics_test` | Same names under `build/Debug`, ending in `.exe` |

Single-configuration Windows generators place outputs directly under `build`.

For another CMake application, after defining its executable:

```cmake
add_subdirectory("/path/to/mini2" mini2-build)
target_link_libraries(my_app PRIVATE dsm::dsm)
```

Include `dsm/node.h`. Generated protocol code is included in the DSM archive; the target supplies required include paths and gRPC/Protobuf link dependencies. System-wide install/export packaging is not implemented yet.

## 6. Run the benchmarks

Run from the project root. The Python driver starts **real C++ library processes** on temporary loopback ports: one owner and separate sending peers. It generates configs, warms up connections, coordinates the start, drains accepted work, checks data, and saves CSVs. Quit unused demos to reduce background load. No extra Python packages or iPerf installation are required.

Build an optimized binary for measurements (macOS/Linux):

```sh
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --config Release --parallel 4
python3 -B bench/run_local.py --binary build-release/dsm_bench --output build-release/results-smoke --quick
```

On Windows, configure `build-release` with the vcpkg toolchain from section 2, build with `--config Release`, and use `python -B bench/run_local.py --binary build-release/Release/dsm_bench.exe --output build-release/results-smoke --quick`.

Each output directory must be **new or empty**. `--quick` uses 50 ms warmup, 250 ms scheduler runs, 64-operation 4 KiB API jobs, one repetition, and at most two bulk peers. It checks the program; it is too short for performance conclusions. A checked local Release sample is saved in [bench/results/local-smoke](bench/results/local-smoke), with combined data, summary, and run metadata. The [repeated local run](bench/results/local-repeated/status.json) was stopped at 62 completed cases: three full repetitions plus part of a fourth. Its metadata records the planned five repetitions. The incomplete case is excluded; the longer 4 KiB follow-up was never started. Two-computer measurement is still pending.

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

The C++ executable has `serve`, `api`, and `schedule` roles; the local driver handles their stdin coordination and config generation. Running it without arguments prints its options. Automated cross-PC launch/collection is outside this checkpoint; physical two-PC verification and final measurements remain pending.

## 7. Rebuild and troubleshoot

After source changes:

```sh
cmake --build build --config Debug --parallel 4
ctest --test-dir build -C Debug --output-on-failure
```

Rerun configuration after changing dependencies or build options. For Release, use a separate `build-release` directory with `-DCMAKE_BUILD_TYPE=Release` on macOS/Linux, and `--config Release` when building/testing. Windows needs the same vcpkg toolchain configuration in its new build directory.

| Problem | Check |
|---|---|
| CMake/compiler not found | Install tools, check PATH, reopen the terminal |
| gRPC/Protobuf not found | Use matching packages; pass their prefix through `CMAKE_PREFIX_PATH` or the vcpkg toolchain |
| `could not listen` | Another process may own that port; quit the old peer or change the port in every config |
| `peer_unavailable` / deadline error | Start the owner; check addresses, ports, and firewall |
| `node_closed` | Keep the owning `Node` alive while starting calls through its handles |
| Mutation outcome unknown | A create/write/increment may have applied; inspect application state before deciding whether to retry |
| `resource_exhausted` | Check the 1 MiB transfer limit, 64 MiB region limit, and available memory; an RPC allocation failure after sending a mutation may still leave its outcome unknown |
| `would_block` | Drain outstanding work and allow RPC cleanup to finish before resubmitting; keep the application window below the pending limits |
| `configuration_mismatch` | Both peers need identical members/endpoints and the same library protocol version |
| Scheduler config rejected | Use `fifo`, `drr`, or `scrr`; include `drr_quantum` only for DRR, once, in the range 1-1048576 |
| Duplicate region | Use `open` for existing memory, or restart the owner for fresh memory |
| Tests missing | Reconfigure with `-DBUILD_TESTING=ON`, then rebuild |

Verified on macOS with Apple Clang 21, gRPC 1.86.0, Protobuf 36.2, and CMake 4.4.2. Windows/Linux instructions still need execution on those systems.

For ASan/UBSan checks against the prebuilt Homebrew Protobuf 36 runtime, the verified compiler flags are `-fsanitize=address,undefined -fno-omit-frame-pointer -DPROTOBUF_MESSAGE_GLOBALS_TEMPORARY_OPTOUT`, with linker flags `-fsanitize=address,undefined`. The Protobuf define keeps generated-message layout compatible with the uninstrumented runtime. Use a separate build directory; the normal Debug build does not need this flag.

## Design documents

[V1 design](mini_2_design_plan.md) -> [Focus options](mini_2_focus_options.md) -> [Chosen focus](mini_2_scheduling_plan.md).

`play/` remains a separate Ping experiment, outside the main build. Keep this README updated with implemented dependencies, build/test commands, and runnable examples; keep proposed architecture in the design plans.
