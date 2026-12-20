// motion/ui.glsl - the resolve's rules for the game's UI, by the game's own mark.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// In its 8-bit display buffer the game leaves an alpha of 0, 85 or 170 on a world pixel (255 on an overexposed
// surface) and 255 on everything it draws as UI: text with its outlines, icons, panels, prompts, markers. Where
// UI is see-through or has a soft edge the alpha lies in between: a = al * 255 + (1 - al) * a_world.
// Found and measured on the console by ps5-mvfg (Sword and contributors); the numbers are theirs.
// Values here are 0..255, as in the buffer. Needs the samplers `older` (A) and `newer` (B).

const float UI_A = 215.0;

vec4 px(sampler2D s, ivec2 q) { return texelFetch(s, clamp(q, ivec2(0), ng.display_size - 1), 0) * 255.0; }
float mx3(vec3 v) { return max(v.r, max(v.g, v.b)); }
vec3 ad3(vec4 a, vec4 b) { return abs(a.rgb - b.rgb); }

// an alpha no world pixel has: exactly (one texel), and with room for a filtered read
bool tch(float a) { return a > 0.5 && abs(a - 85.0) > 0.5 && abs(a - 170.0) > 0.5; }
bool off_level(float a) { return a > 2.0 && abs(a - 85.0) > 2.0 && abs(a - 170.0) > 2.0; }

// one of the four texels under a filtered read at q carries a value the world does not
bool touched_at(sampler2D s, vec2 q)
{
    const ivec2 i = ivec2(floor(q - 0.5));
    bool t = false;
    for (int k = 0; k < 4; k++)
        t = t || tch(px(s, i + ivec2(k & 1, k >> 1)).a);
    return t;
}

// q is UI in `own` and still UI at the same place in `other`, about the same colour (UI fading in or out counts)
bool ui_px(sampler2D own, sampler2D other, ivec2 q)
{
    const vec4 a = px(own, q);
    if (a.a < UI_A)
        return false;
    const vec4 b = px(other, q);
    return b.a >= UI_A && mx3(ad3(a, b)) < 64.0;
}

// any of the four texels a filtered read of `own` at q takes
bool ui_at(sampler2D own, sampler2D other, vec2 q)
{
    const ivec2 i = ivec2(floor(q - 0.5));
    return ui_px(own, other, i) || ui_px(own, other, i + ivec2(1, 0)) || ui_px(own, other, i + ivec2(0, 1)) ||
           ui_px(own, other, i + ivec2(1, 1));
}

// still UI with structure around q: a marked texel near it, the same in both frames, of another colour than q.
// A blown-out sky is marked too and has none. bq: q in B (px(newer, q)), which the caller has read already.
bool ui_edge_px(ivec2 q, vec4 bq)
{
    const ivec2 DIRS[4] = ivec2[4](ivec2(1, 0), ivec2(-1, 0), ivec2(0, 1), ivec2(0, -1));
    const vec3 b0 = bq.rgb;
    bool found = false;
    for (int k = 0; k < 16; k++) { // no return from inside the loop: the console's compiler did not take that form
        const ivec2 at = q + DIRS[k & 3] * (4 + 6 * (k >> 2));
        const vec4 a = px(older, at), b = px(newer, at);
        found = found || (a.a >= UI_A && b.a >= UI_A && mx3(ad3(a, b)) < 24.0 && mx3(abs(b.rgb - b0)) > 40.0);
    }
    return found;
}

// The compass with 8-bit buffers, per pixel: ps5-mvfg's in_compass, ui_opaque_at, like_near and on_compass_line
// (Sword, mvfg.comp, 2026-12-02; offline on five capture sets at 160-290 px a game frame, then on the console: the
// compass whole, no rectangle). The bar's own pixels are the centre disc and the markers (opaque: alpha 217-255; the
// world behind them is 0, 85 or 170 unless it is blown out) and the line and the letters (see-through: their alpha
// tells nothing). So opaque UI by its alpha, a letter by its colour and alpha: a pixel with nothing like it around the
// place the world's motion gives it in the other frame is not the world. shaders/fsr3/fi_resolve.comp has the same:
// keep the three in step. His places are at 4K: scaled by k (the shown height / 2160) as the resolve scales the HUD's
// places; the taps (like_near's, ui_opaque_at's 2 x 2) are his pixels, as ui_edge_px's, so the rule runs at a 4K output
// only (ng_hud.glsl hud_compass_px: k is 1 there; not below 4K, as before the port). A place q is the pixel it falls
// in (his ivec2(q)).
bool in_compass(vec2 q, float k)
{
    const vec2 i = floor(q);
    return i.x >= 1320.0 * k && i.x < 2520.0 * k && i.y >= 30.0 * k && i.y < 170.0 * k;
}
// the bar's fixed line (rows 65..76): see-through, so a sample from its rows carries its veil
bool on_compass_line(vec2 q, float k)
{
    const vec2 i = floor(q);
    return i.y >= 64.0 * k && i.y < 78.0 * k && i.x >= 1340.0 * k && i.x < 2500.0 * k;
}
// one of the four texels a filtered read of s at q takes is opaque UI (his 200: the opaque test, not the mark's UI_A)
bool ui_opaque_at(sampler2D s, vec2 q)
{
    const ivec2 i = ivec2(floor(q - 0.5));
    return px(s, i).a >= 200.0 || px(s, i + ivec2(1, 0)).a >= 200.0 || px(s, i + ivec2(0, 1)).a >= 200.0 ||
           px(s, i + ivec2(1, 1)).a >= 200.0;
}
// is there a pixel like v somewhere around q in s: its colour within thr and its alpha within 10? The place itself, 3
// and 6 px along the axes, 5 px diagonally (a letter's stroke is 6-8 px wide at 4K: the world beside it is in reach).
// The alpha: a see-through letter raises the alpha of the world behind it by 25 or more (his captures: 38-76 over 0,
// 110-136 over 85), so a letter over a background of its own colour is still not "the world". Offsets computed, not a
// table (a dynamically indexed local array crashed the console's compiler once); no return from inside the loop
bool like_near(sampler2D s, vec4 v, ivec2 q, float thr)
{
    bool found = false;
    for (int k = 0; k < 13 && !found; k++) {
        ivec2 d = ivec2(0);
        if (k >= 9) {
            d = ivec2(((k - 9) & 1) == 0 ? 5 : -5, k < 11 ? 5 : -5);
        } else if (k >= 1) {
            const int r = k < 5 ? 3 : 6, j = (k - 1) & 3;
            d = ivec2(j == 0 ? r : (j == 1 ? -r : 0), j == 2 ? r : (j == 3 ? -r : 0));
        }
        const vec4 w = px(s, q + d);
        found = mx3(ad3(w, v)) <= thr && abs(w.a - v.a) <= 10.0;
    }
    return found;
}
