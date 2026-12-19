# PBZ-FG v0.3 (early experimental beta) — developer notes

Current developer notes for the v0.3 PBZ port. This folder contains only the v0.3 release path.

## Current configuration

| Item | Value |
|---|---|
| Console / firmware | PS5 Slim, firmware 13.60 (only validated setup) |
| Status | early-stage experimental beta |
| Game | Phantom Blade Zero `PPSA34579` |
| Internal render | 2720 × 1532, Quality mode |
| Output | 3840 × 2160, HDR10 (`A2B10G10R10`) |
| In-game Motion Blur | **Off** (v0.3 forces it) |
| Velocity source | `MotionBlur.VelocityFlatten` with Motion Blur Off (unclamped TSR velocity) |
| Depth | `TSR.ClosestDepthTexture` |
| Dynamic scale | `mv_scale = 1.000` with Motion Blur Off |
| Default mode | 6 (`-X, -Y`) |
| Aggressive fallback | **default ON** (`/data/pbz-conf-off` disables) |
| Notifications | `sceKernelSendNotificationRequest` in the one-shot |

Current binaries:

- `pbz-fg.elf` — one-shot payload; SHA-256 in `SHA256SUMS.txt`. This is the only public binary. The injected MVFG module is embedded inside it; the standalone module build is internal and is not shipped in the public release.

## Motion Blur Off path

With in-game Motion Blur **Off**:

- `r.MotionBlur.Amount` is 0; `GetVelocityFlattenParameters()` returns 0.
- PASS 0's dynamic velocity scale falls back to `mv_scale = 1.000`.
- The `0x23b45d4` branch patch keeps `FTSRDilateVelocityCS` writing `MotionBlur.VelocityFlatten` while the motion-blur pass is skipped.
- `pbz-rdg.txt` shows `mb=(0.00,-1.00)`, `mbsx=0`, `mv=1.000`, and fresh `VelocityFlatten` hits.
- The FG is active (~59.7 fps output on the tested scene).

With in-game Motion Blur **Low** the same field is attenuated; that path is deprecated.

The PBZ v0.3 path is the unclamped TSR velocity. The upstream GTA VI work is the reference for the true-MV approach (see `CREDITS.md`).

## Confidence fallback

- The unclamped TSR field still has low-confidence pixels.
- The aggressive fallback replaces them with the nearest real frame (30 fps content in those regions) instead of a bad warp.
- It is required: pure FG with Motion Blur Off was tested and is more ghosted.
- `g_pbz_conf = true`, `g_pbz_conf_agg = true` by default in the v0.3 source; `/data/pbz-conf-off` sets both false.
- The shader computes `eW`/`e0` from the game-warped and unwarped A/B samples; the aggressive threshold is `eW > e0*0.90 + 2.0`.

## Hooks / addresses (PBZ build, base offsets)

- `TSR.ClosestDepthTexture`: `0x23b353a` (`GAME_BASE + 0x1fb353a`).
- `MotionBlur.VelocityFlatten`: `0x23b46b7` (`GAME_BASE + 0x1fb46b7`).
- Branch patch: `0x23b45d4` (`0x04eb`) keeps `FTSRDilateVelocityCS` writing VelocityFlatten.
- `r.TSR.AsyncCompute`: `0xbdb42d0`, forced 0.
- `r.MotionBlur.Amount`: `0xbe623f0`; `r.MotionBlur.Max`: `0xbe62408`; forced 0 / -1 by v0.3.
- `r.RDG.TransientAllocator`: `0xbb3a22c`, set 0.
- `r.RenderTargetPoolMin`: `0xbc2fb50`, set 3500.
- `t.MaxFPS`: `0xbe73058`, set 0; `rhi.SyncInterval`: `0xbced820`, set 1.

Keep the RDG pinning/refcount and `fmt == 36` checks from the existing `pbz_rdg_mvview.inc`; do not remove them.

## Notifications

The one-shot (`src/pbz-fg-one.c`) calls `sceKernelSendNotificationRequest` with a 45-byte dummy + 3075-byte message struct (the SDK `hello_world`/`notify_debug` layout).

Notifications:

- `PBZ FG v0.3 loaded - launch Phantom Blade Zero` at payload start.
- `PBZ FG v0.3: game detected - injecting in 30s` after `pbz_m2inj_main()` returns 0.
- `PBZ FG v0.3 active - Quality mode + Motion Blur Off` once `/data/pbz-lsfg-run.txt` contains `mvfg: ON` (polled after injection, up to 90 s).
- `pbz-fg-one.c` also unlinks `/data/pbz-lsfg-run.txt` at start so an old run cannot satisfy the active check.

## Build

- The release binaries are prebuilt.
- The build is done inside the parent workspace (GTA VI `ps5-mvfg` base + `macos-port`/`pbz-fg` loader + PS5 payload SDK); `src/` is not a standalone tree. Set `PBZ_ROOT` to the parent workspace if the repo is not inside it.
- `src/build-pbz-mvfg.sh` is the v0.3 build script (dynamic scale and aggressive fallback).
- The one-shot is compiled from `src/pbz-fg-one.c` plus the loader/injector and the embedded `vk_mvfg_blob.o`.
- The v0.3 source defaults: mode 6, aggressive fallback true, Motion Blur forced Off.

## Known issues / next steps

- The unclamped TSR field still has residual object/shadow errors; the aggressive fallback hides most of them.
- Pure FG is more ghosted; it is intentionally not the default.
- Motion Blur is disabled; that is required for the current path.
- Game updates and firmware changes can move the addresses in `pbz_rdg_mvview.inc`.
- The Notification API requires notifications to be allowed on the PS5; if disabled, the FG still logs to `/data/pbz-worker.txt` and `/data/pbz-lsfg-run.txt`.
