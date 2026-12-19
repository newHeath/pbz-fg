# Source and license

PBZ-FG v0.3 is licensed under **GPL-3.0**. See `LICENSE`.

The v0.3 ELF (`pbz-fg.elf`) is built from:

1. **GTA VI base** — https://github.com/newHeath/ps5-mvfg, branch `base-ps5-hdr10-mvfg`, commit `46fe4961153d649e9f6d07eaea8f1811e0f9413f` (GPL-3.0).
2. **PBZ-FG v0.3** — `src/` in this repository (GPL-3.0).
3. **PS5 payload SDK** — the SDK used to build the payload (GPL-3.0); see the SDK's upstream source.
4. **GTA VI / Vulkan build tooling** — the parent build tree used by `src/build-pbz-mvfg.sh`.

The public GTA VI base at the link above and the source in this repository are the corresponding source for the v0.3 binary. The build script `src/build-pbz-mvfg.sh` documents the parent workspace layout and the SDK requirement.

`pbz-fg.elf` is the only ELF in this public release; the injected MVFG module is embedded inside it.
