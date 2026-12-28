#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$ROOT/glb" "$ROOT/preview"
for f in "$ROOT"/sculta/*.sculta; do
    name="$(basename "$f" .sculta)"
    echo "=== Building $name ==="
    sculta eval --strict --scene --smooth 0 \
        --out "$ROOT/glb/${name}.glb" \
        --render "$ROOT/preview/${name}.png" --view iso --size 512 --aa \
        "$f"
done
echo "All assets built successfully."
