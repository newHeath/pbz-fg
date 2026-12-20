#!/usr/bin/env python3
# gen_stock.py - bytes read from the running game, for the game patch table (games/gta6/patches_gen.c).
# SPDX-License-Identifier: GPL-3.0-or-later
#
# A reading file has one line per place: "<hex offset> <hex bytes>", offsets as NG's (from the game's base), read
# from the game as it ships (before NG or any patch tool wrote to it). '#' starts a comment.
#
#   gen_stock.py sites <patches_gen.c>
#       every line of the table: "offset length patch" - what to read to check the whole table
#   gen_stock.py check <readings.txt> <patches_gen.c>
#       each patch: its places hold the shipped bytes / the patch's bytes / something else (then the table is wrong
#       for this copy, or another tool wrote there); exit 1 when any place holds something else
#   gen_stock.py fill <readings.txt> <patch_sites.txt> <patch_stock.txt>
#       the places tools/patch_sites.txt lists (shipped bytes not known) get their bytes from the readings, into
#       games/gta6/patch_stock.txt; then `make gen-patches SWORD_DIR=<ps5-mvfg tree>` makes the table again with them
import re
import sys


def readings(path):
    out = {}
    for raw in open(path, encoding="utf-8"):
        raw = raw.split("#", 1)[0].strip()
        if not raw:
            continue
        off, hx = raw.split()[:2]
        out[int(off, 16)] = bytes.fromhex(hx)
    return out


def table(path):
    text = open(path, encoding="utf-8").read()
    arrays = {m.group(1): bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", m.group(2)))
              for m in re.finditer(r"static const uint8_t (b\d+)\[\] = \{([^}]*)\};", text)}
    lists = {}
    for m in re.finditer(r"static const struct ng_patch_line (l\d+)\[\] = \{(.*?)\n\};", text, re.S):
        lists[m.group(1)] = [(int(a, 16), int(n), arrays[w], arrays[b])
                             for a, n, w, b in re.findall(r"\{(0x[0-9a-fA-F]+), (\d+), (b\d+), (b\d+)\}", m.group(2))]
    patches = []
    for m in re.finditer(r'\{"([^"]+)", "(?:[^"\\]|\\.)*", "(?:[^"\\]|\\.)*", \d+, (\d+), \d+, (l\d+)\}', text):
        patches.append((m.group(1), int(m.group(2)), lists[m.group(3)]))
    if not patches:
        sys.exit(f"{path}: no patch table found")
    return patches


def main():
    a = sys.argv[1:]
    if a[:1] == ["sites"] and len(a) == 2:
        for pid, _, lines in table(a[1]):
            for at, n, _, _ in lines:
                print(f"{at:#x} {n} {pid}")
        return
    if a[:1] == ["check"] and len(a) == 3:
        got, bad = readings(a[1]), 0
        for pid, known, lines in table(a[2]):
            states = []
            for at, n, was, now in lines:
                r = got.get(at)
                if r is None or len(r) < n:
                    states.append("not read")
                elif r[:n] == was and known:
                    states.append("shipped")
                elif r[:n] == now:
                    states.append("patched")
                else:
                    states.append(f"OTHER at {at:#x}: {r[:n].hex()[:32]}")
                    bad += 1
            print(f"{pid}: " + (states[0] if len(set(states)) == 1 else ", ".join(states)))
        sys.exit(1 if bad else 0)
    if a[:1] == ["fill"] and len(a) == 4:
        got = readings(a[1])
        want = []
        for raw in open(a[2], encoding="utf-8"):
            raw = raw.split("#", 1)[0].strip()
            if raw:
                off, n, pid = raw.split()[:3]
                want.append((int(off, 16), int(n), pid))
        have = {}
        try:
            have = readings(a[3])
        except FileNotFoundError:
            pass
        missing = 0
        for off, n, pid in want:
            r = got.get(off)
            if r is None or len(r) < n:
                print(f"{off:#x} {n} {pid}: not in the readings")
                missing += 1
                continue
            have[off] = r[:n]
        with open(a[3], "w", encoding="utf-8", newline="\n") as f:
            f.write("# shipped bytes read from the running game (tools/gen_stock.py fill): offset hexbytes\n")
            for off in sorted(have):
                f.write(f"{off:#x} {have[off].hex()}\n")
        print(f"{a[3]}: {len(have)} places; {missing} still missing")
        sys.exit(1 if missing else 0)
    sys.exit("usage: gen_stock.py sites <patches_gen.c> | check <readings> <patches_gen.c> | fill <readings> <patch_sites.txt> <patch_stock.txt>")


if __name__ == "__main__":
    main()
