#!/usr/bin/env bash
# build_shaders.sh - every shader pass: GLSL -> SPIR-V -> PS5 GPU code, on the PC, at build time.
# SPDX-License-Identifier: GPL-3.0-or-later
#
#   tools/build_shaders.sh <build dir>
#
# For each line of shaders/<generator>/passes.txt ("<name> <file.comp> [-DNAME=VALUE ...]") and each flavour
# (release, debug) this makes build/<flavour>/shaders/<generator>/<name>.spv and .ngs (common/ng_shader_file.h).
#
# Needs on PATH: glslangValidator, spirv-opt, spirv-val. Needs NGSC = the path of tools/ngsc built against the
# PSBC compiler library (make ngsc; docs/TOOLCHAIN.md). Without NGSC the script stops after SPIR-V and says so.
set -euo pipefail
BUILD="${1:?usage: build_shaders.sh <build dir>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$HERE"

count=0
for flavour in release debug; do
  defs=(); [ "$flavour" = debug ] && defs=(-DNG_DEBUG_BUILD=1)
  gen="$BUILD/$flavour/gen"
  test -s "$gen/ng_switches.glsl" || { echo "missing $gen/ng_switches.glsl: run make gen"; exit 1; }
  for list in shaders/*/passes.txt; do
    [ -e "$list" ] || continue
    dir="$(dirname "$list")"; name="$(basename "$dir")"
    out="$BUILD/$flavour/shaders/$name"; mkdir -p "$out"
    while read -r pass file extra; do
      case "$pass" in ''|'#'*) continue ;; esac
      # shellcheck disable=SC2086  # extra is a list of -D options
      glslangValidator -V --target-env vulkan1.1 -I"$gen" -Ishaders/common "${defs[@]}" $extra \
        -o "$out/$pass.raw.spv" "$dir/$file" > "$out/$pass.log" || { cat "$out/$pass.log"; exit 1; }
      spirv-opt -Os --strip-debug --target-env=vulkan1.1 "$out/$pass.raw.spv" -o "$out/$pass.spv"
      spirv-val --target-env vulkan1.1 "$out/$pass.spv"
      rm -f "$out/$pass.raw.spv" "$out/$pass.log"
      if [ -n "${NGSC:-}" ]; then
        "$NGSC" "$out/$pass.spv" "$out/$pass.ngs"
      fi
      count=$((count + 1))
    done < "$list"
  done
done
if [ -z "${NGSC:-}" ]; then
  echo "shaders: $count passes to SPIR-V only. Set PSBC_DIR and run make shaders to also make the PS5 GPU code."
else
  echo "shaders: $count passes to SPIR-V and PS5 GPU code"
fi
