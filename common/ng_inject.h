/* ng_inject.h - the block of memory the loader, the stub and the core share inside the game.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * It lives in an unused part of the game's own data (the game profile says where). The loader writes it from
 * outside; the stub and the core read and write it from inside. One writer per field:
 *
 *   L   written by the loader, before the hook is set (or, for `go`, as a hand-over)
 *   S   written by the stub
 *   C   written by the core
 *
 * How the core gets in (the stub runs on the game's own thread, at its flip call, once per frame):
 *
 *   state ARMED    S: takes `region_bytes` of memory, reads the core image file into it, checks nothing itself
 *   state LOADED   L: compares `image_sum` with its own, makes the region executable, sets go = 1
 *   state READY    S: calls the core's entry once
 *   state RUNNING  S: calls `core_flip` before every flip of the game (with fg_hold 1: the probe, the tests and the text
 *                  layer only, until the loader writes 0)
 *   state FAILED   S or C: `fail` says where. The stub then only forwards the game's flip.
 */
#ifndef NG_INJECT_H
#define NG_INJECT_H

#include <stdint.h>

#include "ng_switch.h"

#define NG_SHARED_MAGIC 0x314e49474e354650ull /* "PF5NGIN1" */

enum ng_state { NG_ST_ARMED = 1, NG_ST_LOADED, NG_ST_READY, NG_ST_RUNNING, NG_ST_FAILED, NG_ST_STOPPED };

enum ng_fail {
    NG_FAIL_NONE,
    NG_FAIL_ALLOC = 1,      /* stub: no memory for the core (detail = the system's answer) */
    NG_FAIL_MAP,            /* stub: could not map it */
    NG_FAIL_OPEN,           /* stub: could not open the core image */
    NG_FAIL_READ,           /* stub: the core image is shorter than expected */
    NG_FAIL_GO_TIMEOUT,     /* stub: the loader never answered */
    NG_FAIL_ENTRY,          /* core: its entry refused (detail = why) */
    NG_FAIL_GPU_ALLOC,      /* core: no GPU memory */
    NG_FAIL_GPU_WINDOW,     /* core: GPU memory is outside the 32-bit window (detail = its upper half) */
    NG_FAIL_SHADER,         /* core: the shader file is not usable (detail = the check's answer) */
    NG_FAIL_CMD_SPACE,      /* core: the game's command buffer gave no space, or not as expected */
    NG_FAIL_GPU_MAP,        /* core: GPU memory was given but could not be mapped */
};

/* M2b, after the probe: NG's copy of the game's frame, shown in place of the game's own buffer */
enum ng_copy {
    NG_COPY_NONE,        /* not started (no launch memory, or the probe did not pass) */
    NG_COPY_TEST_SENT,   /* a known pattern is being copied from one NG block to another */
    NG_COPY_TEST_WRONG,  /* that copy was not exact: nothing is shown */
    NG_COPY_SHOWING,     /* M2c, every flip of the game: NG's mixed frame is shown first, then the game's own */
    NG_COPY_DONE,        /* the planned number of flips was shown; the game's own buffers again */
    NG_COPY_STALLED,     /* the GPU stopped answering; the game's own buffers again */
    NG_COPY_UNFIT,       /* the launch memory does not fit what the copy needs (copy_detail tells) */
    NG_COPY_MEASURE,     /* M2c: the game's frame time and the display's are being measured */
    NG_COPY_REFUSED,     /* M2c: the system took no second flip in one frame; the game's own flips again */
    NG_COPY_TILE_SENT,   /* the second test: the same pattern into an image described in the display's tiled layout */
    NG_COPY_PAUSED,      /* the setting `enabled` is 0: the game's own flips until it is 1 again */
    NG_COPY_HELD,        /* the tests passed, frame generation waits for the loader (fg_hold): the text layer alone on the
                          * game's own flips (the intro's logo); then MEASURE */
};

enum ng_probe { NG_PROBE_IDLE, NG_PROBE_SENT, NG_PROBE_PASS, NG_PROBE_WRONG, NG_PROBE_TIMEOUT };

struct ng_shared {
    uint64_t magic;            /* L  NG_SHARED_MAGIC; the loader clears the whole block after it took the hook out */
    uint32_t abi;              /* L  NG_ABI_VERSION */
    volatile uint32_t state;   /* L sets ARMED; then S, C */
    volatile uint32_t fail;    /* S, C  enum ng_fail */
    volatile int64_t detail;   /* S, C */
    volatile uint32_t go;      /* L  1 = the region is executable, call the entry */
    volatile uint32_t stop;    /* L  1 = finish, give the memory back, go to STOPPED */

    /* functions of the system, as addresses inside the game (L). 0 = not found */
    uint64_t fn_flip;          /* the game's own flip function: the stub always ends in it */
    uint64_t fn_alloc_direct;  /* sceKernelAllocateDirectMemory */
    uint64_t fn_map_direct;    /* sceKernelMapDirectMemory */
    uint64_t fn_open, fn_read, fn_close;
    uint64_t fn_cb_nop;        /* sceAgcCbNop: space in a command buffer */
    uint64_t fn_avail_direct;  /* sceKernelAvailableDirectMemorySize; may be 0: only for the report */
    uint64_t fn_munmap;        /* sceKernelMunmap; with the next one: memory goes back on stop. 0 = it stays */
    uint64_t fn_release_direct; /* sceKernelReleaseDirectMemory */
    uint64_t fn_flip_status;   /* sceVideoOutGetFlipStatus; may be 0: only for the report */
    uint64_t launch_at;        /* L  struct ng_launch of this game (common/ng_launch.h), or 0: none was taken */
    uint64_t fn_set_flip_rate; /* sceVideoOutSetFlipRate; with the next one: needed for M2c */
    uint64_t fn_wait_vblank;   /* sceVideoOutWaitVblank */
    uint64_t fn_usleep;        /* sceKernelUsleep: Anti-Lag's sleep (core/antilag.c); 0 = no Anti-Lag */
    uint64_t tsc_hz;           /* L  ticks of the processor's counter per second; 0 = not known: no frame rates */
    uint32_t stay;             /* L  1 = extra frames are shown until `stop`; 0 = for a fixed number of frames */
    volatile uint32_t cfg_set; /* L  1 = `cfg` holds the settings; 0 = the core uses the defaults */
    volatile struct ng_cfg cfg; /* L  the settings; the loader writes them again when the file changes */
    volatile uint32_t capture_req; /* L  debug build: a new number = make the working picture debug_view names */
    volatile uint32_t grid_vrr;    /* C  the screen with VRR (below, at grid_game). Here: the four bytes before direct_end
                                    *    were empty, and the block has none to spare before struct ng_webqr */

    /* the core image (L) and where it went (S) */
    uint64_t direct_end;       /* L  the size of direct memory: the upper search limit */
    uint64_t region_bytes;     /* L  how much to take for the core */
    uint64_t image_bytes;      /* L */
    uint64_t entry_offset;     /* L */
    char image_path[64];       /* L */
    volatile uint64_t region;  /* S  address of the core's memory */
    volatile uint64_t image_sum; /* S  FNV-1a 64 of what was read */

    /* the running core (C) */
    volatile uint64_t core_flip;   /* C  called with the game's six flip arguments before every flip */
    volatile uint64_t flips;       /* S  flips seen */
    volatile uint64_t waited;      /* S  flips spent waiting for `go` */
    volatile uint32_t alloc_tries; /* S  refused tries to take the core's memory */
    volatile uint32_t gpu_alloc_step; /* core: which request got GPU memory (1..8), 0 = none */

    /* M1 probe (C) */
    volatile uint32_t probe;       /* enum ng_probe: the run in flight or the last one finished */
    volatile uint32_t probe_runs;  /* runs finished */
    volatile uint32_t probe_pass;  /* of those, right */
    volatile uint32_t probe_wrong_pixels; /* in the last wrong run */
    volatile uint32_t probe_max_diff;     /* largest channel difference seen in any run (1 = rounding) */
    volatile uint32_t probe_first_bad;    /* x | y << 16 of the first wrong pixel of the last wrong run */
    volatile uint32_t probe_got, probe_want; /* that pixel, as stored and as expected */
    volatile uint32_t probe_wait_flips;   /* flips between sending the last run and seeing its fence */
    volatile int32_t nop_delta;    /* what the space call moved the game's write pointer by, minus what was asked */
    volatile uint64_t gpu_base;    /* where the core's GPU memory is */
    volatile uint32_t gpu_busy;    /* C  1 = NG words are in flight on the GPU: the stub must not give memory back */
    volatile uint32_t gpu_keep;    /* C  1 = the GPU may still write NG's memory for good (it never answered) */

    /* M2b (C) */
    volatile uint32_t copy;            /* enum ng_copy */
    volatile int32_t copy_detail;
    volatile uint32_t copy_wrong;      /* words that differed in the pattern test */
    volatile uint32_t copy_first_bad;  /* index of the first */
    volatile uint32_t copy_test_flips; /* flips from sending the pattern test to its answer */
    volatile uint32_t show_flips;      /* flips of the game shown from NG's buffers */
    volatile uint32_t show_skipped;    /* flips left alone (a buffer index NG does not know) */
    volatile uint32_t show_done;       /* copies the GPU reported finished */
    volatile uint32_t show_lag_max;    /* most copies in flight at a flip */
    volatile uint32_t show_peek[4];    /* the first texels of NG's buffer 0 after the last finished copy */
    volatile int32_t flip_status_rc;
    volatile uint64_t flip_status[16]; /* the system's flip status at the end, raw */
    volatile uint64_t gpu_bytes;   /* C  how much GPU memory the core got */
    volatile uint64_t direct_free; /* C  the largest free stretch of direct memory the game still has */
    volatile int64_t direct_free_rc; /* C  the system's answer to that question (1 = not asked) */
    volatile uint64_t region_phys; /* S  the core's memory, as the system counts it */
    volatile uint64_t gpu_phys;    /* C  the same for the GPU memory */

    /* M2c (C): one extra frame between two of the game's. Times are in ticks of the processor's counter */
    volatile uint64_t base_ticks;      /* the game's frame time before NG showed anything */
    volatile uint64_t vblank_ticks;    /* the display's frame time */
    volatile uint64_t double_ticks;    /* the game's frame time while NG showed extra frames */
    volatile uint64_t shown_start, shown_end; /* the system's count of flips shown, at the start and the end */
    volatile uint32_t extra_flips;     /* extra frames the system took */
    volatile uint32_t pace_waits;      /* display frames the game's thread waited because flips piled up */
    volatile uint32_t queue_base, queue_max; /* flips waiting in the system: most seen before, and while showing */
    volatile int32_t rate_rc, rate_restore, rate_restore_rc; /* the flip rate: set to 0, and set back to what */
    volatile uint32_t fps[4];          /* per second: the game's frames, NG's added frames, frames shown; [3] = 1 when drawn */
    volatile uint32_t warp_frames;     /* added frames made from the game's motion vectors */
    volatile uint32_t mix_frames;      /* added frames that were only the mix (MOTION not usable: no upscaler hook, no memory) */
    volatile uint32_t added_per_frame; /* frames NG adds to each frame of the game now */
    volatile uint32_t post_frames;     /* game frames sharpened / recoloured before they were shown */
    volatile uint32_t real_frames;     /* added frames that were the newer game frame as it is (a menu, a camera cut) */
    volatile uint64_t motion_base, motion_phys, motion_bytes; /* C  MOTION's work memory, from the game's free direct
                                        * memory; base 0 = none. The stub gives it back with the GPU memory */
    volatile uint32_t apply_steps[3];  /* flips of the game with 0, 1, 2 or more calls of the upscaler since the one before,
                                        * while the stage shows, whatever the generator (core/scene.c) */
    volatile uint32_t snaps;           /* snapshots of the game's motion and depth put into its command stream */
    volatile uint32_t snap_refused;    /* ... that found no usable command buffer or no room */
    volatile uint32_t capture_done;    /* the request that was answered; the picture is plain rows of 8-bit RGBA */
    volatile uint32_t capture_w, capture_h, capture_view;
    volatile uint64_t capture_at;
    volatile uint32_t tile_tested;     /* 1 = the tile test ran */
    volatile uint32_t tile_wrong;      /* texels of the tiled image that were not where NG expects them */
    volatile uint32_t tile_first_bad;  /* x | y << 16 of the first */
    volatile uint32_t tile_stray;      /* words outside the image's texels that changed */
    volatile uint32_t released;    /* S  bit 0 = the core's memory went back, bit 1 = the GPU memory, bit 3 = MOTION's,
                                    *    bit 4 = the UI layer's buffer (uimask_base) */
    volatile int32_t release_rc;   /* S  the last refusal of a give-back, 0 = none */

    /* scene changes (C, core/scene.c): counted per frame of the game while the stage shows (what the added frames
     * became: while MOTION runs) */
    volatile uint32_t scene_cuts;      /* frames that start a camera cut: the game's byte, or its field of view jumped */
    volatile uint32_t scene_cuts_fov;  /* ... of those, found by the field of view alone */
    volatile uint32_t scene_stale;     /* frames without new motion: the game's upscaler rested two flips or more (a menu) */
    volatile uint32_t scene_real;      /* frames whose added frames were the nearer game frame for one of the two */
    volatile uint32_t scene_mix;       /* frames whose added frames were the two game frames mixed (scenes = 1, a menu) */

    /* HDR (C, core/hdr.c) */
    volatile uint32_t hdr_on;      /* 1 = the game's frames are taken as 10-bit (2:10:10:10) now */
    volatile uint32_t hdr_why;     /* enum ng_hdr_why */
    volatile uint64_t hdr_format;  /* the pixel format the game registered its display buffers with */
    volatile uint32_t hdr_test;    /* the buffer test's last answer: 0 = 8-bit, 1 = 10-bit, 2 = cannot tell, 3 = not run */
    volatile uint32_t hdr_votes;   /* answers in a row that disagree with the path in use */
    volatile uint32_t hdr_frames;  /* frames of the game shown on the 10-bit path */
    volatile uint32_t hdr_paused;  /* 1 = paused: the game's buffers and NG's registration disagree (hdr_why says how) */
    volatile uint32_t hdr_pauses;  /* such pauses begun */
    /* FSR3 (C, core/fsr3.c); its work memory is the motion_* fields above: one generator runs */
    volatile uint32_t fsr3_state;      /* 0 not looked at, 1 not chosen, 2 waiting, 3 running, 4 memory refused, 5 not usable */
    volatile int32_t fsr3_why;         /* 4: 9 nothing free, 10 refused, 11 not mapped; 5: 1 not 4K, 2 GPU block, 100.. shaders */
    volatile uint64_t fsr3_bytes;      /* the work memory it counted (asked for) */
    volatile uint32_t fsr3_generated;  /* added frames from its passes */
    volatile uint32_t fsr3_as_is;      /* added frames that were the newer game frame as it is (first, menu, cut) */
    volatile uint32_t fsr3_passes;     /* passes of the last frame */
    /* C  30 to 60, the GPU still on the frame before at each release (core/show.c spare_drain): what the first flip
     *    of the last frame shown waited for the screen once the GPU had handed it over, at the last look; 0xffffffff
     *    = not known. Here and after change_did below: in two gaps of the block, which has no room left at its end
     *    (no other field moves by them) */
    volatile uint32_t spare_wait_us;
    /* C  the buffer of the game's UI layer's masks and UI motion (core/ui.c), from the game's free direct memory: taken
     *    only once the loader names a layer; base 0 = none. The stub gives it back with MOTION's (released bit 4) */
    volatile uint64_t uimask_base, uimask_phys, uimask_bytes;
    volatile uint32_t ring_full;       /* C  frames of the game shown without NG's work: FRAME_RING of NG's frames were
                                        *    still on the GPU (core/show.c) */
    /* C  Anti-Lag (core/antilag.c, core/show.c), copied at each frame the stage shows: enum ng_al_state, the waits before
     *    the game's controller read (those the GPU bound, those the next flip bound, those the GPU's end cut short),
     *    flips that found the GPU idle after such a wait, and in microseconds: the average wait, the read to the flip,
     *    the GPU's frame, the simulation's frame and the margin */
    volatile uint32_t al_state, al_sleeps, al_gpu_limited, al_fps_limited, al_early_wakes, al_bubbles;
    volatile uint32_t al_sleep_us, al_ren_cpu_us, al_gpu_dt_us, al_ft_us, al_margin_us;
    /* C  frames of the game whose hold on the flip queue ran out (PACE_MAX display frames, and still more flips waiting
     *    than `queue` lets: core/show.c), and of those, frames shown without their added frames (the setting pair_drop,
     *    ps5-mvfg's queued-pair drop) */
    volatile uint32_t pace_full, pair_drops;
    /* C  first_twice (core/show.c): frames whose first added frame NG flipped twice (copies the counter and shown_fps
     *    leave out), such second flips the flip function did not put in, and frames of the game held the copy's time
     *    once, the first with no time to spare after a copy */
    volatile uint32_t first_twice, first_twice_fails, first_twice_paid;
    /* L  1 = frame generation waits: the core went in early for the intro's logo (loader/main.c), and after its probe
     *    and tests it draws only the text layer on the game's own flips (NG_COPY_HELD): no flip rate, no added frame,
     *    no generator memory. The loader writes 0 once its waits after the launch are over (10 s, and debugger_wait
     *    while a debugger payload runs) and the upscaler's and the controller's hooks are in */
    volatile uint32_t fg_hold;
    /* the pause image (loader/gametab.c): the loader wrote NG's texture into NG's menu block through the system, which
     * leaves the bytes in the CPU's cache, where the GPU does not see them. The loader writes flush_at and flush_bytes,
     * then a new flush_req; at its next frame the core flushes those bytes when they lie inside the menu block the
     * launch block names, and then writes flush_done = flush_req. Only then does the loader let the game use NG's
     * texture */
    volatile uint64_t flush_at, flush_bytes; /* L */
    volatile uint32_t flush_req;             /* L */
    volatile uint32_t flush_done;            /* C */
    /* L  the game's frame step in the game (the profile's unlock_data) and its four bytes as the game ships them (1/30 s);
     *    step_at 0 = not known. The core's time grid is never faster than the frame the game is timed for: 30 FPS while
     *    the step holds those bytes, no floor once it is lifted (core/show.c, ps5-mvfg's game_fps_read) */
    uint64_t step_at;
    uint32_t step_stock;
    /* C  the flip rate while the stage shows (core/show.c): the mode it runs (0 = not shown yet, else mode + 1), the rate
     *    NG asks (vblanks a flip, less one), the rate the shown flips had by the flip status (-1 = not measured yet), the
     *    frames measured and of those the frames with another rate; the calls that set NG's rate again (the setting
     *    rate_again: 1 at each frame, as ps5-mvfg; 2, the default, once after a measure found another rate) and the system's last
     *    answer to them */
    volatile uint32_t mode_live, rate_asked;
    volatile int32_t rate_found;
    volatile uint32_t rate_checked, rate_other, rate_again_calls;
    volatile int32_t rate_again_rc;
    /* C  ps5-mvfg's time grid (the setting pace_grid): its period and floor (FPS, 0 = none) as last used, the frames that
     *    waited for their place and the ticks they waited, the frames that came late but kept their place, and the grids
     *    started anew for a frame more than half a period late */
    volatile uint64_t grid_period, grid_wait_ticks;
    volatile uint32_t grid_floor_fps, grid_waits, grid_late, grid_anchors;
    /* C  the grid's display frame (ticks; 0 = not measured yet: no grid) as ps5-mvfg's fit_vblank and refresh_track found
     *    it from the times of the shown flips; the fits taken, the fits not used (off a screen's rate, off the line, or
     *    too far from the one in use), the flip status times that were not the processor's clock (no fit from them),
     *    and the grids that started by letting the flips piled up before them go up first */
    volatile uint64_t grid_vblank;
    volatile uint32_t grid_fits, grid_fit_refused, grid_fit_breaks, grid_drains;
    /* C  a screen with VRR (core/tests.c display_take: the VRR rule took 119.88 Hz, common/ng_launch.h ng_display_vrr):
     *    grid_vrr 1 = the grid runs on that frame with no fit, and its period follows the game's own frame time
     *    (core/show.c grid_follow), grid_game in ticks (0 = none measured yet) */
    volatile uint64_t grid_game;
    /* C  the upscaler's watch (core/scene.c), at each flip of the game while the stage shows, whatever the generator:
     *    flips whose calls carried the game's cut byte; flips whose field of view jumped by 1/32 of itself or more
     *    against the flip before's (and of those, the ones on the game's TAA object, where the game's own test runs);
     *    frames the trial scope_cut took as cuts. Then snapshots that found their frame of the game already had one
     *    (snap_take), and of those, the ones refused (the setting snap_once) */
    volatile uint32_t watch_byte_cuts, watch_fov_jumps, watch_fov_jumps_own, watch_trial_cuts;
    volatile uint32_t snap_extra, snap_extra_refused;
    /* C  the last such jump of the field of view: before and after (the bits of floats), when (ms from the first frame
     *    NG showed) and its event word (common/ng_hitch.h NG_HITCH_EV_*); jump_ms 0 and jump_now 0 = none yet */
    volatile uint32_t jump_was, jump_now, jump_ms, jump_word;
    /* C  the display measure at the start of frame generation (core/tests.c): the frame as measured (vblank_ticks is
     *    what the core runs on: the same, or 119.88 Hz by the switch force_120hz (2, or 1's VRR rule:
     *    common/ng_launch.h ng_display_taken), then vblank_forced 1), its two
     *    vblank waits in ticks and the last refusal of a wait (0 = none) */
    volatile uint64_t vblank_measured;
    volatile uint64_t vblank_wait[2];
    volatile int32_t vblank_wait_rc;
    volatile uint8_t vblank_forced;
    /* C  the measures the last display measure took (core/tests.c display_measures): 1, or more where the VRR rule
     *    could take the waits and did not (common/ng_launch.h ng_display_again; at a Frame Rates change also until the
     *    frame is a known rate). vblank_measured and vblank_wait are the last one's. 0 = not measured yet. Here: in
     *    three of the four bytes vblank_forced (0 or 1) had, as the block has none to spare before struct ng_webqr */
    volatile uint8_t vblank_measures;
    /* L  sceVideoOutGetResolutionStatus, looked up only with the switch output_read at 1 when the core goes in; 0 = not
     *    looked up, or not found. C  its answers (core/show.c output_look): [0] at the display measure, [1] the last; the system's code, the refresh id (3 = 59.94 Hz, 13 =
     *    119.88 Hz, as ps5-opengl reads them), the full size; reads made and reads whose refresh id differed from the one
     *    before */
    uint64_t fn_resolution_status;
    volatile int32_t out_rc[2];
    volatile uint32_t out_refresh[2], out_w[2], out_h[2];
    volatile uint32_t out_reads, out_changes;
    /* L  this start's setting mode (Frame Rates, loader/main.c screen.mode: the one the start was made for), its
     *    switches force_120hz and flip_wide (the flip check's limit: core/show.c flip_check_look) and the launch's
     *    struct ng_launch_result limit_back (> 0: the game's frame limit put back), as the loader took them at the
     *    start: the core decides its mode (and its flip check) by these (core/core.h mode_run; Unlocked, core/show.c
     *    show_first_rate; the banner, core/text.c), not by a settings.txt or a menu row changed since: the mode takes
     *    effect when the game starts (switches/switches.def), its copy in `cfg` is not read by the core. With the switch
     *    mode_now=1 a Frame Rates change while the game runs comes through change_* below: then the core writes
     *    run_mode and run_limit_back itself, together, at a frame of the game (core/show.c change_step; loader/main.c
     *    mode_change). C  the flip check (force_120hz=1, core/show.c flip_check_look): 0 = none, 1 =
     *    timing the flips, 2 = 120 Hz confirmed by them (vblank_ticks then 119.88 Hz); runs of two flips or more timed,
     *    those at the flip check's limit (common/ng_launch.h ng_flip_limit_us), the game's flip mode at its last flip
     *    (sceAgcDcbSetFlip's, ps5-mvfg's g_game_flip_mode; runs are timed only at NG_FLIP_MODE_VSYNC; 0 = none seen)
     *    and the shortest time a flip of a run in ticks (0 = none yet) */
    volatile int32_t run_mode, run_force, run_limit_back, run_flip_wide;
    volatile uint32_t flip_check, flip_check_runs, flip_check_short, flip_mode;
    volatile uint64_t flip_check_min;
    /* C  core/hdr.c hdr_hold (ps5-mvfg's copy mode): frames of the game shown as they are, nothing of NG's, while a
     *    10-bit registration waited for the buffer test's first settled answer, or 10-bit ones with no 10-bit shaders
     *    (NG_HDR_NO_VARIANTS); holds that ran out at their limit */
    volatile uint32_t hdr_held, hdr_held_out;
    /* A Frame Rates change while the game runs (the switch mode_now; loader/main.c mode_change, core/show.c
     * change_step). L  the mode to run from now on (0 to 2: Unlocked is never asked), change_back_on the switch
     *    limit_back at the start (the core decides run_limit_back by it with a 120 Hz mode: common/ng_launch.h
     *    ng_mode_change_back), and change_hz 1 = ask for 120 Hz output first; all written before a new change_seq,
     *    each its own write, and nothing of them again until the core answered. C  change_done = the change_seq
     *    answered, at a frame of the game while the stage is ended as at a pause; change_why = enum ng_change_why;
     *    change_did = what the core did for it (NG_CHANGE_DID_*); change_bytes = with NG_CHANGE_MEMORY the memory FSR3
     *    would take for two added frames; change_hz_ticks = the processor's ticks the system's 120 Hz question and
     *    request took on the game's flip thread (0 = none put) */
    volatile int32_t change_mode, change_back_on;
    volatile uint32_t change_hz, change_seq, change_done;
    volatile int32_t change_why;
    volatile uint32_t change_did;
    /* C  core/show.c spare_drain: display frames to spare drained (spare_drains_late: of them with nothing to hide
     *    it) and such drains after which the pile came back within SPARE_WATCH_S (spare_back); the last two stop at 255 */
    volatile uint16_t spare_drains;
    volatile uint8_t spare_drains_late, spare_back;
    volatile uint64_t change_bytes;
    volatile uint64_t change_hz_ticks;
    /* L  sceKernelVirtualQuery, looked up only where the game profile knows the L3+R3 effect (struct ng_game live.fx):
     *    the effect's fix after a live render-size change reads which memory lies under the game's images with it
     *    (core/fx.c); 0 = not found, nothing of that fix is read or written */
    uint64_t fn_virtual_query;
    /* C  the text layer and the added frames (core/text.c, core/show.c), flips of the game while the stage shows:
     *    flips whose added frames were made from an older frame with NG's text in it (never so: a frame shown would
     *    then have the text twice), and flips whose added frames were the game's newer frame as it is because no older
     *    frame without NG's text was there (a debug capture holding block 2, the game flipping one buffer twice) */
    volatile uint32_t text_carried, text_as_is;
    /* L  debug build: the capture request (capture_done) whose picture the loader has read out of block 2: the core
     *    takes block 2 back for the text layer's copy (core/capture.c) */
    volatile uint32_t capture_read;
    /* L  where the game keeps the interval of its own last call of the flip rate import (its rate + 1; the profile's
     *    flip_interval), 0 = not known. C  read before each of NG's calls (core/show.c rate_own_take): rate_restore_own
     *    1 = rate_restore is the game's own rate as the game set it, 0 = guessed from the game's frame time (core/tests.c
     *    display_measure) */
    volatile uint32_t rate_restore_own; /* (before rate_own_at: it takes the four bytes that were padding there) */
    uint64_t rate_own_at;
    /* C  Frame Generation Off (core/show.c off_flip, the setting off_lock): off_rate = the flip rate NG holds so that
     *    the game runs at the game rate of the Frame Rates row this start runs, -1 = none; off_why = enum ng_off_why;
     *    off_fps = that game rate (0 = none: not Off, or Unlocked); off_rc = the system's answer to NG's last call that
     *    set such a rate */
    volatile int16_t off_rate;
    volatile uint8_t off_why, off_fps;
    volatile int32_t off_rc;
    /* C  the flip queue's pile drained back to queue_base while the time grid runs (core/show.c queue_drain): at a
     *    camera cut or a frame without new motion, and after a pile that lasted with neither */
    volatile uint32_t queue_drains, queue_drains_late;
    /* The system's 120 Hz question alone while the game runs (loader/screen.c ng_hz_ask_*, loader/main.c hz_question;
     * core/show.c hz_ask_step): at a Frame Rates change to a mode that needs 120 Hz, and once at a start whose own
     * question said none. L  hz_ask_seq, a new number for each question, written once the one before was answered.
     * C  at a frame of the game with the stage ended as at a pause (as change_step), never while the game is held:
     *    hz_ask_put 1 = put, 0 = the system's function not found; hz_ask_offered its answer (above 0 = 120 Hz offered,
     *    0 = none, below 0 = an error code); hz_ask_ticks the processor's ticks it took on the game's flip thread; then
     *    hz_ask_done = hz_ask_seq. Nothing of the launch block and nothing of the mode the core runs changes by it */
    volatile uint32_t hz_ask_seq, hz_ask_done;
    volatile int32_t hz_ask_put, hz_ask_offered;
    volatile uint64_t hz_ask_ticks;
    /* C  debug build: MOTION's GPU time by pass group (core/motion.c, NG_MO_GPU_*), the GPU's clock ticks summed over the
     *    game frames read back (mo_gpu_frames; mo_gpu_bad: a frame whose stamps were not in order, left out), and the
     *    clock's rate: its ticks (mo_gpu_span) over the processor's (mo_gpu_span_cpu) from the first frame read to the
     *    last. The loader writes them as status.txt motion_gpu= */
    volatile uint64_t mo_gpu[6];
    volatile uint32_t mo_gpu_frames, mo_gpu_bad;
    volatile uint64_t mo_gpu_span, mo_gpu_span_cpu;
};
/* the groups of mo_gpu, in the order they run in an added frame */
enum { NG_MO_GPU_UI_LAYER, NG_MO_GPU_FIELD, NG_MO_GPU_HOLES, NG_MO_GPU_HUD, NG_MO_GPU_RESOLVE, NG_MO_GPU_GUARD, NG_MO_GPU_GROUPS };

/* The core's answer to a Frame Rates change while the game runs (struct ng_shared change_why) */
enum ng_change_why {
    NG_CHANGE_APPLIED,  /* the core runs the new mode (run_mode, run_limit_back) from the stage's next start */
    NG_CHANGE_MEMORY,   /* refused: FSR3's work memory holds one added frame, and the game has none free for its memory
                         * for two (core/fsr3.c fsr3_room). Nothing changed */
    NG_CHANGE_NOT_LIVE, /* refused: Unlocked, or not a mode (core/show.c change_step). Nothing changed. A guard only:
                         * the loader never asks such a change (loader/screen.c ng_change_next decides it) */
};

/* Frame Generation Off and NG's flip rate (struct ng_shared off_why) */
enum ng_off_why {
    NG_OFF_NOT_OFF,   /* Frame Generation is On, or the core is stopping */
    NG_OFF_HELD,      /* NG's rate off_rate holds the game at off_fps */
    NG_OFF_OWN,       /* the game's own flip rate is that rate already: nothing set */
    NG_OFF_NO_OUTPUT, /* no rate of this output gives off_fps: a screen with VRR, an output that is not steady or whose
                       * rate does not divide, or no measure yet. The game's own flip rate */
    NG_OFF_UNLOCKED,  /* the start was made as Unlocked: no game rate to hold */
    NG_OFF_SWITCH,    /* the setting off_lock is 0 */
    NG_OFF_REFUSED,   /* the system refused the rate (off_rc): the game's own flip rate */
    NG_OFF_CHANGE,    /* a Frame Rates change or the 120 Hz question is due: the game's own flip rate until its answer */
};

/* What the core did for a change it applied (struct ng_shared change_did), bits */
#define NG_CHANGE_DID_ASKED    1u /* the system's 120 Hz question put (launch block hz_*) */
#define NG_CHANGE_DID_REQUEST  2u /* its 120 Hz request sent (the screen offers 120 Hz): then 2 s for the output */
#define NG_CHANGE_DID_MEASURED 4u /* the display measured again after the request (it was not 120 Hz before) */

/* The flip rate frame generation runs at now (display frames a flip, less one), for status.txt mode_live= (loader/main.c):
 * the rate the shown flips were found to have (core/show.c rate_look) once it is measured, else the one NG asked.
 * *other = 1: found, and not NG's, so the game or the system set it over NG's (tester issue 7: 20 to 60 after a pause
 * in 40 to 120; the game sets its own at each apply of its video settings). NG's is set again at each frame with
 * rate_again=1, at the next frame after such a measure with rate_again=2, the default (core/show.c rate_repair) */
/* rate_again 2: after a call that set NG's flip rate again, the measures in a row that must still find another rate
 * before the next call (core/show.c rate_repair); status.txt flip_rate_live= gives the number */
#define NG_RATE_RETRY 8u

static inline uint32_t ng_rate_live(const struct ng_shared *p, int *other)
{
    *other = p->rate_found >= 0 && (uint32_t)p->rate_found != p->rate_asked;
    return p->rate_found >= 0 ? (uint32_t)p->rate_found : p->rate_asked;
}

/* 1 = the core's display measure (core/tests.c, vblank_measured) will not come at this start while it is not in yet:
 * the system's video functions it needs were not found (`video` 0: fn_wait_vblank, fn_set_flip_rate, fn_flip_status),
 * or the copy is in a state that ends before the measure (a test failed, the launch memory unfit, the stage ended).
 * What waits for the measure (common/ng_launch.h ng_mode_run_waits) goes then: the banner (core/text.c) and the
 * loader's notification and screen.txt (loader/main.c) by the same rule */
static inline int ng_display_measure_gone(uint32_t copy, int video)
{
    return !video || copy == NG_COPY_TEST_WRONG || copy == NG_COPY_DONE || copy == NG_COPY_STALLED ||
           copy == NG_COPY_UNFIT || copy == NG_COPY_REFUSED;
}

/* Anti-Lag's state (struct ng_shared al_state) */
enum ng_al_state {
    NG_AL_OFF,        /* the setting anti_lag is 0 */
    NG_AL_ON,         /* on, and the stage shows NG's frames: the controller's reads are paced */
    NG_AL_WAITING,    /* on, but the stage does not show now (paused, Unlocked, the tests before it): no wait */
    NG_AL_NO_HOOK,    /* on, but the game's controller read is not hooked (status.txt game_pad= says why) */
    NG_AL_NO_SLEEP,   /* on, but the system's sleep was not found */
};


/* why the path is what it is (struct ng_shared hdr_why) */
enum ng_hdr_why {
    NG_HDR_NONE,         /* 8-bit: nothing registered yet */
    NG_HDR_REGISTERED_8, /* 8-bit: the game registered 8 bits per channel */
    NG_HDR_UNDECIDED,    /* 8-bit: registered 10-bit, the buffer test has not said 10-bit three times */
    NG_HDR_TESTED,       /* 10-bit: registered 10-bit and the buffer test agreed */
    NG_HDR_FORCED_ON,    /* 10-bit: the setting hdr = 1 */
    NG_HDR_FORCED_OFF,   /* 8-bit: the setting hdr = 2 */
    NG_HDR_UNREADABLE,   /* 8-bit: a format NG's passes cannot read (16-bit float?) */
    NG_HDR_NO_VARIANTS,  /* 10-bit frames, but the 10-bit shaders do not fit this GPU block: the game's frames as they are */
    NG_HDR_VETO,         /* paused: registered 8-bit, the buffer test said 10-bit three times */
    NG_HDR_CHANGED,      /* paused: the game's buffers changed depth since NG's were registered */
};
#define NG_HDR_TEST_UNSURE 2u
#define NG_HDR_TEST_NONE   3u

_Static_assert(sizeof(struct ng_shared) <= 0x800, "struct ng_shared must end before the launch block");

/* the stub blob: the loader patches the address of struct ng_shared over this value */
#define NG_STUB_PLACEHOLDER 0x5a5a474e31465a5aull

/* the core image starts with this, so the loader can find the entry without a symbol table */
struct ng_core_head {
    uint64_t magic;        /* NG_CORE_MAGIC */
    uint64_t entry_offset;
    uint64_t image_bytes;  /* file size */
    uint64_t memory_bytes; /* with the zeroed data after the file */
};
#define NG_CORE_MAGIC 0x3145524f43474e35ull /* "5NGCORE1" */

#endif
