# Two-PC checks and benchmark procedure

The workflow below has a short loopback process test. Physical two-PC execution is still pending. Use a permitted LAN/mobile network as specified in the [assignment](mini_2_overview.md); the library currently assumes trusted peers without TLS/authentication.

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

## 4. Measure one case across PCs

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

For scheduling, for example on B:

```sh
python3 -B bench/run_clients.py --binary build-release/dsm_bench --owner-host 192.168.1.10 --client-host 192.168.1.20 --output build-release/lan-changing-drr8-r1 --run-id changing-drr8-r1 --workload changing --policy drr --quantum 8192 --bulk 2 --window 32
```

Repeat with `--policy scrr` (omit quantum), and DRR quanta 1024/65536 if measuring tuning sensitivity. A steady `--workload tuned` control runs two busy peers with 8 KiB/1 KiB writes. `changing` uses the chosen bulk count plus one interactive peer; all senders run on B and all measured memory is on A.

Choose a workload matrix before final measurement. Aim for five repetitions, alternate policy/mode order, take cooldown breaks, and report how many repetitions actually completed. Keep peer count, window, request sizes, phase duration, hardware/network and build settings fixed within each comparison. The helper defaults to two bulk peers; the interrupted local campaign used eight, so absolute local/LAN throughput is not directly comparable unless topology is matched.

Check p95/p99, throughput, misses/rejects, sample counts, queue peaks and per-peer bytes together. Fairness requires attention to whether sources remained backlogged; a queue peak alone is insufficient. Scheduler CPU clocks have platform-dependent resolution, especially on Windows. Keep each case's CSVs/metadata and record both machines' commit IDs, OS/CPU/build and network type. Compare measured outcomes, including cases where DRR performs well.

If stopping, press Ctrl+C on B; the helper closes its clients and preserves partial files. Stop A with `quit`. Interrupted runs are excluded by the collector; use a new directory to try again.

## If something fails

| Symptom | First check |
|---|---|
| Listener cannot start | Correct self IP, free port, no earlier demo/owner still running |
| `configuration_mismatch` | Same reviewed build and exact complete peer list; use the newly generated owner config |
| Unavailable/deadline errors | Owner READY, actual library ports reachable, LAN/VPN route and firewall; a successful Ping example on another port is insufficient |
| Missing/existing region | Creation order, owner restart, leftover state; create a fresh case rather than changing state mid-run |
| Owner/client counts differ | Follow begin/end/verify order; keep other consoles off the measured owner; inspect logs and retain the failed case |
| Long latency or missed arrivals | CPU/network load, temperature, sender count and queueing; retain misses and failures in the results |
