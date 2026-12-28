# Frequently asked questions

Short answers to common questions about jitterbug, with links to the full documentation.

## What is jitterbug?

jitterbug is a standalone C library that renders 3D and 2D graphics using the original PlayStation GPU's integer rasterisation rules, 1024x512 16-bit VRAM and fixed-point GTE geometry, designed for new games, prototypes and homebrew. It provides both a friendly 3D/2D API and a console-level GP0/GP1/GTE API in one C99 header ([include/jitterbug.h](include/jitterbug.h)), and returns an RGBA8 frame buffer. You can watch the live WebAssembly showcase reel (**Afterglow**) at [https://jardarton.github.io/jitterbug/](https://jardarton.github.io/jitterbug/) (and the sunset archipelago demo at [https://jardarton.github.io/jitterbug/archipelago/](https://jardarton.github.io/jitterbug/archipelago/)).

## Is it a game engine?

No. jitterbug is a renderer only: it has no windowing, input, audio, physics, networking or scene graph. You bring your own game loop and upload the RGBA8 buffer returned by `jb_frame` wherever you want to display it. See [docs/design.md](docs/design.md).

## Why a renderer library rather than a shader?

Post-processing filters and vertex-snapping shaders imitate individual quirks on top of a modern floating-point GPU pipeline, whereas jitterbug implements the console's actual rules: fill convention, 12-bit integer attribute gradients, affine texturing, 15-bit colour with 4x4 dithering, 4- and 8-bit palette textures with a hardware CLUT cache, the four semi-transparency blend modes, mask bits, back-to-front depth sorting and shared 1024x512 VRAM. That makes features such as palette animation, render-to-texture and console-level GP0/GP1 streams behave the same way they do on the hardware, and produces identical pixels across platforms. See [docs/design.md](docs/design.md) and [docs/determinism.md](docs/determinism.md).

## How exact is it to a real PlayStation?

At 1x with non-console enhancements off, jitterbug reproduces the real-console results published by [ps1-tests](https://github.com/JaCzekanski/ps1-tests) for 13 named GPU programs — 11 VRAM dumps compared pixel for pixel on the 15 colour bits they carry (excluding 64 uninitialised-colour pixels in `lines`) plus 2 console logs (`mask-bit` and `gp0-e1`) — and all 1150 distinct GTE cases (`gte_test_all`). That is strong evidence rather than proof of full hardware equivalence: jitterbug's own freestanding hardware probe (which checks all 16 VRAM bits, including the mask bit) has not yet been run on a physical console, and above 1x there is no hardware to compare against, so scaled output (2x–8x) is faithful to the console's rules rather than exact. See [docs/conformance.md](docs/conformance.md) and [docs/probe.md](docs/probe.md).

## What are the runtime switches?

You can toggle eleven rendering options on a live context without recreating it: internal resolution (`1x`–`8x`), precise sub-pixel vertices (above 1x), perspective-correct texturing, 4x4 dithering (at 1x), the hardware CLUT cache, exact 1x rendering above 1x (`jb_set_exact_1x`, on by default), 16:9 widescreen (when reserved at context creation), fixed-point GTE vs deterministic float geometry, coverage alpha in `jb_frame` (`jb_set_frame_alpha`), automatic polygon subdivision for friendly mesh draws (`jb_set_subdivision`), and export-only per-pixel depth (`jb_set_depth_export`). All non-console enhancements start off so a fresh context matches the console's look (with the CLUT cache on and dithering off, as after a hardware reset). You can also enable debug draw IDs (`jb_set_debug_ids`) between frames without changing any rendered pixel. Above 1x, turning exact 1x rendering off lets the renderer average scaled pixels on demand. This can change VRAM read-back, indexed textures, palettes and 24-bit display. In 0.100, 15-bit drawing colour, shared 1024x512 VRAM and depth sorting have no switches. See [docs/api.md](docs/api.md).

## How do I reduce affine texture wobble? (Subdivision vs perspective-correct texturing)

PlayStation hardware interpolates textures affinely in screen space, so large faces viewed at a steep angle bend across polygon diagonals. jitterbug gives you two independent switches for this:

- **Automatic polygon subdivision (`jb_set_subdivision` / `jb_mesh_draw.subdivision`):** splits large friendly-level mesh faces into smaller triangles and quads in 3D before projection — edges measured longer than a threshold of `8..1023` 1x pixels (projected length when both ends lie at or beyond the near plane, or a view-space estimate when an end is nearer) are cut, within the limits of 4 halvings (16 pieces) per edge, 256 pieces per face and, on the GTE path, a minimum 32-unit input span, so an edge can still remain longer than the threshold. This is the way PS1 games tamed wobble while keeping affine texturing. Use it when you want the classic PlayStation look — at 1x with affine texturing, exact GTE pieces draw identically to console code drawing those pieces through the GTE (above 1x with `precise_vertices`, coverage can differ and the console's GTE precise-table collisions can change positions or depths), lighting and fog are evaluated at the new vertices, and above 1x it also changes the 1x VRAM — without severe warping on floors, walls or decks, at the cost of extra recorded primitives and CPU geometry work.
- **Perspective-correct texturing (`jb_set_perspective_correct`):** switches the rasteriser itself to exact integer perspective-correct texturing (for both friendly 3D faces and matched console-level triangles; above 1x the separate exact 1x pass stays affine by default). Use it when you want distortion-free textures without splitting geometry or spending extra primitive records.

The two switches combine: you can enable both together, though with `perspective_correct` on textures are already perspective-correct without subdivision. Turning both on can change texels, shading and coverage — new vertices' `u, v` round to whole texels, a cut quad can interpolate differently from the GPU's single diagonal (any new centre, created on a four-edge split, averages its four corners: in the header's quad example, corner `u` values of `0, 0, 128, 0` give `0` along the diagonal but `32` at the centre), rounding of new vertices can also move the face's outline, per-vertex lighting and fog are refined across large faces, above 1x with exact 1x on, subdivision still changes the 1x VRAM while `perspective_correct` changes only the scaled output, and it still costs extra records. See [docs/api.md](docs/api.md), [docs/design.md](docs/design.md#automatic-polygon-subdivision) and [docs/performance.md](docs/performance.md#automatic-polygon-subdivision).

## Why do my billboards blink or disappear behind the ground?

Because jitterbug depth-sorts back to front without a Z-buffer, just as the console does: a mesh face is sorted by the average depth of its corners, whereas a billboard defaults to the single depth of its centre. A billboard standing in the far half of a large ground face (such as grass tufts on 40-unit terrain quads) has a centre farther than the face's average, so it sorts behind the ground face and is painted over; near a tie, whole-unit depth rounding and bucket quantisation flip the order from frame to frame as the camera moves, making it blink.

You have two ways to fix this:

- **Use `jb_billboard.sort_point` (0.7+):** draw the ground before the billboards and pass a world-space point for ordering only (clamped to the near/far planes before `depth_bias` is added; drawing, culling, sizing, fog and exported depth still use the billboard's centre; use `NULL` for exact centre sorting since `&position` can round differently). Using the facing-weighted heuristic, pass the ground face's nearest corner (by view depth) where the face faces the eye, blended back towards the billboard's centre as the face turns edge-on or away (`k = smoothstep(0.04, 0.14, dot(n, normalize(eye - base)))`, `sort_point = centre + k * (corner - centre)`) so tufts behind a crest or bank do not draw their buried bases over it. Near ties between corners in float view depth can pick a corner one rounding farther in the renderer's own rounded depths (`SZ` or `float`), which a small negative `depth_bias` covers.
- **Or apply `depth_bias` (0.1+):** pull the billboard forward by roughly the ground face's depth extent, only where the ground face faces the camera (note that on `JB_GEOMETRY_GTE`, `depth_bias` is added to `OTZ` on its scale rounded to the nearest, halves away from zero, so a bias under half an `OTZ` step does nothing, and one that moves `OTZ` need not change the bucket).

To see which draw actually won a pixel and why — its ID, label, bucket, `OTZ`, bias, face index and flags — turn on `jb_set_debug_ids(jb, 1)` between frames and inspect `jb_frame_ids` and `jb_debug_record`. See [docs/api.md](docs/api.md#depth-ordering-and-billboards), [docs/api.md](docs/api.md#debug-draw-ids) and [examples/sort-debug](examples/sort-debug/README.md).

## Can I use it with SDL, raylib, Godot or a browser canvas?

Yes. `jb_frame` hands back a pointer to tightly packed `R, G, B, A` bytes (`A = 255` by default, or `0`/`255` coverage from VRAM bit 15 via `jb_set_frame_alpha`) with no windowing or graphics-API dependency, so you can upload it straight into an SDL3 streaming texture, a raylib texture, a Godot `ImageTexture`, a browser canvas `ImageData`, or any other surface. [examples/afterglow](examples/afterglow/README.md) includes a WebAssembly canvas player, [examples/demo](examples/demo/README.md) and [examples/first-light](examples/first-light/README.md) include SDL3 and WebAssembly canvas front-ends, and [examples/raylib-settings](examples/raylib-settings/README.md) embeds `first-light` in raylib 6 with a live raygui settings menu and depth-tested 3D compositing. See [docs/getting-started.md](docs/getting-started.md).

## Can I composite jitterbug with a host 3D renderer?

Yes. For 2D cutouts, `jb_set_frame_alpha(jb, JB_FRAME_ALPHA_MASK)` puts `0`/`255` coverage in `jb_frame`'s `A` channel. For 3D depth-tested compositing, `jb_set_depth_export(jb, 1)` and `jb_frame_depth` export a perspective-correct linear view-space depth for every pixel of the frame (world units for friendly 3D draws, GTE `SZ` units for matched console polygons, `0.0f` for HUD overlays and depthless primitives so they stay in front, and `+INFINITY` for clears, fills, transfers and the background layer), and `jb_frame_projection` gives you jitterbug's matching view and clip matrices (`proj` for OpenGL NDC `-1..1`, `proj_zo` for `0..1`) with the exact projection distance, effective near plane and half-pixel centre shift (call it under the same camera, geometry path and frame settings as the captured depth and check its returned `jb_result` directly: because `jb` is `const`, errors do not latch into `jb_check`, and `JB_OK` is not a device-health check). A host renderer uploads those floats alongside the RGBA texture and converts them through the active matrix's `m[10]` and `m[14]` in a fragment shader. Depth export is export-only — jitterbug still sorts its own polygons back to front without a Z-buffer, draws the exact same pixels, and allocates nothing when the switch is off. See [docs/api.md](docs/api.md#depth-export) and [examples/raylib-settings](examples/raylib-settings/README.md) for a worked raylib compositing example.

## How can I or a coding agent check what jitterbug drew without a window?

jitterbug renders headlessly and provides four built-in tools for automated checks and coding agents (which can read PNGs and structured text but cannot watch a window):

- **Frame statistics (`jb_frame_stats`):** always on, allocation-free and pixel-neutral. After `jb_end_frame`, inspect draw counts, new refusals (with the first refusal's function and detail), why items recorded nothing (`culled_back`, `culled_near`, `culled_far`, `culled_outside`, `empty`, `dropped_full`), record counts per layer and the ordering-table bucket range ([docs/api.md](docs/api.md#frame-statistics)).
- **Built-in PNG output (`jb_frame_save_png`, `jb_png_write`):** writes deterministic PNGs using jitterbug's own dependency-free encoder ([docs/api.md](docs/api.md#saving-frames-as-png)).
- **Debug draw IDs (`jb_set_debug_ids`, `jb_frame_ids`, `jb_debug_record`):** identifies which friendly draw made the last non-blended write to each pixel, along with its bucket, `OTZ`, label and flags ([docs/api.md](docs/api.md#debug-draw-ids)).
- **Asset viewer (`jb-view`):** renders a `.jbm` mesh or `.jbt` texture headlessly to a PNG (`jb-view png`, with optional `--ids` false-colour maps, `--buckets` first-bucket maps and face probes), a multi-switch comparison grid (`jb-view sheet`), or a text/`--json` diagnostic report (`jb-view inspect`, with `--at X,Y` pixel probes and `--fail-on-undrawn`), plus `--strict` on all three verbs and scriptable exit statuses `0`–`5`. When built with raylib 6 and raygui 5, `jb-view show` also opens an interactive window whose `Ctrl+S` save prints exact `png` and `inspect` commands and JSON state for an agent or CI script to replay ([docs/tools.md](docs/tools.md#jb-view)).

## Does it run on a real PlayStation?

No. jitterbug runs on modern CPUs, Vulkan 1.2 GPUs and in WebAssembly; it does not compile to or target PlayStation hardware. A separate backend implementing the low-level calls on real PlayStation hardware via PSn00bSDK is only a future idea in [todo.md](todo.md).

## Is there a Vulkan or GPU backend?

Yes, since 0.3. The optional Vulkan compute backend lives in a separate library, `jitterbug_vk` ([include/jitterbug_vk.h](include/jitterbug_vk.h)), and draws the exact same pixels, exported depths and debug draw IDs as the software backend at 1x–8x with every option. Parity is verified on Mesa lavapipe, AMD Linux (`radv`), macOS Apple silicon (Apple M4 via MoltenVK), and Windows 10 NVIDIA GTX 1050 Ti and Intel UHD Graphics 630 (see [docs/determinism.md](docs/determinism.md) for exact versions and scope). It opens the Vulkan loader at run time (or `libMoltenVK.dylib` directly on macOS when no loader is installed, and builds as a stub under Emscripten) so programs linking it still start where Vulkan is absent (and can fall back to software with `jb_config.backend_fallback = 1`). Programs can also enumerate and select a GPU through `jb_vulkan_devices` and `jb_config.backend_device`. Since 0.9, opt-in frames in flight (`jb_frame_submit` / `jb_frame_get`) overlap host frame building with GPU drawing and read-back; 16x scaling and a zero-copy `VkImage` hand-off are planned. See [docs/getting-started.md](docs/getting-started.md), [docs/api.md](docs/api.md#frames-in-flight), [docs/performance.md](docs/performance.md) and [todo.md](todo.md).

## Why is Vulkan slower than software (and how do I speed it up)?

With synchronous `jb_frame`, the CPU waits for the GPU to draw and read back each frame, and the GPU then sits idle while the CPU builds the next frame. Use opt-in frames in flight (`jb_frame_submit` / `jb_frame_get`, [docs/api.md](docs/api.md#frames-in-flight)) to keep two frames in flight and overlap CPU building with GPU drawing and read-back — on an integrated AMD Radeon 610M (`radv`), frames in flight sped up `examples/demo` by +69% to +105% across 1x–3x and +38% to +60% at 8x, beating single-threaded software across every measured workload and scale and narrowing the 8-thread gap on this 2-CU iGPU ([docs/performance.md](docs/performance.md#frames-in-flight-090)). On the software backend, `jb_frame_submit` captures synchronously with no speed-up (within ±2% of `jb_frame`). A zero-copy `VkImage` hand-off for Vulkan host renderers is planned ([todo.md](todo.md)).

## Which platforms are supported?

Supported platforms and verification history:

- **Linux (`x86_64-linux` and `aarch64-linux`):** native x86-64, cross-compiled arm64 under QEMU, and native arm64 in an Apple silicon NixOS virtual machine.
- **macOS arm64 (`aarch64-darwin`, Apple silicon):** software renderer and Vulkan compute backend via MoltenVK, verified natively on an Apple M4 (Apple Clang 21 / Xcode 27.3 and the Nix flake's `aarch64-darwin` checks and opt-in GPU packages). Intel Macs (`x86_64-darwin`) are not built or tested.
- **WebAssembly (Emscripten):** single-threaded by default and threaded with `JB_WASM_THREADS=ON`, with the published WebAssembly pages (Afterglow and `/archipelago/`) running multi-threaded where cross-origin isolated and falling back to single-threaded elsewhere.
- **Windows x86-64:** MinGW-w64 UCRT with software tests under Wine and native Windows 10 Vulkan runs on NVIDIA GTX 1050 Ti and Intel UHD Graphics 630, plus native MSVC 19.44 on Windows 10 (at 0.3.1), both using native Win32 threads.

See [docs/determinism.md](docs/determinism.md), [docs/testing.md](docs/testing.md) and [todo.md](todo.md).

## What are the dependencies?

`libjitterbug` itself has no third-party runtime dependencies: only the C standard library, `-lm` (on non-Apple Unix; macOS keeps math in `libSystem`) and the platform's threads — native Win32 primitives (`CreateThread`, `SRWLOCK`, `CONDITION_VARIABLE`) on Windows, or POSIX pthreads with C11 atomics elsewhere (including Emscripten Web Workers with `-DJB_WASM_THREADS=ON`, or no thread library at all with `-DJB_THREADS=OFF`, which is the default under Emscripten). The optional Vulkan backend (`libjitterbug_vk`) requires Vulkan headers and `glslang` at build time and opens the platform's Vulkan loader (or `libMoltenVK.dylib` directly on macOS when no loader is installed) at run time without linking `libvulkan`. Vendored files under `third_party/` (`stb`, `cgltf`, `coi-serviceworker`) are used only by the CLI converters, tests, headless examples and example web pages, not linked into the libraries; SDL3, raylib 6 and raygui 5 are optional and used only for the windowed examples and `jb-view show`'s window. See [docs/getting-started.md](docs/getting-started.md).

## Why C?

A strict C99 public header (`include/jitterbug.h`, also valid C++11) over a small C11 core keeps runtime dependencies at zero, makes memory layout and integer arithmetic explicit, compiles cleanly to WebAssembly, and embeds easily in C, C++ or via FFI from other languages. Idiomatic bindings for Rust, Zig and Odin are noted for once the API stabilises towards 1.0 ([todo.md](todo.md)).

## How fast is the software renderer?

On a desktop x86-64 CPU (AMD Ryzen 7 7700X), the synthetic `heavy` workload (~1,674 primitives/frame, options off) held above 60 fps in historical 0.1.0 native runs up to 4x on 1 thread (10.8 ms) and 8x on 4+ threads (11.2 ms on 4 threads), and in WebAssembly under Node at 3x measures 8.41 ms single-threaded (with SIMD) and 2.80 ms on 8 threads in 0.5.3 (a 3.00x speed-up; `examples/demo` at 3x drops from ~15.1 ms single-threaded to ~8.9 ms under Node and ~8.6 ms in headless Chromium on 8 threads). Actual frame times depend on resolution, overdraw and runtime options; see [docs/performance.md](docs/performance.md) for full tables and how to run `jb-bench` on your own machine.

## How do I load textures and 3D models?

You can supply `jb_texture_desc` and `jb_mesh` structs directly from code, or convert PNGs and Wavefront OBJ / glTF 2.0 models offline into jitterbug's binary `.jbt` and `.jbm` formats using the bundled deterministic converters `jb-tex` and `jb-mesh`, then load them with `jb_texture_load*` and `jb_mesh_load*`. See [docs/tools.md](docs/tools.md) and [docs/formats.md](docs/formats.md).

## Is the API or ABI stable?

Not yet. There is no API or ABI promise before 1.0: at 0.100, CMake package matching uses `SameMinorVersion` (`find_package(jitterbug 0.100)` matches `0.100.x` only) and both shared libraries (`libjitterbug` and `libjitterbug_vk`) use soversion `0.100`.

From 1.0.0, every 1.x release promises that:

- code that uses the headers as documented still compiles;
- a program built with an earlier 1.x runs unchanged with the new shared libraries, as long as `libjitterbug` and `libjitterbug_vk` come from the same release;
- struct layouts stay as they are, and nothing is removed before 2.0;
- version 1 `.jbt` and `.jbm` files can still be read;
- pixels change on purpose only in a minor release, and the changelog says so.

[docs/stability.md](docs/stability.md) is the full policy.

## Can I use jitterbug commercially?

Yes. jitterbug is licensed under the permissive Zlib licence ([LICENSE](LICENSE)), which allows commercial and non-commercial use, modification and redistribution with no copyleft obligations. Vendored dependencies under `third_party/` keep their own licences (and are not linked into `libjitterbug`).

## Can I use assets or code from existing PlayStation games?

No, and jitterbug contains none. Every example scene, texture, mesh, bitmap font and converter test asset in this repository is original (the conformance suite includes only MIT-licensed real-console test results from `ps1-tests`). You are solely responsible for holding the rights to any assets and code you use in your own projects.

## Is jitterbug affiliated with Sony?

No. "PlayStation" is a trademark of Sony Interactive Entertainment. jitterbug is an independent open-source project written clean-room from public hardware documentation ([psx-spx](https://psx-spx.consoledev.net/graphicsprocessingunitgpu/)).
