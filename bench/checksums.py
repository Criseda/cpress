#!/usr/bin/env python3
"""Checks every row of docs/checksums.md, as many at once as memory allows.

  checksums.py                    every row
  checksums.py --codec words5     that codec's rows
  checksums.py --data H:/corpus   where itch-30m and enwik9 are, if not corpus/

Each row is one cpress-bench round trip, compared by size and CRC-32. Those
do not depend on load, so the runs share the machine; their times mean
nothing. The longest rows start first, and a run waits until its recorded
peak fits (headroom.py). Build first: this uses build/'s cpress-bench.

Exits 0 if every row matched, 1 if one did not, 2 if a row was not checked.
"""

import argparse
import csv
import os
import pathlib
import subprocess
import sys
import tempfile
import time

import headroom
from headroom import REPO

BENCH = REPO / "build" / ("Release/cpress-bench.exe" if os.name == "nt" else "cpress-bench")


def find(name, data):
    """A row's file: as named in the repository, or in the data directory."""
    for path in (REPO / name, REPO / "corpus" / name, data / pathlib.Path(name).name):
        if path.is_file():
            return path
    return None


class Job:
    """One row's round trip, running."""

    def __init__(self, bench, row, path, directory):
        self.file, self.codec, self.size, self.crc, self.peak = row
        self.csv = directory / f"{self.codec}-{path.name}.csv"
        self.log = open(self.csv.with_suffix(".log"), "w+", encoding="utf-8", errors="replace")
        self.process = subprocess.Popen(
            [bench, "--codec", self.codec, "--csv", self.csv, path],
            cwd=REPO, stdout=self.log, stderr=subprocess.STDOUT)

    def matched(self):
        """Prints how the finished run compares, and returns whether it matches."""
        with self.log:
            if self.process.returncode != 0:
                self.log.seek(0)
                print(f"FAILED   {self.codec:7} {self.file}\n{self.log.read()}", flush=True)
                return False
        with open(self.csv, newline="", encoding="utf-8") as f:
            row = next(csv.DictReader(f))
        size, crc = int(row["compressed_bytes"]), row["archive_crc32"]
        ok = (size, crc) == (self.size, self.crc)
        note = "" if ok else f", recorded {self.size:,} {self.crc}"
        print(f"{'match' if ok else 'DIFFERS':8} {self.codec:7} {self.file}  "
              f"{size:,} {crc}{note}", flush=True)
        return ok


def run_all(bench, waiting, jobs, directory):
    """Runs (row, path) pairs, never more at once than fit. Returns how many
    did not match."""
    # Read once: what a running job has yet to allocate still looks free.
    budget = headroom.budget_mib()
    running, bad = [], 0
    try:
        while waiting or running:
            for job in [j for j in running if j.process.poll() is not None]:
                running.remove(job)
                bad += not job.matched()
            used = sum(j.peak for j in running)
            fits = next((w for w in waiting if used + w[0][-1] <= budget), None)
            if fits and len(running) < jobs:
                waiting.remove(fits)
                running.append(Job(bench, *fits, directory))
            elif running:
                time.sleep(0.5)
            elif waiting:
                headroom.give_up(
                    f"not enough memory: {waiting[0][0][1]} needs {waiting[0][0][-1]} MiB "
                    f"and {headroom.RESERVE_MIB} to spare")
    finally:
        for job in running:
            job.process.kill()
    return bad


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--codec", action="append", help="repeatable; every codec if not given")
    parser.add_argument("--data", type=pathlib.Path, default=REPO / "corpus",
                        help="another directory to look for the files in")
    parser.add_argument("--jobs", type=int, default=4, help="the most runs at once (4)")
    parser.add_argument("--bench", type=pathlib.Path, default=BENCH, help="the cpress-bench to use")
    args = parser.parse_args()

    rows = [r for r in headroom.checksum_rows() if not args.codec or r[1] in args.codec]
    found = [(r, find(r[0], args.data)) for r in rows]
    missing = [r for r, path in found if path is None]
    for file, codec, *_ in missing:
        print(f"MISSING  {codec:7} {file}: see corpus/README.md, or pass --data", flush=True)
    # The largest file is the longest run, and then the largest model.
    waiting = sorted((f for f in found if f[1]), key=lambda f: (f[1].stat().st_size, f[0][-1]),
                     reverse=True)

    with headroom.only_one(), tempfile.TemporaryDirectory() as directory:
        bad = run_all(args.bench, waiting, args.jobs, pathlib.Path(directory))
    print(f"{len(found) - len(missing) - bad} of {len(rows)} rows match", flush=True)
    return 1 if bad else 2 if missing or not rows else 0


if __name__ == "__main__":
    sys.exit(main())
