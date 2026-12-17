# demo

An original sunset archipelago scene that serves as jitterbug's regression and benchmark scene: a camera flying over textured hills, beaches, seabed, conifer groves, a ring of standing stones, a wooden pier, a lighthouse sweeping its beam, fireflies, a low sun and drifting clouds. Every hardware artefact is bound to a key and a page button so you can toggle it live and see its effect.

Its live WebAssembly build now lives at [https://jardarton.github.io/jitterbug/archipelago/](https://jardarton.github.io/jitterbug/archipelago/) (the site root now hosts [Afterglow](../afterglow/README.md), jitterbug's flagship showcase reel). Its tests and performance measurements are unchanged.

Everything is drawn with jitterbug's friendly API ([include/jitterbug.h](../../include/jitterbug.h)) plus the console-level API for the sky. Motion uses only integers and the library's own maths (`jb_sinf`, `jb_cosf`), so frames hash identically across every tested native and WebAssembly build ([expected.txt](expected.txt)).

## Building and running

### Native (SDL3 window and headless)

From the repository root (SDL3 is included in `nix develop`):

```sh
nix develop -c cmake -S . -B build -G Ninja -DJB_EXAMPLES=ON
nix develop -c cmake --build build
build/examples/demo/demo
build/examples/demo/demo-headless --start 1350 --frames 1 --png 0 frame.png
```

`demo` is built whenever CMake finds SDL3. Options:
- `demo [--threads T] [--frames N]` (`--threads 0`, the default, uses one thread per CPU; `--frames N` quits after `N` frames).
- `demo-headless`: runs without a window, hashes RGBA frames (64-bit FNV-1a), writes PNGs (`--png T PATH`), checks `expected.txt` (`--expect`), and supports `--start`, `--frames`, `--step`, `--scale` (1–8), `--precise`, `--perspective`, `--dither`, `--widescreen`, `--float`, `--clut-cache`, `--fog`, `--panel`, `--script`, `--threads`, `--depth 0|1` (default `0`, applied to every run like `--threads`: enables `jb_set_depth_export` and checks for returned depth on every frame without hashing it — `jb_frame_depth` synchronously, `JB_SUBMIT_DEPTH` and `f.depth` with `--inflight 1` — leaving RGBA hashes unchanged), `--inflight 0|1` (default `0`, applied to every run like `--threads`: submits each draw with `jb_frame_submit` and collects it with `jb_frame_get` on the following draw or during the final drain, two in flight, producing identical hashes; refused when `--gaps`, `--pier` or `--fade` is enabled), `--gaps`, `--fade`, `--pier` and `--record`. See the top comment in `main_headless.c` for full option ranges.

### Browser (WebAssembly)

With Nix:

```sh
nix build .#demo-web -o demo-web     # index.html, demo.{js,wasm}, demo-threads.{js,wasm}, coi-serviceworker.{js,LICENSE}
python3 -m http.server -d demo-web 8000
# open http://localhost:8000/
```

Or by hand with Emscripten (single-threaded; configure a second build with `-DJB_WASM_THREADS=ON` and copy `demo-threads.js` and `demo-threads.wasm` beside it to include threads):

```sh
nix develop -c emcmake cmake -S . -B build-web -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DJB_EXAMPLES=ON -DJB_TESTS=OFF -DJB_VULKAN=OFF
nix develop -c cmake --build build-web
python3 -m http.server -d build-web/examples/demo 8000
```

Serve over HTTP (browsers refuse to fetch `.wasm` from `file://`). All scene assets are compiled into the module, so the page fetches only its own files and includes touch-friendly buttons for every key.

- **Modules, threads and fallback:** `packages.demo-web` and the published `/archipelago/` page ship both SIMD modules (`demo.js`/`.wasm` single-threaded and `demo-threads.js`/`.wasm` threaded) plus `coi-serviceworker.js` and its MIT licence (`coi-serviceworker.LICENSE`). The page loads `demo-threads.js` only when `crossOriginIsolated` is true, and falls back to `demo.js` if the threaded script or `.wasm` fails to load, its factory rejects, or it does not start within 15 seconds (if even the fallback fails, it displays `could not start: …`). Beneath the status line, the page displays `threads: N` (the thread count actually started) or `single-threaded`. The default thread count is `navigator.hardwareConcurrency` capped at 8; `?threads=N` (`1`–`8`) overrides it, and the `Threads` button cycles through `1`, `2`, `4` and `8` up to the pool size (hidden when only 1 thread is available). Threaded frames are copied into a cached `ImageData` because `ImageData` rejects shared-memory views. Pixels and frame hashes are identical at every thread count.
- **Cross-origin isolation on static hosts and self-hosting:** on static hosts that cannot send COOP/COEP headers (such as GitHub Pages), `coi-serviceworker.js` (`third_party/coi-serviceworker`, version 0.1.7, MIT, configured with COEP `require-corp`) registers on the first single-threaded visit and reloads the page once after activating so the reload runs isolated and threaded. A `sessionStorage` guard ensures it reloads at most once per tab session until a load is isolated (and never reloads without `sessionStorage`). The page stays single-threaded on non-secure origins, in browsers or modes without service workers (some private windows and Safari setups) and on failed registration. When self-hosting with a server you control, send `Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: require-corp` on the page and its files: the page is then isolated on the first load and `coi-serviceworker.js` does nothing.
- **Browser requirements:** the threaded SIMD module requires cross-origin isolation, WebAssembly threads and fixed-width SIMD (roughly Chrome/Edge 92+, Firefox 89+ and Safari 16.4+); the single-threaded SIMD fallback requires Chrome 91+, Firefox 89+ or Safari 16.4+ (pass `-DJB_WASM_SIMD=OFF` when building by hand for older engines). Only headless Chromium has been verified; service-worker isolation in Firefox and Safari and Emscripten's 2 GB maximum shared memory on mobile browsers are unverified (a mobile allocation failure falls back to single-threaded if the factory rejects or after the 15-second deadline).

Check mode runs headless-equivalent scripts in the browser via query parameters: `?frames=240` with optional `&step=`, `&scale=`, `&precise=`, `&perspective=`, `&dither=`, `&widescreen=`, `&float=`, `&clutcache=`, `&fog=`, `&script=` and `&threads=`.

## Keys, buttons and switches

The SDL3 window, the web page buttons and scripted headless runs share the same key table (`dm_key` in `scene.h`):

| Key | Page button | Switch | What changes |
|---|---|---|---|
| `1` `2` `3` `4` | `1x` `2x` `3x` `4x` | Internal scale | Output resolution (`demo-headless --scale` goes up to 8x); 1x VRAM is still maintained alongside it |
| `V` | `Precise vertices` | Sub-pixel vertices | Above 1x, polygons stop snapping to the 1x pixel grid, removing vertex jitter on hills, trees, stones and the pier. No effect at 1x |
| `T` | `Perspective-correct` | Texture mapping | Removes affine texture wobble so the pier's planks, sea ripples and terrain textures stop bending across polygon diagonals. Works at 1x too |
| `D` | `Dithering` | 4 x 4 dithering | Toggles the console's 4 x 4 dither pattern on shaded pixels (sky gradient and lit terrain band when off). No effect above 1x, where the scaled pass does not dither |
| `C` | `CLUT cache` | Palette cache | Shows the console's CLUT cache on the sky's cloud rings (see [The CLUT cache](#the-clut-cache)) |
| `W` | `Widescreen` | 16:9 display | Switches between 320 x 240 (4:3) and 427 x 240 (16:9), widening the camera's field of view |
| `G` | `Float geometry` | Geometry path | Switches between the console's fixed-point GTE arithmetic (default) and deterministic float geometry |
| `F` | `Fog` | Depth cue / haze | Toggles GTE depth cueing and palette fading towards dusk rose; without it, distant terrain ends sharply at the far plane |
| `S` | `Subdivision` | Polygon subdivision | Cuts mesh-face edges measured longer than 32 1x pixels into smaller pieces (`jb_set_subdivision`, within its 4-halving depth cap and 32-unit GTE span limit), as games did against affine wobble: the pier's planks and the near ground wobble far less with perspective-correct textures off, for about 5% more primitives. The panel shows `S:subdivide` while it is on |
| `H` | `Panel` | On-screen panel | Toggles the corner status panel showing active switches |
| `P`, `Space` | `Pause` | Pause | Freezes the frame counter |
| `N`, `Right` | `Step` | Step | Advances one frame while paused |
| — | `Threads` | Worker threads (web) | Cycles `1`, `2`, `4`, `8` up to the Worker pool size (shown only when running the threaded module with more than 1 thread available) |
| `Esc`, `Q` | — | Quit | Closes the SDL3 window |

### Where to look

The flight loop is `2768` frames (~46 seconds at 60 fps) over a `2048`-unit repeating path, with two `640`-frame (~11-second) slow passages where the camera slows to roughly one-sixth speed, descends and turns towards a landmark:

| Frames | Approx. time | Landmark | Switches to try |
|---|---|---|---|
| `603`–`1243` (nearest at `923`) | `10`–`21 s` | The wooden pier, viewed from above and beside | `T`: planks zig-zag along each quad's diagonal when off (at 1x too); `S`: subdivision straightens them nearly as well, still affine; `V` at 2x+: deck edges and posts step from pixel to pixel |
| `1675`–`2315` (nearest at `1995`) | `28`–`39 s` | The ring of standing stones | `V` at 2x+: stone edges snap and crawl; `T`: rock textures shift |

## What the scene shows

| Element | Console feature demonstrated | API used |
|---|---|---|
| Terrain | Repeating integer value-noise heightmap, 256 chunks of 8 x 8 cells (two triangles per cell); 4-bit `sand`, `grass` and `rock` textures with 16 haze-fade palettes each; GTE lighting (warm sun, cool sky, violet ambient) and mottled vertex colours; all visible chunks drawn with one shared model matrix so chunk seams stay closed | `jb_draw_mesh_ex`, `jb_set_light`, `jb_set_ambient` |
| Sea | Repeating 4-bit ripple texture with 15 phase-shifted palettes cycled every 4 frames via `jb_palette_write`; 4 x 4 grid of quads per chunk animated by three travelling waves (13 units trough to crest) with Gouraud wave-slope lighting; half-blended (`B/2 + F/2`) over the shaded seabed | `jb_palette_write`, repeat texture, `JB_BLEND_HALF` |
| Sun glitter | Flickering glints along the sun reflection path via integer spatial/frame hashing, fogged to black | `jb_draw_billboard`, `JB_BLEND_ADD` |
| Sky & clouds | Dithered Gouraud gradient and five azimuth-elevation rings of 4-bit drifting clouds drawn directly at the console level beneath the scene | `jb_prim_poly`, `jb_vram_load` |
| Sun, lamp, fireflies | 4-bit semi-transparent glow sprite added (`B + F`) | `jb_draw_billboard`, `JB_BLEND_ADD` |
| Lighthouse beams | Two rotating, double-sided, unlit Gouraud quads added (`B + F`) | `jb_draw_mesh_ex`, `JB_BLEND_ADD` |
| Pier | Two large 64 x 288 deck quads (unsubdivided in the mesh, to showcase affine wobble, which `S` subdivides at draw time) with 4-bit `planks` texture over two rows of depth-biased posts | `jb_draw_mesh_ex`, `jb_set_subdivision` |
| Lighthouse | Tapering 8-sided tower with 15-bit direct-colour texture and unlit lamp room | `jb_draw_mesh_ex` |
| Trees & stones | Flat-lit untextured conifer meshes; tapered rock-textured standing stones | `jb_draw_mesh_ex` |
| Haze | GTE depth cue (1200–3800 units) combined with 16-level per-texture palette fading towards dusk rose | `jb_set_fog`, per-level CLUTs |
| Panel | Subtractive darkened box (`B - F`) with bitmap text | `jb_draw_rect`, `jb_draw_text` |

**Draw order:** because the camera stays above the sea plane, the sun, seabed and sea are biased into the farthest ordering-table bucket (in that call order, farthest chunk first), and land, structures and glows sort by depth in front of them.

### The CLUT cache

The five cloud rings share a single 16-entry palette row. Before each ring, the demo overwrites that row via `jb_vram_load` without flushing the CLUT cache (`GP0(01h)`). With the cache on (console default), the first ring (horizon) loads the cache and every higher ring reuses its sunset-gold palette; with the cache off (`C`), each ring reads its updated row so the clouds grade smoothly from gold to violet. The sea's palette animation uses `jb_palette_write`, which flushes the cache, so the sea animates regardless of the `C` switch.

### Haze and palette fading

Because the GPU modulates texels by vertex colour over 128, depth-cueing a textured face directly towards the sky haze tints bright and dark textures unevenly and leaves texel noise visible. Each terrain and sea texture therefore uses a tailored fog colour (scaled by its mean texel) plus 16 precomputed CLUTs blending its texels smoothly towards the haze colour; each chunk picks its fade level by distance.

## How the assets are made

Every texture and fixed mesh is converted from original procedural sources by `jb-tex` and `jb-mesh` (see [docs/tools.md](../../docs/tools.md) and [docs/formats.md](../../docs/formats.md)) and embedded into the binary at build time (`assets/embed.cmake` -> `demo_files.c`, loaded by `assets.c` via `jb_texture_load_mem`, `jb_texture_parse` and `jb_mesh_load_mem`). The terrain mesh is generated at run time in `terrain.c`.

1. **Generator (`assets/make-sources.c` -> `demo-make-sources`):** generates all source PNGs and OBJ/MTL files in `assets/sources/` using integer noise and `jb_sinf`/`jb_cosf`.
2. **Converters (`assets/conversions.txt`):** lists the exact `jb-tex` and `jb-mesh` commands that turn `assets/sources/` into the `.jbt` and `.jbm` files in `assets/`.

| Asset | Source | Format & notes |
|---|---|---|
| `sand.jbt`, `grass.jbt`, `rock.jbt` | `sand.png`, `grass.png`, `rock.png` | 4-bit 64 x 64 (<= 16 exact colours) |
| `water.jbt` | `water00.png`..`water14.png` | 4-bit 64 x 64 `--repeat`, 15 phase-shifted palettes (`jb-tex --frame`) |
| `cloud.jbt` | `cloud.png` | 4-bit 256 x 64 (entry 0 transparent, 15 densities; thin cloud alpha 64 -> semi-transparent) |
| `glow.jbt` | `glow.png` | 4-bit 32 x 32 (entry 0 transparent, 15 semi-transparent greys) |
| `tower.jbt` | `tower.png` | 15-bit 32 x 64 direct colour |
| `planks.jbt` | `planks.png` | 4-bit 64 x 256 pier deck planks |
| `tree.jbm` | `tree.obj` | Flat-lit cones and trunk with vertex colours |
| `stone.jbm` | `stone.obj` | Tapered block bound to `rock.jbt` |
| `lighthouse.jbm` | `lighthouse.obj` | Tower bound to `tower.jbt`, gallery, `--unlit lamp`, roof |
| `beam.jbm` | `beam.obj` | Crossed quads, `--blend beam=add --unlit beam --double-sided beam` |
| `pier.jbm` | `pier.obj` | Deck (two 64 x 288 quads bound to `planks.jbt`) and posts |

To regenerate sources, converted assets and hashes after a deliberate art or converter change:

```sh
nix develop -c cmake --build build --target demo_assets_regen
nix develop -c cmake --build build --target demo_record
```

## Tests and stored hashes

- `demo` (1 thread) and `demo_4t` (4 threads) check all 13 runs in [expected.txt](expected.txt) (`base`, `tour`, per-switch 24-tick runs against `short`/`scale2`, `all3`, and `subdiv`, which presses `S` in its script). Same-length runs must produce distinct hashes, and `--expect` checks GPUSTAT dithering, frame size and a CLUT-cache probe after each run.
- `demo_depth`: runs all 13 runs in [expected.txt](expected.txt) with `--depth 1` (on 4 threads when `JB_THREADS=ON`, 1 thread otherwise), reading `jb_frame_depth` every tick and checking that depth export changes no frame hash.
- `demo_inflight` and `demo_inflight_vk`: run all 13 runs in [expected.txt](expected.txt) with `--inflight 1 --depth 1` (`demo_inflight` on 4 threads when `JB_THREADS=ON`, 1 thread otherwise; `demo_inflight_vk` forced onto Vulkan on 1 thread), collecting each frame and its depths on the following draw or during the final drain through `jb_frame_submit` / `jb_frame_get` and verifying identical hashes.
- `demo_web_module` and `demo_web_module_4t` (`web/test-module.cjs`, wasm builds; `_4t` when `JB_WASM_THREADS=ON`): run all 13 runs through `web/index.html`'s own JavaScript parser, tick loop and FNV-1a hasher under Node (1 thread, and 4 threads in the threaded build).
- `demo_assets` and `demo_sources`: verify that `assets/*.{jbt,jbm}` match `conversions.txt` and `assets/sources/*` match `demo-make-sources` byte for byte.
- `demo_gaps_*`: draws sampled ticks without the sky over two clear colours (and the sea opaque alone) to catch any crack, culled ridge face, missing chunk or beach slit: 44 samples at stride 64 across the loop at 1x and 2x (4:3 and widescreen, GTE and float), plus with precise vertices on in 4:3 only (GTE and float), 22 samples at stride 64 at 2x and 4 samples at stride 64 at 4x.
- `demo_gaps_1x_subdivide`, `demo_gaps_2x_precise_float_subdivide`, `demo_pier_subdivide`: the gap check (44 samples at 1x; 22 at 2x with precise vertices and float geometry) and the pier check with subdivision on, so that faces cut into pieces still close every chunk seam, ridge and coast, and the deck's pieces stay behind no post.
- `demo_fade_1x`, `demo_fade_2x`: samples 44 ticks at stride 64 at 1x and 2x, checking that crossing a terrain fade level changes no channel by more than 17 of 255 (two 5-bit steps).
- `demo_pier`: samples 40 ticks at stride 16 across the pier slow passage (starting at frame 603, at 2x), checking that no post draws in front of the deck.
- `demo_headless_cli` (`test-headless.cmake`): checks `--record`, pause/step scripts and status-2 CLI refusals.
- `web/check-browser.mjs`: headless Chromium check run in `nix flake check` as `checks.<system>.browser-demo` (`x86_64-linux` and `aarch64-linux`; not run by hosted CI), covering all runs, frame advancement, keys, buttons (including `Threads`), phone layout, pause and step in both threaded mode (COOP/COEP headers) and single-threaded mode (non-secure origin), plus service-worker isolation (one reload), refused service worker, missing `demo-threads.wasm` fallback, missing Worker script (15-second deadline fallback), and a headerless service worker (one reload, no loop). Any non-empty `JB_CHECK_FPS` value (for example `JB_CHECK_FPS=1`) when running it by hand adds a check expecting 30–70 frames of advance between two samples about a second apart (see the script's header comment for the command).

## Frame time

Measured on 0.1.0 with `demo-headless` (CMake Release, Clang; wasm without SIMD) over the full loop on an AMD Ryzen 7 7700X (shared machine, observations under background load; see [docs/performance.md](../../docs/performance.md) for dedicated benchmark measurements):

| Scale | 1 thread | 16 threads | wasm32 (Node, 1 thread) |
|---|---|---|---|
| 1x (320 x 240) | 4.7 ms | 4.4 ms | 6.4 ms |
| 2x (640 x 480) | 8.7 ms | 6.0 ms | 11.4 ms |
| 4x (1280 x 960) | 18.7 ms | 10.0 ms | 23.9 ms |

In 0.5.3 with WebAssembly threads (`JB_WASM_THREADS=ON`, SIMD on) on the same Ryzen 7 7700X (8 cores / 16 threads, Node 24.22.2, shared machine at load 6–12, calling `dm_web_draw` as the web page does; pairs are two interleaved runs), mean ms/frame:

| Scale | Single-threaded module | Threaded 1 | 2 | 4 | 8 |
|---|---:|---:|---:|---:|---:|
| 1x | 6.70 | — | 6.80 | 6.53 | 6.67 |
| 2x | 11.16 | — | 9.70 | 8.69 | 7.83 |
| 3x | 15.08 / 15.23 (0.5.2: 15.04) | 15.27 / 15.08 | 12.02 / 11.79 | 10.48 / 10.45 | 8.89 / 8.91 |
| 4x | 20.16 | 20.20 / 20.26 | — | — | 10.31 / 10.28 |

At 3x in headless Chromium 157 (two rounds, ms/frame): single-threaded `14.83` / `14.88`, threaded 1 thread `14.85` / `14.78`, 2 threads `11.39` / `11.58`, 4 threads `10.08` / `10.11`, 8 threads `8.64` / `8.61`. The threaded module adds no overhead at 1 thread, and 12–16 threads stop improving (`8.79`–`9.31` ms at 3x under Node), which is why the page caps threads at 8. In 0.5.3, scaling was bounded by ~6 ms/frame of single-threaded geometry and submission (about 8 ms serial and 7 ms parallel at 3x, matching native scaling; the terrain submits roughly 10,400 triangles per frame across ~80 visible chunks, most back-face culled). Since 0.8.2, mesh draws of 16 faces or more and eligible `jb_frame` widening runs share work across worker threads (WebAssembly has not yet been re-measured for 0.8.2). See [docs/performance.md](../../docs/performance.md#webassembly-threads-053) for the 0.5.3 WebAssembly tables, [docs/performance.md](../../docs/performance.md#mesh-geometry-and-frame-widening-on-worker-threads-082) for the 0.8.2 native software and Vulkan demo measurements, and [docs/performance.md](../../docs/performance.md#frames-in-flight-090) for the 0.9.0 frames-in-flight measurements.
