// ng_ui.glsl - the game's UI layer as MOTION uses it: the block and the buffer the UI passes share.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The method is ps5-mvfg's exact UI masks (Sword; #138 the masks and their self-check, #163 UI motion; its mvfg.comp
// passes 7, 11 and 12): the game draws its whole UI into one 3840 x 2160 RGBA8 layer of its own and lays it over the
// frame last. Each game frame the mask pass keeps one bit per pixel of that layer (any UI there) and one more (opaque
// UI); with the masks of both game frames the resolve knows exactly what is UI. core/ui.c decides when they are there.
//
// Before including: UI_BLOCK_BINDING, UI_BUF_BINDING, UI_BUF_ACCESS (readonly, or empty) and, where the state is
// used, UI_STATE_BINDING.
//
// The buffer, in words (a part of MOTION's work memory, there only with a UI layer; core/ui.c):
//   masks     three slots (game frames), two planes each (any UI, opaque UI), MW x OH words a plane
//   samples   three slots of 4096: the layer's colour at the self-check's grid points
//   tiles     UI motion: per 32 x 32 tile its motion and state (2 words), then three lists of TL_K tiles per tile
// The state, in words (in NG's GPU block: the HUD check needs it without a UI layer too):
//   ST_WORDS  what the passes keep from frame to frame (the HUD check, UI motion's counters)
//   results   four slots of the self-check's counts and sums, for the CPU
#ifndef NG_UI_GLSL
#define NG_UI_GLSL

layout(set = 0, binding = UI_BLOCK_BINDING, std140) uniform NgUi {
    uint flags;         // UI_*
    uint frame;         // the newer game frame's number (B)
    uint maskB;         // where B's masks start in the buffer, in words (plane 0; the opaque plane follows)
    uint maskA;         // A's
    uint list;          // the resolve: which added frame this is (UI motion's list)
    uint ntimes;        // added frames for this game frame
    float t0;           // their times
    float t1;
    ivec2 render_size;  // the snapshot's size
    float to_render;    // UI layer pixels -> render pixels
    uint snapB;         // B's snapshot slot, in words
    ivec2 display_size; // the size the game frames are shown at
    uint sampB;         // the self-check's samples of B's slot, in words
    uint result;        // the self-check's result slot, in words
} ui;

layout(set = 0, binding = UI_BUF_BINDING, std430) UI_BUF_ACCESS buffer NgUiBuf { uint w[]; } uibuf;
#ifdef UI_STATE_BINDING
layout(set = 0, binding = UI_STATE_BINDING, std430) buffer NgUiState { uint w[]; } uist;
#endif

// the block's flags (UI_*), the HUD check's answer (HUD_*) and the HUD rules' decisions: ng_hud.glsl
#include "ng_hud.glsl"

// the UI layer: 3840 x 2160, the HUD's places below are in its pixels
const uint OW = 3840u, OH = 2160u, MW = OW / 32u, MN = MW * OH;
const uint SAMP_OFF = 6u * MN;
const uint TX = 120u, TY = 68u, TN = TX * TY, TL_K = 8u;
const uint TM_OFF = SAMP_OFF + 3u * 4096u, TL_OFF = TM_OFF + 2u * TN;
const uint UI_WORDS = TL_OFF + 3u * TN * TL_K; // core/ui.c: UI_BUF_WORDS
const uint ST_WORDS = 32u, RES_OFF = ST_WORDS, RES_WORDS = 256u; // four result slots: core/ui.c: UI_STATE_WORDS
// the state words
const uint ST_HUD = 0u;      // the HUD check's answer: (frame << HUD_SHIFT) | HUD_* bits
const uint ST_VOTES = 1u;    // 1..5: the elements' votes, horizontal in the low 16 bits, vertical in the high
const uint ST_HOLD = 6u;     // the elements' hold counters, 6 bits each
const uint ST_MO = 8u;       // the frame UI motion's tiles are for (half 0)
const uint ST_MO_HAD = 9u;   // the frame its lists are for (half 1): the next frame's half 0 reads the states then
const uint ST_MO_COUNT = 10u; // 10..16: list overflows, moving, tiles with UI, unsure, slow, rescued, searched
// a result slot
const uint RES_STAMP = 0u, RES_COUNT = 1u, RES_SUMS = 33u;

const uint ST_MAP_HOLD = 17u; // hud_fix 2: the minimap's hold counter (the HUD check, ng_hud.glsl hud_map_hold)
const uint ST_DRIVE = 18u;   // the travel cue for the shadow hold (the HUD check's half 0, ng_hud.glsl drive_next)
const uint ST_MAP_LARGE = 19u; // the Large minimap's hold counter, as ST_MAP_HOLD (ng_hud.glsl hud_large_seen)
const uint ST_SIZE = 20u;    // the size's last look, for status.txt: bit 15 it could ask (UI_MASK_B), 16..20 the panel's points,
                             // 21..25 the Large points, 26..29 the guard points (core/ui.c packs it into ng_ui's hud)
const uint TL_NONE = 0xffffffffu, TS_NONE = 0u, TS_STILL = 1u, TS_MOVING = 2u, TS_UNSURE = 3u;

// a pixel of the UI layer's masks, base = a slot's plane; outside the layer: none
bool uim(uint base, ivec2 q)
{
    q = clamp(q, ivec2(0), ivec2(int(OW) - 1, int(OH) - 1));
    return ((uibuf.w[base + uint(q.y) * MW + uint(q.x >> 5)] >> uint(q.x & 31)) & 1u) != 0u;
}

// any of the four layer pixels under a filtered read at q (layer pixels). The four reads at once: a chain of || is a
// branch after each read, each waiting for the one before (ps5-mvfg's all(bvec) for its chains of &&, mvfg.comp)
bool uim_at(uint base, vec2 q)
{
    const ivec2 i = ivec2(floor(q - 0.5));
    return any(bvec4(uim(base, i), uim(base, i + ivec2(1, 0)), uim(base, i + ivec2(0, 1)), uim(base, i + ivec2(1, 1))));
}

uint tile_of(ivec2 q)
{
    return (q.x < 0 || q.y < 0 || q.x >= int(OW) || q.y >= int(OH)) ? TL_NONE : uint(q.y >> 5) * TX + uint(q.x >> 5);
}

#endif
