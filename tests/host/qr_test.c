/* qr_test.c - common/ng_qr.c read back by a decoder written apart from it.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The decoder here shares no line with the encoder: its field arithmetic is by tables, it checks the code by its
 * syndromes (not by dividing again), reads the format bits from both copies against all 32 valid words, and walks the
 * modules with a direction it turns itself. tests/host/qr_decode.py reads the same codes with OpenCV's reader.
 *   qr_test                 the test
 *   qr_test --dump <text>   the code as lines of 0 and 1, for qr_decode.py
 */
#include <stdio.h>
#include <string.h>

#include "../../common/ng_qr.h"

static int failed;
#define EXPECT(c, ...) do { if (!(c)) { failed++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint8_t gexp[512], glog[256];

static void tables(void)
{
    unsigned x = 1;
    for (unsigned i = 0; i < 255; i++) {
        gexp[i] = gexp[i + 255] = (uint8_t)x;
        glog[x] = (uint8_t)i;
        x <<= 1;
        if (x & 0x100)
            x ^= 0x11d;
    }
}

static unsigned mul(unsigned a, unsigned b)
{
    return a && b ? gexp[glog[a] + glog[b]] : 0;
}

static int dark(const uint8_t *bits, unsigned n, unsigned x, unsigned y)
{
    return ng_qr_dark(bits, n, x, y);
}

/* the 32 valid format words (the standard's BCH code with its fixed pattern): nearest to `got`, its distance */
static unsigned format_nearest(unsigned got, unsigned *distance)
{
    unsigned best = 0, best_d = 99;
    for (unsigned data = 0; data < 32; data++) {
        unsigned r = data << 10;
        for (int i = 14; i >= 10; i--)
            if (r >> i & 1)
                r ^= 0x537u << (i - 10);
        const unsigned word = ((data << 10) | r) ^ 0x5412u;
        unsigned d = 0;
        for (unsigned x = word ^ got; x; x &= x - 1)
            d++;
        if (d < best_d)
            best_d = d, best = data;
    }
    *distance = best_d;
    return best;
}

static int is_function(unsigned n, unsigned x, unsigned y)
{
    if ((x < 9 && y < 9) || (x >= n - 8 && y < 9) || (x < 9 && y >= n - 8))
        return 1; /* finders, separators, format bits, the dark module */
    if (x == 6 || y == 6)
        return 1;
    if (n > 21 && x >= n - 9 && x <= n - 5 && y >= n - 9 && y <= n - 5)
        return 1;
    return 0;
}

static int mask_bit(unsigned m, unsigned i, unsigned j) /* i the row, j the column, as the standard writes them */
{
    switch (m) {
    case 0: return (i + j) % 2 == 0;
    case 1: return i % 2 == 0;
    case 2: return j % 3 == 0;
    case 3: return (i + j) % 3 == 0;
    case 4: return (i / 2 + j / 3) % 2 == 0;
    case 5: return (i * j) % 2 + (i * j) % 3 == 0;
    case 6: return ((i * j) % 2 + (i * j) % 3) % 2 == 0;
    default: return ((i + j) % 2 + (i * j) % 3) % 2 == 0;
    }
}

/* returns the text's length, or -1 with *why set */
static int decode(const uint8_t *bits, unsigned n, char *out, unsigned cap, const char **why, unsigned *mask_out)
{
    static const unsigned total[4] = { 26, 44, 70, 100 }, ec[4] = { 7, 10, 15, 20 };
    *why = "";
    if (n < 21 || n > 33 || (n - 21) % 4)
        return *why = "the side is no version 1 to 4", -1;
    const unsigned v = (n - 21) / 4;
    /* the three finders: 7 x 7 dark, 5 x 5 light, 3 x 3 dark, a light separator */
    const unsigned fx[3] = { 0, n - 7, 0 }, fy[3] = { 0, 0, n - 7 };
    for (unsigned f = 0; f < 3; f++)
        for (int y = -1; y <= 7; y++)
            for (int x = -1; x <= 7; x++) {
                const int ax = (int)fx[f] + x, ay = (int)fy[f] + y;
                if (ax < 0 || ay < 0 || ax >= (int)n || ay >= (int)n)
                    continue;
                const int ring = x < 0 || y < 0 || x > 6 || y > 6 ? 4 : (x == 0 || y == 0 || x == 6 || y == 6) ? 3
                                 : (x == 1 || y == 1 || x == 5 || y == 5) ? 2 : 1;
                if (dark(bits, n, (unsigned)ax, (unsigned)ay) != (ring == 3 || ring == 1))
                    return *why = "a finder is not as the standard draws it", -1;
            }
    for (unsigned i = 8; i < n - 8; i++)
        if (dark(bits, n, i, 6) != (i % 2 == 0) || dark(bits, n, 6, i) != (i % 2 == 0))
            return *why = "a timing pattern is wrong", -1;
    if (v)
        for (unsigned y = 0; y < 5; y++)
            for (unsigned x = 0; x < 5; x++) {
                const int edge = x == 0 || y == 0 || x == 4 || y == 4, mid = x == 2 && y == 2;
                if (dark(bits, n, n - 9 + x, n - 9 + y) != (edge || mid))
                    return *why = "the alignment pattern is wrong", -1;
            }
    if (!dark(bits, n, 8, n - 8))
        return *why = "the dark module is light", -1;
    /* the format bits: bit 14 first. Copy 1 round the top left finder, copy 2 split between the other two */
    static const uint8_t c1x[15] = { 0, 1, 2, 3, 4, 5, 7, 8, 8, 8, 8, 8, 8, 8, 8 };
    static const uint8_t c1y[15] = { 8, 8, 8, 8, 8, 8, 8, 8, 7, 5, 4, 3, 2, 1, 0 };
    unsigned w1 = 0, w2 = 0;
    for (unsigned k = 0; k < 15; k++) {
        w1 = w1 << 1 | (unsigned)dark(bits, n, c1x[k], c1y[k]);
        w2 = w2 << 1 | (unsigned)(k < 7 ? dark(bits, n, 8, n - 1 - k) : dark(bits, n, n - 8 + (k - 7), 8));
    }
    unsigned d1, d2;
    const unsigned f1 = format_nearest(w1, &d1), f2 = format_nearest(w2, &d2);
    if (d1 || d2 || f1 != f2)
        return *why = "the format bits are no valid word, or the two copies differ", -1;
    if (f1 >> 3 != 1)
        return *why = "the level is not L", -1;
    const unsigned mask = f1 & 7;
    *mask_out = mask;
    /* the codewords: up the rightmost pair of columns, down the next, and so on */
    uint8_t cw[100];
    memset(cw, 0, sizeof cw);
    unsigned at = 0, left_over_dark = 0;
    int up = 1;
    for (int col = (int)n - 1; col > 0; col -= 2) {
        if (col == 6)
            col--;
        for (unsigned step = 0; step < n; step++) {
            const unsigned row = up ? n - 1 - step : step;
            for (int k = 0; k < 2; k++) {
                const unsigned x = (unsigned)(col - k);
                if (is_function(n, x, row))
                    continue;
                const int bit = dark(bits, n, x, row) ^ mask_bit(mask, row, x);
                if (at < total[v] * 8) {
                    cw[at >> 3] |= (uint8_t)(bit << (7 - (at & 7)));
                    at++;
                } else
                    left_over_dark += (unsigned)bit;
            }
        }
        up = !up;
    }
    if (at != total[v] * 8)
        return *why = "the code holds fewer modules than its codewords need", -1;
    if (left_over_dark)
        return *why = "a module past the last codeword is dark under the mask", -1;
    /* the syndromes: the codeword polynomial at a^0 .. a^(ec - 1), every one 0 in a valid code */
    for (unsigned s = 0; s < ec[v]; s++) {
        unsigned acc = 0;
        for (unsigned i = 0; i < total[v]; i++)
            acc = mul(acc, gexp[s]) ^ cw[i];
        if (acc)
            return *why = "a Reed-Solomon syndrome is not 0", -1;
    }
    if (cw[0] >> 4 != 4)
        return *why = "the mode is not bytes", -1;
    const unsigned len = (unsigned)(cw[0] & 15) << 4 | cw[1] >> 4;
    if (len + 2 > total[v] - ec[v] || len >= cap)
        return *why = "the length does not fit the version", -1;
    for (unsigned i = 0; i < len; i++)
        out[i] = (char)((cw[1 + i] & 15) << 4 | cw[2 + i] >> 4);
    out[len] = 0;
    if (cw[1 + len] & 15)
        return *why = "no terminator after the text", -1;
    for (unsigned i = len + 2, k = 0; i < total[v] - ec[v]; i++, k++)
        if (cw[i] != (k % 2 ? 0x11 : 0xec))
            return *why = "a pad codeword is wrong", -1;
    return (int)len;
}

int main(int argc, char **argv)
{
    uint8_t bits[NG_QR_BITS];
    if (argc == 3 && !strcmp(argv[1], "--dump")) {
        const unsigned n = ng_qr_encode(argv[2], (unsigned)strlen(argv[2]), bits);
        for (unsigned y = 0; y < n; y++) {
            for (unsigned x = 0; x < n; x++)
                putchar('0' + ng_qr_dark(bits, n, x, y));
            putchar('\n');
        }
        return n ? 0 : 1;
    }
    tables();
    /* the addresses the loader makes, and every length up to one too many */
    static const char *const fixed[] = { "http://192.168.1.100:8111/?k=482913", "http://10.0.0.2:8111/?k=000000",
                                         "http://255.255.255.255:65535/?k=999999", "A", "HTTP://X" };
    char text[128], back[128];
    unsigned codes = 0, masks = 0;
    for (unsigned t = 0; t < sizeof fixed / sizeof fixed[0] + NG_QR_MAX_TEXT + 1; t++) {
        unsigned len;
        if (t < sizeof fixed / sizeof fixed[0]) {
            len = (unsigned)strlen(fixed[t]);
            memcpy(text, fixed[t], len + 1);
        } else {
            len = t - (unsigned)(sizeof fixed / sizeof fixed[0]) + 1; /* 1 .. 79 */
            unsigned seed = len * 2654435761u;
            for (unsigned i = 0; i < len; i++) {
                seed = seed * 1664525u + 1013904223u;
                text[i] = (char)(1 + (seed >> 24) % 255); /* every byte but 0 */
            }
            text[len] = 0;
        }
        const unsigned n = ng_qr_encode(text, len, bits);
        const unsigned want = len == 0 ? 0 : len <= 17 ? 21 : len <= 32 ? 25 : len <= 53 ? 29 : len <= 78 ? 33 : 0;
        EXPECT(n == want, "%u bytes: side %u, expected %u", len, n, want);
        if (!n)
            continue;
        const char *why;
        unsigned mask = 9;
        const int got = decode(bits, n, back, sizeof back, &why, &mask);
        EXPECT(got == (int)len && !memcmp(back, text, len), "%u bytes: read back %d bytes (%s)", len, got, why);
        for (unsigned i = n * n; i < NG_QR_BITS * 8; i++)
            EXPECT(!(bits[i >> 3] >> (i & 7) & 1), "%u bytes: a bit past the last module is set", len);
        codes++;
        masks |= 1u << mask;
    }
    EXPECT(ng_qr_encode("", 0, bits) == 0, "an empty text made a code");
    /* a wrong module must not pass the decoder: the test is not blind */
    {
        const char *why;
        unsigned mask;
        const unsigned n = ng_qr_encode(fixed[0], (unsigned)strlen(fixed[0]), bits);
        bits[(20 * n + 20) >> 3] ^= (uint8_t)(1u << ((20 * n + 20) & 7));
        EXPECT(decode(bits, n, back, sizeof back, &why, &mask) < 0, "a code with a module turned over was read as good");
    }
    unsigned kinds = 0;
    for (unsigned m = masks; m; m &= m - 1)
        kinds++;
    EXPECT(kinds >= 3, "only %u of the 8 masks were ever chosen", kinds);
    if (failed)
        printf("FAILED qr_test: %d\n", failed);
    else
        printf("ok qr_test (%u codes read back, %u of the 8 masks chosen)\n", codes, kinds);
    return failed != 0;
}
