/* fx.h - the L3+R3 effect after a live render-size change: ps5-mvfg's two fixes (Sword, m3b3/upscale_live.inc:
 * ul_fx_check, and the effect's colour image's own memory, his V0.9 TEST 6, switch nofxown), the core's part.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure: no call of the system and nothing of the core. The system's memory calls, the clock and the GPU's progress come
 * in through struct ng_fx_env, so the PC runs it against a stand-in game (tests/host/fx_test.c). core/show.c ties it to
 * the game at every flip.
 *
 * What the game does (his findings, ps5-mvfg-memory findings/2026-12-04-taa-live-render-change-garbage.md, and NG's
 * reads of the game on the console, work/reports/descfx/console-facts-fx.md): the full-screen effect L3+R3 turns on and
 * off draws its own scene into a render-size pair of images (colour, and a mask) and its tonemap (then a blur and a
 * composite) samples an output-size pair. As the game starts the two sizes are the same. At a lower render the game's
 * device reset makes the output-size pair again at the size the game started with, and no pass of the frame draws
 * into it: the tonemap samples memory that holds other images (green and yellow blocks over the whole frame). The game
 * keeps the four images in four globals (the profile's live.fx), each a pointer to a view object whose texture object
 * is 8 bytes on. They are set from the game's start, with the effect on or off, and the objects keep their addresses
 * over a reset; their bases, sizes and descriptor-heap entries change. Whether the effect is on is a byte of the
 * game's own (the one its frame reads before it passes the render-size pair to the upscaler).
 * (ps5-mvfg read the images from eboot + 0xe7c5590, his own copy of the upscaler call's inputs, so for him the images
 * appeared when the effect started.)
 *
 * 1. The descriptors (his ul_fx_check, ul_fx_frame). When the two objects' sizes differ and their formats match, every
 *    entry of the game's descriptor heap that is byte for byte the output-size image's gets the render-size image's
 *    descriptor of its own set (the nearest entry, within 256 on either side, whose words 0 to 3 are the render-size
 *    image's), so the effect samples the scene it drew, as at the start's size. The output-size image's own entry is
 *    one of them, so a check whose output-size entry already holds the render-size image's words is done at once,
 *    without a look at the heap. When:
 *      - on the first 16 frames after each reset that went through NG's size blob (the game's images are new), until
 *        both images are settled, whether the effect is on or not: the entries are right before it starts;
 *      - on the first 16 frames after the effect starts (its state byte from 0 to 1), the same way;
 *      - twice a second while the effect is on.
 *    A pair for which no copy was found is not searched again until a reset (the failed key). NG's own: each entry
 *    written is flushed from the processor's cache (the GPU reads the heap).
 * 2. The colour image's own memory (his ul_fxo_*). The game lets images it does not expect to be alive together share
 *    physical memory; at 720p the effect's colour image shares its pages with colour tables whose passes write them
 *    between the effect's draws and its tonemap's read (8 x 8 blocks over about 9 % of the frame). With the effect on,
 *    NG reads which direct memory lies under the render-size colour image (its texels and its compression keys, in
 *    64 KiB pages), takes new direct memory of that size, zeroes it, and maps it over the image's addresses (fixed,
 *    with the game's protection), so every descriptor and register the game holds stays valid and only the effect
 *    writes it. NG does not look for who else maps the image's memory (ps5-mvfg did not either): the system only
 *    answers that one mapping at a time, and the walk over the game's 9,500 to 12,800 mappings held the game's flip
 *    for 18 to 24 s at the effect's first start, about 1.9 ms a mapping (six games of three base PS5s, beta5 to
 *    beta7; every one of them had 3 or 4 other mappings of it, the Pro at 720p 15 to 19). So nothing here asks the
 *    system for more than the one mapping an address lies in, and the record gives the longest time this part held
 *    a flip (mem_us_max). It goes in at a flip
 *    where the GPU has finished every frame of the game before (NG's end marker of the frame before is back; while
 *    frame generation shows, the flip waits for it up to 50 ms, at most every quarter of a second, 8 times an image),
 *    or once the effect has been off for a second (nothing uses the addresses then). The game's memory goes back,
 *    NG's released:
 *      - before each reset of NG's (struct ng_live want differs from applied; the loader asks for the reset only after
 *        it, loader/live.c) and when NG leaves (struct ng_fx_block leave), and with the switch fx_memory 0: at such a
 *        flip, or after a second without one, at once; at once while the effect is off;
 *      - at once when the game's own reset is asked for or runs, or the images are at the start's size again.
 *    The addresses no longer NG's (the game mapped them again): NG's released. After a reset NG did not see coming,
 *    the game's memory is not put back (it may be something else's by then): NG's stays, the record says so (kept),
 *    and NG's resets no longer wait for it.
 * Both only while a live render below the start's size is in (struct ng_live applied not 0): with the settings as they
 * ship, or at the start's size, nothing of the game's is read or written.
 */
#ifndef NG_CORE_FX_H
#define NG_CORE_FX_H

#include <stdint.h>

#include "../common/ng_fx.h"

#define NG_FX_TRIES     16u              /* frames the descriptor check runs after a reset or a start of the effect */
#define NG_FX_SCAN      (2ull << 20)     /* the heap searched on each side of the output-size image's own entry */
#define NG_FX_NEAR      (256ull * 32ull) /* how far from a copy its set's render-size entry may be */
#define NG_FX_PAGE      0x10000ull       /* the image's memory in 64 KiB pages */
#define NG_FX_FIXED     0x10             /* SCE_KERNEL_MAP_FIXED */
#define NG_FX_DIRECT    2u               /* sceKernelVirtualQuery: a mapping of direct memory */
#define NG_FX_META_MAX  (64ull << 20)    /* the compression keys at most this far after the image's base */
#define NG_FX_WAIT_TRIES 8u              /* flips that wait for the GPU, for one image */

/* sceKernelVirtualQuery's answer (SceKernelVirtualQueryInfo) */
struct ng_fx_vq {
    uint64_t start, end, offset; /* the mapping, and the direct memory under its start */
    int32_t prot, mtype;
    uint32_t bits;               /* NG_FX_DIRECT and others */
    char name[32];
    uint32_t pad;
};
_Static_assert(sizeof(struct ng_fx_vq) == 72, "SceKernelVirtualQueryInfo is 72 bytes");

struct ng_fx_env {
    void *ctx;
    uint64_t hz; /* ticks of now() per second */
    /* the mapping `at` lies in. 0 = answered. There is no "the next mapping after it" here, on purpose: that is what
     * a walk of the game's mappings is made of, and one held the game's flip for 18 to 24 s (see 2. above) */
    int (*query)(void *ctx, uint64_t at, struct ng_fx_vq *q);
    /* direct memory of the game's free memory: 0 = taken; NG_FX_NO_ROOM = the game keeps what it needs */
    int32_t (*alloc)(void *ctx, uint64_t bytes, int32_t type, int64_t *phys);
    /* fixed 0: anywhere, *at answered; fixed 1: at *at, over what is there */
    int32_t (*map)(void *ctx, uint64_t *at, uint64_t bytes, int32_t prot, int fixed, int64_t phys);
    int32_t (*unmap)(void *ctx, uint64_t at, uint64_t bytes);
    int32_t (*release)(void *ctx, int64_t phys, uint64_t bytes);
    void (*zero)(void *ctx, uint64_t at, uint64_t bytes);  /* 0 written, and out of the processor's cache */
    void (*flush)(void *ctx, uint64_t at, uint64_t bytes); /* out of the processor's cache, for the GPU */
    uint64_t (*now)(void *ctx);
    /* 1 = the GPU has finished every frame of the game before this flip (it may wait up to 50 ms for it), 0 = it did
     * not see that, -1 = it cannot tell now (no frame generation shows, or the frame before had no work of NG's) */
    int (*caught_up)(void *ctx);
};
#define NG_FX_NO_ROOM (-200)

/* what the flip sees: struct ng_fx_block, struct ng_live and the game's two reset bytes, read by core/show.c */
struct ng_fx_in {
    const struct ng_fx_block *places; /* NULL = no block */
    uint64_t applied, want, reset_calls;
    uint8_t pending, in_reset;
    uint8_t memory;                   /* the switch fx_memory */
    uint8_t leave;                    /* struct ng_fx_block leave */
};

struct ng_fx {
    /* the descriptors */
    uint32_t tries;         /* flips the check still runs */
    uint32_t was_on;        /* the effect's state at the flip before */
    uint64_t epoch;         /* struct ng_live reset_calls at the last flip that looked */
    uint64_t next_check;    /* ticks: the next check while the effect is on */
    uint64_t failed[2];     /* a pair for which no copy was found (said once, searched again after a reset) */
    /* the colour image's own memory */
    uint32_t state;         /* enum ng_fx_mem, never NG_FX_MEM_KEPT (the record's word for HELD and stale) */
    int64_t phys;           /* NG's memory */
    uint64_t phys_bytes;
    uint64_t held_epoch;    /* reset_calls when it went in */
    uint32_t prepared;      /* the image below is looked at and may get NG's memory */
    uint64_t obj, base, len, orig, prep_epoch;
    int32_t prot;
    uint64_t left_obj, left_epoch; /* an image left alone in that reset epoch (looked at again after a reset) */
    uint64_t off_since;     /* ticks: the effect off with an image prepared */
    uint64_t back_since;    /* ticks: the game's memory wanted back while the effect runs */
    uint64_t next_wait;     /* ticks: the next flip that may wait for the GPU */
    uint32_t wait_tries;    /* of them for this image */
    uint64_t waited;        /* ticks this flip waited for the GPU (not counted as this part's own work) */
    uint32_t stale;         /* 1 = a reset ran while NG's memory was in */
};

void ng_fx_init(struct ng_fx *st, struct ng_fx_report *rep);
/* at every flip of the game */
void ng_fx_flip(struct ng_fx *st, const struct ng_fx_env *env, const struct ng_fx_in *in, struct ng_fx_report *rep);
/* the bytes of the image's memory from its base to the end of its compression keys, in whole pages: 0 when the
 * layout is not the one NG knows (4 bytes a texel, keys after the texels, at most NG_FX_META_MAX on) */
uint64_t ng_fx_image_bytes(uint64_t base, uint32_t w, uint32_t h, uint32_t bpp, uint64_t meta);
/* bytes a texel of a GPU image format (the T#'s format field); 0 = not handled */
uint32_t ng_fx_format_bytes(uint32_t format);

#endif
