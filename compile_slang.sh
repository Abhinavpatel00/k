#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

SLANGC="${SLANGC:-slangc}"
SRC="shaders/bda_tri.slang"
OUT="build"

mkdir -p "$OUT"

"$SLANGC" "$SRC" -target spirv -profile spirv_1_5 \
  -entry vertMain -stage vertex -o "$OUT/bda_tri.vert.spv"

"$SLANGC" "$SRC" -target spirv -profile spirv_1_5 \
  -entry fragMain -stage fragment -o "$OUT/bda_tri.frag.spv"

echo "Compiled $OUT/bda_tri.vert.spv and $OUT/bda_tri.frag.spv"
