/* motion.c - MOTION: the added frame made from the game's motion vectors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The method is ps5-mvfg's (Sword): shaders/common/ng_motion.glsl names the passes. This file gives them their
 * memory and their tables and puts them into the game's command streams:
 *   snap     on the render thread, right after the game's upscaler (after_apply, called by the upscaler's blob):
 *            the game's motion image is only sure to hold motion while the upscaler reads it;
 *   the rest at the flip, after NG's other work of that frame (motion_emit).
 * Needs: the display's layout proven (the tile test) and the upscaler's blob in the game. Without them the caller
 * shows the mix. With them but without a fresh snapshot (a menu: the upscaler rests) or at a camera cut, the added
 * frame is the nearer game frame as it is (scene.c decides; ps5-mvfg's rule).
 *
 * Memory. The passes work in plain buffers sized for the game's render size at that moment: SLOTS snapshot slots
 * (the newer frame's, the one before's, and one the game's next frame may already write), the keys, the field with its
 * pyramid, the Guard's buffer and the dilated copy of the newer frame's snapshot (shaders/motion/clear.comp, PREP: made
 * once per game frame, read by every added frame's scatter). They are taken from the game's
 * free direct memory when MOTION first runs and anew when the render size grows; the stub gives them back at the
 * stop (struct ng_shared: motion_base).
 *
 * Tables and blocks. What the GPU reads must not change under work it still has, so:
 *   - the snapshot's tables exist twice ("sets"). They name the game's motion and depth images; when the game
 *     makes those anew, the other set is written and the render thread is pointed at it (`snap_set`);
 *   - everything the flip's passes read is written anew each frame into one of RING places.
 */
#include "core.h"
#include "motion_flags.h"

enum { SH_RESOLVE, SH_SNAP, SH_CLEAR, SH_PREP, SH_KEYS, SH_WRITE, SH_DOWN, SH_UP, SH_HOLES,
       SH_GUARD_REF, SH_GUARD_MASK, SH_GUARD_GROW, SH_GUARD_REC, SH_GUARD_APPLY, SH_COUNT };
extern const uint8_t ng_motion_resolve[], ng_motion_resolve_end[], ng_motion_snap[], ng_motion_snap_end[],
    ng_motion_clear[], ng_motion_clear_end[], ng_motion_prep[], ng_motion_prep_end[], ng_motion_keys[],
    ng_motion_keys_end[], ng_motion_write[], ng_motion_write_end[], ng_motion_down[], ng_motion_down_end[],
    ng_motion_up[], ng_motion_up_end[], ng_motion_holes[], ng_motion_holes_end[], ng_motion_guard_ref[],
    ng_motion_guard_ref_end[], ng_motion_guard_mask[], ng_motion_guard_mask_end[], ng_motion_guard_grow[],
    ng_motion_guard_grow_end[], ng_motion_guard_rec[], ng_motion_guard_rec_end[], ng_motion_guard_apply[],
    ng_motion_guard_apply_end[];
#define FLAG_PREV    1u
#define FLAG_COUNTER 2u
#define FLAG_LEVEL0  4u
#define FLAG_REAL    8u
#define FLAG_VIEW    16u
#define FLAG_MIX     64u /* with FLAG_REAL: the two game frames mixed at t, not the nearer one (shaders/motion/scene.glsl) */
/* bits 8..15: the debug view. 32 and from bit 16 the rule settings same_place, pan_fix and hold_fix (motion_flags.h) */

/* the pyramid: down to 5 x 3 at a 2560 x 1440 render. Sword's build 23 (FG_LEVELS 9: levels 0..9, was 6): a hole
 * farther than a coarsest cell or two from anything scattered finds no motion and shows A unwarped. Every sky texel
 * is such a hole (the game's sky vector throws it off the screen): with 9 levels the top of a wide sky stood still
 * in a pan at 2560 x 1440, and very fast pans left a band of double image at the screen's edge */
#define LEVELS 10u
#define PAIRS  (LEVELS - 1)
#define REACH_LEVEL 6u /* the pyramid up at level 0 looks at most 64 texels out (shaders/motion/up.comp): one cell of
                        * this level */
_Static_assert(REACH_LEVEL < LEVELS && (1u << REACH_LEVEL) == 64u, "up.comp's reach is 64 texels, a cell of level 6");
#define SLOTS  3u /* snapshots kept apart. The game's render thread is a frame ahead of the flip: with two, its next
                   * snapshot wrote the slot the flip's passes still read (console, 0.5.0: the right third of the older
                   * frame's depth was the next frame's) */
#define FRAMES 2u /* added frames for one frame of the game, at most */
#define RING   FRAME_RING /* frames whose tables are kept apart: core/show.c keeps fewer in flight (core.h) */
/* the tables of one frame, in the order they run (T_CLEAR: the clear, or the prep in a game frame's first) */
enum { T_CLEAR, T_KEYS, T_WRITE, T_DOWN, T_UP = T_DOWN + PAIRS, T_HOLES = T_UP + PAIRS, T_RESOLVE,
       T_GUARD_REF, T_GUARD_MASK, T_GUARD_GROW, T_GUARD_REC, T_GUARD_APPLY, T_COUNT };
#define RING_TABLES 0x300u /* a ring place: its blocks (one for each pair of levels), then from here its tables */
_Static_assert(PAIRS * UBO_BYTES <= RING_TABLES, "the ring's blocks overlap its tables");
_Static_assert(RING_TABLES + T_COUNT * TABLE2_STEP <= MOTION_RING_STEP, "a ring place holds less than a frame's tables");
_Static_assert(OFF_MOTION_RING + RING * FRAMES * MOTION_RING_STEP <= OFF_POST_CODE, "MOTION's ring runs into POST");

static const uint8_t *file_of[SH_COUNT], *file_end[SH_COUNT];
static const struct ngs_header *sh_of[SH_COUNT];
static uint32_t code_off[SH_COUNT]; /* each shader's code, from OFF_MOTION_CODE: one after the other, the resolve first */
static uint32_t state; /* 0 = not looked at, 1 = usable, 2 = not usable */
static uint32_t code_state; /* the same for the shaders' code in NG's GPU block (code_place) */

/* the work memory */
static uint8_t *work;
static int64_t work_phys;
static uint64_t work_bytes, work_texels, work_room; /* texels: the render size it is laid out for; room: the largest it holds */
static uint32_t level_w[LEVELS], level_h[LEVELS], level_at[LEVELS]; /* at: in words, from the field's start */
/* at: bytes from the start of `work` */
static uint64_t snap_bytes, keys_at, keys_bytes, field_at, field_bytes, guard_at, guard_bytes, dil_at, dil_bytes;

/* the snapshot */
static uint32_t snap_words[16]; /* the game's words for its motion image, then its depth image: what the set in use is for */
static uint32_t settle;         /* frames since the sets were switched */
static uint32_t last_set = 1;   /* the set written last */
static uint32_t unused = WARP_SETTLE; /* frames in a row in which nothing of MOTION's was put for the GPU */
static volatile uint32_t snap_set = ~0u; /* the set the render thread uses; ~0 = none */
static volatile uint32_t snap_w, snap_h;
static volatile uint64_t snap_count;     /* snapshots put into the game's stream; the next goes to slot count % SLOTS */
static volatile uint32_t snap_count_set; /* the set the last of them used */
static uint64_t snap_used, seen_calls;
static uint32_t had_snapshot;            /* the frame before had one, in the slot before */
static uint32_t frame_no, barrier_no;
static uint32_t pbz_snap_pending, pbz_snap_set, pbz_snap_slot, pbz_snap_prev;

/* this frame's plan, from motion_ready to motion_emit */
static struct pass {
    uint8_t shader, table;
    uint16_t place;
    uint32_t width, height;
} plan[FRAMES * T_COUNT + UI_COUNT]; /* shader SH_COUNT + i: the UI pass i (core/ui.c), at most UI_COUNT a frame */
_Static_assert(SH_COUNT + UI_COUNT <= 0xff, "a plan entry names a UI pass as SH_COUNT + i in a byte");
_Static_assert(UI_COUNT <= 0xff, "a UI pass's table number is a byte");
/* the UI passes' places (core/ui.c) follow MOTION's ring place by place, outside it: the ring's step and its table
 * count stay MOTION's own */
_Static_assert(OFF_MOTION_RING + RING * FRAMES * MOTION_RING_STEP <= OFF_UI, "MOTION's ring runs into the UI places");
_Static_assert(OFF_UI + RING * FRAMES * UI_PLACE_STEP <= OFF_UI_STATE, "the UI places of MOTION's ring overlap the UI state");
static uint32_t plan_count, plan_place;

#ifdef NG_DEBUG_BUILD
/* GPU time by pass group (status.txt motion_gpu=, struct ng_shared mo_gpu): motion_emit writes the GPU's clock
 * (ng_emit_stamp) before the first pass and after the last pass of each group of an added frame, into the frame's place
 * of STAMP_MAX stamps; the frame that takes that place again, RING frames later, adds them up (the one before is done
 * on the GPU then: core/show.c keeps fewer in flight). A group's time is from the stamp before it to its own: its
 * passes and the barriers between them. With fsr3_cost 4 a pass that runs beside the next gets no stamp: its time
 * goes to the next one's group */
#define STAMPS    0xc00u /* from OFF_MOTION */
#define STAMP_MAX 24u
_Static_assert(0x400u + 2u * SLOTS * TABLE2_STEP <= STAMPS && STAMPS + RING * STAMP_MAX * 8u <= OFF_MOTION_RING - OFF_MOTION,
               "MOTION's stamps overlap the snapshot's tables or its ring");
static uint8_t stamp_group[RING][STAMP_MAX]; /* the group each stamp ends (NG_MO_GPU_*) */
static uint32_t stamp_n[RING], stamp_ring;   /* stamps written for each place (0 = none to read); this frame's place */
static uint64_t stamp_cpu[RING], stamp_first, stamp_first_cpu; /* the processor's ticks at each frame's emit; the first read */

static uint64_t *stamps(uint32_t r)
{
    return (uint64_t *)(gpu + OFF_MOTION + STAMPS + r * STAMP_MAX * 8u);
}

static uint32_t group_of(const struct pass *p)
{
    if (p->shader >= SH_COUNT)
        return p->shader - SH_COUNT == UI_MASK || p->shader - SH_COUNT == UI_CHECK ? NG_MO_GPU_UI_LAYER : NG_MO_GPU_HUD;
    return p->shader == SH_RESOLVE ? NG_MO_GPU_RESOLVE : p->shader == SH_HOLES ? NG_MO_GPU_HOLES :
           p->shader >= SH_GUARD_REF ? NG_MO_GPU_GUARD : NG_MO_GPU_FIELD;
}

/* the stamps of the frame that had place r: into the sums, then zeros in their place (a frame whose words never ran
 * on the GPU leaves them so, and is left out) */
static void stamps_read(uint32_t r)
{
    const uint32_t n = stamp_n[r];
    stamp_n[r] = 0;
    if (n < 2)
        return;
    uint64_t *const s = stamps(r);
    flush(s, n * 8u); /* the GPU wrote them: the CPU's copy of those lines goes */
    uint64_t sum[NG_MO_GPU_GROUPS] = { 0 };
    int bad = 0;
    for (uint32_t i = 1; i < n && !bad; i++) {
        bad = !s[i - 1] || s[i] < s[i - 1];
        sum[stamp_group[r][i]] += s[i] - s[i - 1];
    }
    if (bad) {
        g->mo_gpu_bad++;
    } else {
        for (uint32_t k = 0; k < NG_MO_GPU_GROUPS; k++)
            g->mo_gpu[k] += sum[k];
        g->mo_gpu_frames++;
        if (!stamp_first)
            stamp_first = s[0], stamp_first_cpu = stamp_cpu[r];
        else
            g->mo_gpu_span = s[0] - stamp_first, g->mo_gpu_span_cpu = stamp_cpu[r] - stamp_first_cpu;
    }
    for (uint32_t i = 0; i < n; i++)
        s[i] = 0;
    flush(s, n * 8u);
}

static int stamp_put(struct cb_head *cb, uint32_t group)
{
    uint32_t words[NG_STAMP_WORDS];
    struct ng_words w = { words, words + NG_STAMP_WORDS, 0 };
    const uint32_t i = stamp_n[stamp_ring];
    if (i >= STAMP_MAX)
        return 0;
    ng_emit_stamp(&w, (uint64_t)(uintptr_t)(stamps(stamp_ring) + i));
    stamp_group[stamp_ring][i] = (uint8_t)group;
    stamp_n[stamp_ring] = i + 1;
    return put(cb, words, NG_STAMP_WORDS);
}
#endif

static uint64_t code_at(uint32_t shader)
{
    return (uint64_t)(uintptr_t)gpu + OFF_MOTION_CODE + code_off[shader];
}

static uint8_t *snap_block(uint32_t set, uint32_t slot)
{
    return gpu + OFF_MOTION + 0x100 + (set * SLOTS + slot) * UBO_BYTES;
}

static uint8_t *snap_table(uint32_t set, uint32_t slot)
{
    return gpu + OFF_MOTION + 0x400 + (set * SLOTS + slot) * TABLE2_STEP;
}

static uint8_t *ring_block(uint32_t ring, uint32_t pair)
{
    return gpu + OFF_MOTION_RING + ring * MOTION_RING_STEP + pair * UBO_BYTES;
}

static uint8_t *ring_table(uint32_t ring, uint32_t table)
{
    return gpu + OFF_MOTION_RING + ring * MOTION_RING_STEP + RING_TABLES + table * TABLE2_STEP;
}

/* one entry of a table: the shader's binding `binding` */
static void bind_block(uint8_t *table, uint32_t shader, uint32_t binding, const uint8_t *block)
{
    uint32_t entry[4];
    ng_desc_uniform_buffer(entry, (uint64_t)(uintptr_t)block, UBO_BYTES);
    copy(table + ng_shader_binding(sh_of[shader], binding)->offset, entry, 16);
}

static void bind_buffer(uint8_t *table, uint32_t shader, uint32_t binding, uint64_t at, uint64_t bytes)
{
    uint32_t entry[4];
    ng_desc_storage_buffer(entry, (uint64_t)(uintptr_t)work + at, (uint32_t)bytes);
    copy(table + ng_shader_binding(sh_of[shader], binding)->offset, entry, 16);
}

/* a frame of the game or of NG, as shown: read with a filter, or written */
static void bind_frame(uint8_t *table, uint32_t shader, uint32_t binding, uint64_t address, int write)
{
    uint32_t entry[12];
    struct ng_image image;
    ng_image_tiled(&image, hdr_format(), shown_w, shown_h); /* 8 or 10 bits a channel (core/hdr.c) */
    image.address = address;
    if (write)
        ng_desc_storage_image(entry, &image);
    else
        ng_desc_sampled_image(entry, &image, NG_BILINEAR);
    copy(table + ng_shader_binding(sh_of[shader], binding)->offset, entry, write ? 32 : 48);
}

/* an image of the game by its own words (they name its layout and its compression data, which NG cannot know) */
static void bind_game_image(uint8_t *table, uint32_t shader, uint32_t binding, const uint32_t *words)
{
    uint32_t entry[12];
    struct ng_image image;
    ng_image_tiled(&image, NG_FMT_RGBA8, shown_w, shown_h);
    ng_desc_sampled_image(entry, &image, NG_NEAREST); /* for the sampler's words */
    copy(entry, words, 32);
    copy(table + ng_shader_binding(sh_of[shader], binding)->offset, entry, 48);
}

/* the size in an image's words (width - 1: 2 bits at the top of word 1, 12 at the bottom of word 2; height - 1: 14
 * bits of word 2 from bit 14) */
static void words_size(const uint32_t *words, uint32_t *w, uint32_t *h)
{
    *w = ((words[2] & 0xfffu) << 2 | words[1] >> 30) + 1;
    *h = (words[2] >> 14 & 0x3fffu) + 1;
}

/* does every shader have its bindings, of the kind this file writes? binding 0 is the block in all of them */
static int shaders_fit(void)
{
    static const struct { uint8_t shader, binding, stride; } want[] = {
        {SH_SNAP, 1, 48}, {SH_SNAP, 2, 48}, {SH_SNAP, 3, 16},
        {SH_CLEAR, 1, 16}, {SH_CLEAR, 2, 16}, {SH_PREP, 1, 16}, {SH_PREP, 2, 16}, {SH_PREP, 3, 16}, {SH_PREP, 4, 16},
        {SH_KEYS, 1, 16}, {SH_KEYS, 2, 16},
        {SH_WRITE, 1, 16}, {SH_WRITE, 2, 16}, {SH_WRITE, 3, 16},
        {SH_DOWN, 1, 16}, {SH_UP, 1, 16},
        {SH_HOLES, 1, 16}, {SH_HOLES, 2, 16}, {SH_HOLES, 3, 16},
        {SH_RESOLVE, 1, 48}, {SH_RESOLVE, 2, 48}, {SH_RESOLVE, 3, 16}, {SH_RESOLVE, 4, 16}, {SH_RESOLVE, 5, 16},
        {SH_RESOLVE, 6, 32},
        {SH_GUARD_REF, 1, 16}, {SH_GUARD_REF, 2, 16}, {SH_GUARD_MASK, 1, 16}, {SH_GUARD_MASK, 2, 16},
        {SH_GUARD_GROW, 2, 16}, {SH_GUARD_REC, 1, 16}, {SH_GUARD_REC, 2, 16},
        {SH_GUARD_APPLY, 2, 16}, {SH_GUARD_APPLY, 3, 48}, {SH_GUARD_APPLY, 4, 48}, {SH_GUARD_APPLY, 5, 32},
    };
    uint32_t at = 0;
    for (uint32_t i = 0; i < SH_COUNT; i++) {
        const struct ngs_binding *b = ng_shader_binding(sh_of[i], 0);
        if (ng_shader_check(file_of[i], (uint32_t)(file_end[i] - file_of[i])) != 0 || !b || b->stride != 16 ||
            sh_of[i]->table_bytes > TABLE2_STEP || sh_of[i]->address32_hi != shader->address32_hi)
            return 0;
        code_off[i] = at;
        at += (sh_of[i]->code_bytes + MOTION_CODE_ALIGN - 1) & ~(MOTION_CODE_ALIGN - 1);
    }
    if (at > OFF_MOTION - OFF_MOTION_CODE)
        return 0;
    for (uint32_t i = 0; i < sizeof want / sizeof want[0]; i++) {
        const struct ngs_binding *b = ng_shader_binding(sh_of[want[i].shader], want[i].binding);
        if (!b || b->stride != want[i].stride)
            return 0;
    }
    return 1;
}

static void work_drop(void)
{
    if (work && g->fn_munmap && g->fn_release_direct &&
        ((int32_t (*)(void *, uint64_t))(uintptr_t)g->fn_munmap)(work, work_bytes) == 0)
        ((release_fn)g->fn_release_direct)(work_phys, work_bytes);
    g->motion_base = 0;
    g->motion_bytes = 0;
    work = 0;
    work_bytes = work_texels = work_room = 0;
}

/* the buffers for a render size; 0 when the game has no such memory free, or when they need new memory and the old
 * may not go yet (may_drop 0) */
static int work_take(uint32_t w, uint32_t h, int may_drop)
{
    const uint64_t texels = (uint64_t)w * h;
    uint64_t cells = 0;
    for (uint32_t i = 0, lw = w, lh = h; i < LEVELS; i++, lw = (lw + 1) / 2, lh = (lh + 1) / 2)
        cells += (uint64_t)lw * lh;
    /* the Guard's buffer (shaders/motion/guard.comp): a word, two masks of 8x8 blocks, a record per texel */
    const uint64_t guard = pbz_direct_mode() ? 0 : (1 + 2 * (uint64_t)((w + 7) / 8) * ((h + 7) / 8) + texels) * 4;
    /* the game's UI layer's masks and UI motion are not in it: core/ui.c takes their buffer apart, and only once the
     * loader names a layer */
    /* PBZ TSR snapshots are already dilated by TSR. PS5 Pro PSSR (SIE_MFSR) uses raw SceneDepth +
     * SIE_MFSRVelocityBuffer, so it allocates the dilated copy and runs SH_PREP like generic games. */
    const uint64_t dilation = (pbz_direct_mode() && !pbz_mfsr_mode()) ? 0 : texels * 8;
    const uint64_t bytes = (texels * 8 * SLOTS + texels * 4 + cells * 8 + guard + dilation +
                            GPU_ALIGN - 1) & ~(uint64_t)(GPU_ALIGN - 1);
    if (!work || bytes > work_bytes) {
        if (work && !may_drop)
            return 0;
        work_drop();
        uint64_t free_bytes = 0;
        int64_t free_at = 0, phys = 0;
        if (g->fn_avail_direct &&
            ((avail_fn)g->fn_avail_direct)(0, (int64_t)g->direct_end, GPU_ALIGN, &free_at, &free_bytes) == 0 &&
            free_bytes < bytes + MOTION_RESERVE)
            return 0; /* the game keeps what it needs */
        int32_t rc = -1;
        for (int32_t type = 0; type <= 12 && rc != 0; type += 12)
            rc = ((alloc_fn)g->fn_alloc_direct)(0, (int64_t)g->direct_end, bytes, GPU_ALIGN, type, &phys);
        void *at = 0;
        if (rc != 0)
            return 0;
        if (((map_fn)g->fn_map_direct)(&at, bytes, 0x33, 0, phys, GPU_ALIGN) != 0 || !at) {
            if (g->fn_release_direct)
                ((release_fn)g->fn_release_direct)(phys, bytes);
            return 0;
        }
        work = at, work_phys = phys, work_bytes = bytes;
        work_room = texels;
        g->motion_phys = (uint64_t)phys, g->motion_bytes = bytes;
        g->motion_base = (uint64_t)(uintptr_t)at; /* last: from here on the stub gives it back at the stop */
    }
    work_texels = texels;
    snap_bytes = texels * 8 * SLOTS;
    keys_at = snap_bytes, keys_bytes = texels * 4;
    field_at = keys_at + keys_bytes, field_bytes = cells * 8;
    guard_at = field_at + field_bytes, guard_bytes = guard;
    dil_at = guard_at + guard_bytes, dil_bytes = dilation;
    uint32_t at = 0;
    for (uint32_t i = 0, lw = w, lh = h; i < LEVELS; i++, lw = (lw + 1) / 2, lh = (lh + 1) / 2) {
        level_w[i] = lw, level_h[i] = lh, level_at[i] = at;
        at += lw * lh * 2;
    }
    return 1;
}

/* The render thread's command buffer, in its context (the same struct and steps as the game's own PSSR wrapper
 * uses): where the next words go (`up`), where they must end (`down`, less the words held back), and a function
 * of the game that makes room. */
struct thread_cb {
    uint32_t *bottom, *top, *up, *down;
    uint64_t grow, grow_arg;
    uint32_t held;
};
#define CONTEXT_CB      0x12610u
#define CONTEXT_CHANGED 0x12124u /* a byte: "GPU state was set behind the game's back", as the game sets it around PSSR */

/* called by the upscaler's blob on the render thread, after the game's own function */
static void after_apply(struct ng_apply *a, uint64_t context)
{
    const uint32_t set = snap_set;
    if (a->pbz_direct || set > 1 || !context || (context & 7) || (a->seq & 1))
        return;
    if (!snap_take()) /* one snapshot for each frame of the game (core/scene.c, the setting snap_once) */
        return;
    struct thread_cb *cb = (struct thread_cb *)(uintptr_t)(context + CONTEXT_CB);
    if (!cb->bottom || cb->bottom > cb->up || cb->up > cb->down) {
        g->snap_refused++;
        return;
    }
    const uint32_t slot = (uint32_t)(snap_count % SLOTS);
    uint32_t words[NG_DISPATCH_MAX_WORDS];
    struct ng_words w = { words, words + NG_DISPATCH_MAX_WORDS, 0 };
    if (ng_emit_dispatch(&w, sh_of[SH_SNAP], code_at(SH_SNAP), (uint64_t)(uintptr_t)snap_table(set, slot),
                         ng_groups(snap_w, sh_of[SH_SNAP]->workgroup[0]),
                         ng_groups(snap_h, sh_of[SH_SNAP]->workgroup[1])) != 0)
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
    ui_note(cb->up, cb->down); /* the loader finds the game's UI layer in what the render thread writes from here */
    *(volatile uint8_t *)(uintptr_t)(context + CONTEXT_CHANGED) = 1;
    snap_count_set = set;
    snap_count++;
    g->snaps++;
}

/* The stage ends or pauses: no more snapshots, and the render thread is out of after_apply. The work memory stays
 * (the frame's last snapshot may not have run yet): the stub gives it back at the stop. Returns 1 if snapshots were on:
 * the caller then lets the game's frames with them pass before NG's memory goes. */
int motion_end(void)
{
    struct ng_apply *a = (struct ng_apply *)((uint8_t *)g + NG_APPLY_OFFSET);
    const int was_on = a->magic == NG_APPLY_MAGIC && a->fn_after != 0;
    snap_set = ~0u;
    pbz_snap_pending = 0;
    if (a->magic == NG_APPLY_MAGIC) {
        __atomic_store_n(&a->fn_after, 0, __ATOMIC_RELEASE);
        __asm__ volatile("mfence" : : : "memory"); /* the store is seen before busy is read (core/applystub.c) */
        for (uint32_t i = 0; i < 100000000u && a->busy; i++)
            __asm__ volatile("pause");
    }
    had_snapshot = 0;
    ui_rest(); /* nothing of MOTION's looks at the game's images now: its UI layer is named anew before it is read again */
    return was_on;
}

/* the work memory is MOTION's (struct ng_shared motion_*, as only one generator holds work memory) */
int motion_holds(void)
{
    return work != 0;
}

/* core/show.c, for another generator: the snapshots were stopped (motion_end) and nothing of MOTION is in flight. Its
 * memory goes back; asked again, MOTION takes it anew as at its first frame */
void motion_drop(void)
{
    pbz_snap_pending = 0;
    work_drop();
    unused = WARP_SETTLE;
}

/* the snapshot's tables for the game's images as they are now, into the set that is not in use */
static void snap_stage(uint32_t set, const uint32_t *words, uint32_t w, uint32_t h)
{
    for (uint32_t slot = 0; slot < SLOTS; slot++) {
        struct motion_block block = { 0 };
        block.render_w = (int32_t)w, block.render_h = (int32_t)h;
        block.display_w = (int32_t)shown_w, block.display_h = (int32_t)shown_h;
        block.cur = slot * w * h * 2;
        if (pbz_direct_mode())
            block.flags |= MOTION_FLAG_PBZ_POLAR | (pbz_mfsr_mode() ? MOTION_FLAG_PBZ_MFSR : 0u);
        copy(snap_block(set, slot), &block, sizeof block);
        flush(snap_block(set, slot), sizeof block);
        uint8_t *const table = snap_table(set, slot);
        bind_block(table, SH_SNAP, 0, snap_block(set, slot));
        bind_game_image(table, SH_SNAP, 1, words);
        bind_game_image(table, SH_SNAP, 2, words + 8);
        bind_buffer(table, SH_SNAP, 3, 0, snap_bytes);
        flush(table, TABLE2_STEP);
    }
}

static void plan_add(uint32_t shader, uint32_t table, uint32_t width, uint32_t height)
{
    plan[plan_count++] = (struct pass){ (uint8_t)shader, (uint8_t)table, (uint16_t)plan_place, width, height };
}

/* the UI passes of a stage (core/ui.c), into the plan */
static void ui_stage(uint32_t stage, uint32_t j)
{
    struct ui_pass p[UI_COUNT];
    for (uint32_t i = 0, n = ui_passes(stage, plan_place, j, p); i < n; i++)
        plan_add(SH_COUNT + p[i].shader, p[i].shader, p[i].width, p[i].height);
}

/* Can MOTION make this frame's added frame (into NG's buffer k, the game's newer frame being its buffer `index`)?
 * 1: its tables are written, motion_emit puts the passes; 0: the caller shows the mix.
 * idle: nothing of NG is in flight on the GPU. */
/* every shader checked and its code in NG's GPU block (once; the region is MOTION's alone). 1 = in place */
static int code_place(void)
{
    static const uint8_t *const files[SH_COUNT] = { ng_motion_resolve, ng_motion_snap, ng_motion_clear, ng_motion_prep,
                                                    ng_motion_keys, ng_motion_write, ng_motion_down, ng_motion_up,
                                                    ng_motion_holes, ng_motion_guard_ref, ng_motion_guard_mask,
                                                    ng_motion_guard_grow, ng_motion_guard_rec, ng_motion_guard_apply };
    static const uint8_t *const ends[SH_COUNT] = { ng_motion_resolve_end, ng_motion_snap_end, ng_motion_clear_end,
                                                   ng_motion_prep_end, ng_motion_keys_end, ng_motion_write_end,
                                                   ng_motion_down_end, ng_motion_up_end, ng_motion_holes_end,
                                                   ng_motion_guard_ref_end, ng_motion_guard_mask_end,
                                                   ng_motion_guard_grow_end, ng_motion_guard_rec_end,
                                                   ng_motion_guard_apply_end };
    if (!overlay_shader) /* the tile test's shader: the code's high address bits are checked against it */
        return 0;
    if (!code_state) {
        code_state = 2;
        for (uint32_t i = 0; i < SH_COUNT; i++)
            file_of[i] = files[i], file_end[i] = ends[i], sh_of[i] = (const struct ngs_header *)files[i];
        if (g->gpu_bytes < OFF_MOTION || !shaders_fit())
            return 0;
        for (uint32_t i = 0; i < SH_COUNT; i++) {
            copy((void *)(uintptr_t)code_at(i), (const uint8_t *)sh_of[i] + sh_of[i]->header_bytes, sh_of[i]->code_bytes);
            flush((void *)(uintptr_t)code_at(i), sh_of[i]->code_bytes);
        }
        code_state = 1;
    }
    return code_state == 1;
}

int motion_ready(const uint32_t *buffers, uint32_t count, uint32_t index, int idle)
{
    pbz_snap_pending = 0;
    struct ng_apply *a = (struct ng_apply *)((uint8_t *)g + NG_APPLY_OFFSET);
    if (!overlay_shader || state == 2 || a->magic != NG_APPLY_MAGIC)
        return 0; /* overlay_shader: set when the tile test passed */
    if (!state) {
        state = 2;
        if (g->gpu_bytes < OFF_MOTION_RING + RING * FRAMES * MOTION_RING_STEP || !code_place() ||
            RING_TABLES + T_COUNT * TABLE2_STEP > MOTION_RING_STEP || !ui_start(sh_of[SH_RESOLVE], sh_of[SH_GUARD_APPLY]))
            return 0;
        settle = WARP_SETTLE;
        snap_set = ~0u;
        *(volatile uint64_t *)(gpu + OFF_MOTION) = 0; /* the barrier's fence: its wait reads all 64 bits */
        flush(gpu + OFF_MOTION, 8);
        state = 1;
    }
    if (settle < WARP_SETTLE)
        settle++;
    if (snap_set <= 1 && a->fn_after != (uint64_t)(uintptr_t)&after_apply) {
        last_set = snap_set;
        snap_set = ~0u;
        had_snapshot = 0;
    }
    const uint64_t calls = a->calls;
    const int called = calls != seen_calls && (!a->pbz_direct || a->words_at[NG_APPLY_DEPTH]); /* the game called its upscaler since the last flip */
    seen_calls = calls; /* the calls per flip and the scene's verdict are counted at every flip by core/scene.c */

    /* what the game's upscaler was given this frame; a change: the other set */
    uint32_t words[16];
    const int described = ng_apply_words(a, words);
    int same = snap_set <= 1 && (!pbz_mfsr_mode() || dil_bytes > 0);
    for (uint32_t i = 0; i < 16; i++)
        same = same && words[i] == snap_words[i];
    uint32_t pbz_w = 0, pbz_h = 0;
    if (described && pbz_direct_mode()) {
        /* PBZ's VelocityFlatten is 2 rows taller than the render size (v0.3's Extent.Y + 2 pool guard): use the
         * depth image's height for the snapshot, while the motion T# keeps its real 1534-row extent */
        words_size(words + 8, &pbz_w, &pbz_h);
        /* PBZ 60->120 (mode 2): cap MOTION's internal vector field to 960px wide (4x4 blocks on 4K) while PBZ
         * keeps rendering at full resolution; snap.comp resamples cleanly. */
        if (mode_run() == 2 && pbz_w > 960u) {
            pbz_h = ((pbz_h * 960u + pbz_w / 2u) / pbz_w) & ~1u;
            pbz_w = 960u;
            if (pbz_h < 64u)
                pbz_h = 64u;
        }
    }
    /* PS5 Pro PSSR (SIE_MFSR) ping-pongs RDG pool textures frame-to-frame at the same extent. On PBZ's flip-thread
     * snapshot path, rebind only the retired current slot's T# descriptors in-place without resetting history. */
    const int pbz_rebind = described && !same && pbz_direct_mode() && work && snap_set <= 1 &&
                           a->fn_after == (uint64_t)(uintptr_t)&after_apply &&
                           pbz_w == snap_w && pbz_h == snap_h &&
                           (!pbz_mfsr_mode() || dil_bytes >= (uint64_t)pbz_w * pbz_h * 8);
    int fresh = 0;
    if (described && !same && !pbz_rebind) {
        /* The game made its images anew. Snapshots stop; the other set is written for the new images once nothing
         * reads what it held (and, when the render size grew past the memory, once nothing uses that memory: MOTION
         * rests for a few frames, the mix is shown, then the memory is taken anew). The game's UI layer may be gone
         * with them: dropped here, before any way out of this frame, and not read until the loader names it anew */
        ui_remade();
        if (snap_set <= 1) {
            last_set = snap_set;
            snap_set = ~0u;
        }
        had_snapshot = 0;
        /* Do not restage PBZ tables while an older frame can still read them. */
        if (pbz_direct_mode() && !pbz_set_available(last_set ^ 1u)) {
            unused++;
            return 0;
        }
        uint32_t w, h;
        if (pbz_direct_mode()) {
            w = pbz_w;
            h = pbz_h;
        } else {
            words_size(words, &w, &h);
        }
        const uint64_t texels = (uint64_t)w * h;
        const int holds = work && texels <= work_room && (!pbz_mfsr_mode() || dil_bytes >= texels * 8);
        /* the old memory goes back only when no snapshot naming it can still wait in the render thread's stream (a
         * frame ahead of the flip; they stopped `unused` flips ago) or on the GPU, and nothing of NG's runs. The
         * snapshots sit in the game's own command buffers and no marker of NG's tells when the GPU ran the last one,
         * so as at the stage's end and at a change of generator (core/show.c): MOTION_DRAIN flips. WARP_SETTLE flips
         * were one too few with the GPU FRAME_RING - 1 frames behind, which core/show.c allows: the last snapshot,
         * in the stream of the game's next frame, would have written memory already given back */
        const int settled = unused > MOTION_DRAIN; /* not `idle`: a GPU one frame late would never be */
        const int quiet = work ? settled : idle || unused >= WARP_SETTLE;
        if (w >= 64 && h >= 64 && (holds ? idle || settle >= WARP_SETTLE : quiet) && work_take(w, h, settled)) {
            const uint32_t set = last_set ^ 1;
            snap_stage(set, words, w, h);
            copy(snap_words, words, sizeof words);
            settle = 0;
            last_set = set;
            snap_w = w, snap_h = h;
            snap_set = set; /* the render thread's next snapshot uses the new set */
            __atomic_store_n(&a->fn_after, (uint64_t)(uintptr_t)&after_apply, __ATOMIC_RELEASE);
        } else {
            unused++;
            return 0;
        }
    } else if (described) {
        if (pbz_direct_mode() && work && snap_set <= 1 &&
            a->fn_after == (uint64_t)(uintptr_t)&after_apply) {
            const uint32_t slot = (uint32_t)(snap_count % SLOTS);
            if (pbz_snapshot_ready(a, words, snap_set, slot) && snap_take()) {
                uint8_t *const table = snap_table(snap_set, slot);
                bind_game_image(table, SH_SNAP, 1, words);
                bind_game_image(table, SH_SNAP, 2, words + 8);
                flush(table, TABLE2_STEP);
                copy(snap_words, words, sizeof words);
                const uint32_t vr = pbz_view_rect();
                struct motion_block *block = (struct motion_block *)snap_block(snap_set, slot);
                union { uint32_t u; float f; } sec = { a->fov_was };
                const float sf = (sec.f >= 0.5f && sec.f <= 1.0f) ? sec.f : 1.0f;
                block->fine_w = (int32_t)(vr >> 16);
                block->fine_h = (int32_t)(vr & 0xffffu);
                block->coarse_w = (int32_t)((float)shown_w * sf + 0.5f);
                block->coarse_h = (int32_t)((float)shown_h * sf + 0.5f);
                block->flags = MOTION_FLAG_PBZ_POLAR | (pbz_mfsr_mode() ? MOTION_FLAG_PBZ_MFSR : 0u);
                flush(block, sizeof *block);
                pbz_snap_pending = 1;
                pbz_snap_set = snap_set;
                pbz_snap_slot = slot;
                pbz_snap_prev = ~0u;
                snap_count_set = snap_set;
                snap_count++;
                g->snaps++;
            }
        }
        const uint64_t snaps = snap_count;
        fresh = snaps == snap_used + 1 && snap_count_set == snap_set;
        if (snaps != snap_used && !fresh)
            had_snapshot = 0; /* more than one since the last frame: which is which is not known */
        snap_used = snaps;
    }
    if (!work) {
        unused++;
        return 0;
    }
    unused = 0;

    /* this frame's block and tables */
#ifdef NG_DEBUG_BUILD
    stamp_ring = frame_no % RING;
    stamps_read(stamp_ring); /* the frame RING before, which had this place */
#endif
    const uint32_t place0 = (frame_no++ % RING) * FRAMES;
    const uint32_t texel_words = (uint32_t)work_texels * 2;
    const uint32_t cur = (uint32_t)((snap_used + SLOTS - 1) % SLOTS) * texel_words;
    const uint32_t before = (uint32_t)((snap_used + SLOTS - 2) % SLOTS) * texel_words;
    uint32_t scene = scene_plan(fresh); /* a cut, a menu, or no snapshot: nothing is warped (scene.c) */
    /* as NG's FSR3 and POST: while the buffer test may change the path (core/hdr.c hdr_pending), the nearer game frame
     * as it is. An answer has said the frames are the other encoding: warped or mixed in this one, their words would
     * be taken apart wrongly for the two answers the change still takes; the copy moves each word whole in
     * either. ps5-mvfg's MOTION has no such rule (his FSR3 and his POST have) */
    if (hdr_pending())
        scene = SCENE_REAL;
    /* FLAG_COUNTER is not set: no counter is in the game's frames any more. The text layer draws after the resolve,
     * and the older frame read here is its copy taken before the text went in (core/text.c, text_older) */
    uint32_t flags = (scene != SCENE_WARP ? FLAG_REAL : 0) | (scene == SCENE_MIX ? FLAG_MIX : 0) | (fresh && had_snapshot ? FLAG_PREV : 0) |
                     (pbz_direct_mode() ? (MOTION_FLAG_PBZ_POLAR | (pbz_mfsr_mode() ? MOTION_FLAG_PBZ_MFSR : 0u)) : 0u) |
                     motion_rule_flags(NG_SW(&cfg, same_place), NG_SW(&cfg, hold_fix), NG_SW(&cfg, pan_fix));
    if (pbz_snap_pending && !(flags & FLAG_REAL) && (flags & FLAG_PREV))
        pbz_snap_prev = (uint32_t)((snap_used + SLOTS - 2) % SLOTS);
    const uint64_t older = text_older(index);
#ifdef NG_DEBUG_BUILD
    if (NG_SW(&cfg, debug_view) == 8 || (NG_SW(&cfg, debug_view) >= 11 && NG_SW(&cfg, debug_view) <= 21 && NG_SW(&cfg, debug_view) != 20)) /* the resolve's own views: see its end (20 is FSR3's alone) */
        flags |= FLAG_VIEW | (uint32_t)NG_SW(&cfg, debug_view) << 8;
#endif
    plan_count = 0;
    ui_frame((flags & FLAG_REAL) != 0, described && !same && !pbz_rebind, called, count, cur, level_w[0], level_h[0], older, launch->game_buffer[index],
             work, snap_bytes);
    for (uint32_t j = 0; j < count; j++) { /* each added frame: its own time, blocks, tables and buffer */
        const uint32_t ring = place0 + j, k = buffers[j];
        plan_place = ring;
        ui_stage(UI_FIRST, j); /* the game's UI layer's masks first (ps5-mvfg's early timing) */
        for (uint32_t i = 0; i < PAIRS; i++) {
            struct motion_block block = { 0 };
            block.render_w = (int32_t)level_w[0], block.render_h = (int32_t)level_h[0];
            block.display_w = (int32_t)shown_w, block.display_h = (int32_t)shown_h;
            block.t = (float)(j + 1) / (float)(count + 1);
            block.cur = cur, block.prev = before;
            block.flags = flags | (i == 0 ? FLAG_LEVEL0 : 0);
            block.fine_w = (int32_t)level_w[i], block.fine_h = (int32_t)level_h[i], block.fine = level_at[i];
            block.reach = level_at[REACH_LEVEL];
            block.coarse_w = (int32_t)level_w[i + 1], block.coarse_h = (int32_t)level_h[i + 1], block.coarse = level_at[i + 1];
            copy(ring_block(ring, i), &block, sizeof block);
        }
        flush(ring_block(ring, 0), PAIRS * UBO_BYTES);
        uint8_t *t;
        const int pbz = pbz_direct_mode();
        const int pbz_skip_dil = pbz && !pbz_mfsr_mode();
        if (!(flags & FLAG_REAL)) {
            const uint32_t rw = level_w[0], rh = level_h[0];
            /* the first added frame's clear also dilates B's motion for the scatters of every one (ps5-mvfg's pass 1):
             * the same each time, so made once per game frame */
            const uint32_t clear = !pbz_skip_dil && j == 0 ? SH_PREP : SH_CLEAR;
            t = ring_table(ring, T_CLEAR);
            bind_block(t, clear, 0, ring_block(ring, 0));
            bind_buffer(t, clear, 1, keys_at, keys_bytes);
            bind_buffer(t, clear, 2, field_at, field_bytes);
            if (clear == SH_PREP) {
                bind_buffer(t, SH_PREP, 3, 0, snap_bytes);
                bind_buffer(t, SH_PREP, 4, dil_at, dil_bytes);
            }
            plan_add(clear, T_CLEAR, rw, rh);
            t = ring_table(ring, T_KEYS);
            bind_block(t, SH_KEYS, 0, ring_block(ring, 0));
            bind_buffer(t, SH_KEYS, 1, pbz_skip_dil ? 0 : dil_at, pbz_skip_dil ? snap_bytes : dil_bytes);
            bind_buffer(t, SH_KEYS, 2, keys_at, keys_bytes);
            plan_add(SH_KEYS, T_KEYS, rw, rh);
            t = ring_table(ring, T_WRITE);
            bind_block(t, SH_WRITE, 0, ring_block(ring, 0));
            bind_buffer(t, SH_WRITE, 1, pbz_skip_dil ? 0 : dil_at, pbz_skip_dil ? snap_bytes : dil_bytes);
            bind_buffer(t, SH_WRITE, 2, keys_at, keys_bytes);
            bind_buffer(t, SH_WRITE, 3, field_at, field_bytes);
            plan_add(SH_WRITE, T_WRITE, rw, rh);
            for (uint32_t i = 0; i < PAIRS; i++) {
                t = ring_table(ring, T_DOWN + i);
                bind_block(t, SH_DOWN, 0, ring_block(ring, i));
                bind_buffer(t, SH_DOWN, 1, field_at, field_bytes);
                plan_add(SH_DOWN, T_DOWN + i, level_w[i + 1], level_h[i + 1]);
            }
            for (uint32_t j = 0; j < PAIRS; j++) {
                const uint32_t i = PAIRS - 1 - j;
                t = ring_table(ring, T_UP + i);
                bind_block(t, SH_UP, 0, ring_block(ring, i));
                bind_buffer(t, SH_UP, 1, field_at, field_bytes);
                plan_add(SH_UP, T_UP + i, level_w[i], level_h[i]);
            }
            if (flags & FLAG_PREV) {
                t = ring_table(ring, T_HOLES);
                bind_block(t, SH_HOLES, 0, ring_block(ring, 0));
                bind_buffer(t, SH_HOLES, 1, 0, snap_bytes);
                bind_buffer(t, SH_HOLES, 2, keys_at, keys_bytes);
                bind_buffer(t, SH_HOLES, 3, field_at, field_bytes);
                plan_add(SH_HOLES, T_HOLES, rw, rh);
            }
        }
        ui_stage(UI_BEFORE_RESOLVE, j); /* the HUD check, UI motion */
        t = ring_table(ring, T_RESOLVE);
        bind_block(t, SH_RESOLVE, 0, ring_block(ring, 0));
        bind_frame(t, SH_RESOLVE, 1, older, 0);
        bind_frame(t, SH_RESOLVE, 2, launch->game_buffer[index], 0);
        bind_buffer(t, SH_RESOLVE, 3, 0, snap_bytes);
        bind_buffer(t, SH_RESOLVE, 4, keys_at, keys_bytes);
        bind_buffer(t, SH_RESOLVE, 5, field_at, field_bytes);
        bind_frame(t, SH_RESOLVE, 6, launch->block_at[k], 1);
        ui_bind(t, sh_of[SH_RESOLVE], 7, ring);
        plan_add(SH_RESOLVE, T_RESOLVE, shown_w, shown_h);
        /* the Guard: the player from the newer frame, over what the resolve wrote. Not over a working picture */
        /* Not with 10-bit buffers: its last step leaves the game's UI alone by the 8-bit alpha mark (ps5-mvfg: SDR only) */
        if (!pbz && !(flags & (FLAG_REAL | FLAG_VIEW)) && NG_SW(&cfg, guard) && hdr_format() == NG_FMT_RGBA8) {
            static const uint8_t reads_snap[5] = { 1, 1, 0, 1, 0 };
            const uint32_t rw = level_w[0], rh = level_h[0], bw = (rw + 7) / 8, bh = (rh + 7) / 8;
            const uint32_t width[5] = { 1, bw, bw, rw, shown_w }, height[5] = { 1, bh, bh, rh, shown_h };
            for (uint32_t i = j ? 4 : 0; i < 5; i++) { /* she is found once; each added frame takes her from the records */
                t = ring_table(ring, T_GUARD_REF + i);
                bind_block(t, SH_GUARD_REF + i, 0, ring_block(ring, 0));
                if (reads_snap[i])
                    bind_buffer(t, SH_GUARD_REF + i, 1, 0, snap_bytes);
                bind_buffer(t, SH_GUARD_REF + i, 2, guard_at, guard_bytes);
                plan_add(SH_GUARD_REF + i, T_GUARD_REF + i, width[i], height[i]);
            }
            bind_frame(t, SH_GUARD_APPLY, 3, older, 0);
            bind_frame(t, SH_GUARD_APPLY, 4, launch->game_buffer[index], 0);
            bind_frame(t, SH_GUARD_APPLY, 5, launch->block_at[k], 1);
            ui_bind(t, sh_of[SH_GUARD_APPLY], 6, ring);
        }
        if (pbz && (flags & FLAG_REAL))
            flush(ring_table(ring, T_RESOLVE), TABLE2_STEP);
        else
            flush(ring_table(ring, 0), (pbz ? T_RESOLVE + 1 : T_COUNT) * TABLE2_STEP);
    }
    if (flags & FLAG_REAL)
        g->real_frames++;
    else
        g->warp_frames++;
    had_snapshot = (uint32_t)fresh;
    return 1;
}

/* Two passes in a row that may run side by side (the setting fsr3_cost, 4): neither reads nor writes what the other
 * writes. Proven by their bindings (shaders/motion: resolve.comp, guard.comp, clear.comp):
 *   the resolve, then the Guard's first step: the resolve reads A, B, the snapshot, the keys, the field and the UI
 *     layer's buffers and writes only its frame; the Guard's first step reads the snapshot and writes only the Guard's
 *     buffer, which the resolve does not bind;
 *   the Guard's last step, then the next added frame's clear: the Guard reads its buffer, A and B and writes the
 *     added frame; the clear writes only the keys and the field, which the Guard does not bind (the resolve before it,
 *     which reads them, is behind the barrier before the Guard's first step);
 *   the resolve, then the next added frame's resolve (a scene change: nothing else is planned): both read the same,
 *     each writes its own added frame.
 * Every other pair reads what the one before wrote, or writes what it reads. Pairs only: a third pass is never added
 * to a group, so no pair of a group is left unchecked. */
static int beside(const struct pass *a, const struct pass *b)
{
    if (a->shader == SH_COUNT + UI_MASK && (b->shader == SH_CLEAR || b->shader == SH_PREP))
        return 1;
    if (a->shader >= SH_COUNT || b->shader >= SH_COUNT) /* the UI passes (core/ui.c): not looked at here */
        return 0;
    if (a->shader == SH_RESOLVE && b->shader == SH_GUARD_REF)
        return a->place == b->place;
    if ((a->shader == SH_GUARD_APPLY && b->shader == SH_CLEAR) || (a->shader == SH_RESOLVE && b->shader == SH_RESOLVE))
        return a->place != b->place; /* the next added frame's: its own frame to write */
    return 0;
}

/* the passes motion_ready planned, each behind a barrier: it reads what the one before wrote. 0, or fail() was called */
int motion_emit(struct cb_head *cb)
{
    const int pairs = (NG_SW(&cfg, fsr3_cost) & 4) != 0;
    int joined = 0; /* this pass runs beside the one before: no barrier before it */
    /* PBZ: emit the snapshot right after stage_emit_begin's EOP barrier and before plan[0]'s OFF_MOTION barrier,
     * only when MOTION is actually selected for this flip. */
    if (pbz_snap_pending) {
        const uint32_t set = pbz_snap_set, slot = pbz_snap_slot, prev = pbz_snap_prev;
        pbz_snap_pending = 0;
        uint32_t words[NG_DISPATCH_MAX_WORDS];
        struct ng_words w = { words, words + NG_DISPATCH_MAX_WORDS, 0 };
        if (ng_emit_dispatch(&w, sh_of[SH_SNAP], code_at(SH_SNAP), (uint64_t)(uintptr_t)snap_table(set, slot),
                             ng_groups(snap_w, sh_of[SH_SNAP]->workgroup[0]),
                             ng_groups(snap_h, sh_of[SH_SNAP]->workgroup[1])) != 0) {
            fail(NG_FAIL_CMD_SPACE, -4);
            return -1;
        }
        if (put(cb, words, (uint32_t)(w.at - words)) != 0)
            return -1;
        ui_note(cb->up, cb->down);
        pbz_submitted(set, slot, prev);
    }
#ifdef NG_DEBUG_BUILD
    stamp_n[stamp_ring] = 0;
    stamp_cpu[stamp_ring] = ticks();
    if (plan_count && stamp_put(cb, 0) != 0) /* the start: its group is not read */
        return -1;
#endif
    for (uint32_t i = 0; i < plan_count; i++) {
        uint32_t words[NG_BARRIER_WORDS + NG_DISPATCH_MAX_WORDS];
        struct ng_words w = { words, words + sizeof words / sizeof words[0], 0 };
        const int ui = plan[i].shader >= SH_COUNT; /* a UI pass: its shader, code and table are core/ui.c's */
        const struct ngs_header *sh = ui ? ui_shader(plan[i].shader - SH_COUNT) : sh_of[plan[i].shader];
        uint64_t code = ui ? ui_code_at(plan[i].shader - SH_COUNT) : code_at(plan[i].shader);
        const uint64_t table = ui ? ui_table(plan[i].place, plan[i].table) : (uint64_t)(uintptr_t)ring_table(plan[i].place, plan[i].table);
        if (!ui) /* the UI passes have no 10-bit variant: they tell 10-bit buffers by UI_HDR at run time (core/ui.c) */
            hdr_shader(sh_of[plan[i].shader], &sh, &code); /* the resolve's 10-bit variant with 10-bit buffers */
        const int next = pairs && !joined && i + 1 < plan_count && beside(&plan[i], &plan[i + 1]);
        if (!joined)
            ng_emit_barrier(&w, (uint64_t)(uintptr_t)gpu + OFF_MOTION, ++barrier_no);
        joined = next;
        if (ng_emit_dispatch_ex(&w, sh, code, table, ng_groups(plan[i].width, sh->workgroup[0]),
                                ng_groups(plan[i].height, sh->workgroup[1]), !next) != 0) {
            fail(NG_FAIL_CMD_SPACE, -4);
            return -1;
        }
        if (put(cb, words, (uint32_t)(w.at - words)) != 0)
            return -1;
#ifdef NG_DEBUG_BUILD
        /* the last pass of its group in this added frame: the group's end (not inside a pair that runs side by side) */
        if (!next && (i + 1 == plan_count || plan[i + 1].place != plan[i].place || group_of(&plan[i + 1]) != group_of(&plan[i])) &&
            stamp_put(cb, group_of(&plan[i])) != 0)
            return -1;
#endif
    }
    return 0;
}
