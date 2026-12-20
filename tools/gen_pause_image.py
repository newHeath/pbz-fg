#!/usr/bin/env python3
"""gen_pause_image.py - NG's texels for the pause menu's image (pause_image = 2, loader/gametab.c), made at build time.

  gen_pause_image.py <pink_line.bin> <sunset_line.bin> <card.bin> <pink_x2.bin> <pink_x3.bin> <sunset_x2.bin>
                     <sunset_x3.bin> [--preview <out.png>]

The game's pause menu shows its VI mark from a texture of 260 x 256 texels in BC7, laid out in 4 KiB tiles
(games/gta6/gametab.py IMG_*; work/reports/vi-replace/design-18.md 2.2). NG answers that texture with its own, in the
same format and layout, so its texels need nothing but the game's own descriptor words with another address. NG's mark
is the one-line FGNG, in two looks (the loader picks one by pause_image_style), each at the VI's own size and laid out
for path D's quad grown 2 times (all four in every build: a release build grows the quad to 200 %), and in debug builds
also for a quad grown 3 times:

  - pink_line.bin: the outline capitals of tools/gen_font.py (mark_letters, inset: NG's own geometric capitals,
    nothing of the game's), the one-line mark FGNG as it has always been: x 1..249, letters 70 texels high, its top at
    texel row 33 (the VI's top), stroke 3.8 texels; colour RGB 255 132 176, the VI's own texel colour, straight alpha
    (the stroke's cover of the texel, 6 x 6 samples), transparent texels 0 0 0 0. Byte for byte the old mark
  - sunset_line.bin: the start screen's sunset look (tools/gen_sunset.py: the same filled capitals, the same scene
    inside them, the same pale line round them), each letter with the part of the scene it holds on the mark's one
    line, as wide as the pink (its letters sit closer, so they are about 73 texels high), its top at row 33. Straight
    alpha: the colour is the scene's own, the alpha its cover; texels the mark does not touch are 0 0 0 0
  - card.bin (debug builds, pause_image_step = 2): a test card, a frame of 1 texel round the whole 260 x 256 at full
    alpha and the VI's box filled at half alpha, in the VI's own colour: it shows which part of the texture the menu
    draws. Encoded as the pink marks (mode 4, the colour exact): the same bytes as before the sunset look came
  - x2.bin (every build: the release's 200 %, and the debug build's pause_image_scale below 250), x3.bin (debug
    builds, pause_image_scale 250 and above; SCALED below): for path D's quad grown 2 or 3 times
    (work/reports/pause-v2/quad-size.md 3.1). The quad grows right and down from its top left corner, so the mark at
    row 33 would come down over the menu's rows. These hold the same one-line mark in each look, its top at texel row
    33 / s (16 for 2x, 11 for 3x) so that on screen it starts where the VI's top is, and its letters come out 2 or 3
    times the old mark's, about 68 or 102 px high at 1080p: above the first menu row and inside the dark panel, which
    the tool checks for each

Encoding of the pink marks: every 4 x 4 block in BC7 mode 4 (rotation 0, index mode 0): colour endpoints R 31/31, G
16/16, B 21/22 with every colour index 1 decode to 255 132 176 exactly; alpha 6-bit endpoints and 3-bit indices, the
pair that keeps the block's largest error least, with alpha 0 and 255 kept exact (no faint edge round the letters). A
block with no alpha is transparent black.

Encoding of the sunset marks: BC7, each 4 x 4 block in the mode that decodes nearest to it, among mode 6
(one line through RGBA, 4-bit indices), mode 5 and mode 4 (colour and alpha apart), and where one line is not enough
mode 1 and mode 3 (two subsets of colour, the block opaque) or mode 7 (two subsets of RGBA), the partition picked from
the 64 by how well each half lies on a line. Endpoints from the colours' main axis, fitted again to the indices by
least squares, then each stored value tried one step up and down; the alpha endpoints are the block's least and largest
alpha. A texel of alpha 0 stays 0 (no faint edge round the art) and one of alpha 255 decodes to at least ALPHA_FULL
(where a line through RGBA must give a little alpha for the colour; 3 % see-through at most). A texel's colour counts by
its alpha (a texel nobody sees does not steer the block); a texel of no alpha next to the art aims at the outline's
colour, so filtering at the edge does not darken it. A block whose nearest try leaves a texel's alpha off by more than
ALPHA_NEAR is tried again with every partition and with the alpha weighed twice as much, and takes the nearest try
that keeps it within. A picture below PSNR_FLOOR is encoded once more with every partition tried in full for each
block (slower, a little nearer). A block of no alpha is transparent black.

65 x 64 blocks are used; the row pitch is 80 blocks (5 tiles of 16 x 16 blocks, 4 KiB each, row by row), the 15 blocks
past the image zero, as the game's. Inside a tile a block's place has the bits y0 y1 x0 x1 y2 x2 y3 x3 (low to high) of
its x and y in the tile. Every output is decoded again here and checked: the size, the padding zero, alpha 0 exact and
255 at least ALPHA_FULL (exact for the pink and the card), the pink's and the card's colour exact where alpha is
above 0 and their alpha within 20, the sunset's alpha within ALPHA_NEAR and its colour where the mark is opaque (PSNR
at least PSNR_FLOOR dB); and each one-line mark's place, on screen too for the grown quads. Nothing random: the same source always
gives the same bytes.
"""
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True  # no __pycache__ in the tree from the import below
import gen_sunset  # noqa: E402  (the sunset look: its letters, scene, outline and PNG writer)

W, H = 260, 256
BW, BH = 80, 64                 # blocks a row (the pitch: 320 texels) and rows
TILE = 16                       # blocks a tile side; a tile is 16 x 16 x 16 bytes = 4 KiB
ORDER = (("y", 0), ("y", 1), ("x", 0), ("x", 1), ("y", 2), ("x", 2), ("y", 3), ("x", 3))
BYTES = BW // TILE * BH // TILE * 4096
# the one-line mark FGNG as it was before, 249 texels wide from x 1 (letters 70 high), its top at row 33 (LINE_TOP, the
# VI's top) for the plain quad, or at row 33 / s for path D's quad grown s times (2: every build; 3: debug builds;
# quad-size.md 3.1), so that the grown quad keeps its top where the VI's is. On the 1080p capture the quad's top left is
# near (33, 30) px, a texel 0.485 px, the first menu row (Map) at y 235 and the dark left panel 545 px wide: the mark
# must end above the Map row and inside the panel at each scale
LINE_LEFT, LINE_WIDE = 1, 249
LINE_TOP = 33                   # the plain quad: the mark's top row
SCALED = {2: 16, 3: 11}         # the scale: the mark's top row
QUAD_AT, TEXEL_PX, MAP_ROW, PANEL_W = (33, 30), 0.485, 235, 545
SS = 6                          # the pink's samples a texel side
PSNR_FLOOR = 38.0               # dB, the colour where the mark is opaque
COLOUR = (255, 132, 176)        # the VI's own texel colour: the pink marks' and the test card's
VI_BOX = (0, 33, 251, 190)      # the game's VI: alpha above 0 at x 0..250, y 33..222
PANEL = (27, 26, 38)            # the pause menu's dark panel, for the preview

# --- BC7 -------------------------------------------------------------------------------------------------------------
WEIGHTS = {2: (0, 21, 43, 64), 3: (0, 9, 18, 27, 37, 46, 55, 64),
           4: (0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64)}
# the 64 partitions of two subsets: bit i set = texel i in subset 1; and subset 1's anchor texel
PART2 = (0xCCCC, 0x8888, 0xEEEE, 0xECC8, 0xC880, 0xFEEC, 0xFEC8, 0xEC80, 0xC800, 0xFFEC, 0xFE80, 0xE800, 0xFFE8, 0xFF00,
         0xFFF0, 0xF000, 0xF710, 0x008E, 0x7100, 0x08CE, 0x008C, 0x7310, 0x3100, 0x8CCE, 0x088C, 0x3110, 0x6666, 0x366C,
         0x17E8, 0x0FF0, 0x718E, 0x399C, 0xAAAA, 0xF0F0, 0x5A5A, 0x33CC, 0x3C3C, 0x55AA, 0x9696, 0xA55A, 0x73CE, 0x13C8,
         0x324C, 0x3BDC, 0x6996, 0xC33C, 0x9966, 0x0660, 0x0272, 0x04E4, 0x4E40, 0x2720, 0xC936, 0x936C, 0x39C6, 0x639C,
         0x9336, 0x9CC6, 0x817E, 0xE718, 0xCCF0, 0x0FCC, 0x7744, 0xEE22)
ANCHOR2 = (15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2, 8, 2, 2, 8, 8, 15, 2, 8, 2, 2, 8, 8, 2, 2,
           15, 15, 6, 8, 2, 8, 15, 15, 2, 8, 2, 2, 2, 15, 15, 6, 6, 2, 6, 8, 15, 15, 2, 2, 15, 15, 15, 15, 15, 2, 2, 15)
# mode: subsets, partition bits, rotation bits, index selector bits, colour bits, alpha bits, a p-bit per endpoint,
# a p-bit per subset, index bits, second index bits (the modes this tool writes; 0 and 2 have three subsets)
MODES = {1: (2, 6, 0, 0, 6, 0, 0, 1, 3, 0), 3: (2, 6, 0, 0, 7, 0, 1, 0, 2, 0), 4: (1, 0, 2, 1, 5, 6, 0, 0, 2, 3),
         5: (1, 0, 2, 0, 7, 8, 0, 0, 2, 2), 6: (1, 0, 0, 0, 7, 7, 1, 0, 4, 0), 7: (2, 6, 0, 0, 5, 5, 1, 0, 2, 0)}
WA = 2.0                        # the weight of an alpha error against one of a colour channel at full alpha
ALPHA_FULL = 247                # the least alpha a texel the art covers whole may decode to
ALPHA_NEAR = 48                 # the largest alpha error a texel of the sunset marks may decode with
TRY_TWO = 16.0                  # a block's weighted error above which two subsets are tried too
TRY_PARTS = 6                   # partitions tried in full, the best by the estimate


def interp(e0, e1, w):
    return ((64 - w) * e0 + w * e1 + 32) >> 6


def expand(v, n):
    """an n-bit endpoint (p-bit included) to 8 bits"""
    return v if n >= 8 else (v << (8 - n)) | (v >> (2 * n - 8))


class Bits:
    def __init__(self, b=None):
        self.v, self.p = (int.from_bytes(b, "little") if b else 0), 0

    def take(self, n):
        r = (self.v >> self.p) & ((1 << n) - 1)
        self.p += n
        return r

    def put(self, v, n):
        assert 0 <= v < (1 << n) or n == 0
        self.v |= v << self.p
        self.p += n


def decode_block(b):
    """one block back to 16 RGBA texels; None for a mode this tool does not write"""
    s = Bits(b)
    mode = next((m for m in range(8) if (s.v >> m) & 1), 8)
    if mode == 8:
        return [(0, 0, 0, 0)] * 16  # no mode: transparent black, as the format says
    if mode not in MODES:
        return None
    ns, pb, rb, isb, cb, ab, epb, spb, ib, ib2 = MODES[mode]
    s.take(mode + 1)
    part, rot, isel = s.take(pb), s.take(rb), s.take(isb)
    ends = [[0, 0, 0, 255] for _ in range(2 * ns)]
    for c in range(3):
        for e in ends:
            e[c] = s.take(cb)
    if ab:
        for e in ends:
            e[3] = s.take(ab)
    p = [s.take(1) for _ in range(2 * ns)] if epb else [v for v in (s.take(1) for _ in range(ns)) for _ in (0, 1)] \
        if spb else [0] * (2 * ns)
    extra = 1 if epb or spb else 0
    for e, q in zip(ends, p):
        for c in range(3):
            e[c] = expand((e[c] << extra) | q if extra else e[c], cb + extra)
        if ab:
            e[3] = expand((e[3] << extra) | q if extra else e[3], ab + extra)
    mask = PART2[part] if ns == 2 else 0
    anchor = ANCHOR2[part] if ns == 2 else -1
    i1 = [s.take(ib - (i == 0 or i == anchor)) for i in range(16)]
    i2 = [s.take(ib2 - (i == 0)) for i in range(16)] if ib2 else i1
    w1, w2 = WEIGHTS[ib], WEIGHTS[ib2 or ib]
    out = []
    for i in range(16):
        e0, e1 = ends[2 * ((mask >> i) & 1)], ends[2 * ((mask >> i) & 1) + 1]
        cw, aw = (w2[i2[i]], w1[i1[i]]) if isel else (w1[i1[i]], w2[i2[i]])
        px = [interp(e0[c], e1[c], cw) for c in range(3)] + [interp(e0[3], e1[3], aw)]
        if rot:
            px[rot - 1], px[3] = px[3], px[rot - 1]
        out.append(tuple(px))
    return out


def pack(mode, part, isel, ends, pbits, i1, i2):
    """a block: ends the stored endpoints (2 a subset, each R G B [A]), pbits as the mode stores them"""
    ns, pb, rb, isb, cb, ab, epb, spb, ib, ib2 = MODES[mode]
    s = Bits()
    s.put(1 << mode, mode + 1)
    s.put(part, pb)
    s.put(0, rb)
    s.put(isel, isb)
    for c in range(3):
        for e in ends:
            s.put(e[c], cb)
    if ab:
        for e in ends:
            s.put(e[3], ab)
    for q in pbits:
        s.put(q, 1)
    anchor = ANCHOR2[part] if ns == 2 else -1
    for i in range(16):
        s.put(i1[i], ib - (i == 0 or i == anchor))
    if ib2:
        for i in range(16):
            s.put(i2[i], ib2 - (i == 0))
    assert s.p == 128
    return s.v.to_bytes(16, "little")


def axis(pts, wts, nch):
    """the weighted mean and main axis of the points (power iteration on their covariance)"""
    tw = sum(wts) or 1.0
    m = [sum(w * p[c] for p, w in zip(pts, wts)) / tw for c in range(nch)]
    cov = [[sum(w * (p[a] - m[a]) * (p[b] - m[b]) for p, w in zip(pts, wts)) for b in range(nch)] for a in range(nch)]
    v = [1.0] * nch
    k = max(range(nch), key=lambda c: cov[c][c])
    v[k] = 2.0
    for _ in range(8):
        v2 = [sum(cov[a][b] * v[b] for b in range(nch)) for a in range(nch)]
        n = math.sqrt(sum(x * x for x in v2))
        if n < 1e-9:
            break
        v = [x / n for x in v2]
    n = math.sqrt(sum(x * x for x in v)) or 1.0
    return m, [x / n for x in v]


def quant(e, bits, p):
    """an endpoint value 0..255 to its stored value with p-bit p (None: no p-bit), and what that decodes to"""
    if p is None:
        q = min((1 << bits) - 1, max(0, int(e * ((1 << bits) - 1) / 255.0 + 0.5)))
        return q, expand(q, bits)
    q = min((1 << bits) - 1, max(0, int((e * ((1 << (bits + 1)) - 1) / 255.0 - p) / 2.0 + 0.5)))
    return q, expand((q << 1) | p, bits + 1)


def quant_end(e, cb, ab, kind, alpha_fixed):
    """one endpoint (R G B [A] floats): kind None / 'each' (its own p-bit) / a given p-bit 0 or 1 (a subset's shared).
    With 'each' the p-bit that keeps the endpoint nearest; an alpha that must stay 0 or 255 picks it. Returns
    (stored values, decoded values, p-bit)"""
    nch = len(e)
    choices = (None,) if kind is None else (0, 1) if kind == "each" else (kind,)
    best = None
    for p in choices:
        st, de = [], []
        for c in range(nch):
            q, d = quant(e[c], cb if c < 3 else ab, p)
            st.append(q)
            de.append(d)
        if nch == 4 and alpha_fixed is not None and de[3] != alpha_fixed:
            continue
        err = sum((de[c] - e[c]) ** 2 * (WA if c == 3 else 1.0) for c in range(nch))
        if best is None or err < best[0]:
            best = (err, st, de, p)
    if best is None:  # the alpha cannot be kept exact with this p-bit: take the nearest
        return quant_end(e, cb, ab, kind, None)
    return best[1], best[2], best[3]


def assign(pts, wts, d0, d1, ib, nch):
    """each texel's best index between decoded endpoints d0 and d1; and the weighted error"""
    pal = [[interp(d0[c], d1[c], w) for c in range(nch)] for w in WEIGHTS[ib]]
    clear = nch == 4 and any(q[3] == 0 for q in pal)
    solid = nch == 4 and any(q[3] >= ALPHA_FULL for q in pal)
    idx, err = [], 0.0
    for p, w in zip(pts, wts):
        best, bi = None, 0
        for i, q in enumerate(pal):
            e = w * ((q[0] - p[0]) ** 2 + (q[1] - p[1]) ** 2 + (q[2] - p[2]) ** 2)
            if nch == 4:
                if clear and p[3] == 0 and q[3] or solid and p[3] == 255 and q[3] < ALPHA_FULL:
                    continue  # a texel of no alpha stays clear (no faint edge round the art), a full one nearly full
                e += WA * (q[3] - p[3]) ** 2
            if best is None or e < best:
                best, bi = e, i
        idx.append(bi)
        err += best
    return idx, err


def refit(pts, wts, idx, ib, nch, old):
    """the endpoints that fit the indices best (least squares, a channel at a time)"""
    f = [WEIGHTS[ib][i] / 64.0 for i in idx]
    out0, out1 = list(old[0]), list(old[1])
    for c in range(min(nch, 3)):
        a = b = d = r0 = r1 = 0.0
        for p, w, t in zip(pts, wts, f):
            a += w * (1 - t) * (1 - t)
            b += w * (1 - t) * t
            d += w * t * t
            r0 += w * (1 - t) * p[c]
            r1 += w * t * p[c]
        det = a * d - b * b
        if abs(det) < 1e-9:
            continue
        out0[c] = min(255.0, max(0.0, (r0 * d - r1 * b) / det))
        out1[c] = min(255.0, max(0.0, (r1 * a - r0 * b) / det))
    return out0, out1


def fit_subset(pts, wts, nch, cb, ab, kind, ib):
    """one subset on one line: (error, stored endpoints, p-bits, indices). kind as quant_end's ('shared' tries both).
    With alpha in the line its endpoints are the subset's least and largest alpha"""
    m, v = axis(pts, wts if nch == 3 else [w + 0.25 for w in wts], nch)
    ts = [sum((p[c] - m[c]) * v[c] for c in range(nch)) for p in pts]
    e0 = [min(255.0, max(0.0, m[c] + min(ts) * v[c])) for c in range(nch)]
    e1 = [min(255.0, max(0.0, m[c] + max(ts) * v[c])) for c in range(nch)]
    lo, hi = (min(p[3] for p in pts), max(p[3] for p in pts)) if nch == 4 else (255, 255)
    best = None
    for _ in range(3):
        if nch == 4:  # the lower alpha end to the least alpha, the other to the largest
            e0[3], e1[3] = (lo, hi) if e0[3] <= e1[3] else (hi, lo)
        for kinds in ((0, 0), (1, 1)) if kind == "shared" else ((kind, kind),):
            s0, d0, p0 = quant_end(e0, cb, ab, kinds[0], e0[3] if nch == 4 else None)
            s1, d1, p1 = quant_end(e1, cb, ab, kinds[1], e1[3] if nch == 4 else None)
            idx, err = assign(pts, wts, d0, d1, ib, nch)
            if best is None or err < best[0]:
                best = (err, (s0, s1), (p0, p1), idx, (d0, d1))
        e0, e1 = refit(pts, wts, best[3], ib, nch, (e0, e1))
    return nudge(pts, wts, nch, cb, ab, ib, best)


def nudge(pts, wts, nch, cb, ab, ib, best):
    """each stored endpoint value moved one step up and down, kept where the block decodes nearer"""
    err, ends, pb, idx, _ = best
    ends = [list(ends[0]), list(ends[1])]
    extra = 0 if pb[0] is None else 1
    for e in (0, 1):
        for c in range(nch):
            bits = cb if c < 3 else ab
            for step in (1, -1):
                v = ends[e][c] + step
                if not 0 <= v < (1 << bits):
                    continue
                trial = [list(ends[0]), list(ends[1])]
                trial[e][c] = v
                dec = [[expand((t[k] << extra) | pb[j] if extra else t[k], (cb if k < 3 else ab) + extra)
                        for k in range(nch)] for j, t in enumerate(trial)]
                if nch == 4 and any(d[3] != o[3] for d, o in zip(dec, best[4])):
                    continue  # the alpha endpoints stay the block's least and largest
                i2, e2 = assign(pts, wts, dec[0], dec[1], ib, nch)
                if e2 < err:
                    err, ends, idx, best = e2, trial, i2, (e2, trial, pb, i2, dec)
                    break
    return err, (ends[0], ends[1]), pb, idx, best[4]


def anchor_fix(fit, ib):
    """the anchor texel's index top bit is not stored: when it is set, the endpoints swap and the indices turn round"""
    err, (s0, s1), (p0, p1), idx, _ = fit
    if idx[0] >> (ib - 1):
        s0, s1, p0, p1 = s1, s0, p1, p0
        idx = [(1 << ib) - 1 - i for i in idx]
    return err, (s0, s1), (p0, p1), idx


def encode_six(pts, wts):
    """mode 6: one line through RGBA, 7-bit endpoints and a p-bit each, 4-bit indices"""
    err, ends, pb, idx = anchor_fix(fit_subset(pts, wts, 4, 7, 7, "each", 4), 4)
    return err, pack(6, 0, 0, list(ends), list(pb), idx, None)


def encode_split(mode, pts, wts):
    """modes 4 (index mode 0: colour 2-bit, alpha 3-bit) and 5: colour and alpha on lines of their own"""
    cb, ab, ib, ib2 = (5, 6, 2, 3) if mode == 4 else (7, 8, 2, 2)
    fit = fit_subset([p[:3] for p in pts], wts, 3, cb, 0, None, ib)
    cerr, (c0, c1), _, cidx = anchor_fix(fit, ib)
    al = [p[3] for p in pts]
    lo, hi = min(al), max(al)
    q0, d0 = quant(lo, ab, None)
    q1, d1 = quant(hi, ab, None)
    pal = [interp(d0, d1, w) for w in WEIGHTS[ib2]]
    aidx = [min(range(len(pal)), key=lambda i: abs(pal[i] - a)) for a in al]
    aerr = sum(WA * (pal[i] - a) ** 2 for i, a in zip(aidx, al))
    if aidx[0] >> (ib2 - 1):
        q0, q1 = q1, q0
        aidx = [(1 << ib2) - 1 - i for i in aidx]
    ends = [list(c0) + [q0], list(c1) + [q1]]
    return cerr + aerr, pack(mode, 0, 0, ends, [], cidx, aidx)


def partitions(pts, wts, nch):
    """the 64 partitions of two subsets, best first by how well each half lies on one line (its spread off its main
    axis)"""
    q = []
    for p, w in zip(pts, wts):
        cw = [w] * 3 + [WA] * (nch - 3)
        q.append((w, [cw[c] * p[c] for c in range(nch)],
                  [cw[a] * p[a] * p[b] for a in range(nch) for b in range(a, nch)]))
    pairs = [(a, b) for a in range(nch) for b in range(a, nch)]

    def spread(sel):
        n = sum(q[i][0] for i in sel) or 1e-9
        s = [sum(q[i][1][c] for i in sel) for c in range(nch)]
        ss = [sum(q[i][2][k] for i in sel) for k in range(len(pairs))]
        cov = [[0.0] * nch for _ in range(nch)]
        for k, (a, b) in enumerate(pairs):
            cov[a][b] = cov[b][a] = ss[k] - s[a] * s[b] / n
        v = [1.0] * nch
        lam = 0.0
        for _ in range(6):
            v2 = [sum(cov[a][b] * v[b] for b in range(nch)) for a in range(nch)]
            lam = math.sqrt(sum(x * x for x in v2))
            if lam < 1e-9:
                break
            v = [x / lam for x in v2]
        return sum(cov[c][c] for c in range(nch)) - lam

    got = []
    for k, m in enumerate(PART2):
        one = [i for i in range(16) if (m >> i) & 1]
        zero = [i for i in range(16) if not (m >> i) & 1]
        got.append((spread(zero) + spread(one), k))
    got.sort()
    return [k for _, k in got]


def encode_two(mode, part, pts, wts):
    """modes 1, 3 (colour, the block opaque) and 7 (RGBA): two subsets"""
    ns, pb, rb, isb, cb, ab, epb, spb, ib, ib2 = MODES[mode]
    nch = 4 if ab else 3
    m = PART2[part]
    ends, pbits, idx, err = [None] * 4, [0] * 4, [0] * 16, 0.0
    for sub in (0, 1):
        sel = [i for i in range(16) if ((m >> i) & 1) == sub]
        fit = fit_subset([pts[i][:nch] for i in sel], [wts[i] for i in sel], nch, cb, ab,
                         "shared" if spb else "each", ib)
        e, (s0, s1), (p0, p1), sidx, _ = fit
        anchor = sel[0] if sub == 0 else ANCHOR2[part]
        if sidx[sel.index(anchor)] >> (ib - 1):
            s0, s1, p0, p1 = s1, s0, p1, p0
            sidx = [(1 << ib) - 1 - i for i in sidx]
        ends[2 * sub], ends[2 * sub + 1] = s0, s1
        pbits[2 * sub], pbits[2 * sub + 1] = p0, p1
        for i, j in zip(sel, sidx):
            idx[i] = j
        err += e
    return err, pack(mode, part, 0, ends, pbits[0::2] if spb else pbits, idx, None)


def alpha_off(b, pts):
    """the largest alpha error of a block's bytes against its texels"""
    return max(abs(q[3] - p[3]) for q, p in zip(decode_block(b), pts))


def block_error(b, pts, wts):
    """the weighted error of a block's bytes against its texels, as assign counts it"""
    return sum(w * sum((q[c] - p[c]) ** 2 for c in range(3)) + WA * (q[3] - p[3]) ** 2
               for q, p, w in zip(decode_block(b), pts, wts))


def encode(px, aim, parts=TRY_PARTS):
    """one block of 16 straight RGBA texels; aim: the colour a texel of no alpha should take; parts: how many of the
    partitions to try in full. A block whose nearest try leaves a texel's alpha off by more than ALPHA_NEAR is tried
    again with every partition and with the alpha weighed twice as much, and takes the nearest try within it"""
    global WA
    if not any(p[3] for p in px):
        return (0x10).to_bytes(16, "little")  # mode 4, every endpoint 0: transparent black
    pts = [p if p[3] else tuple(aim) + (0,) for p in px]
    wts = [max(p[3], 8) / 255.0 for p in pts]
    opaque = all(p[3] == 255 for p in pts)
    tries = [encode_six(pts, wts)]
    if not opaque:
        tries += [encode_split(4, pts, wts), encode_split(5, pts, wts)]
    best = min(tries, key=lambda t: t[0])
    if best[0] > TRY_TWO:
        for part in partitions(pts, wts, 3 if opaque else 4)[:parts]:
            for mode in ((1, 3) if opaque else (7,)):
                t = encode_two(mode, part, pts, wts)
                if t[0] < best[0]:
                    best = t
    if alpha_off(best[1], pts) <= ALPHA_NEAR:
        return best[1]
    given, found = WA, [best[1]]
    try:
        for WA in (given, 2 * given):
            found += [encode_six(pts, wts)[1]] + ([] if opaque else [encode_split(4, pts, wts)[1],
                                                                      encode_split(5, pts, wts)[1]])
            found += [encode_two(mode, part, pts, wts)[1] for part in range(len(PART2))
                      for mode in ((1, 3) if opaque else (7,))]
    finally:
        WA = given
    near = [b for b in found if alpha_off(b, pts) <= ALPHA_NEAR]
    return min(near, key=lambda b: block_error(b, pts, wts)) if near else best[1]


# --- the tiling ------------------------------------------------------------------------------------------------------

def where(bx, by):
    """the byte offset of block (bx, by)"""
    e = 0
    for bit, (axis_, k) in enumerate(ORDER):
        if ((bx if axis_ == "x" else by) >> k) & 1:
            e |= 1 << bit
    return (((by // TILE) * (BW // TILE) + bx // TILE) * 256 + e) * 16


def texels(img, aim, enc=None):
    """img: H rows of W (r, g, b, a) -> the texture's bytes, each block by enc (encode, or encode_pink)"""
    enc = enc or encode
    out = bytearray(BYTES)
    for by in range(BH):
        for bx in range(-(-W // 4)):
            px = [img[by * 4 + i // 4][bx * 4 + i % 4] if bx * 4 + i % 4 < W else (0, 0, 0, 0) for i in range(16)]
            out[where(bx, by):where(bx, by) + 16] = enc(px, aim)
    return bytes(out)


def decode(data, what):
    """the texture's bytes -> H rows of W (r, g, b, a); checks the size and the padding"""
    if len(data) != BYTES:
        sys.exit(f"gen_pause_image.py: {what}: {len(data)} bytes, the texture has {BYTES}")
    img = [[None] * W for _ in range(H)]
    for by in range(BH):
        for bx in range(BW):
            b = data[where(bx, by):where(bx, by) + 16]
            if bx * 4 >= W:
                if any(b):
                    sys.exit(f"gen_pause_image.py: {what}: a padding block is not zero")
                continue
            px = decode_block(b)
            if px is None:
                sys.exit(f"gen_pause_image.py: {what}: block {bx}, {by} does not decode")
            for i, p in enumerate(px):
                if bx * 4 + i % 4 < W:
                    img[by * 4 + i // 4][bx * 4 + i % 4] = p
    return img


def compare(img, src, what):
    """decoded against the source: alpha 0 exact, 255 at least ALPHA_FULL; (PSNR of the colour where the source is
    opaque, the alpha's largest error, the least alpha where the source is opaque)"""
    se, n, worst, full = 0, 0, 0, 255
    for y in range(H):
        for x in range(W):
            p, s = img[y][x], src[y][x]
            if s[3] == 0 and p[3] or s[3] == 255 and p[3] < ALPHA_FULL:
                sys.exit(f"gen_pause_image.py: {what}: texel {x}, {y} has alpha {p[3]}, not {s[3]}")
            worst = max(worst, abs(p[3] - s[3]))
            full = min(full, p[3]) if s[3] == 255 else full
            if s[3] == 255:
                se += sum((p[c] - s[c]) ** 2 for c in range(3))
                n += 3
    psnr = 10 * math.log10(255 * 255 / (se / n)) if se else 99.0
    return psnr, worst, full


# --- the pictures ----------------------------------------------------------------------------------------------------

def mark_line(top):
    """the sunset mark on one line, as wide as the one-line outline mark (pink_line: x 1..249 with its outline; its
    letters sit closer, so they are about 73 texels high), its outline's top at row top; and the letters' height in
    texels"""
    polys, lefts = gen_sunset.letters()
    line = gen_sunset.LINE_W
    unit = LINE_WIDE / (max(x for p in polys for x, _ in p) - lefts[0] + 2 * line)
    return straight(*gen_sunset.render(W, H, unit, LINE_LEFT + (line - lefts[0]) * unit, top + line * unit)), 100 * unit


def straight(colour, alpha):
    """gen_sunset's picture (colours multiplied by the alpha) in straight RGBA, H rows of W"""
    img = []
    for y in range(H):
        row = []
        for x in range(W):
            k = y * W + x
            a = int(alpha[k] * 255 + 0.5)
            if a == 0:
                row.append((0, 0, 0, 0))
                continue
            row.append(tuple(min(255, max(0, int(colour[k][c] / alpha[k] + 0.5))) for c in range(3)) + (a,))
        img.append(row)
    return img


def font():
    import runpy
    return runpy.run_path(os.path.join(HERE, "gen_font.py"))


def cover(polys):
    """alpha 0..255 of each texel: the share of its SS x SS samples inside an odd number of shapes (even-odd)"""
    a = [[0] * W for _ in range(H)]
    edges = [(p[i], p[(i + 1) % len(p)]) for p in polys for i in range(len(p))]
    ys = [y for p in polys for _, y in p]
    for ty in range(max(0, int(min(ys)) - 1), min(H, int(max(ys)) + 2)):
        count = [0] * W
        for j in range(SS):
            py = ty + (j + 0.5) / SS
            xs = sorted(ax + (py - ay) * (bx - ax) / (by - ay) for (ax, ay), (bx, by) in edges if (ay > py) != (by > py))
            for k in range(0, len(xs) - 1, 2):  # inside between each pair of crossings
                lo, hi = xs[k], xs[k + 1]
                for tx in range(max(0, int(lo) - 1), min(W, int(hi) + 2)):
                    for i in range(SS):
                        if lo < tx + (i + 0.5) / SS < hi:
                            count[tx] += 1
        for tx in range(W):
            a[ty][tx] = round(255 * count[tx] / (SS * SS))
    return a


def line_unit():
    """texels a design unit of the one-line mark: FGNG 249 texels wide (letters 70 high), as it was before"""
    return LINE_WIDE / max(x for p in font()["mark_letters"]() for x, _ in p)


def pink_line(top):
    """the one-line outline mark FGNG as it was before (x 1..249, letters 70 high, stroke 3.8), its top at row top; its
    letters' height and stroke in texels"""
    f = font()
    unit = line_unit()
    polys = [[(LINE_LEFT + x * unit, top + y * unit) for x, y in p] for p in f["mark_letters"]()]
    stroke = 3.8
    a = cover(polys + [f["inset"](p, stroke) for p in polys])
    return [[COLOUR + (v,) if v else (0, 0, 0, 0) for v in row] for row in a], 100 * unit, stroke


PINK_ENDS = (31, 31, 16, 16, 21, 22)   # R0 R1 G0 G1 B0 B1 in 5 bits: with colour index 1, 255 132 176 exactly


def encode_pink(px, aim=None):
    """one block of the pink mark in mode 4: the colour fixed, the alpha from its 16 values"""
    al = [p[3] for p in px]
    if not any(al):
        return (0x10).to_bytes(16, "little")  # mode 4, every endpoint 0: transparent black
    best = None
    for lo6 in range(max(0, (min(al) >> 2) - 1), min(63, (min(al) >> 2) + 1) + 1):
        for hi6 in range(max(0, (max(al) >> 2) - 1), min(63, (max(al) >> 2) + 1) + 1):
            if hi6 < lo6 or (min(al) == 0 and lo6) or (max(al) == 255 and hi6 != 63):
                continue  # a texel with no cover stays transparent and a full one full: no faint edge round the art
            e0, e1 = expand(lo6, 6), expand(hi6, 6)
            idx = [min(range(8), key=lambda i: abs(interp(e0, e1, WEIGHTS[3][i]) - v)) for v in al]
            err = max(abs(interp(e0, e1, WEIGHTS[3][i]) - v) for i, v in zip(idx, al))
            if best is None or err < best[0]:
                best = (err, lo6, hi6, idx)
    _, lo6, hi6, idx = best
    if idx[0] >= 4:  # the anchor's top bit is not stored: the endpoints swap, the indices turn round
        lo6, hi6, idx = hi6, lo6, [7 - i for i in idx]
    ends = [[PINK_ENDS[0], PINK_ENDS[2], PINK_ENDS[4], lo6], [PINK_ENDS[1], PINK_ENDS[3], PINK_ENDS[5], hi6]]
    return pack(4, 0, 0, ends, [], [1] * 16, idx)


def check_pink(img, src, what):
    """the pink mark decoded: its colour exact wherever alpha is above 0, alpha 0 and 255 exact, any alpha within 20"""
    worst = 0
    for y in range(H):
        for x in range(W):
            p, s = img[y][x], src[y][x]
            if p[3] and p[:3] != COLOUR:
                sys.exit(f"gen_pause_image.py: {what}: texel {x}, {y} decodes to {p}")
            if s[3] in (0, 255) and p[3] != s[3]:
                sys.exit(f"gen_pause_image.py: {what}: texel {x}, {y} has alpha {p[3]}, not {s[3]}")
            worst = max(worst, abs(p[3] - s[3]))
    if worst > 20:
        sys.exit(f"gen_pause_image.py: {what}: alpha off by {worst}")
    return worst


def card():
    img = [[(0, 0, 0, 0)] * W for _ in range(H)]
    x0, y0, w, h = VI_BOX
    for y in range(y0, y0 + h):
        for x in range(x0, x0 + w):
            img[y][x] = COLOUR + (128,)
    for x in range(W):
        img[0][x] = img[H - 1][x] = COLOUR + (255,)
    for y in range(H):
        img[y][0] = img[y][W - 1] = COLOUR + (255,)
    return img


def box(img):
    xs = [x for row in img for x, p in enumerate(row) if p[3]]
    ys = [y for y, row in enumerate(img) if any(p[3] for p in row)]
    return min(xs), max(xs), min(ys), max(ys)


def preview(imgs, path, bg=PANEL, scale=1, gap=8):
    """decoded textures side by side over the panel's colour (straight alpha), each pixel scale x scale"""
    w = len(imgs) * (W * scale + gap) + gap
    h = H * scale + 2 * gap
    rgb = bytearray(bytes(bg) * (w * h))
    for n, img in enumerate(imgs):
        x0 = gap + n * (W * scale + gap)
        for y in range(H):
            for x in range(W):
                r, g, b, a = img[y][x]
                c = bytes(int((v * a + k * (255 - a)) / 255 + 0.5) for v, k in zip((r, g, b), bg))
                for dy in range(scale):
                    o = ((gap + y * scale + dy) * w + x0 + x * scale) * 3
                    rgb[o:o + 3 * scale] = c * scale
    gen_sunset.write_png(path, w, h, bytes(rgb))


def line_picture(look, s, top):
    """the one-line mark in a look ("pink" or "sunset") with its top at row top, checked for the quad grown s times (1:
    the plain quad): its bytes, the picture decoded from them and a line about it"""
    name = f"{look} one line" + (f" for {s}x" if s > 1 else "")
    if look == "pink":
        src, ink, _ = pink_line(top)
    else:
        src, ink = mark_line(top)
    x0, x1, y0, y1 = box(src)
    bottom = QUAD_AT[1] + (y1 + 1) * TEXEL_PX * s
    right = QUAD_AT[0] + (x1 + 1) * TEXEL_PX * s
    if not 69 <= ink <= 74 or y0 < top - 1 or bottom > MAP_ROW or right > PANEL_W or x0 < LINE_LEFT - 1:
        sys.exit(f"gen_pause_image.py: {name}: the mark is at x {x0}..{x1}, y {y0}..{y1}, its letters {ink:.1f} "
                 f"texels high: on screen down to y {bottom:.0f} and right to x {right:.0f} px")
    if look == "pink":
        data = texels(src, COLOUR, encode_pink)
        img = decode(data, name)
        got = f"alpha within {check_pink(img, src, name)}"
    else:
        data = texels(src, gen_sunset.LINE)
        img = decode(data, name)
        psnr, worst, full = compare(img, src, name)
        if psnr < PSNR_FLOOR:  # once more with every partition tried in full: slower, a little nearer
            data = texels(src, gen_sunset.LINE, lambda px, aim: encode(px, aim, len(PART2)))
            img = decode(data, name)
            psnr, worst, full = compare(img, src, name)
        if psnr < PSNR_FLOOR or worst > ALPHA_NEAR:
            sys.exit(f"gen_pause_image.py: {name}: PSNR {psnr:.2f} dB where it is opaque (at least {PSNR_FLOOR}), "
                     f"alpha off by {worst} (at most {ALPHA_NEAR})")
        got = f"PSNR {psnr:.1f} dB where opaque, alpha within {worst}, at least {full} where opaque"
    return data, img, (f"{name}: FGNG at x {x0}..{x1}, y {y0}..{y1}, letters {ink:.1f} texels high, on screen letters "
                       f"about {ink * TEXEL_PX * s:.0f} px high, down to y {bottom:.0f} ({got})")


def main():
    outs = [a for a in sys.argv[1:] if not a.startswith("-")]
    if "--preview" in sys.argv:
        outs.remove(sys.argv[sys.argv.index("--preview") + 1])
    if len(outs) != 7:
        sys.exit(__doc__)
    made = [line_picture(look, 1, LINE_TOP) for look in ("pink", "sunset")]
    c = card()
    test = texels(c, COLOUR, encode_pink)
    cimg = decode(test, "card")
    cworst = check_pink(cimg, c, "card")
    made.append((test, cimg, f"the test card (alpha within {cworst})"))
    for look in ("pink", "sunset"):
        for s, top in sorted(SCALED.items()):
            made.append(line_picture(look, s, top))
    for path, (data, _, _) in zip(outs, made):
        with open(path, "wb") as f:
            f.write(data)
    if "--preview" in sys.argv:  # the marks as decoded from their bytes, for a person to look at
        preview([m[1] for m in made[:2] + made[3:]], sys.argv[sys.argv.index("--preview") + 1])
    print("; ".join(f"{path}: {m[2]}" for path, m in zip(outs, made)))


if __name__ == "__main__":
    main()
