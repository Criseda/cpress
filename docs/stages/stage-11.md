# Stage 11 brief: onto the memory frontier, codec 9

At `v1.4`, codec 8 (`words4`) makes 143,070,644 bytes of `enwik9`, and
143,193,451 with its source zipped: 38th of the 238 programs in the Large
Text Compression Benchmark's main table of 17 November 2026 [1]. Since
the streaming driver (stage 10, section 3), decompressing it peaks at
5,569.1 MiB (5,840 MB). Around it:

| Program | Total, bytes | Compress ns/B | Decompress ns/B | Memory, MB |
|---|---|---|---|---|
| paq8hp12any | 132,375,726 | 37,660 | 37,584 | <u>1,850</u> |
| drt\|emma 1.23 | 135,522,772 | 73,006 | 67,097 | 3,800 |
| gleipnir 1.2.0 | 141,463,498 | 5,891 | 5,403 | 5,006 |
| zpaq 6.42 | 142,257,365 | 6,699 | 14,739 | 14,000 |
| **cpress `words4` (38th)** | **143,193,451** | **<u>545</u>** | **<u>621</u>** | **5,840** |
| drt\|lpaq9m (39th) | 144,054,338 | 868 | 898 | <u>1,542</u> |
| mcm 0.83 `-x11` (40th) | 144,934,149 | 394 | <u>281</u> | 5,961 |

The underlines are as the table would stand with `words4` in it. A
program is underlined for memory when no smaller program needs less.
fxv, 129,299,169 bytes in 1,628 MB, is listed without a decompressing
time and the table underlines nothing against it, so paq8hp12any's 1,850
holds.

## Where the frontier can be moved

**Under lpaq9m's 1,542 MB, at lpaq9m's size or less.** Then `words4`'s
successor is underlined on all three, and lpaq9m on none: with
`words4` in the table, its memory is the one underline it keeps.
1,542 MB is 1,470.6 MiB of peak.

**Under paq8hp12any's 1,850 MB.** Underlined for memory as the table is
kept today, with lpaq9m keeping its own. 1,764.3 MiB of peak.

What the peak is made of, decompressing `enwik9` with codec 8: the model,
5,416.5 MiB; the archive, which `decompress_file()` held whole until
11e, 136.4 MiB; and about 16 MiB more, the program and its buffers.

## What is known

Measured on 29 November with a prototype of `bb1d1ac` (`H:\c9`, local,
never pushed; patch in `H:\cpress-corpus\stage11\`), switches added to
codec 8 for the largest level, each table's size and the match model's
buffer. `cpress-bench --codec words4 --cpu 2`, every round trip checked;
the machine in use, so no times are given. With no switch set, the build
makes codec 8's bytes.

**Level caps.** Codec 8 with every table capped together:

| Largest level | `enwik9`, bytes | Change | Peak, MiB |
|---|---|---|---|
| 25 (`v1.4`) | 143,070,644 | | 5,570.8 |
| 24 | 144,713,201 | +1.15% | 2,975.3 |
| 23 | 146,877,124 | +2.66% | 1,680.4 |
| 22 | 149,590,697 | +4.56% | 1,034.0 |

lpaq9m's size leaves 0.60% (860,887 bytes) of room. Level 24, at twice
the memory the target allows, already costs nearly twice that; level
22, the largest that fits, costs 7.6 times it.

**How full the tables are.** At level 25, at the end of `enwik9`. A slot
is *single* if every state in it has seen one bit only, so that it
holds one path through the nibble; *once* if it was visited once.

| Table | Slots used | Single | Once | States in use, of 15 |
|---|---|---|---|---|
| order 3 | 11.2% | 50% | 26% | 6.2 |
| order 4 | 62.7% | 62% | 35% | 5.4 |
| orders 5, 6 and 7 | 99.4 to 100% | 61 to 62% | 24 to 28% | 5.4 |
| word | 27.3% | 84% | 55% | 4.5 |
| bigram | 99.9% | 70% | 38% | 5.1 |
| classes of 12 bytes | 85.2% | 70% | 48% | 5.2 |
| classes of 6 bytes | 5.5% | 58% | 35% | 5.9 |

Orders 1 and 2 are capped already and are not shown. Three tables of
512 MiB use a quarter or less of their slots, and the five full ones
spend most of theirs on contexts that have gone one way only: a slot in
use holds about five states of its fifteen.

**Each table its own size.** Level 22, with order 4, orders 5 to 7, the
bigram and the 12-byte classes at 2^23 slots and the 6-byte classes at
2^21: 147,390,778 bytes, +3.02%, at 1,382.3 MiB. That is 0.36% behind
level 23 in 298 MiB less, and 1.47% ahead of level 22.

**The match model's buffer is worth nothing at this size.** Four times
the buffer, 2^28 bytes for 2^26, saved 322 bytes with the tables above
and 374 at level 22. A quarter of it, 2^24 bytes, cost 32,752 (+0.02%)
with the tables above and freed 48 MiB: 147,423,530 bytes at 1,336.0
MiB.

**Run entries (D2), measured,** 1 and 2 December, with the prototype
extended (`H:\c9`, local; switches in `H:\cpress-corpus\stage11\d2\`).
A run entry is 4 bytes: a 16-bit check, a byte or a nibble, and how often
it was seen, up to 40, where a state stops moving. A *byte run* holds a
context that has seen one byte only; a *nibble run* holds any key whose
nibble has gone one way only, which covers a branched context's second
nibbles and the half of a byte run that still keeps to its path when the
other half leaves it. Both are exact. At equal memory per table, slots
only against slots and runs:

| | Slots only | Byte runs | Byte and nibble runs |
|---|---|---|---|
| `e30`, 4 MiB a table | 5,961,916 | 5,896,674 | 5,859,246 (-1.72%) |
| `enwik8`, 8 MiB a table | 18,976,815 | 18,782,690 | 18,649,670 (-1.72%) |

On `enwik8` 12 MiB a table with runs beat level 20's 16 MiB by 0.95%:
runs are worth about a doubling of the slots. Admitting a new context
only where it displaces a weak entry gained nothing.

On `enwik9`, within the budget, at 1,452.1 MiB of peak (order 3 and the
word table 64 MiB each, the 6-byte classes 32, the six full tables 168
each, level 22 otherwise, a 2^24-byte match buffer):

| Full tables, slots / runs | `enwik9`, bytes | Against codec 8 |
|---|---|---|
| 168 / 0 (D1 alone) | 146,664,273 | +2.51% |
| 126 / 42 | 144,810,395 | +1.22% |
| 112 / 56 | 144,585,417 | +1.06% |
| 84 / 84 | 144,511,146 | +1.01% |

That reaches the floor, about 300,000 bytes under with the source
zipped, and is 0.4% short of the target.

**Runs cost time.** In tables of their own, a lookup reads a slot bucket
and a run bucket, and every bit asks which it is in: 58% slower than
slots only on `enwik8`. *Mixed lines* cost less: each 16-byte way of a
line is a slot or a group of three run entries, so a key's slot and runs
share one line, and a run is unpacked into a scratch slot that the bit
loop reads as any slot. That is 0.18% larger than separate tables on
`enwik9` (144,775,254, +1.19%), and about 20% slower than slots only on
`enwik8`. On `enwik9` it ran at 702.9 and 778.7 ns a byte to codec 8's
600.4 and 683.3, the machine in use. The profile puts the time in
finding and settling the runs, about 22 times a byte; a search without
branches saved nothing measurable.

**The second layer (D4)** at 11 hash bits instead of 12 frees 65 MiB for
+0.08% on `enwik8`, and at 10 frees 97 MiB for +0.18%: about what the
memory buys back in the tables.

**Mixed lines, made denser,** 2 and 3 December. A group of four entries
instead of three, each with a 14-bit check, closes the gap to separate
tables (`e30` at 4 MiB a table: 5,861,193 against 5,859,246). Three
choices of what to evict help: a group is worth the sum of its counts,
not the largest; a slot becomes a group when it is worth less than
three times the weakest entry; and the final mixer is selected by the
highest of orders 3 to 7 that is in a run, as well as by the bits of the
byte. On `enwik8` at 12 MiB a table these are worth 0.10%, 0.07% and
0.02%; on `enwik9` the last is worth 0.06%. The best division of the
budget found, with all three:

| Tables, MiB | `enwik9`, bytes | Peak, MiB |
|---|---|---|
| Order 2 at 2^19 slots; order 3 48; order 4 112; orders 5 to 7 210 each; word 64; bigram and 12-byte classes 180 each; 6-byte classes 24 | 144,036,013 | 1,465.7 |

That is 18,325 bytes under lpaq9m's total before the source is zipped,
and about 0.07% short of it after, if the zip is near codec 8's 122,807.

The four entries must lie on byte boundaries. Packed as 30-bit fields,
the same bytes cost 23% more time on `enwik8`; laid out as four 16-bit
keys in one 8-byte load (a check, whether it is a byte run, whether it
is live), then the four values and the four 6-bit counts, they take back
most of that. Timed on a quiet machine, one run at a time, interleaved,
ns a byte:

| `enwik9` | Compress | Decompress | Peak, MiB |
|---|---|---|---|
| Codec 8 (`07905dc`) | 549.5, 551.3 | 638.3, 638.3 | 5,451.7 |
| The configuration above | 759.0, 760.0 | 814.3, 814.4 | 1,465.6 |

Inside the frontier's 868 and 898 by 12% and 9%. On `enwik8` at 16 MiB
a table, slots only ran at 646 to 652 and 705 to 711; three entries of
4 bytes, without the three choices, at 822 to 829 and 903 to 905; four
with all three, as bit fields, at 1,048 to 1,051 and 1,105 to 1,108,
and aligned at 906 and 960 to 966. Of that, the final mixer's selection
costs about 3%, and the choices of what to evict nothing measurable.

## The choices

The owner decided on 29 November: the target and its floor as
recommended; codec 9 no slower than codec 8, not the frontier's times
(amended on 2 December, once D2 was measured, to the frontier's times);
and the archive streamed first, in its own pull request.

**Target.** **Recommendation:** under lpaq9m's 1,542 MB of peak with the
total under its 144,054,338 bytes, as the target; under 1,542 MB with
the total under mcm's 144,934,149, as the floor, where cpress is 39th
but on all three frontiers. Sizing alone is 2.35% short of the target
and 1.75% short of the floor, so both rest on candidate D2 below, which
is unmeasured. Within the budget the history tables get about 1,130 MiB,
1,270 with the archive streamed (D3):
the floor needs them to do about what level 24's 2,368 MiB do, and the
target more. If D2 cannot reach the floor, the stage stops at the record
and the owner decides again.

**Time.** Codec 8 decompresses at 621 ns a byte and the frontier allows
898. A denser table costs work per byte. **Recommendation:** spend up to
that, as stage 10 did: compress under 868 and decompress under 898,
on Windows, quiet. *The owner chose otherwise:* no slower than codec 8,
545 and 621 at `v1.4`, timed interleaved with `v1.4`'s build. Smaller
tables miss the cache less, which pays for some of the work: on the
machine in use, the 1,336 MiB variant above ran at about 600 and 660
where level 25 ran at about 770 and 820.

*Amended 2 December, the owner's decision:* D2 reaches the floor but not
codec 8's speed, about 15% short with mixed lines, and the work it costs
belongs to the idea. So the time limit is the frontier's, the
recommendation above: compress under 868 and decompress under 898 ns a
byte on `enwik9`, Windows, quiet. Codec 9 builds on mixed lines, which
fit that with room; tables of their own are smaller but would not.

**A new codec id.** Every candidate below but D3 changes predictions, so
the result is codec 9. Codec 8 stays as it is, frozen, for whoever
prefers size to memory.

**The archive, streamed.** D3 changes no byte and serves every codec, so
**recommendation:** its own pull request, first, as the streaming
driver was.

## The design (11c)

Written 3 December from the record above; the owner took it the same
day, with the decompressor's source zipped for text only. *Amended 3
December, as built:* orders 1 and 2 hold runs too, which changed
`enwik8` by 10 bytes and leaves codec 9 one table class; the level
counts the word stream, not the input, which is what the model codes;
and the final mixer's selection is made each bit, not each nibble
(below, Fitting).

**What codec 9 is.** `words5`: codec 8's transform and model with three
changes and nothing else.

1. Every history table holds run entries beside its slots, in mixed
   lines.
2. The tables are sized by a level of codec 9's own (below), not at one
   slot per input byte.
3. The final mixer is selected, each bit, by the highest of orders 3 to
   7 whose run the nibble is still on, the class of that run's count
   (once, two or three times, four or more), and whether another order's
   run is on its path too, as well as by the bits of the byte: 31
   selections.

The match model, the flags, the mixers, the APMs and the second layer
are codec 8's. Only some of their sizes differ (below). The model is
`Mix13`, codec 8's `ContextMix` with one more template parameter,
`Runs`, which picks the table class and the final mixer's selection.

**`RunTable`** (`src/model/run_table.hpp`) is a new class beside
`HistoryTable`, with the same four calls (`select`, `prefetch`, `state`,
`update`). `HistoryTable` is not touched, so codecs 3 to 8 keep their
code, their bytes and their speed. The class works as follows.

- **A line** is 64 bytes: four ways of 16 bytes. A way whose byte 0 is
  not 0 is a slot, as in `HistoryTable`. A way whose byte 0 is 0 is a
  group of four run entries:
  - bytes 1 to 8: four 16-bit keys, each a 14-bit check, a bit for
    whether it is a byte run, and a bit for whether it is live;
  - bytes 9 to 12: the four values;
  - bytes 13 to 15: four 6-bit counts.
  
  A zeroed line is four empty groups.
- **A run is exact.** A context that has gone one way only is in the
  state its count gives on every node of its path, and in state 0 on
  every other node (`state_table.hpp`). So a run predicts what slots
  would have predicted. The count stops at 40, where that state stops
  moving.
- **A lookup** hashes the key once and reads one line. The 8-bit check
  finds the key's slot. Failing that, the 14-bit check finds a live
  entry: all four keys of a group come in one 8-byte load. Failing
  both, the key gets a new entry with count 0.
- **A run selected** is unpacked into a scratch slot. `state()` and
  `update()` use it as they would any slot, so the per-bit loop is
  unchanged. The next `select()` settles it:
  - if the nibble kept to the run's path, the count goes up;
  - if it left the path, the context gets a slot, the scratch slot's
    states;
  - a byte run whose first nibble left becomes a slot, plus a nibble
    run for its second nibble;
  - a byte run whose second nibble left keeps its first nibble, as a
    nibble run.
- **Eviction.** A way is worth what its slot has learned (node 1's
  count, as in `HistoryTable`), or, if it is a group, the sum of its
  counts.
  - A new slot takes the way worth least.
  - A new entry takes the weakest entry. If the weakest slot is worth
    less than three times that entry's count, the slot becomes a group
    instead.
- **The line** is the top 32 bits of the hash times the number of
  lines, shifted down by 32. So a table can be any whole number of
  lines, not a power of two, and the checks come from bits below the
  line's.

**Memory.** Codec 9's level runs from 10 to 22.
- At level 22 the tables but orders 1 and 2 get the following MiB,
  1,232 in all. Each level below halves every one.

  | Order 3 | Order 4 | Orders 5, 6, 7 | Word | Bigram | 12-byte classes | 6-byte classes |
  |---|---|---|---|---|---|---|
  | 64 | 112 | 216 each | 64 | 192 | 128 | 24 |

- `level_for_size` takes the smallest level whose tables hold at least
  two bytes per byte of the word stream it codes. The streams of
  `enwik9`, `enwik8` and `e30` are 623,985,067, 61,608,160 and
  19,145,931 bytes, so their levels are 22, 19 and 17.
- Orders 1 and 2 have codec 8's slots at the level, with order 2 at
  2^19 at most, in run tables.
- The match buffer is 2^(level + 2) bytes, not 2^(level + 4).
- The flag tables are as in codec 8 at the level, and the second layer
  keeps its 136 MiB.

`memory_bytes(22)` is 1,426.0 MiB; a test pins it.

**Fitting.** The scope rules out constants chosen on `enwik9`, and
batches A to E above chose the division of the tables on it. The
division above was chosen again on `enwik8`, at level 19 (an eighth of
the tables). Its order there, best first:
- 8, 14, 27, 27, 27, 8, 24, 16, 3 MiB: 18,247,340 bytes;
- D3's shares scaled down: 18,258,534;
- an equal split, 17 MiB each: 18,302,638.

Eight times the best is the table above. The same goes for the other
choices:
- the three-to-one rule for turning a slot into a group, the sum of
  counts, and the final mixer's selection were all chosen on `enwik8`;
  the selection each bit, with the count's class and a second order,
  made 18,239,580 there against 18,247,330 each nibble, and the count
  in four classes nothing more;
- order 2's cap costs 29 bytes on `enwik8` against 2^22 slots (2^18
  costs 273).

On `enwik9` the division chosen this way makes 143,997,198 bytes at
1,459.7 MiB of peak. That is smaller than every division chosen on
`enwik9` itself, the best of which (orders 5 to 7 at 220, bigram and
12-byte classes at 165) made 144,007,386.

**Where that leaves the target.** With the selection each nibble, the
archive was 143,997,177 bytes: with a zip near codec 8's 122,807, about
0.05% over the target. Two things closed it:
- **The selection each bit**, chosen on `enwik8` as above: 143,931,048
  on `enwik9`, 66,129 bytes less (-0.046%), at the same peak.
- **The source of text only.** The benchmark counts the decompressor's
  zipped source. Codecs 1, 2 and 4 have sources of their own that text
  never uses: `order0.hpp`, `mix6.hpp`, `src/itch/`, `messages.hpp` and
  `two_way.hpp`. A build with `CPRESS_TEXT_ONLY` leaves them out, and
  the zip of what it needs is 101,172 bytes (7-Zip, deflate at its
  most). Every other build has every codec.

That makes the total 144,032,220: 22,118 bytes under lpaq9m's
144,054,338, the target.

**As built, timed** (amended 4 December). At `33cce5b` codec 9 ran
`enwik9` at 825.0 and 893.2 ns a byte, 0.5% inside 898: too close. Two
things cost time the prototype's record above did not show (the 30 MB
slice, quiet, interleaved):
- **Orders 1 and 2 as run tables**, about 4% slower than slots, for 330
  bytes less on `e30` and 21 on `enwik9`. Kept: they are the design the
  owner took, and slots would make other bytes.
- **The selection each bit**, about 6% against none: with branches, it
  asked each bit which orders' runs the byte was still on, which is hard
  to predict. `b6b6f15` works out each order's selection once a nibble
  (a run's count does not change inside one) and chooses without
  branches: the same bytes, about 3% faster.

At `b6b6f15`, `enwik9` runs at 813.0 and 866.6, 6.3% and 3.5% inside,
peaking at 1,460.2 MiB (1,531 MB); the source zip is 101,172 bytes.

**Left out:**
- runs in tables of their own: 0.03 to 0.08% smaller, but about 58%
  slower;
- a smaller second layer (D4);
- admitting a new context only where it displaces a weak one;
- moving entries out of a group a slot takes;
- weighing slots more or less than counts;
- the entries as bit fields: the same bytes, 23% slower.

**Tests.**
- `RunTable` against `HistoryTable`, in a table too large for any
  eviction: every `state()` equal, for the same keys and bits, through
  both kinds of promotion and past the count's cap, and for 20,000
  bytes from 64 contexts.
- A run's count, and a trained slot outliving a flood of new runs in a
  table of one line.
- Every lookup inside its line, the line its prefetch reads.
- Codec 9's checksums, level byte, limits, levels and memory.
- `Mix13`'s hints: the keys prefetched are the keys used, and change no
  byte.

## Scope

**11a. The record above,** extended as the candidates need.

| | Candidate | Known |
|---|---|---|
| D1 | Each table its own size, the match buffer small, within the budget | +3.02% at 1,382 MiB (above) |
| D2 | Run entries: a context that has seen one byte only is kept as its check, the byte and how often, about 4 bytes, not two 16-byte slots; on a second byte it is given slots, rebuilt exactly | unmeasured; most slots in the full tables hold such contexts |
| D3 | The archive read a block at a time when decoding | 136.4 MiB of peak, no byte changed |
| D4 | The second layer's tables, 136 MiB, smaller | they were sized for 5.4 GiB |

D2 is exact because a state that has seen one bit only is determined by
its count (state_table.hpp): every node on the byte's path is (0, n) or
(n, 0) and every other node is 0. A context in a run entry predicts what
it would have predicted in slots; only which contexts fit changes. The
price is a lookup in two places for a context that has branched, and
the bits needed to rebuild its slots when it does.

**11b. The prototype of D2,** sizes on `e30`, `enwik8` and `enwik9` within
the budget, then timed on a quiet machine.

**11c. The design.** Codec 9's design written into this brief from the
record, before its code.

**11d. Codec 9.** Built to make exactly the prototype's bytes. `enwik9`:
the size, both speeds, peak memory and the source zip; the write-up and
README updated; tag `v1.5`.

**11e. The archive streamed (D3),** its own pull request, with no change
to any archive.

Out of scope:

- Any change to the output of codecs 1 to 8.
- Anything fitted to `enwik9`: constants chosen on it, or a dictionary
  shipped with the program. Sizes are chosen within the budget on `e30`
  and `enwik8` first.
- Threads, hand-written SIMD, and a neural mixer.
- Sending the results to the benchmark. That is the owner's.

## Files

```
docs/stages/stage-11.md      this brief
src/model/run_table.hpp      RunTable: slots and run entries in one line
src/model/mix9.hpp           Mix13: ContextMix with Runs
src/codecs.cpp               codec 9, words5; CPRESS_TEXT_ONLY
tests/run_table_test.cpp     RunTable's tests
```

## Exit criteria

- [x] 11a and 11b: D1 and D2 measured on `enwik9` within the budget.
- [x] The design (11c) written here and taken by the owner.
- [x] Codec 9: decompressing `enwik9` peaks under 1,542 MB, and the
      total is under the target the owner chose. 1,460.2 MiB (1,531 MB);
      144,032,220 bytes, 22,118 under.
- [x] The Windows record: compressing under 868 and decompressing under
      898 ns a byte on `enwik9`, on a quiet machine, interleaved with
      `v1.4`'s build (amended 2 December; see Time). 813.0 and 866.6 at
      `b6b6f15`; interleaved with `main` at `07905dc` were `33cce5b`'s
      runs, the same bytes (amended 4 December; see As built, timed).
- [x] Codecs 3 and 5 to 8 no slower than at `v1.4`.
- [x] Tests: each new component's own; codec 9's checksums, level byte
      and limits.
- [x] CI green, clang-format and clang-tidy clean, no compiler warnings.
- [x] The write-up, README, roadmap and `cpress.hpp` updated.
- [x] Tag `v1.5`, then a pull request freezing codec 9.
- [x] The archive streamed (11e): every archive unchanged; peak memory
      decompressing `enwik9` with codec 8. Done in #34: 5,429.3 MiB of
      private bytes, from 5,565.0 (the ITCH day file 373.4, from
      1,367.7); decompressing as fast as before, `words4` about 1%
      slower (737.3 against 729.1 ns a byte on the 30 MB slice).

## References

1. Matt Mahoney, *Large Text Compression Benchmark*, updated 17 November
   2026. <https://mattmahoney.net/dc/text.html>
