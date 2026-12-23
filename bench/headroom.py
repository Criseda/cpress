"""Keeps the benchmark scripts from running the machine out of memory.

A model's tables are up to 5.4 GB, and on Windows they sit on large pages,
which cannot be swapped out: two or three too many stop the machine. So a
script takes the lock, one script at a time, and starts a run only where
its peak fits beside everything else with RESERVE_MIB to spare.

The peaks are the last column of docs/checksums.md, measured by cpress-bench.
"""

import contextlib
import ctypes
import os
import pathlib
import re
import sys
import tempfile

REPO = pathlib.Path(__file__).resolve().parent.parent
RESERVE_MIB = 4096

# | `corpus/enwik8` | `order0` | 1 | 61,263,585 | `e8e958ec` | 257 |
ROW = re.compile(r"^\| `(.+?)` \| `(\w+)` \| \d+ \| ([\d,]+) \| `([0-9a-f]{8})` \| ([\d,]+) \|$")


def give_up(message):
    """Ends the script with 2, "no answer"; 1 would say that a check failed."""
    print(message, file=sys.stderr)
    sys.exit(2)


class MemoryStatus(ctypes.Structure):
    """MEMORYSTATUSEX."""
    _fields_ = [("length", ctypes.c_uint32), ("load", ctypes.c_uint32)] + [
        (name, ctypes.c_uint64) for name in
        ("total", "available", "total_commit", "available_commit",
         "total_virtual", "available_virtual", "extended")]


def available_mib():
    """Memory a new process can have without pushing another one out."""
    if os.name == "nt":
        status = MemoryStatus(length=ctypes.sizeof(MemoryStatus))
        if not ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
            give_up("cannot read how much memory is free")
        return min(status.available, status.available_commit) >> 20
    with open("/proc/meminfo", encoding="ascii") as f:
        fields = dict(line.split(":") for line in f)
    return int(fields["MemAvailable"].split()[0]) >> 10


def budget_mib():
    """What runs may use between them, now."""
    return available_mib() - RESERVE_MIB


def checksum_rows():
    """docs/checksums.md's table: (file, codec, bytes, crc32, peak MiB)."""
    text = (REPO / "docs" / "checksums.md").read_text(encoding="utf-8")
    rows = [m.groups() for m in map(ROW.match, text.splitlines()) if m]
    if not rows:
        give_up("no rows found in docs/checksums.md")
    return [(file, codec, int(size.replace(",", "")), crc, int(peak.replace(",", "")))
            for file, codec, size, crc, peak in rows]


@contextlib.contextmanager
def only_one():
    """Holds this system's benchmark lock; exits if another script has it.
    The system drops the lock when its holder ends, however it ends."""
    path = pathlib.Path(tempfile.gettempdir()) / "cpress-bench.lock"
    with open(path, "a+", encoding="ascii") as f:
        try:
            if os.name == "nt":
                import msvcrt
                f.seek(0)
                msvcrt.locking(f.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            give_up("another benchmark script is running: wait for it, do not run beside it")
        yield
