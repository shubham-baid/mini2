"""Local process orchestration; all measured work runs in dsm_bench."""
import argparse
import csv
import datetime
import hashlib
import json
import math
import pathlib
import platform
import queue
import random
import socket
import subprocess
import sys
import threading
import time


class Process:
    def __init__(self, command, log, timeout=300):
        self.log = open(log, "w+")
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=self.log, text=True, bufsize=1)
        self.lines = queue.Queue()
        self.timeout = timeout
        def reader():
            for line in self.process.stdout:
                self.lines.put(line.strip())
            self.lines.put(None)
        self.reader = threading.Thread(target=reader, daemon=True)
        self.reader.start()

    def send(self, line):
        self.process.stdin.write(line + "\n")
        self.process.stdin.flush()

    def expect(self, expected):
        try:
            actual = self.lines.get(timeout=self.timeout)
        except queue.Empty:
            actual = "<timeout>"
        if actual != expected:
            self.log.flush()
            self.log.seek(0)
            raise RuntimeError(f"expected {expected!r}, got {actual!r}: {self.log.read()}")

    def finish(self):
        code = self.process.wait(timeout=10)
        if code:
            self.log.flush(); self.log.seek(0)
            raise RuntimeError(f"benchmark exited {code}: {self.log.read()}")

    def close(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill(); self.process.wait(timeout=5)
        self.reader.join(timeout=1)
        self.process.stdin.close(); self.process.stdout.close(); self.log.close()


def ports(count):
    sockets = [socket.socket() for _ in range(count)]
    try:
        for item in sockets:
            item.bind(("127.0.0.1", 0))
        return [item.getsockname()[1] for item in sockets]
    finally:
        for item in sockets:
            item.close()


def append_csv(path, rows):
    if not rows:
        return
    existing = path.exists() and path.stat().st_size
    with path.open("a", newline="") as output:
        writer = csv.DictWriter(output, fieldnames=list(rows[0]))
        if not existing:
            writer.writeheader()
        writer.writerows(rows)


def run_case(args, label, policy, quantum, workload, modes, compute=0, repetition=1):
    run_id = f"{label}-r{repetition}"
    folder = args.output / run_id
    folder.mkdir()
    endpoints = ports(len(modes) + 1)
    members = "".join(f"peer={i},127.0.0.1,{port}\n" for i, port in enumerate(endpoints))
    configs = []
    for identity in range(len(endpoints)):
        settings = f"self={identity}\nmetrics=true\nscheduler={policy if identity == 0 else 'fifo'}\n"
        if identity == 0 and policy == "drr":
            settings += f"drr_quantum={quantum}\n"
        path = folder / f"peer{identity}.conf"
        path.write_text(settings + members)
        configs.append(path)
    common = ["--run-id", run_id, "--warmup", str(args.warmup), "--seconds", str(args.seconds)]
    processes = []
    try:
        owner = Process([str(args.binary), "serve", str(configs[0]), "--csv", str(folder / "owner.csv"),
                         *common], folder / "owner.log")
        processes.append(owner); owner.expect("READY 0")
        clients = []
        for identity, (mode, role, window, size) in enumerate(modes, 1):
            command = [str(args.binary), "api" if workload == "api" else "schedule", str(configs[identity]),
                       "--owner", "0", "--csv", str(folder / f"client{identity}.csv"),
                       "--mode", mode, "--role", role, "--window", str(window), "--bytes", str(size),
                       "--ops", str(args.ops), "--compute-rounds", str(compute), "--coordinated",
                       "--phase-seconds", str(args.phase_seconds), *common]
            if workload != "api":
                command += ["--workload", workload, "--rate", str(args.rate)]
            client = Process(command, folder / f"client{identity}.log")
            clients.append(client); processes.append(client)
        for identity, client in enumerate(clients, 1):
            client.expect(f"READY {identity}")
        # One host clock coordinates launch. Timed durations themselves use steady clocks.
        start = int(time.time() * 1000) + 200
        owner.send(f"begin {start}")
        for client in clients:
            client.send(f"start {start}")
        owner.expect("OK begin")
        for identity, client in enumerate(clients, 1):
            client.expect(f"DONE {identity}")
        owner.send("end"); owner.expect("OK end")
        # Verification RPCs are intentionally outside the owner's measurement window.
        for client in clients:
            client.send("verify")
        for identity, client in enumerate(clients, 1):
            client.expect(f"FINISHED {identity}"); client.finish()
        owner.send("quit"); owner.expect("BYE"); owner.finish()
    finally:
        for process in reversed(processes):
            process.close()
    rows = []
    for path in [folder / "owner.csv", *(folder / f"client{i}.csv" for i in range(1, len(modes) + 1))]:
        with path.open(newline="") as source:
            rows.extend(csv.DictReader(source))
    normalized, summary = summarize(rows)
    if summary["policy"] != policy or summary["quantum"] != (quantum if policy == "drr" else 0):
        raise ValueError("owner settings do not match the requested case")
    append_csv(args.output / "combined.csv", normalized)
    append_csv(args.output / "summary.csv", [summary])
    print(f"{run_id}: {summary['throughput_mib_s']:.2f} MiB/s, queue peak {summary['owner_peak_queue_ops']}, "
          f"rejects {summary['rejected']}, missed {summary['missed']}", flush=True)
    return normalized


def summarize(rows):
    """Validate one measured case and normalize actual owner settings; no RPCs."""
    def require(condition, message):
        if not condition:
            raise ValueError(message)
    owners = [row for row in rows if row["row_type"] == "owner"]
    clients = [row for row in rows if row["row_type"] == "client"]
    peers = [row for row in rows if row["row_type"] == "owner_peer"]
    require(len(owners) == 1 and bool(clients), "need one owner snapshot and at least one client")
    owner_row = owners[0]
    run_id, policy = owner_row["run_id"], owner_row["node_policy"]
    quantum = int(owner_row["quantum"])
    require(all(row["run_id"] == run_id for row in rows), "CSV run IDs differ")
    require(len({row["node_id"] for row in clients}) == len(clients), "duplicate client CSV")
    peer_rows = {int(row["source_peer"]): row for row in peers}
    require(len(peer_rows) == len(peers), "duplicate owner peer snapshot")
    first = clients[0]
    workload = "api" if first["workload"] == "fixed_job" else first["workload"]
    require(all(row["workload"] == first["workload"] for row in clients), "workloads differ")
    for row in clients:
        require(row["owner_id"] == owner_row["node_id"], "client used a different owner")
        require(row["verified"] == "1" and row["errors"] == "0", "client failed data/error checks")
        completed = int(row["completed"])
        require(completed > 0 and float(row["job_s"]) > 0, "no completed measured work")
        require(int(row["latency_samples"]) == completed, "latency sample count differs")
        require(int(row["submitted"]) == completed + int(row["rejected"]), "submission count differs")
        require(int(row["offered"]) == sum(int(row[key]) for key in
                ("submitted", "missed_late", "missed_window")), "offered arrival count differs")
        peer = peer_rows.get(int(row["node_id"]))
        require(peer is not None, "owner is missing this source peer")
        require(int(peer["owner_executed_ops"]) == completed, "owner/client operation counts differ")
        require(int(peer["owner_executed_bytes"]) == int(row["completed_bytes"]), "owner/client bytes differ")
        if workload == "api":
            require(completed == int(row["ops_target"]) and row["rejected"] == "0", "API job did unequal work")
    identities = {int(row["node_id"]) for row in clients}
    require(all(int(row["owner_executed_ops"]) == 0 for peer, row in peer_rows.items()
                if peer not in identities), "unmeasured peer traffic reached the owner")
    for row in rows:
        row["owner_policy"] = policy
        row["quantum"] = str(quantum)
    continuous = clients if workload in ("tuned", "equal") else [row for row in clients if row["role"] == "bulk"]
    if workload in ("api", "overload"):
        continuous = []
    served = [int(peer_rows[int(row["node_id"])]["owner_executed_bytes"]) for row in continuous]
    fairness = sum(served) ** 2 / (len(served) * sum(value * value for value in served)) if len(served) > 1 and any(served) else ""
    interactive = [row for row in clients if row["role"] == "interactive"]
    elapsed = max(float(row["job_s"]) for row in clients)
    summary = dict(run_id=run_id, comparison="api" if workload == "api" else "scheduler", workload=workload,
                   policy=policy, quantum=quantum,
                   api_mode=first["api_mode"], window=int(first["window"]),
                   compute_rounds=int(first["compute_rounds"]), clients=len(clients), job_s=elapsed,
                   throughput_mib_s=sum(int(row["completed_bytes"]) for row in clients) / (1048576 * elapsed),
                   interactive_p95_us=max((int(row["latency_p95_us"]) for row in interactive), default=""),
                   interactive_p99_us=max((int(row["latency_p99_us"]) for row in interactive), default=""),
                   rejected=sum(int(row["rejected"]) for row in clients),
                   missed=sum(int(row["missed_late"]) + int(row["missed_window"]) for row in clients),
                   jain_continuous=fairness, fairness_peers=len(continuous),
                   owner_peak_queue_ops=owner_row["queue_peak_ops"],
                   owner_peak_queue_bytes=owner_row["queue_peak_bytes"],
                   owner_selections=owner_row["selections"],
                   owner_selection_cpu_ns=owner_row["selection_cpu_ns"],
                   owner_selection_cpu_ns_per_op=int(owner_row["selection_cpu_ns"]) / max(1, int(owner_row["selections"])),
                   missed_drr_visits=owner_row["missed_drr_visits"], verified=1)
    return rows, summary


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--suite", choices=("api", "scheduler", "all"), default="all")
    parser.add_argument("--workloads", default="tuned,changing")
    parser.add_argument("--quanta", default="1024,8192,65536")
    parser.add_argument("--seconds", type=float, default=30)
    parser.add_argument("--warmup", type=float, default=5)
    parser.add_argument("--reps", type=int, default=5)
    parser.add_argument("--bulk", type=int, default=8)
    parser.add_argument("--window", type=int, default=32)
    parser.add_argument("--ops", type=int, default=10000)
    parser.add_argument("--api-bytes", type=int, default=65536, help="payload bytes for API jobs (16..262144)")
    parser.add_argument("--phase-seconds", type=float, default=5)
    parser.add_argument("--rate", type=int, default=100000)
    parser.add_argument("--seed", type=int, help="shuffle case order reproducibly within each repetition")
    parser.add_argument("--quick", action="store_true")
    args = parser.parse_args(argv)
    args.binary = args.binary.resolve(); args.output = args.output.resolve()
    if not args.binary.is_file():
        parser.error("benchmark binary not found")
    if args.output.exists() and any(args.output.iterdir()):
        parser.error("output directory must be new or empty")
    workloads = args.workloads.split(",")
    if any(name not in ("tuned", "changing", "bursty", "equal", "overload") for name in workloads):
        parser.error("unknown workload")
    try:
        quanta = [int(value) for value in args.quanta.split(",")]
    except ValueError:
        parser.error("quanta must be integers")
    if not quanta or any(q < 1 or q > 1048576 for q in quanta):
        parser.error("quanta must be in 1..1048576")
    if args.quick:
        args.seconds = 0.25; args.warmup = 0.05; args.reps = 1
        args.ops = 64; args.bulk = min(args.bulk, 2); args.phase_seconds = 0.05
        args.api_bytes = 4096
    if (not math.isfinite(args.seconds) or not 0.001 <= args.seconds <= 86400
            or not math.isfinite(args.warmup) or not 0 <= args.warmup <= 86400
            or 0 < args.warmup < 0.001
            or args.reps < 1 or not 1 <= args.bulk <= 32 or not 1 <= args.window <= 64 or args.ops < 1
            or not 16 <= args.api_bytes <= 262144
            or not 0.001 <= args.phase_seconds <= 86400 or not math.isfinite(args.phase_seconds)
            or not 1 <= args.rate <= 1000000):
        parser.error("invalid workload size or duration")
    args.output.mkdir(parents=True, exist_ok=True)
    metadata = {key: str(value) if isinstance(value, pathlib.Path) else value for key, value in vars(args).items()}
    metadata.update(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(), platform=platform.platform(),
                    python=sys.version, binary_sha256=hashlib.sha256(args.binary.read_bytes()).hexdigest(),
                    scope="local smoke; not two-computer evidence" if args.quick else "local benchmark")
    (args.output / "metadata.json").write_text(json.dumps(metadata, indent=2) + "\n")
    cases = []
    if args.suite in ("api", "all"):
        for compute in (0, 4):
            for mode, window in (("blocking", 1), ("async_wait", 1), ("async_overlap", 1), ("async", 8), ("async", 32)):
                size = args.api_bytes
                cases.append((f"api-c{compute}-{mode}-w{window}", "fifo", 0, "api",
                              [(mode, "single", window, size)], compute))
    if args.suite in ("scheduler", "all"):
        for workload in workloads:
            roles = ["bulk", "interactive"] if workload == "tuned" else \
                ["equal"] * (args.bulk + 1) if workload in ("equal", "overload") else ["bulk"] * args.bulk + ["interactive"]
            modes = [("async", role, args.window, 1024 if role == "interactive" else
                      1048576 if workload == "overload" else 8192 if workload in ("tuned", "equal") else 65536)
                     for role in roles]
            for policy, quantum in [*(('drr', q) for q in quanta), ("scrr", 0)]:
                cases.append((f"scheduler-{workload}-{policy}-q{quantum}", policy, quantum, workload, modes, 0))
    rng = random.Random(args.seed) if args.seed is not None else None
    for repetition in range(1, args.reps + 1):
        ordered = list(cases)
        if rng is not None:
            rng.shuffle(ordered)
        for case in ordered:
            run_case(args, *case, repetition=repetition)
    print(f"Saved {args.output / 'summary.csv'} and {args.output / 'combined.csv'}", flush=True)


if __name__ == "__main__":
    main()
