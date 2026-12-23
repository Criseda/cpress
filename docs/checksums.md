# Output checksums

Every frozen codec's archive of real data, by size and CRC-32. Model and
coder are deterministic, so these hold on every compiler and machine
until a codec's predictions change, which for a frozen codec is never.

The golden archives in `tests/golden_test.cpp` are a sentence each, at
the smallest level: they never reach the large tables. A change to code
that any frozen codec runs (hard rule 5, and Format stability in
`docs/style.md`) checks this whole table as well.

Recorded at `6cf50f7`, 6 December 2026, MSVC 19.51. `enwik9` with
`words5` was also decoded exactly by a GCC 13.3 build.

| File | Codec | Id | Bytes | CRC-32 | Peak MiB |
|---|---|---|---|---|---|
| `corpus/enwik8` | `order0` | 1 | 61,263,585 | `e8e958ec` | 257 |
| `corpus/enwik8` | `mix6` | 2 | 22,527,170 | `5bfb12c0` | 861 |
| `corpus/enwik8` | `mix9` | 3 | 19,687,838 | `6ee44655` | 1,200 |
| `itch-30m` | `itch` | 4 | 118,013,377 | `269d0221` | 485 |
| `corpus/enwik8` | `words` | 5 | 18,846,644 | `c9cce0c7` | 4,553 |
| `corpus/enwik8` | `words2` | 6 | 18,838,765 | `e03abb2b` | 4,276 |
| `corpus/enwik8` | `words3` | 7 | 18,033,918 | `301972c0` | 4,794 |
| `corpus/enwik8` | `words4` | 8 | 17,880,631 | `e92ee2d1` | 5,508 |
| `corpus/enwik8` | `words5` | 9 | 18,239,580 | `d733b096` | 351 |
| `enwik9` | `words5` | 9 | 143,931,048 | `53196dfa` | 1,461 |

`itch-30m` is the first 30,000,000 messages (951,200,923 bytes) of
Nasdaq's ITCH 5.0 file for 30 December 2019, made as `corpus/README.md`
says. `enwik9` is the benchmark's file.

To check them: `bench/checksums.py`, with `--data <directory>` if `itch-30m`
and `enwik9` are not in `corpus/`. It runs `build/`'s `cpress-bench` on
every row, which verifies the round trip, and compares size and CRC-32.
Neither depends on load, so it runs as many rows at once as fit in memory,
on a machine in use. The last column is what it plans by: each run's peak,
from `cpress-bench` under MSVC. A new row needs one.
