"""Run benchmark clients on one PC; operate the memory owner on another PC."""
import argparse
import datetime
import hashlib
import ipaddress
import json
import math
import pathlib
import platform
import re
import sys
import time

from run_local import Process


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--owner-host", required=True, help="PC A's LAN IP")
    parser.add_argument("--client-host", required=True, help="PC B's LAN IP")
    parser.add_argument("--run-id", required=True)
    parser.add_argument("--workload", choices=("api", "tuned", "changing", "bursty", "equal", "overload"), default="api")
    parser.add_argument("--policy", choices=("fifo", "drr", "scrr"), default="fifo")
    parser.add_argument("--quantum", type=int, default=8192)
    parser.add_argument("--mode", choices=("blocking", "async_wait", "async_overlap", "async"), default="async_overlap")
    parser.add_argument("--bytes", type=int, default=65536, help="API payload bytes")
    parser.add_argument("--window", type=int)
    parser.add_argument("--compute-rounds", type=int, default=4)
    parser.add_argument("--ops", type=int, default=10000)
    parser.add_argument("--bulk", type=int, default=2)
    parser.add_argument("--base-port", type=int, default=50051)
    parser.add_argument("--seconds", type=float, default=30)
    parser.add_argument("--warmup", type=float, default=5)
    parser.add_argument("--phase-seconds", type=float, default=5)
    args = parser.parse_args(argv)
    args.binary = args.binary.resolve(); args.output = args.output.resolve()
    try:
        ipaddress.ip_address(args.owner_host); ipaddress.ip_address(args.client_host)
    except ValueError:
        parser.error("use literal LAN IP addresses for owner-host and client-host")
    if not args.binary.is_file() or (args.output.exists() and any(args.output.iterdir())):
        parser.error("binary must exist and output directory must be new or empty")
    if not re.fullmatch(r"[A-Za-z0-9_.-]{1,80}", args.run_id):
        parser.error("run-id must use 1..80 letters, digits, dots, underscores, or hyphens")
    if args.window is None:
        args.window = 1 if args.workload == "api" and args.mode != "async" else 32
    if (not 1 <= args.bulk <= 8 or not 1 <= args.window <= 64 or not 16 <= args.bytes <= 1048576
            or not 0 <= args.compute_rounds <= 100 or args.ops < 1 or not 1 <= args.quantum <= 1048576
            or any(not math.isfinite(value) or not 0.001 <= value <= 86400
                   for value in (args.seconds, args.phase_seconds))
            or not math.isfinite(args.warmup) or not 0 <= args.warmup <= 86400
            or 0 < args.warmup < 0.001):
        parser.error("invalid workload size or duration")
    if args.workload == "api" and (args.policy != "fifo" or args.bytes * args.window > 8388608
            or (args.mode != "async" and args.window != 1)):
        parser.error("API comparison requires FIFO and a valid window within the 8 MiB budget")
    if args.workload != "api":
        args.mode = "async"
        args.compute_rounds = 0
    roles = ["single"] if args.workload == "api" else ["bulk", "interactive"] if args.workload == "tuned" else \
        ["equal"] * (args.bulk + 1) if args.workload in ("equal", "overload") else ["bulk"] * args.bulk + ["interactive"]
    if not 1 <= args.base_port <= 65535 - len(roles):
        parser.error("port range exceeds 1..65535")
    args.output.mkdir(parents=True, exist_ok=True)
    members = "".join(f"peer={i},{args.owner_host if i == 0 else args.client_host},{args.base_port + i}\n"
                      for i in range(len(roles) + 1))
    for identity in range(len(roles) + 1):
        settings = f"self={identity}\nmetrics=true\nscheduler={args.policy if identity == 0 else 'fifo'}\n"
        if identity == 0 and args.policy == "drr":
            settings += f"drr_quantum={args.quantum}\n"
        (args.output / f"peer{identity}.conf").write_text(settings + members)
    metadata = {key: str(value) if isinstance(value, pathlib.Path) else value for key, value in vars(args).items()}
    metadata.update(scope="external owner on configured host; all sending peers share the client host",
                    utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                    client_platform=platform.platform(), python=sys.version,
                    binary_sha256=hashlib.sha256(args.binary.read_bytes()).hexdigest(),
                    expected_clients=list(range(1, len(roles) + 1)))
    def phase(value):
        metadata["status"] = value
        (args.output / "metadata.json").write_text(json.dumps(metadata, indent=2) + "\n")
    phase("prepared")
    print(f"Copy {args.output / 'peer0.conf'} to PC A as peer0.conf.", flush=True)
    print(f"On PC A: dsm_bench serve peer0.conf --csv owner.csv --run-id {args.run_id}", flush=True)
    print("OWNER_READY: wait for PC A's READY 0, then press Enter here.", flush=True)
    processes = []
    try:
        input()
        for identity, role in enumerate(roles, 1):
            size = args.bytes if args.workload == "api" else 1024 if role == "interactive" else \
                8192 if args.workload in ("tuned", "equal") else 1048576 if args.workload == "overload" else 65536
            command = [str(args.binary), "api" if args.workload == "api" else "schedule",
                       str(args.output / f"peer{identity}.conf"), "--csv", str(args.output / f"client{identity}.csv"),
                       "--run-id", args.run_id, "--owner", "0", "--mode", args.mode, "--role", role,
                       "--window", str(args.window), "--bytes", str(size), "--ops", str(args.ops),
                       "--compute-rounds", str(args.compute_rounds if args.workload == "api" else 0),
                       "--warmup", str(args.warmup), "--seconds", str(args.seconds),
                       "--phase-seconds", str(args.phase_seconds), "--coordinated"]
            if args.workload != "api":
                command += ["--workload", args.workload]
            processes.append(Process(command, args.output / f"client{identity}.log"))
        for identity, process in enumerate(processes, 1):
            process.expect(f"READY {identity}")
        phase("clients_ready")
        print("BEGIN_READY: type begin on PC A, wait for OK begin, then press Enter here.", flush=True)
        input()
        # Only the client PC's clock is used to start the senders together.
        start = int(time.time() * 1000) + 200
        for process in processes:
            process.send(f"start {start}")
        for identity, process in enumerate(processes, 1):
            process.expect(f"DONE {identity}")
        phase("clients_done")
        print("END_SAVED: type end on PC A, wait for OK end, then press Enter here.", flush=True)
        input()
        for process in processes:
            process.send("verify")
        for identity, process in enumerate(processes, 1):
            process.expect(f"FINISHED {identity}"); process.finish()
        phase("verified_pending_owner_csv")
        print("Client data verified. Quit the owner, copy owner.csv here, then run collect_results.py.", flush=True)
    except BaseException:
        phase("interrupted_or_failed")
        raise
    finally:
        for process in reversed(processes):
            process.close()


if __name__ == "__main__":
    try:
        main()
    except (EOFError, KeyboardInterrupt):
        print("Stopped; partial files retained. Stop the external owner with quit.", file=sys.stderr)
        sys.exit(130)
