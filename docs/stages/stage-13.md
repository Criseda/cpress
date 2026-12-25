# Stage 13 brief: any file, codec 10

Codec 9 (`words5`) is a text model. On `enwik9` it sits on the memory
frontier of the Large Text Compression Benchmark [1]; on other data it
gives away what general compressors have had for years. Of the twelve
files of the Silesia corpus [2] it loses `sao`, a star catalogue, to xz,
and `ooffice`, a program, to PPMd, and its word transform makes binaries
larger. Codec 10 keeps codec 9's design and memory, and stops assuming
that its input is text.

**Exit sentence:** one codec, no options, that is smaller than `words5` on
every file measured, text and binary, and as fast.

## What is known

Measured on 24 December 2026 with a prototype of `a0e8f64`
(`H:\cpress-corpus\prototypes\overnight-2026-12-24\`, local, never pushed:
`REPORT.md`, the code as `p11.bundle`). Sizes without the 20-byte header;
every archive decoded and compared.

| Input | `words5` | Prototype | |
|---|---|---|---|
| Silesia, 12 files | 41,228,035 | 37,714,303 | -8.5% |
| `enwik8` | 18,239,580 | 17,763,832 | -2.6% (`words4`: 17,880,631) |
| `enwik9` | 143,931,048 | 142,116,450 | -1.3% (`words4`: 143,070,644) |

By file: `ooffice` -25.8%, `sao` -15.7, `nci` -12.9, `mozilla` -11.0, `xml`
-9.7, `samba` -5.6, `reymont` -5.1, `osdb` -4.7, `webster` -2.7, `x-ray`
-2.2, `dickens` -1.7, `mr` -0.6. Pieces of 100 KB: -8.6 to -23.8%.

Time against `words5`, one at a time on a quiet machine, MSVC, the
prototype's own harness: `enwik8` -3.1% compressing and +2.2%
decompressing; 20 MB of `mozilla` -8.0 and -6.4%; `ooffice` -10.2 and
-6.9%. GCC was not timed.

**In the benchmark's table** (22 December 2026) 142,116,450 bytes and a
decompressor near codec 9's 88,813 would be 42nd, above zpaq 6.42's
142,257,365, and on all three frontiers: the nearest smaller programs are
durilca'kingsize for time, 1,341 and 1,466 ns a byte, and fxv for memory,
1,628 MB.

**What each part is worth,** measured alone or by leaving it out:

| Part | Worth |
|---|---|
| Binary blocks not put through the word transform | 2.4% of binaries |
| Record and sparse contexts in six tables, in binary blocks | `sao` 12 to 15%, `mozilla` 5% |
| Call and jump targets of x86 code made absolute | `ooffice` 15% |
| What followed the last two bytes before, in place of order 6 | text 1.8%, `nci` 6.5% |
| Tables four times the size, for inputs too small for level 22 | 1.4%; 8% at 100 KB |
| A second input from each table, p - 1/2 (issue #61) | 0.45% |
| The match model: goes on after a miss, and looks for 16 bytes too | 0.6% |
| A new weight set starts from one that has learned | 0.6% of small files |

**Not worth it:** a fourth mixer (0.4% for 14% of the time); a twelfth
table; a second match model; state maps by node (0.2% for 10%); trained
starting weights; every rate and limit (under 0.1%). The last ideas tried
gave 0.2% or less each.

**Simplified before the design,** on the prototype, 24 December. Each
costs nothing, and the four together make Silesia 37,714,314 bytes:

- the x86 step in blocks of 64 KB, so that both directions stream;
- the hash of 16 bytes from the last two 8-byte words, not kept rolling;
- record lengths searched up to 1,100 bytes, not 4,200: a quarter of the
  work;
- no constant of its own in each context's hash.

An x86 step that only scans forward cannot be undone: an opcode passed
over because its marker byte did not fit can fit once a later step has
changed that byte. So it runs from the last instruction to the first, and
back from the first to the last.

## The choices

**A new codec, `words6`,** beside codec 9, which stays as it is. Its model
starts as a copy of codec 9's in a file of its own; codec 9's moves to
`frozen/` once codec 10 is tagged (Format stability).

**Profiles by counting, not by trying.** Each 64 KB block of the input is
text, x86 code or other binary, decided from its byte counts. Compressing
samples each way would choose a little better and cost several times the
time.

**Where the profiles go.** In front of the payload, or in the coded
stream. **In the stream:** each run of blocks of one profile is a segment
that starts with a head of a few bytes, coded like any others. The payload
keeps codec 9's shape (level, stream size, stream), and a decoder holds
one segment's head, never a list whose length an archive claims.

**Memory.** The level rule gives a stream eight table bytes a byte, not
two, and at least level 17, so a file under 600 MB can take four times
what `words5` takes. It buys 1.4% and costs no time. The largest level and
its tables are `words5`'s. **Recommendation:** take it: 22 is still the
ceiling, and `enwik8` at level 21 needs about 0.8 GB.

**SSE2, by hand.** Codec 9 has none: with 32-bit weights it did not pay
(#38). With 16-bit weights and 32 lanes it does, and pays for the second
input. The same steps in plain C++ are kept beside it for other machines,
and a test holds them to the same results. SSE2 is part of every x86-64
processor, so nothing is detected at run time.

**The default codec** stays `words5` until codec 10 is tagged: archives of
an unfrozen codec may become unreadable. Then the owner decides.

## The format

Payload: the level, 10 to 22; the stream's size, 8 bytes; the stream as
coded bits, as in codec 9. The stream is one segment after another, until
they cover the original size:

```
head     a number: 4 x blocks + profile
         for text, a second number: how many bytes of stream follow
content  text    the word transform's text; the first text segment's
                 starts with the layout and the dictionary, which all share
         binary  the bytes
         x86     the bytes, call and jump targets made absolute
```

- A block is 65,536 bytes of the input, the last one shorter. A segment
  is a whole number of blocks, at least one.
- Profiles: 0 text, 1 binary, 2 x86. 3 is corrupt.
- A number is 7 bits a byte, lowest first; a byte of 128 or more says
  that another follows. At most 9 bytes.
- The dictionary is built from the text segments only.

What a decoder refuses: a level outside 10 to 22; a stream larger than any
that `original_size` bytes could make; a segment of no blocks, of more
than are left, or of profile 3; a text segment larger than what is left of
the stream; and all that the word transform and the bitwise driver refuse.

## The design

**`codec/block_profile.hpp`.** `profile_of(block)`:
- text, if at least 90% of the block's bytes that are not zero are
  printable ASCII, tab, line feed, carriage return, or part of a valid
  UTF-8 sequence;
- otherwise x86, if an E8 or E9 four bytes before a 0 or 255 occurs more
  than once in 256 bytes, and is more than half of all E8s and E9s;
- otherwise binary.

**`codec/x86_targets.hpp`.** In each block of an x86 segment, the operand
of E8, E9 (call, jump) and 0F 80 to 0F 8F (conditional jumps) whose top
byte is 0 or 255 becomes the absolute target: mod 2^25, counted from the
start of the input, high byte first. After `encode_exe` in paq8l [3].

**`model/words6_model.hpp`.** Eleven tables, as in codec 9. In text:
orders 1 to 5, the followers, order 7, word, bigram, long and short
classes. In binary, six change:

| Table | In text | In binary |
|---|---|---|
| 4 | order 5 | bytes 4 to 6 back |
| 5 | followers | bytes 3 and 4 back |
| 6 | order 7 | the byte above, and the column |
| 7 | word | bytes 2 and 3 back |
| 8 | bigram | followers |
| 10 | short classes | the top 3 bits of the last 6 bytes |

- *Followers:* the last byte, the three bytes that last followed it, and
  the two that last followed the last two bytes. After paq8l's
  `indirectModel`.
- *Above:* the byte one record back; the column is the place in the
  record. Every 32 KB of a binary segment, the record length becomes the
  distance, 2 to 1,100, at which a sample of the last 32 KB most often
  repeats a byte, if that is well above the mean; with none, the byte
  above is 4 back.
- The third mixer's weights are chosen by the column in binary, not by
  the word.

**`model/lane_mixer.hpp`.** The first layer's mixers: 32 lanes of 16 bits,
a set to a cache line. From each table st and (p - 1/2) / 2; the match,
the bias, the expected byte; one lane is the set's rate. The step is
paq8's `train`. A set never used copies its mixer's *parent*, a set that
learns beside every set still young.

**`model/recovering_match_model.hpp`.** `MatchModel` with four changes:
- a match is looked for by the last 4 bytes (6 in binary) and by the last
  16, and the longer is followed;
- after a miss the match goes on from the next byte, unless the last 16
  bytes all missed;
- its map also sees how many of the last 8 bytes missed;
- a second prediction comes from the byte it expects.

**The level** is the smallest whose sized tables hold eight bytes a byte
of the stream, at least 17.

**The final mix** is a quarter each of the first two APMs and half of the
third; codec 9's also averages in the mix itself.

## Scope

**13a.** This brief. **13b.** Codec 10, written afresh, held to the
prototype: with the prototype's framing changed to this one, the two must
make the same coded bytes. **13c.** Its tests, fuzzing and review.
**13d.** On a quiet machine: `enwik9`, Silesia and the speeds; then the
documents and the tag.

Out of scope:
- Any change to the output of codecs 1 to 9.
- Contexts for one format: images, x86 opcodes, Wikipedia's markup.
- Threads. More tables or mixers: measured, above.

## Files

```
src/codec/segments.hpp              the framing, both directions
src/codec/block_profile.hpp/.cpp    profile_of()
src/codec/x86_targets.hpp/.cpp      the x86 step
src/model/words6_model.hpp          the model
src/model/lane_mixer.hpp            the first layer's mixers
src/model/recovering_match_model.hpp   the match model
src/model/record_length.hpp         finding the record length
src/model/record_position.hpp       the byte above and the column
src/model/followers.hpp             what followed the last bytes before
src/text/word_transform.*           the dictionary apart from the text, so
                                    that segments can share one
tests/                              each part's own
bench/ltcb_source.sh                the benchmark's build: codecs 0 and 10
```

## Results

Measured at `424318a` on 25 December 2026; the tables are in the write-up's
appendix (Stage 13).

- **Size.** `enwik9` 142,116,313 bytes, and with the zipped decompressor
  (116,615) 142,232,928: 24,437 under the target. Silesia 37,721,019, every
  file smaller than `words5`'s.
- **Speed on `enwik9`** against `words5`, compressing / decompressing: MSVC
  -0.6% / -0.5%, GCC +2.3% / +2.7%. "No slower" is met under MSVC, whose
  numbers are the ones published, and **not under GCC**. Tried for GCC,
  with no gain: fetching the match model's second candidate while it
  compares the first, and always inlining `keys_of()` (also under MSVC:
  -0.4% +-0.6, not shown to be faster).
- **Codecs 1 to 9** (`bench/compare.py`): `words5` ok at 1% under both. Over
  1%: under MSVC, `words3` decompressing, +1.25%; under GCC, `words3`
  decompressing, +1.16%, and `order0` compressing, +4.82%. GCC allocates
  `order0`'s registers differently now that `finish()` is `catch_up()` and
  the coder's own; with the instructions made the same again it was still
  3.4% slower, by where the loop sits. A frozen codec's GCC timing does
  not block (`docs/style.md`), so the simpler code stays.
- **Named and split after that,** the same archives (Silesia, `enwik8` and
  525 other files): the tables have names, `RecordPosition` holds what the
  model kept of the records, and `segments.hpp` writes a segment's content
  in one place. `words6` before and after, compressing / decompressing:
  MSVC -0.28% / -0.14%, GCC -0.39% / -0.21%, all ok at 1%. Key functions
  that each returned a set of keys were 1.3% slower decompressing under
  MSVC, a failed store forward, so they fill in one.
- **Damaged input,** 40 minutes under ASan and UBSan: 17,652 archives
  through `decompress()` with the real model, and 364,680 streams through a
  stub. Each was refused with `Error` or decoded; no archive gave wrong
  data.
- **Issue #19's last idea,** a direct table for order 2, was not built: it
  was to shrink a table of 64 MiB, and here order 2's is 8 MiB.

## Exit criteria

- [x] Every archive of codecs 1 to 9 unchanged (`docs/checksums.md`), and
      codec 9 no slower (`bench/compare.py`, MSVC and GCC).
- [x] The coded bytes are the prototype's, framing apart.
- [x] Silesia at most 37,800,000 bytes, and every file smaller than
      `words5` makes it. 37,721,019.
- [x] `enwik9` with the zipped decompressor at most 142,257,365 bytes,
      peaking under 1,542 MB decompressing. 142,232,928; 1,525 MB.
- [ ] Quiet, interleaved with `words5` on `enwik9`: compressing no slower,
      decompressing at most 3% slower. MSVC: met. GCC: 2.3% slower
      compressing, for the owner to accept or not.
- [ ] Tests: each component's own; checksums, level, limits, mutations;
      archives that break each rule above; the fuzzer.
- [ ] CI green, clang-format and clang-tidy clean, no compiler warnings.
- [ ] The write-up, README, roadmap and `cpress.hpp` updated; tag `v1.7`.

## References

1. Matt Mahoney, *Large Text Compression Benchmark*, updated 22 December
   2026. <https://mattmahoney.net/dc/text.html>
2. Sebastian Deorowicz, the Silesia corpus; results in Matt Mahoney's
   *Silesia Open Source Compression Benchmark*.
   <https://mattmahoney.net/dc/silesia.html>
3. Matt Mahoney, paq8l, 2007. <https://mattmahoney.net/dc/paq8l.zip>
