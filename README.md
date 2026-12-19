# PBZ-FG v0.3 (early experimental beta)

Experimental motion-vector frame generation for **Phantom Blade Zero** (`PPSA34579`) on PS5 Slim, HDR10.

v0.3 is built around the **unclamped TSR velocity field at Motion Blur Off**. v0.3 forces Motion Blur Off, reads the engine's unclamped TSR velocity at its true 1.0 scale, and keeps the aggressive confidence fallback that the field still needs. The older Motion Blur Low path is deprecated.

> **Status: early-stage experimental beta — not a finished feature.** This is a research/experimental frame-generation port, not a polished mod and not a promised 60 fps mode. Expect artifacts, ghosting, 30 fps fallback regions, and breakage. Only the tested setup below is validated. Read the known limitations below before using or sharing it.

## Tested setup — the only configuration validated

| Component | Value |
|---|---|
| Console | PS5 Slim |
| Firmware | 13.60 |
| Game | Phantom Blade Zero (`PPSA34579`) |
| Mode | Quality |
| Output | 4K HDR10 (3840 × 2160) |
| Internal render | 2720 × 1532 |
| Motion Blur | Off (v0.3 forces it) |
| Loader | PS5 homebrew exploit + Payload Manager |

Other PS5 models, firmware versions, game versions, and display configurations are untested and may not work.

---

## Requirements

- **PS5 Slim**, firmware **13.60** — the only validated setup (see above).
- **Phantom Blade Zero** (`PPSA34579`), 4K **HDR10** output.
- **Quality mode** required.
- **Motion Blur: Off** — v0.3 forces this; do not use the old Motion Blur Low recommendation.
- A PS5 homebrew/elfldr setup that can send payloads to port **9021**. Use only your own exploit/loader.
- Single-player use only. Do not use this for online play, competitive advantage, or piracy.

## Quick start

1. In the game, select **Quality mode** and **Motion Blur: Off**.
2. **Before launching** Phantom Blade Zero, launch **`pbz-fg.elf`** from the Payload Manager, or send it once to port `9021`.
3. Launch Phantom Blade Zero. The payload captures the swapchain, waits ~30 s, then injects the MVFG module.
4. The PS5 shows notifications: **loaded**, **game detected**, and **active** (see below).
5. On the tested setup, the FG can report active and generate at ~60 fps in the tested scene; expect 30 fps regions and artifacts.

The one-shot embeds the injected MVFG module, so no separate module ELF is needed or shipped. Load only `pbz-fg.elf`.

Optional clean stop: create `/data/pbz-fg-off` and wait until the game drops to 30 fps **before closing it**. This is not needed to install or launch the FG.

## Notifications

v0.3 uses the native PS5 notification API (`sceKernelSendNotificationRequest`). The one-shot emits:

| Notification | When |
|---|---|
| `PBZ FG v0.3 loaded - launch Phantom Blade Zero` | The ELF starts (sent before launch). |
| `PBZ FG v0.3: game detected - injecting in 30s` | Swapchain captured; the 30 s load wait begins. |
| `PBZ FG v0.3 active - Quality mode + Motion Blur Off` | The FG worker reports `mvfg: ON`; the FG is running. |
| `PBZ FG v0.3 injected - waiting for gameplay ...` | Injection completed, but the worker has not reported active within 90 s. |
| `PBZ FG v0.3: injection failed ...` | The one-shot did not complete the injection. |

The `active` notification waits for the actual `mvfg: ON` marker in `/data/pbz-lsfg-run.txt`; it is not sent merely because the ELF loaded.

## Live flags

| File under `/data/` | Effect |
|---|---|
| `pbz-fg-off` | Optional clean stop: pause the FG and wait for 30 fps before closing the game. Not needed to install or launch. |
| `pbz-mvfg-off` | Toggle the MVFG path off (fallback). |
| `pbz-mv-mode` | Live mode, default **6** (`-X, -Y`). 0..31 accepted. |
| `pbz-conf-off` | Disable the aggressive fallback for testing. The pure FG is more ghosted; not recommended. |
| `pbz-res` | Live `r.DynamicRes.MaxScreenPercentage` cap (45..100; default stock 85). |
| `pbz-worker.txt`, `pbz-rdg.txt` | Diagnostics. |

The aggressive fallback is ON by default; `/data/pbz-conf-off` disables it for testing. Only the v0.3 release path is included.

## How it works

UE5's `MotionBlur.VelocityFlatten` is still written when in-game Motion Blur is Off (the `FTSRDilateVelocityCS` path is kept alive with the existing `0x23b45d4` branch patch). With Motion Blur Off:

- `GetVelocityFlattenParameters()` returns 0, so the dynamic scale in PASS 0 falls back to **`mv_scale = 1.000`**.
- The field is the **unclamped TSR velocity**, not the Motion-Blur-Low-attenuated field.
- The FG reads that field and `TSR.ClosestDepthTexture` at the internal 2720x1532 resolution and resolves to 4K HDR10.

With Motion Blur Low the same field is attenuated (`mbsx ≈ 78`, dynamic scale ≈ 17.4) and the game's own motion blur is active. That is the path that produced the whole-frame shadowing; v0.3 deprecates it.

The aggressive confidence fallback is still required: the unclamped TSR field still has low-confidence pixels. It maps those pixels to the nearest real frame (30 fps content in those regions) instead of a bad warp. The pure FG is visibly more ghosted. v0.3 therefore defaults the fallback **on**.

## Files

- `pbz-fg.elf` — the one-shot payload (send this). The MVFG module is embedded inside it; no separate module ELF is shipped.
- `src/` — the PBZ-specific source and build script:
  - `pbz_rdg_mvview.inc` — the RDG hooks, dynamic scale, Motion Blur Off force, and v0.3 defaults.
  - `pbz-fg-one.c` — the one-shot entry point and PS5 notifications.
  - `build-pbz-mvfg.sh` — the v0.3 build script.
  - `pbz-m3b3c.c`, `pbz-m2inj.c` — the loader and startup swapchain hook used by the one-shot.
- `RELEASE-NOTES.md`, `DEVELOPER-NOTES.md`, `CREDITS.md`, `SHA256SUMS.txt`.

## Known limitations

- **Early experimental quality.** This is not a finished feature. On the tested setup the FG can reach ~60 fps in the tested scene, but it is not artifact-free.
- The aggressive fallback uses the nearest real frame in low-confidence regions; those regions update at 30 fps. The pure FG is more ghosted; this is a deliberate tradeoff.
- The unclamped TSR field still has residual object/shadow errors. The v0.3 fallback hides them; it does not remove them.
- Motion Blur is forced **off**, so the game's own motion blur is disabled.
- Tested on PS5 Slim FW 13.60 with PBZ Quality mode at 4K HDR10. Other firmware/game versions and PS5 models are untested.
- The tool requires a PS5 homebrew exploit/loader. It is game-version-specific; game updates may break it.
- No game files are included. Do not use this for online play, cheating, or piracy. The PS5 exploit and game EULA are your responsibility.

## Building from source

The release binaries are the supported artifact. The `src/` files are the PBZ-specific changes for review/rebuild inside the parent workspace, which contains the GTA VI `ps5-mvfg` base, the `macos-port`/`pbz-fg` loader, and the PS5 payload SDK. The `build-pbz-mvfg.sh` script expects that parent workspace layout; set `PBZ_ROOT` to the parent workspace if this repo is not inside it. `src/` is not a standalone build tree. See `DEVELOPER-NOTES.md` for the technical details.

## License

PBZ-FG v0.3 is licensed under **GPL-3.0** (see `LICENSE`). The v0.3 binary is built from the GPL-3.0 GTA VI base `newHeath/ps5-mvfg` (branch `base-ps5-hdr10-mvfg`, commit `46fe4961153d649e9f6d07eaea8f1811e0f9413f`) plus the PBZ source in `src/` and the PS5 payload SDK; see `SOURCE.md` for the corresponding source links.

## Credits and disclaimer

See `CREDITS.md`. PBZ-FG is not affiliated with Sony Interactive Entertainment or the Phantom Blade Zero developers. Use at your own risk; this is an experimental beta for single-player use.
