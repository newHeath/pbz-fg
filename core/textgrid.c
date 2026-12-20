/* textgrid.c - the text layer's grid, filled on the CPU each frame, and which of NG's two GPU grids a frame reads.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Nothing here knows the game or the GPU: core/text.c copies the draft into a GPU grid when tg_pick says so.
 * Everything is placed in layout texels: a frame 2560 wide or more has its own texels (a 4K frame 3840 x 2160, a
 * 1440p one 2560 x 1440), a frame 1920 wide two layout texels a texel, so text keeps its size on screen.
 * No libc: this file is built for the core and for the PC test.
 */
#include "text.h"

int tg_frame(struct text_draft *d, uint32_t shown_w, uint32_t shown_h)
{
    if (shown_w < TEXT_MIN_W || shown_h < 1000u)
        return 0;
    const uint32_t shift = shown_w >= 2560u ? 0u : 1u;
    d->grid.head.shift = shift;
    d->layout_w = shown_w << shift, d->layout_h = shown_h << shift;
    if (d->layout_w > TEXT_COLS * TEXT_CELL_W)
        d->layout_w = TEXT_COLS * TEXT_CELL_W;
    if (d->layout_h > TEXT_ROWS * TEXT_CELL_H)
        d->layout_h = TEXT_ROWS * TEXT_CELL_H;
    return 1;
}

static void grow(struct text_draft *d, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
    if (!d->x1) {
        d->x0 = x0, d->y0 = y0, d->x1 = x1, d->y1 = y1;
        return;
    }
    d->x0 = x0 < d->x0 ? x0 : d->x0, d->y0 = y0 < d->y0 ? y0 : d->y0;
    d->x1 = x1 > d->x1 ? x1 : d->x1, d->y1 = y1 > d->y1 ? y1 : d->y1;
}

void tg_clear(struct text_draft *d)
{
    for (uint32_t r = d->rows_lo; r < d->rows_hi && r < TEXT_ROWS; r++) {
        volatile uint64_t *row = (volatile uint64_t *)&d->grid.cells[r * TEXT_COLS]; /* volatile: a loop, not a call */
        for (uint32_t i = 0; i < TEXT_COLS / 4; i++)
            row[i] = 0;
    }
    d->rows_lo = TEXT_ROWS, d->rows_hi = 0;
    d->grid.head.boxes = 0;
    d->grid.head.graph_n = 0;
    d->grid.head.logo_a = d->grid.head.logo_z = 0;
    d->grid.head.pic_a = d->grid.head.pic_z = d->grid.head.pic_pal = 0;
    for (uint32_t k = 0; k < TEXT_PARTS; k++)
        d->grid.head.part[k].a = d->grid.head.part[k].z = d->grid.head.part[k].at = d->grid.head.part[k].size = 0;
    d->grid.head.mark_a = d->grid.head.mark_z = d->grid.head.mark_fa = d->grid.head.mark_fz = d->grid.head.mark_pal = 0;
    d->x0 = d->y0 = d->x1 = d->y1 = 0;
}

void tg_palette(struct text_draft *d, uint32_t index, uint32_t rgba)
{
    if (index < 16)
        d->grid.head.palette[index] = rgba;
}

uint32_t tg_len(const char *s)
{
    uint32_t n = 0;
    while (s[n])
        n++;
    return n;
}

uint32_t tg_put(struct text_draft *d, uint32_t col, uint32_t row, const char *s, uint32_t colour, uint32_t shadow)
{
    if (row >= TEXT_ROWS)
        return col;
    const uint32_t from = col;
    for (; *s && col < TEXT_COLS; s++, col++) {
        uint32_t c = (uint8_t)*s;
        if (c >= 'a' && c <= 'z')
            c -= 32;
        if (c < 32 || c > 127)
            c = '?';
        d->grid.cells[row * TEXT_COLS + col] = (uint16_t)(c | (shadow ? 0x80u : 0) | (colour & 15u) << 8);
    }
    if (col > from) {
        d->rows_lo = row < d->rows_lo ? row : d->rows_lo, d->rows_hi = row + 1 > d->rows_hi ? row + 1 : d->rows_hi;
        grow(d, from * TEXT_CELL_W, row * TEXT_CELL_H, col * TEXT_CELL_W + TEXT_SHADOW, row * TEXT_CELL_H + TEXT_CELL_H + TEXT_SHADOW);
    }
    return col;
}

void tg_box(struct text_draft *d, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t c0, uint32_t c1, uint32_t radius,
            uint32_t along_x, uint32_t border, uint32_t border_w)
{
    struct text_head *h = &d->grid.head;
    if (h->boxes >= TEXT_BOXES || x0 < 0 || y0 < 0 || x1 <= x0 || y1 <= y0 || (uint32_t)x1 > d->layout_w ||
        (uint32_t)y1 > d->layout_h)
        return;
    struct text_box_words *b = &h->box[h->boxes++];
    b->a = (uint32_t)x0 | (uint32_t)y0 << 16, b->z = (uint32_t)x1 | (uint32_t)y1 << 16;
    b->c0 = c0, b->c1 = c1, b->radius = radius | (along_x ? 1u << 16 : 0), b->border = border, b->border_w = border_w;
    b->unused = 0;
    grow(d, (uint32_t)x0, (uint32_t)y0, (uint32_t)x1, (uint32_t)y1);
}

void tg_logo(struct text_draft *d, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t colour)
{
    struct text_head *h = &d->grid.head;
    if (x1 <= x0 || y1 <= y0 || x1 > d->layout_w || y1 > d->layout_h)
        return;
    h->logo_a = x0 | y0 << 16, h->logo_z = x1 | y1 << 16;
    h->logo_pal = colour & 15u;
    grow(d, x0, y0, x1, y1);
}

void tg_picture(struct text_draft *d, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t colour)
{
    struct text_head *h = &d->grid.head;
    if (x1 <= x0 || y1 <= y0 || x1 > d->layout_w || y1 > d->layout_h)
        return;
    h->pic_a = x0 | y0 << 16, h->pic_z = x1 | y1 << 16;
    h->pic_pal = colour & 15u;
    grow(d, x0, y0, x1, y1);
}

void tg_part(struct text_draft *d, uint32_t slot, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t at, uint32_t w,
             uint32_t h, uint32_t colour)
{
    if (slot >= TEXT_PARTS || x1 <= x0 || y1 <= y0 || x1 > d->layout_w || y1 > d->layout_h || !w || !h || w > 0xffffu ||
        h > 0xffffu || at % 4u || at >= 1u << 24)
        return;
    struct text_part_words *p = &d->grid.head.part[slot];
    p->a = x0 | y0 << 16, p->z = x1 | y1 << 16;
    p->at = at | (colour & 15u) << 24;
    p->size = w | h << 16;
    grow(d, x0, y0, x1, y1);
}

/* the card's colours (core/textinfo.c qr_card): the title, the address, the word Key, the key's digits */
static const uint8_t card_ink[TEXT_CARD_INKS][3] = { { 232, 234, 242 }, { 255, 255, 255 }, { 150, 156, 178 }, { 255, 255, 255 } };

/* the palette's colour c: the QR code's white and black, the card's colours at each of their coverage steps (RGBA8,
 * red in the low byte, multiplied by alpha), nothing else */
static uint32_t picture_colour(uint32_t c)
{
    if (c == TEXT_QR_LIGHT)
        return 0xffffffffu;
    if (c == TEXT_QR_DARK)
        return 0xff000000u;
    if (c < TEXT_CARD_PAL || c >= TEXT_CARD_PAL + TEXT_CARD_INKS * TEXT_CARD_LEVELS)
        return 0;
    const uint32_t ink = (c - TEXT_CARD_PAL) / TEXT_CARD_LEVELS, step = (c - TEXT_CARD_PAL) % TEXT_CARD_LEVELS + 1u;
    const uint32_t a = (step * 255u + TEXT_CARD_LEVELS / 2u) / TEXT_CARD_LEVELS;
    uint32_t v = a << 24;
    for (uint32_t k = 0; k < 3; k++)
        v |= ((uint32_t)card_ink[ink][k] * a + 127u) / 255u << (8u * k);
    return v;
}

uint32_t tq_picture(const uint8_t *bits, uint32_t side, volatile uint32_t *out, uint32_t cap)
{
    if (side < 21u || side > NG_QR_MAX_SIDE || (side - 21u) % 4u)
        return 0;
    const uint32_t n = (side + 2u * TEXT_QR_QUIET) * TEXT_QR_SCALE; /* a multiple of 4: each line ends on a word */
    const uint32_t bytes = 16u + 1024u + n * n;
    if (bytes > cap)
        return 0;
    uint32_t at = 0;
    out[at++] = TEXT_PICTURE_MAGIC;
    out[at++] = n | n << 16;
    out[at++] = TEXT_CARD_PAL + TEXT_CARD_INKS * TEXT_CARD_LEVELS; /* colours in use */
    out[at++] = 0;
    for (uint32_t c = 0; c < 256u; c++)
        out[at++] = picture_colour(c);
    for (uint32_t y = 0; y < n; y++) {
        const uint32_t my = y / TEXT_QR_SCALE;
        for (uint32_t x = 0; x < n; x += 4u) { /* four texels of one module */
            const uint32_t mx = x / TEXT_QR_SCALE;
            const int inside = mx >= TEXT_QR_QUIET && mx < side + TEXT_QR_QUIET && my >= TEXT_QR_QUIET && my < side + TEXT_QR_QUIET;
            const uint32_t i = inside && ng_qr_dark(bits, side, mx - TEXT_QR_QUIET, my - TEXT_QR_QUIET) ? TEXT_QR_DARK : TEXT_QR_LIGHT;
            out[at++] = i * 0x01010101u;
        }
    }
    return bytes;
}
_Static_assert(TEXT_QR_SCALE == 4u, "tq_picture writes a module's four texels of a line as one word");

/* --- the card's text (tools/gen_card.py's file: a head of 8 words, items of 6, their texels a byte each) --- */
struct card_item {
    uint32_t code, size, d, advance, at, unused;
};
#define CARD_HEAD   32u
#define CARD_ITEMS  64u /* at most, in a file the card takes */
#define CARD_PLACES 32u /* glyphs on one picture at most: the longest address has 21 */
#define CARD_CHARS  "0123456789.:?"

static const struct card_item *card_find(const uint8_t *g, uint32_t code)
{
    const uint32_t n = ((const uint32_t *)g)[1];
    for (uint32_t i = 0; i < n; i++) {
        const struct card_item *it = (const struct card_item *)(g + CARD_HEAD + 24u * i);
        if (it->code == code)
            return it;
    }
    return 0;
}

int tq_card_ok(const uint8_t *glyphs, uint32_t bytes)
{
    const uint32_t *h = (const uint32_t *)glyphs;
    if (!glyphs || (uintptr_t)glyphs % 4u || bytes < CARD_HEAD || bytes % 4u || h[0] != TEXT_CARD_MAGIC || h[2] != bytes ||
        h[3] != (TEXT_CARD_W | TEXT_CARD_TITLE_H << 16) || (h[4] & 0xffffu) != TEXT_CARD_LINES_H || !h[1] || h[1] > CARD_ITEMS ||
        CARD_HEAD + 24u * h[1] > bytes)
        return 0;
    for (uint32_t i = 0; i < h[1]; i++) {
        const struct card_item *it = (const struct card_item *)(glyphs + CARD_HEAD + 24u * i);
        const uint32_t w = it->size & 0xffffu, ht = it->size >> 16;
        if (it->at % 4u || it->at < CARD_HEAD + 24u * h[1] || it->at > bytes || w * ht > bytes - it->at || w > TEXT_CARD_W)
            return 0;
    }
    if (!card_find(glyphs, TEXT_CARD_TITLE) || !card_find(glyphs, TEXT_CARD_KEY))
        return 0;
    for (const char *c = CARD_CHARS; *c; c++)
        if (!card_find(glyphs, (uint8_t)*c))
            return 0;
    return 1;
}

/* a glyph's place on a picture: its bitmap's top left corner, its colour */
struct card_place {
    const struct card_item *it;
    int32_t x, y;
    uint32_t ink;
};
struct card_line {
    struct card_place p[CARD_PLACES];
    uint32_t n;
};

/* the item at the pen (1/64 texel) on the baseline; 0 = no room or no item */
static int card_put(struct card_line *l, const struct card_item *it, int32_t pen, int32_t base, uint32_t ink)
{
    if (!it || l->n >= CARD_PLACES)
        return 0;
    struct card_place *p = &l->p[l->n++];
    p->it = it, p->ink = ink;
    p->x = ((pen + 32) >> 6) + (int16_t)(it->d & 0xffffu);
    p->y = base + (int16_t)(it->d >> 16);
    return 1;
}

/* a line of characters (each an item) from the pen on; the pen moves on by their advances. 0 = a character without one */
static int card_chars(struct card_line *l, const uint8_t *g, const char *s, int32_t *pen, int32_t base, uint32_t ink)
{
    for (; *s; s++) {
        const struct card_item *it = card_find(g, (uint8_t)*s);
        if (!card_put(l, it, *pen, base, ink))
            return 0;
        *pen += (int32_t)it->advance;
    }
    return 1;
}

static int32_t card_width(const uint8_t *g, const char *s)
{
    int32_t w = 0;
    for (; *s; s++) {
        const struct card_item *it = card_find(g, (uint8_t)*s);
        if (!it || w > (1 << 24))
            return -1;
        w += (int32_t)it->advance;
    }
    return w;
}

/* every glyph inside the picture of `height` rows */
static int card_inside(const struct card_line *l, uint32_t height)
{
    for (uint32_t i = 0; i < l->n; i++) {
        const struct card_place *p = &l->p[i];
        const int32_t w = (int32_t)(l->p[i].it->size & 0xffffu), h = (int32_t)(l->p[i].it->size >> 16);
        if (p->x < 0 || p->y < 0 || p->x + w > (int32_t)TEXT_CARD_W || p->y + h > (int32_t)height)
            return 0;
    }
    return 1;
}

/* the picture's rows, a word (four texels) a write: each texel the palette index of the glyph that covers it most */
static void card_write(const uint8_t *g, const struct card_line *l, uint32_t height, volatile uint32_t *out)
{
    uint32_t at = 0;
    for (int32_t y = 0; y < (int32_t)height; y++) {
        const struct card_place *row[CARD_PLACES];
        uint32_t n = 0;
        for (uint32_t i = 0; i < l->n; i++)
            if (y >= l->p[i].y && y < l->p[i].y + (int32_t)(l->p[i].it->size >> 16))
                row[n++] = &l->p[i];
        for (int32_t x = 0; x < (int32_t)TEXT_CARD_W; x += 4) {
            uint32_t word = 0;
            for (int32_t k = 0; k < 4; k++) {
                uint32_t best = 0, ink = 0;
                for (uint32_t i = 0; i < n; i++) {
                    const struct card_place *p = row[i];
                    const int32_t w = (int32_t)(p->it->size & 0xffffu);
                    if (x + k < p->x || x + k >= p->x + w)
                        continue;
                    const uint32_t cover = g[p->it->at + (uint32_t)(y - p->y) * (uint32_t)w + (uint32_t)(x + k - p->x)];
                    const uint32_t step = (cover * TEXT_CARD_LEVELS + 127u) / 255u;
                    if (step > best)
                        best = step, ink = p->ink;
                }
                if (best)
                    word |= (TEXT_CARD_PAL + ink * TEXT_CARD_LEVELS + best - 1u) << (8 * k);
            }
            out[at++] = word;
        }
    }
}

uint32_t tq_card(const uint8_t *glyphs, uint32_t bytes, const char *addr, const char *key, volatile uint32_t *out, uint32_t cap)
{
    if (cap < TEXT_CARD_END || !addr || !addr[0] || !tq_card_ok(glyphs, bytes))
        return 0;
    const uint32_t *h = (const uint32_t *)glyphs;
    const int32_t gap = (int32_t)(h[4] >> 16) * 64, title_base = (int32_t)(h[5] & 0xffffu);
    const int32_t addr_base = (int32_t)(h[5] >> 16), key_base = (int32_t)(h[6] & 0xffffu);
    const char *const digits = key && key[0] ? key : "?";
    static struct card_line title, lines; /* not on the stack: about 1.3 KiB each */
    title.n = lines.n = 0;
    /* the title, its bitmap centred */
    const struct card_item *t = card_find(glyphs, TEXT_CARD_TITLE), *k = card_find(glyphs, TEXT_CARD_KEY);
    const int32_t tw = (int32_t)(t->size & 0xffffu);
    if (!card_put(&title, t, (((int32_t)TEXT_CARD_W - tw) / 2 - (int16_t)(t->d & 0xffffu)) * 64, title_base, TEXT_CARD_INK_TITLE))
        return 0;
    /* the address, then the word Key and the key's digits: each line centred on its advances */
    const int32_t aw = card_width(glyphs, addr), kw = card_width(glyphs, digits);
    if (aw < 0 || kw < 0)
        return 0;
    int32_t pen = ((int32_t)TEXT_CARD_W * 64 - aw) / 2;
    if (!card_chars(&lines, glyphs, addr, &pen, addr_base, TEXT_CARD_INK_ADDR))
        return 0;
    pen = ((int32_t)TEXT_CARD_W * 64 - ((int32_t)k->advance + gap + kw)) / 2;
    if (!card_put(&lines, k, pen, key_base, TEXT_CARD_INK_LABEL))
        return 0;
    pen += (int32_t)k->advance + gap;
    if (!card_chars(&lines, glyphs, digits, &pen, key_base, TEXT_CARD_INK_KEY) || !card_inside(&title, TEXT_CARD_TITLE_H) ||
        !card_inside(&lines, TEXT_CARD_LINES_H))
        return 0;
    card_write(glyphs, &title, TEXT_CARD_TITLE_H, out + TEXT_CARD_AT / 4u);
    card_write(glyphs, &lines, TEXT_CARD_LINES_H, out + TEXT_CARD_LINES_AT / 4u);
    return TEXT_CARD_END;
}

void tg_mark(struct text_draft *d, const uint32_t box[4], const uint32_t field[4], uint32_t colour, const uint32_t *probe,
             uint32_t count, uint32_t cover)
{
    struct text_head *h = &d->grid.head;
    if (box[2] <= box[0] || box[3] <= box[1] || field[2] <= field[0] || field[3] <= field[1] || box[2] > d->layout_w ||
        box[3] > d->layout_h || field[2] > d->layout_w || field[3] > d->layout_h || !count || count > TEXT_PROBES || !cover ||
        cover > 4) /* the shader adds the cover probes' colours, 10 bits a channel: 4 of 255 at most */
        return;
    h->mark_a = box[0] | box[1] << 16, h->mark_z = box[2] | box[3] << 16;
    h->mark_fa = field[0] | field[1] << 16, h->mark_fz = field[2] | field[3] << 16;
    h->mark_pal = (colour & 15u) | count << 8 | cover << 16;
    for (uint32_t i = 0; i < TEXT_PROBES; i++)
        h->probe[i] = i < count ? probe[i] : 0;
    grow(d, box[0], box[1], box[2], box[3]);
    grow(d, field[0], field[1], field[2], field[3]);
}

void tg_graph(struct text_draft *d, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t pal, const uint32_t line[3])
{
    struct text_head *h = &d->grid.head;
    if (x1 <= x0 || y1 <= y0 || x1 > d->layout_w || y1 > d->layout_h)
        return;
    h->graph_a = x0 | y0 << 16, h->graph_z = x1 | y1 << 16, h->graph_pal = pal, h->graph_n = 0;
    for (uint32_t i = 0; i < 3; i++)
        h->graph_line[i] = line[i] < y1 - y0 ? line[i] : 0;
    grow(d, x0, y0, x1, y1);
}

void tg_bar(struct text_draft *d, uint32_t height, uint32_t kind)
{
    struct text_head *h = &d->grid.head;
    if (h->graph_n < TEXT_BARS)
        h->bar[h->graph_n++] = (uint16_t)((height > 0xfffu ? 0xfffu : height) | (kind & 3u) << 12);
}

void tg_finish(struct text_draft *d, uint32_t shown_w, uint32_t shown_h)
{
    struct text_head *h = &d->grid.head;
    const uint32_t s = h->shift;
    if (!d->x1) {
        h->origin = h->size = 0;
        return;
    }
    const uint32_t x0 = d->x0 >> s, y0 = d->y0 >> s;
    uint32_t x1 = (d->x1 + (1u << s) - 1) >> s, y1 = (d->y1 + (1u << s) - 1) >> s;
    x1 = x1 > shown_w ? shown_w : x1, y1 = y1 > shown_h ? shown_h : y1;
    h->origin = x0 | y0 << 16;
    h->size = (x1 > x0 ? x1 - x0 : 0) | (y1 > y0 ? y1 - y0 : 0) << 16;
}

uint64_t tg_sum(const struct text_draft *d)
{
    const uint64_t *w = (const uint64_t *)&d->grid;
    uint64_t h = 1469598103934665603ull;
    for (uint64_t i = 0; i < sizeof d->grid / 8; i++)
        h = (h ^ w[i]) * 1099511628211ull;
    return h;
}

uint32_t tg_pick(struct text_up *u, uint64_t sum, uint32_t size, uint32_t marker, int *copy)
{
    *copy = 0;
    if (u->ok[u->now] && u->sum[u->now] == sum)
        return u->now;
    const uint32_t other = u->now ^ 1u;
    if (u->ok[other] && (int32_t)(marker - u->seq[other]) < 0)
        return u->ok[u->now] ? u->now : 2u; /* a frame in flight still reads the other: this one once more, its size */
    *copy = 1;
    u->ok[other] = 1, u->sum[other] = sum, u->size[other] = size, u->now = other;
    return other;
}
