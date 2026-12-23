

<!-- Delete what does not apply. See CLAUDE.md, Definition of done. -->

**Output** (any change to code a codec runs; `docs/checksums.md`):
- [ ] Golden tests pass (`ctest`)
- Checksums run on real data: yes / no. Codecs:
- Every one matched: yes / no

**Speed** (any change to code that runs while coding; Same speed in `docs/style.md`):
- Machine code: identical under MSVC / GCC / both / neither
- Where not identical, `bench/compare.py`'s lines (codec, direction, change, verdict), for each compiler:
- Over 1% slower (codec 9 under either compiler blocks; a frozen codec over 3% under MSVC blocks; identical code is placement; the rest recorded):
