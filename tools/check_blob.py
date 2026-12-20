#!/usr/bin/env python3
"""check_blob.py - the rules a piece of injected code must keep, checked on its linked ELF.

  check_blob.py stub <stub.elf> <stub.bin> <max bytes> [placeholder]
      no data, no relocations, nothing addressed through the instruction pointer, the placeholder exactly once
  check_blob.py core <core.elf> <core.bin>
      only relative relocations, a sane head
  check_blob.py cut <whole.bin> <core.img>
      cut the flat copy of the core ELF at the end of the image (its head says where)
  check_blob.py room <core.h> <first define> <end define> <align> <table define> <a.ngs> ...
      the shaders' code, placed one after the other on <align> bytes as the core places it, fits the room between the
      two offsets of core.h, and no shader's table is longer than the table step there

The first two need llvm-readelf and llvm-objdump on PATH.
"""
import re
import struct
import subprocess
import sys

PLACEHOLDER = struct.pack("<Q", 0x5A5A474E31465A5A)
CORE_MAGIC = 0x3145524F43474E35


def run(*cmd):
    return subprocess.run(cmd, check=True, capture_output=True, text=True).stdout


def sections(elf):
    out = {}
    for line in run("llvm-readelf", "-S", "-W", elf).splitlines():
        parts = line.replace("[", " ").replace("]", " ").split()
        if len(parts) >= 6 and parts[0].isdigit() and parts[1].startswith("."):
            out[parts[1]] = int(parts[5], 16)
    return out


def direct_call(line):
    """True for a disassembly line (llvm-objdump -d --no-show-raw-insn: address, tab, mnemonic, tab, operands) that
    calls a fixed place, not through a register or memory. The mnemonic is the field before the operands: the test
    used to look at the last field, the operands, and so never saw a call that has any."""
    parts = line.split("\t")
    if len(parts) < 2:
        return False
    return parts[1].strip().startswith("call") and "*" not in "\t".join(parts[2:])


def stub(elf, binary, limit, placeholder=PLACEHOLDER):
    sec = sections(elf)
    if sec.get(".data", 0):
        sys.exit(f"{elf}: the stub has {sec['.data']} bytes of data; its code pages cannot be read")
    if any(name.startswith(".rela") and size for name, size in sec.items()):
        sys.exit(f"{elf}: the stub has relocations")
    asm = run("llvm-objdump", "-d", "--no-show-raw-insn", elf)
    for line in asm.splitlines():
        if "(%rip)" in line:
            sys.exit(f"{elf}: the stub addresses something through the instruction pointer:\n  {line.strip()}")
        if direct_call(line):
            sys.exit(f"{elf}: the stub calls a function directly (compiler helper?):\n  {line.strip()}")
    data = open(binary, "rb").read()
    if len(data) > int(limit, 0):
        sys.exit(f"{binary}: {len(data)} bytes, more than the {limit} allowed")
    if data.count(placeholder) != 1:
        sys.exit(f"{binary}: the placeholder is there {data.count(placeholder)} times, not once")
    print(f"check_blob: stub ok, {len(data)} bytes")


def core(elf, binary):
    for line in run("llvm-readelf", "-r", "-W", elf).splitlines():
        if "R_X86_64_" in line and "R_X86_64_RELATIVE" not in line:
            sys.exit(f"{elf}: the core has a relocation that is not relative (an import?):\n  {line.strip()}")
    data = open(binary, "rb").read()
    magic, entry, image, memory = struct.unpack_from("<4Q", data)
    if magic != CORE_MAGIC or image != len(data) or memory < image or not 32 <= entry < image:
        sys.exit(f"{binary}: bad head: magic {magic:#x} entry {entry:#x} image {image:#x} file {len(data):#x} memory {memory:#x}")
    print(f"check_blob: core ok, file {len(data)} bytes, memory {memory} bytes, entry {entry:#x}")


def cut(whole, out):
    data = open(whole, "rb").read()
    magic, _, image, _ = struct.unpack_from("<4Q", data)
    if magic != CORE_MAGIC or not 32 < image <= len(data):
        sys.exit(f"{whole}: bad head")
    open(out, "wb").write(data[:image])


def define(header, name):
    m = re.search(r"^#define\s+%s\s+(0x[0-9a-fA-F]+|\d+)u?\b" % re.escape(name), open(header).read(), re.M)
    if not m:
        sys.exit(f"{header}: no #define {name} with a plain number")
    return int(m.group(1), 0)


def room(header, first, end, align, table, files):
    limit, step, align = define(header, end) - define(header, first), define(header, table), int(align, 0)
    at = longest = 0
    for path in files:
        head = open(path, "rb").read(64)
        if len(head) < 64 or struct.unpack_from("<I", head)[0] != 0x3153474E:
            sys.exit(f"{path}: no shader file (common/ng_shader_file.h)")
        code_bytes, table_bytes = struct.unpack_from("<I", head, 8)[0], struct.unpack_from("<I", head, 48)[0]
        if table_bytes > step:
            sys.exit(f"{path}: its table is {table_bytes} bytes, more than {table} ({step})")
        longest = max(longest, table_bytes)
        at += (code_bytes + align - 1) & ~(align - 1)
    if at > limit:
        sys.exit(f"{len(files)} shaders take {at:#x} bytes of code, more than {end} - {first} ({limit:#x}): {header}")
    print(f"check_blob: room ok, {len(files)} shaders, code {at:#x} of {limit:#x} bytes, longest table {longest} of {step}")


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "cut":
        cut(sys.argv[2], sys.argv[3])
    elif len(sys.argv) >= 8 and sys.argv[1] == "room":
        room(sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5], sys.argv[6], sys.argv[7:])
    elif len(sys.argv) >= 5 and sys.argv[1] == "stub":
        stub(sys.argv[2], sys.argv[3], sys.argv[4],
             struct.pack("<Q", int(sys.argv[5], 0)) if len(sys.argv) > 5 else PLACEHOLDER)
    elif len(sys.argv) >= 4 and sys.argv[1] == "core":
        core(sys.argv[2], sys.argv[3])
    else:
        sys.exit(__doc__)
