"""Run real remote API/scheduler jobs and validate their CSV accounting."""
import csv
import pathlib
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "bench"))
import run_local

with tempfile.TemporaryDirectory(prefix="mini2-benchmark-test-") as directory:
    output = pathlib.Path(directory)
    run_local.main(["--binary", sys.argv[1], "--output", directory, "--quick",
                    "--quanta", "8192", "--bulk", "1", "--seed", "275", "--api-bytes", "4096",
                    "--workloads", "tuned,changing,bursty,equal,overload"])
    with (output / "summary.csv").open(newline="") as source:
        rows = list(csv.DictReader(source))
    api = [row for row in rows if row["comparison"] == "api"]
    schedulers = [row for row in rows if row["comparison"] == "scheduler"]
    assert len(api) == 10 and len(schedulers) == 10
    assert {row["policy"] for row in schedulers} == {"drr", "scrr"}
    assert all(row["verified"] == "1" for row in rows)
    assert any(int(row["owner_peak_queue_ops"]) > 1 for row in schedulers)
    # Windows thread CPU accounting can round short selection work to zero.
    assert all(int(row["owner_selection_cpu_ns"]) >= 0 for row in schedulers)
    if sys.platform != "win32":
        assert all(int(row["owner_selection_cpu_ns"]) > 0 for row in schedulers)
    assert sum(int(row["missed"]) + int(row["rejected"]) for row in schedulers
               if row["workload"] == "overload") > 0
    assert all(0 < float(row["jain_continuous"]) <= 1 for row in schedulers
               if row["workload"] in ("tuned", "equal"))
    with (output / "combined.csv").open(newline="") as source:
        clients = [row for row in csv.DictReader(source) if row["row_type"] == "client"]
    assert len(clients) == 30
    assert all(row["errors"] == "0" and row["verified"] == "1" for row in clients)
    assert all(int(row["completed"]) == 64 for row in clients if row["workload"] == "fixed_job")
    assert all(float(row["cpu_s"]) >= 0 and int(row["threads_start"]) > 0 for row in clients)
print("Benchmark CSV tests passed")
