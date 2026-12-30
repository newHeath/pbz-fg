# Phantom Blade Zero — PBZ-FG v0.4.3

Frame Generation for **Phantom Blade Zero** (`PPSA34579`, `01.304.642`) on PS5 and PS5 Pro, built on Swordpdf's [FrameGen NextGeneration (FGNG)](https://github.com/Swordpdf/ps5-fgng).

- **Downloads & release notes:** [Releases](https://github.com/newHeath/pbz-fg/releases)
- **Bug reports & feedback:** [Issues](https://github.com/newHeath/pbz-fg/issues)
- **Default generator:** **MOTION** (recommended), with optional **FSR3** (`generator=1`).

Tested on base PS5 (FW `5.50`), base PS5 / PS5 Slim (FW `13.60`), and PS5 Pro (FW `13.60`, PSSR 2, 120 Hz VRR), 4K, 10-bit/HDR output. Built with updated `ps5-payload-sdk` `crt1.o` for FW `14.40` / `14.42` compatibility.

## What's new in v0.4.3

- **PS5 Pro native PSSR 2 (`SIE_MFSR`) support:** hooks `FSIE_MFSRUpscaler::AddPasses` and captures `SceneDepth` (`R32F`) + `SIE_MFSRVelocityBuffer` (`RG16F`) directly with per-slot T# rebinding and a 2-slot capture buffer — keeps PSSR 2 active on PS5 Pro for both `30 → 60` and `40 → 120` without affecting base PS5 TSR.
- **120 Hz modes (`40 → 120` and `60 → 120`):**
  - `mode=1` (`40 → 120`): smooth 3x generation with zero resolution cuts on base PS5 (lean 10-bit resolve with full 4-pass sharpening) and full 10-bit resolve on PS5 Pro.
  - `mode=2` (`60 → 120`): base PS5 targeted 120 FPS tuning (gated strictly to base PS5 `60 → 120` with automatic CVar restore on mode change) plus corrected `SecondaryScreenPercentage` motion-vector scaling.
  - `mode=0` (`30 → 60`): full 10-bit resolve with zero resolution cuts.
- **Cleaner foliage & motion quality:** 2×2 closest-depth downsampling in `snap.comp` for thin grass/foliage edges, tuned motion-vector thresholds for TSR vs PSSR, and disabled unused GTA-style `rule 1` shadow-hold on PBZ.
- **RHI pin lifecycle & stability:** per-texture `bForceNonTransient` pinning with clean ref-count management, `step != 1` camera-cut detection, VRR pacing guard, and zero memory/handle leaks across level loads.

## Requirements

- **Game:** Phantom Blade Zero `PPSA34579`, version `01.304.642`
- **Console:** Base PS5, PS5 Slim, or PS5 Pro
- **In-game settings:** **Quality** mode for `30 → 60` / `40 → 120` (or **Performance** for `60 → 120`), Motion Blur **Off**
- **Display:** 10-bit/HDR output (`hdr=1` is the PBZ default); 120 Hz display required for `mode=1` / `mode=2`
- **Payloads:** `elfldr` (port `9021`) and **ShadowMount+** (or an equivalent `/data` mount payload loaded before the game)

## Install

1. **Close Phantom Blade Zero** before sending the loader.
2. Send the latest `pbz-fg-*.elf` from [Releases](https://github.com/newHeath/pbz-fg/releases) to port `9021`. The loader stays resident across game starts and automatically creates `/data/ps5-fg-ng/settings.txt` with tested defaults.
3. Launch Phantom Blade Zero, set **Motion Blur Off**, and enter gameplay.

## Settings (optional)

The loader creates `/data/ps5-fg-ng/settings.txt` automatically on first run with tested defaults (`generator=0`, `pace_grid=2`, `hdr=1`, `anti_lag=0`). You can edit it via the built-in web UI (`http://<ps5-ip>:8111`) or FTP:

- `generator=0` — **MOTION** (default, recommended). Set `generator=1` for optional **FSR3**.
- `mode=0` — `30 → 60` (default). Set `mode=1` for `40 → 120` or `mode=2` for `60 → 120` on 120 Hz displays.
- `pace_grid=2` — lowest flip-queue delay for `30 → 60` (default). Set `pace_grid=1` if you prefer an extra 16.7 ms stutter cushion.
- `fps_counter=0` — off by default. Set `1` for `R / G / T` FPS overlay, `2` for details, `3` for frame-time graph.
- `hdr=1` — 10-bit output (required, PBZ default).

## Reporting issues

When opening an issue, include:
- **PS5 model** (Base / Slim / Pro) and **firmware version**
- **Game version** (`01.304.642`) and **graphics mode** (Quality / Performance)
- **`/data/ps5-fg-ng/report.zip`** (written automatically when the game exits; contains `status.txt`, black box, hitches, and settings with no personal data)

## Building from source

See `SOURCE.md` for the PS5 payload SDK and shader toolchain setup. Run `make shaders loader check-release` to build `build/release/ps5-fg-ng.elf`.

## Credits & License

- Built on [Swordpdf/ps5-fgng](https://github.com/Swordpdf/ps5-fgng). See `CREDITS.md` and `LICENSE`.
- Thanks to [@PrometheusSourse](https://github.com/PrometheusSourse) (Freedoman) for RHI pin-lifecycle and shader cleanup improvements.
- Thanks to [@yusufkazi116](https://github.com/yusufkazi116) for PS5 Pro PSSR 2 testing, logs, and gameplay captures.

No game files, firmware, or proprietary assets are included.
