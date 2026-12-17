#!/bin/sh
# Run via nix develop -c. Compare scanout bytes before video encoding.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
out="$root/build-afterglow/wasm"
emcmake cmake -S "$root" -B "$out" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE="-O3 -DNDEBUG -flto" \
    -DBUILD_SHARED_LIBS=OFF -DJB_EXAMPLES=OFF -DJB_TESTS=OFF -DJB_TOOLS=OFF -DJB_VULKAN=OFF
cmake --build "$out" --target jitterbug
emcc -std=c99 -O3 -flto -ffp-contract=off -I"$root/include" "$here/afterglow.c" "$out/libjitterbug.a" \
    -msimd128 --no-entry -sEXPORTED_FUNCTIONS=_render,_afterglow_shutdown,_afterglow_prepare,_afterglow_records,_afterglow_primitives,_afterglow_ids,_afterglow_hash \
    -sEXPORTED_RUNTIME_METHODS=HEAPU8 -sMODULARIZE -sEXPORT_NAME=Afterglow -sENVIRONMENT=web,node,worker -sSINGLE_FILE -sSINGLE_FILE_BINARY_ENCODE=0 \
    -sALLOW_MEMORY_GROWTH -sSTACK_SIZE=1MB -o "$out/afterglow.js"
node "$here/check-wasm.cjs" "$out/afterglow.js" > "$out/hashes.txt"
# expected.txt through web/reference.cjs, by frame number, not line order.
node -e 'const r = require(process.argv[1]).load(process.argv[2]);
for (const run of ["1x", "Guided"])
  r.runs[run].forEach((h, f) => { if (f % 10 == 0) console.log(String(f).padStart(3, "0") + " " + h); });' \
    "$here/web/reference.cjs" "$here/expected.txt" > "$out/native.txt"
diff -u "$out/native.txt" "$out/hashes.txt"
echo "WebAssembly matches native on $(wc -l < "$out/hashes.txt") frames."

mkdir -p "$root/build-afterglow/web"
node -e 'console.log(require(process.argv[1]).load(process.argv[2]).table.join("\n"))' \
    "$here/web/reference.cjs" "$here/expected.txt" > "$out/table.txt"
test "$(wc -l < "$out/table.txt")" = 6660
"$root/build-afterglow/afterglow" cues > "$out/cues.json"
sed -e "/<!-- sound -->/r $here/sound.js" \
    -e "/<!-- transport -->/r $here/transport.js" \
    -e "/<!-- cues -->/r $out/cues.json" \
    -e "/<!-- module -->/r $out/afterglow.js" \
    -e "/<!-- hash -->/r $here/hash.js" \
    -e "/<!-- worker -->/r $here/worker.js" \
    -e "/<!-- expected -->/r $out/table.txt" \
    -e "/<!-- .* -->/d" "$here/player.html" > "$root/build-afterglow/web/index.html"
