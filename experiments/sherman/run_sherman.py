#!/usr/bin/env python3
"""Plan, run, and summarize fixed-work Sherman trials on the staged CloudLab setup."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import shlex
import subprocess
import sys
from dataclasses import dataclass
from typing import Iterator

SHERMAN = Path(__file__).resolve().parent
BACKENDS = ("native", "native-split", "cas", "mu", "handoff")
WORKLOADS = ("hot", "uniform", "zipf")


@dataclass(frozen=True)
class Trial:
    backend: str
    workload: str
    port: int
    updates: int

    @property
    def name(self) -> str:
        name = f"{self.backend}-{self.port}"
        return name if self.workload == "hot" else f"{self.workload}-{name}"

    def command(self) -> list[str]:
        return ["bash", str(SHERMAN / "run-cloudlab-hot-leaf.sh"), self.backend,
                str(self.port), str(self.updates), self.workload]


def trials(backends: list[str], workloads: list[str], repeats: int,
           first_port: int, updates: int) -> Iterator[Trial]:
    if len(set(backends)) != len(backends) or len(set(workloads)) != len(workloads):
        raise ValueError("select each backend and workload at most once")
    if repeats < 1 or not 1 <= updates <= 10_000_000:
        raise ValueError("require at least one repeat and 1 to 10,000,000 updates per writer")
    last_port = first_port + len(backends) * len(workloads) * repeats - 1
    if not 1000 <= first_port <= last_port <= 65435:
        raise ValueError("trial ports must be in 1000..65435 (bootstrap uses port + 100)")

    port = first_port
    for repeat in range(repeats):
        # Spread startup-order effects without running two trials concurrently.
        offset = repeat % len(backends)
        order = backends[offset:] + backends[:offset]
        workload_order = workloads if repeat % 2 == 0 else reversed(workloads)
        for workload in workload_order:
            for backend in order:
                yield Trial(backend, workload, port, updates)
                port += 1


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cloudlab-run", type=Path, help="directory with remote-dir and SSH host keys")
    parser.add_argument("--output", required=True, type=Path, help="directory for logs and summary.csv")
    parser.add_argument("--first-port", required=True, type=int, help="fresh starting memcached TCP port")
    parser.add_argument("--backend", action="append", choices=BACKENDS, help="repeat to select multiple backends")
    parser.add_argument("--workload", action="append", choices=WORKLOADS, help="repeat to select multiple workloads")
    parser.add_argument("--repeats", type=int, default=1)
    parser.add_argument("--updates", type=int, default=100_000, help="updates per writer per trial")
    parser.add_argument("--dry-run", action="store_true", help="print commands without SSH or output files")
    args = parser.parse_args()
    try:
        plan = list(trials(args.backend or ["handoff"], args.workload or ["hot"],
                           args.repeats, args.first_port, args.updates))
    except ValueError as exc:
        parser.error(str(exc))
    if args.dry_run:
        for trial in plan:
            print(shlex.join(trial.command()))
        return 0
    if args.cloudlab_run is None or not (args.cloudlab_run / "remote-dir").is_file():
        parser.error("--cloudlab-run must point to the metadata directory with remote-dir")

    output = args.output.resolve()
    summary = output / "summary.csv"
    run_paths = [output / trial.name for trial in plan]
    for path in [summary, *run_paths]:
        if path.exists():
            parser.error(f"output already exists: {path}")
    env = dict(os.environ, CLOUDLAB_RUN=str(args.cloudlab_run.resolve()), SHERMAN_LOGS=str(output))
    for trial in plan:
        print(f"RUN {trial.name}", flush=True)
        subprocess.run(trial.command(), env=env, check=True)

    command = [sys.executable, str(SHERMAN / "summarize-hot-leaf.py"), *map(str, run_paths)]
    contents = subprocess.check_output(command, text=True)
    with summary.open("x") as stream:
        stream.write(contents)
    print(f"SUMMARY_CSV {summary}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, subprocess.CalledProcessError) as exc:
        sys.exit(str(exc))
