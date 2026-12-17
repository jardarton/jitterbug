# Afterglow

It is 2:13 a.m. outside a closed TV repair shop. Afterglow is jitterbug's flagship showcase reel: a 74-second, 30 fps (`2,220` frames), deterministic, seekable continuous camera take from a wet rainy street, through the shop window, past a wall of live TVs, across an oak workbench, into a broadcast world and back out through a different set.

A live WebAssembly build is published at [https://jardarton.github.io/jitterbug/](https://jardarton.github.io/jitterbug/). (The earlier sunset archipelago demo remains published at [https://jardarton.github.io/jitterbug/archipelago/](https://jardarton.github.io/jitterbug/archipelago/) as the regression and benchmark scene; see [examples/demo/README.md](../demo/README.md).)

Everything in the reel is rendered at `320 x 240` by jitterbug through its public API ([include/jitterbug.h](../../include/jitterbug.h)): all geometry, 39 procedural 4-bit textures, palettes, five live render-to-texture broadcasts, the live `6x` magnifier, the live `1024 x 512` VRAM monitor and the bitmap-font captions come from C (`afterglow.c`). The player has no video files, downloaded assets or external network dependencies, and a deterministic procedural stereo soundtrack (`sound.js`) follows the same frame clock in the browser and in the exported Guided movie.

## What it shows

| Element | Console / jitterbug feature demonstrated | API used |
|---|---|---|
| Live TV screens | Five live `224 x 168` 15-bit render-to-texture feeds (sunset sea, aurora snowfield, kelp forest, colour test card and palette-animated static) drawn into the same `1024 x 512` VRAM and copied via `jb_vram_copy` to be sampled on curved CRT meshes | `jb_vram_copy`, 15-bit textures, `jb_draw_mesh_ex` |
| Workbench magnifier | Live `6x` circular lens (`52 x 52` view rendered at `312 x 312` with precise vertices and perspective-correct textures) composited over the surround using a 24-sided additive-black mask-bit stencil (`JB_FRAME_ALPHA_MASK`) | `jb_set_mask`, `jb_prim_poly`, `jb_set_frame_alpha` |
| Service VRAM monitor | Live `224 x 112` snapshot of the whole `1024 x 512` 16-bit VRAM (both alternating display buffers, the five live feeds, an enlarged strip of four animated CLUTs and their phase bank, and the 4-bit material textures) | `jb_vram_read`, `jb_vram_load` |
| Palette animation | Precomputed 32-phase palette bank reserved at `(400, 176)` in VRAM driving the striking/flickering neon sign, aurora sky ribbons, water ripples, kelp caustics and static hiss by palette writes alone | `jb_vram_reserve`, `jb_palette_write` |
| `REPAIR` neon sign & CLUT cache | `neon_strips()` draws `REP` (top half) into a `64 x 64` 15-bit off-screen texture, then overwrites the sign's 4-bit CLUT via `jb_vram_load` without flushing the CLUT cache (`GP0(01h)`) before drawing `AIR`: with the cache on, `AIR` stays pink; with the cache off, `AIR` burns amber | `jb_prim_rect`, `jb_vram_load`, `jb_set_clut_cache` |
| Guided tour & runtime switches | On-the-fly switching of internal scale (`1x` and `3x` manually in the player, `1x`–`3x` in Guided, `1x`–`8x` through the C API), 4 x 4 dithering, perspective-correct texturing, precise sub-pixel vertices, automatic polygon subdivision (48-pixel threshold), GTE depth fog, 16:9 widescreen framing, debug draw IDs and bitmap-font captions over subtractive boxes | `jb_set_*`, `jb_set_debug_ids`, `jb_draw_text_blended` |

### Where to look

The reel is divided into ten chapters (`0`–`9`, labelled `A`–`J` on contact sheets). Guided mode (the default) demonstrates features along the camera rail with captions drawn in jitterbug's own 8 x 8 bitmap font, and each segment has its own one-click **Try this** cue in the player:

| Chapter | Frames | Time | Scene & Guided features | "Try this" cue |
|---|---:|---:|---|---|
| `0` (`A`) **Neon** | `0`–`119` | `0:00`–`0:04` | Wet street at night; the `REPAIR` neon sign strikes letter by letter (`15`–`105`) and reflects in the road; Guided holds `1x` dithered (`1x  15-bit colour  4x4 dither`, from `107`) | **CLUT cache** (`110`): watch `AIR` turn amber |
| `1` (`B`) **Window** | `120`–`449` | `0:04`–`0:15` | Camera glides towards and through the shop window; Guided holds `1x` until `239` (8 s), then steps `2x` (`240`–`299`), `3x` (`300`–`359`), `2x` (`360`–`419`) and back to `1x` (`420`+) with precise vertices above `1x` while the `224 x 168` TV feeds stay at `1x` | **Dither** (`190`): look at the wet road |
| `2` (`C`) **TV wall** | `450`–`749` | `0:15`–`0:25` | Wall of curved sets (`5 live feeds rendered into VRAM`; the central walnut set retunes from test card through static at `559`–`566` to the sunset sea); low along the tiled vinyl aisle, Guided sweeps an `affine` / `perspective` diagonal divider across `1x` frames `567`–`698` | **Perspective** (`633`): watch the floor tiles |
| `3` (`D`) **Bench** | `750`–`1019` | `0:25`–`0:34` | Oak workbench, desk lamp and open valve chassis; the live `6x` magnifier sweeps across frames `798`–`982` (`6x inside the lens, 1x outside` in Guided; manual modes keep their chosen resolution and switches outside the lens) | **Draw IDs** (`882`): see the valve geometry |
| `4` (`E`) **Live VRAM** | `1020`–`1259` | `0:34`–`0:42` | Studio monitor on the bench shelf displaying the live `1024 x 512` VRAM snapshot (alternating wall and bench feeds in buffers A and B every half second); Guided labels `buffer A`, `buffer B`, `live feeds`, `CLUTs` and `textures` (`1103`–`1256`) | **Draw IDs** (`1160`): see the curved screen mesh |
| `5` (`F`) **Push in** | `1260`–`1559` | `0:42`–`0:52` | Camera pulls back from the bench, pans across the shelves and pushes into the silver set's curved aurora screen | **Subdivision** (`1440`): watch the bezel edges |
| `6` (`G`) **Aurora** | `1560`–`1739` | `0:52`–`0:58` | Full-screen aurora snowfield (firs, cabin, distant peaks and fog); Guided captions `aurora: palette cycling only` (`1577`–`1713`) | **Fog** (`1630`): look at the distant peaks |
| `7` (`H`) **Sunset** | `1740`–`1859` | `0:58`–`1:02` | Fourteen frames of full-screen palette-animated static (`1740`–`1753`) retune into the sunset sea, lighthouse and distant islands (`1754`–`1859`) | **Fog** (`1810`): watch the islands emerge |
| `8` (`I`) **Return** | `1860`–`2069` | `1:02`–`1:09` | Camera pulls out of the walnut set past the shelves (frame `1980` is the README banner) and back into the rainy street; Guided sweeps a `1x` / `enhanced` (`2x`) diagonal divider across `1920`–`1999` and captions `CLUT cache on` from `2047` | **Perspective** (`1940`): look along the shelves |
| `9` (`J`) **Last light** | `2070`–`2219` | `1:09`–`1:14` | Back outside the shop; Guided disables the CLUT cache for `2075`–`2113` (`CLUT cache off`, turning `AIR` amber), the central walnut tube collapses at `2100`, and the end card fades in at `2148` | **CLUT cache** (`2092`): watch `AIR` change colour |

## The player

Guided starts automatically unless `prefers-reduced-motion: reduce` is active.

### Controls

- **Playback & navigation:** press `Space` or click the picture to play or pause; drag the timeline slider (`0`–`2219`) to seek; press `0`–`9` or click the chapter buttons to jump to segments `0`–`9`.
- **Render modes:**
  - **Guided:** plays the `960 x 720` tour preset with its resolution staircase, moving dividers, `6x`/`1x` lens, CLUT-cache demonstration and bitmap captions. Selecting any manual mode or changing a switch hands over manual control; clicking **Guided** restores the tour at the current frame.
  - **PS1 · 1×:** `320 x 240` console preset (4 x 4 dithering, affine textures, snapped integer vertices, fog; `flags = 3`).
  - **Enhanced · 3×:** `960 x 720` enhanced preset (precise sub-pixel vertices, perspective-correct textures, fog; `flags = 23`; dithering is disabled above `1x`).
  - **Compare:** renders the same frame twice — `1x` snapped affine on the left, `3x` on the right (controlled by the perspective and precision switches) — separated by a diagonal divider you can drag with a pointer or nudge in 2% steps with `ArrowLeft` / `ArrowRight` while focused.
- **Try this:** toggles one switch relevant to the current chapter (leaving Guided for `PS1 · 1×` when needed) and seeks to that chapter's cue frame if the subject is currently out of view (lead-in black, static, off-cue frames or end card).
- **Under the hood:** exposes live switches for **Dither** (disabled in `Enhanced · 3×`), **Perspective textures**, **Precise vertices** (disabled in `PS1 · 1×`), **Subdivision** (48-pixel edge threshold), **Fog**, **CLUT cache**, **16:9 widescreen** (widens the shop camera and crops vertical overscan; the lens, full-screen broadcasts and handover keep their original projection), **Draw IDs** (colours the last opaque writer in the final pass; the **Under the hood** summary count sums records and primitives across live feeds and both sides of Compare, showing one count when equal) and **Restore preset**.
- **Sound:** starts muted. Click the speaker button beside Play to enable the procedural soundtrack (`localStorage` remembers the preference under `afterglow.sound` when storage is available; on later visits Web Audio still waits for a trusted user gesture). Audio follows seeks, pauses and mode changes.
- **Live readouts:**
  - **Frame proof (footer):** verifies each presented preset frame in the browser (64-bit FNV-1a over uncompressed RGBA8) against the embedded native reference (`matches native ✓` or `native mismatch`; when switches are modified, no comparison is performed and it displays `switches changed`). Guided hashes include the C captions and composites; in Compare only the `1x` side is hashed and verified.
  - **Threads readout (footer):** displays `threads: N` when running the threaded WebAssembly module, or `single-threaded` otherwise.
  - **Speed readout (header):** displays presentation `fps` (or `paused`) alongside render time in `ms`, replaced by `Buffering N / M` while buffering.

### Renderer worker, threads and fallback

- **Served page (`index.html`):** runs a dedicated renderer Web Worker (`renderer.js`, which loads `worker.js`) so rendering never blocks the page thread and can join worker threads cleanly.
  - When the worker is cross-origin isolated (`crossOriginIsolated` and `SharedArrayBuffer`) and at least 2 threads are selected, `renderer.js` loads the threaded SIMD module (`afterglow-threads.js` / `.wasm`), pre-creating `3 * (threads - 1)` Emscripten pthread Workers (`Module.jbPoolSize` — covering the player's three `jb_context` instances: main shop view, enhanced view and `6x` lens, with the renderer worker itself serving as thread 1 of each context) and calling `afterglow_set_threads(threads)`.
  - The default thread count is `navigator.hardwareConcurrency` capped at `8`, or capped at `4` on touch screens (`(pointer: coarse)`, via `?cap=4`, so a phone does not spawn 21 Workers). `?threads=N` (`1`–`8`) on the page URL overrides the default.
  - On static hosts that cannot send COOP/COEP headers (such as GitHub Pages), `coi-serviceworker.js` (`third_party/coi-serviceworker`, version 0.1.7, MIT, configured with COEP `require-corp`) registers on the first single-threaded visit and reloads the page once after activating (guarded by `sessionStorage` so a failing service worker cannot loop). When self-hosting, send `Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: require-corp` so the page is isolated on the first load and the service worker does nothing.
  - The renderer falls back automatically to the single-threaded SIMD module (`afterglow.js` / `.wasm`) on non-secure origins, when `1` thread is selected, if `afterglow-threads.js` or `afterglow-threads.wasm` fails to load or its factory rejects/throws, or if the threaded module does not start within 15 seconds.
- **Single-file offline player (`afterglow-offline.html`):** bundles the single-threaded SIMD module and `worker.js` inline so the whole player opens directly from `file://` without a web server.
- **Read-ahead queue:** the renderer worker draws ahead during lighter sections (building a short reserve on startup and after certain seeks) to sustain 30 fps across the resolution steps and split sweeps. Enhanced `3x`, Compare and slower devices may present below 30 fps; playback preserves every frame rather than dropping frames.
- **Browser requirements:** the threaded SIMD module requires cross-origin isolation, WebAssembly threads and fixed-width SIMD (roughly Chrome/Edge 92+, Firefox 89+ and Safari 16.4+); the single-threaded SIMD fallback requires Chrome 91+, Firefox 89+ or Safari 16.4+ (pass `-DJB_WASM_SIMD=OFF` when building by hand for older engines). Only headless Chromium is verified automatically; Firefox, Safari and mobile browsers are unverified.

## Building and running

### Native (CMake and `afterglow-headless`)

With `-DJB_EXAMPLES=ON`, CMake builds `afterglow_scene` (strict C99 with the library's warning and `-ffp-contract=off` determinism flags) and `afterglow-headless` (`examples/afterglow/CMakeLists.txt`):

```sh
nix develop -c cmake -S . -B build -G Ninja -DJB_EXAMPLES=ON
nix develop -c cmake --build build
mkdir -p out
build/examples/afterglow/afterglow-headless --start 1980 --frames 1 --png out
```

`afterglow-headless` renders frames without a window, hashes RGBA8 output (64-bit FNV-1a), writes RGB PNGs via `jb_png_write` and checks or re-records `expected.txt`:

```text
afterglow-headless [--guided | --scale S] [--start N] [--frames N] [--step N]
                   [--threads N] [--png DIR] [--expect FILE | --record FILE]
afterglow-headless --help
```

- `--guided`: render the Guided tour (`960 x 720`, `expected.txt`'s `Guided` run). Mutually exclusive with `--scale`.
- `--scale S`: scale `1` to `8` (default `1`). Scale `1` uses the console preset (`DITHER | FOG`, flags `3`, the `1x` run); scales `2`–`8` use the enhanced preset (`DITHER | FOG | PRECISE | PERSPECTIVE`, flags `23`; scale `3` is the `3x` run).
- `--start N`: first frame, `0` to `2219` (default `0`).
- `--frames N`: number of frames from `--start` at stride `--step`, `1` to `2220`, provided the last requested frame (`start + (frames - 1) * step`) is at most `2219` (default: through the end of the reel).
- `--step N`: frame stride, `1` to `2220` (default `1`).
- `--threads N`: worker threads for the three persistent contexts, `1` to `64` (the temporary nameplate context always uses `1` thread; default: the player's own `2` at `1x` and `8` above via `afterglow_set_threads`).
- `--png DIR`: write each rendered frame into existing directory `DIR`:
  - `DIR/NNN.png` (zero-padded to at least 3 digits, e.g. `000.png`..`2219.png`) for a single run (`--guided`, `--scale S`, or printing without `--expect`);
  - `DIR/1x-NNN.png`, `DIR/3x-NNN.png` and `DIR/guided-NNN.png` when `--expect` plays all three runs (neither `--guided` nor `--scale`).
- `--expect FILE`: check each frame's hash against `FILE` (`expected.txt`). With neither `--guided` nor `--scale`, checks all three runs (`1x`, `3x` and `Guided`); with `--scale`, only `1` and `3` are accepted. Mutually exclusive with `--record`.
- `--record FILE`: rewrite `FILE` with every frame of all three runs (`1x`, `3x` and `Guided`, each from a fresh player, staged to `FILE.new` then renamed into place). Cannot be combined with `--guided`, `--scale`, `--frames`, `--png`, a nonzero `--start`, or a `--step` other than `1` (an explicit `--start 0 --step 1` is accepted). In native builds, `cmake --build build --target afterglow_record` runs this on `examples/afterglow/expected.txt`.

Without `--expect` or `--record`, `afterglow-headless` prints `FRAME HASH` lines under the run's header to `stdout`. Exit statuses are `0` on success, `1` on a hash mismatch, missing requested hashes in the reference, or a render/write failure, and `2` on an invalid command line or an unreadable or malformed reference file.

### Browser (WebAssembly)

With Nix (builds the served page with both single-threaded and threaded SIMD modules, `coi-serviceworker.js` and `afterglow-offline.html`):

```sh
nix build .#afterglow-web -o afterglow-web
python3 -m http.server -d afterglow-web 8000
# open http://localhost:8000/ (coi-serviceworker.js isolates after one reload -> threaded)
```

`packages.afterglow-web` ships `index.html`, `renderer.js`, `worker.js`, `afterglow.js`, `afterglow.wasm`, `afterglow-threads.js`, `afterglow-threads.wasm`, `coi-serviceworker.js`, `coi-serviceworker.LICENSE` and `afterglow-offline.html`. `packages.pages` assembles the published GitHub Pages site with `packages.afterglow-web` at the root and `packages.demo-web` under `archipelago/`.

By hand with Emscripten (`afterglow-web` builds `afterglow.{js,wasm}` — or `afterglow-threads.{js,wasm}` with `-DJB_WASM_THREADS=ON` — and copies it into `web/`; when `JB_WASM_THREADS=OFF`, `afterglow-page` assembles `web/index.html` and `web/afterglow-offline.html` via `web/assemble.cjs`):

```sh
nix develop -c emcmake cmake -S . -B build-web -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DJB_EXAMPLES=ON -DJB_TESTS=OFF -DJB_VULKAN=OFF
nix develop -c cmake --build build-web
python3 -m http.server -d build-web/examples/afterglow/web 8000
```

To enable threads in a hand-built Emscripten directory, configure a second build with `-DJB_WASM_THREADS=ON` and copy `build-web-threads/examples/afterglow/web/afterglow-threads.{js,wasm}` beside `index.html`. Serve over HTTP (browsers refuse to load external `.wasm` from `file://`); open `web/afterglow-offline.html` directly for offline `file://` playback.

### Standalone movie-export and art scripts

The scripts in `examples/afterglow/` produce the encoded MP4 reels, contact sheets, soundtrack WAV/spectrogram and standalone single-file player under `build-afterglow/` (run from the repository root; movie export requires Node, `sha256sum` and FFmpeg with `libx264`, AAC, `drawtext`, `ebur128` and `showspectrumpic`, and `check-player.cjs` requires Chromium):

```sh
demo="$PWD/examples/afterglow"
nix develop -c "$demo/build.sh"
nix shell nixpkgs#ffmpeg-full nixpkgs#nodejs -c "$demo/motion.sh"
nix develop -c "$demo/wasm.sh"
node "$demo/check-player.cjs" --playthrough
```

- `build.sh`: compiles `build-afterglow/afterglow` (`-DAFTERGLOW_MAIN`, supporting `camera`, `cues`, and `1|3|guided DIRECTORY|- [FIRST [STEP]]`, plus `AFTERGLOW_TIMES=1` on `stderr`) and writes `build-afterglow/camera.txt`.
- `motion.sh [render|--record|--check|--encode]`: renders all three runs (`native/`, `enhanced/`, `guided/`), checks two independent native passes agree and match `expected.txt` (`--check` verifies without writing PNGs; `--record` updates `expected.txt`; `--encode` uses existing PNGs), calls `audio.sh`, and encodes `reel.mp4` (Guided + 192 kb/s stereo AAC, measured with `ebur128`), `reel-plain.mp4`, `reel-3x.mp4`, `sweep-floor.png`, `segments.png`, `reel-sheet.png`, `boundaries.png` and `build-afterglow/banner.png` (a 1x/3x split at frame `1396`; the repository's `docs/images/banner.png` is generated separately at frame `1980` as a 1x/4x split by [examples/header-images](../header-images/README.md)).
- `audio.sh`: runs `soundtrack.cjs` twice from `cues.json`, verifies the two 48 kHz stereo `soundtrack.wav` renders match byte for byte (`audio.sha256`), and writes `loudness.log` and `spectrogram.png`.
- `wasm.sh`: builds a standalone single-file player (`build-afterglow/web/index.html`) with Emscripten, checking every 10th `1x` and `Guided` frame against `expected.txt` via `check-wasm.cjs`.
- `check-player.cjs [--playthrough]`: tests the player in Chromium over private DevTools pipes (override `CHROMIUM`, `AFTERGLOW_PAGE`, `AFTERGLOW_OUT`); omit `--playthrough` to skip the two full 74-second real-time loops.

## Tests

### CTest (`examples/afterglow/CMakeLists.txt`)

CTest samples every `JB_AFTERGLOW_STEP`-th frame of all three runs in [expected.txt](expected.txt) (default `23`, or `111` when `JB_DETERMINISM_SHORT=ON` in QEMU cross checks), staggered across different starting frames so together the tests cover more of the reel:

- `afterglow`: `afterglow-headless --threads 1 --start 0` against `expected.txt`.
- `afterglow_4t` (`JB_THREADS=ON`): `afterglow-headless --threads 4 --start 11` against `expected.txt`.
- `afterglow_vk` (static builds with Vulkan tests configured): `afterglow-headless-vk --threads 1 --start 0` with every context forced onto Vulkan (`tests/vk_force.c`), run on Mesa lavapipe with Khronos' validation layer in the Linux `clang`, `gcc`, `sanitize` and `O0` checks (and on real GPUs when configured with `JB_VK_TEST_DEVICE`, or on Apple silicon in `packages.aarch64-darwin.vk-moltenvk`).
- `afterglow_reference` (Emscripten, under Node): `web/test-reference.cjs` checks `web/reference.cjs`'s strict parser of `expected.txt` (LF/CRLF, reordered rows and malformed-file refusals).
- `afterglow_web_module` and `afterglow_web_module_4t` (Emscripten, under Node; `_4t` when `JB_WASM_THREADS=ON`): `web/test-module.cjs` (taking positional `STEP START [THREADS]`) checks every export `worker.js` and `renderer.js` call (`wasmMemory`, `HEAPU8`), cold-start `worker.js` behaviour (starting on a `3x` Draw IDs frame at frame `900` that grows memory, then frame `900` without IDs, then `1x` and `Guided` frames, then an out-of-range error preserving its request serial), and sampled frames (starting at frame `5`, or frame `17` with four threads per context) hashed by both `afterglow_hash` and `hash.js`.
- `afterglow_page` (Emscripten with `JB_WASM_THREADS=OFF`, under Node): `web/test-page.cjs` checks that every file `index.html`, `renderer.js` and its modules load is present in `web/` (with `afterglow-threads.js` optional) and that `web/`'s own `worker.js` and `afterglow.js` draw matching frames for `1x`, `3x` and `Guided`.

Separately, `header_images` ([examples/header-images/README.md](../header-images/README.md)) re-renders `docs/images/banner.png` from Afterglow frame `1980` and compares it byte for byte.

### Flake checks (`flake.nix`)

- `checks.<system>.afterglow-reel` (`x86_64-linux`, `aarch64-linux`, `aarch64-darwin`): checks every frame of every run in `expected.txt` (`6,660` frames) natively via `afterglow-headless --expect`, at both default threads (`2` at `1x`, `8` above) and `--threads 1`.
- `checks.<system>.browser-afterglow` (`x86_64-linux`, `aarch64-linux`; headless Chromium, not in hosted CI): runs `web/check-browser.cjs` against `packages.afterglow-web`:
  1. Verifies module selection, `#backend` readout and first-frame native hash when served isolated (`?threads=4`), when isolated by `coi-serviceworker.js` (`?threads=2`, one reload then no more), on non-secure `fallback.test` (single-threaded, one load), and when isolated with `afterglow-threads.wasm`, `afterglow-threads.js` or the pthread worker script missing (falling back to one thread, including the 15-second deadline).
  2. Runs `check-player.cjs` (every switch, mode, chapter, `Try this` hint, Guided scale transitions, `3x` Draw IDs plane, compare drag, stale-error handling, trusted audio unlock, mute, seek drift, Node waveform parity, `390 x 844` phone layout and 60 canvas read-backs against `expected.txt`) on the isolated threaded page, on `fallback.test` single-threaded, and on `afterglow-offline.html` from `file://`.

```sh
nix build -L .#checks.x86_64-linux.afterglow-reel
nix build -L .#checks.x86_64-linux.browser-afterglow
```

## Determinism and evidence

[expected.txt](expected.txt) pins 64-bit FNV-1a hashes over the uncompressed RGBA8 output for all `2,220` frames of each of three runs (`1x`, `3x` and `Guided` — `6,660` frames in total).

- **Native CPU (software):** `checks.afterglow-reel` verifies all `6,660` frames at the player's default thread counts (`2` at `1x`, `8` above) and at `1` thread; `afterglow` (1 thread) and `afterglow_4t` (4 threads) verify sampled frames across every renderer check (`clang`, `gcc`, `sanitize`, `shared`, `O0`, `x86-64-v3`, `arm64`, `arm64-clang`, `windows`).
- **Vulkan:** `afterglow_vk` forces all contexts onto `jitterbug_vk` (`tests/vk_force.c`) and verifies sampled frames against the exact same `expected.txt` hashes on Mesa lavapipe with Khronos' validation layer in the Linux `clang`, `gcc`, `sanitize` and `O0` checks (and runs on a real GPU when configured with `JB_VK_TEST_DEVICE` or via `packages.aarch64-darwin.vk-moltenvk`). The full reel (all `6,660` frames of `1x`, `3x` and `Guided`) was also verified by hand on an AMD GPU with Mesa `radv` via `afterglow-headless-vk --threads 1 --start 0 --step 1 --expect examples/afterglow/expected.txt` with `VK_DRIVER_FILES` pointing at the `radv` ICD; the automated checks use lavapipe.
- **WebAssembly:** `afterglow`, `afterglow_4t`, `afterglow_web_module`, `afterglow_web_module_4t` and `afterglow_page` verify sampled frames under Node across `wasm`, `wasm-nosimd` and `wasm-threads`; `checks.browser-afterglow` independently hashes displayed canvas pixels in headless Chromium across threaded, single-threaded and `file://` offline runs; and the live player verifies each presented preset frame against the embedded native table (`matches native ✓`; in Compare only the `1x` side is hashed, and modified switches skip comparison).

See [docs/determinism.md](../../docs/determinism.md) for the library's full cross-platform verification matrix.

## Frame time

No Afterglow frame-time benchmark table is recorded in the repository yet (see [docs/performance.md](../../docs/performance.md) for jitterbug's benchmark measurements on `jb-bench` and `examples/demo`). To measure Afterglow on your own machine:

- **Native per-frame times and worst frame:** run `AFTERGLOW_TIMES=1 build-afterglow/afterglow guided -` (substitute `1` or `3` for the `1x` or `3x` preset; prints `FRAME MS` and the worst frame to `stderr`).
- **Headless Chromium worker render times** (every 10th frame of `1x`, `Guided` and `Enhanced 3x`, threaded vs single-threaded):
  ```sh
  nix build .#afterglow-web
  nix shell nixpkgs#chromium nixpkgs#nodejs -c \
    node examples/afterglow/web/check-browser.cjs result examples/afterglow chromium --measure
  ```
- **Real-time browser playthrough timings** (per-beat fps, render mean/peak and minimum read-ahead lead): `node examples/afterglow/check-player.cjs --playthrough`.

## How the scene is made

### Contexts, VRAM and procedural art

The reel lives in one strict-C99 source file (`afterglow.c`) calling `<jitterbug.h>` alone. One player owns up to three persistent `jb_context` instances — `main_view` (`1x`), `enhanced_view` (`2x`–`8x`) and `magnified` (`52 x 52` at `6x` = `312 x 312`) — plus a temporary `96 x 48` single-threaded context inside `afterglow_prepare()` that pre-renders the four divider nameplates (`affine`, `perspective`, `1x`, `enhanced`) in jitterbug's 8 x 8 bitmap font. Each persistent context is created with `max_primitives = 8192`, `ot_size = 4096` and `threads = 2` at `1x` or `8` above (unless overridden with `afterglow_set_threads`).

Inside each context's shared `1024 x 512` 16-bit VRAM:

- A palette animation bank is reserved at `(400, 176)` (`16 * 39` by `32` phases) holding precomputed 16-colour CLUTs for animated and distance-faded materials.
- Six 15-bit render-to-texture targets hold the five live `224 x 168` broadcasts (drawn to the frame buffer and copied via `jb_vram_copy`) and the `224 x 112` live VRAM snapshot (read via `jb_vram_read` and uploaded via `jb_vram_load`, with an enlarged swatch strip of four animated CLUTs and their upcoming phases).
- 39 procedural 4-bit `64 x 64` material textures and one `64 x 64` 15-bit off-screen neon sign texture (`neon_strips()`) are generated deterministically at context creation.

Every bench inspection frame (`798`–`982`) renders a fresh `52 x 52` view through the moving magnifier ray at `6x` (`312 x 312`, so a 2x magnifier on a `3x` output has six samples per original pixel), stamps a circular 24-sided mask-bit stencil with additive black (`mark_lens()`), reads it back with `JB_FRAME_ALPHA_MASK` and composites it over the surround (`1x` in Guided; the chosen resolution and switches in manual modes).

### Procedural sound

`afterglow cues` exports per-frame control tracks from C (camera distance through the shop glass, sign brightness, failing `I` flicker, sign stereo pan and exact event frames). `sound.js` renders 48 kHz stereo in one-second random-access chunks — using sample-indexed noise and a 125 ms filter lead-in so chunks can be generated in any order — both in a dedicated browser Web Worker (`transport.js`, starting at the playhead and resynchronising if drift exceeds 40 ms) and in Node (`soundtrack.cjs` -> `soundtrack.wav`).

### C entry point (`afterglow.h`)

Include `afterglow.h`. Call `afterglow_set_threads(n)` before `afterglow_prepare()` or the first render (or after `afterglow_shutdown()`) to override the three persistent contexts' thread counts (`0` keeps the default `2` at `1x` and `8` above; the temporary nameplate context always uses `1` thread), and optionally call `afterglow_prepare()` to pre-allocate the `6x` lens context and divider nameplates. `render(frame, flags, scale)` accepts frames `0`–`2219` and scales `1`–`8`, returning an RGBA8 buffer (`320 * scale` by `240 * scale`, or `960 x 720` for `GUIDED`) valid until the next `render()` or `afterglow_shutdown()`. `afterglow_hash(pixels, output_scale)` hashes that buffer (`output_scale = 3` for Guided); `afterglow_records()`, `afterglow_primitives()` and `afterglow_ids()` report the last rendered frame's counts and last-writer debug IDs.

| Flag | Value | Effect |
|---|---:|---|
| `DITHER` | `1` | 4 x 4 console dithering |
| `FOG` | `2` | Depth cueing and ridge palette fade |
| `PERSPECTIVE` | `4` | Perspective-correct UVs |
| `SUBDIVIDE` | `8` | Subdivide edges over 48 native pixels |
| `PRECISE` | `16` | Sub-pixel vertices above `1x` |
| `CACHE_OFF` | `32` | Bypass the CLUT cache |
| `DEBUG_IDS` | `64` | Enable last-writer debug draw IDs |
| `GUIDED` | `128` | Select the tour preset and its internal scale schedule |
| `WIDE` | `256` | Adjust the shop projection for the player's 16:9 crop |

Use flags `3` at `1x`, `23` at `3x`, or `131` at `1x` for Guided.
