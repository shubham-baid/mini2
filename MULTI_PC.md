# Multi-PC checks and benchmark procedure

Use **two PCs for blocking versus async** (sections 1-5), and **three PCs for DRR versus SCRR** (section 6). The helpers have short local process checks; their physical multi-PC measurements remain to be collected. Use a permitted LAN/mobile network as specified in the [assignment](mini_2_overview.md); the library and Python control connection assume trusted peers without TLS/authentication.

## 1. Prepare both machines

Use the same reviewed commit (`git rev-parse HEAD`) and follow the [README build instructions](README.md#2-configure-and-compile). Build Release for final measurements. On Windows, substitute `build-release/Release/NAME.exe` for `build-release/NAME`, and `python` for `python3`. PowerShell commands can be entered on one line.

Use the LAN IPs that worked in the gRPC experiment. Below, PC A is **192.168.1.10**, PC B is **192.168.1.20**; replace these everywhere. Every Node binds its configured address, so it must be that PC's actual address. Avoid loopback, `0.0.0.0`, inconsistent host aliases, or VPN addresses in the shared peer list. Allow the configured TCP ports on the appropriate machines.

For interactive checks, create `config-local/peer0.conf` on A:

```ini
self=0
scheduler=fifo
peer=0,192.168.1.10,50051
peer=1,192.168.1.20,50052
```

On B, create `config-local/peer1.conf` with the exact same peer lines and `self=1`. Peer lists are checked by the library; only self and local scheduler/metrics settings may differ. The `config-local/` directory is ignored by Git.

## 2. Check blocking operations in both directions

Run on A:

```sh
./build-release/peer_demo config-local/peer0.conf
```

Run on B:

```sh
./build-release/peer_demo config-local/peer1.conf
```

Wait for both `READY` lines. With fresh owner processes, enter these in order:

| PC | Command | Expected |
|---|---|---|
| B | `create shared.data 16` | `OK 0 16` |
| B | `put shared.data 0 1 2 3 4` | `OK` |
| A | `get shared.data 0 4` | `OK 1 2 3 4` |
| A | `create counter 8` | `OK 1 8` |
| A | `add counter 0 1` | `OK 0` |
| B | `add counter 0 1` | `OK 1` |
| A | `get counter 0 8` | `OK 2 0 0 0 0 0 0 0` |

This ownership mapping applies to these two peer IDs. Generated benchmark configs can contain more IDs; the benchmark searches for a name owned by peer 0 itself.

Also try `get counter 8 1` (out of bounds) and `add counter 1 1` (invalid range for this eight-byte region); both must fail without changing the counter. To test alignment specifically, use a 16-byte region and offset 1. A later owner-failure check can close B and verify that A gets an error for `counter`; do not retry a failed mutation blindly.

## 3. Check async submission and manual waiting

Quit both consoles to clear their memory. Restart B's `peer_demo` as above. On A:

```sh
./build-release/async_demo config-local/peer0.conf
```

Enter on A:

```text
create counter 16
add counter 0 1
add counter 0 1
pending
wait all
get counter 0 8
wait 3
quit
```

Create reports owner 1. The adds return `SUBMITTED 1` and `SUBMITTED 2`; collected old values are 0 and 1 in either order. The final read is `RESULT 3 OK 2 0 0 0 0 0 0 0`. Pending work may already be ready. Quit B afterward; demos must release their ports before benchmarking.

## 4. Measure one API case across two PCs

PC A runs only the benchmark memory owner. PC B runs the sending processes, so all client starts use B's clock. No SSH setup or synchronized A/B clocks are required. Durations and request latencies use each process's monotonic clock; timestamps from different PCs are never subtracted.

On B, start one API case:

```sh
python3 -B bench/run_clients.py --binary build-release/dsm_bench --owner-host 192.168.1.10 --client-host 192.168.1.20 --output build-release/lan-api-blocking-r1 --run-id api-blocking-r1 --workload api --policy fifo --mode blocking
```

The helper generates matching configs in its output directory. Copy its `peer0.conf` to A as `config-local/bench-owner.conf`. **Use that newly generated config for every case**; the number of peers can differ between workloads. The benchmark default port range starts at 50051: A uses 50051; B uses one distinct following port per sending peer. Both PCs must use the same complete generated peer list.

On A, use a fresh owner and a new CSV filename:

```sh
./build-release/dsm_bench serve config-local/bench-owner.conf --csv build-release/owner-api-blocking-r1.csv --run-id api-blocking-r1
```

Follow the helper's three checkpoints:

| Prompt on B | Action on A, then B |
|---|---|
| `OWNER_READY` | Wait for A's `READY 0`, then press Enter on B; clients create regions and warm up |
| `BEGIN_READY` | Type `begin` on A, wait for `OK begin`, then press Enter on B to start all clients |
| `END_SAVED` | Clients have drained. Type `end` on A, wait for `OK end`, then press Enter on B for validation reads |

Wait for B's `Client data verified` message. Type `quit` on A and wait for `BYE`. Copy A's owner CSV to B as `build-release/lan-api-blocking-r1/owner.csv`. On B:

```sh
python3 -B bench/collect_results.py --clients build-release/lan-api-blocking-r1 --owner-csv build-release/lan-api-blocking-r1/owner.csv
```

`VALIDATED` means final data, operation counts, completed bytes, run ID and actual owner policy/quantum agree. The folder now contains `summary.csv`, `combined.csv`, per-client CSVs, configs, logs and metadata. Copying the wrong owner CSV or collecting an interrupted run fails validation. Never label a case valid solely because it printed a throughput number.

The owner's `job_s`/`cpu_pct` include the manual waiting around measurement. Use **client job time and aggregate completed-byte throughput** for the comparison. Owner operation counts, queue peaks and selection CPU exclude warmup/verification; selection CPU per request is unaffected by idle waits. Do not use the owner wall time to calculate throughput.

## 5. Repeat comparable cases

Each command runs **one case**, with 5 s warmup and either 10,000 API writes or 30 s scheduler traffic by default. Use a fresh output directory, run ID and owner process each time. Start with a short connectivity check (`--ops 64 --warmup 0.1` for API; `--seconds 1 --warmup 0.1` for scheduling). Mark those checks separately from final data.

For API runs, repeat section 4 with `--mode async_wait`, `--mode async_overlap`, and optionally `--mode async --window 8`. Keep FIFO, payload size (default 64 KiB), compute rounds (default 4), and operation count fixed. Add `--compute-rounds 0` for a separate payload-preparation baseline; add `--bytes 4096` for a separate small-payload experiment.

Use the three-PC workflow below for the scheduling comparison. The existing two-PC helper still supports its earlier scheduling cases.

Choose a workload matrix before final measurement. Aim for five repetitions, alternate policy/mode order, take cooldown breaks, and report how many repetitions actually completed. Keep peer count, window, request sizes, phase duration, hardware/network and build settings fixed within each comparison. The helper defaults to two bulk peers; the interrupted local campaign used eight, so absolute local/LAN throughput is not directly comparable unless topology is matched.

Check p95/p99, throughput, misses/rejects, sample counts, queue peaks and per-peer bytes together. Fairness requires attention to whether sources remained backlogged; a queue peak alone is insufficient. Scheduler CPU clocks have platform-dependent resolution, especially on Windows. Keep each case's CSVs/metadata and record both machines' commit IDs, OS/CPU/build and network type. Compare measured outcomes, including cases where DRR performs well.

If stopping, press Ctrl+C on B; the helper closes its clients and preserves partial files. Stop A with `quit`. Interrupted runs are excluded by the collector; use a new directory to try again.

## 6. Compare DRR and SCRR across three PCs

PC A owns all measured memory. PC B runs the coordinator and bulk peers. PC C runs one interactive peer. This separates interactive request generation from bulk-client CPU load; fairness remains per peer process, not per physical PC. No C++ library changes, SSH, Python packages, or synchronized clocks are required.

Use the same reviewed source on all three PCs and build Release using the README. The commands below assume A=`192.168.1.10`, B=`192.168.1.20`, C=`192.168.1.30`; **replace all three with actual LAN IPs**. On Windows, use `python` and `build-release/Release/dsm_bench.exe`.

For the two-bulk changing workload, allow TCP 50051 on A, 50052-50053 plus **50100** on B, and 50054 on C. Port 50100 is a Python control connection from C to B, separate from gRPC. The steady control has one bulk peer on B (50052) and the interactive peer on C (50053), so also allow 50053 on C. With `--bulk N`, B uses ports 50052 through `50051+N`; C uses `50052+N`. Quit old demos and owners before starting.

### Start B then C then A for each case

**B first:** generate the shared configs and wait for C:

```sh
python3 -B bench/run_three_pc.py coordinate --binary build-release/dsm_bench --output build-release/lan3/changing-drr8-r1 --run-id changing-drr8-r1 --owner-host 192.168.1.10 --bulk-host 192.168.1.20 --interactive-host 192.168.1.30 --workload changing --policy drr --quantum 8192 --bulk 2 --window 32 --seconds 30 --warmup 5 --phase-seconds 5
```

At `AGENT_WAIT`, start **C**:

```sh
python3 -B bench/run_three_pc.py agent --binary build-release/dsm_bench --output build-release/lan3-agent/changing-drr8-r1 --connect 192.168.1.20 --control-port 50100
```

C receives its config and workload directly from B; do not edit a separate peer list there. Its terminal then requires no input. Each output folder must be new or empty.

Copy B's `build-release/lan3/changing-drr8-r1/peer0.conf` to **A** as `config-local/bench-owner.conf`. Start A:

```sh
./build-release/dsm_bench serve config-local/bench-owner.conf --csv build-release/lan3-owner/changing-drr8-r1.csv --run-id changing-drr8-r1
```

The checkpoint sequence is the same as the two-PC case:

| Prompt on B | Action |
|---|---|
| `OWNER_READY` | Wait for A's `READY 0`, then Enter on B; all B/C peers create regions and warm up |
| `BEGIN_READY` | Type `begin` on A; after `OK begin`, Enter on B starts B/C traffic |
| `END_SAVED` | All senders have drained. Type `end` on A; after `OK end`, Enter on B permits verification |
| `Client data verified...` | C's CSV has transferred to B. Type `quit` on A and wait for `BYE` |

### Collect on B

Copy A's owner CSV into B's case folder as `owner.csv`, then run:

```sh
python3 -B bench/collect_results.py --clients build-release/lan3/changing-drr8-r1 --owner-csv build-release/lan3/changing-drr8-r1/owner.csv
```

Require `VALIDATED`. B now holds `summary.csv`, `combined.csv`, all client CSVs/configs, `owner.csv`, `metadata.json`, and `agent-metadata.json` with C's platform/binary hash. C's stderr is copied up to 64 KiB; its complete log and original CSV remain in C's output folder. No manual transfer from C is needed. The collector rejects missing/unverified clients, settings mismatches, invalid coordination evidence, and owner/client accounting mismatches.

### Cases and repetitions

Repeat the B command with the settings below; also change the run ID and output paths in **all commands**. Start a fresh A owner and a fresh C agent every time. Copy the newly generated owner config for every case.

| Run ID for repetition 1 | Workload | B policy arguments |
|---|---|---|
| `changing-drr1-r1` | `--workload changing` | `--policy drr --quantum 1024` |
| `changing-drr8-r1` | `--workload changing` | `--policy drr --quantum 8192` |
| `changing-drr64-r1` | `--workload changing` | `--policy drr --quantum 65536` |
| `changing-scrr-r1` | `--workload changing` | `--policy scrr` (omit quantum) |
| `tuned-drr8-r1` | `--workload tuned` | `--policy drr --quantum 8192` |
| `tuned-scrr-r1` | `--workload tuned` | `--policy scrr` (omit quantum) |

`changing` uses two bulk peers by default, alternating 64 KiB/1 KiB every 5 s; C offers four 1 KiB writes every 20 ms. `tuned` always uses one continuous 8 KiB bulk peer and one continuous 1 KiB peer; `--bulk` does not change that control. Both use async window 32. Keep topology and settings fixed within each workload. The earlier local campaign's eight-bulk results are a separate topology.

Use `r2`, `r3`, etc. for repetitions; aim for five, report the number completed, vary order, and take cooldown breaks. For an initial connectivity check use `--seconds 1 --warmup 0.1` and a `smoke-...` run ID; keep it outside final data. If stopping, Ctrl+C on B and C, and `quit` on A. Partial files remain; interrupted cases cannot be collected. Network control waits have a timeout of at least five minutes; if C times out while B waits for operator input, stop both helpers and start over with new output folders.

### Timing and report fields

B tells C to choose a start 500 ms in its own future and schedules its own peers similarly. The acknowledgement bounds the **planned-start coordination skew**, plus millisecond rounding; starts with a control round trip above 100 ms are rejected. Local OS scheduling can add lateness, recorded as each client's `start_lag_us` and summary `max_client_start_lag_us`. This is bounded coordination, not an exact simultaneous-start claim.

Three-PC summary `job_s` covers B's scheduled start through receipt of the last B/C `DONE`, including drain and notification overhead, with a 1 ms rounding guard. Aggregate throughput divides all acknowledged payload bytes by this common interval, rather than assuming both sender PCs started at the same instant. `max_client_job_s` retains the longest local client duration. Per-request latency uses each sender's own monotonic clock. No timestamps from different PCs are subtracted; A's manual wall interval is not used for throughput. `throughput_basis` and `start_coordination_bound_ms` record this method in the saved files.

For the report, archive the entire B case folders plus machine/build/network notes. Compare median and min-max per-run p99, throughput, selection CPU, misses/rejections, sample counts, queue peaks, and per-peer byte shares across repetitions. Divide microseconds by 1,000 for milliseconds. A median of per-run p99 values is not a pooled p99. Queue peaks and achieved Jain fairness do not establish continuous backlog. The current Windows/MSVC `cpu_s`/`cpu_pct` process timer is unsuitable for CPU comparisons; omit those fields until fixed. Thread selection CPU uses a separate timer with platform-dependent resolution. Short local workflow checks are correctness evidence, not final performance results.

## If something fails

| Symptom | First check |
|---|---|
| Listener cannot start | Correct self IP, free port, no earlier demo/owner still running |
| C cannot connect to B | Start B first; correct B IP; allow TCP 50100; same control-port option on B/C |
| Three-PC start rejected | Control round trip exceeded 100 ms; check LAN/background load, then use fresh owner/agent/output folders |
| `configuration_mismatch` | Same reviewed build and exact complete peer list; use the newly generated owner config |
| Unavailable/deadline errors | Owner READY, actual library ports reachable, LAN/VPN route and firewall; a successful Ping example on another port is insufficient |
| Missing/existing region | Creation order, owner restart, leftover state; create a fresh case rather than changing state mid-run |
| Owner/client counts differ | Follow begin/end/verify order; keep other consoles off the measured owner; inspect logs and retain the failed case |
| Long latency or missed arrivals | CPU/network load, temperature, sender count and queueing; retain misses and failures in the results |
