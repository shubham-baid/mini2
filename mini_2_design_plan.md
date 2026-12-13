# Mini2: V1 Design Plan

**Stage 1: Build the minimum working library.** Then read [focus options](mini_2_focus_options.md) and the [chosen focus plan](mini_2_scheduling_plan.md).

**Progress:** steps 1-4 are implemented and tested, including remote operations, failure replies, deadlines, and shutdown with active calls. Tests use local processes; two-computer verification is the remaining V1 step. Async/scheduling remain Stage 2.

## 1. What we are building

A C++ library that lets a process read and update memory owned by another process. Each process is a **peer**: it owns local memory and can access other peers' memory.

Example: two services share a byte buffer and an atomic counter without writing networking code themselves.

V1 supports named memory regions, blocking `put/get`, and atomic `fetch_add`. Deliver a reusable library tested on at least two networked computers.

## 2. Simple design

```text
Application -> Node / Region -> local memory or gRPC -> owner's RegionRegistry
```

| Decision | V1 choice |
|---|---|
| Peers | Fixed peer list in a config file |
| Region owner | Compute from its name using one stable hash and the same ordered peer list |
| Address | `Region` handle stores owner, name, and size; no cross-machine pointers |
| Storage | Existing fixed-size, zero-filled byte regions; 64 MiB per-region limit by default |
| Concurrency | Existing lock per region |
| Communication | gRPC; generated types stay inside the library |

Every peer runs the same library. There is no central directory, database, cache, or message broker. An owner's regions become unavailable if it fails; V1 has no replicas. With gRPC, the destination library handles requests even though the application does not call `receive()`.

## 3. Public API and contracts

| Proposed call | Returns and guarantees |
|---|---|
| `Node::start_from_file(path)` | `Result<unique_ptr<Node>>`; starts local listener and loads peers |
| `node->create_region(name, size)` | `Result<Region>`; creates zero-filled memory at its calculated owner; rejects duplicates |
| `node->open_region(name)` | `Result<Region>`; opens existing memory without resetting it |
| `region.put(offset, bytes)` | `Status`; success means the owner finished copying all bytes |
| `region.get(offset, length)` | `Result<Bytes>`; returns an independent snapshot |
| `region.fetch_add(offset, increment)` | `Result<uint64_t>`; atomically increments a counter and returns its old value |

- Check `ok()` before using `value()`. Return errors for invalid regions/ranges, unavailable peers, resource limits, and deadlines.
- Each operation is protected by the region lock. Concurrent operations have no promised order; a separate get/modify/put sequence is not atomic.
- Counters occupy eight little-endian bytes at an offset divisible by eight; addition wraps modulo 2^64.
- Remote calls have a fixed two-second deadline. A lost reply or timeout after sending a mutation does not prove it failed; do not automatically retry mutations.
- Keep the node alive while using its handles. Destroying it closes the listener and rejects new handle calls with `node_closed`; calls already in progress retain their state until they return. Shutdown joins incoming handlers before freeing storage.

## 4. Example for a library user

Each computer uses its own `self` ID and the same peer list:

```text
self=0
peer=0,192.168.10.1,50051
peer=1,192.168.10.2,50051
```

Proposed usage inside an application function:

```cpp
auto started = dsm::Node::start_from_file("peers.conf");
if (!started.ok()) return started.status();
auto node = std::move(started.value());

auto created = node->create_region("shared.data", 1024);
if (!created.ok()) return created.status();
auto region = std::move(created.value());

auto written = region.put(0, dsm::Bytes{1, 2, 3});
if (!written.ok()) return written;
auto read = region.get(0, 3);
if (!read.ok()) return read.status(); // read.value() contains {1, 2, 3}
```

Another peer uses `open_region("shared.data")` to access the same memory. Create an eight-byte region and call `fetch_add(0, 1)` to use it as a shared counter. Applications supply byte data; general C++ object serialization is outside V1.

## 5. Implementation order

| Step | Work | Finished when |
|---|---|---|
| 1 (done) | Reuse `RegionRegistry`, `Status`, and `Result` | Existing local tests pass |
| 2 (done) | Add `Node`, config parsing, owner lookup, and `Region` | All peers calculate the same owner |
| 3 (done) | Add gRPC create/open/put/get/fetch-add handlers | Two local processes share memory correctly |
| 4 (done) | Review deadlines, error mapping, and clean shutdown | Lost replies, uncertain mutations, and shutdown with active calls are tested |
| 5 | Run on two computers | Bidirectional writes/reads and concurrent counter updates are correct |

Keep the current CMake library target. Add the protocol and concrete gRPC implementation; introduce extra abstractions only when needed. Keep gRPC/protobuf as the networking dependencies and leave `play/` as a separate experiment.

**Required checks:** duplicate/missing regions, boundary and overflow rejection, complete snapshots during concurrent writes, unique fetch-add results, and peer failure. Repeat core checks across the network.

V1 ends here. Async calls, queues, scheduling research, performance criteria, and the presentation demo belong to the [focus plan](mini_2_scheduling_plan.md).

Assignment: [Mini2 overview](mini_2_overview.md).
