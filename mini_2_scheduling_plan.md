# Mini2: Chosen Focus Design Plan

**Stage 2: Extend the [working V1 library](mini_2_design_plan.md).** We selected Option A (original options 1 + 2) from the [focus options](mini_2_focus_options.md): async operations plus fair scheduling.

**Progress:** steps 1-4 are implemented. Step 5 has local CSV benchmarks, opt-in metrics, local tests, and a partial repeated local run. See the [README](README.md#6-run-the-benchmarks) for commands. Physical two-PC verification and final measurements remain pending.

## 1. What we are exploring

A developer uploads large data batches while other services send small updates. They need to continue computing during writes, know when remote memory is updated, and keep bulk traffic from delaying everyone else.

We will answer two separate questions:

1. Does async access improve application completion time by overlapping useful work and communication?
2. Can SCRR handle changing request sizes with less tuning than DRR, while preserving fair service?

## 2. Simple design

```text
Blocking or async call -> gRPC -> queue per sending peer -> scheduler
                                                            |
                                                     one memory worker
                                                            |
                                                   existing RegionRegistry
```

- Keep V1's `Node`, `Region`, ownership, storage, and locks.
- Add async gRPC handling, standard `std::promise/std::future`, per-peer queues, and one memory worker at each owner. Avoid a thread per operation.
- Use the source peer ID as the fairness identity, regardless of its connections or regions. Separate applications run as separate configured peers.
- Select FIFO, DRR, or SCRR-basic at owner startup. Keep the worker count and limits identical when comparing them.
- Route local data operations through the same owner queue too. Use remote calls for the main experiments.

The worker picks one request, calls the registry, and completes its reply. gRPC callbacks enqueue and return promptly. Async owner-side handling lets requests wait without tying up a handler thread each.

Selection is local config: `scheduler=fifo` (default), `scheduler=drr`, or `scheduler=scrr`. DRR accepts optional `drr_quantum=8192` in bytes (1-1048576); it is invalid for other policies. These settings do not change membership or public API calls. The owner schedules by source peer ID, including its own local requests, across all regions and connections.

## 3. Public API and contracts

Blocking methods keep their V1 signatures. `Region` also provides:

```cpp
std::future<Status> put_async(std::size_t offset, Bytes data) const;
std::future<Result<Bytes>> get_async(std::size_t offset, std::size_t length) const;
std::future<Result<std::uint64_t>> fetch_add_async(
    std::size_t offset, std::uint64_t increment) const;
```

These methods and the capacity/deadline rules below are implemented.

| Concern | Contract |
|---|---|
| Blocking calls | Submit through the same async path and immediately wait for the final result |
| Async calls | Return a future; `future.get()` waits for the final result |
| Success | Same guarantee in both styles: a successful write has updated owner memory |
| Buffer lifetime | Async put owns its byte buffer; move it into the call to avoid an extra caller-side copy |
| Errors | Validation/sender-capacity failures produce ready futures; owner rejections arrive in RPC results. Errors remain Status/Result values. |
| Ordering | No ordering promise for overlapping async calls; wait before issuing a dependent operation |
| Capacity/deadline | Timeout covers submission through completion; return errors without silent retries. A sent mutation can have an unknown outcome after timeout. |

Keep `Node` alive until outstanding futures have completed. The library owns request state until RPC cleanup finishes. A future becoming ready does not mean the receiving application consumed the data.

### Example for a library user

After opening a region as in V1, choose either style. The examples perform the same work; application error reporting is abbreviated.

```cpp
// Blocking: next-batch preparation starts after remote completion.
auto result = region.put(0, batch);
if (!result.ok()) return result;
auto next_batch = prepare_next_batch();
```

```cpp
// Async: prepare the next batch while this write is in flight.
auto pending = region.put_async(0, std::move(batch));
auto next_batch = prepare_next_batch();
auto result = pending.get();
if (!result.ok()) return result;
```

## 4. Queues and schedulers

Implemented limits: 1 MiB per put/get, and per sending peer at most 64 pending operations and 8 MiB of reserved payload/response data. Matching sender limits apply per destination. gRPC messages are capped at 2 MiB including metadata. Count queued, running, and cleanup work until retained buffers are released. Return `would_block` when capacity is unavailable; slot cleanup can finish shortly after a future becomes ready.

Separate limits give each configured peer its own capacity, so bulk clients cannot consume the interactive peer's allowance. With fixed membership the total is bounded by the number of peers. These are application-buffer limits, not a bound on all gRPC/process memory.

Both local and remote calls keep a two-second budget from submission, without restarting it at the owner. Expired queued work is removed without execution or policy charge. Running work retains its reservation through cleanup and can leave a mutation's outcome unknown after timeout. Unexpired accepted work drains during shutdown. All policies share the same worker, limits, and cleanup path.

| Policy | Rule |
|---|---|
| FIFO | Execute in arrival order; a simple reference |
| DRR | Give each peer a byte allowance per round; unused credit carries over while its queue remains nonempty |
| SCRR-basic | Use request service tags and a shared virtual clock to decide when a queue can continue or must yield |

Charge put by payload size, get by requested response size, and fetch-add by eight bytes; charge empty transfers one unit. Start with put-only experiments so byte accounting is easy to interpret. Byte fairness is not CPU fairness.

Implement DRR and SCRR-basic directly from their papers. Verify several hand-worked rounds, queue reactivation, and clock/credit boundaries. For expired queued requests, skip the mutation and release resources through the usual completion path; test scheduler bookkeeping too.

The implemented core uses equal weights, integer byte costs, and SCRR start tags. Explicit current/next-round lists keep the clock fixed within a round; reactivated peers join the RR tail. Cancellation spends no credit and recomputes later SCRR tags from original arrival clocks. Full-idle clock updates preserve monotonicity. There are no networking types or threads in this core.

**Keep extra variants optional:** enhanced SCRR adds burst-handling rules. If we implement those, include DRR with comparable sparse-flow handling as a control. SCRR-basic alone does not justify claims about the full paper's burst optimizations.

## 5. Implementation order

| Step | Add | Finished when |
|---|---|---|
| 1 (done) | Futures, promises, async gRPC, FIFO queue, memory worker | Blocking/async equivalence, buffer lifetime, FIFO, and remote pipelining tests pass |
| 2 (done) | Per-peer limits, deadlines, shutdown handling | Count/byte overload, peer isolation, queued expiry, and cleanup tests pass |
| 3 (done) | Pure DRR/SCRR scheduling logic and trace test | Worked credits/clocks, size changes, reactivation, cancellation, and sustained progress tests pass |
| 4 (done) | Connect policies to the same worker | Dispatch-order tests and local/remote correctness, overload, deadline, and shutdown tests pass for every policy |
| 5 (local implementation done) | One benchmark program with API and scheduler modes, CSVs, and verified data | Local tests pass; final two-computer repeated measurements remain pending |

Extend `include/dsm/` and `src/` for Node/Region async support; keep scheduling in `src/scheduling/`. Add lifecycle/integration tests and `bench/dsm_bench.cc`. Reuse the current local tests. Do not redesign storage while comparing schedulers.

## 6. Metrics and benchmark criteria

### A. Blocking versus async

Fix FIFO, one worker, the same data, resource limits, and total useful work.

| Mode | Purpose |
|---|---|
| Blocking, one application thread | Baseline: one operation outstanding |
| Async, immediately wait, window 1 | Check equivalence and wrapper overhead |
| Async, compute before waiting, window 1 | Isolate useful computation overlap |
| Async, windows 8 and 32 | Measure pipelining benefit and queueing cost |

Run transfer-only and transfer-plus-batch-preparation tests separately. All compute tests perform the same real checksum/transform work. Finish all accepted operations before timing the completed job. Optionally compare eight blocking threads with async window 8.

Measure job time, completed throughput, operation latency, CPU, and thread count. Fast submission is not proof of fast completion.

### B. DRR versus SCRR

Use async calls with the same window (start at 32), one worker, identical limits, and the same arrival patterns. Start with eight bulk peers and one interactive peer; processes can share the two physical machines.

| Workload | What it tests |
|---|---|
| Two busy peers: 8 KiB and 1 KiB writes; DRR quantum 8 KiB | Strong control where tuned DRR should do well |
| Bulk alternates 64 KiB/1 KiB every 5 s; interactive sends four 1 KiB writes every 20 ms | Sensitivity to changing sizes; compare DRR quanta 1, 8, 64 KiB |
| Continuous bulk plus intermittent small bursts | Queue reactivation and burst latency; distinguish basic/enhanced variants |
| Equal-weight, continuously busy peers | Fairness of completed bytes |
| Offered traffic exceeds capacity | Queue limits, explicit rejection, and continued progress |

Measure small-request p95/p99 completion latency, successful throughput, scheduler CPU, bytes per peer, peak queue bytes, and rejects. Calculate Jain fairness only among continuously demanding equal-weight peers. Record unsuccessful DRR visits to explain quantum overhead.

**Run rules:** test traces first, then local registry execution, then two computers. Use monotonic clocks locally, release builds, 5 s warmup, 30 s measurement, and five repetitions. Keep connections open and logging out of the timed path. Save CSVs plus API mode, scheduler, quantum, window, machine details, and sample counts. Record intended arrival times and missed/rejected arrivals rather than silently slowing fixed-rate tests.

Use sequence IDs/checksums and disjoint slots to check data. Wait before reusing a slot. Report failures and whether owner queues actually built up. If gRPC/network costs hide scheduling differences, report that finding. Keep API-comparison and scheduler-comparison plots separate.

## 7. Presentation demo

1. Show the small developer API and correct cross-machine read/write/counter operations.
2. Compare blocking and async compute overlap with FIFO fixed; show completed job time.
3. Show DRR credit and SCRR clock changes in a short trace.
4. Compare DRR/SCRR on changing request sizes, with async and the same window fixed.
5. Increase load; show bounded queues, explicit errors, and correct completed data.

Use repeated-run plots alongside the short live demonstration. The story is useful async access plus a measured scheduling tradeoff, including workloads where DRR wins.

**Scope:** no replication, dynamic membership, custom public operation/producer classes, automatic write retries, or mandatory receiver-notification protocol. Finish the two comparisons before adding features.

References: [DRR](https://web.stanford.edu/class/ee384x/EE384X/papers/DRR.pdf), [SCRR](https://www.usenix.org/system/files/nsdi25-sharafzadeh.pdf), [gRPC callback API](https://grpc.io/docs/languages/cpp/callback/).
