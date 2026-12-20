/* place_test.c - host test of the stub placement. SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <string.h>

#include "../../loader/place.h"

static int fails;
#define EXPECT(cond) \
    do { \
        if (!(cond)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            fails++; \
        } \
    } while (0)

extern const struct ng_game ng_game_gta6;

/* a stand-in game's code padding for the held place (loader/place.h): 0x10000..0x11000, every write counted */
static uint8_t game_pad[0x1000];
static int writes, wrote_lo, wrote_hi;
static int pad_rd(pid_t pid, uint64_t at, void *buf, size_t n)
{
    (void)pid;
    if (at < 0x10000 || at + n > 0x11000)
        return -1;
    memcpy(buf, game_pad + (at - 0x10000), n);
    return 0;
}
static int pad_wr(pid_t pid, uint64_t at, const void *buf, size_t n)
{
    (void)pid;
    if (at < 0x10000 || at + n > 0x11000)
        return -1;
    memcpy(game_pad + (at - 0x10000), buf, n);
    writes++, wrote_lo = (int)(at - 0x10000), wrote_hi = wrote_lo + (int)n;
    return 0;
}
static int all_are(int lo, int hi, uint8_t v)
{
    for (int i = lo; i < hi; i++)
        if (game_pad[i] != v)
            return 0;
    return 1;
}

/* The early path in loader/inject.c: the place is found and held when the core goes in, the blobs go in at the
 * release, the end clears only NG's own bytes. A piece of 0x300 bytes, the controller's 0x40 at 0x340 */
static void held_place(void)
{
    const struct ng_place_hold h0 = { 0x10400, 0x340, 0x340, 0x40, 0, 0 };
    struct ng_place_hold h = h0;

    /* nothing changed meanwhile: still held, the blobs go in, the end clears both stretches */
    memset(game_pad, 0, sizeof game_pad);
    EXPECT(ng_place_hold(&h, 1, pad_wr) == 0 && all_are(0x400, 0x780, NG_PLACE_HELD) && all_are(0x780, 0x1000, 0));
    EXPECT(ng_place_still_held(&h, 1, pad_rd) == 1);
    memset(game_pad + 0x400, 0x90, 0x300), h.piece_in = 1; /* the piece (its gap to 0x340 stays held) */
    memset(game_pad + 0x740, 0x91, 0x40), h.pad_in = 1;
    EXPECT(ng_place_clear(&h, 1, pad_rd, pad_wr, 1) == 3 && all_are(0, 0x1000, 0));

    /* another tool wrote its code into the held place between the probe and the release: no blob goes in, and the end
     * writes nothing there (its stretch stays the tool's); the other stretch, still only NG's bytes, is cleared */
    h = h0;
    memset(game_pad, 0, sizeof game_pad);
    EXPECT(ng_place_hold(&h, 1, pad_wr) == 0);
    game_pad[0x500] = 0xe9;
    EXPECT(ng_place_still_held(&h, 1, pad_rd) == 0);
    writes = 0;
    EXPECT(ng_place_clear(&h, 1, pad_rd, pad_wr, 1) == 2 && writes == 1 && wrote_lo == 0x740 && wrote_hi == 0x780);
    EXPECT(game_pad[0x500] == 0xe9 && all_are(0x400, 0x500, NG_PLACE_HELD) && all_are(0x740, 0x780, 0));

    /* the same in the controller's stretch */
    h = h0;
    memset(game_pad, 0, sizeof game_pad);
    EXPECT(ng_place_hold(&h, 1, pad_wr) == 0);
    game_pad[0x77f] = 0;
    EXPECT(ng_place_still_held(&h, 1, pad_rd) == 0);
    writes = 0;
    EXPECT(ng_place_clear(&h, 1, pad_rd, pad_wr, 1) == 1 && writes == 1 && wrote_lo == 0x400 && wrote_hi == 0x740);

    /* a start that ended before the release (the stop file): NG's held bytes go, the game's padding is as it was */
    h = h0;
    memset(game_pad, 0, sizeof game_pad);
    EXPECT(ng_place_hold(&h, 1, pad_wr) == 0 && ng_place_clear(&h, 1, pad_rd, pad_wr, 1) == 3 && all_are(0, 0x1000, 0));

    /* the piece still in use (the game's size entry points into it): it stays, the controller's blob goes */
    h = h0, h.piece_in = h.pad_in = 1;
    memset(game_pad + 0x400, 0x90, 0x380);
    EXPECT(ng_place_clear(&h, 1, pad_rd, pad_wr, 0) == 2 && all_are(0x400, 0x740, 0x90) && all_are(0x740, 0x780, 0));

    /* nothing held or written by this run (the place found, the upscaler not known): the end writes nothing there, as
     * when another tool took the zero bytes NG had found */
    const struct ng_place_hold none = { 0x10400, 0, 0x340, 0, 0, 0 };
    memset(game_pad, 0x55, sizeof game_pad);
    writes = 0;
    EXPECT(ng_place_still_held(&none, 1, pad_rd) == 0 && ng_place_clear(&none, 1, pad_rd, pad_wr, 1) == 0 && writes == 0);
    /* the normal path: the piece written (its stretch grows to the piece), no controller's blob */
    h = none, h.piece = 0x300, h.piece_in = 1;
    EXPECT(ng_place_clear(&h, 1, pad_rd, pad_wr, 1) == 1 && all_are(0x400, 0x700, 0) && all_are(0x700, 0x1000, 0x55));
    /* too long, or outside the game: nothing */
    h = h0, h.piece = NG_PLACE_HELD_MAX + 1;
    EXPECT(ng_place_hold(&h, 1, pad_wr) != 0 && ng_place_still_held(&h, 1, pad_rd) == 0);
    h = h0, h.at = 0x10f00;
    EXPECT(ng_place_hold(&h, 1, pad_wr) != 0 && ng_place_still_held(&h, 1, pad_rd) == 0);
}

int main(void)
{
    /* a small made-up game: padding 0x1000..0x2000, one known piece at 0x1400..0x1500 */
    static const struct ng_game g = { .pad_lo = 0x1000, .pad_hi = 0x2000, .pad_known = { { 0x1400, 0x100 } } };
    static uint8_t pad[0x1000];

    EXPECT(ng_place(&g, pad, 0x3b0) == 0x1000);            /* empty: the first aligned place */
    EXPECT(ng_place(&g, pad, 0x3e1) == 0x1540);            /* would touch the known piece's margin: goes after it */
    EXPECT(ng_place(&g, pad, 0x3e0) == 0x1000);            /* ends exactly at the margin */
    pad[0x10] = 0x90;                                       /* one byte in use at 0x1010 */
    EXPECT(ng_place(&g, pad, 0x100) == 0x1040);            /* 0x1011 + 32 = 0x1031 -> aligned 0x1040 */
    pad[0x150] = 1;
    EXPECT(ng_place(&g, pad, 0x100) == 0x1180);            /* 0x1040..0x1140 + margin hits 0x1150; next 0x1180 */
    EXPECT(ng_place(&g, pad, 0x300) == 0x1540);
    pad[0xfff] = 1;                                         /* the very last byte in use */
    EXPECT(ng_place(&g, pad, 0xa9f) == 0x1540);            /* 0x1540 + 0xa9f + 32 = 0x1fff: just clear of it */
    EXPECT(ng_place(&g, pad, 0xaa0) == 0);
    EXPECT(ng_place(&g, pad, 0) == 0 && ng_place(&g, pad, 0x2000) == 0);
    memset(pad, 0, sizeof pad);
    EXPECT(ng_place(&g, pad, 0x1000) == 0);                /* the known piece is in the way of the whole padding */
    EXPECT(ng_place(&g, pad, 0xac0) == 0x1540);            /* to the end of the padding: no margin needed there */

    /* the real profile, empty padding: the stub lands before every known piece */
    static uint8_t real[0x8f6c000 - 0x8f69300];
    const uint32_t at = ng_place(&ng_game_gta6, real, 944);
    EXPECT(at == 0x8f69300 && at + 944 + NG_PLACE_MARGIN <= 0x8f6a000);

    held_place();

    printf("%s place_test\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
