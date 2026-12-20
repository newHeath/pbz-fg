/* patch_test.c - host test of the game patches: the applier (loader/patch.c), the game's rules (games/gta6/patches.c),
 * the generated table and the XML reader (loader/xml.c), against a stand-in game in memory.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 *   patch_test <scratch dir>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../common/ng_switch.h"
#include "../../loader/patch.h"
#include "../../loader/place.h"
#include "../../loader/xml.h"

static int fails;
static int pairs_checked; /* pairs of patches whose lines meet, both asked for (optional_patches) */
#define EXPECT(cond) \
    do { \
        if (!(cond)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            fails++; \
        } \
    } while (0)

extern const struct ng_game ng_game_gta6;
extern const struct ng_patch_set ng_patch_set_gta6;

/* the set under test: the game's own, with the fingerprint and the rules exchangeable */
static struct ng_patch_set set;
const struct ng_patch_set *const ng_patch_sets[] = { &set };
const unsigned ng_patch_set_count = 1;

/* --- the stand-in game --- */
#define GAME_BASE 0x800000000ull
static uint8_t *mem;
static uint32_t mem_bytes;
static uint32_t fail_lo, fail_hi;   /* writes touching [lo, hi) fail, the first byte flipped */
static int fail_left;               /* how many of them fail: -1 = all */
static unsigned writes;

static int rd(pid_t pid, uint64_t at, void *buf, size_t n)
{
    (void)pid;
    if (at < GAME_BASE || at - GAME_BASE + n > mem_bytes)
        return -1;
    memcpy(buf, mem + (at - GAME_BASE), n);
    return 0;
}

static int wr(pid_t pid, uint64_t at, const void *buf, size_t n)
{
    (void)pid;
    if (at < GAME_BASE || at - GAME_BASE + n > mem_bytes)
        return -1;
    const uint32_t off = (uint32_t)(at - GAME_BASE);
    writes++;
    if (fail_hi && fail_left && off < fail_hi && fail_lo < off + n) {
        if (fail_left > 0)
            fail_left--;
        mem[off] ^= 0xff; /* a write that went half in */
        return -1;
    }
    memcpy(mem + off, buf, n);
    return 0;
}

static const struct ng_patch_io io = { 1, GAME_BASE, rd, wr };

static const uint8_t pssr_stock[16] = { 0xff, 0x25, 0x0a, 0x33, 0x48, 0x01, 0x68, 0x06,
                                        0x01, 0x00, 0x00, 0xe9, 0x80, 0xef, 0xff, 0xff };

static int idx(const char *id)
{
    const int i = ng_patch_find(&set, id);
    if (i < 0)
        printf("FAIL: no patch %s\n", id), fails++;
    return i;
}

/* patch i: the table's, then the optional table's */
static const struct ng_patch_def *def_of(int i)
{
    return (unsigned)i < set.count ? &set.patch[i] : &set.opt[(unsigned)i - set.count];
}

/* the game as it ships: every line's shipped bytes (the table's and the optional ones), the PSSR check's stub */
static void stock(void)
{
    memset(mem, 0, mem_bytes);
    for (unsigned i = 0; i < set.count + set.opt_count; i++) {
        const struct ng_patch_def *d = def_of((int)i);
        if (!strcmp(d->id, "pssr-on"))
            continue;
        for (unsigned j = 0; j < d->lines; j++)
            memcpy(mem + d->line[j].at, d->line[j].was, d->line[j].bytes);
    }
    memcpy(mem + 0x8f67550, pssr_stock, 16);
}

static int holds(const char *id, int now)
{
    const struct ng_patch_def *d = def_of(idx(id));
    for (unsigned j = 0; j < d->lines; j++)
        if (memcmp(mem + d->line[j].at, now ? d->line[j].now : d->line[j].was, d->line[j].bytes))
            return 0;
    return 1;
}

static int result(const char *id)
{
    return ng_patch_result(idx(id), NULL);
}

static const char *why(const char *id)
{
    const char *w = "";
    ng_patch_result(idx(id), &w);
    return w;
}

#define PRO  (13654ll << 20)
#define BASE (12438ll << 20)

static void launch(struct ng_cfg *cfg, long long direct, int budget)
{
    ng_patch_prepare(cfg, NULL, NULL, NULL, NULL);
    ng_patch_launch(&ng_game_gta6, &io, direct, budget, 0x8f69300, 1164);
}

static char status[16384];

static int status_has(const char *line)
{
    ng_patch_status(status, sizeof status);
    return strstr(status, line) != NULL;
}

/* --- rules for the group test: two of one kind asked for --- */
static void two_of_a_kind(const struct ng_patch_set *s, const struct ng_patch_env *env, struct ng_patch_plan *p)
{
    (void)env;
    static const char *const ids[] = { "fov-110", "fov-120", "weather-story", "weather", "ps5-preset", "ps5-preset-taa" };
    for (unsigned i = 0; i < sizeof ids / sizeof ids[0]; i++) {
        const int k = ng_patch_find(s, ids[i]);
        p->want[k] = 1;
    }
    snprintf(p->summary, sizeof p->summary, "test");
}

static void built_in(void)
{
    struct ng_cfg cfg;

    /* the table: what the generator made */
    EXPECT(set.count == 25);
    for (unsigned i = 0; i < set.count; i++) {
        EXPECT(set.patch[i].stock_known && set.patch[i].credit && set.patch[i].credit[0]);
        for (unsigned j = 0; j < set.patch[i].lines; j++)
            EXPECT(set.patch[i].line[j].at + set.patch[i].line[j].bytes <= ng_game_gta6.image_end);
    }
    /* NG's frame limit lift (game.c unlock) is ps5-mvfg's "60 FPS", less 0x400000 */
    for (int j = 0; j < 3; j++) {
        const struct ng_patch_line *l = &set.patch[idx("fps-unlock")].line[j];
        EXPECT(l->at == ng_game_gta6.unlock[j].at && !memcmp(l->was, ng_game_gta6.unlock[j].was, l->bytes) &&
               !memcmp(l->now, ng_game_gta6.unlock[j].now, l->bytes));
    }
    /* the GPU memory patch is NG's budget cut */
    for (int j = 0; j < 10; j++) {
        const struct ng_patch_line *l = &set.patch[idx("gpumem")].line[j];
        uint64_t was, now;
        memcpy(&was, l->was, 8), memcpy(&now, l->now, 8);
        EXPECT(l->at == ng_game_gta6.budget_at[j] && was == ng_game_gta6.budget_value && now == ng_game_gta6.budget_lowered);
    }
    /* the FPS counter's routine moved out of NG's stub stretch: its call and its load still reach what they did */
    {
        const struct ng_patch_def *d = &set.patch[idx("fpscounter")];
        const struct ng_patch_line *cave = &d->line[3], *call = &d->line[4];
        int32_t r;
        EXPECT(cave->at == 0x8f6bf40 && cave->bytes == 36 && call->now[0] == 0xe8);
        memcpy(&r, call->now + 1, 4);
        EXPECT(call->at + 5 + r == cave->at);
        memcpy(&r, cave->now + 4, 4);
        EXPECT(cave->at + 8 + r == 0x8f69488u + 0x02043cc8u); /* ps5-mvfg's routine at 0x8f69480: lea rax, [rip + ...] */
        EXPECT(cave->at + 36 + NG_PLACE_MARGIN <= 0x8f6bfa8); /* clear of VI-Patch's field of view piece */
    }

    /* a Pro in mode 1 with the defaults: ps5-mvfg's PSSR 35 % with the PS5 preset */
    ng_cfg_defaults(&cfg);
    cfg.mode = 1;
    stock();
    launch(&cfg, PRO, 0);
    EXPECT(result("pssr-35") == 1 && holds("pssr-35", 1));
    EXPECT(result("pssr-jitter") == 1 && result("pssr-lodbias") == 1 && result("ps5-preset") == 1);
    EXPECT(result("closefix") == 1 && result("noblur") == 1 && result("gpumem") == 1);
    EXPECT(result("pssr-off") == 0 && result("lightgfx") == 0 && result("fx-lifetime") == 0 && result("skipintro") == 1);
    EXPECT(holds("lightgfx", 0) && holds("skipintro", 1)); /* skip_intro is on by default */
    EXPECT(status_has("patch_pssr-35=applied") && status_has("patch_plan=PS5 Pro, direct memory 13654 MiB; PSSR check as"));
    /* the next start of the same game: everything is there already, nothing is written */
    writes = 0;
    launch(&cfg, PRO, 0);
    EXPECT(result("pssr-35") == 2 && result("ps5-preset") == 2 && result("noblur") == 2 && writes == 0);
    EXPECT(status_has("patch_noblur=already"));

    /* mode 0 on a Pro: the game's own upscaler and graphics */
    cfg.mode = 0;
    stock();
    launch(&cfg, PRO, 10);
    EXPECT(result("pssr-35") == 0 && result("ps5-preset") == 0 && holds("ps5-preset", 0));
    EXPECT(result("closefix") == 1 && result("gpumem") == 1); /* the launch said it lowered the budget: in the plan */

    /* bytes that are neither the game's nor the patch's: refused, nothing of it written */
    stock();
    mem[set.patch[idx("noblur")].line[1].at + 2] = 0x77;
    launch(&cfg, PRO, 0);
    EXPECT(result("noblur") == 3 && strstr(why("noblur"), "neither") && holds("closefix", 1));
    EXPECT(!memcmp(mem + set.patch[idx("noblur")].line[0].at, set.patch[idx("noblur")].line[0].was, 6));

    /* half in already (another tool wrote some lines): the rest is written */
    stock();
    memcpy(mem + set.patch[idx("noblur")].line[0].at, set.patch[idx("noblur")].line[0].now, 6);
    launch(&cfg, PRO, 0);
    EXPECT(result("noblur") == 1 && holds("noblur", 1));

    /* all or none: a write fails in the middle, every line written before it is put back */
    cfg.mode = 1;
    stock();
    const struct ng_patch_def *pre = &set.patch[idx("ps5-preset")];
    fail_lo = pre->line[5].at, fail_hi = fail_lo + 1, fail_left = 1;
    launch(&cfg, PRO, 0);
    EXPECT(result("ps5-preset") == 3 && strstr(why("ps5-preset"), "all of it put back") && holds("ps5-preset", 0));
    EXPECT(result("pssr-35") == 1 && result("noblur") == 1); /* the others go on */
    /* the write and its putting back both fail: said so */
    stock();
    fail_left = -1;
    launch(&cfg, PRO, 0);
    EXPECT(result("ps5-preset") == 3 && strstr(why("ps5-preset"), "FAILED: close the game"));
    for (unsigned j = 0; j < pre->lines; j++)
        if (j != 5)
            EXPECT(!memcmp(mem + pre->line[j].at, pre->line[j].was, 4));
    fail_lo = fail_hi = 0, fail_left = 0;

    /* a base PS5: GPU memory, lighter shadows and the effect fix on by themselves; PSSR settings refused */
    ng_cfg_defaults(&cfg);
    cfg.mode = 1;
    cfg.upscaler = 2;
    stock();
    launch(&cfg, BASE, 0);
    EXPECT(result("gpumem") == 1 && result("lightgfx") == 1 && result("fx-lifetime") == 1 && result("closefix") == 1);
    EXPECT(result("pssr-35") == 3 && strstr(why("pssr-35"), "not a PS5 Pro") && holds("pssr-35", 0));
    EXPECT(result("ps5-preset") == 0);
    cfg.shadows = 2;
    stock();
    launch(&cfg, BASE, 0);
    EXPECT(result("lightgfx") == 0 && holds("lightgfx", 0));
    /* a console the loader cannot tell: nothing automatic */
    ng_cfg_defaults(&cfg);
    stock();
    launch(&cfg, 4ll << 30, 0);
    EXPECT(result("gpumem") == 0 && result("lightgfx") == 0 && result("closefix") == 1);

    /* a Pro with game TAA and the Pro's graphics: PSSR's check off, the TAA preset without the PSSR preset's places */
    ng_cfg_defaults(&cfg);
    cfg.upscaler = 4;
    cfg.graphics = 2;
    stock();
    launch(&cfg, PRO, 0);
    EXPECT(result("pssr-off") == 1 && result("ps5-preset-taa-pro") == 1 && result("fx-lifetime") == 1);
    EXPECT(result("ps5-preset-taa") == 0 && holds("ps5-preset", 0) && holds("ps5-preset-taa-pro", 1));
    /* with the PS5 graphics: all 44 */
    cfg.graphics = 1;
    stock();
    launch(&cfg, PRO, 0);
    EXPECT(result("ps5-preset-taa") == 1 && holds("ps5-preset-taa", 1));
    /* PSSR's check holds bytes nobody knows: not switched off, and so nothing that needs it */
    stock();
    mem[0x8f67550] = 0xe9;
    launch(&cfg, PRO, 0);
    EXPECT(result("pssr-off") == 3 && result("ps5-preset-taa") == 3 && strstr(why("ps5-preset-taa"), "needs pssr-off"));
    EXPECT(result("fx-lifetime") == 3 && holds("ps5-preset-taa", 0));

    /* a copy whose PSSR check answers "no" (another tool told the game base PS5), its import linked to a system library:
     * never put back (no pssr-on: the owner's rule of 2026-12-09), so PSSR's settings are refused even with a Pro's
     * model given. The loader takes the base PS5's side for such a start anyway (below, and loader/screen.c) */
    ng_cfg_defaults(&cfg);
    cfg.mode = 1;
    stock();
    memcpy(mem + 0x8f67550, (const uint8_t[]){ 0x31, 0xc0, 0xc3 }, 3);
    const uint64_t system_fn = 0x900000000ull;
    memcpy(mem + 0xa3ea860, &system_fn, 8);
    launch(&cfg, PRO, 0);
    EXPECT(result("pssr-on") == 0 && !memcmp(mem + 0x8f67550, (const uint8_t[]){ 0x31, 0xc0, 0xc3 }, 3) &&
           !memcmp(mem + 0x8f67553, pssr_stock + 3, 13) && result("pssr-35") == 3 && holds("pssr-35", 0));
    EXPECT(status_has("PSSR check answers \"no\" (another tool's): left as it is"));
    /* the same start as the loader makes it (loader/main.c decided): the console read as a Pro at the launch stop, the
     * game told base PS5: the base PS5's side (its patches on by themselves, PSSR's refused), nothing written to the check */
    cfg.upscaler = 2;
    stock();
    memcpy(mem + 0x8f67550, (const uint8_t[]){ 0x31, 0xc0, 0xc3 }, 3);
    ng_patch_prepare(&cfg, NULL, NULL, NULL, NULL);
    ng_patch_decide(&cfg, NG_MODEL_BASE, 1);
    ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    EXPECT(result("pssr-on") == 0 && !memcmp(mem + 0x8f67550, (const uint8_t[]){ 0x31, 0xc0, 0xc3 }, 3) &&
           !memcmp(mem + 0x8f67553, pssr_stock + 3, 13));
    EXPECT(result("gpumem") == 1 && result("lightgfx") == 1 && result("fx-lifetime") == 1 && result("pssr-35") == 3 &&
           strstr(why("pssr-35"), "not a PS5 Pro") && result("ps5-preset") == 0);
    EXPECT(status_has("patch_plan=base PS5's side (the game was told base PS5), direct memory 13654 MiB; PSSR check answers"));
    /* the model decided at the launch stop wins over the direct memory: a Pro read there, nothing told */
    ng_cfg_defaults(&cfg);
    cfg.mode = 1;
    stock();
    ng_patch_prepare(&cfg, NULL, NULL, NULL, NULL);
    ng_patch_decide(&cfg, NG_MODEL_PRO, 0);
    ng_patch_launch(&ng_game_gta6, &io, 4ll << 30, 0, 0x8f69300, 1164);
    EXPECT(result("pssr-35") == 1 && result("ps5-preset") == 1 && result("lightgfx") == 0);
    /* the same, but the backport fixed the slot to its own "no": PSSR cannot come back, its settings are refused */
    stock();
    memcpy(mem + 0x8f67550, (const uint8_t[]){ 0x31, 0xc0, 0xc3 }, 3);
    const uint64_t own = GAME_BASE + 0x12d1;
    memcpy(mem + 0xa3ea860, &own, 8);
    launch(&cfg, PRO, 0);
    EXPECT(result("pssr-on") == 0 && result("pssr-35") == 3 && result("ps5-preset") == 3 && holds("pssr-35", 0));

    /* the one-of settings */
    ng_cfg_defaults(&cfg);
    cfg.weather = 2, cfg.fov = 130, cfg.game_fps = 1, cfg.skip_intro = 1, cfg.no_blur = 0;
    stock();
    launch(&cfg, PRO, 0);
    EXPECT(result("weather-story") == 1 && result("weather") == 0 && result("fov-130") == 1 && result("fov-110") == 0);
    EXPECT(result("fpscounter") == 1 && result("skipintro") == 1 && result("noblur") == 0 && holds("fov-130", 1));
    cfg.fov = 115;
    stock();
    launch(&cfg, PRO, 0);
    EXPECT(status_has("fov 115 is not 110, 120, 130 or 140"));

    /* two of one kind asked for (not by the game's rules, which never do): the first wins */
    set.rules = two_of_a_kind;
    stock();
    launch(&cfg, PRO, 0);
    EXPECT(result("fov-110") == 1 && result("fov-120") == 3 && strstr(why("fov-120"), "one of its kind"));
    EXPECT(result("weather") == 1 && result("weather-story") == 3); /* table order: weather first */
    EXPECT(result("ps5-preset") == 1 && result("ps5-preset-taa") == 3);
    EXPECT(holds("weather-story", 0) && holds("ps5-preset-taa-pro", 0));
    set.rules = ng_patch_set_gta6.rules;

    /* a stock line not known: refused */
    {
        static struct ng_patch_def copy[NG_PATCH_MAX];
        memcpy(copy, set.patch, set.count * sizeof copy[0]);
        copy[idx("closefix")].stock_known = 0;
        const struct ng_patch_def *was = set.patch;
        set.patch = copy;
        stock();
        launch(&cfg, PRO, 0);
        EXPECT(result("closefix") == 3 && strstr(why("closefix"), "not known") && holds("closefix", 0));
        set.patch = was;
    }

    /* status.txt's lines fit with room to spare */
    ng_cfg_defaults(&cfg);
    cfg.mode = 1, cfg.weather = 1, cfg.fov = 140, cfg.game_fps = 1, cfg.skip_intro = 1, cfg.shadows = 1;
    stock();
    launch(&cfg, PRO, 10);
    const int n = ng_patch_status(status, sizeof status);
    EXPECT(n > 0 && n < 1800);
    EXPECT(ng_patch_status(status, 40) < 40);
}

/* --- the launch render size (setting render: ps5-mvfg's profiles, games/gta6/patches.c render_size) --- */

/* TAA2U::Update as the game ships it: vbroadcastss xmm0, [rip + d32]; vmovups [rdi + 0x90], xmm0; ret */
static const uint8_t taa_update[18] = { 0xc4, 0xe2, 0x79, 0x18, 0x05, 0x23, 0x0c, 0x99, 0x03,
                                        0xc5, 0xf8, 0x13, 0x87, 0x90, 0x00, 0x00, 0x00, 0xc3 };
#define TAA_UPDATE 0x62eadc0u
#define PSSR_SHARE 0x62e6bc5u

/* the made patch k (0 = render, 1 = render-pssr) after the table's and the optional ones: its result */
static int made_result(int k, const char **w)
{
    return ng_patch_result((int)(set.count + set.opt_count) + k, w);
}

static uint32_t imm32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static void render_size(void)
{
    struct ng_cfg cfg;
    const char *w = "";
    /* the share for each NN: 64 NN x 36 NN at 4K, whole and a multiple of 4, as the game computes it from the float */
    for (int nn = 27; nn <= 40; nn++) {
        ng_cfg_defaults(&cfg);
        cfg.render = nn;
        stock();
        memcpy(mem + TAA_UPDATE, taa_update, sizeof taa_update);
        launch(&cfg, BASE, 0);
        EXPECT(made_result(0, &w) == 1 && mem[TAA_UPDATE] == 0xb8);
        float share;
        const uint32_t bits = imm32(mem + TAA_UPDATE + 1);
        memcpy(&share, &bits, 4);
        EXPECT((int)(share * 3840.0f) == 64 * nn && (int)(share * 2160.0f) == 36 * nn && (64 * nn) % 4 == 0 && (36 * nn) % 4 == 0);
    }
    /* ps5-mvfg's Balanced (35) and Perf (31): his very bits; the rest of the function: eax into both scales, ret */
    static const uint8_t tail[13] = { 0x89, 0x87, 0x90, 0x00, 0x00, 0x00, 0x89, 0x87, 0x94, 0x00, 0x00, 0x00, 0xc3 };
    ng_cfg_defaults(&cfg);
    cfg.render = 35;
    stock();
    memcpy(mem + TAA_UPDATE, taa_update, sizeof taa_update);
    launch(&cfg, BASE, 0);
    EXPECT(imm32(mem + TAA_UPDATE + 1) == 0x3f155785u && !memcmp(mem + TAA_UPDATE + 5, tail, sizeof tail));
    EXPECT(made_result(1, NULL) == 0 && holds("pssr-35", 0)); /* a base PS5: PSSR's share is not touched */
    EXPECT(status_has("patch_render=applied: setting render") && status_has("render 35/60 (2240 x 1260)"));
    cfg.render = 31;
    stock();
    memcpy(mem + TAA_UPDATE, taa_update, sizeof taa_update);
    launch(&cfg, BASE, 0);
    EXPECT(imm32(mem + TAA_UPDATE + 1) == 0x3f044674u);
    /* the next start of the same game: in place already, nothing written */
    writes = 0;
    launch(&cfg, BASE, 0);
    EXPECT(made_result(0, NULL) == 2 && writes == 0);
    /* another size over an earlier one: neither the game's bytes nor this patch's, refused (his rule took any size;
     * NG writes over the shipped bytes only) */
    cfg.render = 33;
    launch(&cfg, BASE, 0);
    EXPECT(made_result(0, &w) == 3 && strstr(w, "neither") && imm32(mem + TAA_UPDATE + 1) == 0x3f044674u);
    /* bytes nobody knows: nothing written */
    stock();
    memcpy(mem + TAA_UPDATE, taa_update, sizeof taa_update);
    mem[TAA_UPDATE + 3] = 0x19;
    launch(&cfg, BASE, 0);
    EXPECT(made_result(0, NULL) == 3 && mem[TAA_UPDATE] == 0xc4);
    /* 0 and a value that is no size: as the game ships it */
    for (int v = 0; v < 2; v++) {
        cfg.render = v ? 20 : 0;
        stock();
        memcpy(mem + TAA_UPDATE, taa_update, sizeof taa_update);
        launch(&cfg, BASE, 0);
        EXPECT(made_result(0, NULL) == 0 && !memcmp(mem + TAA_UPDATE, taa_update, sizeof taa_update));
    }
    EXPECT(status_has("render 20 is not 27 to 40: as the game ships it"));

    /* a Pro at 30 FPS (PSSR as the game ships it): PSSR's share too, the bytes of PSSR 35 % with this share */
    ng_cfg_defaults(&cfg);
    cfg.render = 35;
    stock();
    memcpy(mem + TAA_UPDATE, taa_update, sizeof taa_update);
    launch(&cfg, PRO, 0);
    const struct ng_patch_line *p35 = &set.patch[idx("pssr-35")].line[0];
    EXPECT(made_result(0, NULL) == 1 && made_result(1, &w) == 1 && result("pssr-35") == 0);
    EXPECT(mem[PSSR_SHARE] == 0xb8 && imm32(mem + PSSR_SHARE + 1) == 0x3f155785u && !memcmp(mem + PSSR_SHARE + 5, p35->now + 5, 6));
    EXPECT(status_has("patch_render-pssr=applied") && status_has("PSSR's share too"));
    /* above 30 FPS the auto upscaler is PSSR 35 %: PSSR keeps it, the size goes to the game's own upscaler only */
    cfg.mode = 2;
    stock();
    memcpy(mem + TAA_UPDATE, taa_update, sizeof taa_update);
    launch(&cfg, PRO, 0);
    EXPECT(result("pssr-35") == 1 && holds("pssr-35", 1) && made_result(0, NULL) == 1 && made_result(1, NULL) == 0);
    /* game TAA on a Pro: the game's own upscaler */
    cfg.mode = 0, cfg.upscaler = 4;
    stock();
    memcpy(mem + TAA_UPDATE, taa_update, sizeof taa_update);
    launch(&cfg, PRO, 0);
    EXPECT(result("pssr-off") == 1 && made_result(0, NULL) == 1 && made_result(1, NULL) == 0 && holds("pssr-35", 0));
    /* a player's XML entry on either place stays refused: NG sets the size itself */
    EXPECT(set.blocked_count > 0);
    int taa_blocked = 0, pssr_blocked = 0;
    for (unsigned i = 0; i < set.blocked_count; i++)
        taa_blocked |= set.blocked[i] == TAA_UPDATE, pssr_blocked |= set.blocked[i] == PSSR_SHARE;
    EXPECT(taa_blocked && pssr_blocked);
}

/* --- the optional patches: VI-Patch's (games/gta6/patches_vipatch.c), each by its line patch_<id>=1 --- */
static char dir[512], ngdir[600], psp[600], logf[600];

static void put_file(const char *path, const char *text);

/* a start with these lines in settings.txt */
static void launch_lines(struct ng_cfg *cfg, long long direct, const char *lines)
{
    char settings[700];
    snprintf(settings, sizeof settings, "%s/settings-opt.txt", dir);
    put_file(settings, lines);
    ng_patch_prepare(cfg, NULL, NULL, logf, settings);
    ng_patch_launch(&ng_game_gta6, &io, direct, 0, 0x8f69300, 1164);
    unlink(settings);
}

static int in(int i)
{
    const int r = ng_patch_result(i, NULL);
    return r == 1 || r == 2;
}

/* rules for the pair test: these two (and what either needs) */
static int pair_a, pair_b;
static void two_patches(const struct ng_patch_set *s, const struct ng_patch_env *env, struct ng_patch_plan *p)
{
    (void)s, (void)env;
    p->want[pair_a] = p->want[pair_b] = 1;
    if (p->needs[pair_a] >= 0)
        p->want[(int)p->needs[pair_a]] = 1;
    if (p->needs[pair_b] >= 0)
        p->want[(int)p->needs[pair_b]] = 1;
    snprintf(p->summary, sizeof p->summary, "pair");
}

static int lines_meet(const struct ng_patch_def *a, const struct ng_patch_def *b)
{
    for (unsigned i = 0; i < a->lines; i++)
        for (unsigned j = 0; j < b->lines; j++)
            if (a->line[i].at < b->line[j].at + b->line[j].bytes && b->line[j].at < a->line[i].at + a->line[i].bytes)
                return 1;
    return 0;
}

static void optional_patches(void)
{
    struct ng_cfg cfg;
    const char *w = "";
    snprintf(logf, sizeof logf, "%s/patches.txt", dir);
    mkdir(dir, 0777);

    /* the table: what tools/gen_vipatch.py made; every id once over both tables, VI-Patch credited on each */
    EXPECT(set.opt && set.opt_count == 20 && set.need_count == 2);
    EXPECT(set.count + set.opt_count + NG_PATCH_MADE <= NG_PATCH_MAX);
    for (unsigned i = 0; i < set.opt_count; i++) {
        const struct ng_patch_def *d = &set.opt[i];
        const char *c = d->credit, *e = strstr(c, "Eizovoid");
        EXPECT(!strncmp(d->id, "vi-", 3) && d->stock_known && d->lines > 0 && strstr(c, "(VI-Patch)") != NULL);
        EXPECT(!e || e == c); /* Eizovoid first where he is one of the authors */
        EXPECT(ng_patch_find(&set, d->id) == (int)(set.count + i));
        for (unsigned j = 0; j < d->lines; j++) {
            const struct ng_patch_line *l = &d->line[j];
            EXPECT(l->at + l->bytes <= ng_game_gta6.image_end && memcmp(l->was, l->now, l->bytes));
            /* clear of NG's own places: its hooks, its shared blocks, the frame limit and the budget it writes itself,
             * and the keep list players' XML entries are held off */
            const struct ng_game *g = &ng_game_gta6;
#define MEETS(at_, n_) ((at_) < l->at + l->bytes && l->at < (at_) + (n_))
            EXPECT(!MEETS(g->flip_stub, 0x10) && !MEETS(g->flip_slot, 8) && !MEETS(g->register_stub, 0x10) &&
                   !MEETS(g->register_slot, 8) && !MEETS(g->shared_at, g->shared_bytes) && !MEETS(g->other_fg_at, g->other_fg_bytes));
            for (int k = 0; k < 12 && g->budget_at[k]; k++)
                EXPECT(!MEETS(g->budget_at[k], 8));
            for (int k = 0; k < 4 && g->unlock[k].at; k++)
                EXPECT(!MEETS(g->unlock[k].at, g->unlock[k].bytes));
            for (unsigned k = 0; k < set.keep_count; k++)
                EXPECT(!MEETS(set.keep[k].at, set.keep[k].bytes));
            EXPECT(!MEETS(0x8f69300u, 0x8f6a000u - 0x8f69300u)); /* NG's launch and flip stretch of the padding */
#undef MEETS
        }
    }
    for (unsigned i = 0; i < set.count + set.opt_count; i++)
        for (unsigned j = i + 1; j < set.count + set.opt_count; j++)
            EXPECT(strcmp(def_of((int)i)->id, def_of((int)j)->id));
    /* both tables say the same shipped bytes where their lines meet: the stand-in holds every line's */
    stock();
    for (unsigned i = 0; i < set.count + set.opt_count; i++) {
        const struct ng_patch_def *d = def_of((int)i);
        for (unsigned j = 0; strcmp(d->id, "pssr-on") && j < d->lines; j++)
            EXPECT(!memcmp(mem + d->line[j].at, d->line[j].was, d->line[j].bytes));
    }

    /* the defaults put in No Vignette, No Dark Edges, No Motion Blur, No depth of field and No lens flare (by their
     * settings; the last two since ps5-mvfg's TEST 5X), No lens flare with the line it shares with No Bloom, and none of
     * the others: no line, no patch */
    ng_cfg_defaults(&cfg);
    stock();
    launch(&cfg, PRO, 0);
    for (unsigned i = 0; i < set.opt_count; i++) {
        const char *id = set.opt[i].id;
        const int on = !strcmp(id, "vi-no-vignette") || !strcmp(id, "vi-no-dark-edges") || !strcmp(id, "vi-no-motion-blur") ||
                       !strcmp(id, "vi-no-depth-of-field") || !strcmp(id, "vi-no-lens-flare") || !strcmp(id, "vi-shared-a727e9");
        EXPECT(ng_patch_result((int)(set.count + i), NULL) == on && holds(id, on));
    }
    EXPECT(!status_has("patch_vi-no-bloom") && !status_has("patch_vi-no-camera-shake") && status_has("patch_vi-no-vignette=applied"));
    EXPECT(status_has("patch_vi-no-depth-of-field=applied") && status_has("patch_vi-no-lens-flare=applied"));
    cfg.vi_no_vignette = cfg.vi_no_dark_edges = cfg.vi_no_motion_blur = cfg.vi_no_dof = cfg.vi_no_lens_flare = 0;
    stock();
    launch(&cfg, PRO, 0);
    for (unsigned i = 0; i < set.opt_count; i++)
        EXPECT(ng_patch_result((int)(set.count + i), NULL) == 0 && holds(set.opt[i].id, 0));
    EXPECT(!status_has("patch_vi-"));
    /* the defaults with No Bloom on as well: the line No Bloom and No lens flare share goes in once, before both */
    ng_cfg_defaults(&cfg);
    cfg.vi_no_bloom = 1;
    stock();
    launch(&cfg, PRO, 0);
    EXPECT(result("vi-no-bloom") == 1 && result("vi-no-lens-flare") == 1 && result("vi-shared-a727e9") == 1 &&
           holds("vi-shared-a727e9", 1) && holds("vi-no-bloom", 1) && holds("vi-no-lens-flare", 1));
    EXPECT(status_has("patch_vi-shared-a727e9=applied") && !strstr(strstr(status, "patch_vi-shared-a727e9=") + 1, "patch_vi-shared-a727e9="));
    ng_cfg_defaults(&cfg);

    /* the lines alone below (until the next defaults): No depth of field and No lens flare off, as before TEST 5X */
    cfg.vi_no_dof = cfg.vi_no_lens_flare = 0;
    /* one line, one patch; No Bloom brings the timecycle line it shares with No lens flare, first */
    stock();
    launch_lines(&cfg, PRO, "patch_vi-no-camera-shake=1\npatch_vi-no-bloom = 1 # VI-Patch's\n");
    EXPECT(result("vi-no-camera-shake") == 1 && holds("vi-no-camera-shake", 1) && result("vi-no-bloom") == 1);
    EXPECT(result("vi-shared-a727e9") == 1 && holds("vi-shared-a727e9", 1) && holds("vi-no-bloom", 1));
    EXPECT(result("vi-no-lens-flare") == 0 && holds("vi-no-lens-flare", 0) && result("closefix") == 1);
    EXPECT(status_has("patch_vi-no-camera-shake=applied: its line in settings.txt"));
    EXPECT(status_has("patch_vi-shared-a727e9=applied: with vi-no-bloom"));
    /* both of them: the shared line once, both in; the next start finds all of it in place */
    stock();
    launch_lines(&cfg, PRO, "patch_vi-no-bloom=1\npatch_vi-no-lens-flare=1\n");
    EXPECT(result("vi-no-bloom") == 1 && result("vi-no-lens-flare") == 1 && result("vi-shared-a727e9") == 1);
    writes = 0;
    launch_lines(&cfg, PRO, "patch_vi-no-bloom=1\npatch_vi-no-lens-flare=1\n");
    EXPECT(result("vi-no-bloom") == 2 && result("vi-no-lens-flare") == 2 && result("vi-shared-a727e9") == 2 && writes == 0);
    /* the shared line holds bytes nobody knows: neither of them, nothing of them written */
    stock();
    mem[0xa727e9] = 0x77;
    launch_lines(&cfg, PRO, "patch_vi-no-bloom=1\npatch_vi-no-lens-flare=1\n");
    EXPECT(result("vi-shared-a727e9") == 3 && result("vi-no-bloom") == 3 && strstr(why("vi-no-bloom"), "needs vi-shared-a727e9"));
    EXPECT(result("vi-no-lens-flare") == 3 && holds("vi-no-bloom", 0) && holds("vi-no-lens-flare", 0));
    /* the shared line goes in, and the one patch that asked for it is then refused (No Bloom's line holds bytes nobody
     * knows): the shared line is out again, the game's bytes back. It stayed in as a part of a patch that is not in */
    stock();
    {
        const struct ng_patch_def *bloom = def_of(idx("vi-no-bloom"));
        mem[bloom->line[0].at] ^= 0x55;
        launch_lines(&cfg, PRO, "patch_vi-no-bloom=1\n");
        EXPECT(result("vi-no-bloom") == 3 && result("vi-shared-a727e9") == 3 && holds("vi-shared-a727e9", 0));
        EXPECT(strstr(why("vi-shared-a727e9"), "no patch that needs it is in: its lines put back"));
        if (!holds("vi-shared-a727e9", 0))
            printf("  the shared line stayed in: bloom %d (%s), shared %d (%s)\n", result("vi-no-bloom"), why("vi-no-bloom"),
                   result("vi-shared-a727e9"), why("vi-shared-a727e9"));
        /* with the other patch that needs it in, it stays */
        stock();
        mem[bloom->line[0].at] ^= 0x55;
        launch_lines(&cfg, PRO, "patch_vi-no-bloom=1\npatch_vi-no-lens-flare=1\n");
        EXPECT(result("vi-no-bloom") == 3 && result("vi-no-lens-flare") == 1 && result("vi-shared-a727e9") == 1 &&
               holds("vi-shared-a727e9", 1));
        /* and one found in place (an earlier run's) is left as it is */
        stock();
        launch_lines(&cfg, PRO, "patch_vi-no-bloom=1\n");
        EXPECT(result("vi-no-bloom") == 1 && result("vi-shared-a727e9") == 1);
        mem[bloom->line[0].at] ^= 0x55;
        launch_lines(&cfg, PRO, "patch_vi-no-bloom=1\n");
        EXPECT(result("vi-no-bloom") == 3 && result("vi-shared-a727e9") == 2 && holds("vi-shared-a727e9", 1));
    }
    /* the last line of an id wins; 0 is off; a line for the shared part, for a patch NG's settings decide or for no
     * patch changes nothing */
    stock();
    launch_lines(&cfg, PRO, "patch_vi-uncensored=1\npatch_vi-uncensored=0\npatch_vi-shared-a727e9=1\npatch_closefix=0\n"
                            "patch_skipintro=0\npatch_vi-nothing=1\npatch_vi-no-dof=1\n");
    EXPECT(result("vi-uncensored") == 0 && result("vi-shared-a727e9") == 0 && holds("vi-shared-a727e9", 0));
    EXPECT(result("closefix") == 1 && result("skipintro") == 1 && result("vi-no-depth-of-field") == 0);
    {
        FILE *lf = fopen(logf, "r");
        static char log[32768];
        const size_t ln = lf ? fread(log, 1, sizeof log - 1, lf) : 0;
        if (lf)
            fclose(lf);
        log[ln] = 0;
        EXPECT(strstr(log, "patch_closefix=0: a patch NG's own settings decide: the line changes nothing") != NULL);
        EXPECT(strstr(log, "patch_vi-nothing=1: no optional patch has this id") != NULL);
        EXPECT(strstr(log, "patch_vi-shared-a727e9=1: a part of other optional patches") != NULL);
        EXPECT(strstr(log, "vi-gore-dead-bodies (Gore dead bodies; by ZiZc3 (VI-Patch)): off: the line "
                           "patch_vi-gore-dead-bodies=1 in settings.txt turns it on") != NULL);
    }
    /* every one of them on its own goes in on the stand-in */
    for (unsigned i = 0; i < set.opt_count; i++) {
        char line[96];
        if (!strncmp(set.opt[i].id, "vi-shared-", 10))
            continue;
        snprintf(line, sizeof line, "patch_%s=1\n", set.opt[i].id);
        stock();
        launch_lines(&cfg, PRO, line);
        EXPECT(result(set.opt[i].id) == 1 && holds(set.opt[i].id, 1));
    }

    /* two patches that write the same bytes: the loader's checks let one in, never both (table order: the table's
     * first, then the optional ones). The settings that meet them: */
    cfg.game_fps = 1; /* the FPS counter's routine is where No Bloom's code goes */
    stock();
    launch_lines(&cfg, PRO, "patch_vi-no-bloom=1\n");
    EXPECT(result("fpscounter") == 1 && result("vi-no-bloom") == 3 && strstr(why("vi-no-bloom"), "shares bytes with fpscounter"));
    {
        const struct ng_patch_line *hook = &def_of(idx("vi-no-bloom"))->line[1]; /* its call into its code: not written */
        EXPECT(hook->at == 0xa732ba && !memcmp(mem + hook->at, hook->was, hook->bytes) && holds("fpscounter", 1));
    }
    ng_cfg_defaults(&cfg);
    cfg.fov = 120; /* the field of view and an ultrawide: one widening at a time, by the rule (no byte is shared now) */
    stock();
    launch_lines(&cfg, PRO, "patch_vi-ultrawide-21-9=1\n");
    EXPECT(result("fov-120") == 1 && result("vi-ultrawide-21-9") == 3 &&
           strstr(why("vi-ultrawide-21-9"), "not with fov: the field of view wins") && holds("vi-ultrawide-21-9", 0));
    ng_cfg_defaults(&cfg);
    cfg.vi_ultrawide = 2; /* by its setting the same; without the field of view it goes in */
    cfg.fov = 140;
    stock();
    launch_lines(&cfg, PRO, "");
    EXPECT(result("fov-140") == 1 && result("vi-ultrawide-32-9") == 3 && result("vi-ultrawide-21-9") == 0);
    cfg.fov = 0;
    stock();
    launch_lines(&cfg, PRO, "");
    EXPECT(result("vi-ultrawide-32-9") == 1 && result("fov-140") == 0 && holds("fov-140", 0));
    ng_cfg_defaults(&cfg);
    cfg.weather = 2; /* one weather patch at a time */
    stock();
    launch_lines(&cfg, PRO, "patch_vi-weather-fix-classic=1\n");
    EXPECT(result("weather-story") == 1 && result("vi-weather-fix-classic") == 3 &&
           strstr(why("vi-weather-fix-classic"), "one of its kind at a time: weather-story is in"));
    cfg.weather = 1;
    stock();
    launch_lines(&cfg, PRO, "patch_vi-weather-fix-classic=1\n");
    EXPECT(result("weather") == 1 && result("vi-weather-fix-classic") == 3 && holds("weather", 1));
    ng_cfg_defaults(&cfg);
    stock();
    launch_lines(&cfg, PRO, "patch_vi-ultrawide-21-9=1\npatch_vi-ultrawide-32-9=1\npatch_vi-dismemberment-25=1\n"
                            "patch_vi-dismemberment-100=1\npatch_vi-1080p=1\npatch_vi-720p=1\n");
    EXPECT(result("vi-ultrawide-21-9") == 1 && result("vi-ultrawide-32-9") == 3 && strstr(why("vi-ultrawide-32-9"), "one of its kind"));
    EXPECT(result("vi-dismemberment-25") == 1 && result("vi-dismemberment-100") == 3 && holds("vi-dismemberment-25", 1));
    EXPECT(result("vi-1080p") == 1 && result("vi-720p") == 3);
    /* the launch render size goes where 1080p and 720p do: the optional patch is before the made one */
    cfg.render = 35;
    stock();
    launch_lines(&cfg, BASE, "patch_vi-720p=1\n");
    EXPECT(result("vi-720p") == 1 && made_result(0, &w) == 3 && strstr(w, "shares bytes with vi-720p"));
    ng_cfg_defaults(&cfg);

    /* the settings vi_* (their rows in the game's menu): each value wants its patch; every one names a switch that
     * takes the value and an optional patch */
    EXPECT(set.sw_count == 17);
    for (unsigned k = 0; k < set.sw_count; k++) {
        struct ng_cfg c;
        char v[4];
        ng_cfg_defaults(&c);
        snprintf(v, sizeof v, "%d", (int)set.sw[k].value);
        const int i = ng_patch_find(&set, set.sw[k].id);
        EXPECT(i >= (int)set.count && ng_cfg_set(&c, set.sw[k].name, (unsigned)strlen(set.sw[k].name), v, (unsigned)strlen(v)) == 0);
        int32_t got;
        memcpy(&got, (const char *)&c + set.sw[k].offset, 4);
        EXPECT(got == set.sw[k].value);
        memcpy(&cfg, &c, sizeof cfg);
        stock();
        launch_lines(&cfg, PRO, "");
        EXPECT(result(set.sw[k].id) == 1);
    }
    ng_cfg_defaults(&cfg);
    cfg.vi_ultrawide = 2, cfg.vi_dismember = 3, cfg.vi_no_dof = 1;
    stock();
    launch_lines(&cfg, PRO, "");
    EXPECT(result("vi-ultrawide-32-9") == 1 && result("vi-ultrawide-21-9") == 0 && result("vi-dismemberment-100") == 1 &&
           result("vi-dismemberment-25") == 0 && result("vi-no-depth-of-field") == 1);
    /* the defaults: No Vignette, No Dark Edges, No Motion Blur, No depth of field and No lens flare on, on both
     * consoles, each by its setting; a line 0 keeps that one out, the others stay */
    for (int m = 0; m < 2; m++) {
        ng_cfg_defaults(&cfg);
        stock();
        launch_lines(&cfg, m ? BASE : PRO, "");
        EXPECT(result("vi-no-vignette") == 1 && result("vi-no-dark-edges") == 1 && result("vi-no-motion-blur") == 1 &&
               result("vi-no-depth-of-field") == 1 && result("vi-no-lens-flare") == 1 && result("vi-no-bloom") == 0 &&
               result("vi-no-camera-shake") == 0);
        EXPECT(status_has("patch_vi-no-vignette=applied: setting vi_no_vignette = 1\n") &&
               status_has("patch_vi-no-dark-edges=applied: setting vi_no_dark_edges = 1\n") &&
               status_has("patch_vi-no-motion-blur=applied: setting vi_no_motion_blur = 1\n") &&
               status_has("patch_vi-no-depth-of-field=applied: setting vi_no_dof = 1\n") &&
               status_has("patch_vi-no-lens-flare=applied: setting vi_no_lens_flare = 1\n"));
    }
    ng_cfg_defaults(&cfg);
    cfg.vi_no_vignette = 0;
    stock();
    launch_lines(&cfg, PRO, "vi_no_vignette=0\npatch_vi-no-vignette=1\n");
    EXPECT(result("vi-no-vignette") == 0 && result("vi-no-dark-edges") == 1 && result("vi-no-motion-blur") == 1 &&
           !status_has("patch_vi-no-vignette="));
    /* the setting's line wins over the older patch_<id> line: 0 there keeps the patch out, the line is logged */
    ng_cfg_defaults(&cfg);
    {
        char path[700];
        snprintf(path, sizeof path, "%s/settings-opt.txt", dir);
        put_file(path, "vi_no_bloom=0\npatch_vi-no-bloom=1\npatch_vi-no-vignette=1\n");
        stock();
        ng_patch_prepare(&cfg, NULL, NULL, logf, path);
        ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
        unlink(path);
        EXPECT(result("vi-no-bloom") == 0 && result("vi-no-vignette") == 1); /* no line vi_no_vignette: the old line */
        FILE *lf = fopen(logf, "r");
        static char log[32768];
        const size_t ln = lf ? fread(log, 1, sizeof log - 1, lf) : 0;
        if (lf)
            fclose(lf);
        log[ln] = 0;
        EXPECT(strstr(log, "patch_vi-no-bloom=1: the setting vi_no_bloom decides it (vi_no_bloom=0)") != NULL);
    }
    /* the setting not 0 decides too, whatever the older line says */
    cfg.vi_uncensored = 1;
    stock();
    launch_lines(&cfg, PRO, "patch_vi-uncensored=0\n");
    EXPECT(result("vi-uncensored") == 1);
    ng_cfg_defaults(&cfg);
    /* weather = 3: VI-Patch's Weather fix Classic, by the rule, and neither of NG's weather patches */
    cfg.weather = 3;
    stock();
    launch_lines(&cfg, PRO, "");
    EXPECT(result("vi-weather-fix-classic") == 1 && result("weather") == 0 && result("weather-story") == 0 &&
           holds("vi-weather-fix-classic", 1));
    ng_cfg_defaults(&cfg);
    /* the older lines shown in their settings' rows (main.c reads them after the settings) */
    {
        struct ng_cfg c;
        static const char *t1 = "patch_vi-ultrawide-32-9=1\npatch_vi-gore-dead-bodies=1\npatch_vi-no-dof=1\n";
        ng_cfg_defaults(&c);
        c.vi_no_dof = 0; /* off, so that a line could turn it on (its default is on) */
        ng_patch_alias(&c, t1, (unsigned)strlen(t1));
        EXPECT(c.vi_ultrawide == 2 && c.vi_gore == 1 && c.vi_no_dof == 0); /* vi-no-dof is no patch's id */
        static const char *t2 = "vi_ultrawide=0\npatch_vi-ultrawide-32-9=1\npatch_vi-dismemberment-50=1\n"
                                "patch_vi-dismemberment-100=1\npatch_vi-no-lens-flare=0\n";
        ng_cfg_defaults(&c);
        c.vi_no_lens_flare = 0; /* a line 0 turns nothing on (its default is on) */
        ng_patch_alias(&c, t2, (unsigned)strlen(t2));
        EXPECT(c.vi_ultrawide == 0 && c.vi_dismember == 2 && c.vi_no_lens_flare == 0); /* the file's own line wins */
        c.vi_dismember = 3; /* a value the settings already hold is kept */
        ng_patch_alias(&c, t2, (unsigned)strlen(t2));
        EXPECT(c.vi_dismember == 3);
    }

    /* every pair of patches of both tables whose lines meet, both wanted: exactly one goes in, the other is refused by
     * the overlap or the one-of-a-kind check and wrote nothing */
    set.rules = two_patches;
    int pairs = 0;
    for (unsigned a = 0; a < set.count + set.opt_count; a++)
        for (unsigned b = a + 1; b < set.count + set.opt_count; b++) {
            const struct ng_patch_def *da = def_of((int)a), *db = def_of((int)b);
            if (!lines_meet(da, db) || !strcmp(da->id, "pssr-on") || !strcmp(db->id, "pssr-on"))
                continue;
            pairs++;
            pair_a = (int)a, pair_b = (int)b;
            stock();
            launch(&cfg, PRO, 0);
            EXPECT(in((int)a) + in((int)b) == 1);
            const char *wb = "";
            const int loser = in((int)a) ? (int)b : (int)a;
            ng_patch_result(loser, &wb);
            EXPECT(ng_patch_result(loser, NULL) == 3 && (strstr(wb, "shares bytes with") || strstr(wb, "one of its kind")));
        }
    set.rules = ng_patch_set_gta6.rules;
    EXPECT(pairs >= 19); /* the frame rate, preset, weather and field of view ones, and the optional ones above */
    pairs_checked = pairs;

    /* a player's XML entry on an optional patch that is in: refused, as on any built-in in at this start */
    {
        char path[700];
        snprintf(ngdir, sizeof ngdir, "%s/ng-opt", dir);
        mkdir(ngdir, 0777);
        snprintf(path, sizeof path, "%s/01.xml", ngdir);
        put_file(path, "<Patch><Metadata Name=\"on the camera shake\"><Line Type=\"bytes\" Address=\"0x012c6c40\" "
                       "Value=\"90\"/></Metadata></Patch>");
        char settings[700];
        snprintf(settings, sizeof settings, "%s/settings-opt.txt", dir);
        put_file(settings, "patch_vi-no-camera-shake=1\n");
        const unsigned prints = set.print_count;
        set.print_count = 0; /* no fingerprint here: the stand-in is not the game's code */
        cfg.xml_patches = 1;
        stock();
        ng_patch_prepare(&cfg, ngdir, NULL, logf, settings);
        ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
        const char *nm = "";
        EXPECT(ng_patch_xml_result(0, &nm, &w) == 5 && strstr(w, "overlaps the built-in vi-no-camera-shake"));
        EXPECT(holds("vi-no-camera-shake", 1));
        set.print_count = prints;
        unlink(path);
        unlink(settings);
        rmdir(ngdir);
    }

    /* the code padding: NG's stub keeps clear of the optional patches' code too, on or off */
    {
        static uint8_t pad[0x8f6c000 - 0x8f69300];
        ng_cfg_defaults(&cfg);
        ng_patch_prepare(&cfg, NULL, NULL, NULL, NULL);
        memset(pad, 0, sizeof pad);
        ng_patch_mark_pad(&ng_game_gta6, pad, 1164);
        EXPECT(pad[0x8f6bf00 - ng_game_gta6.pad_lo] != 0 && pad[0x8f6ab60 - ng_game_gta6.pad_lo] != 0);
        EXPECT(ng_place(&ng_game_gta6, pad, 1164) == 0x8f69300);
    }
    ng_patch_reset();
}

/* --- XML --- */

static void put_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (!f || fputs(text, f) < 0 || fclose(f) != 0)
        printf("FAIL: cannot write %s\n", path), fails++;
}

static const char head[] = "<?xml version=\"1.0\"?>\n<Patch>\n<TitleID><ID>PPSA01547</ID><ID>PPSA38500</ID></TitleID>\n";
#define ENTRY(name, lines) "<Metadata Title=\"t\" Name=\"" name "\" AppVer=\"01.002.001\" AppElf=\"eboot.bin\"><PatchList>" lines "</PatchList></Metadata>\n"
#define LINE(type, addr, value) "<Line Type=\"" type "\" Address=\"" addr "\" Value=\"" value "\"/>"

static int xml_state(const char *name, const char **w)
{
    const char *nm;
    for (int k = 0; ng_patch_xml_result(k, &nm, w) >= 0; k++)
        if (!strcmp(nm, name))
            return ng_patch_xml_result(k, NULL, NULL);
    return -1;
}

/* an entry's id as status.txt lists it (xml_<id>=...; "name" in ...); 0 = not listed */
static uint32_t xml_id(const char *name)
{
    char line[80];
    snprintf(line, sizeof line, "\"%s\" in", name);
    ng_patch_status(status, sizeof status);
    const char *at = strstr(status, line);
    while (at && at > status && at[-1] != '\n')
        at--;
    uint32_t id = 0;
    return at && sscanf(at, "xml_%8x=", &id) == 1 ? id : 0;
}

static void xml_reader(void)
{
    /* the reader alone */
    static const char text[] = "<Patch><TitleID><ID>PPSA38500</ID></TitleID>"
        "<Metadata Name=\"a &amp; b\" Note=\"x&gt;y\" AppVer=\"01.002.001\" AppElf=\"eboot.bin\">"
        LINE("bytes", "0x00500000", "0x90 90") LINE("bytes32", "0x00500010", "0x11223344") LINE("float32", "0x500020", "1.5")
        LINE("utf8", "0x500030", "hi&amp;") LINE("bytes16", "0x500040", "-2") "</Metadata>"
        "<Metadata Name=\"based\" ImageBase=\"0x0\">" LINE("bytes", "0x100000", "cc") "</Metadata>"
        "<Metadata Name=\"odd\">" LINE("mask", "0x500000", "ff") LINE("bytes", "0x500000", "abc") "</Metadata>"
        "<Metadata Name=\"self\"/></Patch>";
    struct ng_xml_entry e;
    static struct ng_xml_line l;
    char w[NG_XML_WHY];
    size_t pos = 0, lp;
    EXPECT(ng_xml_title(text, sizeof text - 1, "PPSA38500") == 1 && ng_xml_title(text, sizeof text - 1, "PPSA00001") == 0);
    EXPECT(ng_xml_title("<Patch/>", 8, "PPSA38500") == -1);
    EXPECT(ng_xml_next_entry(text, sizeof text - 1, &pos, &e) && !strcmp(e.name, "a & b") && !strcmp(e.note, "x>y") && e.lines == 5 && !e.bad);
    lp = e.body;
    EXPECT(ng_xml_entry_line(&e, text, &lp, &l, w, sizeof w) == NG_XML_OK && l.addr == 0x500000 && l.len == 2 && l.bytes[1] == 0x90);
    EXPECT(ng_xml_entry_line(&e, text, &lp, &l, w, sizeof w) == NG_XML_OK && l.len == 4 && l.bytes[0] == 0x44);
    EXPECT(ng_xml_entry_line(&e, text, &lp, &l, w, sizeof w) == NG_XML_OK && l.len == 4 && l.bytes[3] == 0x3f && l.bytes[2] == 0xc0);
    EXPECT(ng_xml_entry_line(&e, text, &lp, &l, w, sizeof w) == NG_XML_OK && l.len == 3 && !memcmp(l.bytes, "hi&", 3));
    EXPECT(ng_xml_entry_line(&e, text, &lp, &l, w, sizeof w) == NG_XML_OK && l.len == 2 && l.bytes[0] == 0xfe && l.bytes[1] == 0xff);
    EXPECT(ng_xml_entry_line(&e, text, &lp, &l, w, sizeof w) == NG_XML_NONE);
    const uint32_t id_a = e.id;
    EXPECT(ng_xml_next_entry(text, sizeof text - 1, &pos, &e) && e.imagebase == 0);
    lp = e.body;
    EXPECT(ng_xml_entry_line(&e, text, &lp, &l, w, sizeof w) == NG_XML_OK && l.addr == 0x500000); /* moved to 0x400000 */
    EXPECT(ng_xml_next_entry(text, sizeof text - 1, &pos, &e) && e.unsupported == 1 && e.bad == 1);
    EXPECT(ng_xml_next_entry(text, sizeof text - 1, &pos, &e) && !strcmp(e.name, "self") && e.lines == 0);
    EXPECT(!ng_xml_next_entry(text, sizeof text - 1, &pos, &e));
    /* the id is the name and the lines: the same entry again has it, an edited one does not */
    pos = 0;
    ng_xml_next_entry(text, sizeof text - 1, &pos, &e);
    EXPECT(e.id == id_a);

    /* comments: nothing inside one is read (a line or a whole entry its author switched off), the lines stay lines,
     * and one that is not closed runs to the end */
    static char com[] = "<Patch><!-- <TitleID><ID>PPSA00001</ID></TitleID> -->\n<TitleID><ID>PPSA38500</ID></TitleID>"
        "<!--\n<Metadata Name=\"off\">" LINE("bytes", "0x500000", "11") "</Metadata>\n-->"
        "<Metadata Name=\"on\">" LINE("bytes", "0x500000", "22") "<!--" LINE("bytes", "0x500010", "33") "-->"
        LINE("bytes", "0x500020", "44") "</Metadata><!-- <Metadata Name=\"tail\">" LINE("bytes", "0x500000", "55") "</Metadata>";
    const size_t com_len = sizeof com - 1;
    unsigned lines_before = 0, lines_after = 0;
    for (size_t i = 0; i < com_len; i++)
        lines_before += com[i] == '\n';
    ng_xml_blank_comments(com, com_len);
    for (size_t i = 0; i < com_len; i++)
        lines_after += com[i] == '\n';
    EXPECT(strlen(com) == com_len && lines_before == lines_after && !strstr(com, "<!--") && !strstr(com, "-->"));
    EXPECT(ng_xml_title(com, com_len, "PPSA38500") == 1 && ng_xml_title(com, com_len, "PPSA00001") == 0);
    pos = 0;
    EXPECT(ng_xml_next_entry(com, com_len, &pos, &e) && !strcmp(e.name, "on") && e.lines == 2 && !e.bad);
    lp = e.body;
    EXPECT(ng_xml_entry_line(&e, com, &lp, &l, w, sizeof w) == NG_XML_OK && l.addr == 0x500000 && l.bytes[0] == 0x22);
    EXPECT(ng_xml_entry_line(&e, com, &lp, &l, w, sizeof w) == NG_XML_OK && l.addr == 0x500020 && l.bytes[0] == 0x44);
    EXPECT(ng_xml_entry_line(&e, com, &lp, &l, w, sizeof w) == NG_XML_NONE);
    EXPECT(!ng_xml_next_entry(com, com_len, &pos, &e));

    /* numbers: hex after 0x, else decimal. A leading 0 is not octal; a value wider than its line is refused, a
     * negative one that fits is not */
    static const char num[] = "<Patch><Metadata Name=\"n\">" LINE("bytes8", "0x500000", "010") LINE("bytes8", "0x500001", "08")
        LINE("bytes16", "0x500002", "0x0100") LINE("bytes8", "0x500004", "-1") LINE("bytes8", "0x500005", "255")
        LINE("bytes32", "0500010", "1") "</Metadata>"
        "<Metadata Name=\"wide\">" LINE("bytes8", "0x500000", "256") "</Metadata>"
        "<Metadata Name=\"wide16\">" LINE("bytes16", "0x500000", "0x12345") "</Metadata>"
        "<Metadata Name=\"low\">" LINE("bytes8", "0x500000", "-129") "</Metadata>"
        "<Metadata Name=\"empty\">" LINE("bytes8", "0x500000", "0x") "</Metadata></Patch>";
    pos = 0;
    EXPECT(ng_xml_next_entry(num, sizeof num - 1, &pos, &e) && e.lines == 6 && !e.bad);
    lp = e.body;
    EXPECT(ng_xml_entry_line(&e, num, &lp, &l, w, sizeof w) == NG_XML_OK && l.len == 1 && l.bytes[0] == 10);
    EXPECT(ng_xml_entry_line(&e, num, &lp, &l, w, sizeof w) == NG_XML_OK && l.len == 1 && l.bytes[0] == 8);
    EXPECT(ng_xml_entry_line(&e, num, &lp, &l, w, sizeof w) == NG_XML_OK && l.len == 2 && l.bytes[0] == 0 && l.bytes[1] == 1);
    EXPECT(ng_xml_entry_line(&e, num, &lp, &l, w, sizeof w) == NG_XML_OK && l.len == 1 && l.bytes[0] == 0xff);
    EXPECT(ng_xml_entry_line(&e, num, &lp, &l, w, sizeof w) == NG_XML_OK && l.len == 1 && l.bytes[0] == 0xff);
    EXPECT(ng_xml_entry_line(&e, num, &lp, &l, w, sizeof w) == NG_XML_OK && l.addr == 500010); /* decimal */
    for (int k = 0; k < 4; k++) {
        EXPECT(ng_xml_next_entry(num, sizeof num - 1, &pos, &e) && e.bad == 1);
        if (!e.bad)
            printf("  number case %d (\"%s\") was taken\n", k, e.name);
    }
    EXPECT(strstr(e.why, "not a number")); /* "0x" alone */
    EXPECT(!ng_xml_next_entry(num, sizeof num - 1, &pos, &e));

    /* entries with no </Metadata> in the rest of the file: the first is named, the rest is not searched again and
     * again (a file of them held the loader for seconds) */
    static char open_text[1 << 16];
    size_t on = 0;
    while (on + 32 < sizeof open_text)
        on += (size_t)snprintf(open_text + on, sizeof open_text - on, "<Metadata Name=\"a\">\n");
    pos = 0;
    EXPECT(ng_xml_next_entry(open_text, on, &pos, &e) && e.bad && strstr(e.why, "no </Metadata>") && pos == on);
    EXPECT(!ng_xml_next_entry(open_text, on, &pos, &e));
    /* one that is closed later still ends the one before it only */
    static const char mixed[] = "<Metadata Name=\"a\">" LINE("bytes", "0x500000", "11") "<Metadata Name=\"b\">"
        LINE("bytes", "0x500000", "22") "</Metadata>";
    pos = 0;
    EXPECT(ng_xml_next_entry(mixed, sizeof mixed - 1, &pos, &e) && e.bad && !strcmp(e.name, "a"));
    EXPECT(ng_xml_next_entry(mixed, sizeof mixed - 1, &pos, &e) && !e.bad && !strcmp(e.name, "b") && e.lines == 1);
}

static void xml_apply(void)
{
    struct ng_cfg cfg;
    char path[700];
    snprintf(ngdir, sizeof ngdir, "%s/ng", dir);
    snprintf(psp, sizeof psp, "%s/PPSA38500.xml", dir);
    snprintf(logf, sizeof logf, "%s/patches.txt", dir);
    mkdir(dir, 0777);
    mkdir(ngdir, 0777);
    /* leftovers of an earlier run */
    for (int i = 0; i < 40; i++) {
        snprintf(path, sizeof path, "%s/%02d.xml", ngdir, i);
        unlink(path);
    }
    unlink(psp);

    static char big[1 << 16];
    snprintf(big, sizeof big, "%s", head);
    /* 0x400000 + offset: free places of the stand-in game */
    strcat(big, ENTRY("good", LINE("bytes", "0x00500000", "11223344") LINE("bytes", "0x00500100", "5566")));
    strcat(big, ENTRY("same as good, again", LINE("bytes", "0x00500002", "aa")));                    /* overlaps "good" */
    strcat(big, ENTRY("on the flip slot", LINE("bytes", "0x0a7eb6c0", "1122334455667788")));        /* NG's hook */
    strcat(big, ENTRY("on the size entry", LINE("bytes", "0x0a74c530", "1122334455667788")));       /* NG's live render */
    strcat(big, ENTRY("on PSSR's size entry", LINE("bytes", "0x0a74c490", "1122334455667788")));    /* not NG's */
    strcat(big, ENTRY("on noblur", LINE("bytes", "0x04467792", "909090")));                         /* a built-in in */
    strcat(big, ENTRY("weather hook", LINE("bytes", "0x0191bf25", "90909090909090")));              /* known crash */
    strcat(big, ENTRY("frame step", LINE("bytes", "0x0afab4a0", "00000000")));                      /* NG sets it */
    strcat(big, ENTRY("outside", LINE("bytes", "0x0ebc8000", "00")));
    strcat(big, "<Metadata Name=\"old\" AppVer=\"01.001.000\">" LINE("bytes", "0x00500300", "00") "</Metadata>\n");
    strcat(big, "<Metadata Name=\"fails\">" LINE("bytes", "0x00500400", "0102") LINE("bytes", "0x00500800", "0304") "</Metadata>\n");
    strcat(big, "<Metadata Name=\"no change\">" LINE("bytes", "0x00500a00", "0000") "</Metadata>\n");
    strcat(big, "</Patch>\n");
    snprintf(path, sizeof path, "%s/01.xml", ngdir);
    put_file(path, big);
    /* too large to undo: 17 lines of 4 KiB */
    snprintf(path, sizeof path, "%s/02.xml", ngdir);
    FILE *hf = fopen(path, "w");
    if (hf) {
        fprintf(hf, "%s<Metadata Name=\"huge\">", head);
        for (int i = 0; i < 17; i++) {
            fprintf(hf, "<Line Type=\"bytes\" Address=\"%#x\" Value=\"", 0x600000 + i * 0x1000);
            for (int k = 0; k < 4096; k++)
                fputs("ab", hf);
            fputs("\"/>", hf);
        }
        fputs("</Metadata></Patch>\n", hf);
        fclose(hf);
    }
    /* another game's file */
    snprintf(path, sizeof path, "%s/03.xml", ngdir);
    put_file(path, "<Patch><TitleID><ID>PPSA00001</ID></TitleID>" ENTRY("theirs", LINE("bytes", "0x500000", "00")) "</Patch>");
    /* the PS Patch System's own file: one entry, in the code padding */
    snprintf(big, sizeof big, "%s%s</Patch>\n", head, ENTRY("psp padding", LINE("bytes", "0x09369c00", "c3c3c3c3")));
    put_file(psp, big);

    /* the fingerprint: one piece of the stand-in's code with its sum */
    static struct ng_patch_keep print[1] = { { 0x700000, 64, "a test piece" } };
    static uint64_t sum[1];
    stock();
    for (int i = 0; i < 64; i++)
        mem[0x700000 + i] = (uint8_t)(i * 7);
    uint64_t h = 0xcbf29ce484222325ull;
    for (int i = 0; i < 64; i++)
        h = (h ^ mem[0x700000 + i]) * 0x100000001b3ull;
    sum[0] = h;
    set.print = print, set.print_sum = sum, set.print_count = 1;

    ng_cfg_defaults(&cfg);
    cfg.xml_patches = 1; /* off by default */
    fail_lo = 0x100800, fail_hi = 0x100801, fail_left = 1; /* the second line of "fails" */
    ng_patch_prepare(&cfg, ngdir, psp, logf, NULL);
    ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    fail_lo = fail_hi = 0, fail_left = 0;
    const char *w = "";
    EXPECT(xml_state("good", &w) == 3 && !memcmp(mem + 0x100000, "\x11\x22\x33\x44", 4) && mem[0x100101] == 0x66);
    EXPECT(xml_state("same as good, again", &w) == 5 && strstr(w, "overlaps your \"good\"") && mem[0x100002] == 0x33);
    EXPECT(xml_state("on the flip slot", &w) == 5 && strstr(w, "NG's flip hook"));
    EXPECT(xml_state("on the size entry", &w) == 5 && strstr(w, "NG's upscaler hook")); /* the TAA's entry 10 */
    EXPECT(xml_state("on PSSR's size entry", &w) == 3); /* entry 10 of the other upscaler: no hook of NG's there */
    EXPECT(xml_state("on noblur", &w) == 5 && strstr(w, "built-in noblur"));
    EXPECT(xml_state("outside", &w) == 5 && strstr(w, "outside the game's program"));
    EXPECT(xml_state("old", &w) == 0 && strstr(w, "01.001.000"));
    EXPECT(xml_state("fails", &w) == 5 && strstr(w, "all of it put back") && mem[0x100400] == 0 && mem[0x100401] == 0);
    EXPECT(xml_state("no change", &w) == 4);
    EXPECT(xml_state("huge", &w) == 5 && strstr(w, "too large") && mem[0x200000] == 0);
    EXPECT(xml_state("theirs", &w) == -1);
    EXPECT(xml_state("psp padding", &w) == 1); /* the PS Patch System's file: listed, not applied at level 1 */
    EXPECT(mem[0x8f69c00] == 0);
    ng_patch_status(status, sizeof status);
    EXPECT(strstr(status, "patch_xml=2 applied, 1 already,") != NULL);
    {
        struct stat st;
        EXPECT(stat(logf, &st) == 0 && st.st_size > 200);
    }

    /* the weather hook and the frame step: blocked unless the debug build's xml_unblock */
    {
        const int a = xml_state("weather hook", &w), b = xml_state("frame step", NULL);
        EXPECT(a == 0 && strstr(w, "Story Mode Weather Fix") && b == 0);
    }
#ifdef NG_DEBUG_BUILD
    cfg.xml_unblock = 1;
    stock();
    for (int i = 0; i < 64; i++)
        mem[0x700000 + i] = (uint8_t)(i * 7);
    ng_patch_prepare(&cfg, ngdir, psp, logf, NULL);
    ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    EXPECT(xml_state("weather hook", &w) == 3);
    EXPECT(xml_state("frame step", &w) == 5 && strstr(w, "frame limit NG lifts")); /* NG's own place, whatever is asked */
    cfg.xml_unblock = 0;
#endif

    /* level 2: the PS Patch System's entries too; level 0: none */
    cfg.xml_patches = 2;
    stock();
    for (int i = 0; i < 64; i++)
        mem[0x700000 + i] = (uint8_t)(i * 7);
    ng_patch_prepare(&cfg, ngdir, psp, logf, NULL);
    ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    EXPECT(xml_state("psp padding", &w) == 3 && mem[0x8f69c00] == 0xc3);
    cfg.xml_patches = 0;
    stock();
    ng_patch_prepare(&cfg, ngdir, psp, logf, NULL);
    ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    EXPECT(xml_state("good", &w) == 1 && mem[0x100000] == 0);

    /* the start's notification about the players' patches (ng_patch_xml_note), one text for each case. And the
     * loader's wait reads them again when they change (ng_patch_inputs_changed), as ps5-mvfg reads them at the launch */
    {
        char note[300], empty[700], sett[700], extra[840], text[4096]; /* extra: empty + a name of 119 */
        EXPECT(ng_patch_xml_note(note, sizeof note) > 0 && strstr(note, "XML Patches is None: the ") && strstr(note, ngdir) &&
               strstr(note, " patches in ") && strstr(note, " were not applied."));
        cfg.xml_patches = 1;
        stock();
        for (int i = 0; i < 64; i++)
            mem[0x700000 + i] = (uint8_t)(i * 7);
        ng_patch_prepare(&cfg, ngdir, psp, logf, NULL);
        EXPECT(ng_patch_xml_note(note, sizeof note) == 0 && note[0] == 0); /* not applied yet: nothing to tell */
        ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
        int applied = -1, already = -1;
        ng_patch_status(status, sizeof status);
        const char *px = strstr(status, "patch_xml=");
        EXPECT(px && sscanf(px, "patch_xml=%d applied, %d already", &applied, &already) == 2 && applied > 0);
        snprintf(text, sizeof text, "XML Patches: %d of ", applied + already);
        EXPECT(ng_patch_xml_note(note, sizeof note) > 0 && strstr(note, text) == note && strstr(note, " applied. \"") &&
               strstr(note, "\" not: ") && note[strlen(note) - 1] == '.');
        if (fails)
            printf("  xml note: %s\n", note);
        /* a folder with no file for the game: at level 1 the PS Patch System's file does not count */
        snprintf(empty, sizeof empty, "%s/ng-empty", dir);
        mkdir(empty, 0777);
        snprintf(extra, sizeof extra, "%s/readme.txt", empty);
        put_file(extra, "not a patch");
        stock();
        ng_patch_prepare(&cfg, empty, psp, logf, NULL);
        ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
        snprintf(text, sizeof text, "XML Patches is on, but %s holds no .xml file for this game.", empty);
        EXPECT(ng_patch_xml_note(note, sizeof note) > 0 && !strcmp(note, text));
        cfg.xml_patches = 2; /* its entry is asked for now */
        stock();
        for (int i = 0; i < 64; i++)
            mem[0x700000 + i] = (uint8_t)(i * 7);
        ng_patch_prepare(&cfg, empty, psp, logf, NULL);
        ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
        EXPECT(ng_patch_xml_note(note, sizeof note) > 0 && !strcmp(note, "XML Patches: 1 of 1 applied."));
        cfg.xml_patches = 0; /* None and nothing in the folder: nothing to tell */
        stock();
        ng_patch_prepare(&cfg, empty, psp, logf, NULL);
        ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
        EXPECT(ng_patch_xml_note(note, sizeof note) == 0 && note[0] == 0);
        /* level 2, and nothing for the game in the folder nor in the PS Patch System's file (here: none) */
        cfg.xml_patches = 2;
        stock();
        snprintf(extra, sizeof extra, "%s/ng-no-psp.xml", dir);
        ng_patch_prepare(&cfg, empty, extra, logf, NULL);
        ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
        snprintf(text, sizeof text, "XML Patches is on, but neither %s nor the PS Patch System's file holds a patch for "
                                    "this game.", empty);
        EXPECT(ng_patch_xml_note(note, sizeof note) > 0 && !strcmp(note, text));

        /* the inputs: a file added, changed, taken away; settings.txt changed; another kind of file is no change */
        snprintf(sett, sizeof sett, "%s/ng-empty-settings.txt", dir);
        put_file(sett, "xml_patches=1\n");
        cfg.xml_patches = 1;
        ng_patch_prepare(&cfg, empty, psp, logf, sett);
        EXPECT(ng_patch_inputs_changed() == 0);
        snprintf(extra, sizeof extra, "%s/other.txt", empty);
        put_file(extra, "x");
        EXPECT(ng_patch_inputs_changed() == 0);
        snprintf(extra, sizeof extra, "%s/Late.XML", empty);
        put_file(extra, "<Patch><TitleID><ID>PPSA38500</ID></TitleID>" ENTRY("late", LINE("bytes", "0x100000", "11")) "</Patch>");
        EXPECT(ng_patch_inputs_changed() == 1);
        ng_patch_prepare(&cfg, empty, psp, logf, sett);
        EXPECT(ng_patch_inputs_changed() == 0 && xml_state("late", &w) == 2);
        put_file(extra, "<Patch><TitleID><ID>PPSA38500</ID></TitleID>" ENTRY("later", LINE("bytes", "0x100000", "1122")) "</Patch>");
        EXPECT(ng_patch_inputs_changed() == 1);
        ng_patch_prepare(&cfg, empty, psp, logf, sett);
        EXPECT(ng_patch_inputs_changed() == 0 && xml_state("later", &w) == 2 && xml_state("late", &w) == -1);
        /* one patch at None: "was"; the folder's one entry off by its own line: nothing to tell */
        cfg.xml_patches = 0;
        stock();
        ng_patch_prepare(&cfg, empty, psp, logf, NULL);
        ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
        snprintf(text, sizeof text, "XML Patches is None: the 1 patch in %s was not applied.", empty);
        EXPECT(ng_patch_xml_note(note, sizeof note) > 0 && !strcmp(note, text));
        const uint32_t id_later = xml_id("later");
        EXPECT(id_later != 0);
        snprintf(text, sizeof text, "xml_patches=1\nxml_%08x=0\n", id_later);
        put_file(sett, text);
        cfg.xml_patches = 1;
        stock();
        ng_patch_prepare(&cfg, empty, psp, logf, sett);
        ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
        EXPECT(xml_state("later", &w) == 1 && ng_patch_xml_note(note, sizeof note) == 0 && note[0] == 0);
        put_file(sett, "xml_patches=0\n");
        EXPECT(ng_patch_inputs_changed() == 1);
        ng_patch_prepare(&cfg, empty, psp, logf, sett);
        unlink(extra);
        EXPECT(ng_patch_inputs_changed() == 1);
        ng_patch_prepare(&cfg, empty, psp, logf, sett);
        EXPECT(ng_patch_inputs_changed() == 0 && xml_state("later", &w) == -1);

        /* a name of 64 characters or more (ps5-mvfg's limit) is not read, and patches.txt says so */
        char name[120];
        memset(name, 'n', 100);
        snprintf(name + 100, sizeof name - 100, ".xml");
        snprintf(extra, sizeof extra, "%s/%s", empty, name);
        put_file(extra, "<Patch><TitleID><ID>PPSA38500</ID></TitleID>" ENTRY("long", LINE("bytes", "0x100000", "11")) "</Patch>");
        ng_patch_prepare(&cfg, empty, psp, logf, sett);
        FILE *lf = fopen(logf, "r");
        const size_t got = lf ? fread(text, 1, sizeof text - 1, lf) : 0;
        if (lf)
            fclose(lf);
        text[got] = 0;
        EXPECT(xml_state("long", &w) == -1 && strstr(text, "not read: its name has 104 characters, 63 at most\n"));
        unlink(extra);
        snprintf(extra, sizeof extra, "%s/other.txt", empty);
        unlink(extra);
        snprintf(extra, sizeof extra, "%s/readme.txt", empty);
        unlink(extra);
        rmdir(empty);
        unlink(sett);
        cfg.xml_patches = 0; /* back to the start before this block, which the next one reads */
        stock();
        ng_patch_prepare(&cfg, ngdir, psp, logf, NULL);
        ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    }

    /* one entry on or off (ps5-mvfg's xml-<id>): settings.txt's xml_<id> lines, whatever xml_patches 1 or 2 says;
     * status.txt lists every entry with its id. xml_patches 0 stays none */
    {
        uint32_t id_good = 0, id_psp = 0;
        for (int k = 0, st; (st = ng_patch_xml_result(k, NULL, NULL)) >= 0; k++) {
            const char *nm;
            ng_patch_xml_result(k, &nm, NULL);
            char line[64];
            snprintf(line, sizeof line, "\"%s\" in", nm);
            ng_patch_status(status, sizeof status);
            const char *at = strstr(status, line);
            while (at && at > status && at[-1] != '\n')
                at--;
            uint32_t id = 0;
            if (at && sscanf(at, "xml_%8x=", &id) == 1) {
                if (!strcmp(nm, "good"))
                    id_good = id;
                if (!strcmp(nm, "psp padding"))
                    id_psp = id;
            }
        }
        EXPECT(id_good && id_psp && id_good != id_psp);
        char settings[700], text[256];
        snprintf(settings, sizeof settings, "%s/settings.txt", dir);
        /* level 1 with the PS Patch System's one entry on, and "good" off */
        snprintf(text, sizeof text, "xml_patches=1\nxml_%08x=1\nxml_%08x=0 # not this one\n", id_psp, id_good);
        put_file(settings, text);
        cfg.xml_patches = 1;
        stock();
        for (int i = 0; i < 64; i++)
            mem[0x700000 + i] = (uint8_t)(i * 7);
        ng_patch_prepare(&cfg, ngdir, psp, logf, settings);
        ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
        EXPECT(xml_state("psp padding", &w) == 3 && mem[0x8f69c00] == 0xc3);
        EXPECT(xml_state("good", &w) == 1 && mem[0x100000] == 0);
        EXPECT(xml_state("no change", &w) == 4); /* no line of its own: by xml_patches */
        ng_patch_status(status, sizeof status);
        snprintf(text, sizeof text, "xml_%08x=applied (set in settings.txt); \"psp padding\" in xml_prospero/PPSA38500.xml", id_psp);
        EXPECT(strstr(status, text) != NULL);
        snprintf(text, sizeof text, "xml_%08x=off (set in settings.txt); \"good\" in patches/01.xml", id_good);
        EXPECT(strstr(status, text) != NULL);
        EXPECT(strstr(status, "=already in place (by xml_patches); \"no change\" in patches/01.xml") != NULL);
        EXPECT(strstr(status, "=not usable: made for version 01.001.000, not 01.002.001 (by xml_patches); \"old\"") != NULL);
        EXPECT(strstr(status, "=refused: line 1 (0xa7eb6c0) would change NG's flip hook (by xml_patches)") != NULL);
        {
            FILE *lf = fopen(logf, "r");
            static char log[32768];
            const size_t ln = lf ? fread(log, 1, sizeof log - 1, lf) : 0;
            if (lf)
                fclose(lf);
            log[ln] = 0;
            snprintf(text, sizeof text, "  xml_%08x \"good\": off (its line in settings.txt)", id_good);
            EXPECT(strstr(log, text) != NULL);
        }
        /* level 2 with the PS Patch System's entry off */
        snprintf(text, sizeof text, "xml_%08x=0\n", id_psp);
        put_file(settings, text);
        cfg.xml_patches = 2;
        stock();
        for (int i = 0; i < 64; i++)
            mem[0x700000 + i] = (uint8_t)(i * 7);
        ng_patch_prepare(&cfg, ngdir, psp, logf, settings);
        ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
        EXPECT(xml_state("psp padding", &w) == 1 && mem[0x8f69c00] == 0 && xml_state("good", &w) == 3);
        /* none at all with xml_patches 0, whatever a line says */
        snprintf(text, sizeof text, "xml_%08x=1\n", id_good);
        put_file(settings, text);
        cfg.xml_patches = 0;
        stock();
        ng_patch_prepare(&cfg, ngdir, psp, logf, settings);
        ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
        EXPECT(xml_state("good", &w) == 1 && mem[0x100000] == 0);
        unlink(settings);
    }

    /* not this version's code: every entry refused */
    cfg.xml_patches = 1;
    stock();
    ng_patch_prepare(&cfg, ngdir, psp, logf, NULL);
    ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    EXPECT(xml_state("good", &w) == 5 && strstr(w, "not 01.002.001's") && mem[0x100000] == 0);
    /* an XML line on NG's launch blob */
    snprintf(path, sizeof path, "%s/04.xml", ngdir);
    put_file(path, "<Patch>" ENTRY("on the blob", LINE("bytes", "0x09369400", "90")) "</Patch>");
    stock();
    for (int i = 0; i < 64; i++)
        mem[0x700000 + i] = (uint8_t)(i * 7);
    ng_patch_prepare(&cfg, ngdir, psp, logf, NULL);
    ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    EXPECT(xml_state("on the blob", &w) == 5 && strstr(w, "launch blob"));
    unlink(path);

    /* the code padding: NG's stub keeps clear of what patches write there, while there is room */
    {
        const struct ng_game *g = &ng_game_gta6;
        static uint8_t pad[0x8f6c000 - 0x8f69300];
        cfg.xml_patches = 1;
        ng_patch_prepare(&cfg, ngdir, psp, logf, NULL);
        memset(pad, 0, sizeof pad);
        ng_patch_mark_pad(g, pad, 1164);
        EXPECT(pad[0x8f6bf40 - g->pad_lo] != 0);  /* the FPS counter's routine */
        EXPECT(pad[0x8f69c00 - g->pad_lo] != 0);  /* the PS Patch System's entry */
        const uint32_t at = ng_place(g, pad, 1164);
        EXPECT(at == 0x8f69300); /* as without patches: the stretch NG needs stays free */
        /* the probe's blobs after the launch blob still fit before 0x8f6a000 when nothing else is there */
        memset(pad, 0, sizeof pad);
        memset(pad, 0x90, 1164);
        unlink(psp);
        ng_patch_prepare(&cfg, ngdir, NULL, logf, NULL);
        ng_patch_mark_pad(g, pad, 1996);
        const uint32_t probe = ng_place(g, pad, 1996);
        EXPECT(probe && probe + 1996 <= 0x8f6a000);
        /* every piece of NG at the largest size the Makefile lets it have (the launch blob, the flip stub, the
         * upscaler's piece with Anti-Lag's blob, the game tab's code) finds a place beside the built-in patches */
        memset(pad, 0, sizeof pad);
        ng_patch_mark_pad(g, pad, 0x800);
        static const uint32_t pieces[] = { 0x600, 0x800, 0x480, 0x500 };
        for (unsigned k = 0; k < sizeof pieces / sizeof pieces[0]; k++) {
            const uint32_t piece = ng_place(g, pad, pieces[k]);
            EXPECT(piece != 0);
            if (piece)
                memset(pad + (piece - g->pad_lo), 0xcc, pieces[k]);
        }
        /* a PS Patch System entry over NG's usual stretch: the launch blob goes behind it */
        snprintf(big, sizeof big, "%s<Metadata Name=\"wide\">%s", head, "<Line Type=\"bytes\" Address=\"0x09369400\" Value=\"");
        for (int k = 0; k < 0x800; k++)
            strcat(big, "90");
        strcat(big, "\"/>");
        put_file(psp, big);
        FILE *pf = fopen(psp, "a");
        if (pf) {
            fputs("</Metadata></Patch>\n", pf);
            fclose(pf);
        }
        ng_patch_prepare(&cfg, ngdir, psp, logf, NULL);
        memset(pad, 0, sizeof pad);
        ng_patch_mark_pad(g, pad, 1164);
        EXPECT(ng_place(g, pad, 1164) == 0x8f69c40 && pad[0x8f69500 - g->pad_lo] != 0);
        /* and over the rest of the padding too: no room clear of it, so it gives way (built-in places still kept) */
        pf = fopen(psp, "w");
        if (pf) {
            fputs(big, pf);
            fputs("<Line Type=\"bytes\" Address=\"0x09369c00\" Value=\"", pf);
            for (int k = 0; k < 0x2300; k++)
                fputs("90", pf);
            fputs("\"/></Metadata></Patch>\n", pf);
            fclose(pf);
        }
        ng_patch_prepare(&cfg, ngdir, psp, logf, NULL);
        memset(pad, 0, sizeof pad);
        ng_patch_mark_pad(g, pad, 1164);
        EXPECT(ng_place(g, pad, 1164) == 0x8f69300 && pad[0x8f69500 - g->pad_lo] == 0 && pad[0x8f6bf40 - g->pad_lo] != 0);
        unlink(psp);
    }

    /* a later entry over the lines of one already in place (all of it, or one line of an applied one): refused, as
     * over one NG wrote. Before, only the lines NG wrote were kept, and the later entry went over the others */
    snprintf(path, sizeof path, "%s/05.xml", ngdir);
    snprintf(big, sizeof big, "%s%s%s%s%s</Patch>\n", head, ENTRY("stock bytes", LINE("bytes", "0x00500c00", "0000")),
             ENTRY("half", LINE("bytes", "0x00500d00", "0000") LINE("bytes", "0x00500d10", "77")),
             ENTRY("over stock", LINE("bytes", "0x00500c01", "ab")), ENTRY("over half", LINE("bytes", "0x00500d01", "99")));
    put_file(path, big);
    cfg.xml_patches = 1;
    stock();
    for (int i = 0; i < 64; i++)
        mem[0x700000 + i] = (uint8_t)(i * 7);
    ng_patch_prepare(&cfg, ngdir, NULL, logf, NULL);
    ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    EXPECT(xml_state("stock bytes", &w) == 4);
    EXPECT(xml_state("half", &w) == 3 && mem[0x100d10] == 0x77);
    EXPECT(xml_state("over stock", &w) == 5 && strstr(w, "overlaps your \"stock bytes\"") && mem[0x100c01] == 0);
    EXPECT(xml_state("over half", &w) == 5 && strstr(w, "overlaps your \"half\"") && mem[0x100d01] == 0);
    unlink(path);

    /* an entry of the PS Patch System's file copied into patches/: the folder's, so xml_patches 1 applies it */
    snprintf(big, sizeof big, "%s%s</Patch>\n", head, ENTRY("psp padding", LINE("bytes", "0x09369c00", "c3c3c3c3")));
    put_file(psp, big);
    snprintf(path, sizeof path, "%s/06.xml", ngdir);
    put_file(path, big);
    stock();
    for (int i = 0; i < 64; i++)
        mem[0x700000 + i] = (uint8_t)(i * 7);
    ng_patch_prepare(&cfg, ngdir, psp, logf, NULL);
    ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    EXPECT(xml_state("psp padding", &w) == 3 && mem[0x8f69c00] == 0xc3);
    ng_patch_status(status, sizeof status);
    EXPECT(strstr(status, "\"psp padding\" in patches/06.xml") != NULL);
    unlink(path);
    /* only in the PS Patch System's file: still off at level 1 */
    stock();
    for (int i = 0; i < 64; i++)
        mem[0x700000 + i] = (uint8_t)(i * 7);
    ng_patch_prepare(&cfg, ngdir, psp, logf, NULL);
    ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    EXPECT(xml_state("psp padding", &w) == 1 && mem[0x8f69c00] == 0);
    unlink(psp);
    set.print = ng_patch_set_gta6.print, set.print_sum = ng_patch_set_gta6.print_sum, set.print_count = ng_patch_set_gta6.print_count;
}

/* NG's pieces in the code padding planned together at the launch stop (ng_patch_plan_pad). The sizes are those of
 * beta1's tester builds (loader/inject.c): the launch blob, the flip stub, the upscaler's piece with Anti-Lag's blob
 * (612 rounded to 640, 144, 80 after the next 64) and the menu's code (719 in 207b5bf, 841 later) */
/* the version's check on the stand-in (it has not the game's code): one piece of it with its sum */
static struct ng_patch_keep print_piece[1] = { { 0x700000, 64, "a test piece" } };
static uint64_t print_sum[1];
static void test_print(void)
{
    for (int i = 0; i < 64; i++)
        mem[0x700000 + i] = (uint8_t)(i * 7);
    uint64_t h = 0xcbf29ce484222325ull;
    for (int i = 0; i < 64; i++)
        h = (h ^ mem[0x700000 + i]) * 0x100000001b3ull;
    print_sum[0] = h;
    set.print = print_piece, set.print_sum = print_sum, set.print_count = 1;
}

static void real_print(void)
{
    set.print = ng_patch_set_gta6.print, set.print_sum = ng_patch_set_gta6.print_sum, set.print_count = ng_patch_set_gta6.print_count;
}

static int plan_has(const char *text)
{
    ng_patch_status(status, sizeof status);
    return strstr(status, text) != NULL;
}

static void pad_plan(void)
{
    const struct ng_game *g = &ng_game_gta6;
    static uint8_t pad[0x8f6c000 - 0x8f69300];
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
#define PIECES(menu) \
    { { "launch blob", 1500, 0 }, { "flip stub", 1912, 0 }, { "upscaler piece", 912, 0 }, { "menu code", (menu), 0 } }

    /* a clean padding: today's order fits at the strictest level, each piece where it went one at a time before */
    ng_patch_prepare(&cfg, NULL, NULL, logf, NULL);
    memset(pad, 0, sizeof pad);
    {
        struct ng_place_piece p[4] = PIECES(841);
        EXPECT(ng_patch_plan_pad(g, pad, p, 4) == 3);
        EXPECT(p[0].at == 0x8f69300 && p[1].at == 0x8f69900 && p[2].at == 0x8f6a640 && p[3].at == 0x8f6ac00);
        EXPECT(plan_has("padding=in use nothing; free ") && plan_has("NG's pieces planned together: launch blob at "
                                                                     "0x8f69300 (1500 bytes), flip stub at 0x8f69900"));
        EXPECT(!plan_has("the largest first"));
    }

    /* beta1 report 1 (a PS5 Pro on 10.01): foreign code in the low stretch (0x8f692e0..0x8f69fe7: the newer VI-Patch
     * file's first person, no clothing and character swap places). One at a time, the launch blob took 0x8f6ac00 and the
     * flip stub found no 1976 bytes: "no free place of 1912 bytes" */
    static const uint32_t ends[] = { 0x8f69fe7, 0x8f6a1c0 };
    for (unsigned e = 0; e < 2; e++)
        for (uint32_t menu = 719; menu <= 841; menu += 122) {
            memset(pad, 0, sizeof pad);
            memset(pad, 0x77, ends[e] - g->pad_lo);
            {
                uint8_t one[sizeof pad];
                memcpy(one, pad, sizeof one);
                ng_patch_mark_pad(g, one, 1500);
                const uint32_t blob = ng_place(g, one, 1500);
                memcpy(one, pad, sizeof one);
                memset(one + (blob - g->pad_lo), 0xcc, 1500);
                ng_patch_mark_pad(g, one, 1912);
                EXPECT(blob == 0x8f6ac00 && ng_place(g, one, 1912) == 0); /* the old way: the tester's status */
            }
            struct ng_place_piece p[4] = PIECES(menu);
            const int level = ng_patch_plan_pad(g, pad, p, 4);
            /* together they fit, in the order they had (the stub after the launch blob in 0x8f6ac00's stretch): over
             * the places of VI-Patch's settings tab, which are empty here, so the known pieces only where they are */
            EXPECT(level == 3);
            EXPECT(p[0].at == 0x8f6ac00 && p[1].at == 0x8f6b200 && p[2].at == 0x8f6a640 && p[3].at == 0x8f6b9c0);
            for (unsigned a = 0; a < 4; a++) /* no two pieces closer than the margin */
                for (unsigned b = a + 1; b < 4; b++)
                    EXPECT(p[a].at + p[a].bytes + NG_PLACE_MARGIN <= p[b].at || p[b].at + p[b].bytes + NG_PLACE_MARGIN <= p[a].at);
            EXPECT(plan_has("padding=in use 0x8f69300..") && plan_has("not a known piece: another tool's, or a modified game") &&
                   plan_has("NG's pieces planned together: launch blob at 0x8f6ac00 (1500 bytes), flip stub at 0x8f6b200 "
                            "(1912 bytes)") &&
                   plan_has("and of the known VI-Patch places only where they are there"));
        }
    /* two holes, the larger one lower: one at a time the launch blob takes the lower and the stub finds no room; the
     * largest first, both fit */
    memset(pad, 0x77, sizeof pad);
    memset(pad + (0x8f69800 - g->pad_lo), 0, 0x800);
    memset(pad + (0x8f6b000 - g->pad_lo), 0, 0x680);
    {
        struct ng_place_piece p[4] = { { "launch blob", 1500, 0 }, { "flip stub", 1912, 0 }, { "upscaler piece", 0, 0 },
                                       { "menu code", 0, 0 } };
        EXPECT(ng_patch_plan_pad(g, pad, p, 4) == 3 && p[1].at == 0x8f69840 && p[0].at == 0x8f6b040);
        EXPECT(plan_has("NG's pieces planned together, the largest first: launch blob at 0x8f6b040"));
    }
    /* ... with VI-Patch's settings tab there (a byte in its caves 0x8f6b880..0x8f6b992): no piece goes over them; the
     * four fit only with the built-in patches' places left to their checks (level 0) */
    memset(pad, 0, sizeof pad);
    memset(pad, 0x77, 0x8f69fe7 - g->pad_lo);
    memset(pad + (0x8f6b8d0 - g->pad_lo), 0x55, 8);
    {
        struct ng_place_piece p[4] = PIECES(841);
        EXPECT(ng_patch_plan_pad(g, pad, p, 4) == 0);
        for (unsigned a = 0; a < 4; a++)
            EXPECT(p[a].at && (p[a].at + p[a].bytes <= 0x8f6b880 || p[a].at >= 0x8f6b992));
        EXPECT(plan_has("a known VI-Patch place") && plan_has("clear of nothing: no room clear of the patches' places"));
    }
    /* a padding with room for none of it together (a 2 KiB hole): no plan with the menu, without it, nor with the
     * upscaler's piece alone (the launch then writes nothing: frame generation off, the game as it ships); the message
     * names the pieces and the largest free stretch, and padding= what is in the way */
    memset(pad, 0x77, sizeof pad);
    memset(pad + (0x8f6b000 - g->pad_lo), 0, 0x800);
    {
        struct ng_place_piece p[4] = PIECES(841);
        EXPECT(ng_patch_plan_pad(g, pad, p, 4) < 0 && p[0].at == 0 && p[1].at == 0);
        p[3].bytes = 0;
        EXPECT(ng_patch_plan_pad(g, pad, p, 4) < 0);
        p[2].bytes = 656; /* the upscaler's piece without Anti-Lag's blob */
        EXPECT(ng_patch_plan_pad(g, pad, p, 4) < 0);
        EXPECT(strstr(ng_patch_pad_room(), "no room in the game's code padding for NG's pieces (4068 bytes; largest free "
                                           "stretch 1952; padding= names what is in it)") != NULL);
        EXPECT(plan_has("padding=in use 0x8f69300..0x8f6b000 (") && plan_has("NG's pieces do not fit together: launch blob "
                                                                            "1500, flip stub 1912, upscaler piece 656 bytes"));
        EXPECT(strlen(ng_patch_pad_room()) + strlen(": the game runs as it ships") < 160);
    }

    /* the planned places are kept clear of the player's XML entries: one on the flip stub's place is refused, as one on
     * the launch blob is */
    {
        char path[700], big[1024];
        snprintf(path, sizeof path, "%s/07.xml", ngdir);
        snprintf(big, sizeof big, "%s%s%s</Patch>\n", head, ENTRY("on the stub", LINE("bytes", "0x0936b240", "90")),
                 ENTRY("low cave", LINE("bytes", "0x09369400", "c3c3c3c3")));
        put_file(path, big);
        cfg.xml_patches = 1;
        stock();
        test_print();
        ng_patch_prepare(&cfg, ngdir, NULL, logf, NULL);
        const struct ng_place_piece p[4] = { { "launch blob", 1500, 0x8f6ac00 }, { "flip stub", 1912, 0x8f6b200 },
                                             { "upscaler piece", 912, 0x8f6a640 }, { "menu code", 841, 0x8f6b9c0 } };
        ng_patch_keep_pad(p, 4);
        ng_patch_launch(g, &io, PRO, 0, p[0].at, p[0].bytes);
        const char *w = "";
        EXPECT(xml_state("on the stub", &w) == 5 && strstr(w, "the place planned for NG's flip stub") && mem[0x8f6b240] == 0);
        /* NG's own XML writes in the padding are counted: the probe's message names them, not "other mods" */
        EXPECT(xml_state("low cave", &w) == 3 && mem[0x8f69400] == 0xc3 && ng_patch_pad_xml(g) == 4);
        /* the probe's no-room why: a planned place no longer free was another tool's (an XML line never goes there),
         * even with XML bytes in the padding; else those bytes are named */
        char in_way[96];
        ng_patch_room_why(g, 1, in_way, sizeof in_way);
        EXPECT(strstr(in_way, "another tool wrote over the place NG planned") && !strstr(in_way, "XML"));
        ng_patch_room_why(g, 0, in_way, sizeof in_way);
        EXPECT(!strcmp(in_way, "your XML patches NG applied at this start hold 4 bytes of it"));
        unlink(path);
        cfg.xml_patches = 0;
        real_print();
    }

    /* the order of the levels: every known place of other mods kept clear at each mark level before any is kept only
     * where it is there. A hole at 0x8f6b000 with a player's XML entry at 0x8f6b400: the stub fits clear of the known
     * places once the XML entry is left to NG's own refusal (level 1), not over VI-Patch's empty tab caves */
    {
        char path[700], big[512];
        snprintf(path, sizeof path, "%s/08.xml", ngdir);
        snprintf(big, sizeof big, "%s%s</Patch>\n", head, ENTRY("in the hole", LINE("bytes", "0x0936b400", "c3")));
        put_file(path, big);
        cfg.xml_patches = 1;
        ng_patch_prepare(&cfg, ngdir, NULL, logf, NULL);
        memset(pad, 0x77, sizeof pad);
        memset(pad + (0x8f6b000 - g->pad_lo), 0, 0x1000);
        struct ng_place_piece p[4] = { { "launch blob", 0, 0 }, { "flip stub", 1912, 0 }, { "upscaler piece", 0, 0 },
                                       { "menu code", 0, 0 } };
        EXPECT(ng_patch_plan_pad(g, pad, p, 4) == 1 && p[1].at == 0x8f6b040);
        EXPECT(plan_has("; clear of the built-in patches\n"));
        unlink(path);
        cfg.xml_patches = 0;
        ng_patch_prepare(&cfg, NULL, NULL, logf, NULL);
    }

    /* the launch's plan with its fallbacks (ng_patch_plan_launch): holes for the stub (0x8f69800), the launch blob
     * (0x8f6a600) and the upscaler's piece (0x8f6b000), none left for the menu's code */
    {
        char why[200];
        const struct ng_place_piece all[4] = PIECES(841);
        struct ng_place_piece p[4];
        /* a clean padding: all four, nothing left out */
        memset(pad, 0, sizeof pad);
        memcpy(p, all, sizeof p);
        EXPECT(ng_patch_plan_launch(g, pad, p, 656, why, sizeof why) == 3 && p[3].bytes == 841 && p[2].bytes == 912 &&
               !why[0] && ng_patch_keep_bytes() == 1500 + 1912 + 912 + 841);
        /* the menu's code left out, the rest as asked (Anti-Lag's blob out would not make room for it: it stays) */
        memset(pad, 0x77, sizeof pad);
        memset(pad + (0x8f69800 - g->pad_lo), 0, 0x800);
        memset(pad + (0x8f6a600 - g->pad_lo), 0, 0x800);
        memset(pad + (0x8f6b000 - g->pad_lo), 0, 0x400);
        memcpy(p, all, sizeof p);
        EXPECT(ng_patch_plan_launch(g, pad, p, 656, why, sizeof why) >= 0 && p[3].bytes == 0 && p[2].bytes == 912 &&
               p[0].at && p[1].at && p[2].at && strstr(why, "no room for its 841 bytes of code") &&
               ng_patch_keep_bytes() == 1500 + 1912 + 912);
        /* then Anti-Lag's blob: the upscaler's piece alone */
        memset(pad + (0x8f6b000 - g->pad_lo), 0x77, 0x400);
        memset(pad + (0x8f6b000 - g->pad_lo), 0, 0x300);
        memcpy(p, all, sizeof p);
        EXPECT(ng_patch_plan_launch(g, pad, p, 656, why, sizeof why) >= 0 && p[3].bytes == 0 && p[2].bytes == 656 &&
               p[2].at == 0x8f6b040 && ng_patch_keep_bytes() == 1500 + 1912 + 656);
        /* the padding as the probe finds it later: NG's planned places named as NG's */
        memcpy(pad + (p[1].at - g->pad_lo), "\xcc\xcc\xcc\xcc", 4);
        EXPECT(strstr(ng_patch_pad_probe(g, pad), "the place planned for NG's flip stub") != NULL &&
               plan_has("padding_at_probe=in use "));
        /* no room even so: -1, nothing kept (the launch writes nothing: frame generation off, the game as it ships) */
        memset(pad, 0x77, sizeof pad);
        memset(pad + (0x8f6b000 - g->pad_lo), 0, 0x800);
        memcpy(p, all, sizeof p);
        EXPECT(ng_patch_keep_bytes() != 0);
        EXPECT(ng_patch_plan_launch(g, pad, p, 656, why, sizeof why) == -1 && ng_patch_keep_bytes() == 0 &&
               p[3].bytes == 0 && p[2].bytes == 656 && !p[0].at && !p[1].at);
        EXPECT(strstr(ng_patch_pad_room(), "no room in the game's code padding for NG's pieces (4068 bytes") != NULL);
    }

    /* Anti-Lag's blob goes before the menu's code where that keeps the menu at the level the menu's code out reaches
     * (3 here, three holes clear of the built-in patches' places): one hole has room for the menu's code beside the
     * upscaler's piece alone, not beside the piece with the blob. Where the blob's room would not keep the menu (above),
     * the blob stays */
    {
        char why[200];
        const struct ng_place_piece all[4] = PIECES(841);
        struct ng_place_piece p[4];
        memset(pad, 0x77, sizeof pad);
        memset(pad + (0x8f69800 - g->pad_lo), 0, 0x800);
        memset(pad + (0x8f6b000 - g->pad_lo), 0, 0x700);
        memset(pad + (0x8f6b780 - g->pad_lo), 0, 0x680);
        memcpy(p, all, sizeof p);
        EXPECT(ng_patch_plan_launch(g, pad, p, 656, why, sizeof why) == 3 && p[3].bytes == 841 && p[3].at &&
               p[2].bytes == 656 && !why[0] && ng_patch_keep_bytes() == 1500 + 1912 + 656 + 841);
        /* not yet with the blob too */
        memcpy(p, all, sizeof p);
        EXPECT(ng_patch_plan_pad(g, pad, p, 4) < 0);
    }

    /* The places planned at levels 1 to 3 are clear of every built-in patch's place: with the patches that have a line
     * in the padding turned on, the launch's patches and the padding's bytes come out as with no place planned (a clean
     * padding, and beta1 report 1's two layouts) */
    {
        struct ng_cfg on = cfg;
        on.vi_dismember = 1, on.vi_no_criminal_profile = 1, on.weather = 2;
        static const uint32_t used_to[] = { 0, 0x8f69fe7, 0x8f6a1c0 };
        static uint8_t kept[sizeof pad];
        for (unsigned e = 0; e < 6; e++) { /* No Bloom and FOV 110, then the game's FPS counter and Ultrawide 21:9 (each
                                            * pair shares a place) */
            char why[200], names[160];
            struct ng_place_piece p[4] = PIECES(841);
            on.vi_no_bloom = e < 3, on.fov = e < 3 ? 110 : 0, on.game_fps = e >= 3, on.vi_ultrawide = e >= 3;
            memset(pad, 0, sizeof pad);
            if (used_to[e % 3])
                memset(pad, 0x77, used_to[e % 3] - g->pad_lo);
            ng_patch_prepare(&on, NULL, NULL, logf, NULL);
            EXPECT(ng_patch_plan_launch(g, pad, p, 656, why, sizeof why) == 3 &&
                   ng_patch_keep_bytes() == 1500 + 1912 + 912 + 841);
            stock();
            ng_patch_launch(g, &io, PRO, 0, p[0].at, p[0].bytes);
            EXPECT(result(e < 3 ? "vi-no-bloom" : "fpscounter") == 1 && result(e < 3 ? "fov-110" : "vi-ultrawide-21-9") == 1 &&
                   result("vi-dismemberment-25") == 1 && result("vi-no-criminal-profile") == 1 &&
                   result("weather-story") == 1);
            EXPECT(ng_patch_planned_out(names, sizeof names) == 0 && !names[0]);
            int res[NG_PATCH_MAX];
            for (int i = 0; i < NG_PATCH_MAX; i++)
                res[i] = ng_patch_result(i, NULL);
            memcpy(kept, mem + g->pad_lo, sizeof kept);
            ng_patch_keep_pad(p, 0); /* no place planned */
            stock();
            ng_patch_launch(g, &io, PRO, 0, p[0].at, p[0].bytes);
            for (int i = 0; i < NG_PATCH_MAX; i++)
                EXPECT(ng_patch_result(i, NULL) == res[i]);
            EXPECT(!memcmp(kept, mem + g->pad_lo, sizeof kept));
        }
    }

    /* Other tools crowd the padding (a run up to 0x8f69fe7, another at 0x8f6b8d0..0x8f6bbc0): NG's four pieces fit only
     * over the built-in patches' places (level 0), the menu's code at 0x8f6bc00 over No Bloom's line at 0x8f6bf00 and
     * the launch blob over No criminal profile's at 0x8f6aba0. Both, turned on by their rows, stay out at this start,
     * said in patches.txt and status.txt and named for the notification; the menu's code then finds the game's bytes
     * at its place. No Vignette (not in the padding) and Ultrawide (in it, clear of NG's places) go in */
    {
        char mwhy[200], names[160];
        struct ng_place_piece p[4] = PIECES(841);
        struct ng_cfg on = cfg;
        on.vi_no_bloom = 1, on.vi_no_criminal_profile = 1, on.vi_ultrawide = 1;
        memset(pad, 0, sizeof pad);
        memset(pad, 0x77, 0x8f69fe7 - g->pad_lo);
        memset(pad + (0x8f6b8d0 - g->pad_lo), 0x55, 0x8f6bbc0 - 0x8f6b8d0);
        ng_patch_prepare(&on, NULL, NULL, logf, NULL);
        EXPECT(ng_patch_plan_launch(g, pad, p, 656, mwhy, sizeof mwhy) == 0 && p[3].at == 0x8f6bc00 &&
               p[3].bytes == 841 && p[0].at == 0x8f6a640 && !mwhy[0]);
        stock();
        ng_patch_launch(g, &io, PRO, 0, p[0].at, p[0].bytes);
        EXPECT(result("vi-no-bloom") == 3 && holds("vi-no-bloom", 0) &&
               !strcmp(why("vi-no-bloom"), "its line at 0x8f6bf00 is in the place planned for NG's menu code (no other "
                                           "room in the code padding)"));
        EXPECT(result("vi-no-criminal-profile") == 3 && holds("vi-no-criminal-profile", 0) &&
               strstr(why("vi-no-criminal-profile"), "the place planned for NG's launch blob"));
        EXPECT(status_has("patch_vi-no-bloom=refused: its line at 0x8f6bf00 is in the place planned for NG's menu "
                          "code"));
        EXPECT(ng_patch_planned_out(names, sizeof names) == 2 && !strcmp(names, "No Bloom, No criminal profile"));
        EXPECT(result("vi-no-vignette") == 1 && result("vi-ultrawide-21-9") == 1 && holds("vi-ultrawide-21-9", 1));
        static uint8_t zero[841], code[841];
        memset(code, 0xc3, sizeof code);
        const struct ng_patch_line line = { 0x8f6bc00, 841, zero, code };
        const struct ng_patch_def menu = { "game_menu", "the menu's code", "a test", 0, 1, 1, &line };
        EXPECT(ng_patch_apply_def(&io, &menu, mwhy, sizeof mwhy) == 1);
        ng_patch_prepare(&cfg, NULL, NULL, logf, NULL);
    }

    /* Anti-Lag's blob does not go for a lower level than the menu's code out reaches: here the four pieces fit with the
     * blob out only over the built-in patches' places (level 0), the three with the blob at level 3 (holes at
     * 0x8f69800 and 0x8f6b000, 0x800 bytes each, and 0x700 at 0x8f6b900). The menu's code goes, as before B */
    {
        char why[200];
        struct ng_place_piece p[4] = PIECES(841), q[4] = PIECES(841);
        memset(pad, 0x77, sizeof pad);
        memset(pad + (0x8f69800 - g->pad_lo), 0, 0x800);
        memset(pad + (0x8f6b000 - g->pad_lo), 0, 0x800);
        memset(pad + (0x8f6b900 - g->pad_lo), 0, 0x700);
        q[2].bytes = 656;
        EXPECT(ng_patch_plan_pad(g, pad, q, 4) == 0 && q[3].at); /* the blob out: the menu's code fits at level 0 */
        q[2].bytes = 912, q[3].bytes = 0, q[3].at = 0;
        EXPECT(ng_patch_plan_pad(g, pad, q, 4) == 3);
        EXPECT(ng_patch_plan_launch(g, pad, p, 656, why, sizeof why) == 3 && p[3].bytes == 0 && p[2].bytes == 912 &&
               p[0].at == q[0].at && p[1].at == q[1].at && p[2].at == q[2].at && strstr(why, "no room for its 841 bytes"));
        /* the same where the three with the blob do not fit at all: the level the menu's code and the blob out reach
         * (3) decides. The fourth hole, over No Bloom's line, has room for the menu's code only at level 0 */
        const struct ng_place_piece all[4] = PIECES(841);
        memset(pad, 0x77, sizeof pad);
        memset(pad + (0x8f69800 - g->pad_lo), 0, 0x800);
        memset(pad + (0x8f6b000 - g->pad_lo), 0, 0x640);
        memset(pad + (0x8f6b780 - g->pad_lo), 0, 0x300);
        memset(pad + (0x8f6bc40 - g->pad_lo), 0, 0x8f6c000 - 0x8f6bc40);
        memcpy(q, all, sizeof q);
        q[2].bytes = 656;
        EXPECT(ng_patch_plan_pad(g, pad, q, 4) == 0 && q[3].at == 0x8f6bc80);
        memcpy(q, all, sizeof q);
        q[3].bytes = 0;
        EXPECT(ng_patch_plan_pad(g, pad, q, 4) < 0);
        q[2].bytes = 656;
        EXPECT(ng_patch_plan_pad(g, pad, q, 4) == 3);
        memcpy(p, all, sizeof p);
        EXPECT(ng_patch_plan_launch(g, pad, p, 656, why, sizeof why) == 3 && p[3].bytes == 0 && p[2].bytes == 656 &&
               p[2].at == q[2].at && strstr(why, "no room for its 841 bytes"));
        ng_patch_prepare(&cfg, NULL, NULL, logf, NULL);
    }
#undef PIECES
}

/* the close fix at a start NG leaves alone (common/ng_patch.h alone): read only, then written by its own check */
static void alone_patch(void)
{
    const struct ng_patch_def *d = def_of(idx("closefix"));
    char why[160] = "";
    stock();
    EXPECT(ng_patch_state_alone(&ng_game_gta6, &io, why, sizeof why) == 0 && holds("closefix", 0));
    EXPECT(ng_patch_apply_alone(&ng_game_gta6, &io, why, sizeof why) == 1 && holds("closefix", 1));
    EXPECT(ng_patch_state_alone(&ng_game_gta6, &io, why, sizeof why) == 2);
    EXPECT(ng_patch_apply_alone(&ng_game_gta6, &io, why, sizeof why) == 2);
    mem[d->line[0].at] = (uint8_t)(d->line[0].was[0] ^ d->line[0].now[0] ^ 0x5a); /* neither byte */
    const unsigned w = writes;
    EXPECT(ng_patch_state_alone(&ng_game_gta6, &io, why, sizeof why) == 3 && strstr(why, "neither the game's byte"));
    EXPECT(ng_patch_apply_alone(&ng_game_gta6, &io, why, sizeof why) == 3 && writes == w);
    stock();
}

/* the watch's own reader (loader/inject.c ng_inject_watch_rd: its own counts, no black box line) */
static unsigned watch_reads;
static int watch_rd(pid_t pid, uint64_t at, void *buf, size_t n)
{
    watch_reads++;
    return rd(pid, at, buf, n);
}

/* the read-only weather line (common/ng_patch.h watch): the game's weather words, the season through two pointers,
 * the Story fix's state; not read on another version's code, the last reading kept when the game has ended */
static void weather_watch(void)
{
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
    cfg.weather = 2;
    stock();
    test_print();
    launch(&cfg, PRO, 0);
    EXPECT(result("weather-story") == 1);
    const int32_t minus1 = -1, prev = 12, next = 31;
    memcpy(mem + 0xd796d68, &minus1, 4);
    memcpy(mem + 0xd796d4c, &minus1, 4);
    memcpy(mem + 0xd796d10, &prev, 4);
    memcpy(mem + 0xd796d14, &next, 4);
    /* the season: sets at 0x9000000 (in the stand-in's image), set 1 of 3, step 2 of 4 at 0x9100000 */
    const uint64_t sets = GAME_BASE + 0x9000000, steps = GAME_BASE + 0x9100000;
    const uint32_t set_i = 1, step = 2, season = 0xd74c17e3;
    const uint16_t set_n = 3, step_n = 4;
    memcpy(mem + 0xd7970b8, &sets, 8);
    memcpy(mem + 0xd7970c0, &set_n, 2);
    memcpy(mem + 0xd7970c8, &set_i, 4);
    memcpy(mem + 0xd7970cc, &step, 4);
    memcpy(mem + 0x9000000 + 24 + 8, &steps, 8);
    memcpy(mem + 0x9000000 + 24 + 0x10, &step_n, 2);
    memcpy(mem + 0x9100000 + 80, &season, 4);
    static const uint8_t fix[8] = { 0xe3, 0x20, 0x00, 0x02, 0xe3, 0x17, 0x4c, 0xd7 };
    memcpy(mem + 0xe7c7f00, fix, 8);
    watch_reads = 0;
    ng_patch_watch(60000, 0, watch_rd); /* the reads through the reader given, the version check's too */
    EXPECT(watch_reads >= 4);
    EXPECT(status_has("weather=setting 2 (weather-story applied); forced type -1 flag 0 hold -1 (the game's own schedule); "
                      "types 12 -> 31; season d74c17e3 (set 1 of 3, step 2 of 4); Story fix key e3 tries 1 hold 512 last "
                      "season d74c17e3"));
    /* a weather forced (a mission): said so */
    const int32_t rain = 4;
    memcpy(mem + 0xd796d4c, &rain, 4);
    ng_patch_watch(120000, 0, NULL);
    EXPECT(status_has("forced type 4 flag 0 hold -1 (a weather is forced: the Story fix steps aside)"));
    /* the step out of its set's range: no read past it */
    const uint32_t far = 9;
    memcpy(mem + 0xd7970cc, &far, 4);
    ng_patch_watch(130000, 0, NULL);
    EXPECT(status_has("season not read (no step)"));
    /* the game ended: the last reading stays, with its age */
    ng_patch_watch(190000, 1, NULL);
    EXPECT(status_has("season not read (no step); Story fix key e3 tries 1 hold 512 last season d74c17e3 (read 60 s before "
                      "the game ended)"));
    /* another version's code: nothing is read, the line says why */
    print_sum[0] ^= 1;
    cfg.weather = 0;
    launch(&cfg, PRO, 0);
    ng_patch_watch(1000, 0, NULL);
    EXPECT(status_has("weather=setting 0 (as shipped); not read (the game's code is not 01.002.001's (a test piece differs))"));
    real_print();
    /* a start whose launch did not run: no line */
    ng_patch_prepare(&cfg, NULL, NULL, NULL, NULL);
    ng_patch_watch(1000, 0, NULL);
    EXPECT(!status_has("weather="));
}

/* ps5-mvfg's limits: 16 files, 1 MiB each, 64 entries */
static void xml_limits(void)
{
    struct ng_cfg cfg;
    char path[700];
    ng_cfg_defaults(&cfg);
    static char big[1 << 15];
    snprintf(big, sizeof big, "%s", head);
    for (int i = 0; i < 70; i++) {
        char e[256];
        snprintf(e, sizeof e, "<Metadata Name=\"e%d\"><Line Type=\"bytes\" Address=\"%#x\" Value=\"01\"/></Metadata>\n", i, 0x500000 + i);
        strcat(big, e);
    }
    strcat(big, "</Patch>\n");
    for (int i = 0; i < 20; i++) {
        snprintf(path, sizeof path, "%s/%02d.xml", ngdir, i);
        put_file(path, i == 0 ? big : "<Patch><Metadata Name=\"x\"><Line Type=\"bytes\" Address=\"0x500000\" Value=\"02\"/></Metadata></Patch>");
    }
    ng_patch_prepare(&cfg, ngdir, NULL, logf, NULL);
    int n = 0;
    while (ng_patch_xml_result(n, NULL, NULL) >= 0)
        n++;
    EXPECT(n == 64);
    /* a file over 1 MiB is not read */
    for (int i = 0; i < 20; i++) {
        snprintf(path, sizeof path, "%s/%02d.xml", ngdir, i);
        unlink(path);
    }
    snprintf(path, sizeof path, "%s/00.xml", ngdir);
    FILE *f = fopen(path, "w");
    if (f) {
        fputs("<Patch><Metadata Name=\"x\"><Line Type=\"bytes\" Address=\"0x500000\" Value=\"02\"/></Metadata>", f);
        for (int i = 0; i < (1 << 20) / 8; i++)
            fputs("        ", f);
        fputs("</Patch>", f);
        fclose(f);
    }
    ng_patch_prepare(&cfg, ngdir, NULL, logf, NULL);
    EXPECT(ng_patch_xml_result(0, NULL, NULL) == -1);
    unlink(path);
    /* 17 files: 16 read (one entry each, all different) */
    for (int i = 0; i < 17; i++) {
        char t[256];
        snprintf(path, sizeof path, "%s/%02d.xml", ngdir, i);
        snprintf(t, sizeof t, "<Patch><Metadata Name=\"f%d\"><Line Type=\"bytes\" Address=\"%#x\" Value=\"02\"/></Metadata></Patch>", i, 0x500000 + i);
        put_file(path, t);
    }
    ng_patch_prepare(&cfg, ngdir, NULL, logf, NULL);
    n = 0;
    while (ng_patch_xml_result(n, NULL, NULL) >= 0)
        n++;
    EXPECT(n == 16);
    /* and the PS Patch System's file beside 16 of the folder's: read too (it is read last and has its own place) */
    char sys[700];
    snprintf(sys, sizeof sys, "%s/PPSA38500.xml", dir);
    put_file(sys, "<Patch><Metadata Name=\"sys\"><Line Type=\"bytes\" Address=\"0x500100\" Value=\"02\"/></Metadata></Patch>");
    ng_patch_prepare(&cfg, ngdir, sys, logf, NULL);
    n = 0;
    while (ng_patch_xml_result(n, NULL, NULL) >= 0)
        n++;
    EXPECT(n == 17);
    unlink(sys);
    for (int i = 0; i < 17; i++) {
        snprintf(path, sizeof path, "%s/%02d.xml", ngdir, i);
        unlink(path);
    }
}

/* the same entry twice, and the two sources' order: the copy that can be used counts whichever comes first, the
 * folder's copy counts over the PS Patch System's, and the system's file does not fill the list before the folder's
 * files are read. Comments in a file are not read */
static void xml_twice(void)
{
    struct ng_cfg cfg;
    char path[700];
    const char *w = "";
    ng_cfg_defaults(&cfg);
    cfg.xml_patches = 1;
    for (int i = 0; i < 40; i++) {
        snprintf(path, sizeof path, "%s/%02d.xml", ngdir, i);
        unlink(path);
    }
#define DUAL(ver) "<Metadata Name=\"dual\" AppVer=\"" ver "\">" LINE("bytes", "0x00500000", "a1a2") "</Metadata>\n"
    static char text[1 << 16];
    /* one patch for two versions, the other version's copy first (as the files in the wild list them) */
    snprintf(text, sizeof text, "%s" DUAL("01.001.000") DUAL("01.002.001") "<!-- " ENTRY("in a comment", LINE("bytes", "0x00500200", "ee"))
             " -->" ENTRY("after", LINE("bytes", "0x00500100", "b1") "<!--" LINE("bytes", "0x00500101", "b2") "-->") "</Patch>\n", head);
    snprintf(path, sizeof path, "%s/01.xml", ngdir);
    put_file(path, text);
    stock();
    ng_patch_prepare(&cfg, ngdir, NULL, logf, NULL);
    ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    EXPECT(xml_state("dual", &w) == 3 && mem[0x100000] == 0xa1 && mem[0x100001] == 0xa2);
    if (xml_state("dual", &w) != 3)
        printf("  dual, the other version first: state %d (%s)\n", xml_state("dual", &w), w);
    EXPECT(xml_state("in a comment", &w) == -1 && mem[0x100200] == 0);
    EXPECT(xml_state("after", &w) == 3 && mem[0x100100] == 0xb1 && mem[0x100101] == 0);
    int n = 0;
    while (ng_patch_xml_result(n, NULL, NULL) >= 0)
        n++;
    EXPECT(n == 2);
    /* the usable copy first: the other one changes nothing */
    snprintf(text, sizeof text, "%s" DUAL("01.002.001") DUAL("01.001.000") "</Patch>\n", head);
    put_file(path, text);
    stock();
    ng_patch_prepare(&cfg, ngdir, NULL, logf, NULL);
    ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    EXPECT(xml_state("dual", &w) == 3 && mem[0x100000] == 0xa1);
    /* neither usable: listed once, with the first one's reason */
    snprintf(text, sizeof text, "%s" DUAL("01.001.000") DUAL("01.000.000") "</Patch>\n", head);
    put_file(path, text);
    stock();
    ng_patch_prepare(&cfg, ngdir, NULL, logf, NULL);
    ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    EXPECT(xml_state("dual", &w) == 0 && strstr(w, "01.001.000") && mem[0x100000] == 0);

    /* the PS Patch System's file with more entries than the list holds, one of them the folder's too: the folder's
     * file is listed whole (it was "0 entries (the list is full)"), its copy is the folder's (level 1 applies it),
     * and the system's own entries stay off at level 1 */
    snprintf(text, sizeof text, "%s" DUAL("01.002.001"), head);
    for (int i = 0; i < 70; i++) {
        char e[256];
        snprintf(e, sizeof e, "<Metadata Name=\"p%d\"><Line Type=\"bytes\" Address=\"%#x\" Value=\"01\"/></Metadata>\n", i, 0x500400 + i);
        strcat(text, e);
    }
    strcat(text, "</Patch>\n");
    put_file(psp, text);
    snprintf(text, sizeof text, "%s" DUAL("01.002.001") ENTRY("mine", LINE("bytes", "0x00500300", "c1")) "</Patch>\n", head);
    put_file(path, text);
    stock();
    ng_patch_prepare(&cfg, ngdir, psp, logf, NULL);
    ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    EXPECT(xml_state("mine", &w) == 3 && mem[0x100300] == 0xc1);
    EXPECT(xml_state("dual", &w) == 3 && mem[0x100000] == 0xa1);
    EXPECT(xml_state("p0", &w) == 1 && mem[0x100400] == 0 && xml_state("p61", &w) == 1 && xml_state("p62", &w) == -1);
    n = 0;
    while (ng_patch_xml_result(n, NULL, NULL) >= 0)
        n++;
    EXPECT(n == 64);
    /* level 2: the system's entries too */
    cfg.xml_patches = 2;
    stock();
    ng_patch_prepare(&cfg, ngdir, psp, logf, NULL);
    ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    EXPECT(xml_state("mine", &w) == 3 && xml_state("p0", &w) == 3 && mem[0x100400] == 1);
#undef DUAL
    unlink(path);
    unlink(psp);
    stock();
}

/* the players' file names: the first 16 by name, whatever order the folder lists them in (readdir's order is the
 * file system's: the old scan kept the first 16 listed and sorted those, so another disk read other files) */
static void xml_names(void)
{
    static char names[NG_PATCH_FILES][NG_PATCH_NAME];
    char name[16];
    int n = 0, over = 0;
    for (int i = 19; i >= 0; i--) { /* listed last name first: the worst order for "take the first 16" */
        snprintf(name, sizeof name, "%02d.xml", i);
        over += ng_patch_keep_name(names, &n, name);
    }
    EXPECT(n == NG_PATCH_FILES && over == 4);
    for (int i = 0; i < n; i++) {
        snprintf(name, sizeof name, "%02d.xml", i);
        EXPECT(!strcmp(names[i], name));
    }
    /* a mixed order, and a name that sorts after every kept one */
    static const int order[] = { 7, 3, 18, 0, 12, 19, 5, 1, 9, 14, 2, 16, 11, 4, 17, 6, 13, 8, 15, 10 };
    n = over = 0;
    for (unsigned k = 0; k < sizeof order / sizeof order[0]; k++) {
        snprintf(name, sizeof name, "%02d.xml", order[k]);
        over += ng_patch_keep_name(names, &n, name);
    }
    EXPECT(n == NG_PATCH_FILES && over == 4 && !strcmp(names[0], "00.xml") && !strcmp(names[15], "15.xml"));
    EXPECT(ng_patch_keep_name(names, &n, "zz.xml") == 1 && n == NG_PATCH_FILES && !strcmp(names[15], "15.xml"));
    /* fewer than 16: all kept, sorted */
    n = 0;
    EXPECT(ng_patch_keep_name(names, &n, "b.xml") == 0 && ng_patch_keep_name(names, &n, "a.xml") == 0 && n == 2 &&
           !strcmp(names[0], "a.xml") && !strcmp(names[1], "b.xml"));
}

/* --- the field of view (fov-110 .. fov-140, tools/gen_patches.py camera_fov): its bytes pinned, and its code run here on
 * sample values, at the game's own offsets from a stand-in base, entered through the jump that replaces the director's
 * add rsp, 0x118 and left through the game's pops and ret --- */
#define FOV_CAVE 0x8f6a270u
#define FOV_EXIT 0x4b95caeu
#define FOV_DIRECTOR 0xadb8a30u /* the word that holds the gameplay director */
#define FOV_FIELD 0x1d0u        /* the director's field of view, degrees */
#define FOV_BASE 0x5a0000000000ull

/* the game's frame of 0x4b953b0 as it is at FOV_EXIT: rbp pushed, then r15 .. r12, rbx, then 0x118 bytes of its own; rbx
 * = the director. Enters at `at`; the game's pops and ret come back here */
uint64_t fov_frame(uint64_t director, uint64_t at);
__asm__(".text\n"
        ".globl fov_frame\n"
        "fov_frame:\n"
        "    push %rbp\n"
        "    mov %rsp, %rbp\n"
        "    push %r15\n"
        "    push %r14\n"
        "    push %r13\n"
        "    push %r12\n"
        "    push %rbx\n"
        "    sub $0x118, %rsp\n"
        "    mov %rdi, %rbx\n"
        "    jmp *%rsi\n");

static float f_of(uint32_t u)
{
    float f;
    memcpy(&f, &u, 4);
    return f;
}

static uint32_t u_of(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

/* what the cave must leave at +0x1d0: the game's own value times the percent, at most 130, only within 1 .. 130 */
static float fov_want(float fov, int pct)
{
    if (!(fov >= 1.0f && fov <= 130.0f))
        return fov;
    const float w = fov * (float)(pct / 100.0);
    return 130.0f < w ? 130.0f : w;
}

/* the page of the stand-in that holds the game's offset `off`, read and write; NULL when that address is taken */
static void *fov_page(uint32_t off)
{
    void *want = (void *)(uintptr_t)(FOV_BASE + (off & ~0xfffu));
    void *p = mmap(want, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED)
        return NULL;
    if (p != want) {
        munmap(p, 4096);
        return NULL;
    }
    return p;
}

static void camera_fov(void)
{
    static const uint8_t cave_140[78] = {
        0x48, 0x3b, 0x1d, 0xb9, 0xe7, 0xe4, 0x01,       /* cmp rbx, [0xadb8a30] */
        0x75, 0x39,                                     /* jne out */
        0xc5, 0xfa, 0x10, 0x83, 0xd0, 0x01, 0x00, 0x00, /* vmovss xmm0, [rbx + 0x1d0] */
        0xc5, 0xf8, 0x2e, 0x05, 0x53, 0x00, 0xd1, 0x00, /* vucomiss xmm0, [0x9c7a2dc] (1.0) */
        0x72, 0x27,                                     /* jb out */
        0xc5, 0xfa, 0x10, 0x0d, 0x75, 0x00, 0xd1, 0x00, /* vmovss xmm1, [0x9c7a308] (130.0) */
        0xc5, 0xf8, 0x2e, 0xc8,                         /* vucomiss xmm1, xmm0 */
        0x72, 0x19,                                     /* jb out */
        0xb8, 0x33, 0x33, 0xb3, 0x3f,                   /* mov eax, 1.4f */
        0xc5, 0xf9, 0x6e, 0xd0,                         /* vmovd xmm2, eax */
        0xc5, 0xfa, 0x59, 0xc2,                         /* vmulss xmm0, xmm0, xmm2 */
        0xc5, 0xf2, 0x5d, 0xc0,                         /* vminss xmm0, xmm1, xmm0 */
        0xc5, 0xfa, 0x11, 0x83, 0xd0, 0x01, 0x00, 0x00, /* vmovss [rbx + 0x1d0], xmm0 */
        0x48, 0x81, 0xc4, 0x18, 0x01, 0x00, 0x00,       /* out: add rsp, 0x118 */
        0xe9, 0xf7, 0xb9, 0xc2, 0xfb,                   /* jmp 0x4b95cb5 */
    };
    static const uint8_t exit_was[18] = { 0x48, 0x81, 0xc4, 0x18, 0x01, 0x00, 0x00, /* add rsp, 0x118 */
                                          0x5b, 0x41, 0x5c, 0x41, 0x5d, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3 };
    static const uint8_t exit_now[18] = { 0xe9, 0xbd, 0x45, 0x3d, 0x04, 0xcc, 0xcc, /* jmp 0x8f6a270 */
                                          0x5b, 0x41, 0x5c, 0x41, 0x5d, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xc3 };
    static const int pcts[4] = { 110, 120, 130, 140 };

    /* the bytes: two lines each, the cave first, over the zeros of the padding and the director's way out */
    for (int k = 0; k < 4; k++) {
        char id[8];
        snprintf(id, sizeof id, "fov-%d", pcts[k]);
        const struct ng_patch_def *d = def_of(idx(id));
        EXPECT(d->group == 6 && d->stock_known && d->lines == 2 && !strcmp(d->credit, "FGNG"));
        const struct ng_patch_line *c = &d->line[0], *x = &d->line[1];
        EXPECT(c->at == FOV_CAVE && c->bytes == sizeof cave_140 && x->at == FOV_EXIT && x->bytes == sizeof exit_was);
        static const uint8_t zero[sizeof cave_140];
        uint8_t want[sizeof cave_140];
        memcpy(want, cave_140, sizeof want);
        const uint32_t factor = u_of((float)(pcts[k] / 100.0));
        memcpy(want + 42, &factor, 4);
        EXPECT(!memcmp(c->was, zero, sizeof zero) && !memcmp(c->now, want, sizeof want));
        EXPECT(!memcmp(x->was, exit_was, sizeof exit_was) && !memcmp(x->now, exit_now, sizeof exit_now));
        /* the cave clear of VI-Patch's ultrawide piece before it and inside VI-Patch's field of view place */
        EXPECT(FOV_CAVE >= 0x8f6a220 + 76 && FOV_CAVE + sizeof cave_140 <= 0x8f6a270 + 302);
    }

#if defined(__x86_64__)
    __builtin_cpu_init();
    if (!__builtin_cpu_supports("avx")) {
        printf("patch_test: the field of view's code not run (no AVX on this computer)\n");
        return;
    }
    /* the stand-in: the way out, the cave, the game's 1.0 and 130.0, the director word */
    uint8_t *exitp = fov_page(FOV_EXIT), *cavep = fov_page(FOV_CAVE), *consts = fov_page(0x9c7a2dc),
            *word = fov_page(FOV_DIRECTOR);
    EXPECT(exitp && cavep && consts && word);
    if (!exitp || !cavep || !consts || !word)
        return;
    memcpy(consts + (0x9c7a2dcu & 0xfffu), &(uint32_t){ u_of(1.0f) }, 4);
    memcpy(consts + (0x9c7a308u & 0xfffu), &(uint32_t){ u_of(130.0f) }, 4);
    mprotect(consts, 4096, PROT_READ);
    static uint8_t director[0x400] __attribute__((aligned(16))), other[0x400] __attribute__((aligned(16)));
    const uint64_t me = (uint64_t)(uintptr_t)director;

    /* the director's values: a scope, the hip view, the two from the finding (0.8325 and 1.1724 rad, in degrees), the
     * clamp's edges and what lies past them */
    const float samples[] = {
        5.0f, 10.0f, 35.0f, 45.0f, 50.0f, 0.8325f * 57.29578f, 1.1724f * 57.29578f, 3.1416f * 57.29578f,
        1.0f, f_of(u_of(1.0f) - 1), 130.0f, f_of(u_of(130.0f) + 1), 92.857f, 92.858f, 118.0f, 130.0f / 1.1f,
        0.0f, -45.0f, __builtin_inff(), __builtin_nanf(""),
    };
    for (int k = 0; k < 4; k++) {
        const struct ng_patch_def *d = def_of(idx(pcts[k] == 110 ? "fov-110" : pcts[k] == 120 ? "fov-120"
                                                   : pcts[k] == 130 ? "fov-130" : "fov-140"));
        mprotect(exitp, 4096, PROT_READ | PROT_WRITE);
        mprotect(cavep, 4096, PROT_READ | PROT_WRITE);
        memcpy(exitp + (FOV_EXIT & 0xfffu), d->line[1].now, d->line[1].bytes);
        memcpy(cavep + (FOV_CAVE & 0xfffu), d->line[0].now, d->line[0].bytes);
        mprotect(exitp, 4096, PROT_EXEC);
        mprotect(cavep, 4096, PROT_EXEC);
        for (unsigned i = 0; i < sizeof samples / sizeof samples[0]; i++)
            for (int who = 0; who < 3; who++) { /* the gameplay director, another object, no director yet */
                uint8_t *obj = who == 1 ? other : director;
                const uint64_t named = who == 2 ? 0 : me;
                memcpy(word + (FOV_DIRECTOR & 0xfffu), &named, 8);
                for (unsigned b = 0; b < sizeof director; b++)
                    director[b] = other[b] = (uint8_t)(b * 13 + 7);
                memcpy(obj + FOV_FIELD, &samples[i], 4);
                uint8_t before[sizeof director];
                memcpy(before, obj, sizeof before);
                fov_frame((uint64_t)(uintptr_t)obj, FOV_BASE + FOV_EXIT);
                float got;
                memcpy(&got, obj + FOV_FIELD, 4);
                const float want = who == 0 ? fov_want(samples[i], pcts[k]) : samples[i];
                EXPECT(u_of(got) == u_of(want));
                EXPECT(!memcmp(obj, before, FOV_FIELD) && !memcmp(obj + FOV_FIELD + 4, before + FOV_FIELD + 4,
                                                                 sizeof before - FOV_FIELD - 4));
                if (who == 0 && samples[i] >= 1.0f && samples[i] <= 130.0f) /* never outside the game's clamp, never narrower */
                    EXPECT(got >= samples[i] && got >= 1.0f && got <= 130.0f);
            }
    }
    /* the rule the code was checked against, by value at 140 %: a scope of 10 degrees is 14, the hip view 50 is 70, the
     * 1.1724 rad of the report (67.17 degrees) is 94.04, 100 is held at 130, and 1.0 is 1.4 */
    {
        const float at140[][2] = { { 10.0f, 14.0f }, { 50.0f, 70.0f }, { 67.17366f, 94.04312f }, { 100.0f, 130.0f },
                                   { 1.0f, 1.4f } };
        for (unsigned i = 0; i < sizeof at140 / sizeof at140[0]; i++) {
            const float g = fov_want(at140[i][0], 140), d = g - at140[i][1];
            EXPECT(d < 1e-3f && d > -1e-3f);
        }
    }
    munmap(exitp, 4096), munmap(cavep, 4096), munmap(consts, 4096), munmap(word, 4096);
#endif
}

/* --- the live patches (games/gta6/patches.c live): in and out while the game runs, all of a patch or none --- */
static void live_patches(void)
{
    struct ng_cfg cfg;
    char said[300];
    const struct ng_patch_def *f110 = def_of(idx("fov-110")), *f140 = def_of(idx("fov-140"));
    const struct ng_patch_def *boom = def_of(idx("vi-explosion-dismemberment"));
    const uint32_t cave = f110->line[0].at, hook = f110->line[1].at;
    EXPECT(cave == FOV_CAVE && hook == FOV_EXIT && f140->line[0].at == cave);

    ng_patch_reset(); /* before a start: no live writes */
    ng_cfg_defaults(&cfg);
    cfg.fov = 110;
    EXPECT(!ng_patch_live_due(&cfg) && ng_patch_live_waits(&cfg, "fov") == -1 && ng_patch_live(&cfg, said, sizeof said) == 0);
    EXPECT(ng_patch_live_row("fov") && ng_patch_live_row("vi_gore") && ng_patch_live_row("vi_no_dark_edges") &&
           ng_patch_live_row("vi_explosion_dismember") && !ng_patch_live_row("vi_no_dof") && !ng_patch_live_row("mode"));

    stock();
    ng_cfg_defaults(&cfg);
    launch(&cfg, PRO, 0);
    EXPECT(holds("vi-no-dark-edges", 1) && holds("fov-110", 0) && holds("vi-gore-dead-bodies", 0));
    EXPECT(!ng_patch_live_due(&cfg) && ng_patch_live_waits(&cfg, "fov") == 0);
    EXPECT(status_has("patch_live=0 written while the game ran; waiting for the next start: none\n"));

    /* in: the cave before its hook, then the hook */
    cfg.vi_gore = 1, cfg.fov = 120;
    EXPECT(ng_patch_live_due(&cfg) && ng_patch_live(&cfg, said, sizeof said) == 2);
    EXPECT(holds("vi-gore-dead-bodies", 1) && holds("fov-120", 1) && result("fov-120") == 1);
    EXPECT(strstr(said, "fov-120 in") && strstr(said, "vi-gore-dead-bodies in") && !strstr(said, "refused"));
    EXPECT(!ng_patch_live_due(&cfg) && status_has("patch_fov-120=applied: put in while the game ran\n"));
    EXPECT(status_has("patch_live=2 written while the game ran; waiting for the next start: none\n"));

    /* another of the group: the first one's hook out (its cave stays), the other's cave over it, then its hook */
    cfg.fov = 140;
    EXPECT(ng_patch_live(&cfg, said, sizeof said) == 2 && holds("fov-140", 1) && result("fov-120") == 4 && result("fov-140") == 1);
    EXPECT(strstr(said, "fov-120 out, fov-140 in"));
    EXPECT(status_has("patch_fov-120=out: taken out while the game ran (its code in the code padding stays)\n"));

    /* out: the hook back to the game's bytes, the cave stays where a held thread may be */
    cfg.fov = 0;
    EXPECT(ng_patch_live(&cfg, said, sizeof said) == 1 && result("fov-140") == 4);
    EXPECT(!memcmp(mem + hook, f140->line[1].was, f140->line[1].bytes) &&
           !memcmp(mem + cave, f140->line[0].now, f140->line[0].bytes));
    /* in again over the cave another of the group left */
    cfg.fov = 110;
    EXPECT(ng_patch_live(&cfg, said, sizeof said) == 1 && holds("fov-110", 1));
    /* a patch in from the start goes out and in */
    cfg.vi_no_dark_edges = 0;
    EXPECT(ng_patch_live(&cfg, said, sizeof said) == 1 && holds("vi-no-dark-edges", 0));
    cfg.vi_no_dark_edges = 1;
    EXPECT(ng_patch_live(&cfg, said, sizeof said) == 1 && holds("vi-no-dark-edges", 1));

    /* another tool's bytes: refused, nothing written, not tried again until the setting asks for the other state */
    const uint8_t keep = mem[boom->line[0].at];
    mem[boom->line[0].at] = (uint8_t)(boom->line[0].was[0] ^ boom->line[0].now[0] ^ 0x5a);
    cfg.vi_explosion_dismember = 1;
    unsigned w = writes;
    EXPECT(ng_patch_live(&cfg, said, sizeof said) == 0 && writes == w && strstr(said, "refused") &&
           strstr(said, "another tool's"));
    EXPECT(!ng_patch_live_due(&cfg) && ng_patch_live_waits(&cfg, "vi_explosion_dismember") == 1 &&
           ng_patch_live_waits(&cfg, "fov") == 0);
    EXPECT(status_has("waiting for the next start: vi-explosion-dismemberment in (") && status_has("another tool's"));
    cfg.vi_explosion_dismember = 0; /* back as the game runs: the refusal is forgotten */
    EXPECT(!ng_patch_live_due(&cfg) && ng_patch_live_waits(&cfg, "vi_explosion_dismember") == 0);
    mem[boom->line[0].at] = keep;
    cfg.vi_explosion_dismember = 1;
    EXPECT(ng_patch_live_due(&cfg) && ng_patch_live(&cfg, said, sizeof said) == 1 && holds("vi-explosion-dismemberment", 1));

    /* a write that fails: all of the patch put back (the cave written, then the hook failed) */
    cfg.fov = 0;
    EXPECT(ng_patch_live(&cfg, said, sizeof said) == 1 && result("fov-110") == 4);
    cfg.fov = 130;
    fail_lo = hook, fail_hi = hook + 1, fail_left = 1;
    EXPECT(ng_patch_live(&cfg, said, sizeof said) == 0);
    fail_lo = fail_hi = 0, fail_left = 0;
    EXPECT(!in(idx("fov-130")) && strstr(said, "fov-130 in refused: ") && strstr(said, "all of it put back"));
    EXPECT(!memcmp(mem + hook, f110->line[1].was, f110->line[1].bytes) &&
           !memcmp(mem + cave, f110->line[0].now, f110->line[0].bytes));
    EXPECT(ng_patch_live_waits(&cfg, "fov") == 1 && !ng_patch_live_due(&cfg));

    /* the game could not be held: every patch due waits for the next start */
    cfg.fov = 0; /* forgets fov-130's refusal */
    EXPECT(!ng_patch_live_due(&cfg));
    cfg.vi_gore = 0, cfg.fov = 120;
    EXPECT(ng_patch_live_due(&cfg));
    w = writes;
    ng_patch_live_refused(&cfg, "the game could not be held");
    EXPECT(!ng_patch_live_due(&cfg) && writes == w && ng_patch_live_waits(&cfg, "vi_gore") == 1 &&
           ng_patch_live_waits(&cfg, "fov") == 1 && holds("vi-gore-dead-bodies", 1));
    EXPECT(status_has("vi-gore-dead-bodies out (the game could not be held: at the next start)"));

    /* not while VI-Patch's ultrawide is in (the start's rule: the field of view wins, at a start only) */
    stock();
    ng_cfg_defaults(&cfg);
    cfg.vi_ultrawide = 1;
    launch(&cfg, PRO, 0);
    EXPECT(holds("vi-ultrawide-21-9", 1));
    cfg.fov = 110;
    EXPECT(ng_patch_live(&cfg, said, sizeof said) == 0 && strstr(said, "not while vi-ultrawide-21-9 is in"));
    EXPECT(holds("fov-110", 0) && ng_patch_live_waits(&cfg, "fov") == 1);

    /* the launch refused a patch its row wants (another tool's bytes): refused for that state as a live write would be,
     * so no hold is asked for it while the row stays; the row does not wait (the start ran with it so). The row off and
     * on again: tried again */
    stock();
    mem[boom->line[0].at] = (uint8_t)(boom->line[0].was[0] ^ boom->line[0].now[0] ^ 0x5a);
    ng_cfg_defaults(&cfg);
    cfg.vi_explosion_dismember = 1;
    launch(&cfg, PRO, 0);
    EXPECT(result("vi-explosion-dismemberment") == 3 && !ng_patch_live_due(&cfg) &&
           ng_patch_live_waits(&cfg, "vi_explosion_dismember") == 0);
    w = writes;
    EXPECT(ng_patch_live(&cfg, said, sizeof said) == 0 && writes == w && !said[0]);
    EXPECT(status_has("waiting for the next start: vi-explosion-dismemberment in (") && status_has("neither the game's bytes"));
    cfg.vi_explosion_dismember = 0;
    EXPECT(!ng_patch_live_due(&cfg) && ng_patch_live_waits(&cfg, "vi_explosion_dismember") == 0);
    cfg.vi_explosion_dismember = 1;
    EXPECT(ng_patch_live_due(&cfg) && ng_patch_live(&cfg, said, sizeof said) == 0 && strstr(said, "another tool's") &&
           ng_patch_live_waits(&cfg, "vi_explosion_dismember") == 1 && !ng_patch_live_due(&cfg));
    mem[boom->line[0].at] = boom->line[0].was[0];

    /* patches.txt is written after the game runs again (ng_patch_live_log), never by the live write itself, which runs
     * with the game held */
    stock();
    ng_cfg_defaults(&cfg);
    launch_lines(&cfg, PRO, "");
    unlink(logf);
    cfg.vi_gore = 1;
    struct stat st;
    EXPECT(ng_patch_live(&cfg, said, sizeof said) == 1 && holds("vi-gore-dead-bodies", 1) && stat(logf, &st) != 0);
    ng_patch_live_log();
    {
        FILE *lf = fopen(logf, "r");
        static char log[32768];
        const size_t ln = lf ? fread(log, 1, sizeof log - 1, lf) : 0;
        if (lf)
            fclose(lf);
        log[ln] = 0;
        EXPECT(strstr(log, "live: vi-gore-dead-bodies in: done\n") != NULL);
    }

    /* Gore on Dead Bodies and Explosion Dismemberment put in by the players' own lines patch_<id>=1, their rows Off: the
     * live writes leave them in while the rows stay as at the start (the lines decide this start); once a row changed,
     * it decides, as it does at the next start */
    stock();
    ng_cfg_defaults(&cfg);
    launch_lines(&cfg, PRO, "patch_vi-gore-dead-bodies=1\npatch_vi-explosion-dismemberment=1\n");
    EXPECT(holds("vi-gore-dead-bodies", 1) && holds("vi-explosion-dismemberment", 1));
    w = writes;
    EXPECT(!ng_patch_live_due(&cfg) && ng_patch_live(&cfg, said, sizeof said) == 0 && writes == w &&
           ng_patch_live_waits(&cfg, "vi_gore") == 0 && ng_patch_live_waits(&cfg, "vi_explosion_dismember") == 0);
    EXPECT(holds("vi-gore-dead-bodies", 1) && holds("vi-explosion-dismemberment", 1));
    cfg.vi_gore = 1; /* the row asks for it: in already */
    EXPECT(!ng_patch_live_due(&cfg));
    cfg.vi_gore = 0; /* the row changed back: its own state now, out */
    EXPECT(ng_patch_live_due(&cfg) && ng_patch_live(&cfg, said, sizeof said) == 1 && holds("vi-gore-dead-bodies", 0) &&
           holds("vi-explosion-dismemberment", 1) && !ng_patch_live_due(&cfg));

    /* a player's XML entry on its lines: refused */
    char settings[700], path[700];
    snprintf(path, sizeof path, "%s/ng-live", dir);
    mkdir(path, 0777);
    snprintf(settings, sizeof settings, "%s/ng-live/01.xml", dir);
    char x[600], addr[16];
    snprintf(addr, sizeof addr, "%#x", 0x400000 + boom->line[0].at);
    snprintf(x, sizeof x, "%s<Metadata Title=\"t\" Name=\"mine\" AppVer=\"01.002.001\" AppElf=\"eboot.bin\"><PatchList>"
             "<Line Type=\"bytes\" Address=\"%s\" Value=\"%02x\"/></PatchList></Metadata>\n</Patch>\n", head, addr,
             boom->line[0].was[0]);
    put_file(settings, x);
    stock();
    ng_cfg_defaults(&cfg);
    cfg.xml_patches = 1;
    set.print_count = 0;
    ng_patch_prepare(&cfg, path, NULL, logf, NULL);
    ng_patch_launch(&ng_game_gta6, &io, PRO, 0, 0x8f69300, 1164);
    EXPECT(xml_state("mine", NULL) == 4); /* the game's own byte: already */
    cfg.vi_explosion_dismember = 1;
    EXPECT(ng_patch_live(&cfg, said, sizeof said) == 0 && strstr(said, "a player's XML patch (\"mine\")") &&
           holds("vi-explosion-dismemberment", 0));
    unlink(settings);
    rmdir(path);
    ng_patch_prepare(&cfg, NULL, NULL, NULL, NULL);
    stock();
}

int main(int argc, char **argv)
{
    snprintf(dir, sizeof dir, "%s", argc > 1 ? argv[1] : "/tmp/ng_patch_test");
    set = ng_patch_set_gta6;
    mem_bytes = ng_game_gta6.image_end;
    mem = calloc(1, mem_bytes);
    if (!mem) {
        printf("FAILED patch_test: no memory for the stand-in game\n");
        return 1;
    }
    built_in();
    camera_fov();
    render_size();
    optional_patches();
    xml_reader();
    xml_apply();
    pad_plan();
    weather_watch();
    alone_patch();
    live_patches();
    xml_limits();
    xml_twice();
    xml_names();
    ng_patch_reset();
    free(mem);
    printf("%s patch_test (%d pairs of patches that write the same bytes: one of each pair in)\n", fails ? "FAILED" : "ok", pairs_checked);
    return fails != 0;
}
