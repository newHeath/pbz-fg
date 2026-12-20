#!/usr/bin/env python3
# gen_vipatch.py - games/gta6/patches_vipatch.c: VI-Patch's game patches as NG's optional built-in patches, so no
# byte is copied by hand. SPDX-License-Identifier: GPL-3.0-or-later
#
#   gen_vipatch.py <VI-Patch src dir> <patches_gen.c> <dump dir> <out.c>
#
# DERIVED FROM VI-Patch by ZiZc3 and the authors its XML names per patch (public on GitHub, no licence file): the
# entries of its src/PPSA38500.xml (names, authors, the patch bytes) with the bytes the game ships taken from its
# src/patches.h (made by VI-Patch from its XML and a dump of 01.002.001). The output carries the same mark.
#
# Each entry of the XML is one of:
#   built in     NG's own table (games/gta6/patches_gen.c) has a patch with every one of its lines, same place and
#                same bytes: nothing new
#   not ported   in NOT_PORTED below, with the reason (it reads the pad, or it sets what NG sets itself)
#   refused      a line whose shipped bytes are not known, or whose shipped bytes are not what the memory dump of
#                01.002.001 holds there (code places NG's own pieces take in that dump among them)
#   ported       a row of the optional table: off unless settings.txt has patch_<id>=1 (loader/patch.c)
# A line two ported entries of different kinds write with the same bytes (No Bloom and No lens flare share the
# timecycle slot's line) becomes a patch of its own that each of them needs: the loader puts it in once, first. Lines
# of two ported entries that overlap otherwise are left to the loader's checks (one of a group, no shared bytes).
# The dump is only compared with; nothing of it is written out (a line in the code padding not in patches.h is
# taken as all zero there, as the padding ships).
import os
import re
import sys

BASE = 0x400000                      # VI-Patch's XML addresses are the program's at 0x400000; NG's are offsets
PAD_LO, PAD_HI = 0x8f69300, 0x8f6c000  # the game's code padding (games/gta6/game.c pad_lo, pad_hi)

# NG's groups (tools/gen_patches.py GROUPS: 5 = weather); 7 to 9 are new here. One patch of a group at a time
GROUP = {"Weather fix Classic": 5,
         "Ultrawide 21:9": 7, "Ultrawide 32:9": 7,
         "Dismemberment 25%": 8, "Dismemberment 50%": 8, "Dismemberment 100%": 8,
         "1080p": 9, "720p": 9}

# not ported, and why (docs/PATCHES.md says what each would need)
NOT_PORTED = {
    "Unlock FPS": "sets the game's own frame rate cap (0x3f73e51, 0x40d2be1): NG sets the frame rate itself (mode)",
    "40 FPS": "sets the game's own frame rate cap (0x3f73e51, 0x40d2be1, 0x3f73e57, 0x40d2bc8): NG sets the frame rate "
              "itself (mode 1 = 40 to 120)",
    "First person": "its code reads the pad (R3 + D-pad Right) while the game runs",
    "No clothing": "its code reads the pad (D-pad Down + R3) while the game runs",
    "Freecam": "its code reads the pad (R3 + D-pad Left, both sticks) while the game runs",
    "Gyro aim": "its code reads the pad's motion sensors while the game runs",
}

# the code padding in the dump holds NG's own pieces where NG put them; said so when a line is refused there
NG_PIECES = "NG's launch code sits there in the dump"


def unescape(s):
    return s.replace("&quot;", '"').replace("&apos;", "'").replace("&lt;", "<").replace("&gt;", ">").replace("&amp;", "&")


def read_xml(path):
    text = open(path, encoding="utf-8").read()
    out = []
    for m in re.finditer(r"<Metadata ([^>]*)>(.*?)</Metadata>", text, re.S):
        a = {k: unescape(v) for k, v in re.findall(r'(\w+)="([^"]*)"', m.group(1))}
        lines = []
        for t, ad, v in re.findall(r'<Line Type="(\w+)" Address="(0x[0-9a-fA-F]+)" Value="([0-9a-fA-F]*)"', m.group(2)):
            if t != "bytes":
                sys.exit(f"{a['Name']}: a line of type {t}: not read here")
            lines.append((int(ad, 16) - BASE, bytes.fromhex(v)))
        out.append({"name": a["Name"], "author": a.get("Author", ""), "note": a.get("Note", ""),
                    "appver": a.get("AppVer", ""), "lines": lines})
    return out


def read_shipped(path):
    """patches.h: (offset, length) -> the bytes the game ships there, from every group"""
    text = open(path, encoding="utf-8").read()
    was = {}
    for a, n, o, _ in re.findall(r'\{(0x[0-9a-f]+), (\d+), "([0-9a-f]*)", ?"([0-9a-f]*)"\}', text):
        key, o = (int(a, 16), int(n)), bytes.fromhex(o)
        if len(o) != key[1]:
            sys.exit(f"patches.h: {a}: length differs")
        if was.setdefault(key, o) != o:
            sys.exit(f"patches.h: {a}: two different shipped bytes")
    return was


def read_ng(path):
    """NG's table: id -> [(offset, now)]"""
    text = open(path, encoding="utf-8").read()
    arr = {m.group(1): bytes(int(x, 16) for x in re.findall(r"0x([0-9a-f]{2})", m.group(2)))
           for m in re.finditer(r"static const uint8_t (b\d+)\[\] = \{([^}]*)\};", text)}
    lists = {m.group(1): [(int(a, 16), arr[n]) for a, _, _, n in re.findall(r"\{(0x[0-9a-f]+), (\d+), (b\d+), (b\d+)\}", m.group(2))]
             for m in re.finditer(r"static const struct ng_patch_line (l\d+)\[\] = \{(.*?)\n\};", text, re.S)}
    out = {m.group(1): lists[m.group(2)] for m in re.finditer(r'\{"([^"]+)", "[^"]*", "[^"]*", \d+, \d+, \d+, (l\d+)\}', text)}
    if not out:
        sys.exit(f"{path}: no patch table found")
    return out


class Dump:
    """the memory dump of 01.002.001: code_0.bin from offset 0, data_8f6c000.bin, bss_e7c5000.bin"""

    def __init__(self, d):
        self.parts = []
        for name, at in (("code_0.bin", 0), ("data_8f6c000.bin", 0x8f6c000), ("bss_e7c5000.bin", 0xe7c5000)):
            p = os.path.join(d, name)
            if os.path.exists(p):
                self.parts.append((at, open(p, "rb").read()))
        if not self.parts:
            sys.exit(f"{d}: no dump files")

    def read(self, at, n):
        for lo, b in self.parts:
            if lo <= at and at + n <= lo + len(b):
                return b[at - lo:at - lo + n]
        return None


def slug(name):
    return "vi-" + re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")


def credit(author):
    """the XML's authors, Eizovoid first where he is one, and where it comes from"""
    names = [a.strip() for a in re.split(r",| and ", author) if a.strip()]
    names.sort(key=lambda a: not a.lower().startswith("eizovoid"))
    return ", ".join(names) + " (VI-Patch)"


def c_text(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def comment(s):
    return s.replace("*/", "* /")


def main():
    if len(sys.argv) != 5:
        sys.exit("usage: gen_vipatch.py <VI-Patch src dir> <patches_gen.c> <dump dir> <out.c>")
    src, ng_path, dump_dir, out_path = sys.argv[1:]
    xml = read_xml(os.path.join(src, "PPSA38500.xml"))
    shipped = read_shipped(os.path.join(src, "patches.h"))
    ng = read_ng(ng_path)
    dump = Dump(dump_dir)

    ported, said = [], []
    for e in xml:
        if e["appver"] and e["appver"] != "01.002.001":
            said.append((e["name"], e["author"], f"not ported: made for {e['appver']}"))
            continue
        same = [i for i, ls in ng.items() if all((a, n) in ls for a, n in e["lines"])]
        if same:
            said.append((e["name"], e["author"], f"built in as {same[0]} (every line: same place, same bytes)"))
            continue
        if e["name"] in NOT_PORTED:
            said.append((e["name"], e["author"], "not ported: " + NOT_PORTED[e["name"]]))
            continue
        lines, why = [], None
        for a, n in e["lines"]:
            w = shipped.get((a, len(n)))
            if w is None and PAD_LO <= a and a + len(n) <= PAD_HI:
                w = bytes(len(n))
            if w is None:
                why = f"{a:#x}: the bytes the game ships there are not known"
                break
            d = dump.read(a, len(n))
            if d != w:
                why = f"{a:#x}: the dump does not hold the shipped bytes there" + (
                    f" ({NG_PIECES})" if PAD_LO <= a < PAD_HI else "")
                break
            lines.append([a, w, n])
        if why:
            said.append((e["name"], e["author"], "refused: " + why))
            continue
        e["id"], e["credit"], e["group"], e["lines"], e["needs"] = slug(e["name"]), credit(e["author"]), GROUP.get(e["name"], 0), lines, None
        ported.append(e)
        said.append((e["name"], e["author"], f"ported as {e['id']}"))

    # a line two ported entries of different groups write alike: a patch of its own, needed by both
    pieces = []
    for i, p in enumerate(ported):
        for ln in list(p["lines"]):
            others = [q for q in ported[i + 1:] if (not p["group"] or q["group"] != p["group"]) and ln in q["lines"]]
            if not others:
                continue
            users = [p] + others
            piece = {"id": f"vi-shared-{ln[0]:x}", "name": "The line " + " and ".join(u["name"] for u in users) + " share",
                     "credit": p["credit"], "group": 0, "lines": [ln], "needs": None,
                     "note": f"one line written alike by {', '.join(u['id'] for u in users)}: in once, before them"}
            for u in users:
                if u["needs"]:
                    sys.exit(f"{u['id']}: shares more than one line")
                u["lines"].remove(ln)
                u["needs"] = piece["id"]
            pieces.append(piece)
    table = pieces + ported
    ids = [p["id"] for p in table]
    if len(set(ids)) != len(ids) or any(i in ng for i in ids):
        sys.exit("an id twice")

    names, arrays = {}, []

    def arr(b):
        if b not in names:
            names[b] = f"v{len(names)}"
            arrays.append(f"static const uint8_t {names[b]}[] = {{{', '.join(f'0x{x:02x}' for x in b)}}};")
        return names[b]

    body = []
    for i, p in enumerate(table):
        rows = [f"    {{{a:#010x}, {len(n)}, {arr(w)}, {arr(n)}}}," for a, w, n in p["lines"]]
        body.append(f"static const struct ng_patch_line vl{i}[] = {{\n" + "\n".join(rows) + "\n};")
    rows = []
    for i, p in enumerate(table):
        rows.append(f"    /* {comment(p['note'])} */")
        rows.append(f"    {{{c_text(p['id'])}, {c_text(p['name'])}, {c_text(p['credit'])}, {p['group']}, 1, {len(p['lines'])}, vl{i}}},")
    needs = [f"    {{{c_text(p['id'])}, {c_text(p['needs'])}}}," for p in table if p["needs"]]
    head = ["/* generated by tools/gen_vipatch.py from VI-Patch's src/PPSA38500.xml and src/patches.h - do not edit.",
            " * SPDX-License-Identifier: GPL-3.0-or-later",
            " *",
            " * DERIVED FROM VI-Patch by ZiZc3 (public on GitHub, no licence file) and the authors its XML names for each patch,",
            " * credited per patch below. Nothing here may be published before its authors agree. This file, its header and",
            " * tools/gen_vipatch.py are the only NG files that carry VI-Patch's patch bytes; they can be taken out as a set.",
            " *",
            " * Grand Theft Auto VI 01.002.001: NG's optional built-in patches. Each is off unless settings.txt has the line",
            " * patch_<id>=1 (loader/patch.c); each line was checked against a memory dump of this version when this file",
            " * was made. Every entry of VI-Patch's XML:"]
    head += [f" *   {comment(n)} ({comment(a)}): {comment(s)}" for n, a, s in said]
    head += [" */", '#include "../../common/ng_patch.h"', '#include "patches_vipatch.h"', ""]
    text = head + arrays + [""] + body + ["", "const struct ng_patch_def ng_gta6_vipatch[] = {"] + rows + ["};",
            "const unsigned ng_gta6_vipatch_count = sizeof ng_gta6_vipatch / sizeof ng_gta6_vipatch[0];",
            "_Static_assert(sizeof ng_gta6_vipatch / sizeof ng_gta6_vipatch[0] == NG_GTA6_VIPATCH_COUNT, \"the count\");", "",
            "/* a patch that needs another: the other goes in with it, first */",
            "const struct ng_patch_need ng_gta6_vipatch_need[] = {"] + needs + ["};",
            "const unsigned ng_gta6_vipatch_need_count = sizeof ng_gta6_vipatch_need / sizeof ng_gta6_vipatch_need[0];",
            "_Static_assert(sizeof ng_gta6_vipatch_need / sizeof ng_gta6_vipatch_need[0] == NG_GTA6_VIPATCH_NEED_COUNT, \"the count\");",
            ""]
    open(out_path, "w", encoding="utf-8", newline="\n").write("\n".join(text))
    h_path = out_path[:-2] + ".h" if out_path.endswith(".c") else out_path + ".h"
    open(h_path, "w", encoding="utf-8", newline="\n").write(
        "/* generated by tools/gen_vipatch.py - do not edit. SPDX-License-Identifier: GPL-3.0-or-later\n"
        " * DERIVED FROM VI-Patch (see patches_vipatch.c) */\n"
        f"#define NG_GTA6_VIPATCH_COUNT {len(table)}u\n"
        f"#define NG_GTA6_VIPATCH_NEED_COUNT {len(needs)}u\n")
    for n, a, s in said:
        print(f"{n} ({a}): {s}")
    print(f"{out_path}: {len(table)} patches ({len(pieces)} shared lines), {sum(len(p['lines']) for p in table)} lines")


if __name__ == "__main__":
    main()
