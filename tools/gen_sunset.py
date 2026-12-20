#!/usr/bin/env python3
"""gen_sunset.py - the sunset look of NG's start-screen mark (setting intro_style 1), drawn here and made at build time.

  gen_sunset.py <out.bin> [--preview <out.png>]       the picture for the text pass (core/text.c, shaders/text/text.comp)
  gen_sunset.py --png <out.png> [--size WxH]          the same scene drawn at any size, for a person to look at

The mark FGNG as bold filled capitals with a sunset inside them, on nothing (the frame shows through around them). The
letters are the outline mark's own (tools/gen_font.py mark_letters: NG's geometric capitals), set closer together.
Inside them one scene: a sky from deep violet at the top through magenta and hot pink to orange and gold at the
horizon; a large pale sun low in the N with a soft glow; a low far shore on the horizon with a few small far palms,
hazy and lighter; a sea from gold at the horizon through peach and rose to deep violet, with thin ripple lines and a
broken trail of light under the sun; three near palms of different heights and leans, nearly black, each a little
different in tone: in the F, in the N before the sun, in the last G. A thin pale line runs round every letter, so the
letters read first even where a palm crosses them. A part of a palm (one frond, or a trunk with its crown) shows in the
letter it grows from, and in another letter only when that letter holds a good share of it: no lone frond tips across
a gap.

The picture (<out.bin>, core/text.h TEXT_PICTURE_*): PIC_W x PIC_H texels of one byte, an index into 256 colours.
  word 0   PIC_MAGIC
  word 1   PIC_W | PIC_H << 16
  word 2   the colours in use
  word 3   0
  word 4   256 colours, RGBA8 (red in the low byte), the colour already multiplied by its alpha
  word 260 the indexes, row after row, four a word from the low byte
Index 0 and 1 are clear (alpha 0). 0 means also "nothing of the picture within PIC_CLEAR texels": the pass measures
the game's black screen only there (the intro's rule: never under what NG draws). The colours are found by a median cut
of the picture's own colours, the picture dithered onto them (Floyd-Steinberg), so its gradients do not band.
The picture's texel is half a layout texel at 4K: 1:1 on a 1080p frame, two frame texels at 4K (the pass reads it
bilinear). Its letters stand as high as the outline mark's in the intro.

Everything is drawn here by code, Python standard library only: polygons filled with a scanline rasteriser (8 rows a
pixel, exact coverage along each row), the PNG written with zlib and struct. Nothing of any game or company is drawn.
"""
import math
import os
import random
import struct
import sys
import zlib
from array import array

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True  # no __pycache__ in the tree from the import below
import gen_font  # noqa: E402  (the mark's letters)

PIC_MAGIC = 0x3150474E        # "NGP1"; core/text.h TEXT_PICTURE_MAGIC
PIC_W, PIC_H = 564, 180       # core/text.h TEXT_PICTURE_W, TEXT_PICTURE_H
PIC_INK = 160                 # the letters' height in texels (as the outline mark's: 64 of its field's 72 rows)
PIC_CLEAR = 3                 # texels: index 0 only this far from anything the picture draws
PIC_BYTES = 16 + 1024 + PIC_W * PIC_H  # core/text.h TEXT_PICTURE_BYTES

GAP = 9.0                     # design units between two letters (the outline mark's 14.5 is wide for filled letters)

# the sky, the letters' top (0) to the horizon (1): deep violet, magenta, hot pink, orange, gold
SKY = [(0.00, (34, 10, 72)), (0.28, (104, 20, 122)), (0.52, (214, 38, 128)), (0.74, (255, 98, 82)),
       (0.90, (255, 160, 70)), (1.00, (255, 214, 110))]
# the sea, the horizon (0) to the letters' bottom (1): gold, peach, coral, rose, deep violet
SEA = [(0.00, (255, 200, 118)), (0.14, (250, 150, 104)), (0.36, (214, 86, 118)), (0.64, (126, 38, 110)),
       (1.00, (40, 12, 66))]
SUN_IN, SUN_EDGE = (255, 246, 214), (255, 214, 170)
GLOW = (255, 190, 140)
LIGHT = (255, 226, 178)       # the sun's light on the water
FAR = (112, 34, 84)           # the far shore and its palms, a warm plum (hazed further towards the sky)
NEAR = [(36, 8, 48), (20, 5, 34), (50, 12, 62)]  # the three near palms: the one before the sun the darkest
LINE = (255, 226, 236)        # the letters' outline

HORIZON = 76.0                # design units: 0 = the letters' top, 100 = their bottom
SUN_DX, SUN_Y, SUN_R = 30.0, 60.0, 36.0  # the sun: its middle from the N's left edge, its height, its radius
LINE_W = 0.8                  # the outline's width in design units
SUB = 8                       # rows sampled a pixel
KEEP_SHARE = 0.45             # the share of a palm's part a letter other than its home must hold to show it


def write_png(path, w, h, rgb, alpha=None):
    """rgb: w * h * 3 bytes; with alpha (w * h bytes) an RGBA picture"""
    if alpha is None:
        raw = b"".join(b"\x00" + bytes(rgb[y * w * 3:(y + 1) * w * 3]) for y in range(h))
        kind = 2
    else:
        rows = []
        for y in range(h):
            row = bytearray(w * 4)
            row[0::4], row[1::4], row[2::4] = rgb[y * w * 3:(y + 1) * w * 3:3], rgb[y * w * 3 + 1:(y + 1) * w * 3:3], \
                rgb[y * w * 3 + 2:(y + 1) * w * 3:3]
            row[3::4] = alpha[y * w:(y + 1) * w]
            rows.append(b"\x00" + bytes(row))
        raw, kind = b"".join(rows), 6

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, kind, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def area(poly):
    return 0.5 * sum(poly[i - 1][0] * poly[i][1] - poly[i][0] * poly[i - 1][1] for i in range(len(poly)))


def raster(polys, w, h):
    """coverage 0..1 of the union of the polygons (pixel coordinates), w * h floats. Nonzero winding with every
    polygon turned the same way, so overlapping polygons join"""
    buckets = [[] for _ in range(h)]
    for poly in polys:
        if area(poly) < 0:
            poly = poly[::-1]
        for i in range(len(poly)):
            (x0, y0), (x1, y1) = poly[i - 1], poly[i]
            if y0 == y1:
                continue
            d = 1 if y1 > y0 else -1
            if y0 > y1:
                x0, y0, x1, y1 = x1, y1, x0, y0
            e = (y0, y1, x0, (x1 - x0) / (y1 - y0), d)
            for r in range(max(0, int(y0)), min(h - 1, int(y1)) + 1):
                buckets[r].append(e)
    cov = array("f", bytes(4 * w * h))
    for r in range(h):
        edges = buckets[r]
        if not edges:
            continue
        row = [0.0] * (w + 2)
        run = [0.0] * (w + 2)
        for s in range(SUB):
            y = r + (s + 0.5) / SUB
            xs = sorted((x0 + (y - y0) * k, d) for y0, y1, x0, k, d in edges if y0 <= y < y1)
            wind, start = 0, 0.0
            for x, d in xs:
                if wind == 0:
                    start = x
                wind += d
                if wind == 0:
                    a, b = max(0.0, start), min(float(w), x)
                    if b <= a:
                        continue
                    ia, ib = int(a), int(b)
                    if ia == ib:
                        row[ia] += (b - a) / SUB
                    else:
                        row[ia] += (ia + 1 - a) / SUB
                        if ib < w:
                            row[ib] += (b - ib) / SUB
                        run[ia + 1] += 1.0 / SUB
                        run[ib] -= 1.0 / SUB
        acc, o = 0.0, r * w
        for x in range(w):
            acc += run[x]
            v = row[x] + acc
            cov[o + x] = 1.0 if v > 1.0 else v
    return cov


def outset(poly, s):
    """poly moved out by s on every side, corners mitred (cut at 2 s): for the outline round a letter"""
    k = 1.0 if area(poly) > 0 else -1.0
    n = len(poly)
    out = []
    for i in range(n):
        p0, p1, p2 = poly[i - 1], poly[i], poly[(i + 1) % n]
        d0 = (p1[0] - p0[0], p1[1] - p0[1])
        d1 = (p2[0] - p1[0], p2[1] - p1[1])
        l0, l1 = math.hypot(*d0) or 1.0, math.hypot(*d1) or 1.0
        n0 = (d0[1] / l0 * k, -d0[0] / l0 * k)  # outwards
        n1 = (d1[1] / l1 * k, -d1[0] / l1 * k)
        m = (n0[0] + n1[0], n0[1] + n1[1])
        ml = math.hypot(*m)
        if ml < 1e-6:
            out.append((p1[0] + n0[0] * s, p1[1] + n0[1] * s))
            continue
        cos_half = ml / 2  # the cosine of half the turn between the two sides
        if cos_half < 0.5:  # sharp corner: two points, the mitre cut at 2 s
            out.append((p1[0] + n0[0] * s, p1[1] + n0[1] * s))
            out.append((p1[0] + n1[0] * s, p1[1] + n1[1] * s))
        else:
            out.append((p1[0] + m[0] / ml * s / cos_half, p1[1] + m[1] / ml * s / cos_half))
    return out


def letters():
    """FGNG as closed polygons in design units (tools/gen_font.py mark_letters), GAP apart, and each letter's left edge"""
    out, lefts = [], []
    for i, poly in enumerate(gen_font.mark_letters()):
        shift = i * (gen_font.LOGO_GAP - GAP)
        out.append([(x - shift, y) for x, y in poly])
        lefts.append(min(x for x, _ in out[-1]))
    return out, lefts


# --- the palms: drawn in design units, then moved into pixels with the letters ------------------------------------

def tapered(path, w0, w1, bumps=0, bump_h=0.0):
    """a stroke along path (points) from width w0 to w1, as one polygon; bumps: notches along it (a trunk's rings)"""
    left, right = [], []
    n = len(path)
    for i, p in enumerate(path):
        a, b = path[max(0, i - 1)], path[min(n - 1, i + 1)]
        dx, dy = b[0] - a[0], b[1] - a[1]
        ln = math.hypot(dx, dy) or 1.0
        nx, ny = -dy / ln, dx / ln
        t = i / (n - 1)
        wd = (w0 + (w1 - w0) * t) / 2
        if bumps:
            ph = (t * bumps) % 1.0
            wd *= 1.0 + bump_h * (1.0 - ph) ** 3  # each ring wide at its top, narrowing down to the next
        left.append((p[0] + nx * wd, p[1] + ny * wd))
        right.append((p[0] - nx * wd, p[1] - ny * wd))
    return left + right[::-1]


def bezier(p0, p1, p2, n):
    return [((1 - t) ** 2 * p0[0] + 2 * (1 - t) * t * p1[0] + t * t * p2[0],
             (1 - t) ** 2 * p0[1] + 2 * (1 - t) * t * p1[1] + t * t * p2[1]) for t in (i / (n - 1) for i in range(n))]


def frond(c, angle, length, sag, leaf, rnd):
    """one frond from the crown c: a spine that leaves at angle (degrees, 0 = right, -90 = up) and bends down under
    its weight (sag), leaflets on both sides along it, longest in its middle, pointing forward and down"""
    polys = []
    v = (math.cos(math.radians(angle)), math.sin(math.radians(angle)))
    p, spine, steps = c, [c], 28
    step = length / steps
    for _ in range(steps):
        v = (v[0], v[1] + sag * step / length * 1.3)
        ln = math.hypot(*v)
        v = (v[0] / ln, v[1] / ln)
        p = (p[0] + v[0] * step, p[1] + v[1] * step)
        spine.append(p)
    polys.append(tapered(spine, 1.3, 0.25))
    for i in range(3, steps + 1):
        t = i / steps
        q = spine[i]
        a, b = spine[i - 1], spine[min(steps, i + 1)]
        dx, dy = b[0] - a[0], b[1] - a[1]
        ln = math.hypot(dx, dy)
        dx, dy = dx / ln, dy / ln
        ll = leaf * (0.35 + 0.65 * math.sin(math.pi * min(1.0, t * 1.05)) ** 0.6) * (0.9 + 0.2 * rnd.random())
        for side in (1, -1):
            turn = math.radians(side * (46 - 22 * t))
            lx = dx * math.cos(turn) - dy * math.sin(turn)
            ly = dx * math.sin(turn) + dy * math.cos(turn)
            ly += 0.95  # the leaflets hang
            lnn = math.hypot(lx, ly)
            lx, ly = lx / lnn, ly / lnn
            tip = (q[0] + lx * ll, q[1] + ly * ll)
            mid = (q[0] + lx * ll * 0.35, q[1] + ly * ll * 0.35)
            wdt = 0.42 + 0.22 * (1 - t)
            polys.append([(q[0] + dx * 0.35, q[1] + dy * 0.35), (mid[0] - ly * wdt, mid[1] + lx * wdt), tip,
                          (mid[0] + ly * wdt, mid[1] - lx * wdt), (q[0] - dx * 0.35, q[1] - dy * 0.35)])
    return polys


def palm(base, crown, lean, w0, fronds, seed):
    """a near palm as parts, each a list of polygons: the trunk with its crown's knot, then one part a frond. A curved
    trunk from base to crown, bowed sideways by lean, tapering, ringed"""
    rnd = random.Random(seed)
    mid = ((base[0] + crown[0]) / 2, (base[1] + crown[1]) / 2)
    dx, dy = crown[0] - base[0], crown[1] - base[1]
    ln = math.hypot(dx, dy)
    ctrl = (mid[0] - dy / ln * lean, mid[1] + dx / ln * lean)
    path = bezier(base, ctrl, crown, 60)
    trunk = [tapered(path, w0, w0 * 0.55, bumps=int(ln / 3.2), bump_h=0.16),
             [(crown[0] + 2.6 * math.cos(a / 12 * 2 * math.pi), crown[1] + 2.0 * math.sin(a / 12 * 2 * math.pi))
              for a in range(12)]]
    parts = [trunk]
    for angle, length, sag in fronds:
        parts.append(frond(crown, angle + rnd.uniform(-4, 4), length * rnd.uniform(0.94, 1.06), sag, 8.5, rnd))
    return parts


def far_palm(foot, height, lean, size, seed):
    """a small far palm as one part: a thin curved trunk and a crown of six or seven leaf-shaped fronds (no leaflets:
    at its size they would be a blur)"""
    rnd = random.Random(seed)
    top = (foot[0] + lean, foot[1] - height)
    ctrl = (foot[0] + lean * 0.15, foot[1] - height * 0.5)
    path = bezier(foot, ctrl, top, 24)
    polys = [tapered(path, 1.5, 0.8)]
    n = rnd.choice((6, 7))
    for f in range(n):
        ang = math.radians(-90 + (f + 0.5 - n / 2) / n * 290 + rnd.uniform(-10, 10))
        ln = size * rnd.uniform(0.8, 1.1) * (0.75 if abs(math.cos(ang)) < 0.35 else 1.0)
        droop = ln * (0.2 + 0.6 * abs(math.cos(ang)))
        p1 = (top[0] + math.cos(ang) * ln * 0.55, top[1] + math.sin(ang) * ln * 0.55)
        p2 = (top[0] + math.cos(ang) * ln * 0.95, top[1] + math.sin(ang) * ln * 0.75 + droop)
        spine = bezier(top, p1, p2, 14)
        polys.append(tapered_leaf(spine, size * 0.17))
    return polys


def tapered_leaf(spine, wmax):
    """a leaf along spine: widest a third of the way out, pointed at its end"""
    m = len(spine) - 1
    left, right = [], []
    for i, (x, y) in enumerate(spine):
        a, b = spine[max(0, i - 1)], spine[min(m, i + 1)]
        dx, dy = b[0] - a[0], b[1] - a[1]
        n = math.hypot(dx, dy) or 1.0
        wd = (wmax * math.sin(math.pi * min(1.0, i / m * 1.25 + 0.05)) ** 0.8 + 0.25) / 2
        left.append((x - dy / n * wd, y + dx / n * wd))
        right.append((x + dy / n * wd, y - dx / n * wd))
    return left + right[::-1]


def shore(x0, x1):
    """the far shore: a low uneven strip along the horizon"""
    pts = [(x0, HORIZON + 0.6)]
    n = int((x1 - x0) / 2.0)
    for i in range(n + 1):
        x = x0 + (x1 - x0) * i / n
        bump = 0.9 + 0.7 * math.sin(x / 23.0) + 0.5 * math.sin(x / 7.3 + 1.3) + 0.35 * math.sin(x / 3.1)
        pts.append((x, HORIZON - max(0.15, bump)))
    pts.append((x1, HORIZON + 0.6))
    return [pts]


def scene_parts(lefts):
    """the palms: (near parts, far parts), each a list of (layer, part, root); layer: 0..2 a near palm, 3 the far
    shore, 4 a far palm; root: where the part grows from (a near palm's crown, a far palm's foot).
    lefts: the letters' left edges (F, G, N, G)"""
    f, g1, n, g2 = lefts
    near = []
    for k, (base, crown, lean, w0, fronds, seed) in enumerate((
            ((f + 4, 118), (f + 40, 50), -8, 5.4,  # the short one: crown in the F's middle bar
             [(-174, 28, 0.8), (-148, 30, 0.7), (-50, 34, 0.6), (-20, 40, 0.5),
              (2, 50, 0.6), (20, 46, 0.8), (164, 24, 1.0), (40, 30, 1.0), (140, 18, 0.9)], 1),
            ((n + 17, 118), (n + 12, 12), 5, 6.6,  # the tall one: crown in the N's left stem, over the sun
             [(-172, 50, 0.25), (-150, 44, 0.45), (-124, 28, 0.7), (-88, 26, 0.8), (-52, 34, 0.9),
              (-18, 38, 1.0), (166, 44, 0.7), (14, 34, 1.1), (58, 22, 0.9), (130, 24, 0.9)], 2),
            ((g2 - 7.5, 118), (g2 + 22.5, 24), -7, 6.0,  # the middle one: crown in the last G's shoulder
             [(-176, 46, 0.4), (-154, 42, 0.5), (-122, 26, 0.7), (-86, 26, 0.8), (-52, 32, 0.9), (-20, 36, 1.0),
              (164, 44, 0.6), (12, 32, 1.1), (60, 22, 0.9), (128, 22, 0.9)], 3))):
        near += [(k, p, crown) for p in palm(base, crown, lean, w0, fronds, seed)]
    far = [(3, shore(f - 4, g2 + 90), None)]
    # the far palms: few, of different heights and leans, where the near ones leave a letter empty: the first G's
    # left side and its jaw, the N's right stem, the last G's jaw. (foot x, height, lean, crown size)
    for i, (x, ht, lean, size) in enumerate(((g1 + 9, 24, 2.5, 8.5), (g1 + 15, 17, -1.5, 6.5), (g1 + 72, 21, -2.0, 7.5),
                                             (n + 70, 15, 1.5, 6.0), (g2 + 70, 26, 3.0, 9.0), (g2 + 79, 18, -1.0, 6.5))):
        far.append((4, far_palm((x, HORIZON + 0.3), ht, lean, size, 40 + i), (x, HORIZON - 1.0)))
    return near, far


def inside(px, py, poly):
    hit = False
    for i in range(len(poly)):
        (ax, ay), (bx, by) = poly[i - 1], poly[i]
        if (ay > py) != (by > py) and px < ax + (py - ay) * (bx - ax) / (by - ay):
            hit = not hit
    return hit


def shares(part, polys, step=0.35):
    """the part's area (square design units) inside each letter, and its whole area, by points on a grid"""
    xs = [x for p in part for x, _ in p]
    ys = [y for p in part for _, y in p]
    boxes = [(min(x for x, _ in p), max(x for x, _ in p), min(y for _, y in p), max(y for _, y in p)) for p in part]
    lboxes = [(min(x for x, _ in p), max(x for x, _ in p)) for p in polys]
    got, whole = [0] * len(polys), 0
    y = min(ys) + step / 2
    while y < max(ys):
        x = min(xs) + step / 2
        while x < max(xs):
            if any(b[0] <= x <= b[1] and b[2] <= y <= b[3] and inside(x, y, p) for b, p in zip(boxes, part)):
                whole += 1
                for i, p in enumerate(polys):
                    if lboxes[i][0] <= x <= lboxes[i][1] and inside(x, y, p):
                        got[i] += 1
                        break
            x += step
        y += step
    return [g * step * step for g in got], whole * step * step


def keep(parts, polys):
    """for each letter, the parts that show in it. A part shows in its home, the letter it grows from (else the one
    that holds the most of it); in another letter only when that holds KEEP_SHARE of it, else not at all there: no
    lone frond tips across a gap. The far shore (layer 3) shows everywhere"""
    out = [[] for _ in polys]
    for layer, part, root in parts:
        if layer == 3:
            for o in out:
                o.append((layer, part))
            continue
        got, whole = shares(part, polys)
        home = max(range(len(got)), key=lambda i: got[i])
        for i, p in enumerate(polys):
            if root is not None and inside(root[0], root[1], p):
                home = i
        for i, a in enumerate(got):
            if a > 0 and (i == home or a >= KEEP_SHARE * whole):
                out[i].append((layer, part))
    return out


def streaks(sun_x):
    """the sun's light on the sea: thin broken lenses under the sun, narrower and further apart further down"""
    rnd = random.Random(7)
    out, y = [], HORIZON + 1.0
    while y < 100:
        depth = (y - HORIZON) / (100 - HORIZON)
        half = SUN_R * (0.9 - 0.55 * depth)
        th = 0.25 + 0.6 * depth
        x = sun_x - half + rnd.uniform(0, 3)
        while x < sun_x + half:
            ln = rnd.uniform(0.3, 0.8) * half
            b = min(sun_x + half, x + ln)
            if b - x > 2 * th:
                out.append([(x, y), (x + th, y - th / 2), (b - th, y - th / 2), (b, y), (b - th, y + th / 2),
                            (x + th, y + th / 2)])
            x = b + rnd.uniform(1.5, 5.0) * (1 + depth)
        y += th * 2.0 + rnd.uniform(0.8, 2.2)
    return out


def ripples(x0, x1):
    """thin lines across the sea, light and dark, closer and thinner near the horizon: (polygon, light 1 or dark -1)"""
    rnd = random.Random(11)
    out = []
    for _ in range(70):
        r0 = rnd.random()
        y = HORIZON + 1.2 + (r0 ** 1.5) * (100 - HORIZON - 1.2)
        th = 0.18 + 0.5 * r0
        x = x0 + rnd.uniform(-20, 0)
        while x < x1:
            ln = rnd.uniform(6, 26) * (0.6 + r0)
            out.append(([(x, y), (x + th * 2, y - th / 2), (x + ln - th * 2, y - th / 2), (x + ln, y),
                         (x + ln - th * 2, y + th / 2), (x + th * 2, y + th / 2)], 1 if rnd.random() < 0.55 else -1))
            x += ln + rnd.uniform(8, 40)
    return out


def lerp(a, b, t):
    return (a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t)


def ramp(stops, t):
    t = min(1.0, max(0.0, t))
    for i in range(1, len(stops)):
        if t <= stops[i][0]:
            t0, c0 = stops[i - 1]
            t1, c1 = stops[i]
            u = (t - t0) / (t1 - t0)
            return lerp(c0, c1, u * u * (3 - 2 * u))
    return stops[-1][1]


def render(w, h, unit, ox, oy, moves=None):
    """the picture: w * h colours (floats, 0..255, already multiplied by the alpha) and alphas (0..1); a design unit is
    `unit` pixels, the letters' top left corner at (ox, oy). moves: for each letter (F, G, N, G) a shift (dx, dy) in
    design units that takes the letter with its part of the scene to another place (the pause image's two lines); none
    leaves the mark on one line"""
    polys, lefts = letters()
    moves = [tuple(m) for m in moves] if moves else [(0.0, 0.0)] * len(polys)

    def px(ps, m=(0.0, 0.0)):
        return [[(ox + (x + m[0]) * unit, oy + (y + m[1]) * unit) for x, y in p] for p in ps]

    near, far = scene_parts(lefts)
    near_in, far_in = keep(near, polys), keep(far, polys)
    fills = [raster(px([p], m), w, h) for p, m in zip(polys, moves)]
    ring = raster([outset(q, LINE_W * unit) for p, m in zip(polys, moves) for q in px([p], m)], w, h)
    layers = []  # per letter: the near palms' coverage per palm, the far ones'
    for i in range(len(polys)):
        by = [[part for layer, part in near_in[i] if layer == k] for k in range(3)]
        layers.append(([raster(px([q for part in b for q in part], moves[i]), w, h) if b else None for b in by],
                       raster(px([q for _, part in far_in[i] for q in part], moves[i]), w, h) if far_in[i] else None))
    sun_x = lefts[2] + SUN_DX
    span = max(x for p in polys for x, _ in p)
    rip = ripples(-10, span + 10)
    water = {}  # the sun's trail and the ripples, drawn once for each different shift
    for m in moves:
        if m not in water:
            water[m] = (raster(px(streaks(sun_x), m), w, h), raster(px([p for p, s in rip if s > 0], m), w, h),
                        raster(px([p for p, s in rip if s < 0], m), w, h))

    sx, sy, sr = ox + sun_x * unit, oy + SUN_Y * unit, SUN_R * unit
    hz, bottom = oy + HORIZON * unit, oy + 100 * unit
    haze = ramp(SKY, 0.9)  # the far things fade towards the sky at the horizon
    far_c = lerp(FAR, haze, 0.22)
    colour, alpha = [None] * (w * h), [0.0] * (w * h)
    rows = {}
    for y in range(h):
        o = y * w
        for x in range(w):
            r = ring[o + x]
            if r <= 0.0:
                continue
            k = o + x
            f, li = 0.0, -1
            for i, fl in enumerate(fills):
                if fl[k] > 0.0:
                    f, li = fl[k], i
                    break
            c = LINE
            if li >= 0:
                # the scene where the letter stood on the mark's one line: its pixel there, and that row's sky or sea
                mx, my = moves[li][0] * unit, moves[li][1] * unit
                cy = y + 0.5 - my
                row = rows.get((y, my))
                if row is None:
                    above = min(1.0, max(0.0, hz - cy + 0.5))  # the horizon, antialiased
                    depth = min(1.0, max(0.0, (cy - hz) / (bottom - hz)))
                    row = rows[(y, my)] = (above, depth, lerp(ramp(SEA, depth), ramp(SKY, (cy - oy) / (hz - oy)), above))
                above, depth, c = row
                light, rip_up, rip_dn = water[moves[li]]
                cx = x + 0.5 - mx
                d = math.hypot(cx - sx, cy - sy)
                if above > 0:
                    g = math.exp(-max(0.0, d - sr) / (sr * 0.55)) * 0.45 * above
                    if g > 0.002:
                        c = lerp(c, GLOW, g)
                    s = min(1.0, max(0.0, sr - d + 0.5)) * above
                    if s > 0:
                        c = lerp(c, lerp(SUN_IN, SUN_EDGE, min(1.0, max(0.0, (cy - sy) / sr + 0.2))), s)
                if above < 1.0:
                    sea = 1.0 - above
                    # the glow of the sun on the water just under the horizon, then the ripples and the trail
                    g = math.exp(-((cx - sx) / (sr * 1.6)) ** 2 - ((cy - hz) / (unit * 6.0)) ** 2) * 0.35
                    c = lerp(c, GLOW, g * sea)
                    if rip_up[k] > 0:
                        c = lerp(c, LIGHT, rip_up[k] * 0.28 * sea * (1.0 - 0.5 * depth))
                    if rip_dn[k] > 0:
                        c = lerp(c, SEA[-1][1], rip_dn[k] * 0.35 * sea)
                    lt = light[k]
                    if lt > 0:
                        c = lerp(c, LIGHT, lt * 0.8 * (1.0 - 0.45 * depth) * sea)
                fl, near_l = layers[li][1], layers[li][0]
                if fl is not None and fl[k] > 0:
                    c = lerp(c, far_c, fl[k])
                for p in range(3):
                    t = near_l[p]
                    if t is not None and t[k] > 0:
                        c = lerp(c, NEAR[p], t[k])
            c = lerp(LINE, c, f)  # inside the letter: the scene; in the ring round it: the outline
            colour[k] = (c[0] * r, c[1] * r, c[2] * r)
            alpha[k] = r
    return colour, alpha


def frame_for(w, h, ink):
    """the unit and the letters' top left corner for letters `ink` pixels high in the middle of w x h"""
    polys, _ = letters()
    span = max(x for p in polys for x, _ in p)
    unit = ink / 100.0
    return unit, (w - span * unit) / 2, (h - 100 * unit) / 2


def png_bytes(colour, alpha, w, h, dither):
    """the picture over black as RGB bytes (dithered by half a step of noise: no bands in the gradients)"""
    rnd = random.Random(5)
    rgb = bytearray(w * h * 3)
    for k in range(w * h):
        c = colour[k]
        if c is None:
            continue
        for n in range(3):
            v = c[n] + ((rnd.random() + rnd.random() - 1.0) if dither else 0.0)
            rgb[k * 3 + n] = max(0, min(255, int(v + 0.5)))
    return rgb


# --- the picture for the GPU -----------------------------------------------------------------------------------------

def median_cut(colours, n):
    """n colours for the list of (r, g, b, a) tuples (each weighted once), by cutting the box with the most spread
    in its widest channel at the median"""
    boxes = [colours]
    while len(boxes) < n:
        best, bi, bc = -1.0, -1, 0
        for i, b in enumerate(boxes):
            if len(b) < 2:
                continue
            for ch in range(4):
                lo, hi = min(c[ch] for c in b), max(c[ch] for c in b)
                spread = (hi - lo) * (len(b) ** 0.5)  # a wide box of many colours first
                if spread > best:
                    best, bi, bc = spread, i, ch
        if bi < 0 or best <= 0:
            break
        b = sorted(boxes[bi], key=lambda c: c[bc])
        boxes[bi:bi + 1] = [b[:len(b) // 2], b[len(b) // 2:]]
    return [tuple(sum(c[ch] for c in b) / len(b) for ch in range(4)) for b in boxes]


def picture():
    """the picture for the text pass: (the file's bytes, RGBA preview bytes of the indexed picture as the GPU gets it)"""
    unit, ox, oy = frame_for(PIC_W, PIC_H, PIC_INK)
    colour, alpha = render(PIC_W, PIC_H, unit, ox, oy)
    if any(alpha[y * PIC_W + x] > 0 for y in range(PIC_H) for x in (0, PIC_W - 1)) or \
       any(alpha[y * PIC_W + x] > 0 for y in (0, PIC_H - 1) for x in range(PIC_W)):
        sys.exit("gen_sunset.py: the picture touches its edge")
    px = [(c[0], c[1], c[2], a * 255.0) for c, a in zip(colour, alpha) if c is not None and a > 0.002]
    pal = [(0.0, 0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 0.0)] + median_cut(px, 254)
    # each texel the nearest colour, its error carried on to the texels after it (Floyd-Steinberg); a texel the picture
    # does not draw stays clear and carries nothing
    err = [[0.0] * 4 for _ in range(PIC_W * PIC_H)]
    index = bytearray(PIC_W * PIC_H)
    cache = {}
    for y in range(PIC_H):
        for x in range(PIC_W):
            k = y * PIC_W + x
            c = colour[k]
            if c is None or alpha[k] <= 0.002:
                index[k] = 1
                continue
            e = err[k]
            want = (c[0] + e[0], c[1] + e[1], c[2] + e[2], alpha[k] * 255.0 + e[3])
            key = tuple(int(v) >> 1 for v in want)
            best = cache.get(key)
            if best is None:
                best = min(range(2, len(pal)), key=lambda i: sum((pal[i][j] - want[j]) ** 2 for j in range(4)))
                cache[key] = best
            index[k] = best
            d = [want[j] - pal[best][j] for j in range(4)]
            for dx, dy, wgt in ((1, 0, 7 / 16), (-1, 1, 3 / 16), (0, 1, 5 / 16), (1, 1, 1 / 16)):
                xx, yy = x + dx, y + dy
                if 0 <= xx < PIC_W and yy < PIC_H and colour[yy * PIC_W + xx] is not None:
                    t = err[yy * PIC_W + xx]
                    for j in range(4):
                        t[j] += d[j] * wgt
    # index 0: clear, and nothing drawn within PIC_CLEAR texels
    drawn = [i >= 2 for i in index]
    for y in range(PIC_H):
        for x in range(PIC_W):
            k = y * PIC_W + x
            if index[k] == 1 and not any(drawn[yy * PIC_W + xx]
                                         for yy in range(max(0, y - PIC_CLEAR), min(PIC_H, y + PIC_CLEAR + 1))
                                         for xx in range(max(0, x - PIC_CLEAR), min(PIC_W, x + PIC_CLEAR + 1))):
                index[k] = 0
    words = [PIC_MAGIC, PIC_W | PIC_H << 16, len(pal), 0]
    for r, g, b, a in pal + [(0, 0, 0, 0)] * (256 - len(pal)):
        q = [max(0, min(255, int(v + 0.5))) for v in (r, g, b, a)]
        q[:3] = [min(v, q[3]) for v in q[:3]]  # multiplied by its alpha: no channel above it
        words.append(q[0] | q[1] << 8 | q[2] << 16 | q[3] << 24)
    data = struct.pack("<%dI" % len(words), *words) + bytes(index)
    assert len(data) == PIC_BYTES
    rgb, a8 = bytearray(PIC_W * PIC_H * 3), bytearray(PIC_W * PIC_H)
    for k, i in enumerate(index):
        w = words[4 + i]
        rgb[k * 3:k * 3 + 3] = bytes((w & 255, w >> 8 & 255, w >> 16 & 255))
        a8[k] = w >> 24
    return data, rgb, a8


def main():
    args = sys.argv[1:]
    if not args:
        sys.exit(__doc__)
    if args[0] == "--png":
        out = args[1]
        w, h = 1920, 600
        if "--size" in args:
            w, h = (int(v) for v in args[args.index("--size") + 1].split("x"))
        unit, ox, oy = frame_for(w, h, h * 0.72)
        colour, alpha = render(w, h, unit, ox, oy)
        write_png(out, w, h, png_bytes(colour, alpha, w, h, True))
        return
    data, rgb, a8 = picture()
    with open(args[0], "wb") as f:
        f.write(data)
    if "--preview" in args:  # the picture as the GPU gets it, over black, 1:1
        write_png(args[args.index("--preview") + 1], PIC_W, PIC_H, rgb)


if __name__ == "__main__":
    main()
