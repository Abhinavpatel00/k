#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$ROOT/glb" "$ROOT/preview"
for f in "$ROOT"/sculta/*.sculta; do
    name="$(basename "$f" .sculta)"
    # Use silky smooth auto-normals for organic foliage & moss, crisp facets for masonry/timber!
    SMOOTH=0
    case "$name" in
        oak_tree|cypress_tree|bush_cluster|flower_patch|mushroom_rocks) SMOOTH=72 ;;
        window_round) SMOOTH=45 ;;
    esac
    echo "=== Building $name (smooth=$SMOOTH) ==="
    sculta eval --strict --scene --smooth "$SMOOTH" \
        --out "$ROOT/glb/${name}.glb" \
        "$f"
done
echo "All Mossglade sculta assets built."
