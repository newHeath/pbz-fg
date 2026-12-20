/* hud_test.c - MOTION's HUD decisions (shaders/common/ng_hud.glsl), the same text the resolve and the HUD check compile.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 *   hud_test <core/ui.c> <resolve.comp> <hdr.glsl> <uihud.comp> <uiexact.glsl> <hold.glsl> <motion/uimotion.comp>
 *            <fsr3/hud.comp> <fsr3/fi_resolve.comp> <fsr3/uimotion.comp>
 *
 * ng_hud.glsl is written so that it is valid C as well as GLSL: its integer and scalar logic runs here as the shaders
 * run it. Two parts:
 *   - the shaders' text: they call the helpers at the places they decide (a shader that keeps its own copy of a rule
 *     fails here), and core/ui.c's flags and HUD_GROUPS equal ng_hud.glsl's. On g-base the shaders call none of them;
 *   - the helpers' answers, for each rule ported from ps5-mvfg (Sword's mvfg.comp at fbf7729 / 7c0eac3) with his
 *     constants, and for what must stay as it was at the default (the answer of g-base is written next to each case).
 * Not here: the picture rules themselves (what a held pixel looks like); those need the console.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* GLSL's names in C: uint, and float(x) as a conversion (after the standard headers) */
typedef uint32_t uint;
#define float(x) ((float)(x))
#include "../../shaders/common/ng_hud.glsl"

static int fails;
#define EXPECT(c) \
    do { \
        if (!(c)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++; \
        } \
    } while (0)

/* a file's text (at most 256 KiB) */
static char *read_text(const char *path)
{
    static char texts[10][262144];
    static int used;
    char *t = texts[used++ % 10];
    FILE *f = fopen(path, "rb");
    const size_t n = f ? fread(t, 1, sizeof texts[0] - 1, f) : 0;
    if (f)
        fclose(f);
    t[n] = 0;
    if (n < 1000)
        printf("FAIL %s: not read\n", path), fails++;
    return t;
}

/* the text must hold `call` (the shader decides by the helper there) */
static const char *must_call(const char *text, const char *file, const char *call)
{
    const char *at = strstr(text, call);
    if (!at)
        printf("FAIL %s does not call %s\n", file, call), fails++;
    return at;
}

/* the HUD check's half 0 in C, the helpers called in uihud.comp's order (the carry read before ST_HUD is written; the
 * text check below holds uihud.comp to that order). w = its state words; seen = the minimap's panel at its points;
 * large_seen = the Large panel (hud_large_seen). The points are the mark's in both frames with 8-bit buffers, B's
 * mask's with 10-bit ones, where a frame without UI_MASK_B asks none (seen and large_seen are not read then) */
static void half0_size(uint *w, uint frame, uint flags, bool seen, bool large_seen)
{
    const bool ten = (flags & UI_HDR) != 0u;
    const uint carry = hud_carry(frame, w[0]);
    uint hold = 0u;
    if (!ten || (flags & UI_BOXES) != 0u)
        for (uint e = 0u; e < HUD_ELEMENTS; e++)
            hold |= hud_hold_bits(carry, e, w[1 + e], w[6]);
    w[6] = hold;
    for (uint e = 0u; e < HUD_ELEMENTS; e++)
        w[1 + e] = 0u;
    const bool voted = !ten || (flags & UI_MASK_B) != 0u;
    seen = voted && seen, large_seen = voted && large_seen;
    const uint leftL = hud_large_hold(flags, voted, large_seen, w[19], carry);
    w[19] = leftL;
    const bool large = leftL != 0u;
    if ((flags & UI_ALWAYS) != 0u) {
        w[0] = (frame << HUD_SHIFT) | HUD_MAP | HUD_COMPASS | (large ? HUD_LARGE : 0u);
        return;
    }
    const uint left = hud_map_hold(flags, seen, w[17], carry);
    w[17] = left;
    const bool map = ten || left != 0u;
    w[0] = (frame << HUD_SHIFT) | (map ? HUD_MAP : 0u) | (map && large ? HUD_LARGE : 0u);
}
static void half0(uint *w, uint frame, uint flags, bool seen) { half0_size(w, frame, flags, seen, false); }

/* a 3840 x 2160 position inside the minimap panel's rounded rectangle grown by `grow` (hold.glsl on_minimap, in whole
 * numbers: the distance to the core rectangle, squared, against (30.5 + grow) squared) */
static bool in_panel(int x, int y, float grow, bool large)
{
    const float x0 = hud_map_side(0u, large), y0 = hud_map_side(1u, large), x1 = hud_map_side(2u, large), y1 = hud_map_side(3u, large);
    const float dx = (float)x < x0 ? x0 - (float)x : (float)x > x1 ? (float)x - x1 : 0.0f;
    const float dy = (float)y < y0 ? y0 - (float)y : (float)y > y1 ? (float)y - y1 : 0.0f;
    return dx * dx + dy * dy <= (30.5f + grow) * (30.5f + grow);
}

/* core/ui.c's #define of a flag, read from its text: they must equal ng_hud.glsl's */
static long define_of(const char *text, const char *name)
{
    char key[64];
    snprintf(key, sizeof key, "#define %s ", name);
    const char *at = strstr(text, key);
    return at ? strtol(at + strlen(key), NULL, 0) : -1;
}

int main(int argc, char **argv)
{
    if (argc < 14) {
        printf("FAIL usage: hud_test <core/ui.c> <resolve.comp> <hdr.glsl> <uihud.comp> <uiexact.glsl> <hold.glsl> "
               "<motion/uimotion.comp> <fsr3/hud.comp> <fsr3/fi_resolve.comp> <fsr3/uimotion.comp> <post/sharpen.comp> "
               "<core/post.c> <core/fsr3.c>\n");
        return 1;
    }
    /* --- the flags and HUD_GROUPS: core/ui.c writes and dispatches, the shaders read them --- */
    {
        const char *text = read_text(argv[1]);
        static const struct { const char *name; uint value; } flag[] = {
            { "UI_MASKS", UI_MASKS }, { "UI_EXACT", UI_EXACT }, { "UI_MOTION", UI_MOTION }, { "UI_TINT", UI_TINT },
            { "UI_HUD", UI_HUD }, { "UI_ALWAYS", UI_ALWAYS }, { "UI_BOXES", UI_BOXES }, { "UI_MARKS_ONLY", UI_MARKS_ONLY },
            { "UI_HDR", UI_HDR }, { "UI_MAP_HOLD", UI_MAP_HOLD }, { "UI_NEARHUD_SKIP", UI_NEARHUD_SKIP },
            { "UI_MASK_B", UI_MASK_B }, { "UI_COMPASS_BOX", UI_COMPASS_BOX }, { "HUD_GROUPS", HUD_GROUPS },
        };
        for (unsigned i = 0; i < sizeof flag / sizeof flag[0]; i++) {
            const long v = define_of(text, flag[i].name);
            if (v != (long)flag[i].value)
                printf("FAIL core/ui.c %s = %ld, ng_hud.glsl %u\n", flag[i].name, v, flag[i].value), fails++;
        }
        /* half 1 dispatched as HUD_GROUPS groups of 8 x 8 */
        must_call(text, argv[1], "(struct ui_pass){ UI_HUD1, HUD_GROUPS * 8u, 8 }");
    }
    /* all flags distinct bits */
    {
        const uint all[] = { UI_MASKS, UI_EXACT, UI_MOTION, UI_TINT, UI_HUD, UI_ALWAYS, UI_BOXES, UI_MARKS_ONLY, UI_HDR,
                             UI_MAP_HOLD, UI_NEARHUD_SKIP, UI_MASK_B };
        uint seen = 0;
        for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++) {
            EXPECT(all[i] && (all[i] & (all[i] - 1u)) == 0u && !(seen & all[i]));
            seen |= all[i];
        }
    }

    /* --- the shaders decide by these helpers (g-base: none of them is called; a copy of a rule kept in a shader would
     * not be tested here) --- */
    {
        const char *res = read_text(argv[2]), *hdr = read_text(argv[3]), *hud = read_text(argv[4]), *exa = read_text(argv[5]);
        must_call(res, argv[2], "hud_map_rules(ui.flags, ui_hud())");
        must_call(res, argv[2], "hud_compass_px(ui.flags, ui_hud(), K)");
        must_call(res, argv[2], "hud_same_rules((ng.flags & FLAG_SAME) != 0u, (ng.flags & FLAG_SAME_UNKNOWN) != 0u, ui.flags, NG_HDR != 0)");
        EXPECT(!strstr(res, "bool uiKnown")); /* the same-place rules decided by hud_same_rules alone: no copy in the resolve */
        must_call(res, argv[2], "hdr_elements_up()");
        must_call(res, argv[2], "hdr_in_up_box(qA, size, boxesUp, mapLarge)");
        must_call(res, argv[2], "hdr_in_up_box(qB, size, boxesUp, mapLarge)");
        must_call(res, argv[2], "hdr_hold(p, c, m, t, size, K, mapLarge, cmpBox, nr, cA, cB, du, boxesUp, uiA || uiB, o)");
        /* hud_fix 16 (a console trial): the compass held by its box with 10-bit buffers, by ng_hud.glsl's decisions */
        must_call(res, argv[2], "const bool cmpBox = hudRules && hud_compass_box(ui.flags, ui_hud());");
        must_call(res, argv[2], "uiA = uiA || (inA && in_compass(qA, K));");
        must_call(res, argv[2], "uiB = uiB || (inB && in_compass(qB, K));");
        must_call(hdr, argv[3], "if (compass && in_compass(c, k)) {");
        must_call(hdr, argv[3], "hud_compass10_own(mx3(ad3(nr, hdr_other(c, m, t, size))), mx3(ad3(cA, cB)))");
        /* PORT (ps5-mvfg's TEST 5Y, 13e23e1): the vehicle rules and the exit band's seam work skip the HUD's places only
         * without the exact masks, or with hud_fix 8 (his nearhudskip). `exact` is read before nearhud, and nearhud is
         * asked at his three places: the motion check on A, the off-screen rule and the seam feather */
        const char *ex = must_call(res, argv[2], "const bool exact = (ui.flags & UI_EXACT) != 0u;");
        const char *nh = must_call(res, argv[2], "const bool nearhud = nearhudBox && (!exact || (ui.flags & UI_NEARHUD_SKIP) != 0u);");
        EXPECT(ex && nh && ex < nh);
        must_call(nh ? nh : res, argv[2], "if (visA && !nearhud)");
        must_call(nh ? nh : res, argv[2], "keep = !nearhud;");
        must_call(nh ? nh : res, argv[2], "if (rule == 0 && !nearhud && inA && pt.carried && hole)");
        /* both same-place rules (2 and 4) ask `same` */
        const char *r2 = must_call(res, argv[2], "if (du < 3.0 && moving && !passing && same)");
        must_call(r2 ? r2 : res, argv[2], "du < 0.25 * dw && du < 24.0 && dw > 48.0 && same)");
        must_call(hdr, argv[3], "ui_element_up(e)");
        must_call(hdr, argv[3], "hud_in_box_at(q.x, q.y, size.x, size.y, e, large)");
        must_call(hdr, argv[3], "hud_box_own(du, mx3(ad3(nr, other)), mx3(ad3(cA, cB)))");
        must_call(hdr, argv[3], "ivec2(hud_box_beside_x(k), hud_box_beside_y(k))");
        must_call(hdr, argv[3], "hud_box_still_beside(mx3(ad3(px(older, q), px(newer, q))))");
        const char *carry = must_call(hud, argv[4], "const uint carry = hud_carry(ui.frame, uist.w[ST_HUD]);");
        must_call(hud, argv[4], "hud_hold_bits(carry, e, uist.w[ST_VOTES + e], uist.w[ST_HOLD])");
        must_call(hud, argv[4], "hud_map_hold(ui.flags, inside >= 12u, uist.w[ST_MAP_HOLD], carry)");
        must_call(hud, argv[4], "hud_vote_mark(ten, A0.a, B0.a, A1.a, B1.a)");
        must_call(hud, argv[4], "hud_box(e, 0u, true, large), hud_box(e, 1u, true, large)");
        /* NG's own: the vehicle popup's box on top of the Large panel, in half 1's votes, the resolve's sources and its
         * hold (before: the Default place in all three) */
        must_call(hud, argv[4], "const bool large = hud_large(ui.frame, uist.w[ST_HUD]);");
        must_call(hdr, argv[3], "if (up != 0u && hdr_in_up_box(c, size, up, large)) {");
        must_call(hdr, argv[3], "bool hdr_in_up_box(vec2 q, vec2 size, uint up, bool large)");
        must_call(hud, argv[4], "uint(hud_grid_x(e)), ny = uint(hud_grid_y(e))");
        must_call(hud, argv[4], "const uint stride = HUD_GROUPS * 64u;");
        /* the carry is read before half 0 writes the frame into ST_HUD; HUD_GROUPS only in ng_hud.glsl */
        const char *write = strstr(hud, "uist.w[ST_HUD] = (ui.frame << HUD_SHIFT)");
        EXPECT(carry && write && carry < write);
        EXPECT(!strstr(hud, "const uint HUD_GROUPS") && !strstr(hud, "BOX_MONEY") && !strstr(hdr, "ivec2(q * vec2(3840.0"));
        /* PORT (ps5-mvfg's TEST 5V, a0427e3): the travel cue written by half 0 before anything returns, read by the
         * resolve where it asks the hold */
        const char *only = "if (gl_GlobalInvocationID.x != 0u || gl_GlobalInvocationID.y != 0u)\n        return;";
        const char *one = must_call(hud, argv[4], only);
        const char *cue = must_call(hud, argv[4], "uist.w[ST_DRIVE] = drive_next(ui.frame, uist.w[ST_DRIVE], nv, moved);");
        EXPECT(one && cue && one < cue && strstr(one + strlen(only), "return;") > cue);
        must_call(res, argv[2], "drive_hold((ng.flags & FLAG_HOLD_ALWAYS) != 0u, ui.frame, uist.w[ST_DRIVE])");
        /* NG's own: with the setting hud 2 half 0 runs while a UI layer is in use, for the minimap's size alone
         * (core/ui.c plans it so); it writes no cue then, so the resolve's hold stays on as without the check */
        const char *rules = must_call(hud, argv[4], "if ((ui.flags & UI_HUD) != 0u) {\n        uint moved;");
        EXPECT(one && rules && cue && one < rules && rules < cue);
        must_call(read_text(argv[1]), argv[1], "if ((flags & UI_HUD) || have)\n            out[n++] = (struct ui_pass){ UI_HUD0, 1, 1 };");
        must_call(exa, argv[5], "hud_answer(ui.flags, ui.frame, uist.w[ST_HUD])");
        must_call(exa, argv[5], "hud_element_up(hud_fresh(ui.frame, uist.w[ST_HUD]), e, uist.w[ST_VOTES + e], uist.w[ST_HOLD])");

        /* NG's own (dev issue 6): the minimap's size. The check asks it at ng_hud.glsl's points, before hud 1 returns
         * (so with hud 1 too), and holds it as the minimap's answer; the resolve, the 10-bit rules and UI motion read
         * it through hud_large, and the panel's rectangle is hud_map_side's wherever MOTION asks for the panel */
        const char *pts = must_call(hud, argv[4], "ivec2(hud_large_x(k), hud_large_y(k))");
        const char *gds = must_call(hud, argv[4], "ivec2(hud_guard_x(k), hud_guard_y(k))");
        const char *lh = must_call(hud, argv[4], "hud_large_hold(ui.flags, hud_size_voted(ten, voted, inside, insideL, outside),");
        const char *alw = must_call(hud, argv[4], "if ((ui.flags & UI_ALWAYS) != 0u) {");
        EXPECT(carry && pts && gds && lh && alw && carry < pts && pts < lh && gds < lh && lh < alw);
        must_call(hud, argv[4], "HUD_MAP | HUD_COMPASS | (large ? HUD_LARGE : 0u);");
        must_call(hud, argv[4], "(map && large ? HUD_LARGE : 0u);");
        must_call(hud, argv[4], "const bool large = leftL != 0u;");
        /* 10-bit buffers: the points by B's "any UI" mask, and only in a frame that has it (UI_MASK_B); the mask's
         * buffer is read nowhere else in half 0 (without the flag core/ui.c may bind 256 bytes of zeros there) */
        const char *vt = must_call(hud, argv[4], "const bool voted = !ten || (ui.flags & UI_MASK_B) != 0u;");
        const char *vi = must_call(hud, argv[4], "if (voted) {");
        const char *va = must_call(hud, argv[4], "bool voted_at(ivec2 q)\n{\n    if ((ui.flags & UI_HDR) != 0u)\n        return uim(ui.maskB, q);\n"
                                                 "    return fetch(older, q).a >= UI_A && fetch(newer, q).a >= UI_A;\n}");
        EXPECT(vt && vi && pts && gds && lh && vt < vi && vi < pts && vi < gds && va && va < vt);
        {
            const char *h0 = strstr(hud, "#if HALF == 0"), *h1 = strstr(hud, "#elif HALF == 1");
            int reads = 0;
            for (const char *at = h0; at && h1 && (at = strstr(at, "uim(")) && at < h1; at++)
                reads++;
            h0 = h0 ? strstr(h0 + 1, "#if HALF == 0") : NULL; /* the second: main()'s half 0 */
            EXPECT(reads == 1 && h0 && h1 && va && va < h0 && !strstr(hud, "uibuf.w[ui.maskB") );
        }
        must_call(read_text(argv[1]), argv[1], "        flags |= UI_MASK_B;\n        if (mask_of[slot_a] == now - 1) {");
        must_call(exa, argv[5], "bool ui_map_large() { return hud_large(ui.frame, uist.w[ST_HUD]); }");
        const char *ml = must_call(res, argv[2], "const bool mapLarge = ui_map_large();");
        EXPECT(ml && nh && ml < nh);
        must_call(res, argv[2], "hdr_panel(qA, qB, inA, inB, K, mapLarge, uiA, uiB)");
        EXPECT(!strstr(res, ".0, K)") && !strstr(hdr, ".0, k)")); /* no call of on_minimap without the size */
        must_call(hdr, argv[3], "on_minimap(c, 0.0, k, large)");
        must_call(hdr, argv[3], "on_minimap(c, 34.0, k, large)");
        const char *hold = read_text(argv[6]), *umo = read_text(argv[7]);
        must_call(hold, argv[6], "bool on_minimap(vec2 q, float grow, float k, bool large)");
        must_call(hold, argv[6], "vec2(hud_map_side(0u, large), hud_map_side(1u, large))");
        must_call(hold, argv[6], "vec2(hud_map_side(2u, large), hud_map_side(3u, large))");
        EXPECT(!strstr(hold, "1797.0") && !strstr(res, "1797.0") && !strstr(hdr, "1797.0")); /* the rectangle in one place */
        must_call(umo, argv[7], "const bool mapLarge = hud_large(ui.frame, uist.w[ST_HUD]);");
        must_call(umo, argv[7], "(mapLarge ? o.x < 950 && o.y + 32 > 1592 : o.x < 720 && o.y + 32 > 1720)");
        /* FSR3 keeps its own copies (its shaders do not include ng_hud.glsl): the same points, rule and rectangles */
        const char *fh = read_text(argv[8]), *fr = read_text(argv[9]), *fu = read_text(argv[10]);
        must_call(fh, argv[8], "const ivec2 q = ivec2(740 + 40 * i, 1680 + 125 * j);");
        must_call(fh, argv[8], "const ivec2 q0 = ivec2(990, 1700 + 125 * j), q1 = ivec2(740 + 60 * j, 1570);");
        must_call(fh, argv[8], "const bool isLarge = insideP >= 12u && insideL >= 12u && outside <= 2u;");
        must_call(fh, argv[8], "const uint left = clear ? (isLarge ? (ten ? HUD_SIZE_HOLD : HUD_HOLD) + 1u : 0u)");
        must_call(fh, argv[8], "const uint HUD_SIZE_HOLD = 600u;");
        EXPECT(HUD_SIZE_HOLD == 600u);
        must_call(fh, argv[8], "const bool voted = !ten || (pc.ui & UI_MASK_B) != 0u;");
        must_call(fh, argv[8], "const uint UI_MASK_B = 2048u;");
        EXPECT(UI_MASK_B == 2048u);
        must_call(fh, argv[8], "const uint HUD_MAP = 1u, HUD_COMPASS = 2u, HUD_LARGE = 4u, HUD_SHIFT = 5u, HUD_SEQ = 0x07ffffffu;");
        must_call(fh, argv[8], "e == 2 && large ? ivec4(60, 1387, 675, 1627) : BOXES[e]");
        must_call(fr, argv[9], "large ? vec2(94.0, 1669.0) : vec2(94.0, 1797.0), hi = large ? vec2(868.0, 2075.0) : vec2(638.0, 2075.0);");
        must_call(fr, argv[9], "const bool map_large = hudFresh && (hudBits & 4u) != 0u;");
        must_call(fr, argv[9], "(large ? q.y >= 1387 && q.y < 1627 : q.y >= 1515 && q.y < 1755)");
        must_call(fu, argv[10], "(mapLarge ? o.x < 950 && o.y + 32 > 1592 : o.x < 720 && o.y + 32 > 1720)");
        must_call(fu, argv[10], "(tags.tag[3] & 4u) != 0u;");
        /* the Large panel's hold in frames that cannot vote: FSR3's copy of hud_large_hold's rule (one off for each
         * game frame the check runs in, after a gap too; none for the same game frame again) */
        must_call(fh, argv[8], "const bool same = (tags.tag[3] >> HUD_SHIFT) == (pc.seq & HUD_SEQ);");
        must_call(fh, argv[8], ": (same ? was : was > 1u ? was - 1u : 0u);");
        /* with 10-bit frames only a clear answer is a vote (ng_hud.glsl hud_size_voted), FSR3's copy the same numbers */
        must_call(fh, argv[8], "const bool clear = voted && (!ten || isLarge || (insideP >= 12u && insideL <= 4u));");
        EXPECT(hud_size_voted(true, true, 16u, 16u, 0u) && hud_size_voted(true, true, 16u, 0u, 8u) && hud_size_voted(true, true, 12u, 4u, 0u));
        EXPECT(!hud_size_voted(true, true, 16u, 16u, 3u) && !hud_size_voted(true, true, 0u, 0u, 0u) &&
               !hud_size_voted(true, true, 16u, 5u, 0u) && !hud_size_voted(true, true, 11u, 0u, 0u) &&
               !hud_size_voted(true, false, 16u, 16u, 0u));
        EXPECT(hud_size_voted(false, true, 0u, 0u, 8u) && hud_size_voted(false, true, 16u, 16u, 3u));
        /* a popup on the guard points over a Large panel: the hold is counted down, not ended */
        EXPECT(hud_large_hold(UI_HDR | UI_MASK_B, hud_size_voted(true, true, 16u, 16u, 3u), hud_large_seen(16u, 16u, 3u), 61u,
                              CARRY_NEXT) == 60u &&
               hud_large_hold(UI_HDR | UI_MASK_B, hud_size_voted(true, true, 16u, 0u, 0u), hud_large_seen(16u, 0u, 0u), 61u,
                              CARRY_NEXT) == 0u);
        /* the rim with 10-bit buffers: the strip and the ring out to 110 px by ng_hud.glsl's rules; FSR3's resolve has
         * ps5-mvfg's own (its number for 10-bit frames is HUD_RIM10) */
        must_call(hdr, argv[3], "hud_rim10_own(mx3(ad3(nr, other)), dwr)");
        must_call(hdr, argv[3], "!on_minimap(c, 110.0, k, large) || !hud_rim10_far(dwr, known)");
        must_call(fr, argv[9], "float mapFringe = is_10bit() ? 16.0 : 36.0;");
        /* the compass's box with 10-bit buffers (hud_fix 16): FSR3's numbers are HUD_CMP10_PLACE and HUD_CMP10_APART */
        must_call(fr, argv[9], "float unexpDiff = is_10bit() ? 10.0 : 24.0;");
        must_call(fr, argv[9], "float unexpDw = is_10bit() ? 16.0 : 36.0;");
        must_call(fr, argv[9], "else if (map_up && on_minimap(c, 110.0, map_large) && dw > mapFringe)");
        /* POST's 10-bit pass: the minimap's box by hud_post_map and the size core/post.c hands it; core/post.c reads
         * the answer word by ng_hud.glsl's bits, MOTION and FSR3 each tell it their check's */
        const char *sharp = read_text(argv[11]), *post = read_text(argv[12]);
        must_call(sharp, argv[11], "hud_post_map(q.x, q.y, post.large != 0u)");
        must_call(sharp, argv[11], "layout(set = 0, binding = 3, std140) uniform NgPost {\n    uint large;\n} post;");
        EXPECT(!strstr(sharp, "q.x < 720.0"));
        EXPECT(define_of(post, "HUD_LARGE") == (long)HUD_LARGE && define_of(post, "HUD_SHIFT") == (long)HUD_SHIFT &&
               define_of(post, "HUD_SEQ") == (long)HUD_SEQ);
        must_call(post, argv[12], "hud_large = ((frame - (word >> HUD_SHIFT)) & HUD_SEQ) <= HUD_AGE && (word & HUD_LARGE) != 0;");
        must_call(read_text(argv[1]), argv[1], "post_hud_answer(st[ST_HUD], now);");
        must_call(read_text(argv[13]), argv[13], "post_hud_answer(*answer, seq);");
    }

    /* --- NG's own (dev issue 6): the Large minimap panel. Its rectangle, the check's points and rule, the answer --- */
    {
        EXPECT(HUD_LARGE == 4u && (HUD_LARGE & (HUD_MAP | HUD_COMPASS)) == 0u && HUD_LARGE < (1u << HUD_SHIFT));
        /* the two rectangles: ps5-mvfg's Default (94,1797)-(638,2075), and Large measured on the console (outer edge
         * 63.5..898.5 x 1638.5..2105.5, the same corner radius 30.5 and the same bottom left corner) */
        EXPECT(hud_map_side(0u, false) == 94.0f && hud_map_side(1u, false) == 1797.0f && hud_map_side(2u, false) == 638.0f &&
               hud_map_side(3u, false) == 2075.0f);
        EXPECT(hud_map_side(0u, true) - 30.5f == 63.5f && hud_map_side(1u, true) - 30.5f == 1638.5f &&
               hud_map_side(2u, true) + 30.5f == 898.5f && hud_map_side(3u, true) + 30.5f == 2105.5f);
        EXPECT(hud_map_side(0u, true) == hud_map_side(0u, false) && hud_map_side(3u, true) == hud_map_side(3u, false));
        /* the Default panel lies inside the Large one: a Large panel passes ps5-mvfg's own 16 points too */
        for (int j = 0; j < 4; j++)
            for (int i = 0; i < 4; i++)
                EXPECT(in_panel(150 + 140 * i, 1830 + 65 * j, 0.0f, false) && in_panel(150 + 140 * i, 1830 + 65 * j, 0.0f, true));
        /* the 16 Large points: inside the Large panel's core rectangle; outside the Default panel grown by its hold
         * ring's 40 px (its rim and blips: 34), right of the vehicle popup's box (x < 675) and of the Default panel's
         * fixed-HUD box of UI motion (x < 720) */
        for (int k = 0; k < 16; k++) {
            const int x = hud_large_x(k), y = hud_large_y(k);
            EXPECT((float)x >= hud_map_side(0u, true) && (float)x <= hud_map_side(2u, true) &&
                   (float)y >= hud_map_side(1u, true) && (float)y <= hud_map_side(3u, true));
            EXPECT(!in_panel(x, y, 40.0f, false) && x >= hud_box(2u, 2u, false, false) + 55 && x >= 720);
            for (int n = 0; n < k; n++)
                EXPECT(hud_large_x(n) != x || hud_large_y(n) != y);
        }
        /* the 8 guard points: outside the Large panel and its rim (34 px), on the 3840 x 2160 picture, four beside it
         * and four above it; the four above it right of the popup's box, which with a Large panel is up there */
        int beside = 0, above = 0;
        for (int k = 0; k < 8; k++) {
            const int x = hud_guard_x(k), y = hud_guard_y(k);
            EXPECT(!in_panel(x, y, 34.0f, true) && !in_panel(x, y, 40.0f, false) && x < 3840 && y < 2160);
            EXPECT(x >= hud_box(2u, 2u, false, false) + 55);
            beside += (float)x > hud_map_side(2u, true) + 64.5f && (float)y >= hud_map_side(1u, true);
            above += (float)y < hud_map_side(1u, true) - 64.5f && (float)x <= hud_map_side(2u, true) + 64.5f;
        }
        EXPECT(beside == 4 && above == 4);
        /* the rule: ps5-mvfg's 12 of 16 for the panel, 12 of the 16 Large points, at most 2 of the guards */
        EXPECT(hud_large_seen(16u, 16u, 0u) && hud_large_seen(12u, 12u, 2u));
        EXPECT(!hud_large_seen(11u, 16u, 0u) && !hud_large_seen(16u, 11u, 0u) && !hud_large_seen(16u, 16u, 3u));
        /* a Default panel: none of the Large points; a mark over the whole corner (an overexposed ground, a 10-bit
         * frame): every guard */
        EXPECT(!hud_large_seen(16u, 0u, 0u) && !hud_large_seen(16u, 16u, 8u));

        /* the answer: this frame's or the one before's, as the minimap's; hud_answer's bits are not touched by it */
        const uint word = (100u << HUD_SHIFT) | HUD_MAP | HUD_LARGE;
        EXPECT(hud_answer(UI_HUD, 100u, word) == HUD_MAP && hud_answer(UI_HUD, 101u, word | HUD_COMPASS) == (HUD_MAP | HUD_COMPASS));
        /* (whatever the flags: hud 1, the exact masks, no layer in use, 10-bit buffers. The word alone says it; with
         * 10-bit buffers the check sets the bit only by the UI layer's mask, below) */
        EXPECT(hud_large(100u, word) && hud_large(101u, word) && !hud_large(102u, word) && !hud_large(99u, word));
        EXPECT(!hud_large(100u, word & ~HUD_LARGE));
        /* no check's word of this frame: the Default panel, as before */
        EXPECT(!hud_large(5000u, 0u));

        /* half 0 over game frames. Without hud_fix 2 the size is the check's own, frame by frame, and never without
         * the minimap */
        uint st[32] = { 0 };
        half0_size(st, 100u, UI_HUD, true, true);
        EXPECT((st[0] & 7u) == (HUD_MAP | HUD_LARGE));
        half0_size(st, 101u, UI_HUD, true, false);
        EXPECT((st[0] & 7u) == HUD_MAP && st[19] == 0u);
        half0_size(st, 102u, UI_HUD, false, false);
        EXPECT((st[0] & 7u) == 0u);
        /* hud 2 (no UI_HUD: the check runs for the size alone, while a UI layer is in use): the size as with the
         * rules on, 8-bit and 10-bit, and none of the resolve's HUD rules by its answer */
        for (uint ten = 0u; ten < 2u; ten++) {
            const uint off = ten ? UI_HDR | UI_MASK_B | UI_MASKS : UI_MASKS;
            uint s2[32] = { 0 };
            half0_size(s2, 100u, off, true, true);
            EXPECT((s2[0] & 7u) == (HUD_MAP | HUD_LARGE) && hud_large(100u, s2[0]) && hud_large(101u, s2[0]));
            EXPECT(hud_map_rules(off, hud_answer(off, 100u, s2[0])) == 0u && !hud_compass_px(off, HUD_COMPASS, 1.0f) &&
                   !hud_compass_box(off, HUD_COMPASS));
            half0_size(s2, 101u, off, true, false);
            EXPECT((s2[0] & 7u) == HUD_MAP && !hud_large(101u, s2[0]));
        }
        half0_size(st, 103u, UI_HUD | UI_ALWAYS, true, true);
        EXPECT((st[0] & 7u) == (HUD_MAP | HUD_COMPASS | HUD_LARGE));
        half0_size(st, 104u, UI_HUD | UI_ALWAYS, true, false);
        EXPECT((st[0] & 7u) == (HUD_MAP | HUD_COMPASS));
        /* 10-bit buffers without B's masks (no layer in use: none found, UI Masks Off): no vote, the minimap up,
         * never Large, with the element boxes and without, with hud 1 too */
        half0_size(st, 105u, UI_HUD | UI_HDR | UI_BOXES, true, true);
        EXPECT((st[0] & 7u) == HUD_MAP);
        half0_size(st, 106u, UI_HUD | UI_HDR, true, true);
        EXPECT((st[0] & 7u) == HUD_MAP && st[19] == 0u);
        half0_size(st, 107u, UI_HUD | UI_HDR | UI_ALWAYS, true, true);
        EXPECT((st[0] & 7u) == (HUD_MAP | HUD_COMPASS) && st[19] == 0u);
        /* hud_fix 2: the size held with the minimap, HUD_HOLD game frames after the last frame it was seen in */
        memset(st, 0, sizeof st);
        const uint f = UI_HUD | UI_MAP_HOLD;
        half0_size(st, 100u, f, true, true);
        int up = 0, large = 0;
        for (uint frame = 101u; frame < 300u; frame++) {
            half0_size(st, frame, f, false, false);
            up += (st[0] & HUD_MAP) != 0u, large += (st[0] & HUD_LARGE) != 0u;
            EXPECT(!(st[0] & HUD_LARGE) || (st[0] & HUD_MAP));
        }
        EXPECT(up == (int)HUD_HOLD && large == (int)HUD_HOLD);
        /* the panel switched to Default in the game's settings: Large for HUD_HOLD frames more, then Default */
        memset(st, 0, sizeof st);
        half0_size(st, 100u, f, true, true);
        large = 0;
        for (uint frame = 101u; frame < 300u; frame++) {
            half0_size(st, frame, f, true, false);
            EXPECT(st[0] & HUD_MAP);
            large += (st[0] & HUD_LARGE) != 0u;
        }
        EXPECT(large == (int)HUD_HOLD);
        /* not carried over a gap in the check's runs */
        memset(st, 0, sizeof st);
        half0_size(st, 100u, f, true, true), half0_size(st, 103u, f, true, false);
        EXPECT((st[0] & 7u) == HUD_MAP && st[19] == 0u);

        /* --- 10-bit buffers: the size by B's mask (UI_MASK_B), whatever else the frame has: the masks of both frames
         * or not, the self-check agreeing (UI_EXACT, no boxes then) or not, hud 1 --- */
        const uint t = UI_HUD | UI_HDR, tm = t | UI_MASK_B;
        EXPECT(hud_large_hold(tm, true, true, 0u, CARRY_NONE) == HUD_SIZE_HOLD + 1u && hud_large_hold(tm, true, false, 61u, CARRY_NEXT) == 0u);
        /* a frame that cannot vote: the last vote counted down, with or without hud_fix 2; over a gap in the check's
         * runs it is kept, less the one of this frame (the frames after a gap are the ones without masks), and a vote
         * after one decides */
        EXPECT(hud_large_hold(t, false, false, 61u, CARRY_NEXT) == 60u && hud_large_hold(t | UI_MAP_HOLD, false, false, 61u, CARRY_NEXT) == 60u &&
               hud_large_hold(t, false, true, 61u, CARRY_NEXT) == 60u && hud_large_hold(t, false, false, 61u, CARRY_SAME) == 61u &&
               hud_large_hold(t, false, false, 1u, CARRY_NEXT) == 0u && hud_large_hold(t, false, false, 0u, CARRY_NEXT) == 0u &&
               hud_large_hold(t, false, false, 61u, CARRY_NONE) == 60u && hud_large_hold(t, false, false, 0u, CARRY_NONE) == 0u &&
               hud_large_hold(t, false, false, 1u, CARRY_NONE) == 0u && hud_large_hold(t, false, false, 1u, CARRY_SAME) == 1u &&
               hud_large_hold(tm, true, false, 61u, CARRY_NONE) == 0u && hud_large_hold(tm | UI_MAP_HOLD, true, false, 61u, CARRY_NONE) == 0u);
        /* with 8-bit buffers (voted always) it is hud_map_hold */
        for (uint left = 0u; left < 63u; left += 31u)
            for (uint carry = CARRY_NONE; carry <= CARRY_SAME; carry++)
                for (uint fl = 0u; fl < 2u; fl++)
                    for (uint sn = 0u; sn < 2u; sn++)
                        EXPECT(hud_large_hold(fl ? UI_MAP_HOLD : 0u, true, sn != 0u, left, carry) ==
                               hud_map_hold(fl ? UI_MAP_HOLD : 0u, sn != 0u, left, carry));
        static const uint with[] = { 0u, UI_BOXES, UI_MASKS, UI_MASKS | UI_EXACT, UI_ALWAYS, UI_MASKS | UI_BOXES };
        for (unsigned i = 0; i < sizeof with / sizeof with[0]; i++) {
            const uint also = (with[i] & UI_ALWAYS) ? HUD_COMPASS : 0u;
            memset(st, 0, sizeof st);
            half0_size(st, 100u, tm | with[i], true, true);
            EXPECT((st[0] & 7u) == (HUD_MAP | HUD_LARGE | also) && hud_large(100u, st[0]) && hud_large(101u, st[0]));
            /* the Default panel in the mask: Default at once (no hud_fix 2) */
            half0_size(st, 101u, tm | with[i], true, false);
            EXPECT((st[0] & 7u) == (HUD_MAP | also) && !hud_large(101u, st[0]));
            /* nothing of the minimap in the mask (the HUD hidden): the minimap's answer stays up (by its place), not Large */
            half0_size(st, 102u, tm | with[i], false, false);
            EXPECT((st[0] & 7u) == (HUD_MAP | also));
        }
        /* a frame without B's masks between frames with (the game did not call its upscaler): the Large panel stays */
        memset(st, 0, sizeof st);
        half0_size(st, 100u, tm, true, true);
        half0_size(st, 101u, t, true, true);
        EXPECT((st[0] & 7u) == (HUD_MAP | HUD_LARGE) && st[19] == HUD_SIZE_HOLD);
        half0_size(st, 102u, tm, true, true);
        EXPECT((st[0] & 7u) == (HUD_MAP | HUD_LARGE) && st[19] == HUD_SIZE_HOLD + 1u);
        /* the layer dropped (no masks from here on): Large for HUD_SIZE_HOLD game frames more, then the Default place */
        large = 0;
        for (uint frame = 103u; frame < 1000u; frame++) {
            half0_size(st, frame, t | (frame & 1u ? UI_BOXES : 0u), true, true);
            EXPECT(st[0] & HUD_MAP);
            large += (st[0] & HUD_LARGE) != 0u;
        }
        EXPECT(large == (int)HUD_SIZE_HOLD);
        /* the check did not run for a while (MOTION rested, a pause, a debug capture's read-out) and the layer was
         * dropped over it: the frames after it have no masks, and the Large panel stays in them (console captures
         * 2026-12-13: the Default rectangle there, the icons on the Large panel's rim double), counted down from where
         * it was, HUD_SIZE_HOLD of the check's game frames in all at most; a frame with masks votes anew, either way */
        memset(st, 0, sizeof st);
        half0_size(st, 100u, tm, true, true), half0_size(st, 103u, t, true, true);
        EXPECT((st[0] & 7u) == (HUD_MAP | HUD_LARGE) && st[19] == HUD_SIZE_HOLD && hud_large(103u, st[0]));
        half0_size(st, 104u, t, true, true);
        EXPECT((st[0] & 7u) == (HUD_MAP | HUD_LARGE) && st[19] == HUD_SIZE_HOLD - 1u);
        half0_size(st, 104u, t, true, true); /* the same game frame again (a second added frame): not counted twice */
        EXPECT((st[0] & 7u) == (HUD_MAP | HUD_LARGE) && st[19] == HUD_SIZE_HOLD - 1u);
        half0_size(st, 105u, tm, true, false); /* the Default panel in the mask: the size was changed in the pause menu */
        EXPECT((st[0] & 7u) == HUD_MAP && st[19] == 0u);
        memset(st, 0, sizeof st);
        half0_size(st, 100u, tm, true, true);
        /* the check never in two game frames in a row and never a mask (the size changed to Default and the layer
         * not found again, added frames only now and then): each of its game frames is counted, the hold runs out
         * after HUD_SIZE_HOLD of them and the Default place is back. One step and gaps of mixed lengths, two added frames
         * a game frame */
        for (uint step = 2u; step <= 9u; step += 7u) {
            memset(st, 0, sizeof st);
            half0_size(st, 100u, tm, true, true);
            large = 0;
            int runs = 0;
            for (uint frame = 200u; frame < 9000u; frame += step + (step == 9u ? frame % 5u : 0u), runs++) {
                half0_size(st, frame, t, true, true), half0_size(st, frame, t, true, true);
                large += (st[0] & HUD_LARGE) != 0u;
            }
            EXPECT(runs > (int)HUD_SIZE_HOLD + 100 && large == (int)HUD_SIZE_HOLD && st[19] == 0u && (st[0] & 7u) == HUD_MAP);
        }
        /* a Default panel stays Default over a gap */
        memset(st, 0, sizeof st);
        half0_size(st, 100u, tm, true, false), half0_size(st, 103u, t, true, true);
        EXPECT((st[0] & 7u) == HUD_MAP && st[19] == 0u);
        /* the rim's 10-bit rules (hdr.glsl hdr_hold): ps5-mvfg's FSR3 number, 16 codes; out to 110 px only where no
         * sample was thrown out as the panel's or a box's */
        EXPECT(HUD_RIM10 == 16.0f && !hud_rim10_own(16.0f, 16.0f) && hud_rim10_own(16.5f, 0.0f) && hud_rim10_own(0.0f, 16.5f));
        EXPECT(hud_rim10_far(16.5f, false) && !hud_rim10_far(16.0f, false) && !hud_rim10_far(200.0f, true));
        /* POST's box for the minimap with 10-bit buffers: ps5-mvfg's around the Default panel, the same margins around
         * the Large one; each holds its panel (and the rim's 34 px right of x 40), and the Large one all of the Default one */
        EXPECT(hud_post_map(40.0f, 1720.0f, false) && !hud_post_map(39.5f, 1720.0f, false) && !hud_post_map(40.0f, 1719.5f, false) &&
               !hud_post_map(720.0f, 2000.0f, false) && hud_post_map(719.5f, 2149.5f, false) && !hud_post_map(700.0f, 2150.0f, false));
        EXPECT(hud_post_map(40.0f, 1592.0f, true) && !hud_post_map(40.0f, 1591.5f, true) && hud_post_map(949.5f, 2149.5f, true) &&
               !hud_post_map(950.0f, 2000.0f, true) && !hud_post_map(800.0f, 1700.0f, false) && hud_post_map(800.0f, 1700.0f, true));
        EXPECT(720.0f - (hud_map_side(2u, false) + 30.5f) == 950.0f - (hud_map_side(2u, true) + 30.5f) &&
               (hud_map_side(1u, false) - 30.5f) - 1720.0f == (hud_map_side(1u, true) - 30.5f) - 1592.0f);
        for (int y = 1500; y < 2160; y += 3)
            for (int x = 0; x < 1100; x += 3) {
                EXPECT(!in_panel(x, y, x < 40 ? 0.0f : 34.0f, false) || hud_post_map((float)x, (float)y, false));
                EXPECT(!in_panel(x, y, x < 40 ? 0.0f : 34.0f, true) || hud_post_map((float)x, (float)y, true));
                EXPECT(!hud_post_map((float)x, (float)y, false) || hud_post_map((float)x, (float)y, true));
            }
        /* the elements' holds with 10-bit buffers: none without the boxes, and none left over when they come on */
        memset(st, 0, sizeof st);
        st[0] = (99u << HUD_SHIFT), st[6] = 63u, st[1] = 100u | (100u << 16);
        half0_size(st, 100u, tm, true, true);
        EXPECT(st[6] == 0u && st[1] == 0u);
        half0_size(st, 101u, tm | UI_BOXES, true, true);
        EXPECT(st[6] == 0u);
    }

    /* --- the check's answer: this frame's or the one before's, hud 1 always (ps5-mvfg r14) --- */
    {
        const uint word = (100u << HUD_SHIFT) | HUD_MAP;
        EXPECT(hud_answer(UI_HUD, 100u, word) == HUD_MAP && hud_answer(UI_HUD, 101u, word) == HUD_MAP);
        EXPECT(hud_answer(UI_HUD, 102u, word) == 0u && hud_answer(UI_HUD, 99u, word) == 0u);
        EXPECT(hud_answer(UI_HUD | UI_ALWAYS, 5000u, 0u) == (HUD_MAP | HUD_COMPASS));
        /* the frame number wraps in the 27 bits the word keeps */
        EXPECT(hud_answer(UI_HUD, HUD_SEQ + 1u, (HUD_SEQ << HUD_SHIFT) | HUD_COMPASS) == HUD_COMPASS);
        EXPECT(hud_fresh(101u, word) && !hud_fresh(103u, word));
    }

    /* --- the minimap's rules (8-bit resolve) --- */
    {
        const uint layer = UI_HUD, none = UI_HUD | UI_MARKS_ONLY;
        /* PORT (ps5-mvfg map_up = fresh && HUD_MAP, beta1 image-quality D3): no layer in use, the check says up: his
         * minimap rules (panel as a source, rules 10 / 13 / 14) run. g-base: MAP_ON alone (the rings by place) */
        EXPECT(hud_map_rules(none, HUD_MAP) == (MAP_UP | MAP_ON));
        /* as g-base: no layer and the check does not see it: the rings by place (NG's own), not his 10 / 13 / 14 */
        EXPECT(hud_map_rules(none, 0u) == MAP_ON);
        /* as g-base: a layer in use, by the check alone, as ps5-mvfg */
        EXPECT(hud_map_rules(layer, HUD_MAP) == (MAP_UP | MAP_ON) && hud_map_rules(layer, HUD_COMPASS) == 0u);
        /* as g-base: the exact masks or hud 2: no minimap rule at all (his hm without bit 0) */
        EXPECT(hud_map_rules(layer | UI_EXACT, HUD_MAP) == 0u && hud_map_rules(none | UI_EXACT, HUD_MAP) == 0u);
        EXPECT(hud_map_rules(UI_MARKS_ONLY, HUD_MAP) == 0u && hud_map_rules(0u, HUD_MAP | HUD_COMPASS) == 0u);
        /* hud 1 through the answer */
        EXPECT(hud_map_rules(none | UI_ALWAYS, hud_answer(none | UI_ALWAYS, 7u, 0u)) == (MAP_UP | MAP_ON));
    }

    /* --- the compass per pixel (8-bit resolve) --- */
    {
        const uint layer = UI_HUD, none = UI_HUD | UI_MARKS_ONLY;
        /* PORT (ps5-mvfg's cmp8 = compass_up && !hdr && hm bit 0): the check sees it, with or without a layer in use */
        EXPECT(hud_compass_px(none, HUD_COMPASS, 1.0f) && hud_compass_px(layer, HUD_COMPASS | HUD_MAP, 1.0f));
        EXPECT(!hud_compass_px(none, 0u, 1.0f) && !hud_compass_px(layer, HUD_MAP, 1.0f));
        /* hud 1 through the answer; not with the exact masks, hud 2 or 10-bit buffers (his bar as one box there) */
        EXPECT(hud_compass_px(none | UI_ALWAYS, hud_answer(none | UI_ALWAYS, 7u, 0u), 1.0f));
        EXPECT(!hud_compass_px(layer | UI_MASKS | UI_EXACT, HUD_COMPASS, 1.0f) &&
               !hud_compass_px(UI_MARKS_ONLY, HUD_COMPASS, 1.0f) && !hud_compass_px(none | UI_HDR, HUD_COMPASS, 1.0f) &&
               !hud_compass_px(none | UI_HDR | UI_BOXES, HUD_COMPASS, 1.0f));
        /* an answer of an older frame: none */
        EXPECT(!hud_compass_px(none, hud_answer(none, 9u, (7u << HUD_SHIFT) | HUD_COMPASS), 1.0f) &&
               hud_compass_px(none, hud_answer(none, 8u, (7u << HUD_SHIFT) | HUD_COMPASS), 1.0f));
        /* a 4K output only (his code is for 4K alone, its taps are his pixels): not on a 1080p or 1440p output, nor on
         * motion_test's 960 x 540, whatever the check says (as before the port) */
        EXPECT(!hud_compass_px(none, HUD_COMPASS, 0.5f) && !hud_compass_px(layer, HUD_COMPASS, 1440.0f / 2160.0f) &&
               !hud_compass_px(none | UI_ALWAYS, hud_answer(none | UI_ALWAYS, 7u, 0u), 0.25f));
        /* hud_fix 16 (a console trial; core/motion_flags.h sets its flag with 10-bit buffers, the HUD rules on and no
         * exact masks): the bar held by its box while the check sees the compass, or with hud 1. Not without the flag
         * (the default: no compass rule with 10-bit buffers, as before), not while the compass is not seen. His FSR3
         * numbers for 10-bit frames (fi_resolve.comp unexpDiff 10, unexpDw 16; the text check further up holds FSR3's) */
        const uint ten = UI_HUD | UI_HDR | UI_BOXES;
        EXPECT(hud_compass_box(ten | UI_COMPASS_BOX, HUD_COMPASS) && hud_compass_box(ten | UI_COMPASS_BOX, HUD_COMPASS | HUD_MAP));
        EXPECT(!hud_compass_box(ten, HUD_COMPASS) && !hud_compass_box(ten | UI_COMPASS_BOX, HUD_MAP));
        EXPECT(hud_compass_box(ten | UI_ALWAYS | UI_COMPASS_BOX, hud_answer(ten | UI_ALWAYS, 7u, 0u)) &&
               !hud_compass_box(ten | UI_COMPASS_BOX, hud_answer(ten, 9u, (7u << HUD_SHIFT) | HUD_COMPASS)));
        EXPECT(HUD_CMP10_PLACE == 10.0f && HUD_CMP10_APART == 16.0f);
        EXPECT(hud_compass10_own(10.5f, 0.0f) && hud_compass10_own(0.0f, 16.5f) && !hud_compass10_own(10.0f, 16.0f));
    }

    /* --- ps5-mvfg's same-place rules (his 4 and 6): off at the default as in g-base, same_place 2 his nostillmean --- */
    {
        /* as g-base: same_place 0, nowhere: 8-bit and 10-bit, every HUD setting, masks or not */
        static const uint cases[] = { 0u, UI_HUD, UI_HUD | UI_ALWAYS, UI_HUD | UI_MARKS_ONLY, UI_HUD | UI_MASKS,
                                      UI_HUD | UI_MASKS | UI_EXACT, UI_EXACT, UI_HUD | UI_BOXES | UI_HDR, UI_MAP_HOLD };
        for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++)
            EXPECT(!hud_same_rules(false, false, cases[i], false) && !hud_same_rules(false, false, cases[i], true));
        /* PORT (same_place 2): 10-bit buffers without the exact masks: the UI is not known (no mark), the rules run */
        EXPECT(hud_same_rules(false, true, UI_HUD, true) && hud_same_rules(false, true, UI_HUD | UI_ALWAYS, true));
        EXPECT(hud_same_rules(false, true, UI_HUD | UI_MASKS, true)); /* both masks there, the self-check not agreeing */
        /* PORT (same_place 2): hud 2 (his nohudmask: marks false), 8-bit and 10-bit */
        EXPECT(hud_same_rules(false, true, 0u, false) && hud_same_rules(false, true, 0u, true));
        /* same_place 2, the UI known: the exact masks, or the 8-bit mark with the HUD rules on: not run (his uiKnown) */
        EXPECT(!hud_same_rules(false, true, UI_HUD | UI_MASKS | UI_EXACT, true) && !hud_same_rules(false, true, UI_EXACT, false));
        EXPECT(!hud_same_rules(false, true, UI_HUD, false) && !hud_same_rules(false, true, UI_HUD | UI_MARKS_ONLY, false));
        /* as g-base: same_place 1 runs them everywhere */
        EXPECT(hud_same_rules(true, false, UI_HUD | UI_EXACT, false) && hud_same_rules(true, false, UI_HUD, false) &&
               hud_same_rules(true, false, 0u, true) && hud_same_rules(true, true, UI_EXACT, true));
    }

    /* --- the check's state between its runs (hud_carry) --- */
    {
        const uint w = 500u << HUD_SHIFT;
        EXPECT(hud_carry(501u, w) == CARRY_NEXT && hud_carry(500u, w) == CARRY_SAME);
        EXPECT(hud_carry(502u, w) == CARRY_NONE && hud_carry(499u, w) == CARRY_NONE && hud_carry(100000u, w) == CARRY_NONE);
        EXPECT(hud_carry(0u, HUD_SEQ << HUD_SHIFT) == CARRY_NEXT); /* across the 27 bits' wrap */
    }

    /* --- the check's minimap answer held (hud_fix 2, NG's own; as ps5-mvfg's element hold: HUD_HOLD frames after) --- */
    {
        uint st[32] = { 0 };
        const uint f = UI_HUD | UI_MAP_HOLD;
        half0(st, 100u, f, true);
        int up = 0;
        uint frame = 101u;
        for (; frame < 300u; frame++) {
            half0(st, frame, f, false);
            if (!(st[0] & HUD_MAP))
                break;
            up++;
        }
        /* up in the frame it was seen in and HUD_HOLD game frames after it (g-base had no hold: 0 after) */
        EXPECT(up == (int)HUD_HOLD && frame == 100u + HUD_HOLD + 1u);
        /* two added frames per game frame: still HUD_HOLD game frames, not runs */
        memset(st, 0, sizeof st);
        half0(st, 100u, f, true), half0(st, 100u, f, false);
        up = 0;
        for (frame = 101u; frame < 300u; frame++) {
            half0(st, frame, f, false);
            const bool a = (st[0] & HUD_MAP) != 0u;
            half0(st, frame, f, false);
            EXPECT(a == ((st[0] & HUD_MAP) != 0u));
            if (!a)
                break;
            up++;
        }
        EXPECT(up == (int)HUD_HOLD);
        /* one frame missed in between: still up */
        memset(st, 0, sizeof st);
        half0(st, 100u, f, true), half0(st, 101u, f, false), half0(st, 102u, f, true), half0(st, 103u, f, false);
        EXPECT((st[0] & HUD_MAP) && st[17] == HUD_HOLD);
        /* the check not run for a while (a game frame with no added frame): the hold is not carried over the gap */
        memset(st, 0, sizeof st);
        half0(st, 100u, f, true), half0(st, 103u, f, false);
        EXPECT(!(st[0] & HUD_MAP) && st[17] == 0u);
        /* as g-base: hud_fix 2 off: the answer is the check's own, frame by frame */
        memset(st, 0, sizeof st);
        half0(st, 100u, UI_HUD, true);
        EXPECT(st[0] & HUD_MAP);
        half0(st, 101u, UI_HUD, false);
        EXPECT(!(st[0] & HUD_MAP) && st[17] == 0u);
        EXPECT(hud_map_hold(0u, false, HUD_HOLD, CARRY_NEXT) == 0u && hud_map_hold(0u, true, 0u, CARRY_NONE) != 0u);
    }

    /* --- the element boxes (hud_fix 4 with 10-bit buffers): ps5-mvfg's places and numbers --- */
    {
        /* held in (mvfg.comp BOX_MONEY .. BOX_NOTIF), x0 y0 x1 y1 */
        static const int held[5][4] = { { 3330, 40, 3840, 345 }, { 60, 45, 540, 215 }, { 60, 1515, 675, 1755 },
                                         { 2990, 1560, 3780, 2112 }, { 3150, 760, 3800, 1060 } };
        /* votes counted in (his pass 7 half 1: the money's own smaller box) */
        static const int votes[5][4] = { { 3495, 48, 3785, 205 }, { 60, 45, 540, 215 }, { 60, 1515, 675, 1755 },
                                          { 2990, 1560, 3780, 2112 }, { 3150, 760, 3800, 1060 } };
        for (uint e = 0; e < HUD_ELEMENTS; e++)
            for (uint i = 0; i < 4; i++) {
                EXPECT(hud_box(e, i, false, false) == held[e][i]);
                EXPECT(hud_box(e, i, true, false) == votes[e][i]);
                /* NG's own, the Large minimap panel: the vehicle popup's box alone moves, up by what the Large panel's
                 * upper edge is higher than the Default one's; the others stay. FSR3's copy of the box (the text
                 * check above: 60..675 x 1387..1627) is the same. Before: the Default place with either panel */
                const int up = e == 2u && (i & 1u) != 0u ? 128 : 0;
                EXPECT(hud_box(e, i, false, true) == held[e][i] - up && hud_box(e, i, true, true) == votes[e][i] - up);
            }
        EXPECT(HUD_POPUP_LARGE == 128 && (float)HUD_POPUP_LARGE == hud_map_side(1u, false) - hud_map_side(1u, true));
        EXPECT(hud_box(2u, 1u, false, true) == 1387 && hud_box(2u, 3u, false, true) == 1627);
        /* the popup's box is above its panel's outer edge (the core rectangle less its corners' 30.5), in both sizes */
        EXPECT((float)hud_box(2u, 3u, false, false) < hud_map_side(1u, false) - 30.5f &&
               (float)hud_box(2u, 3u, false, true) < hud_map_side(1u, true) - 30.5f);
        EXPECT(hud_in_box(300, 1400, 2u, true) && !hud_in_box(300, 1400, 2u, false) && !hud_in_box(300, 1700, 2u, true) &&
               hud_in_box(300, 1700, 2u, false) && hud_in_box(60, 1626, 2u, true) && !hud_in_box(60, 1627, 2u, true));
        EXPECT(hud_in_box_at(150.0f, 700.0f, 1920.0f, 1080.0f, 2u, true) && !hud_in_box_at(150.0f, 700.0f, 1920.0f, 1080.0f, 2u, false));
        /* PORT: g-base's half 1 counted the money's votes in the held box (3330..3840 x 40..345): 42 x 30 points. His
         * grid: 24 x 15 */
        EXPECT(hud_grid_x(0u) == 24 && hud_grid_y(0u) == 15);
        EXPECT(hud_grid_x(1u) == 39 && hud_grid_y(1u) == 16);
        int points = 0;
        for (uint e = 0; e < HUD_ELEMENTS; e++)
            points += hud_grid_x(e) * hud_grid_y(e);
        /* the dispatch (HUD_GROUPS groups of 8 x 8, core/ui.c): one point each, no stride loop needed */
        EXPECT(HUD_GROUPS == 128u && points == 7233 && points <= (int)(HUD_GROUPS * 64u));
        EXPECT(hud_in_box(3330, 40, 0u, false) && !hud_in_box(3329, 40, 0u, false) && !hud_in_box(3840, 100, 0u, false) && !hud_in_box(3500, 345, 0u, false));
        EXPECT(hud_in_box(60, 1754, 2u, false) && !hud_in_box(60, 1755, 2u, false));
        /* a shown position scaled to the boxes' 3840 x 2160 (NG's: his output is 4K, he compares it as it is) */
        EXPECT(hud_in_box_at(3330.0f, 40.0f, 3840.0f, 2160.0f, 0u, false) && !hud_in_box_at(3329.9f, 40.0f, 3840.0f, 2160.0f, 0u, false));
        EXPECT(hud_in_box_at(1665.0f, 20.0f, 1920.0f, 1080.0f, 0u, false) && !hud_in_box_at(1664.9f, 20.0f, 1920.0f, 1080.0f, 0u, false));
        EXPECT(!hud_in_box_at(1665.0f, 19.9f, 1920.0f, 1080.0f, 0u, false) && hud_in_box_at(1919.9f, 172.4f, 1920.0f, 1080.0f, 0u, false));
        EXPECT(!hud_in_box_at(1920.0f, 100.0f, 1920.0f, 1080.0f, 0u, false) && !hud_in_box_at(1700.0f, 172.5f, 1920.0f, 1080.0f, 0u, false));
        EXPECT(hud_in_box_at(2220.0f, 26.7f, 2560.0f, 1440.0f, 0u, false) && hud_in_box_at(30.0f, 800.0f, 1920.0f, 1080.0f, 2u, false));
        /* the same answer as the integer box test after truncating (g-base's ivec2(q * 4K / size)), for x, y >= 0 */
        {
            static const float sizes[3][2] = { { 1920.0f, 1080.0f }, { 2560.0f, 1440.0f }, { 3840.0f, 2160.0f } };
            int differ = 0;
            for (int z = 0; z < 3; z++)
                for (float y = 0.0f; y < sizes[z][1]; y += 0.5f)
                    for (float x = 0.0f; x < sizes[z][0]; x += 7.25f)
                        for (uint e = 0; e < HUD_ELEMENTS; e++)
                            for (int large = 0; large < 2; large++)
                                differ += hud_in_box_at(x, y, sizes[z][0], sizes[z][1], e, large != 0) !=
                                          hud_in_box((int)(x * 3840.0f / sizes[z][0]), (int)(y * 2160.0f / sizes[z][1]), e, large != 0);
            EXPECT(differ == 0);
        }
        /* PORT: with 10-bit buffers any still edge votes (no mark there); with 8-bit ones the mark in both frames */
        EXPECT(hud_vote_mark(true, 3.0f, 3.0f, 3.0f, 3.0f) && !hud_vote_mark(false, 255.0f, 170.0f, 85.0f, 255.0f));
        EXPECT(hud_vote_mark(false, 255.0f, 215.0f, 0.0f, 0.0f) && hud_vote_mark(false, 0.0f, 0.0f, 215.0f, 250.0f));
        /* votes needed: 6 along and 3 across, the bars 4 and 1 */
        EXPECT(hud_votes_up(0u, 6u, 3u) && !hud_votes_up(0u, 5u, 3u) && !hud_votes_up(0u, 6u, 2u));
        EXPECT(hud_votes_up(1u, 4u, 1u) && !hud_votes_up(1u, 3u, 9u) && !hud_votes_up(1u, 9u, 0u));
        /* the hold: HUD_HOLD after a frame with votes, then one less each frame */
        const uint v_up = 6u | 3u << 16;
        uint holds = hud_hold_next(0u, v_up, 0u);
        EXPECT(holds == HUD_HOLD);
        holds = hud_hold_next(0u, 0u, holds) | hud_hold_next(1u, 4u | 1u << 16, 0u) << 6;
        EXPECT((holds & 63u) == HUD_HOLD - 1u && (holds >> 6 & 63u) == HUD_HOLD);
        EXPECT(hud_element_up(true, 0u, 0u, holds) && hud_element_up(true, 1u, 0u, holds) && !hud_element_up(true, 2u, 0u, holds));
        EXPECT(hud_element_up(true, 2u, v_up, holds) && !hud_element_up(false, 0u, v_up, holds));
        EXPECT(HUD_HOLD < 64u); /* six bits each */

        /* half 0 over game frames: votes of frame 10 (as half 1 adds them) hold the money up through frame 70 */
        uint st[32] = { 0 };
        const uint f = UI_HUD | UI_HDR | UI_BOXES;
        for (uint fr = 1u; fr <= 10u; fr++)
            half0(st, fr, f, false);
        st[1] = v_up;
        int up = 0;
        for (uint fr = 11u; fr < 200u; fr++) {
            half0(st, fr, f, false);
            up += hud_element_up(hud_fresh(fr, st[0]), 0u, st[1], st[6]);
        }
        EXPECT(up == (int)HUD_HOLD);
        /* two added frames per game frame (half 0 twice, half 1 adds the same votes twice): the same game frames */
        memset(st, 0, sizeof st);
        half0(st, 10u, f, false);
        st[1] = v_up;
        half0(st, 10u, f, false);
        st[1] = v_up;
        up = 0;
        for (uint fr = 11u; fr < 200u; fr++) {
            half0(st, fr, f, false);
            const bool a = hud_element_up(hud_fresh(fr, st[0]), 0u, st[1], st[6]);
            half0(st, fr, f, false);
            EXPECT(a == hud_element_up(hud_fresh(fr, st[0]), 0u, st[1], st[6]));
            up += a;
        }
        EXPECT(up == (int)HUD_HOLD);
        /* PORT of the reviewer's case: hud_fix 4, then the boxes off for minutes (the exact masks in use, or hud_fix 0:
         * half 0 does not run, the words keep votes that say up), then on again: the old votes and holds do not count.
         * g-base's step (hud_hold_next on the words as found) gave the money HUD_HOLD frames up from votes 5 min old */
        memset(st, 0, sizeof st);
        half0(st, 10u, f, false);
        st[1] = v_up, st[2] = 4u | 1u << 16;
        half0(st, 11u, f, false); /* holds from frame 10's votes */
        st[1] = v_up;             /* frame 11's half 1 votes again, then the boxes go off */
        EXPECT((st[6] & 63u) == HUD_HOLD);
        EXPECT(hud_hold_next(0u, st[1], st[6]) == HUD_HOLD); /* what g-base's half 0 would build from them */
        half0(st, 18011u, f, false);
        EXPECT(st[6] == 0u && st[1] == 0u);
        for (uint e = 0; e < HUD_ELEMENTS; e++)
            EXPECT(!hud_element_up(hud_fresh(18011u, st[0]), e, st[1 + e], st[6]));
    }

    /* --- ps5-mvfg's travel cue (TEST 5V, a0427e3; mvfg.comp pass 7 half 0 and the resolve's holdWanted), his numbers:
     * at least 3 pairs and half of them travelled, three game frames in a row, then the hold on for 45 frames --- */
    {
        uint w = 0u;
        EXPECT(drive_hold(false, 100u, w)); /* no cue for this frame (the HUD check did not run): the hold on */
        w = drive_next(100u, w, 10u, 5u);
        EXPECT(w >> 8 == 100u && (w >> 6 & 3u) == 1u && (w & 63u) == 0u && !drive_hold(false, 100u, w));
        EXPECT(drive_hold(true, 100u, w)); /* hold_fix 4: always */
        EXPECT(drive_hold(false, 101u, w)); /* the cue not written for frame 101: as before the cue */
        w = drive_next(101u, w, 3u, 2u);
        EXPECT((w >> 6 & 3u) == 2u && !drive_hold(false, 101u, w));
        w = drive_next(102u, w, 4u, 2u); /* half of four: the third frame in a row */
        EXPECT((w >> 6 & 3u) == 3u && (w & 63u) == DRIVE_HOLD && drive_hold(false, 102u, w));
        int on = 0;
        for (uint fr = 103u; fr < 200u; fr++) { /* on foot from here: the latch counts down */
            w = drive_next(fr, w, 10u, 4u);
            on += drive_hold(false, fr, w);
        }
        EXPECT(on == (int)DRIVE_HOLD - 1 && (w >> 6 & 3u) == 0u);
        /* fewer than 3 pairs, or fewer than half: no run */
        EXPECT((drive_next(201u, (200u << 8) | (2u << 6), 2u, 2u) >> 6 & 3u) == 0u);
        EXPECT((drive_next(201u, (200u << 8) | (2u << 6), 9u, 4u) >> 6 & 3u) == 0u);
        EXPECT((drive_next(201u, (200u << 8) | (2u << 6), 9u, 5u) & 63u) == DRIVE_HOLD);
        /* NG's own: a game frame without the check between (one shown as the game's own, core/ui.c ui_passes). The
         * run starts anew, the latch is counted down by the two game frames gone: the hold stays on. Before, the
         * latch started anew too (0 here), and the hold was off until the run had filled again */
        w = drive_next(202u, (200u << 8) | (2u << 6) | 30u, 10u, 10u);
        EXPECT(w == ((202u << 8) | (1u << 6) | 28u) && drive_hold(false, 202u, w));
        /* driving, one frame in ten without the check: the hold on in every frame the check runs in (before: off in
         * the two after each gap, 18 of the 90) */
        w = (300u << 8) | (3u << 6) | DRIVE_HOLD;
        on = 0;
        for (uint fr = 301u; fr <= 400u; fr++)
            if (fr % 10u != 0u) {
                w = drive_next(fr, w, 10u, 10u);
                on += drive_hold(false, fr, w);
            }
        EXPECT(on == 90);
        /* a rest as long as what is left of the latch, or longer, ends it; one frame shorter leaves the last one. On
         * foot after the rest: off, and the run of a word that old does not count */
        EXPECT((drive_next(530u, (500u << 8) | (3u << 6) | 30u, 10u, 4u) & 63u) == 0u);
        EXPECT((drive_next(529u, (500u << 8) | (3u << 6) | 30u, 10u, 4u) & 63u) == 1u);
        EXPECT(drive_next(9000u, (500u << 8) | (3u << 6) | DRIVE_HOLD, 10u, 10u) == ((9000u << 8) | (1u << 6)));
        /* the latch only ever goes down without travel: on foot through gaps of every length it ends within DRIVE_HOLD
         * game frames of the last frame that saw travel */
        for (uint gap = 1u; gap <= 50u; gap++) {
            w = (1000u << 8) | (3u << 6) | DRIVE_HOLD;
            uint last = 1000u;
            for (uint fr = 1000u + gap; fr < 1200u; fr += gap) {
                w = drive_next(fr, w, 10u, 0u);
                if (drive_hold(false, fr, w))
                    last = fr;
            }
            EXPECT(last < 1000u + DRIVE_HOLD);
        }
        /* the same game frame once more: the word as it is */
        EXPECT(drive_next(202u, (202u << 8) | (2u << 6) | 28u, 10u, 10u) == ((202u << 8) | (2u << 6) | 28u));
        /* the frame number wraps in the 24 bits the word keeps */
        w = drive_next(DRIVE_SEQ + 1u, (DRIVE_SEQ << 8) | (2u << 6), 10u, 10u);
        EXPECT(w >> 8 == 0u && (w & 63u) == DRIVE_HOLD && drive_hold(false, DRIVE_SEQ + 1u, w) &&
               !drive_hold(false, DRIVE_SEQ + 1u, w & ~63u));
    }

    /* --- ps5-mvfg's rule 12 in an element's box that is up (his build 24), his numbers --- */
    {
        /* the HUD's own pixel: the same in A and B (du < 3), or unexplained by the motion (> 40), or its samples disagree (> 40) */
        EXPECT(hud_box_own(2.9f, 0.0f, 0.0f) && !hud_box_own(3.0f, 0.0f, 0.0f));
        EXPECT(hud_box_own(3.0f, 40.5f, 0.0f) && !hud_box_own(3.0f, 40.0f, 0.0f));
        EXPECT(hud_box_own(3.0f, 0.0f, 40.5f) && !hud_box_own(3.0f, 40.0f, 40.0f));
        /* or one 2 px beside it, right, left, below, above, the same in both game frames (< 3) */
        EXPECT(hud_box_beside_x(0) == 2 && hud_box_beside_y(0) == 0 && hud_box_beside_x(1) == -2 && hud_box_beside_y(1) == 0);
        EXPECT(hud_box_beside_x(2) == 0 && hud_box_beside_y(2) == 2 && hud_box_beside_x(3) == 0 && hud_box_beside_y(3) == -2);
        EXPECT(hud_box_still_beside(2.9f) && !hud_box_still_beside(3.0f));
    }

    if (fails) {
        printf("FAILED hud_test: %d\n", fails);
        return 1;
    }
    printf("ok hud_test\n");
    return 0;
}
