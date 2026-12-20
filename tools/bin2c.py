#!/usr/bin/env python3
"""bin2c.py <name> <in.bin> <out.c> - a file as a C array `name` and its length `name_len`."""
import sys

name, src, dst = sys.argv[1:4]
data = open(src, "rb").read()
with open(dst, "w") as f:
    f.write(f"/* made by tools/bin2c.py from {src} - do not edit */\n")
    f.write(f"const unsigned char {name}[] = {{\n")
    for i in range(0, len(data), 16):
        f.write("    " + ", ".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",\n")
    f.write(f"}};\nconst unsigned {name}_len = {len(data)};\n")
