/* ng_abi.h - the contract between the three parts: loader, core, generator.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 *   loader      its own process. Finds the console, firmware and game, picks the game profile, puts the core and
 *               ONE generator into the game, adds the settings tab, writes the status file.
 *   core        inside the game. Owns the frame hook, the memory, the GPU layer, the pacing and the display.
 *   generator   inside the game, one of motion / fsr3. Turns two game frames into generated frames.
 *               It owns no memory and no thread: it asks the core for images and runs on the core's thread.
 *
 * DRAFT: the GPU types below are placeholders until gpu/ng_gpu.h is written from the audit of the old driver.
 */
#ifndef NG_ABI_H
#define NG_ABI_H

#include <stdint.h>

#include "ng_switch.h"

#define NG_ABI_VERSION 1u

enum ng_console { NG_CONSOLE_UNKNOWN, NG_CONSOLE_PS5, NG_CONSOLE_PS5_PRO };

/* what the loader found out, handed to the core once at start */
struct ng_boot {
    uint32_t abi;              /* NG_ABI_VERSION */
    uint32_t console;          /* enum ng_console */
    uint32_t firmware;         /* for example 0x1300 for 13.00; 0 = unknown */
    uint32_t game;             /* index of the game profile the loader matched */
    uint32_t display_w, display_h, display_hz;
    uint32_t hdr;              /* 1 = the game presents HDR */
    struct ng_cfg cfg;         /* settings at start; later changes arrive through ng_core_api.set_cfg */
};

/* one picture on the GPU. Opaque for generators: they pass it to the GPU layer */
struct ng_image;

/* one game frame as the core hands it to a generator */
struct ng_frame {
    struct ng_image *color;    /* the picture the game presented */
    struct ng_image *depth;    /* 0 if the game profile has none */
    struct ng_image *motion;   /* the game's motion vectors, 0 if the game profile has none */
    uint32_t render_w, render_h; /* the size the game rendered at, inside the images */
    uint64_t time_ns;
    uint32_t reset;            /* 1 = no relation to the frame before (cut, load screen): do not blend across */
};

/* how much a generator needs, answered BEFORE any memory is taken, so the core can size its one allocation */
struct ng_gen_need {
    uint32_t image_count;
    uint64_t image_bytes;      /* total, at the given sizes */
    uint32_t shader_count;
};

struct ng_core_api;

struct ng_generator {
    uint32_t abi;              /* NG_ABI_VERSION */
    const char *name;
    int (*need)(const struct ng_boot *boot, uint32_t render_w, uint32_t render_h, struct ng_gen_need *out);
    int (*start)(const struct ng_core_api *core, const struct ng_boot *boot, uint32_t render_w, uint32_t render_h);
    /* make `count` pictures between prev and cur into out[0..count-1]; out[i] is shown at (i+1)/(count+1) */
    int (*generate)(const struct ng_frame *prev, const struct ng_frame *cur, struct ng_image **out, uint32_t count,
                    const struct ng_cfg *cfg);
    void (*stop)(void);
};

/* every generator module exports exactly this one symbol */
const struct ng_generator *ng_generator_entry(void);

#endif
