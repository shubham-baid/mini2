"""Three-PC scheduler case: A owns memory, B sends bulk, C sends interactive traffic."""
import argparse
import datetime
import hashlib
import ipaddress
import json
import math
import pathlib
import platform
import re
import socket
import sys
import time

from run_local import Process


class Control:
    """One trusted-LAN connection; JSON lines carry coordination and one result CSV."""
    def __init__(self, connection):
        self.stream = connection.makefile("rwb")

    def send(self, event, **fields):
        self.stream.write((json.dumps(dict(event=event, **fields)) + "\n").encode())
        self.stream.flush()

    def expect(self, event):
        line = self.stream.readline(2 * 1024 * 1024)
        if not line or not line.endswith(b"\n"):
            raise RuntimeError("control connection closed or message too large")
        message = json.loads(line)
        if message.get("event") != event:
            raise RuntimeError(f"expected {event}, received {message}")
        return message

    def close(self):
        self.stream.close()


def save(folder, metadata, status):
    metadata["status"] = status
    (folder / "metadata.json").write_text(json.dumps(metadata, indent=2) + "\n")


def machine(binary):
    return dict(platform=platform.platform(), python=sys.version,
                binary_sha256=hashlib.sha256(binary.read_bytes()).hexdigest())


def launch(binary, folder, identity, role, plan):
    size = 1024 if role == "interactive" else 8192 if plan["workload"] == "tuned" else 65536
    return Process([
        str(binary), "schedule", str(folder / f"peer{identity}.conf"),
        "--csv", str(folder / f"client{identity}.csv"), "--run-id", plan["run_id"],
        "--owner", "0", "--workload", plan["workload"], "--role", role,
        "--window", str(plan["window"]), "--bytes", str(size),
        "--compute-rounds", "0", "--warmup", str(plan["warmup"]),
        "--seconds", str(plan["seconds"]), "--phase-seconds", str(plan["phase_seconds"]),
        "--coordinated"], folder / f"client{identity}.log",
        timeout=max(300, plan["seconds"] + plan["warmup"] + 60))


def coordinate(args):
    bulk = 1 if args.workload == "tuned" else args.bulk
    interactive = bulk + 1
    members = "".join(
        f"peer={i},{args.owner_host if i == 0 else args.interactive_host if i == interactive else args.bulk_host},{args.base_port + i}\n"
        for i in range(interactive + 1))
    for identity in range(interactive + 1):
        settings = f"self={identity}\nmetrics=true\nscheduler={args.policy if identity == 0 else 'fifo'}\n"
        if identity == 0 and args.policy == "drr":
            settings += f"drr_quantum={args.quantum}\n"
        (args.output / f"peer{identity}.conf").write_text(settings + members)
    plan = dict(run_id=args.run_id, workload=args.workload, policy=args.policy,
                quantum=args.quantum, window=args.window, seconds=args.seconds,
                warmup=args.warmup, phase_seconds=args.phase_seconds, bulk=bulk)
    metadata = dict(plan, topology="three_pc", expected_clients=list(range(1, interactive + 1)),
                    owner_host=args.owner_host, bulk_host=args.bulk_host,
                    interactive_host=args.interactive_host, base_port=args.base_port,
                    control_port=args.control_port, coordinator=machine(args.binary),
                    utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                    throughput_basis="coordinator scheduled start through last DONE notification")
    save(args.output, metadata, "prepared")
    clients = []
    control = None
    try:
        with socket.socket() as listener:
            listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            listener.bind((args.bulk_host, args.control_port))
            listener.listen(1)
            listener.settimeout(300)
            print(f"Copy {args.output / 'peer0.conf'} to PC A for this case.", flush=True)
            print(f"AGENT_WAIT: start PC C with agent --connect {args.bulk_host} --control-port {args.control_port}", flush=True)
            connection, _ = listener.accept()
        with connection:
            connection.settimeout(max(300, args.seconds + args.warmup + 60))
            control = Control(connection)
            hello = control.expect("hello")
            if hello.get("protocol") != 1:
                raise RuntimeError("three-PC helper protocol differs")
            control.send("plan", plan=plan, identity=interactive,
                         config=(args.output / f"peer{interactive}.conf").read_text())
            control.expect("agent_ready")
            metadata["agent"] = hello["machine"]
            print("OWNER_READY: start A's owner with this config/run ID; wait for READY 0, then press Enter.", flush=True)
            input()
            control.send("warmup")
            for identity in range(1, interactive):
                clients.append(launch(args.binary, args.output, identity, "bulk", plan))
            for identity, process in enumerate(clients, 1):
                process.expect(f"READY {identity}")
            control.expect("ready")
            save(args.output, metadata, "clients_ready")
            print("BEGIN_READY: type begin on A, wait for OK begin, then press Enter here.", flush=True)
            input()
            # Each PC converts its own local wall-time target to a steady clock.
            # C's target is set after this send and before its acknowledgement.
            # Their planned-start skew is therefore bounded by the control round trip.
            launch_delay_ms = 500
            sent = time.monotonic()
            target = int(time.time() * 1000) + launch_delay_ms
            # One millisecond guard covers integer wall-target rounding.
            planned_start = sent + (launch_delay_ms - 1) / 1000
            control.send("start", delay_ms=launch_delay_ms)
            for process in clients:
                process.send(f"start {target}")
            control.expect("started")
            metadata["start_coordination_bound_ms"] = (time.monotonic() - sent) * 1000
            if metadata["start_coordination_bound_ms"] > 100:
                raise RuntimeError("start coordination exceeded 100 ms; retry with a fresh owner/output")
            for identity, process in enumerate(clients, 1):
                process.expect(f"DONE {identity}")
            control.expect("done")
            metadata["measurement_elapsed_s"] = time.monotonic() - planned_start
            save(args.output, metadata, "clients_done")
            print("END_SAVED: type end on A, wait for OK end, then press Enter here.", flush=True)
            input()
            for process in clients:
                process.send("verify")
            control.send("verify")
            for identity, process in enumerate(clients, 1):
                process.expect(f"FINISHED {identity}")
                process.finish()
            result = control.expect("result")
            (args.output / f"client{interactive}.csv").write_text(result["csv"])
            (args.output / f"client{interactive}.log").write_text(result["stderr"])
            (args.output / "agent-metadata.json").write_text(json.dumps(result["metadata"], indent=2) + "\n")
            if result["metadata"]["status"] != "verified":
                raise RuntimeError("PC C did not verify its data")
            save(args.output, metadata, "verified_pending_owner_csv")
            print("Client data verified. C's CSV is copied here automatically. Quit A, copy owner.csv here, then collect_results.py.", flush=True)
    except BaseException:
        save(args.output, metadata, "interrupted_or_failed")
        raise
    finally:
        if control:
            control.close()
        for process in reversed(clients):
            process.close()


def agent(args):
    metadata = dict(machine(args.binary), utc=datetime.datetime.now(datetime.timezone.utc).isoformat())
    save(args.output, metadata, "prepared")
    process = control = None
    try:
        with socket.create_connection((args.connect, args.control_port), timeout=10) as connection:
            connection.settimeout(300)
            control = Control(connection)
            control.send("hello", protocol=1, machine=metadata)
            received = control.expect("plan")
            plan, identity = received["plan"], received["identity"]
            if (plan["workload"] not in ("tuned", "changing") or
                    not isinstance(identity, int) or not 2 <= identity <= 9):
                raise RuntimeError("invalid scheduler plan")
            connection.settimeout(max(300, plan["seconds"] + plan["warmup"] + 60))
            metadata.update(plan=plan, run_id=plan["run_id"], node_id=identity)
            (args.output / f"peer{identity}.conf").write_text(received["config"])
            save(args.output, metadata, "prepared")
            control.send("agent_ready")
            print(f"CONNECTED: run={plan['run_id']}, peer={identity}; B controls the remaining steps.", flush=True)
            control.expect("warmup")
            process = launch(args.binary, args.output, identity, "interactive", plan)
            process.expect(f"READY {identity}")
            save(args.output, metadata, "clients_ready")
            control.send("ready")
            instruction = control.expect("start")
            delay = instruction["delay_ms"]
            if delay != 500:
                raise RuntimeError("unexpected start delay")
            process.send(f"start {int(time.time() * 1000) + delay}")
            control.send("started")
            process.expect(f"DONE {identity}")
            save(args.output, metadata, "clients_done")
            control.send("done")
            control.expect("verify")
            process.send("verify")
            process.expect(f"FINISHED {identity}")
            process.finish()
            save(args.output, metadata, "verified")
            process.log.flush()
            process.log.seek(0)
            control.send("result", csv=(args.output / f"client{identity}.csv").read_text(),
                         stderr=process.log.read(65536), metadata=metadata)
            print("VERIFIED: interactive CSV sent to B; full local files retained.", flush=True)
    except BaseException:
        save(args.output, metadata, "interrupted_or_failed")
        raise
    finally:
        if control:
            control.close()
        if process:
            process.close()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    for name in ("coordinate", "agent"):
        sub = commands.add_parser(name)
        sub.add_argument("--binary", type=pathlib.Path, required=True)
        sub.add_argument("--output", type=pathlib.Path, required=True)
        sub.add_argument("--control-port", type=int, default=50100)
        if name == "agent":
            sub.add_argument("--connect", required=True, help="PC B's LAN IP")
        else:
            for host in ("owner", "bulk", "interactive"):
                sub.add_argument(f"--{host}-host", required=True)
            sub.add_argument("--run-id", required=True)
            sub.add_argument("--workload", choices=("tuned", "changing"), default="changing")
            sub.add_argument("--policy", choices=("drr", "scrr"), required=True)
            sub.add_argument("--quantum", type=int, default=8192)
            sub.add_argument("--bulk", type=int, default=2)
            sub.add_argument("--window", type=int, default=32)
            sub.add_argument("--seconds", type=float, default=30)
            sub.add_argument("--warmup", type=float, default=5)
            sub.add_argument("--phase-seconds", type=float, default=5)
            sub.add_argument("--base-port", type=int, default=50051)
    args = parser.parse_args(argv)
    args.binary = args.binary.resolve()
    args.output = args.output.resolve()
    if not args.binary.is_file() or (args.output.exists() and
            (not args.output.is_dir() or any(args.output.iterdir()))):
        parser.error("binary must exist and output directory must be new or empty")
    hosts = [args.connect] if args.command == "agent" else [args.owner_host, args.bulk_host, args.interactive_host]
    try:
        for host in hosts:
            ipaddress.IPv4Address(host)
    except ValueError:
        parser.error("use literal IPv4 LAN addresses")
    if not 1 <= args.control_port <= 65535:
        parser.error("invalid control port")
    if args.command == "coordinate":
        if (not re.fullmatch(r"[A-Za-z0-9_.-]{1,80}", args.run_id)
                or not 1 <= args.bulk <= 8 or not 1 <= args.window <= 64
                or not 1 <= args.quantum <= 1048576
                or any(not math.isfinite(v) or not 0.001 <= v <= 86400
                       for v in (args.seconds, args.phase_seconds))
                or not math.isfinite(args.warmup) or not 0 <= args.warmup <= 86400
                or 0 < args.warmup < 0.001):
            parser.error("invalid run ID, workload size, or duration")
        count = (1 if args.workload == "tuned" else args.bulk) + 1
        if not 1 <= args.base_port <= 65535 - count or args.base_port <= args.control_port <= args.base_port + count:
            parser.error("invalid or overlapping memory/control ports")
    args.output.mkdir(parents=True, exist_ok=True)
    (coordinate if args.command == "coordinate" else agent)(args)


if __name__ == "__main__":
    try:
        main()
    except (EOFError, KeyboardInterrupt):
        print("Stopped; partial files retained. Stop PC A's owner with quit.", file=sys.stderr)
        sys.exit(130)
