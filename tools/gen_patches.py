#!/usr/bin/env python3
# gen_patches.py - the game patch table of games/gta6/ from ps5-mvfg's sources, so no byte is copied by hand.
# SPDX-License-Identifier: GPL-3.0-or-later
#
#   gen_patches.py <game_patches.h> <PPSA38500.xml> <out.c> <sites.txt> [--stock <stock.txt>]
#
# game_patches.h (ps5-mvfg native/one, made by its patches/make_xml.py) gives every line with the bytes the game ships
# and the patch's bytes; the XML gives the names, the credits and the same patch bytes again: both must agree, or
# nothing is written. ps5-mvfg's addresses are the program's at 0x400000; NG's are offsets from the base, so 0x400000
# less. Two patches are made here from his rules (native/one/patches.inc), not from his table:
#   ps5-preset-taa-pro  the TAA preset without the 22 places of the PSSR preset (his gp_pro_taa_skip: TAA with the
#                       Pro's own graphics)
#   pssr-on             "PSSR off" backwards (his GP_PSSR_RESTORE: a copy whose PSSR check is off gets it back)
# The field of view (fov-110 .. fov-140) is NG's own and made here too (camera_fov below): his entries of that name
# (VI-Patch's view cave) are replaced, in their places in the table.
# The count goes to <out>.h. A line whose shipped bytes are not known (none today) is written with stock_known = 0, so the loader refuses its
# patch, and listed in <sites.txt> ("offset length name"); tools/gen_stock.py turns bytes read from the running game
# into <stock.txt> ("offset hexbytes"), which fills them on the next run.
import re
import struct
import sys

BASE = 0x400000
GROUPS = {"fps": 1, "pssr-check": 2, "pssr-scale": 3, "preset": 4, "weather": 5, "fov": 6}


def group_of(pid):
    if pid.startswith("fps-"):
        return "fps"
    if pid in ("pssr-off", "pssr-on"):
        return "pssr-check"
    if pid in ("pssr-35", "pssr-50"):
        return "pssr-scale"
    if pid.startswith("ps5-preset"):
        return "preset"
    if pid in ("weather", "weather-story"):
        return "weather"
    if pid.startswith("fov-"):
        return "fov"
    return None


def hexbytes(s):
    return bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", s))


def read_header(path):
    text = open(path, encoding="utf-8").read()
    arrays = {m.group(1): hexbytes(m.group(2)) for m in re.finditer(r"static const uint8_t (gp_[on]\d+_\d+)\[\] = \{([^}]*)\};", text)}
    lists = {}
    for m in re.finditer(r"static const struct gp_line (gp_l\d+)\[\] = \{(.*?)\n\};", text, re.S):
        lines = []
        for e in re.finditer(r"\{(0x[0-9a-fA-F]+), (\d+), (gp_o\d+_\d+), (gp_n\d+_\d+)\}", m.group(2)):
            addr, n = int(e.group(1), 16), int(e.group(2))
            was, now = arrays.get(e.group(3)), arrays[e.group(4)]
            if len(now) != n or (was is not None and len(was) != n):
                sys.exit(f"{path}: line {addr:#x}: lengths differ")
            lines.append([addr, was, now])
        lists[m.group(1)] = lines
    patches = []
    for m in re.finditer(r'\{"([^"]+)", "([^"]+)", (\d+), (gp_l\d+)\}', text):
        lines = lists[m.group(4)]
        if len(lines) != int(m.group(3)):
            sys.exit(f"{path}: {m.group(1)}: line count differs")
        patches.append({"id": m.group(1), "name": m.group(2), "lines": lines})
    if not patches:
        sys.exit(f"{path}: no patch table found")
    return patches


def unescape(s):
    return s.replace("&quot;", '"').replace("&apos;", "'").replace("&lt;", "<").replace("&gt;", ">").replace("&amp;", "&")


def read_xml(path):
    text = open(path, encoding="utf-8").read()
    out = {}
    for m in re.finditer(r"<Metadata ([^>]*)>(.*?)</Metadata>", text, re.S):
        attrs = {k: unescape(v) for k, v in re.findall(r'(\w+)="([^"]*)"', m.group(1))}
        lines = [(int(a, 16), bytes.fromhex(v)) for t, a, v in
                 re.findall(r'<Line Type="(\w+)" Address="(0x[0-9a-fA-F]+)" Value="([0-9a-fA-F]*)"', m.group(2))]
        out[attrs["Name"]] = {"author": attrs.get("Author", ""), "lines": lines}
    return out


def rel32(b, at):
    return int.from_bytes(b[at:at + 4], "little", signed=True)


# The game's own FPS counter keeps a 36-byte routine of ps5-mvfg's at 0x8f69480 (his 0x09369480), in the code padding.
# That is the stretch NG's own launch blob and flip stub start in (0x8f69300 up: they fill it but for 0x54
# bytes), so the routine moves to 0x8f6bf40, free padding between VI-Patch's hidden settings (0x8f6b880) and its field
# of view piece (0x8f6bfa8). Two numbers change: the call to it (e8 rel32) and its one RIP-relative load
# (lea rax, [rip + d32]); both are checked to point where they did before.
FPS_CAVE_FROM, FPS_CAVE_TO = 0x8f69480, 0x8f6bf40


def relocate_fps_counter(p):
    cave = next(ln for ln in p["lines"] if ln[0] == FPS_CAVE_FROM)
    calls = [ln for ln in p["lines"] if ln[2][0] == 0xe8 and ln[0] + 5 + rel32(ln[2], 1) == FPS_CAVE_FROM]
    code = bytearray(cave[2])
    if len(calls) != 1 or len(code) != 36 or code[1:4] != b"\x48\x8d\x05" or cave[1] != bytes(36):
        sys.exit("fpscounter: not the routine this relocation knows")
    delta = FPS_CAVE_TO - FPS_CAVE_FROM
    target = FPS_CAVE_FROM + 8 + rel32(code, 4)
    code[4:8] = (rel32(code, 4) - delta).to_bytes(4, "little", signed=True)
    call = bytearray(calls[0][2])
    call[1:5] = (rel32(call, 1) + delta).to_bytes(4, "little", signed=True)
    if FPS_CAVE_TO + 8 + rel32(code, 4) != target or calls[0][0] + 5 + rel32(call, 1) != FPS_CAVE_TO:
        sys.exit("fpscounter: relocation check failed")
    cave[0], cave[2], calls[0][2] = FPS_CAVE_TO, bytes(code), bytes(call)


# The field of view, changed where the game makes it: in the gameplay camera director's own frame, once per camera
# update, so every reader of the camera (the camera manager's blend, the camera frame 0xd8269c0, the viewport, the
# previous frame's field of view that TAA compares with, the render slot) gets the same, wider view. Read in a memory
# dump of 01.002.001:
#   - the eboot word 0xadb8a30 holds the gameplay director (a heap object: 0 until the game sets it, from its list of
#     directors); the game reads its field of view as [[0xadb8a30] + 0x1d0] (0x39df6bf, 0x6b1a48f)
#   - the director's vtable 0x9fb04c0 has 0x4b953b0 at +0x70, and no other table or call names that function; the
#     camera manager (0x4725160) calls it once per director at each of its updates, after +0x68 has copied the active
#     camera's frame to +0x20
#   - 0x4b953b0 first makes the director's frame at +0x180 again from +0x20 (0xa77140, which clamps the field of view,
#     degrees at +0x50, to the game's 1..130); the frame's field of view is +0x180 + 0x50 = +0x1d0. So the value at
#     +0x1d0 is the game's own at the start of each call, and a scale at its end never builds on itself
#   - its one way out is 0x4b95cae (add rsp, 0x118; pop rbx, r12 .. r15, rbp; ret), reached only by falling through
#     from the stack check at 0x4b95ca8 (no jump in the image lands inside it); rbx holds the director there, and the
#     function returns nothing (the camera manager loads rax again at 0x4725747)
#   - the game's own clamp constants: 1.0 at 0x9c7a2dc, 130.0 at 0x9c7a308
# The cave (CAMERA_FOV_CAVE, in the code padding where VI-Patch's view cave was) multiplies the field of view by the
# percent only for that director and only when it is within 1..130 (else it is left to the game's clamps, which come
# after), and never past 130: the result stays in the game's range. It follows no pointer: rbx is the object the
# function itself has just used, and 0xadb8a30 is the game's own word, only compared. Aiming, scopes and first person
# are cameras of the same director and are scaled alike: one factor for every view keeps the field of view free of
# steps when the game blends from one view to another.
CAMERA_FOV_CAVE = 0x8f6a270
CAMERA_FOV_EXIT = 0x4b95cae
CAMERA_FOV_EXIT_BYTES = bytes.fromhex("4881c418010000" "5b415c415d415e415f5dc3")
CAMERA_DIRECTOR = 0xadb8a30
CAMERA_FOV_FIELD = 0x1d0
GAME_ONE, GAME_FOV_MAX = 0x9c7a2dc, 0x9c7a308


def camera_fov(pct):
    """The two lines of fov-<pct>: the cave, then the jump to it (written in that order)."""
    code = bytearray()

    def rip(at_end, target):  # a rel32 whose instruction ends at CAVE + at_end
        return (target - (CAMERA_FOV_CAVE + at_end)).to_bytes(4, "little", signed=True)

    field = CAMERA_FOV_FIELD.to_bytes(4, "little")
    code += b"\x48\x3b\x1d" + rip(7, CAMERA_DIRECTOR)  # cmp rbx, [0xadb8a30]: the gameplay director?
    code += b"\x75\x00"                                    # jne out
    jumps = [len(code) - 1]
    code += b"\xc5\xfa\x10\x83" + field                    # vmovss xmm0, [rbx + 0x1d0]
    code += b"\xc5\xf8\x2e\x05" + rip(len(code) + 8, GAME_ONE)  # vucomiss xmm0, [1.0]
    code += b"\x72\x00"                                    # jb out: below 1, or not a number
    jumps.append(len(code) - 1)
    code += b"\xc5\xfa\x10\x0d" + rip(len(code) + 8, GAME_FOV_MAX)  # vmovss xmm1, [130.0]
    code += b"\xc5\xf8\x2e\xc8"                            # vucomiss xmm1, xmm0
    code += b"\x72\x00"                                    # jb out: above 130
    jumps.append(len(code) - 1)
    code += b"\xb8" + struct.pack("<f", pct / 100.0)       # mov eax, the percent as a factor (float)
    code += b"\xc5\xf9\x6e\xd0"                            # vmovd xmm2, eax
    code += b"\xc5\xfa\x59\xc2"                            # vmulss xmm0, xmm0, xmm2
    code += b"\xc5\xf2\x5d\xc0"                            # vminss xmm0, xmm1, xmm0: 130 when 130 < the product
    code += b"\xc5\xfa\x11\x83" + field                    # vmovss [rbx + 0x1d0], xmm0
    out = len(code)
    for j in jumps:
        code[j] = out - (j + 1)
    code += CAMERA_FOV_EXIT_BYTES[:7]                      # out: add rsp, 0x118 (the bytes the jump replaced)
    code += b"\xe9" + rip(len(code) + 5, CAMERA_FOV_EXIT + 7)  # jmp to the pops
    hook = b"\xe9" + (CAMERA_FOV_CAVE - (CAMERA_FOV_EXIT + 5)).to_bytes(4, "little", signed=True) + b"\xcc\xcc"
    # the hook's line covers the pops and the ret too, which it leaves as they are: the cave's way back is proven
    return [[CAMERA_FOV_CAVE, bytes(len(code)), bytes(code)],
            [CAMERA_FOV_EXIT, CAMERA_FOV_EXIT_BYTES, hook + CAMERA_FOV_EXIT_BYTES[7:]]]


def c_text(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def main():
    args = sys.argv[1:]
    stock_path = None
    if "--stock" in args:
        i = args.index("--stock")
        stock_path = args[i + 1]
        del args[i:i + 2]
    if len(args) != 4:
        sys.exit(__doc__ if __doc__ else "usage: gen_patches.py <game_patches.h> <PPSA38500.xml> <out.c> <sites.txt> [--stock f]")
    hdr, xml_path, out_path, sites_path = args
    patches = read_header(hdr)
    xml = read_xml(xml_path)

    stock = {}
    if stock_path:
        for raw in open(stock_path, encoding="utf-8"):
            raw = raw.split("#", 1)[0].strip()
            if raw:
                off, hx = raw.split()
                stock[int(off, 16)] = bytes.fromhex(hx)

    for p in patches:
        x = xml.get(p["name"])
        if x is None:
            sys.exit(f"{p['id']}: no XML entry named {p['name']!r}")
        if [(a, n) for a, _, n in p["lines"]] != x["lines"]:
            sys.exit(f"{p['id']}: the XML's lines differ from the header's")
        p["credit"] = x["author"]
        for ln in p["lines"]:
            ln[0] -= BASE
            if ln[0] < 0:
                sys.exit(f"{p['id']}: address below the program's base")

    by_id = {p["id"]: p for p in patches}
    relocate_fps_counter(by_id["fpscounter"])
    fov = [p for p in patches if p["id"].startswith("fov-")]
    if sorted(p["id"] for p in fov) != ["fov-110", "fov-120", "fov-130", "fov-140"]:
        sys.exit("fov: not the four entries this table replaces")
    for p in fov:
        p["name"] = f"Field of view {p['id'][4:]} %"
        p["credit"] = "FGNG"
        p["lines"] = camera_fov(int(p["id"][4:]))
    preset = {a for a, _, _ in by_id["ps5-preset"]["lines"]}
    taa = by_id["ps5-preset-taa"]
    patches.append({"id": "ps5-preset-taa-pro", "name": "PS5 Pro graphics with TAA", "credit": taa["credit"],
                    "lines": [list(ln) for ln in taa["lines"] if ln[0] not in preset]})
    off = by_id["pssr-off"]
    patches.append({"id": "pssr-on", "name": "PSSR check put back", "credit": off["credit"],
                    "lines": [[a, n, w] for a, w, n in off["lines"]]})

    unknown = []
    for p in patches:
        for ln in p["lines"]:
            if ln[0] in stock:
                if ln[1] is not None and ln[1] != stock[ln[0]]:
                    sys.exit(f"{p['id']} {ln[0]:#x}: the stock file says {stock[ln[0]].hex()}, the header {ln[1].hex()}")
                if len(stock[ln[0]]) != len(ln[2]):
                    sys.exit(f"{p['id']} {ln[0]:#x}: the stock file's length differs")
                ln[1] = stock[ln[0]]
            if ln[1] is None:
                unknown.append((ln[0], len(ln[2]), p["id"]))
    if len(patches) > 32:
        sys.exit("more patches than NG_PATCH_MAX")

    names, arrays = {}, []

    def arr(b):
        if b not in names:
            names[b] = f"b{len(names)}"
            arrays.append(f"static const uint8_t {names[b]}[] = {{{', '.join(f'0x{x:02x}' for x in b)}}};")
        return names[b]

    body = []
    for i, p in enumerate(patches):
        rows = []
        for a, w, n in p["lines"]:
            rows.append(f"    {{{a:#010x}, {len(n)}, {arr(w) if w is not None else arr(bytes(len(n)))}, {arr(n)}}},")
        body.append(f"static const struct ng_patch_line l{i}[] = {{\n" + "\n".join(rows) + "\n};")
    table = []
    for i, p in enumerate(patches):
        g = group_of(p["id"])
        known = int(all(w is not None for _, w, _ in p["lines"]))
        table.append(f"    {{{c_text(p['id'])}, {c_text(p['name'])}, {c_text(p['credit'])}, {GROUPS[g] if g else 0}, {known}, "
                     f"{len(p['lines'])}, l{i}}},")
    text = ["/* generated by tools/gen_patches.py from ps5-mvfg's native/one/game_patches.h and patches/PPSA38500.xml - do not",
            " * edit. SPDX-License-Identifier: GPL-3.0-or-later",
            " * Grand Theft Auto VI 01.002.001: each line with the bytes the game ships and the patch's bytes, at NG's offsets",
            " * (ps5-mvfg's addresses less 0x400000). Credits as ps5-mvfg gives them, per patch; the field of view (fov-*) is",
            " * NG's own, made by the generator (camera_fov). */",
            '#include "../../common/ng_patch.h"', ""]
    text += arrays + [""] + body + ["", "const struct ng_patch_def ng_gta6_patch[] = {"] + table + ["};",
             f"const unsigned ng_gta6_patch_count = {len(patches)};", ""]
    open(out_path, "w", encoding="utf-8", newline="\n").write("\n".join(text))
    # the count as a constant, for the game's struct ng_patch_set
    h_path = out_path[:-2] + ".h" if out_path.endswith(".c") else out_path + ".h"
    open(h_path, "w", encoding="utf-8", newline="\n").write(
        "/* generated by tools/gen_patches.py - do not edit. SPDX-License-Identifier: GPL-3.0-or-later */\n"
        f"#define NG_GTA6_PATCH_COUNT {len(patches)}u\n")
    with open(sites_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# lines of games/gta6/patches_gen.c whose shipped bytes are not known: hex offset, decimal length, patch\n")
        f.write("# (read them from the running game, then tools/gen_stock.py). Written by tools/gen_patches.py.\n")
        for a, n, pid in unknown:
            f.write(f"{a:#x} {n} {pid}\n")
    print(f"{out_path}: {len(patches)} patches, {sum(len(p['lines']) for p in patches)} lines, {len(unknown)} without stock bytes")


if __name__ == "__main__":
    main()
