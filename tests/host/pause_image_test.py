#!/usr/bin/env python3
"""pause_image_test.py - NG's texels for the pause menu's image, decoded by this test's own reader.

  pause_image_test.py <pink_line.bin> <sunset_line.bin> <card.bin> <pink_x2.bin> <pink_x3.bin> <sunset_x2.bin>
                      <sunset_x3.bin> <games/gta6>

tools/gen_pause_image.py checks its output with its own decoder; this test reads it again with a second one, written
from the format's description and not from the tool: BC7 modes 1 and 3 to 7 (any rotation and index mode; the three
subset modes 0 and 2 the tool does not write), and the game's tiling of the texture (games/gta6/gametab.py IMG_*:
260 x 256 texels, 4 KiB tiles of 16 x 16 blocks, a row of 5 tiles). It checks:
  - the size is the game texture's, and every block past the image's 65 block columns is zero, as the game's are
  - every block decodes in one of those modes
  - each mark: FGNG on one line of four letters, about 70 texels high (73 for the sunset); transparent black in each
    block that draws nothing
  - the default marks (pause_image_style 0 and 1, every build): the top at texel row 33, the VI's top, and nothing
    outside the VI's box (x 0..250, y 33..222); the pink one byte for byte the old one-line mark (OLD_MARK), the look
    the menu has always had
  - the marks for path D's quad grown s = 2 times (every build: the release's 200 %) and 3 times (the debug build's
    pause_image_scale from 250 up): the top at texel row 33 / s (16, 11), and
    once the quad is grown, on the 1080p capture's numbers (quad-size.md 1.7: the quad's top left near 33, 30 px,
    0.485 px a texel), ending above the first menu row (y 235) and inside the dark panel (545 px wide)
  - the pink marks: every block in mode 4, the VI's colour 255 132 176 exactly wherever alpha is above 0, alpha 0 and
    255 exact against the tool's own source picture, any alpha within 20
  - the sunset marks: the colour where opaque against the tool's own source picture at least PSNR_FLOOR dB, alpha 0
    exact and 255 at least 247, any alpha within 48
  - the same bytes when the tool runs again (no randomness, no order of a hash in the output)
  - the test card: a frame of 1 texel round the whole texture at full alpha, the VI's box (x 0..250, y 33..222) at
    half alpha inside it (within 20), nothing elsewhere, every block in mode 4 and the VI's own colour 255 132 176
    exactly wherever alpha is above 0; its bytes those it had before the sunset look came (OLD_CARD)
"""
import hashlib
import math
import os
import runpy
import subprocess
import sys
import tempfile

# the quad's scale (1: as the game makes it), the mark's top row; the capture's quad corner, px a texel, the Map row,
# the panel
LINES = {1: 33, 2: 16, 3: 11}
QUAD_AT, TEXEL_PX, MAP_ROW, PANEL_W = (33, 30), 0.485, 235, 545
# sha256 of the old one-line outline mark (FGNG at x 1..249, y 33..102) and of the test card as the tool wrote them
# before the sunset look came
OLD_MARK = "cc0bf5912f9d857e033f3cf9194045d059ed26b2b1f5af940b02cf43f44872c6"
OLD_CARD = "c89cec29bf91a0733e9153655b7c79eb78f9fd50f124a0d576d426504f8a6545"
VI_BOX = (0, 250, 33, 222)      # x0, x1, y0, y1: the game's VI, alpha above 0
PSNR_FLOOR = 38.0
HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "..", "tools", "gen_pause_image.py")

fails = 0


def expect(cond, what):
    global fails
    if not cond:
        fails += 1
        print("FAIL " + what)


# the partitions of two subsets, as rows of the 16 texels' subsets, and subset 1's anchor texel
PARTS = """
0011001100110011 0001000100010001 0111011101110111 0001001100110111 0000000100010011 0011011101111111
0001001101111111 0000000100110111 0000000000010011 0011011111111111 0000000101111111 0000000000010111
0001011111111111 0000000011111111 0000111111111111 0000000000001111 0000100011101111 0111000100000000
0000000010001110 0111001100010000 0011000100000000 0000100011001110 0000000010001100 0111001100110001
0011000100010000 0000100010001100 0110011001100110 0011011001101100 0001011111101000 0000111111110000
0111000110001110 0011100110011100 0101010101010101 0000111100001111 0101101001011010 0011001111001100
0011110000111100 0101010110101010 0110100101101001 0101101010100101 0111001111001110 0001001111001000
0011001001001100 0011101111011100 0110100110010110 0011110011000011 0110011010011001 0000011001100000
0100111001000000 0010011100100000 0000001001110010 0000010011100100 0110110010010011 0011011011001001
0110001110011100 0011100111000110 0110110011001001 0110001100111001 0111111010000001 0001100011100111
0000111100110011 0011001111110000 0010001011101110 0100010001110111""".split()
ANCHORS = [15] * 16 + [15, 2, 8, 2, 2, 8, 8, 15, 2, 8, 2, 2, 8, 8, 2, 2, 15, 15, 6, 8, 2, 8, 15, 15, 2, 8, 2, 2, 2, 15, 15,
                       6, 6, 2, 6, 8, 15, 15, 2, 2, 15, 15, 15, 15, 15, 2, 2, 15]
# mode: subsets, partition bits, rotation bits, index mode bits, colour bits, alpha bits, p-bits (0 none, 1 an
# endpoint's own, 2 a subset's shared), index bits, second index bits
SPEC = {1: (2, 6, 0, 0, 6, 0, 2, 3, 0), 3: (2, 6, 0, 0, 7, 0, 1, 2, 0), 4: (1, 0, 2, 1, 5, 6, 0, 2, 3),
        5: (1, 0, 2, 0, 7, 8, 0, 2, 2), 6: (1, 0, 0, 0, 7, 7, 1, 4, 0), 7: (2, 6, 0, 0, 5, 5, 1, 2, 0)}
TABLE = {2: (0, 21, 43, 64), 3: (0, 9, 18, 27, 37, 46, 55, 64), 4: (0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55,
                                                                     60, 64)}


class Bits:
    def __init__(self, b):
        self.v, self.p = int.from_bytes(b, "little"), 0

    def take(self, n):
        r = (self.v >> self.p) & ((1 << n) - 1)
        self.p += n
        return r


def block(b):
    """16 RGBA texels of one block, or None for a mode this reader does not know"""
    s = Bits(b)
    mode = 0
    while mode < 8 and not s.take(1):
        mode += 1
    if mode == 8:
        return [(0, 0, 0, 0)] * 16
    if mode not in SPEC:
        return None
    ns, pbits, rbits, ibits, cbits, abits, pk, n1, n2 = SPEC[mode]
    part, rot, imode = s.take(pbits), s.take(rbits), s.take(ibits)
    ne = 2 * ns
    raw = [[s.take(cbits) for _ in range(ne)] for _ in range(3)]
    raw.append([s.take(abits) for _ in range(ne)] if abits else [None] * ne)
    if pk == 1:
        p = [s.take(1) for _ in range(ne)]
    elif pk == 2:
        p = [q for q in [s.take(1) for _ in range(ns)] for _ in range(2)]
    else:
        p = [None] * ne

    def full(v, bits, q):
        if q is not None:
            v, bits = (v << 1) | q, bits + 1
        v <<= 8 - bits
        return v | (v >> bits)

    ends = [[full(raw[c][e], cbits, p[e]) for c in range(3)] +
            [full(raw[3][e], abits, p[e]) if abits else 255] for e in range(ne)]
    which = [int(PARTS[part][i]) if ns == 2 else 0 for i in range(16)]
    fixed = {0, ANCHORS[part]} if ns == 2 else {0}
    first = [s.take(n1 - (i in fixed)) for i in range(16)]
    second = [s.take(n2 - (i == 0)) for i in range(16)] if n2 else first
    expect(s.p == 128, f"mode {mode}: {s.p} bits read")

    def mix(a, z, w):
        return ((64 - w) * a + w * z + 32) // 64

    out = []
    for i in range(16):
        e0, e1 = ends[2 * which[i]], ends[2 * which[i] + 1]
        cw, aw = TABLE[n1][first[i]], TABLE[n2 or n1][second[i]]
        if imode:
            cw, aw = TABLE[n2][second[i]], TABLE[n1][first[i]]
        px = [mix(e0[c], e1[c], cw) for c in range(3)] + [mix(e0[3], e1[3], aw)]
        if rot:
            px[rot - 1], px[3] = px[3], px[rot - 1]
        out.append(tuple(px))
    return out


def block_offset(bx, by):
    """byte offset of block (bx, by): tiles of 16 x 16 blocks in rows of 5; inside a tile the bits, low to high, are
    y0 y1 x0 x1 y2 x2 y3 x3"""
    tx, ty, x, y = bx >> 4, by >> 4, bx & 15, by & 15
    inner = ((y & 1) | (y & 2) | (x & 1) << 2 | (x & 2) << 2 | (y & 4) << 2 | (x & 4) << 3 | (y & 8) << 3 | (x & 8) << 4)
    return ((ty * 5 + tx) * 256 + inner) * 16


def decode(d, w, h):
    img = [[None] * w for _ in range(h)]
    pad = True
    for by in range(h // 4):
        for bx in range(80):
            b = d[block_offset(bx, by):block_offset(bx, by) + 16]
            if bx * 4 >= w:
                pad = pad and not any(b)
                continue
            px = block(b)
            if px is None:
                return None, pad
            for i, p in enumerate(px):
                if bx * 4 + i % 4 < w:
                    img[by * 4 + i // 4][bx * 4 + i % 4] = p
    return img, pad


def runs(vals):
    """the runs of consecutive numbers in a sorted list, as (first, last)"""
    out = []
    for v in vals:
        if out and v == out[-1][1] + 1:
            out[-1][1] = v
        else:
            out.append([v, v])
    return [tuple(r) for r in out]


def letters(img, w, h):
    """the drawn parts, line by line (runs of rows with alpha), letter by letter (runs of columns in the line):
    a list of lines, each a list of (x0, x1, y0, y1)"""
    lines = []
    for y0, y1 in runs([y for y in range(h) if any(img[y][x][3] for x in range(w))]):
        line = []
        for x0, x1 in runs([x for x in range(w) if any(img[y][x][3] for y in range(y0, y1 + 1))]):
            ys = [y for y in range(y0, y1 + 1) if any(img[y][x][3] for x in range(x0, x1 + 1))]
            line.append((x0, x1, min(ys), max(ys)))
        lines.append(line)
    return lines


def check_line(img, w, h, name, look, s, top):
    """a one-line mark for the quad grown s times (1: as the game makes it): one line of four letters, its top at row
    top, about 70 texels high (73 for the sunset), on screen once grown above the Map row and inside the panel; the
    pink against the tool's source with its colour exact and its alpha within 20, the sunset with its colour's PSNR
    where opaque and its alpha within 48"""
    lines = letters(img, w, h)
    expect([len(line) for line in lines] == [4], f"{name}: one line of four letters ({lines})")
    if [len(line) for line in lines] != [4]:
        return
    x0, x1 = lines[0][0][0], lines[0][-1][1]
    y0, y1 = min(b[2] for b in lines[0]), max(b[3] for b in lines[0])
    tall = y1 - y0 + 1
    want = (70, 71) if look == "pink" else (72, 76)
    expect(want[0] <= tall <= want[1] and abs(y0 - top) <= 1 and x0 <= 2 and x1 >= 238,
           f"{name}: at x {x0}..{x1}, y {y0}..{y1}: {tall} high, its top at row {top}")
    bottom, right = QUAD_AT[1] + (y1 + 1) * TEXEL_PX * s, QUAD_AT[0] + (x1 + 1) * TEXEL_PX * s
    expect(bottom <= MAP_ROW and right <= PANEL_W and QUAD_AT[1] + top * TEXEL_PX * s <= 46 + TEXEL_PX * s,
           f"{name}: on screen at {s}x down to y {bottom:.0f} (Map at {MAP_ROW}), right to x {right:.0f} (panel {PANEL_W})")
    blocks = [[img[by * 4 + i // 4][bx * 4 + i % 4] for i in range(16)] for by in range(h // 4) for bx in range(w // 4)]
    expect(all(all(p == (0, 0, 0, 0) for p in b) for b in blocks if not any(p[3] for p in b)),
           f"{name}: transparent black where a block draws nothing")
    tool = runpy.run_path(TOOL)
    if look == "pink":
        src = tool["pink_line"](top)[0]
        exact = all(p[3] == q[3] for row, srow in zip(img, src) for p, q in zip(row, srow) if q[3] in (0, 255))
        worst = max(abs(p[3] - q[3]) for row, srow in zip(img, src) for p, q in zip(row, srow))
        expect(all(p[:3] == (255, 132, 176) for row in img for p in row if p[3]), f"{name}: the VI's colour where drawn")
        expect(exact and worst <= 20, f"{name}: the alpha: 0 and 255 exact, within 20 (off by {worst})")
        return
    src = tool["mark_line"](top)[0]
    se, n, worst, ok = 0, 0, 0, True
    for y in range(h):
        for x in range(w):
            p, q = img[y][x], src[y][x]
            ok = ok and not (q[3] == 0 and p[3]) and not (q[3] == 255 and p[3] < 247)
            worst = max(worst, abs(p[3] - q[3]))
            if q[3] == 255:
                se += sum((p[c] - q[c]) ** 2 for c in range(3))
                n += 3
    psnr = 10 * math.log10(255 * 255 * n / se) if se else 99.0
    expect(psnr >= PSNR_FLOOR, f"{name}: the colour where opaque: PSNR {psnr:.2f} dB, at least {PSNR_FLOOR}")
    expect(ok and worst <= 48, f"{name}: the alpha: 0 exact, 255 at least 247, within 48 (off by {worst})")


def main():
    pl_path, sl_path, card_path, p2_path, p3_path, s2_path, s3_path, gamedir = sys.argv[1:9]
    game = runpy.run_path(os.path.join(gamedir, "gametab.py"))
    w, h, n = game["IMG_WIDTH"], game["IMG_HEIGHT"], game["IMG_TEXEL_BYTES"]
    expect((w, h, n) == (260, 256, 0x14000) and n == 5 * 4 * 4096, "the game's texture: 260 x 256, 5 x 4 tiles")
    expect(game["IMG_DESC"][2] & 0x3FFF == (w - 1) >> 2 and (game["IMG_DESC"][2] >> 14) & 0x3FFF == h - 1,
           "the descriptor's width and height are the texture's")
    expect(len(PARTS) == 64 and len(ANCHORS) == 64 and
           all(r[0] == "0" and r[a] == "1" for r, a in zip(PARTS, ANCHORS)), "the partition table")
    out = {}
    paths = (("pink x1", pl_path), ("sunset x1", sl_path), ("card", card_path), ("pink x2", p2_path),
             ("pink x3", p3_path), ("sunset x2", s2_path), ("sunset x3", s3_path))
    for name, path in paths:
        d = open(path, "rb").read()
        expect(len(d) == n, f"{name}: {len(d)} bytes, the texture has {n}")
        img, pad = decode(d, w, h)
        expect(img is not None, f"{name}: every block in mode 1, 3, 4, 5, 6 or 7")
        expect(pad, f"{name}: the blocks past the image are zero")
        if img is not None:
            out[name] = img
        if name.startswith("pink") or name == "card":
            modes = {d[o] & -d[o] for o in range(0, n, 16) if d[o]}
            expect(modes <= {0x10}, f"{name}: every block in mode 4")
        if name == "card":
            expect(hashlib.sha256(d).hexdigest() == OLD_CARD, "card: the bytes it had before the sunset look came")
        if name == "pink x1":
            expect(hashlib.sha256(d).hexdigest() == OLD_MARK, "pink one line at row 33: the old one-line mark's bytes")
    for look in ("pink", "sunset"):
        for sc, top in sorted(LINES.items()):
            name = f"{look} x{sc}"
            if name in out:
                check_line(out[name], w, h, name, look, sc, top)
        if look + " x1" in out:  # the default: inside the VI's own box, as the old mark was
            img = out[look + " x1"]
            expect(all(not img[y][x][3] for y in range(h) for x in range(w)
                       if not (VI_BOX[0] <= x <= VI_BOX[1] and VI_BOX[2] <= y <= VI_BOX[3])),
                   f"{look} one line at row 33: no alpha outside the VI's box")
    tool = runpy.run_path(TOOL)  # the tool's own one-line outline mark at row 33: the old mark's bytes
    old = tool["texels"](tool["pink_line"](33)[0], tool["COLOUR"], tool["encode_pink"])
    expect(hashlib.sha256(old).hexdigest() == OLD_MARK, "the tool's pink one line at row 33: the old one-line mark's bytes")
    with tempfile.TemporaryDirectory() as tmp:  # the tool again: the same bytes
        again = [os.path.join(tmp, f"{k}.bin") for k in range(len(paths))]
        r = subprocess.run([sys.executable, "-I", TOOL] + again, stdout=subprocess.DEVNULL)
        expect(r.returncode == 0 and all(open(a, "rb").read() == open(b, "rb").read()
                                         for a, (_, b) in zip(again, paths)),
               "the tool run again gives the same bytes")
    if "card" in out:
        img = out["card"]
        ok = True
        for y in range(h):
            for x in range(w):
                p = img[y][x]
                if x in (0, w - 1) or y in (0, h - 1):
                    ok = ok and p[3] == 255
                elif 0 <= x <= 250 and 33 <= y <= 222:
                    ok = ok and abs(p[3] - 128) <= 20
                else:
                    ok = ok and p[3] == 0
                ok = ok and (not p[3] or p[:3] == (255, 132, 176))
        expect(ok, "the test card: the frame, the VI's box at half alpha, nothing else, in the VI's colour")
    print(("FAILED" if fails else "ok") + " pause_image_test (the one-line mark FGNG in the pink outline and the sunset "
          "look at the VI's top and laid out for a quad grown 2 and 3 times, and the test card, BC7 in the game's tiling)")
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
