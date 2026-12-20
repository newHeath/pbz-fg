#!/usr/bin/env python3
"""gen_card.py - the glyphs of the settings card (the setting web_qr: core/textgrid.c tq_card, core/textinfo.c), rendered
once from a font file and kept in this tree as assets/card_glyphs.bin, with its licence in
assets/card_glyphs.LICENCE.txt. The build reads the kept file; this runs only to make it again (make gen-card).

  gen_card.py <out.bin> [--font <file>] [--licence <out.txt>] [--licence-src <file>] [--preview <out.png>]

Needs Pillow with FreeType and the font Ubuntu Sans (UbuntuSans[wdth,wght].ttf, Ubuntu font package 0.869 and later:
the default path is Ubuntu's). The card's text is mixed case and proportional, as the game's own menu writes it, so it
is drawn from glyphs of a real typeface rather than from the text layer's capitals (tools/gen_font.py):
  - the title "Settings on your phone": Medium (weight 500), 34 px, kerned as one string
  - the word "Key": Regular (400), 32 px
  - digits, dot, colon, question mark: SemiBold (600), 38 px, one glyph each: the core puts the address and the page's
    key together from them (their widths are the font's tabular ones)
Sizes are texels of the card's pictures, which the pass draws one to one in layout texels (a pixel of a 4K frame, two
by two pixels of a 1080p frame averaged; 2/3 of that at 1440p). Coverage is FreeType's (antialiased, hinted), a byte
a texel.

The file (little-endian 32-bit words; core/text.h TEXT_CARD_*):
  head, 8 words: magic "NGC1", items, the file's bytes, TEXT_CARD_W | TEXT_CARD_TITLE_H << 16,
                 TEXT_CARD_LINES_H | the gap between "Key" and its digits << 16, the title's baseline | the address's
                 << 16 (texels from the top of their pictures), the key line's baseline, 0
  items, 6 words each: the code (a character of the digits, or TEXT_CARD_TITLE 0x100, TEXT_CARD_KEY 0x101),
                 width | height << 16, dx | dy << 16 (signed 16 bits each: the bitmap's left edge from the pen, its top
                 from the baseline), the advance in 1/64 texel, the texels' offset from the file's start, 0
  texels: a byte each, row after row, each item's from a multiple of 4
The file is checked here as the core reads it, and the longest address (255.255.255.255:65535) and the title must fit
the card's width.
"""
import os
import struct
import sys

MAGIC = 0x3143474E            # "NGC1"
W = 416                       # core/text.h TEXT_CARD_W: a multiple of 4 (the core writes a word at a time)
TITLE_H = 48                  # TEXT_CARD_TITLE_H
LINES_H = 96                  # TEXT_CARD_LINES_H
TITLE_BASE = 34               # baselines, texels from the picture's top
ADDR_BASE = 36
KEY_BASE = 80
KEY_GAP = 12                  # texels between the word Key and the key's digits
TITLE_CODE, KEY_CODE = 0x100, 0x101
TITLE = "Settings on your phone"
DIGITS = "0123456789.:?"
FONT = "/usr/share/fonts/truetype/ubuntu/UbuntuSans[wdth,wght].ttf"
LICENCE_SRC = "/usr/share/doc/fonts-ubuntu/copyright"
FACES = {                     # (size in texels, weight); width 100 (normal)
    "title": (34, 500),
    "key": (32, 400),
    "digits": (38, 600),
}


def face(path, name):
    from PIL import ImageFont, features
    if not features.check("raqm"):  # without it Pillow lays text out with no GPOS kerning: another file
        sys.exit("gen_card: needs Pillow with raqm (the title is kerned as one string)")
    size, weight = FACES[name]
    f = ImageFont.truetype(path, size, layout_engine=ImageFont.Layout.RAQM)
    axes = [a["name"] for a in f.get_variation_axes()]
    if axes != [b"Width", b"Weight"]:
        sys.exit("gen_card: %s: expected the axes Width and Weight, found %r" % (path, axes))
    f.set_variation_by_axes([100, weight])
    return f


def render(f, s):
    """s drawn with its pen at (0, baseline): (width, height, dx, dy, advance in 1/64, coverage bytes)"""
    from PIL import Image, ImageDraw
    size = f.size
    img = Image.new("L", (size * (len(s) + 4), size * 3), 0)
    pen_x, base = size, size * 2
    ImageDraw.Draw(img).text((pen_x, base), s, font=f, fill=255, anchor="ls")
    box = img.getbbox()
    if not box:
        sys.exit("gen_card: %r has no ink" % s)
    x0, y0, x1, y1 = box
    crop = img.crop(box)
    return x1 - x0, y1 - y0, x0 - pen_x, y0 - base, int(round(f.getlength(s) * 64)), crop.tobytes()


def build(path):
    title, key, digits = face(path, "title"), face(path, "key"), face(path, "digits")
    items = [(TITLE_CODE,) + render(title, TITLE), (KEY_CODE,) + render(key, "Key")]
    items += [(ord(c),) + render(digits, c) for c in DIGITS]
    head_words = 8 + 6 * len(items)
    at = head_words * 4
    heads, data = [], b""
    for code, w, h, dx, dy, adv, tex in items:
        heads.append((code, w | h << 16, (dx & 0xffff) | (dy & 0xffff) << 16, adv, at + len(data), 0))
        data += tex + b"\0" * (-len(tex) % 4)
    total = at + len(data)
    out = struct.pack("<8I", MAGIC, len(items), total, W | TITLE_H << 16, LINES_H | KEY_GAP << 16,
                      TITLE_BASE | ADDR_BASE << 16, KEY_BASE, 0)
    for h in heads:
        out += struct.pack("<6I", *h)
    return out + data


def read(blob):
    """the file as the core reads it: {code: (w, h, dx, dy, adv, texels)} and the head's words"""
    words = struct.unpack_from("<8I", blob, 0)
    if words[0] != MAGIC or words[2] != len(blob) or len(blob) % 4:
        sys.exit("gen_card: not a card file")
    items = {}
    for i in range(words[1]):
        code, wh, d, adv, off, _ = struct.unpack_from("<6I", blob, 32 + 24 * i)
        w, h = wh & 0xffff, wh >> 16
        dx, dy = struct.unpack("<hh", struct.pack("<I", d))
        if off % 4 or off + w * h > len(blob):
            sys.exit("gen_card: item %#x out of the file" % code)
        items[code] = (w, h, dx, dy, adv, blob[off:off + w * h])
    return items, words


def width(items, s):
    return sum(items[ord(c)][4] for c in s)


def check(blob):
    items, words = read(blob)
    if words[3] != (W | TITLE_H << 16) or words[4] != (LINES_H | KEY_GAP << 16):
        sys.exit("gen_card: the head names other sizes")
    for c in DIGITS:
        if ord(c) not in items:
            sys.exit("gen_card: no glyph for %r" % c)
    t = items[TITLE_CODE]
    if t[0] > W - 8 or TITLE_BASE + t[3] < 2 or TITLE_BASE + t[3] + t[1] > TITLE_H - 2:
        sys.exit("gen_card: the title does not fit its picture: %r" % (t[:4],))
    longest = "255.255.255.255:65535"
    if (width(items, longest) + 63) // 64 + 2 > W - 8:
        sys.exit("gen_card: the longest address is %d texels wide" % ((width(items, longest) + 63) // 64))
    k = items[KEY_CODE]
    if (k[4] + 63) // 64 + KEY_GAP + (width(items, "999999") + 63) // 64 > W - 8:
        sys.exit("gen_card: the key's line is too wide")
    top = min(items[ord(c)][3] for c in DIGITS)
    low = max(items[ord(c)][3] + items[ord(c)][1] for c in DIGITS)
    if ADDR_BASE + top < 2 or ADDR_BASE + low > KEY_BASE + min(k[3], top) - 8:
        sys.exit("gen_card: the address's line runs into the key's")
    if KEY_BASE + max(k[3] + k[1], low) > LINES_H - 2:
        sys.exit("gen_card: the key's line does not fit its picture")
    return items


def preview(items, path):
    from PIL import Image
    img = Image.new("L", (W, TITLE_H + LINES_H + 8), 24)

    def put(item, x, y):
        w, h, dx, dy, adv, tex = item
        if w and h:
            g = Image.frombytes("L", (w, h), tex)
            img.paste(Image.new("L", (w, h), 255), (x + dx, y + dy), g)

    t = items[TITLE_CODE]
    put(t, (W - t[0]) // 2 - t[2], TITLE_BASE)
    for line, base in (("192.168.1.100:8111", ADDR_BASE), ("482913", KEY_BASE)):
        pen = (W * 64 - width(items, line)) // 2
        if line == "482913":
            k = items[KEY_CODE]
            pen = (W * 64 - (k[4] + KEY_GAP * 64 + width(items, line))) // 2
            put(k, pen // 64, TITLE_H + 8 + base)
            pen += k[4] + KEY_GAP * 64
        for c in line:
            put(items[ord(c)], (pen + 32) // 64, TITLE_H + 8 + base)
            pen += items[ord(c)][4]
    img.save(path)


def licence(font_path, src, out):
    """the notice and the Ubuntu Font Licence's text, from the font's own name table and the font package's copyright"""
    data = open(font_path, "rb").read()
    count = struct.unpack(">H", data[4:6])[0]
    notice = ""
    for i in range(count):
        tag, _, off, _ = struct.unpack(">4sIII", data[12 + 16 * i:28 + 16 * i])
        if tag == b"name":
            _, n, so = struct.unpack(">HHH", data[off:off + 6])
            for j in range(n):
                pid, _, _, nid, ln, o = struct.unpack(">HHHHHH", data[off + 6 + 12 * j:off + 18 + 12 * j])
                if pid == 3 and nid == 0 and not notice:
                    notice = data[off + so + o:off + so + o + ln].decode("utf-16-be")
    lines = open(src, encoding="utf-8").read().splitlines()
    try:
        start = next(i for i, l in enumerate(lines) if "UBUNTU FONT LICENCE Version 1.0" in l) - 1
    except StopIteration:
        sys.exit("gen_card: no Ubuntu Font Licence in %s" % src)
    text = []
    for l in lines[start:]:
        if l and not l.startswith(" "):
            break
        text.append("" if l.strip() == "." else l[1:])
    while text and not text[-1].strip():
        text.pop()
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write("assets/card_glyphs.bin: the glyphs of NG's settings card, rendered by tools/gen_card.py from the\n"
                "font Ubuntu Sans (UbuntuSans[wdth,wght].ttf): the title at weight 500 and 34 px, the word \"Key\" at\n"
                "400 and 32 px, the digits, the dot, the colon and the question mark at 600 and 38 px.\n\n"
                "The file is a Modified Version of that font under the Ubuntu Font Licence 1.0 below, and is\n"
                "distributed under that licence alone, not under this project's GPL. It carries no font name.\n\n")
        f.write(notice + "\n\n" + "\n".join(text) + "\n")


def main(argv):
    args = list(argv[1:])
    opts = {"--font": FONT, "--licence": None, "--licence-src": LICENCE_SRC, "--preview": None}
    for k in list(opts):
        if k in args:
            i = args.index(k)
            opts[k] = args[i + 1]
            del args[i:i + 2]
    if len(args) != 1:
        sys.exit(__doc__)
    blob = build(opts["--font"])
    items = check(blob)
    with open(args[0], "wb") as f:
        f.write(blob)
    if opts["--licence"]:
        licence(opts["--font"], opts["--licence-src"], opts["--licence"])
    if opts["--preview"]:
        preview(items, opts["--preview"])
    t = items[TITLE_CODE]
    print("gen_card: %s, %d bytes, %d items; title %d x %d, the longest address %d texels wide" %
          (os.path.basename(args[0]), len(blob), len(items), t[0], t[1],
           (width(items, "255.255.255.255:65535") + 63) // 64))


if __name__ == "__main__":
    main(sys.argv)
