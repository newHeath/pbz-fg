#!/usr/bin/env python3
"""gen_font.py - the text layer's font (shaders/text/text.comp, core/text.c), drawn here and made at build time.

  gen_font.py <out.bin> [--preview <out.pgm>] [--logo-preview <out.pgm>]

No font file is read: every glyph is a few pen strokes written below, on a design grid 6 units wide and 10 high
(0 = the top of a capital), drawn with a round pen and 4 x 4 samples a texel. The text layer's cells are 20 x 32
texels at 4K; one unit is 2 texels. Capitals, digits and the ASCII signs; lower case is drawn as capitals (the
look of ps5-mvfg's stats overlay, all capitals). Five more signs sit in the unused codes:
  0x7b left arrow, 0x7c bar, 0x7d dot, 0x7e right arrow, 0x7f degree.

Output: 96 glyphs (codes 32..127), each 20 x 32 texels of 2 bits (coverage 0..3), row after row, packed from the
low bits of little-endian 32-bit words: 40 words a glyph. Then NG's mark, FGNG (core/textinfo.c: the intro's logo in
the middle of the black after the game's loading screens, and the mark in place of the game's VI on its pause menu's front page; the
shader's outline): a field of LOGO_W x LOGO_H bytes, row after row, four a word from the low byte. Each byte is the
distance from the texel's centre to the edge of the letters' strokes, 128 + LOGO_STEP a field texel outside, below 128
inside, held at 0 and 255; the shader fills what is inside. The letters are filled shapes here (polygons, the round
parts as many short sides). Each stroke is the letter's shape less the same shape moved in by LOGO_STROKE field texels
on every side, its corners mitred (each side's line moved in, the next side's line cut there): an outline with sharp
corners inside and out, as the game's VI. They stand LOGO_INK field texels high, LOGO_PAD from the field's top and left edges, and the
G's middle sits LOGO_G_MID design units from the F's left edge (core/textinfo.c puts the G over the VI's I). Nothing
of the game's is drawn here: the letters are NG's own geometric capitals.
"""
import math
import struct
import sys

CELL_W, CELL_H = 20, 32
UNIT = 2.0
LOGO_W, LOGO_H = 236, 72   # core/text.h TEXT_LOGO_W, TEXT_LOGO_H; shaders/text/text.comp LOGO_W, LOGO_H
LOGO_PAD = 4               # core/text.h TEXT_LOGO_PAD: field texels left of and above the letters
LOGO_INK = 64              # core/text.h TEXT_LOGO_INK: the letters' height in field texels (100 design units)
LOGO_STEP = 16.0           # shaders/text/text.comp LOGO_STEP: the field's steps a field texel (it holds 8 each way)
LOGO_STROKE = 2.0          # the outline's width in field texels: 2.88 frame texels at 1080p on the pause menu, as the VI's
LOGO_GAP = 14.5            # design units between two letters: puts the G's middle over the VI's I
LOGO_G_MID = 60 + LOGO_GAP + 43  # core/text.h TEXT_LOGO_G_MID (117.5)
X0, Y0 = 4.0, 6.0  # where unit (0, 0) is in the cell
PEN = 1.6          # pen radius in texels
DOT = 2.1          # radius of a dot


def arc(cx, cy, rx, ry, a0, a1, step=10):
    """points on an ellipse from angle a0 to a1 in degrees: 0 = right, 90 = down (the screen's y runs down)"""
    n = max(2, int(abs(a1 - a0) / step) + 1)
    return [(cx + rx * math.cos(math.radians(a0 + (a1 - a0) * i / (n - 1))),
             cy + ry * math.sin(math.radians(a0 + (a1 - a0) * i / (n - 1)))) for i in range(n)]


def ring(cx, cy, rx, ry):
    return arc(cx, cy, rx, ry, 0, 360)


def L(*pts):
    return list(pts)


def dot(x, y):
    return ("dot", x, y)


def glyphs():
    g = {}
    g['!'] = [L((3, 0), (3, 7)), dot(3, 9.8)]
    g['"'] = [L((2, 0), (2, 3)), L((4, 0), (4, 3))]
    g['#'] = [L((2.2, 1), (1.8, 9)), L((4.2, 1), (3.8, 9)), L((0.5, 3.5), (5.5, 3.5)), L((0.5, 6.5), (5.5, 6.5))]
    s_top = arc(3, 2.7, 2.3, 2.7, 340, 160)
    s_bot = arc(3, 7.3, 2.5, 2.7, -20, 160)
    g['S'] = [s_top + s_bot]
    g['$'] = [s_top + s_bot, L((3, -1), (3, 11))]
    g['%'] = [ring(1.5, 2, 1.2, 1.5), ring(4.5, 8, 1.2, 1.5), L((5.2, 0.3), (0.8, 9.7))]
    g['&'] = [L((5.6, 10), (1.6, 4.4)) + arc(2.9, 2.2, 1.5, 1.9, 140, -40) + L((1.0, 6.2)) + arc(2.6, 7.8, 1.9, 2.2, 200, 90) + L((5.2, 6.8))]
    g["'"] = [L((3, 0), (3, 3))]
    g['('] = [L((4.2, -0.5), (2.8, 2), (2.3, 5), (2.8, 8), (4.2, 10.5))]
    g[')'] = [L((1.8, -0.5), (3.2, 2), (3.7, 5), (3.2, 8), (1.8, 10.5))]
    g['*'] = [L((3, 1.5), (3, 6.5)), L((0.9, 2.7), (5.1, 5.3)), L((5.1, 2.7), (0.9, 5.3))]
    g['+'] = [L((3, 2), (3, 8)), L((0.5, 5), (5.5, 5))]
    g[','] = [L((3.1, 9.2), (2.2, 11.6))]
    g['-'] = [L((1, 5.5), (5, 5.5))]
    g['.'] = [dot(3, 9.8)]
    g['/'] = [L((5, -0.5), (1, 10.5))]
    g['0'] = [ring(3, 5, 2.5, 5)]
    g['1'] = [L((1.3, 2), (3.4, 0), (3.4, 10)), L((1.3, 10), (5.4, 10))]
    g['2'] = [arc(3, 2.8, 2.4, 2.8, 195, 375) + L((0.6, 10), (5.5, 10))]
    g['3'] = [arc(3, 2.6, 2.3, 2.5, 210, 450), arc(3, 7.4, 2.6, 2.6, 270, 510)]
    g['4'] = [L((4.2, 10), (4.2, 0), (0.4, 7), (5.6, 7))]
    g['5'] = [L((5, 0), (1.2, 0), (0.9, 4.5)) + arc(3, 6.8, 2.5, 3.2, 230, 500)]
    g['6'] = [arc(4.6, 6.4, 4.1, 6.4, 265, 180) + arc(3, 7, 2.5, 3, 180, 540)]
    g['7'] = [L((0.5, 0), (5.5, 0), (2, 10))]
    g['8'] = [ring(3, 2.6, 2.1, 2.5), ring(3, 7.4, 2.5, 2.6)]
    g['9'] = [arc(1.4, 3.6, 4.1, 6.4, 85, 0) + arc(3, 3, 2.5, 3, 0, 360)]
    g[':'] = [dot(3, 3.2), dot(3, 9.8)]
    g[';'] = [dot(3, 3.2), L((3.1, 9.2), (2.2, 11.6))]
    g['<'] = [L((5, 1.5), (1, 5), (5, 8.5))]
    g['='] = [L((1, 3.5), (5, 3.5)), L((1, 6.5), (5, 6.5))]
    g['>'] = [L((1, 1.5), (5, 5), (1, 8.5))]
    g['?'] = [arc(3, 2.6, 2.4, 2.5, 200, 420) + L((3, 6), (3, 7.2)), dot(3, 9.8)]
    g['@'] = [ring(3.3, 5.6, 1.3, 1.9), L((4.6, 3.6), (4.6, 7.2), (5.6, 7.2)) + arc(3, 5, 2.8, 4.8, 15, -330)]
    g['A'] = [L((0.3, 10), (3, 0), (5.7, 10)), L((1.2, 6.8), (4.8, 6.8))]
    g['B'] = [L((3.2, 4.8), (0.8, 4.8), (0.8, 0), (3.2, 0)) + arc(3.2, 2.4, 2.1, 2.4, 270, 450),
              L((0.8, 4.8), (0.8, 10), (3.4, 10)) + arc(3.4, 7.4, 2.3, 2.6, 90, -90)]
    g['C'] = [arc(3.2, 5, 2.7, 5, 320, 40)]
    g['D'] = [L((2.6, 0), (0.8, 0), (0.8, 10), (2.6, 10)) + arc(2.6, 5, 2.9, 5, 90, -90)]
    g['E'] = [L((5.2, 0), (0.8, 0), (0.8, 10), (5.2, 10)), L((0.8, 4.9), (4.4, 4.9))]
    g['F'] = [L((5.2, 0), (0.8, 0), (0.8, 10)), L((0.8, 4.9), (4.4, 4.9))]
    g['G'] = [arc(3.2, 5, 2.7, 5, 320, 20) + L((5.8, 5.4), (3.4, 5.4))]
    g['H'] = [L((0.8, 0), (0.8, 10)), L((5.2, 0), (5.2, 10)), L((0.8, 4.9), (5.2, 4.9))]
    g['I'] = [L((3, 0), (3, 10)), L((1.6, 0), (4.4, 0)), L((1.6, 10), (4.4, 10))]
    g['J'] = [L((4.6, 0), (4.6, 7.3)) + arc(2.7, 7.3, 1.9, 2.7, 0, 180)]
    g['K'] = [L((0.8, 0), (0.8, 10)), L((5.3, 0), (0.8, 6)), L((2.4, 4.2), (5.4, 10))]
    g['L'] = [L((0.8, 0), (0.8, 10), (5.2, 10))]
    g['M'] = [L((0.5, 10), (0.7, 0), (3, 7), (5.3, 0), (5.5, 10))]
    g['N'] = [L((0.8, 10), (0.8, 0), (5.2, 10), (5.2, 0))]
    g['O'] = [ring(3, 5, 2.6, 5)]
    g['P'] = [L((0.8, 10), (0.8, 0), (3.2, 0)) + arc(3.2, 2.7, 2.2, 2.7, 270, 450) + L((0.8, 5.4))]
    g['Q'] = [ring(3, 5, 2.6, 5), L((3.4, 7.5), (5.6, 10.6))]
    g['R'] = [L((0.8, 10), (0.8, 0), (3.2, 0)) + arc(3.2, 2.7, 2.2, 2.7, 270, 450) + L((0.8, 5.4)), L((3, 5.4), (5.4, 10))]
    g['T'] = [L((0.3, 0), (5.7, 0)), L((3, 0), (3, 10))]
    g['U'] = [L((0.8, 0), (0.8, 7.2)) + arc(3, 7.2, 2.2, 2.8, 180, 0) + L((5.2, 0))]
    g['V'] = [L((0.3, 0), (3, 10), (5.7, 0))]
    g['W'] = [L((0.2, 0), (1.5, 10), (3, 3), (4.5, 10), (5.8, 0))]
    g['X'] = [L((0.5, 0), (5.5, 10)), L((5.5, 0), (0.5, 10))]
    g['Y'] = [L((0.4, 0), (3, 5), (5.6, 0)), L((3, 5), (3, 10))]
    g['Z'] = [L((0.7, 0), (5.3, 0), (0.7, 10), (5.3, 10))]
    g['['] = [L((4, -0.5), (2.4, -0.5), (2.4, 10.5), (4, 10.5))]
    g['\\'] = [L((1, -0.5), (5, 10.5))]
    g[']'] = [L((2, -0.5), (3.6, -0.5), (3.6, 10.5), (2, 10.5))]
    g['^'] = [L((1.2, 3), (3, 0), (4.8, 3))]
    g['_'] = [L((0, 11), (6, 11))]
    g['`'] = [L((2.4, 0), (3.6, 1.6))]
    g['\x7b'] = [L((5.5, 5), (0.5, 5)), L((2.5, 2.8), (0.5, 5), (2.5, 7.2))]
    g['\x7c'] = [L((3, -0.5), (3, 10.5))]
    g['\x7d'] = [("dot", 3, 5, 2.6)]
    g['\x7e'] = [L((0.5, 5), (5.5, 5)), L((3.5, 2.8), (5.5, 5), (3.5, 7.2))]
    g['\x7f'] = [ring(3, 1.8, 1.2, 1.3)]
    for c in range(ord('a'), ord('z') + 1):
        g[chr(c)] = g[chr(c - 32)]
    return g


def seg_dist(px, py, ax, ay, bx, by):
    dx, dy = bx - ax, by - ay
    t = 0.0 if dx == dy == 0 else max(0.0, min(1.0, ((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy)))
    return math.hypot(px - ax - t * dx, py - ay - t * dy)


def raster(strokes):
    segs, dots = [], []
    for s in strokes:
        if isinstance(s, tuple) and s[0] == "dot":
            dots.append((X0 + s[1] * UNIT, Y0 + s[2] * UNIT, s[3] if len(s) > 3 else DOT))
            continue
        pts = [(X0 + x * UNIT, Y0 + y * UNIT) for x, y in s]
        segs += [(pts[i], pts[i + 1]) for i in range(len(pts) - 1)]
        if len(pts) == 1:
            dots.append((pts[0][0], pts[0][1], PEN))
    cov = []
    for y in range(CELL_H):
        for x in range(CELL_W):
            hit = 0
            for sy in range(4):
                for sx in range(4):
                    px, py = x + (sx + 0.5) / 4, y + (sy + 0.5) / 4
                    if any(seg_dist(px, py, a[0], a[1], b[0], b[1]) <= PEN for a, b in segs) or \
                       any(math.hypot(px - cx, py - cy) <= r for cx, cy, r in dots):
                        hit += 1
            cov.append(min(3, int(hit * 3 / 16 + 0.5)))
    return cov


G_CX, G_CY = 43.0, 50.0  # the G's bowl: an ellipse that fills the letter's box, 86 x 100
G_RX, G_RY = 43.0, 50.0
G_IX, G_IY = 19.0, 29.0  # its counter: the sides 24 units thick (as the F's and N's stems), top and bottom 21
G_CUT_OUT, G_CUT_IN = -42.0, -46.0  # the upper end: a straight cut from the outer ellipse at this angle to the counter's
G_BAR_TOP, G_BAR_BOTTOM = 47.0, 68.0  # the bar, 21 thick
G_BAR_LEFT = 45.0                     # where the bar ends inside the bowl
G_STEM = 61.0                         # the stem under the bar: its inner edge


def mark_g():
    """the G as one closed polygon. Outside: the ellipse from the upper end round to the bar's top. Inside: the counter's
    ellipse from the upper end round to its bottom, then a smaller quarter ellipse up to the stem's inner edge, which
    meets the bar's underside square. Every corner of the counter is 90 degrees or more, so the stroke moved in from it
    (inset) has no spur"""
    def pt(rx, ry, a, cy=G_CY):
        return (G_CX + rx * math.cos(math.radians(a)), cy + ry * math.sin(math.radians(a)))

    def arc_pts(rx, ry, a0, a1, cy=G_CY):
        n = max(2, int(abs(a1 - a0) / 3) + 1)
        return [pt(rx, ry, a0 + (a1 - a0) * i / (n - 1), cy) for i in range(n)]

    low = G_CY + G_IY - G_BAR_BOTTOM                                  # the quarter's height, under the bar
    a_bar = math.degrees(math.asin((G_BAR_TOP - G_CY) / G_RY))         # the bar's top meets the outer edge
    return (arc_pts(G_IX, G_IY, G_CUT_IN, -270) +                      # counter: upper end, top, left, bottom
            arc_pts(G_STEM - G_CX, low, 90, 0, G_BAR_BOTTOM)[1:] +       # quarter up to the stem, under the bar
            [(G_BAR_LEFT, G_BAR_BOTTOM), (G_BAR_LEFT, G_BAR_TOP)] +
            arc_pts(G_RX, G_RY, a_bar, 360 + G_CUT_OUT))               # outside: right, bottom, left, top, upper end


def mark_letters():
    """FGNG as closed polygons in design units: 100 high, y down, x from the F's left edge. Bars about 25 units"""
    f = [(0, 0), (60, 0), (60, 24), (26, 24), (26, 42), (52, 42), (52, 64), (26, 64), (26, 100), (0, 100)]
    g = mark_g()
    n = [(0, 100), (0, 0), (30, 0), (55, 50), (55, 0), (80, 0), (80, 100), (50, 100), (25, 50), (25, 100)]
    shapes, x = [], 0.0
    for poly, width in ((f, 60), (g, 86), (n, 80), (g, 86)):
        shapes.append([(x + px, py) for px, py in poly])
        x += width + LOGO_GAP
    return shapes


def inside(px, py, polys):
    hit = False
    for poly in polys:
        for i in range(len(poly)):
            (ax, ay), (bx, by) = poly[i], poly[(i + 1) % len(poly)]
            if (ay > py) != (by > py) and px < ax + (py - ay) * (bx - ax) / (by - ay):
                hit = not hit
    return hit


def area(poly):
    return 0.5 * sum(poly[i][0] * poly[(i + 1) % len(poly)][1] - poly[(i + 1) % len(poly)][0] * poly[i][1]
                     for i in range(len(poly)))


def cross_segs(a, b, c, d):
    """the segments a-b and c-d cross (not only touch at an end)"""
    def side(p, q, r):
        return (q[0] - p[0]) * (r[1] - p[1]) - (q[1] - p[1]) * (r[0] - p[0])
    return side(a, b, c) * side(a, b, d) < 0 and side(c, d, a) * side(c, d, b) < 0


def inset(poly, s):
    """poly moved in by s on every side, mitred: each side's line moved in by s, each corner where two such lines meet.
    A side shorter than its corners' mitres (a few short sides of a round part next to a corner) turns round when moved
    in: it is dropped and its neighbours' lines meet instead, until none turns round. It fails the build if the result
    crosses itself (a part of the letter too thin for s)"""
    poly = [v for i, v in enumerate(poly) if math.dist(v, poly[i - 1]) > 1e-9]  # no side of length 0 (an arc's end)
    k = 1.0 if area(poly) > 0 else -1.0
    lines = []
    for i in range(len(poly)):
        (ax, ay), (bx, by) = poly[i], poly[(i + 1) % len(poly)]
        dx, dy = bx - ax, by - ay
        ln = math.hypot(dx, dy)
        lines.append(((ax - dy / ln * k * s, ay + dx / ln * k * s), (dx, dy)))  # moved towards the inside

    def meet(l0, l1):
        (p, d), (q, e) = l0, l1
        den = d[0] * e[1] - d[1] * e[0]
        if abs(den) < 1e-9 * math.hypot(*d) * math.hypot(*e):
            return q  # the two sides in one line
        t = ((q[0] - p[0]) * e[1] - (q[1] - p[1]) * e[0]) / den
        return (p[0] + t * d[0], p[1] + t * d[1])

    while True:
        n = len(lines)
        out = [meet(lines[i - 1], lines[i]) for i in range(n)]  # out[i] starts side i
        turned = [i for i in range(n) if (out[(i + 1) % n][0] - out[i][0]) * lines[i][1][0] +
                  (out[(i + 1) % n][1] - out[i][1]) * lines[i][1][1] <= 0]
        if not turned:
            break
        if n - len(turned) < 3:
            sys.exit("gen_font.py: a letter of the mark is too thin for its stroke")
        lines = [l for i, l in enumerate(lines) if i not in turned]
    for i in range(n):
        for j in range(i + 2, n):
            if (j + 1) % n != i and cross_segs(out[i], out[(i + 1) % n], out[j], out[(j + 1) % n]):
                sys.exit("gen_font.py: the mark's inner edge crosses itself")
    return out


def logo_field():
    """the mark's distance field: LOGO_W x LOGO_H bytes, the letters LOGO_INK high at LOGO_PAD, LOGO_PAD. The distance
    is to the strokes' edges, outer and inner: the letters' shapes and the same moved in (inset). Inside a stroke is
    inside one shape and not inside the other, so the even-odd test over both gives it"""
    unit = LOGO_INK / 100.0
    polys = [[(LOGO_PAD + x * unit, LOGO_PAD + y * unit) for x, y in p] for p in mark_letters()]
    polys += [inset(p, LOGO_STROKE) for p in polys]
    segs = [(p[i], p[(i + 1) % len(p)]) for p in polys for i in range(len(p))]
    field = bytearray(LOGO_W * LOGO_H)
    reach = 128.0 / LOGO_STEP + 1
    for y in range(LOGO_H):
        py = y + 0.5
        near = [s for s in segs if min(s[0][1], s[1][1]) - reach <= py <= max(s[0][1], s[1][1]) + reach]
        for x in range(LOGO_W):
            px = x + 0.5
            d = min([seg_dist(px, py, a[0], a[1], b[0], b[1]) for a, b in near] or [reach])
            if inside(px, py, polys):
                d = -d
            field[y * LOGO_W + x] = max(0, min(255, int(round(128 + d * LOGO_STEP))))
    return field


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    g = glyphs()
    words, images = [], []
    for code in range(32, 128):
        cov = raster(g.get(chr(code), []))
        images.append(cov)
        bits = [0] * 40
        for i, c in enumerate(cov):
            bits[(2 * i) // 32] |= c << ((2 * i) % 32)
        words += bits
    field = logo_field()
    with open(sys.argv[1], "wb") as f:
        f.write(struct.pack("<%dI" % len(words), *words))
        f.write(bytes(field))
    if "--logo-preview" in sys.argv:  # the mark as the shader draws it, four times the field's size: the outline white
        out = sys.argv[sys.argv.index("--logo-preview") + 1]
        k, rows = 4, []
        for y in range(LOGO_H * k):
            for x in range(LOGO_W * k):
                qx, qy = min(max((x + 0.5) / k - 0.5, 0), LOGO_W - 1.001), min(max((y + 0.5) / k - 0.5, 0), LOGO_H - 1.001)
                ix, iy, fx, fy = int(qx), int(qy), qx - int(qx), qy - int(qy)
                v = [field[(iy + j) * LOGO_W + ix + i] for j in (0, 1) for i in (0, 1)]
                d = ((v[0] * (1 - fx) + v[1] * fx) * (1 - fy) + (v[2] * (1 - fx) + v[3] * fx) * fy - 128) / LOGO_STEP * k
                c = max(0.0, min(1.0, 0.5 - d))
                rows.append(int(c * 255 + 0.5))
        with open(out, "wb") as f:
            f.write(b"P5 %d %d 255\n" % (LOGO_W * k, LOGO_H * k) + bytes(rows))
    if "--preview" in sys.argv:  # all glyphs in a 16 x 6 grid, for a person to look at
        out = sys.argv[sys.argv.index("--preview") + 1]
        w, h = 16 * CELL_W, 6 * CELL_H
        px = bytearray(w * h)
        for k, cov in enumerate(images):
            ox, oy = (k % 16) * CELL_W, (k // 16) * CELL_H
            for i, c in enumerate(cov):
                px[(oy + i // CELL_W) * w + ox + i % CELL_W] = c * 85
        with open(out, "wb") as f:
            f.write(b"P5 %d %d 255\n" % (w, h) + bytes(px))


if __name__ == "__main__":
    main()
