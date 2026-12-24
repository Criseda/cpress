#!/usr/bin/env bash
# The source of the decompressor sent to the Large Text Compression
# Benchmark, which counts its zipped source: the files a CPRESS_LTCB_BUILD
# build compiles and includes, as the compiler lists them, and BUILD.txt.
#
#   bench/ltcb_source.sh <version> <out-dir>
#
# Then, to zip it as the benchmark's entry was:
#   cd <out-dir> && 7z a -tzip -mx9 -mfb=258 -mpass=15 ../cpress-src.zip .
# Needs GCC or Clang (CXX, default g++) for the include list.
set -euo pipefail

if [ $# -ne 2 ]; then
  echo "usage: $0 <version> <out-dir>" >&2
  exit 2
fi
version=$1
out=$2
cd "$(dirname "$0")/.."

sources=(src/*.cpp src/codec/*.cpp src/text/*.cpp src/cli/main.cpp)
flags=(-std=c++20 -DCPRESS_LTCB_BUILD -Iinclude -Isrc)

# Every project file the build reads: the sources, and the headers -MM
# lists for them (it leaves out the standard library's).
files=$("${CXX:-g++}" "${flags[@]}" -MM "${sources[@]}" |
  tr ' \\' '\n\n' | grep -E '^(include|src)/' | sort -u)

rm -rf "$out"
mkdir -p "$out"
for file in $files; do
  mkdir -p "$out/$(dirname "$file")"
  cp "$file" "$out/$file"
done

cat > "$out/BUILD.txt" <<BUILD
cpress $version, the decompressor for the Large Text Compression Benchmark.
Source: https://github.com/Criseda/cpress (Apache-2.0). This is the source
of codec 10, which enwik9's archive uses; the repository has the others.

Build, from this folder, with GCC or Clang:
  g++ -std=c++20 -O2 -DNDEBUG -DCPRESS_LTCB_BUILD -DCPRESS_VERSION="\"$version\"" -Iinclude -Isrc src/*.cpp src/codec/*.cpp src/text/*.cpp src/cli/main.cpp -o cpress
or with MSVC:
  cl /std:c++20 /O2 /EHsc /DNDEBUG /DCPRESS_LTCB_BUILD /DCPRESS_VERSION="\"$version\"" /Iinclude /Isrc src\\*.cpp src\\codec\\*.cpp src\\text\\*.cpp src\\cli\\main.cpp advapi32.lib /Fe:cpress.exe

Decompress:
  cpress d enwik9.cpz enwik9
BUILD

echo "$(echo "$files" | wc -l) files in $out"
