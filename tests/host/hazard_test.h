/* hazard_test.h - the stand-in GPU's check of NG's groups of passes (core/fsr3.c fsr3_emit, core/motion.c motion_emit).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Included by inject_test.c before the stand-in GPU. For every dispatch of a known shader (MOTION's and FSR3's, found
 * by its code address as the core places them) it reads the shader's own bindings from its .ngs file and the
 * addresses its table names, and keeps what the passes since the last barrier read and wrote. Two rules:
 *   - no pass reads what an earlier pass of the same group wrote (no barrier between: the L1 cache may hold the old
 *     lines, with or without a partial flush between them);
 *   - where no partial flush lies between two passes (they may run side by side), the later one writes nothing the
 *     earlier one read or wrote.
 * A sampled image is read; a storage image or buffer is read and written, unless the shader's own SPIR-V (the .spv
 * that tools/ngsc compiled into the .ngs beside it, made from the GLSL) shows that it only reads it: the binding is
 * declared readonly (NonWritable), or no store, image write or atomic of the module reaches it (hz_spirv_ro). A store
 * whose target cannot be traced to a binding counts as a write to every binding not declared readonly. Nothing is
 * listed by hand, so a binding that loses its readonly and is written is a write here too. A wrong group on the
 * console is a wrong picture or a GPU fault: here a count.
 */

#define HZ_MAX_SHADERS 40
#define HZ_MAX_GROUP   64
#define HZ_MAX_ACC     12

static struct hz_shader {
    uint32_t code_at;  /* the low 21 bits of its code address */
    uint32_t ro;       /* bindings declared readonly (bit = binding) */
    struct ngs_header h;
    struct ngs_binding b[16];
    char name[32];
} hz_sh[HZ_MAX_SHADERS];
static int hz_n;

struct hz_acc {
    uint64_t lo, hi;
    uint8_t read, write;
};
static struct hz_pass {
    struct hz_acc a[HZ_MAX_ACC];
    int n, flushed, shader;
} hz_group[HZ_MAX_GROUP];
static int hz_group_n;
static int hz_hazards, hz_side_by_side, hz_side_motion, hz_side_resolves, hz_known;
static char hz_first[160]; /* the first hazard, for the log */

/* the bindings (bit = binding, set 0) a SPIR-V module only reads: declared NonWritable (on the variable, or on every
 * member of its block), or reached by no write. -1: not a SPIR-V module this reader knows */
#define HZ_SPV_IDS 65536
static int64_t hz_spirv_ro(const char *path)
{
    static uint32_t w[1 << 20];
    static int32_t base[HZ_SPV_IDS], binding[HZ_SPV_IDS], ptr_to[HZ_SPV_IDS], elem[HZ_SPV_IDS], members[HZ_SPV_IDS];
    static uint8_t nonwritable[HZ_SPV_IDS], written[HZ_SPV_IDS], member_nw[HZ_SPV_IDS];
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    const size_t n = fread(w, 4, sizeof w / 4, f);
    fclose(f);
    if (n < 5 || w[0] != 0x07230203u || w[3] > HZ_SPV_IDS)
        return -1;
    for (uint32_t i = 0; i < w[3]; i++)
        base[i] = binding[i] = ptr_to[i] = elem[i] = -1, members[i] = 0, nonwritable[i] = written[i] = member_nw[i] = 0;
    int untraced = 0;
    /* the module's instructions in order: SPIR-V defines every id before an instruction of a function uses it */
    for (size_t i = 5; i < n;) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        const uint32_t *a = &w[i + 1];
        if (wc == 0 || i + wc > n)
            return -1;
#define HZ_ID(x) ((x) < HZ_SPV_IDS ? (x) : 0)
        if (op == 71 && wc >= 3) { /* OpDecorate: Binding 33, NonWritable 24 */
            if (a[1] == 33 && wc >= 4)
                binding[HZ_ID(a[0])] = (int32_t)a[2];
            if (a[1] == 24)
                nonwritable[HZ_ID(a[0])] = 1;
        } else if (op == 72 && wc >= 4 && a[2] == 24) { /* OpMemberDecorate NonWritable */
            member_nw[HZ_ID(a[0])]++;
        } else if (op == 30) { /* OpTypeStruct */
            members[HZ_ID(a[0])] = (int32_t)wc - 2;
        } else if ((op == 28 || op == 29) && wc >= 3) { /* OpTypeArray, OpTypeRuntimeArray */
            elem[HZ_ID(a[0])] = (int32_t)a[1];
        } else if (op == 32 && wc >= 4) { /* OpTypePointer */
            ptr_to[HZ_ID(a[0])] = (int32_t)a[2];
        } else if (op == 59 && wc >= 4) { /* OpVariable */
            base[HZ_ID(a[1])] = (int32_t)a[1];
        } else if ((op == 65 || op == 66 || op == 67 || op == 83 || op == 61 || op == 60) && wc >= 4) {
            /* access chains, OpCopyObject, OpLoad (an image), OpImageTexelPointer: what they point into */
            base[HZ_ID(a[1])] = base[HZ_ID(a[2])];
        } else if (op == 62 || op == 63 || op == 228 || op == 99) {
            /* OpStore, OpCopyMemory, OpAtomicStore: the pointer first; OpImageWrite: the image first */
            if (base[HZ_ID(a[0])] >= 0)
                written[HZ_ID(base[HZ_ID(a[0])])] = 1;
            else
                untraced = 1;
        } else if ((op >= 229 && op <= 242) || op == 5614 || op == 5615 || op == 6035) {
            /* the atomics that write: the pointer third */
            if (wc >= 4 && base[HZ_ID(a[2])] >= 0)
                written[HZ_ID(base[HZ_ID(a[2])])] = 1;
            else
                untraced = 1;
        } else if (op == 57) { /* OpFunctionCall: -Os inlines all; a call left would hide its stores */
            untraced = 1;
        }
#undef HZ_ID
        i += wc;
    }
    int64_t ro = 0;
    for (uint32_t v = 0; v < w[3]; v++) {
        if (base[v] != (int32_t)v || binding[v] < 0 || binding[v] > 31)
            continue;
        /* the variable's type: a pointer to (an array of) a block or an image */
        int32_t t = -1;
        for (size_t i = 5; i < n && t < 0; i += w[i] >> 16)
            if ((w[i] & 0xffff) == 59 && w[i + 2] == v)
                t = w[i + 1] < HZ_SPV_IDS ? ptr_to[w[i + 1]] : -1;
        for (int k = 0; k < 4 && t >= 0 && elem[t] >= 0; k++)
            t = elem[t];
        const int block_nw = t >= 0 && members[t] > 0 && member_nw[t] >= members[t];
        if (nonwritable[v] || block_nw || (!written[v] && !untraced))
            ro |= 1ll << binding[v];
    }
    return ro;
}

/* one generator's shaders as the core places them: in this order from `base`, each code on `align` */
static int hz_load(const char *flavour_dir, const char *gen, uint32_t base, uint32_t align, const char *const *names)
{
    uint32_t at = base;
    for (int i = 0; names[i]; i++) {
        char path[512];
        snprintf(path, sizeof path, "%s/shaders/%s/%s.ngs", flavour_dir, gen, names[i]);
        FILE *f = fopen(path, "rb");
        if (!f || hz_n >= HZ_MAX_SHADERS) {
            printf("FAIL hazard_test: cannot read %s\n", path);
            if (f)
                fclose(f);
            return -1;
        }
        struct hz_shader *s = &hz_sh[hz_n++];
        memset(s, 0, sizeof *s);
        const size_t got = fread(&s->h, 1, sizeof s->h, f);
        const uint32_t count = s->h.binding_count;
        const size_t gotb = count <= 16 ? fread(s->b, sizeof s->b[0], count, f) : 0;
        fclose(f);
        if (got != sizeof s->h || s->h.magic != NGS_MAGIC || count > 16 || gotb != count) {
            printf("FAIL hazard_test: %s is no shader file of 16 bindings or fewer\n", path);
            return -1;
        }
        s->code_at = at;
        snprintf(path, sizeof path, "%s/shaders/%s/%s.spv", flavour_dir, gen, names[i]);
        const int64_t ro = hz_spirv_ro(path);
        if (ro < 0) {
            printf("FAIL hazard_test: cannot read the SPIR-V %s\n", path);
            return -1;
        }
        s->ro = (uint32_t)ro;
        snprintf(s->name, sizeof s->name, "%s/%s", gen, names[i]);
        at += (s->h.code_bytes + align - 1) & ~(align - 1);
    }
    return 0;
}

/* core_path: <build>/<flavour>/core/core.img */
static int hz_start(const char *core_path)
{
    char dir[400];
    snprintf(dir, sizeof dir, "%s", core_path);
    for (int k = 0; k < 2; k++) {
        char *slash = strrchr(dir, '/');
        if (!slash)
            return -1;
        *slash = 0;
    }
    /* core/motion.c SH_* from OFF_MOTION_CODE 0x58000 on MOTION_CODE_ALIGN 0x1000 */
    static const char *const motion[] = { "resolve", "snap", "clear", "prep", "keys", "write", "down", "up", "holes",
                                          "guard_ref", "guard_mask", "guard_grow", "guard_rec", "guard_apply", 0 };
    /* core/hdr.c: the resolve's 10-bit variant first at OFF_HDR_CODE 0x102000 (core/core.h) */
    static const char *const hdr[] = { "resolve_hdr", 0 };
    /* core/fsr3.c S_* from OFF_FSR3_CODE 0x140000 on 256 bytes */
    static const char *const fsr3[] = { "luma", "down", "search", "scale", "of_clear", "of_scatter", "of_resolve", "prep",
                                        "skeys", "swrite", "down4", "resolve", "clear", "up", "hud0", "hud1", "uimo0",
                                        "uimo1", 0 };
    hz_n = 0;
    if (hz_load(dir, "motion", 0x58000, 0x1000, motion) || hz_load(dir, "motion", 0x102000, 0x1000, hdr) ||
        hz_load(dir, "fsr3", 0x140000, 0x100, fsr3))
        return -1;
    /* the reader itself: what the GLSL says of a few bindings. MOTION's resolve: the snapshot, keys and field (3, 4, 5)
     * declared readonly, its frame (6) written, the UI state (9) only read; the Guard's last step writes its frame (5)
     * and only reads the guard buffer (2); FSR3's resolve: tags and masks (7, 9) readonly, its frame (8) written;
     * prep writes its maps (3, 4, 5); the HUD check's halves write the tags (3); UI motion's halves write the masks'
     * buffer (1: its tiles and lists) and the tags (3) */
    const uint32_t want_ro[][2] = { { 0, 0x238 }, { 13, 0x4 }, { 14 + 1 + 11, 0x280 } };
    const uint32_t want_w[][2] = { { 0, 0x40 }, { 13, 0x20 }, { 14 + 1 + 11, 0x100 }, { 14 + 1 + 7, 0x38 },
                                   { 14 + 1 + 14, 0x8 }, { 14 + 1 + 15, 0x8 }, { 14 + 1 + 16, 0xa }, { 14 + 1 + 17, 0xa } };
    for (int i = 0; i < 3; i++)
        if ((hz_sh[want_ro[i][0]].ro & want_ro[i][1]) != want_ro[i][1]) {
            printf("FAIL hazard_test: %s: bindings 0x%x not read-only (0x%x)\n", hz_sh[want_ro[i][0]].name, want_ro[i][1],
                   hz_sh[want_ro[i][0]].ro);
            return -1;
        }
    for (int i = 0; i < 8; i++)
        if (hz_sh[want_w[i][0]].ro & want_w[i][1]) {
            printf("FAIL hazard_test: %s: bindings 0x%x not written (0x%x)\n", hz_sh[want_w[i][0]].name, want_w[i][1],
                   hz_sh[want_w[i][0]].ro);
            return -1;
        }
    return 0;
}

/* an image descriptor's bytes in memory: tiled (64 KiB tiles of 128 x 128 four-byte texels) or rows */
static uint64_t hz_image_bytes(const uint32_t *d)
{
    const uint32_t w = ((d[2] & 0xfff) << 2 | d[1] >> 30) + 1, h = (d[2] >> 14 & 0x3fff) + 1, f = d[1] >> 20 & 0x1ff;
    const uint32_t texel = f == 71 ? 8 : f == 13 || f == 14 ? 2 : f == 1 ? 1 : 4;
    if ((d[3] & 0x01f00000) == 0x01b00000)
        return (uint64_t)((w + 127) / 128) * ((h + 127) / 128) * 0x10000;
    return (uint64_t)(d[4] ? d[4] + 1 : w) * texel * h;
}

static void hz_reset(void) { hz_group_n = 0; }
static void hz_barrier(void) { hz_group_n = 0; }
static void hz_flush(void)
{
    for (int i = 0; i < hz_group_n; i++)
        hz_group[i].flushed = 1;
}

static int hz_overlap(const struct hz_acc *x, const struct hz_acc *y) { return x->lo < y->hi && y->lo < x->hi; }

static void hz_dispatch(uint64_t code, const uint32_t *user)
{
    const uint32_t at = (uint32_t)(code & 0x1fffff);
    int k = -1;
    for (int i = 0; i < hz_n && k < 0; i++)
        if (hz_sh[i].code_at == at)
            k = i;
    if (k < 0)
        return; /* not MOTION's or FSR3's: every other pass of NG is behind barriers of its own */
    const struct hz_shader *s = &hz_sh[k];
    struct hz_pass p = { .n = 0, .flushed = 0, .shader = k };
    const uint8_t *table = (const uint8_t *)(uintptr_t)(0x200000000ull | user[s->h.table_user_word]);
    for (uint32_t i = 0; i < s->h.binding_count && p.n < HZ_MAX_ACC; i++) {
        const struct ngs_binding *b = &s->b[i];
        const uint32_t *d = (const uint32_t *)(table + b->offset);
        struct hz_acc a = { 0, 0, 1, 0 };
        if (b->type == NGS_UNIFORM_BUFFER)
            continue; /* the pass's own block */
        if (b->type == NGS_SAMPLED_IMAGE || b->type == NGS_STORAGE_IMAGE) {
            a.lo = (uint64_t)d[0] << 8 | (uint64_t)(d[1] & 0xff) << 40;
            a.hi = a.lo + hz_image_bytes(d);
            a.write = b->type == NGS_STORAGE_IMAGE && !(s->ro >> b->binding & 1);
        } else {
            a.lo = d[0] | (uint64_t)(d[1] & 0xffff) << 32;
            a.hi = a.lo + d[2];
            a.write = !(s->ro >> b->binding & 1);
        }
        if (a.lo)
            p.a[p.n++] = a;
    }
    hz_known++;
    for (int g = 0; g < hz_group_n; g++) {
        const struct hz_pass *e = &hz_group[g];
        for (int i = 0; i < e->n; i++)
            for (int j = 0; j < p.n; j++) {
                const struct hz_acc *x = &e->a[i], *y = &p.a[j];
                if (!hz_overlap(x, y))
                    continue;
                const char *why = x->write && y->read ? "reads what it wrote" :
                                  !e->flushed && y->write ? "writes beside it what it uses" : 0;
                if (why) {
                    if (!hz_hazards)
                        snprintf(hz_first, sizeof hz_first, "%s %s: %s, no barrier between", s->name, why,
                                 hz_sh[e->shader].name);
                    hz_hazards++;
                }
            }
    }
    if (hz_group_n > 0 && !hz_group[hz_group_n - 1].flushed) {
        hz_side_by_side++;
        hz_side_motion += strncmp(s->name, "motion/", 7) == 0;
        /* MOTION's pair (c): two resolves at a scene change (core/motion.c beside) */
        hz_side_resolves += strncmp(s->name, "motion/resolve", 14) == 0 &&
                            strncmp(hz_sh[hz_group[hz_group_n - 1].shader].name, "motion/resolve", 14) == 0;
    }
    if (hz_group_n < HZ_MAX_GROUP)
        hz_group[hz_group_n++] = p;
}
