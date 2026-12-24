# Credits and disclaimer

PBZ-FG v0.4 is the clean Phantom Blade Zero (`PPSA34579`) port of the motion-vector
frame-generation pipeline onto FrameGen NextGeneration (FGNG), with FSR3 as an optional second
generator. The PBZ v0.3 research (TSR descriptor extraction, CVar/branch forcing, swapchain
expansion, Motion Blur Off finding) was carried forward from the v0.3 project.

## Upstream and tools

- **Sword** — [FrameGen NextGeneration](https://github.com/Swordpdf/ps5-fgng), the base
  frame-generation framework, loader, core, MOTION/FSR3 generators and settings/reporting system
  this release is built on.
- **AMD FidelityFX FSR 3.1** — the FSR3 frame-interpolation technology implemented through FGNG;
  FSR3 is the optional second generator in this release.
- **`ps5-mvfg`** — the original PS5 motion-vector frame-generation pipeline and shaders, by the
  `ps5-mvfg` project/`Swordpdf/ps5-mvfg`, used as the base of the motion pipeline.
- **GTA VI Base PS5 / HDR10 port** — the upstream GTA VI frame-generation work and tooling that the
  original PBZ v0.3 port was developed from. No GTA VI game profile or game data is included in this
  PBZ release.
- **PS5 payload SDK** — the compiler, linker, payload runtime and samples used to build and deploy
  the ELF (John Törnblom and contributors).
- **PS5 helper tools** — ps5vk/G6 tooling and the capture/probe utilities used during development.
- **The PBZ-FG project** — Phantom Blade Zero reverse engineering, RDG hooks, dynamic velocity
  scale, Motion Blur Off finding, notifications, and the v0.3/v0.4 releases.

## Testers

- **`@xRideyohh`** — Base PS5 (firmware 5.50) testing, `klog` captures, and verification of the
  `v0.4.1` crash fixes ([#2](https://github.com/newHeath/pbz-fg/issues/2)).

## Game and platform

- *Phantom Blade Zero* is the property of its developers and publishers.
- PlayStation, PS5 and related marks are trademarks of Sony Interactive Entertainment.
- No game files, Sony firmware or proprietary assets are included in this release.

## License

PBZ-FG v0.4 is licensed under **GPL-3.0**. See `LICENSE`.

## Disclaimer

PBZ-FG v0.4 is an experimental homemade single-player frame-generation release for a user-owned
console. It requires a PS5 homebrew exploit/loader and modifies the game's graphics pipeline at
runtime. It is not affiliated with, endorsed by or approved by Sony Interactive Entertainment, the
Phantom Blade Zero developers, the GTA VI developers, or AMD.

Use only on hardware and software you own, in single-player. Do not use it for online play,
competitive advantage or piracy. The PS5 exploit, firmware and game EULA requirements are your
responsibility; check the rules that apply to you.

The release is experimental. On the tested setup it reaches 30 -> 60 with MOTION-warped added frames
and, optionally, FSR3. It is not artifact-free in every scene and is not a finished feature. MOTION
is the default and preferred generator. The game must be set to Motion Blur Off. See `README.md` and
`V0.4-RELEASE-NOTES.md` for the exact known limitations.
