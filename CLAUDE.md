# cpress

A lossless compressor built on context mixing, written from scratch in C++20.
The quality of the code matters as much as the compression ratio.

Code has to be human readable. Must be correct,
clear, fast. A C++20 senior engineer should enjoy reading it: small
functions, honest names, invariants stated and checked, nothing clever
without a reason. Code that works but is hard to follow is not done.

Read `docs/style.md` before writing or reviewing any code, and, while a
stage is open, its brief before implementing anything. Both are binding.
Stage 13 is open: `docs/stages/stage-13.md`.

| Document | Contents |
|---|---|
| `README.md` | The quote, headline results, build, usage, archive format, roadmap summary |
| `docs/write-up.md` | How cpress works, what each part is worth, every measurement |
| `docs/idea.md` | Why the project exists; goals and non-goals |
| `docs/roadmap.md` | Every stage, with exit criteria |
| `docs/stages/stage-N.md` | The brief for stage N |
| `docs/style.md` | Code style and review checklist |

## Where things stand

Stages 0 to 12 are done, and 1 to 12 are tagged (`v0.1` to `v0.5`, then
`v1.0` to `v1.6`); codecs 1 to 9 are frozen. Codec 9's model is
`src/model/words5_model.hpp`; the older ones are in `src/model/frozen/`.
Update this line, the README roadmap, `docs/roadmap.md` and the version in
`CMakeLists.txt` when a stage is tagged.
Stage targets are sizes on `corpus/enwik8` (100 MB), stage 5's on an ITCH
day file (8.25 GB) and stages 7 to 11's on `enwik9` (1 GB); see
`corpus/README.md`.

## Commands

```
cmake -S . -B build -DCPRESS_WERROR=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
build/Release/cpress-bench corpus/enwik8        # build/cpress-bench off Windows
```

- `python bench/compare.py` says whether the working tree is slower than
  `origin/main`; `--codec`, `--base` and `--limit` choose what is compared.
- `python bench/checksums.py` checks every codec's output on real data.
- `-DCPRESS_SANITIZE=ON` adds ASan and UBSan (GCC and Clang only).
- `-DCPRESS_FUZZ=ON` builds `cpress-fuzz`, the decoder under libFuzzer
  (Clang only, so CI only here); `cpress-fuzz-replay <file>` reproduces
  what it finds with any compiler.
- On Windows, clang-format and clang-tidy ship with Visual Studio under
  `VC/Tools/Llvm/x64/bin/`.
- MSBuild fails if the build path exceeds 260 characters; keep paths short.

## Hard rules

1. Compressor and decompressor share one predictor. Never duplicate model
   logic between the two directions. (A frozen codec keeping frozen code of
   its own is not this; see Format stability in `docs/style.md`.)
2. No floating point in model or coder code. Decoding must be bit-identical
   across compilers and platforms.
3. The per-bit loop does not allocate, throw, or make virtual calls.
4. Everything read from an archive is untrusted input.
5. Once a stage is tagged, its codec ids and their output are permanent.
   Changed predictions after that mean a new codec id. The output is
   frozen, not the code: code may be refactored while every codec's output
   is unchanged, shown by the golden tests and by the checksums on real
   data in `docs/checksums.md`. The golden archives are small and do not
   reach the large tables; passing them alone proves little.
6. Standard library only. No new dependencies.

## Benchmarking

- **Is it slower?** Run `bench/compare.py`, under Windows for MSVC and under
  WSL for GCC. The machine may be in use: do not wait for a quiet one, and
  do not time builds by hand. `UNDECIDED` and `SKIPPED` are not passes.
- **Did the output change?** Run `bench/checksums.py`, also on a machine in
  use.
- **How fast is it?** Only for numbers that will be published, once a stage:
  ask the user for a quiet machine, then `cpress-bench --cpu 2 --repeat 3`.
- **Do not run the machine out of memory.** `words` to `words4` take 4 to
  5.4 GB each, in pages Windows cannot swap out. The scripts run one at a
  time and check that a run fits, so never start two, never run
  `cpress-bench` beside one, and never benchmark in Windows and WSL at once.
- Both can take over ten minutes with every codec: run them in the
  background and read the output when they end.

## Definition of done for a change

- Builds with no warnings on MSVC and GCC or Clang.
- `ctest` passes; new components have their own tests.
- Formatted with clang-format.
- Reads cleanly from top to bottom, and every comment is true of the code as
  it now stands. Run the review checklist in `docs/style.md`.
- If it claims a size or speed result, the `cpress-bench` numbers are in the
  commit message. A change to code that runs while coding (the model,
  coder, codec loops, word transform) that claims no speed change shows
  that too: the same machine code, or the numbers. Measure what the claim needs and no
  more: sizes once per change to the predictions, baselines once per file
  and tool version, differences in speed with `bench/compare.py`. See
  Measurement in `docs/style.md`.
- README and `cpress.hpp` updated if the format or roadmap changed.
- The pull request's Output and Speed lines (its template) filled in, so
  a skipped checksum run or timing is visible.

## Working style

- A pull request lands as a few commits, ideally one. Do not split work into
  many small commits.
- Do not start the next roadmap stage or change the archive format unless
  asked.
- Restructuring for readability is welcome, and is part of finishing a
  stage: if a change leaves a file harder to read as a whole, fix the
  structure rather than add one more flag or branch. A restructuring
  changes no archive (golden tests and `docs/checksums.md`) and slows
  nothing (Same speed in `docs/style.md`). A new codec starts as a copy
  of the newest model, never as a flag in it (Format stability in
  `docs/style.md`). Say what you plan to restructure before doing it.
- When a design choice has a real trade-off, state it and the recommendation
  before writing code.
- If a brief turns out to be wrong, amend it in the same commit as the code
  that departs from it, and say why.
