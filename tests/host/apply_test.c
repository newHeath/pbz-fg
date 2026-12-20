/* apply_test.c - the upscaler's blob (core/applystub.c) against a stand-in upscaler: what it notes for the scene
 * changes (core/scene.c), and that the game's function still gets its six arguments and gives its result back.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 *   apply_test <applystub.bin>
 *
 * Also the texture LOD bias's mode it writes before the game's function (ps5-mvfg's Texture detail AUTO): only into the
 * object the loader named, only below the output, the game's own mode back after, never over a mode it does not know.
 * The blob's bytes run from a page that can be executed but not read, as in the game.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

struct ng_apply;
static void apply_mid(const struct ng_apply *a);
#define NG_APPLY_MID_COPY(a) apply_mid(a) /* the render thread's call while the flip thread copies (ng_apply_words) */
#include "../../common/ng_apply.h"

static int fails;
#define EXPECT(c) \
    do { \
        if (!(c)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++; \
        } \
    } while (0)

typedef uint64_t (*apply_fn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

static apply_fn mid_blob; /* set: the blob runs once in the middle of ng_apply_words's copy */
static uint64_t mid_input;
static int mid_calls;

static void apply_mid(const struct ng_apply *a)
{
    (void)a;
    if (mid_blob) {
        mid_calls++;
        mid_blob(1, 0, mid_input, 4, 5, 6);
    }
}

/* the stand-in upscaler object: as the game's fallback upscaler, its last field of view at 0xa0, the limit at 0xa4 */
static uint8_t upscaler[0x100] __attribute__((aligned(16)));
static uint8_t other[0x100] __attribute__((aligned(16)));
static uint64_t got[6];
static int game_calls;
static uint32_t mode_seen; /* the LOD bias mode in the upscaler when the game's function ran */

static uint32_t float_bits(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

/* the game's function: notes its arguments and, as the game's apply does, keeps this frame's field of view */
static uint64_t game_apply(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f)
{
    got[0] = a, got[1] = b, got[2] = c, got[3] = d, got[4] = e, got[5] = f;
    game_calls++;
    memcpy(&mode_seen, upscaler + 0xa8, 4);
    if (b == (uint64_t)(uintptr_t)upscaler && c)
        memcpy(upscaler + 0xa0, (const uint8_t *)(uintptr_t)c + 0x48, 4);
    return 0x1234567890abcdefull + (uint64_t)game_calls;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        printf("usage: apply_test <applystub.bin>\n");
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 2;
    uint8_t bin[0x400];
    const size_t n = fread(bin, 1, sizeof bin, f);
    fclose(f);

    static struct ng_apply p;
    p.magic = NG_APPLY_MAGIC;
    p.fn_original = (uint64_t)(uintptr_t)game_apply;
    p.fov_object = (uint64_t)(uintptr_t)upscaler;
    p.fov_last = 0xa0;

    uint8_t *code = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memcpy(code, bin, n);
    const uint64_t mark = NG_APPLYSTUB_PLACEHOLDER, at = (uint64_t)(uintptr_t)&p;
    uint8_t *m = memmem(code, n, &mark, 8);
    EXPECT(m != NULL);
    if (!m)
        return 1;
    memcpy(m, &at, 8);
    mprotect(code, 4096, PROT_EXEC);
    const apply_fn blob = (apply_fn)(void *)code;

    /* the upscaler's input: no images (the blob notes none), the cut byte at 0x3d, the field of view at 0x48 */
    static uint8_t input[0x60] __attribute__((aligned(16)));
    const float limit = 0.05f;
    memcpy(upscaler + 0xa4, &(uint32_t){ float_bits(limit) }, 4);
    memcpy(upscaler + 0xa0, &(uint32_t){ float_bits(1.0f) }, 4);
    memcpy(other + 0xa0, &(uint32_t){ 0xdeadbeefu }, 4);

    struct step {
        float fov;
        uint8_t cut;
        int ours; /* the upscaler called is the one the loader named */
    } steps[] = {
        { 1.00f, 0, 1 }, /* nothing */
        { 1.02f, 0, 1 }, /* a turn of the zoom: under the limit */
        { 1.50f, 0, 1 }, /* a jump: the core finds it from what the blob noted */
        { 1.50f, 1, 1 }, /* the game's byte */
        { 0.70f, 1, 0 }, /* another upscaler: its fields are not read */
        { 0.70f, 0, 0 },
    };
    uint32_t cuts = 0;
    for (unsigned i = 0; i < sizeof steps / sizeof steps[0]; i++) {
        uint32_t last;
        memcpy(&last, upscaler + 0xa0, 4);
        input[0x3d] = steps[i].cut;
        memcpy(input + 0x48, &(uint32_t){ float_bits(steps[i].fov) }, 4);
        const uint64_t b = steps[i].ours ? (uint64_t)(uintptr_t)upscaler : (uint64_t)(uintptr_t)other;
        const uint64_t calls = p.calls, seq = p.seq;
        const uint64_t r = blob(11, b, (uint64_t)(uintptr_t)input, 44, 55, 66);
        cuts += steps[i].cut;
        EXPECT(r == 0x1234567890abcdefull + (uint64_t)game_calls && game_calls == (int)i + 1);
        EXPECT(got[0] == 11 && got[1] == b && got[2] == (uint64_t)(uintptr_t)input && got[3] == 44 && got[4] == 55 && got[5] == 66);
        EXPECT(p.calls == calls + 1 && p.seq == seq + 2 && p.busy == 0);
        EXPECT(p.cut == steps[i].cut && p.fov == float_bits(steps[i].fov) && p.cuts == cuts);
        EXPECT(p.fov_read == (uint32_t)steps[i].ours);
        if (steps[i].ours) /* the last one as it was before this call, not this call's: the game writes that after */
            EXPECT(p.fov_was == last && p.fov_limit == float_bits(limit));
    }
    /* no object named by the loader: nothing read, whatever is called */
    p.fov_object = 0;
    p.fov_read = 7;
    blob(1, 0, (uint64_t)(uintptr_t)input, 4, 5, 6);
    EXPECT(p.fov_read == 0);
    /* no input: only the call is counted */
    const uint32_t c0 = p.cuts;
    blob(1, (uint64_t)(uintptr_t)upscaler, 0, 4, 5, 6);
    EXPECT(p.cuts == c0 && got[2] == 0);

    /* the texture LOD bias: the mode at 0xa8, the render width at 0x44 and the output width at 0x4c */
    p.fov_object = (uint64_t)(uintptr_t)upscaler;
    p.lod_mode = 0xa8, p.lod_sizes = 0x44;
    const uint64_t up = (uint64_t)(uintptr_t)upscaler, input_at = (uint64_t)(uintptr_t)input;
#define SET32(o, v) memcpy(upscaler + (o), &(uint32_t){ (v) }, 4)
#define GET32(o) (*(const uint32_t *)(upscaler + (o)))
    SET32(0x44, 1920), SET32(0x4c, 2560), SET32(0xa8, 0);
    blob(1, up, input_at, 4, 5, 6); /* not asked for: nothing written */
    EXPECT(mode_seen == 0 && GET32(0xa8) == 0 && p.lod_active == 0 && p.lod_writes == 0);
    p.lod_want = 1;
    blob(1, up, input_at, 4, 5, 6); /* written before the game's function read it */
    EXPECT(mode_seen == 1 && p.lod_active == 1 && p.lod_saved == 0 && p.lod_writes == 1 && p.lod_refused == 0);
    blob(1, up, input_at, 4, 5, 6); /* already in: no write */
    EXPECT(mode_seen == 1 && p.lod_writes == 1);
    SET32(0xa8, 0); /* the game's reset put its own back */
    blob(1, up, input_at, 4, 5, 6);
    EXPECT(mode_seen == 1 && p.lod_writes == 2 && p.lod_saved == 0);
    blob(1, (uint64_t)(uintptr_t)other, input_at, 4, 5, 6); /* another upscaler: not touched */
    EXPECT(*(const uint32_t *)(other + 0xa8) == 0 && p.lod_writes == 2);
    SET32(0x44, 2560); /* the render at the output: the game's own mode back */
    blob(1, up, input_at, 4, 5, 6);
    EXPECT(mode_seen == 0 && GET32(0xa8) == 0 && p.lod_active == 0 && p.lod_writes == 3);
    SET32(0x44, 1280), SET32(0xa8, 2); /* the game's own value: kept, written back */
    blob(1, up, input_at, 4, 5, 6);
    EXPECT(mode_seen == 1 && p.lod_saved == 2 && p.lod_active == 1);
    p.lod_want = 0;
    blob(1, up, input_at, 4, 5, 6);
    EXPECT(mode_seen == 2 && GET32(0xa8) == 2 && p.lod_active == 0);
    SET32(0x44, 0); /* no render width yet: nothing */
    p.lod_want = 1;
    blob(1, up, input_at, 4, 5, 6);
    EXPECT(mode_seen == 2 && p.lod_active == 0);
    SET32(0x44, 1920), SET32(0xa8, 3); /* a mode it does not know: never written, for the game's life */
    const uint32_t writes = p.lod_writes;
    blob(1, up, input_at, 4, 5, 6);
    EXPECT(mode_seen == 3 && p.lod_refused == 4 && p.lod_active == 0 && p.lod_writes == writes);
    SET32(0xa8, 0);
    blob(1, up, input_at, 4, 5, 6);
    EXPECT(mode_seen == 0 && p.lod_writes == writes);
    p.lod_refused = 0, p.lod_mode = 0; /* no place known: nothing, whatever is asked */
    blob(1, up, input_at, 4, 5, 6);
    EXPECT(mode_seen == 0 && p.lod_active == 0);
    EXPECT(game_calls > 0 && got[1] == up);

    /* the flip thread's copy of the motion and depth words (common/ng_apply.h ng_apply_words) while the render thread
     * runs the blob: the game made its images anew, and the blob wrote all of their words between the copy of the
     * motion words and the copy of the depth words. The copy is a mix of two calls (old motion, new depth) and seq is
     * even again after it: taken as a description before, now refused, and the next read gives the new words whole.
     * The game's chain to each image's words: object +8, +0x28, +0x18 (core/applystub.c note) */
    {
        static uint64_t obj[2][2], x[2][6], y[2][4];
        static uint32_t gw[2][8]; /* [0] depth, [1] motion */
        static uint8_t in2[0x60] __attribute__((aligned(16)));
        for (int k = 0; k < 2; k++) {
            obj[k][1] = (uint64_t)(uintptr_t)x[k], x[k][5] = (uint64_t)(uintptr_t)y[k], y[k][3] = (uint64_t)(uintptr_t)gw[k];
            for (int i = 0; i < 8; i++)
                gw[k][i] = 0x10000000u * (uint32_t)(k + 1) + (uint32_t)i;
        }
        memcpy(in2 + 0x08, &(uint64_t){ (uint64_t)(uintptr_t)obj[0] }, 8); /* depth */
        memcpy(in2 + 0x28, &(uint64_t){ (uint64_t)(uintptr_t)obj[1] }, 8); /* motion */
        p.lod_mode = 0;
        blob(1, 0, (uint64_t)(uintptr_t)in2, 4, 5, 6);
        uint32_t words[16];
        EXPECT(ng_apply_words(&p, words) == 1 && words[0] == 0x20000000u && words[7] == 0x20000007u &&
               words[8] == 0x10000000u && words[15] == 0x10000007u && mid_calls == 0);
        for (int k = 0; k < 2; k++)
            for (int i = 0; i < 8; i++)
                gw[k][i] = 0x30000000u * (uint32_t)(k + 1) + (uint32_t)i; /* the new images */
        mid_blob = blob, mid_input = (uint64_t)(uintptr_t)in2;
        const uint32_t seq = p.seq;
        EXPECT(ng_apply_words(&p, words) == 0 && mid_calls == 1 && p.seq == seq + 2 && !(p.seq & 1));
        EXPECT(words[0] == 0x20000000u && words[8] == 0x30000000u); /* the mix it refused */
        mid_blob = 0;
        EXPECT(ng_apply_words(&p, words) == 1 && words[0] == 0x60000000u && words[8] == 0x30000000u && words[15] == 0x30000007u);
        /* an odd seq (the blob inside its write): refused */
        p.seq++;
        EXPECT(ng_apply_words(&p, words) == 0);
        p.seq++;
    }

    printf("%s apply_test\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
