/* core.h - what the files of the NG core share: the layout of NG's GPU block, the state, the helpers.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The core is a flat image with no imports. Every system function it calls is an address in struct ng_shared.
 *
 * The functions and data declared here are hidden: the core is one flat image, and nothing outside it sees them.
 */
#ifndef NG_CORE_H
#define NG_CORE_H

#include <stdint.h>

#include "../common/ng_abi.h"
#include "../common/ng_inject.h"
#include "../common/ng_apply.h"
#include "../common/ng_launch.h"
#include "../common/ng_ui.h"
#include "../gpu/ng_gpu.h"

#define NG_PROBE_RUNS   100u
#define PROBE_SIZE      256u
#define PROBE_TIMEOUT   600u /* flips */

/* the probe's GPU memory: one 2 MiB block */
#define GPU_BYTES_WANT 0x200000u
#define GPU_RESERVE    0x20000u /* what must stay free for the game after NG took its GPU memory */
#define NG_NO_ROOM     (-200)   /* detail of NG_FAIL_GPU_ALLOC: the game has too little free to spare any */
#define GPU_BYTES_MIN  0x80000u /* image at 0x10000 + 256 KiB, rounded up */
#define GPU_ALIGN   0x200000u
#define GPU_ALIGN_MIN 0x10000u /* 64 KiB: still a whole number of 16 KiB pages */
#define OFF_FENCE   0x0000u /* the barrier's fence */
#define OFF_DONE    0x0040u /* the end marker, on a cache line of its own */
#define OFF_TABLE   0x0100u
#define OFF_UBO     0x1000u
#define OFF_CODE    0x4000u
#define OFF_IMAGE   0x10000u
/* M2b's own places in the same block (the probe's image ends at 0x50000) */
#define OFF_FENCE2  0x0080u
#define OFF_DONE2   0x00c0u
#define OFF_UBO2    0x1100u
#define OFF_TABLE2  0x2000u /* eight tables of TABLE2_STEP: the pattern test, [NG buffer][the game's newer buffer], the tile test, the counter */
#define TABLE2_STEP 0x100u
#define OFF_CODE2   0x8000u /* shaders/probe/copy */
#define OFF_UBO3    0x1200u
#define OFF_UBO4    0x1300u /* the tile test */
#define TABLE_TILE  5u
#define TABLE_OVERLAY 6u    /* and 7: the counter into the game's buffer 0 and 1 */
#define OFF_OVERLAY 0x1500u /* the counter's three numbers */
#define OFF_CODE4   0xe000u /* shaders/probe/overlay */
#define OVERLAY_W   342u    /* the counter's box: 57 x 7 dots of 6 texels (shaders/probe/overlay.comp) */
#define OVERLAY_H   42u
#define TABLE_VIEW  8u      /* debug build: the capture (two steps) */
#define TABLE_MIX2  10u     /* to 13: the mix into NG's buffers 2 and 3 (blocks 4 and 5) */
#define TABLE_MIX_CLEAN 16u /* to 23: the mix with block 2 as the older frame, the text layer's copy of the game's frame
                             * from before its text went in (core/text.c): [NG buffer k][the game's newer buffer c] */
#define TABLE_AS_IS 24u     /* to 31: the copy of the game's newer buffer c into NG buffer k as it is, [k][c]: the added
                             * frames when no older frame without NG's text is there (core/show.c, text_older_marked) */
#define OFF_UBO6    0x1600u
/* MOTION's places (core/motion.c): its shaders' code, then its barrier's fence, the snapshot's blocks and tables
 * (0x100 and 0x400 on), then a ring of places (four frames of the game, two added frames each), each with its
 * blocks (0x300) and its tables: to 0xa0800. The pyramid's tenth level (Sword's build 23) made a place 0x1f00:
 * the ring no longer fitted before POST, so the fence and the ring moved down into the code's room (224 KiB left
 * for the code, which uses about 80) */
#define OFF_MOTION_CODE  0x58000u
#define MOTION_CODE_ALIGN 0x1000u /* each shader's code starts on one; shaders/motion/resolve is first */
#define OFF_MOTION       0x90000u
#define OFF_MOTION_RING  0x91000u
#define MOTION_RING_STEP 0x1f00u
#define MOTION_RESERVE   0x4000000u /* 64 MiB: what must stay free for the game after MOTION took its work memory */
/* POST's places (core/post.c): its shader's code, then its barrier's fence and a ring of frames (0x100 on), each
 * with its block and its two tables */
#define OFF_POST_CODE    0xa8000u /* shaders/post/sharpen */
#define OFF_POST         0xac000u
#define POST_RING_STEP   0x400u
/* the text layer's places (core/text.c), 0xb0000 to 0xcffff: the 8-bit variant's code, its barrier's fence and end
 * marker, a ring of frames (each a frame block, a table for each frame drawn into and one for the copy of the game's
 * frame), the 10-bit variant's code, the font, two grids. The 8-bit variant has 16 KiB (more than 8 since it draws the
 * settings card's text, 2026-12-10), the 10-bit one 7.5 KiB after the ring (more than 4 since it draws the settings
 * card too, the same day): core/text.c ready() checks both */
#define OFF_TEXT_CODE     0xb0000u /* shaders/text/text */
#define OFF_TEXT          0xb4000u /* the fence; the end marker at + 0x40 */
#define OFF_TEXT_RING     0xb4100u
#define TEXT_RING_STEP    0x800u
#define OFF_TEXT_CODE_HDR 0xb6200u /* shaders/text/text_hdr, after the ring (core/text.c: the ring fits) */
#define OFF_TEXT_FONT     0xb8000u
#define OFF_TEXT_GRID     0xc0000u
#define TEXT_GRID_STEP    0x8000u
#define TEXT_END          0xd0000u
/* HDR's places (core/hdr.c), 0x100000 to 0x13ffff: the tables of the mix and the counter for 10-bit buffers, then
 * the 10-bit variants' code, each on MOTION_CODE_ALIGN */
#define OFF_HDR_TABLE    0x100000u /* tables of TABLE2_STEP: [HDR_MIX + k * 2 + c] the mix into NG buffer k (0..3) with
                                    * the game's newer buffer c, [HDR_COUNTER + c] the counter, [HDR_MIX_CLEAN + k * 2 + c]
                                    * the mix with the older frame from block 2 (TABLE_MIX_CLEAN) */
#define TABLE_HDR        ((OFF_HDR_TABLE - OFF_TABLE2) / TABLE2_STEP) /* their numbers for table2() */
#define HDR_MIX          0u   /* to 7: as the 8-bit tables 1..4 (k 0, 1) and TABLE_MIX2 .. + 3 (k 2, 3) */
#define HDR_COUNTER      8u   /* and 9: as TABLE_OVERLAY + 0..1 */
#define HDR_MIX_CLEAN    10u  /* to 17: as TABLE_MIX_CLEAN + 0..7 */
#define HDR_TABLES       18u
#define OFF_HDR_CODE     0x102000u /* shaders/motion/resolve_hdr, shaders/post/sharpen_hdr, shaders/probe/overlay_hdr */
#define OFF_HDR_END      0x140000u
_Static_assert(OFF_HDR_TABLE + HDR_TABLES * TABLE2_STEP <= OFF_HDR_CODE, "HDR's tables run into its code");
_Static_assert(OFF_HDR_CODE % MOTION_CODE_ALIGN == 0 && OFF_HDR_CODE < OFF_HDR_END, "HDR's code place");
/* FSR3's places (core/fsr3.c), inside 0x140000 .. 0x19ffff: its shaders' code (256-byte steps; 0x28000 of room, since
 * UI motion's two shaders came the 0x20000 before had 0x500 left: fsr3.c shaders_fit counts it at the start and
 * tools/check_blob.py room at build time), then its barrier's fence, then a ring of places (four frames of the game),
 * each with 0x1000 of blocks and its tables: to 0x185000; then the prep's blocks and tables (two sets of a ring of
 * twelve, fsr3.c PREP_RING): to 0x188800 (0x188800 .. 0x19ffff free; fsr3.c asserts the order and the end). Until
 * 2026-12-10 FSR3's region ran to 0x1c0000; its last 128 KiB, never used, now hold the intro's picture */
#define OFF_FSR3_CODE    0x140000u
#define OFF_FSR3         0x168000u
#define OFF_FSR3_RING    0x169000u
#define FSR3_TABLE_STEP  0x200u  /* its resolve's table is 368 bytes */
#define FSR3_RING_STEP   0x7000u /* 0x1000 + 48 tables */
#define FSR3_END         0x1a0000u
/* the text layer's second place (core/text.c), 0x1a0000 .. 0x1bffff: the intro's sunset look (intro_style 1), the
 * picture of tools/gen_sunset.py (core/text.h TEXT_PICTURE_BYTES), copied in once with the font. The rest of the
 * block, 0x1c0000 .. 0x1fffff, is free, and so is 0xf0000 .. 0xfffff between the UI layer's places and HDR's */
#define OFF_TEXT_PICTURE 0x1a0000u
#define TEXT_PICTURE_END 0x1c0000u
/* Every ring of per-frame tables (MOTION, POST, FSR3) has this many places, and a frame of NG takes one place of each
 * ring. core/show.c puts no frame of NG's while this many are still on the GPU, so a place is written again only once
 * the GPU has finished the frame that used it (its end marker, OFF_DONE2) */
#define FRAME_RING  4u
#define MOTION_DRAIN 12u     /* flips of the game between the last snapshot and the stage's end */
#define WARP_SETTLE 4u       /* frames after which nothing of NG's work reads tables written before */
#define OFF_CODE5   0x50000u /* shaders/probe/view, after the probe's image */
#define VIEW_CODE_ROOM (OFF_MOTION_CODE - OFF_CODE5) /* core/capture.c refuses a longer view */
#define VIEW_W      1920u
#define VIEW_H      1080u
#define OFF_CODE3   0xc000u /* shaders/probe/blend */
#define COPY_WIDTH  4096u   /* a block is described as rows of this many texels */
#define SHOW_FLIPS  1200u   /* how many frames of the game M2c puts an extra frame before */
#define MEASURE_FLIPS 64u   /* frames of the game its frame time is measured over */
#define PACE_MAX    4u      /* display frames the game's thread waits at most in one frame */
#define COPY_TIMEOUT 240u   /* flips */
#define UBO_BYTES   64u
/* the game's UI layer (core/ui.c): per MOTION ring place its block and its tables, the state its passes keep, a
 * buffer to bind while there is no layer, then its shaders' code. All of it inside 0xd0000 .. 0xf0000: after POST's
 * ring (to 0xad100), before HDR's places (0x100000) and FSR3's (0x140000); core/ui.c asserts it. Its places follow
 * MOTION's ring place by place (8 = RING x FRAMES), not inside it: MOTION_RING_STEP holds MOTION's own tables only */
#define OFF_UI         0xd0000u
#define UI_PLACE_STEP  0x800u   /* the block (UBO_BYTES, in 0x100), then UI_COUNT tables of TABLE2_STEP */
#define OFF_UI_STATE   0xd4000u /* shaders/common/ng_ui.glsl: ST_WORDS + 4 x RES_WORDS words */
#define UI_STATE_BYTES 0x1080u
#define OFF_UI_DUMMY   0xd6000u /* 0x100 bytes of zeros */
#define OFF_UI_CODE    0xd8000u
#define OFF_UI_END     0xf0000u
_Static_assert(TEXT_END <= OFF_UI, "the text layer's places run into the UI layer's");
#include "layout.h" /* the borders between the regions above that no single file owns */

typedef int32_t (*alloc_fn)(int64_t, int64_t, uint64_t, uint64_t, int32_t, int64_t *);
typedef int32_t (*release_fn)(int64_t, uint64_t);
typedef int32_t (*avail_fn)(int64_t, int64_t, uint64_t, int64_t *, uint64_t *);
typedef int32_t (*map_fn)(void **, uint64_t, int32_t, int32_t, int64_t, uint64_t);
typedef uint32_t *(*cb_nop_fn)(void *, uint32_t);
typedef int32_t (*flip_status_fn)(int32_t, uint64_t *);
typedef int32_t (*rate_fn)(int32_t, int32_t);
typedef int32_t (*wait_fn)(int32_t);
typedef uint64_t (*flip_fn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

/* the block of shaders/common/ng_motion.glsl (std140): MOTION's passes */
struct motion_block {
    int32_t render_w, render_h;
    int32_t display_w, display_h;
    float t;
    uint32_t cur, prev, flags;
    int32_t fine_w, fine_h;
    uint32_t fine, reach; /* the pyramid up at level 0: where the field's level REACH_LEVEL starts (core/motion.c) */
    int32_t coarse_w, coarse_h;
    uint32_t coarse, pad1;
};
_Static_assert(sizeof(struct motion_block) == UBO_BYTES, "motion block size");

/* the head of an AGC command buffer, as far as NG reads it */
struct cb_head {
    uint32_t *bottom, *top, *up, *down;
};

/* the frame block of shaders/common/ng_frame.glsl (std140) */
struct frame_block {
    int32_t render_w, render_h;
    int32_t display_w, display_h;
    float phase;
    int32_t reset;
    int32_t sw[10];
};
_Static_assert(sizeof(struct frame_block) == UBO_BYTES, "frame block size");

/* runs of this stage's shaders into the game's command buffer, in order; `value` rises by one per call */
struct run {
    const struct ngs_header *sh;
    uint32_t code_at, table, width, height;
};

#pragma GCC visibility push(hidden)

extern const uint8_t ng_probe_fill[], ng_probe_fill_end[]; /* shaders/probe/fill.ngs, core/blobs.S */
extern const uint8_t ng_probe_copy[], ng_probe_copy_end[];
extern const uint8_t ng_probe_blend[], ng_probe_blend_end[];
extern const uint8_t ng_probe_overlay[], ng_probe_overlay_end[];

/* entry.c */
extern struct ng_shared *g;
extern uint8_t *gpu;
extern const struct ngs_header *shader;
extern struct ng_cfg cfg;

/* util.c */
void copy(void *dst, const void *src, uint64_t n);
void flush(const void *at, uint64_t n);
int fail(uint32_t why, int64_t detail);
int put(struct cb_head *cb, const uint32_t *words, uint32_t count);
uint64_t ticks(void);
uint64_t table2(uint32_t which);
void table2_write(uint32_t which, const struct ngs_header *sh, uint64_t ubo, const struct ng_image *images, uint32_t count);
void stage_block_sizes(uint32_t at, uint32_t render_w, uint32_t render_h, uint32_t width, uint32_t height, float phase);
void stage_block(uint32_t at, uint32_t width, uint32_t height, float phase);
int stage_emit_begin(struct cb_head *cb, const struct run *runs, uint32_t count, uint32_t value);
int stage_emit_end(struct cb_head *cb, uint32_t value);
int stage_emit_runs(struct cb_head *cb, const struct run *runs, uint32_t count, uint32_t value);
int stage_emit(struct cb_head *cb, const struct ngs_header *sh, uint32_t code_at, uint32_t which, uint32_t value,
               uint32_t width, uint32_t height);

/* probe.c */
extern uint32_t sent_at, last_done;
void verify(float phase);
void send(struct cb_head *cb, uint32_t run);

/* show.c */
extern struct ng_launch *launch;
extern const struct ngs_header *copy_shader, *overlay_shader;
extern uint32_t copy_height, shown_w, shown_h, overlay_ok, mix_base, rate_set, copy_progress_at;
extern uint64_t show_t0, rate_handle;
int32_t show_rate(uint64_t handle);
int32_t show_first_rate(uint64_t handle); /* the first one: decides Unlocked (mode 3) for the core's life */
int show_unlocked(void);
/* 0 = the game's flip as it is; else the scan-out buffer the game's own flip packet shows in its place, plus 1 (the
 * stub's answer for it, core/stub.c): set by show() for the frame it just planned, read once */
uint64_t show_place(void);
/* the screen with VRR (struct ng_shared grid_vrr): `by_rule` the display measure's answer (core/tests.c display_take);
 * returns grid_vrr with the setting vrr_pace and what the flips' times showed since (core/show.c grid_measure) */
uint32_t show_vrr(uint32_t by_rule);
/* core/pace.c: even flips on a screen with VRR (common/ng_pace.h) */
int pace_ready(void);
int pace_even(uint32_t flips, uint64_t slot);
int pace_give(uint32_t mark, uint64_t handle, const uint32_t *index, uint32_t n, uint32_t flips, uint64_t mode,
              uint64_t arg, uint64_t slot);
void pace_reset(void);
void pace_vrr(uint32_t why);
void pace_looked(uint32_t pairs, uint32_t off, uint32_t sets, uint32_t first);
/* The mode this start runs (common/ng_launch.h ng_mode_run_why, every case there): a 120 Hz mode runs as 30 to 60 when
 * the launch's answer says the output is not 120 Hz (with force_120hz=1, unless the display measures 120 Hz: both
 * waits answered, each 120 Hz alone), or, with no answer, while the display measures a frame of 10 ms or more; the
 * switch force_120hz=2 keeps the mode as set, unless the loader put the game's frame limit back. The mode set,
 * force_120hz and limit_back are the start's (struct ng_shared run_mode, run_force, run_limit_back, from the loader), as
 * loader/screen.c ng_screen_mode decides with them: a Frame Rates row or settings.txt changed since waits for the next
 * start, also over a pause of the stage, unless the switch mode_now=1 brings it while the game runs (show.c
 * change_step writes run_mode then). The setting stays as set; the banner NG_BANNER_NO_120HZ says why (core/text.c) */
static inline int32_t mode_run(void)
{
    return ng_mode_run_at(g->run_mode, launch,
                          ng_display_120hz_sure(g->vblank_measured, g->vblank_wait[0], g->vblank_wait[1], g->vblank_wait_rc,
                                                g->tsc_hz),
                          g->run_force, g->run_limit_back <= 0);
}
void output_look(uint64_t handle, int first); /* the output's own status for status.txt (the switch output_read at the probe) */
void rate_back(void);
void rate_own_take(void);                         /* the game's own flip rate into rate_restore, where it is known */
int32_t rate_ours(uint64_t handle, int32_t rate); /* NG's flip rate set, the game's own taken first */
void tables_refresh(void);
struct ng_image block_rows(uint64_t address); /* a block as plain rows of COPY_WIDTH texels, every byte of it */
void copy_setup(struct ng_shared *s);
uint32_t flip_status(uint64_t handle);
void show(uint64_t a, uint64_t handle, uint64_t index, uint64_t d, uint64_t e, uint64_t f, uint32_t now);
/* the generators of the added frames (core/show.c gen_pick); GEN_MIX: none, the two game frames mixed */
enum { GEN_MIX, GEN_MOTION, GEN_FSR3 };

/* tests.c */
void copy_test_send(struct cb_head *cb, uint32_t words, uint32_t now);
void copy_test_check(struct cb_head *cb, uint32_t words, uint32_t done, uint32_t now);
void tile_test_check(uint32_t words, uint32_t done, uint32_t now);
void frame_time_measure(uint64_t handle, uint32_t now, int ours);
void display_measure(uint64_t handle); /* the display measured (vblank_measured), display_take, rate_restore */
void display_measures(uint64_t handle); /* ... at a start: again while the VRR rule could take the waits and did not */
int display_again(void);               /* 1 = the measure just taken is one to take again for the VRR rule */
void display_take(void); /* the display frame the core runs on and the flip check, by the measure and mode_run */

/* counter.c */
void counter_update(uint64_t t);
void counter_restart(void); /* core/show.c: the stage comes back after a pause */

/* hitch.c: once per shown frame of the game. t: the frame's time stamp (the text layer's graph has the same);
 * gen: GEN_*; lag: NG frames still on the GPU; period: the frame time the stage aims at, in ticks (show.c al_period) */
void hitch_note(uint64_t t, uint32_t gen, uint32_t lag, uint64_t period);
uint32_t hitch_event(uint32_t fov, uint32_t word); /* an upscaler event (core/scene.c); returns its time in ms */
uint32_t hitch_ms(void);                          /* the time the hitch recorder writes now, in ms */
void hitch_flow_only(void);                        /* FSR3: a game frame's added frames came from the optical flow alone */

#ifdef NG_DEBUG_BUILD
/* capture.c */
int capture_run(struct run *run, uint32_t index, uint32_t value, uint32_t last_block);
void capture_check(uint32_t done);
int capture_busy(void); /* 1 = a capture's picture in block 2 is not read out yet */
#else
static inline int capture_busy(void) { return 0; }
#endif

/* post.c */
int post_emit(struct cb_head *cb, uint32_t index);
/* the HUD check's answer of the generator that plans this game frame's added frames, for the 10-bit pass's minimap
 * box: its word as the CPU reads it now, and the frame number the check writes for this game frame (core/post.c) */
void post_hud_answer(uint32_t word, uint32_t frame);

/* text.c: the text layer. text_emit draws it after the generator into NG's blocks of this frame and the game's buffer
 * `index`; text_side into the game's frame while the stage is paused or was refused.
 * The game's buffer keeps the text while it is the older frame of the next added frames, so the generators never
 * read it there: before the text goes in, the buffer is copied as it is into block 2, and text_older names that copy
 * as the older frame. text_renewed: the game drew buffer `index` anew (each of its flips), its copy is old.
 * text_older_marked: the older frame of this frame's added frames has NG's text in it and no such copy of it is there
 * (a debug capture holds block 2, the game flipped the same buffer twice): then no generator may read it, and
 * core/show.c makes the added frames the game's newer frame as it is */
int text_emit(struct cb_head *cb, uint32_t index, const uint32_t *blocks, uint32_t count, uint32_t gen, /* GEN_* */
              uint64_t t); /* t: the frame's time stamp (show.c), the graph's and the hitch recorder's */
void text_side(struct cb_head *cb, uint32_t index, int ours, uint32_t now);
int text_side_busy(void); /* 1 = text_side's passes are on the GPU (they own g->gpu_busy then) */
void text_renewed(uint32_t index);
void text_held(void); /* a frame core/hdr.c hdr_hold showed as it is: it counts for kind's wait as a 10-bit registered one */
uint64_t text_older(uint32_t index); /* the older frame of the game for this frame's generators (MOTION, FSR3, the mix) */
int text_older_marked(uint32_t index);

/* scene.c: camera cuts and frames without new motion. What the added frames of a frame of the game are */
enum { SCENE_WARP, SCENE_REAL, SCENE_MIX };
void pbz_apply_extract(struct ng_apply *a); /* core/pbz.c: PBZ direct hook's T# descriptors at the flip */
void pbz_retire(uint32_t done);
void pbz_finish_flip(void);
uint32_t pbz_view_rect(void);
int pbz_mfsr_mode(void);                   /* core/pbz.c: current PBZ pair came from PS5 Pro PSSR (SIE_MFSR) */
int pbz_set_available(uint32_t set);
int pbz_snapshot_ready(const struct ng_apply *a, const uint32_t staged[16], uint32_t set, uint32_t slot);
void pbz_submitted(uint32_t set, uint32_t slot, uint32_t prev_slot);
int pbz_direct_mode(void);                 /* core/pbz.c: PBZ's direct hook is in use */
void scene_flip(int showing); /* every flip core/show.c sees, first thing; showing: the stage shows NG's frames */
void scene_start(void);       /* core/show.c: the stage starts in this flip; it is counted as one that showed */
uint32_t scene_plan(int fresh);
int scene_trial_cut(void); /* this frame of the game is a cut by the trial scope_cut alone */
int scene_unseen(void);    /* this frame of the game starts a camera cut or has no new motion */
int snap_take(void);       /* the generators' after_apply: 1 = this call may put its snapshot (one for each frame) */

/* hdr.c */
void hdr_poll(void);
void hdr_watch(void);
int hdr_paused(void);
int hdr_pending(void);
int hdr_hold(void);
uint32_t hdr_format(void);
void hdr_tables(void);
void hdr_runs(struct run *runs, uint32_t count);
void hdr_shader(const struct ngs_header *sdr, const struct ngs_header **sh, uint64_t *code);

/* motion.c, fsr3.c: the generators. Each: _ready plans this frame (core/show.c asks the chosen one only),
 * _emit puts the plan. One of them holds work memory at a time (struct ng_shared motion_*): _holds; _fits says whether
 * this frame's added frames fit what it holds; _drop gives it back once core/show.c saw nothing of it in flight.
 * _fallback: chosen, but it cannot run (MOTION in its place); _unchosen: the setting names another */
int motion_end(void);
int motion_ready(const uint32_t *buffers, uint32_t count, uint32_t index, int idle);
int motion_emit(struct cb_head *cb);
int motion_holds(void);
void motion_drop(void);

int fsr3_ready(const uint32_t *buffers, uint32_t count, uint32_t index, int idle);
int fsr3_emit(struct cb_head *cb);
int fsr3_fallback(void);
int fsr3_holds(void);
int fsr3_fits(uint32_t count);
int fsr3_room(uint32_t count, uint64_t *bytes); /* a Frame Rates change while the game runs: may FSR3 make `count` */
void fsr3_drop(void);
void fsr3_unchosen(void);

/* ui.c - the passes for the game's UI layer, planned and bound by motion.c, and by fsr3.c for its masks */
enum { UI_MASK, UI_CHECK, UI_HUD0, UI_HUD1, UI_MOTION0, UI_MOTION1, UI_COUNT };
enum { UI_FIRST, UI_BEFORE_RESOLVE };
struct ui_pass {
    uint32_t shader, width, height;
};
int ui_start(const struct ngs_header *resolve, const struct ngs_header *guard_apply);
void ui_note(const uint32_t *up, const uint32_t *down);
void ui_frame(int real, int remade, int called, uint32_t count, uint32_t cur, uint32_t render_w, uint32_t render_h, uint64_t older,
              uint64_t newer, const uint8_t *snap, uint64_t snap_bytes);
uint32_t ui_passes(uint32_t stage, uint32_t place, uint32_t j, struct ui_pass out[UI_COUNT]);
void ui_bind(uint8_t *table, const struct ngs_header *sh, uint32_t first, uint32_t place);
const struct ngs_header *ui_shader(uint32_t i);
uint64_t ui_code_at(uint32_t i);
uint64_t ui_table(uint32_t place, uint32_t i);
void ui_remade(void);
void ui_rest(void);
/* FSR3's use of the masks (core/ui.c ui_fsr3_start): their planes' starts in words, core/ui.c's UI_* flags, the buffer */
struct ui_masks {
    uint32_t mask_b, mask_a, flags;
    int exact, tint;
    int motion; /* UI motion runs in this frame: the exact masks, and added frames (core/ui.c UI_MOTION) */
    uint64_t at, bytes;
};
int ui_fsr3_start(void);
int ui_masks_now(struct ui_masks *m);
int ui_mask_b_now(struct ui_masks *m);

#pragma GCC visibility pop

#endif
