# Mini 2 Design Plan

> Short discussion draft for the team. Assignment details are in
> [`mini_2_overview.md`](../mini_2_overview.md).

## The idea in one minute

Build a C++ library that lets one process read or update a memory region owned
by another process.

Every process is a peer. It owns local memory, accepts operations from other
peers, and can issue operations to them. There is no central server, database,
cache, or message broker.

```text
Application A                           Application B
     │                                       │
Mini 2 library                         Mini 2 library
     │                                       │
Local regions  ◄──── peer network ────► Local regions
```

The first version should provide:

- named memory regions;
- remote `put` and `get`;
- one atomic counter operation;
- clear errors and timeouts;
- tests on at least two computers;
- latency and throughput measurements.

We are building a small PGAS-like experiment, not all of OpenSHMEM.

## What the assignment requires

- A reusable C++ `.a` or `.so` library.
- Non-REST, non-WebSocket communication.
- A peer-based design with no central point of failure.
- No OpenMPI, cache, database, or message queue implementation.
- A small dependency footprint.
- Tests on two or more networked computers.
- A report, presentation, and live demonstration.

## Proposed V1

These are our proposed choices, not fixed assignment requirements:

| Area | Proposal |
|---|---|
| Membership | Fixed peers loaded from a config file |
| Address | Peer ID + region name + byte offset |
| Ownership | One peer owns each region |
| `put` | Blocking; returns after remote memory is updated |
| `get` | Blocking; returns a copied snapshot |
| Concurrency | Lock each region while accessing it |
| Atomic operation | `fetch_add<uint64_t>` |
| Transport | gRPC if expected by the course; otherwise consider TCP |

Example configuration:

```text
self=0
peer=0,192.168.1.10,50050
peer=1,192.168.1.11,50051
```

## How users would use it

```cpp
auto node = dsm::Node::start(config).value();
node->create_region("counter", sizeof(std::uint64_t));

node->put_value<std::uint64_t>(
    {.peer = 1, .region = "counter", .offset = 0},
    42
);

auto value = node->get_value<std::uint64_t>(
    {.peer = 1, .region = "counter", .offset = 0}
);
```

The user should not write connection, RPC, server, or serialization code.

## Memory model

Do not send pointers between machines. A pointer from one process is not valid
inside another process.

Use a logical address:

```cpp
struct GlobalAddress {
    PeerId peer;
    std::string region;
    std::size_t offset;
};
```

For example, `(1, "orders", 128)` means byte 128 of the `orders` region owned
by peer 1.

Regions are authoritative at their owner. V1 has no replicas or caches, so it
does not need a cache-coherence protocol.

## Core API contracts

### `put`

- Validate the peer, region, offset, and length.
- Lock the destination region and copy the full value.
- Return success only after the remote copy is complete.

### `get`

- Validate the peer, region, offset, and length.
- Lock the region while copying.
- Return one snapshot; a later write may immediately change the region.

### Concurrent writes

- Each operation is protected by the region lock.
- Concurrent operations from different peers have no guaranteed order.
- For overlapping writes, the last serialized write determines the final data.

### Atomic counter

`fetch_add<uint64_t>` must read, update, and return the previous value as one
locked operation.

### Errors

Expected errors should be returned, not crash the process:

```text
invalid peer
duplicate or missing region
out-of-bounds access
invalid atomic alignment
timeout
peer unavailable
transport failure
```

## Internal design

```text
Public C++ API
      │
Validation and typed helpers
      │
      ├── local request ──► RegionRegistry
      │
      └── remote request ─► Transport ─► Peer ─► RegionRegistry
```

| Component | Job |
|---|---|
| `Node` | Public lifecycle and operations |
| `RegionRegistry` | Own, validate, read, and write regions |
| `PeerDirectory` | Map peer IDs to network endpoints |
| `Transport` | Internal communication boundary |
| `GrpcTransport` | Connections, handlers, deadlines, and RPC errors |
| `Status` / `Result<T>` | Return usable success and failure information |

If we use gRPC, its generated types must remain private. Application developers
should see only our C++ API.

## Build it in this order

1. **Local region registry**
   - Create regions, read/write bytes, lock access, and reject invalid ranges.

2. **Peer health check**
   - Run two processes locally and verify bidirectional communication.

3. **Remote `put`**
   - Peer 0 updates peer 1's region and receives an acknowledgement.

4. **Remote `get`**
   - Peer 0 retrieves a correct snapshot from peer 1.

5. **Atomic counter**
   - Multiple threads and peers increment one counter without lost updates.

6. **Two-computer test**
   - Repeat the correct baseline on separate networked computers.

7. **Measure performance**
   - Benchmark only after correctness tests pass.

## Essential tests

- Valid and invalid region creation.
- First byte, last byte, and exact-boundary access.
- Out-of-bounds and integer-overflow rejection.
- Remote put and get in both directions.
- Missing and unavailable peers.
- Concurrent disjoint and overlapping writes.
- Atomic counter with multiple callers.
- The same core tests on two computers.

Correctness, performance, and scalability are different:

- **Correctness:** Is the final value right?
- **Performance:** How long did the operation take?
- **Scalability:** What changes with more callers, peers, or data?

## Measurements

Test payloads such as:

```text
8 B, 64 B, 1 KiB, 4 KiB, 64 KiB, 1 MiB
```

Report:

- median and p95 latency;
- operations per second;
- useful bytes per second;
- results with one and multiple client threads;
- results for one hot region versus separate regions.

Possible bottlenecks include RPC overhead, copying, region-lock contention,
server threads, network bandwidth, and memory bandwidth. Measure before deciding
which one is responsible.

## What V1 will not do

- Full OpenSHMEM compatibility.
- Raw pointers across machines.
- Dynamic membership.
- Replication or persistence.
- Automatic failure recovery.
- Authentication.
- Global barriers.
- Asynchronous operations.
- Multiple transport implementations.

These are possible future-work topics, not unfinished V1 work.

## Important gRPC limitation

With gRPC, the API feels one-sided because the destination application does not
call `receive()`. However, the destination library still handles an RPC. This
is not true hardware-level one-sided access such as RDMA.

We should state this clearly in the report.

## Demo plan

1. Start one peer on each computer.
2. Show their registered regions.
3. Peer 0 writes `42` into peer 1's counter.
4. Peer 1 shows the updated local value.
5. Both peers concurrently increment it.
6. Show expected and actual results.
7. Run a short latency test.
8. Stop one peer and show a controlled error.

## Decisions for the team meeting

1. Use gRPC or a smaller TCP implementation?
2. Should successful `put` always mean remote completion?
3. Are named regions and byte offsets sufficient?
4. How should applications safely access local regions?
5. What ordering should one caller receive across repeated operations?
6. What happens if a timeout occurs after the remote write may have completed?
7. Do we want one optional feature after V1: async put, put-with-signal, or a
   same-host fast path?
8. Who owns the API, transport, tests, benchmarks, report, and demo?

## Next step

Agree on the seven contract decisions above. Then implement and test the local
`RegionRegistry` before adding networking.

> Define the promise first. Build the smallest mechanism that keeps it. Measure
> before optimizing.
