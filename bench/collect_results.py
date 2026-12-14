"""Check a cross-PC case after copying its owner CSV to the client PC."""
import argparse
import csv
import json
import math
import pathlib

from run_local import append_csv, summarize


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--clients", type=pathlib.Path, required=True, help="run_clients.py output directory")
    parser.add_argument("--owner-csv", type=pathlib.Path, required=True)
    args = parser.parse_args(argv)
    metadata = json.loads((args.clients / "metadata.json").read_text())
    if metadata["status"] != "verified_pending_owner_csv":
        parser.error("client run was interrupted, failed, or already collected")
    paths = [args.owner_csv, *(args.clients / f"client{i}.csv" for i in metadata["expected_clients"])]
    rows = []
    for path in paths:
        with path.open(newline="") as source:
            rows.extend(csv.DictReader(source))
    rows, summary = summarize(rows)
    identities = {int(row["node_id"]) for row in rows if row["row_type"] == "client"}
    if (summary["run_id"] != metadata["run_id"] or summary["policy"] != metadata["policy"]
            or summary["quantum"] != (metadata["quantum"] if metadata["policy"] == "drr" else 0)
            or identities != set(metadata["expected_clients"])):
        parser.error("owner settings/run ID do not match the planned case")
    if metadata.get("topology") == "three_pc":
        elapsed = metadata["measurement_elapsed_s"]
        bound = metadata["start_coordination_bound_ms"]
        if (not math.isfinite(elapsed) or elapsed <= 0 or
                not math.isfinite(bound) or not 0 <= bound <= 100):
            parser.error("missing or invalid three-PC timing evidence")
        clients = [row for row in rows if row["row_type"] == "client"]
        interactive = max(metadata["expected_clients"])
        agent = json.loads((args.clients / "agent-metadata.json").read_text())
        if (agent["status"] != "verified" or agent["run_id"] != metadata["run_id"]
                or agent["node_id"] != interactive):
            parser.error("interactive agent did not verify this run")
        for row in clients:
            role = "interactive" if int(row["node_id"]) == interactive else "bulk"
            size = 1024 if role == "interactive" else 8192 if metadata["workload"] == "tuned" else 65536
            if (row["role"] != role or row["workload"] != metadata["workload"]
                    or row["api_mode"] != "async" or int(row["window"]) != metadata["window"]
                    or int(row["bytes"]) != size or int(row["compute_rounds"]) != 0
                    or not math.isclose(float(row["duration_s"]), metadata["seconds"], rel_tol=1e-9)
                    or not math.isclose(float(row["warmup_s"]), metadata["warmup"], rel_tol=1e-9)
                    or (metadata["workload"] == "changing" and
                        not math.isclose(float(row["phase_s"]), metadata["phase_seconds"], rel_tol=1e-9))):
                parser.error("three-PC client settings do not match the planned case")
        if elapsed + 0.005 < summary["job_s"]:
            parser.error("coordinator interval is shorter than a client job")
        summary["max_client_job_s"] = summary["job_s"]
        summary["job_s"] = max(elapsed, summary["job_s"])
        summary["throughput_mib_s"] = sum(int(row["completed_bytes"]) for row in clients) / (1048576 * summary["job_s"])
        summary["throughput_basis"] = metadata["throughput_basis"]
        summary["start_coordination_bound_ms"] = bound
        summary["max_client_start_lag_us"] = max(float(row["start_lag_us"]) for row in clients)
    if any((args.clients / name).exists() for name in ("combined.csv", "summary.csv")):
        parser.error("refusing to overwrite existing collected CSVs")
    for name, contents in (("combined.csv", rows), ("summary.csv", [summary])):
        append_csv(args.clients / name, contents)
    metadata["status"] = "validated"
    (args.clients / "metadata.json").write_text(json.dumps(metadata, indent=2) + "\n")
    print(f"VALIDATED {summary['run_id']}: {summary['throughput_mib_s']:.2f} MiB/s; "
          f"missed={summary['missed']}, rejected={summary['rejected']}")


if __name__ == "__main__":
    main()
