/* ng_fx.h - the L3+R3 effect at a lower render (core/fx.c): the game's places the core needs for it, and what the core
 * did, for the loader's status.txt.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 *   L   written by the loader
 *   C   written by the core, at the game's flip
 *
 * struct ng_fx_block lives NG_FX_OFFSET from struct ng_shared: after the game patches' words (0xf00 .. 0xf90,
 * common/ng_ui.h), at the end of the game's spare data (the loader refuses a profile whose spare data ends before it).
 * The loader fills it from the game profile (struct ng_game live.fx) when the live render's size entry goes in
 * (loader/live.c) and clears it at NG's stop; base = 0 tells the core that nothing of the effect is known.
 *
 * The record (struct ng_fx_report) lives in the core's own memory; the block's `report` names it. Only the core writes
 * it, at the game's flip; the loader reads it while the core runs (loader/live.c) and never after the core has gone.
 */
#ifndef NG_FX_H
#define NG_FX_H

#include <stdint.h>

#include "ng_ui.h"

#define NG_FX_OFFSET 0xf90u /* from struct ng_shared: after the game patches' words */

/* The game's places, from its image base; the offsets in the game's objects are one byte each. Per image (colour,
 * mask) the game keeps two globals, each a pointer to a view object whose texture object is `view_texture` on: one of
 * the image at the render size, and one of the image at the output size (the size the game started with) */
struct ng_fx_block {
    uint64_t base;                    /* L  the game's image base; 0 = no places for the effect: the core does nothing */
    volatile uint64_t report;         /* C  where struct ng_fx_report is, in the core's memory; 0 = none */
    uint32_t render[2];               /* L  the globals of the render-size images' views: [0] colour, [1] mask */
    uint32_t output[2];               /* L  ... and of the output-size images' views */
    uint32_t vt_texture;              /* L  the virtual table of a texture object, and of a view */
    uint32_t vt_view;
    uint32_t reset_pending;           /* L  the game's byte: its device reset asked for */
    uint32_t state;                   /* L  the effect's state byte in the first entry of the game's table (1 = on) */
    uint32_t state_index[2];          /* L  the two 32-bit indices of the entry the game's threads read */
    uint8_t state_step;               /* L  bytes from one entry of that table to the next */
    uint8_t view_texture;             /* L  in a view: its texture object */
    uint8_t tex_base;                 /* L  in a texture object: its base address, its width | height << 16 (and its
                                       *    format's bytes in the upper half), its descriptor-heap entry */
    uint8_t tex_size;
    uint8_t tex_entry;
    uint8_t mtype;                    /* L  the memory type of the game's GPU mappings */
    volatile uint8_t leave;           /* L  1 = NG leaves: the game's memory goes back under the effect's colour image */
    uint8_t pad;
};

_Static_assert(sizeof(struct ng_fx_block) == 64, "struct ng_fx_block is 64 bytes");
_Static_assert(NG_FX_OFFSET >= NG_SPARE_PATCH_HI, "struct ng_fx_block runs into the patches' words");
_Static_assert(NG_FX_OFFSET + sizeof(struct ng_fx_block) <= 0x1000u, "struct ng_fx_block runs past the game's 4 KiB of spare data");

#define NG_FX_MAGIC 0x3158464c474e4746ull /* "FGNGLFX1" */

/* why the core does nothing for the effect now (struct ng_fx_report gate) */
enum ng_fx_gate {
    NG_FX_ACTING,      /* a live render below the start's size, no reset asked for or running: the core looks */
    NG_FX_NO_PLACES,   /* struct ng_fx_block names no places (not this game, or the live render not usable) */
    NG_FX_NO_QUERY,    /* the system's sceKernelVirtualQuery was not found: nothing is read or written */
    NG_FX_AS_STARTED,  /* the game's images are at the size it started with: the effect needs nothing */
    NG_FX_RESET,       /* the game's device reset is asked for or runs */
};

/* the effect's colour image's own memory (struct ng_fx_report mem_state) */
enum ng_fx_mem {
    NG_FX_MEM_NONE,    /* none of NG's */
    NG_FX_MEM_READY,   /* NG's taken and zeroed, mapped nowhere yet */
    NG_FX_MEM_HELD,    /* NG's mapped over the colour image's addresses */
    NG_FX_MEM_KEPT,    /* NG's mapped there still, after a reset NG did not see coming: it stays, and NG's resets do not
                        * wait for it (the game's memory is never put back over it) */
};

/* why the memory part left an image alone (struct ng_fx_report mem_why) */
enum ng_fx_why {
    NG_FX_WHY_NONE,
    NG_FX_WHY_OBJECT,  /* not a texture object NG knows */
    NG_FX_WHY_LAYOUT,  /* not the layout NG knows: 4 bytes a texel, its compression keys after its texels */
    NG_FX_WHY_MAPPING, /* not inside one mapping of the game's direct memory */
    NG_FX_WHY_TYPE,    /* the game's memory there is not of the type its GPU mappings have */
    NG_FX_WHY_ROOM,    /* the game has too little direct memory free to spare it */
    NG_FX_WHY_ALLOC,   /* the system gave no memory, or it could not be mapped to be zeroed */
    NG_FX_WHY_SWAP,    /* NG's memory could not be mapped over the image (mem_rc) */
    NG_FX_WHY_SWITCH,  /* the switch fx_memory is 0 (debug build): the image keeps the game's memory */
};

struct ng_fx_report {
    uint64_t magic;                    /* NG_FX_MAGIC */
    volatile uint32_t gate;            /* enum ng_fx_gate */
    volatile uint32_t checks;          /* descriptor checks run (after each reset and each start of the effect, then
                                        * twice a second while the effect is on) */
    volatile uint32_t effect;          /* the effect's state at the last flip that read it: 0 off, 1 on */
    volatile uint32_t starts;          /* starts of the effect seen (its state byte from 0 to 1) */
    /* the descriptors, per image: [0] colour, [1] mask */
    volatile uint32_t found[2];        /* checks that found the two images of differing size, the output-size one's
                                        * entry not re-pointed yet: the heap was searched */
    volatile uint32_t size_render[2];  /* the last pair read: width | height << 16 of the render-size image, */
    volatile uint32_t size_output[2];  /* ... and of the output-size one */
    volatile uint32_t repointed[2];    /* heap entries re-pointed to the render-size image, all in all */
    volatile uint32_t last_n[2];       /* ... by the last check that wrote */
    volatile uint32_t orphans[2];      /* copies of the output-size entry with no render-size entry near them: left */
    volatile uint32_t no_copy[2];      /* checks that found no copy to re-point */
    volatile uint32_t on_frame;        /* checks that re-pointed, run on the first frames after a reset or a start of
                                        * the effect (the rest ran at the twice-a-second check) */
    volatile uint32_t check_us_max;    /* the longest check, in microseconds (it runs on the game's flip) */
    /* the colour image's own memory */
    volatile uint32_t mem_state;       /* enum ng_fx_mem */
    volatile uint32_t mem_why;         /* enum ng_fx_why: the last image left alone, and why */
    volatile int32_t mem_rc;           /* the system's last refusal (allocate, map), 0 = none */
    volatile uint32_t mem_format;      /* the image's format, as its descriptor gives it (word 1, bits 20 to 28) */
    volatile uint64_t mem_base;        /* the image's addresses: from, and how many bytes */
    volatile uint64_t mem_bytes;
    volatile uint64_t mem_orig;        /* the game's direct memory there, and NG's */
    volatile uint64_t mem_phys;
    volatile uint32_t mem_us_max;      /* the longest this part held one flip of the game, in microseconds, without
                                        * its wait for the GPU: reading the image, taking and zeroing memory, the maps */
    volatile uint32_t wait_us_max;     /* the longest wait for the GPU at a flip, in microseconds (50 ms at most) */
    volatile uint32_t swaps_frame;     /* NG's memory put in at a flip that found the GPU done with the frames before */
    volatile uint32_t swaps_off;       /* ... with the effect off for a second */
    volatile uint32_t backs;           /* the game's memory put back (then NG's released) */
    volatile uint32_t backs_now;       /* ... of them without a flip that found the GPU done (a second waited) */
    volatile uint32_t lost;            /* NG's memory released because the game mapped the addresses again itself */
    volatile uint32_t kept;            /* a reset ran while NG's memory was in: NG's stays (the game's may be another's) */
    volatile uint32_t waits;           /* flips that waited for the GPU, and of them those that did not see it done */
    volatile uint32_t waits_out;
    volatile uint64_t bytes_mapped;    /* NG's memory put over the image, all in all */
};

#endif
