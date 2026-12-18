# Stage 12 brief: readability, codec 9 on its own

Stages 7 to 11 each added a codec by adding a flag to one shared model.
Every step was sound, and the result is hard to read: to follow codec 9 a
reader has to work out which of the model's branches are live, and step
over codecs 3 and 5 to 8 on the way. The file tells the story of how the
model grew, not how the current one works.

This stage changes no archive and slows nothing. It restructures the code
so that the newest model reads on its own, and it is the first stage run
under the rules step 0 added (CLAUDE.md, Working style; `docs/style.md`,
Same speed and Format stability).

**Exit sentence:** a reader follows codec 9 from top to bottom without
knowing that codecs 3 to 8 exist.

**Exit numbers:**

- Every archive byte for byte as on `main` at the start of the stage.
- Every codec as fast as on `main`, each way, by Same speed in
  `docs/style.md`: codec 9 the same machine code or within 1% under MSVC
  and GCC; a frozen codec within 3% under MSVC, its GCC results recorded.
  (Until 12d the rule held every codec to 1% under both; 12d's F2 changed
  it, see 12d.)
- The decompressor the Large Text Compression Benchmark counts no larger
  than 88,865 bytes zipped; expected smaller.

## What is known

Measured on `main` at `6cf50f7`, 6 December 2026.

**`src/model/mix9.hpp`, 875 lines,** is the model of codecs 3 and 5 to 9:
one class, `ContextMix`, with seven template parameters (`Orders`,
`MaxLevel`, `Shortcuts`, `Classes`, `SkippedOrder`, `Layered`, `Runs`) and
about 40 places where a flag switches code (`if constexpr`, `requires`,
and flag-dependent constants). `predict()` alone is shaped by three flags.

**The names do not match.** The aliases are `Mix9`, `Mix10`, `Mix10Flag`,
`Mix11`, `Mix12` and `Mix13`; the codecs are `mix9`, `words`, `words2`,
`words3`, `words4` and `words5`. Codec 9's model is `Mix13`.

**The benchmark's zip** (`CPRESS_TEXT_ONLY`) holds every text codec,
because they share the template: 88,865 bytes at `6cf50f7`, built and
checked by GCC 13.3 and MSVC 19.51. `mix9.hpp` alone zips to 10,433 bytes.
Decoding `enwik9` needs codec 9 only.

**What pins the output.** A golden archive per frozen codec
(`tests/golden_test.cpp`), all at small levels, and these checksums of
large archives:

| File | Codec | Bytes | CRC-32 |
|---|---|---|---|
| `enwik8` | `words` | 18,846,644 | `c9cce0c7` |
| `enwik8` | `words2` | 18,838,765 | `e03abb2b` |
| `enwik8` | `words3` | 18,033,918 | `301972c0` |
| `enwik8` | `words4` | 17,880,631 | `e92ee2d1` |
| `enwik8` | `words5` | 18,239,580 | `d733b096` |
| `enwik9` | `words5` | 143,931,048 | `53196dfa` |

`mix9`'s `enwik8` checksum was not recorded before this stage. Step 0
recorded every codec's, 1 to 9, at `6cf50f7` in `docs/checksums.md`,
which hard rule 5 now points at; the five above matched.

**Smaller slips** against `docs/style.md` (every number with a meaning has
a name):

- `(mixed + refined + (2 * refined_by_previous)) / 4` in `predict()`:
  the blend's weights are unnamed.
- `0x9E3779B1U` in `mix9.hpp`, the 32-bit golden-ratio multiplier, beside
  the named 64-bit `kHashMultiplier` in `context_table.hpp`.

**Other files a stranger finds long:** `run_table.hpp` (690 lines),
`word_transform.cpp` (589), `codecs.cpp` (387, with the registry gated by
`#ifndef` in four places), `bitwise.hpp` (353). Whether they are hard to
read, and not just long, is 12a's to say.

## The choice

| | Approach | For | Against |
|---|---|---|---|
| A | **Freeze the old models as code.** Codec 9 gets a class of its own with no flags; the flagged template moves to `src/model/frozen/` for codecs 3 and 5 to 8, its class body untouched, `Runs` included | Codec 9 reads straight through; the frozen code is never read to learn the design; codecs 3 and 5 to 8 compile from the same class body, so their machine code should not move | The orchestration of predict and update, a few hundred lines, exists twice in the repository |
| B | **Compose the model from parts** chosen per codec (inputs, mixing, refinement) | One copy | Template machinery in place of flags; harder to read, and each policy boundary is a new chance for the compiler to lay code out differently |
| C | **Leave the code, document it better** | No risk | The structure is the problem; comments cannot fix it |

**Recommended: A.** The duplicate is frozen, so it is never edited
twice, and it stays out of the benchmark's zip (12c), so the zip shrinks.
The components it is built from (`RunTable`, `Mixer`,
`Apm`, `MatchModel`, `FlagModel`, the byte classes, the word hashing) stay
shared: a fix to one lands once.

## Scope

**12a. Audit and baseline.** Before any code moves:

- Check `docs/checksums.md` against `main`, and add any archive a
  later step needs that it lacks.
- Build the disassembly baseline: the hot paths of every text codec under
  MSVC and GCC, masked as Same speed describes, with the script that makes
  it kept under `bench/` so every later step runs the same comparison.
- Read the repository for structure that is hard to follow, not only
  long, and list each finding here with a proposed fix. The owner picks
  which are in scope; the rest are recorded and left.

### 12a as done

**The disassembly baseline.** `bench/same_code.py` dumps object files
(MSVC by `dumpbin`, GCC by `objdump`) one normalised listing per
function, and compares two dumps, with renames for types that changed
name. The build uses no link-time optimisation, so each object file holds
its functions' final code. Checked both ways before use:

- Two builds of `e7ce226` in different directories: identical, 5,178
  functions under MSVC 19.51 and 388 under GCC 13.3 (GCC inlines more).
- One 4-byte member added to `ContextMix` before `marker_`: 79 functions
  differ under MSVC and 80 under GCC, every text codec's coding loop
  among them. A layout change shows.

The baselines, of `cpress_core` at `e7ce226` built as CMake's Release
(`-O3` under GCC): `msvc-e7ce226.dis` and `gcc-base.dis` beside the
other measurements (`H:/cpress-corpus/stage12`).

**The audit.** Read: every file under `src/` and `include/`, the bench,
the fuzz target and the tests' structure. Found, with the fix proposed
and its risk to speed:

| | Finding | Proposed fix | Hot code | Owner's pick |
|---|---|---|---|---|
| F1 | `mix9.hpp`: one model, seven flags (above) | 12b | changes; same code expected | 12b |
| F2 | `codecs.cpp` does three jobs, the registry, each family's payload framing (level byte; ITCH; word stream) and ITCH's eviction counter, with four `#ifndef` blocks threaded through them. One comment is stale: "Codecs 2 to 8: models with a memory level" (4 and 9 are too) | The registry stays in `codecs.cpp`; the level-byte framing and the word-stream framing each move to a header of their own under `src/codec/`; ITCH's framing and counter to `src/itch/`, built only in the full build, so the registry needs one conditional, around its entries | framing runs once per file; the coding loops are their own functions | **12d** |
| F3 | `order0.hpp` and `mix6.hpp`, codecs 1 and 2's models, sit among the components in `src/model/`, as `mix9.hpp` does | Move both to `src/model/frozen/` as they are, with the frozen header. `src/model/` then holds the components and the newest model only | none; names only | **12d** |
| F4 | `Mixer<kInputs, true>` and `BasicFlagModel<kClasses>`: a bare `bool` says nothing at the call site. A decaying rate is a property of the component, not a codec's history, so it stays an option | A named option, `Rate::Decaying` and `Rate::Fixed`, in place of the `bool` | none; names only | **12d** |
| F5 | `run_table.hpp` opens with four 16-bit-lane helpers, a separate idea, before RunTable | Move them to `src/model/lanes.hpp` with their `static_assert`s | none | left: small gain |
| F6 | `src/codec/` (drivers), `src/coder/` (the arithmetic coder) and `src/codecs.cpp` (the registry): three near-identical names | Rename the directories | none; every include moves | left: the churn is larger than the gain |

Read and left as they are: `bitwise.hpp` (its `if constexpr` asks what
a predictor can do, which is a driver's job), `word_transform.cpp`,
`run_table.hpp` beyond F5 (long because the idea is, not because of its
structure), the ITCH model, the CLI and the bench.

**12b. Codec 9 on its own** (approach A):

```
src/model/word_hash.hpp          the word hashing, out of mix9.hpp; shared
src/model/words5_model.hpp       Words5Model: codec 9's model, no flags
src/model/frozen/context_mix.hpp ContextMix as it was: codecs 3, 5 to 8
```

- **The class body of `ContextMix` does not change, `Runs` and all.**
  Removing `Runs` would remove `run_selections_`, a zero-length
  `std::array` that still takes space (a byte under GCC, an element
  under MSVC), and move every member after it. Their offsets are in the
  instructions, so codecs 3 and 5 to 8 would need timing on both
  compilers, for a tidier file nobody reads. The header says `Runs` is
  unused there and stays so that nothing moves.
- The frozen file arrives in two commits, so review can see the edits:
  first `mix9.hpp` moved as it is (git shows a pure rename), then the
  edits outside the class body, and only these: the header; the word
  hashing replaced by an include of `word_hash.hpp`; the namespace
  `frozen`; the `Mix13` alias removed; the other aliases renamed. None
  can change generated code; the disassembly check confirms it.

- `Words5Model` keeps `Mix13`'s members in the same order, with the same
  types, the same inlining attributes and the same function boundaries,
  so that it compiles to the same code. It reads interface first: what
  it predicts from, `predict()`, `update()`, the lookahead, then sizes and
  data.
- *Amended in 12b:* the same code under MSVC, but not under GCC. GCC
  compiles a class's members where the class is defined and a
  template's at the end of the file, and that order alone moved its
  register allocation in 82 functions of `codecs.cpp`, codec 9's
  `update()` among them and ITCH's too. Made a template of one unused
  parameter, it matched; the owner chose the plain class, timed under
  GCC, over code shaped for the disassembly (Same speed in
  `docs/style.md`). The timings are in the pull request, #51.
- The frozen file opens by saying it is frozen, which codecs it serves,
  that `Runs` is unused there and why it stays, and that
  `words5_model.hpp` is the model to read.
- The aliases take the codecs' names: `frozen::Mix9Model`, `WordsModel`,
  `Words2Model`, `Words3Model`, `Words4Model`.
- `mix9_test.cpp`'s tests of `Mix13` move to a `words5_model_test.cpp`;
  the rest stay with the frozen model.
- The literals above are named, in `Words5Model` only; the frozen model
  keeps them as they were.
- After this stage, codec 10 starts as a copy of `words5_model.hpp`, and
  at its tag `Words5Model` moves to `frozen/` unchanged (Format
  stability in `docs/style.md`).

**12c. The benchmark's build, codec 9 only.** The define that trims the
build keeps codecs 0 and 9 and is renamed for what it is for,
`CPRESS_LTCB_BUILD`: `CPRESS_TEXT_ONLY` would no longer be true, and a
codec's name would change at every new codec. The
zip leaves out `frozen/`, and every header codec 9 does not include. CI
builds it on one compiler so it cannot rot. Measured: the zip's size, a
GCC build from the zip restoring `enwik9` exactly.

*As done:* `bench/ltcb_source.sh <version> <dir>` copies the files the
build reads, as `g++ -MM` lists them (38), and writes `BUILD.txt`; CI's
`ltcb-build` job builds them by its line, with and without the project's
warnings, and round-trips a text. At 1.6 the zip is 88,463 bytes (was
88,865), and its GCC 13.3 build restored `enwik9` exactly. The normal
build's code is unchanged (MSVC and GCC, against 12b). The benchmark's
build, words5 on e30, against main's `CPRESS_TEXT_ONLY` build, both by
`BUILD.txt`'s line, fastest of three: GCC 980.3 / 1004.3 -> 958.0 /
1001.9 ns/B, MSVC 859.4 / 927.9 -> 851.8 / 932.9.

**12d. The findings the owner picked in 12a,** each under the same
rules: same bytes, same speed. The list is fixed when 12a ends. Anything
found later, and any pick not done when the rest of the stage is,
becomes an issue for a later stage; the tag does not wait for it.

*As done:* F3 and F4 compile to the same code as 12c under MSVC and GCC.
F2 departs from its row in one place: the level-byte and word-stream
framing share one header, `codec/levelled.hpp`, not two. The word
codecs' framing needs the level byte's, so both are in the benchmark's
zip, and a second file cost it 718 bytes: 89,293, over the 88,865 limit.
In one header the zip is 88,827 bytes. ITCH's framing and counter are
`itch/itch_codec.cpp`, built only in the full build. The row's one
conditional is three, found in review after 12e: the full build's
includes, its codecs' names and the registry's entries. The names are
template arguments (`const std::string_view&`), so they are constants
declared before the registry's array, which cannot hold a declaration.
F2 changes code:
under MSVC codecs 2 and 4's coding loops, which share an object file
with less in it now; under GCC every codec's, inlined differently, as in
12b.

F2's timing against 12c (`e9a6cfa`), ns/B compress / decompress,
fastest of three, or of five where three was over 1%:

| Codec | Compiler | 12c | F2 | |
|---|---|---|---|---|
| `order0` | GCC | 27.5 / 29.4 | 24.6 / 30.0 | -10.5% / +2.0% (5) |
| `mix6` | MSVC | 316.2 / 345.3 | 314.7 / 341.6 | -0.5% / -1.1% (5) |
| `mix6` | GCC | 361.4 / 366.0 | 353.8 / 352.5 | -2.1% / -3.7% |
| `mix9` | GCC | 402.1 / 503.4 | 405.7 / 502.9 | +0.9% / -0.1% |
| `itch` | MSVC | 128.9 / 148.6 | 123.2 / 142.8 | -4.4% / -3.9% |
| `itch` | GCC | 117.8 / 132.4 | 125.0 / 132.3 | **+6.1%** / -0.1% (5) |
| `words` | GCC | 373.0 / 463.6 | 366.6 / 454.1 | -1.7% / -2.0% |
| `words2` | GCC | 339.8 / 449.3 | 338.7 / 442.7 | -0.3% / -1.5% (5) |
| `words3` | GCC | 389.0 / 495.8 | 384.1 / 509.8 | -1.3% / +2.8% (5) |
| `words4` | GCC | 623.5 / 782.5 | 637.0 / 782.5 | +2.2% / 0.0% (5) |
| `words5` | GCC | 771.9 / 818.3 | 751.1 / 811.7 | -2.7% / -0.8% |

Under the rule then in force every GCC line over 1% was slower, and the
owner chose to change the rule rather than take a second exception
after 12b's `words3`: Same speed now has two tiers (`docs/style.md`).
Codec 9 is faster under GCC, and no frozen codec is slower under MSVC,
so F2 lands. Recorded, not blocking: GCC `itch` +6.1% compress,
`order0` +2.0% and `words3` +2.8% decompress, `words4` +2.2% compress.

ITCH's +6.1% has a known cause. `-fopt-info-inline` on both builds: in
12c, ITCH shared `codecs.cpp` with every text model, and GCC's limit on
how far inlining may grow a translation unit ran out on the text models
first, so ITCH's helpers were inlined at some call sites only
(`code_signed` at 4 of 14, `FieldCoder::byte` at 3 of 8, `code_bytes` at
4 of 16). Alone in `itch_codec.cpp` they are inlined nearly everywhere,
and `OrderTable::add`, `Apm::refine` and the coder's `encode` with them.
Compression is slower; decompression is not. Attributes cannot bring 12c's code
back: `[[gnu::noinline]]` holds for every call of a function, and 12c's
code depended on per-call choices. One attempt, on `OrderTable::add` and
`MessageModel`'s constructor, left 17 of the object's functions as in
12c where F2 had 16, and every hot one different. Keeping ITCH in `codecs.cpp` was not taken: it
would keep an accident of the shared budget alive, which the next change
to that file would undo.

**12e. The write-up: "How `words5` works".** One section describing codec
9 as it is, part by part, in the order the code runs, with each part's
worth taken from the appendix. The model's comments name its headings
where the reason takes more than a line or two. Sections 1 to 6 keep
telling the story of how it was built.

*As done:* section 7 of the write-up, "How `words5` works": once a file,
a byte, a nibble and a bit, each part with its worth from the appendix
and the stage briefs, and the code's names for it. Sections 7 to 9 are
now 8 to 10, every link to them changed. `words5_model.hpp` names the
section, and its paragraph on lookahead shrank to the heading "Ahead of
time: hints", which says it at length; the benchmark's zip is 88,822
bytes.

**After 12e: the fresh-reader test and a review.** The test ran on 7
December: a new session given `words5_model.hpp` and its 17 headers. Its
answer named no other codec and got nothing wrong against "How `words5`
works". Two of its doubts were the header's: the second mixer's weights
are chosen by a hash of the last two bytes, not the bytes; and the first
layer skips a bit by the final mix's error, not its own. A review then
found:
- `table_slot_bits()` said the order 2 cap changes no prediction
  (`context_mix_test.cpp`). The test checks the frozen model's table
  without runs; codec 9's cap at 2^19 costs 29 bytes on `enwik8`
  against 2^22 (stage 11). The comment now says so, here and in the
  frozen model.
- The second APM's context was computed in `predict()` and again in
  `next_previous_byte_context()`; one helper,
  `previous_byte_context()`, now gives both.
- F2's one conditional is three; see 12d.
- Same speed could block codec 9 on placement alone, with nothing to
  rework. It now has a placement clause (`docs/style.md`).

The helper leaves MSVC's codec code identical; under GCC the hint in
`update()` lays out its two branches the other way. `words5` under GCC
on `e30` against `ac9aa5c`: 813.3 / 896.8 to 835.9 / 912.0 ns/B in the
fastest of three, on a machine that was not quiet; 831.1 / 895.7 to
823.0 / 900.8 (-1.0% / +0.6%) in the fastest of five. Same bytes:
`enwik8` `d733b096`. The zip is 88,819 bytes.

**Closing, 8 December.** clang-tidy found two things, both stage 12's:
`Rate` is now `std::uint8_t`, and `word_hash.hpp` opens one namespace,
not two. Then the closing timing on a quiet machine, every codec, the
stage's end (`stage-12-close`) against `6cf50f7`, `e30` (`itch`: the
100,000-message slice), ns/B compress / decompress, fastest of three,
or of five (5) where three was over 1%:

| Codec | MSVC: `6cf50f7` | stage 12 | | GCC: `6cf50f7` | stage 12 | |
|---|---|---|---|---|---|---|
| `order0` | 31.4 / 42.6 | 31.5 / 42.4 | +0.5% / -0.5% | 26.5 / 30.7 | 25.3 / 31.4 | -4.3% / +2.3% (5) |
| `mix6` | 310.4 / 332.5 | 303.1 / 328.8 | -2.3% / -1.1% | 352.9 / 353.3 | 353.3 / 353.9 | +0.1% / +0.2% |
| `mix9` | 397.4 / 494.1 | 400.1 / 498.4 | +0.7% / +0.9% (5) | 397.1 / 517.0 | 397.4 / 513.4 | +0.1% / -0.7% (5) |
| `itch` | 120.2 / 139.8 | 119.1 / 137.4 | -0.8% / -1.7% | 115.3 / 129.8 | 122.4 / 133.5 | **+6.1%** / +2.9% (5) |
| `words` | 345.8 / 421.2 | 337.5 / 418.4 | -2.4% / -0.7% | 362.1 / 454.1 | 361.6 / 450.2 | -0.1% / -0.9% |
| `words2` | 316.2 / 395.9 | 318.8 / 398.8 | +0.8% / +0.7% | 339.3 / 442.9 | 343.0 / 448.0 | +1.1% / +1.2% (5) |
| `words3` | 344.3 / 418.0 | 341.9 / 419.3 | -0.7% / +0.3% | 381.8 / 498.0 | 385.5 / 491.2 | +1.0% / -1.4% |
| `words4` | 565.0 / 665.0 | 559.3 / 654.0 | -1.0% / -1.6% | 614.7 / 778.7 | 632.8 / 788.7 | +3.0% / +1.3% (5) |
| `words5` | 809.4 / 881.9 | 809.5 / 873.6 | +0.0% / -0.9% | 747.0 / 808.2 | 732.0 / 813.4 | -2.0% / +0.6% |

Codec 9 is within 1% under both compilers, and no frozen codec is more
than 1% slower under MSVC: the stage meets Same speed. Recorded, not
blocking, under GCC: `itch` +6.1% compressing, F2's, with its cause
(12d), and +2.9% decompressing, which was -0.1% at F2 and has no
measured cause; `order0` +2.3% decompressing; `words2` +1.1% / +1.2%;
`words4` +3.0% / +1.3%. Every archive was the same both sides.

The rest of the close:
- Checksums: `enwik8` with every text codec and `itch-30m` with `itch`,
  from the MSVC build, all as `docs/checksums.md`.
- `enwik9` with `words5`, MSVC: 143,931,048 bytes, `53196dfa`, 650.2 ns
  a byte compressing and 728.2 decompressing, 1,460.2 MiB at peak (685
  and 754 before, at `cdbed13`; the README's).
- The benchmark's zip: 88,813 bytes, 52 under 88,865; with `enwik9`,
  144,019,861. A GCC build of the unzipped source restored `enwik9`
  exactly from the MSVC build's archive.

Out of scope:

- Any change to any archive, and any new codec.
- Speed work: this stage takes no speed-up it finds, but records it as an
  issue. A restructuring that happens to be faster is welcome and is
  reported.
- The archive format and the public API.
- Sending anything to the benchmark. That is the owner's.

## Verification

Every pull request of the stage, before review:

1. **Bytes.** `ctest` (the golden archives); `enwik8` with every text
   codec against `docs/checksums.md`; `enwik9` with `words5` at the last pull
   request of 12b and of the stage.
2. **Speed,** by Same speed in `docs/style.md`: the disassembly against
   12a's baseline under MSVC and GCC; for each codec and compiler where
   it differs, a quiet-machine timing, within Same speed's limits or
   reworked. callgrind
   may reject a change early, never accept one.
3. **The usual:** no warnings on MSVC and GCC or Clang, clang-format, CI
   green, clang-tidy at the end of the stage.

The stage closes with a quiet-machine timing of every text codec against
`6cf50f7`, even if every pull request showed identical code: identical
code can still sit at a different alignment. A codec whose code is
identical and slower is slower by placement, recorded, not blocking
(Same speed). It also gives the README its
`enwik9` speeds and the benchmark email its times.

## Files

```
docs/stages/stage-12.md          this brief
docs/checksums.md                the output baseline (step 0)
src/model/word_hash.hpp          new; from mix9.hpp
src/model/words5_model.hpp       new; codec 9's model
src/model/frozen/context_mix.hpp mix9.hpp moved; class body unchanged
src/model/mix9.hpp               removed
src/codecs.cpp                   codec 9 on Words5Model; the renamed define
src/codec/levelled.hpp           new (F2): level-byte and word-stream framing
src/itch/itch_codec.{hpp,cpp}    new (F2): ITCH's framing and counter
src/model/frozen/order0.hpp      moved (F3); mix6.hpp likewise
tests/words5_model_test.cpp      new; from mix9_test.cpp
bench/                           the disassembly comparison; the
                                 benchmark's source (ltcb_source.sh)
docs/write-up.md                 "How words5 works"
.github/workflows/ci.yml         the benchmark's build
```

## Exit criteria

- [x] 12a: baseline recorded; audit findings listed here, the owner's
      picks marked: F2, F3 and F4 (6 December).
- [x] 12b: codec 9 on `Words5Model`; the old model frozen as code; every
      archive unchanged; the same speed shown for every text codec, but
      one: `words3` under GCC, 2.0% / 1.2% slower in the fastest of
      five, its decode code unchanged. The owner accepted it (#51).
- [x] 12c: the benchmark's build holds codec 9 only, built in CI; its zip
      no larger than 88,865 bytes, size recorded; `enwik9` restored
      exactly from a GCC build of it.
- [x] 12d: the picked findings done: F2, F3 and F4. F2's GCC results
      over 1% recorded under the two-tier Same speed, which 12d brought
      in (GCC `itch` +6.1% compress, with its cause).
- [x] 12e: "How `words5` works" in the write-up, linked from the code.
- [x] The exit sentence, by the fresh-reader test: a new session is
      given `words5_model.hpp` and the headers it includes, nothing
      else, and asked how codec 9 predicts a bit and learns from it.
      The stage is not done if its answer names another codec or gets
      anything wrong against "How `words5` works". The owner reads the
      file too.
      Run 7 December: passed (after 12e). The owner read the file on
      18 December.
- [x] A quiet-machine timing of every text codec against `6cf50f7`,
      MSVC and GCC, each way, within Same speed's limits (codec 9 1%
      under both; frozen codecs 3% under MSVC, GCC recorded; placement
      recorded). Never skipped, whatever the disassembly showed.
      Done 8 December (Closing, above).
- [ ] README, roadmap, CLAUDE.md and `CMakeLists.txt` updated (done);
      tag `v1.6`.
