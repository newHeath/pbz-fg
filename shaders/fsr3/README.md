# FSR3: AMD FidelityFX Optical Flow / FSR 3.1 frame interpolation shaders

The shaders here are NG's port of ps5-mvfg's `native/m3b3/fsr3/*.comp` (Sword), which were adapted from AMD's
**FidelityFX SDK** (`GPUOpen-LibrariesAndSDKs/FidelityFX-SDK`, commit `7539ae8b6568ad29ed78a753404351daf3b5cca7`,
MIT License, `Kits/FidelityFX/framegeneration/fsr3/include/gpu/{opticalflow,frameinterpolation}`).
`up.comp` is ps5-mvfg's `mvfg.comp` PASS 5 (GPL-3.0-or-later, as NG), the pyramid pass FSR3 shares with MOTION there.
`hud.comp` is that file's PASS 7 halves 0 and 1 as his FSR3 runs them (with its `ARC_HUD` rules; GPL-3.0-or-later):
the HUD check whose answers `fi_resolve.comp` reads in its tags.
`uimotion.comp` is that file's PASS 13 (GPL-3.0-or-later), UI motion as his FSR3 runs it: his PASS 12 on FSR3's
vectors (`fi_mv_prep.comp`'s image of the newer frame) and FSR3's tags, its tiles and lists in the masks' buffer where
`fi_resolve.comp` reads them (its bit 14 and tag 22). NG's form of it: the masks' slots and the added frames' count
and times from the block (his push constants and his fixed slots), and counts that stop where the outcome is decided
(as `shaders/motion/uimotion.comp`; the outcome is the same).

NG's changes, the same in every file: the values that were push constants are the block at binding 0
(`fsr3_block.glsl`, same fields, same order), so every other binding is one higher; separate textures are combined
samplers (NG's shader compiler takes no separate texture); the luma pyramid is R8 UNORM in place of R8_UINT.
`fi_mv_prep.comp` reads the depth at the motion texel's place (as NG's MOTION snapshot does) and has a `CLEAR_ONLY`
variant: NG runs the prep on the game's render thread and the clear at the flip (`core/fsr3.c`). For the same reason
the MV-corruption counters are a ring of 4 at tags 228..231 (`fsr3_mvc.glsl`; ps5-mvfg: a ring of 3 at 224..226):
the prep of the next frame, a frame ahead, clears no counter the flip before it still reads.
From 64 bad cells of the prep's 57,600 the resolve makes the frame's added frames from the optical flow alone (his
limit). `core/fsr3.c` reads the same counter one frame later and counts those frames: `status.txt`, `fsr3_flow_only=`.

NG's own rules in `fi_resolve.comp`, where ps5-mvfg has none: the Large minimap panel's rectangle and popup box (the
HUD check's bit 2), and the phone box held whole, also where one of a pixel's two samples comes from outside the box.

## The resolve's views (debug build)

`fi_resolve.comp` can show which rule made each pixel of an added frame. The setting `debug_view` chooses
(`core/fsr3.c` sets the bits; a capture with one of them on takes the added frame):

- `19`: NG's own view (bit 15, compiled only in the debug build). The added frame as drawn, each pixel tinted by its
  rule, the colours as MOTION's view 19 where the meaning is the same: magenta = a UI rule, blue = held by the shadow
  hold, white = held or picked by the older still-place rules, cyan = the warp re-lit (dark cyan: `lit_still` under a
  half), yellow = a hole of the exit band with A's sample, orange = such a hole with another sample, red = another
  hole, lime = the shadow's edge, green = one sample only, dark blue = optical flow, grey = both samples, mostly the
  nearer frame's, no tint = the plain blend and the paths that end early. Four squares at the top left: `in_car()`
  (green / red), the added frame's time (grey 1/2, dark 1/3, white 2/3), the output (white 10-bit, grey 8-bit),
  generated (green) or a real frame as it is (red).
- `20`: ps5-mvfg's own tints as they are (his switches `fsr3-dbg`, bit 11: each pixel by its branch, the table is in
  the shader; and `exitdebug`, bit 23: the exit band's holes).

`tests/host/fsr3_shadow_test.cpp` runs the resolve on the PC on issue #7's scene (the chase camera's car and its
shadow over road with texture) and counts the pixels of each class.

## Upstream License (MIT)

```text
Copyright (C) 2026 Advanced Micro Devices, Inc.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```
