#!/bin/bash
# build-pbz-mvfg.sh - Build native 10-bit MVFG 30->60 module + loader for PPSA34579 (Phantom Blade Zero)
# without modifying ps5-mvfg/ sources.
set -euo pipefail

root="${PBZ_ROOT:-$(cd "$(dirname "$0")/../.." && pwd)}"
link="${TMPDIR:-/tmp}/ps5vk-macos-build"
ln -sfn "$root" "$link"
root=$link

export PATH="$root/.build-shims/bin:$root/.build-shims/llvm:/opt/homebrew/opt/llvm/bin:/opt/homebrew/bin:$PATH"
export LLVM_BIN="$root/.build-shims/llvm"
export PS5_CLANG="${PS5_CLANG:-$root/.build-shims/llvm/clang}"
export PS5_PAYLOAD_SDK="${PS5_PAYLOAD_SDK:-$root/PS5_Vulkan/.deps/native/ps5-payload-sdk}"

OUT="$root/pbz-fg"
mkdir -p "$OUT"

export G6_MULTIGEN=1
export G6_INLINE=1
export G6_MVFG=1
export G6_MVVIEW=1
export G6_ZEROCOPY=0

echo "==> [1/4] setup.sh (MVFG + MVVIEW, native 10-bit)"
g6home="${TMPDIR:-/tmp}/g6home"
mkdir -p "$g6home"
ln -sfn "$root/PS5SX2" "$g6home/build-328"
HOME="$g6home" bash "$root/ps5-mvfg/native/m3b3/setup.sh" >/dev/null

echo "==> [2/4] patch staged mvfg.comp -> /tmp/mvfg_spv.h (UE5 2720x1532 velocity decode)"
cp "$root/ps5-mvfg/native/m3b3/mvfg.comp" /tmp/pbz_mvfg.comp
python3 - /tmp/pbz_mvfg.comp <<'EOF'
import sys
s = open(sys.argv[1]).read()
old_max = 'const uint MAX_RW = 2560u, MAX_RH = 1440u, RN = MAX_RW * MAX_RH;'
new_max = 'const uint MAX_RW = 2816u, MAX_RH = 1584u, RN = MAX_RW * MAX_RH;'
assert old_max in s, "missing MAX_RW"
s = s.replace(old_max, new_max, 1)

old_pc = '''    float near_z;  // live camera near plane in metres (+0x40: 0.15 on Slim, 0.05 close/Pro)
} pc;'''
new_pc = '''    float near_z;  // live camera near plane in metres (+0x40: 0.15 on Slim, 0.05 close/Pro)
    float mv_scale; // dynamic velocity scale from GetVelocityFlattenParameters
} pc;'''
assert old_pc in s, "missing PC block"
s = s.replace(old_pc, new_pc, 1)

old_p0 = '''    const vec2 mv = texelFetch(motion_tex, ivec2(o), 0).xy;
    const float d = texelFetch(depth_tex, ivec2(o), 0).x;
    const uint slot = slot_of(pc.seq + 1u);
    snap.px[slot * RN + o.y * MAX_RW + o.x] = uvec2(packHalf2x16(mv), floatBitsToUint(d));
    if (o.x == 0u && o.y == 0u)
        tags.tag[slot] = (pc.seq + 1u) | ((pc.stale & 1u) != 0u ? STALE : ((pc.stale & 2u) != 0u ? CUT : 0u));'''
new_p0 = '''    const uint mode = (pc.hud_mask >> 1u) & 31u;
    /* UE5 MotionBlur.VelocityFlatten (R11G11B10_FLOAT polar: .x=pixel_len, .y=atan2/(2*pi)+0.5).
       GetVelocityFlattenParameters() returns sx/sy; the stored polar length is (0.5 * TimeScale * Amount)
       of the true A->B pixel delta. The host reads the game's actual sx/sy and passes mv_scale=(W/2)/|sx|.
       The resolve pass warps A with c + t*m and B with c - (1-t)*m, so m must be B->A:
       both axes are negated (default mode 6 = -X, -Y, 2.0x).
       Scale bits are trims around the dynamic scale: mode 2 -> 0.75x, mode 6 -> 1.0x (default), mode 10 -> 1.25x, mode 14 -> 1.5x.
       Bit 4 (mode + 16) selects the alternate snapshot phase without changing sign/scale. */
    const vec2 polar = texelFetch(motion_tex, ivec2(o), 0).xy;
    const float ang = (polar.y - 0.5) * 6.28318530718;
    const float sx = ((mode & 1u) != 0u) ? 1.0 : -1.0;
    const float sy = ((mode & 2u) != 0u) ? -1.0 : 1.0;
    const uint sm = (mode >> 2u) & 3u;
    const float trim = (sm == 0u) ? 0.75 : ((sm == 1u) ? 1.0 : ((sm == 2u) ? 1.25 : 1.5));
    const float sc = pc.mv_scale * trim;
    const float plen = (polar.x > 0.0 && polar.x < 300.0) ? (polar.x * sc) : 0.0;
    const vec2 mv = vec2(sx * cos(ang), sy * sin(ang)) * plen;
    const float d = texelFetch(depth_tex, ivec2(o), 0).x;
    const uint phase = (mode >> 4u) & 1u;
    const uint slot_seq = pc.seq + 1u - phase;
    const uint slot = slot_of(slot_seq);
    snap.px[slot * RN + o.y * MAX_RW + o.x] = uvec2(packHalf2x16(mv), floatBitsToUint(d));
    if (o.x == 0u && o.y == 0u)
        tags.tag[slot] = slot_seq | ((pc.stale & 1u) != 0u ? STALE : ((pc.stale & 2u) != 0u ? CUT : 0u));'''
assert old_p0 in s, "missing PASS 0 texelFetch"
s = s.replace(old_p0, new_p0, 1)

old_p7 = '''    const bool inA = all(greaterThanEqual(qA, vec2(0.0))) && all(lessThan(qA, lim));
    const bool inB = all(greaterThanEqual(qB, vec2(0.0))) && all(lessThan(qB, lim));'''
new_p7 = '''    const bool inA = all(greaterThanEqual(qA, vec2(0.0))) && all(lessThan(qA, lim));
    const bool inB = all(greaterThanEqual(qB, vec2(0.0))) && all(lessThan(qB, lim));
    const bool simple_comp = ((pc.hud_mask >> 6u) & 1u) != 0u;
    if (simple_comp)
    {
        const float sw = (inA && inB) ? 0.5 : (inA ? 1.0 : 0.0);
        store_out(p, cA * sw + cB * (1.0 - sw));
        return;
    }'''
assert old_p7 in s, "missing PASS7 inA/inB"
s = s.replace(old_p7, new_p7, 1)

old_tail = """    store_out(p, vec4(o.rgb, b0.a));
}
#elif PASS == 8"""
new_tail = """    if (((pc.hud_mask >> 7u) & 1u) != 0u)
    {
        const float eW = max3(abs(cA.rgb - cB.rgb)) * CSCALE;
        const float e0 = max3(abs(a0.rgb - b0.rgb)) * CSCALE;
        const bool aggregate = ((pc.hud_mask >> 8u) & 1u) != 0u;
        if (eW > (aggregate ? (e0 * 0.90) : e0) + 2.0)
            o = (pc.t < 0.5) ? a0 : b0;
    }
    store_out(p, vec4(o.rgb, b0.a));
}
#elif PASS == 8"""
assert old_tail in s, "missing PASS7 tail"
s = s.replace(old_tail, new_tail, 1)
open(sys.argv[1], "w").write(s)
EOF

for p in 0 1 2 3 4 5 6 7 8; do
  glslangValidator -V --target-env vulkan1.1 -DPASS=$p -o /tmp/pbz_mvfg$p.spv /tmp/pbz_mvfg.comp > /tmp/pbz_mvfg$p.log || { cat /tmp/pbz_mvfg$p.log; exit 1; }
  spirv-val --target-env vulkan1.1 /tmp/pbz_mvfg$p.spv
done
python3 - /tmp/mvfg_spv.h <<'EOF'
import struct, sys
with open(sys.argv[1], 'w') as f:
    f.write("/* generated by build-pbz-mvfg.sh from /tmp/pbz_mvfg.comp */\n#pragma once\n#include <stdint.h>\n")
    for p in range(9):
        b = open(f"/tmp/pbz_mvfg{p}.spv", 'rb').read()
        w = struct.unpack('<%dI' % (len(b) // 4), b)
        f.write(f"static const uint32_t g_mvfg_spv{p}[] = {{\n")
        for i in range(0, len(w), 8):
            f.write("  " + ", ".join(f"0x{x:08x}" for x in w[i:i+8]) + ",\n")
        f.write("};\n")
    f.write("static const uint32_t *const g_mvfg_spv[9] = {" + ", ".join(f"g_mvfg_spv{p}" for p in range(9)) + "};\n")
    f.write("static const uint32_t g_mvfg_spv_words[9] = {" + ", ".join(str(len(open(f"/tmp/pbz_mvfg{p}.spv","rb").read())//4) for p in range(9)) + "};\n")
EOF

echo "==> [3/4] patch staged sources for PPSA34579 (pbz_rdg_mvview.inc + mvfg.inc + 10-bit)"
cp "$OUT/pbz_rdg_mvview.inc" /tmp/mvview.inc

python3 - /tmp/lsfg_test.cpp /tmp/lsfg-src/lsfg_backend.h /tmp/lsfg-src/lsfg_vk.cpp /tmp/mvfg.inc /tmp/loop_label.inc /tmp/mvcalib.inc /tmp/lsfg-src/lsfg_backend.cpp <<'EOF'
import sys

# 1. lsfg_test.cpp: PPSA34579 addresses + 10-bit format + pure MVFG (no Lossless.dll, no LSFG chain warm-up) + PBZ /data/ paths
s = open(sys.argv[1]).read()
reps = [
    ("0xe7c6000", "0xbf96000"),
    ("0xa3eb6c0", "0xb983d20"),
    ("0xe7c8000", "0xbf98000"),
    ("#define LSFG_FORMAT VK_FORMAT_R8G8B8A8_UNORM", "#define LSFG_FORMAT VK_FORMAT_A2B10G10R10_UNORM_PACK32"),
    ("const std::string path = lsfg::FindLosslessDll(LSFG_FOLDER);\n    lsfg::ShaderModules modules;\n    if (lsfg::LoadShaderModules(path, modules) != lsfg::LosslessStatus::Ok)\n        return 9;",
     "lsfg::ShaderModules modules; /* Pure MVFG: no Lossless.dll required */"),
    ("static const bool k_run_chain_test = true;", "static const bool k_run_chain_test = false;"),
]
for old, new in reps:
    assert old in s, f"missing in lsfg_test.cpp: {old}"
    s = s.replace(old, new)
s = s.replace("/data/gta6-", "/data/pbz-")
s = s.replace("LSFG backend initialized inside GTA VI", "PBZ-FG (pure MVFG) initialized inside Phantom Blade Zero")
open(sys.argv[1], "w").write(s)

# 2. lsfg_backend.h: 10-bit A2B10G10R10 swapchain format + pure-MVFG m_in_frames[3] ring
h = open(sys.argv[2]).read()
assert "VK_FORMAT_R8G8B8A8_UNORM" in h, "missing format in lsfg_backend.h"
h = h.replace("VK_FORMAT_R8G8B8A8_UNORM", "VK_FORMAT_A2B10G10R10_UNORM_PACK32", 1)
assert "bool Ready() const { return m_chain != nullptr; }" in h, "missing Ready() in lsfg_backend.h"
h = h.replace("bool Ready() const { return m_chain != nullptr; }", "bool Ready() const { return m_in_frames[0] != nullptr; }", 1)
assert "std::unique_ptr<LsfgImage> m_output;" in h, "missing m_output in lsfg_backend.h"
h = h.replace("std::unique_ptr<LsfgImage> m_output;", "std::unique_ptr<LsfgImage> m_in_frames[3];\n\tstd::unique_ptr<LsfgImage> m_output;", 1)
open(sys.argv[2], "w").write(h)

# 2b. lsfg_backend.cpp: pure-MVFG image host (allocates only 3 frame images + 4 output images; zero Lossless.dll / LSFG shaders)
open(sys.argv[7], "w").write('''// Pure-MVFG Vulkan image host for Phantom Blade Zero (zero Lossless.dll / LSFG shader dependency)
#include "lsfg_backend.h"
#include "lsfg_chain.h"
#include "lsfg_shaders.h"
extern "C" void lsfg_mark(int n);

namespace lsfg
{
Backend::Backend() = default;
Backend::~Backend() { Destroy(); }

bool Backend::Create(VkPhysicalDevice physical, VkDevice device, VmaAllocator allocator, const ShaderModules&, u32 width,
	u32 height, VkFormat frame_format, f32 flow_scale, std::string& error, int)
{
	Destroy();
	m_device.physical = physical;
	m_device.device = device;
	m_device.allocator = allocator;
	m_device.error.clear();
	m_notes = "pure-mvfg (no Lossless.dll)";
	const VkExtent2D extent{width, height};
	lsfg_mark(23);
	for (u32 i = 0; i < 3 && m_device.Ok(); ++i)
		m_in_frames[i] = std::make_unique<LsfgImage>(m_device, extent, frame_format,
			VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
				VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, true);
	lsfg_mark(24);
	m_output = std::make_unique<LsfgImage>(m_device, extent, kOutputFormat,
		VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, true);
	for (u32 t = 0; t < 2 && m_device.Ok(); ++t)
		for (u32 g = 0; g < 2 && m_device.Ok(); ++g)
			if (t != 0 || g != 0)
				m_outs[t][g] = std::make_unique<LsfgImage>(m_device, extent, kOutputFormat,
					VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
						VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, true);
	if (!m_device.Ok())
	{
		error = m_device.error;
		Destroy();
		return false;
	}
	lsfg_mark(25);
	m_width = width;
	m_height = height;
	m_flow_scale = flow_scale;
	m_count = 0;
	m_frames = 0;
	m_generated = 0;
	return true;
}

void Backend::Destroy()
{
	for (auto& f : m_in_frames)
		f.reset();
	m_chain.reset();
	m_output.reset();
	for (auto& set : m_outs)
		for (auto& o : set)
			o.reset();
	m_shaders.reset();
	m_width = m_height = 0;
	m_count = 0;
	m_frames = 0;
	m_generated = 0;
}

VkImage Backend::FrameImage() const { return m_in_frames[m_count % 3] ? m_in_frames[m_count % 3]->Handle() : VK_NULL_HANDLE; }
VkImage Backend::FrameImage(u32 index) const { return m_in_frames[index % 3] ? m_in_frames[index % 3]->Handle() : VK_NULL_HANDLE; }
VkImage Backend::OutputImage() const { return m_output ? m_output->Handle() : VK_NULL_HANDLE; }
void* Backend::FrameMapped() const { return m_in_frames[m_count % 3] ? m_in_frames[m_count % 3]->Mapped() : nullptr; }
void* Backend::OutputMapped() const { return m_output ? m_output->Mapped() : nullptr; }
const LsfgImage* Backend::Out(u32 g, u32 target) const
{
	if (g > 1 || target > 1)
		return nullptr;
	return g == 0 && target == 0 ? m_output.get() : m_outs[target][g].get();
}
VkImage Backend::OutputImage(u32 g, u32 target) const { const LsfgImage* o = Out(g, target); return o ? o->Handle() : VK_NULL_HANDLE; }
void* Backend::OutputMapped(u32 g, u32 target) const { const LsfgImage* o = Out(g, target); return o ? o->Mapped() : nullptr; }
VkImageView Backend::FrameView(u64 count) const { return m_in_frames[count % 3] ? m_in_frames[count % 3]->View() : VK_NULL_HANDLE; }
VkImageView Backend::OutputView(u32 g, u32 target) const { const LsfgImage* o = Out(g, target); return o ? o->View() : VK_NULL_HANDLE; }
VkImage Backend::FrameImage(u64 count) const { return m_in_frames[count % 3] ? m_in_frames[count % 3]->Handle() : VK_NULL_HANDLE; }
VkImage Backend::OutputImageAt(u32 g, u32 target) const { const LsfgImage* o = Out(g, target); return o ? o->Handle() : VK_NULL_HANDLE; }
bool Backend::Record(VkCommandBuffer) { return false; }
bool Backend::Record(VkCommandBuffer, u32, u32) { return false; }
} // namespace lsfg
''')

# 3. lsfg_vk.cpp: mutable R8G8B8A8_UNORM underlying image for 10-bit + R32_UINT storage views
v = open(sys.argv[3]).read()
old_ci = "const VkResult res = vmaCreateImage(device.allocator, &info, &aci, &image, &allocation, &vma_info);"
new_ci = "VkImageCreateInfo ci = info; if (ci.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32) { ci.format = VK_FORMAT_R8G8B8A8_UNORM; ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT; } const VkResult res = vmaCreateImage(device.allocator, &ci, &aci, &image, &allocation, &vma_info);"
assert old_ci in v, "missing vmaCreateImage in lsfg_vk.cpp"
v = v.replace(old_ci, new_ci, 1)
open(sys.argv[3], "w").write(v)

# 4. mvfg.inc: 2816x1584 max res, native 10-bit always on, no HUD mask, stale OFF by default, MVFG on by default, PBZ /data/ paths
m = open(sys.argv[4]).read()
m_reps = [
    ('#define FG_RW 2560u\n#define FG_RH 1440u', '#define FG_RW 2816u\n#define FG_RH 1584u'),
    ('static volatile bool g_fg_hud_mask = true;', 'static volatile bool g_fg_hud_mask = false;'),
    ('static volatile bool g_fg_stale_on = true;', 'static volatile bool g_fg_stale_on = false;'),
    ('const bool mask = stat("/data/gta6-fg-nohudmask", &st) != 0;',
     'const bool mask = stat("/data/pbz-fg-hudmask", &st) == 0;'),
    ('const bool stale_on = stat("/data/gta6-fg-nostale", &st) != 0;',
     'const bool stale_on = stat("/data/pbz-fg-stale", &st) == 0;'),
    ('const uint8_t disp_fmt = *(const volatile uint8_t *)(GAME_BASE + 0xe7bba94ull);',
     'const uint8_t disp_fmt = 0x22u;'),
    ('bool hdr = (disp_fmt == 0x18u || disp_fmt == 0x0au);',
     'bool hdr = true;'),
    ('const bool want = g_fg_ready && stat("/data/gta6-fg-mvfg", &st) == 0;',
     'const bool want = g_fg_ready && stat("/data/pbz-mvfg-off", &st) != 0;'),
    ('pc.hud_mask = g_fg_hud_mask ? 1u : 0u;',
     'pc.hud_mask = (g_fg_hud_mask ? 1u : 0u) | ((g_pbz_mv_mode & 31u) << 1u);'),
    ('pc.hud_mask = (g_fg_hud_mask ? 1u : 0u) | (use_hdr ? 2u : 0u);',
     'pc.hud_mask = (g_fg_hud_mask ? 1u : 0u) | (use_hdr ? 2u : 0u) | (g_pbz_simple ? (1u << 6) : 0u) | (g_pbz_conf ? (1u << 7) : 0u) | (g_pbz_conf_agg ? (1u << 8) : 0u);'),
    ('    float sx, sy, near_z;\n};', '    float sx, sy, near_z;\n    float mv_scale;\n};'),
    ('    pc.near_z = near_z;', '    pc.near_z = near_z;\n    pc.mv_scale = pbz_dynamic_mv_scale(rw, rh);'),
    ('uint32_t rw = (((words[0][2] & 0x3fffu) << 2) | (words[0][1] >> 30)) + 1u;\n    uint32_t rh = ((words[0][2] >> 14) & 0x3fffu) + 1u;',
     'uint32_t rw = (((words[1][2] & 0x3fffu) << 2) | (words[1][1] >> 30)) + 1u;\n    uint32_t rh = ((words[1][2] >> 14) & 0x3fffu) + 1u;'),
]
for old, new in m_reps:
    assert old in m, f"missing in mvfg.inc: {old}"
    m = m.replace(old, new)
m = m.replace("/data/gta6-", "/data/pbz-")
open(sys.argv[4], "w").write(m)

# 5. loop_label.inc + mvcalib.inc: PBZ /data/ paths + vblank/flip-queue locked PLL pacer
for idx in (5, 6):
    l = open(sys.argv[idx]).read()
    l = l.replace("/data/gta6-", "/data/pbz-")
    if idx == 5:
        l_reps = [
            ("static int64_t g_pending_max = 0;",
             "static int64_t g_pending_max = 0;\nstatic volatile int64_t g_last_pre_pending = 1;\nstatic uint64_t g_pre_p0 = 0, g_pre_p1 = 0, g_pre_p2 = 0;"),
            ("    uint64_t t[10] = {0};\n    int32_t rc = 0;\n    for (int i = 0; i < 10; i++)\n    {\n        const int32_t r = sceVideoOutWaitVblank(handle);\n        if (r != 0)\n            rc = r;\n        t[i] = tsc();\n    }\n    g_refresh_rc = rc;\n    const uint64_t vb = (t[9] - t[1]) / 8;",
             "    uint64_t t[18] = {0};\n    int32_t rc = 0;\n    for (int i = 0; i < 18; i++)\n    {\n        const int32_t r = sceVideoOutWaitVblank(handle);\n        if (r != 0)\n            rc = r;\n        t[i] = tsc();\n    }\n    g_refresh_rc = rc;\n    const uint64_t vb = (t[17] - t[1]) / 16;"),
            ("    for (uint32_t g = 0; g < j.gens; g++)",
             "    if (j.gens > 0) { const int64_t pp = vo_pending(h); if (pp >= 0) { __atomic_store_n(&g_last_pre_pending, pp, __ATOMIC_RELEASE); if (pp == 0) g_pre_p0++; else if (pp == 1) g_pre_p1++; else g_pre_p2++; } }\n    for (uint32_t g = 0; g < j.gens; g++)"),
            ("            const uint64_t due = g_last_flip_tsc + g_period_ticks;",
             "            const int64_t pp = __atomic_load_n(&g_last_pre_pending, __ATOMIC_ACQUIRE);\n            uint64_t step = g_period_ticks;\n            if (pp == 0 && g_vblank_ticks > 0) step -= g_vblank_ticks / 10;\n            else if (pp >= 2 && g_vblank_ticks > 0) step += g_vblank_ticks / 10;\n            const uint64_t due = g_last_flip_tsc + step;"),
            ('         "guard_timeouts %llu flip_retries %llu vo_flips %llu\\n"',
             '         "guard_timeouts %llu flip_retries %llu vo_flips %llu pre_p %llu/%llu/%llu\\n"'),
            ("         (unsigned long long)g_guard_waits, (unsigned long long)g_guard_timeouts, (unsigned long long)g_flip_retries,\n         (unsigned long long)g_vo_flips,",
             "         (unsigned long long)g_guard_waits, (unsigned long long)g_guard_timeouts, (unsigned long long)g_flip_retries,\n         (unsigned long long)g_vo_flips, (unsigned long long)g_pre_p0, (unsigned long long)g_pre_p1, (unsigned long long)g_pre_p2,"),
        ]
        for old, new in l_reps:
            assert old in l, f"missing in loop_label.inc: {old[:60]}"
            l = l.replace(old, new, 1)
    open(sys.argv[idx], "w").write(l)
print("    patched lsfg_test.cpp, lsfg_backend.h, lsfg_vk.cpp, mvfg.inc, loop_label.inc (PLL pacer), mvcalib.inc (100% PBZ paths)")
EOF

echo "==> [4/4] build-lsfg.sh + compile pbz-mvfg.elf"
HOME="$g6home" bash "$root/ps5-mvfg/native/m3b3/build-lsfg.sh" >/dev/null
cp /tmp/g6mod/lsfg/mod-native.elf "$OUT/vk_mvfg.bin"
(cd "$OUT" && ld.lld -m elf_x86_64 -r -b binary -o vk_mvfg_blob.o vk_mvfg.bin)

# Ensure pbz-m3b3c.c exists (same loader, just links vk_mvfg_blob.o -> symbols _binary_vk_bin_start/end)
cp "$OUT/vk_mvfg.bin" "$OUT/vk.bin"
(cd "$OUT" && ld.lld -m elf_x86_64 -r -b binary -o vk_blob.o vk.bin)

# Generate pbz-m3b3c-mvfg.c with RWX mprotect on TSR call sites (0x23b0000..0x23b8000) and cave (0x945c000..0x9460000)
python3 - "$OUT/pbz-m3b3c.c" "$OUT/pbz-m3b3c-mvfg.c" <<'EOF'
import sys
s = open(sys.argv[1]).read()
old = '{ int gmp = kernel_mprotect(pid, (intptr_t)(base + 0xb980000u), 0x4000u, PROT_READ | PROT_WRITE); out("  mprotect GOT page 0xbd80000..0xbd84000 RW -> %d\\n", gmp); }'
new = old + '\n        { int tmp1 = -1, tmp2 = -1, tmp3 = -1; for (int _r = 0; _r < 5 && (tmp1 != 0 || tmp2 != 0 || tmp3 != 0); _r++) { if (tmp1 != 0) tmp1 = kernel_mprotect(pid, (intptr_t)(base + 0x1fb0000u), 0x8000u, PROT_READ | PROT_WRITE | PROT_EXEC); if (tmp2 != 0) tmp2 = kernel_mprotect(pid, (intptr_t)(base + 0x2124000u), 0x4000u, PROT_READ | PROT_WRITE | PROT_EXEC); if (tmp3 != 0) tmp3 = kernel_mprotect(pid, (intptr_t)(base + 0x905c000u), 0x4000u, PROT_READ | PROT_WRITE | PROT_EXEC); if (tmp1 != 0 || tmp2 != 0 || tmp3 != 0) usleep(50000); } out("  mprotect TSR %d, VEL %d, cave %d\\n", tmp1, tmp2, tmp3); }'
assert old in s, "missing gmp line in pbz-m3b3c.c"
open(sys.argv[2], "w").write(s.replace(old, new, 1))
EOF

M2R="$root/ps5-mvfg/native/m2r"
M2="$root/ps5-mvfg/native/m3b2"
M3="$root/ps5-mvfg/native/m3b3"
"$PS5_PAYLOAD_SDK/bin/prospero-clang" -Wall -Wextra -Werror -O2 \
  -DM3B3C_EMBED_DLL=0 -DG6_INPROC_LOAD=1 \
  -I"$M2R" -I"$M2" -I"$M3" \
  -o "$OUT/pbz-mvfg.elf" "$OUT/pbz-m3b3c-mvfg.c" "$OUT/vk_blob.o" \
  2>&1 | grep -v 'no version information' || true

test -s "$OUT/pbz-mvfg.elf" || { echo "BUILD FAILED"; exit 1; }
printf "BUILT %s (%s bytes, sha256 %s)\n" "$OUT/pbz-mvfg.elf" "$(stat -f %z "$OUT/pbz-mvfg.elf")" "$(shasum -a 256 "$OUT/pbz-mvfg.elf" | cut -c1-8)"

# Also build single one-shot pbz-fg.elf (m2inj + auto-wait + mvfg)
"$PS5_PAYLOAD_SDK/bin/prospero-clang" -O2 -Dmain=pbz_m2inj_main -I"$M2R" -c -o /tmp/pbz_m2inj.o "$root/macos-port/pbz-m2inj.c" 2>&1 | grep -v 'no version information' || true
"$PS5_PAYLOAD_SDK/bin/prospero-clang" -O2 -Dmain=pbz_m3b3c_main -DM3B3C_EMBED_DLL=0 -DG6_INPROC_LOAD=1 -I"$M2R" -I"$M2" -I"$M3" -c -o /tmp/pbz_m3b3c.o "$OUT/pbz-m3b3c-mvfg.c" 2>&1 | grep -v 'no version information' || true
"$PS5_PAYLOAD_SDK/bin/prospero-clang" -O2 -o "$OUT/pbz-fg.elf" "$OUT/pbz-fg-one.c" /tmp/pbz_m2inj.o /tmp/pbz_m3b3c.o "$OUT/vk_blob.o" 2>&1 | grep -v 'no version information' || true
test -s "$OUT/pbz-fg.elf" || { echo "ONE-SHOT BUILD FAILED"; exit 1; }
printf "BUILT %s (%s bytes, sha256 %s)\n" "$OUT/pbz-fg.elf" "$(stat -f %z "$OUT/pbz-fg.elf")" "$(shasum -a 256 "$OUT/pbz-fg.elf" | cut -c1-8)"
