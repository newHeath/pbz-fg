// scene.glsl - the added frame at a scene change: a camera cut, a menu, a pause, a loading screen.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// ps5-mvfg's rule (Sword, mvfg.comp: frames tagged STALE or CUT): the motion between the two game frames means
// nothing there, so the added frame is the nearer game frame as it is: the older for t < 1/2 (t = 1/3), the newer
// from 1/2 on (t = 1/2, 2/3). core/scene.c decides and sets FLAG_REAL; nothing else of MOTION runs then.
// With the setting scenes = 1 (BLEND) a menu gets FLAG_MIX too: the two game frames mixed at t. Frames are still
// made across it, as the setting asks, but nothing is warped with motion that is not its own.
// Included by resolve.comp after its images are declared (older, newer, dst).
#ifndef NG_SCENE_GLSL
#define NG_SCENE_GLSL

const uint FLAG_MIX = 64u; // core/motion.c

// true: the pixel is written, the resolve has nothing more to do
bool scene_frame(ivec2 p, float t)
{
    if ((ng.flags & FLAG_REAL) == 0u)
        return false;
    if ((ng.flags & FLAG_MIX) != 0u)
        imageStore(dst, p, mix(texelFetch(older, p, 0), texelFetch(newer, p, 0), t));
    else
        imageStore(dst, p, t < 0.5 ? texelFetch(older, p, 0) : texelFetch(newer, p, 0));
    return true;
}

#endif
