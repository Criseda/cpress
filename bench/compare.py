#!/usr/bin/env python3
"""Same speed, step 2 (docs/style.md): is the working tree slower than a commit?

  compare.py                              words5, against origin/main
  compare.py --base v1.6 --codec words4   another commit, another codec
  compare.py --codec all --limit 3        every codec, 3% allowed
  compare.py --base v1.5 --after v1.6     two commits

Builds both the same way with this tree's bench/, then runs them on a slice
of the input: in turn, A B B A, or under WSL both at once on one processor,
where two models fit (SHARE_PROCESSOR says why). Each round gives one ratio
of processor time each way, and rounds are added until the 95% bound on the
mean is clear of the limit. The two runs share whatever else the machine is
doing, and processor time leaves out the waits, so the machine need not be
quiet. It must have the memory: see headroom.py.

Exits 0 if nothing is slower, 1 if something is, 2 if it could not tell.
Run it under Windows for MSVC and under WSL for GCC, never both at once.
"""

import argparse
import csv
import io
import math
import os
import pathlib
import statistics
import subprocess
import sys
import tarfile

import headroom
from headroom import REPO

# Megabytes that keep a round trip between 8 and 25 seconds.
SLICE_MB = {"order0": 100, "mix6": 24, "mix9": 20, "itch": 80, "words": 24,
            "words2": 24, "words3": 24, "words4": 16, "words5": 12}

MIN_ROUNDS = 3
MAX_ROUNDS = 8
# After MAX_ROUNDS the mean decides if it is known this well, in percent.
# Known no better, the machine was too busy, and the answer is no answer.
CLOSE_ENOUGH = 0.5
# Student's t, 95% one-sided, by the number of rounds.
T95 = {3: 2.920, 4: 2.353, 5: 2.132, 6: 2.015, 7: 1.943, 8: 1.895}

# WSL's processors are virtual: pinned to one, a run still moves between fast
# and slow cores. Two builds at once on one move together, so their ratio
# holds. Elsewhere they take turns, which needs half the memory.
SHARE_PROCESSOR = os.name != "nt"

DIRECTIONS = ("compress", "decompress")


# Building

def run(command, **options):
    """Runs a command quietly; shows what it said only if it fails."""
    done = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **options)
    if done.returncode != 0:
        sys.stderr.write(done.stdout.decode(errors="replace")[-4000:])
        sys.exit(2)
    return done.stdout


def git(*args):
    return subprocess.run(["git", "-C", str(REPO), *args], check=True,
                          stdout=subprocess.PIPE).stdout


def write_if_changed(path, data):
    """Leaves an unchanged file's time alone, so that a build is incremental."""
    if path.is_file() and path.read_bytes() == data:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def working_files(*paths):
    """The working tree's files, by name: tracked, or new and not ignored."""
    names = git("ls-files", "-z", "--cached", "--others", "--exclude-standard", "--", *paths)
    found = {name: REPO / name for name in names.decode().split("\0") if name}
    return {name: path.read_bytes() for name, path in found.items() if path.is_file()}


def commit_files(commit):
    with tarfile.open(fileobj=io.BytesIO(git("archive", commit))) as archive:
        return {m.name: archive.extractfile(m).read() for m in archive if m.isfile()}


def build(files, directory):
    """Builds cpress-bench from `files` and returns its path."""
    source, output = directory / "src", directory / "b"
    for path in list(source.rglob("*")):
        if path.is_file() and path.relative_to(source).as_posix() not in files:
            path.unlink()
    for name, data in files.items():
        write_if_changed(source / name, data)
    # --fresh: both builds get the compiler installed now.
    run(["cmake", "--fresh", "-S", source, "-B", output, "-DCMAKE_BUILD_TYPE=Release"])
    run(["cmake", "--build", output, "--config", "Release", "--target", "cpress-bench",
         "--parallel", "4"])
    name = "Release/cpress-bench.exe" if os.name == "nt" else "cpress-bench"
    return output / name


def build_both(base, after, work):
    """Builds commit `base` and commit `after`, or the working tree if None."""
    print(f"building {base} and {after or 'the working tree'} in {work}", flush=True)
    bench = working_files("bench")  # the same benchmark on both sides
    old = commit_files(base) | bench
    new = commit_files(after) | bench if after else working_files()
    return build(old, work / "before"), build(new, work / "after")


# Measuring

def slice_of(path, megabytes, work):
    """The first `megabytes` of `path`, in a file of its own."""
    if not path.is_file():
        headroom.give_up(f"{path} is missing: see corpus/README.md, or pass --text or --itch")
    target = work / f"{path.name}-{megabytes}"
    with open(path, "rb") as f:
        write_if_changed(target, f.read(megabytes * 1_000_000))
    return target


class RoundTrip:
    """One build's cpress-bench on the slice, running."""

    def __init__(self, bench, codec, path, cpu, work, side):
        self.csv = work / f"{side}.csv"
        self.csv.unlink(missing_ok=True)
        # The archive goes beside the slice, not to a temporary directory
        # that may be on another disk.
        env = dict(os.environ, TMP=str(work), TEMP=str(work), TMPDIR=str(work))
        self.process = subprocess.Popen(
            [bench, "--codec", codec, "--cpu", str(cpu), "--csv", self.csv, path],
            cwd=REPO, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    def result(self):
        """Waits; processor ticks a byte each way, and the archive's CRC-32."""
        said, _ = self.process.communicate()
        if self.process.returncode != 0:
            headroom.give_up(said.decode(errors="replace"))
        with open(self.csv, newline="", encoding="utf-8") as f:
            row = next(csv.DictReader(f))
        return [float(row[f"{d}_cpu_ticks_per_byte"]) for d in DIRECTIONS], row["archive_crc32"]


def measure_round(builds, codec, path, together, args):
    """Each build's result by name, run in the order given or all at once."""
    trips = {}
    for side, bench in builds:
        trips[side] = RoundTrip(bench, codec, path, args.cpu, args.work, side)
        if not together:
            trips[side].process.wait()
    return {side: trip.result() for side, trip in trips.items()}


class Ratios:
    """One direction's after/before ratios, as logarithms, one a round."""

    def __init__(self):
        self.logs = []

    def add(self, before, after):
        self.logs.append(math.log(after / before))

    def percent(self):
        """The change and the 95% bound either side of it, in percent."""
        spread = statistics.stdev(self.logs) / math.sqrt(len(self.logs))
        return 100 * statistics.mean(self.logs), 100 * spread * T95[len(self.logs)]

    def verdict(self, limit):
        if len(self.logs) < MIN_ROUNDS:
            return None
        change, bound = self.percent()
        if change + bound <= limit:
            return "ok"
        if change - bound > limit:
            return "SLOWER"
        if len(self.logs) < MAX_ROUNDS:
            return None
        if bound > CLOSE_ENOUGH:
            return "UNDECIDED"
        return "SLOWER (close)" if change > limit else "ok (close)"


def compare(codec, path, before, after, together, args):
    """Alternates the builds until both directions are decided. Returns the
    verdicts."""
    ratios = [Ratios() for _ in DIRECTIONS]
    for number in range(MAX_ROUNDS):
        pair = [("before", before), ("after", after)]
        if number % 2 == 1:
            pair.reverse()
        results = measure_round(pair, codec, path, together, args)
        old_ticks, old_crc = results["before"]
        new_ticks, new_crc = results["after"]
        if old_crc != new_crc:
            print(f"{codec}: note, the archives differ, so the work does too", flush=True)
        for i, ratio in enumerate(ratios):
            ratio.add(old_ticks[i], new_ticks[i])
        print(f"{codec:7} round {number + 1}: " + ", ".join(
            f"{d} {100 * r.logs[-1]:+.2f}%" for d, r in zip(DIRECTIONS, ratios)), flush=True)
        verdicts = [r.verdict(args.limit) for r in ratios]
        if all(verdicts):
            break
    for direction, ratio, verdict in zip(DIRECTIONS, ratios, verdicts):
        change, bound = ratio.percent()
        print(f"{codec:7} {direction:10} {change:+6.2f}% +-{bound:.2f}  "
              f"{len(ratio.logs)} rounds  {verdict}", flush=True)
    return verdicts


def default_work():
    """Beside the other builds; under WSL, off the slow Windows disk."""
    if os.name == "nt":
        return REPO / "build" / "compare"
    return pathlib.Path.home() / ".cache" / "cpress-compare"


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--base", default="origin/main",
                        help="the commit to compare with (origin/main)")
    parser.add_argument("--after", help="a commit to compare, in place of the working tree")
    parser.add_argument("--codec", action="append", choices=[*SLICE_MB, "all"],
                        help="repeatable; words5 if not given")
    parser.add_argument("--limit", type=float, default=1.0, help="percent slower allowed (1)")
    parser.add_argument("--megabytes", type=int, help="slice size, in place of the codec's own")
    parser.add_argument("--cpu", type=int, default=2, help="logical processor to pin to (2)")
    parser.add_argument("--text", type=pathlib.Path, default=REPO / "corpus" / "enwik8")
    parser.add_argument("--itch", type=pathlib.Path, default=REPO / "corpus" / "itch-30m")
    parser.add_argument("--work", type=pathlib.Path, default=default_work())
    args = parser.parse_args()
    codecs = args.codec or ["words5"]
    if "all" in codecs:
        codecs = list(SLICE_MB)

    # The largest recorded peak, whatever the file: a slice needs no more.
    peaks = {}
    for _, codec, _, _, peak in headroom.checksum_rows():
        peaks[codec] = max(peak, peaks.get(codec, 0))

    with headroom.only_one():
        args.work.mkdir(parents=True, exist_ok=True)
        before, after = build_both(args.base, args.after, args.work)
        slower = unknown = False
        for codec in codecs:
            budget = headroom.budget_mib()
            if peaks[codec] > budget:
                print(f"{codec}: SKIPPED, needs {peaks[codec]} MiB with {headroom.RESERVE_MIB} "
                      f"to spare, {headroom.available_mib()} free", flush=True)
                unknown = True
                continue
            source = args.itch if codec == "itch" else args.text
            path = slice_of(source, args.megabytes or SLICE_MB[codec], args.work)
            together = SHARE_PROCESSOR and 2 * peaks[codec] <= budget
            verdicts = compare(codec, path, before, after, together, args)
            slower |= any(v.startswith("SLOWER") for v in verdicts)
            unknown |= "UNDECIDED" in verdicts
    if unknown:
        print("UNDECIDED or SKIPPED is not a pass: close what is using the machine, run it again")
    return 1 if slower else 2 if unknown else 0


if __name__ == "__main__":
    sys.exit(main())
