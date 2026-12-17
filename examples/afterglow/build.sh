#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
out="$root/build-afterglow"
cmake -S "$root" -B "$out" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_SHARED_LIBS=OFF -DJB_EXAMPLES=OFF -DJB_TESTS=OFF -DJB_TOOLS=OFF -DJB_VULKAN=OFF
cmake --build "$out" --target jitterbug
"${CC:-cc}" -std=c99 -O2 -ffp-contract=off -Wall -Wextra -I"$root/include" -I"$root/third_party/stb" \
    "$root/examples/afterglow/afterglow.c" "$root/examples/demo/png.c" \
    "$out/libjitterbug.a" -lm -pthread -o "$out/afterglow"
cp "$root/examples/afterglow/README.md" "$out/README.md"
cp "$root/examples/afterglow/NOTES.md" "$out/NOTES.md"
"$out/afterglow" camera > "$out/camera.txt"
