// ng_hud.glsl - the HUD rules' decisions that need no picture: the UI block's flags, the HUD check's answer, the
// elements' boxes, votes and holds. Plain integer logic, valid as GLSL and as C: the resolve and the HUD check compile
// this text, and tests/host/hud_test.c runs the same text on the PC (with `typedef uint32_t uint`), as does
// tests/host/text_test.c (hud_box, against the FPS counter's place).
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The method and its numbers are ps5-mvfg's (Sword and contributors; its mvfg.comp pass 7 and the resolve's HUD rules,
// mvfg.inc's hud_mask). Where NG decides otherwise it says so below. core/ui.c writes the flags (its UI_* defines must
// stay equal to these: tests/host/hud_test.c compares them).
// Only what C and GLSL share may be written here: no vectors, no `in`/`out`, no arrays, literal constants.
#ifndef NG_HUD_GLSL
#define NG_HUD_GLSL

// the UI block's flags (common/ng_ui.glsl's block, core/ui.c)
const uint UI_MASKS = 1u;       // the masks of A and B are both there (the debug tint needs no more)
const uint UI_EXACT = 2u;       // ... and the self-check agrees: the UI is held by them, the HUD rules are left out
const uint UI_MOTION = 4u;      // UI motion's tiles and lists are this frame's
const uint UI_TINT = 8u;        // debug build: masked pixels magenta, moved UI cyan
const uint UI_HUD = 16u;        // the HUD rules (setting hud 0 and 1; 2 = soft: none)
const uint UI_ALWAYS = 32u;     // hud 1: the minimap and the compass count as up, no check
const uint UI_BOXES = 64u;      // the element boxes (money, bars, popup, phone, notification): hud_fix 4 (default), 10-bit only
const uint UI_MARKS_ONLY = 128u; // hud 0 with no layer in use: the minimap's place rules run without the check's answer
const uint UI_HDR = 256u;       // 10-bit display buffers: the self-check by brightness alone, the layer's on PQ's curve
const uint UI_MAP_HOLD = 512u;  // hud_fix 2: the HUD check's "minimap up" held HUD_HOLD game frames (NG's own)
const uint UI_NEARHUD_SKIP = 1024u; // hud_fix 8: the exit band's and the vehicle rules' HUD corners skipped with the exact masks too
const uint UI_MASK_B = 2048u;   // B's masks are this game frame's (the mask pass ran), whatever A's are and the self-check says
const uint UI_COMPASS_BOX = 4096u; // hud_fix 16: the compass held by its box, 10-bit only (hud_compass_box; a console trial)

// the HUD check's answer in the state word ST_HUD: (frame << HUD_SHIFT) | HUD_* bits
const uint HUD_MAP = 1u, HUD_COMPASS = 2u, HUD_SHIFT = 5u, HUD_SEQ = 0x07ffffffu;
const uint HUD_LARGE = 4u;      // NG's own: the minimap's panel is the Large one (the game's Settings > UI > Minimap Size)
const uint HUD_ELEMENTS = 5u;   // money, status bars, vehicle popup, phone, notification
const uint HUD_HOLD = 60u;      // game frames an element stays up after its last vote (a damage flash changes every pixel)
const uint HUD_SIZE_HOLD = 600u; // the Large panel's size with 10-bit buffers: the check's game frames it stays without a vote
                                 // (about 20 s of play; hud_large_hold)
const uint HUD_GROUPS = 128u;   // the HUD check's half 1: core/ui.c dispatches HUD_GROUPS * 8 x 8 threads, one grid point each

// the HUD check's answer for this frame: written for this game frame or the one before (the resolves of an added frame
// may run before the check's write is seen; what is on screen does not change from one frame to the next, ps5-mvfg r14),
// else none. hud 1 (UI_ALWAYS): the minimap and the compass up, no check
uint hud_answer(uint flags, uint frame, uint word)
{
    if ((flags & UI_ALWAYS) != 0u)
        return HUD_MAP | HUD_COMPASS;
    return ((frame - (word >> HUD_SHIFT)) & HUD_SEQ) <= 1u ? (word & 3u) : 0u;
}

// is the check's answer this frame's or the one before's (the elements' votes and holds are read with it)
bool hud_fresh(uint frame, uint word)
{
    return ((frame - (word >> HUD_SHIFT)) & HUD_SEQ) <= 1u;
}

// NG's own (dev issue 6): the game's minimap has two sizes, Default and Large. ps5-mvfg's rules know the Default
// panel's place alone, so the part of a Large panel beyond it was under no minimap rule. The HUD check tells the two
// apart by the mark (hud_large_seen) and says so with HUD_LARGE; every user of the panel's place then takes the Large
// rectangle. With 10-bit buffers there is no mark: there the check asks the same points of the UI layer's mask of the
// newer game frame (hud_large_hold). The panel's core rectangle in positions of a 3840 x 2160 picture, side 0..3 = x0 y0 x1 y1; its corners
// are rounded by 30.5 in both sizes. Large keeps the bottom left corner and is 1.38 times as large (measured on the
// console: the outer edge x 63.5..898.5, y 1638.5..2105.5; Default 63.5..668.5 x 1766.5..2105.5, ps5-mvfg's)
float hud_map_side(uint side, bool large)
{
    if (large)
        return side == 0u ? 94.0 : side == 1u ? 1669.0 : side == 2u ? 868.0 : 2075.0;
    return side == 0u ? 94.0 : side == 1u ? 1797.0 : side == 2u ? 638.0 : 2075.0;
}

// The HUD check's points for the Large panel, k = 0..15: inside its core rectangle and right of everything a Default
// panel shows (its rim's blips reach x 703, the vehicle popup above it x 675) ...
int hud_large_x(int k) { return 740 + 40 * (k & 3); }
int hud_large_y(int k) { return 1680 + 125 * (k >> 2); }
// ... and eight points beside and above the Large panel, k = 0..7, more than its rim's 34 px away from it: they must
// not carry the mark. An overexposed sky or ground carries the full mark over the whole corner, and so does a 10-bit
// frame everywhere: the Large points alone would read both as a Large panel. By the UI layer's mask (10-bit buffers)
// they keep a full-screen UI, or a mask that is not the game's UI at all, from reading as one
int hud_guard_x(int k) { return k < 4 ? 990 : 740 + 60 * (k - 4); }
int hud_guard_y(int k) { return k < 4 ? 1700 + 125 * k : 1570; }

// the Large panel seen: the Default points' 12 of 16 (ps5-mvfg's test of the panel), 12 of the 16 Large points, and at
// most 2 of the 8 guard points marked
bool hud_large_seen(uint inside, uint insideL, uint outside)
{
    return inside >= 12u && insideL >= 12u && outside <= 2u;
}

// Does this frame's look at the points say which size the panel is (hud_large_hold's `voted`)? With 8-bit buffers
// every frame does, as before. With 10-bit buffers the points are the UI layer's mask's, and only a clear answer
// counts: the Large panel (hud_large_seen), or the Default one (its own points, and at most 4 of the 16 Large points).
// Anything else says nothing about the size - an empty or half-drawn mask, a popup or an icon on the guard points -
// and the last clear answer stays as in a frame without masks. Before, such a frame ended the Large hold at once:
// console captures of 2026-12-13 (HDR, MOTION, the Large panel, 50 km/h, the vehicle's name popup up) had the Default
// rectangle in 2 of 5 frames without the exact masks
bool hud_size_voted(bool ten, bool voted, uint inside, uint insideL, uint outside)
{
    return voted && (!ten || hud_large_seen(inside, insideL, outside) || (inside >= 12u && insideL <= 4u));
}

// The minimap's rules in the 8-bit resolve, from the flags and the answer:
//   MAP_UP  ps5-mvfg's map_up: the panel as a source, the panel from the nearer game frame (his rule 10), the rim
//           strip (his 13), and the hold and reject rings by the mark (mapHold 40 px, mapRej 110 px)
//   MAP_ON  the hold and reject rings alone
// None with the exact masks (they hold the panel: his hm without bit 0) or with hud 2. ps5-mvfg: the check decides
// (map_up = always || fresh && HUD_MAP). Without a UI layer in use (UI_MARKS_ONLY) NG keeps its own addition: the rings
// run by the panel's place whatever the check says (a check that misses then still keeps the rim's icons whole); the
// rest of the minimap's rules there by the check, as his. (Before: never without a layer, beta1 image-quality D3.)
const uint MAP_UP = 1u, MAP_ON = 2u;
uint hud_map_rules(uint flags, uint answer)
{
    const bool rules = (flags & UI_HUD) != 0u && (flags & UI_EXACT) == 0u;
    const bool up = rules && (answer & HUD_MAP) != 0u;
    const bool on = rules && ((flags & UI_MARKS_ONLY) != 0u || up);
    return (up ? MAP_UP : 0u) | (on ? MAP_ON : 0u);
}

// The compass per pixel (shaders/motion/ui.glsl in_compass; the resolve's source test and its rule 16): ps5-mvfg's
// cmp8 = compass_up && !hdr && (hm & 1), compass_up = always || fresh && HUD_COMPASS. So: the HUD rules on, the exact
// masks not in use (his hm without bit 0), 8-bit buffers (with 10-bit ones he holds the bar as one box), and the check
// sees the compass (or hud 1). And a 4K output only (k, the shown height / 2160, is 1): his code is for 4K alone, and
// its taps (ui.glsl like_near, ui_opaque_at) are his pixels, not scaled. MOTION also runs on a smaller output (a 1080p
// display); there the rule does not run, as before the port
bool hud_compass_px(uint flags, uint answer, float k)
{
    const bool rules = (flags & UI_HUD) != 0u && (flags & UI_EXACT) == 0u && (flags & UI_HDR) == 0u;
    return rules && k == 1.0 && (answer & HUD_COMPASS) != 0u;
}

// The compass with 10-bit buffers, the setting hud_fix 16 (UI_COMPASS_BOX; core/motion_flags.h sets it only with
// 10-bit buffers, the HUD rules on and the exact masks not in use). A 10-bit pixel has no mark, so the rule above
// cannot run, and ps5-mvfg's MOTION has none in its place: his comment says "as one box with 10-bit ones", his
// resolve has no such branch any more (mvfg.comp at 13e23e1: compass_up is read for cmp8 alone). The bar's letters
// and markers then take the world's motion in every frame the exact masks do not hold the UI in. His FSR3 resolve
// does hold the bar with 10-bit frames (fi_resolve.comp cmpBox, his default there, NG's FSR3 too), and this is that
// rule in MOTION's resolve (hdr.glsl): while the HUD check sees the compass (or hud 1), a warped sample that lands in
// the bar's box (ui.glsl in_compass) is thrown out as the element boxes' are, and a pixel in the box the world's
// motion does not explain is the nearer game frame's. His numbers for 10-bit frames: unlike the place the motion
// gives it in the other frame by more than HUD_CMP10_PLACE, or its two warped samples apart by more than
// HUD_CMP10_APART (no "still" asked: the letters slide along the bar).
// What it costs, as his: a world pixel whose two samples both land in the box is the nearer game frame's, so in a
// fast pan the sky behind the bar steps at the game's rate (the rectangle he took out of his 8-bit rules, mvfg.comp
// 2026-12-02). Which of the two is the better picture only the console shows: off by default
bool hud_compass_box(uint flags, uint answer)
{
    return (flags & UI_COMPASS_BOX) != 0u && (answer & HUD_COMPASS) != 0u;
}
const float HUD_CMP10_PLACE = 10.0, HUD_CMP10_APART = 16.0;
bool hud_compass10_own(float en, float dwr)
{
    return en > HUD_CMP10_PLACE || dwr > HUD_CMP10_APART;
}

// ps5-mvfg's two same-place rules (his rule 4, the unwarped mean of a pixel that is the same in both frames while the
// field moves; his rule 6, the A/B crossfade of a nearly still place whose samples differ much). His default runs them
// everywhere; his nostillmean (bit 18) leaves them out only where the UI is known: `uiKnown = (exact || marks)`, marks =
// 8-bit buffers with the HUD rules on. The setting same_place decides where, here alone (core/motion_flags.h): 0
// nowhere, NG's default as before (the tester of beta1 report 18 liked NG's car shadows without them), 1 everywhere (his
// default, `everywhere`), 2 where the UI is not known (his nostillmean, `open`: 10-bit buffers without the exact masks,
// or hud 2)
bool hud_same_rules(bool everywhere, bool open, uint flags, bool ten)
{
    const bool known = (flags & UI_EXACT) != 0u || (!ten && (flags & UI_HUD) != 0u);
    return everywhere || (open && !known);
}

// How the HUD check's state words carry into this run of its half 0, from the game frame it last ran in (the frame in
// ST_HUD, which it writes each run): CARRY_NEXT the game frame after it (holds counted down, the votes of that frame),
// CARRY_SAME the same game frame again (more than one added frame per game frame: holds and votes as they are),
// CARRY_NONE any other (the check did not run for a while, e.g. 10-bit buffers while the exact masks held the UI: what
// the words hold is old, the holds start anew; the Large panel's hold apart, hud_large_hold). ps5-mvfg runs his pass 7
// in every frame: his never go stale
const uint CARRY_NONE = 0u, CARRY_NEXT = 1u, CARRY_SAME = 2u;
uint hud_carry(uint frame, uint word)
{
    const uint d = (frame - (word >> HUD_SHIFT)) & HUD_SEQ;
    return d == 1u ? CARRY_NEXT : d == 0u ? CARRY_SAME : CARRY_NONE;
}

// The HUD check's minimap answer with hud_fix 2 (NG's own; ps5-mvfg holds only his elements so, and his 10-bit check's
// last answer while undecided): "up" stays HUD_HOLD game frames after the last one the check saw the panel in, as his
// element hold (hud_hold_next: HUD_HOLD frames after the frame of the votes). A faded or other minimap (on a bike, beta1
// report 12) that fails the check for some frames keeps its rules. left: the counter the check kept, carry: hud_carry;
// returns the new counter; the minimap counts as up while it is not 0. Without the flag: seen alone
uint hud_map_hold(uint flags, bool seen, uint left, uint carry)
{
    if (seen)
        return HUD_HOLD + 1u; // this frame, then HUD_HOLD more
    if ((flags & UI_MAP_HOLD) == 0u || carry == CARRY_NONE)
        return 0u;
    if (carry == CARRY_SAME)
        return left;
    return left > 1u ? left - 1u : 0u;
}

// The Large panel's hold counter for this game frame (as hud_map_hold; the panel counts as Large while it is not 0).
// voted: the check could ask its points in this frame; seen: hud_large_seen there.
// With 8-bit buffers every frame carries the mark: voted always, and the counter is hud_map_hold's (held only with
// hud_fix 2). With 10-bit buffers (no mark) the points are asked of the UI layer's "any UI" mask of the newer game frame
// (every pixel the layer draws on, a translucent panel too; the opaque mask starts at alpha 250: uimask.comp), in a
// frame whose mask pass ran (UI_MASK_B):
// the masks are built from the game's RGBA8 layer in every such frame, also while the self-check has not agreed. A
// frame without them (the game did not call its upscaler, the layer was dropped) cannot vote, and those are the frames
// the size is needed in: the last vote then stays, HUD_HOLD of the check's game frames at most, with or without hud_fix 2 (the size is
// a setting of the game's, changed only in its pause menu). With no layer in use at all (none found, UI Masks Off)
// nothing tells the sizes apart with 10-bit buffers, and the Default place stays.
// The last vote also stays over a time the check did not run in (CARRY_NONE: MOTION rested, a pause, a debug capture's
// read-out), and is counted down from where it was in the frames after it. Such a time ends with the layer dropped
// (core/ui.c GAP_DROP, IDLE_DROP), so the frames right after it cannot vote, and they are the ones the HUD rules by
// place run in. Before, the counter started anew there: console captures of 2026-12-13 (HDR, MOTION, the Large panel,
// 50 km/h) show those frames with the Default rectangle - the panel beyond it shifted, and the icons on its rim double
// under the shadow hold.
// The counter is the number of game frames the check may still run in without a vote: each such frame takes one off,
// the first one after a gap too (the game frames the check did not run in are not counted: nothing reads the size in
// them). So the hold ends after HUD_HOLD of the check's game frames however they are spread, and a size changed in the
// pause menu is the old one for that many at most, or until the first frame that votes
// With 10-bit buffers the hold is HUD_SIZE_HOLD frames, not HUD_HOLD: the size is asked of the masks, and the layer
// can be away for more than 60 game frames (console 2026-12-13, HDR, status.txt's hud_check: after a debug capture
// the check ran more than 30 frames without masks and the counter was down to 20 to 29; in the runs before it ran
// out, and 3 of 10 captured frames had the Default rectangle on a Large panel). A clear answer of the masks ends it
// at once (hud_size_voted), so the long hold costs only where the layer never comes back after the size changed
uint hud_large_hold(uint flags, bool voted, bool seen, uint left, uint carry)
{
    if (voted && seen && (flags & UI_HDR) != 0u)
        return HUD_SIZE_HOLD + 1u;
    if (voted)
        return hud_map_hold(flags, seen, left, carry);
    return hud_map_hold(flags | UI_MAP_HOLD, false, left, carry == CARRY_SAME ? CARRY_SAME : CARRY_NEXT);
}

// The icons on the minimap's rim with 10-bit buffers (hdr.glsl hdr_hold). With 8-bit buffers the mark holds them: out
// to 40 px whatever carries it is the nearer game frame's, and out to 110 px a marked sample is thrown out
// (resolve.comp mapHold, mapRej; ps5-mvfg r11). With 10-bit buffers there is no mark, and ps5-mvfg's MOTION has the
// strip rule alone (his rule 13: in the 34 px around the panel a pixel the world's motion does not explain by more
// than 40, or whose two samples differ by more than 40). On PQ's codes the HUD's white is 166 of 255 and a road in
// daylight 130 to 160: an icon's fill is within 40 of the road and was warped away with it, and nothing kept a
// sample that read an icon out of the scene beyond the strip (a second icon beside the panel). His FSR3 resolve has
// both for 10-bit frames (fi_resolve.comp mapFringe 16; the strip, then out to 110 px a pixel whose samples differ):
// these are its numbers
const float HUD_RIM10 = 16.0;
// in the strip: the nearer game frame's pixel is the HUD's (en: unlike the place the motion gives it in the other
// frame; dwr: the two warped samples apart)
bool hud_rim10_own(float en, float dwr)
{
    return en > HUD_RIM10 || dwr > HUD_RIM10;
}
// out to 110 px: one of the two samples read an icon (or the panel's edge). Not where a sample was already thrown
// out as the panel's or an element's box's (known): the other one alone is the world there, and is drawn (NG's own;
// his FSR3 keeps the nearer game frame there too, a strip of road beside the panel at the game's rate)
bool hud_rim10_far(float dwr, bool known)
{
    return !known && dwr > HUD_RIM10;
}

// POST's 10-bit pass (shaders/post/sharpen.comp) leaves the minimap alone by its place: ps5-mvfg's box with the HUD
// always up (post_rcas.comp: 40..720 x 1720..2150, the Default panel's outer edge and the icons on its rim: 23.5 px
// left of it, 51.5 right, 46.5 above, 44.5 below). NG's own: the same margins around the Large panel while the HUD
// check holds that size (hud_large_hold; core/post.c post_hud_answer), 40..950 x 1592..2150. x, y: a position of a
// 3840 x 2160 picture
bool hud_post_map(float x, float y, bool large)
{
    return x >= 40.0 && x < (large ? 950.0 : 720.0) && y >= (large ? 1592.0 : 1720.0) && y < 2150.0;
}

// is the panel the Large one for this frame: the check's answer of this frame or the one before says so (with 8-bit
// buffers by the mark, with 10-bit ones by the UI layer's mask: hud_large_hold)
bool hud_large(uint frame, uint word)
{
    return hud_fresh(frame, word) && (word & HUD_LARGE) != 0u;
}

// The elements (ps5-mvfg's pass 7 half 1 and the resolve's in_up_box): each a box of a 3840 x 2160 picture, x0 y0 x1 y1
// (x1, y1 excluded). votes: the box its votes are counted in, which for the money is smaller than the one it is held in
// (his half 1: 3495..3785 x 48..205, the money's text and icons; the resolve holds 3330..3840 x 40..345 with the wanted
// stars and the "$0" line).
// NG's own, large: the minimap's panel is the Large one (hud_large). The vehicle-name popup sits on top of the panel,
// and the Large panel's upper edge is HUD_POPUP_LARGE higher than the Default one's (hud_map_side: 1638.5 against
// 1766.5), so the popup's box is that much higher, for its votes and for its hold. His box there (he knows the
// Default panel alone) takes in the lower 112 rows of the popup's place and 117 of the panel's: the popup's upper
// half was under no rule. shaders/fsr3 has the same box (hud.comp half 1, fi_resolve.comp in_up_box): keep them equal
const int HUD_POPUP_LARGE = 128;
int hud_box(uint e, uint side, bool votes, bool large)
{
    if (e == 0u) {
        if (votes)
            return side == 0u ? 3495 : side == 1u ? 48 : side == 2u ? 3785 : 205;
        return side == 0u ? 3330 : side == 1u ? 40 : side == 2u ? 3840 : 345;
    }
    if (e == 1u) // the status bars
        return side == 0u ? 60 : side == 1u ? 45 : side == 2u ? 540 : 215;
    if (e == 2u) { // the vehicle-name popup
        const int up = large ? HUD_POPUP_LARGE : 0;
        return side == 0u ? 60 : side == 1u ? 1515 - up : side == 2u ? 675 : 1755 - up;
    }
    if (e == 3u) // the phone / text-message notification
        return side == 0u ? 2990 : side == 1u ? 1560 : side == 2u ? 3780 : 2112;
    return side == 0u ? 3150 : side == 1u ? 760 : side == 2u ? 3800 : 1060; // the status notifications
}

bool hud_in_box(int x, int y, uint e, bool large)
{
    return x >= hud_box(e, 0u, false, large) && y >= hud_box(e, 1u, false, large) && x < hud_box(e, 2u, false, large) &&
           y < hud_box(e, 3u, false, large);
}

// a position of the shown picture (w x h pixels; x, y >= 0) in element e's box. The boxes are in pixels of a 3840 x 2160
// picture: NG scales the position to it (ps5-mvfg compares the position as it is, his output is 3840 x 2160)
bool hud_in_box_at(float x, float y, float w, float h, uint e, bool large)
{
    const float x4 = x * 3840.0 / w, y4 = y * 2160.0 / h;
    return x4 >= float(hud_box(e, 0u, false, large)) && y4 >= float(hud_box(e, 1u, false, large)) &&
           x4 < float(hud_box(e, 2u, false, large)) && y4 < float(hud_box(e, 3u, false, large));
}

// the points of element e's vote grid: x from x0 + 4 in steps of 12, y from y0 + 4 in steps of 10 (as many with either
// panel: a box is the same size in both)
int hud_grid_x(uint e)
{
    const int n = (hud_box(e, 2u, true, false) - hud_box(e, 0u, true, false) - 12 + 11) / 12;
    return n > 0 ? n : 0;
}
int hud_grid_y(uint e)
{
    const int n = (hud_box(e, 3u, true, false) - hud_box(e, 1u, true, false) - 12 + 9) / 10;
    return n > 0 ? n : 0;
}

// a grid point's vote needs the game's UI mark in both frames at one of its two points. With 10-bit buffers there is
// no mark (two bits of alpha): any still edge votes (ps5-mvfg: `mark = hdr() || ...`)
bool hud_vote_mark(bool ten, float aA0, float aB0, float aA1, float aB1)
{
    return ten || (aA0 >= 215.0 && aB0 >= 215.0) || (aA1 >= 215.0 && aB1 >= 215.0);
}

// votes needed: still edges along (nv) and across (nh); the status bars are a thin bar, fewer
bool hud_votes_up(uint e, uint nv, uint nh)
{
    if (e == 1u)
        return nv >= 4u && nh >= 1u;
    return nv >= 6u && nh >= 3u;
}

// element e's hold counter (6 bits of the word ST_HOLD) for the next frame, from the last frame's votes
uint hud_hold_next(uint e, uint votes, uint holds)
{
    const uint c = (holds >> (6u * e)) & 63u;
    return hud_votes_up(e, votes & 0xffffu, votes >> 16) ? HUD_HOLD : (c > 0u ? c - 1u : 0u);
}

// the HUD check's half 0: element e's bits of the new ST_HOLD, from the votes and holds it finds (carry: hud_carry)
uint hud_hold_bits(uint carry, uint e, uint votes, uint holds)
{
    if (carry == CARRY_SAME)
        return holds & (63u << (6u * e));
    return hud_hold_next(e, carry == CARRY_NEXT ? votes : 0u, carry == CARRY_NEXT ? holds : 0u) << (6u * e);
}

// ps5-mvfg's rule 12 for a pixel in the box of an element that is up (his build 24): the HUD's own pixels from the nearer
// game frame, the scene between the letters generated. A pixel is the HUD's when it is the same in A and B (du < 3), or
// the world's motion does not explain it (en: unlike the place the motion gives it in the other frame, > 40), or its two
// warped samples disagree (dwr > 40) ...
bool hud_box_own(float du, float en, float dwr)
{
    return du < 3.0 || en > 40.0 || dwr > 40.0;
}
// ... or a pixel 2 px beside it (right, left, below, above: k = 0..3) is the same in both game frames (d < 3: outlines)
int hud_box_beside_x(int k) { return k == 0 ? 2 : (k == 1 ? -2 : 0); }
int hud_box_beside_y(int k) { return k == 2 ? 2 : (k == 3 ? -2 : 0); }
bool hud_box_still_beside(float d) { return d < 3.0; }

// is element e up for this added frame: votes enough now, or held, and the check's word this frame's
bool hud_element_up(bool fresh, uint e, uint votes, uint holds)
{
    return fresh && (hud_votes_up(e, votes & 0xffffu, votes >> 16) || ((holds >> (6u * e)) & 63u) != 0u);
}

// ps5-mvfg's travel cue for the shadow hold (his TEST 5V, #230): is the player travelling over the ground (a car at
// speed)? The hold (hold.glsl: one warped sample against the place, and the tests on means) is for a shadow that moves
// over the surface it lies on, the car's at speed; on foot the same tests fired around the character, who stays put on
// the screen while the scene turns behind her, and her outline came out doubled. The HUD check's half 0 counts, once per
// game frame, of up to ten pairs of points beside the player those that travelled DRIVE_ON metres or more
// (uihud.comp drive_pairs); its state word ST_DRIVE holds the frame (24 bits), the run of frames with travel (2 bits)
// and the latch (6 bits). Half of at least three pairs, three frames in a row: the hold is on for the next DRIVE_HOLD.
const uint DRIVE_HOLD = 45u;        // game frames the hold stays on after the last that saw travel (1.5 s at 30)
const uint DRIVE_SEQ = 0x00ffffffu; // the frame number's bits the word keeps

// the state word for this frame, from the word before and this frame's pairs: nv counted, `moved` of them travelled.
// NG's own, the game frames the check did not run in: ps5-mvfg runs his pass 7 in every block, so his word is always
// the block before's. NG's half 0 is not planned in a game frame whose added frames are the game's own (core/scene.c:
// a camera cut, which a change of the field of view at the wheel is too, the frame after one without the upscaler's
// call, or no snapshot; core/ui.c ui_passes), and it rests with MOTION. The word is then `gap` game frames old. The
// latch is a time (DRIVE_HOLD game frames after the last one that saw travel), so it is counted down by the gap: one
// frame without the check while driving leaves the hold on, and a rest longer than what is left of the latch ends it,
// as his. The run is "three game frames in a row": it starts anew after a gap, since the frames between were not
// looked at. (Before, the latch started anew as well: after any one such frame the hold was off for the two game
// frames the run needs to fill again.) The same game frame once more: the word as it is
uint drive_next(uint frame, uint was, uint nv, uint moved)
{
    const uint gap = (frame - (was >> 8)) & DRIVE_SEQ;
    if (gap == 0u)
        return was;
    uint latch = was & 63u, run = gap == 1u ? (was >> 6) & 3u : 0u;
    latch = latch > gap ? latch - gap : 0u;
    run = nv >= 3u && 2u * moved >= nv ? (run < 3u ? run + 1u : 3u) : 0u;
    if (run >= 3u)
        latch = DRIVE_HOLD;
    return ((frame & DRIVE_SEQ) << 8) | (run << 6) | latch;
}

// the hold wanted in this game frame: hold_fix 4 (always, ps5-mvfg's holdalways), no cue for this frame (hud 2: the HUD
// check did not run, or ran for the minimap's size alone and wrote none; ps5-mvfg keeps the hold on then, as before the
// cue), or the cue's latch on
bool drive_hold(bool always, uint frame, uint word)
{
    return always || (word >> 8) != (frame & DRIVE_SEQ) || (word & 63u) != 0u;
}

#endif
