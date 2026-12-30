/* fsr3.c - FSR3: the added frames from AMD FidelityFX FSR 3.1 frame interpolation and optical flow.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The method, the pass order and the numbers are ps5-mvfg's (Sword: native/m3b3/fsr3.inc, its "phase 2"; the shaders
 * are his native/m3b3/fsr3 shaders, adapted from the AMD FidelityFX SDK, MIT: shaders/fsr3/README.md). Each frame:
 *   prep     the game's motion and depth, at 1280x720: motion in 4K pixels, the nearest and the farthest depth of each
 *            cell (fi_mv_prep). On the game's render thread, right after its upscaler, as MOTION's snapshot: the
 *            game's motion image surely holds motion only then (core/motion.c). Three slots, one per game frame.
 *   at the flip, in his groups (a barrier only where a group ends; the passes of one group are independent):
 *     1  clear (the prep's bit 9, NG's own pass: shaders/fsr3/fi_mv_prep.comp CLEAR_ONLY), luma of B (480x270),
 *        the optical flow's keys cleared; the HUD check's half 0 (his mvfg.comp PASS 7: shaders/fsr3/hud.comp)
 *     2  B's motion scattered to the added frame's time: the keys (the nearest wins); luma 480 -> 240; the HUD
 *        check's half 1, the elements' votes
 *     3  ... the winners' motion into the field (1280x720); luma 240 -> 120
 *     4  the field's pyramid down, four levels in one pass, per added frame; optical flow search, level 2
 *     5  the next four levels; optical flow scale 2 -> 1
 *     6..13  the pyramid up (ps5-mvfg's mvfg.comp PASS 5: shaders/fsr3/up.comp), level 8 to 1, per added frame,
 *        each paired with one of: search 1, scale 1 -> 0, search 0, the optical flow field scattered, resolved
 *     14 the resolve at 3840x2160, one per added frame (fi_resolve, his SDR / hardware 10-bit variant)
 * His first block after a start, a missed frame or a cut (and a menu) shows the game's frame as it is; the luma of B is
 * made so that the next block can search.
 *
 * The game's UI layer (core/ui.c, ps5-mvfg's exact UI masks, which he shares with MOTION): with the setting ui_masks,
 * the mask pass and its self-check run first in each frame (MOTION's early timing; mvfg.comp passes 11 and 7 half 2),
 * and once the check agrees the resolve holds the UI by the masks of both game frames (his bit 12) in place of every
 * hand-made HUD rule. Without them the resolve keeps the game's UI by its own alpha rule (fi_resolve's ui_at, the same
 * rule as shaders/motion/ui.glsl), which his HUD flag turns on, and by the HUD check's answers (his pass 7 with his
 * FSR3's rules, ARC_HUD: shaders/fsr3/hud.comp): the minimap and the compass up, and which of the money, status bars,
 * vehicle popup, phone and notification boxes hold (it counts the vehicle stats panel's votes too, but the resolve
 * holds that panel only with his bit 30, hud_panels: opt-in in his since TEST 5U, not set here). It runs as his,
 * whenever the HUD flag is on (the setting hud 0 or 1), and its half 1 only with his element boxes (F_HUD_EXTRA).
 * NG's own: with the setting hud 2 its half 0 runs all the same while the game's UI layer is in use, for the minimap's
 * size alone (UI motion and POST's 10-bit pass read it).
 * UI motion (his mvfg.comp PASS 13: shaders/fsr3/uimotion.comp), as his: in a frame with added frames and the exact
 * masks, its two halves run after the field's last group and before the resolves, each behind a barrier, on frame B's
 * vectors (dm[slot]), core/ui.c's buffer and the tags; the resolves then get his bit 14 and draw UI that moves with
 * the world (a prompt, a marker over its object) where it is at the added frame's time. Without the exact masks no
 * pass runs and the bit stays off: the UI is held, as before.
 *
 * HDR (core/hdr.c): his hardware path (fsr3_hw_hdr_prepare). With 10-bit buffers the frames
 * the passes read and write (B's luma, the resolve's A, B and output) get the 2_10_10_10 descriptors: the GPU
 * decodes and encodes, the shaders are the same, and the resolve's bit 7 picks his 10-bit thresholds. His software
 * unpack (bit 0, the resolve variant resolve_sw) is only his way out when his driver cannot take the raw descriptors;
 * NG writes its own, so it is not used. A change of the path restarts the history (his g_fsr3_last_seq reset: its
 * frames are the other encoding), and while the buffer test has a change pending (hdr_pending) the game's frames are
 * shown as they are (his: no generated frame for that second).
 *
 * Memory. Every work image has a fixed size (his: 1280x720 field, 480x270 luma, 60x34 optical flow), so it is
 * counted once and taken from the game's free direct memory when FSR3 starts: about 36 MiB for one added frame, 50 MiB
 * for two (the mode "40 to 120"). It is held in struct ng_shared's motion_* fields (one generator holds work memory at
 * a time; the stub gives it back at the stop). A switch to another generator, or two added frames where it started
 * with one: core/show.c gives it back once nothing of it is in flight (fsr3_fits, fsr3_drop), and asked again FSR3
 * starts anew. Refused, or not usable (the shown size is not 4K, as his is fixed at 3840x2160): MOTION takes over
 * (fsr3_fallback, core/show.c).
 */
#include "core.h"

enum { S_LUMA, S_DOWN, S_SEARCH, S_SCALE, S_OF_CLEAR, S_OF_SCATTER, S_OF_RESOLVE, S_PREP, S_SKEYS, S_SWRITE, S_DOWN4,
       S_RESOLVE, S_CLEAR, S_UP, S_HUD0, S_HUD1, S_UIMO0, S_UIMO1, S_COUNT };
extern const uint8_t ng_fsr3_luma[], ng_fsr3_luma_end[], ng_fsr3_down[], ng_fsr3_down_end[], ng_fsr3_search[],
    ng_fsr3_search_end[], ng_fsr3_scale[], ng_fsr3_scale_end[], ng_fsr3_of_clear[], ng_fsr3_of_clear_end[],
    ng_fsr3_of_scatter[], ng_fsr3_of_scatter_end[], ng_fsr3_of_resolve[], ng_fsr3_of_resolve_end[], ng_fsr3_prep[],
    ng_fsr3_prep_end[], ng_fsr3_skeys[], ng_fsr3_skeys_end[], ng_fsr3_swrite[], ng_fsr3_swrite_end[], ng_fsr3_down4[],
    ng_fsr3_down4_end[], ng_fsr3_resolve[], ng_fsr3_resolve_end[], ng_fsr3_clear[], ng_fsr3_clear_end[], ng_fsr3_up[],
    ng_fsr3_up_end[], ng_fsr3_hud0[], ng_fsr3_hud0_end[], ng_fsr3_hud1[], ng_fsr3_hud1_end[], ng_fsr3_uimo0[],
    ng_fsr3_uimo0_end[], ng_fsr3_uimo1[], ng_fsr3_uimo1_end[];

/* shaders/fsr3/fsr3_block.glsl: his push constants (fsr3.inc struct fsr3_push), then the pass for the PC test */
struct fsr3_block {
    uint32_t flags, level, num_levels, dir;
    float t;
    uint32_t w, h, seq, rw, rh, pass;
    uint32_t mask_b, mask_a, ui; /* NG: the resolve's UI masks (core/ui.c ui_masks_now); 0 without */
    uint32_t pad[2];
};
_Static_assert(sizeof(struct fsr3_block) == UBO_BYTES, "fsr3 block size");

/* his sizes (fsr3.inc FSR3_*): the resolve and the field are fixed, the render size is read each frame */
#define OW 3840u
#define OH 2160u
#define MW 1280u
#define MH 720u
#define LW 480u
#define LH 270u
#define OF_LEVELS 3u
#define MV_LEVELS 10u /* mvfg.inc g_fg_lvl: 2560x1440 halved down to 5x3; FSR3 uses 1 (1280x720) to 9 */
#define STALE_RUN 2u  /* mvfg.inc FG_STALE_RUN: flips without a new snapshot before the motion counts as stale */
#define TAG_BASE 3u   /* frame tags start here, so that "the frame before" of the first is no wrapped number */
#define SLOTS 3u      /* his dm ring; the render thread is a frame ahead of the flip (core/motion.c SLOTS) */
/* The MV-corruption counters in the tags (shaders/fsr3/fsr3_mvc.glsl: a ring of 4 by the frame's tag, counted by the
 * frame's prep) and the count from which the resolve takes the frame's vectors as overwritten and makes its added
 * frames from the optical flow alone (fi_resolve.comp mvCorruptCur; both numbers are ps5-mvfg's) */
#define MVC_TAG 228u
#define MVC_BAD 64u
#define RING FRAME_RING /* core.h: core/show.c keeps fewer frames in flight */
/* The prep's block and table for each frame the render thread records, a ring of PREP_RING a set (a multiple of
 * SLOTS: place k always writes dm[k % SLOTS]). after_apply writes the block with the CPU when the frame is recorded,
 * and the GPU reads it only when it runs that frame: with SLOTS places, a render thread three frames ahead of the GPU
 * wrote a frame's block over (a later frame's tag and cut) before its prep ran. Sword's push constants are a block
 * of their own for each recorded dispatch, in the memory of the command buffer it is recorded in (his driver,
 * ps5vk_draw.c): kept until the GPU ran it. PREP_RING frames is that as far as a GPU lags behind the render thread */
#define PREP_RING (4u * SLOTS)
#define OFF_FSR3_PREP (OFF_FSR3_RING + RING * FSR3_RING_STEP) /* the blocks, then the tables from + 0x800 */
#define PLAN_MAX 48u
#define WORK_ALIGN 0x10000u

/* his resolve flags (fsr3.inc fsr3_record) */
#define F_HUD        4u          /* the HUD rules, and with them the alpha rule for the game's UI (his default: on) */
#define F_STALE      8u
#define F_10BIT      128u        /* bit 7: the frames are 10-bit (his g_fg_hdr; core/hdr.c) */
#define F_FIRST      16u
#define F_HUD_EXTRA  32u         /* his default: on */
#define F_HUD_ALWAYS 64u         /* his hudalways (the setting hud 1): the minimap and the compass held without the check */
#define F_ACTIVE     512u        /* also the prep's "clear the scatter's targets" */
#define F_UI_EXACT   4096u       /* bit 12: the exact UI masks of A and B (core/ui.c UI_EXACT): no HUD rule, UI held */
#define F_UI_TINT    8192u       /* bit 13: ui_masks 2: masked pixels magenta */
#define F_UI_MOVE    16384u      /* bit 14: UI motion's tiles are this frame's (his PASS 13 ran): the resolves only */
#define F_CUT        1024u
#define F_B_PREPPED  1048576u    /* bit 20: B's frame tag is this block's (B was prepped this frame) */
#define F_FILL_FIX   262144u     /* bit 18: on by default since his V0.10 TEST 3 */
#define F_SHADOW_EDGE 2097152u   /* bit 21: TEST 5J, on */
#define F_SHADOW_HOLD 134217728u /* bits 27..29: TEST 5S (Aznracer's PR #145), on */
#define F_CAR_RELIGHT 268435456u
#define F_CAR_ROAD   536870912u
#define FLAGS_ON (F_HUD | F_HUD_EXTRA | F_FILL_FIX | F_SHADOW_EDGE | F_SHADOW_HOLD | F_CAR_RELIGHT | F_CAR_ROAD)
/* NG's own (bit 16, free in his resolve): the shadow hold not on a thin thing passing over a still place (the setting
 * pan_fix, its bit 32; shaders/fsr3/fi_resolve.comp) */
#define F_PASSING    65536u
/* NG's own (bit 31, free in his resolve): the shadow hold's test with one sample only, as MOTION's FLAG_HOLD_LONE (the
 * setting hold_fix, its bit 8; shaders/fsr3/fi_resolve.comp) */
#define F_HOLD_LONE  2147483648u
/* PBZ (bit 30, free in prep): decode MotionBlur.VelocityFlatten polar (length, atan2/(2*pi)+0.5) to Cartesian B->A */
#define F_PBZ_POLAR  1073741824u
/* PBZ PS5 Pro PSSR (bit 29, free in prep): decode SIE_MFSRVelocityBuffer NDC delta to 4K Cartesian B->A */
#define F_PBZ_MFSR   536870912u
#ifdef NG_DEBUG_BUILD
/* the resolve's views (the setting debug_view; shaders/fsr3/fi_resolve.comp): NG's own (bit 15, compiled in the debug
 * build only), and his two as they are (his switches fsr3-dbg, bit 11, and exitdebug, bit 23) */
#define F_NG_VIEW    32768u
#define F_HIS_VIEWS  (2048u | 8388608u)
#endif
/* the setting fsr3_cost */
#define COST_GROUPS  1u /* no partial flush between the passes of one of his groups */
#define COST_FLUSH   2u /* each table flushed as far as its shader's table reaches */

_Static_assert(2 * PREP_RING * UBO_BYTES <= 0x800 && OFF_FSR3_PREP + 0x800 + 2 * PREP_RING * FSR3_TABLE_STEP <= FSR3_END,
               "fsr3 prep blocks and tables");
_Static_assert(PLAN_MAX * UBO_BYTES <= 0x1000 && 0x1000 + PLAN_MAX * FSR3_TABLE_STEP <= FSR3_RING_STEP, "fsr3 place");
_Static_assert(OFF_FSR3_RING + RING * FSR3_RING_STEP <= FSR3_END, "fsr3 places end in their region");
/* the code, the fence, the ring, the prep's places, in this order and apart: the code's room ends where the fence's
 * 0x1000 starts (shaders_fit refuses code that is longer; tools/check_blob.py room refuses it in the build) */
_Static_assert(OFF_FSR3_CODE % 0x100u == 0 && OFF_FSR3_CODE + 0x28000u == OFF_FSR3 && OFF_FSR3 + 0x1000u == OFF_FSR3_RING &&
               OFF_FSR3_RING + RING * FSR3_RING_STEP == OFF_FSR3_PREP, "fsr3 code room, fence and ring");
/* the most passes a frame plans: with two added frames 38 of his (fsr3_ready: 4 + 3 + 2 + 3 + 3 + 8 x 2 + 5 + 2), UI
 * motion's two halves (add_uimo) and core/ui.c's two of the frame's start (add_ui). Fewer than PLAN_MAX: add() keeps
 * the last place for an overflow, which is never put. tests/host/fsr3_test.h counts them */
#define PLAN_PASSES (38u + 2u + 2u)
_Static_assert(PLAN_PASSES < PLAN_MAX, "a frame's passes do not fit the plan");
/* the HUD check's half 1: its work groups of 8 x 8 (shaders/fsr3/hud.comp FG_HUD_GROUPS, his mvfg.inc FG_HUD_GROUPS) */
#define HUD_GROUPS 128u
/* UI motion's tiles (shaders/fsr3/uimotion.comp TX, TY: 32 x 32 pixels of the 3840 x 2160 layer), one invocation each
 * (his mvfg_uimo_tiles: 120 x 68) */
#define UIMO_TX 120u
#define UIMO_TY 68u
_Static_assert(UIMO_TX * 32u == OW && UIMO_TY * 32u >= OH && (UIMO_TY - 1u) * 32u < OH, "UI motion's tiles cover the layer");

enum { ST_NONE, ST_OFF, ST_WAIT, ST_ON, ST_REFUSED, ST_UNFIT };

static const uint8_t *file_of[S_COUNT], *file_end[S_COUNT];
static const struct ngs_header *sh_of[S_COUNT];
static uint32_t code_off[S_COUNT];
static uint32_t state;

/* the work memory: images and buffers at fixed offsets (layout) */
static uint8_t *work;
static uint64_t work_bytes;
static int64_t work_phys;
static uint32_t gens_max;
static struct ng_image luma[2][OF_LEVELS], of_raw[OF_LEVELS], of_filt[OF_LEVELS], of_pred[OF_LEVELS], of_ab[2], dm[SLOTS],
    lvl[2][MV_LEVELS];
static uint64_t keys_at, keys_bytes, of_keys_at, of_keys_bytes, scd_at, tags_at, masks_at; /* from `work` */
#define SCD_BYTES 64u
#define TAGS_BYTES 1024u
#define MASKS_BYTES 256u /* zeros, bound while core/ui.c has no masks in use (bits 12 and 13 off: never read) */

/* the prep on the render thread (as core/motion.c's snapshot) */
static uint32_t snap_words[16];
static uint32_t settle, last_set = 1;
static volatile uint32_t snap_set = ~0u;
static volatile uint32_t snap_w, snap_h;
static volatile uint64_t snap_count;
static volatile uint32_t snap_count_set;
static uint64_t snap_used;
static uint32_t zero_run;                  /* flips in a row without a new snapshot */
static uint32_t last_seq;                  /* the frame the flip before made B's luma for; 0 = none */
static uint32_t last_format;               /* the frames' format of the flip before (core/hdr.c hdr_format) */
static uint32_t flow_seq;                  /* the last frame with added frames whose MV-corruption counter is not read yet;
                                            * 0 = none */
static uint32_t block_no, frame_no, barrier_no;
static uint32_t pbz_prep_pending, pbz_prep_set, pbz_prep_slot, pbz_prep_place, pbz_prep_prev;
static uint64_t seen_calls;                /* the game's upscaler calls the flip before saw (core/ui.c's mask pass) */
static struct ui_masks masks;              /* this frame's, from core/ui.c; flags 0 = none */
static struct ui_masks mask_b;             /* the newer game frame's alone (core/ui.c ui_mask_b_now), for the HUD check's
                                            * half 0; flags 0 = none */

/* this frame's plan, from fsr3_ready to fsr3_emit */
static struct pass {
    uint8_t shader, barrier_after;
    uint16_t place;
    uint32_t gx, gy;
} plan[PLAN_MAX];
static uint32_t plan_count, plan_place;

static uint64_t code_at(uint32_t shader)
{
    return (uint64_t)(uintptr_t)gpu + OFF_FSR3_CODE + code_off[shader];
}

static uint8_t *prep_block(uint32_t set, uint32_t place)
{
    return gpu + OFF_FSR3_PREP + (set * PREP_RING + place) * UBO_BYTES;
}

static uint8_t *prep_table(uint32_t set, uint32_t place)
{
    return gpu + OFF_FSR3_PREP + 0x800 + (set * PREP_RING + place) * FSR3_TABLE_STEP;
}

static uint8_t *ring_block(uint32_t place, uint32_t n)
{
    return gpu + OFF_FSR3_RING + place * FSR3_RING_STEP + n * UBO_BYTES;
}

static uint8_t *ring_table(uint32_t place, uint32_t n)
{
    return gpu + OFF_FSR3_RING + place * FSR3_RING_STEP + 0x1000 + n * FSR3_TABLE_STEP;
}

/* table entries. A binding the compiler removed (not read by that variant) is left out */
static void put_entry(uint8_t *table, uint32_t shader, uint32_t binding, const uint32_t *entry, uint32_t bytes)
{
    const struct ngs_binding *b = ng_shader_binding(sh_of[shader], binding);
    if (b && b->stride == bytes)
        copy(table + b->offset, entry, bytes);
}

static void bind_block(uint8_t *table, uint32_t shader, const uint8_t *block)
{
    uint32_t entry[4];
    ng_desc_uniform_buffer(entry, (uint64_t)(uintptr_t)block, UBO_BYTES);
    put_entry(table, shader, 0, entry, 16);
}

static void bind_buffer(uint8_t *table, uint32_t shader, uint32_t binding, uint64_t at, uint64_t bytes)
{
    uint32_t entry[4];
    ng_desc_storage_buffer(entry, (uint64_t)(uintptr_t)work + at, (uint32_t)bytes);
    put_entry(table, shader, binding, entry, 16);
}

static void bind_read(uint8_t *table, uint32_t shader, uint32_t binding, const struct ng_image *image, enum ng_filter filter)
{
    uint32_t entry[12];
    ng_desc_sampled_image(entry, image, filter);
    put_entry(table, shader, binding, entry, 48);
}

static void bind_write(uint8_t *table, uint32_t shader, uint32_t binding, const struct ng_image *image)
{
    uint32_t entry[8];
    ng_desc_storage_image(entry, image);
    put_entry(table, shader, binding, entry, 32);
}

/* a frame as shown (the game's, or NG's block): read with his linear sampler, or written */
static void bind_frame(uint8_t *table, uint32_t shader, uint32_t binding, uint64_t address, int write)
{
    struct ng_image image;
    ng_image_tiled(&image, hdr_format(), shown_w, shown_h); /* 8 or 10 bits a channel (core/hdr.c) */
    image.address = address;
    if (write)
        bind_write(table, shader, binding, &image);
    else
        bind_read(table, shader, binding, &image, NG_BILINEAR);
}

/* an image of the game by its own words (as core/motion.c) */
static void bind_game_image(uint8_t *table, uint32_t shader, uint32_t binding, const uint32_t *words)
{
    uint32_t entry[12];
    struct ng_image image;
    ng_image_tiled(&image, NG_FMT_RGBA8, shown_w, shown_h);
    ng_desc_sampled_image(entry, &image, NG_NEAREST); /* for the sampler's words */
    copy(entry, words, 32);
    put_entry(table, shader, binding, entry, 48);
}

static void words_size(const uint32_t *words, uint32_t *w, uint32_t *h)
{
    *w = ((words[2] & 0xfffu) << 2 | words[1] >> 30) + 1;
    *h = (words[2] >> 14 & 0x3fffu) + 1;
}

/* every shader checked, its code placed; every binding the driver writes has the kind it writes */
static int shaders_fit(void)
{
    static const struct { uint8_t shader, binding, stride; } want[] = {
        {S_LUMA, 0, 16}, {S_LUMA, 1, 48}, {S_LUMA, 2, 32}, {S_DOWN, 1, 48}, {S_DOWN, 2, 32},
        {S_SEARCH, 1, 48}, {S_SEARCH, 2, 48}, {S_SEARCH, 4, 32}, {S_SCALE, 1, 48}, {S_SCALE, 3, 48}, {S_SCALE, 4, 32},
        {S_OF_CLEAR, 2, 16}, {S_OF_CLEAR, 3, 32}, {S_OF_SCATTER, 1, 48}, {S_OF_SCATTER, 4, 16}, {S_OF_SCATTER, 5, 32},
        {S_OF_RESOLVE, 1, 48}, {S_OF_RESOLVE, 2, 16}, {S_OF_RESOLVE, 3, 32},
        {S_PREP, 1, 48}, {S_PREP, 2, 48}, {S_PREP, 3, 32}, {S_PREP, 7, 16},
        {S_SKEYS, 1, 48}, {S_SKEYS, 2, 16}, {S_SWRITE, 1, 48}, {S_SWRITE, 2, 16}, {S_SWRITE, 3, 32},
        {S_DOWN4, 1, 48}, {S_DOWN4, 2, 32}, {S_DOWN4, 5, 32},
        {S_RESOLVE, 0, 16}, {S_RESOLVE, 1, 48}, {S_RESOLVE, 2, 48}, {S_RESOLVE, 3, 48}, {S_RESOLVE, 4, 48},
        {S_RESOLVE, 5, 48}, {S_RESOLVE, 6, 48}, {S_RESOLVE, 7, 16}, {S_RESOLVE, 8, 32},
        {S_CLEAR, 4, 32}, {S_CLEAR, 6, 16}, {S_UP, 1, 32}, {S_UP, 2, 32},
        {S_HUD0, 0, 16}, {S_HUD0, 1, 48}, {S_HUD0, 2, 48}, {S_HUD0, 3, 16}, {S_HUD0, 4, 16},
        {S_HUD1, 0, 16}, {S_HUD1, 1, 48}, {S_HUD1, 2, 48}, {S_HUD1, 3, 16},
        {S_UIMO0, 0, 16}, {S_UIMO0, 1, 16}, {S_UIMO0, 2, 48}, {S_UIMO0, 3, 16},
        {S_UIMO1, 0, 16}, {S_UIMO1, 1, 16}, {S_UIMO1, 3, 16}, /* half 1 reads no vectors */
    };
    uint32_t at = 0;
    for (uint32_t i = 0; i < S_COUNT; i++) {
        if (ng_shader_check(file_of[i], (uint32_t)(file_end[i] - file_of[i])) != 0 ||
            sh_of[i]->table_bytes > FSR3_TABLE_STEP || sh_of[i]->address32_hi != shader->address32_hi)
            return -1;
        code_off[i] = at;
        at += (sh_of[i]->code_bytes + 0xffu) & ~0xffu; /* a shader's code starts on 256 bytes */
    }
    if (at > OFF_FSR3 - OFF_FSR3_CODE)
        return -2;
    for (uint32_t i = 0; i < sizeof want / sizeof want[0]; i++) {
        const struct ngs_binding *b = ng_shader_binding(sh_of[want[i].shader], want[i].binding);
        if (!b || b->stride != want[i].stride)
            return -3 - (int)i;
    }
    return 0;
}

/* where every image and buffer lies, from `base`, for `gens` added frames; returns the bytes. place 0: the bytes only,
 * nothing of the layout in use changes (work_take's count, fsr3_room while FSR3 runs) */
static uint64_t layout(uint64_t base, uint32_t gens, int place)
{
    uint64_t at = 0;
    struct ng_image scratch;
#define PLACE(img, fmt, w, h) \
    do { \
        struct ng_image *const p_ = place ? &(img) : &scratch; \
        ng_image_linear(p_, (fmt), (w), (h)); \
        p_->address = base + at; \
        at = (at + p_->bytes + WORK_ALIGN - 1) & ~(uint64_t)(WORK_ALIGN - 1); \
    } while (0)
    for (uint32_t l = 0, w = LW, h = LH; l < OF_LEVELS; l++, w = (w + 1) / 2, h = (h + 1) / 2) {
        PLACE(luma[0][l], NG_FMT_R8, w, h);
        PLACE(luma[1][l], NG_FMT_R8, w, h);
        PLACE(of_raw[l], NG_FMT_RG16F, (w + 7) / 8, (h + 7) / 8);
        PLACE(of_filt[l], NG_FMT_RG16F, (w + 7) / 8, (h + 7) / 8);
        PLACE(of_pred[l], NG_FMT_RG16F, (w + 7) / 8, (h + 7) / 8);
    }
    for (uint32_t g = 0; g < 2; g++) {
        if (g < gens)
            PLACE(of_ab[g], NG_FMT_RG16F, (LW + 7) / 8, (LH + 7) / 8);
        else if (place)
            of_ab[g] = of_ab[0]; /* bound, never written with one added frame */
    }
    for (uint32_t s = 0; s < SLOTS; s++)
        PLACE(dm[s], NG_FMT_RGBA16F, MW, MH);
    for (uint32_t g = 0; g < 2; g++)
        for (uint32_t l = 1, w = MW, h = MH; l < MV_LEVELS; l++, w = (w + 1) / 2, h = (h + 1) / 2) {
            if (g < gens)
                PLACE(lvl[g][l], NG_FMT_RGBA16F, w, h);
            else if (place)
                lvl[g][l] = lvl[0][l];
        }
#undef PLACE
    const uint64_t k_bytes = (uint64_t)MW * MH * 4 * gens, of_bytes = (uint64_t)((LW + 7) / 8) * ((LH + 7) / 8) * 4 * gens;
    const uint64_t scd = (at + k_bytes + of_bytes + 0xff) & ~(uint64_t)0xff;
    if (place) {
        keys_at = at, keys_bytes = k_bytes;
        of_keys_at = keys_at + keys_bytes, of_keys_bytes = of_bytes;
        scd_at = scd;
        tags_at = scd_at + 0x100;
        masks_at = tags_at + TAGS_BYTES;
    }
    return (scd + 0x100 + TAGS_BYTES + MASKS_BYTES + GPU_ALIGN - 1) & ~(uint64_t)(GPU_ALIGN - 1);
}

/* the memory, counted first: 0 = taken, else the reason it was not */
static int work_take(uint32_t gens)
{
    const uint64_t bytes = layout(0, gens, 0);
    uint64_t free_bytes = 0;
    int64_t free_at = 0, phys = 0;
    g->fsr3_bytes = bytes;
    if (g->fn_avail_direct &&
        ((avail_fn)g->fn_avail_direct)(0, (int64_t)g->direct_end, GPU_ALIGN, &free_at, &free_bytes) == 0 &&
        free_bytes < bytes + MOTION_RESERVE)
        return -1; /* the game keeps what it needs */
    int32_t rc = -1;
    for (int32_t type = 0; type <= 12 && rc != 0; type += 12)
        rc = ((alloc_fn)g->fn_alloc_direct)(0, (int64_t)g->direct_end, bytes, GPU_ALIGN, type, &phys);
    if (rc != 0)
        return -2;
    void *at = 0;
    if (((map_fn)g->fn_map_direct)(&at, bytes, 0x33, 0, phys, GPU_ALIGN) != 0 || !at) {
        if (g->fn_release_direct)
            ((release_fn)g->fn_release_direct)(phys, bytes);
        return -3;
    }
    work = at, work_bytes = bytes, work_phys = phys;
    layout((uint64_t)(uintptr_t)at, gens, 1);
    gens_max = gens;
    g->motion_phys = (uint64_t)phys, g->motion_bytes = bytes;
    g->motion_base = (uint64_t)(uintptr_t)at; /* last: from here on the stub gives it back at the stop */
    /* his start values (mvfg.inc): no frame has a tag yet (0xff), the counters 0; the scene change state 0. The HUD
     * check's votes (4..8, 227) and holds (15) 0 as well: 0xff there reads as every element held for 62 game frames
     * from the first check on. The MV-corruption counters are NG's ring of 4 at 228..231 (shaders/fsr3/fsr3_mvc.glsl;
     * his 224..226 are not used); the Large minimap panel's hold counter (232, NG's own: hud.comp LARGE_TAG) 0: not Large */
    uint32_t *const tags = (uint32_t *)(work + tags_at);
    for (uint32_t i = 0; i < TAGS_BYTES / 4; i++)
        tags[i] = (i >= 4 && i <= 11) || i == 15 || (i >= 23 && i <= 30 && i != 28) || (i >= 227 && i <= 232) ? 0 : ~0u;
    /* the scene change state (0x100 bytes before the tags) and the masks' zeros (after them): two runs, so that
     * neither runs over the tags (one run of 0x100 + MASKS_BYTES from scd_at once wrote 0 over tags 0..63, the frame
     * tags among them, and left the zeros the resolve binds without masks as the memory came) */
    for (uint32_t i = 0; i < 0x100 / 4; i++)
        ((uint32_t *)(work + scd_at))[i] = 0;
    for (uint32_t i = 0; i < MASKS_BYTES / 4; i++)
        ((uint32_t *)(work + masks_at))[i] = 0;
    flush(work + scd_at, 0x100 + TAGS_BYTES + MASKS_BYTES);
    return 0;
}

/* the render thread's command buffer, as core/motion.c reads it */
struct thread_cb {
    uint32_t *bottom, *top, *up, *down;
    uint64_t grow, grow_arg;
    uint32_t held;
};
#define CONTEXT_CB      0x12610u
#define CONTEXT_CHANGED 0x12124u

/* called by the upscaler's blob on the render thread, after the game's own function: the prep of this frame */
static void after_apply(struct ng_apply *a, uint64_t context)
{
    const uint32_t set = snap_set;
    if (a->pbz_direct || set > 1 || !context || (context & 7) || (a->seq & 1))
        return;
    if (!snap_take()) /* one prep for each frame of the game (core/scene.c, the setting snap_once) */
        return;
    struct thread_cb *cb = (struct thread_cb *)(uintptr_t)(context + CONTEXT_CB);
    if (!cb->bottom || cb->bottom > cb->up || cb->up > cb->down) {
        g->snap_refused++;
        return;
    }
    const uint64_t number = snap_count;
    const uint32_t place = (uint32_t)(number % PREP_RING); /* its dm slot: number % SLOTS */
    /* his pass 11 for frame `number`: it tags its slot with pc.seq + 1. Block `place` of this set was last read by
     * the prep PREP_RING frames ago */
    struct fsr3_block block = { 0 };
    block.flags = a->cut ? F_STALE | F_CUT : 0; /* the slot's tag carries the cut */
    block.num_levels = OF_LEVELS, block.dir = gens_max, block.w = MW, block.h = MH;
    block.seq = (uint32_t)(number + TAG_BASE - 1);
    block.rw = snap_w, block.rh = snap_h, block.pass = S_PREP;
    copy(prep_block(set, place), &block, sizeof block);
    flush(prep_block(set, place), sizeof block);
    uint32_t words[NG_DISPATCH_MAX_WORDS];
    struct ng_words w = { words, words + NG_DISPATCH_MAX_WORDS, 0 };
    if (ng_emit_dispatch(&w, sh_of[S_PREP], code_at(S_PREP), (uint64_t)(uintptr_t)prep_table(set, place),
                         ng_groups(MW, sh_of[S_PREP]->workgroup[0]), ng_groups(MH, sh_of[S_PREP]->workgroup[1])) != 0)
        return;
    const uint64_t need = (uint64_t)(w.at - words);
    uint64_t room = (uint64_t)(cb->down - cb->up) > cb->held ? (uint64_t)(cb->down - cb->up) - cb->held : 0;
    if (room < need && cb->grow) {
        ((void (*)(struct thread_cb *, uint64_t, uint64_t))(uintptr_t)cb->grow)(cb, cb->held + need, cb->grow_arg);
        room = cb->up <= cb->down && (uint64_t)(cb->down - cb->up) > cb->held ? (uint64_t)(cb->down - cb->up) - cb->held : 0;
    }
    if (room < need) {
        g->snap_refused++;
        return;
    }
    copy(cb->up, words, need * 4);
    cb->up += need;
    ui_note(cb->up, cb->down); /* the loader finds the game's UI layer from here, as in core/motion.c: without the note
                                * FSR3 never got its UI masks (seen 2026-12-09: walks=0) */
    *(volatile uint8_t *)(uintptr_t)(context + CONTEXT_CHANGED) = 1;
    snap_count_set = set;
    snap_count++;
    g->snaps++;
}

/* the prep's tables for the game's images as they are now, into the set that is not in use */
static void prep_stage(uint32_t set, const uint32_t *words)
{
    for (uint32_t place = 0; place < PREP_RING; place++) {
        uint8_t *const t = prep_table(set, place);
        const uint32_t slot = place % SLOTS;
        bind_block(t, S_PREP, prep_block(set, place));
        bind_game_image(t, S_PREP, 1, words);
        bind_game_image(t, S_PREP, 2, words + 8);
        bind_write(t, S_PREP, 3, &dm[slot]);
        bind_write(t, S_PREP, 4, &lvl[0][1]);
        bind_write(t, S_PREP, 5, &lvl[1][1]);
        bind_buffer(t, S_PREP, 6, keys_at, keys_bytes);
        bind_buffer(t, S_PREP, 7, tags_at, TAGS_BYTES);
        flush(t, FSR3_TABLE_STEP);
    }
}

/* one pass of this frame: its block (pc, with the pass's number), its table with the block bound; the caller binds
 * the rest. barrier_after: his "barrier" argument, the end of a group */
static uint8_t *add(uint32_t shader, const struct fsr3_block *pc, uint32_t gx, uint32_t gy, int barrier_after)
{
    const uint32_t n = plan_count < PLAN_MAX - 1 ? plan_count++ : PLAN_MAX - 1; /* never past the ring place (PLAN_PASSES) */
    plan[n] = (struct pass){ (uint8_t)shader, (uint8_t)barrier_after, (uint16_t)plan_place, gx, gy };
    struct fsr3_block b = *pc;
    b.pass = shader;
    copy(ring_block(plan_place, n), &b, sizeof b);
    uint8_t *const t = ring_table(plan_place, n);
    bind_block(t, shader, ring_block(plan_place, n));
    return t;
}

static void add_luma(struct fsr3_block *pc, uint32_t cur, uint64_t frame_b, int barrier_after)
{
    pc->level = 0, pc->w = luma[cur][0].width, pc->h = luma[cur][0].height;
    uint8_t *t = add(S_LUMA, pc, (pc->w + 7) / 8, (pc->h + 7) / 8, barrier_after);
    bind_frame(t, S_LUMA, 1, frame_b, 0);
    bind_write(t, S_LUMA, 2, &luma[cur][0]);
}

static void add_down(struct fsr3_block *pc, uint32_t cur, uint32_t l, int barrier_after) /* level l -> l + 1 */
{
    pc->level = l + 1, pc->w = luma[cur][l + 1].width, pc->h = luma[cur][l + 1].height;
    uint8_t *t = add(S_DOWN, pc, (pc->w + 7) / 8, (pc->h + 7) / 8, barrier_after);
    bind_read(t, S_DOWN, 1, &luma[cur][l], NG_NEAREST);
    bind_write(t, S_DOWN, 2, &luma[cur][l + 1]);
}

static void add_search(struct fsr3_block *pc, uint32_t cur, uint32_t l) /* his set_search[cur][0][l]: B -> A */
{
    pc->dir = 0, pc->level = l, pc->w = of_raw[l].width, pc->h = of_raw[l].height;
    uint8_t *t = add(S_SEARCH, pc, pc->w, pc->h, 1); /* one 8x8 block a work group */
    bind_read(t, S_SEARCH, 1, &luma[cur][l], NG_NEAREST);
    bind_read(t, S_SEARCH, 2, &luma[cur ^ 1][l], NG_NEAREST);
    bind_read(t, S_SEARCH, 3, l < OF_LEVELS - 1 ? &of_pred[l] : &of_filt[l], NG_NEAREST);
    bind_write(t, S_SEARCH, 4, &of_raw[l]);
    bind_buffer(t, S_SEARCH, 5, scd_at, SCD_BYTES);
}

static void add_scale(struct fsr3_block *pc, uint32_t cur, uint32_t l) /* his set_scale_fast[cur][l]: level l + 1 -> l */
{
    pc->dir = 0, pc->level = l, pc->w = of_raw[l].width, pc->h = of_raw[l].height;
    uint8_t *t = add(S_SCALE, pc, (pc->w + 3) / 4, (pc->h + 3) / 4, 1);
    bind_read(t, S_SCALE, 1, &luma[cur][l + 1], NG_NEAREST);
    bind_read(t, S_SCALE, 2, &luma[cur ^ 1][l + 1], NG_NEAREST);
    bind_read(t, S_SCALE, 3, &of_raw[l + 1], NG_NEAREST);
    bind_write(t, S_SCALE, 4, &of_pred[l]);
    bind_buffer(t, S_SCALE, 5, scd_at, SCD_BYTES);
}

static void add_down4(struct fsr3_block *pc, uint32_t g, uint32_t stage, int barrier_after)
{
    const uint32_t from = stage ? 5 : 1;
    uint8_t *t = add(S_DOWN4, pc, (lvl[0][from + 1].width + 7) / 8, (lvl[0][from + 1].height + 7) / 8, barrier_after);
    bind_read(t, S_DOWN4, 1, &lvl[g][from], NG_NEAREST);
    for (uint32_t i = 1; i <= 4; i++)
        bind_write(t, S_DOWN4, 1 + i, &lvl[g][from + i]);
}

static void add_up(struct fsr3_block *pc, uint32_t g, uint32_t l, int barrier_after)
{
    struct fsr3_block b = *pc;
    b.rw = lvl[0][l].width, b.rh = lvl[0][l].height; /* the level's size (fsr3.inc: fpc.rw) */
    uint8_t *t = add(S_UP, &b, (b.rw + 7) / 8, (b.rh + 7) / 8, barrier_after);
    bind_write(t, S_UP, 1, &lvl[g][l]);
    bind_write(t, S_UP, 2, &lvl[g][l + 1]);
}

static void add_resolve(struct fsr3_block *pc, uint32_t g, uint32_t slot, uint32_t k, uint32_t index, int barrier_after)
{
    pc->w = OW, pc->h = OH, pc->dir = g;
    uint8_t *t = add(S_RESOLVE, pc, (OW + 7) / 8, (OH + 7) / 8, barrier_after);
    bind_frame(t, S_RESOLVE, 1, text_older(index), 0); /* the older frame without NG's text (core/text.c) */
    bind_frame(t, S_RESOLVE, 2, launch->game_buffer[index], 0);
    bind_read(t, S_RESOLVE, 3, &of_ab[g], NG_BILINEAR);
    bind_read(t, S_RESOLVE, 4, &lvl[g][1], NG_NEAREST);
    bind_read(t, S_RESOLVE, 5, &dm[(slot + SLOTS - 1) % SLOTS], NG_NEAREST);
    bind_read(t, S_RESOLVE, 6, &dm[slot], NG_NEAREST);
    bind_buffer(t, S_RESOLVE, 7, tags_at, TAGS_BYTES);
    bind_frame(t, S_RESOLVE, 8, launch->block_at[k], 1);
    if (masks.flags) { /* core/ui.c's buffer of the game's UI layer's masks, while they are in use */
        uint32_t entry[4];
        ng_desc_storage_buffer(entry, masks.at, (uint32_t)masks.bytes);
        put_entry(t, S_RESOLVE, 9, entry, 16);
    } else
        bind_buffer(t, S_RESOLVE, 9, masks_at, MASKS_BYTES);
}

/* the HUD check's half (his mvfg.comp PASS 7 with ARC_HUD: shaders/fsr3/hud.comp), on the same frames A and B as the
 * resolve, the last pass of its group. Half 0 runs one invocation (his dispatch of 1 x 1); half 1 HUD_GROUPS work
 * groups, one grid point an invocation. Half 0 also gets the newer game frame's UI masks while core/ui.c has them
 * (NG's own: the minimap's size with 10-bit frames; its own block says so, UI_MASK_B, the resolves' blocks stay as
 * they are), else the 256 bytes of zeros, never read */
static void add_hud(struct fsr3_block *pc, uint32_t half, uint32_t index)
{
    const uint32_t shader = half ? S_HUD1 : S_HUD0;
    struct fsr3_block b = *pc;
    if (!half && mask_b.flags)
        b.mask_b = mask_b.mask_b, b.ui |= mask_b.flags;
    uint8_t *t = add(shader, &b, half ? HUD_GROUPS : 1, 1, 1);
    bind_frame(t, shader, 1, text_older(index), 0);
    bind_frame(t, shader, 2, launch->game_buffer[index], 0);
    bind_buffer(t, shader, 3, tags_at, TAGS_BYTES);
    if (!half && mask_b.flags) {
        uint32_t entry[4];
        ng_desc_storage_buffer(entry, mask_b.at, (uint32_t)mask_b.bytes);
        put_entry(t, shader, 4, entry, 16);
    } else if (!half)
        bind_buffer(t, shader, 4, masks_at, MASKS_BYTES);
}

/* UI motion's half (his mvfg.comp PASS 13: shaders/fsr3/uimotion.comp; his mvfg_uimo_tiles), behind a barrier of its
 * own: half 1 reads the states and the tag half 0 wrote, the resolves read both. One invocation a tile, on core/ui.c's
 * buffer (the masks of A and B it reads, the tiles and lists it writes: this frame's `masks`, there since the frame has
 * the exact masks), frame B's vectors and the tags (22..30 its own, 12..14 the vectors' frame tags) */
static void add_uimo(struct fsr3_block *pc, uint32_t half, uint32_t slot)
{
    const uint32_t shader = half ? S_UIMO1 : S_UIMO0;
    uint32_t entry[4];
    uint8_t *t = add(shader, pc, ng_groups(UIMO_TX, 8), ng_groups(UIMO_TY, 8), 1);
    ng_desc_storage_buffer(entry, masks.at, (uint32_t)masks.bytes);
    put_entry(t, shader, 1, entry, 16);
    bind_read(t, shader, 2, &dm[slot], NG_NEAREST);
    bind_buffer(t, shader, 3, tags_at, TAGS_BYTES);
}

/* core/ui.c's passes of the start of the frame (the mask pass and its self-check: MOTION's early timing), each behind
 * a barrier, in the UI place that follows this frame's ring place (core/ui.c: its places follow MOTION's ring, two a
 * place; FSR3 takes the first). In the plan as S_COUNT + the pass, the place the UI place's, gx/gy invocations */
static void add_ui(void)
{
    struct ui_pass p[UI_COUNT];
    const uint32_t place = plan_place * 2;
    for (uint32_t i = 0, n = ui_passes(UI_FIRST, place, 0, p); i < n; i++)
        plan[plan_count++] = (struct pass){ (uint8_t)(S_COUNT + p[i].shader), 1, (uint16_t)place, p[i].width, p[i].height };
}

/* first use: FSR3 chosen? its shaders, its memory. 1 = it runs */
static int start(uint32_t count)
{
    static const uint8_t *const files[S_COUNT] = { ng_fsr3_luma, ng_fsr3_down, ng_fsr3_search, ng_fsr3_scale,
                                                   ng_fsr3_of_clear, ng_fsr3_of_scatter, ng_fsr3_of_resolve,
                                                   ng_fsr3_prep, ng_fsr3_skeys, ng_fsr3_swrite, ng_fsr3_down4,
                                                   ng_fsr3_resolve, ng_fsr3_clear, ng_fsr3_up, ng_fsr3_hud0,
                                                   ng_fsr3_hud1, ng_fsr3_uimo0, ng_fsr3_uimo1 };
    static const uint8_t *const ends[S_COUNT] = { ng_fsr3_luma_end, ng_fsr3_down_end, ng_fsr3_search_end,
                                                  ng_fsr3_scale_end, ng_fsr3_of_clear_end, ng_fsr3_of_scatter_end,
                                                  ng_fsr3_of_resolve_end, ng_fsr3_prep_end, ng_fsr3_skeys_end,
                                                  ng_fsr3_swrite_end, ng_fsr3_down4_end, ng_fsr3_resolve_end,
                                                  ng_fsr3_clear_end, ng_fsr3_up_end, ng_fsr3_hud0_end,
                                                  ng_fsr3_hud1_end, ng_fsr3_uimo0_end, ng_fsr3_uimo1_end };
    for (uint32_t i = 0; i < S_COUNT; i++)
        file_of[i] = files[i], file_end[i] = ends[i], sh_of[i] = (const struct ngs_header *)files[i];
    state = ST_UNFIT;
    if (shown_w != OW || shown_h != OH) { /* his resolve, HUD boxes and field are laid out for 3840x2160 */
        g->fsr3_why = 1;
        return 0;
    }
    if (g->gpu_bytes < FSR3_END) {
        g->fsr3_why = 2;
        return 0;
    }
    const int fit = shaders_fit();
    if (fit != 0) {
        g->fsr3_why = 100 - fit;
        return 0;
    }
    /* two added frames only in the mode "40 to 120" (core/show.c), as this start runs it; the memory for the second only
     * then */
    const int rc = work_take(mode_run() == 1 || count > 1 ? 2 : 1);
    if (rc != 0) {
        state = ST_REFUSED;
        g->fsr3_why = 8 - rc; /* 9, 10, 11: see struct ng_shared */
        return 0;
    }
    for (uint32_t i = 0; i < S_COUNT; i++) {
        copy((void *)(uintptr_t)code_at(i), (const uint8_t *)sh_of[i] + sh_of[i]->header_bytes, sh_of[i]->code_bytes);
        flush((void *)(uintptr_t)code_at(i), sh_of[i]->code_bytes);
    }
    *(volatile uint64_t *)(gpu + OFF_FSR3) = 0;
    flush(gpu + OFF_FSR3, 8);
    settle = WARP_SETTLE;
    snap_set = ~0u;
    last_seq = 0, zero_run = 0; /* new memory (after a switch): no luma of a frame before is in it */
    g->fsr3_why = 0;
    state = ST_ON;
    return 1;
}

/* the work memory is FSR3's (struct ng_shared motion_*, as only one generator holds work memory) */
int fsr3_holds(void)
{
    return work != 0;
}

/* this frame's added frames fit FSR3's memory (two added frames need the second's: the mode "40 to 120" set while
 * paused). Else core/show.c gives its memory back once nothing of it is in flight, and it starts anew */
int fsr3_fits(uint32_t count)
{
    return !work || count <= gens_max;
}

/* A Frame Rates change while the game runs (core/show.c change_step), before anything changes: 1 = FSR3 can make
 * `count` added frames from the stage's next start. With memory for fewer it would give it back and take the larger at
 * its next frame (fsr3_fits, start), where the game's own may have taken the room: then MOTION would run in its place.
 * So the room is counted first, as work_take counts it: the largest free stretch, with FSR3's own memory beside it
 * where the two lie together (given back, they are one stretch), against the memory for `count` and MOTION's reserve.
 * *bytes: that memory (0 = none more needed). Not counted where FSR3 holds no memory, or will not run: the setting
 * `generator` is no longer FSR3 (its memory is still held while the stage is paused, show.c gen_pick gives it back at
 * the next start). Without the system's count (fn_avail_direct) the change is not refused here */
int fsr3_room(uint32_t count, uint64_t *bytes_out)
{
    *bytes_out = 0;
    if (!work || count <= gens_max || NG_SW(&cfg, generator) != 1)
        return 1;
    const uint64_t bytes = layout(0, count, 0);
    *bytes_out = bytes;
    uint64_t free_bytes = 0;
    int64_t free_at = 0;
    if (!g->fn_avail_direct ||
        ((avail_fn)g->fn_avail_direct)(0, (int64_t)g->direct_end, GPU_ALIGN, &free_at, &free_bytes) != 0)
        return 1;
    if (free_at == work_phys + (int64_t)work_bytes || free_at + (int64_t)free_bytes == work_phys)
        free_bytes += work_bytes;
    return free_bytes >= bytes + MOTION_RESERVE;
}

/* core/show.c: the render thread's preps were stopped (motion_end) and nothing of FSR3 is in flight. Its memory goes
 * back; asked again, it starts anew */
void fsr3_drop(void)
{
    pbz_prep_pending = 0;
    if (!work)
        return;
    g->motion_base = 0; /* first: the stub must not give it back again */
    if (g->fn_munmap && g->fn_release_direct && ((int32_t (*)(void *, uint64_t))g->fn_munmap)(work, work_bytes) == 0)
        ((release_fn)g->fn_release_direct)(work_phys, work_bytes);
    g->motion_phys = g->motion_bytes = 0;
    work = 0, work_bytes = 0;
    snap_set = ~0u;
    state = ST_OFF;
    g->fsr3_state = state;
}

/* the setting is not 1 (now): FSR3 is off unless it still holds memory (core/show.c gives that back first). A refusal
 * is kept only while FSR3 stays chosen: chosen again, it tries again */
void fsr3_unchosen(void)
{
    if (!work && state > ST_OFF) {
        state = ST_OFF;
        g->fsr3_state = state;
        g->fsr3_why = 0;
    }
}

/* FSR3 was chosen and cannot run: MOTION takes its place (core/show.c). What start() refuses before it takes anything
 * is known here already, so a switch to FSR3 where it cannot run never gives MOTION's memory back for nothing */
int fsr3_fallback(void)
{
    if (state == ST_REFUSED || state == ST_UNFIT)
        return 1;
    if (!work && overlay_shader && (shown_w != OW || shown_h != OH || g->gpu_bytes < FSR3_END)) {
        state = ST_UNFIT;
        g->fsr3_why = shown_w != OW || shown_h != OH ? 1 : 2;
        g->fsr3_state = state;
        return 1;
    }
    return 0;
}

/* Can FSR3 make this frame's added frames (into NG's buffers `buffers`, the game's newer frame being its buffer
 * `index`)? 1: the passes are planned, fsr3_emit puts them; 0: the caller shows something else.
 * idle: nothing of NG is in flight on the GPU. */
int fsr3_ready(const uint32_t *buffers, uint32_t count, uint32_t index, int idle)
{
    pbz_prep_pending = 0;
    if (state == ST_NONE || state == ST_OFF) /* core/show.c asks only while FSR3 is chosen */
        state = ST_WAIT;
    g->fsr3_state = state;
    struct ng_apply *a = (struct ng_apply *)((uint8_t *)g + NG_APPLY_OFFSET);
    if ((state != ST_WAIT && state != ST_ON) || !overlay_shader || a->magic != NG_APPLY_MAGIC)
        return 0; /* overlay_shader: set when the tile test passed */
    if (state == ST_WAIT && !start(count)) {
        g->fsr3_state = state;
        return 0;
    }
    g->fsr3_state = state;
    const uint64_t calls = a->calls;
    const int called = calls != seen_calls && (!a->pbz_direct || a->words_at[NG_APPLY_DEPTH]); /* the game called its upscaler since the last flip */
    seen_calls = calls;
    if (count > gens_max || count == 0)
        return 0;
    if (settle < WARP_SETTLE)
        settle++;
    /* the stage ended or paused since (core/motion.c motion_end took the blob's call away): the prep starts anew */
    if (snap_set <= 1 && a->fn_after != (uint64_t)(uintptr_t)&after_apply) {
        last_set = snap_set;
        snap_set = ~0u;
    }

    /* what the game's upscaler was given this frame; a change: the other set */
    uint32_t words[16];
    const int described = ng_apply_words(a, words);
    int same = snap_set <= 1;
    for (uint32_t i = 0; i < 16; i++)
        same = same && words[i] == snap_words[i];
    uint32_t pbz_w = 0, pbz_h = 0;
    if (described && pbz_direct_mode())
        words_size(words + 8, &pbz_w, &pbz_h);
    /* PS5 Pro PSSR (SIE_MFSR) ping-pongs RDG pool textures frame-to-frame. On PBZ's flip-thread prep path, rebind
     * the retired current place's T# descriptors in-place without dropping back to MIX. */
    const int pbz_rebind = described && !same && pbz_direct_mode() && snap_set <= 1 &&
                           a->fn_after == (uint64_t)(uintptr_t)&after_apply &&
                           pbz_w >= 256u && pbz_h >= 144u && pbz_w <= 3840u && pbz_h <= 2160u;
    int fresh = 0;
    if (described && !same && !pbz_rebind) {
        /* the game made its images anew: its UI layer may be gone with them. Dropped before any way out of this frame,
         * and not read until the loader names it anew (core/ui.c, as core/motion.c does) */
        ui_remade();
        if (snap_set <= 1) {
            last_set = snap_set;
            snap_set = ~0u;
        }
        last_seq = 0;
        /* Do not restage PBZ tables while an older frame can still read them. */
        if (pbz_direct_mode() && !pbz_set_available(last_set ^ 1u))
            return 0;
        uint32_t w, h;
        /* PBZ's VelocityFlatten is 2 rows taller than the render size (v0.3's Extent.Y + 2 pool guard): use the
         * depth image's height for the FSR3 prep, while the motion T# keeps its real 1534-row extent */
        words_size(words + (pbz_direct_mode() ? 8 : 0), &w, &h);
        /* his render sizes (mvfg.inc fg_render_size): outside them the game's frames as they are. PBZ Quality's
         * 2720 x 1532 is above mvfg's 2560 x 1440 limit; the FSR3 field itself is fixed at 1280 x 720/480 x 270, so
         * the PBZ direct path allows the render size TSR actually gives (up to the T# scan's 2816 x 1584). */
        const uint32_t max_w = pbz_direct_mode() ? 3840u : 2560u;
        const uint32_t max_h = pbz_direct_mode() ? 2160u : 1440u;
        if (w < 256 || h < 144 || w > max_w || h > max_h || !(idle || settle >= WARP_SETTLE))
            return 0;
        const uint32_t set = last_set ^ 1;
        prep_stage(set, words);
        copy(snap_words, words, sizeof words);
        settle = 0;
        last_set = set;
        snap_w = w, snap_h = h;
        snap_used = snap_count;
        snap_set = set;
        __atomic_store_n(&a->fn_after, (uint64_t)(uintptr_t)&after_apply, __ATOMIC_RELEASE);
        return 0; /* the first prep comes with the game's next frame */
    } else if (described && snap_set <= 1) {
        if (pbz_direct_mode() && a->fn_after == (uint64_t)(uintptr_t)&after_apply) {
            const uint64_t number = snap_count;
            const uint32_t slot = (uint32_t)(number % SLOTS);
            if (pbz_snapshot_ready(a, words, snap_set, slot) && snap_take()) {
                const uint32_t vr = pbz_view_rect();
                const uint32_t place = (uint32_t)(number % PREP_RING);
                uint8_t *const t = prep_table(snap_set, place);
                bind_game_image(t, S_PREP, 1, words);
                bind_game_image(t, S_PREP, 2, words + 8);
                flush(t, FSR3_TABLE_STEP);
                copy(snap_words, words, sizeof words);
                snap_w = pbz_w;
                snap_h = pbz_h;
                struct fsr3_block block = { 0 };
                union { uint32_t u; float f; } sec = { a->fov_was };
                block.t = (sec.f >= 0.5f && sec.f <= 1.0f) ? sec.f : 1.0f;
                block.flags = (a->cut ? F_STALE | F_CUT : 0) | F_PBZ_POLAR | (pbz_mfsr_mode() ? F_PBZ_MFSR : 0u);
                block.num_levels = OF_LEVELS, block.dir = gens_max, block.w = MW, block.h = MH;
                block.seq = (uint32_t)(number + TAG_BASE - 1);
                block.rw = vr >> 16;
                block.rh = vr & 0xffffu;
                block.pass = S_PREP;
                copy(prep_block(snap_set, place), &block, sizeof block);
                flush(prep_block(snap_set, place), sizeof block);
                pbz_prep_pending = 1;
                pbz_prep_set = snap_set;
                pbz_prep_slot = slot;
                pbz_prep_place = place;
                pbz_prep_prev = ~0u;
                snap_count_set = snap_set;
                snap_count++;
                g->snaps++;
            }
        }
        const uint64_t snaps = snap_count;
        fresh = snaps == snap_used + 1 && snap_count_set == snap_set;
        snap_used = snaps;
    }
    if (snap_set > 1)
        return 0;
    zero_run = fresh ? 0 : zero_run + 1;

    /* his block (fsr3.inc fsr3_record, phase 2). B: the newest prep, A: the one before */
    const uint32_t seq = (uint32_t)(snap_used - 1 + TAG_BASE), slot = seq % SLOTS;
    const uint32_t cur = block_no++ & 1;
    const int cut = fresh && (a->cut || scene_trial_cut()); /* the trial scope_cut (core/scene.c), off by default */
    const int stale = !fresh && zero_run >= STALE_RUN;
    if (hdr_format() != last_format) { /* 8-bit to 10-bit or back: the history's frames are the other encoding */
        last_format = hdr_format();
        last_seq = 0;
    }
    const int first = !fresh || last_seq != seq - 1;
    const int active = !first && !cut && !hdr_pending(); /* his: no generated frame while the path may change */
    if (pbz_prep_pending && active)
        pbz_prep_prev = (slot + SLOTS - 1u) % SLOTS;
    const uint32_t gens = count;
    const float t0 = gens == 2 ? 1.0f / 3.0f : 0.5f, t1 = 2.0f / 3.0f;
    struct fsr3_block pc = { 0 };
    pc.num_levels = OF_LEVELS, pc.seq = seq, pc.rw = snap_w, pc.rh = snap_h;
    /* fsr3_bits_off (debug build): his rule bits left out, to measure what each costs. The setting hud as his HUD row
     * (fsr3.inc fsr3_record, menu.inc): 1 = ALWAYS (his hudalways, bit 6: the minimap and the compass held without
     * the HUD check; the HDR presets set it, as his AUTO in HDR), 2 = SOFT (his nohudmask: bit 2 off, no HUD box) */
    const int32_t hud = NG_SW(&cfg, hud);
    pc.flags = (FLAGS_ON & ~(uint32_t)NG_SW(&cfg, fsr3_bits_off) & (hud == 2 ? ~F_HUD : ~0u)) |
               (hud == 1 ? F_HUD_ALWAYS : 0) | (active ? F_ACTIVE | F_B_PREPPED : F_FIRST) |
               (stale || cut ? F_STALE : 0) | (cut ? F_CUT : 0) | (NG_SW(&cfg, pan_fix) & 32 ? F_PASSING : 0) |
               (NG_SW(&cfg, hold_fix) & 8 ? F_HOLD_LONE : 0) |
               (hdr_format() == NG_FMT_RGB10A2 ? F_10BIT : 0);
#ifdef NG_DEBUG_BUILD
    /* debug_view 19: the added frame tinted by the rule that made each pixel (as MOTION's 19); 20: his own tints */
    pc.flags |= NG_SW(&cfg, debug_view) == 19 ? F_NG_VIEW : NG_SW(&cfg, debug_view) == 20 ? F_HIS_VIEWS : 0;
#endif
    plan_count = 0;
    plan_place = frame_no++ % RING;
    /* the HUD check's last answer (hud.comp half 0: tags 3), for POST's 10-bit pass: the minimap's size (core/post.c).
     * The GPU wrote the word: the CPU's copy of its line goes first */
    {
        const uint32_t *const answer = (const uint32_t *)(work + tags_at) + 3;
        flush(answer, 4);
        post_hud_answer(*answer, seq);
    }
    /* status.txt's count of the game frames made from the optical flow alone (hitches=, core/hitch.c). The resolve
     * decides it on the GPU and nothing tells the CPU, so the CPU reads the same counter: that of the last frame with
     * added frames, one frame later. By then the GPU has run that frame's prep unless it is more than a frame behind
     * (then the count is short, and the frame may be missed), and the render thread, one frame ahead of this flip, has
     * cleared no word but the one two frames on (fsr3_mvc.glsl). Only at the very next frame: later the word may be
     * another frame's */
    if (flow_seq && seq != flow_seq) {
        if (seq == flow_seq + 1) {
            const uint32_t *const bad = (const uint32_t *)(work + tags_at) + MVC_TAG + (flow_seq & 3u);
            flush(bad, 4);
            if (*bad >= MVC_BAD)
                hitch_flow_only();
        }
        flow_seq = 0;
    }
    const uint64_t frame_b = launch->game_buffer[index];
    const uint32_t of_gx = (of_raw[0].width + 7) / 8, of_gy = (of_raw[0].height + 7) / 8;
    /* the game's UI layer (core/ui.c): only with the setting ui_masks and a layer the loader looks for; else nothing
     * of this frame differs from FSR3 without it */
    masks.flags = 0, masks.motion = 0;
    mask_b.flags = 0;
    if (pbz_direct_mode()) {
        pc.flags &= ~(F_HUD | F_HUD_ALWAYS | F_HUD_EXTRA | F_SHADOW_HOLD | F_CAR_RELIGHT | F_CAR_ROAD);
        pc.ui |= 8192u; /* UI_PBZ: keep PBZ alpha UI fallback even when 4K UI masks are off */
    }
    const int layer = ui_fsr3_start();
    if (layer) {
        ui_frame(!active, 0, called, gens, 0, snap_w, snap_h, text_older(index), frame_b, 0, 0);
        add_ui();
        ui_mask_b_now(&mask_b);
        if (ui_masks_now(&masks)) {
            pc.mask_b = masks.mask_b, pc.mask_a = masks.mask_a, pc.ui |= masks.flags;
            pc.flags |= (masks.exact ? F_UI_EXACT : 0) | (masks.tint ? F_UI_TINT : 0);
        }
    }

    if (!active) {
        /* his first block and his menu / cut block in one: B's luma (not in a menu: no new B), then the game's newer
         * frame as it is (F_FIRST: the resolve copies B) */
        if (fresh) {
            add_luma(&pc, cur, frame_b, 1);
            for (uint32_t l = 0; l + 1 < OF_LEVELS; l++)
                add_down(&pc, cur, l, 1);
        }
        for (uint32_t j = 0; j < gens; j++) {
            pc.t = j == 0 ? t0 : t1;
            add_resolve(&pc, j, slot, buffers[j], index, j + 1 == gens);
        }
        last_seq = fresh ? seq : 0;
        g->real_frames++;
        g->fsr3_as_is++;
    } else {
        uint8_t *t;
        /* his has_hud: the HUD check runs while the HUD rules are on (the setting hud 0 or 1), its half 1 with his
         * element boxes. With the exact UI masks the resolve does not read its answers; it runs all the same, as his,
         * so its holds and answers are current in a frame without them */
        const int hud = (pc.flags & F_HUD) != 0, hud_votes = hud && (pc.flags & F_HUD_EXTRA);
        /* NG's own (ps5-mvfg has no Large panel): with the setting hud 2 half 0 still runs while the game's UI layer
         * is in use. Its answer on the minimap's size (tags 3, bit 2) is read whatever the HUD rules are: by UI
         * motion for the box it holds still (shaders/fsr3/uimotion.comp) and by POST's 10-bit pass for the box it
         * does not sharpen (post_hud_answer above). Without the check both took the Default panel's box for the
         * Large panel. Its other answers stay unread: the resolve's HUD rules are off (bit 2) */
        const int hud_size = hud || (layer && !pbz_direct_mode());
        /* group 1: the scatter's targets cleared (his pass 11's bit 9), B's luma, the optical flow's keys cleared, the
         * HUD check's half 0 (its holds from the last votes, the votes cleared, the minimap and the compass) */
        pc.dir = gens, pc.w = MW, pc.h = MH;
        t = add(S_CLEAR, &pc, ng_groups(MW, 8), ng_groups(MH, 8), 0);
        bind_write(t, S_CLEAR, 4, &lvl[0][1]);
        bind_write(t, S_CLEAR, 5, &lvl[1][1]);
        bind_buffer(t, S_CLEAR, 6, keys_at, keys_bytes);
        add_luma(&pc, cur, frame_b, 0);
        pc.dir = gens, pc.w = of_raw[0].width, pc.h = of_raw[0].height;
        t = add(S_OF_CLEAR, &pc, of_gx, of_gy, !hud_size);
        bind_read(t, S_OF_CLEAR, 1, &of_raw[0], NG_NEAREST);
        bind_buffer(t, S_OF_CLEAR, 2, of_keys_at, of_keys_bytes);
        bind_write(t, S_OF_CLEAR, 3, &of_ab[0]);
        bind_write(t, S_OF_CLEAR, 4, &of_ab[1]);
        if (hud_size)
            add_hud(&pc, 0, index);
        /* group 2: B's motion to the added frame's time, the keys; luma 480 -> 240; the HUD check's half 1 (the
         * elements' votes, after half 0 cleared them) */
        pc.dir = gens, pc.t = t0, pc.w = MW, pc.h = MH;
        t = add(S_SKEYS, &pc, ng_groups(MW, 8), ng_groups(MH, 8), 0);
        bind_read(t, S_SKEYS, 1, &dm[slot], NG_NEAREST);
        bind_buffer(t, S_SKEYS, 2, keys_at, keys_bytes);
        add_down(&pc, cur, 0, !hud_votes);
        if (hud_votes)
            add_hud(&pc, 1, index);
        /* group 3: the winners into the field; luma 240 -> 120 */
        pc.dir = gens, pc.t = t0, pc.w = MW, pc.h = MH;
        t = add(S_SWRITE, &pc, ng_groups(MW, 8), ng_groups(MH, 8), 0);
        bind_read(t, S_SWRITE, 1, &dm[slot], NG_NEAREST);
        bind_buffer(t, S_SWRITE, 2, keys_at, keys_bytes);
        bind_write(t, S_SWRITE, 3, &lvl[0][1]);
        bind_write(t, S_SWRITE, 4, &lvl[1][1]);
        add_down(&pc, cur, 1, 1);
        /* group 4: the field's pyramid down, levels 2..5; search at level 2 */
        for (uint32_t j = 0; j < gens; j++)
            add_down4(&pc, j, 0, 0);
        add_search(&pc, cur, 2);
        /* group 5: levels 6..9; scale 2 -> 1 */
        for (uint32_t j = 0; j < gens; j++)
            add_down4(&pc, j, 1, 0);
        add_scale(&pc, cur, 1);
        /* groups 6..13: the pyramid up, level 8 to 1, each beside one optical flow pass */
        for (uint32_t step = 0; step < 8; step++) {
            const uint32_t l = 8 - step;
            const int of_step = step < 5;
            for (uint32_t j = 0; j < gens; j++)
                add_up(&pc, j, l, j + 1 == gens && !of_step);
            if (step == 0)
                add_search(&pc, cur, 1);
            else if (step == 1)
                add_scale(&pc, cur, 0);
            else if (step == 2)
                add_search(&pc, cur, 0);
            else if (step == 3 || step == 4) {
                const uint32_t which = step == 3 ? S_OF_SCATTER : S_OF_RESOLVE;
                pc.dir = gens, pc.t = t0, pc.w = of_raw[0].width, pc.h = of_raw[0].height;
                t = add(which, &pc, of_gx, of_gy, 1);
                if (which == S_OF_SCATTER) {
                    bind_read(t, which, 1, &of_raw[0], NG_NEAREST);
                    bind_read(t, which, 2, &luma[cur][0], NG_NEAREST);
                    bind_read(t, which, 3, &luma[cur ^ 1][0], NG_NEAREST);
                    bind_buffer(t, which, 4, of_keys_at, of_keys_bytes);
                    bind_write(t, which, 5, &of_pred[0]);
                } else {
                    bind_read(t, which, 1, &of_pred[0], NG_NEAREST);
                    bind_buffer(t, which, 2, of_keys_at, of_keys_bytes);
                    bind_write(t, which, 3, &of_ab[0]);
                    bind_write(t, which, 4, &of_ab[1]);
                }
            }
        }
        /* UI motion (his mvfg.comp PASS 13 on frame seq's vectors, dm[slot]), his place right before the resolves: with
         * the exact masks on (his bit 12 and g_fg_uimo_on; core/ui.c says so, and counts the frame), UI that moves with
         * the world is moved, not held - the resolves' bit 14. The masks' pass and their check ran first in the frame
         * (add_ui: MOTION's early timing, as his g_gen_early). Its block: pc.dir added frames, pc.t the first one's
         * time (his fg_push ntimes and t0; the second's is 2 / 3 in the shader, as in his scatter passes) */
        if (masks.motion) {
            pc.dir = gens, pc.t = t0;
            add_uimo(&pc, 0, slot);
            add_uimo(&pc, 1, slot);
            pc.flags |= F_UI_MOVE;
        }
        /* group 14: the resolves at 3840x2160, one per added frame */
        for (uint32_t j = 0; j < gens; j++) {
            pc.t = j == 0 ? t0 : t1;
            add_resolve(&pc, j, slot, buffers[j], index, j + 1 == gens);
        }
        last_seq = seq;
        flow_seq = seq;
        g->warp_frames++;
        g->fsr3_generated++;
    }
    flush(ring_block(plan_place, 0), plan_count * UBO_BYTES);
    if (NG_SW(&cfg, fsr3_cost) & COST_FLUSH) { /* what add() and the binds wrote: inside each shader's table_bytes */
        for (uint32_t i = 0; i < plan_count; i++)
            if (plan[i].shader < S_COUNT) /* a UI pass's table: core/ui.c flushed it */
                flush(ring_table(plan_place, i), sh_of[plan[i].shader]->table_bytes);
    } else
        flush(ring_table(plan_place, 0), plan_count * FSR3_TABLE_STEP);
    g->fsr3_passes = plan_count;
    return 1;
}

/* the passes fsr3_ready planned; a barrier where one of his groups ends. 0, or fail() was called.
 * Inside a group the passes are independent: none reads or writes what another of the group writes, none writes what
 * another reads. By their bindings (R read, W written; g = each added frame, c = this block's luma set):
 *   1  clear W lvl[g][1], keys | luma R frame B, W luma[c][0] | of_clear R of_raw[0], W of_keys, of_ab[g] |
 *      hud0 R frames A and B, the UI masks (written before this group, core/ui.c's mask pass), RW tags 3..8, 15,
 *      227, 232
 *   2  skeys R dm[slot], W keys (atomics) | down R luma[c][0], W luma[c][1] | hud1 R frames A and B, W tags 4..8,
 *      227 (atomics)
 *   3  swrite R dm[slot], keys, W lvl[g][1] | down R luma[c][1], W luma[c][2]
 *   4  down4 R lvl[g][1], W lvl[g][2..5] (one per g) | search R luma[*][2], of_filt[2], scd, W of_raw[2]
 *   5  down4 R lvl[g][5], W lvl[g][6..9] | scale R luma[*][2], of_raw[2], scd, W of_pred[1]
 *   6..13  up R lvl[g][l+1], W lvl[g][l] (l = 8..1, one per g) | 6 search R luma[*][1], of_pred[1], W of_raw[1];
 *      7 scale R luma[*][1], of_raw[1], W of_pred[0]; 8 search R luma[*][0], of_pred[0], W of_raw[0]; 9 of_scatter
 *      R of_raw[0], luma[*][0], W of_keys, of_pred[0]; 10 of_resolve R of_pred[0], of_keys, W of_ab[g]; 11..13 alone
 *   UI motion (only with the exact masks), each half a group of its own: half 0 R dm[slot], tags 12..14, 28, RW the
 *      masks' buffer (R the masks of A and B, W its tiles and lists), W tags 22, 24..27, 29, 30; half 1 R tag 22, RW
 *      the tiles and lists, W tags 23, 24, 26, 28, 29
 *   14 resolve R frames A and B, of_ab[g], lvl[g][1], dm, tags, masks, W its added frame (one per g)
 * The PC stand-in GPU (tests/host/inject_test.c) checks this on every frame from the shaders' own bindings. With
 * fsr3_cost's bit 1 a pass whose group goes on has no partial flush at its end, so the next one's waves start beside
 * its own. The group's last pass keeps it: the barrier after it then finds the whole group done. */
int fsr3_emit(struct cb_head *cb)
{
    const int groups = (NG_SW(&cfg, fsr3_cost) & COST_GROUPS) != 0;
    /* PBZ: emit S_PREP right after stage_emit_begin's EOP barrier and before plan[0]'s OFF_FSR3 barrier,
     * only when FSR3 is actually selected for this flip. */
    if (pbz_prep_pending) {
        const uint32_t set = pbz_prep_set, slot = pbz_prep_slot, place = pbz_prep_place, prev = pbz_prep_prev;
        pbz_prep_pending = 0;
        uint32_t words[NG_DISPATCH_MAX_WORDS];
        struct ng_words w = { words, words + NG_DISPATCH_MAX_WORDS, 0 };
        if (ng_emit_dispatch(&w, sh_of[S_PREP], code_at(S_PREP), (uint64_t)(uintptr_t)prep_table(set, place),
                             ng_groups(MW, sh_of[S_PREP]->workgroup[0]), ng_groups(MH, sh_of[S_PREP]->workgroup[1])) != 0) {
            fail(NG_FAIL_CMD_SPACE, -5);
            return -1;
        }
        if (put(cb, words, (uint32_t)(w.at - words)) != 0)
            return -1;
        ui_note(cb->up, cb->down);
        pbz_submitted(set, slot, prev);
    }
    for (uint32_t i = 0; i < plan_count; i++) {
        uint32_t words[NG_BARRIER_WORDS + NG_DISPATCH_MAX_WORDS];
        struct ng_words w = { words, words + sizeof words / sizeof words[0], 0 };
        const int ui = plan[i].shader >= S_COUNT; /* a pass of core/ui.c: its shader, code and table are that file's */
        const struct ngs_header *sh = ui ? ui_shader(plan[i].shader - S_COUNT) : sh_of[plan[i].shader];
        const uint64_t code = ui ? ui_code_at(plan[i].shader - S_COUNT) : code_at(plan[i].shader);
        const uint64_t table = ui ? ui_table(plan[i].place, plan[i].shader - S_COUNT) : (uint64_t)(uintptr_t)ring_table(plan[i].place, i);
        const uint32_t gx = ui ? ng_groups(plan[i].gx, sh->workgroup[0]) : plan[i].gx;
        const uint32_t gy = ui ? ng_groups(plan[i].gy, sh->workgroup[1]) : plan[i].gy;
        if (i == 0 || plan[i - 1].barrier_after) /* the first: after NG's other work of this frame */
            ng_emit_barrier(&w, (uint64_t)(uintptr_t)gpu + OFF_FSR3, ++barrier_no);
        const int last = plan[i].barrier_after || i + 1 == plan_count;
        if (ng_emit_dispatch_ex(&w, sh, code, table, gx, gy, last || !groups) != 0) {
            fail(NG_FAIL_CMD_SPACE, -5);
            return -1;
        }
        if (put(cb, words, (uint32_t)(w.at - words)) != 0)
            return -1;
    }
    return 0;
}
