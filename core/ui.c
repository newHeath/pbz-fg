/* ui.c - MOTION and the game's UI layer: its exact masks, UI motion, the HUD check.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The method is ps5-mvfg's (Sword): the exact UI masks and their self-check (#138), the search for the layer in the
 * game's draws (#153, Arctco), UI motion (#163), the HUD check (its PASS 7). shaders/common/ng_ui.glsl says what each
 * pass does. This file decides, once per game frame, which of them run and with what:
 *   - the layer: the loader names it (common/ng_ui.h) once it has read the whole image from outside the game. Its
 *     words are used while the game keeps its images; when the game makes them anew (motion.c sees it), registers its
 *     display buffers anew (show.c), stops calling its upscaler (a menu: a remake there cannot be seen), when MOTION
 *     rests or skips frames, when the self-check stays unsure, or when the setting turns it off, they are dropped at once, and only words the loader names (and proves readable) after that are read again. The
 *     mask pass reads it only in a frame in which the game called its upscaler;
 *   - the buffer of the masks and UI motion: its own memory, taken when the loader first names a layer (MOTION's
 *     memory is what it was without this file). When the game has no room for it, MOTION runs on without masks;
 *   - the masks: the mask pass keeps the newer game frame's in one of three slots; the resolves use them when the
 *     slots hold this game frame's and the one before's, and the self-check agrees;
 *   - the self-check: its counts come back through NG's own GPU memory three frames later. It has three answers
 *     (DISAGREE_OFF below): AGREE_ON agreeing checks with no disagreeing one between turn the masks on, and
 *     DISAGREE_OFF disagreeing ones with no agreeing one between turn them off (PROVEN_OFF for a layer proven in this
 *     session). A layer the loader remembers (its words agreed once, in this session or an earlier one) is on at
 *     once and checked all the same: the console cannot be restarted when a guess is wrong.
 * Without a layer, or with the setting ui_masks 0, no pass reads the game's layer; the resolves get a block saying so,
 * and with hud 0 their HUD rules run by the HUD check, with the minimap's rings by its place as well. With hud 2 no
 * HUD rule runs and the HUD check is not planned, but for its half 0 while a layer is in use: the minimap's size is
 * read with the HUD rules off too (ui_passes).
 * The setting hud_fix, the HUD rules' bits (shaders/common/ng_hud.glsl, core/motion_flags.h): 4 ps5-mvfg's element
 * boxes with 10-bit buffers (the HUD check's halves 0 and 1 run there then), on by default as his (mvfg.inc
 * g_fg_hud_extra: the boxes in HDR); console trials, off by default: 2 the check's "minimap up" held, 8 ps5-mvfg's
 * nearhudskip (the resolve's HUD corners skipped with the exact masks too, as before his TEST 5Y), 16 the compass
 * held by its box with 10-bit buffers (his FSR3 rule in MOTION's resolve); bit 1 is not used, a value with it still
 * taken.
 * ps5-mvfg's nostillmean is the setting same_place 2 (core/motion_flags.h). status.txt hud_frames= counts which HUD
 * rules the added frames ran by.
 *
 * With 10-bit display buffers (core/hdr.c) as ps5-mvfg: the layer is RGBA8 either way, so the mask pass and UI motion
 * are the same; the game's frames are read with the 2_10_10_10 descriptors. The self-check then has no UI mark to
 * count (a 2-bit alpha): it agrees by the brightness alone, the layer's raised to 0.45 for the frame's PQ curve
 * (UI_HDR, shaders/motion/uihud.comp). A change between 8 and 10 bits forgets what the checks of the other format
 * earned or cost (the runs and the distrust). The HUD check's tests by the game's 8-bit mark do not decide with 10-bit buffers (his 10-bit HUD
 * check, the rim tests, is not ported; the 10-bit resolve keeps the minimap by its place, shaders/motion/hdr.glsl).
 * Its half 0 runs there all the same: for the travel cue (ps5-mvfg's TEST 5V: the shadow hold only while the player
 * travels over the ground, shaders/common/ng_hud.glsl drive_next), for the element boxes' holds, and for the
 * minimap's size (NG's own), which it reads there from the newer game frame's mask in place of the mark: in every
 * frame the mask pass ran in (UI_MASK_B), also while the self-check has not agreed or the frame before has no masks.
 * With no layer in use (none found, ui_masks 0) nothing tells a Large minimap from a Default one with 10-bit buffers:
 * the Default panel's place stays (shaders/common/ng_hud.glsl hud_large_hold). The last vote is held over the frames
 * that cannot vote, HUD_HOLD of the check's game frames at most, also across a time the check did not run in (after
 * which the layer is dropped: GAP_DROP, IDLE_DROP below), and POST's 10-bit pass takes the same size for the box it does not sharpen (core/post.c post_hud_answer).
 *
 * The passes run where ps5-mvfg runs them: the mask pass and its check first in the frame (its early timing), the
 * HUD check and UI motion after the field and before the resolves, the Guard after them.
 */
#include "core.h"
#include "motion_flags.h"

extern const uint8_t ng_motion_ui_mask[], ng_motion_ui_mask_end[], ng_motion_ui_check[], ng_motion_ui_check_end[],
    ng_motion_ui_hud0[], ng_motion_ui_hud0_end[], ng_motion_ui_hud1[], ng_motion_ui_hud1_end[], ng_motion_ui_motion0[],
    ng_motion_ui_motion0_end[], ng_motion_ui_motion1[], ng_motion_ui_motion1_end[];

/* shaders/common/ng_ui.glsl */
#define MW        (NG_UI_WIDTH / 32u)
#define MN        (MW * NG_UI_HEIGHT)
#define SAMP_OFF  (6u * MN)
#define TN        (120u * 68u)
#define TM_OFF    (SAMP_OFF + 3u * 4096u)
#define TL_OFF    (TM_OFF + 2u * TN)
#define BUF_WORDS (TL_OFF + 3u * TN * 8u)
#define ST_WORDS  32u
#define ST_HUD    0u
#define ST_MO     8u
#define ST_MO_HAD 9u
#define ST_COUNT  10u
#define RES_WORDS 256u
#define RES_STAMP 0u
#define RES_COUNT 1u
#define RES_SUMS  33u
_Static_assert((ST_WORDS + 4 * RES_WORDS) * 4 <= UI_STATE_BYTES, "UI state size");
_Static_assert(OFF_UI + 8 * UI_PLACE_STEP <= OFF_UI_STATE && OFF_UI_STATE + UI_STATE_BYTES <= OFF_UI_DUMMY &&
               OFF_UI_DUMMY + 0x100 <= OFF_UI_CODE, "UI layout");
_Static_assert(0x100 + UI_COUNT * TABLE2_STEP <= UI_PLACE_STEP, "UI tables");
/* the region 0xd0000 .. 0xeffff against its neighbours in NG's GPU block: POST's ring (core/post.c: RING 4) below,
 * HDR's places (0x100000 .. 0x13ffff) and FSR3's (0x140000 .. 0x19ffff) above, MOTION's ring further below */
_Static_assert(OFF_POST + 0x100 + FRAME_RING * POST_RING_STEP <= OFF_UI, "POST's ring runs into the UI places");
_Static_assert(OFF_UI_END <= OFF_HDR_TABLE && OFF_UI_END <= OFF_FSR3_CODE, "the UI region runs into HDR's or FSR3's places");
_Static_assert(OFF_UI_END <= GPU_BYTES_WANT, "the UI region is outside NG's GPU block");

#define UI_MASKS  1u /* ng_ui.glsl */
#define UI_EXACT  2u
#define UI_MOTION 4u
#define UI_TINT   8u
#define UI_HUD    16u
#define UI_ALWAYS 32u
#define UI_BOXES  64u  /* hud_fix 4, 10-bit buffers without the exact masks: the element boxes (uihud.comp half 1) */
#define UI_MARKS_ONLY 128u /* hud 0 with no layer in use: the minimap's place rules without the check's answer */
#define UI_HDR    256u /* 10-bit buffers: the self-check by brightness alone (uihud.comp) */
#define UI_MAP_HOLD 512u   /* hud_fix 2: the HUD check's "minimap up" held (shaders/common/ng_hud.glsl) */
#define UI_NEARHUD_SKIP 1024u /* hud_fix 8: the resolve's HUD corners skipped with the exact masks too (as before 5Y) */
#define UI_MASK_B 2048u     /* B's masks are this game frame's: the HUD check's size vote with 10-bit buffers (uihud.comp) */
#define UI_COMPASS_BOX 4096u /* hud_fix 16, 10-bit buffers without the exact masks: the compass held by its box (hdr.glsl) */
/* the flags the setting hud_fix sets are core/motion_flags.h's: the same bits as these */
_Static_assert(MOTION_UI_HUD == UI_HUD && MOTION_UI_EXACT == UI_EXACT && MOTION_UI_BOXES == UI_BOXES &&
               MOTION_UI_MAP_HOLD == UI_MAP_HOLD && MOTION_UI_NEARHUD_SKIP == UI_NEARHUD_SKIP &&
               MOTION_UI_COMPASS_BOX == UI_COMPASS_BOX, "hud_fix's flags");
#define HUD_GROUPS 128u /* uihud.comp half 1's work groups of 8 x 8 (shaders/common/ng_hud.glsl, tests/host/hud_test.c) */
#define AGREE_ON  2u  /* checks that agree, with no disagreeing one between: the masks on */
#define GAP_DROP  8u  /* game frames MOTION did not plan (FSR3, a pause, its memory taken anew): the layer is dropped */
/* The self-check's verdicts (check_read). Testers' reports of 1.0.0-beta7 (five base PS5s, all with 10-bit buffers,
 * 2026-12-14 to 12-16): the right layer, remembered and agreeing in 64 to 92 % of the checks, was turned off 82 times
 * by checks whose r was 0.62 to 0.92 (most 0.80 to 0.90, often on a dozen points: 12 of them at r 0.872 kept the masks
 * off for minutes in one room), and stayed off until two checks in a row reached 0.90 again: up to 9.9 % of the added
 * frames ran by the HUD rules instead, with subtitles and the HUD breaking up. No check of a right layer read under
 * 0.6 (R_WRONG is 0.5). A wrong image gives r about 0 on many points. So there are three answers now, not two:
 *   agree     r 0.90 or more (8-bit: and 4 of 5 points carry the game's UI mark), as before;
 *   disagree  STRONG_POINTS points or more, and r under R_WRONG (8-bit: or under half the points marked): the layer
 *             and the frame have nothing to do with each other;
 *   unsure    everything between: it changes no run (as "too little UI").
 * Off after DISAGREE_OFF disagreeing checks with no agreeing one between (unsure ones between do not count either
 * way), and for a proven layer (PROVEN_AT agreeing checks since its words were taken) only after PROVEN_OFF of
 * them: about a second of them. The proof is the layer's in use: it ends when the layer is dropped (a remake of the
 * game's images, a menu, a rest: the same words may name another image after it) and when the checks turn it off.
 * One kind of unsure check is kept count of (the review of this, 2026-12-19): the reading of a disagreement on fewer
 * than STRONG_POINTS points (r under R_WRONG, or in 8-bit under half the points marked). A wrong image in a
 * remembered layer's words, on at once, read so on a dozen points for a whole session and nothing turned it off.
 * Each such check counts one up, each other unsure check (some correlation, and the marks not against it) one down,
 * an agreeing one sets the count to 0: at WEAK_OFF the masks go off (WEAK_OFF_PROVEN for a proven layer), 5 and 20
 * seconds of nothing else. The testers' right layers above read 0.62 and more on their dozen points: they count
 * down. What is left as it is: a wrong image that reads between R_WRONG and R_AGREE check after check stays on */
#define DISAGREE_OFF 3u
#define PROVEN_OFF 30u
#define PROVEN_AT 8u
#define WEAK_OFF 150u
#define WEAK_OFF_PROVEN 600u
#define STRONG_POINTS 32u
#define R_AGREE 0.90f
#define R_WRONG 0.50f
#define FLAT_FRAME 4.0f /* the frame's brightness at the points: a variance under 2 of 255, squared */
#define LOOK_AGAIN 120u /* checks in a row without agreement while off: the layer is dropped, the loader looks again */
#define IDLE_DROP 2u    /* flips in a row without a call of the game's upscaler (scene.c's SCENE_STALE_RUN: a menu): the
                         * layer is dropped. The game may make its images anew there, and motion.c cannot see it */

/* the block of shaders/common/ng_ui.glsl (std140) */
struct ui_block {
    uint32_t flags, frame, mask_b, mask_a;
    uint32_t list, ntimes;
    float t0, t1;
    int32_t render_w, render_h;
    float to_render;
    uint32_t snap_b;
    int32_t display_w, display_h;
    uint32_t samp_b, result;
};
_Static_assert(sizeof(struct ui_block) == UBO_BYTES, "UI block size");

static const struct ngs_header *sh[UI_COUNT];
static uint32_t code_off[UI_COUNT];
static int fit;                      /* the UI shaders are in place */
static int set_up;                   /* ui_start ran: the state and the zeros are written */
static uint8_t *buf;                 /* its own memory (ui_take), 0 = none */
static uint32_t layer[8], seen_gen;  /* the layer's words in use */
static int have;
static int layer_known;              /* the words in use were confirmed in an earlier session (the loader's list) */
static int distrust;                 /* such a layer disagreed in this session: it waits for an agreeing check again
                                      * (ps5-mvfg's g_fg_uim_distrust) */
static int layer_proven;             /* the words in use earned PROVEN_AT agreeing checks since they were taken */
static uint32_t agree_here;          /* agreeing checks of the words in use since they were taken */
static uint32_t mask_of[3];          /* the game frame whose masks each slot holds (0 = none) */
static uint32_t check_of[4];         /* the game frame whose self-check each result slot holds (0 = none) */
static uint32_t agree_run, disagree_run, fail_run;
static uint32_t weak_run;            /* weak disagreeing checks over the other unsure ones (WEAK_OFF) */
static uint32_t last_frame;          /* the game frame ui_frame last ran in (0 = none) */
static uint32_t idle_run;            /* flips in a row without a call of the game's upscaler */
static uint32_t exact_before;        /* UI_EXACT in the last game frame with added frames (status: hud_frames=) */

/* this frame, from ui_frame to the last ui_bind */
static uint32_t now, flags, count, cur, render_w, render_h, slot_b, slot_a, check_slot;
static int real, ten;                /* ten: 10-bit display buffers (core/hdr.c) */
static int ten_before;               /* ten at the frame before: a change turns the masks off */
static int called;                   /* the game called its upscaler since the last flip: only then the mask pass */
static uint64_t older_at, newer_at, snap_at, snap_len;

static struct ng_ui *block_ui(void)
{
    return (struct ng_ui *)((uint8_t *)g + NG_UI_OFFSET);
}

static uint32_t *state_words(void)
{
    return (uint32_t *)(gpu + OFF_UI_STATE);
}

const struct ngs_header *ui_shader(uint32_t i)
{
    return sh[i];
}

uint64_t ui_code_at(uint32_t i)
{
    return (uint64_t)(uintptr_t)gpu + OFF_UI_CODE + code_off[i];
}

uint64_t ui_table(uint32_t place, uint32_t i)
{
    return (uint64_t)(uintptr_t)gpu + OFF_UI + place * UI_PLACE_STEP + 0x100 + i * TABLE2_STEP;
}

static uint8_t *place_block(uint32_t place)
{
    return gpu + OFF_UI + place * UI_PLACE_STEP;
}

/* an entry of a table, when the shader has that binding (a shader the compiler took a binding out of skips it) */
static void put_entry(uint8_t *table, const struct ngs_header *s, uint32_t binding, const uint32_t *entry, uint32_t bytes)
{
    const struct ngs_binding *b = ng_shader_binding(s, binding);
    if (b && b->stride == bytes)
        copy(table + b->offset, entry, bytes);
}

static void put_buffer(uint8_t *table, const struct ngs_header *s, uint32_t binding, uint64_t at, uint64_t bytes)
{
    uint32_t entry[4];
    ng_desc_storage_buffer(entry, at, (uint32_t)bytes);
    put_entry(table, s, binding, entry, 16);
}

static void put_block(uint8_t *table, const struct ngs_header *s, uint32_t binding, const uint8_t *at)
{
    uint32_t entry[4];
    ng_desc_uniform_buffer(entry, (uint64_t)(uintptr_t)at, UBO_BYTES);
    put_entry(table, s, binding, entry, 16);
}

static void put_frame(uint8_t *table, const struct ngs_header *s, uint32_t binding, uint64_t address)
{
    uint32_t entry[12];
    struct ng_image image;
    ng_image_tiled(&image, hdr_format(), shown_w, shown_h); /* the game's frames: 8 or 10 bits a channel */
    image.address = address;
    ng_desc_sampled_image(entry, &image, NG_NEAREST);
    put_entry(table, s, binding, entry, 48);
}

/* the game's layer by its own words (they name its layout and compression data); the sampler's words are NG's */
static void put_layer(uint8_t *table, const struct ngs_header *s, uint32_t binding)
{
    uint32_t entry[12];
    struct ng_image image;
    ng_image_tiled(&image, NG_FMT_RGBA8, NG_UI_WIDTH, NG_UI_HEIGHT);
    ng_desc_sampled_image(entry, &image, NG_NEAREST);
    copy(entry, layer, 32);
    put_entry(table, s, binding, entry, 48);
}

/* What each UI shader's bindings must be (16: a block or a buffer, 48: an image read): MOTION writes them so */
static int binding_fits(const struct ngs_header *s, const uint8_t *stride, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        const struct ngs_binding *b = ng_shader_binding(s, i);
        if (b && b->stride != stride[i])
            return 0;
    }
    return 1;
}

/* At MOTION's start. 0: NG's GPU block has no room for this file's places, or the resolve or the Guard do not have
 * the UI bindings it writes (MOTION cannot run: they would name memory that is not NG's). The UI passes themselves
 * are optional: with a shader that does not fit they stay off. */
int ui_start(const struct ngs_header *resolve, const struct ngs_header *guard_apply)
{
    static const uint8_t res_stride[10] = { 16, 48, 48, 16, 16, 16, 32, 16, 16, 16 };
    static const uint8_t guard_stride[8] = { 16, 0, 16, 48, 48, 32, 16, 16 };
    if (g->gpu_bytes < OFF_UI_END)
        return 0;
    for (uint32_t i = 7; i < 10 && resolve; i++) { /* resolve 0: FSR3's start (ui_fsr3_start), its resolve has none */
        const struct ngs_binding *b = ng_shader_binding(resolve, i);
        if (!b || b->stride != res_stride[i])
            return 0;
    }
    for (uint32_t i = 6; i < 8 && guard_apply; i++) {
        const struct ngs_binding *b = ng_shader_binding(guard_apply, i);
        if (b && b->stride != guard_stride[i])
            return 0;
    }
    /* zeros to bind while there is no layer, and the state the passes keep */
    for (uint32_t i = 0; i < 0x100; i += 4)
        *(uint32_t *)(gpu + OFF_UI_DUMMY + i) = 0;
    for (uint32_t i = 0; i < UI_STATE_BYTES / 4; i++)
        state_words()[i] = 0;
    flush(gpu + OFF_UI_STATE, UI_STATE_BYTES);
    flush(gpu + OFF_UI_DUMMY, 0x100);

    static const uint8_t *const files[UI_COUNT] = { ng_motion_ui_mask, ng_motion_ui_check, ng_motion_ui_hud0,
                                                    ng_motion_ui_hud1, ng_motion_ui_motion0, ng_motion_ui_motion1 };
    static const uint8_t *const ends[UI_COUNT] = { ng_motion_ui_mask_end, ng_motion_ui_check_end, ng_motion_ui_hud0_end,
                                                   ng_motion_ui_hud1_end, ng_motion_ui_motion0_end, ng_motion_ui_motion1_end };
    /* binding by binding: the block, then images (48) or buffers (16) */
    static const uint8_t strides[UI_COUNT][6] = {
        { 16, 48, 16, 0, 0, 0 },    /* mask: block, layer, buffer */
        { 16, 48, 48, 16, 16, 0 },  /* check: block, older, newer, buffer, state */
        { 16, 48, 48, 16, 16, 16 }, /* hud0: and the snapshot (the travel cue) */
        { 16, 48, 48, 16, 16, 0 },  /* hud1 */
        { 16, 16, 16, 16, 0, 0 },   /* motion0: block, buffer, snapshot, state */
        { 16, 16, 16, 16, 0, 0 },   /* motion1 */
    };
    fit = 0;
    set_up = 1;
    uint32_t at = 0;
    for (uint32_t i = 0; i < UI_COUNT; i++) {
        sh[i] = (const struct ngs_header *)files[i];
        const struct ngs_binding *b = ng_shader_binding(sh[i], 0);
        if (ng_shader_check(files[i], (uint32_t)(ends[i] - files[i])) != 0 || !b || b->stride != 16 ||
            sh[i]->table_bytes > TABLE2_STEP || sh[i]->address32_hi != shader->address32_hi ||
            !binding_fits(sh[i], strides[i], 6))
            return 1;
        code_off[i] = at;
        at += (sh[i]->code_bytes + MOTION_CODE_ALIGN - 1) & ~(MOTION_CODE_ALIGN - 1);
    }
    if (at > OFF_UI_END - OFF_UI_CODE)
        return 1;
    for (uint32_t i = 0; i < UI_COUNT; i++) {
        copy((void *)(uintptr_t)ui_code_at(i), (const uint8_t *)sh[i] + sh[i]->header_bytes, sh[i]->code_bytes);
        flush((void *)(uintptr_t)ui_code_at(i), sh[i]->code_bytes);
    }
    fit = 1;
    return 1;
}

/* The buffer of the masks and UI motion, from the game's free direct memory, as motion.c takes its own: only once the
 * loader names a layer, so a game whose layer is never found keeps those bytes and MOTION's memory is what it was
 * without this file. 0: the game keeps what it needs, or the system refused (MOTION runs on, without masks). Once
 * taken it stays until the stop: the stub gives it back with MOTION's (struct ng_shared: uimask_base). */
static int ui_take(void)
{
    if (buf)
        return 1;
    if (!g->fn_alloc_direct || !g->fn_map_direct)
        return 0;
    const uint64_t bytes = ((uint64_t)BUF_WORDS * 4 + GPU_ALIGN - 1) & ~(uint64_t)(GPU_ALIGN - 1);
    uint64_t free_bytes = 0;
    int64_t free_at = 0, phys = 0;
    if (g->fn_avail_direct &&
        ((avail_fn)g->fn_avail_direct)(0, (int64_t)g->direct_end, GPU_ALIGN, &free_at, &free_bytes) == 0 &&
        free_bytes < bytes + MOTION_RESERVE)
        return 0;
    int32_t rc = -1;
    for (int32_t type = 0; type <= 12 && rc != 0; type += 12)
        rc = ((alloc_fn)g->fn_alloc_direct)(0, (int64_t)g->direct_end, bytes, GPU_ALIGN, type, &phys);
    if (rc != 0)
        return 0;
    void *at = 0;
    if (((map_fn)g->fn_map_direct)(&at, bytes, 0x33, 0, phys, GPU_ALIGN) != 0 || !at) {
        if (g->fn_release_direct)
            ((release_fn)g->fn_release_direct)(phys, bytes);
        return 0;
    }
    g->uimask_phys = (uint64_t)phys, g->uimask_bytes = bytes;
    g->uimask_base = (uint64_t)(uintptr_t)at; /* last: from here on the stub gives it back at the stop */
    buf = at; /* new memory holds no masks */
    mask_of[0] = mask_of[1] = mask_of[2] = 0;
    state_words()[ST_MO] = state_words()[ST_MO_HAD] = 0;
    flush(state_words(), 64);
    return 1;
}

/* On the render thread, after the snapshot: where its command words go on (common/ng_ui.h). The loader reads them
 * from there a few frames later */
void ui_note(const uint32_t *up, const uint32_t *down)
{
    struct ng_ui *u = block_ui();
    if (u->magic != NG_UI_MAGIC)
        return;
    const uint32_t seq = u->note_seq & ~1u;
    u->note_seq = seq + 1;
    __asm__ volatile("" ::: "memory");
    struct ng_ui_start *s = &u->start[(seq / 2) % NG_UI_STARTS];
    s->at = (uint64_t)(uintptr_t)up;
    s->words = (uint32_t)(down - up);
    s->frame = seq / 2;
    __asm__ volatile("" ::: "memory");
    u->note_seq = seq + 2;
}

static void drop(struct ng_ui *u)
{
    have = 0, layer_known = 0, layer_proven = 0;
    u->used_gen = 0;
    u->on = 0;
    mask_of[0] = mask_of[1] = mask_of[2] = 0;
    check_of[0] = check_of[1] = check_of[2] = check_of[3] = 0;
    agree_run = disagree_run = fail_run = agree_here = weak_run = 0;
}

/* The layer's words may name an image that is gone: dropped, and the words the loader has handed over so far are not
 * taken either (they may be from before). The loader is asked to look again in the render thread's words from now on,
 * and to prove the image readable again, before anything reads it. why: NG_UI_DROP_*, counted for status.txt when a
 * layer was in use (struct ng_ui drops) */
static void forget(struct ng_ui *u, uint32_t why)
{
    if (u->magic != NG_UI_MAGIC)
        return;
    if (have && ng_ui_drop_count(u->drops, why) < 255u)
        u->drops += 1u << (why * 8u);
    drop(u);
    seen_gen = u->gen & ~NG_UI_GEN_BUSY; /* one being written now is from before as well */
    /* where the render thread's notes were at the drop, for the loader: the notes after it are of frames after the one
     * that showed the remake (or of the game's frames after a menu, which notes none). The three stores in this order,
     * so a loader that reads the new `want` and then these two finds the mark of that drop or of a later one */
    const uint32_t want = u->want + 1;
    u->drop_note = (u->note_seq & ~1u) / 2;
    u->drop_want = want;
    u->want = want; /* and words from a walk the loader began before this are refused by their gen_want */
}

/* motion.c: the game made its images anew (its motion or depth image's words changed). Before any way out of that
 * frame: nothing of this file reads the old layer again */
void ui_remade(void)
{
    forget(block_ui(), NG_UI_DROP_REMADE);
}

/* motion.c: MOTION's stage ends or pauses */
void ui_rest(void)
{
    forget(block_ui(), NG_UI_DROP_REST);
    last_frame = 0;
}

/* the layer's size from its words (as motion.c's words_size) */
static int layer_fits(const uint32_t *w)
{
    const uint32_t width = ((w[2] & 0xfffu) << 2 | w[1] >> 30) + 1, height = (w[2] >> 14 & 0x3fffu) + 1;
    return width == NG_UI_WIDTH && height == NG_UI_HEIGHT && (w[0] || (w[1] & 0xffu));
}

static float root(float x)
{
    float r = x > 1.0f ? x : 1.0f;
    for (int i = 0; i < 24; i++)
        r = 0.5f * (r + x / r);
    return r;
}

/* a self-check's answer (ps5-mvfg's mvfg_after_chain): too little to judge, agreeing, disagreeing or unsure (the
 * rules: above, at DISAGREE_OFF) */
static void check_read(struct ng_ui *u, const uint32_t *res, int hdr)
{
    uint32_t nset = 0, ngood = 0;
    float s[5] = { 0, 0, 0, 0, 0 };
    for (uint32_t i = 0; i < 32; i++) {
        nset += res[RES_COUNT + i] >> 16;
        ngood += res[RES_COUNT + i] & 0xffffu;
        for (uint32_t k = 0; k < 5; k++) {
            float f;
            copy(&f, &res[RES_SUMS + i * 5 + k], 4);
            s[k] += f;
        }
    }
    const float n = nset ? (float)nset : 1.0f;
    const float vx = s[2] / n - (s[0] / n) * (s[0] / n), vy = s[3] / n - (s[1] / n) * (s[1] / n);
    const float cov = s[4] / n - (s[0] / n) * (s[1] / n);
    const float r = vx > 0 && vy > 0 ? cov / root(vx * vy) : 0;
    u->checks++;
    u->last_points = (nset > 0xffffu ? 0xffffu : nset) | (ngood > 0xffffu ? 0xffffu : ngood) << 16;
    u->last_r = (int32_t)(r * 1000.0f);
    /* nothing to compare: under 8 points, UI of one brightness, or a frame of one brightness under it (the game's
     * fades to black with the HUD still in its layer: r is 0 there for the right layer too, and three such frames
     * turned the masks off before) */
    const int flat = nset < 8 || vx < 100.0f || vy < FLAT_FRAME;
    const int marked = hdr || (uint64_t)ngood * 5 >= (uint64_t)nset * 4; /* 10-bit: no mark to count */
    const int unmarked = !hdr && (uint64_t)ngood * 2 < nset;
    if (flat) {
        u->few++;
    } else if (r >= R_AGREE && marked) {
        u->agree++; /* the loader remembers these words (loader/uiscan.c) */
        disagree_run = 0, fail_run = 0, weak_run = 0;
        if (agree_here < PROVEN_AT && ++agree_here == PROVEN_AT)
            layer_proven = 1;
        if (++agree_run >= AGREE_ON)
            u->on = 1, distrust = 0;
        return;
    } else if (nset >= STRONG_POINTS && (r < R_WRONG || unmarked)) {
        u->disagree++;
        agree_run = 0;
        if (++disagree_run >= (layer_proven ? PROVEN_OFF : DISAGREE_OFF) && u->on) {
            u->on = 0, distrust = 1; /* on again only after AGREE_ON agreeing checks */
            layer_proven = 0, agree_here = 0; /* and proven only by PROVEN_AT new ones */
        }
    } else {
        u->unsure++; /* as too little: no run changes */
        /* but the reading of a disagreement, on too few points to be one, is not kept on for good */
        if (!(r < R_WRONG || unmarked)) {
            weak_run -= weak_run > 0;
        } else if (++weak_run >= (layer_proven ? WEAK_OFF_PROVEN : WEAK_OFF)) {
            weak_run = 0;
            if (u->on) {
                u->on = 0, distrust = 1;
                layer_proven = 0, agree_here = 0;
            }
        }
    }
    if (++fail_run >= LOOK_AGAIN) {
        fail_run = 0;
        /* the loader looks again. What it had is not kept in use meanwhile: the loader proves readable only words
         * the core says it reads, and these may be an image the game has let go (the masks are off anyway) */
        if (!u->on)
            forget(u, NG_UI_DROP_UNSURE);
    }
}

/* Once per game frame, before motion.c plans its passes. remade: the game made its images anew this frame; is_called:
 * the game called its upscaler since the last flip. */
void ui_frame(int is_real, int remade, int is_called, uint32_t added, uint32_t snap_cur, uint32_t rw, uint32_t rh, uint64_t older, uint64_t newer, const uint8_t *snap, uint64_t snap_bytes)
{
    struct ng_ui *u = block_ui();
    now = (uint32_t)g->flips;
    if (!now)
        now = 1; /* 0 marks "none" */
    real = is_real, called = is_called, count = added, cur = snap_cur, render_w = rw, render_h = rh;
    older_at = older, newer_at = newer, snap_at = (uint64_t)(uintptr_t)snap, snap_len = snap_bytes;
    /* The mask pass reads the game's image by the game's own words, so the layer is used only while every one of these
     * holds: the setting ui_masks (a user setting: 0 plans no pass that reads the layer, in every build), and MOTION
     * seeing every remake of the game's images: it looks every frame (a gap: they may have been made anew unseen), and
     * the game calls its upscaler (without calls, in a menu, its images' words are not seen: IDLE_DROP) */
    ten = hdr_format() == NG_FMT_RGB10A2;
    if (ten != ten_before) {
        /* 8 to 10 bits or back (ps5-mvfg: "the output changed"): the masks off until the check agrees in the new one;
         * the checks still out were made in the other */
        ten_before = ten;
        u->on = 0;
        check_of[0] = check_of[1] = check_of[2] = check_of[3] = 0;
        agree_run = disagree_run = fail_run = 0;
        distrust = 0; /* earned by checks made in the other format (the buffer test's frames before the path changed) */
    }
    const int gap = last_frame && now - last_frame > GAP_DROP;
    last_frame = now;
    idle_run = called ? 0 : idle_run < IDLE_DROP ? idle_run + 1 : idle_run;
    const int idle = idle_run >= IDLE_DROP;
    const int wanted = fit && u->magic == NG_UI_MAGIC && NG_SW(&cfg, ui_masks);
    if ((have && (remade || !wanted || idle)) || gap) /* named anew, and proven readable anew, before it is read again */
        forget(u, remade ? NG_UI_DROP_REMADE : idle && wanted ? NG_UI_DROP_MENU : NG_UI_DROP_REST);
    const uint32_t gen = u->gen;
    if (wanted && !idle && gen != seen_gen && !(gen & NG_UI_GEN_BUSY)) {
        __asm__ volatile("" ::: "memory");
        uint32_t w[8];
        for (uint32_t i = 0; i < 8; i++)
            w[i] = u->words[i];
        const uint32_t from_want = u->gen_want, known = u->known;
        __asm__ volatile("" ::: "memory");
        if (u->gen == gen) { /* not torn: the loader marks gen busy before it writes the words */
            seen_gen = gen;
            drop(u); /* new words (or none: the image is gone) replace the old at once */
            /* the buffer is taken with the first layer named; without it the layer is not used (no_room) */
            const int named = gen && from_want == u->want && layer_fits(w);
            if (named && !ui_take())
                u->no_room++;
            else if (named) {
                copy(layer, w, sizeof layer);
                have = 1, layer_known = known == 1;
                u->used_gen = gen;
                u->on = 0; /* until the check agrees in this session, or the next lines */
            }
        }
    }
    /* a layer confirmed in an earlier session or earlier in this one (these exact words: the loader's uimask-ok list,
     * written at the first agreeing check) is used at once and the self-checks go on: disagreeing checks turn it off for this session (distrust: the rules
     * at DISAGREE_OFF), and "too little UI" never does (ps5-mvfg; the owner's Pro 2026-12-10: 3,404 of 3,623 checks said too little with the HUD mostly hidden,
     * and the masks were on 249 frames of 5,150 while they waited for two agreeing in a row). With 10-bit buffers too:
     * the layer is RGBA8 either way and its words the same (ps5-mvfg kept a list per mode; the owner's Pro, HDR, the same
     * day: the masks on in half the frames, each drop waiting for two agreeing checks again) */
    if (have && layer_known && !u->on && !distrust)
        u->on = 1;

    /* the self-checks of earlier frames: their counts are in NG's memory a few frames later */
    for (uint32_t r = 0; r < 4; r++) {
        if (!check_of[r] || now - check_of[r] < 3)
            continue;
        const uint32_t *res = state_words() + ST_WORDS + r * RES_WORDS;
        flush(res, RES_WORDS * 4); /* the GPU wrote them: the CPU's copy of those lines goes */
        if (res[RES_STAMP] == check_of[r])
            check_read(u, res, ten);
        else if (now - check_of[r] < 8)
            continue;
        check_of[r] = 0;
    }
    {
        const uint32_t *st = state_words();
        flush(st, ST_WORDS * 4);
        /* bit 2: the Large minimap panel (ng_hud.glsl HUD_LARGE); 8..14 its hold counter, 15.. the size's last look
         * (ng_ui.glsl ST_SIZE), for status.txt */
        u->hud = (st[ST_HUD] >> 5 ? st[ST_HUD] & 7u : 8u) | (st[19] > 127u ? 127u : st[19]) << 8 | (st[20] & 0xffff8000u);
        /* MOTION's answer for POST's 10-bit pass (the minimap's size, core/post.c). MOTION's frames alone (they pass
         * a snapshot): FSR3's check writes its own tags, and core/fsr3.c tells POST those */
        if (snap_at)
            post_hud_answer(st[ST_HUD], now);
        for (uint32_t i = 0; i < 4; i++)
            u->tiles[i] = st[ST_COUNT + (i == 0 ? 2 : i == 1 ? 1 : i == 2 ? 3 : 0)];
    }

    /* this frame's masks into the slot of the oldest; with the slot before holding the frame before, both are there.
     * Only in a frame in which the game called its upscaler: in one without, a remake of its images is not seen */
    flags = 0;
    if (have && called) {
        slot_b = now % 3, slot_a = (now - 1) % 3;
        mask_of[slot_b] = now;
        check_slot = now % 4;
        check_of[check_slot] = now;
        u->mask_frames++;
        /* B's masks alone: the mask pass of this frame writes them (ui_passes plans it under these very conditions,
         * first in the frame, behind a barrier), whatever A's slot holds and the self-check says. The HUD check's
         * half 0 reads the minimap's size from them with 10-bit buffers */
        flags |= UI_MASK_B;
        if (mask_of[slot_a] == now - 1) {
            flags |= UI_MASKS;
            if (u->on)
                flags |= UI_EXACT;
            if (u->on && !real)
                flags |= UI_MOTION;
        }
        if (flags & UI_MOTION)
            u->motion_frames++;
    }
    if (NG_SW(&cfg, hud) != 2)
        flags |= UI_HUD;
    if (NG_SW(&cfg, hud) == 1)
        flags |= UI_ALWAYS;
    /* hud 0 without a layer in use (none found, ui_masks 0, 10-bit buffers): the minimap's hold and reject rings run
     * by its place whatever the check says (NG's own: a check that misses keeps the rim's icons whole all the same);
     * the rest of its rules (the panel as a source, the panel and its rim from the nearer frame) by the HUD check, as
     * ps5-mvfg (shaders/common/ng_hud.glsl hud_map_rules; before, never without a layer) */
    if (NG_SW(&cfg, hud) == 0 && !have)
        flags |= UI_MARKS_ONLY;
    if (ten)
        flags |= UI_HDR;
    /* the setting hud_fix, the HUD rules' bits (core/motion_flags.h motion_hud_flags, which the host test of the
     * shaders shares): 4, on by default, ps5-mvfg's element boxes, only where his run them and NG's mark rules cannot
     * (10-bit buffers), and only while the exact masks do not hold the UI; 2 the check's "minimap up" held; 8
     * ps5-mvfg's nearhudskip, the undo of his TEST 5Y */
    flags |= motion_hud_flags(NG_SW(&cfg, hud_fix), ten, flags);
    /* status (hud_frames=): which HUD rules the added frames of this game frame ran by. MOTION's only: FSR3 (which
     * passes no snapshot) has HUD rules of its own */
    if (!real && snap_at) {
        const uint32_t exact_now = (flags & UI_EXACT) != 0;
        if (exact_now)
            u->hud_frames[0]++;
        else if (!(flags & UI_HUD))
            u->hud_frames[1]++;
        else if (ten)
            u->hud_frames[2]++;
        else if (flags & UI_ALWAYS)
            u->hud_frames[3]++;
        else if (flags & UI_MARKS_ONLY)
            u->hud_frames[4]++;
        else
            u->hud_frames[5]++;
        /* the masks on (the self-check agrees) but not both there this frame: a frame without them between frames with */
        if (!exact_now && u->on)
            u->exact_gaps++;
        if (exact_before && !exact_now)
            u->exact_drops++;
        exact_before = exact_now;
    }
    if (NG_SW(&cfg, ui_masks) == 2) /* the masks made visible, in every build (ps5-mvfg's uimaskdebug) */
        flags |= UI_TINT;
}

/* this added frame's block (place = MOTION's ring place, j = which added frame) */
static void write_block(uint32_t place, uint32_t j)
{
    struct ui_block b = { 0 };
    b.flags = flags, b.frame = now;
    b.mask_b = slot_b * 2 * MN, b.mask_a = slot_a * 2 * MN;
    b.list = j, b.ntimes = count;
    b.t0 = 1.0f / (float)(count + 1), b.t1 = 2.0f / (float)(count + 1);
    b.render_w = (int32_t)render_w, b.render_h = (int32_t)render_h;
    b.to_render = (float)render_w / (float)NG_UI_WIDTH;
    b.snap_b = cur;
    b.display_w = (int32_t)shown_w, b.display_h = (int32_t)shown_h;
    b.samp_b = SAMP_OFF + slot_b * 4096u;
    b.result = ST_WORDS + check_slot * RES_WORDS;
    copy(place_block(place), &b, sizeof b);
    flush(place_block(place), sizeof b);
}

/* one UI pass's table */
static void table_for(uint32_t place, uint32_t i)
{
    uint8_t *t = (uint8_t *)(uintptr_t)ui_table(place, i);
    const uint64_t buf_at = (uint64_t)(uintptr_t)buf, state_at = (uint64_t)(uintptr_t)gpu + OFF_UI_STATE;
    put_block(t, sh[i], 0, place_block(place));
    if (i == UI_MASK) {
        put_layer(t, sh[i], 1);
        put_buffer(t, sh[i], 2, buf_at, (uint64_t)BUF_WORDS * 4);
    } else if (i == UI_MOTION0 || i == UI_MOTION1) {
        put_buffer(t, sh[i], 1, buf_at, (uint64_t)BUF_WORDS * 4);
        put_buffer(t, sh[i], 2, snap_at, snap_len);
        put_buffer(t, sh[i], 3, state_at, UI_STATE_BYTES);
    } else {
        put_frame(t, sh[i], 1, older_at);
        put_frame(t, sh[i], 2, newer_at);
        put_buffer(t, sh[i], 3, buf ? buf_at : (uint64_t)(uintptr_t)gpu + OFF_UI_DUMMY, buf ? (uint64_t)BUF_WORDS * 4 : 0x100);
        put_buffer(t, sh[i], 4, state_at, UI_STATE_BYTES);
        if (i == UI_HUD0)
            put_buffer(t, sh[i], 5, snap_at, snap_len);
    }
    flush(t, TABLE2_STEP);
}

/* The UI passes of one stage of an added frame, their tables written. UI_FIRST is asked first for every added frame
 * (it writes the frame's block); UI_BEFORE_RESOLVE after the field, before the resolve. */
uint32_t ui_passes(uint32_t stage, uint32_t place, uint32_t j, struct ui_pass out[UI_COUNT])
{
    uint32_t n = 0;
    if (stage == UI_FIRST)
        write_block(place, j);
    if (!fit || j != 0)
        return 0;
    /* the only pass that reads the game's UI layer: with a layer in use, in a frame in which the game called its
     * upscaler, and the setting asked again here so that ui_masks 0 plans it in no case */
    if (stage == UI_FIRST && have && called && buf && NG_SW(&cfg, ui_masks)) {
        out[n++] = (struct ui_pass){ UI_MASK, MW, NG_UI_HEIGHT };
        out[n++] = (struct ui_pass){ UI_CHECK, 8, 8 };
    }
    if (stage == UI_BEFORE_RESOLVE && !real) {
        /* the setting hud 0 and 1 (1: it only writes "up"); by the 8-bit mark. With 10-bit buffers the travel cue
         * (ps5-mvfg runs his pass 7 there too), the element boxes' holds (UI_BOXES) and the minimap's size by B's
         * mask (UI_MASK_B): it reads no mark there */
        /* NG's own (ps5-mvfg has no Large panel): with the setting hud 2 it runs all the same while a UI layer is in
         * use, for the minimap's size alone. That answer (ST_HUD's HUD_LARGE) is read whatever the HUD rules are: by
         * UI motion for the box it holds still (shaders/motion/uimotion.comp), by POST's 10-bit pass for the box it
         * does not sharpen (post_hud_answer in ui_frame), and by the resolve for the corner its vehicle rules and its
         * shadow hold stay out of. Without the check all three took the Default panel's box for the Large panel. Its
         * other answers stay unread there (the resolve's HUD rules are off without UI_HUD), and it writes no travel
         * cue then (uihud.comp): the shadow hold stays on, as with hud 2 and no layer */
        if ((flags & UI_HUD) || have)
            out[n++] = (struct ui_pass){ UI_HUD0, 1, 1 };
        /* half 1, the element boxes' votes: only where the game's mark cannot do their job (ps5-mvfg: HDR; hud_fix 4,
         * the default). After half 0, which clears the votes (each pass behind a barrier, motion.c) */
        if (flags & UI_BOXES)
            out[n++] = (struct ui_pass){ UI_HUD1, HUD_GROUPS * 8u, 8 };
        if (flags & UI_MOTION) {
            out[n++] = (struct ui_pass){ UI_MOTION0, 120, 68 };
            out[n++] = (struct ui_pass){ UI_MOTION1, 120, 68 };
        }
    }
    for (uint32_t i = 0; i < n; i++)
        table_for(place, out[i].shader);
    return n;
}

/* the UI bindings of the resolve or the Guard: the masks' buffer at `first`, the block after it, the state after that
 * (when the shader has it). Without a layer: zeros, and a block that says so */
void ui_bind(uint8_t *table, const struct ngs_header *s, uint32_t first, uint32_t place)
{
    put_buffer(table, s, first, buf ? (uint64_t)(uintptr_t)buf : (uint64_t)(uintptr_t)gpu + OFF_UI_DUMMY,
               buf ? (uint64_t)BUF_WORDS * 4 : 0x100);
    put_block(table, s, first + 1, place_block(place));
    put_buffer(table, s, first + 2, (uint64_t)(uintptr_t)gpu + OFF_UI_STATE, UI_STATE_BYTES);
}

/* FSR3 (core/fsr3.c) and the game's UI layer. ps5-mvfg shares its mask pass and the self-check with FSR3 (fsr3.inc:
 * mvfg.comp pass 11, pass 7 half 2), and its resolve holds the UI by the masks once they agree (fi_resolve bit 12), in
 * place of every hand-made HUD rule. FSR3 uses this file as MOTION does: ui_frame once per frame of the game it plans,
 * the passes of UI_FIRST (the mask pass and its check) first in that frame, in the UI place that follows its own ring
 * place, then ui_masks_now for its resolve. Not this file's passes for FSR3: UI motion (NG's reads MOTION's snapshot,
 * FSR3 has none: in a frame this file marks for it, ui_masks_now's `motion`, core/fsr3.c runs ps5-mvfg's PASS 13 on
 * its own vectors, shaders/fsr3/uimotion.comp, which writes the tiles and lists into this file's buffer and keeps its
 * frame numbers and counters in FSR3's tags, not in this file's state) and the HUD check (without the masks FSR3's
 * resolve keeps the game's UI by its alpha rule, as before; FSR3's own HUD check, shaders/fsr3/hud.comp, reads the
 * newer game frame's masks for the minimap's size with 10-bit frames: ui_mask_b_now).
 * 1: the setting ui_masks asks for the layer, the loader looks for one, and the UI passes are in place (the first call
 * puts them there). With ui_masks 0 nothing of FSR3's changes: no pass, no block word, and the bindings for the masks
 * (the resolve's, the HUD check's half 0's) get FSR3's own zeros, never read */
int ui_fsr3_start(void)
{
    if (!NG_SW(&cfg, ui_masks) || block_ui()->magic != NG_UI_MAGIC)
        return 0;
    if (!set_up && !ui_start(0, 0))
        return 0;
    return fit;
}

/* The newer game frame's masks alone, for a HUD check that is not MOTION's (FSR3's half 0, after ui_frame and the
 * passes of UI_FIRST; with 10-bit frames it reads the minimap's size from them, shaders/fsr3/hud.comp): there in every
 * frame the mask pass runs in, whatever the frame before's are and the self-check says. 0 = none this frame (nothing
 * is filled in); else mask_b, the buffer, and flags = UI_MASK_B */
int ui_mask_b_now(struct ui_masks *m)
{
    if (!(flags & UI_MASK_B) || !buf)
        return 0;
    *m = (struct ui_masks){ 0 };
    m->mask_b = slot_b * 2 * MN;
    m->flags = UI_MASK_B;
    m->at = (uint64_t)(uintptr_t)buf, m->bytes = (uint64_t)BUF_WORDS * 4;
    return 1;
}

/* this frame's masks for a resolve that is not MOTION's (FSR3, after ui_frame): 0 = none in use (nothing is filled in) */
int ui_masks_now(struct ui_masks *m)
{
    if (!(flags & UI_MASKS) || !buf)
        return 0;
    m->mask_b = slot_b * 2 * MN, m->mask_a = slot_a * 2 * MN;
    m->flags = flags & (UI_MASKS | UI_EXACT | UI_TINT);
    m->exact = (flags & UI_EXACT) != 0, m->tint = (flags & UI_TINT) != 0;
    m->motion = (flags & UI_MOTION) != 0;
    m->at = (uint64_t)(uintptr_t)buf, m->bytes = (uint64_t)BUF_WORDS * 4;
    return 1;
}
