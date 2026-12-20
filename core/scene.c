/* scene.c - scene changes: camera cuts, and frames without new motion (a menu, a pause, a loading screen).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The method is ps5-mvfg's (Sword: mvfg.inc fg_hook_flags, mvview.inc's cut test, mvfg.comp's STALE and CUT tags):
 *   stale  the game did not call its upscaler for SCENE_STALE_RUN flips in a row. Two, not one: a single flip
 *          without a call may be timing (the call landing a flip late). In a menu the game stops calling it, so
 *          the motion it left is the last world frame's and would drag the menu's text along.
 *   cut    since the last flip the game's upscaler started a new history: the game's "camera jumped" byte, or
 *          the field of view moved more than the upscaler's own limit from its last one (the same test the
 *          game's apply makes; the blob reads the two values, core/applystub.c). Only with a call since then.
 * The added frames between A (the older game frame) and B (the newer) are then the nearer game frame as it is,
 * t < 1/2 the older (t = 1/3), else the newer (t = 1/2, 2/3), when:
 *   B is stale, or B starts a cut, or A was stale (the first frame back from a menu still has the menu in A).
 * A that started a cut is ordinary: B's motion is from after the cut.
 *
 * The setting `scenes` is ps5-mvfg's menu row "Scene changes" (its switches nostale and nocut):
 *   0 REAL   both rules on (the default)
 *   1 BLEND  frames are made across them anyway. At a cut: warped as any other frame. In a menu ps5-mvfg warps
 *            with the old motion; NG mixes the two game frames instead, so a menu is never warped
 *   2 MIXED  menus REAL, cuts BLEND (ps5-mvfg shows MIXED when only one of its two switches is set)
 * Without B's snapshot nothing can be warped, whatever the setting: the nearer game frame (motion.c).
 *
 * The count is made at every flip of the game while the stage shows (scene_flip, the first thing core/show.c does),
 * whatever the generator and whatever show() does with the flip after it: a flip left as it is (a full ring, a flip
 * not NG's) still has its calls counted, and the next flip counts only its own. The flip the stage starts in is counted
 * too (scene_start); a flip not counted leaves no verdict of an older one. MOTION reads the verdict of the flip
 * it runs in, FSR3 the trial cut. The upscaler's watch rides on the same count (status.txt upscaler_watch=, the upscaler lines
 * of hitches.txt): calls per flip, the cut byte, the field of view against the flip before's. On a PS5 Pro with PSSR
 * the game's own field of view test cannot run (its values are only in the TAA object), so there a scope is a cut only
 * when the game sets its byte; the setting scope_cut is a trial cut for that case.
 */
#include "core.h"
#include "../common/ng_hitch.h"

#define SCENE_STALE_RUN 2u
/* a move of the field of view worth the count: 1/32 of the larger value or more. A zoom drawn out over many frames
 * moves less per frame; the cut's own limit is the setting scope_cut */
#define FOV_JUMP_SHIFT 5
/* ... and worth a line of hitches.txt: 1/8 or more, so that a field of view that moves a little at every frame (an
 * aim drawn out, or a value that is not the field of view at all) does not fill the file; the count has them all */
#define FOV_LINE_SHIFT 3

static uint32_t zero_run;    /* flips in a row without a call of the game's upscaler */
static uint32_t stale_now, stale_before, cut_now, cut_fov, trial_now;
/* the blob's counts at the last flip scene_flip saw, and that flip (the stub's count; 0 = none, or no blob) */
static uint64_t calls_seen, flip_seen;
static uint32_t cuts_seen;
static uint32_t fov_prev; /* the field of view of the last call before the last flip with a call; 0 = not known */
/* the flip scene_flip saw but did not count, while the stage did not show: counted still if the stage starts in it
 * (scene_start). ok: there is one; fov: fov_prev as it was before that flip */
static struct { uint32_t ok, cuts, fov; uint64_t calls; } held_flip;

static float bits_float(uint32_t u)
{
    union { uint32_t u; float f; } x = { u };
    return x.f;
}

/* the game's own test (its apply compares with ucomiss / jbe: false when any of them is not a number) */
static int fov_jump(const struct ng_apply *a)
{
    if (!a->fov_read)
        return 0;
    const float now = bits_float(a->fov), was = bits_float(a->fov_was), limit = bits_float(a->fov_limit);
    const float d = was > now ? was - now : now - was;
    return d > limit;
}

/* a field of view the core's own tests use: not 0 (nor so small it has no exponent), not infinite, not a number */
static int fov_usable(uint32_t bits)
{
    const uint32_t e = bits >> 23 & 0xffu;
    return e != 0 && e != 0xffu;
}

/* the field of view's move against the one before, as a share of the larger of the two (so in any unit):
 * |now - was| / max(|now|, |was|). -1 when either is not usable */
static float fov_move(uint32_t now_bits, uint32_t was_bits)
{
    if (!fov_usable(now_bits) || !fov_usable(was_bits))
        return -1.0f;
    const float now = bits_float(now_bits), was = bits_float(was_bits);
    const float d = was > now ? was - now : now - was, n = now < 0 ? -now : now, w = was < 0 ? -was : was;
    return d / (n > w ? n : w);
}

/* a field of view for an event's word: its low 8 bits rounded off (a number that is not one, as it is) */
static uint32_t fov_short(uint32_t bits)
{
    return ((bits >> 23 & 0xffu) == 0xffu ? bits : bits + 0x80u) & ~NG_HITCH_EV_FLAGS;
}

/* once per flip of the game while the stage shows, with the upscaler's calls since the flip before and how many of
 * them carried the cut byte: what this frame of the game is */
static void scene_count(const struct ng_apply *a, uint64_t new_calls, uint32_t new_cuts)
{
    g->apply_steps[new_calls > 2 ? 2 : new_calls]++;
    zero_run = new_calls ? 0 : zero_run < SCENE_STALE_RUN ? zero_run + 1 : zero_run;
    stale_before = stale_now;
    stale_now = zero_run >= SCENE_STALE_RUN;
    const uint32_t fov = a->fov, own = a->fov_read; /* own: the call was on the TAA object, the game's test ran */
    const float move = new_calls ? fov_move(fov, fov_prev) : -1.0f;
    const int32_t limit = NG_SW(&cfg, scope_cut);
    const int by_byte = new_calls && new_cuts, by_fov = !by_byte && fov_jump(a);
    /* the trial (scope_cut): only where the game's own test cannot run, and only when its byte stays 0 */
    trial_now = new_calls && !by_byte && !own && limit > 0 && move * 100.0f > (float)limit;
    cut_now = new_calls && (by_byte || by_fov || trial_now);
    cut_fov = cut_now && by_fov;
    g->scene_stale += stale_now;
    g->scene_cuts += cut_now;
    g->scene_cuts_fov += cut_fov;
    /* the watch */
    const int jump = move >= 0 && move * (float)(1u << FOV_JUMP_SHIFT) >= 1.0f;
    const int line = move >= 0 && move * (float)(1u << FOV_LINE_SHIFT) >= 1.0f;
    g->watch_byte_cuts += (uint32_t)by_byte;
    g->watch_trial_cuts += trial_now;
    g->watch_fov_jumps += (uint32_t)jump;
    g->watch_fov_jumps_own += (uint32_t)(jump && own);
    if (new_calls > 1 || cut_now || jump) {
        const uint32_t word = (uint32_t)(new_calls > 3 ? 3 : new_calls) | (new_cuts > 3 ? 3u : new_cuts) << NG_HITCH_EV_CUTS_SHIFT |
                              (a->cut ? NG_HITCH_EV_LAST_CUT : 0) | (trial_now ? NG_HITCH_EV_TRIAL : 0) |
                              (own ? NG_HITCH_EV_OWN_TEST : 0) | (cut_now ? NG_HITCH_EV_CUT : 0) | fov_short(fov_prev);
        const uint32_t at = new_calls > 1 || cut_now || line ? hitch_event(fov, word) : hitch_ms();
        /* the last scope-in reading: a jump, or a trial cut on a smaller move (scope_cut under 4) */
        if (jump || trial_now)
            g->jump_was = fov_prev, g->jump_now = fov, g->jump_ms = at, g->jump_word = word;
    }
    if (new_calls)
        fov_prev = fov;
}

/* At every flip of the game the core sees (core/show.c, before anything else of it): the blob's counts as they are
 * now. showing: the stage shows NG's frames; only such flips are counted (scene_count). The flips before are seen too,
 * so the first flip of a stage, or the first after another generator ran, counts the calls since the flip just before
 * it, not since the last flip MOTION ran in */
void scene_flip(int showing)
{
    const struct ng_apply *a = (const struct ng_apply *)((const uint8_t *)g + NG_APPLY_OFFSET);
    trial_now = 0;
    held_flip.ok = 0;
    if (a->magic != NG_APPLY_MAGIC) {
        flip_seen = 0;
        cut_now = cut_fov = stale_now = stale_before = 0;
        return;
    }
    const uint64_t calls = a->calls, flips = g->flips;
    const uint32_t cuts = a->cuts;
    const int follows = flip_seen && flips == flip_seen + 1;
    const uint64_t new_calls = calls - calls_seen;
    const uint32_t new_cuts = cuts - cuts_seen;
    calls_seen = calls, cuts_seen = cuts, flip_seen = flips;
    if (!follows)
        fov_prev = 0; /* a flip not seen: the field of view before this one is not known */
    if (showing && follows) {
        scene_count(a, new_calls, new_cuts);
        return;
    }
    /* not counted: no verdict of an older flip stays for this one. Kept for scene_start, if the stage starts in it */
    cut_now = cut_fov = stale_now = stale_before = 0;
    if (follows)
        held_flip.ok = 1, held_flip.calls = new_calls, held_flip.cuts = new_cuts, held_flip.fov = fov_prev;
    if (new_calls)
        fov_prev = a->fov;
}

/* The stage starts (again) in this flip (core/show.c: PAUSED to SHOWING, after scene_flip saw the flip as not showing):
 * the flip is counted as if it had shown, before anything plans its added frames */
void scene_start(void)
{
    if (!held_flip.ok)
        return;
    held_flip.ok = 0;
    fov_prev = held_flip.fov;
    scene_count((const struct ng_apply *)((const uint8_t *)g + NG_APPLY_OFFSET), held_flip.calls, held_flip.cuts);
}

/* this frame of the game starts a camera cut, or has no new motion (a menu, a loading screen): a frame whose time
 * from the frame before nobody can see (core/show.c queue_drain) */
int scene_unseen(void)
{
    return cut_now || stale_now;
}

/* this frame of the game is a camera cut by the trial alone (scope_cut): FSR3 takes it as its own cut (core/fsr3.c) */
int scene_trial_cut(void)
{
    return trial_now != 0;
}

/* --- one snapshot for each frame of the game ---
 * ps5-mvfg (Sword: mvfg.inc es_size_hook, es_fallback_insert) keys its snapshot by the frame the game records (its flip
 * hook sets it: the last frame + 1) and takes that frame's slot with a compare-and-swap, so a second call of the
 * upscaler in the same frame finds it taken and adds nothing. Here the key is the stub's count of the game's flips
 * (it moves at each flip, on the thread that records the frame), swapped in itself: the generators keep their own
 * slots. ps5-mvfg takes the slot before it looks at the render thread's command buffer; the generators' after_apply
 * call this after their checks that the snapshot is on and the context is one, before the buffer's.
 * A second snapshot in a frame is counted always (snap_extra) and refused only with the setting snap_once: whether the
 * game calls its upscaler twice in a frame, and what a refused one changes there, only the console can show.
 * On the render thread. 1 = this call may put its snapshot */
static volatile uint64_t snap_frame;

int snap_take(void)
{
    const uint64_t frame = g->flips;
    uint64_t was = snap_frame;
    if (was != frame && __atomic_compare_exchange_n(&snap_frame, &was, frame, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return 1;
    g->snap_extra++;
    if (!NG_SW(&cfg, snap_once))
        return 1;
    g->snap_extra_refused++;
    return 0;
}

/* what the added frames of this frame of the game are. fresh: B's snapshot is there, MOTION could warp */
uint32_t scene_plan(int fresh)
{
    const int32_t mode = NG_SW(&cfg, scenes);
    const int stale_on = mode != 1, cut_on = mode == 0;
    uint32_t plan = SCENE_WARP;
    if (!fresh)
        plan = stale_now && !stale_on ? SCENE_MIX : SCENE_REAL;
    else if ((stale_on && stale_before) || (cut_on && cut_now))
        plan = SCENE_REAL;
    g->scene_real += plan == SCENE_REAL && ((stale_on && (stale_now || stale_before)) || (cut_on && cut_now));
    g->scene_mix += plan == SCENE_MIX;
    return plan;
}
