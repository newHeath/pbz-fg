/* ng_qr.c - a QR code of a short text (ISO/IEC 18004), only as much of the standard as an address needs.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Versions 1 to 4, byte mode, error correction level L: at that level each of these versions is one block of data
 * codewords followed by its Reed-Solomon codewords, there is no version information (that starts at version 7) and at
 * most one alignment pattern. Level L because the code is shown large on a flat screen: nothing covers it, and the
 * lower level keeps the modules larger for the same text.
 * No table of the standard is typed in but the two counts a version (the codewords, and how many of them correct):
 * the Reed-Solomon generator and the format bits are worked out.
 * tests/host/qr_test.c reads every part back by its own decoder, and tests/host/qr_decode.py with a library's.
 */
#include "ng_qr.h"

#include <string.h>

static const uint8_t total_cw[4] = { 26, 44, 70, 100 };
static const uint8_t ec_cw[4] = { 7, 10, 15, 20 };

/* GF(2^8) over x^8 + x^4 + x^3 + x^2 + 1 */
static uint8_t gf_mul(uint8_t a, uint8_t b)
{
    unsigned z = 0;
    for (int i = 7; i >= 0; i--) {
        z = (z << 1) ^ ((z >> 7) * 0x11du);
        z ^= ((unsigned)b >> i & 1u) * a;
    }
    return (uint8_t)z;
}

/* the remainder of data(x) * x^n by the generator (x - 1)(x - a)...(x - a^(n-1)), a = 2: the n correction codewords */
static void rs_remainder(const uint8_t *data, unsigned len, unsigned n, uint8_t *out)
{
    uint8_t gen[20];
    memset(gen, 0, sizeof gen);
    gen[n - 1] = 1; /* the generator without its leading 1, highest power first */
    uint8_t root = 1;
    for (unsigned i = 0; i < n; i++) {
        for (unsigned j = 0; j < n; j++) {
            gen[j] = gf_mul(gen[j], root);
            if (j + 1 < n)
                gen[j] ^= gen[j + 1];
        }
        root = gf_mul(root, 2);
    }
    memset(out, 0, n);
    for (unsigned i = 0; i < len; i++) {
        const uint8_t f = data[i] ^ out[0];
        memmove(out, out + 1, n - 1);
        out[n - 1] = 0;
        for (unsigned j = 0; j < n; j++)
            out[j] ^= gf_mul(gen[j], f);
    }
}

struct grid {
    unsigned side;
    uint8_t dark[NG_QR_MAX_SIDE][NG_QR_MAX_SIDE]; /* [y][x] */
    uint8_t fixed[NG_QR_MAX_SIDE][NG_QR_MAX_SIDE]; /* 1 = a function module: no data, no mask */
};

static void fix(struct grid *g, int x, int y, int dark)
{
    if (x < 0 || y < 0 || x >= (int)g->side || y >= (int)g->side)
        return;
    g->dark[y][x] = (uint8_t)(dark != 0);
    g->fixed[y][x] = 1;
}

/* a finder with its light separator: 9 x 9 around (cx, cy), the parts outside the code dropped */
static void finder(struct grid *g, int cx, int cy)
{
    for (int dy = -4; dy <= 4; dy++)
        for (int dx = -4; dx <= 4; dx++) {
            const int d = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy);
            fix(g, cx + dx, cy + dy, d != 2 && d != 4);
        }
}

/* the 15 format bits of level L with `mask`: 5 bits of data, 10 of a BCH code, a fixed pattern over both; both copies */
static void format(struct grid *g, unsigned mask)
{
    const unsigned data = 1u << 3 | mask; /* level L is 01 */
    unsigned rem = data;
    for (int i = 0; i < 10; i++)
        rem = (rem << 1) ^ ((rem >> 9) * 0x537u);
    const unsigned bits = (data << 10 | (rem & 0x3ffu)) ^ 0x5412u;
    const int n = (int)g->side;
    for (int i = 0; i <= 5; i++)
        fix(g, 8, i, bits >> i & 1);
    fix(g, 8, 7, bits >> 6 & 1);
    fix(g, 8, 8, bits >> 7 & 1);
    fix(g, 7, 8, bits >> 8 & 1);
    for (int i = 9; i < 15; i++)
        fix(g, 14 - i, 8, bits >> i & 1);
    for (int i = 0; i < 8; i++)
        fix(g, n - 1 - i, 8, bits >> i & 1);
    for (int i = 8; i < 15; i++)
        fix(g, 8, n - 15 + i, bits >> i & 1);
    fix(g, 8, n - 8, 1); /* always dark */
}

static int masked(unsigned mask, unsigned x, unsigned y)
{
    switch (mask) {
    case 0: return (x + y) % 2 == 0;
    case 1: return y % 2 == 0;
    case 2: return x % 3 == 0;
    case 3: return (x + y) % 3 == 0;
    case 4: return (x / 3 + y / 2) % 2 == 0;
    case 5: return x * y % 2 + x * y % 3 == 0;
    case 6: return (x * y % 2 + x * y % 3) % 2 == 0;
    default: return ((x + y) % 2 + x * y % 3) % 2 == 0;
    }
}

static void apply_mask(struct grid *g, unsigned mask)
{
    for (unsigned y = 0; y < g->side; y++)
        for (unsigned x = 0; x < g->side; x++)
            if (!g->fixed[y][x] && masked(mask, x, y))
                g->dark[y][x] ^= 1;
}

/* the standard's four penalties: runs of one colour, 2 x 2 blocks of one colour, patterns that look as a finder,
 * and the share of dark modules away from a half */
static unsigned penalty(const struct grid *g)
{
    const unsigned n = g->side;
    unsigned p = 0, dark = 0;
    for (unsigned pass = 0; pass < 2; pass++)
        for (unsigned a = 0; a < n; a++) {
            unsigned run = 0, last = 2, window = 0;
            for (unsigned b = 0; b < n; b++) {
                const unsigned v = pass ? g->dark[b][a] : g->dark[a][b];
                if (v == last) {
                    if (++run == 5)
                        p += 3;
                    else if (run > 5)
                        p++;
                } else {
                    run = 1;
                    last = v;
                }
                /* 1 0 1 1 1 0 1 with four light modules on one side, read as 11 modules in a row */
                window = (window << 1 | v) & 0x7ffu;
                if (b >= 10 && (window == 0x5d0u || window == 0x05du))
                    p += 40;
            }
        }
    for (unsigned y = 0; y < n; y++)
        for (unsigned x = 0; x < n; x++) {
            dark += g->dark[y][x];
            if (x + 1 < n && y + 1 < n && g->dark[y][x] == g->dark[y][x + 1] && g->dark[y][x] == g->dark[y + 1][x] &&
                g->dark[y][x] == g->dark[y + 1][x + 1])
                p += 3;
        }
    const unsigned total = n * n;
    const unsigned off = dark * 20 > total * 10 ? dark * 20 - total * 10 : total * 10 - dark * 20; /* |share - 50 %| in 5 % steps */
    return p + off / total * 10;
}

unsigned ng_qr_encode(const char *text, unsigned len, uint8_t bits[NG_QR_BITS])
{
    memset(bits, 0, NG_QR_BITS);
    unsigned v = 0;
    while (v < 4 && len > (unsigned)(total_cw[v] - ec_cw[v]) - 2u)
        v++; /* the mode's 4 bits and the length's 8 take 12 bits: with the bytes on whole codewords, 2 codewords */
    if (!len || v == 4)
        return 0;
    const unsigned data_n = total_cw[v] - ec_cw[v], ec_n = ec_cw[v];

    /* the codewords: 0100, the length, the bytes, four 0 bits (they fill the last half codeword), then the two pad
     * codewords in turn */
    uint8_t cw[100];
    memset(cw, 0, sizeof cw);
    cw[0] = (uint8_t)(0x40u | len >> 4);
    cw[1] = (uint8_t)(len << 4);
    for (unsigned i = 0; i < len; i++) {
        const uint8_t c = (uint8_t)text[i];
        cw[1 + i] |= (uint8_t)(c >> 4);
        cw[2 + i] = (uint8_t)(c << 4);
    }
    for (unsigned i = len + 2, pad = 0; i < data_n; i++, pad ^= 1)
        cw[i] = pad ? 0x11 : 0xec;
    rs_remainder(cw, data_n, ec_n, cw + data_n);

    static struct grid g, best; /* not on the stack: the loader's is small */
    memset(&g, 0, sizeof g);
    const int n = (int)(g.side = 21 + 4 * v);
    finder(&g, 3, 3);
    finder(&g, n - 4, 3);
    finder(&g, 3, n - 4);
    if (v) /* versions 2 to 6: one alignment pattern, 5 x 5 around (side - 7, side - 7) */
        for (int dy = -2; dy <= 2; dy++)
            for (int dx = -2; dx <= 2; dx++)
                fix(&g, n - 7 + dx, n - 7 + dy, ((dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy)) != 1);
    for (int i = 8; i < n - 8; i++) { /* the timing patterns */
        fix(&g, i, 6, i % 2 == 0);
        fix(&g, 6, i, i % 2 == 0);
    }
    format(&g, 0); /* reserves the format bits' places */

    /* the codewords' bits, the highest of each first, in column pairs from the right, up and down in turn, past the
     * vertical timing pattern; the few modules left over stay light */
    unsigned at = 0;
    const unsigned bits_n = (data_n + ec_n) * 8;
    for (int right = n - 1; right >= 1; right -= 2) {
        if (right == 6)
            right = 5;
        for (int vert = 0; vert < n; vert++)
            for (int j = 0; j < 2; j++) {
                const int x = right - j, y = ((right + 1) & 2) == 0 ? n - 1 - vert : vert;
                if (!g.fixed[y][x] && at < bits_n) {
                    g.dark[y][x] = cw[at >> 3] >> (7 - (at & 7u)) & 1;
                    at++;
                }
            }
    }

    unsigned best_p = ~0u;
    for (unsigned mask = 0; mask < 8; mask++) {
        apply_mask(&g, mask);
        format(&g, mask);
        const unsigned p = penalty(&g);
        if (p < best_p) {
            best_p = p;
            best = g;
        }
        apply_mask(&g, mask); /* off again */
    }
    for (unsigned y = 0; y < best.side; y++)
        for (unsigned x = 0; x < best.side; x++)
            if (best.dark[y][x]) {
                const unsigned i = y * best.side + x;
                bits[i >> 3] |= (uint8_t)(1u << (i & 7u));
            }
    return best.side;
}
