# Source

The clean PBZ v0.4 source is `ps5-fgng-v0.4-src.tar.gz` (build output, `.git` and the upstream
FGNG host test suite excluded). This release was built from that tree with the PS5 payload SDK.

Build environment used for the released ELF:

```
PS5_PAYLOAD_SDK=<path to the PS5 payload SDK>
LLVM_CONFIG=<path to llvm-config>
PSBC_DIR=<path to the PSBC build directory>
export PATH=<path to the Python virtualenv>/bin:<path to LLVM>/bin:$PATH
cd ps5-fgng
make loader
```

The result is `build/release/ps5-fg-ng.elf`, released here as `pbz-fg-v0.4.elf`.

PBZ-specific code: `games/pbz/game.c`, `games/pbz/game.h`, the `direct` fields in `common/ng_game.h`,
`core/pbzcap.c`, `core/pbzapplystub.c`, `core/pbz.c`, the PBZ snapshot insertion in `core/motion.c`
(`motion_flip_snapshot`), the PBZ FSR3 prep insertion in `core/fsr3.c` (`fsr3_flip_snapshot`,
depth-based size and PBZ render-size cap), and their calls in `core/show.c`, plus the PBZ loader/profile
changes in `loader/inject.c`.

This tree has the GTA VI game profile and its patch/gametab data removed, the apply/context
diagnostics removed, the loader version at `0.4.1`, and `hdr` defaulting to `1`. MOTION is the default
generator; FSR3 is the optional second generator. No LSFG or Lossless.dll backend is used. The
inherited FGNG generic settings still include optional switches that have no GTA VI game profile to
act on.

The host test suite (`tests/`) is not included in the PBZ release source; the loader builds with
`make loader` (and the source's default `make all` target is loader-only). The v0.4.0 source remains
available for the MOTION-only final.
