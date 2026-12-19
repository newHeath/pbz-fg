/* pbz_rdg_mvview.inc - UE5 TSR VelocityFlatten + ClosestDepth extractor for PPSA34579 (v0.3, unclamped TSR velocity with Motion Blur OFF).
 * Works with in-game Motion Blur COMPLETELY OFF (zero visual motion blur on real frames):
 *   1. Hooks CreateTexture(0xdb1360) call sites:
 *        0x23b353a -> TSR.ClosestDepthTexture  (2720x1532, R16G16_SFLOAT, fmt 29)
 *        0x23b46b7 -> MotionBlur.VelocityFlatten (2720x1532, R11G11B10_FLOAT, fmt 36)
 *   2. Forces Motion Blur OFF (r.MotionBlur.Amount = 0.0, r.MotionBlur.Max = -1.0) via the CVar shadow pair.
 *        With Motion Blur Off, GetVelocityFlattenParameters() returns 0, the dynamic scale in PASS 0
 *        falls back to 1.0, and the FG uses the unclamped TSR velocity. The old Motion Blur Low path
 *        is attenuated (mbsx ~78, dynamic scale ~17.4) and is deprecated in v0.3.
 *        Do NOT hook 0x23b47c0: it injected bogus idle/pan offsets.
 *   3. Once gameplay starts (ok_d), atomically patches 0x23b45d4 (jne -> jmp +4, 0x04eb) so
 *        FTSRDilateVelocityCS always writes MotionBlur.VelocityFlatten even when Motion Blur = OFF,
 *        while the caller's AddMotionBlurPass stays completely skipped!
 *   4. Sets ERDGTextureFlags::MultiFrame (flags | 1), arms RDG pool (3500) + TransientAllocator=0
 *        in gameplay, and pins FRHITexture::NumRefs (+0x08) to prevent GPU page faults.
 */
extern "C" int msync(void *addr, size_t len, int flags);
extern "C" void ps5vk_gta6_set_raw_view(VkImageView view, const uint32_t *words);

#define PBZ_CREATE_TEX_VA    (GAME_BASE + 0x9b1360ull)  /* 0xdb1360 */
#define PBZ_CALL_DEPTH_VA    (GAME_BASE + 0x1fb353aull) /* 0x23b353a: TSR.ClosestDepthTexture */
#define PBZ_BRANCH_VF_VA     (GAME_BASE + 0x1fb45d4ull) /* 0x23b45d4: jne +1005 (bOutputVelocityFlatten) */
#define PBZ_CALL_VEL_VA      (GAME_BASE + 0x1fb46b7ull) /* 0x23b46b7: MotionBlur.VelocityFlatten */
#define PBZ_CALL_MBP_VA      (GAME_BASE + 0x1fb47c0ull) /* 0x23b47c0: call GetVelocityFlattenParameters */
#define PBZ_GET_MBP_VA       (GAME_BASE + 0x1f64b20ull) /* 0x2364b20: GetVelocityFlattenParameters target */
#define PBZ_TSR_ASYNC_CVAR_VA (GAME_BASE + 0xbdb42d0ull)
#define PBZ_MB_AMOUNT_CVAR_VA (GAME_BASE + 0xbe623f0ull) /* 0xc2623f0: r.MotionBlur.Amount (stock 0.100) */
#define PBZ_MB_MAX_CVAR_VA   (GAME_BASE + 0xbe62408ull)  /* 0xc262408: r.MotionBlur.Max (stock -1.000) */
#define PBZ_RTPOOL_CVAR_VA   (GAME_BASE + 0xbc2fb50ull) /* 0xc02fb50: r.RenderTargetPoolMin */
#define PBZ_MAXSP_CVAR_VA    (GAME_BASE + 0xbe3e810ull) /* 0xc23e810: r.DynamicRes.MaxScreenPercentage */
#define PBZ_MAXFPS_CVAR_VA   (GAME_BASE + 0xbe73058ull) /* 0xc273058: t.MaxFPS */
#define PBZ_SYNCINT_CVAR_VA  (GAME_BASE + 0xbced820ull) /* 0xc0ed820: rhi.SyncInterval */
#define PBZ_RDG_TRANS_VAR_VA (GAME_BASE + 0xbb3a22cull) /* 0xbf3a22c: r.RDG.TransientAllocator */
#define PBZ_CAVE_STUBS_VA    (GAME_BASE + 0x905f300ull) /* 0x945f300: 256B free .text cave */

typedef void *(*pbz_create_tex_fn)(void *gb, const void *desc, const uint16_t *name, uint32_t flags);

static volatile uint64_t g_mv_seq = 0;
static volatile uint64_t g_mv_calls = 0;
static volatile uint64_t g_mv_cuts = 0, g_mv_cuts_flag = 0, g_mv_cuts_fov = 0;
static uint32_t g_mv_words[3][8] = {};
static bool g_mv_ready = false;
static VkImageView g_mv_views[3] = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};

static void *volatile g_pbz_tex[2] = {nullptr, nullptr}; /* 0=ClosestDepth, 1=VelocityFlatten */
static volatile uint32_t g_pbz_hit_cnt[2] = {0, 0};
static volatile uint32_t g_pbz_dump_cnt = 0;
static volatile uint64_t g_pbz_last_vb = 0, g_pbz_last_db = 0;
static volatile uint32_t g_pbz_vb_chg = 0, g_pbz_db_chg = 0;
static volatile uint32_t g_pbz_last_h1 = 0;
static volatile uint32_t g_pbz_cur_w = 2720, g_pbz_cur_h = 1532;
static uint64_t g_pbz_pinned[32] = {};
static uint32_t g_pbz_pin_cnt = 0;
static uint32_t g_pbz_rhi_hdr[6] = {};
static volatile uint32_t g_pbz_mv_mode = 6; /* default mode 6: -X, -Y, 2.0x (stock VF is 0.5 * Amount) */
static volatile bool g_pbz_rdg_armed = false;
static volatile bool g_pbz_simple = false;
static volatile bool g_pbz_conf = true, g_pbz_conf_agg = true; /* v0.3: aggressive fallback required/default ON */
static volatile float g_pbz_mb_sx = 0.0f, g_pbz_mb_sy = 0.0f;

static void pbz_pin_rhi(uint64_t rhi)
{
    for (uint32_t i = 0; i < g_pbz_pin_cnt; i++)
        if (g_pbz_pinned[i] == rhi)
            return;
    if (g_pbz_pin_cnt >= 32u)
        return;
    volatile int32_t *rc = (volatile int32_t *)(uintptr_t)(rhi + 8ull);
    int32_t cur = *rc;
    if (g_pbz_pin_cnt == 0)
        memcpy(g_pbz_rhi_hdr, (const void *)(uintptr_t)rhi, sizeof(g_pbz_rhi_hdr));
    if (cur >= 1 && cur <= 64)
    {
        __atomic_fetch_add((int32_t *)(uintptr_t)(rhi + 8ull), 1, __ATOMIC_RELAXED);
        g_pbz_pinned[g_pbz_pin_cnt++] = rhi;
    }
}

static bool pbz_ptr_ok(uint64_t p, size_t len)
{
    if (p < 0x1000000000ull || p >= 0x20000000000ull || (p & 3ull) != 0)
        return false;
    uintptr_t pg0 = (uintptr_t)p & ~uintptr_t(0x3fff);
    uintptr_t pg1 = ((uintptr_t)p + len - 1) & ~uintptr_t(0x3fff);
    if (msync((void *)pg0, 0x4000, 0) != 0)
        return false;
    if (pg1 != pg0 && msync((void *)pg1, 0x4000, 0) != 0)
        return false;
    return true;
}

/* UE5 TAutoConsoleVariable<float>: +0x10 points at the Game/Render thread value pair. */
static float pbz_cvar_float(uint64_t cvar_va)
{
    const uint64_t shadow = *(const volatile uint64_t *)(uintptr_t)(cvar_va + 16ull);
    if (!pbz_ptr_ok(shadow, 8))
        return -1.0f;
    return *(const volatile float *)(uintptr_t)shadow;
}

static void pbz_set_cvar_float(uint64_t cvar_va, float value)
{
    const uint64_t shadow = *(const volatile uint64_t *)(uintptr_t)(cvar_va + 16ull);
    if (!pbz_ptr_ok(shadow, 8))
        return;
    volatile float *fv = (volatile float *)(uintptr_t)shadow;
    if (fv[0] != value)
        fv[0] = value;
    if (fv[1] != value)
        fv[1] = value;
}

static bool pbz_extract_tsharp(void *rdg_tex, uint32_t want_fmt, uint32_t out_w[8])
{
    const uint64_t tva = (uint64_t)(uintptr_t)rdg_tex;
    if (!pbz_ptr_ok(tva, 64))
        return false;
    /* FRDGTexture +0x10 is FRHITexture* (verified live: tex[2] -> +0x80 = T#) */
    const uint64_t rhi = *(const volatile uint64_t *)(uintptr_t)(tva + 0x10ull);
    if (!pbz_ptr_ok(rhi, 512))
        return false;
    const uint32_t *u32 = (const uint32_t *)(uintptr_t)rhi;
    for (int pass = 0; pass < 2; pass++)
    {
        const int dw_beg = (pass == 0) ? 32 : 16;
        const int dw_end = (pass == 0) ? 34 : 128;
        for (int dw = dw_beg; dw + 8 <= dw_end; dw += 2)
        {
            const uint32_t *d = u32 + dw;
            const uint32_t tp = d[3] >> 28;
            if (tp != 9u && tp != 10u)
                continue;
            const uint64_t base_a = ((uint64_t)d[0] << 8) | ((uint64_t)(d[1] & 0xffu) << 40);
            const uint32_t w = (((d[2] & 0x3fffu) << 2) | (d[1] >> 30)) + 1u;
            const uint32_t h = ((d[2] >> 14) & 0xffffu) + 1u;
            const uint32_t fmt = (d[1] >> 20) & 0x1ffu;
            if ((base_a & 0xfffull) == 0 && base_a >= 0x1000000000ull && base_a < 0x20000000000ull &&
                w >= 1280u && w <= 2816u && h >= 720u && h <= 1584u &&
                (want_fmt == 0u || fmt == want_fmt))
            {
                pbz_pin_rhi(rhi);
                memcpy(out_w, d, 32);
                return true;
            }
        }
    }
    return false;
}

static void *pbz_wrap_common(int slot, void *gb, const void *desc, const uint16_t *name, uint32_t flags)
{
    pbz_create_tex_fn orig_create = (pbz_create_tex_fn)(uintptr_t)PBZ_CREATE_TEX_VA;
    void *tex = orig_create(gb, desc, name, flags | 1u);
    __atomic_fetch_add(&g_pbz_hit_cnt[slot], 1, __ATOMIC_RELAXED);
    if (tex)
        __atomic_store_n(&g_pbz_tex[slot], tex, __ATOMIC_RELEASE);
    return tex;
}

static void *pbz_wrap_depth(void *gb, const void *desc, const uint16_t *name, uint32_t flags)
{
    return pbz_wrap_common(0, gb, desc, name, flags);
}
static void *pbz_wrap_vel(void *gb, const void *desc, const uint16_t *name, uint32_t flags)
{
    /* Bump Extent.Y by +2 (e.g. 1532 -> 1534) so FRenderTargetPool never reuses VelocityFlatten for SceneColor! */
    uint8_t dcopy[96];
    memcpy(dcopy, desc, sizeof(dcopy));
    int32_t eh = 0;
    memcpy(&eh, dcopy + 0x28, 4);
    if (eh >= 720 && eh <= 1580)
    {
        eh += 2;
        memcpy(dcopy + 0x28, &eh, 4);
    }
    return pbz_wrap_common(1, gb, dcopy, name, flags);
}

struct pbz_mb_ret { float sx, sy, maxv; };
static struct pbz_mb_ret pbz_wrap_mb_params(void *view)
{
    typedef struct pbz_mb_ret (*fn_t)(void *);
    fn_t orig = (fn_t)(uintptr_t)PBZ_GET_MBP_VA;
    struct pbz_mb_ret r = orig(view);
    g_pbz_mb_sx = r.sx;
    g_pbz_mb_sy = r.sy;
    return r;
}

/* The game's VelocityScale is (W*0.25, -H*0.25) * MotionBlurTimeScale * Amount.  The stored polar
 * length is therefore 0.5 * TimeScale * Amount times the true pixel displacement.  Recover the true
 * pixel displacement by multiplying by (W/2)/|sx|, which adapts to the per-frame MotionBlurTimeScale. */
static float pbz_dynamic_mv_scale(uint32_t rw, uint32_t rh)
{
    const float sx = g_pbz_mb_sx;
    const float sy = g_pbz_mb_sy;
    float s = 0.0f;
    if (sx > 1.0f && rw > 0u)
        s = (0.5f * (float)rw) / sx;
    if (sy != 0.0f && rh > 0u)
    {
        const float asy = sy < 0.0f ? -sy : sy;
        const float sy_s = (0.5f * (float)rh) / asy;
        s = (s > 0.0f) ? 0.5f * (s + sy_s) : sy_s;
    }
    if (!(s > 0.1f && s < 64.0f))
        s = 1.0f;
    return s;
}

static void pbz_patch_call_via_cave(uintptr_t call_va, uintptr_t stub_va, uintptr_t target_fn)
{
    uint8_t *s = (uint8_t *)stub_va;
    s[0] = 0xff; s[1] = 0x25; s[2] = 0; s[3] = 0; s[4] = 0; s[5] = 0;
    memcpy(s + 6, &target_fn, 8);

    int32_t rel = (int32_t)((intptr_t)stub_va - (intptr_t)(call_va + 5));
    uint8_t *c = (uint8_t *)call_va;
    c[0] = 0xe8;
    memcpy(c + 1, &rel, 4);
}

static bool mv_snapshot(uint32_t words[3][8], uint64_t in[22])
{
    memset(in, 0, 22 * sizeof(uint64_t));
    for (int tries = 0; tries < 4; tries++)
    {
        const uint64_t s1 = __atomic_load_n(&g_mv_seq, __ATOMIC_ACQUIRE);
        if ((s1 & 1u) != 0 || s1 == 0)
            return false;
        memcpy(words, g_mv_words, sizeof(g_mv_words));
        const uint64_t s2 = __atomic_load_n(&g_mv_seq, __ATOMIC_ACQUIRE);
        if (s1 == s2)
            return words[0][0] != 0 && words[1][0] != 0;
    }
    return false;
}

static VkImageView mv_dummy_view(VkDevice device, VmaAllocator allocator, VkFormat format)
{
    VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {8, 8, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo aci = {};
    aci.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation alloc = VK_NULL_HANDLE;
    VkResult r = vmaCreateImage(allocator, &ici, &aci, &image, &alloc, nullptr);
    VkImageView view = VK_NULL_HANDLE;
    if (r == VK_SUCCESS)
    {
        VkImageViewCreateInfo vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = image;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = format;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCreateImageView(device, &vci, nullptr, &view);
    }
    return view;
}

static void mvview_init(VkDevice device, VmaAllocator allocator)
{
    const char *const L = "/data/pbz-worker.txt";
    /* VelocityFlatten = R11G11B10_FLOAT (fmt 36), ClosestDepth = R16G16_SFLOAT (fmt 29) */
    g_mv_views[0] = mv_dummy_view(device, allocator, VK_FORMAT_B10G11R11_UFLOAT_PACK32);
    g_mv_views[1] = mv_dummy_view(device, allocator, VK_FORMAT_R16G16_SFLOAT);
    g_mv_views[2] = mv_dummy_view(device, allocator, VK_FORMAT_R16G16B16A16_SFLOAT);
    if (!g_mv_views[0] || !g_mv_views[1] || !g_mv_views[2])
        return;

    pbz_patch_call_via_cave(PBZ_CALL_DEPTH_VA, PBZ_CAVE_STUBS_VA + 0x00u, (uintptr_t)pbz_wrap_depth);
    pbz_patch_call_via_cave(PBZ_CALL_VEL_VA,   PBZ_CAVE_STUBS_VA + 0x20u, (uintptr_t)pbz_wrap_vel);
    pbz_patch_call_via_cave(PBZ_CALL_MBP_VA,   PBZ_CAVE_STUBS_VA + 0x40u, (uintptr_t)pbz_wrap_mb_params);
    g_mv_ready = true;
    flog(L, "pbz-rdg: hooked ClosestDepth (0x23b353a) + VelocityFlatten (0x23b46b7); forcing TSR AsyncCompute=0 + Motion Blur Off (unclamped TSR velocity)\n");
}

static void mvview_on_flip(uint64_t)
{
    uint32_t h0 = __atomic_load_n(&g_pbz_hit_cnt[0], __ATOMIC_RELAXED);
    uint32_t h1 = __atomic_load_n(&g_pbz_hit_cnt[1], __ATOMIC_RELAXED);
    void *dtex = __atomic_load_n(&g_pbz_tex[0], __ATOMIC_ACQUIRE);
    void *vtex = __atomic_load_n(&g_pbz_tex[1], __ATOMIC_ACQUIRE);
    uint32_t dw[8] = {}, vw[8] = {};
    const bool ok_d = dtex && pbz_extract_tsharp(dtex, 29u, dw);
    const bool ok_v = vtex && pbz_extract_tsharp(vtex, 36u, vw); /* MotionBlur.VelocityFlatten: 10_11_11_FLOAT (fmt 36) */
    if (ok_d)
    {
        g_pbz_cur_w = (((dw[2] & 0x3fffu) << 2) | (dw[1] >> 30)) + 1u;
        g_pbz_cur_h = ((dw[2] >> 14) & 0xffffu) + 1u;
    }

    /* Arm RDG pool + force VelocityFlatten ON (even with Motion Blur OFF!) only once gameplay ClosestDepth is live */
    if (ok_d && !g_pbz_rdg_armed)
    {
        const uint64_t db = ((uint64_t)dw[0] << 8) | ((uint64_t)(dw[1] & 0xffu) << 40);
        if (pbz_ptr_ok(db, 0x4000))
        {
            g_pbz_rdg_armed = true;
            const uint64_t rt_shadow = *(const volatile uint64_t *)(uintptr_t)(PBZ_RTPOOL_CVAR_VA + 16ull);
            if (pbz_ptr_ok(rt_shadow, 8))
            {
                volatile int32_t *rtv = (volatile int32_t *)(uintptr_t)rt_shadow;
                rtv[0] = 3500;
                rtv[1] = 3500;
            }
            volatile int32_t *rv = (volatile int32_t *)(uintptr_t)PBZ_RDG_TRANS_VAR_VA;
            *rv = 0;
            /* Keep TSR velocity flatten on the main graphics DCB so it is frame-synchronous. */
            pbz_set_cvar_float(PBZ_TSR_ASYNC_CVAR_VA, 0.0f);
            pbz_set_cvar_float(PBZ_MB_AMOUNT_CVAR_VA, 0.0f);
            pbz_set_cvar_float(PBZ_MB_MAX_CVAR_VA, -1.0f);
            __sync_synchronize();
            /* Single atomic 16-bit write at 0x23b45d4: jne +1005 (0f 85 ..) -> jmp +4 (eb 04) into VelocityFlatten */
            __atomic_store_n((uint16_t *)(uintptr_t)PBZ_BRANCH_VF_VA, (uint16_t)0x04ebu, __ATOMIC_RELEASE);
            flog("/data/pbz-worker.txt", "pbz-rdg: armed RDG pool (3500) + TransientAllocator=0 + forced VelocityFlatten + TSR AsyncCompute=0 + MB forced Off\n");
            return;
        }
    }

    bool chg_now = false;
    if (g_pbz_rdg_armed && ok_d && ok_v && h1 != g_pbz_last_h1)
    {
        const uint64_t vb = ((uint64_t)vw[0] << 8) | ((uint64_t)(vw[1] & 0xffu) << 40);
        const uint64_t db = ((uint64_t)dw[0] << 8) | ((uint64_t)(dw[1] & 0xffu) << 40);
        if (pbz_ptr_ok(vb, 0x4000) && pbz_ptr_ok(db, 0x4000))
        {
            g_pbz_last_h1 = h1;
            if (g_pbz_last_vb && g_pbz_last_vb != vb) { g_pbz_vb_chg++; chg_now = true; }
            if (g_pbz_last_db && g_pbz_last_db != db) { g_pbz_db_chg++; chg_now = true; }
            g_pbz_last_vb = vb;
            g_pbz_last_db = db;

            const uint64_t s = g_mv_seq;
            __atomic_store_n(&g_mv_seq, s + 1, __ATOMIC_RELEASE);
            memcpy(g_mv_words[0], vw, 32); /* motion: MotionBlur.VelocityFlatten (10_11_11_FLOAT, unclamped, Motion Blur Off) */
            memcpy(g_mv_words[1], dw, 32); /* depth:  TSR.ClosestDepthTexture (16_16_FLOAT) */
            __atomic_store_n(&g_mv_seq, s + 2, __ATOMIC_RELEASE);
            __atomic_fetch_add(&g_mv_calls, 1, __ATOMIC_RELAXED);
        }
    }

    (void)chg_now;
}

static void mvview_poll(void)
{
    {
        struct stat st;
        g_pbz_simple = stat("/data/pbz-simple", &st) == 0;
        /* v0.3: the unclamped TSR field still has low-confidence pixels; the aggressive
           nearest-real fallback is required. Default ON; /data/pbz-conf-off disables it. */
        g_pbz_conf_agg = stat("/data/pbz-conf-off", &st) != 0;
        g_pbz_conf = g_pbz_conf_agg;
    }
    if (g_mv_calls > 60ull)
    {
        const uint64_t fps_shadow = *(const volatile uint64_t *)(uintptr_t)(PBZ_MAXFPS_CVAR_VA + 16ull);
        if (pbz_ptr_ok(fps_shadow, 8))
        {
            volatile float *fv = (volatile float *)(uintptr_t)fps_shadow;
            if (fv[0] != 0.0f) fv[0] = 0.0f;
            if (fv[1] != 0.0f) fv[1] = 0.0f;
        }
        const uint64_t si_shadow = *(const volatile uint64_t *)(uintptr_t)(PBZ_SYNCINT_CVAR_VA + 16ull);
        if (pbz_ptr_ok(si_shadow, 8))
        {
            volatile int32_t *siv = (volatile int32_t *)(uintptr_t)si_shadow;
            if (siv[0] != 1) siv[0] = 1;
            if (siv[1] != 1) siv[1] = 1;
        }
        pbz_set_cvar_float(PBZ_TSR_ASYNC_CVAR_VA, 0.0f);
            pbz_set_cvar_float(PBZ_MB_AMOUNT_CVAR_VA, 0.0f);
            pbz_set_cvar_float(PBZ_MB_MAX_CVAR_VA, -1.0f);
    }
    FILE *fp = fopen("/data/pbz-mv-mode", "r");
    if (fp)
    {
        int m = 0;
        if (fscanf(fp, "%d", &m) == 1 && m >= 0 && m <= 31)
            g_pbz_mv_mode = (uint32_t)m;
        fclose(fp);
    }
    FILE *rp = fopen("/data/pbz-res", "r");
    if (rp)
    {
        float pct = 0.0f;
        if (fscanf(rp, "%f", &pct) == 1 && pct >= 45.0f && pct <= 100.0f)
        {
            const uint64_t sp_shadow = *(const volatile uint64_t *)(uintptr_t)(PBZ_MAXSP_CVAR_VA + 16ull);
            if (pbz_ptr_ok(sp_shadow, 8))
            {
                volatile float *spv = (volatile float *)(uintptr_t)sp_shadow;
                spv[0] = pct;
                spv[1] = pct;
            }
        }
        fclose(rp);
    }
    if (g_mv_calls > 10ull && (g_pbz_dump_cnt == 0u || (g_pbz_hit_cnt[1] - g_pbz_dump_cnt) >= 150u))
    {
        g_pbz_dump_cnt = g_pbz_hit_cnt[1] ? g_pbz_hit_cnt[1] : 1u;
        void *dtex = __atomic_load_n(&g_pbz_tex[0], __ATOMIC_ACQUIRE);
        void *vtex = __atomic_load_n(&g_pbz_tex[1], __ATOMIC_ACQUIRE);
        uint32_t dw[8] = {}, vw[8] = {};
        const bool ok_d = dtex && pbz_extract_tsharp(dtex, 29u, dw);
        const bool ok_v = vtex && pbz_extract_tsharp(vtex, 36u, vw);
        FILE *fp = fopen("/data/pbz-rdg.txt", "w");
        if (fp)
        {
            fprintf(fp, "PBZ RDG VF-DynScale: hits=(depth=%u, vel=%u) ok=(%d, %d) calls=%llu chg=(v=%u, d=%u) pins=%u mode=%u mb=(%.2f,%.2f) mbsx=%.1f mbsy=%.1f mv=%.3f rect=%ux%u\n",
                    __atomic_load_n(&g_pbz_hit_cnt[0], __ATOMIC_RELAXED), __atomic_load_n(&g_pbz_hit_cnt[1], __ATOMIC_RELAXED),
                    (int)ok_d, (int)ok_v, (unsigned long long)g_mv_calls,
                    g_pbz_vb_chg, g_pbz_db_chg, g_pbz_pin_cnt, g_pbz_mv_mode,
                    pbz_cvar_float(PBZ_MB_AMOUNT_CVAR_VA), pbz_cvar_float(PBZ_MB_MAX_CVAR_VA),
                    g_pbz_mb_sx, g_pbz_mb_sy, pbz_dynamic_mv_scale(g_pbz_cur_w, g_pbz_cur_h),
                    g_pbz_cur_w, g_pbz_cur_h);
            if (ok_v)
            {
                const uint64_t vb = ((uint64_t)vw[0] << 8) | ((uint64_t)(vw[1] & 0xffu) << 40);
                const uint32_t w = (((vw[2] & 0x3fffu) << 2) | (vw[1] >> 30)) + 1u;
                const uint32_t h = ((vw[2] >> 14) & 0xffffu) + 1u;
                fprintf(fp, "  VelocityFlatten: base=%#llx %ux%u fmt=%u sw=%u tp=%u dsel=%#x dcc=%u\n",
                        (unsigned long long)vb, w, h, (vw[1] >> 20) & 0x1ffu, (vw[3] >> 20) & 0x1fu, vw[3] >> 28, vw[3] & 0xfffu, (vw[6] >> 28) & 1u);
            }
            if (ok_d)
            {
                const uint64_t db = ((uint64_t)dw[0] << 8) | ((uint64_t)(dw[1] & 0xffu) << 40);
                const uint32_t w = (((dw[2] & 0x3fffu) << 2) | (dw[1] >> 30)) + 1u;
                const uint32_t h = ((dw[2] >> 14) & 0xffffu) + 1u;
                fprintf(fp, "  ClosestDepth:    base=%#llx %ux%u fmt=%u sw=%u dsel=%#x dcc=%u\n",
                        (unsigned long long)db, w, h, (dw[1] >> 20) & 0x1ffu, (dw[3] >> 20) & 0x1fu, dw[3] & 0xfffu, (dw[6] >> 28) & 1u);
            }
            fclose(fp);
        }
    }
}
static void mvview_record(VkCommandBuffer, uint64_t, uint64_t) {}
static void mvview_after_chain(uint64_t, bool, bool, int, uint64_t) {}
template <typename T>
static void cal_after_present(uint64_t, bool, const T &) {}
