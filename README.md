# cpress

[![CI](https://github.com/Criseda/cpress/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/Criseda/cpress/actions/workflows/ci.yml)
[![Version](https://img.shields.io/github/v/tag/Criseda/cpress?label=version&sort=semver)](https://github.com/Criseda/cpress/tags)
[![Licence: Apache-2.0](https://img.shields.io/badge/licence-Apache--2.0-blue)](LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C)](#build)
[![Dependencies: none](https://img.shields.io/badge/dependencies-none-brightgreen)](#build)

> The key to compression is to understand the data you want to compress.
>
> Matt Mahoney, [*Data Compression Explained*](https://mattmahoney.net/dc/dce.html#Section_15), section 1.5

**cpress is a lossless compressor that works by prediction.** Before each
bit of a file it asks many small models what comes next, mixes their
answers into one probability, and pays almost nothing for a bit it
predicted well. Written from scratch in C++20, with no dependencies.

| Input | As it is | cpress | For comparison |
|---|---|---|---|
| `enwik8`, the first 100 MB of English Wikipedia | 100 MB | **17.9 MB** | `xz -9e` 24.7 MB, `zstd -22` 25.3 MB |
| `enwik9`, the first gigabyte of it | 1,000 MB | **143.1 MB** | mcm 0.83 144.9 MB; with its decompressor, cpress is under drt\|lpaq9m's 144.1 MB |
| A day of NASDAQ ITCH market data | 8,251 MB | **1,044 MB** | every field a column, each by the best of zstd, xz and `mix9`: 1,632 MB; each `zstd -19`: 2,160 MB |

The same engine does both. What differs is what the model knows:

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/figures/understanding-dark.svg">
  <img alt="Bytes per ITCH message: cpress itch 3.93; the strong baseline 6.08; the fair baseline 8.04; cpress mix9 8.12; xz 9.20; zstd 10.15 and 10.21; gzip 12.84." src="docs/figures/understanding-light.svg">
</picture>

*`mix9` sees the feed as bytes; `itch` sees the orders the bytes describe.
Same coder, same mixer, less than half the size.*

## How it works

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/figures/pipeline-dark.svg">
  <img alt="What came before feeds five models, each guessing the probability that the next bit is a 1. A mixer weighs the guesses into one, two adjusting maps correct it, and the coder pays for the bit that came. Then every part learns from that bit." src="docs/figures/pipeline-light.svg">
</picture>

- **Predict.** Small models each guess the next bit from what came before:
  the last few bytes, the word being spelled, the last time these bytes
  appeared.
- **Mix.** A tiny learned network weighs the guesses into one
  probability, trusting whichever models have lately been right here.
- **Pay.** An arithmetic coder writes the bit in −log₂ *p* bits. A bit
  predicted at 0.999 costs 0.0014 bits; the same prediction, wrong, costs 10.
- **Learn.** Every part learns from the true bit. Nothing is trained in
  advance, so the archive carries no model: the decompressor rebuilds it,
  bit for bit, as it decodes.

For market data the models change, not the engine. `itch` keeps the book
of live orders, and names an order by its place among its stock's recent
orders instead of by its 64-bit number:

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/figures/order-place-dark.svg">
  <img alt="A table of six live orders in one stock. A delete as sent names its order by a 64-bit reference, 23.6 bits a delete as a column; as coded it names the order by its place in the table, place 4, 4.5 bits on average." src="docs/figures/order-place-light.svg">
</picture>

**[How cpress works](docs/write-up.md)** explains every part from the
coder up, with diagrams, for readers new to compression and readers who
know it: what each part is worth, [how the default codec works part by
part](docs/write-up.md#7-how-words5-works), where cpress sits among other
compressors, why it is not a language model, and every measurement with
the commit that made it.

## Results

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/figures/ratio-speed-dark.svg">
  <img alt="Compressed size of enwik8 against nanoseconds per byte, compressing and decompressing, for cpress and other compressors." src="docs/figures/ratio-speed-light.svg">
</picture>

*Lower is smaller, left is faster. Filled points were measured on one
machine, each program alone on one core; hollow ones are the Large Text
Compression Benchmark's own, timed on other machines. cpress codecs that
another beats both on size and speed are left out.*

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/figures/size-memory-dark.svg">
  <img alt="The total of enwik9 with the zipped decompressor against peak memory, log scale, for every program in the Large Text Compression Benchmark from 120 to 160 MB. words5, 144.03 MB in 1,531 MB, is on the memory frontier, just below and left of drt|lpaq9m at 144.05 MB in 1,542 MB; a close-up separates the two." src="docs/figures/size-memory-light.svg">
</picture>

*Lower is smaller, left uses less memory. The line is the benchmark's
memory frontier: a program on it has none smaller that uses less memory.
`words5` takes drt|lpaq9m's place on it; `words4` is smaller, in almost
four times the memory.*

| Input | cpress | For comparison | Record |
|---|---|---|---|
| `enwik8`, the first 100 MB of English Wikipedia | **17,880,631 bytes**, 1.430 bits a byte (`words4`) | `mix9`: 19,687,838. mcm 0.83: 18,234,412 | [stage 10](docs/write-up.md#stage-10-codec-8-words4) |
| `enwik9`, the first 1 GB | **143,070,644 bytes**, 1.145 bits a byte (`words4`) | `mix9`: 165,953,692. With the decompressor, 143,193,451, under drt\|lpaq9m's 144,054,338 and faster both ways than its listed times. mcm 0.83: 144,854,575, faster | [stage 10](docs/write-up.md#stage-10-codec-8-words4) |
| `enwik9` in 1.5 GB | **143,931,048 bytes**, 1.151 bits a byte (`words5`), decompressing in at most 1,460 MiB, at 650 ns a byte compressing and 728 decompressing | With the decompressor, 144,019,861 (`v1.6`; 144,032,220 at `v1.5`), under drt\|lpaq9m's 144,054,338 in less than its 1,542 MB, and faster both ways than its listed times | [stage 11](docs/write-up.md#stage-11-codec-9-words5) |
| A NASDAQ ITCH day, 8.25 GB, 268,744,780 messages | **3.884 bytes a message** (`itch`) | Every field a column, each by the best of `zstd -19`, `xz -9` and `mix9`: 6.074; each `zstd -19`: 8.036. `xz -9`: 9.261 | [stage 5](docs/write-up.md#stage-5-market-data) |
| Another day, not used in design | **3.843 bytes a message** | The columns: 7.901 | [stage 5](docs/write-up.md#stage-5-market-data) |

The price is speed: `words4` compresses `enwik9` at about 2.0 MB a second
and decompresses it at 1.7, because the decoder must predict every bit
again. cpress is an archival tool, for files written once and read rarely.

## Quick start

```
cmake -S . -B build
cmake --build build --config Release
build/Release/cpress c notes.txt              # writes notes.txt.cpz
build/Release/cpress d notes.txt.cpz out.txt
```

The binaries are in `build/Release/` on Windows and in `build/` elsewhere.

## Codecs

Each design that shipped is a codec. Its id is written in the archive, and
once shipped its output never changes.

| Codec | What it is | Stage |
|---|---|---|
| `stored` | No compression | |
| `order0` | The arithmetic coder and an order-0 model | 1 |
| `mix6` | Six hashed context models, orders 1 to 6, combined by a logistic mixer | 2 |
| `mix9` | A bit history in each context, a match model, two word contexts, and two adaptive probability maps refining the mix; made faster in stage 4 without changing a byte of its output | 3, 4 |
| `itch` | The messages of a NASDAQ TotalView-ITCH 5.0 feed, coded against the orders they describe, with the same coder and mixer | 5 |
| `words` | Text with its frequent words replaced by codes from a dictionary of the input's own words, then `mix9`'s model with an order-7 table and four times the memory | 7 |
| `words2` | `words` with shortcuts: a byte the match model is sure of is coded as one decision, and the APMs and the mixer skip bits the model is already sure of | 8 |
| `words3` | `words2` with byte classes: two contexts of the classes of recent bytes, mixer weights chosen per bit by them, and no order-6 table | 9 |
| `words4` | `words3` with order 6 again and a second layer: two more mixers with weights chosen other ways, a mixer of the three, and a third APM. The smallest for text | 10 |
| `words5`, the default | `words4` in a quarter of the memory: tables that keep a context seen going one way only as a run of a few bits, and the final mixer's weights chosen by those runs | 11 |
| `words6`, not frozen yet | `words5` for any file: each 64 KB is text, x86 code or other binary, and each kind has its own contexts, in the same memory | 13 |

Every codec but `words5` is asked for by name: `--codec words2`.

## Build

Requires CMake 3.21+ and a C++20 compiler (MSVC, GCC or Clang). No other
dependencies.

```
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Keep the project in a short path on Windows: MSBuild fails when paths
exceed 260 characters.

The decoder is fuzzed in CI with libFuzzer, which needs Clang:

```
CXX=clang++ cmake -S . -B build-fuzz -DCPRESS_FUZZ=ON
cmake --build build-fuzz --target cpress-fuzz cpress-fuzz-seeds
build-fuzz/cpress-fuzz-seeds seeds
mkdir -p corpus
build-fuzz/cpress-fuzz corpus seeds -max_len=4096
```

An input it reports reproduces with any compiler:
`cpress-fuzz-replay <file>`.

Defining `CPRESS_LTCB_BUILD` builds codecs 0 and 10 only: the decompressor
for the Large Text Compression Benchmark, which counts its zipped source.
`bench/ltcb_source.sh <version> <dir>` gathers the files that build
reads, with a `BUILD.txt` of one line per compiler; CI builds them by
that line.

## Use

```
cpress c notes.txt            # writes notes.txt.cpz
cpress d notes.txt.cpz out.txt
cpress info notes.txt.cpz     # header: codec, sizes, checksum
cpress codecs
cpress c --codec itch 12302019.NASDAQ_ITCH50
```

- **Files are safe.** `cpress` does not start if the output exists, unless
  you pass `-f`, and a file that appears at that name while it runs is left
  as it was too. The output is written under a temporary name, flushed to
  disk and given its own name once it is complete, so a failed run leaves
  no partial file and any old one as it was. Ctrl-C ends a run the same
  way, within a block of about a megabyte for `itch` and the word codecs;
  `order0`, `mix6` and `mix9` finish coding first. A second Ctrl-C ends it
  at once, which, like any other kill, leaves the `.cpress-tmp` directory
  behind. `-f` replaces the file rather than writing into it: a symbolic
  link at the output's name becomes a regular file, and the new file has
  default permissions. It replaces nothing else, such as a directory or a
  device.
- **Memory.** Every model is sized to its input, and decompression needs
  the same model as compression did. The default, `words5`, takes 161 MiB
  for a small file and 1,426 MiB at its largest; `mix9` 4.3 to 980 MiB,
  `mix6` 190 KiB to 640 MiB.
- **`itch`** reads and writes a block at a time, so the file can be larger
  than memory, and decompression reads the archive a block at a time too:
  its model, 12.3 MiB to 376 MiB, is nearly all the memory it needs. Any
  file round-trips through it, but only ITCH 5.0
  messages, each preceded by its 2-byte length as in Nasdaq's day files,
  compress well.
- **The word codecs** (`words` to `words6`) also read and write a block at
  a time, reading the input three times: to choose the dictionary, to
  measure the word stream, and to code it. They hold neither the input,
  the stream, the output nor the archive, so on text their model is
  nearly all the memory they need: 4,228 MiB (`words`) to 5,417 MiB
  (`words4`) at its largest. `words4` peaks at 5,429 MiB decompressing
  `enwik9`, `words5` at 1,460 MiB. Compressing first counts every distinct
  word, before the model is allocated, in memory that grows with them:
  16 MiB for `enwik8`, but 328 MiB for 108 MB of random words, and past
  about 500 MB of those more than `words5` itself.

## Benchmark

```
cpress-bench corpus/enwik8
cpress-bench --cpu 2 --repeat 3 corpus/enwik8
```

- **What it records.** Each file is compressed, decompressed and verified
  in its own process, then one row is appended to `bench-results.csv`:
  git commit, codec, sizes, the archive's CRC-32, bits per byte,
  nanoseconds per byte and MB/s each way, processor time, the number of
  repeats, peak memory, and how much of each model was on large pages. A
  file that is ITCH messages from end to end also gets its message count
  and the archive's bytes per message, and a row for `itch` the number of
  orders its table had to evict.
- **Inputs.** See [corpus/README.md](corpus/README.md) for where to get the
  files. `itch` and the word codecs are measured file to file, as `cpress`
  runs them, without holding the input, so a day file of any size can be
  benchmarked; the archive goes to the temporary directory and is
  removed. `bench/baselines.sh` runs the compressors it is compared with,
  and `cpress-columns` is the splitter that script uses.
- **Timings** vary by several percent from run to run. `--cpu N` pins the
  measuring process to logical processor N, which keeps it off the slower
  cores of a processor that has two kinds; `--repeat K` runs the round
  trip K times and reports the fastest of each direction. Compare rows
  only with rows from the same sitting. To ask whether a change is slower,
  use `bench/compare.py`: it runs two builds together and compares their
  processor time, which does not need a quiet machine.
- **Its CSV.** A `bench-results.csv` written by an older version has other
  columns, and the benchmark will not append to it: move it aside.

## Archive format (version 1)

All fields are little-endian.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | Magic `CPRS` |
| 4 | 1 | Format version |
| 5 | 1 | Codec id |
| 6 | 2 | Reserved, must be zero |
| 8 | 8 | Original size in bytes |
| 16 | 4 | CRC-32 of the original data |
| 20 | … | Codec payload |

Decompression rejects an archive whose decoded size or checksum does not
match the header.

| Id | Name | Payload |
|---|---|---|
| 0 | `stored` | The original bytes |
| 1 | `order0` | Arithmetic-coded bits, then 4 flush bytes (frozen at `v0.1`) |
| 2 | `mix6` | One byte, the model's memory level; then arithmetic-coded bits and 4 flush bytes (frozen at `v0.2`) |
| 3 | `mix9` | As `mix6`, with a level of 10 to 23 (frozen at `v0.3`) |
| 4 | `itch` | One byte, the model's memory level, 10 to 23; then arithmetic-coded bits and 4 flush bytes (frozen at `v0.5`) |
| 5 | `words` | One byte, the model's memory level, 10 to 25; the size of the word stream, 8 bytes; then arithmetic-coded bits and 4 flush bytes (frozen at `v1.1`) |
| 6 | `words2` | As `words`, with a flag before some bytes (frozen at `v1.2`) |
| 7 | `words3` | As `words2`, with a larger model (frozen at `v1.3`) |
| 8 | `words4` | As `words3`, with a larger model (frozen at `v1.4`) |
| 9 | `words5` | As `words4`, with run tables and a level of 10 to 22 (frozen at `v1.5`) |
| 10 | `words6` | One byte, the model's memory level, 10 to 22; the size of the stream of segments, 8 bytes; then arithmetic-coded bits and 4 flush bytes (not frozen: its archives may stop decoding) |

<details>
<summary><b>Each codec's payload in detail</b></summary>

`order0`, `mix6` and `mix9` code each byte most significant bit first. Every bit is
coded with a 12-bit probability P(bit = 1) from the model, by a carryless
32-bit binary arithmetic coder. The coded part of the payload is exactly the
coder's output; the decoder must consume it exactly, and the header's
original size may not exceed 4096 times its size.

The level byte of `mix6` is 10 to 22; any other value is rejected. Each of
the model's larger tables has 2^level slots of 32 bytes, which comes to
192 KiB of tables at level 10 and 640.5 MiB at level 22. The compressor
picks the smallest level with 2^level at least the input size. The
decompressor allocates what the archive's level calls for, so the level can
be chosen differently later without a format change.

The level byte of `mix9` is 10 to 23, chosen and checked by the same rules.
Each of its eight history tables has 2^level slots of 16 bytes, except that
orders 1 and 2 never have more than 2^14 and 2^22. Its match model has a
buffer of 2^level × 16 bytes. With fixed tables of 4.2 MiB that comes to
4.3 MiB at level 10 and 980.4 MiB at level 23.

`itch` does not code bytes. Its bits code a sequence of things, each either
an ITCH 5.0 message or one byte that is not part of a message, so that any
input round-trips. A message is recognised by its 2-byte big-endian length
being the length of the type that follows; the length is not coded, and the
fields are coded in an order of the model's choosing, as differences from
what the orders seen so far predict ([docs/stages/stage-5.md](docs/stages/stage-5.md)).
A message can cost fewer bits than it has bytes, so the header's original
size may be up to 33,792 times the payload's size. The level is the base-2
logarithm of the number of orders the model can hold at once: 12.3 MiB of
model at level 10, 376 MiB at 23, the smallest level whose table has an
entry for every 8 bytes of input.

`words` codes a word stream, not the input. The stream is a header naming
its code bytes and flags, a dictionary of the input's words seen at least
16 times, one to a line, then the input with each of those words replaced
by a code of one to three bytes, a flag before a capitalised one, and an
escape before any byte that would be read as a code or a flag
([src/text/word_transform.hpp](src/text/word_transform.hpp)). The stream
is coded as `mix9` codes bytes, with an order-7 table too and levels up to
25: 4.3 MiB of model at level 10, 4,228.4 MiB at 25. The decoder checks
every field of the stream as it reads it, and the stream must expand to
exactly the header's original size. No input of `n` bytes has a stream of
more than 3`n` + 135 bytes, so the decoder refuses a larger one before it
decodes any of it.

`words2` codes the same stream with the same model and shortcuts
([docs/stages/stage-8.md](docs/stages/stage-8.md)). While a long match runs,
a byte may start with a flag, one decision: "the byte is the match's
guess". If it is, the byte has no bits; if not, its bits follow, except a
last bit the guess rules out. A byte can cost one decision instead of
eight, so the stream may be up to 32,768 times the size of the bytes
coding it. Its model is 4.3 MiB at level 10 and 4,236.4 MiB at 25.

`words3` codes the same stream as `words2`, flag and all, with a larger
model ([docs/stages/stage-9.md](docs/stages/stage-9.md), section 3): two
history tables keyed by the classes of the last 12 and 6 bytes, none for
order 6, and 262,144 mixer weight sets chosen per bit. Its model is 24.4
MiB at level 10 and 4,768.5 MiB at 25.

`words4` codes the same stream again, with `words3`'s model, order 6 and
a second layer ([docs/stages/stage-10.md](docs/stages/stage-10.md),
section 2): two more mixers of the same inputs, one choosing its weights
by the last two bytes and one by the word's length, a mixer of the three,
and a third APM keyed by the last three bytes. Its model is 160.5 MiB at
level 10 and 5,416.5 MiB at 25.

`words5` codes the same stream with `words4`'s model in run tables
([docs/stages/stage-11.md](docs/stages/stage-11.md), the design): a line
of 64 bytes holds slots and groups of four run entries, and a context
that has only gone one way is a run entry until it branches. Its final
mixer's weights are chosen each bit by the runs the byte is still on.
Its level counts two bytes of table per byte of the word stream; its
model is 161.1 MiB at level 10 and 1,426.0 MiB at 22.

`words6` codes a stream of segments
([docs/stages/stage-13.md](docs/stages/stage-13.md), the format). Each is
a whole number of 64 KB blocks of the input, the last one shorter, and
starts with its length and its kind. Text is coded as the word transform
has it, with one dictionary for all of it; x86 code with the targets of
its calls and jumps made absolute; other data as it is. The decoder holds
each segment to what is left of the original size and of the stream. Its
level counts eight bytes of table per byte of the stream, from level 17
up; its model is 161.3 MiB at level 10 and 1,434.2 MiB at 22.

</details>

## Design rules

The full conventions are in [docs/style.md](docs/style.md).

- One predictor, shared exactly by compressor and decompressor.
- Integer-only model arithmetic, so archives decode bit-identically on every
  compiler and platform.
- Models composed at compile time; no virtual calls in the per-bit loop.
- Once a stage is tagged, its codec ids and their output are permanent.

## Roadmap

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/figures/stages-dark.svg">
  <img alt="enwik8 after each stage: 100 MB as it is; order0 61.3 MB; mix6 22.5 MB; mix9 19.7 MB." src="docs/figures/stages-light.svg">
</picture>

*The first three stages. Since then, `words4` makes it 17.9 MB, and
`words5`, the default, 18.2 MB in a quarter of the memory `words4` can
take.*

| Stage | Goal | Target on enwik8 (100 MB) |
|---|---|---|
| 0 | Harness: container, CLI, tests, benchmark | done |
| 1 | Binary arithmetic coder + order-0 model | done: 61.3 MB (target 64 MB or better) |
| 2 | Hashed order 1–6 models + logistic mixer | done: 22.5 MB (target under 25 MB) |
| 3 | Bit-history states, probability maps, match model | done: 19.7 MB (target 20 MB or better) |
| 4 | Large pages, prefetching ahead; same archives | done: same archive, compress 32% faster, decompress 18% (target 25% and 10%) |
| 5 | Market data: an order-table model for exchange feeds | done, on an ITCH day file: 3.88 bytes per message, 52% under column-split + zstd (target 4.00 or better, and 45%) |
| 6 | Write-up and release | done: [the write-up](docs/write-up.md); `enwik9` 165,953,692 bytes, and 97,522 for the decompressor |
| 7 | Text, toward the benchmark's frontier | done: `words`, `enwik9` 151,906,618 bytes and 104,990 for the decompressor, compressing in 365 ns a byte (target under 160,364,392 in all, and 394 ns) |
| 8 | Shortcuts: a predicted-byte flag, and work skipped where the model is sure | done: `words2`, `enwik9` 151,497,460 bytes and 112,714 for the decompressor, compressing 18% and decompressing 14% faster than `words` (target smaller than `words` and faster both ways) |
| 9 | Past mcm 0.83: codec 7 | done, `v1.3`: `words3`, `enwik9` 144,613,104 bytes and 121,219 for the decompressor, 144,734,323 in all, compressing at 344.7 ns a byte and decompressing at 409.0 (target under 144,934,149 in all, compressing under 394 and decompressing under 898) |
| 10 | Up the frontier: codec 8 | done, `v1.4`: `words4`, `enwik9` 143,070,644 bytes and 122,807 for the decompressor, 143,193,451 in all, compressing at 544.9 ns a byte and decompressing at 620.8 (target under 144,054,338 in all, drt\|lpaq9m's, compressing under 868 and decompressing under 898) |
| 11 | Onto the memory frontier: codec 9 | done, `v1.5`: `words5`, `enwik9` 143,931,048 bytes and 101,172 for the decompressor, 144,032,220 in all, compressing at 813 ns a byte and decompressing at 867, peaking at 1,460.2 MiB; since, the same archive at 650 and 728 (target under 144,054,338 in all and 1,542 MB, drt\|lpaq9m's, compressing under 868 and decompressing under 898) |
| 12 | Readability: codec 9 in a model of its own | done, `v1.6`: no archive changed and nothing slower by Same speed; the decompressor's zip 88,813 bytes, `enwik9` 144,019,861 in all; [how `words5` works](docs/write-up.md#7-how-words5-works) |
| 13 | Any file: codec 10 | open: [the brief](docs/stages/stage-13.md) |

## Layout

| Path | Contents |
|---|---|
| `include/cpress/` | Public API |
| `src/` | Container, codec registry, checksum, file I/O, streaming |
| `src/coder/` | Binary arithmetic coder |
| `src/model/` | The `Predictor` concept, the models and the parts they are built from |
| `src/itch/` | The ITCH 5.0 schema, the order table and market state, and the message model |
| `src/text/` | The word transform of codecs 5 to 10 |
| `src/codec/` | The drivers that run a model over an input: bit by bit, message by message, and segment by segment; what tells text from binary |
| `src/cli/` | The `cpress` tool |
| `tests/` | Component, golden-archive, round-trip, corruption and mutation tests |
| `fuzz/` | The decoder's fuzz target, its seeds, and a replay tool for any compiler |
| `bench/` | The `cpress-bench` runner, the `cpress-columns` splitter, and the scripts for baselines, comparing two builds, and checksums |
| `corpus/` | Benchmark inputs (not tracked) |
| `docs/` | The write-up and its figures, the idea, roadmap, stage briefs and code style |

## Documentation

| Document | Contents |
|---|---|
| [docs/write-up.md](docs/write-up.md) | How cpress works, what each part is worth, and every measurement |
| [docs/idea.md](docs/idea.md) | Why the project exists, how context mixing works, goals and non-goals |
| [docs/roadmap.md](docs/roadmap.md) | Every stage in detail, with exit criteria |
| `docs/stages/stage-N.md`: [1](docs/stages/stage-1.md), [2](docs/stages/stage-2.md), [3](docs/stages/stage-3.md), [4](docs/stages/stage-4.md), [5](docs/stages/stage-5.md), [6](docs/stages/stage-6.md), [7](docs/stages/stage-7.md), [8](docs/stages/stage-8.md), [9](docs/stages/stage-9.md), [10](docs/stages/stage-10.md), [11](docs/stages/stage-11.md), [12](docs/stages/stage-12.md), [13](docs/stages/stage-13.md) | The design record, a brief for each stage: the plan, the alternatives measured and the one chosen, the exit criteria, and every departure from the plan with its reason. Stage 3's sets out the bit-history states and stage 5's the `itch` model, which the code cites |
| [docs/style.md](docs/style.md) | Code style and review checklist |

## Licence

Apache License 2.0; see [LICENSE](LICENSE).
