// motion/fill.glsl - the resolve's corrections to the field at one pixel, before it is used.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The field is B's motion scattered to time t, its holes filled from their neighbours. Three places where that
// is not the motion of what is seen there (ps5-mvfg's fill_fix, #182 by Arctco, and its exit band, TEST 5O; the
// numbers are theirs, found on the console):
//   the exit band  a hole at the screen's edge whose content has left the screen in B (the road under the bottom
//                  edge at speed). The motion of the nearest scattered texel inward is carried on past the edge
//                  with B's own gradient there (near road moves faster the lower it is), the depth is A's at the
//                  sample, and A's own motion for this content is predicted the same way from A's vectors;
//   a hole         what is here only A shows: warped by A's own vectors (the A pixel that lands here), not by a
//                  vector filled in from the neighbours;
//   a still place  A and B show the same thing here, still in both, while the field moves: something only
//                  passes over between the two frames. The place keeps its own vector.
// And NG's own (the setting pan_fix, 64; ps5-mvfg has not): the dilation's ring, below.
// Needs: snap / keys / field, motion_of(), depth_of(), metres(), px(), mx3(), ad3().

struct Point {
    vec2 m;        // the motion used, render pixels
    float depth;   // of what is here at time t
    bool hole;     // B put nothing here
    bool own;      // m is one of A's or the frames' own vectors, not the field's
    bool band;     // in the exit band
    bool ring;     // pan_fix 64 took the motion of what is seen here (debug view 17)
    bool carried;  // ... with the motion carried on past the edge (the rest of the struct is for this case)
    vec2 mA;       // A's own motion predicted for this content, shown pixels
    vec2 seamB, seamA; // the seam's content in B and in A
    vec2 seamM, seamA0; // its motion in the field, and A's own there
};

// a frame's own vector at a shown position, in shown pixels
vec2 own_at(uint slot, vec2 x, float s) { return motion_of(slot, ivec2(x / s)) * s; }

bool on_screen(vec2 q, vec2 size) { return all(greaterThanEqual(q, vec2(0.0))) && all(lessThan(q, size)); }

// the game's no-motion vector (-10000, -10000) render pixels: the sky (shaders/motion/snap.comp makes NaN this too).
// v in shown pixels; the same limit as the hole's own test below (1600 shown pixels)
bool no_motion(vec2 v) { return dot(v, v) >= 2560000.0; }

// pa, pb: p itself in A and in B (px(), read by the caller)
#if NG_PBZ_LEAN
void fill_fix(inout Point pt, ivec2 p, ivec2 r, float t, float s, vec2 size)
#else
void fill_fix(inout Point pt, ivec2 p, ivec2 r, float t, float s, vec2 size, vec4 pa, vec4 pb)
#endif
{
    const vec2 c = vec2(p) + 0.5;
    const vec2 mA0 = motion_of(ng.prev, r) * s, mB0 = motion_of(ng.cur, r) * s;
#if !NG_PBZ_LEAN
    // NG's own (the setting pan_fix, 8; ps5-mvfg has not): the sky's vector is no motion, so a sky hole starts no exit
    // band (normalize() of it always walked up-left, and the band then threw A's sample out or kept the place
    // unwarped); and a gradient from a tap that reads it is no gradient. Sky holes take the pyramid's motion then
    const bool skyFix = (ng.flags & FLAG_SKY_BAND) != 0u;
    if (pt.hole && dot(mB0, mB0) > 64.0 && !(skyFix && no_motion(mB0))) {
        const vec2 d = normalize(mB0) * 12.0;
        const vec2 qBt = c - (1.0 - t) * mB0;
        const bool offB = !on_screen(qBt, size);
        vec2 q = c;
        for (int i = 0; i < 48; i++) {
            q += d;
            if (!on_screen(q, size))
                break;
            const ivec2 rq = clamp(ivec2(q / s), ivec2(0), ng.render_size - 1);
            const uint cell = uint(rq.y * ng.render_size.x + rq.x);
            if (keys.k[cell] == 0u)
                continue;
            // the nearest scattered texel inward along B's vector
            const vec2 me = unpackHalf2x16(field.f[cell * 2u]) * s;
            const vec2 qf = c + t * me, qBe = c - (1.0 - t) * me;
            if ((offB || !on_screen(qBe, size)) && on_screen(qf, size) && dot(me, me) < 2560000.0) {
                pt.m = me / s;
                pt.depth = cell_depth(field.f[cell * 2u + 1u]);
                pt.band = true;
                pt.own = true;
                if (dot(me, me) > 64.0) {
                    // u: inward. The seam's content (at q) is at be in B and at sa in A; each frame's own vectors
                    // 48 px further in give that frame's gradient along u
                    const vec2 u = normalize(me);
                    const vec2 be = clamp(q - (1.0 - t) * me, vec2(0.5), size - 0.5);
                    const vec2 bi = clamp(be + 48.0 * u, vec2(0.5), size - 0.5);
                    const vec2 sa = clamp(q + t * me, vec2(0.5), size - 0.5);
                    const vec2 ai = clamp(sa + 48.0 * u, vec2(0.5), size - 0.5);
                    const float lb = dot(bi - be, u), la = dot(ai - sa, u);
                    const bool sky = skyFix && (no_motion(own_at(ng.cur, be, s)) || no_motion(own_at(ng.cur, bi, s)) ||
                                                no_motion(own_at(ng.prev, sa, s)) || no_motion(own_at(ng.prev, ai, s)));
                    if (lb > 24.0 && la > 24.0 && !sky) {
                        // B's vector grows by k a pixel outwards: this content's place x in B solves
                        // x = c - (1 - t) (me + k * sx), sx its distance out from be
                        const vec2 k = (own_at(ng.cur, be, s) - own_at(ng.cur, bi, s)) / lb;
                        const float den = 1.0 - (1.0 - t) * dot(k, u);
                        if (den > 0.35) {
                            const float lm = length(me);
                            const float sx = clamp(dot(q - c, u) / den, 0.0, 1.5 * lm);
                            vec2 mx = me + k * sx;
                            if (dot(mx, mx) > 6.25 * lm * lm)
                                mx = me;
                            const vec2 qx = c + t * mx;
                            if (on_screen(qx, size)) {
                                const vec2 a0 = own_at(ng.prev, sa, s);
                                pt.mA = a0 + (a0 - own_at(ng.prev, ai, s)) / la * clamp(dot(sa - qx, u), 0.0, 1.5 * lm);
                                pt.m = mx / s;
                                pt.depth = depth_of(ng.prev, ivec2(qx / s));
                                pt.carried = true;
                                pt.seamB = be, pt.seamA = sa, pt.seamM = me, pt.seamA0 = a0;
                            }
                        }
                    }
                }
            }
            break;
        }
    }
#endif
    if (pt.hole && !pt.band) {
        // the A pixel that lands here: q = c + t * mA(q), three steps
        vec2 mm = mA0;
        bool inside = true;
        for (int i = 0; i < 3 && inside; i++) {
            const vec2 q = c + t * mm;
            inside = on_screen(q, size);
            if (inside)
                mm = own_at(ng.prev, q, s);
        }
        const vec2 qf = c + t * mm;
        if (inside && on_screen(qf, size) && dot(mm, mm) < 2560000.0) {
            pt.m = mm / s;
            pt.depth = depth_of(ng.prev, ivec2(qf / s));
            pt.own = true;
        }
    }
    const float m2 = dot(pt.m, pt.m) * s * s;
    if (m2 > 64.0 && dot(mA0, mA0) < 0.02 * m2 && dot(mB0, mB0) < 0.02 * m2) {
        const float dA0 = depth_of(ng.prev, r), dB0 = depth_of(ng.cur, r);
        const float zA0 = metres(dA0), zB0 = metres(dB0);
#if NG_PBZ_LEAN
        if (abs(zA0 - zB0) < 0.08 * min(zA0, zB0) + 0.10 && mx3(ad3(px(older, p), px(newer, p))) < 6.0) {
#elif NG_HDR // ps5-mvfg's limit for 10-bit buffers
        if (mx3(ad3(pa, pb)) < 6.0 && abs(zA0 - zB0) < 0.08 * min(zA0, zB0) + 0.10) {
#else
        if (mx3(ad3(pa, pb)) < 10.0 && abs(zA0 - zB0) < 0.08 * min(zA0, zB0) + 0.10) {
#endif
            pt.m = mix(mA0, mB0, t) / s;
            pt.depth = max(dA0, dB0);
            pt.hole = false;
            pt.band = false;
            pt.carried = false;
            pt.own = true;
        }
    }
    // NG's own (pan_fix 64): the ring of one texel the dilation (clear.comp) puts around a near thing. There the field
    // has the thing's motion and depth, but neither frame need show the thing at its samples: A's is clearly farther
    // than the field's surface (the resolve's depth test throws it out), and B's is too, or its own vector is not the
    // field's (the motion test throws it out). The resolve then took background from the wrong place: in a fast pan the
    // thing's whole move away (streaks beside thin posts and bars, a crossing car's trailing outline ragged); around a
    // thing that stays on the screen while the world pans (the player's car) B's sample unmoved at this place, half the
    // world's move off. Where B shows a clearly farther surface at this place too, the pixel takes that surface's motion
    // and depth: what is seen here between the two frames (the host test's ring scenes). Not for the sky's no-motion
    // vector
    if ((ng.flags & FLAG_PASS_RING) != 0u && !pt.hole && !pt.own) {
        const vec2 m = pt.m * s;
        const float far = metres(pt.depth) * 1.3 + 1.0; // the resolve's limit for "A clearly farther"
        const vec2 qA = c + t * m, qB = c - (1.0 - t) * m;
        if (on_screen(qA, size) && on_screen(qB, size) && dot(mB0, mB0) < 2560000.0 &&
            metres(depth_of(ng.prev, ivec2(qA / s))) >= far) {
            const bool otherB = metres(depth_of(ng.cur, ivec2(qB / s))) >= far ||
                                (dot(m, m) > 16.0 && length(own_at(ng.cur, qB, s) - m) > 0.25 * length(m) + 6.0);
            const float dB0 = depth_of(ng.cur, r);
            if (otherB && metres(dB0) >= far) {
                pt.m = mB0 / s;
                pt.depth = dB0;
                pt.ring = true;
            }
        }
    }
}

// The exit band's seam, for a pixel of the band drawn as a plain blend: the band is A's picture carried on, and
// it meets B's picture above it. Its brightness is matched (the seam's content in B minus the same content in A,
// over ten taps along and into the seam, taps of another object left out), then B's edge row comes in over 12 px.
vec4 seam_feather(vec4 o, Point pt, vec2 qB, float s, vec2 size)
{
    if (dot(pt.seamM, pt.seamM) > 64.0) {
        const vec2 u = normalize(pt.seamM), tn = vec2(-u.y, u.x);
        const float lm = length(pt.seamM), la0 = length(pt.seamA0);
        vec3 acc = vec3(0.0);
        float n = 0.0;
        for (int i = 0; i < 10; i++) {
            const vec2 d = tn * (6.0 * float(i % 5) - 12.0) + u * (8.0 * float(i / 5));
            const vec2 pb = clamp(pt.seamB + d, vec2(0.5), size - 0.5), pa = clamp(pt.seamA + d, vec2(0.5), size - 0.5);
            const bool same = length(own_at(ng.cur, pb, s) - pt.seamM) <= 0.25 * lm + 6.0 &&
                              length(own_at(ng.prev, pa, s) - pt.seamA0) <= 0.35 * la0 + 8.0;
            if (same) {
                acc += px(newer, ivec2(pb)).rgb - px(older, ivec2(pa)).rgb;
                n += 1.0;
            }
        }
        if (n >= 4.0)
            o.rgb = max(o.rgb + clamp(acc / n, vec3(-12.0), vec3(12.0)), vec3(0.0));
    }
    const vec2 off = max(-qB, qB - (size - 1.0)); // how far B's sample is past the edge
    const float w = 0.5 * clamp(1.0 - max(max(off.x, off.y), 0.0) / 12.0, 0.0, 1.0);
    if (w > 0.0)
        o = mix(o, textureLod(newer, clamp(qB, vec2(0.5), size - 0.5) / size, 0.0) * 255.0, w);
    return o;
}
