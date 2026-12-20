/* gpu_test.c - host test of the GPU layer's words (gpu/ng_gpu_words.c).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The expected words are written out here by hand from the packet and descriptor formats, not computed by the
 * code under test.
 */
#include <stdio.h>
#include <string.h>

#include "../../gpu/ng_gpu.h"

static int fails;
#define EXPECT(cond) \
    do { \
        if (!(cond)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            fails++; \
        } \
    } while (0)

static void expect_words(const char *what, const uint32_t *got, const uint32_t *want, unsigned count)
{
    for (unsigned i = 0; i < count; i++)
        if (got[i] != want[i]) {
            printf("FAIL %s: word %u is %08x, expected %08x\n", what, i, got[i], want[i]);
            fails++;
            return;
        }
}

/* a shader file as tools/ngsc writes it for shaders/probe/fill.comp: a uniform buffer and a storage image */
static struct {
    struct ngs_header h;
    struct ngs_binding b[2];
    uint32_t code[4];
} fill = {
    .h = {
        .magic = NGS_MAGIC, .header_bytes = 80, .code_bytes = 16, .wave_size = 32, .workgroup = { 8, 8, 1 },
        .rsrc1 = 0x602c0001, .rsrc2 = 0x00000986, .rsrc3 = 0, .user_words = 3, .table_user_word = 2,
        .table_bytes = 48, .address32_hi = 2, .binding_count = 2,
    },
    .b = { { 0, NGS_UNIFORM_BUFFER, 16, 0 }, { 1, NGS_STORAGE_IMAGE, 32, 16 } },
};

int main(void)
{
    /* --- images --- */
    struct ng_image img;
    EXPECT(ng_image_linear(&img, NG_FMT_RGBA8, 3840, 2160) == 0);
    EXPECT(img.pitch == 3840 && img.bytes == 3840ull * 4 * 2160); /* 15360 bytes a row: already 256-aligned */
    EXPECT(ng_image_linear(&img, NG_FMT_RGBA8, 1344, 756) == 0);
    EXPECT(img.pitch == 1344 && img.bytes == 1344ull * 4 * 756);
    EXPECT(ng_image_linear(&img, NG_FMT_RG16F, 1345, 10) == 0);
    EXPECT(img.pitch == 1408 && img.bytes == 1408ull * 4 * 10); /* 5380 -> 5632 bytes a row */
    EXPECT(ng_image_linear(&img, NG_FMT_R8, 100, 2) == 0 && img.pitch == 256 && img.bytes == 512);
    EXPECT(ng_image_linear(&img, NG_FMT_RGBA16F, 33, 1) == 0 && img.pitch == 64 && img.bytes == 512);
    EXPECT(ng_image_linear(&img, NG_FMT_RGBA8, 0, 1) == -1);
    EXPECT(ng_image_linear(&img, NG_FMT_RGBA8, 16385, 1) == -1);
    EXPECT(ng_image_linear(&img, NG_FMT_COUNT, 1, 1) == -1);

    /* storage image, linear RGBA8 1920x1080 at 0x2_4000_0000 */
    uint32_t d[12];
    EXPECT(ng_image_linear(&img, NG_FMT_RGBA8, 1920, 1080) == 0);
    img.address = 0x240000000ull;
    ng_desc_storage_image(d, &img);
    {
        /* width-1 = 1919 = 0x77f: low two bits 3, rest 479 (0x1df); height-1 = 1079 (0x437) << 14 = 0x010dc000 */
        const uint32_t want[8] = { 0x02400000, 0xc3800000, 0x810dc1df, 0x90000fac, 0, 0x00400000, 0, 0 };
        expect_words("storage image", d, want, 8);
    }
    /* the same image with padded rows: 1345 wide -> pitch 1408, word 4 = 1407 */
    EXPECT(ng_image_linear(&img, NG_FMT_RG16F, 1345, 10) == 0);
    img.address = 0x1234567800ull;
    ng_desc_sampled_image(d, &img, NG_BILINEAR);
    {
        /* address >> 8 = 0x12345678, >> 40 = 0; format 29 << 20 = 0x01d00000; width-1 = 1344 = 0x540: low bits 0,
         * rest 336 (0x150); height-1 = 9 << 14 = 0x24000 */
        const uint32_t want[12] = { 0x12345678, 0x01d00000, 0x80024150, 0x9000022c, 1407, 0x00400000, 0, 0,
                                    0x92, 0x00fff000, 0x09500000, 0 };
        expect_words("sampled image", d, want, 12);
    }
    ng_desc_sampled_image(d, &img, NG_NEAREST);
    EXPECT(d[10] == 0x08000000);
    /* a tiled image (the game's frame): 3840x2160 RGB10A2 above 1 TiB */
    img = (struct ng_image){ .address = 0x10200000000ull, .width = 3840, .height = 2160, .format = NG_FMT_RGB10A2,
                             .layout = NG_TILED };
    ng_desc_storage_image(d, &img);
    {
        /* address >> 8 = 0x1_0200_0000 -> low 32 bits 0x02000000; >> 40 = 1; format 50 << 20 = 0x03200000;
         * width-1 = 3839 = 0xeff: low bits 3, rest 959 (0x3bf); height-1 = 2159 (0x86f) << 14 = 0x021bc000 */
        const uint32_t want[8] = { 0x02000000, 0xc3200001, 0x821bc3bf, 0x91b00fac, 0, 0x00400000, 0, 0 };
        expect_words("tiled image", d, want, 8);
    }

    /* buffers */
    ng_desc_uniform_buffer(d, 0x200001000ull, 64);
    {
        const uint32_t want[4] = { 0x00001000, 0x00100002, 4, 0x0004dfac };
        expect_words("uniform buffer", d, want, 4);
    }
    ng_desc_storage_buffer(d, 0x200001000ull, 0x1fe0000);
    {
        const uint32_t want[4] = { 0x00001000, 0x00000002, 0x1fe0000, 0x31016fac };
        expect_words("storage buffer", d, want, 4);
    }

    /* --- shader file --- */
    EXPECT(sizeof(struct ngs_header) == 64 && sizeof(struct ngs_binding) == 8);
    EXPECT(ng_shader_check(&fill, sizeof fill) == 0);
    EXPECT(ng_shader_check(&fill, sizeof fill - 4) == -3);
    EXPECT(ng_shader_binding(&fill.h, 1) == &fill.b[1] && ng_shader_binding(&fill.h, 2) == NULL);
    {
        __typeof__(fill) bad = fill;
        bad.h.magic = 0;
        EXPECT(ng_shader_check(&bad, sizeof bad) == -1);
        bad = fill, bad.h.wave_size = 16;
        EXPECT(ng_shader_check(&bad, sizeof bad) == -4);
        bad = fill, bad.h.table_user_word = 3;
        EXPECT(ng_shader_check(&bad, sizeof bad) == -6);
        bad = fill, bad.b[1].offset = 32; /* runs past table_bytes */
        EXPECT(ng_shader_check(&bad, sizeof bad) == -8);
        bad = fill, bad.b[1].binding = 0; /* not rising */
        EXPECT(ng_shader_check(&bad, sizeof bad) == -9);
        bad = fill, bad.b[1].type = 5; /* no such type */
        EXPECT(ng_shader_check(&bad, sizeof bad) == -8);
    }

    /* --- dispatch --- */
    uint32_t buf[128];
    struct ng_words w = { buf, buf + 128, 0 };
    /* code at 0x2_0010_0000, table at 0x2_0020_0100, 1920x1080 in 8x8 groups = 240 x 135 */
    EXPECT(ng_emit_dispatch(&w, &fill.h, 0x200100000ull, 0x200200100ull, ng_groups(1920, 8), ng_groups(1080, 8)) == 0);
    {
        const uint32_t want[] = {
            0xc0037600, 0x204, 0, 0, 0,                   /* COMPUTE_START_X/Y/Z      (0xb810) */
            0xc0037600, 0x207, 8, 8, 1,                   /* COMPUTE_NUM_THREAD_X/Y/Z (0xb81c) */
            0xc0027600, 0x20c, 0x02001000, 0,             /* COMPUTE_PGM_LO/HI        (0xb830) */
            0xc0027600, 0x212, 0x602c0001, 0x00000986,    /* COMPUTE_PGM_RSRC1/2      (0xb848) */
            0xc0017600, 0x215, 0,                         /* COMPUTE_RESOURCE_LIMITS  (0xb854) */
            0xc0017600, 0x228, 0,                         /* COMPUTE_PGM_RSRC3        (0xb8a0) */
            0xc0037600, 0x240, 0, 0, 0x00200100,          /* COMPUTE_USER_DATA_0..2   (0xb900) */
            0xc0027600, 0x216, 0xffffffff, 0xffffffff,    /* DESTINATION_EN_SE0/1     (0xb858) */
            0xc0027600, 0x219, 0, 0,                      /* DESTINATION_EN_SE2/3     (0xb864) */
            0xc0047600, 0x224, 0, 0, 0, 0,                /* COMPUTE_USER_ACCUM_0..3  (0xb890) */
            0xc0031500, 240, 135, 1, 0x8041,              /* DISPATCH_DIRECT, wave32 */
            0xc0004600, 0x407,                            /* EVENT_WRITE CS_PARTIAL_FLUSH */
        };
        const unsigned count = sizeof want / sizeof want[0];
        EXPECT((unsigned)(w.at - buf) == count && count <= NG_DISPATCH_MAX_WORDS);
        expect_words("dispatch", buf, want, count);
        /* the same with the flush asked for: the same words; without: the same words less the last two */
        uint32_t ex[128];
        struct ng_words wx = { ex, ex + 128, 0 };
        EXPECT(ng_emit_dispatch_ex(&wx, &fill.h, 0x200100000ull, 0x200200100ull, 240, 135, 1) == 0);
        EXPECT((unsigned)(wx.at - ex) == count);
        expect_words("dispatch_ex flush", ex, want, count);
        wx = (struct ng_words){ ex, ex + 128, 0 };
        EXPECT(ng_emit_dispatch_ex(&wx, &fill.h, 0x200100000ull, 0x200200100ull, 240, 135, 0) == 0);
        EXPECT((unsigned)(wx.at - ex) == count - 2 && ex[count - 3] == 0x8041);
        expect_words("dispatch_ex no flush", ex, want, count - 2);
        /* overflow without the flush: exactly the words less two fit */
        uint32_t fit[64] = { 0 };
        struct ng_words wf = { fit, fit + count - 2, 0 };
        EXPECT(ng_emit_dispatch_ex(&wf, &fill.h, 0x200100000ull, 0x200200100ull, 240, 135, 0) == 0 && !wf.overflow);
        wf = (struct ng_words){ fit, fit + count - 3, 0 };
        EXPECT(ng_emit_dispatch_ex(&wf, &fill.h, 0x200100000ull, 0x200200100ull, 240, 135, 0) == -2 && wf.overflow);
    }
    /* refusals: code not 256-aligned, table outside the 32-bit window, no groups; nothing is written */
    uint32_t *before = w.at;
    EXPECT(ng_emit_dispatch(&w, &fill.h, 0x200100010ull, 0x200200100ull, 1, 1) == -1);
    EXPECT(ng_emit_dispatch(&w, &fill.h, 0x200100000ull, 0x300200100ull, 1, 1) == -1);
    EXPECT(ng_emit_dispatch(&w, &fill.h, 0x200100000ull, 0x200200100ull, 0, 1) == -1);
    EXPECT(w.at == before && !w.overflow);
    /* a 64-wide wave shader has no wave32 bit */
    {
        struct ngs_header h64 = fill.h;
        h64.wave_size = 64;
        uint32_t b2[64];
        struct ng_words w2 = { b2, b2 + 64, 0 };
        EXPECT(ng_emit_dispatch(&w2, &h64, 0x200100000ull, 0x200200100ull, 1, 1) == 0 && w2.at[-3] == 0x41);
    }
    /* overflow: reported, nothing written past the end */
    {
        uint32_t small[20] = { 0 };
        struct ng_words w3 = { small, small + 10, 0 };
        EXPECT(ng_emit_dispatch(&w3, &fill.h, 0x200100000ull, 0x200200100ull, 1, 1) == -2);
        EXPECT(w3.overflow && w3.at == small && small[0] == 0 && small[10] == 0);
        ng_emit_barrier(&w3, 0, 1);
        EXPECT(w3.at == small);
    }

    /* --- barrier and wait --- */
    w = (struct ng_words){ buf, buf + 128, 0 };
    ng_emit_barrier(&w, 0x200300000ull, 7);
    {
        const uint32_t want[NG_BARRIER_WORDS] = {
            0xc0064900, 0x0000c52d, 0x20000000, 0x00300000, 2, 7, 0, 0,                 /* RELEASE_MEM */
            0xc0079300, 0x06000115, 0x00300000, 2, 7, 0, 0xffffffff, 0xffffffff, 0x40,  /* WAIT_REG_MEM64 */
        };
        EXPECT((unsigned)(w.at - buf) == NG_BARRIER_WORDS);
        expect_words("barrier", buf, want, NG_BARRIER_WORDS);
    }
    w = (struct ng_words){ buf, buf + 128, 0 };
    ng_emit_stamp(&w, 0x200300c00ull);
    {
        const uint32_t want[NG_STAMP_WORDS] = { 0xc0064900, 0x0000c52d, 0x60000000, 0x00300c00, 2, 0, 0, 0 };
        EXPECT((unsigned)(w.at - buf) == NG_STAMP_WORDS);
        expect_words("stamp", buf, want, NG_STAMP_WORDS);
    }
    w = (struct ng_words){ buf, buf + 128, 0 };
    ng_emit_wait(&w, 0x200300008ull, 3);
    {
        const uint32_t want[NG_WAIT_WORDS] = { 0xc0079300, 0x06000115, 0x00300008, 2, 3, 0, 0xffffffff, 0xffffffff, 0x40 };
        EXPECT((unsigned)(w.at - buf) == NG_WAIT_WORDS);
        expect_words("wait", buf, want, NG_WAIT_WORDS);
    }

    w = (struct ng_words){ buf, buf + 128, 0 };
    ng_emit_done(&w, 0x200300040ull, 9);
    {
        const uint32_t want[NG_DONE_WORDS] = { 0xc0064900, 0x0030c528, 0x20000000, 0x00300040, 2, 9, 0, 0 };
        EXPECT((unsigned)(w.at - buf) == NG_DONE_WORDS);
        expect_words("done", buf, want, NG_DONE_WORDS);
    }

    printf("%s gpu_test\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
