/* show.c - the stage that shows NG's own frames: its setup, the pacing, the flip of the added frame.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The tests this stage passes first (the copy, the tile test, the frame time) are in tests.c.
 */
#include "core.h"
#include "../common/ng_pace.h"
#include "antilag.h"
#include "fx.h"
#include "../common/ng_live.h"
#include "../common/ng_pad.h"

/* --- M2b and M2c: NG's own frames on screen ---
 * NG's launch blocks: 0, 1, 4 and 5 are registered scan-out buffers, 2 and 3 are plain memory.
 *
 * M2b, the test: a pattern goes from block 2 to block 3 on the GPU and every word is compared. The copy is exact,
 * or nothing is ever shown. (On the console the game's frame was also shown from NG's buffers this way for 600
 * flips, 2026-12-09; that stage is done and gone.)
 *
 * M2c, one extra frame between two frames of the game. Before the game's own flip packet NG puts: the mix of the
 * game's last two frames into block 0 or 1, and a flip of that block. So one frame of the game gives two flips,
 * in order: the mix, then the game's frame, each for one frame of the display (flip rate 0; two on a 120 Hz output
 * in mode 0: show_rate). The game's two
 * buffers are used as the game expects; NG's two take turns, so none is written while it is on screen as long as
 * fewer than three flips wait in the system - the game's thread waits a display frame when more pile up
 * (the setting `queue`). With the flip rate at 0 the game does not hold its own frame rate: that wait does.
 * With `stay` the stage runs until the loader's stop; the setting `enabled` pauses it and brings it back.
 * The mix is no generated frame: it proves the path. MOTION takes its place in M3. */
struct ng_launch *launch;
const struct ngs_header *copy_shader, *overlay_shader;
static const struct ngs_header *blend_shader;
uint32_t copy_height, shown_w, shown_h, overlay_ok, mix_base, rate_set, copy_progress_at;
uint64_t rate_handle; /* the display handle rate_set belongs to */
static uint32_t refused, launch_seen, display_ok;
static uint32_t held; /* 1 = frame generation waited for the loader (NG_COPY_HELD) before it measured */
static uint32_t ui_told; /* the registration core/ui.c was last told of (ui_remade) */
static uint32_t show_mode; /* the mode this start runs (mode_run) when the stage started: modes apply at the start */
static uint32_t unlocked;  /* Unlocked (mode 3) when the core first showed: no stage for the core's life (show_unlocked) */
static uint32_t show_hold; /* vblanks each flip is held by the flip rate show_rate gave: 1 or 2 (the hitch aim) */
static uint32_t turn; /* flips of NG's buffers so far: they take turns */
static uint64_t release_last; /* when the last frame of the game was released (show), for first_twice */
static uint32_t copy_last;     /* 1 = the frame before flipped first_twice's copy: one flip more waits behind the screen */
static uint32_t copy_flips;    /* the flips of the frame before without a copy (its added frames and the game's own), 0 = none yet */
static uint32_t slow_last;     /* 1 = the frame before had a display frame to spare (ng_first_twice by its own time) */
uint64_t show_t0;
static uint64_t show_t1;
static uint32_t text_gen = GEN_MIX; /* the generator the text layer named at the last frame shown (GEN_*) */
static void antilag_start(void); /* Anti-Lag, below */

/* a block as plain rows of COPY_WIDTH texels: every byte of it, whatever layout the bytes really have */
struct ng_image block_rows(uint64_t address)
{
    struct ng_image image;
    ng_image_linear(&image, NG_FMT_RGBA8, COPY_WIDTH, copy_height);
    image.address = address;
    return image;
}

/* the mix's table for NG buffer k (0..3) and the game's newer buffer c; clean: the older frame is the text layer's
 * copy in block 2 (core/text.c), not the game's other buffer */
static uint32_t mix_table(uint32_t k, uint32_t c, int clean)
{
    return clean ? TABLE_MIX_CLEAN + k * 2 + c : k < 2 ? 1 + k * 2 + c : TABLE_MIX2 + (k - 2) * 2 + c;
}
_Static_assert(TABLE_AS_IS >= TABLE_MIX_CLEAN + 8 && OFF_TABLE2 + (TABLE_AS_IS + 8) * TABLE2_STEP <= OFF_CODE,
               "the stage's tables run into the probe's code");

/* the game's scan-out pixel format (the registration's attribute at +0x20) is one the mix and the passes read and
 * write: 32-bit texels: top byte 0x80 (8 bits a channel) or 0x81 (10-bit, core/hdr.c; ps5-mvfg also saw 0x81 on a Pro in
 * SDR). 0xc0 is 16-bit float: not ours */
static int format_fits(uint64_t format)
{
    return format >> 56 == 0x80u || format >> 56 == 0x81u;
}

/* the game's scan-out buffers as registered are what NG reads: block_bytes each in the display's layout, a format
 * it knows. Else the mix would read past a smaller buffer */
static int display_fits(const struct ng_launch *l, struct ng_image *tiled)
{
    const uint32_t w = (uint32_t)(l->attribute[1] >> 32), h = (uint32_t)l->attribute[2];
    return w && h && ng_image_tiled(tiled, NG_FMT_RGBA8, w, h) == 0 && tiled->bytes == l->block_bytes &&
           format_fits(l->attribute[4]);
}

/* the tables of the mix follow the game's buffers as last registered: [NG buffer k][the game's newer one c]; so do
 * those of the newer frame as it is (TABLE_AS_IS: the copy's bytes, any pixel format) */
void tables_refresh(void)
{
    struct ng_image tiled;
    display_ok = (uint32_t)display_fits(launch, &tiled); /* a later registration may not fit: show() skips then */
    for (uint32_t k = 0; k < 4; k++)
        for (uint32_t c = 0; c < 2 && launch->block_at[ng_launch_shown(k)]; c++) {
            for (int clean = 0; clean < 2; clean++) {
                const struct ng_image images[3] = { block_rows(clean ? launch->block_at[2] : launch->game_buffer[1 - c]),
                                                    block_rows(launch->game_buffer[c]), block_rows(launch->block_at[ng_launch_shown(k)]) };
                table2_write(mix_table(k, c, clean), blend_shader, OFF_UBO3, images, 3);
            }
            const struct ng_image as_is[2] = { block_rows(launch->game_buffer[c]), block_rows(launch->block_at[ng_launch_shown(k)]) };
            table2_write(TABLE_AS_IS + k * 2 + c, copy_shader, OFF_UBO2, as_is, 2);
        }
    for (uint32_t c = 0; c < 2 && overlay_shader; c++) { /* the counter, into the game's buffer c in the display's layout */
        struct ng_image shown;
        uint8_t *const table = gpu + OFF_TABLE2 + (TABLE_OVERLAY + c) * TABLE2_STEP;
        uint32_t entry[8];
        ng_image_tiled(&shown, NG_FMT_RGBA8, shown_w, shown_h);
        shown.address = launch->game_buffer[c];
        ng_desc_uniform_buffer(entry, (uint64_t)(uintptr_t)gpu + OFF_UBO4, UBO_BYTES);
        copy(table + ng_shader_binding(overlay_shader, 0)->offset, entry, 16);
        ng_desc_storage_image(entry, &shown);
        copy(table + ng_shader_binding(overlay_shader, 1)->offset, entry, 32);
        ng_desc_uniform_buffer(entry, (uint64_t)(uintptr_t)gpu + OFF_OVERLAY, 16);
        copy(table + ng_shader_binding(overlay_shader, 2)->offset, entry, 16);
        flush(table, TABLE2_STEP);
    }
    hdr_tables(); /* the same for 10-bit buffers (core/hdr.c) */
    launch_seen = launch->expand_calls;
}

/* a shader of this stage: every binding there, of the right kind, and its table and code fit */
static int stage_shader(const uint8_t *file, uint32_t file_bytes, uint32_t images, uint32_t code_room)
{
    const struct ngs_header *sh = (const struct ngs_header *)file;
    const int checked = ng_shader_check(file, file_bytes);
    if (checked != 0)
        return checked;
    const struct ngs_binding *b = ng_shader_binding(sh, 0);
    if (!b || b->stride != 16 || sh->table_bytes > TABLE2_STEP || sh->code_bytes > code_room ||
        sh->address32_hi != shader->address32_hi)
        return -100;
    for (uint32_t i = 1; i <= images; i++) {
        b = ng_shader_binding(sh, i);
        if (!b || b->stride != 32)
            return -100;
    }
    return 0;
}

/* called once from the entry; leaves `launch` 0 when the stage cannot run */
void copy_setup(struct ng_shared *s)
{
    struct ng_launch *l = (struct ng_launch *)(uintptr_t)s->launch_at;
    s->copy = NG_COPY_NONE;
    if (!l || l->magic != NG_LAUNCH_MAGIC || l->blocks < 4 || !l->expanded || l->game_count != 2)
        return;
    s->copy = NG_COPY_UNFIT;
    s->copy_detail = stage_shader(ng_probe_copy, (uint32_t)(ng_probe_copy_end - ng_probe_copy), 2, OFF_CODE3 - OFF_CODE2);
    if (s->copy_detail != 0)
        return;
    s->copy_detail = stage_shader(ng_probe_blend, (uint32_t)(ng_probe_blend_end - ng_probe_blend), 3, OFF_CODE4 - OFF_CODE3);
    if (s->copy_detail != 0)
        return;
    s->copy_detail = -101;
    const uint64_t texels = l->block_bytes / 4;
    struct ng_image image;
    if (l->block_bytes % (COPY_WIDTH * 4) || s->gpu_bytes < OFF_IMAGE ||
        ng_image_linear(&image, NG_FMT_RGBA8, COPY_WIDTH, (uint32_t)(texels / COPY_WIDTH)) != 0 ||
        image.pitch != COPY_WIDTH || image.bytes != l->block_bytes)
        return;
    s->copy_detail = -102; /* the game's scan-out buffers: another size or pixel format than the mix reads */
    struct ng_image tiled;
    if (!display_fits(l, &tiled))
        return;
    s->copy_detail = -110;
    if (!s->fn_set_flip_rate || !s->fn_wait_vblank || !s->fn_flip_status)
        return;
    copy_shader = (const struct ngs_header *)ng_probe_copy;
    blend_shader = (const struct ngs_header *)ng_probe_blend;
    copy_height = (uint32_t)(texels / COPY_WIDTH);
    launch = l;
    copy(gpu + OFF_CODE2, (const uint8_t *)copy_shader + copy_shader->header_bytes, copy_shader->code_bytes);
    flush(gpu + OFF_CODE2, copy_shader->code_bytes);
    copy(gpu + OFF_CODE3, (const uint8_t *)blend_shader + blend_shader->header_bytes, blend_shader->code_bytes);
    flush(gpu + OFF_CODE3, blend_shader->code_bytes);
    stage_block(OFF_UBO2, COPY_WIDTH, copy_height, 0.0f);
    stage_block(OFF_UBO3, COPY_WIDTH, copy_height, 0.5f); /* half way between the two frames */
    *(volatile uint64_t *)(gpu + OFF_FENCE2) = 0;
    pace_reset(); /* the end marker starts anew */
    *(volatile uint64_t *)(gpu + OFF_DONE2) = 0;
    flush(gpu + OFF_FENCE2, 0x80);
    const struct ng_image test[2] = { block_rows(l->block_at[2]), block_rows(l->block_at[3]) };
    table2_write(0, copy_shader, OFF_UBO2, test, 2);
    /* the tile test: the shown size as the game registered it, in the display's layout over the same bytes */
    const uint32_t w = (uint32_t)(l->attribute[1] >> 32), h = (uint32_t)l->attribute[2];
    struct ng_image plain; /* the source: the same size as plain rows, at the start of block 2 */
    if (ng_image_linear(&plain, NG_FMT_RGBA8, w, h) == 0 && plain.pitch == w && plain.bytes <= l->block_bytes) {
        tiled.address = l->block_at[3];
        plain.address = l->block_at[2];
        const struct ng_image images[2] = { plain, tiled };
        table2_write(TABLE_TILE, copy_shader, OFF_UBO4, images, 2);
        stage_block(OFF_UBO4, w, h, 0.0f);
        shown_w = w, shown_h = h;
        const struct ngs_header *o = (const struct ngs_header *)ng_probe_overlay;
        const struct ngs_binding *b0 = ng_shader_binding(o, 0), *b1 = ng_shader_binding(o, 1), *b2 = ng_shader_binding(o, 2);
        overlay_ok = ng_shader_check(ng_probe_overlay, (uint32_t)(ng_probe_overlay_end - ng_probe_overlay)) == 0 && b0 &&
                     b1 && b2 && b0->stride == 16 && b1->stride == 32 && b2->stride == 16 && o->table_bytes <= TABLE2_STEP &&
                     o->code_bytes <= OFF_IMAGE - OFF_CODE4 && o->address32_hi == shader->address32_hi;
    }
    tables_refresh();
    antilag_start();
    s->rate_found = -1; /* not measured yet (rate_look) */
    s->off_rate = -1;   /* none held (off_flip) */
    s->copy = NG_COPY_NONE;
    s->copy_detail = 0;
}

/* The flip rate while NG shows, from the mode this start runs (mode_run: a 120 Hz mode on an output that is not
 * 120 Hz runs as 30 to 60) as the stage starts. ps5-mvfg's g_hold2: 30 to 60 on a
 * 120 Hz output holds each flip 2 vblanks (rate 1), so the added frame and the game's each stay 16.7 ms. Else each
 * flip one vblank (rate 0). Unlocked chosen while frames are added waits for the next start: 30 to 60 until then */
int32_t show_rate(uint64_t handle)
{
    const int32_t m = mode_run();
    show_mode = (uint32_t)(m == 3 ? 0 : m);
    rate_handle = handle;
    /* 115 to 125 Hz only, as ps5-mvfg: at 100 Hz 4 vblanks are 25 FPS */
    const int hz120 = ng_display_120hz(g->vblank_ticks, g->tsc_hz) == 1;
    const int32_t rate = !unlocked && show_mode == 0 && hz120 ? 1 : 0;
    show_hold = (uint32_t)rate + 1;
    return rate;
}

/* The first flip rate of the core's life (tests.c, once the frame time is measured): there the mode Unlocked is
 * decided, for the core's life. Returns the rate; show_unlocked() says which way it went */
int32_t show_first_rate(uint64_t handle)
{
    unlocked = g->run_mode == 3; /* the start's mode (struct ng_shared run_mode) */
    return show_rate(handle);
}

int show_unlocked(void)
{
    return unlocked != 0;
}

/* The game's own flip rate, where the profile names the place its present keeps it (struct ng_shared rate_own_at: the
 * interval of the game's last call of the rate import that the system took, its rate + 1). Read before each of NG's
 * own calls, so the rate rate_back puts back (rate_restore) is the one the game set itself before NG's replaced it,
 * also after the game set a new one of its own (an apply of its video settings), and not one guessed from a frame time
 * (core/tests.c display_measure, the rate where the place is not known). An interval of 1 to 4 only: the game passes
 * interval - 1 (games/gta6/game.c flip_interval) */
void rate_own_take(void)
{
    if (!g->rate_own_at)
        return;
    const int32_t interval = *(const volatile int32_t *)(uintptr_t)g->rate_own_at;
    if (interval >= 1 && interval <= 4)
        g->rate_restore = interval - 1, g->rate_restore_own = 1;
}

/* NG's flip rate on the game's display; the game's own one taken first (rate_own_take). The system's answer */
int32_t rate_ours(uint64_t handle, int32_t rate)
{
    rate_own_take();
    return ((rate_fn)g->fn_set_flip_rate)((int32_t)handle, rate);
}

/* the game's flip rate as it was before NG changed it; also from fail(), so a failed core leaves none behind */
void rate_back(void)
{
    if (rate_set) {
        g->rate_restore_rc = ((rate_fn)g->fn_set_flip_rate)((int32_t)rate_handle, g->rate_restore);
        rate_set = 0;
    }
}

/* The flip check (force_120hz=1; common/ng_launch.h ng_display_check): the system granted 120 Hz, but the bare vblanks
 * of the measure came 10 ms or more apart, as on a screen with a variable refresh rate while nothing flips, and the VRR
 * rule did not take 119.88 Hz at the measure (ng_display_vrr: one wait alone a 120 Hz frame, not as at 60 Hz, or both
 * at the lowest rate of a screen with VRR). ps5-mvfg's driver times flips then (driver/ps5vk_wsi.c
 * ps5vk_output_flip_period_ns, 133r57e); his are his own, in the mode "at the next vblank". NG times the flips of the
 * game's display (launch->handle: the game's and NG's added ones) at every read of the flip status while the stage
 * shows, in runs of two flips or more (ng_flip_run), and only while the game flips at the next vblank (g->flip_mode
 * NG_FLIP_MODE_VSYNC, its last flip's; NG's added flips take the game's mode): no such flip goes up sooner after the
 * one before than the output refreshes, so a run at 12.5 ms a flip or less (15.0 with the start's flip_wide=1:
 * g->run_flip_wide) is an output of 120 Hz (ng_flip_period_120hz); on one of 60 Hz none comes under 16.68 ms.
 * flip_check_take applies the answer at the next frame of the game */
static struct ng_flip_anchor check_anchor;
static void flip_check_look(uint64_t handle)
{
    if (g->copy != NG_COPY_SHOWING || handle != launch->handle || g->flip_mode != NG_FLIP_MODE_VSYNC) {
        check_anchor.count = 0;
        return;
    }
    const uint64_t period = ng_flip_run(&check_anchor, g->flip_status[0], g->flip_status[2], ticks(), g->tsc_hz);
    if (!period)
        return;
    g->flip_check_runs++;
    if (!g->flip_check_min || period < g->flip_check_min)
        g->flip_check_min = period;
    g->flip_check_short += (uint32_t)ng_flip_period_120hz(period, g->tsc_hz, g->run_flip_wide);
}

/* the system's flip status into the shared block; returns how many flips wait to be shown */
uint32_t flip_status(uint64_t handle)
{
    uint64_t *const st = (uint64_t *)(uintptr_t)g->flip_status;
    g->flip_status_rc = ((flip_status_fn)g->fn_flip_status)((int32_t)handle, st);
    if (g->flip_check == 1 && g->flip_status_rc == 0)
        flip_check_look(handle);
    return g->flip_status_rc == 0 ? (uint32_t)(st[6] >> 32) : 0;
}

static uint32_t draining; /* flips since the snapshots were stopped for the stage's end; 0 = not ending */
/* A registration NG cannot ride: the system refused the larger one (core/regstub.c: expanded 0), or the game's new
 * buffers do not fit (display_fits: display_ok 0). Each flip of the game is then skipped, and before, the stage stayed
 * SHOWING with NG's flip rate, no pacing and MOTION's snapshots on. After LOST_FLIPS of the game's flips skipped in a
 * row so, the stage ends as with `enabled` 0 (PAUSED: the game's rate back) and comes back once a registration fits.
 * Not at once: a flip skipped now and then (a set of buffers made anew) is no reason to end */
#define LOST_FLIPS 60u
static uint32_t skipped_run, lost;

/* the end of the stage, whatever the reason: the game's flip rate is as it was, nothing of NG is in flight */
static void show_end(uint64_t handle, uint32_t how)
{
    pace_reset(); /* the pacer makes no flip of the stage that ends */
    motion_end();
    rate_back();
    flip_status(handle);
    g->shown_end = g->flip_status[0];
    if (g->show_flips > 1)
        g->double_ticks = (show_t1 - show_t0) / (g->show_flips - 1);
    g->gpu_busy = 0;
    g->copy = how;
}

/* --- Anti-Lag: ps5-mvfg's pre-input pacer v3 (core/antilag.c) on the game's controller read ---
 * ps5-mvfg runs it in its hook of the game's scePadReadState (menu_pad_hook), before the read, and feeds it from its
 * flip hook (the flip's entry, before its frame limit) and from its worker's wait for each frame's end. NG's places:
 * the controller's blob (core/padstub.c) calls antilag_before; show() is the flip's entry, before NG's pacing; the
 * stage's end marker (OFF_DONE2, mix n carries n + mix_base) is ps5-mvfg's label, and the stage's frames shown so
 * far (show_flips) its g_flip_seq. ps5-mvfg's frame limit is a grid of the mode's frame time, and his Anti-Lag takes
 * its place and period; NG's is the time grid (grid_period) where it runs, else the wait on the flip queue below: the
 * next flip may go one frame time of the mode after the last one's place on the grid, or after it went (al_last_flip,
 * al_period).
 * Only while the stage shows NG's frames: not in Unlocked, not paused, not before the tests passed */
typedef int32_t (*usleep_fn)(uint32_t);
static struct ng_al al;
static volatile uint64_t al_last_flip, al_period;

static struct ng_pad *pad_block(void)
{
    struct ng_pad *const p = (struct ng_pad *)((uint8_t *)g + NG_PAD_OFFSET);
    return p->magic == NG_PAD_MAGIC ? p : 0;
}

static int al_active(void)
{
    return g->state == NG_ST_RUNNING && !g->stop && g->copy == NG_COPY_SHOWING && !unlocked && g->fn_usleep && g->tsc_hz;
}

static uint64_t al_now(void *ctx)
{
    (void)ctx;
    return ticks();
}

static uint32_t al_label(void *ctx)
{
    (void)ctx;
    flush(gpu + OFF_DONE2, 4);
    return *(volatile uint32_t *)(gpu + OFF_DONE2) - mix_base;
}

static void al_nap(void *ctx, uint32_t us)
{
    (void)ctx;
    if (us)
        ((usleep_fn)g->fn_usleep)(us);
    else
        __asm__ volatile("pause");
}

static int al_go_on(void *ctx)
{
    (void)ctx;
    return al_active();
}

/* on the game's thread that reads the controller, before the read (core/padstub.c) */
static void antilag_before(struct ng_pad *p, int32_t handle)
{
    (void)p, (void)handle;
    const struct ng_al_env env = { 0, al_now, al_label, al_nap, al_go_on };
    ng_al_pad_pre(&al, &env, al_active(), g->show_flips, al_last_flip, al_period);
}

/* once, when the stage can run: the controller's blob calls the core from here on (the stub takes it out at the stop) */
static uint32_t al_started;
static void antilag_start(void)
{
    ng_al_init(&al, g->tsc_hz);
    al_started = 1;
    struct ng_pad *const p = pad_block();
    if (p)
        p->fn_before = (uint64_t)(uintptr_t)antilag_before;
}

/* the setting, and what it does now, for status.txt */
static void antilag_status(void)
{
    /* the core went in early (struct ng_shared fg_hold): the controller's hook comes with the loader's release, after
     * antilag_start. Not after the stop: the stub took the function out then */
    struct ng_pad *const p = al_started && !g->stop ? pad_block() : 0;
    if (p && !p->fn_before)
        p->fn_before = (uint64_t)(uintptr_t)antilag_before;
    const int on = NG_SW(&cfg, anti_lag) != 0;
    ng_al_set(&al, on);
    g->al_state = !on ? NG_AL_OFF : !pad_block() ? NG_AL_NO_HOOK : !g->fn_usleep ? NG_AL_NO_SLEEP
                  : al_active() ? NG_AL_ON : NG_AL_WAITING;
    g->al_sleeps = (uint32_t)al.sleeps, g->al_gpu_limited = (uint32_t)al.gpu_limited;
    g->al_fps_limited = (uint32_t)al.fps_limited, g->al_early_wakes = (uint32_t)al.early_wakes;
    g->al_bubbles = (uint32_t)al.bubbles;
    g->al_sleep_us = al.sleeps ? (uint32_t)(al.sleep_ns / 1000u / al.sleeps) : 0;
    g->al_ren_cpu_us = (uint32_t)(al.ren_cpu_ns / 1000u), g->al_gpu_dt_us = (uint32_t)(al.gpu_dt_ns / 1000u);
    g->al_ft_us = (uint32_t)(al.ft_ns / 1000u);
    g->al_margin_us = (uint32_t)((NG_AL_BASE_MARGIN_NS + al.extra_ns) / 1000u);
}

/* --- the generator of the added frames: MOTION, FSR3, or none (the mix) --- */

static uint32_t gen_last[3]; /* per GEN_*: the stage (show_flips) of the last frame its passes were put in */
static uint32_t gen_drain;   /* flips since the holder's snapshots stopped for a switch; 0 = no switch going on */

static int gen_holds(uint32_t gen)
{
    return gen == GEN_MOTION ? motion_holds() : gen == GEN_FSR3 ? fsr3_holds() : 0;
}

/* Which generator's passes run this frame (GEN_MIX: none); *made: they make its added frames (else the mix is shown).
 * In this order:
 *   wanted   the setting `generator` (live: show() copies the settings each frame). FSR3 runs with 10-bit frames too
 *            (core/fsr3.c). When FSR3 cannot run here: MOTION
 *   memory   one generator holds work memory at a time (struct ng_shared motion_*: the stub gives it back at the stop).
 *            When another is wanted, or what the holder holds does not fit this frame (two added frames asked), the
 *            holder's snapshots stop (motion_end), the mix is shown until the render thread's last snapshot ran
 *            (MOTION_DRAIN flips) and the GPU finished the holder's last passes; then its memory goes back and the
 *            wanted one starts
 *   asked    only the wanted one; MOTION also when FSR3 found right now that it cannot run */
static uint32_t gen_pick(const uint32_t *blocks, uint32_t added, uint32_t index, uint32_t sent, uint32_t finished, int *made)
{
    const int idle = sent == finished;
    const int32_t setting = NG_SW(&cfg, generator);
    if (setting != 1)
        fsr3_unchosen();
    /* FSR3 runs with 10-bit buffers (ps5-mvfg's hardware path, core/fsr3.c) */
    const uint32_t want = setting == 1 && !fsr3_fallback() ? GEN_FSR3 : GEN_MOTION;
    *made = 0;
    uint32_t holder = GEN_MIX;
    for (uint32_t gen = GEN_MOTION; gen <= GEN_FSR3; gen++)
        holder = gen_holds(gen) ? gen : holder;
    const int fits = holder == GEN_FSR3 ? fsr3_fits(added) : 1;
    if (holder != GEN_MIX && (holder != want || !fits)) {
        if (!gen_drain)
            gen_drain = motion_end() ? 1 : MOTION_DRAIN + 1; /* no snapshot was on: none can be left to run */
        else if (gen_drain <= MOTION_DRAIN)
            gen_drain++;
        if (gen_drain <= MOTION_DRAIN || (int32_t)(finished - gen_last[holder]) < 0)
            return GEN_MIX;
        if (holder == GEN_MOTION)
            motion_drop();
        else
            fsr3_drop();
    }
    gen_drain = 0;
    if (want == GEN_FSR3 && fsr3_ready(blocks, added, index, idle))
        return *made = 1, GEN_FSR3;
    const int motion = want == GEN_MOTION || (want == GEN_FSR3 && fsr3_fallback());
    if (motion && motion_ready(blocks, added, index, idle))
        return *made = 1, GEN_MOTION;
    return GEN_MIX;
}

/* the passes gen_pick planned. 0, or fail() was called */
static int gen_emit(struct cb_head *cb, uint32_t gen)
{
    return gen == GEN_MOTION ? motion_emit(cb) : gen == GEN_FSR3 ? fsr3_emit(cb) : 0;
}

/* --- ps5-mvfg's time grid: his frame limit at the flip (m3b3/loop_label_inline.inc flip_hook, period_for) ---
 * Each frame of the game may go one period after the place the frame before had on the grid: (added + 1) display
 * frames, each flip held show_hold of them, so with time to spare the game's frame goes out when the flips before it are
 * about shown, not when the flip queue is full. Never shorter than the frame the game is timed for (his game_vblanks):
 * 30 FPS while the game's frame step is the one it ships with, no floor once NG lifted it (the game then measures its
 * own frame time). A frame that comes late keeps its place on the grid while it is less than half a period late (his
 * build 13: the average stays the mode's while the game has time to spare); a later one starts a new grid. The hold on
 * the flip queue below stays as it is, behind the grid, so a game the GPU holds back is never held more than before.
 * The period is the display frame as the fit below measured it, not a rate the screen is known to run at: a grid 0.1 %
 * slower than the display lets the flip queue run empty every few seconds (a frame shown twice), one 0.1 % faster
 * fills it back up to the hold's limit */
static uint64_t grid_last; /* the place on the grid of the last frame of the game; 0 = none: a new grid */

/* ps5-mvfg's refresh_known: a screen refreshes at one of a few rates, and a reading more than 1.5 % from all of them is
 * not believed. Here the nearest of them in millihertz; 0 = none is near enough */
static uint64_t refresh_known(uint64_t vblank)
{
    static const uint32_t known[] = { 59940, 60000, 119880, 120000, 50000, 100000 };
    const uint64_t mhz = vblank ? g->tsc_hz * 1000u / vblank : 0;
    uint64_t best = 0, best_off = 0;
    for (uint32_t i = 0; i < sizeof known / sizeof known[0]; i++) {
        const uint64_t off = mhz > known[i] ? mhz - known[i] : known[i] - mhz;
        if (off * 1000u < known[i] * 15u && (!best || off < best_off))
            best = known[i], best_off = off;
    }
    return best;
}

/* The display frame for the grid: ps5-mvfg's fit_vblank (a least-squares line through vblank times, each numbered by
 * its vblank: the gap before it counted in display frames, rounded; a second pass counts again in the first pass's
 * answer), his refresh_known on the first answer and his refresh_track after it (every 20 s; a reading more than 1 %
 * from the one in use, or more than 0.2 % from the screen's known rate, is not used; a good one moves it a quarter of
 * the way). Where he waits for 240 vblanks on a thread of his own, NG has only the game's flip thread, which must not
 * wait that long: its times are those of the flips the system showed, from the flip status read at the game's frames
 * (count [0], the time the last flip went up [2]) from the measure at the start on, so the first fit is in when the
 * stage starts. A flip goes up at a vblank, so these times lie on the display's frames without a wake-up's delay, and
 * FIT_N of them (two or more display frames apart) fix the frame far closer than his 240 waits: a set with a time more
 * than 1/32 of a display frame off the line is no display's and is not used, nor is a time that is not the processor's
 * clock (later than now, or more than a second old). His first pass counts in the shortest gap, one vblank between his
 * waits; NG's gaps are a flip of the game's or more, so it counts in the display frame measured at the start
 * (frame_time_measure); a set waits for that. The grid waits for the first fit: until then, and with no fit at all, the
 * hold on the flip queue alone, as before.
 * A screen with VRR (g->grid_vrr: the VRR rule took 119.88 Hz at the measure, common/ng_launch.h ng_display_vrr) has no
 * fixed raster to fit: it shows a flip as soon as the flip before has been up one frame of its top rate, so with the
 * game slower than the mode the gaps between flips are of any length (a PS5 Pro, the game at about 32 FPS and two added
 * frames: about 10.5 ms on average), no screen's known rate, and no fit is ever taken (fits 0, not_used rising). There
 * the grid runs on the frame the core runs on, 119.88 Hz, from the measure on, with no fit: the mode's rate, which is
 * the screen's top rate (ps5-mvfg's driver likewise takes 119.88 Hz there once flips show it, driver/ps5vk_wsi.c
 * 133r57e). Its period follows the game's own frame time (grid_follow) */
#define FIT_N 48u
/* A screen with VRR the rule at the display measure did not see (a PS5 Pro, 2026-12-12: 3 starts of 4, both waits of
 * the measure 120 Hz frames; testers' beta7 reports with VRR on and grid_vrr 0), seen by its flips. What tells the two
 * kinds of screen apart is a flip that follows another flip of the same command buffer (a frame's second added frame,
 * the game's own frame after its added frames): the GPU hands a frame's flips over together, so such a flip finds the
 * one before it just up. An output at a fixed rate shows it at a vblank, always, so the times of two such flips are a
 * whole number of display frames apart within microseconds. A screen with VRR shows it one frame of its top rate
 * after the flip before, which went up when the GPU was done, at any time: with the game slower than the mode two
 * such times are any time apart (but for a game whose frames hold a whole number of display frames to 1/32 of one:
 * its screen is not seen while they do).
 * A frame's first flip tells nothing and is not looked at. Where the flip queue has run empty an output at a fixed
 * rate puts it up at once, between two vblanks (a register probe on a PS5 Pro, 2026-12-13; tests/host sim_idle_now),
 * as a screen with VRR does: with the game slower than the mode that is every frame's first flip, and with the GPU
 * far behind the game's flip call it is the flip each read finds on screen. The rule before this one looked at every
 * time read, and took the host's fixed 120 Hz for a screen with VRR so (the review of 2026-12-19: the GPU 36 ms
 * behind at 25 FPS; and Frame Generation Off, where a frame's only flip is such a one).
 * So, at a frame of the game, the flip on screen is looked at when the VRR_BACK frames before all put their added
 * frames and the game's own into one command buffer (full_run: no flip on screen or waiting is of another kind of
 * frame), no more than VRR_BACK flips wait, and the flip is the game's own frame (the last of its command buffer)
 * or an added frame whose buffer was no frame's first flip in that time (first_at). Its time and the time of the one
 * looked at before it, no more than VRR_BACK display frames earlier, are a pair: off when the two are more than 1/32
 * of a display frame from a whole number of display frames apart (counted at 119.88 Hz, at 120 Hz and in the grid's
 * fit: the nearest). VRR_PAIRS pairs are a set, a set with VRR_OFF_PAIRS of them off counts, and VRR_FITS such sets
 * in a row are a screen with VRR from then on, for this game's life (vrr_seen).
 * What is counted is of one screen and one stretch of play (the second review of 2026-12-19: sets counted with
 * vrr_pace 0 were acted on at the first pair after it was 1, on whatever screen was there by then). Pairs are
 * counted only while vrr_pace is on and the start runs a 120 Hz mode the system granted on a 120 Hz frame (what the
 * rule asks too), and what was counted is dropped when that ends; a pair that comes more than VRR_STALE_S after
 * the pair before starts the count anew (Frame Generation Off between, a long menu); and only frames whose flips
 * wait for a vblank on an output at a fixed rate count as full (the game's flip mode NG_FLIP_MODE_VSYNC, as for the
 * flip check: in another mode such an output shows a flip at any time too).
 * With the game as fast as the mode the flips of a screen with VRR are a display frame apart too: nothing is seen
 * then, and nothing needs to be (the flips are even as they are). What was looked at is told (status.txt vrr_pace=
 * looked=) */
#define VRR_FITS 4u
#define VRR_PAIRS 48u
#define VRR_OFF_PAIRS (VRR_PAIRS / 4u)
#define VRR_BACK 8u
#define VRR_STALE_S 2u
static uint32_t off_line, vrr_seen;
static uint32_t vrr_pairs, vrr_off;    /* the set in hand: its pairs, and those of them that are off */
static uint64_t vrr_at, vrr_count;     /* the last flip looked at: its time (0 = none to pair with); the last flip count read */
static uint64_t vrr_pair_at;           /* the last pair counted: its later flip's time */
static uint32_t vrr_all, vrr_all_off, vrr_first; /* for status.txt: every pair, those off, the first flips not looked at */
static int flips_full;       /* the game's frame before put its added frames and its own into one command buffer */
static uint32_t full_run;    /* ... and so many frames in a row up to it did */
static uint32_t frame_no;    /* the game's flips of its display, counted */
static uint32_t first_at[4]; /* by NG's buffer: the frame (frame_no) it last was a frame's first flip */
static uint64_t fit_t[FIT_N + 1];
static uint32_t fit_n;              /* times in fit_t after fit_t[0]; fit_t[0] 0 = none yet */
static uint64_t fit_count, fit_next; /* the flip count of the last time taken; when the next fit may start (ticks) */
static uint64_t grid_vblank;        /* the display frame the fit found (VRR: the core's); 0 = no fit yet: no grid */

static void display_anew(void);

uint32_t show_vrr(uint32_t by_rule)
{
    const int32_t set = NG_SW(&cfg, vrr_pace);
    /* as the rule: only a 120 Hz mode the system granted (common/ng_launch.h ng_display_vrr) */
    const int granted = launch && ng_mode_asks_120hz(mode_run()) && ng_launch_120hz(launch) == 1;
    const uint32_t why = by_rule ? NG_VRR_START
                         : set == 2 && granted ? NG_VRR_SET
                         : set && vrr_seen && granted ? NG_VRR_LIVE : NG_VRR_NO;
    pace_vrr(why);
    return why != NG_VRR_NO;
}

/* the line's slope through fit_t[0..n] in display frames of `unit`, rounded to a tick; *off = the farthest time from it */
static uint64_t fit_slope(uint32_t n, uint64_t unit, uint64_t *off)
{
    __int128 sx = 0, sy = 0, sxx = 0, sxy = 0;
    uint64_t x = 0;
    for (uint32_t i = 1; i <= n; i++) {
        x += (fit_t[i] - fit_t[i - 1] + unit / 2) / unit;
        const uint64_t y = fit_t[i] - fit_t[0];
        sx += x, sy += y, sxx += (__int128)x * x, sxy += (__int128)x * y;
    }
    const __int128 den = (__int128)n * sxx - sx * sx, num = (__int128)n * sxy - sx * sy;
    if (den <= 0 || num <= 0 || den > (__int128)INT64_MAX || num > (__int128)INT64_MAX)
        return 0;
    const uint64_t slope = ((uint64_t)num + (uint64_t)den / 2) / (uint64_t)den;
    const int64_t at0 = ((int64_t)sy - (int64_t)slope * (int64_t)sx) / (int64_t)n; /* the line at x = 0 */
    uint64_t far = 0;
    x = 0;
    for (uint32_t i = 1; i <= n; i++) {
        x += (fit_t[i] - fit_t[i - 1] + unit / 2) / unit;
        const int64_t d = (int64_t)(fit_t[i] - fit_t[0]) - at0 - (int64_t)(slope * x);
        const uint64_t a = (uint64_t)(d < 0 ? -d : d);
        far = a > far ? a : far;
    }
    *off = far;
    return slope;
}

/* 1 = the flip on screen followed another flip of its own command buffer (above) */
static int flip_later(void)
{
    const uint32_t on = (uint32_t)g->flip_status[7], waiting = (uint32_t)(g->flip_status[6] >> 32);
    if (waiting > VRR_BACK)
        return 0;
    if (on < launch->first_index)
        return 1; /* the game's own frame */
    return on - launch->first_index < 4 && frame_no - first_at[on - launch->first_index] >= VRR_BACK;
}

/* how far `gap` is from a whole number of `frame`s */
static uint64_t frames_off(uint64_t gap, uint64_t frame)
{
    const uint64_t rest = frame ? gap % frame : 0;
    return rest < frame - rest ? rest : frame - rest;
}

/* at a frame of the game that adds frames, with the flip status just read (before `now`): the look for a screen with
 * VRR (above) */
static void vrr_look(uint64_t now)
{
    if (vrr_seen || g->grid_vrr || !g->tsc_hz)
        return;
    if (!NG_SW(&cfg, vrr_pace) || !ng_mode_asks_120hz(mode_run()) || ng_launch_120hz(launch) != 1 ||
        ng_display_120hz(g->vblank_ticks, g->tsc_hz) != 1) { /* nothing is counted here, and nothing counted is kept */
        if (off_line || vrr_pairs)
            pace_looked(vrr_all, vrr_all_off, 0, vrr_first);
        off_line = 0, vrr_pairs = 0, vrr_off = 0, vrr_at = 0;
        return;
    }
    if (full_run < VRR_BACK) { /* a flip of another kind of frame may be on screen: nothing is looked at, or paired with */
        vrr_at = 0;
        return;
    }
    const uint64_t count = g->flip_status[0], at = g->flip_status[2], last = vrr_at;
    if (g->flip_status_rc != 0 || count == vrr_count || !ng_flip_time_ok(at, now, g->tsc_hz))
        return;
    vrr_count = count;
    if (!flip_later()) {
        pace_looked(vrr_all, vrr_all_off, off_line, ++vrr_first);
        return;
    }
    vrr_at = at;
    const uint64_t frame = ng_vblank_119hz(g->tsc_hz);
    if (!last || at <= last || at - last > VRR_BACK * frame)
        return;
    if (vrr_pair_at && at - vrr_pair_at > VRR_STALE_S * g->tsc_hz)
        off_line = 0, vrr_pairs = 0, vrr_off = 0; /* what was counted is of another stretch of play */
    vrr_pair_at = at;
    uint64_t off = frames_off(at - last, frame);
    const uint64_t off_120 = frames_off(at - last, g->tsc_hz / 120u);
    const uint64_t off_fit = grid_vblank ? frames_off(at - last, grid_vblank) : off;
    off = off_120 < off ? off_120 : off;
    off = off_fit < off ? off_fit : off;
    const uint32_t is_off = off > frame / 32;
    vrr_pairs++, vrr_off += is_off, vrr_all++, vrr_all_off += is_off;
    if (vrr_pairs == VRR_PAIRS) {
        off_line = vrr_off >= VRR_OFF_PAIRS ? off_line + 1 : 0;
        vrr_pairs = 0, vrr_off = 0;
    }
    pace_looked(vrr_all, vrr_all_off, off_line, vrr_first);
    if (off_line >= VRR_FITS) {
        vrr_seen = 1;
        g->grid_vrr = show_vrr(0);
        display_anew(); /* the grid on a screen with VRR: its display frame anew, as at a Frame Rates change */
    }
}

/* the flip status as read at a frame of the game, just before `now`: one more time for the fit, and a fit when FIT_N are
 * in and the display frame is measured */
static void grid_measure(uint64_t now)
{
    if (g->grid_vrr) { /* a screen with VRR: no raster to fit, the core's 119.88 Hz (above) */
        grid_vblank = g->vblank_ticks, g->grid_vblank = grid_vblank;
        return;
    }
    const uint64_t count = g->flip_status[0], at = g->flip_status[2], unit = grid_vblank ? grid_vblank : g->vblank_ticks;
    if (g->flip_status_rc != 0 || count == fit_count || now < fit_next)
        return;
    fit_count = count;
    if (!ng_flip_time_ok(at, now, g->tsc_hz)) { /* not a time of the processor's clock */
        fit_n = 0, fit_t[0] = 0, g->grid_fit_breaks++;
        return;
    }
    if (!fit_t[0]) {
        fit_t[0] = at;
        return;
    }
    /* no flip of a screen under 2.5 ms (his floor); after a gap of more than 16 display frames (a quarter of a second
     * before the display is measured: a pause, a hitch) the set starts again */
    const uint64_t last = fit_t[fit_n], most = unit ? unit * 16 : g->tsc_hz / 4;
    if (at <= last || at - last < g->tsc_hz / 400 || at - last > most) {
        fit_n = 0, fit_t[0] = at;
        return;
    }
    if (fit_n == FIT_N) /* full while the display frame is not measured yet: the oldest goes */
        for (uint32_t i = 0; i < FIT_N; i++)
            fit_t[i] = fit_t[i + 1];
    else
        fit_n++;
    fit_t[fit_n] = at;
    if (fit_n < FIT_N || !unit)
        return;
    uint64_t off = 0, off2 = 0;
    const uint64_t p1 = fit_slope(FIT_N, unit, &off), p2 = p1 > unit / 2 ? fit_slope(FIT_N, p1, &off2) : 0;
    fit_n = 0, fit_t[0] = 0, fit_count = 0;
    const uint64_t known = refresh_known(p2), mhz = p2 ? g->tsc_hz * 1000u / p2 : 0;
    if (!p2 || off2 > p2 / 32 || !known) { /* on no line (a screen with VRR is seen by vrr_look, not here) */
        g->grid_fit_refused++;
        return;
    }
    if (grid_vblank) {
        const uint64_t cur = grid_vblank, khz = refresh_known(cur);
        if (p2 > cur + cur / 100 || p2 + cur / 100 < cur || (khz && (mhz * 1000u < khz * 998u || mhz * 1000u > khz * 1002u))) {
            g->grid_fit_refused++;
            fit_next = now + g->tsc_hz * 20u;
            return;
        }
        grid_vblank = (cur * 3 + p2) / 4; /* a quarter of the way: steady against one noisy reading */
    } else {
        grid_vblank = p2;
    }
    g->grid_vblank = grid_vblank;
    g->grid_fits++;
    fit_next = now + g->tsc_hz * 20u;
}

/* the mode's frame time in ticks for `flips` flips of a frame (its added frames and the game's own): his period_for */
static uint64_t grid_base(uint32_t flips)
{
    const uint64_t mhz = g->tsc_hz * 1000u / grid_vblank;
    /* the frame the game is timed for (his game_fps_read): its frame step as the game ships it is 1/30 s */
    const uint32_t fps = g->step_at && *(const volatile uint32_t *)(uintptr_t)g->step_at == g->step_stock ? 30u : 0u;
    /* his game_vblanks: the display frames one frame of the game needs, with a 2 % margin (40 FPS at 119.88 Hz: 3) */
    const uint64_t need = fps && mhz > 20u * fps ? (mhz / fps - 20u + 999u) / 1000u : 0;
    uint64_t vblanks = (uint64_t)flips * show_hold;
    if (need > vblanks)
        vblanks = need;
    g->grid_floor_fps = fps;
    return grid_vblank * vblanks;
}

/* --- the period on a screen with VRR: ps5-mvfg's even pacing (m3b3/loop_label_inline.inc vrr_ivl_ticks) ---
 * Such a screen shows a flip when it comes, so the time between the game's frames on the grid is what it shows. His
 * present thread spreads the frames of a block over the game's own frame interval, measured (the time from one of the
 * game's flip calls to the next, smoothed by 1/8; a time under half the mode's frame time or over three of them is no
 * sample) and held between the mode's frame time and three of them; each block's first flip goes on a grid of that
 * interval. Up to 1.0.0-beta7 NG had no thread of its own, and its flips went to the system together in the game's
 * flip, so the screen showed a frame's flips one frame of its top rate apart and held the last until the next
 * frame's (core/pace.c spreads them now): what the grid keeps even is the frame of the game itself. So on such a screen the grid's period is his interval: with the game at 30 FPS
 * in 40 to 120 every frame of the game is about 33.4 ms on the grid, not 25.0 ms (the mode's) with every frame late and
 * the grid started anew at about every other one (a PS5 Pro with VRR on, one start, whose waits were both 120 Hz
 * frames, so no rule here knew the screen: 1834 new grids, 1985 late frames kept, 7 waits), which shows each frame's
 * last flip for as long as the game happened to take. His grid holds only his present thread, never the game; NG's holds the game's flip, so the grid's own wait at the frame before is taken out
 * of the time between two flip calls, or the interval would follow the grid instead of the game. And where he smooths
 * the interval by 1/8 either way, its mean, NG's grid takes the game's slower frames: it moves 1/8 of the way toward a
 * longer frame and 1/64 toward a shorter one, so it lies near the longest of the game's usual frames and nearly every
 * frame waits for its place. A period at the mean lets every frame over it come late, and the grid keeps a late
 * frame's place (grid_hold), so the frame after it goes sooner: the game's own spread reaches the screen as it was
 * (host grid, the game at 30.0 to 33.0 ms: its frames shown 30.0 to 33.0 ms apart with a period at the mean, as with
 * no grid at all). A frame longer than the time so far by more than a sixteenth of it (a hitch, a stall while the
 * game streams) counts as one a sixteenth longer: the time follows the game's usual frames, not its rare long ones
 * (host grid, the game at 32 ms with one frame of 45 ms in 20: a period of 32.8 ms, where an eighth of each hitch held
 * every frame to 35.8 ms, 27.8 FPS where the game made 30.6), and a game that goes slower for good is followed within
 * about two seconds (it moves at most 1/128 a frame: from 30 to 40 ms in about 40 frames). A frame of the game's in between that went without the grid (no sample of the two: the count
 * of the game's flip calls, follow_calls) and a stage that starts or comes back (grid_follow_drop) give no sample. On
 * every other screen the period is the mode's, as before */
static uint64_t grid_game;                 /* the game's own frame time, its slower frames; 0 = none yet */
static uint64_t follow_entry, follow_held; /* the last frame on the grid: its entry into the flip, the grid's wait */
static uint32_t follow_calls, follow_at;   /* the game's flip calls on its display (show); their count at that frame */
static void grid_follow(uint64_t entry, uint64_t base)
{
    if (follow_entry && follow_calls == follow_at + 1 && entry > follow_entry + follow_held) {
        const uint64_t d = entry - follow_entry - follow_held;
        if (d >= base / 2 && d <= base * 3) {
            const uint64_t up = d > grid_game ? d - grid_game : 0, most = grid_game / 16; /* a hitch counts as most */
            grid_game = !grid_game ? d
                        : !up      ? grid_game - (grid_game - d) / 64
                                   : grid_game + (up < most ? up : most) / 8;
        }
        g->grid_game = grid_game;
    }
    follow_entry = entry, follow_at = follow_calls, follow_held = 0;
}
static void grid_follow_drop(void)
{
    follow_entry = 0;
}

/* the grid's period in ticks for `flips` flips of a frame: the mode's frame time, and on a screen with VRR the game's
 * own frame time where that is longer, at most three of the mode's (his vrr_ivl_ticks) */
static uint64_t grid_period(uint32_t flips)
{
    const uint64_t base = grid_base(flips);
    uint64_t period = base;
    if (g->grid_vrr && grid_game > base)
        period = grid_game < base * 3 ? grid_game : base * 3;
    g->grid_period = period;
    return period;
}

/* the wait until `due` (his wait: a sleep while more than 1.5 ms is left, less 1 ms, then the processor's pause) */
static void grid_wait(uint64_t now, uint64_t due)
{
    for (uint64_t t = now; t < due; t = ticks()) {
        const uint64_t left_us = (due - t) * 1000000u / g->tsc_hz;
        if (left_us > 1500 && g->fn_usleep)
            ((usleep_fn)g->fn_usleep)((uint32_t)(left_us - 1000));
        else
            __asm__ volatile("pause");
    }
    g->grid_wait_ticks += ticks() - now;
}

/* the frame of the game waits for its place on the grid. A grid that starts (the stage's first frame, or the first
 * after the fit, while the hold on the flip queue alone may have let flips pile up to its limit) begins once the flips
 * waiting over those the game itself kept waiting before frame generation (queue_base) have gone up: a grid of the
 * display's own frame keeps the flip queue as long as it was when the grid started, so a pile from before would stay.
 * Returns 1 = the frame came early on a grid that runs and waited for its place (the game had time to spare) */
static int grid_hold(uint64_t handle, uint64_t period)
{
    const uint64_t now = ticks();
    if (!grid_last) {
        const uint32_t waiting = flip_status(handle);
        grid_last = now;
        if (waiting > g->queue_base) {
            grid_last = now + (uint64_t)(waiting - g->queue_base) * show_hold * grid_vblank;
            grid_wait(now, grid_last);
            g->grid_drains++;
        }
        return 0;
    }
    const uint64_t due = grid_last + period;
    if (now < due) {
        grid_wait(now, due);
        g->grid_waits++;
        grid_last = due;
        return 1;
    }
    if (now - due < period / 2) {
        grid_last = due; /* late, but less than half a period: its place stays, the next frame may come sooner */
        g->grid_late++;
    } else {
        grid_last = now;
        g->grid_anchors++;
    }
    return 0;
}

/* --- the flip queue's pile back to queue_base while the grid runs ---
 * A grid of the display's own frame keeps the queue as long as it is. When a flip misses its vblank (its frame not done
 * on the GPU in time, as in a heavy cutscene or the mod shop), the display shows the flip before once more and the grid
 * keeps its place, so from then on one flip more waits at every frame: a refresh more delay for as long as the grid
 * runs. The hold on the flip queue (`queue`) acts only above queue_base + queue, so nothing took that pile back; only a
 * grid that starts anew drains it (grid_hold, after a pause of the stage). ps5-mvfg's way out of such a pile, his
 * queued-pair drop (m3b3/loop_label_inline.inc present_now), shows one frame of the game without its added frames:
 * a skip the eye sees. NG drains it as a grid that starts does: the frame waits for the flips over queue_base to go up
 * before it is released, and the grid's place moves on by the same time. The display goes on showing the flips that
 * wait, each for its own display frames, so no frame is shown twice or left out; what changes is the time from this
 * frame of the game to the next, one display frame longer (show_hold of them for each flip over queue_base), and a game
 * that times its own frames moves that much further in it, once. So the drain waits for a moment where that cannot be
 * seen: a camera cut or a frame without new motion (core/scene.c scene_unseen); a pile with neither for DRAIN_LATE_S is
 * drained all the same. Only for a pile that lasted: DRAIN_RUN frames in a row, each on its place on the grid with time
 * to spare (grid_hold) and with NG's frame before done on the GPU (so the flips that wait are the display's, not flips
 * still waiting for the GPU), and at most one drain each DRAIN_GAP_S. Not on a screen with VRR: its flips lie on no
 * raster, so a count of flips waiting is no count of display frames */
#define DRAIN_RUN 32u
#define DRAIN_LATE_S 10u
#define DRAIN_GAP_S 10u
static uint32_t pile_run;              /* frames in a row with a pile over queue_base, as above */
static uint64_t pile_since, drain_last; /* the first of them; the last drain (ticks; 0 = none yet) */

/* --- a flip's time to spare in 30 to 60: measured always, drained with pace_grid 2 only ---
 * The system's flip status holds for the last flip shown when the GPU handed it to the display and when it went up
 * (words 4 and 2; a 40 to 120 status has a flip up 9 microseconds after word 4, which no time of the CPU's submit can
 * be). Between the two the finished frame did nothing but wait for the screen. Taken for a frame's first flip, its
 * added frame (the game's own is handed over with it and goes up one flip later, so its wait less one flip's time is
 * the same).
 * What the consoles show (the review of d3b7397, 2026-12-19: every 30 to 60 status file here, 20 sessions on base
 * PS5s and PS5 Pros, 1.0.0-beta4 to 1.0.0-beta7-test3, all at 60 Hz): that wait is 22.8 to 31.1 ms, a whole flip's
 * time (16.7 ms) and a part of the next, in every one, with a pile of flips over queue_base or without. queue_drain
 * does not take it: nothing is over queue_base, and its gpu_done is read at the flip's entry, before the grid's
 * wait, so it reads "not done" for a frame the GPU ends during that wait (0 drains in up to 358,747 frames).
 * That flip's time is 16.7 ms between the controller and the screen, and it is also what covers a late frame. With it
 * a frame that the GPU hands over up to that much later still makes its vblank and nobody sees it. Without it such a
 * frame finds the flip queue empty, and by the console's flip queue as the host has it (tests/host sim_idle_now: a
 * flip into an empty queue goes up at once and the next covers it at the next vblank) its added frame is lost: the
 * game's frame before stays up two flips' times, once, every time. So with the default, pace_grid 1, nothing is
 * drained; the wait is measured and told (status.txt first_flip_wait_ms=) for the reports to show how late the
 * game's frames come on the consoles. pace_grid 2 drains it: less delay, less cover, for a tester to set and tell.
 * The drain, with pace_grid 2. The evidence is SPARE_RUN frames of the game in a row, each in motion and each at a
 * flip of its own, whose first flip waited a whole flip's time and a margin more: a frame of a menu or a still
 * picture is light on the GPU and says nothing of the game's, so it neither counts nor ends the run, and a frame
 * with less ends it. Then NG drains one flip's time as queue_drain does (the frame waits once and the grid moves on
 * with it, so the game and Anti-Lag's read of the controller come that much later for good): DRAIN_GAP_S after any
 * drain, at a frame nobody sees (a camera cut, a still frame), or once DRAIN_LATE_S passed with none since the run
 * was full and that gap was over. One at a time: it ends where the first flip waits less than a flip's time and
 * the margin, and by what was measured never less than the margin.
 * The setting `queue` says how much stays: 2, the default, half a flip's time as the margin; 1 a quarter; 3 and 4 keep
 * one and two whole flips more, so they change next to nothing. A frame with first_twice's copy has one flip more and
 * starts the run anew.
 * A drain whose flip's time was needed after all can show as the pile back where it was. That within SPARE_WATCH_S
 * doubles the time to the next such drain, up to SPARE_GAP_MOST times DRAIN_GAP_S; a drain that held halves it
 * again (a hitch of the game's in that time reads the same: the count is of both). Nothing is measured or drained
 * outside 30 to 60 at a fixed rate (a slot is a flip's time: one display frame at 60 Hz, two at 120 Hz) */
#define SPARE_RUN 64u
#define SPARE_WATCH_S 60u
#define SPARE_GAP_MOST 64u
static uint32_t spare_run;     /* frames of the game in motion in a row, each at a flip of its own, with a flip's time to spare */
static uint64_t spare_since;   /* when they became SPARE_RUN */
static uint64_t spare_seen;    /* the flips shown at the last look that was judged */
static uint32_t spare_twice;   /* first_twice's count at the run's start */
static uint32_t spare_gap = 1; /* DRAIN_GAP_S times this before the next such drain */
static uint32_t spare_level;   /* the flips that waited at the last such drain, before it; 0 = none is watched */
static uint64_t spare_until;   /* the end of that watch */

/* the ticks the first flip of the last frame shown waited for the screen; ~0 = not known */
static uint64_t spare_wait(uint64_t now, uint64_t slot)
{
    const uint64_t shown = g->flip_status[2], handed = g->flip_status[4];
    if (g->flip_status_rc != 0 || !handed || handed > shown || !ng_flip_time_ok(shown, now, g->tsc_hz))
        return ~0ull;
    uint64_t wait = shown - handed;
    if ((uint32_t)g->flip_status[7] < launch->first_index) { /* the game's own frame: the flip after its added frame */
        if (wait < slot)
            return ~0ull;
        wait -= slot;
    }
    return wait <= slot * 8 ? wait : ~0ull;
}

/* at the frame's release where queue_drain has nothing to take, with the flip status just read. Returns the flips
 * waiting after a drain, else `waiting` */
static uint32_t spare_drain(uint64_t handle, uint32_t waiting, int placed)
{
    const uint64_t now = ticks(), slot = (uint64_t)show_hold * grid_vblank;
    if (spare_level) { /* the last drain is watched */
        if (now >= spare_until) {
            spare_level = 0, spare_gap = spare_gap > 1 ? spare_gap / 2 : 1;
        } else if (waiting >= spare_level) {
            spare_level = 0, spare_gap = spare_gap < SPARE_GAP_MOST ? spare_gap * 2 : SPARE_GAP_MOST;
            g->spare_back += g->spare_back < 255;
        }
    }
    if (show_mode != 0 || g->added_per_frame != 1 || g->grid_vrr || !slot || !g->tsc_hz) {
        spare_run = 0;
        g->spare_wait_us = 0xffffffffu; /* not measured here: the last 30 to 60 number is not this mode's */
        return waiting;
    }
    const int unseen = scene_unseen();
    if (g->flip_status_rc != 0 || g->flip_status[0] != spare_seen) { /* a flip went up since the last look */
        spare_seen = g->flip_status[0];
        const uint32_t q = (uint32_t)NG_SW(&cfg, queue);
        const uint64_t wait = spare_wait(now, slot), need = slot * (q > 2 ? q - 1 : 1) + slot / (q < 2 ? 4 : 2);
        g->spare_wait_us = wait == ~0ull ? 0xffffffffu : (uint32_t)(wait * 1000000u / g->tsc_hz);
        if (!unseen) { /* a frame of the game in motion: evidence */
            if (wait == ~0ull || wait < need || g->first_twice != spare_twice)
                spare_twice = g->first_twice, spare_run = 0;
            else if (spare_run < SPARE_RUN && ++spare_run == SPARE_RUN)
                spare_since = now;
        }
    }
    /* the gap after the drain before; then a frame nobody sees, or DRAIN_LATE_S without one since the run was full
     * and the gap was over (before, since the run was full alone: a drain whose gap ran out later went at once, in
     * plain sight). Never on a flip status that was not read at this frame */
    const uint64_t free_at = drain_last ? drain_last + (uint64_t)DRAIN_GAP_S * spare_gap * g->tsc_hz : 0;
    const uint64_t from = spare_since > free_at ? spare_since : free_at;
    if (NG_SW(&cfg, pace_grid) != 2 || !placed || g->flip_status_rc != 0 || spare_run < SPARE_RUN || now < free_at ||
        (!unseen && now - from < (uint64_t)DRAIN_LATE_S * g->tsc_hz))
        return waiting;
    grid_wait(now, now + slot);
    grid_last += slot;
    drain_last = ticks(), spare_run = 0;
    spare_level = waiting, spare_until = drain_last + (uint64_t)SPARE_WATCH_S * g->tsc_hz;
    g->spare_drains++;
    g->spare_drains_late += !unseen && g->spare_drains_late < 255;
    return flip_status(handle);
}

/* at the frame's release, after its place on the grid (`placed`: grid_hold's answer), with `waiting` flips waiting and
 * `gpu_done` 1 when NG's frame before is done on the GPU. Returns the flips waiting after a drain, else `waiting` */
static uint32_t queue_drain(uint64_t handle, uint32_t waiting, int placed, int gpu_done)
{
    if (!placed || !gpu_done || g->grid_vrr || waiting <= g->queue_base) {
        pile_run = 0;
        return spare_drain(handle, waiting, placed); /* 30 to 60: the first flip's wait (drained with pace_grid 2) */
    }
    const uint64_t now = ticks();
    if (!pile_run++)
        pile_since = now;
    const int unseen = scene_unseen(), late = now - pile_since >= (uint64_t)DRAIN_LATE_S * g->tsc_hz;
    if (pile_run < DRAIN_RUN || (drain_last && now - drain_last < (uint64_t)DRAIN_GAP_S * g->tsc_hz) || (!unseen && !late))
        return waiting;
    const uint64_t more = (uint64_t)(waiting - g->queue_base) * show_hold * grid_vblank;
    grid_wait(now, now + more);
    grid_last += more;
    drain_last = ticks(), pile_run = 0;
    g->queue_drains++;
    g->queue_drains_late += (uint32_t)!unseen;
    return flip_status(handle);
}

static void queue_drain_drop(void) /* a grid that starts anew drains the pile itself (grid_hold) */
{
    pile_run = 0;
    spare_run = 0, spare_level = 0, spare_seen = 0; /* spare_gap stays: what the game's life has shown */
}

/* The flip rate the shown flips had, from the flip status at each frame's release: the flips shown since the release
 * before and the time from the last of those then to the last now. No flip goes up sooner after the one before than the
 * rate lets, and a flip that waited for the GPU or for the game goes up later, so the fewest display frames a flip over
 * LOOK_FRAMES frames is the rate's (+ 1): one frame whose flips went up back to back is enough. A rate other than NG's is
 * one the game (or the system) set: rate_again 1 puts NG's back at every frame, 2, the default, at the next frame
 * after such a measure (rate_repair). A flip late for the GPU or the game only reads slower, never faster. A stage that
 * starts or comes back starts a new measure, and rate_found is -1 again until it has one. `want` is NG's rate: the
 * stage's (show_hold - 1), Unlocked's 0, or the one held for Frame Generation Off (off_flip) */
#define LOOK_FRAMES 16u
static uint64_t look_count, look_at, look_min;
static uint32_t look_n, look_new;
static uint32_t rate_wrong; /* the last measure found another rate than NG's (rate_repair, rate_again 2) */
static uint32_t rate_wait;  /* measures in a row that must still find another rate before rate_repair calls again */
static void rate_look(int32_t want)
{
    /* without first_twice's copies, as the counter and shown_fps count (core/counter.c): the system counts a copy it
     * covered as a flip, though it took no display frame, so with it three flips read in the time the rate gives two,
     * and 30 to 60 on a 120 Hz output found "another rate" (0 for NG's 1) at a game under about 27 FPS, with
     * rate_repair calling again for a rate nobody had changed. A copy that was shown reads slower, never faster */
    const uint64_t count = g->flip_status[0] - g->first_twice, at = g->flip_status[2], v = g->vblank_ticks;
    if (look_new)
        g->rate_found = -1, look_new = 0;
    if (look_count && v && count > look_count && at > look_at) {
        const uint64_t held = ((at - look_at) / (count - look_count) + v / 2) / v; /* display frames each */
        look_min = !look_min || held < look_min ? held : look_min;
        if (++look_n == LOOK_FRAMES) {
            const int32_t found = look_min < 2 ? 0 : (int32_t)look_min - 1;
            g->rate_found = found;
            g->rate_checked++;
            g->rate_other += found != want;
            rate_wrong = found != want;
            rate_wait = rate_wrong && rate_wait ? rate_wait - 1 : 0;
            look_n = 0, look_min = 0;
        }
    }
    look_count = g->flip_status_rc == 0 ? count : 0, look_at = at;
}

/* the measure of the flip rate leaves out what it has of its current LOOK_FRAMES (rate_found stays): the stage starts
 * or comes back (measures_restart), or a frame of the game went with nothing of NG's added (core/hdr.c hdr_hold), whose
 * flip is the game's alone at the time grid's pace and would read as a rate NG did not set */
static void rate_look_drop(void)
{
    look_count = 0, look_n = 0, look_min = 0;
}

/* a stage that starts or comes back, or a display frame taken anew (flip_check_take): a new grid and a new measure of
 * the flip rate */
static void measures_restart(void)
{
    grid_last = 0, look_new = 1, release_last = 0, copy_last = 0, copy_flips = 0, slow_last = 0;
    queue_drain_drop();
    grid_follow_drop();
    rate_wrong = 0, rate_wait = 0; /* the stage starts or comes back: NG's rate is set then (show_rate) */
    rate_look_drop();
}

/* rate_again 2, the default: NG's rate set again once, at the frame after a measure found another. The game sets
 * its own when it applies its video settings (the FGNG Graphics tab, its own Graphics page): in the dump of 01.002.001
 * the apply 0x3f73e57 writes 0xff to the interval byte 0xe7bbb08, the present 0x852232e calls the rate import 0x8f67a00
 * with interval - 1 (its 30 FPS lock, rate 1) and 0x852233b keeps it, so no second call. A measure also reads slower
 * when every flip of its 16 frames went out late (a long GPU-bound stretch); by the host grid (real stub and core) that
 * is so in 40 to 120 below about 27 FPS (rate 1, the game's own: the two cannot be told apart), in 60 to 120 at 30 FPS
 * or less, and in 30 to 60 at about 17 FPS or less. So after a call NG calls again only after NG_RATE_RETRY measures in
 * a row that still found another rate (rate_wait): one call each NG_RATE_RETRY measures at most, 3 calls in 400 frames
 * at 22 FPS in 40 to 120, not 22 (tests/host/inject_grid.h 5s, and 5t for 60 to 120 at 30 FPS); each such call sets the
 * rate NG holds already. A game's apply within such a stretch is answered after NG_RATE_RETRY + 1 measures at most. A
 * measure that finds NG's rate, or a stage that starts or comes back, ends the wait, so the game's next apply is
 * answered at the next measure. In Unlocked too (unlocked_flip), against its rate 0, and with Frame Generation Off
 * against the rate held then (off_flip) */
static void rate_repair(uint64_t handle, int32_t want)
{
    g->rate_again_rc = rate_ours(handle, want);
    g->rate_again_calls++;
    rate_wrong = 0, rate_wait = NG_RATE_RETRY;
    rate_look_drop(); /* the next measure from the flips at NG's rate */
}

/* Unlocked (mode 3), ps5-mvfg's UNLOCKED: his fps-unlock with no generated frame (gens0), so his module flips the
 * game's own frames at flip rate 0. The launch lifted the frame limit (loader/inject.c); here the game's own flips go
 * as they are, at flip rate 0 while `enabled` is 1, so the game runs as fast as it can up to the display's rate. At
 * `enabled` 0 and at the stop the game's own rate is back. While NG's rate holds, g->gpu_busy stays 1: the stub then
 * leaves the core in at the stop, and this puts the rate back first. The game's frames passed are counted in
 * show_flips: what makes the start a good one (loader/life.c).
 * The game sets its own rate again each time it applies its video settings (its 30 FPS lock, rate 1, which on an
 * output of 60 Hz holds Unlocked at 30 FPS while it lasts), so its flips are measured here as while the stage
 * shows (rate_look, against rate 0: show_rate gives Unlocked a hold of one display frame) and NG's rate is set again by
 * the setting rate_again, as in the other modes (rate_repair, with its wait in a stretch where the game is slower than
 * the display) */
static void unlocked_flip(uint64_t handle, int ours)
{
    const int on = NG_SW(&cfg, enabled) && !g->stop;
    if (ours)
        flip_status(handle); /* the loader's rates come from it */
    if (on && ours && !rate_set && rate_ours(handle, 0) == 0) {
        rate_set = 1, rate_handle = handle;
        g->gpu_busy = 1;
        measures_restart(); /* a new measure of the flip rate, from NG's */
    } else if (!on && rate_set) {
        rate_back();
        g->gpu_busy = (uint32_t)text_side_busy();
    } else if (on && ours && rate_set) {
        rate_look(0);
        if (NG_SW(&cfg, rate_again) == 1) { /* ps5-mvfg: at every frame */
            g->rate_again_rc = rate_ours(handle, 0);
            g->rate_again_calls++;
        } else if (NG_SW(&cfg, rate_again) == 2 && rate_wrong && !rate_wait) {
            rate_repair(handle, 0);
        }
    }
    if (rate_set && ours)
        g->show_flips++;
    g->off_why = on || g->stop ? NG_OFF_NOT_OFF : NG_OFF_UNLOCKED; /* no game rate to hold at Off (off_flip) */
}

/* Frame Generation Off in a mode with added frames (the setting off_lock, 1 by default): the game is held at the game
 * rate of the Frame Rates row this start runs (mode_run: 30, 40 or 60 FPS), by the flip rate alone. With no added
 * frame the game flips once a frame, so the rate is its frame rate, as the game's own 30 FPS lock is and as the stage's
 * rate times its flips a frame is while NG shows; before, Off gave the game's own rate, which on the 120 Hz output of
 * 40 to 120 lets the game run up to 60 FPS, uneven below it (45.8 FPS measured on a PS5 Pro). The rate by
 * common/ng_launch.h ng_off_rate: only on a steady output whose rate gives the game rate (120 Hz: 40 FPS rate 2, 30 FPS
 * rate 3, 60 FPS rate 1; 60 Hz: 30 FPS rate 1), not on a screen with VRR, and never above 30 FPS while the game's frame
 * step reads as the game ships it (grid_base's read: the game's time step is 1/30 s at least then, so faster frames
 * would run the game fast). Where that rate is the game's own (rate_restore) nothing is set; where the system refuses
 * it nothing is set either and it is not asked again until another rate is wanted. Else as before: the game's own.
 * Called at each flip while the stage is ended as at a pause; `ours` 1 = a flip NG may set a rate at. While NG's rate
 * holds it is watched and set again as the stage's is (rate_look, rate_again: the game sets its own at each apply of
 * its video settings), rate_set and g->gpu_busy are 1 as in Unlocked, so the stub leaves the core in at the stop until
 * the game's own rate is back, and every way out goes through rate_back: at On (before the stage sets its rate), at the
 * stop, at another rate wanted (the frame step lifted again), and with `wait` 1: a Frame Rates change with mode_now or
 * the 120 Hz question is due (change_step, hz_ask_step), which the caller runs after this, so the system's output
 * calls find the game's own rate as they do from the stage (show: `off`); NG's rate comes again, by the mode then,
 * at the first flip after the answer */
static int32_t off_held = -1;  /* NG's rate for Off as set, -1 = none */
static int32_t off_tried = -1; /* the rate the system refused, not asked again; -1 = none */
static void off_flip(uint64_t handle, int ours, int wait)
{
    uint32_t why = NG_OFF_NOT_OFF, fps = 0;
    int32_t want = -1;
    if (!NG_SW(&cfg, enabled) && !g->stop) {
        if (!NG_SW(&cfg, off_lock)) {
            why = NG_OFF_SWITCH;
        } else if (wait) {
            why = NG_OFF_CHANGE;
        } else {
            fps = ng_mode_game_fps(mode_run());
            if (fps > 30u && g->step_at && *(const volatile uint32_t *)(uintptr_t)g->step_at == g->step_stock)
                fps = 30u;
            if (!g->grid_vrr)
                want = ng_off_rate(fps, g->vblank_ticks, g->vblank_wait[0], g->vblank_wait[1], g->vblank_wait_rc, g->tsc_hz);
            why = NG_OFF_NO_OUTPUT;
            if (want >= 0) {
                rate_own_take();
                if (want == g->rate_restore)
                    want = -1, why = NG_OFF_OWN;
            }
        }
    }
    if (want < 0)
        off_tried = -1;
    if (off_held >= 0 && want != off_held) { /* the game's own rate back */
        rate_back();
        off_held = -1;
        g->off_rate = -1, g->rate_found = -1;
        g->gpu_busy = (uint32_t)text_side_busy();
        measures_restart();
    }
    if (ours && want >= 0 && off_held < 0 && want != off_tried) {
        off_tried = want;
        g->off_rc = rate_ours(handle, want);
        if (g->off_rc == 0) {
            rate_set = 1, rate_handle = handle;
            off_held = want;
            g->gpu_busy = 1;
            g->mode_live = 0, g->rate_asked = (uint32_t)want; /* no stage: status.txt flip_rate_live= reads NG's rate for Off */
            measures_restart();
        }
    } else if (ours && off_held >= 0) {
        rate_look(off_held);
        if (NG_SW(&cfg, rate_again) == 1) {
            g->rate_again_rc = rate_ours(handle, off_held);
            g->rate_again_calls++;
        } else if (NG_SW(&cfg, rate_again) == 2 && rate_wrong && !rate_wait) {
            rate_repair(handle, off_held);
        }
    }
    if (off_held >= 0)
        why = NG_OFF_HELD;
    else if (want >= 0 && want == off_tried)
        why = NG_OFF_REFUSED;
    else if (want >= 0)
        return; /* not a flip NG may set the rate at: at the next */
    g->off_rate = off_held, g->off_why = why, g->off_fps = fps;
}

/* the display frame taken anew (flip_check_take, change_step): the grid and the measure of the flip rate start again,
 * the grid's display frame from its first fit (grid_measure) */
static void display_anew(void)
{
    measures_restart();
    grid_vblank = 0, g->grid_vblank = 0;
    grid_game = 0, g->grid_game = 0;
    fit_n = 0, fit_t[0] = 0, fit_count = 0, fit_next = 0;
}

/* The flip check's answer (flip_check_look), at a frame of the game before its added frames are counted:
 * NG_FLIP_CHECK_RUNS runs at 12.5 ms a flip or less (15.0 with flip_wide=1), and the output is 120 Hz: the core runs on
 * 119.88 Hz from this frame on, as a start whose measure found it (40 to 120 adds two frames). The time grid and the
 * measure of the flip rate were made on the slow measure: both start again, the grid from its first fit (grid_measure).
 * Until then nothing changes */
static void flip_check_take(void)
{
    if (g->flip_check != 1 || g->flip_check_short < NG_FLIP_CHECK_RUNS || !g->tsc_hz)
        return;
    g->vblank_ticks = ng_vblank_119hz(g->tsc_hz);
    g->flip_check = 2;
    display_anew();
}

/* A Frame Rates change while the game runs (the switch mode_now: loader/main.c mode_change asks; struct ng_shared
 * change_*), ps5-mvfg's way: his Mode row takes effect at once (m3b3/menu.inc 2204-2224, the 120 Hz request
 * and the refresh measured again; m3b3/loop_label_inline.inc poll_live_switches, the added frames). Here at the game's
 * frames while the stage is ended as at a pause (show: `off`), in this order, so that nothing of the stage before
 * runs with the mode after:
 *   1. refused, nothing changed: the two added frames of 40 to 120 where FSR3 holds the memory for one and the game
 *      has none free for two (fsr3_room): it would give its own back and MOTION would run in its place. MOTION's
 *      memory does not grow with a second frame. Unlocked too, as a guard
 *      only: the loader decides that it waits for the next start and never asks it (loader/screen.c ng_change_next);
 *      the core decides Unlocked once for its life (show_first_rate)
 *   2. change_hz: the system's question and 120 Hz request on the game's display (common/ng_launch.h
 *      ng_launch_ask_120hz, the launch blob's own sequence) into the launch block, timed (change_hz_ticks); where a
 *      request went, 2 s for the output to change (ps5-mvfg measures 2 s later)
 *   3. run_mode, and with a 120 Hz mode run_limit_back by the system's answer (common/ng_launch.h
 *      ng_mode_change_back, the rule the loader takes the game's frame limit by); the display measured again where a
 *      request went and the measure was not 120 Hz (ps5-mvfg measures again only below 100 Hz), with the grid anew;
 *      else the display frame and the flip check by the new mode (display_take), kept where the flips showed 120 Hz
 *      already (flip_check 2)
 * The stage starts again with the new mode (show_rate) as after a pause. Returns 1 while a change waits.
 * Two differences from ps5-mvfg, named: (a) he puts the request from his worker thread while his frame generation
 * goes on; NG has only the game's flip thread, so the question and request run inside the game's flip (a request
 * that blocks for the TV's re-sync holds the game's render thread that long: change_hz_ticks, status.txt
 * mode_change=, says how long), and the stage stays ended through the 2 s, no added frames while the output
 * changes. (b) He measures again with a fit over 240 vblanks, retried up to 4 times against the screens' known rates
 * (fit_vblank_checked); NG cannot wait that long in the game's flip: the measure of the start (two vblanks,
 * display_measure) is taken up to CHANGE_MEASURES times until the display frame the core runs on by it is a known
 * rate (refresh_known: the measure, or 119.88 Hz where the VRR rule or force_120hz=2 took it, core/tests.c
 * display_take), and the grid's display frame is fitted again from the flips (grid_measure), as at a start */
#define CHANGE_MEASURES 4u
static uint64_t change_asked; /* when the 120 Hz request of the change went (ticks, never 0); 0 = none waits */
static int change_due(void)
{
    return g->change_seq != g->change_done;
}

static int change_step(uint64_t handle)
{
    if (!change_due())
        return 0;
    const int32_t m = g->change_mode;
    if (!change_asked) {
        uint64_t bytes = 0;
        const int why = unlocked || m < 0 || m > 2     ? NG_CHANGE_NOT_LIVE
                        : m == 1 && !fsr3_room(2, &bytes) ? NG_CHANGE_MEMORY
                                                       : NG_CHANGE_APPLIED;
        g->change_bytes = why == NG_CHANGE_MEMORY ? bytes : 0;
        g->change_did = 0, g->change_hz_ticks = 0;
        if (why != NG_CHANGE_APPLIED) {
            g->change_why = why;
            g->change_done = g->change_seq;
            return 0;
        }
        if (g->change_hz && launch->fn_output_supported && launch->fn_configure_output) {
            launch->hz_want = 1;
            const uint64_t t0 = ticks();
            ng_launch_ask_120hz(launch, handle);
            g->change_hz_ticks = ticks() - t0;
            g->change_did = NG_CHANGE_DID_ASKED;
            if (launch->hz_supported > 0) { /* a request went: the output may change */
                g->change_did |= NG_CHANGE_DID_REQUEST;
                change_asked = ticks() | 1;
                return 1;
            }
        }
    } else if (ticks() - change_asked < 2 * g->tsc_hz) {
        return 1;
    }
    g->run_mode = m;
    if (ng_mode_asks_120hz(m))
        g->run_limit_back = ng_mode_change_back(m, launch, g->run_force, g->change_back_on > 0);
    if (change_asked && ng_display_120hz(g->vblank_ticks, g->tsc_hz) != 1) {
        uint32_t i = 0;
        /* ... and, as at a start, while the VRR rule could take the waits and did not (core/tests.c display_measures) */
        for (; i < CHANGE_MEASURES && (!i || !refresh_known(g->vblank_ticks) || (i < NG_VRR_MEASURES && display_again())); i++)
            display_measure(handle);
        g->vblank_measures = i;
        display_anew();
        g->change_did |= NG_CHANGE_DID_MEASURED;
    } else if (g->flip_check != 2) {
        const uint32_t vrr = g->grid_vrr;
        display_take();
        if (g->grid_vrr != vrr) /* the grid on a screen with VRR, or no longer: its display frame anew */
            display_anew();
    }
    change_asked = 0;
    g->change_why = NG_CHANGE_APPLIED;
    g->change_done = g->change_seq;
    return 0;
}

/* The system's 120 Hz question alone (struct ng_shared hz_ask_*; loader/main.c hz_question), where change_step runs: at
 * a frame of the game with the stage ended as at a pause, the same call the blob puts before the game's first
 * registration (common/ng_launch.h ng_launch_offers_120hz). No request, nothing of the launch block, the mode and the
 * frame limit as they are: the loader decides by the answer. The stage ends for it as for a change (show: `off`) */
static int hz_ask_due(void)
{
    return g->hz_ask_seq != g->hz_ask_done;
}

static void hz_ask_step(uint64_t handle)
{
    if (!hz_ask_due())
        return;
    const uint64_t t0 = ticks();
    const int32_t put = launch->fn_output_supported != 0;
    g->hz_ask_offered = put ? ng_launch_offers_120hz(launch, handle) : 0;
    g->hz_ask_ticks = ticks() - t0;
    g->hz_ask_put = put;
    g->hz_ask_done = g->hz_ask_seq;
}

/* The output's own status, read only (the switch output_read, as it was when the core went in: the loader looks the
 * function up only then): at the display measure (core/tests.c, first 1) and about every 20 s while the stage shows,
 * for status.txt output_status=: the refresh the system set beside NG's measure of it. The layout is ps5-opengl's
 * (runtime_video_report: the refresh id at +16, the full size at +0); the buffer is larger than its 48 bytes. Nothing
 * NG decides reads it */
typedef int32_t (*resolution_fn)(int32_t, void *);
static uint64_t out_next;
void output_look(uint64_t handle, int first)
{
    const uint64_t now = ticks();
    if (!g->fn_resolution_status || !g->tsc_hz || (!first && now < out_next))
        return;
    out_next = now + g->tsc_hz * 20u;
    uint64_t status[16];
    volatile uint64_t *const clear = status; /* word by word: no compiler-made memset in the core */
    for (uint32_t i = 0; i < 16; i++)
        clear[i] = 0;
    const int32_t rc = ((resolution_fn)g->fn_resolution_status)((int32_t)handle, status);
    const uint32_t refresh = (uint32_t)status[2], w = (uint32_t)status[0], h = (uint32_t)(status[0] >> 32);
    const uint32_t at = first || !g->out_reads ? 0 : 1;
    if (g->out_reads && (uint32_t)g->out_refresh[1] != refresh)
        g->out_changes++;
    if (at == 0) /* the last read starts as the first */
        g->out_rc[1] = rc, g->out_refresh[1] = refresh, g->out_w[1] = w, g->out_h[1] = h;
    g->out_rc[at] = rc, g->out_refresh[at] = refresh, g->out_w[at] = w, g->out_h[at] = h;
    g->out_reads++;
}

/* --- the L3+R3 effect at a lower render (core/fx.c): the system's calls, the clock and the GPU's progress for it, and
 * what it sees at each flip of the game --- */
static struct ng_fx fx_state;
static struct ng_fx_report fx_report;
static uint32_t fx_flips_seen; /* show_flips at the flip before */
static uint32_t fx_marked;     /* 1 = the game's frame before this flip carries NG's end marker (the stage put work in it) */

typedef int32_t (*vq_fn)(const void *, int32_t, void *, uint64_t);
typedef int32_t (*unmap_fn)(void *, uint64_t);

/* the one mapping `at` lies in (flags 0). Never the system's "find the next one" (flags 1): core/fx.h, 2. */
static int fx_query(void *ctx, uint64_t at, struct ng_fx_vq *q)
{
    (void)ctx;
    return ((vq_fn)g->fn_virtual_query)((const void *)(uintptr_t)at, 0, q, sizeof *q) == 0 ? 0 : -1;
}

/* from the game's free direct memory, never its last MOTION_RESERVE (as MOTION takes its work memory) */
static int32_t fx_alloc(void *ctx, uint64_t bytes, int32_t type, int64_t *phys)
{
    (void)ctx;
    int64_t free_at = 0;
    uint64_t free_bytes = 0;
    if (g->fn_avail_direct &&
        ((avail_fn)g->fn_avail_direct)(0, (int64_t)g->direct_end, NG_FX_PAGE, &free_at, &free_bytes) == 0 &&
        free_bytes < bytes + MOTION_RESERVE)
        return NG_FX_NO_ROOM;
    return ((alloc_fn)g->fn_alloc_direct)(0, (int64_t)g->direct_end, bytes, NG_FX_PAGE, type, phys);
}

static int32_t fx_map(void *ctx, uint64_t *at, uint64_t bytes, int32_t prot, int fixed, int64_t phys)
{
    (void)ctx;
    void *va = (void *)(uintptr_t)*at;
    const int32_t rc = ((map_fn)g->fn_map_direct)(&va, bytes, prot, fixed ? NG_FX_FIXED : 0, phys, NG_FX_PAGE);
    *at = (uint64_t)(uintptr_t)va;
    return rc;
}

static int32_t fx_unmap(void *ctx, uint64_t at, uint64_t bytes)
{
    (void)ctx;
    return g->fn_munmap ? ((unmap_fn)g->fn_munmap)((void *)(uintptr_t)at, bytes) : -1;
}

static int32_t fx_release(void *ctx, int64_t phys, uint64_t bytes)
{
    (void)ctx;
    return g->fn_release_direct ? ((release_fn)g->fn_release_direct)(phys, bytes) : -1;
}

static void fx_zero(void *ctx, uint64_t at, uint64_t bytes)
{
    (void)ctx;
    volatile uint64_t *p = (volatile uint64_t *)(uintptr_t)at;
    for (uint64_t i = 0; i < bytes / 8; i++)
        p[i] = 0;
    flush((const void *)(uintptr_t)at, bytes);
}

static void fx_flush(void *ctx, uint64_t at, uint64_t bytes)
{
    (void)ctx;
    flush((const void *)(uintptr_t)at, bytes);
}

static uint64_t fx_now(void *ctx)
{
    (void)ctx;
    return ticks();
}

/* Has the GPU run every frame of the game up to this flip? Only while the stage shows and put its work into the frame
 * before: then that frame's end marker says so (NG's work goes at the end of the game's command buffer). Waits for it
 * up to 50 ms, the game's thread held meanwhile; core/fx.c asks at most every quarter of a second */
static int fx_caught_up(void *ctx)
{
    (void)ctx;
    if (g->copy != NG_COPY_SHOWING || !fx_marked || !g->tsc_hz)
        return -1;
    const uint64_t t0 = ticks(), limit = g->tsc_hz / 20;
    for (;;) {
        flush(gpu + OFF_DONE2, 4);
        if (*(volatile uint32_t *)(gpu + OFF_DONE2) - mix_base == g->show_flips)
            return 1;
        if (ticks() - t0 >= limit)
            return 0;
        __asm__ volatile("pause");
    }
}

/* at every flip of the game, first thing: struct ng_fx_block names the effect's places once the live render's size
 * entry is in (loader/live.c) */
static void fx_flip(void)
{
    static uint32_t ready;
    fx_marked = g->show_flips != fx_flips_seen;
    fx_flips_seen = g->show_flips;
    if (!ready) {
        ng_fx_init(&fx_state, &fx_report);
        ready = 1;
    }
    const struct ng_live *const v = (const struct ng_live *)(const void *)((const uint8_t *)g + NG_LIVE_OFFSET);
    struct ng_fx_block *const x = (struct ng_fx_block *)(void *)((uint8_t *)g + NG_FX_OFFSET);
    if (v->magic != NG_LIVE_MAGIC || !x->base)
        return;
    if (x->report != (uint64_t)(uintptr_t)&fx_report)
        x->report = (uint64_t)(uintptr_t)&fx_report; /* the loader reads what was done there */
    static const struct ng_fx_env env_vq = { 0, 0, fx_query, fx_alloc, fx_map, fx_unmap, fx_release, fx_zero, fx_flush,
                                             fx_now, fx_caught_up };
    struct ng_fx_env env = env_vq;
    env.hz = g->tsc_hz;
    if (!g->fn_virtual_query)
        env.query = 0;
    struct ng_fx_in in = { x, v->applied, v->want, v->reset_calls, 0, 0, (uint8_t)(NG_SW(&cfg, fx_memory) == 1), x->leave };
    if (env.query && in.applied) { /* the game's two bytes, in its data (the loader checked the profile's places against
                                    * its code); with the images at the start's size nothing of the game's is read */
        in.pending = *(const volatile uint8_t *)(uintptr_t)(x->base + x->reset_pending);
        in.in_reset = *(const volatile uint8_t *)(uintptr_t)v->in_reset;
    }
    ng_fx_flip(&fx_state, &env, &in, &fx_report);
}

static uint64_t place; /* show_place */
uint64_t show_place(void)
{
    const uint64_t p = place;
    place = 0;
    return p;
}

static int pace_told; /* this flip was given to the pacer (pace_give) */
static void show_flip(uint64_t a, uint64_t handle, uint64_t index, uint64_t d, uint64_t e, uint64_t f, uint32_t now);

/* The game's flip (the stub's call). show_flip leaves at many places; two things hold whatever way it left:
 *  - the pacer (core/pace.c) knows of every flip of the game's display. One it was not given (the stage ends, pauses
 *    or waits, the frame is skipped or shown as it is, the pacer is not in use) goes up when the GPU is done with it,
 *    and nothing tells the pacer when: every frame it still holds goes unflipped, so that none of an older frame's
 *    flips comes after it (the review of 5c6231a, 2026-12-19: before, only a frame given to it did that);
 *  - flips_full says so only of a frame that went all the way, and full_run counts those in a row (vrr_look) */
void show(uint64_t a, uint64_t handle, uint64_t index, uint64_t d, uint64_t e, uint64_t f, uint32_t now)
{
    const int display = handle == launch->handle;
    pace_told = 0;
    if (display)
        flips_full = 0;
    show_flip(a, handle, index, d, e, f, now);
    if (!display)
        return;
    full_run = flips_full ? full_run + 1 : 0, frame_no++;
    if (!pace_told)
        pace_reset();
}

static void show_flip(uint64_t a, uint64_t handle, uint64_t index, uint64_t d, uint64_t e, uint64_t f, uint32_t now)
{
    struct cb_head *const cb = (struct cb_head *)(uintptr_t)a;
    place = 0;
    const uint32_t words = (uint32_t)(launch->block_bytes / 4);
    if (g->cfg_set)
        copy(&cfg, (const void *)&g->cfg, sizeof cfg); /* the loader may have written new settings */
    /* the test slow_test_us (switches.def): the game's flip on its display held until that long after NG let the frame
     * before go (release_last), before anything of NG's runs: the game's own time to NG, as a game whose work for a
     * frame takes that long. Counted from the release, not from the flip before: a hold from the flip before swallows
     * what NG's waits add to a frame, which a game that is slow on its own does not */
    if (NG_SW(&cfg, slow_test_us) && g->tsc_hz && handle == launch->handle && g->copy == NG_COPY_SHOWING && release_last) {
        const uint64_t due = release_last + (uint64_t)NG_SW(&cfg, slow_test_us) * g->tsc_hz / 1000000u, t = ticks();
        if (t < due)
            grid_wait(t, due);
    }
    const uint64_t entry_t = ticks(); /* the flip's entry, for Anti-Lag */
    flush(gpu + OFF_DONE2, 4);
    const uint32_t done = *(volatile uint32_t *)(gpu + OFF_DONE2);
    antilag_status();
    fx_flip(); /* the L3+R3 effect at a lower render (core/fx.c): at every flip, whatever the stage does */
    /* PBZ: the generic after_apply has no render-thread context at its TSR call. Put the pending MOTION snapshot into
     * the game's own DCB on the display flip, before motion_ready plans this frame, as the game's upscaler call would
     * have had it put. The function itself checks that this is the PBZ direct hook and that a snapshot is pending. */
    if (handle == launch->handle) {
        (void)motion_flip_snapshot(cb);
        (void)fsr3_flip_snapshot(cb);
    }
    /* the game's upscaler calls of this frame, the cut byte, the field of view: counted at every flip while the stage
     * shows, before anything below can leave the flip out, whatever the generator (core/scene.c) */
    scene_flip(g->copy == NG_COPY_SHOWING && !unlocked);
    /* a stage that starts or comes back starts a new grid and a new measure of the rate; Unlocked shows no stage, and
     * unlocked_flip measures the rate of the game's own flips at every frame, as off_flip does while NG's rate holds
     * for Frame Generation Off */
    if (g->copy != NG_COPY_SHOWING && !unlocked) {
        check_anchor.count = 0;
        if (off_held < 0)
            measures_restart();
    }
    if (handle == launch->handle) /* the game's flip mode (sceAgcDcbSetFlip's), for the flip check and status.txt */
        g->flip_mode = (uint32_t)d, follow_calls++;

    if (g->copy == NG_COPY_NONE) {
        copy_test_send(cb, words, now);
        return;
    }
    if (g->copy == NG_COPY_TEST_SENT) {
        copy_test_check(cb, words, done, now);
        return;
    }
    if (g->copy == NG_COPY_TILE_SENT) {
        tile_test_check(words, done, now);
        return;
    }
    /* paused after a registration that did not fit: a later one is judged on its own, without writing the tables
     * (the SHOWING path writes them before anything of NG's goes out) */
    const uint32_t fits = g->copy == NG_COPY_PAUSED && launch->expand_calls != launch_seen
                              ? (uint32_t)display_fits(launch, &(struct ng_image){ 0 })
                              : display_ok;
    const int ours = fits && launch->expanded && handle == launch->handle && index < 2 && launch->game_buffer[index];
    if (handle == launch->handle && index < 2)
        text_renewed((uint32_t)index); /* the game drew this buffer anew: no text of NG's in it now */
    /* the core went in early for the intro's logo: frame generation waits for the loader (struct ng_shared fg_hold). The
     * game's own flips as they are, at the game's own rate, with the text layer on them; nothing else of NG's runs */
    if (g->copy == NG_COPY_MEASURE && g->fg_hold) {
        g->copy = NG_COPY_HELD;
        held = 1;
    } else if (g->copy == NG_COPY_HELD && !g->fg_hold && !g->stop) {
        g->copy = NG_COPY_MEASURE; /* the loader's waits are over: frame generation comes */
    }
    if (g->copy == NG_COPY_HELD) {
        text_side(cb, (uint32_t)index, ours, now);
        return;
    }
    if (g->copy == NG_COPY_MEASURE) {
        if (held)
            text_side(cb, (uint32_t)index, ours, now); /* a logo still up stays through the measure */
        frame_time_measure(handle, now, ours);
        grid_measure(ticks()); /* the times of the game's own flips, for the grid's first fit */
        return;
    }
    if (unlocked) {
        if (ours) {
            change_step(handle); /* a guard: refused, Unlocked is the core's for its life (the loader asks none) */
            hz_ask_step(handle); /* a Frame Rates change from Unlocked to a 120 Hz mode, for the next start */
        }
        unlocked_flip(handle, ours);
        text_side(cb, (uint32_t)index, ours, now); /* the text layer on the game's frames, as while paused */
        return;
    }
    int changing = 0;
    if (g->copy == NG_COPY_PAUSED && ours) {
        flip_status(handle); /* the loader's rates come from it */
        hdr_watch();         /* paused for HDR (core/hdr.c): until the game's buffers and NG's registration agree */
        grid_measure(ticks());
    }
    if (g->copy == NG_COPY_PAUSED) /* Frame Generation Off: NG's flip rate for the row's game rate, and its way out */
        off_flip(handle, ours, change_due() || hz_ask_due());
    if (g->copy == NG_COPY_PAUSED && ours && !g->stop) {
        changing = change_step(handle); /* a Frame Rates change while the game runs */
        hz_ask_step(handle);            /* the 120 Hz question alone: answered at this frame, nothing waits for it */
    }
    if (g->copy == NG_COPY_PAUSED && ours && NG_SW(&cfg, enabled) && !g->stop && !hdr_paused() && !changing &&
        rate_ours(handle, show_rate(handle)) == 0) {
        rate_set = 1;
        copy_progress_at = now;
        g->gpu_busy = 1;
        g->copy = NG_COPY_SHOWING;
        scene_start(); /* this flip's calls: counted as a flip that showed (scene_flip above saw it paused) */
        counter_restart(); /* the frame rates count from here, not over the pause (core/counter.c) */
    }
    if (g->copy != NG_COPY_SHOWING) {
        text_side(cb, (uint32_t)index, ours, now); /* the text layer stays on the game's frames (core/text.c) */
        return;
    }

    /* showing: the tests took the values up to mix_base, mix n carries n + mix_base */
    const uint32_t sent = g->show_flips, finished = done - mix_base;
    /* Anti-Lag: the frame finished so far, and this flip's entry (ps5-mvfg: before its frame limit) */
    ng_al_look(&al, finished, entry_t);
    ng_al_flip_entry(&al, entry_t, sent, finished, al_last_flip ? al_last_flip + al_period : 0);
    if (finished != g->show_done) {
        g->show_done = finished;
        copy_progress_at = now;
        const volatile uint32_t *peek = (const volatile uint32_t *)(uintptr_t)launch->block_at[0];
        for (int i = 0; i < 4; i++)
            g->show_peek[i] = peek[i];
    }
#ifdef NG_DEBUG_BUILD
    capture_check(done);
#endif
    if (sent - finished > g->show_lag_max)
        g->show_lag_max = sent - finished;
    if (sent != finished && now - copy_progress_at > COPY_TIMEOUT) {
        g->gpu_keep = 1;
        show_end(handle, NG_COPY_STALLED);
        return;
    }
    /* hdr_paused: core/hdr.c, his pause; change_due: a Frame Rates change while the game runs (change_step); hz_ask_due:
     * the 120 Hz question alone (hz_ask_step) */
    const int off = g->stay && (!NG_SW(&cfg, enabled) || hdr_paused() || change_due() || hz_ask_due());
    lost |= g->stay && skipped_run >= LOST_FLIPS && launch->expand_calls == launch_seen && (!display_ok || !launch->expanded);
    if (g->stop || refused || off || lost || (!g->stay && sent >= SHOW_FLIPS)) {
        if (sent != finished)
            return;
        /* The snapshots sit in the game's own command buffers, and no marker of NG's tells when the GPU has run the
         * last of them. So they stop first, and the stage ends some of the game's frames later: until then NG's GPU
         * memory stays (on the console, 0.4.1: given back at once, the game ended with the stop). */
        if (!draining && motion_end())
            draining = 1;
        if (draining && draining++ <= MOTION_DRAIN)
            return;
        draining = 0;
        show_end(handle, refused ? NG_COPY_REFUSED : (off || lost) && !g->stop ? NG_COPY_PAUSED : NG_COPY_DONE);
        lost = skipped_run = 0;
        return;
    }
    /* no end is wanted at this flip. One that was called off part-way (Frame Generation Off and On again within the
     * drain's frames; a pause for HDR, a Frame Rates change or the 120 Hz question that ended) leaves no count behind:
     * the generator turns the snapshots on again, and with the count left at 2..MOTION_DRAIN + 1 the next end skipped
     * motion_end() and most of the wait behind it, so show_end stopped the snapshots and gave up the GPU in one flip:
     * at the loader's stop NG's GPU memory then went back with the render thread's last snapshot still to run */
    draining = 0;
    if (launch->expand_calls != launch_seen) {
        /* the game's UI layer may be made anew with its display buffers: not read again until the loader names it
         * anew (core/ui.c). Once a registration, at once, before anything of this flip is planned */
        if (launch->expand_calls != ui_told) {
            ui_told = launch->expand_calls;
            ui_remade();
        }
        if (sent != finished)
            return; /* the game registered anew: the tables change once nothing of NG is in flight */
        tables_refresh();
    }
    if (!ours) {
        g->show_skipped++;
        skipped_run += handle == launch->handle;
        return;
    }
    skipped_run = 0;
    /* Every ring of tables has FRAME_RING places and this frame would write the place of the frame FRAME_RING before
     * it: with that frame still on the GPU (its end marker not back), this frame of the game is shown as it is, and
     * nothing of NG's is written (core.h FRAME_RING). The text layer is left out too, on purpose: text_side works
     * only for the states without a stage (core/text.c), and in this one the text goes in through text_emit, after
     * the generator, with the copy of the game's buffer that text_older names; the frames still on the GPU read
     * that buffer, so drawing into it now would put NG's text into what they read */
    if (sent - finished >= FRAME_RING) {
        g->ring_full++;
        return;
    }
    /* the mode the game's Frame Rates row asks now: a live mode change or a new game must not keep the stage's old
     * mode (show_rate set show_mode only at the stage's start; a 40 to 120 start then ran the stale 60 to 120 stage) */
    {
        const int32_t m = mode_run();
        const uint32_t want = (uint32_t)(m == 3 ? 0 : m);
        if (show_mode != want) {
            const int hz120 = ng_display_120hz(g->vblank_ticks, g->tsc_hz) == 1;
            show_mode = want;
            show_hold = (uint32_t)(!unlocked && show_mode == 0 && hz120 ? 1 : 0) + 1;
        }
    }

    /* NG's buffers take turns. With four of them and 120 Hz output, the mode "40 to 120" adds two frames to each
     * of the game's; anything else adds one. A buffer comes round again after two frames of the game at the
     * earliest, so it is not written while it is on screen */
    const uint32_t have = ng_launch_shown_count(launch->display_want, launch->blocks);
    /* 120 Hz by what was measured (a display frame under 10 ms), not by the answer to NG's request: the output may
     * have been 120 Hz before. force_120hz=2 or the VRR rule (force_120hz=1) may have put 119.88 Hz in the measure's
     * place (core/tests.c), and the flip check (force_120hz=1) puts it there once the flips show a 120 Hz output */
    flip_check_take();
    const int fast = ng_display_adds_two(g->vblank_ticks, g->tsc_hz);
    const uint32_t added = show_mode == 1 && have >= 4 && fast ? 2 : 1;
    g->mode_live = show_mode + 1, g->rate_asked = show_hold - 1;
    if (NG_SW(&cfg, rate_again) == 1) { /* ps5-mvfg: every frame while his loop runs, the game's own rate a frame at most */
        g->rate_again_rc = rate_ours(handle, (int32_t)show_hold - 1);
        g->rate_again_calls++;
    } else if (NG_SW(&cfg, rate_again) == 2 && rate_wrong && !rate_wait) /* a measure found another rate: NG's again, once */
        rate_repair(handle, (int32_t)show_hold - 1);
    /* the time grid first (ps5-mvfg's order: his frame limit, then the display's back-pressure); its period from the
     * frames this stage added to the frame before (the mix adds one where MOTION adds two) */
    int placed = 0;
    if (NG_SW(&cfg, pace_grid) && g->tsc_hz && grid_vblank) {
        const uint32_t flips = (g->added_per_frame ? g->added_per_frame : added) + 1;
        const uint64_t waited = g->grid_wait_ticks;
        if (g->grid_vrr) /* a screen with VRR: the period follows the game's own frame time */
            grid_follow(entry_t, grid_base(flips));
        placed = grid_hold(handle, grid_period(flips));
        follow_held = g->grid_wait_ticks - waited;
    } else {
        grid_last = 0;
    }
    /* the game's own time for this frame, for first_twice: from the release of the frame before to this flip's entry,
     * without NG's waits (the grid, the hold on the flip queue), so a frame NG held longer does not read as a slower game
     * (0 = none: the stage starts or comes back) */
    const uint64_t own_time = release_last && entry_t > release_last ? entry_t - release_last : 0;
    /* first_twice's copy took a display frame (show_hold of them) that the game's frame had to spare. A frame that is
     * slow again has that time too: the copy of the frame before is gone from the queue by the time its own flips get
     * there, so it does not count at the hold (a copy alone holds no frame of the game). A game that is fast again has
     * no such time: the copy stays one flip more behind the screen for good, and every frame after it is shown that
     * much later (a PS5 Pro, 2026-12-14: in 30 to 60 the game was held at the flip queue once a frame for minutes
     * after a slow spell with copies, never after one without; the display simulation: 16.7 ms more from the game's
     * call to its frame on screen, 8.3 ms in the 120 FPS modes). So the first frame with no time to spare after a
     * copy pays for it: it is held once, and the grid moves with it, as queue_drain does for a pile.
     * Held what it lacks, not more: the frame's own flips and the copy take (flips + 1) display frames, and its own
     * time is all of that but the rest. A frame a fraction of a ms under the limit pays that fraction; only a frame
     * with no part of the copy's display frame to spare pays the whole of it. A whole one at every such frame cost a
     * game whose own time moves around the limit (a 30 FPS cap in 40 to 120: slow, slow, just under, again) one
     * display frame in three frames, 8 to 11 % of its rate (bsk193's host review of 40b99fc, 2026-12-14) */
    const uint32_t flips_before = copy_flips ? copy_flips : added + 1;
    const int spare = ng_first_twice(own_time, flips_before, show_hold, g->vblank_ticks, 0);
    if (copy_last && !spare) {
        const uint64_t whole = (uint64_t)show_hold * (grid_vblank ? grid_vblank : g->vblank_ticks);
        const uint64_t need = (uint64_t)(flips_before + 1) * show_hold * g->vblank_ticks; /* ng_first_twice's limit */
        const uint64_t more = own_time && need > own_time && need - own_time < whole ? need - own_time : whole;
        const uint64_t t = ticks();
        grid_wait(t, t + more);
        if (grid_last)
            grid_last += more;
        g->first_twice_paid++;
    }
    const uint32_t queue_limit = g->queue_base + (uint32_t)NG_SW(&cfg, queue) + (copy_last && spare);
    const uint32_t waits_before = g->pace_waits;
    copy_last = 0; /* set again below, where this frame's copy is made */
    uint32_t waiting = queue_drain(handle, flip_status(handle), placed, sent == finished);
    for (uint32_t i = 0; i < PACE_MAX && waiting > queue_limit; i++) {
        ((wait_fn)g->fn_wait_vblank)((int32_t)handle);
        g->pace_waits++;
        waiting = flip_status(handle);
        ng_al_look(&al, al_label(0), ticks());
    }
    const uint64_t released = ticks(); /* the game's frame goes on from here: Anti-Lag's last flip without the grid */
    release_last = released;
    if (waiting > g->queue_max)
        g->queue_max = waiting;
    rate_look((int32_t)show_hold - 1);
    output_look(handle, 0);
    grid_measure(released);
    vrr_look(released);
    /* The hold ran out: PACE_MAX display frames, and still more flips wait than `queue` lets (pace_full). ps5-mvfg's
     * queued-pair drop (m3b3/loop_label_inline.inc present_now, on unless his nodrop): a frame that finds more queued
     * behind the screen than the display should still hold shows the game's frame only, once, so the pile goes down
     * by its added frames and nothing holds the game for it. His reading is taken when the frame is done on the GPU;
     * NG reads at the flip, before the game's frame is on the GPU, where the hold (`queue`) already bounds the pile at
     * every frame: NG's rule takes only what the hold could not drain. The setting pair_drop, off until the console
     * shows pace_full rising in play (status.txt, the report's timeline.txt) */
    const int pace_full = waiting > queue_limit;
    const int drop = pace_full && NG_SW(&cfg, pair_drop);
    g->pace_full += (uint32_t)pace_full;
    uint32_t buffer[2], block[2];
    for (uint32_t j = 0; j < added; j++) {
        buffer[j] = (turn + j) % (have >= 4 ? 4 : 2);
        block[j] = ng_launch_shown(buffer[j]);
    }
    const uint32_t k = buffer[0]; /* the mix: the first of the turn too, never a buffer the frame before flipped */
    hdr_poll(); /* 8-bit or 10-bit buffers: for everything of this frame (core/hdr.c) */
    if (g->stay && hdr_paused())
        return; /* paused for HDR from this frame on: the game's frame as it is, the stage ends from the next (`off`) */
    if (hdr_hold()) { /* 10-bit registered, the path not settled yet (core/hdr.c, ps5-mvfg's copy mode): the game's frame as it is */
        text_held();
        rate_look_drop(); /* the game's flip alone: not a flip rate of NG's added frames */
        return;
    }
    /* the counter's numbers (counter.c); the text layer draws them after the generator, into every frame shown */
    const int counter = overlay_shader && g->tsc_hz && NG_SW(&cfg, fps_counter);
    struct run runs[3];
    uint32_t n = 0;
#ifdef NG_DEBUG_BUILD
    /* before the text is drawn. The buffer NG flipped last: the turn before this frame's */
    n += (uint32_t)capture_run(&runs[n], (uint32_t)index, sent + 1 + mix_base,
                               ng_launch_shown((turn + (have >= 4 ? 3u : 1u)) % (have >= 4 ? 4u : 2u)));
#endif
    /* the added frames: the generator's passes after NG's other work of this frame (gen_pick), or the mix. Neither runs
     * when the older frame has NG's text and no copy of it from before the text is there (core/text.c): then the added
     * frames are the game's newer frame as it is, copied before the text goes in, and the text is drawn into each frame
     * shown once. The text layer then names the generator of the frame before, so its line does not change for this one */
    const int as_is = text_older_marked((uint32_t)index);
    int made = 0;
    const uint32_t gen = as_is ? GEN_MIX : gen_pick(block, added, (uint32_t)index, sent, finished, &made);
    for (uint32_t j = 0; j < (as_is ? added : 0); j++)
        runs[n++] = (struct run){ copy_shader, OFF_CODE2, TABLE_AS_IS + buffer[j] * 2 + (uint32_t)index, COPY_WIDTH, copy_height };
    if (!made && !as_is)
        runs[n++] = (struct run){ blend_shader, OFF_CODE3,
                                  mix_table(k, (uint32_t)index, text_older((uint32_t)index) == launch->block_at[2]), COPY_WIDTH,
                                  copy_height };
    hdr_runs(runs, n);
    const uint32_t named = made ? gen : as_is ? text_gen : GEN_MIX;
    text_gen = named;
    /* this frame's time stamp: one for the text layer's frame time graph, the counter and the hitch recorder */
    show_t1 = ticks();
    if (post_emit(cb, (uint32_t)index) != 0 || stage_emit_begin(cb, runs, n, sent + 1 + mix_base) != 0 || gen_emit(cb, gen) != 0 ||
        text_emit(cb, (uint32_t)index, block, made || as_is ? added : 1, named, show_t1) != 0 ||
        stage_emit_end(cb, sent + 1 + mix_base) != 0)
        return;
    gen_last[gen] = sent + 1;
    const int motion = made || as_is; /* NG's buffers of the turn are shown (the generator's, or the newer frame as it
                                       * is), else the mix's one */
    if (!made && !as_is)
        g->mix_frames++;
    g->text_as_is += (uint32_t)as_is;
    g->fps[3] = (uint32_t)counter;
    g->show_flips = sent + 1;
    if (counter)
        counter_update(show_t1);
    if (!sent)
        show_t0 = show_t1;
    /* first_twice (switches.def): the first added frame flipped twice where the game's frame has a display frame to
     * spare for the copy and no flips are piled up (common/ng_launch.h ng_first_twice), from the second such frame in
     * a row: one slow frame among fast ones gets none, as its copy would be paid for at the very next frame (above) */
    const uint32_t flips_now = (motion ? added : 1) + 1;
    const int slow = ng_first_twice(own_time, flips_now, show_hold, g->vblank_ticks, 0);
    /* Even flips on a screen with VRR, while the game is slower than the mode (core/pace.c, common/ng_pace.h): none of
     * the frame's flips goes into the command buffer here. The game's own flip packet, which the stub writes after
     * this, shows NG's first buffer of the turn (place) when the GPU is done with the frame, and the pacer's thread
     * makes the others at their times, the game's frame last. No copy of the first added frame there (first_twice): it
     * is not covered, the next flip comes a gap later, not with it. A frame of a game as fast as the mode, a dropped
     * one and one the pacer does not take go as before; the pacer is told of each (no flips for it), so that no flip
     * of the frame before comes after this one's */
    int even = 0;
    first_at[k & 3] = frame_no; /* this frame's first flip is NG's buffer k, whoever makes it (vrr_look) */
    if (g->grid_vrr && NG_SW(&cfg, vrr_pace) && handle == launch->handle && pace_ready()) {
        pace_told = 1;
        const uint32_t ours = motion ? added : 1, mark = sent + 1 + mix_base;
        const uint64_t slot = (uint64_t)show_hold * g->vblank_ticks;
        uint32_t rest[3], n = 0;
        for (uint32_t j = 1; j < ours; j++)
            rest[n++] = launch->first_index + buffer[j];
        rest[n++] = (uint32_t)index;
        if (!drop && !refused && pace_even(flips_now, slot))
            even = pace_give(mark, handle, rest, n, flips_now, d, e, slot);
        if (even) {
            place = (uint64_t)launch->first_index + (motion ? buffer[0] : k) + 1;
            g->extra_flips += ours, turn += ours;
        } else
            pace_give(mark, handle, rest, 0, flips_now, d, e, slot);
    }
    const int twice = !even && !drop && !refused && (NG_SW(&cfg, first_twice) == 2 ||
                      (NG_SW(&cfg, first_twice) == 1 && slow && slow_last && g->pace_waits == waits_before));
    slow_last = (uint32_t)slow, copy_flips = flips_now;
    if (twice) {
        if (((flip_fn)g->fn_flip)(a, handle, (uint64_t)launch->first_index + (motion ? buffer[0] : k), d, e, f))
            g->first_twice++, copy_last = 1;
        else
            g->first_twice_fails++;
    }
    /* a dropped frame (pair_drop): its passes ran, its NG buffers are not flipped, so the turn stays and the next frame
     * writes the same ones (none of them on screen) */
    for (uint32_t j = 0; j < (drop || even ? 0 : motion ? added : 1) && !refused; j++) {
        if (((flip_fn)g->fn_flip)(a, handle, (uint64_t)launch->first_index + (motion ? buffer[j] : k), d, e, f))
            g->extra_flips++, turn++;
        else
            refused = 1; /* the passes still run; the stage ends when their marker is back */
    }
    g->pair_drops += (uint32_t)drop;
    /* its flips in one command buffer, each at the next vblank: on an output at a fixed rate the last is at a vblank */
    flips_full = !drop && !even && !refused && (uint32_t)d == NG_FLIP_MODE_VSYNC;
    g->added_per_frame = motion ? added : 1;
    /* Anti-Lag: the next frame may go one frame time of the mode after this one. Where the time grid ran at this frame
     * (grid_last) that is the grid's: its place for this frame and its period for the next, as ps5-mvfg's Anti-Lag aims
     * at his frame limit's (m3b3/antilag.inc g_last_flip_tsc + g_period_ticks: the limit's place, or the time a frame
     * came that starts it anew), not at the time after the hold on the flip queue; a frame late by less than half a
     * period keeps its place (grid_hold). Else this frame went at `released`, and its flips are each held show_hold
     * display frames of the measure. The measure is two bare vblank waits (core/tests.c display_measure): on a screen
     * with VRR its idle rate, about 20.9 ms, where the grid's fit has the frame the flips show. The hitch recorder aims
     * at the same frame time */
    al_period = grid_last ? grid_period(g->added_per_frame + 1) : g->vblank_ticks * show_hold * (g->added_per_frame + 1);
    al_last_flip = grid_last ? grid_last : released;
    hitch_note(show_t1, motion ? gen : GEN_MIX, sent - finished, al_period); /* core/hitch.c */
}
