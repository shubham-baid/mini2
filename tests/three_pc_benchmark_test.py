"""Short three-host orchestration checks using real processes on loopback."""
import contextlib
import copy
import csv
import io
import json
import pathlib
import queue
import shutil
import socket
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "bench"))
from collect_results import main as collect
from run_local import Process
from network_test import ports


def port_range(count):
    for base in ports(20):
        if base + count > 65535:
            continue
        try:
            with contextlib.ExitStack() as stack:
                for port in range(base, base + count):
                    stack.enter_context(socket.socket()).bind(("127.0.0.1", port))
                return base
        except OSError:
            pass
    raise RuntimeError("no free contiguous port range")


def prompt(process, prefix):
    while True:
        try:
            line = process.lines.get(timeout=15)
        except queue.Empty:
            line = None
        if line is None:
            process.log.flush()
            process.log.seek(0)
            raise RuntimeError(f"missing {prefix}: {process.log.read()}")
        if line.startswith(prefix):
            return


def rejected(folder, message):
    error = io.StringIO()
    with contextlib.redirect_stderr(error):
        try:
            collect(["--clients", str(folder), "--owner-csv", str(folder / "owner.csv")])
        except SystemExit as result:
            assert result.code == 2
        else:
            raise AssertionError("collector accepted invalid evidence")
    assert message in error.getvalue(), error.getvalue()
    assert not (folder / "summary.csv").exists()


def run(root, binary, folder, workload, policy, abort=False):
    folder.mkdir()
    clients, agent_folder = folder / "clients", folder / "agent"
    base = port_range(4)
    control_port = next(port for port in ports(10) if not base <= port <= base + 3)
    coordinator = Process([
        sys.executable, "-B", str(root / "bench/run_three_pc.py"), "coordinate",
        "--binary", str(binary), "--output", str(clients), "--run-id", folder.name,
        "--owner-host", "127.0.0.1", "--bulk-host", "127.0.0.1", "--interactive-host", "127.0.0.1",
        "--control-port", str(control_port), "--base-port", str(base),
        "--workload", workload, "--policy", policy, "--bulk", "2",
        "--seconds", "0.15", "--warmup", "0.02", "--phase-seconds", "0.05"], folder / "B.log")
    owner = agent = None
    try:
        prompt(coordinator, "AGENT_WAIT:")
        agent = Process([sys.executable, "-B", str(root / "bench/run_three_pc.py"), "agent",
                         "--binary", str(binary), "--output", str(agent_folder),
                         "--connect", "127.0.0.1", "--control-port", str(control_port)], folder / "C.log")
        prompt(coordinator, "OWNER_READY:")
        owner = Process([str(binary), "serve", str(clients / "peer0.conf"),
                         "--csv", str(clients / "owner.csv"), "--run-id", folder.name], folder / "A.log")
        owner.expect("READY 0")
        coordinator.send("")
        prompt(coordinator, "BEGIN_READY:")
        if abort:
            coordinator.process.stdin.close()  # Operator EOF, while all clients await start.
            assert coordinator.process.wait(timeout=10) == 130
            assert agent.process.wait(timeout=10) != 0
            for path in (clients, agent_folder):
                assert json.loads((path / "metadata.json").read_text())["status"] == "interrupted_or_failed"
            rejected(clients, "interrupted, failed, or already collected")
            for identity in range(1, 4):
                with socket.socket() as probe:
                    assert probe.connect_ex(("127.0.0.1", base + identity)) != 0, "client listener leaked"
            print("Three-PC operator interruption rejected; clients cleaned up")
            return
        owner.send("begin")
        owner.expect("OK begin")
        coordinator.send("")
        prompt(coordinator, "END_SAVED:")
        owner.send("end")
        owner.expect("OK end")
        coordinator.send("")
        prompt(coordinator, "Client data verified.")
        coordinator.finish()
        prompt(agent, "VERIFIED:")
        agent.finish()
        owner.send("quit")
        owner.expect("BYE")
        owner.finish()
        metadata = json.loads((clients / "metadata.json").read_text())
        identity = max(metadata["expected_clients"])
        assert (clients / f"client{identity}.csv").read_text() == (agent_folder / f"client{identity}.csv").read_text()
        assert metadata["bulk"] == (1 if workload == "tuned" else 2)
        assert 0 <= metadata["start_coordination_bound_ms"] <= 100
        if workload == "changing" and policy == "scrr":
            invalid = folder / "invalid-timing"
            shutil.copytree(clients, invalid)
            broken = copy.deepcopy(metadata)
            broken["measurement_elapsed_s"] = 0
            (invalid / "metadata.json").write_text(json.dumps(broken))
            rejected(invalid, "invalid three-PC timing")
            invalid = folder / "invalid-role"
            shutil.copytree(clients, invalid)
            path = invalid / f"client{identity}.csv"
            with path.open(newline="") as stream:
                rows = list(csv.DictReader(stream))
            rows[0]["role"] = "bulk"
            with path.open("w", newline="") as stream:
                writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
                writer.writeheader()
                writer.writerows(rows)
            rejected(invalid, "client settings do not match")
        collect(["--clients", str(clients), "--owner-csv", str(clients / "owner.csv")])
        with (clients / "summary.csv").open(newline="") as stream:
            summary = next(csv.DictReader(stream))
        with (clients / "combined.csv").open(newline="") as stream:
            rows = [row for row in csv.DictReader(stream) if row["row_type"] == "client"]
        assert float(summary["job_s"]) >= max(float(row["job_s"]) for row in rows)
        expected = sum(int(row["completed_bytes"]) for row in rows) / (1048576 * float(summary["job_s"]))
        assert abs(float(summary["throughput_mib_s"]) - expected) < 1e-6
        assert summary["policy"] == policy and summary["verified"] == "1"
        assert json.loads((clients / "metadata.json").read_text())["status"] == "validated"
    finally:
        for process in (agent, coordinator, owner):
            if process:
                process.close()


if __name__ == "__main__":
    root = pathlib.Path(__file__).resolve().parents[1]
    binary = pathlib.Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix="mini2-three-pc-") as temporary:
        folder = pathlib.Path(temporary)
        for workload in ("tuned", "changing"):
            for policy in ("drr", "scrr"):
                run(root, binary, folder / f"{workload}-{policy}", workload, policy)
        run(root, binary, folder / "interrupted", "changing", "scrr", abort=True)
    print("Three-PC coordination, automatic C CSV transfer, timing/accounting, and cleanup passed locally")
