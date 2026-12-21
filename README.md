# Phantom Blade Zero — PBZ-FG v0.4 (FGNG port)

> **Notice**
>
> - Latest `.elf` builds and release notes are hosted on the [Releases page](https://github.com/newHeath/pbz-fg/releases) and are not committed directly to source branches.
> - Active development, issues, and updates for this PBZ port are maintained at [newHeath/pbz-fg](https://github.com/newHeath/pbz-fg).
> - This port is based on Swordpdf's [ps5-fgng](https://github.com/Swordpdf/ps5-fgng).

PBZ-FG v0.4 is Phantom Blade Zero on **FrameGen NextGeneration (FGNG)**. It keeps
**MOTION as the default and preferred generator** and adds FGNG's **FSR3** as an optional second
generator. FSR3 is AMD FidelityFX FSR 3.1 via FGNG.

Tested on a base PS5 / PS5 Slim, firmware 13.60, Phantom Blade Zero 01.304.642, Quality mode,
4K, 10-bit output.

## Verified results

- **MOTION (default):** the final v0.4 clean run reached `game_fps=30.1`, `shown_fps=60.3`,
  `snapshots=8073`, `added_frames=from motion 8027`, `refused=0`, and was confirmed stable.
- **FSR3 (optional):** a v0.4 run with `generator=1` reached `shown_fps=60.1`,
  `fsr3=state 3 why 0 generated 908 as_is 57 passes 27`, and the tester reported it looks good
  and stable. The tester still prefers **MOTION**, so MOTION remains the default.
- After restoring the default settings, the same v0.4 loader is back on MOTION
  (`shown_fps=60.2`); FSR3 is off.
- TSR descriptors: `ClosestDepthTexture` 2720 x 1532, format 29; `VelocityFlatten` 2720 x 1534,
  format 36.

## What is in v0.4

- All v0.4 MOTION functionality: PBZ direct TSR hook; CreateTexture capture; T# extraction at the
  flip with pointer validation and RHI refcount pinning; PBZ flip/DCB snapshot insertion; four
  scan-out blocks; RDG pool/transient CVars; the motion `Extent.Y + 2` pool guard; 10-bit with
  `hdr=1` default; PBZ-only build.
- **FSR3 as an optional second generator.** FSR3's prep has the same null render-thread context at
  PBZ's TSR call site as MOTION did, so it now gets a PBZ flip/DCB prep insertion as well. The
  FSR3 prep uses the depth image's 1532-row render size and PBZ's 2720 x 1532 render size is
  allowed up to 2816 x 1584 (the upstream FSR3 limit is 2560 x 1440). FSR3's internal field stays
  at its fixed 1280 x 720/480 x 270 and its output is 3840 x 2160.
- Loader version `0.4.1`.

## Requirements

- Phantom Blade Zero `PPSA34579`, version `01.304.642`.
- Base PS5 or PS5 Slim (tested). Quality graphics mode, in-game Motion Blur = **Off**.
- 10-bit/HDR output. `hdr` defaults to `1` for PBZ.
- `elfldr` on port 9021 and FTP on port 2121.
- **ShadowMount+** (or an equivalent `/data` mount payload) loaded before the game. Without it the
  game process cannot read `/data/ps5-fg-ng/core.img` and the core will not start.

## Install

1. **Close Phantom Blade Zero first.** Send the loader while the game is closed.
2. Send `pbz-fg-v0.4.elf` to port 9021. The loader stays resident.
3. The included `settings.txt` has the tested default (`hdr=1`, `fps_counter=1`, generator
   unset = MOTION). Copy it to `/data/ps5-fg-ng/settings.txt` if you want the same layout.
4. Launch Phantom Blade Zero, set Quality mode and Motion Blur Off, and enter gameplay. The
   counter should show `R=30 G=30 T=60`.

The loader is resident across game starts. To stop it, create `/data/ps5-fg-ng/stop`. If a start
ends early, delete `/data/ps5-fg-ng/state/unhealthy` to retry.

## Selecting FSR3

MOTION is the default. To use FSR3, set the FGNG generator to FSR3 in the in-game FGNG Settings
menu or in `/data/ps5-fg-ng/settings.txt`:

```
generator=1
```

The loader reads the setting live; `generator=0` (or leaving it at the default) returns to
MOTION. Both generators use the same PBZ TSR depth/motion extraction and 10-bit path. MOTION is
the preferred/default option.

## Settings

- `hdr=1` — 10-bit; required, and the PBZ default.
- `fps_counter=1` — the `R/G/T` counter (optional).
- `generator` — unset/0 = MOTION (default), 1 = FSR3. The included settings file keeps MOTION.

## Known limitations

- This is an experimental homemade frame-generation release for a user-owned console and
  single-player game; keep a working backup. Motion quality is not guaranteed for every scene.
- **MOTION is the default and preferred generator.** FSR3 is an optional second generator; it is
  functional at Quality/4K on the tested setup, but its quality/perf is not guaranteed for every
  scene. FSR3's internal field is fixed at 1280 x 720/480 x 270 and its PBZ render-size allowance
  is 2816 x 1584.
- The loader is PBZ-only. The GTA VI game profile and its patch/gametab data are removed. The
  is present.
- The game must be set to Motion Blur Off for the intended TSR velocity path.

## Files

- `pbz-fg-v0.4.elf` — the FGNG resident loader, version 0.4.1.
- `settings.txt` — the tested PBZ default settings (MOTION default).
- `ps5-fgng-v0.4-src.tar.gz` — the PBZ-only source snapshot.
- `README.md`, `V0.4-RELEASE-NOTES.md`, `SOURCE.md`, `CREDITS.md`, `LICENSE`,
  `SHA256SUMS-v0.4.txt`.

generator. The v0.4 beta 1/2 checkpoints and v0.3 remain in the release repository for reference.

## Building from source

The source is `ps5-fgng-v0.4-src.tar.gz` (see `SOURCE.md` for the build environment). With the
PS5 payload SDK set up, `make loader` builds `build/release/ps5-fg-ng.elf`, the file released here.

## Report

`/data/ps5-fg-ng/report.zip` is written at the end of a game and contains the status, black box,
hitches and settings, with no personal data. Send that one file with a problem report.

## Credits and license

See `CREDITS.md` and `LICENSE`. No game files, firmware or proprietary assets are included.
