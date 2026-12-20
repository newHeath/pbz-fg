/* fsr3_test.h - FSR3 (core/fsr3.c) in inject_test: the stand-in GPU's part for its passes, and its sessions.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Included by inject_test.c before main(). The stand-in does not run FSR3's shaders: it follows each dispatch to its
 * table and block, notes which pass it is (the block's `pass`; the pyramid's down pass has no block) and every
 * barrier, and checks the tables where a wrong address would show on the console as a wrong or torn picture: the
 * prep's slot, the slots the flip's passes read, the frames and the buffer the resolve writes.
 *
 * Sessions (with generator = 1, a 3840x2160 display):
 *   one added frame: the passes of each frame in ps5-mvfg's order and groups, memory counted and taken once;
 *     the first frame, a menu (no new prep) and a camera cut give the game's frame as it is; the HUD check's halves
 *     (his pass 7, shaders/fsr3/hud.comp) end his groups 1 and 2 while the setting hud is 0 or 1, on the frames and
 *     the tags the resolve reads; with the UI layer's exact masks UI motion's halves (his pass 13,
 *     shaders/fsr3/uimotion.comp) each in a group of its own right before the resolves, on the masks' buffer, frame
 *     B's vectors and the tags the resolve reads, and the resolves' bit 14 in those frames and in no other
 *   two added frames (the mode "40 to 120" at 120 Hz): the same with the second frame's passes beside the first's
 *   the memory refused: MOTION runs in FSR3's place
 *   a display that is not 4K: MOTION runs in FSR3's place
 *   10-bit display buffers (core/hdr.c), his hardware path: the frames FSR3 reads and writes (B's luma, the resolve's
 *     A, B and output) with the 2_10_10_10 format, the resolve's bit 7; forced by the setting hdr=1, and found by the
 *     buffer test: until the path first settled the game's frames as they are with nothing of NG's (core/hdr.c
 *     hdr_hold), so no flip is FSR3's 'pending' one; then one dissenting answer once the path is 10-bit: the game's
 *     frames as they are while it is pending (hdr_pending), every resolve still 10-bit; with the UI layer's masks
 *   switched at run time (the review): to generator 0, back to 1, a pause by `enabled` 0
 *     and back (FSR3 goes on with its memory), then two added frames ("40 to 120") after FSR3 started with one, by a
 *     Frame Rates change while the game runs (the switch mode_now: struct ng_shared change_*, core/show.c
 *     change_step), as the loader asks it: in that pause, with the generator set to MOTION, 40 to 120 is not refused
 *     for FSR3's memory, which is still held but will not run (and back to 30 to 60); then with too little memory free
 *     for two (refused, NG_CHANGE_MEMORY: nothing changes, FSR3 goes on with one), then with a free stretch that is
 *     enough only together with FSR3's own block beside it (core/fsr3.c fsr3_room: given back, they are one). A start
 *     for 40 to 120 sizes the memory for two added frames even while the flip check, force_120hz=1, still adds one;
 *     this is the one way to memory sized for one with 40 to 120 asked. One generator holds work memory: the old block goes
 *     back only once the render thread's preps (MOTION_DRAIN flips) and the GPU are done with it, none is left at the
 *     stop, every added frame flipped was made in that flip, and FSR3 starts anew with two added frames
 * The frame rates are on (fps_counter 1): the text pass ('t', inject_text.h) runs after the resolve, into each frame
 * FSR3 made and into the game's.
 */

/* pass letters: 'a' + core/fsr3.c's S_* */
enum { T_LUMA, T_DOWN, T_SEARCH, T_SCALE, T_OF_CLEAR, T_OF_SCATTER, T_OF_RESOLVE, T_PREP, T_SKEYS, T_SWRITE, T_DOWN4,
       T_RESOLVE, T_CLEAR, T_UP, T_HUD0, T_HUD1, T_UIMO0, T_UIMO1 };
#define F3_FIRST 16u
static char fsr3_log[1024];
static int fsr3_log_n, fsr3_bad;
static uint64_t fsr3_prep_dm, fsr3_prep_seq;     /* the last prep: the slot it wrote, its block's seq */
static const uint32_t *fsr3_prep_block;          /* ... and its block, where a GPU that runs it later reads it */
/* a GPU some frames behind the render thread: each prep's block as the GPU would read it 1 to 8 preps later. The
 * render thread writes the block when it records the frame; a block written over before its prep ran gives that prep
 * a later frame's tag and cut */
#define F3_LAG 8
static const uint32_t *fsr3_lag_block[F3_LAG];
static uint32_t fsr3_lag_seq[F3_LAG];
static int fsr3_lag_n, fsr3_late_bad;
static uint64_t fsr3_dm_of[3];                   /* the slot each prep tag (seq % 3) went to */
static uint64_t fsr3_resolve_a, fsr3_resolve_b, fsr3_resolve_out[2], fsr3_resolve_dm[2];
static uint32_t fsr3_resolve_flags, fsr3_resolves;
static uint32_t fsr3_resolve_seq;                /* the last resolve's frame tag (its block's seq) */
static uint64_t fsr3_skeys_dm;
/* the HUD check's halves (shaders/fsr3/hud.comp) of the flip: the frames and the tags each read, and how often they
 * ran; hud_bad counts dispatches of the wrong size */
static uint64_t fsr3_hud_a[2], fsr3_hud_b[2], fsr3_hud_tags[2];
static int fsr3_huds[2], fsr3_hud_bad;
/* half 0's binding 4, the UI masks for the minimap's size with 10-bit frames: runs with UI_MASK_B in the block (2048,
 * core/ui.c's buffer bound), the buffer of the last such run, and runs whose block and buffer do not fit (the flag
 * with FSR3's 256 bytes of zeros, or core/ui.c's buffer without the flag) */
static int fsr3_hud_masks, fsr3_hud_mask_bad;
static uint64_t fsr3_hud_mask_at;
/* UI motion's halves (shaders/fsr3/uimotion.comp) of the flip: the masks' buffer, the tags and (half 0) the vectors
 * each was given, its block's added frames, first time, mask_b, mask_a and ui, and how often they ran; uimo_bad counts
 * dispatches of the wrong size, buffers of the wrong length and blocks with the wrong bits */
static uint64_t fsr3_uimo_masks[2], fsr3_uimo_tags[2], fsr3_uimo_dm;
static uint32_t fsr3_uimo_block[2][5];
static int fsr3_uimos[2], fsr3_uimo_bad;
static uint32_t fsr3_moved_resolves;             /* resolves with bit 14 (UI motion's tiles are this frame's) */
static int fsr3_cost_set = -1, fsr3_pan_set; /* the settings fsr3_cost (< 0: 0) and pan_fix for the next session */
static int fsr3_hud_set; /* the setting hud for the next session */
static int fsr3_ui_set; /* the next session: 1 a UI layer the loader named and ui_masks 1; 2 the layer, ui_masks 0 */
/* the next session: >= 0, the game's field of view (on PSSR: fov_read 0) goes from 1 to 0.33 at one frame, its cut
 * byte 0, with the trial scope_cut at this value (core/scene.c; 0 = off) */
static int fsr3_trial_set = -1;
static int fsr3_no120;  /* the next session: the launch's answer says the screen offers no 120 Hz (common/ng_launch.h) */
static int fsr3_hdr_set; /* the next session: 1 the setting hdr=1; 2 registered 10-bit and frames that look it; 3 the
                          * same, with 24 frames that look 8-bit once the path is 10-bit (F3_DISSENT_AT) */
#define F3_DISSENT_AT 600 /* frames after the upscaler's first report: one dissenting answer of the buffer test */
static int fsr3_fmt_bad;   /* luma and resolve passes whose frames are not in the format their bit 7 says */
static int fsr3_ten;       /* ... resolves with bit 7 (10-bit) */
static uint64_t fsr3_resolve_masks;              /* the last resolve's binding 9 (the UI masks' buffer) */
static uint64_t fsr3_resolve_tags;               /* ... and its binding 7 (the tags) */
static uint32_t fsr3_resolve_ui[3];              /* ... and its block's mask_b, mask_a, ui */
/* the tags and the masks' zeros as the session's first resolve finds them: what core/fsr3.c work_take wrote (the
 * stand-in runs no shader, so nothing else writes them). f3_start_masks only when binding 9 is FSR3's own zeros */
static uint32_t f3_start_tags[256], f3_start_masks[64];
static int f3_start_seen, f3_start_masks_seen;

/* core/fsr3.c work_take's start values of the tags: ps5-mvfg's (mvfg.inc: 0xff, then 0 where he counts) in NG's
 * layout. 0: the HUD check's votes and holds (4..8, 15) and the stats panel's votes (227) - 0xff there read as every
 * element held for 63 game frames from the first check on (the P3 report) -, the motion vectors' counts (9..11), UI
 * motion's counters (23..30 but 28: his FG_TAG_UIMO + 1..8 without + 6) and the MV-corruption counters (NG's ring of
 * 4 at 228..231, shaders/fsr3/fsr3_mvc.glsl; his 224..226 are not used and start as every other word) and the Large
 * minimap panel's hold counter (232, NG's own: shaders/fsr3/hud.comp LARGE_TAG).
 * Every other word ~0: no frame has a tag yet (MOTION's 0..2, FSR3's 12..14, the masks' 16..18, UI motion's 22) and
 * the HUD check's answer (3) is no frame's */
static uint32_t f3_start_word(uint32_t i)
{
    const int zero = (i >= 4 && i <= 8) || i == 15 || i == 227 || (i >= 9 && i <= 11) || (i >= 23 && i <= 30 && i != 28) ||
                     (i >= 228 && i <= 232);
    return zero ? 0u : ~0u;
}

static uint64_t f3_image_at(const uint32_t *e) { return (uint64_t)e[0] << 8 | (uint64_t)(e[1] & 0xff) << 40; }
static uint64_t f3_buffer_at(const uint32_t *e) { return e[0] | (uint64_t)(e[1] & 0xffff) << 32; }

static void fsr3_note(char c)
{
    if (fsr3_log_n < (int)sizeof fsr3_log - 1)
        fsr3_log[fsr3_log_n++] = c, fsr3_log[fsr3_log_n] = 0;
}

static void fsr3_wait(void) { fsr3_note('B'); }

static int fsr3_gpu(uint64_t code, const uint32_t *user, const uint32_t *groups, const uint32_t *threads)
{
    const uint32_t *t = (const uint32_t *)(uintptr_t)(0x200000000ull | user[2]);
    (void)code;
    uint32_t pass = T_DOWN4;
    const uint32_t *block = 0;
    if (t[3] == 0x4dfac && t[1] >> 16 == 16) { /* entry 0 is a uniform buffer: the block */
        block = (const uint32_t *)(uintptr_t)f3_buffer_at(t);
        pass = block[10];
    }
    if (pass > T_UIMO1)
        return -40;
    fsr3_note((char)('a' + pass));
    const uint64_t gx = (uint64_t)groups[0] * threads[0], gy = (uint64_t)groups[1] * threads[1];
    switch (pass) {
    case T_LUMA: /* 1 the frame @16, read at level 0 only */
        if (block[1] == 0)
            fsr3_fmt_bad += format_of(t + 4) != (block[0] & 128u ? 50u : 56u);
        break;
    case T_PREP: /* tables: 0 ubo, 1 motion @16, 2 depth @64, 3 dm @112 */
        if (gx < 1280 || gy < 720 || t[4] != 0x11110000u || !f3_image_at(t + 28) || block[7] + 1 < 3)
            return -41;
        fsr3_prep_dm = f3_image_at(t + 28), fsr3_prep_seq = block[7], fsr3_prep_block = block;
        fsr3_dm_of[(block[7] + 1) % 3] = fsr3_prep_dm;
        break;
    case T_SKEYS: /* 1 dm @16 */
        fsr3_skeys_dm = f3_image_at(t + 4);
        if (gx < 1280 || gy < 720 || fsr3_skeys_dm != fsr3_dm_of[block[7] % 3])
            fsr3_bad++;
        break;
    case T_RESOLVE: { /* 1 A @16, 2 B @64, 3 flow @112, 4 field @160, 5 dm A @208, 6 dm B @256, 7 tags @304, 8 out @320 */
        if (gx < 3840 || gy < 2160 || block[5] != 3840 || block[6] != 2160 || block[3] > 1)
            return -42;
        fsr3_resolve_a = f3_image_at(t + 4), fsr3_resolve_b = f3_image_at(t + 16);
        text_in_inputs += text_seen(fsr3_resolve_a) + text_seen(fsr3_resolve_b);
        fsr3_resolve_out[block[3]] = f3_image_at(t + 80);
        fsr3_resolve_dm[0] = f3_image_at(t + 52), fsr3_resolve_dm[1] = f3_image_at(t + 64);
        fsr3_resolve_flags = block[0];
        { /* bit 7: A, B and the output 10-bit (his g_fg_hdr) */
            const uint32_t f = block[0] & 128u ? 50u : 56u;
            fsr3_fmt_bad += format_of(t + 4) != f || format_of(t + 16) != f || format_of(t + 80) != f;
            fsr3_ten += (block[0] & 128u) != 0;
        }
        fsr3_resolve_masks = f3_buffer_at(t + 88); /* 9 masks @352 */
        fsr3_resolve_tags = f3_buffer_at(t + 76);
        fsr3_resolve_ui[0] = block[11], fsr3_resolve_ui[1] = block[12], fsr3_resolve_ui[2] = block[13];
        fsr3_resolve_seq = block[7];
        if (!f3_start_seen && fsr3_resolve_tags) {
            f3_start_seen = 1;
            memcpy(f3_start_tags, (const void *)(uintptr_t)fsr3_resolve_tags, sizeof f3_start_tags);
            if (fsr3_resolve_masks && !(block[0] & (4096u | 8192u)) && block[13] == 0) {
                f3_start_masks_seen = 1;
                memcpy(f3_start_masks, (const void *)(uintptr_t)fsr3_resolve_masks, sizeof f3_start_masks);
            }
        }
        fsr3_resolves++;
        fsr3_moved_resolves += (block[0] & 16384u) != 0;
        if (!(block[0] & F3_FIRST) && (fsr3_resolve_dm[1] != fsr3_dm_of[block[7] % 3] ||
                                       fsr3_resolve_dm[0] != fsr3_dm_of[(block[7] + 2) % 3] || !f3_buffer_at(t + 76)))
            fsr3_bad++;
        break;
    }
    case T_HUD0: /* tables: 0 ubo, 1 A @16, 2 B @64, 3 tags @112; half 0 also 4 the UI masks @128. Half 0: one work
                  * group; half 1: 128 x 1 of 8 x 8 */
    case T_HUD1: {
        const int h = pass == T_HUD1;
        if (!h && (block[13] & 2048u)) {
            fsr3_hud_masks++;
            fsr3_hud_mask_at = f3_buffer_at(t + 32);
            fsr3_hud_mask_bad += t[34] == 256u || block[11] % (2u * (3840u / 32u * 2160u)) != 0u;
        } else if (!h)
            fsr3_hud_mask_bad += t[34] != 256u || block[11] != 0u || block[13] != 0u;
        fsr3_hud_a[h] = f3_image_at(t + 4), fsr3_hud_b[h] = f3_image_at(t + 16), fsr3_hud_tags[h] = f3_buffer_at(t + 28);
        fsr3_huds[h]++;
        fsr3_hud_bad += h ? groups[0] != 128 || groups[1] != 1 || threads[0] != 8 || threads[1] != 8
                          : groups[0] != 1 || groups[1] != 1;
        { /* bit 7: A and B in the format the resolve reads them */
            const uint32_t f = block[0] & 128u ? 50u : 56u;
            fsr3_fmt_bad += format_of(t + 4) != f || format_of(t + 16) != f;
        }
        break;
    }
    case T_UIMO0: /* tables: 0 ubo, 1 masks @16, 2 dm @32, 3 tags @80. One invocation a tile of 32 px: 120 x 68, in */
    case T_UIMO1: { /* 15 x 9 groups of 8 x 8. Half 1: 0 ubo, 1 masks @16, 3 tags @32 */
        const int h = pass == T_UIMO1;
        const uint32_t *tags = t + (h ? 8 : 20);
        fsr3_uimo_masks[h] = f3_buffer_at(t + 4), fsr3_uimo_tags[h] = f3_buffer_at(tags);
        fsr3_uimo_block[h][0] = block[3], fsr3_uimo_block[h][1] = block[4], fsr3_uimo_block[h][2] = block[11];
        fsr3_uimo_block[h][3] = block[12], fsr3_uimo_block[h][4] = block[13];
        fsr3_uimos[h]++;
        /* the buffers whole: core/ui.c's BUF_WORDS words of masks, tiles and lists, FSR3's 256 tags; the block with
         * the exact masks' bit, and without the resolves' bit 14 */
        fsr3_uimo_bad += groups[0] != 15 || groups[1] != 9 || threads[0] != 8 || threads[1] != 8 || t[6] != 1779648u * 4u ||
                         tags[2] != 1024u || !(block[0] & 4096u) || (block[0] & 16384u);
        if (!h) { /* frame B's vectors: the slot the sort's keys read (the prep of this frame) */
            fsr3_uimo_dm = f3_image_at(t + 8);
            fsr3_uimo_bad += fsr3_uimo_dm != fsr3_dm_of[block[7] % 3] || !fsr3_uimo_dm;
        }
        break;
    }
    case T_SEARCH: /* one 8x8 block a work group: 60x34, 30x17, 15x9 */
        if (groups[0] != block[5] || groups[1] != block[6] || threads[0] != 64)
            return -43;
        break;
    default:
        if (!groups[0] || !groups[1])
            return -44;
    }
    return 0;
}

/* the part of a flip's log from FSR3's first barrier on: "" when FSR3 put nothing */
static const char *fsr3_part(void)
{
    int first = -1;
    for (int i = 0; i < fsr3_log_n && first < 0; i++)
        if (fsr3_log[i] != 'B' && fsr3_log[i] != 't')
            first = i;
    if (first < 0)
        return "";
    while (first > 0 && fsr3_log[first - 1] == 'B')
        first--;
    while (fsr3_log[first] == 'B' && fsr3_log[first + 1] == 'B')
        first++; /* the stage's own barrier before NG's other runs */
    return fsr3_log + first;
}

static uint64_t fake_free = ~0ull;
#define MOTION_DRAIN_TEST 40 /* frames a stage takes to end (the render thread's drain) and come back, at most */
#define MOTION_RESERVE_TEST 0x4000000ull /* core/core.h MOTION_RESERVE */
/* fake_touch: the largest free stretch (fake_free) lies right after the work memory NG holds (struct ng_shared
 * motion_phys, motion_bytes); given back, the two are one stretch (fake_touch_held more) */
static int fake_touch;
static uint64_t fake_touch_held;
static volatile struct ng_shared *fake_avail_s;
static int32_t fake_avail(int64_t lo, int64_t hi, uint64_t align, int64_t *at, uint64_t *bytes)
{
    (void)lo, (void)hi, (void)align;
    *at = 0x100000000ll, *bytes = fake_free;
    if (fake_touch && fake_avail_s && fake_avail_s->motion_base)
        *at = (int64_t)(fake_avail_s->motion_phys + fake_avail_s->motion_bytes);
    else if (fake_touch)
        *bytes = fake_free + fake_touch_held;
    return 0;
}

/* one session; returns how many flips showed FSR3's frames */
static int fsr3_session(struct session *t, const char *stub_path, const char *core_path, uint32_t width, uint32_t height,
                        uint32_t blocks, uint32_t mode, uint64_t free_bytes, int *motion_runs)
{
    static struct ng_launch l;
    memset(&l, 0, sizeof l);
    struct ng_image tiled;
    ng_image_tiled(&tiled, NG_FMT_RGBA8, width, height);
    const uint64_t bytes = (tiled.bytes + 4096 * 4 - 1) / (4096 * 4) * (4096 * 4);
    l.magic = NG_LAUNCH_MAGIC;
    l.block_bytes = bytes;
    l.blocks = blocks;
    l.display_want = blocks >= 6 ? 4 : 2;
    l.expanded = 1;
    l.expand_calls = 1;
    l.game_count = 2;
    l.first_index = 2;
    l.handle = 2;
    l.attribute[1] = (uint64_t)width << 32, l.attribute[2] = height;
    l.attribute[4] = fsr3_hdr_set ? 0x8100000022000000ull : 0x8000000022000000ull; /* 10 or 8 bits a channel */
    if (fsr3_no120) /* 120 Hz asked for, the screen offers none: a 120 Hz mode runs as 30 to 60 (core.h mode_run) */
        l.hz_want = 1, l.hz_asked = 2, l.hz_supported = 0, l.hz_rc = -1;
    uint8_t *mem[8];
    for (uint32_t i = 0; i < blocks; i++) {
        mem[i] = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        l.block_at[i] = (uint64_t)(uintptr_t)mem[i];
    }
    for (int i = 0; i < 2; i++) {
        mem[blocks + i] = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        l.game_buffer[i] = (uint64_t)(uintptr_t)mem[blocks + i];
        overlay_into[i] = l.game_buffer[i];
        if (fsr3_hdr_set >= 2) /* opaque 10-bit words to the buffer test: top bytes >= 0xc0, not 0xff */
            memset(mem[blocks + i], 0xc5, bytes);
    }
    gpu_mode = GPU_RIGHT, tile_fault = 0, refuse_extra = 0;
    flip_rate = 1, rate_calls = vblank_waits = queue_now = 0;
    fsr3_fmt_bad = fsr3_ten = 0;
    start(t, stub_path, core_path);
    t->s->launch_at = (uint64_t)(uintptr_t)&l;
    t->s->stay = 1;
    t->s->cfg.hdr = fsr3_hdr_set == 1;
    t->s->tsc_hz = mode == 1 ? 100000000000000ull : 3000000; /* "40 to 120" needs a display frame under 10 ms */
    t->s->cfg.enabled = 1, t->s->cfg.queue = 2, t->s->cfg.guard = 1, t->s->cfg.generator = 1, t->s->cfg.mode = mode;
    t->s->run_mode = mode; /* the start's, as the loader gives it (struct ng_shared run_mode) */
    t->s->cfg.fps_counter = 1;
    t->s->cfg.fsr3_cost = fsr3_cost_set >= 0 ? fsr3_cost_set : 0;
    t->s->cfg.pan_fix = fsr3_pan_set;
    t->s->cfg.hud = fsr3_hud_set;
    t->s->cfg.scope_cut = fsr3_trial_set > 0 ? fsr3_trial_set : 0;
    t->s->cfg_set = 1;
    struct ng_ui *const u = (struct ng_ui *)((uint8_t *)t->s + NG_UI_OFFSET);
    if (fsr3_ui_set) { /* a 3840 x 2160 layer, named as loader/uiscan.c names it: the words, then a new gen */
        t->s->cfg.ui_masks = fsr3_ui_set == 1;
        static const uint32_t layer[8] = { 0x33330000u, 0xc0000000u, 0x3bfu | 2159u << 14, 0, 0, 0, 0, 0 };
        memcpy(ui_layer_words, layer, 32);
        u->magic = NG_UI_MAGIC;
        memcpy((void *)u->words, layer, 32);
        u->gen_want = u->want;
        u->gen = 1;
    }
    int exact = 0, exact_wrong = 0, plain_wrong = 0;
    ui_masks_run = ui_checks_run = ui_huds_run = ui_motions_run = 0;
    fake_free = free_bytes;
    t->s->fn_avail_direct = (uint64_t)(uintptr_t)fake_avail;
    struct ng_apply *apply = (struct ng_apply *)((uint8_t *)t->s + NG_APPLY_OFFSET);
    memset(apply, 0, sizeof *apply);
    static uint8_t context[0x12700] __attribute__((aligned(16)));
    static uint32_t render_words[256];
    struct { uint32_t *bottom, *top, *up, *down; uint64_t grow, grow_arg; uint32_t held; } *render_cb = (void *)(context + 0x12610);
    for (int i = 0; i < 8; i++)
        motion_words[i] = 0x11110000u + (uint32_t)i;
    /* the render: 256 x 144, the smallest ps5-mvfg's FSR3 takes (MOTION's memory stays small beside it) */
    motion_words[1] = 0xc1d00000u, motion_words[2] = 63u | 143u << 14;
    const uint32_t gens = mode == 1 && blocks >= 6 && !fsr3_no120 ? 2 : 1;
    char want_active[256] = "Bmae", want_first[64] = "BaBbBb", want_idle[16] = "B";
    /* the HUD check (his pass 7, shaders/fsr3/hud.comp): half 0 last in the first group, half 1 last in the second,
     * while the HUD rules are on (the setting hud 0 or 1; his element boxes are on in each). NG's own: with hud 2
     * half 0 alone, in its place, while the game's UI layer is in use (the minimap's size, which UI motion and
     * POST's 10-bit pass read) */
    const int hud_on = fsr3_hud_set != 2, hud_size = hud_on || fsr3_ui_set == 1;
    strcat(want_active, hud_on ? "oBibp" : hud_size ? "oBib" : "Bib");
    strcat(want_active, "Bjb");
    strcat(want_active, gens == 2 ? "BkkcBkkd" : "BkcBkd");
    for (int s = 0; s < 8; s++) {
        strcat(want_active, "B");
        strcat(want_active, gens == 2 ? "nn" : "n");
        if (s < 5)
            strcat(want_active, s == 0 || s == 2 ? "c" : s == 1 ? "d" : s == 3 ? "f" : "g");
    }
    /* UI motion (his pass 13, shaders/fsr3/uimotion.comp): with the exact masks its two halves, each a group of its
     * own, between the field's last group and the resolves */
    char want_moved[256];
    strcpy(want_moved, want_active);
    strcat(want_moved, "BqBr");
    strcat(want_moved, gens == 2 ? "Bll" : "Bl");
    strcat(want_active, gens == 2 ? "Bll" : "Bl");
    strcat(want_first, gens == 2 ? "Bll" : "Bl");
    strcat(want_idle, gens == 2 ? "ll" : "l");
    char want_pending[64]; /* the first's; with the text only on the 10-bit path (core/text.c draws none while the buffer
                            * test is undecided) */
    strcpy(want_pending, want_first);
    const uint32_t passes_want = (uint32_t)strlen(want_active) - 14;
    /* the text layer: its barrier, the game's frame copied (not a letter) and the pass into each added frame, a
     * barrier, the pass into the game's frame */
    const char *const text = gens == 2 ? "BttBt" : "BtBt";
    strcat(want_active, text), strcat(want_moved, text), strcat(want_first, text), strcat(want_idle, text);
    if (fsr3_hdr_set == 3) /* the dissent comes on the 10-bit path: the text drawn in the pending flips too */
        strcat(want_pending, text);
    int apply_from = -1, fsr3_flips = 0, active = 0, first = 0, idle = 0, wrong = 0, preps = 0, bad_preps = 0;
    int pending = 0, pending_wrong = 0;
    text_hdr_passes = 0, ui_checks_hdr = ui_check_fmt_bad = 0;
    const int side0 = hz_side_by_side - hz_side_motion, hazards0 = hz_hazards;
    blends = warps = motion_passes = 0;
    fsr3_bad = 0, fsr3_resolves = 0, text_in_inputs = 0, fsr3_lag_n = 0, fsr3_late_bad = 0;
    f3_start_seen = f3_start_masks_seen = 0;
    fsr3_huds[0] = fsr3_huds[1] = fsr3_hud_bad = 0;
    fsr3_hud_masks = fsr3_hud_mask_bad = 0, fsr3_hud_mask_at = 0;
    int hud_wrong = 0;
    fsr3_uimos[0] = fsr3_uimos[1] = fsr3_uimo_bad = 0;
    int moved = 0, moved_wrong = 0;
    const uint32_t motion_frames0 = u->motion_frames;
    uint32_t flow_want = 0; /* frames with added frames whose MV-corruption counter the test left at 64 or more */
    int text_before = 0; /* the frame before drew the text into the game's frame: the older one is its copy */
    for (int i = 0; i < 3000 && (apply_from < 0 || i < apply_from + 900); i++) {
        if (apply_from < 0 && t->s->copy == NG_COPY_SHOWING && t->s->show_flips > 20) {
            apply_from = i;
            apply->magic = NG_APPLY_MAGIC;
            apply->words_at[NG_APPLY_MOTION] = 1;
            memcpy((void *)apply->words[NG_APPLY_MOTION], motion_words, 32);
            apply->words_at[NG_APPLY_DEPTH] = 1;
            apply->words[NG_APPLY_DEPTH][0] = 0x22220000u;
        }
        const int menu = apply_from >= 0 && i >= apply_from + 200 && i < apply_from + 205;
        if (fsr3_hdr_set == 3 && apply_from >= 0 && (i == apply_from + F3_DISSENT_AT || i == apply_from + F3_DISSENT_AT + 24))
            for (int k = 0; k < 2; k++) /* 24 frames with alpha 0xff: one whole answer of 16 says 8-bit, then 10-bit again */
                memset((void *)(uintptr_t)l.game_buffer[k], i == apply_from + F3_DISSENT_AT ? 0xff : 0xc5, bytes);
        apply->cut = apply_from >= 0 && i == apply_from + 300;
        if (fsr3_trial_set >= 0) { /* a scope: the field of view a third from this frame on */
            const float fov = apply_from >= 0 && i >= apply_from + 400 ? 0.33f : 1.0f;
            memcpy((void *)&apply->fov, &fov, 4);
        }
        if (apply_from >= 0 && !menu) { /* the game's upscaler, then the core's prep on the render thread */
            apply->calls++;
            apply->cuts += apply->cut != 0; /* as core/applystub.c counts the calls with the cut byte */
            apply->busy++;
            if (apply->fn_after) {
                render_cb->bottom = render_cb->up = render_words, render_cb->down = render_cb->top = render_words + 256;
                ((void (*)(struct ng_apply *, uint64_t))(uintptr_t)apply->fn_after)(apply, (uint64_t)(uintptr_t)context);
                if (render_cb->up != render_words) {
                    fsr3_log_n = 0, fsr3_log[0] = 0;
                    fsr3_prep_block = NULL;
                    preps++;
                    bad_preps += gpu_run(render_words, render_cb->up) != 1 || strcmp(fsr3_log, "h") != 0;
                    /* the preps recorded before this one, read late: each block still holds its own frame's seq */
                    for (int k = 1; fsr3_prep_block && k <= F3_LAG && k <= fsr3_lag_n; k++) {
                        const int at = (fsr3_lag_n - k) % F3_LAG;
                        fsr3_late_bad += fsr3_lag_block[at][7] != fsr3_lag_seq[at];
                    }
                    if (fsr3_prep_block) { /* MOTION's snapshot in FSR3's place: no prep */
                        fsr3_lag_block[fsr3_lag_n % F3_LAG] = fsr3_prep_block;
                        fsr3_lag_seq[fsr3_lag_n % F3_LAG] = (uint32_t)fsr3_prep_seq;
                        fsr3_lag_n++;
                    }
                }
            }
            apply->busy--;
        }
        if (fsr3_ui_set && i % 25 == 0 && u->gen_want != u->want) { /* the loader, twice a second: the core dropped the
                                                                      * layer (the game's images made anew), named again */
            u->gen_want = u->want;
            u->gen++;
        }
        flip_n = 0, text_n = 0;
        fsr3_log_n = 0, fsr3_log[0] = 0;
        const uint32_t resolves = fsr3_resolves, moved_resolves = fsr3_moved_resolves;
        const int uimos = fsr3_uimos[0];
        text_game_draws(l.game_buffer[i & 1]); /* the game's frame drawn anew: none of NG's text in it */
        const int text_was = text_before;
        t->dcb = (struct cb_head){ t->dcb_words, t->dcb_words + 4096, t->dcb_words, t->dcb_words + 4096 };
        t->stub((uint64_t)(uintptr_t)&t->dcb, 2, (uint64_t)(i & 1), 4, 5, 6);
        if (t->s->state == NG_ST_LOADED && !t->s->go) {
            mprotect((void *)(uintptr_t)t->s->region, t->s->region_bytes, PROT_READ | PROT_WRITE | PROT_EXEC);
            t->s->go = 1;
        }
        if (t->dcb.up != t->dcb_words && gpu_run(t->dcb_words, t->dcb.up) < 0)
            fails++;
        text_before = text_n > 0 && text_into[text_n - 1 < 3 ? text_n - 1 : 3] == l.game_buffer[i & 1];
        const char *part = fsr3_part();
        if (!*part)
            continue;
        fsr3_flips++;
        if (t->s->hdr_votes) { /* the buffer test may change the path: the game's frame as it is (core/hdr.c hdr_pending) */
            pending++, first++;
            pending_wrong += !(fsr3_resolve_flags & F3_FIRST) || strcmp(part, want_pending) != 0;
            continue;
        }
        const uint64_t index = (uint64_t)(i & 1);
        /* the resolve read the game's two frames, the newer as B, and wrote NG's buffers that were flipped. The older:
         * the copy of the game's frame from before the text went in (core/text.c), when there was text */
        wrong += fsr3_resolve_a != (text_was ? l.block_at[2] : l.game_buffer[1 - index]) || fsr3_resolve_b != l.game_buffer[index] ||
                 fsr3_resolves != resolves + gens || flip_n != (int)gens + 1;
        for (uint32_t j = 0; j < gens && flip_n == (int)gens + 1; j++)
            wrong += fsr3_resolve_out[j] != l.block_at[ng_launch_shown((uint32_t)flip_log[j] - 2)] ||
                     text_into[j] != fsr3_resolve_out[j];
        wrong += text_n != (int)gens + 1 || text_into[gens] != l.game_buffer[index];
        /* the HUD check read the frames the resolve read, and wrote the tags it reads */
        if ((!strcmp(part, want_active) || !strcmp(part, want_moved)) && hud_size)
            for (int h = 0; h < (hud_on ? 2 : 1); h++)
                hud_wrong += fsr3_hud_a[h] != fsr3_resolve_a || fsr3_hud_b[h] != fsr3_resolve_b ||
                             fsr3_hud_tags[h] != fsr3_resolve_tags || !fsr3_hud_tags[h];
        /* the game's UI layer: the resolve holds the UI by core/ui.c's masks once their check agreed (bit 12), reading
         * core/ui.c's buffer at B's and A's planes; else its 256 bytes of zeros and a block without masks */
        const uint32_t mn = 3840 / 32 * 2160;
        if (fsr3_resolve_flags & 4096u) {
            exact++;
            exact_wrong += fsr3_resolve_masks != t->s->uimask_base || !t->s->uimask_base || (fsr3_resolve_ui[2] & 3u) != 3u ||
                           fsr3_resolve_ui[0] == fsr3_resolve_ui[1] || fsr3_resolve_ui[0] % (2 * mn) || fsr3_resolve_ui[1] % (2 * mn) ||
                           fsr3_resolve_ui[0] > 4 * mn || fsr3_resolve_ui[1] > 4 * mn;
        } else
            /* masks there but their check not yet agreed (UI_MASKS without UI_EXACT): bound, bit 12 off */
            plain_wrong += (fsr3_resolve_masks == t->s->uimask_base && t->s->uimask_base) != (fsr3_resolve_ui[2] == 1u) ||
                           (fsr3_resolve_ui[2] & ~1u);
        /* UI motion: in a frame with added frames and the exact masks, its halves and then every resolve with bit 14;
         * in any other frame neither. Its halves got core/ui.c's buffer and the tags the resolve reads, the block's
         * masks as the resolve's, the added frames' count and the first one's time (the resolve's own block has its
         * frame's number and time there) */
        const int with_motion = fsr3_uimos[0] != uimos;
        if (with_motion) {
            const float t0 = gens == 2 ? 1.0f / 3.0f : 0.5f;
            moved++;
            moved_wrong += strcmp(part, want_moved) != 0 || !(fsr3_resolve_flags & 4096u) || fsr3_uimos[0] != uimos + 1 ||
                           fsr3_uimos[1] != fsr3_uimos[0] || fsr3_moved_resolves != moved_resolves + gens;
            for (int h = 0; h < 2; h++)
                moved_wrong += fsr3_uimo_masks[h] != t->s->uimask_base || fsr3_uimo_masks[h] != fsr3_resolve_masks ||
                               fsr3_uimo_tags[h] != fsr3_resolve_tags || !fsr3_uimo_tags[h] || fsr3_uimo_block[h][0] != gens ||
                               memcmp(&fsr3_uimo_block[h][1], &t0, 4) != 0 || memcmp(&fsr3_uimo_block[h][2], fsr3_resolve_ui, 12) != 0;
            moved_wrong += fsr3_uimo_dm != fsr3_resolve_dm[1];
        } else
            moved_wrong += fsr3_moved_resolves != moved_resolves || fsr3_uimos[1] != fsr3_uimos[0] ||
                           (!strcmp(part, want_active) && (fsr3_resolve_flags & 4096u));
        const int was_active = !strcmp(part, with_motion ? want_moved : want_active);
        /* the MV-corruption counter of this flip's frame (shaders/fsr3/fsr3_mvc.glsl), as its prep would have left it
         * by the next flip (the stand-in runs no shader): the next frame's word cleared, this frame's with a count -
         * 64 or more in ten frames in a row, in the camera cut's frame and in one more frame (the counter's most), one
         * short of 64 in ten. core/fsr3.c reads it at the next flip and counts the frame when it had added frames */
        if (fsr3_resolve_tags) {
            uint32_t *const tg = (uint32_t *)(uintptr_t)fsr3_resolve_tags;
            const int n = i - apply_from;
            const uint32_t bad = (n >= 500 && n < 510) || n == 300 ? 64u : n >= 520 && n < 530 ? 63u : n == 540 ? 1024u : 0u;
            tg[228 + ((fsr3_resolve_seq + 1) & 3)] = 0;
            tg[228 + (fsr3_resolve_seq & 3)] = bad;
            flow_want += was_active && bad >= 64u;
        }
        if (was_active)
            active++;
        else if (!strcmp(part, want_first) && (fsr3_resolve_flags & F3_FIRST))
            first++;
        else if (!strcmp(part, want_idle) && (fsr3_resolve_flags & F3_FIRST))
            idle++;
        else {
            if (wrong < 3)
                printf("  fsr3 flip %d: %s\n", i, part);
            wrong++;
        }
    }
    if (motion_runs)
        *motion_runs = motion_passes;
    if (fsr3_flips) {
        /* the first, the menu's five and the frame after it, the cut (and the scope with the trial cut on): the game's
         * frame as it is; the rest from FSR3 */
        const int trial = fsr3_trial_set > 0;
        EXPECT(wrong == 0 && fsr3_bad == 0 && bad_preps == 0 && preps > 800);
        /* the HUD check: each half once in every frame with added frames while the HUD rules are on, none else; with
         * hud 2 and the UI layer in use half 0 alone */
        EXPECT(hud_wrong == 0 && fsr3_hud_bad == 0 && fsr3_huds[0] == (hud_size ? active : 0) &&
               fsr3_huds[1] == (hud_on ? active : 0));
        if (fails)
            printf("  fsr3 hud %d: halves %d %d of %d active, wrong %d, bad size %d\n", fsr3_hud_set, fsr3_huds[0],
                   fsr3_huds[1], active, hud_wrong, fsr3_hud_bad);
        /* UI motion: its halves once in every frame with added frames and the exact masks (core/ui.c counts those
         * frames), none without the masks */
        EXPECT(moved_wrong == 0 && fsr3_uimo_bad == 0 && fsr3_uimos[0] == moved && fsr3_uimos[1] == moved &&
               (uint32_t)moved == u->motion_frames - motion_frames0 && (fsr3_ui_set == 1 ? moved > 780 && moved >= exact - 8 : moved == 0));
        if (fails)
            printf("  fsr3 ui motion (ui %d): halves %d %d in %d frames of %d active, %d exact, counted %u; wrong %d, bad %d\n",
                   fsr3_ui_set, fsr3_uimos[0], fsr3_uimos[1], moved, active, exact, u->motion_frames - motion_frames0, moved_wrong,
                   fsr3_uimo_bad);
        EXPECT(fsr3_late_bad == 0 && fsr3_lag_n == preps); /* a prep read up to F3_LAG frames late reads its own block */
        EXPECT(first == 3 + trial + pending && idle == 5 && active == fsr3_flips - 8 - trial - pending && active > 800 &&
               pending_wrong == 0);
        /* the scope: a jump counted; a camera cut only by the trial (the game's byte stays 0, its own test cannot run) */
        EXPECT(t->s->watch_trial_cuts == (uint32_t)trial && t->s->watch_fov_jumps == (fsr3_trial_set >= 0 ? 1u : 0u) &&
               t->s->watch_byte_cuts == 1 && t->s->scene_cuts == 1u + (uint32_t)trial);
        if (fails)
            printf("  fsr3 scope %d: trial cuts %u jumps %u byte %u cuts %u first %d\n", fsr3_trial_set, t->s->watch_trial_cuts,
                   t->s->watch_fov_jumps, t->s->watch_byte_cuts, t->s->scene_cuts, first);
        EXPECT(fsr3_hdr_set ? text_hdr_passes > 800 : 1); /* the text layer's 10-bit variant (core/text.c) */
        /* 10-bit buffers: every frame FSR3 read and wrote in the format the resolve's bit 7 says, and bit 7 in each
         * resolve once the path is 10-bit (forced: from the first; found: three answers of the buffer test) */
        EXPECT(fsr3_fmt_bad == 0 && t->s->hdr_on == (fsr3_hdr_set != 0));
        EXPECT(fsr3_hdr_set ? fsr3_ten == (int)fsr3_resolves : fsr3_ten == 0);
        /* found by the test: the frames before the path settled are held whole (core/hdr.c hdr_hold, tester issue 2), so
         * every resolve FSR3 ran is 10-bit and none falls in hdr_pending before it (before hdr_hold: more than 10 such
         * flips). A dissenting answer once the path is 10-bit: the game's frames as they are while it is pending (FSR3's
         * hdr_pending), the path and every resolve still 10-bit */
        EXPECT(fsr3_hdr_set == 3 ? pending >= 16 : pending == 0);
        if (fails)
            printf("  fsr3 hdr %d: on %u why %u, format wrong %d, 10-bit resolves %d of %u, pending flips %d (generated in them %d)\n",
                   fsr3_hdr_set, t->s->hdr_on, t->s->hdr_why, fsr3_fmt_bad, fsr3_ten, fsr3_resolves, pending, pending_wrong);
        EXPECT(t->s->fsr3_state == 3 && t->s->fsr3_generated == (uint32_t)active && t->s->fsr3_as_is == (uint32_t)(first + idle));
        EXPECT(t->s->motion_bytes == t->s->fsr3_bytes && t->s->motion_base && t->s->snap_refused == 0);
        /* status.txt's fsr3_flow_only=: each frame with added frames whose counter read 64 or more, once; not the
         * cut's frame (the game's frame as it is), not a frame one short of 64 */
        {
            const struct ng_hitch *const hb = (const struct ng_hitch *)((const uint8_t *)t->s + NG_HITCH_OFFSET);
            EXPECT(hb->flow_only == flow_want && (pending || flow_want == 11));
            if (fails)
                printf("  fsr3 flow only: counted %u, the test left %u\n", hb->flow_only, flow_want);
        }
        /* the mask pass and its check (core/ui.c), and UI motion's two halves */
        EXPECT(t->s->fsr3_passes == passes_want + (fsr3_ui_set == 1 ? 4u : 0u));
        EXPECT(t->s->fsr3_passes <= 42u); /* core/fsr3.c PLAN_PASSES: the most a frame plans, UI passes counted */
        /* the tags and the masks' zeros (bound while core/ui.c has none in use) as work_take left them: the first
         * resolve's (no shader ran here, so they are those before the first flip) */
        int start_wrong = 0;
        for (uint32_t i = 0; i < 256; i++)
            if (f3_start_tags[i] != f3_start_word(i)) {
                if (start_wrong++ < 8)
                    printf("  fsr3 start: tag %u is %08x, not %08x\n", i, f3_start_tags[i], f3_start_word(i));
            }
        for (uint32_t i = 0; i < 64; i++)
            if (f3_start_masks[i] != 0u && start_wrong++ < 8)
                printf("  fsr3 start: masks' word %u is %08x, not 0\n", i, f3_start_masks[i]);
        EXPECT(f3_start_seen && f3_start_masks_seen && start_wrong == 0);
        if (fsr3_ui_set == 1) {
            EXPECT(ui_masks_run > 800 && ui_checks_run == ui_masks_run && ui_huds_run == 0 && ui_motions_run == 0);
            EXPECT(u->on == 1 && u->used_gen == u->gen && u->checks > 100 && u->agree == u->checks && t->s->uimask_base);
            EXPECT(exact > 800 && exact_wrong == 0 && plain_wrong == 0);
            /* the HUD check's half 0 gets B's masks in every frame the mask pass ran in (the minimap's size with
             * 10-bit frames), also before the self-check agreed; its block alone says so */
            EXPECT((!hud_size || fsr3_hud_masks > 800) && fsr3_hud_mask_bad == 0 &&
                   (!fsr3_hud_masks || fsr3_hud_mask_at == t->s->uimask_base));
            /* 10-bit: each self-check asked with UI_HDR, the frame read as 10-bit, agreeing with no point marked */
            EXPECT(ui_check_fmt_bad == 0 && ui_checks_hdr == (fsr3_hdr_set ? ui_checks_run : 0));
        } else /* ui_masks 0 (a layer named or not): no UI pass, no masks; the log and the pass count above as without */
            EXPECT(ui_masks_run == 0 && ui_checks_run == 0 && exact == 0 && plain_wrong == 0 && t->s->uimask_base == 0 &&
                   fsr3_hud_masks == 0 && fsr3_hud_mask_bad == 0);
        if (fails)
            printf("  fsr3 ui %d: masks %d checks %d huds %d motions %d on %u used %u checks %u agree %u exact %d wrong %d/%d\n",
                   fsr3_ui_set, ui_masks_run, ui_checks_run, ui_huds_run, ui_motions_run, u->on, u->used_gen, u->checks,
                   u->agree, exact, exact_wrong, plain_wrong);
        /* review: no frame FSR3 read had NG's text in it, and each frame's older one had its copy */
        EXPECT(text_in_inputs == 0 && t->s->text_carried == 0 && t->s->text_as_is == 0);
        /* his groups: with fsr3_cost's bit 1 each pass whose group goes on has no partial flush: 11 a block with one
         * added frame, 22 with two, 2 more with the HUD check's halves (each ends its group; 1 with half 0 alone), and
         * the two resolves of a block as it is. UI motion's halves add none: each is a group of its own */
        const int cost = fsr3_cost_set >= 0 ? fsr3_cost_set : 0;
        const int side = hz_side_by_side - hz_side_motion - side0;
        EXPECT(hz_hazards == hazards0);
        /* NG's bit 16 in the resolve's flags: the shadow hold's passing gate (pan_fix 32) */
        EXPECT((fsr3_resolve_flags & 65536u) == (fsr3_pan_set & 32 ? 65536u : 0u));
        /* the setting hud as ps5-mvfg's HUD row (his fsr3.inc fsr3_record): 0 his DETECT (bit 2, the HUD rules by the
         * check), 1 his ALWAYS (bit 6 as well: the minimap and the compass without the check), 2 his SOFT (bit 2 off);
         * his money, bars and popup rules (bit 5) in each */
        EXPECT((fsr3_resolve_flags & (4u | 32u | 64u)) == (fsr3_hud_set == 1 ? 100u : fsr3_hud_set == 2 ? 32u : 36u));
        const int per = (gens == 2 ? 22 : 11) + (hud_on ? 2 : hud_size ? 1 : 0);
        EXPECT(side == (cost & 1 ? per * active + (gens == 2 ? first + idle : 0) : 0));
        if (fails)
            printf("  fsr3 groups: cost %d side by side %d (active %d first %d idle %d) hazards %d %s\n", cost, side,
                   active, first, idle, hz_hazards - hazards0, hz_first);
        if (fails)
            printf("  fsr3: flips %d active %d first %d idle %d wrong %d bad %d preps %d/%d memory %llu passes %u text read %d\n",
                   fsr3_flips, active, first, idle, wrong, fsr3_bad, preps, bad_preps,
                   (unsigned long long)t->s->fsr3_bytes, t->s->fsr3_passes, text_in_inputs);
    }
    /* stop: everything goes back, FSR3's memory with the core's */
    t->s->stop = 1;
    for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++) {
        t->dcb = (struct cb_head){ t->dcb_words, t->dcb_words + 4096, t->dcb_words, t->dcb_words + 4096 };
        t->stub((uint64_t)(uintptr_t)&t->dcb, 2, 3, 4, 5, 6);
        if (t->dcb.up != t->dcb_words && gpu_run(t->dcb_words, t->dcb.up) < 0)
            fails++;
    }
    EXPECT(t->s->state == NG_ST_STOPPED);
    for (uint32_t i = 0; i < blocks + 2; i++)
        munmap(mem[i], bytes);
    t->s->fn_avail_direct = 0;
    fake_free = ~0ull;
    return fsr3_flips;
}

static void fsr3_switch_session(struct session *t, const char *stub_path, const char *core_path)
{
    static struct ng_launch l;
    memset(&l, 0, sizeof l);
    struct ng_image tiled;
    ng_image_tiled(&tiled, NG_FMT_RGBA8, 3840, 2160);
    const uint64_t bytes = (tiled.bytes + 4096 * 4 - 1) / (4096 * 4) * (4096 * 4);
    const uint32_t blocks = 6;
    l.magic = NG_LAUNCH_MAGIC, l.block_bytes = bytes, l.blocks = blocks, l.display_want = 4;
    l.expanded = 1, l.expand_calls = 1, l.game_count = 2, l.first_index = 2, l.handle = 2;
    l.attribute[1] = (uint64_t)3840 << 32, l.attribute[2] = 2160, l.attribute[4] = 0x8000000022000000ull;
    uint8_t *mem[8];
    for (uint32_t i = 0; i < blocks + 2; i++) {
        mem[i] = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (i < blocks)
            l.block_at[i] = (uint64_t)(uintptr_t)mem[i];
        else
            l.game_buffer[i - blocks] = overlay_into[i - blocks] = (uint64_t)(uintptr_t)mem[i];
    }
    gpu_mode = GPU_RIGHT, tile_fault = 0, refuse_extra = 0;
    flip_rate = 1, rate_calls = vblank_waits = queue_now = 0;
    start(t, stub_path, core_path);
    t->s->launch_at = (uint64_t)(uintptr_t)&l;
    t->s->stay = 1;
    t->s->tsc_hz = 100000000000000ull; /* a 120 Hz display: two added frames once the mode asks for them */
    t->s->cfg.enabled = 1, t->s->cfg.queue = 2, t->s->cfg.guard = 1, t->s->cfg.generator = 1, t->s->cfg.mode = 0;
    t->s->run_mode = 0;
    t->s->cfg.fps_counter = 1;
    t->s->cfg_set = 1;
    t->s->fn_avail_direct = (uint64_t)(uintptr_t)fake_avail;
    struct ng_apply *apply = (struct ng_apply *)((uint8_t *)t->s + NG_APPLY_OFFSET);
    memset(apply, 0, sizeof *apply);
    static uint8_t context[0x12700] __attribute__((aligned(16)));
    static uint32_t render_words[256];
    struct { uint32_t *bottom, *top, *up, *down; uint64_t grow, grow_arg; uint32_t held; } *render_cb = (void *)(context + 0x12610);
    for (int i = 0; i < 8; i++)
        motion_words[i] = 0x11110000u + (uint32_t)i;
    motion_words[1] = 0xc1d00000u, motion_words[2] = 63u | 143u << 14;
    blends = warps = motion_passes = 0;
    fsr3_bad = 0, fsr3_resolves = 0, text_in_inputs = 0;
    f3_start_seen = f3_start_masks_seen = 0;
    uint64_t bases[16], one = 0;
    int nbases = 0, apply_from = -1, on = -1, to_motion = -1, to_fsr3 = -1, stale = 0, two = 0, motion_mid = 0;
    uint32_t generated_back = 0, generated_refused = 0, generated_paused = 0;
    int refused_at = -1, refused_why = -1, refused_run = -1, applied_at = -1;
    int paused_step = 0, paused_at = -1, resumed_at = -1, other_why = -1, other_run = -1;
    uint64_t refused_bytes = 0, refused_held = 0, paused_held = 0;
    fake_avail_s = t->s, fake_touch = 0;
    for (int i = 0; i < 3000 && (apply_from < 0 || i < apply_from + 700); i++) {
        mem_frame = i;
        if (apply_from < 0 && t->s->copy == NG_COPY_SHOWING && t->s->show_flips > 20) {
            apply_from = i;
            apply->magic = NG_APPLY_MAGIC;
            apply->words_at[NG_APPLY_MOTION] = 1;
            memcpy((void *)apply->words[NG_APPLY_MOTION], motion_words, 32);
            apply->words_at[NG_APPLY_DEPTH] = 1;
            apply->words[NG_APPLY_DEPTH][0] = 0x22220000u;
        }
        if (apply_from >= 0) {
            apply->calls++;
            apply->busy++;
            if (apply->fn_after) {
                render_cb->bottom = render_cb->up = render_words, render_cb->down = render_cb->top = render_words + 256;
                ((void (*)(struct ng_apply *, uint64_t))(uintptr_t)apply->fn_after)(apply, (uint64_t)(uintptr_t)context);
                if (render_cb->up != render_words && gpu_run(render_words, render_cb->up) < 0)
                    fails++;
            }
            apply->busy--;
        }
        if (on < 0 && t->s->fsr3_generated > 10)
            on = i, one = t->s->fsr3_bytes;
        if (on >= 0 && i == on + 30)
            t->s->cfg.generator = 0, t->s->cfg_set = 1, to_motion = i;
        if (on >= 0 && i == on + 150)
            t->s->cfg.generator = 1, t->s->cfg_set = 1, to_fsr3 = i, generated_back = t->s->fsr3_generated;
        if (on >= 0 && i == on + 220) /* paused by `enabled` 0: FSR3 keeps its memory */
            t->s->cfg.enabled = 0, t->s->cfg_set = 1;
        if (paused_step == 0 && on >= 0 && i > on + 220 && t->s->copy == NG_COPY_PAUSED) {
            /* the generator set to MOTION in the pause, 1 MiB free: 40 to 120 asked, not refused for FSR3 */
            paused_step = 1, paused_at = i, paused_held = t->s->fsr3_bytes;
            t->s->cfg.generator = 0, t->s->cfg_set = 1, fake_free = 1ull << 20;
            t->s->change_mode = 1, t->s->change_hz = 0, t->s->change_back_on = 0, t->s->change_seq = 1;
        }
        if (paused_step == 1 && t->s->change_done == 1) { /* back to 30 to 60, then FSR3 again and the stage back */
            paused_step = 2, other_why = t->s->change_why, other_run = t->s->run_mode;
            t->s->change_mode = 0, t->s->change_seq = 2;
        }
        if (paused_step == 2 && t->s->change_done == 2) {
            paused_step = 3, resumed_at = i, generated_paused = t->s->fsr3_generated;
            t->s->cfg.generator = 1, t->s->cfg.enabled = 1, t->s->cfg_set = 1, fake_free = ~0ull;
        }
        if (on >= 0 && i == on + 300) { /* 40 to 120 asked while the game runs, with 1 MiB free: refused */
            fake_free = 1ull << 20;
            t->s->change_mode = 1, t->s->change_hz = 0, t->s->change_back_on = 0, t->s->change_seq = 3;
        }
        if (refused_at < 0 && t->s->change_done == 3) {
            refused_at = i, refused_why = t->s->change_why, refused_bytes = t->s->change_bytes;
            refused_run = t->s->run_mode, refused_held = t->s->fsr3_bytes, generated_refused = t->s->fsr3_generated;
        }
        if (refused_at >= 0 && i == refused_at + 30) {
            /* asked again with a free stretch right after FSR3's block, too small alone, enough with it: two added
             * frames from here */
            fake_touch = 1, fake_touch_held = refused_held;
            fake_free = refused_bytes + MOTION_RESERVE_TEST - refused_held + (1ull << 20);
            t->s->change_seq = 4;
        }
        if (applied_at < 0 && t->s->change_done == 4)
            applied_at = i;
        flip_n = 0, text_n = 0, resolve_n = 0;
        const uint32_t resolves = fsr3_resolves;
        const int blends_was = blends;
        text_game_draws(l.game_buffer[i & 1]);
        t->dcb = (struct cb_head){ t->dcb_words, t->dcb_words + 4096, t->dcb_words, t->dcb_words + 4096 };
        t->stub((uint64_t)(uintptr_t)&t->dcb, 2, (uint64_t)(i & 1), 4, 5, 6);
        if (t->s->state == NG_ST_LOADED && !t->s->go) {
            mprotect((void *)(uintptr_t)t->s->region, t->s->region_bytes, PROT_READ | PROT_WRITE | PROT_EXEC);
            t->s->go = 1;
        }
        if (t->dcb.up != t->dcb_words && gpu_run(t->dcb_words, t->dcb.up) < 0)
            fails++;
        if (t->s->motion_base && (!nbases || bases[nbases - 1] != t->s->motion_base) && nbases < 16)
            bases[nbases++] = t->s->motion_base;
        uint64_t made[8];
        int nm = 0;
        if (blends != blends_was)
            made[nm++] = blend_dst;
        for (int k = 0; k < resolve_n && k < 4; k++)
            made[nm++] = resolve_dst[k];
        for (uint32_t k = 0; k < fsr3_resolves - resolves && k < 2; k++)
            made[nm++] = fsr3_resolve_out[k];
        for (int j = 0; j + 1 < flip_n; j++) {
            const uint64_t shown = l.block_at[ng_launch_shown((uint32_t)flip_log[j] - 2)];
            int k = 0;
            while (k < nm && made[k] != shown)
                k++;
            if (k == nm && stale++ < 2)
                printf("  fsr3 switch: flip %d showed NG's buffer %d, which nothing of this flip wrote\n", i, j);
        }
        two += fsr3_resolves - resolves == 2 && flip_n == 3;
        motion_mid += to_motion >= 0 && to_fsr3 < 0 && resolve_n > 0;
    }
    /* FSR3's block back only after the render thread's last prep could have run; MOTION's the same */
    const int fsr3_back = nbases >= 1 ? mem_unmapped_at(bases[0]) : -3, motion_back = nbases >= 2 ? mem_unmapped_at(bases[1]) : -3;
    EXPECT(on >= 0 && fsr3_back >= to_motion + 12 && motion_back >= to_fsr3 + 12 && nbases >= 4);
    EXPECT(stale == 0 && fsr3_bad == 0 && text_in_inputs == 0 && motion_mid > 50);
    EXPECT(t->s->fsr3_generated > generated_back + 100 && two > 100 && t->s->fsr3_bytes > one && t->s->added_per_frame == 2);
    /* the refusal: answered within a few frames, nothing changed (the mode, FSR3's memory for one), the memory it would
     * take for two said, FSR3 on with one added frame until asked again */
    EXPECT(refused_at >= on + 300 && refused_at < on + 300 + MOTION_DRAIN_TEST && refused_why == NG_CHANGE_MEMORY &&
           refused_run == 0 && refused_held == one && refused_bytes == t->s->fsr3_bytes && generated_refused > generated_back);
    EXPECT(applied_at > refused_at + 30 && applied_at < refused_at + 30 + MOTION_DRAIN_TEST &&
           t->s->change_why == NG_CHANGE_APPLIED && t->s->run_mode == 1 && t->s->change_bytes == 0);
    /* the pause by `enabled`: FSR3's memory held through it; 40 to 120 with the generator set to MOTION was applied
     * (FSR3 will not run), back to 30 to 60; FSR3 made frames again after the stage came back, before the refusal */
    EXPECT(paused_step == 3 && paused_at < on + 220 + MOTION_DRAIN_TEST && paused_held == one && other_why == NG_CHANGE_APPLIED &&
           other_run == 1 && resumed_at < on + 300 && generated_refused > generated_paused);
    /* the upscaler's watch (core/scene.c) through FSR3, MOTION, FSR3, a pause and a start again: one call at every flip,
     * none counted as more, no cut */
    EXPECT(t->s->apply_steps[2] == 0 && t->s->apply_steps[1] > 500 && t->s->scene_cuts == 0 && t->s->watch_byte_cuts == 0 &&
           t->s->snap_extra == 0);
    t->s->stop = 1;
    for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++) {
        mem_frame = 100000 + i;
        t->dcb = (struct cb_head){ t->dcb_words, t->dcb_words + 4096, t->dcb_words, t->dcb_words + 4096 };
        t->stub((uint64_t)(uintptr_t)&t->dcb, 2, 3, 4, 5, 6);
        if (t->dcb.up != t->dcb_words && gpu_run(t->dcb_words, t->dcb.up) < 0)
            fails++;
    }
    EXPECT(t->s->state == NG_ST_STOPPED);
    int leaks = 0;
    for (int k = 0; k < nbases; k++)
        leaks += mem_unmapped_at(bases[k]) < 0;
    EXPECT(leaks == 0 && nbases < 16);
    if (fails)
        printf("  fsr3 switch: on %d blocks %d (back at %d, %d; switches %d, %d) stale %d two %d motion %d generated %u/%u "
               "bytes %llu/%llu leaks %d\n", on, nbases, fsr3_back, motion_back, to_motion, to_fsr3, stale, two, motion_mid,
               t->s->fsr3_generated, generated_back, (unsigned long long)t->s->fsr3_bytes, (unsigned long long)one, leaks);
    if (fails)
        printf("  fsr3 change: paused at %d (held %llu; MOTION set: why %d run %d) resumed at %d; refused at %d (why %d, "
               "%llu bytes, run %d, held %llu), applied at %d (why %d, run %d)\n", paused_at - on,
               (unsigned long long)paused_held, other_why, other_run, resumed_at - on, refused_at - on, refused_why,
               (unsigned long long)refused_bytes, refused_run, (unsigned long long)refused_held, applied_at - on,
               t->s->change_why, t->s->run_mode);
    fake_touch = 0, fake_free = ~0ull, fake_avail_s = NULL;
    for (uint32_t i = 0; i < blocks + 2; i++)
        munmap(mem[i], bytes);
    t->s->fn_avail_direct = 0;
}

static void fsr3_tests(struct session *t, const char *stub_path, const char *core_path)
{
    int motion_runs = 0;
    /* one added frame */
    EXPECT(fsr3_session(t, stub_path, core_path, 3840, 2160, 4, 0, ~0ull, &motion_runs) > 800);
    const uint64_t one = t->s->fsr3_bytes;
    EXPECT(motion_runs == 0 && one > 30ull << 20 && one < 40ull << 20 && (t->s->released & 8));
    /* a scope on PSSR (core/scene.c): with the trial scope_cut at 25 FSR3 takes it as its cut (the game's frame as it
     * is, once); off, FSR3 makes its frames across it */
    for (fsr3_trial_set = 25; fsr3_trial_set >= 0; fsr3_trial_set -= 25)
        EXPECT(fsr3_session(t, stub_path, core_path, 3840, 2160, 4, 0, ~0ull, &motion_runs) > 800 && motion_runs == 0);
    fsr3_trial_set = -1;
    /* two added frames: the mode "40 to 120" with six blocks and a fast display */
    EXPECT(fsr3_session(t, stub_path, core_path, 3840, 2160, 6, 1, ~0ull, &motion_runs) > 800);
    EXPECT(motion_runs == 0 && t->s->fsr3_bytes > one && t->s->fsr3_bytes < 56ull << 20 && t->s->added_per_frame == 2);
    /* the same on a screen that offers no 120 Hz (the launch's answer; the display measured fast all the same): the
     * start runs as 30 to 60, one added frame, and the memory of one */
    fsr3_no120 = 1;
    EXPECT(fsr3_session(t, stub_path, core_path, 3840, 2160, 6, 1, ~0ull, &motion_runs) > 800);
    EXPECT(motion_runs == 0 && t->s->fsr3_bytes == one && t->s->added_per_frame == 1);
    fsr3_no120 = 0;
    /* the same two with every bit of the settings fsr3_cost and pan_fix that FSR3 reads (above: 0, the old way): his
     * groups side by side, the tables flushed as far as they reach, the shadow hold's passing bit */
    fsr3_cost_set = 3, fsr3_pan_set = 63;
    EXPECT(fsr3_session(t, stub_path, core_path, 3840, 2160, 4, 0, ~0ull, &motion_runs) > 800);
    EXPECT(fsr3_session(t, stub_path, core_path, 3840, 2160, 6, 1, ~0ull, &motion_runs) > 800);
    EXPECT(motion_runs == 0 && t->s->added_per_frame == 2);
    fsr3_cost_set = -1, fsr3_pan_set = 0;
    /* the setting hud 1 and 2 (above: 0), one added frame each */
    for (fsr3_hud_set = 1; fsr3_hud_set <= 2; fsr3_hud_set++)
        EXPECT(fsr3_session(t, stub_path, core_path, 3840, 2160, 4, 0, ~0ull, &motion_runs) > 800 && motion_runs == 0);
    fsr3_hud_set = 0;
    /* the game's UI layer's masks (core/ui.c), one and two added frames; then a layer named with ui_masks 0: FSR3 as
     * without (the default setting's plain path) */
    for (fsr3_ui_set = 1; fsr3_ui_set <= 2; fsr3_ui_set++) {
        EXPECT(fsr3_session(t, stub_path, core_path, 3840, 2160, 4, 0, ~0ull, &motion_runs) > 800);
        EXPECT(fsr3_session(t, stub_path, core_path, 3840, 2160, 6, 1, ~0ull, &motion_runs) > 800);
        EXPECT(motion_runs == 0);
    }
    /* the setting hud 2 with the layer's masks: no HUD rule, the HUD check's half 0 all the same (the minimap's size
     * for UI motion), half 1 never; then with his groups side by side */
    fsr3_ui_set = 1, fsr3_hud_set = 2;
    EXPECT(fsr3_session(t, stub_path, core_path, 3840, 2160, 4, 0, ~0ull, &motion_runs) > 800 && motion_runs == 0);
    fsr3_cost_set = 3;
    EXPECT(fsr3_session(t, stub_path, core_path, 3840, 2160, 6, 1, ~0ull, &motion_runs) > 800 && motion_runs == 0);
    fsr3_cost_set = -1, fsr3_hud_set = 0;
    fsr3_ui_set = 0;
    /* 10-bit display buffers (his hardware path): forced by the setting hdr=1, one and two added frames, then with the
     * UI layer's masks; then found by the buffer test, the game's frames as they are until it has decided; then a
     * dissenting answer once it has */
    for (fsr3_hdr_set = 1; fsr3_hdr_set <= 3; fsr3_hdr_set++) {
        EXPECT(fsr3_session(t, stub_path, core_path, 3840, 2160, 4, 0, ~0ull, &motion_runs) > 800);
        EXPECT(fsr3_session(t, stub_path, core_path, 3840, 2160, 6, 1, ~0ull, &motion_runs) > 800);
        EXPECT(motion_runs == 0 && t->s->added_per_frame == 2);
    }
    fsr3_hdr_set = 1, fsr3_ui_set = 1;
    EXPECT(fsr3_session(t, stub_path, core_path, 3840, 2160, 4, 0, ~0ull, &motion_runs) > 800 && motion_runs == 0);
    fsr3_hdr_set = 0, fsr3_ui_set = 0;
    text_hdr_passes = 0; /* inject_text.h counts them from here: none in its 8-bit sessions */
    /* the game has too little free for FSR3 (it needs 64 MiB more than it takes): MOTION in its place */
    EXPECT(fsr3_session(t, stub_path, core_path, 3840, 2160, 4, 0, 80ull << 20, &motion_runs) == 0);
    EXPECT(t->s->fsr3_state == 4 && t->s->fsr3_why == 9 && motion_runs > 1000 && warps > 300 && t->s->motion_bytes);
    /* a display that is not 4K: MOTION in its place */
    EXPECT(fsr3_session(t, stub_path, core_path, 1920, 1080, 4, 0, ~0ull, &motion_runs) == 0);
    EXPECT(t->s->fsr3_state == 5 && t->s->fsr3_why == 1 && motion_runs > 1000 && warps > 300);
    if (fails)
        printf("  fsr3 fallback: state %u why %d motion passes %d warps %d\n", t->s->fsr3_state, t->s->fsr3_why,
               motion_runs, warps);
    /* the review's switches at run time */
    fsr3_switch_session(t, stub_path, core_path);
}
