# Mini2: Two Options for Our Project Focus

Read after the [V1 design](mini_2_design_plan.md). We selected **Option A**; its implementation is in the [chosen focus plan](mini_2_scheduling_plan.md).

Both options build on the same minimum library: processes on different computers can read and write named memory regions and safely update an atomic counter.

## Option A: Async Operations + Fair Scheduling (Options 1 + 2)

**Goal:** Let applications keep working while remote memory operations finish, and prevent one busy application from delaying everyone else.

### Simple example

A developer uses our library to send data batches to another computer. At the same time, another application makes small reads.

With a basic implementation, the sender waits after every write. If we simply make writes asynchronous, too many requests can build up and delay the small reads.

Our library would:

- Let the sender continue working after submitting a write.
- Report when the write has actually updated remote memory.
- Signal when a batch is ready for the receiving application to use.
- Limit queued requests and bytes. If full, wait within a deadline or return a clear error.
- Share processing time between producers using a fair scheduling policy.

### Pros

- Directly matches class topics: async communication, queues, overload, and scheduling.
- Builds on the basic library without adding replicas or changing memory ownership.
- Gives clear comparisons: blocking calls, async with FIFO, and async with fair scheduling.
- Can demonstrate better responsiveness and bounded memory use under heavy traffic.
- Easier to finish and test thoroughly than replication and recovery.

### Cons

- A background thread and queue alone would be a weak contribution.
- We must define completion, operation ordering, and when buffers can be reused.
- Fair scheduling can reduce total throughput; we must explain the tradeoff.
- Does not preserve a region's data if its owner fails.

**Demo:** Flood a peer with large writes while another producer makes small reads. Compare small-read latency, completed-operation throughput, and peak queued memory.

## Option B: Replicated Memory + Repair (Option 5)

**Goal:** Keep copies of shared memory on other peers and bring an outdated copy up to date after it reconnects.

### Simple example

A developer shares an expensive calculation result through our library. If its owner goes offline, the basic library cannot provide that result.

Our library would:

- Keep copies on other peers.
- Track versions so readers can identify how recent a copy is.
- Define how many copies must be updated before a write reports success.
- Repair an outdated replica after it reconnects.

For a manageable version, each region has one designated writer. If that writer fails, writes stop; replica reads follow a documented freshness policy. Automatic write failover would be extra work.

### Pros

- Addresses data availability when a peer goes offline.
- Connects to class topics: replication, versions, quorums, and recovery.
- Offers a memorable disconnect-and-reconnect demo.
- Provides substantial depth if correctness and failure behavior are demonstrated well.

### Cons

- Harder to implement and test correctly.
- Partial writes, timeouts, and stale replicas create difficult cases.
- Keeping copies does not automatically provide safe write failover.
- Uses extra memory and network traffic.
- Three machines make a majority-based failure demo more convincing; three processes on two machines have uneven exposure to machine failure.

**Demo:** Disconnect a replica during updates, show which reads remain possible and how fresh they are, then reconnect it and measure repair time and bytes transferred.

## Which Should We Choose?

| Priority | Better fit |
|---|---|
| Higher chance of a complete, polished submission | Option A |
| Clear performance comparisons | Option A |
| Focus on failures and recovery | Option B |
| Lower implementation and demo risk | Option A |

**Recommendation for marks:** Option A is the safer choice because we can show correctness, useful behavior, and measurable tradeoffs within a smaller scope. Option B can also score well, but needs more testing and precise claims about failures. Neither choice guarantees a grade.

Course references: [assignment](mini_2_overview.md), [messaging lecture](../post_midsem/lectures/concepts-messaging.pdf), [leader lecture](../post_midsem/lectures/concepts-leader.pdf), and [consensus lecture](../post_midsem/lectures/concepts-consensus.pdf).
