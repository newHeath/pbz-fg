# Credits and disclaimer

PBZ-FG v0.3 is a PBZ-specific port of the motion-vector frame-generation pipeline developed for the GTA VI project.

## Upstream and tools

- **`ps5-mvfg`** — the original PS5 motion-vector frame-generation pipeline and shaders, by the `ps5-mvfg` project/`Swordpdf/ps5-mvfg`, used as the base of this port.
- **GTA VI Base PS5 / HDR10 port** — the GTA VI frame-generation work and tooling.
- **PS5 payload SDK** — the compiler, linker, payload runtime, and samples used to build and deploy the ELF. The notification sample code used for the `sceKernelSendNotificationRequest` call comes from the SDK's `hello_world` / `notify_debug` examples (John Törnblom) and the `notify` sample (LightningMods).
- **PS5 helper tools** — the PS5 Vulkan driver, `ps5vk`/G6 tooling, and capture/probe tools in this workspace.
- **The PBZ-FG project** — the Phantom Blade Zero (`PPSA34579`) reverse-engineering, RDG hooks, dynamic velocity scale, Motion Blur Off finding, aggressive confidence fallback, notifications, and this v0.3 release.

## Game and platform

- *Phantom Blade Zero* is the property of its developers and publishers.
- PlayStation, PS5, and related marks are trademarks of Sony Interactive Entertainment.
- No game files, Sony firmware, or proprietary assets are included in this release.

## License

PBZ-FG v0.3 is licensed under **GPL-3.0**. See `LICENSE` and `SOURCE.md`.

## Disclaimer

PBZ-FG is an early-stage experimental single-player frame-generation beta for a user-owned console. It requires a PS5 homebrew exploit/loader and modifies the game's graphics pipeline at runtime. It is **not** affiliated with, endorsed by, or approved by Sony Interactive Entertainment, the Phantom Blade Zero developers, or the GTA VI developers.

Use only on a console and game you own, in single-player. Do not use it for online play, competitive advantage, or piracy. The PS5 exploit, firmware, and game EULA requirements are your responsibility; check the rules that apply to you.

The release is an **early-stage experimental beta**. On the tested setup the frame generator can reach ~60 fps in the tested scene, but it is not a finished feature, not artifact-free, and requires the aggressive fallback; expect 30 fps regions and breakage. See `README.md` and `RELEASE-NOTES.md` for the exact known limitations.
