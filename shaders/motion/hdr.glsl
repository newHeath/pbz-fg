// motion/hdr.glsl - the resolve's rules for the game's UI with 10-bit display buffers (resolve.comp, NG_HDR=1).
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A 10-bit pixel has two bits of alpha, and the game leaves 3 everywhere: there is no UI mark (ui.glsl). ps5-mvfg
// then tells its HUD by place: the minimap's panel and the blips on its rim, with the HUD taken as always up (his
// AUTO preset sets "HUD ALWAYS" with HDR output, as NG's: loader/preset.c; NG's HUD check asks "is the minimap up" of
// the 8-bit mark, which 10-bit buffers do not have, and his 10-bit check, the rim tests, is not ported: NG holds the
// panel always).
// His boxes for the money, the bars, the pop-up, the phone and the notifications (mvfg.comp pass 7 half 1, the
// resolve's in_up_box and its rule 12): with the setting hud_fix 4 (UI_BOXES; his default in HDR, so NG's). Not with
// the exact UI masks on, nor with the setting hud 2 (resolve.comp: hudRules). The numbers are his (mvfg.comp, the
// minimap rules with map_up, the boxes), in positions of a 3840 x 2160 picture scaled by k.
// The minimap's size (NG's own, `large`: ng_hud.glsl hud_large): the check cannot tell Default from Large by the mark
// here; it asks the same points of the UI layer's mask of the newer game frame (ng_hud.glsl hud_large_hold), which
// is there whenever a layer is in use, also in the frames these rules run in because the exact masks do not (the
// self-check has not agreed, the frame before has no masks). With the Large panel seen every place below is the Large
// rectangle's. With no layer in use (none found, UI Masks Off) the size is not known: the panel's place is the
// Default one, and a Large panel's part beyond it is under no rule by place.
// The icons on the rim (NG's port of his FSR3 rules for 10-bit frames to MOTION, 2026-12-13: ng_hud.glsl HUD_RIM10):
// his MOTION strip rule's 40 codes are an 8-bit number, and with 10-bit buffers nothing else held them (hdr_hold).
// The compass (the setting hud_fix 16, a console trial: ng_hud.glsl hud_compass_box): ps5-mvfg's MOTION holds it per
// pixel by the 8-bit mark alone; with 10-bit buffers his FSR3 resolve holds it by its box, and that rule is here.
// Needs: older / newer, on_minimap() (hold.glsl), in_compass() (ui.glsl), mx3(), ad3(), px(), ui_element_up()
// (uiexact.glsl).

const float HDR_WHITE = 166.0; // the UI's paper white in 10-bit units of 255 (ps5-mvfg), not 10000 nits

// a warped sample that lands on the minimap's panel (2 px grown for the filtered read) carries the panel: not the
// world. Both: the nearer game frame (resolve.comp's rule for two samples thrown out as UI)
void hdr_panel(vec2 qA, vec2 qB, bool inA, bool inB, float k, bool large, inout bool uiA, inout bool uiB)
{
    uiA = inA && on_minimap(qA, 2.0, k, large);
    uiB = inB && on_minimap(qB, 2.0, k, large);
}

// the elements that are up this added frame, one bit each (ng_hud.glsl's order), or 0 without UI_BOXES
uint hdr_elements_up()
{
    uint up = 0u;
    if ((ui.flags & UI_BOXES) != 0u)
        for (uint e = 0u; e < HUD_ELEMENTS; e++)
            up |= ui_element_up(e) ? 1u << e : 0u;
    return up;
}

// q (shown pixels) inside the box of an element that is up. large: the vehicle popup's box on top of the Large panel
// (NG's own: ng_hud.glsl hud_box)
bool hdr_in_up_box(vec2 q, vec2 size, uint up, bool large)
{
    bool in_ = false;
    for (uint e = 0u; e < HUD_ELEMENTS; e++)
        in_ = in_ || (((up >> e) & 1u) != 0u && hud_in_box_at(q.x, q.y, size.x, size.y, e, large));
    return in_;
}

// the other game frame where the motion m puts the pixel at c (0..255): what the nearer frame's pixel is compared with
vec4 hdr_other(vec2 c, vec2 m, float t, vec2 size)
{
    const vec2 qo = t < 0.5 ? c - m : c + m;
    return (t < 0.5 ? textureLod(newer, qo / size, 0.0) : textureLod(older, qo / size, 0.0)) * 255.0;
}

// ps5-mvfg's rule 12 (build 24), for a pixel in the box of an element that is up: only the HUD's own pixels from the nearer game
// frame - one the world's motion does not explain, or whose two warped samples disagree, or that is the same in A and
// B, or that has such a still pixel 2 px beside it (outlines, edges). The scene between the letters is generated.
// The decisions and his numbers: ng_hud.glsl hud_box_own, hud_box_beside_*, hud_box_still_beside
bool hdr_box_hold(ivec2 p, vec2 c, vec2 m, float t, vec2 size, vec4 nr, vec4 cA, vec4 cB, float du, uint up)
{
    const vec4 other = hdr_other(c, m, t, size);
    bool hudpx = hud_box_own(du, mx3(ad3(nr, other)), mx3(ad3(cA, cB)));
    for (int k = 0; k < 4 && !hudpx; k++) {
        const ivec2 q = p + ivec2(hud_box_beside_x(k), hud_box_beside_y(k));
        hudpx = hud_box_still_beside(mx3(ad3(px(older, q), px(newer, q))));
    }
    return hudpx;
}

// The panel from the nearer game frame: its map moves, no rule per pixel tells it from the world. Around it (34 px:
// the blips on its rim slide along it as the map turns) a pixel the world's motion does not explain - unlike the
// place the motion gives it in the other frame, or whose two warped samples disagree - is a blip: the nearer game
// frame too. Out to 110 px a pixel whose two samples disagree: one of them read a blip, which must not be carried
// into the scene (ng_hud.glsl hud_rim10_own, hud_rim10_far: ps5-mvfg's FSR3 numbers for 10-bit frames; known: a
// sample was thrown out as the panel's or a box's, resolve.comp). Returns the rule that replaced o (13 the panel, 14
// its rim, as the 8-bit resolve's), else 0.
// Between the two (ps5-mvfg's order: the panel, the boxes, the rim): the elements' boxes (up: hdr_elements_up), 15.
// And with hud_fix 16 (compass: ng_hud.glsl hud_compass_box) the bar's box at the top of the screen, which meets
// none of the others: a pixel in it the world's motion does not explain (ng_hud.glsl hud_compass10_own), 16 as the
// 8-bit resolve's compass rule
uint hdr_hold(ivec2 p, vec2 c, vec2 m, float t, vec2 size, float k, bool large, bool compass, vec4 nr, vec4 cA, vec4 cB,
              float du, uint up, bool known, inout vec4 o)
{
    if (on_minimap(c, 0.0, k, large)) {
        o = nr;
        return 13u;
    }
    if (compass && in_compass(c, k)) {
        if (!hud_compass10_own(mx3(ad3(nr, hdr_other(c, m, t, size))), mx3(ad3(cA, cB))))
            return 0u;
        o = nr;
        return 16u;
    }
    if (up != 0u && hdr_in_up_box(c, size, up, large)) {
        if (!hdr_box_hold(p, c, m, t, size, nr, cA, cB, du, up))
            return 0u;
        o = nr;
        return 15u;
    }
    const float dwr = mx3(ad3(cA, cB));
    if (on_minimap(c, 34.0, k, large)) {
        const vec4 other = hdr_other(c, m, t, size);
        if (!hud_rim10_own(mx3(ad3(nr, other)), dwr))
            return 0u;
    } else if (!on_minimap(c, 110.0, k, large) || !hud_rim10_far(dwr, known)) {
        return 0u;
    }
    o = nr;
    return 14u;
}
