/* ng_game.h - a game profile: everything NG knows about one game, as data.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The loader and the core hold no game address. A game is one `struct ng_game` in games/<name>/game.c.
 * All addresses are offsets from where the game's main program is loaded.
 */
#ifndef NG_GAME_H
#define NG_GAME_H

#include <stdint.h>

struct ng_range {
    uint32_t at, bytes;
};

struct ng_game {
    const char *name;      /* for people */
    const char *title_id;  /* how the system names the game, for example "PPSA38500" */
    const char *version;   /* the game version these addresses belong to */

    /* the game's import of its flip function: a 6-byte "jmp through slot" stub, and the slot */
    uint32_t flip_stub, flip_slot;
    uint32_t image_end;    /* end of the main program in memory */

    /* the same for the system's controller read (scePadReadState), which the game calls once a frame of its simulation:
     * Anti-Lag's place (common/ng_pad.h). 0 = not known for this game: no Anti-Lag */
    uint32_t pad_stub, pad_slot;

    /* the same for the function the game registers its scan-out buffers with, and the size of one such buffer.
     * 0 = not known for this game: NG then cannot take memory at launch */
    uint32_t register_stub, register_slot;
    uint32_t display_bytes;
    /* 0 = take scan-out blocks only when the game's own GPU memory budget can be lowered (budget_*); else the number
     * of blocks to take without that. PBZ: its startup hook took four blocks as v0.3 did. */
    uint32_t launch_blocks;

    /* the game's "is a PS5 Pro" check: its import stub (16 bytes), read at the launch stop. When another tool made it
     * answer "no" (xor eax, eax; ret at its start) NG takes the base PS5's side for that start (loader/screen.c
     * ng_console_decide) and writes nothing there. 0 = not known for this game */
    uint32_t pro_check;

    /* The game's own budget of GPU memory: a 64-bit constant at several places of its code. NG lowers it at
     * launch by what it takes for itself, or the game runs out of memory later. All places must hold
     * budget_value, or none is changed and NG takes no memory. budget_at ends with 0 */
    uint32_t budget_at[12];
    uint64_t budget_value, budget_lowered;

    /* The game's own count of its GPU memory against that budget, read only, for a report (loader/budget.c): the
     * 64 bits its budget check adds a request to (the bytes in use), the 64 bits it keeps the most of that count in,
     * the byte without which the check takes the budget as 0, and the byte the check sets to 1 when a request does
     * not fit (other code of the game clears it). Read only when each `proof` holds its bytes: the check's code that reads
     * and writes those places, as the game ships it (bytes = 0 ends the list). in_use = 0: not known for this game */
    struct ng_budget_use {
        uint32_t in_use, most, on, refused;
        struct ng_budget_proof {
            uint32_t at, bytes;
            uint8_t was[8];
        } proof[8];
    } budget_use;

    /* The game's upscalers: where the pointer to the one in use is, and for each one NG knows its object, its
     * table of functions and the function that runs it once a frame (entry upscaler_slot of the table). That
     * function gets the frame's colour, depth and motion images: what a generator needs. 0 = not known */
    uint32_t upscaler_active, upscaler_slot;
    struct ng_upscaler {
        const char *name;
        uint32_t object, table, apply;
        uint32_t fov_last; /* in its object: the last frame's field of view, then the limit of a jump that is a
                            * camera cut (the game's own test, core/scene.c). 0 = not known */
    } upscaler[2];

    /* A game whose upscaler is called directly, not through an object's table (PBZ): `call` is the 5-byte call
     * instruction that is redirected to NG's apply blob; upscaler[0].apply is the function it originally calls.
     * `create_texture` is the game's FRDGBuilder::CreateTexture and `depth_call` / `motion_call` are the two calls
     * inside the upscaler that make its depth and motion images (both 5-byte calls to create_texture). `branch_at`
     * is an optional 2-byte patch (branch_was -> branch_now) that keeps the motion image written with motion blur
     * off. `cvar_*` are TAutoConsoleVariable<float> objects set while the hook is in: TSR async compute 0, motion
     * blur amount 0, motion blur max -1. `cvar_rt_pool` is r.RenderTargetPoolMin (its shadow ints set to 3500) and
     * `cvar_rdg_transient` is r.RDG.TransientAllocator (a direct int set to 0); both are the v0.3 settings that keep
     * the TSR images alive for the snapshot. 0 = not known. With `call`, upscaler_active/upscaler_slot/the table are
     * not used. */
    struct {
        uint32_t call, create_texture, depth_call, motion_call;
        uint32_t branch_at;
        uint8_t branch_was[2], branch_now[2];
        uint32_t cvar_tsr_async, cvar_mb_amount, cvar_mb_max;
        uint32_t cvar_rt_pool, cvar_rdg_transient;
        uint32_t cvar_maxfps, cvar_sync_interval, cvar_vsync; /* PBZ's UE5 frame-cap unlock (v0.3 pbz-unlock) */
        uint32_t cvar_ui_alpha_mask; /* r.Slate.UIAlphaMaskForFG: binary UI mask in backbuffer alpha */
        uint32_t mfsr_slot, mfsr_orig, mfsr_motion_call; /* PS5 Pro PSSR (FSIE_MFSRUpscaler::AddPasses + VelocityBuffer) */
    } direct;

    /* The render size and the output changed while the game runs, through the game's own device reset, and the
     * game's own texture LOD bias below the output (ps5-mvfg's Upscaling page, by Sword: m3b3/upscale_live.inc,
     * lod_bias.inc; loader/live.c, core/sizestub.c). Only for upscaler[upscaler] (the game's own TAA). Every place
     * below is used only when each `proof` holds its bytes: code that reads or writes those places, as the game
     * ships it. size_slot = 0: not known for this game */
    struct ng_live_places {
        uint32_t upscaler;       /* which of upscaler[] */
        uint32_t size_slot;      /* the entry of its table that sets its two scales (the size setup and every size
                                  * query call it), and the game's function there */
        uint32_t size_fn;
        uint32_t kind;           /* the kind of upscaler in use (32 bits), and its value while this one is */
        uint32_t kind_this;
        uint32_t reset_pending;  /* bytes: the game's device reset asked for (its own setter stores 1), the reset
                                  * running (its listeners re-make the images), the renderer up (the game asks for a
                                  * reset only then) */
        uint32_t in_reset;
        uint32_t renderer_up;
        uint32_t lod_now;        /* float: the bias the game's samplers were last made with (read only) */
        uint32_t haze;           /* the heat haze's distortion input: a pointer to an image object */
        uint16_t scales;         /* in the object: the render scale, the post chain's 4 bytes on (floats) */
        uint16_t sizes;          /* in the object: render width, height, post-chain width, height (32 bits each) */
        uint16_t lod_mode;       /* in the object: the LOD bias mode (0 none, 1 by the sizes, 2 a value of its own) */
        uint16_t pad;
        /* the L3+R3 effect at a lower render (core/fx.c, ps5-mvfg's ul_fx_check and the effect's own memory): per image
         * (colour, mask) the global that holds a view of the render-size image and the one of the output-size image;
         * the virtual tables of a texture object and of a view; the effect's state byte in the first entry of the
         * game's table, the two 32-bit indices of the entry the game's threads read, and the bytes from one entry to
         * the next; in a view its texture object; in a texture object its base address, its width | height << 16 with
         * its format's bytes above, its descriptor-heap entry; and the memory type of the game's GPU mappings.
         * render[0] = 0: not known for this game */
        struct ng_fx_places {
            uint32_t render[2], output[2];
            uint32_t vt_texture, vt_view;
            uint32_t state, state_index[2];
            uint8_t state_step, view_texture, tex_base, tex_size, tex_entry, mtype;
        } fx;
        struct ng_proof {
            uint32_t at, bytes;
            uint8_t was[8];
        } proof[24];             /* bytes = 0 ends the list */
    } live;

    /* The game's own frame limit, lifted for the modes above 30 FPS: each place must hold `was`, or none is
     * written. at = 0 ends the list */
    struct ng_patch {
        uint32_t at, bytes;
        uint8_t was[8], now[8];
    } unlock[4];
    /* the place of `unlock` that is data the game reads at each frame, whose own writes the other places take out:
     * written back to `was` while the game runs, it gives the game its own frame limit again (a 120 Hz mode on a
     * screen without 120 Hz, loader/inject.c). 0 = none */
    uint32_t unlock_data;
    /* where the game keeps N, the count its own writers of unlock_data divide 1.0 by (they store the float 1.0f / N):
     * a pointer in the game's data at `at`, a pointer at +`next` in what that names, and N, 32 bits, at +`off` in
     * what the second one names. Read only (loader/inject.c). at = 0: not known */
    struct {
        uint32_t at, next, off;
    } step_count;
    /* where the game's present keeps the interval (its flip rate + 1, 32 bits) of its last call of the flip rate import
     * the system took: the rate the stage's end (Frame Generation Off, a pause) and the stop put back (core/show.c rate_own_take), read
     * only. 0 = not known: the rate is then guessed from the game's frame time */
    uint32_t flip_interval;

    /* unused bytes between the end of the code and the next section, where the stub goes */
    uint32_t pad_lo, pad_hi;
    /* places in that padding other known mods use; kept clear even when they are empty now */
    struct ng_range pad_known[8];
    /* places in that padding other known mods use that are kept clear only while a byte of them is there (ps5-mvfg's
     * rule for its known pieces, cave_layout.h cl_known_present): those inside the stretch NG's launch blob has always
     * taken on a clean game, which keeping them clear when empty would move (loader/place.c) */
    struct ng_range pad_seen[4];

    /* unused, writable, zeroed bytes of the game's data for struct ng_shared, and a neighbour that must be
     * zero too (another frame generation's block lives there) */
    uint32_t shared_at, shared_bytes;
    uint32_t other_fg_at, other_fg_bytes;

    /* The game's UI layer (common/ng_ui.h): how its descriptor looks where the game's draws name it. Word i must
     * be ui_value[i] under ui_mask[i] (mask 0: any); word 7 must name the image's address + ui_meta (its
     * compression data); the address is in words 0 and 1. ui_bytes = 0: not known, no UI layer */
    uint32_t ui_mask[8], ui_value[8];
    uint32_t ui_meta;  /* bytes from the image to what word 7 names */
    uint32_t ui_bytes; /* the image's bytes: the loader checks they are readable before the GPU reads them */

    /* Other mods' marks, read only, to name the mod when NG refuses a start because its places are in use: the 8
     * bytes at `at` hold `magic` (0: any value but 0). The first mark that matches names the mod; mod = NULL ends */
    struct ng_mark {
        const char *mod;
        uint32_t at;
        uint64_t magic;
    } marks[6];
};

extern const struct ng_game *const ng_games[];
extern const unsigned ng_game_count;

#endif
