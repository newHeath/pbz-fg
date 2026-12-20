// motion/hold.glsl - the resolve's checks of the warped samples against the pixel itself: "is this motion this
// pixel's?"
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The case: the chase camera's car and its shadow stay put on the screen while the road runs under them. The
// shadow is not in the motion buffer, so its pixels carry the road's motion, and the warp draws bright road
// where the shadow is. A pixel that is still at its own place in both game frames while its warped samples are
// unlike each other (both visible) or unlike the place (one visible) is held: taken from the two game frames
// where the player's car puts it, crossfaded.
// ps5-mvfg's r17 (after the temporal motion validation of HSgod/ps5-fpsunlocker-gta6, GPL-3.0) and r18 with its
// rounds; the numbers are theirs, found on the console and offline on capture sets. r18 and its rounds (one sample
// against the place, the tests on means) only while his travel cue has the player travelling over the ground
// (ng_hud.glsl drive_hold, his TEST 5V): without it only r17 runs, and the resolve shows a pixel it rejects from the
// nearer game frame, not held.
// With 10-bit display buffers (NG_HDR=1) every round runs as with 8-bit ones, with the same numbers on the PQ codes
// as they are ("The numbers with 10-bit buffers" below).
// And NG's own, the setting hold_fix 16: the contact shadow under the car, where the tests on means go by a share of
// the light ("The setting hold_fix, 16" below); and hold_fix 32: the first test by hold_fix 2's factor ("The setting
// hold_fix, 32" below).
// Needs: older / newer, snap, motion_of(), depth_of(), mx3(), ad3().
#include "ng_hud.glsl"

#ifdef NG_DEBUG_BUILD
// Debug view 21 (resolve.comp's end): what the hold did at this pixel, written by held() below. hold_round: the round
// that held it. hold_miss: for a pixel not held with hold_fix 16 on, the condition of that rule that stopped it, of the
// round on means that came further (the samples' round, the half-way round); 0 where the rule was not asked (the
// setting off, not travelling, further off than twice the car, or no round on means ran)
const int HR_PIXEL = 1, HR_LONE = 2, HR_MEANS = 3, HR_MEANS_DIM = 4, HR_HALF = 5, HR_HALF_DIM = 6;
const int HM_MOVED = 1, HM_UNSTILL = 2, HM_LEVEL = 3, HM_SHARE = 4, HM_NO_CAR = 5;
int hold_round, hold_miss;
#endif

// the minimap panel's rounded rectangle, grown by `grow` pixels (positions of a 3840 x 2160 picture). large: the
// Large panel's rectangle in place of the Default one's (NG's own: ng_hud.glsl hud_map_side, hud_large)
bool on_minimap(vec2 q, float grow, float k, bool large)
{
    q /= k;
    const vec2 lo = vec2(hud_map_side(0u, large), hud_map_side(1u, large));
    const vec2 hi = vec2(hud_map_side(2u, large), hud_map_side(3u, large));
    return distance(q, clamp(q, lo, hi)) <= 30.5 + grow;
}

// the player's car: the nearest of five points across the screen at 62 % of its height. Its texel in the newer
// frame's snapshot.
ivec2 car_texel(out float depth)
{
    const int y = int(float(ng.render_size.y) * 0.62);
    ivec2 at = ivec2(int(float(ng.render_size.x) * 0.44), y);
    depth = -1.0;
    for (int j = 0; j < 5; j++) {
        const ivec2 q = ivec2(int(float(ng.render_size.x) * (0.44 + 0.03 * float(j))), y);
        const float d = depth_of(ng.cur, q);
        if (d > depth) {
            depth = d;
            at = q;
        }
    }
    return at;
}

// The numbers with 10-bit buffers. A 10-bit pixel is a PQ code (ST 2084), here 0..255; the numbers of the tests below
// are ps5-mvfg's, found on 8-bit sRGB pictures. His 10-bit resolve runs the first test with the same numbers on the PQ
// codes as they are, and so does every round here.
// What a number means there: the game shows its picture with the UI's paper white at code 166 (hdr.glsl HDR_WHITE: 394
// nits), so a pixel of sRGB code v has the light 394 nits * srgb_to_linear(v / 255) and the PQ code c(v) of that light.
// One step of v is 0.99 steps of c at v = 30, 0.60 at 78, 0.35 at 166 and 0.24 at 255. A difference of 24 codes is
// the same contrast in both in the shadow and that of about 60 sRGB codes on a lit road (the owner's captures of
// 2026-12-13: codes 135 to 150): there a sample must be 2.5 times as far off as in an 8-bit picture to count as
// unlike, and a place may change 2.5 times as much and count as still. The shadow on that road (codes 50 to 60) is 85
// codes off, over every number here.
// No one factor on the numbers fits the road and the shadow, and the tests take the difference between the two. Tried
// in its place, 2026-12-13: the colours taken back to v (v = 31.08 * 2^(c / 50.81) - 44.23, within 0.5 from code 36 to
// 178), so that the numbers mean the same contrast in both. On the host scene with the captures' road contrast
// (tests/host/motion_test.cpp "coarse10"; the road's texture is 2.8 times as strong in v as in c) that left 6175 specks
// with hold_fix 8 and held 56 % of the plain road, as the 8-bit resolve does on that road in 8-bit frames; on the PQ
// codes 366 specks and 18 %. Not taken.
// (Until 2026-12-13 NG's 10-bit resolve ran the first test alone, as ps5-mvfg's does. On the console, HDR output at 170
// km/h, dev issue #7's specks were there with hold_fix 0 and with 8; on that host scene 8412 and 3011 specks.)

// the mean of 16 texels around q (four filtered reads 8 px out), times 4, 0..1 each
vec4 mean4(sampler2D s, vec2 q, vec2 size)
{
    vec4 sum = vec4(0.0);
    for (int k = 0; k < 4; k++)
        sum += textureLod(s, (q + vec2((k & 1) != 0 ? 8.0 : -8.0, (k & 2) != 0 ? 8.0 : -8.0)) / size, 0.0);
    return sum;
}

// The setting hold_fix, 2 (bsk193's box fix, his bottom-boxes branch, not on ps5-mvfg's main; the vault's
// findings/2026-12-06-box-around-car-view-dependent-shading.md): the same point of the road is a few percent brighter
// seen far off (A's sample, up the road) than near (B's), 15 to 35 of 255 at speed, over the tolerance of the tests on
// means; they read it as a shadow and held the road inside a box around the car. A shadow darkens by far more: a hold
// by the means also needs one side at least 20 % darker than the other (a factor, not only an amount). His code is
// not in reach here: this is the rule as the finding states it, on the luma of the means each test compares.
bool darker(vec4 a, vec4 b)
{
    const vec3 Y = vec3(0.299, 0.587, 0.114);
    const float la = dot(a.rgb, Y), lb = dot(b.rgb, Y);
    return min(la, lb) <= 0.8 * max(la, lb);
}
// The setting hold_fix, 32 (NG's own; ps5-mvfg has no rule for it. Dev issue #7, the owner's 8-bit captures of
// 2026-12-13 in debug view 19: 4 to 7 % of the plain lit road beside the car held, single pixels and clumps, and a third
// to a half of it below the car's shadow). On a road with texture the two samples of a pixel are 25 apart often enough
// while the place itself changed less: the first test holds it, with no shadow there. hold_fix 2 asks of the tests on
// means that one side be clearly darker; hold_fix 32 asks the same of the first test, on the pixel's own samples. A
// shadow on a lit road is far past the factor. On the host's plain roads (tests/host/motion_test.cpp "roadheld",
// 8-bit, the three added frames): the concrete 29.6 % held with hold_fix 8, 6.6 % with 2 too, 1.7 % with 2 and 32; the
// asphalt 7.3 %, 3.2 %, 3.2 % (its grain is under the factor either way); the coarse road 56 %, 29 %, 26 % (its two
// levels are past the factor).
// What it costs on the host, and why it is a trial for the console alone: the host does not show that the road held
// there is worse than the road warped. On the concrete, hold_fix 8, rows 1500 to 1790, the held pixels are 14.68 from
// the true frame and the warped ones 14.69. With 32 the mean over all of that road goes from 14.69 to 14.99, with 2
// and 32 to 15.44 (the rows below: 14.57 to 15.78). The specks of dev issue #7 (motion_test "specks") stay the same,
// 30, 107, 3 at t 1/3, 1/2, 2/3, but the pixels more than 50 below the truth go from 1359, 1644, 1513 to 1534, 1890,
// 1813, with 2 too from 1490, 2008, 1695 to 1876, 2587, 2325: the pairs it lets go are the ones whose samples differ
// most. What a single frame against the truth cannot show is a held road standing for the added frames and then
// jumping; if the console shows no gain there (8 against 40, nothing else changed), the bit is to go.

// The setting hold_fix, 16 (NG's own; ps5-mvfg has no rule for it. Dev issue #7, the owner's captures of 2026-12-13 at
// 170 km/h, 8-bit and 10-bit output): the contact shadow. Under the car's lower edge the road is darker again than at
// the far end of the car's shadow, and that darkening stays with the car on the screen as the shadow does. In an 8-bit
// capture the road is at 13 to 16 of 255 for some 40 rows of 1080 under the bumper and rises to 30 at the shadow's end,
// 100 rows below it: 10 apart one step of the road's motion on, under every number of the tests below (25 a pixel, 16
// on means), which are amounts found on a lit road beside its shadow. So there the warp stood. In the strip the road
// crosses in the added frame's time only B's sample is there (A's is the car), and it is the lighter road from further
// down: the contact shadow was gone, except where a round held a patch of it (dark blocks and specks in a lighter strip
// under the bumper). Below the strip A's sample comes out of the contact shadow and drew it once more: a dark copy of
// the car's lower outline, fins and all.
// In the dark a contrast is a share of the light, not an amount. One mean is the darker of two where the other is under
// DIM_LEVEL and it is darker by more than DIM_UNLIKE of that one, and the place is still where its means in A and in B
// are within half of that. Under a level of DIM_FLOOR / DIM_UNLIKE the share is taken of that level (DIM_FLOOR apart:
// the frame's own steps and its grain). DIM_LEVEL is where the share is the 16 of the tests on means: above it those are
// the tighter ones.
// With 10-bit buffers a level is its PQ code taken back to sRGB's code (the fit of "The numbers with 10-bit buffers"
// above), so that a share of it is a share of the same light in both. (In the dark one step of the PQ code is about one
// of sRGB's: the amounts hold as little there, 12 apart in that capture's levels.)
// The rule is the contact shadow's alone, by two things it has and a dim road with texture has not (a road at 15 % of
// the light, no car: without them the rule held 7.8 % of the coarse road of tests/host/chase_scene.hpp near the
// player). The side nearer the car is the darker one: A's sample against B's, a lone A sample against the place, the
// place against a lone B sample. And the car is there: at the place of A's sample, or DIM_REACH further up the road's
// motion (under_car). DIM_REACH is how far below the car that capture's darkening goes, in pixels of a 3840 x 2160
// picture. So the rule runs in a band of that height under the car and its strip, with the car ahead of the road's
// motion (driving forwards). With both, that road without a car: no pixel more held. A dim road with texture can still
// be held inside the band (that road under the car: 8 % of the band against 4 %, no further from the true frame).
// The strip (the owner's second captures of 2026-12-13, debug view 19 with the rule on: the strip right under the
// bumper still shown as one sample only, not held, in frames where the car's lower part was as light as the road under
// it, 24 of 255, behind exhaust smoke and at night). The strip is what the road crosses in the added frame's time:
// A's place of such a pixel is on the car, so it has B's sample alone, from (1 - t) of the road's motion further down.
// On the host scene two things kept the rule from it. The contrast between the place and that one sample is smaller than between the two
// samples of a pixel below the strip, which are the whole motion apart: with the captures' profile (15 for 70 px, then
// 0.16 more a pixel) under DIM_UNLIKE in the second of two added frames. And the half-way round compared A's half-way
// place, which is the car there, with the road: it held the strip only under a car darker than the road (the first
// captures' black diffuser). So in the strip, the car itself at A's place (car_at, no reach), the share is DIM_STRIP,
// the same share by which the place may differ between the two frames and count as still; and the half-way round
// holds there also where this place is darker by that share than B's half-way one alone, which is the same test for
// every added frame. Its test against the car's mean stays beside it: it is no test of the road, but under a dark car
// it holds strip the other does not (where the profile is flat between this place and B's half-way one), and a held
// pixel of the strip is the true road wherever the place is still. On the host scene with that profile and the car's
// lower part at 24 (motion_test "steep"; of the strip's pixels lighter than the truth by 15 %): 6640, 9379, 11503 at t
// 1/3, 1/2, 2/3 before, 5517, 4947, 4603 with it; with hold_fix 8 alone 21163, 28440, 31261. What stays at t 1/3 is the
// strip's first 9 px, where the place's means read the car.
// What this does not do: under a black diffuser (the car's lower part at 10, the daylight captures' 13 to 15) the rule
// before held nearly all of the strip already, and the counts are the same to within 40 pixels (1878, 3291, 4649
// before, 1843, 3273, 4652 with it). So a daylight frame with hold_fix 24 is not expected to look different from the
// first captures' by this; the gain is in frames with a light lower part (smoke, night). Which condition the console's
// strip fails by is not known from those captures: debug view 21 shows it per pixel.
// What it reads more: B's depth at this texel for every pixel that reaches the hold; two snapshot texels for a pixel
// that passes the tests on the means (under_car) and for one whose place's means are still in the half-way round (is
// A's half-way place the car); no filtered read.
const float DIM_LEVEL = 64.0, DIM_UNLIKE = 0.25, DIM_FLOOR = 4.0, DIM_REACH = 200.0, DIM_STRIP = 0.125;

// two means of mean4 (the sums of its four reads): x = how much darker a is than b as a share of b (under 0: lighter),
// y = b's level in sRGB's codes, 0..255
vec2 dim_gap(vec4 a, vec4 b)
{
    const vec3 Y = vec3(0.299, 0.587, 0.114);
    float la = 63.75 * dot(a.rgb, Y), lb = 63.75 * dot(b.rgb, Y);
#if NG_HDR
    la = max(31.08 * exp2(la / 50.81) - 44.23, 0.0), lb = max(31.08 * exp2(lb / 50.81) - 44.23, 0.0);
#endif
    return vec2((lb - la) / max(lb, DIM_FLOOR / DIM_UNLIKE), lb);
}
bool dim_darker(vec4 a, vec4 b, float share)
{
    const vec2 g = dim_gap(a, b);
    return g.x > share && g.y < DIM_LEVEL;
}
// (either may be the lighter one: the share is of that one)
bool dim_still(vec4 a, vec4 b) { return max(dim_gap(a, b).x, dim_gap(b, a).x) <= 0.5 * DIM_UNLIKE; }
#ifdef NG_DEBUG_BUILD
// debug view 21: what keeps a from being the darker one of dim_darker (0: nothing, it is)
int dim_miss(vec4 a, vec4 b, float share)
{
    const vec2 g = dim_gap(a, b);
    return g.y >= DIM_LEVEL ? HM_LEVEL : g.x > share ? 0 : HM_SHARE;
}
#endif

// the player's car at the shown place q, seen from the road at r, whose motion is m (shown pixels): a texel of B's
// snapshot that moves under a quarter as fast as that road. Road further up moves slower too, by the square of its
// distance: that slow it is twice as far as r. So the texel also has to be at most 1.5 times as far as r, and as near
// as the car (the hold's own limit). With no car on the screen no texel is all three
bool car_at(vec2 q, vec2 m, ivec2 r, float s, float car_depth)
{
    const ivec2 x = ivec2(q / s);
    const vec2 mq = motion_of(ng.cur, x) * s;
    const float d = depth_of(ng.cur, x);
    return 16.0 * dot(mq, mq) < dot(m, m) && d >= 0.5 * car_depth && 1.5 * d >= depth_of(ng.cur, r);
}
// q, the place of a round's A sample, is on the car or at most DIM_REACH below it along the road's motion m
bool under_car(vec2 q, vec2 m, ivec2 r, float s, vec2 size, float car_depth)
{
    return car_at(q, m, r, s, car_depth) || car_at(q + normalize(m) * (DIM_REACH * size.y / 2160.0), m, r, s, car_depth);
}

// Is the pixel p held (or, without travel, rejected by r17)? cA, cB: the warped samples (0..255) at qA, qB; pa, pb: p
// itself in A and in B (px(), read by the caller); m: the motion used; r: p's texel; travel: r18 and its rounds run
// (ng_hud.glsl drive_hold); car_depth: the player's car's depth (car_texel), read only with travel.
// The reads a pixel can take, the same with 8-bit and with 10-bit buffers (the 10-bit images have the display's own
// format, so a filtered read is the hardware's in both): 24 filtered reads for the means (8 at the place, 8 at the two
// samples, 8 half way), where the place's means are still and the round before did not hold. With hold_fix 8 a pixel
// with one sample reads that sample's mean (4 reads) also where the place's means are not still.
bool held(ivec2 p, ivec2 r, vec2 qA, vec2 qB, vec4 cA, vec4 cB, vec4 pa, vec4 pb, bool visA, bool visB, vec2 m, float s,
          vec2 size, bool travel, float car_depth)
{
    const vec2 c = vec2(p) + 0.5;
    bool hold = false;
#ifdef NG_DEBUG_BUILD
    hold_round = 0, hold_miss = 0;
#endif
    // the means at this place in A and in B: the same for rounds 2 and 6 (and for every added frame), so read once
    // here, at the first round that needs them (where both rounds run: 24 filtered reads, not 32)
    vec4 bA = vec4(0.0), bB = vec4(0.0);
    bool means = false;
    // hold_fix 16 (the contact shadow, above): near the player only, as the half-way round below
    const bool contact = (ng.flags & FLAG_HOLD_DIM) != 0u && travel && depth_of(ng.cur, r) >= 0.5 * car_depth;
    if (dot(m, m) > 4.0 && ((visA && visB) || (travel && (visA || visB)))) {
        const vec4 lone = visA ? cA : cB;
        // both visible: the two samples against each other; one: against this pixel in A and in B, the closer
        const float err = visA && visB ? mx3(ad3(cA, cB)) : min(mx3(ad3(lone, pa)), mx3(ad3(lone, pb)));
        const float still = mx3(ad3(pa, pb)); // how much the pixel itself changed
        const float relax = min(30.0, max(0.0, 0.5 * length(m) - 6.0)); // fast pans: both-visible only
        const float base = min(71.0, max(25.0, 0.75 * still));
        const float tol = visA && visB ? min(71.0, max(25.0, 0.75 * still) + relax) : base;
        // only where the pixel itself stays put: road passing under the car fails the colour test too.
        // hold_fix 8 (NG's own; the console, 2026-12-12, debug view 19): in the exit band at speed only A's sample is
        // there, and where it lands in the car's shadow it is far darker than this place in both game frames. Over
        // road with texture the place changes by more than 24 between A and B (the grain and its marks run under the
        // shadow), the means below change with it, and single pixels and clumps of the shadow's copy stayed: dark
        // specks on the road behind the car above 160 km/h. With one sample only, a place that changed by half of
        // what the sample is off at most still counts as staying put
        const bool put = still < 24.0 || ((ng.flags & FLAG_HOLD_LONE) != 0u && !(visA && visB) && err > 2.0 * still);
        hold = err > tol && err > still && put;
        // hold_fix 32 ("The setting hold_fix, 32" above): the same pairs, by hold_fix 2's factor
        if (hold && (ng.flags & FLAG_HOLD_PIXEL) != 0u)
            hold = visA && visB ? darker(cA, cB) : darker(lone, pa) && darker(lone, pb);
#ifdef NG_DEBUG_BUILD
        if (hold)
            hold_round = still < 24.0 ? HR_PIXEL : HR_LONE;
#endif
        // (ps5-mvfg runs the rounds on means, mvfg.comp r18 rounds 2, 4 and 6, with 8-bit buffers only: his 10-bit
        // images are RGBA8 views he unpacks himself, and a filtered read of one is four unpacked texels, too much
        // code for his pass. NG's 10-bit images have the display's format: the same hardware read)
        if (!hold && travel) {
            // over textured road the grain runs under the shadow and the pixel is not still although the shadow is:
            // the same test on means, where the grain averages out. It holds only where the place's means are still
            // (sb < 24), or with hold_fix 8 and one sample only (below): the samples' means are read only there, and
            // only the visible samples' (the one compared)
            bA = mean4(older, c, size), bB = mean4(newer, c, size);
            means = true;
            const float sb = 63.75 * mx3(ad3(bA, bB));
            // hold_fix 8 here too (dev issue #7, what the first test's part of it left: single dark pixels on coarse
            // light road in the exit band). On a road whose features are as large as the means' 16 px the place's
            // means change by 24 or more as the pixel does, so a pixel that failed "the place is still" above fails it
            // here again and the shadow's copy stood. With one sample only the place's means count as staying put by
            // the first test's measure: changed by half of what the sample's mean is off at most
            const bool loneMeans = (ng.flags & FLAG_HOLD_LONE) != 0u && !(visA && visB);
            if (sb < 24.0 || loneMeans) {
                const vec4 bqA = visA ? mean4(older, qA, size) : vec4(0.0), bqB = visB ? mean4(newer, qB, size) : vec4(0.0);
                const vec4 bL = visA ? bqA : bqB;
                const float eb = visA && visB ? mx3(ad3(bqA, bqB)) : min(mx3(ad3(bL, bA)), mx3(ad3(bL, bB)));
                hold = 63.75 * eb > min(71.0, max(16.0, 0.75 * sb)) && (sb < 24.0 || 63.75 * eb > 2.0 * sb);
                // hold_fix 2: the same pairs, by a factor
                if (hold && (ng.flags & FLAG_HOLD_DARK) != 0u)
                    hold = visA && visB ? darker(bqA, bqB) : darker(bL, bA) && darker(bL, bB);
#ifdef NG_DEBUG_BUILD
                if (hold)
                    hold_round = HR_MEANS;
                else if (contact && sb >= 24.0)
                    hold_miss = HM_MOVED; // hold_fix 16's rule is not asked where the place's means changed (below)
                else if (contact) {
                    const int miss = visA && visB ? dim_miss(bqA, bqB, DIM_UNLIKE) :
                                     visA ? max(dim_miss(bL, bA, DIM_UNLIKE), dim_miss(bL, bB, DIM_UNLIKE)) :
                                            max(dim_miss(bA, bL, DIM_STRIP), dim_miss(bB, bL, DIM_STRIP));
                    hold_miss = !dim_still(bA, bB) ? HM_UNSTILL : miss != 0 ? miss : HM_NO_CAR;
                }
#endif
                // hold_fix 16: the same pairs in the dark, by a share of the light, the side nearer the car the darker
                // one. After hold_fix 2, which it is not put to: its share is the larger one in sRGB's codes, and on PQ
                // codes hold_fix 2's factor would undo it (in the dark a quarter of the light is a tenth of the code).
                // With B's sample alone and A's place on the car itself the pixel is in the strip: by the strip's share.
                // Only where the place's means are still by the amount too, as before hold_fix 8 ran this round past it
                if (!hold && contact && sb < 24.0 && dim_still(bA, bB)) {
                    if (visA && visB ? dim_darker(bqA, bqB, DIM_UNLIKE) :
                        visA ? dim_darker(bL, bA, DIM_UNLIKE) && dim_darker(bL, bB, DIM_UNLIKE) :
                               dim_darker(bA, bL, DIM_UNLIKE) && dim_darker(bB, bL, DIM_UNLIKE))
                        hold = under_car(qA, m, r, s, size, car_depth);
                    else if (!visA && dim_darker(bA, bL, DIM_STRIP) && dim_darker(bB, bL, DIM_STRIP))
                        hold = car_at(qA, m, r, s, car_depth);
                }
#ifdef NG_DEBUG_BUILD
                if (hold && hold_round == 0)
                    hold_round = HR_MEANS_DIM;
#endif
            }
#ifdef NG_DEBUG_BUILD
            else if (contact)
                hold_miss = HM_MOVED;
#endif
        }
    }
    if (!hold && travel) {
        // The tests above use the samples of this added frame's time: a pixel could be held in one added frame and
        // warped in the next (flicker). One more that is the same for both: B's own vector here, samples half way.
        // Near the player only (within twice the car's distance: the shadow is on the ground beside it).
        const vec2 m5 = motion_of(ng.cur, r) * s;
        const vec2 hA = c + 0.5 * m5, hB = c - 0.5 * m5;
        // hold_fix 1 (bsk193's edge reads, his bottom-boxes branch, not on ps5-mvfg's main; the vault's
        // findings/2026-12-06-bottom-band-edge-reads.md): both places at least 9 px inside the screen. In the exit band
        // at speed hB lies below the screen, its reads clamp to the edge rows, and that "mismatch" held a band of road
        // above the screen's lower edge, its texture from the edge rows: a seam across the band and long dark streaks.
        // His code is not in reach here: rebuilt from the finding's text (whether his bound is 9 inclusive is not
        // known). On by default since a console A/B of dev issue #7: fewer dark specks around the car's shadow at speed
        // (switches.def)
        const bool inside = (ng.flags & FLAG_HOLD_EDGE) == 0u ||
                            (all(greaterThanEqual(min(hA, hB), vec2(9.0))) && all(lessThanEqual(max(hA, hB), size - 9.0)));
        if (depth_of(ng.cur, r) >= 0.5 * car_depth && dot(m5, m5) > 4.0 && dot(m5, m5) < 1e6 && inside) {
            if (!means)
                bA = mean4(older, c, size), bB = mean4(newer, c, size);
            const float s6 = 63.75 * mx3(ad3(bA, bB));
            if (s6 < 24.0) { // as above: the half-way means are read only where the place's are still
                const vec4 bqA = mean4(older, hA, size), bqB = mean4(newer, hB, size);
                const float e6 = 63.75 * max(mx3(ad3(bqA, bqB)), min(mx3(ad3(bqA, bA)), mx3(ad3(bqB, bB))));
                hold = e6 > min(71.0, max(16.0, 0.75 * s6));
                if (hold && (ng.flags & FLAG_HOLD_DARK) != 0u) // hold_fix 2, as above
                    hold = darker(bqA, bqB) || (darker(bqA, bA) && darker(bqB, bB));
#ifdef NG_DEBUG_BUILD
                if (hold)
                    hold_round = HR_HALF;
                else if (contact) {
                    // (in the strip either test holds: where both miss, the strip's own is the one shown)
                    const int pair = max(dim_miss(bqA, bA, DIM_UNLIKE), dim_miss(bB, bqB, DIM_UNLIKE));
                    const int nearer = dim_miss(bqA, bqB, DIM_UNLIKE) == 0 || pair == 0 ? 0 : max(dim_miss(bqA, bqB, DIM_UNLIKE), pair);
                    const int miss = nearer != 0 && car_at(hA, m5, r, s, car_depth) ?
                                         max(dim_miss(bA, bqB, DIM_STRIP), dim_miss(bB, bqB, DIM_STRIP)) : nearer;
                    hold_miss = max(hold_miss, !dim_still(bA, bB) ? HM_UNSTILL : miss != 0 ? miss : HM_NO_CAR);
                }
#endif
                // hold_fix 16, as above: A's half-way place is the one nearer the car. Where it is on the car itself
                // the pixel is in the strip and that mean is the car's, not road: there the strip's test holds too,
                // this place against B's half-way one, which is the same for every added frame
                if (!hold && contact && dim_still(bA, bB)) {
                    const bool nearer = dim_darker(bqA, bqB, DIM_UNLIKE) ||
                                        (dim_darker(bqA, bA, DIM_UNLIKE) && dim_darker(bB, bqB, DIM_UNLIKE));
                    if (car_at(hA, m5, r, s, car_depth))
                        hold = nearer || (dim_darker(bA, bqB, DIM_STRIP) && dim_darker(bB, bqB, DIM_STRIP));
                    else if (nearer)
                        hold = under_car(hA, m5, r, s, size, car_depth);
                }
#ifdef NG_DEBUG_BUILD
                if (hold && hold_round == 0)
                    hold_round = HR_HALF_DIM;
#endif
            }
#ifdef NG_DEBUG_BUILD
            else if (contact)
                hold_miss = max(hold_miss, HM_MOVED);
#endif
        }
    }
    return hold;
}
