#!/usr/bin/env python3
"""Check two-writer Sherman trials and print pooled latency percentiles per run."""
import argparse
import csv
import math
from pathlib import Path
import sys

METRICS = ("acquire_ns", "read_ns", "mutate_write_ns", "release_or_batched_write_ns", "total_ns")
TAIL_COLUMN = {"p50_us": 500, "p75_us": 750, "p90_us": 900, "p95_us": 950,
               "p99_us": 990, "p99_5_us": 995, "p99_9_us": 999}


def summarize(path):
    logs = []
    samples = {field: [] for field in METRICS}
    lookup = []
    combined = []
    for node in (4, 5):
        markers = [line for line in (path / f"app{node}.log").read_text().splitlines()
                   if line.startswith("SHERMAN_HOT_OK ")]
        if len(markers) != 1:
            raise ValueError(f"expected one success marker for node {node}")
        info = dict(field.split("=", 1) for field in markers[0].split()[1:])
        if int(info["lock_node"]) != node or int(info["dsm_node"]) != node - 4:
            raise ValueError("unexpected writer placement")
        logs.append(info)
        offset = len(samples["total_ns"])
        with (path / f"latency{node}.csv").open() as stream:
            rows = csv.DictReader(stream)
            if rows.fieldnames != list(METRICS):
                raise ValueError(f"unexpected CSV header: {rows.fieldnames}")
            count = 0
            for row in rows:
                values = [int(row[field]) for field in METRICS]
                if any(value < 0 for value in values) or sum(values[:-1]) != values[-1]:
                    raise ValueError("invalid elapsed sample")
                for field, value in zip(METRICS, values):
                    samples[field].append(value)
                count += 1
        if count != int(info["updates"]):
            raise ValueError("latency sample count does not match updates")
        if info.get("workload", "hot") != "hot":
            with (path / f"lookup{node}.csv").open() as stream:
                rows = csv.DictReader(stream)
                if rows.fieldnames != ["lookup_ns"]:
                    raise ValueError("unexpected lookup header")
                measured = [int(row["lookup_ns"]) for row in rows]
            if len(measured) != count or any(ns < 0 for ns in measured):
                raise ValueError("invalid lookup samples")
            lookup.extend(measured)
            combined.extend(ns + samples["total_ns"][offset + i] for i, ns in enumerate(measured))
    if any(logs[0].get(field) != logs[1].get(field)
           for field in ("backend", "leaf", "updates", "final", "workload", "leaves", "keys", "layout")):
        raise ValueError("writers disagree on run metadata")
    updates = sum(int(log["updates"]) for log in logs)
    keys = int(logs[0].get("keys", 1))
    if int(logs[0]["final"]) != keys + updates:
        raise ValueError("lost update or unexpected final state")
    elapsed = max(int(log["elapsed_ns"]) for log in logs)
    switches = sum(int(log["switches"]) for log in logs)
    if not 0 <= switches < updates:
        raise ValueError("invalid switch count")
    result = [path.name, logs[0]["backend"], logs[0]["leaf"], updates, elapsed,
              round(updates * 1e9 / elapsed, 2), switches, round(switches * 1000 / updates, 2)]
    for values in samples.values():
        values.sort()
        result.extend(values[math.ceil(len(values) * q) - 1] / 1000 for q in (.5, .99))
    extra = [logs[0].get("workload", "hot"), logs[0].get("leaves", "1"), keys, logs[0].get("layout", "")]
    for values in (lookup, combined):
        values.sort()
        extra.extend(values[math.ceil(len(values) * q) - 1] / 1000 if values else ""
                     for q in (.5, .99))
    ordered = combined if combined else samples["total_ns"]
    tail = [ordered[(len(ordered) * rank + 999) // 1000 - 1] / 1000
            for rank in TAIL_COLUMN.values()]
    return result, extra, tail


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tail", action="store_true", help="emit only the pooled update latency percentiles")
    parser.add_argument("runs", nargs="+", type=Path)
    args = parser.parse_args()
    results = []
    for path in args.runs:
        try:
            results.append(summarize(path))
        except (ValueError, KeyError, OSError) as error:
            parser.error(f"{path}: {error}")
    out = csv.writer(sys.stdout, lineterminator="\n")
    if args.tail:
        out.writerow(["run", "workload", "backend", *TAIL_COLUMN])
        out.writerows([row[0], extra[0], row[1], *tail] for row, extra, tail in results)
        return
    header = ["run", "backend", "leaf", "updates", "longer_writer_ns", "updates_per_s_approx",
              "switches", "switches_per_k"] + [f"{m[:-3]}_{q}_us" for m in METRICS for q in ("p50", "p99")]
    include_extra = any(extra[0] != "hot" for _, extra, _ in results)
    if include_extra:
        header += ["workload", "leaves", "keys", "layout", "lookup_p50_us", "lookup_p99_us",
                   "update_with_lookup_p50_us", "update_with_lookup_p99_us"]
    out.writerow(header)
    out.writerows(row + extra if include_extra else row for row, extra, _ in results)


if __name__ == "__main__":
    main()
