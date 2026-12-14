"""Exercise cross-PC operator checkpoints with separate loopback processes."""
import copy
import csv
import json
import pathlib
import queue
import socket
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "bench"))
from collect_results import main as collect
from run_local import Process, summarize


def port_range(count):
    for attempt in range(100):
        sockets = []
        try:
            first = socket.socket(); sockets.append(first)
            first.bind(("127.0.0.1", 0)); base = first.getsockname()[1]
            if base + count > 65535:
                continue
            for offset in range(1, count):
                sock = socket.socket(); sockets.append(sock)
                sock.bind(("127.0.0.1", base + offset))
            return base
        except OSError:
            pass
        finally:
            for sock in sockets:
                sock.close()
    raise RuntimeError("could not find a free contiguous test port range")


def prompt(process, prefix):
    while True:
        try:
            line = process.lines.get(timeout=20)
        except queue.Empty:
            line = None
        if line is None:
            process.log.flush(); process.log.seek(0)
            raise RuntimeError(f"missing {prefix}: {process.log.read()}")
        if line.startswith(prefix):
            return


root = pathlib.Path(__file__).resolve().parents[1]
binary = pathlib.Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory(prefix="mini2-lan-ready-") as directory:
    for workload, policy in (("api", "fifo"), ("tuned", "drr"), ("changing", "scrr")):
        folder = pathlib.Path(directory) / workload
        driver = Process([sys.executable, "-B", str(root / "bench/run_clients.py"),
                          "--binary", str(binary), "--output", str(folder),
                          "--owner-host", "127.0.0.1", "--client-host", "127.0.0.1",
                          "--base-port", str(port_range(3)), "--run-id", workload,
                          "--workload", workload, "--policy", policy, "--bulk", "1",
                          "--seconds", "0.15", "--warmup", "0.02", "--ops", "32"],
                         pathlib.Path(directory) / f"{workload}.log")
        owner = None
        try:
            prompt(driver, "OWNER_READY:")
            owner = Process([str(binary), "serve", str(folder / "peer0.conf"),
                             "--csv", str(folder / "owner.csv"), "--run-id", workload],
                            pathlib.Path(directory) / f"{workload}-owner.log")
            owner.expect("READY 0"); driver.send("")
            prompt(driver, "BEGIN_READY:")
            owner.send("begin"); owner.expect("OK begin"); driver.send("")
            prompt(driver, "END_SAVED:")
            owner.send("end"); owner.expect("OK end"); driver.send("")
            prompt(driver, "Client data verified."); driver.finish()
            owner.send("quit"); owner.expect("BYE"); owner.finish()
            collect(["--clients", str(folder), "--owner-csv", str(folder / "owner.csv")])
            metadata = json.loads((folder / "metadata.json").read_text())
            assert metadata["status"] == "validated"
            with (folder / "combined.csv").open(newline="") as source:
                rows = list(csv.DictReader(source))
            assert all(row["owner_policy"] == policy for row in rows)
            broken = copy.deepcopy(rows)
            peer = next(row for row in broken if row["row_type"] == "owner_peer" and row["source_peer"] == "1")
            peer["owner_executed_bytes"] = str(int(peer["owner_executed_bytes"]) + 1)
            try:
                summarize(broken)
            except ValueError:
                pass
            else:
                raise AssertionError("collector accepted mismatching owner/client byte counts")
        finally:
            driver.close()
            if owner:
                owner.close()
print("Cross-PC workflow checkpoints and CSV validation passed locally")
