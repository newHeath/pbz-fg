# PBZ-FG v0.3 (early experimental beta) — release notes

> **Early-stage experimental beta.** This is a research/experimental frame-generation port, not a finished mod and not a promised 60 fps mode. Expect artifacts, ghosting, 30 fps fallback regions, and breakage. Only the tested setup below is validated.

## Tested setup

- PS5 Slim, firmware **13.60**
- Phantom Blade Zero (`PPSA34579`), **Quality mode**, 4K **HDR10**
- Internal render 2720 × 1532; Motion Blur **Off**
- PS5 homebrew exploit + Payload Manager

## Highlights

- **Motion Blur Off is the correct setting.** The engine still writes `MotionBlur.VelocityFlatten` with Motion Blur Off, but `GetVelocityFlattenParameters()` returns 0, the dynamic scale falls back to `mv_scale = 1.000`, and the FG reads the **unclamped TSR velocity**.
- **Native PS5 notifications** for loaded / game detected / active.
- **Aggressive confidence fallback is ON by default.** It is required for the unclamped field; the pure FG is more ghosted.
- **Default mode is 6** (`-X, -Y`).
- This release contains only the v0.3 release path.

## Motion Blur Off / true TSR velocity

- `pbz_rdg_mvview.inc` forces `r.MotionBlur.Amount = 0.0` and `r.MotionBlur.Max = -1.0` through the CVar shadow pair.
- The existing `0x23b45d4` branch patch keeps `FTSRDilateVelocityCS` writing `VelocityFlatten` while the caller's `AddMotionBlurPass` is skipped.
- With Motion Blur Off the dynamic scale is `1.000`; the FG uses the unclamped TSR velocity.
- The older Motion Blur Low path is deprecated: the same field is attenuated there.

## Confidence fallback

- The aggressive nearest-real fallback is **default ON**; `/data/pbz-conf-off` disables it for testing.
- The pure FG is more ghosted; the fallback remains required.

## Notifications

The one-shot uses `sceKernelSendNotificationRequest` (native PS5 notifications):

- `PBZ FG v0.3 loaded - launch Phantom Blade Zero`
- `PBZ FG v0.3: game detected - injecting in 30s`
- `PBZ FG v0.3 active - Quality mode + Motion Blur Off`
- Fallback messages for injection failure / waiting for gameplay.

## Verification notes

- With Motion Blur Off: `mb=(0.00,-1.00)`, `mbsx=0`, `mv=1.000`, fresh `VelocityFlatten` hits, FG active at ~59.7 fps in the tested scene (not a guarantee).
- With Motion Blur Low: the same field is attenuated; that path is deprecated.
- Pure FG (fallback off) with Motion Blur Off is more ghosted; the aggressive fallback is required.
- Tested on PS5 Slim firmware 13.60, Phantom Blade Zero `PPSA34579`, Quality mode, 4K HDR10.

## Known limitations

- Early experimental quality; not a finished feature; not artifact-free.
- The aggressive fallback uses nearest-real frames in low-confidence regions; those regions can update at 30 fps.
- The unclamped TSR field still has residual object/shadow errors; the fallback hides them.
- Motion Blur is disabled.
- Game updates / other firmware / other PS5 models are untested.
- Requires a PS5 homebrew exploit/loader; no game files are included; single-player use only.

## Upgrade notes

- Set **Quality mode** and **Motion Blur Off**.
- Send `pbz-fg.elf` once before launch.
- If you used the older Motion Blur Low setup, switch to Motion Blur Off; v0.3 forces Off.
- Optional clean stop: create `/data/pbz-fg-off` and wait for 30 fps before closing the game.
