#!/usr/bin/env python3
"""Same speed, step 1 (docs/style.md): do two builds compile to the same code?

Disassembles object files into one normalised listing per function, and
compares two such dumps. Object files hold each function's final machine
code (the build uses no link-time optimisation), so no special build is
needed.

Normalised: addresses are made relative to the function, symbol names are
demangled, and section offsets of constant data and the numbers of GCC's
constant labels (.LC12) are masked. Everything else
is kept, member offsets and constants above all: a change to a type's
layout shows.

  same_code.py dump msvc OUT obj...   MSVC objects, with dumpbin (Windows)
  same_code.py dump gcc OUT obj...    GCC objects, with objdump (Linux)
  same_code.py compare BEFORE AFTER [--rename OLD=NEW]... [--show N]

compare applies each rename to BEFORE's names, for a type that was renamed
(say ContextMix<7,22,1,1,0,1,1>=Words5Model), and exits 1 if any function
differs or is missing.
"""

import argparse
import difflib
import glob
import os
import re
import subprocess
import sys


def find_msvc_tool(name):
    """The newest MSVC toolset's copy of `name` (dumpbin.exe, undname.exe)."""
    pattern = "C:/Program Files/Microsoft Visual Studio/*/*/VC/Tools/MSVC/*/bin/Hostx64/x64/"
    found = sorted(glob.glob(pattern + name))
    if not found:
        sys.exit(f"same_code.py: {name} not found under {pattern}")
    return found[-1]


# MSVC

MSVC_HEADER = re.compile(r"^(\S+) \((.+)\):$")
MSVC_INSTRUCTION = re.compile(r"^  [0-9A-F]{16}: (.*)$")
MSVC_SYMBOL = re.compile(r"\?[^\s,\[\]]+")


def undecorate(names):
    """Demangled forms of MSVC names, by undname, in batches."""
    undname = find_msvc_tool("undname.exe")
    result = {}
    names = sorted(names)
    batch = 100
    for i in range(0, len(names), batch):
        chunk = names[i:i + batch]
        out = subprocess.run([undname, *chunk], capture_output=True, text=True).stdout
        for mangled, plain in re.findall(r'Undecoration of :- "(.*)"\nis :- "(.*)"', out):
            result[mangled] = plain
    return result


def dump_msvc(objects):
    dumpbin = find_msvc_tool("dumpbin.exe")
    functions = {}
    for path in objects:
        out = subprocess.run([dumpbin, "/nologo", "/disasm:nobytes", path],
                             capture_output=True, text=True, check=True).stdout
        tag = os.path.basename(path)
        current = None
        for line in out.splitlines():
            header = MSVC_HEADER.match(line)
            if header:
                current = functions.setdefault(f"{tag}::{header.group(2)}", [])
                continue
            instruction = MSVC_INSTRUCTION.match(line)
            if instruction and current is not None:
                current.append(" ".join(instruction.group(1).split()))
    names = {s for body in functions.values() for line in body for s in MSVC_SYMBOL.findall(line)}
    plain = undecorate(names)
    for body in functions.values():
        body[:] = [MSVC_SYMBOL.sub(lambda m: plain.get(m.group(0), m.group(0)), line)
                   for line in body]
    return functions


# GCC

GCC_HEADER = re.compile(r"^([0-9a-f]+) <(.+)>:$")
GCC_INSTRUCTION = re.compile(r"^\s*([0-9a-f]+):\t(.*)$")
GCC_RELOCATION = re.compile(r"^\s+[0-9a-f]+: (R_X86_64_\w+)\t(.*)$")
# A target `1250 <f+0x20>`, last on the line once the relocation is off.
GCC_TARGET = re.compile(r"\b[0-9a-f]+ <(.+)>$")
# objdump -w puts an instruction's relocation on its line, after its
# offset in the section: `call 1e <f+0x1e> 1a: R_X86_64_PLT32 g-0x4`.
GCC_INLINE_RELOCATION = re.compile(r"^(.*?) [0-9a-f]+: (R_X86_64_\w+) (.*)$")
SECTION_OFFSET = re.compile(r"^(\.[\w.]+)[+-]0x[0-9a-f]+")
# GCC numbers its constants .LC0, .LC1...: one more or fewer renumbers the
# rest. objdump also names an unrelocated call's target after the nearest
# such label; the relocation beside it names the real one.
CONSTANT_LABEL = re.compile(r"\.LC\d+")


def relocation_text(kind, symbol):
    """A relocation without its section offsets or constant numbers."""
    symbol = CONSTANT_LABEL.sub(".LC", SECTION_OFFSET.sub(r"\1", symbol))
    return f"reloc {kind} {symbol}"


def dump_gcc(objects):
    functions = {}
    for path in objects:
        out = subprocess.run(["objdump", "-d", "-r", "-C", "-w", "--no-show-raw-insn",
                              "-M", "intel", path],
                             capture_output=True, text=True, check=True).stdout
        tag = os.path.basename(path)
        current = None
        name = ""
        for line in out.splitlines():
            header = GCC_HEADER.match(line)
            if header:
                name = header.group(2)
                current = functions.setdefault(f"{tag}::{name}", [])
                continue
            if current is None:
                continue
            relocation = GCC_RELOCATION.match(line)
            if relocation:
                current.append(relocation_text(relocation.group(1), relocation.group(2)))
                continue
            instruction = GCC_INSTRUCTION.match(line)
            if instruction:
                text = " ".join(instruction.group(2).split())
                inline = GCC_INLINE_RELOCATION.match(text)
                relocated = ""
                if inline:
                    text = inline.group(1)
                    relocated = " " + relocation_text(inline.group(2), inline.group(3))

                # A branch target loses its section address; one inside this
                # function becomes `<.+0x20>`. One with a relocation is named
                # from the placeholder address, after whatever lies there,
                # so it becomes `<reloc>`: the relocation names the target.
                def target(m, own=name, relocated=bool(relocated)):
                    label = m.group(1)
                    if label == own or label.startswith(own + "+"):
                        label = "." + label[len(own):]
                    elif relocated:
                        label = "reloc"
                    return f"<{label}>"
                current.append(GCC_TARGET.sub(target, text) + relocated)
    return functions


# Dumps

def write_dump(functions, path):
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        for key in sorted(functions):
            f.write(f"### {key}\n")
            for line in functions[key]:
                f.write(f"{line}\n")


def read_dump(path, renames=()):
    functions = {}
    current = None
    with open(path, encoding="utf-8") as f:
        for line in f:
            for old, new in renames:
                line = line.replace(old, new)
            line = line.rstrip("\n")
            if line.startswith("### "):
                current = functions.setdefault(line[4:], [])
            elif current is not None:
                current.append(line)
    return functions


def compare(before_path, after_path, renames, show):
    before = read_dump(before_path, renames)
    after = read_dump(after_path)
    same = [k for k in before if k in after and before[k] == after[k]]
    differ = [k for k in before if k in after and before[k] != after[k]]
    gone = [k for k in before if k not in after]
    new = [k for k in after if k not in before]
    print(f"identical {len(same)}, different {len(differ)}, "
          f"only before {len(gone)}, only after {len(new)}")
    for title, keys in (("different", differ), ("only before", gone), ("only after", new)):
        for key in keys:
            print(f"{title}: {key}")
    for key in differ[:show]:
        print(f"\n--- {key}")
        diff = difflib.unified_diff(before[key], after[key], lineterm="", n=2)
        for line in list(diff)[2:60]:
            print(line)
    return 0 if not (differ or gone or new) else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest="command", required=True)
    d = sub.add_parser("dump")
    d.add_argument("compiler", choices=["msvc", "gcc"])
    d.add_argument("out")
    d.add_argument("objects", nargs="+")
    c = sub.add_parser("compare")
    c.add_argument("before")
    c.add_argument("after")
    c.add_argument("--rename", action="append", default=[], metavar="OLD=NEW")
    c.add_argument("--show", type=int, default=3, metavar="N",
                   help="print the diff of the first N differing functions")
    args = parser.parse_args()

    if args.command == "dump":
        functions = (dump_msvc if args.compiler == "msvc" else dump_gcc)(args.objects)
        write_dump(functions, args.out)
        print(f"{len(functions)} functions, {sum(map(len, functions.values()))} lines")
        return 0
    renames = [tuple(r.split("=", 1)) for r in args.rename]
    return compare(args.before, args.after, renames, args.show)


if __name__ == "__main__":
    sys.exit(main())
