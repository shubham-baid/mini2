# Teammate handoff and demo guide

## Start here

Use the same reviewed Git commit on every PC (`git rev-parse HEAD`). Build locally using the [README](README.md#1-install-dependencies), then run its short CTest suite. A physical two-PC library run is still pending; passing the earlier Ping experiment proves connectivity, not this library's correctness.

Read the plans in order: [V1](mini_2_design_plan.md) → [focus options](mini_2_focus_options.md) → [chosen focus](mini_2_scheduling_plan.md). Use this guide for the code walkthrough and [MULTI_PC.md](MULTI_PC.md) for tomorrow's commands.

Implemented: named byte regions, blocking/async put/get/fetch-add, gRPC transport, bounded per-peer work, deadlines, FIFO/DRR/SCRR-basic, interactive demos, traces, and CSV benchmarks. Report and slide preparation is a separate milestone.

Latest readiness check: a fresh macOS Release build passed all 22 CTest entries, including the cross-PC workflow driven locally. Windows/Linux execution and physical two-PC verification remain for the team to check.

## What the code does

```text
Application → Node/Region → owner's local queue or gRPC
                                   ↓
                    FIFO or queue per source peer
                                   ↓
                         one memory worker
                                   ↓
                         RegionRegistry → reply/future
```

Each process is a peer with its own listener and memory. A stable name hash chooses a region's owner from the sorted peer list. Handles contain owner/name/size; pointers never cross PCs. Local calls enter the same worker without a loopback RPC. Applications do not write a receive loop; the destination library services requests.

| Read this | To understand |
|---|---|
| `include/dsm/node.h`, `region.h`, `status.h` | Public API and error contracts |
| `src/node.cc` | Config, handles, async submissions, blocking wrappers |
| `src/grpc_peer.cc`, `proto/memory.proto` | Transport, membership checks, callbacks, error mapping |
| `src/scheduling/memory_worker.cc`, `limits.h` | One execution worker, deadline watcher, reservations and cleanup |
| `src/scheduling/fair_queue.cc` | DRR credit and SCRR tags/rounds; transport-independent logic |
| `src/region_registry.cc` | Byte storage, bounds, snapshots, locked atomic counters |
| `src/metrics.h`, `bench/` | Completion metrics, real-library workloads, CSV validation |
| `tests/` | Correctness, traces, failures, limits and short process-level checks |

## API rules everyone should know

- `Node::start_from_file` starts this peer; `create_region` and `open_region` are blocking. Create allocates zero-filled memory; open preserves it.
- `put/get/fetch_add` wait for completion. Their `_async` forms return standard futures immediately after submission/preparation. Async completion progresses before `get()` is called.
- Successful put means the owner copied the bytes. Successful get returns an independent snapshot. Fetch-add atomically returns the old value and adds modulo 2^64 to eight little-endian bytes at an offset divisible by eight.
- Wait for a write before issuing a dependent read. Overlapping calls have no promised execution order; a get/modify/put sequence is not atomic.
- Async put owns its input buffer. Move a buffer to avoid an extra caller-side copy. Keep Node alive until futures finish; dropping a future does not cancel its operation.
- Limits: 64 MiB per region; 1 MiB per transfer; 64 pending operations and 8 MiB logical reserved bytes per source/destination peer. Queued, running and cleanup work retain reservations. Ready futures can briefly precede reservation release.
- `would_block` rejects before execution. A two-second deadline includes library preparation after async entry, queueing and execution. Expired queued mutations are skipped; an executing or sent mutation can have an unknown outcome after timeout. Never automatically retry a timed-out increment/write.
- `metrics=true` enables local `statistics()` snapshots. Drain a measurement phase before `reset_statistics()`. Metrics default off.

## Decisions we should be able to defend

| Decision | Reason and tradeoff |
|---|---|
| Explicit named regions | Simple developer contract and bounds checking; no transparent coherent pointer/address space |
| Fixed membership and stable hash | No central directory or broker; changing membership requires restarting with matching configs |
| gRPC | Generated binary protocol and async transport; serialization/runtime overhead remains, so this is PGAS-like access rather than RDMA or a full OpenSHMEM implementation |
| Same path for blocking/async | Same execution and success guarantees; blocking is a convenience wrapper |
| One memory worker | Simple ownership and a controlled scheduler comparison; limits parallel memory execution. Region locks retain the registry's standalone safety |
| One queue/allowance per source peer | Regions/connections cannot multiply one identity's share; assumes configured peers on a trusted network |
| Byte-based DRR/SCRR | Compares service for differently sized requests; equal bytes do not imply equal request counts or CPU cost |
| Separate deadline watcher | Can remove expired queued work while the memory worker is busy; a running operation is non-preemptive |
| No automatic mutation retries | A missing reply cannot establish whether the write already happened |
| No replication | Smaller scope; each owner is authoritative. Losing it loses its regions, while other owners remain accessible. We claim no central directory dependency, not replicated availability |

DRR adds a byte quantum per visit, carries credit while backlogged, and resets it when idle. A large quantum permits longer bursts; a small quantum can require many visits before a large request fits.

SCRR-basic uses `start=max(arrival clock, previous finish)` and `finish=start+bytes`. It serves at least one request per visit and continues while the next start tag is eligible. Current/next round lists control clock advancement. Reactivated peers join the next-round tail; canceled work creates no service debt. We implement equal weights and the basic algorithm, not the paper's enhanced sparse-flow variants. References and trace commands are in the [README](README.md#inspect-drr-and-scrr-traces).

## Short demonstration

1. Follow [the two-PC blocking check](MULTI_PC.md#2-check-blocking-operations-in-both-directions): show owner IDs, remote bytes and a shared counter.
2. Follow [the async check](MULTI_PC.md#3-check-async-submission-and-manual-waiting): submit two increments, inspect pending work, then collect results. Ready results are normal; waiting is collection, not the trigger for execution.
3. Run `scheduler_trace drr 8192`, then `scheduler_trace scrr`. Explain credit versus virtual clock using a few rows. Traces exercise policy logic; they are not network performance measurements.
4. Explain two separate experiments: FIFO fixed for blocking/async; async/window fixed for DRR/SCRR. Show completed job time and small-request p99 alongside throughput.

## What the evidence currently supports

Earlier Debug and ASan/UBSan correctness suites passed. Local CSVs include a [30-case smoke run](bench/results/local-smoke/summary.csv) and a [62-case interrupted repeated run](bench/results/local-repeated/status.json). The latter contains three full repetitions plus part of a fourth; its metadata records the planned five, not five completed repetitions. The aborted case and the unstarted 4 KiB follow-up are excluded.

The repeated 64 KiB compute-heavy jobs showed about 27% shorter completion time with useful overlap. Changing-size runs exposed DRR quantum tradeoffs; SCRR had a lower median small-request p99 with competitive throughput, while DRR won some comparisons. These are preliminary local findings. Two-PC results, final report claims and the slide remain pending.

Final slot contents and owner/client operation/byte accounting are checked; intermediate overwritten writes are not individually read back. Histograms cover successful completions. Queue peaks do not prove every source stayed backlogged, and our mixed-size control did not achieve equal end-to-end byte shares. Avoid universal fairness or scheduler-winner claims.

## Optional sanitizer build

For ASan/UBSan against prebuilt Homebrew Protobuf 36, use a separate build directory with compiler flags `-fsanitize=address,undefined -fno-omit-frame-pointer -DPROTOBUF_MESSAGE_GLOBALS_TEMPORARY_OPTOUT` and linker flags `-fsanitize=address,undefined`. The Protobuf define preserves generated-message layout compatibility with the uninstrumented runtime; normal Debug/Release builds do not need it.
