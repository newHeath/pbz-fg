/* games/pbz/game.c - game profile: Phantom Blade Zero (PPSA34579).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The addresses are for the build installed on the test console (content version 01.304.642). PBZ's TSR is not an
 * upscaler object with a function table: its renderer calls the TSR wrapper at 0x23b0cf0 through a direct call, and
 * that wrapper calls AddTemporalSuperResolutionPasses at 0x23b0f00. The direct fields below redirect that call to
 * FGNG's apply blob and redirect the two CreateTexture calls inside TSR to the capture blobs, which name the depth
 * (TSR.ClosestDepthTexture) and motion (MotionBlur.VelocityFlatten) images. The MotionBlur branch patch keeps the
 * velocity image written while the game's Motion Blur is off.
 */
#include "../../common/ng_game.h"

const struct ng_game ng_game_pbz = {
    .name = "Phantom Blade Zero",
    .title_id = "PPSA34579",
    .version = "01.304.642",

    /* PBZ v0.3 startup hooks (pbz-m2inj / pbz-m3b3c) */
    .flip_stub = 0x905dcd0,
    .flip_slot = 0xb983d20,
    .image_end = 0xbf98000,
    .register_stub = 0x9058800,
    .register_slot = 0xb9812b8,
    .pad_stub = 0x9057b00,
    .pad_slot = 0xb980c38,
    .display_bytes = 33423360, /* 3840 x 2176 x 4, same as v0.3 BUF_BYTES */
    .launch_blocks = 6,        /* blocks 0,1,4,5 are NG's four scan-out buffers (2,3 are the test buffers): 4 blocks
                                * gave only 2 shown, so 40 to 120 could add 1 frame, not 2 (core/show.c have >= 4) */

    /* The upscaler is called directly (see .direct); upscaler[0].apply is the original callee at the call site. */
    .upscaler = { { "TSR", 0, 0, 0x1fb0cf0, 0 }, { 0 } },

    .direct = {
        .call = 0x1f3553b,        /* call 0x23b0cf0 at 0x233553b */
        .create_texture = 0x9b1360, /* FRDGBuilder::CreateTexture at 0xdb1360 */
        .depth_call = 0x1fb353a,  /* TSR.ClosestDepthTexture CreateTexture call */
        .motion_call = 0x1fb46b7, /* MotionBlur.VelocityFlatten CreateTexture call */
        .branch_at = 0x1fb45d4,   /* jne 0x23b45d4 (motion blur off skips VelocityFlatten) */
        .branch_was = { 0x0f, 0x85 },
        .branch_now = { 0xeb, 0x04 },
        .cvar_tsr_async = 0xbdb42d0,  /* r.TSR.AsyncCompute */
        .cvar_mb_amount = 0xbe623f0,  /* r.MotionBlur.Amount */
        .cvar_mb_max = 0xbe62408,     /* r.MotionBlur.Max */
        .cvar_rt_pool = 0xbc2fb50,    /* r.RenderTargetPoolMin: shadow ints 3500 (v0.3) */
        .cvar_rdg_transient = 0xbb3a22c, /* r.RDG.TransientAllocator: direct int 0 (v0.3) */
        .cvar_maxfps = 0xbe73058,     /* t.MaxFPS = 0.0 (v0.3 pbz-unlock) */
        .cvar_sync_interval = 0xbced820, /* rhi.SyncInterval = 1 (v0.3 pbz-unlock) */
        .cvar_vsync = 0xbc2fb80,      /* r.VSync = 1 (v0.3 pbz-unlock) */
        .cvar_ui_alpha_mask = 0xbe0fcb0, /* r.Slate.UIAlphaMaskForFG = 1 */
        .mfsr_slot = 0xb79a500,       /* FSIE_MFSRUpscaler vtable[AddPasses] at 0xbb9a500 */
        .mfsr_orig = 0x7f2de60,       /* FSIE_MFSRUpscaler::AddPasses at 0x832de60 */
        .mfsr_motion_call = 0x7f2e18f, /* SIE_MFSRVelocityBuffer CreateTexture call at 0x832e18f */
    },

    /* PBZ's own frame-step unlock (v0.3 pbz-unlock was only CVars): the game stores the immediate 1/30 s into its
     * time step at [obj+0x910] in two code paths. GTA VI's .unlock patches its two 1/30 writes the same way.
     * image offsets (base 0x400000): 0x2b4a781/0x2b4cb4b - 0x400000. */
    .unlock = {
        { 0x274a77b, 4, { 0x89, 0x88, 0x08, 0x3d }, { 0x3e, 0xc3, 0xae, 0x39 } },
        { 0x274cb45, 4, { 0x89, 0x88, 0x08, 0x3d }, { 0x3e, 0xc3, 0xae, 0x39 } },
    },

    /* PBZ v0.3 padding/shared regions (pbz-m2inj / pbz-m3b3c); the whole .text tail cave is free in a clean run */
    .pad_lo = 0x905e3cc,
    .pad_hi = 0x9060000,
    .shared_at = 0xbf96000,
    .shared_bytes = 0x2000,
};
