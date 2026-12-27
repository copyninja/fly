#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if ! command -v glslc >/dev/null 2>&1; then
    echo "glslc not found (install shaderc / vulkan-sdk)" >&2
    exit 1
fi
for s in sdf_box.vert sdf_box.frag vector.vert vector.frag text.vert text.frag image.vert image.frag; do
    glslc --target-env=vulkan1.0 "$DIR/$s" -o "$DIR/$s.spv"
    echo "compiled $s.spv"
done
