// motion/uiexact.glsl - the resolve's rules for the game's UI by its exact masks (common/ng_ui.glsl).
// SPDX-License-Identifier: GPL-3.0-or-later
//
// ps5-mvfg's phase 2 (Sword, #138 and #163; its mvfg.comp PASS 6): with the masks of both game frames
//   - a warped sample whose read touches its frame's UI is not the world: thrown out (both, or the other not
//     visible: the nearer game frame);
//   - the UI itself is the nearer game frame's pixels wherever its mask has UI: sharp, at the game's own rate;
//   - UI that moves with the world (prompts, markers over their objects: UI motion's MOVING tiles) is drawn where it
//     is at time t, from the nearer game frame at that frame's place along the tile's motion; its place in the
//     nearer frame, where it is no longer at time t, is not held.
// Every rule by the game's alpha mark and every HUD box is left out then. Needs: older, newer, ng, ui, uibuf.

// UI layer pixels per shown pixel
vec2 ui_scale() { return vec2(float(OW), float(OH)) / vec2(ng.display_size); }

uint ui_tile_state(uint T) { return uibuf.w[TM_OFF + 2u * T + 1u]; }

// UI motion at the shown pixel centre c: true = drawn (its colour in col, 0..255); gone = the nearer frame's UI
// here has moved away at time t. ui_near: the nearer frame's mask at c (the caller's, which rule 11 asks too)
bool ui_moved(vec2 c, float t, vec2 size, bool ui_near, out vec4 col, out bool gone)
{
    const vec2 k = ui_scale();
    const vec2 c4 = c * k;
    const ivec2 p4 = ivec2(floor(c4));
    const uint D = tile_of(p4);
    bool drawn = false;
    col = vec4(0.0);
    gone = false;
    if (D == TL_NONE)
        return false;
    // round 0: the tile the pixel lands on in B must be the one whose motion took it there; round 1 (none did): any
    // MOVING tile (neighbouring tiles' motions differ by tenths of a pixel: a 1-px line through a prompt otherwise).
    // Both rounds walk the same list: an empty one (most of the screen) is asked once
    const bool listed = uibuf.w[TL_OFF + (ui.list * TN + D) * TL_K] != TL_NONE;
    for (uint round_ = 0u; round_ < 2u && !drawn && listed; round_++)
        for (uint j = 0u; j < TL_K && !drawn; j++) {
            const uint T = uibuf.w[TL_OFF + (ui.list * TN + D) * TL_K + j];
            if (T == TL_NONE)
                break;
            const vec2 d = unpackHalf2x16(uibuf.w[TM_OFF + 2u * T]);
            const vec2 pB = c4 + (1.0 - t) * d, pA = pB - d;
            const ivec2 iB = ivec2(floor(pB));
            const uint tB = tile_of(iB);
            if (round_ == 0u ? tB != T : (tB == TL_NONE || ui_tile_state(tB) != TS_MOVING))
                continue;
            if (t < 0.5 ? uim(ui.maskA, ivec2(floor(pA))) : uim(ui.maskB, iB)) {
                drawn = true;
                col = 255.0 * (t < 0.5 ? textureLod(older, pA / k / size, 0.0) : textureLod(newer, pB / k / size, 0.0));
            }
        }
    if (!drawn && t >= 0.5) {
        gone = ui_near && ui_tile_state(D) == TS_MOVING;
    } else if (!drawn && ui_near) {
        for (uint j = 0u; j < TL_K && !gone; j++) {
            const uint T = uibuf.w[TL_OFF + (2u * TN + D) * TL_K + j];
            if (T == TL_NONE)
                break;
            const uint tB = tile_of(ivec2(floor(c4 + unpackHalf2x16(uibuf.w[TM_OFF + 2u * T]))));
            // not where B's partner pixel is not UI: an anti-aliased edge pixel of A's element stayed a stale speck
            gone = tB != TL_NONE && ui_tile_state(tB) == TS_MOVING;
        }
    }
    return drawn;
}

// the HUD check's answer for this frame or the one before (the screen does not change from one frame to the next;
// ng_hud.glsl hud_answer)
uint ui_hud() { return hud_answer(ui.flags, ui.frame, uist.w[ST_HUD]); }

// the minimap's panel is the Large one (NG's own; ng_hud.glsl hud_large): the check's answer, with hud 1 too, and with
// 10-bit buffers while the UI layer's masks tell it (ng_hud.glsl hud_large_hold)
bool ui_map_large() { return hud_large(ui.frame, uist.w[ST_HUD]); }

// element e (ng_hud.glsl: money, bars, popup, phone, notification) up for this added frame (the check's votes and holds)
bool ui_element_up(uint e) { return hud_element_up(hud_fresh(ui.frame, uist.w[ST_HUD]), e, uist.w[ST_VOTES + e], uist.w[ST_HOLD]); }
