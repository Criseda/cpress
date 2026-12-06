

<!-- Delete what does not apply. See CLAUDE.md, Definition of done. -->

**Output** (any change to code a codec runs; `docs/checksums.md`):
- [ ] Golden tests pass (`ctest`)
- Checksums run on real data: yes / no. Codecs:
- Every one matched: yes / no

**Speed** (any change to code that runs while coding; Same speed in `docs/style.md`):
- Machine code: identical under MSVC / GCC / both / neither
- Where not identical, timings (codec, compiler, before -> after ns/B):
