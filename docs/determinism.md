# Determinism

Given the same API calls, arguments and runtime options, jitterbug is designed to produce identical pixels and GTE registers on every supported platform and at every thread count. This page states the exact scope of that guarantee, how the implementation preserves it, which builds and tests verify it, and what remains unchecked.

## The guarantee

For identical calls, inputs and options (`scale`, `precise_vertices`, `perspective_correct`, `dither`, `clut_cache`, `widescreen`, `geometry`, `subdivision`, depth export, debug draw IDs), a context produces the same 1x VRAM (`GP0(C0h)`, `jb_gpuread`, `jb_vram_read`), the same scaled VRAM, the same `jb_frame` RGBA8 bytes, the same `jb_frame_depth` floats, the same `jb_frame_ids` draw IDs, and the same GTE registers, independent of:

- the number of rasterising threads (`jb_config.threads`, `jb_set_threads`), including changing thread counts mid-draw;
- how GP0 command words are split across `jb_gp0` calls;
- the compiler (`gcc`, `clang`), optimisation level (`-O0`, `-O3`) and instruction-set target (`x86-64` baseline vs `x86-64-v3`);
- the CPU architecture (`x86-64`, `aarch64`, `wasm32`).

"As far as tested" means: across the builds listed in [Where it is checked](#where-it-is-checked), using the compiler versions pinned by `flake.nix`, against one set of stored hashes checked into the repository.

## How the code keeps it

- **Integer-only software rasteriser and 1x console path:** the shared raster set-up and helpers (`src/raster/`), the software span loops (`src/soft/`), and Vulkan's 1x non-perspective drawing path use integer arithmetic exclusively. Since 0.2.0, `perspective_correct` set-up and evaluation on the software backend (`src/raster/setup.c`, `src/raster/setup.h`, `src/raster/persp.h`, `src/soft/raster.c`, `src/soft/raster_hires.c`: exact integer barycentric records expanded into 128-bit planes per triangle and one 64-bit division per attribute at each exact evaluation point) are integer-only too. With `precise_vertices`, `perspective_correct` and depth export all off, the console-level GTE (`src/geom/gte.c`) is integer-only as well.
- **Vulkan shader floating-point estimates:** on Vulkan, floating point is not confined to before rasterisation. Even with `precise_vertices` and `perspective_correct` both off, Vulkan's scaled pass (`src/vk/shaders/scaled.glsl`) uses `precise` FP32 quotient estimates corrected once by an exact 64-bit integer remainder (`src/vk/shaders/divide.glsl`'s `floor_div_est`) for triangle edges (`hedge`), line positions (`hline_nearest`) and line colours (`hline_colour`). In the opt-in perspective-correct shader (`src/vk/shaders/persp.glsl`), FP32 is used only in `persp_recip` (two `precise` FP32 divisions corrected via `floor_div_est`); `persp_quot` (32-bit integer multiplies and one correction) and `persp_step` (one 32-bit integer division per segment via `persp_step_rcp`) are integer-only. Every shader FP32 estimate is marked `precise` (SPIR-V `NoContraction`) and proved to return the exact integer result of the software reference within the documented input bounds under any rounding mode Vulkan permits (including denormal flushing, since all intermediate values are normal or zero).
- **Deterministic host floating point before rasterising:** on the host (and throughout the software backend), floating point is used only ahead of the rasteriser — in the GTE's unrounded projection recording (`src/geom/gte.c`, `double`, enabled whenever `precise_vertices`, `perspective_correct` or depth export is on), the friendly 3D maths (`src/geom/fmath.c`: `jb_sinf`, `jb_cosf`, `jb_tanf` and matrix helpers), both geometry modes' set-up, clipping and automatic polygon subdivision (`src/geom/pipeline.c`, including `double` for view-space coordinates, clipping, the float-path subdivision metric, the GTE path's near-plane depth conversion with `ceil`, and the out-of-frame subdivision shortcut on both paths), and billboard set-up (including `sort_point`, which uses the GTE integer sum for world-space mesh coordinates on the GTE path and `float`/`double` otherwise). All of these use only correctly rounded IEEE 754 `float`/`double` `+`, `-`, `*`, `/`, `sqrtf` and `sqrt` — never libm's platform-varying trigonometry.
- **Host compiler guards (`CMakeLists.txt`, `src/core/assumptions.c`):** every host target compiles with `-ffp-contract=off` (GCC/Clang) or `/fp:strict` (MSVC / `clang-cl`) so compilers cannot fuse multiply-adds differently. Under Emscripten, `JB_WASM_SIMD` (default `ON`, `-msimd128`) enables both the hand-written integer-only BGR555-to-RGBA8 widening in `src/api/display.c` and Clang auto-vectorisation elsewhere (which emits float SIMD instructions such as `f32x4.mul`). Auto-vectorisation keeps IEEE 754 results under the existing compiler rules (no float reassociation, `-ffp-contract=off`), keeping pixels identical to the scalar build; `frame_widen` checks the widening directly, and `checks.wasm` and `checks.wasm-nosimd` each run against the same stored expected results (neither compares its output directly with the other's). Compile-time checks refuse `-ffast-math` / `/fp:fast`, non-zero `FLT_EVAL_METHOD` (such as x87 extended precision), non-IEEE `float`/`double`, and big-endian hosts.
- **Host floating-point environment:** identical host float results assume the standard C startup environment (round-to-nearest ties-to-even, subnormals preserved — the only mode WebAssembly supports). Calling the library while `fesetround`, flush-to-zero (FTZ) or denormals-are-zero (DAZ) is active can change host float results in the last bit; `tests/geom_float.c` verifies the active environment on startup. The integer console path does not depend on the host floating-point environment, and the Vulkan shaders' exact-corrected estimates hold under any rounding Vulkan permits within their documented bounds.
- **Canonical NaN:** documented NaN returns (`jb_sinf`, `jb_cosf`, `jb_tanf` on infinity or NaN) always return quiet NaN `0x7FC00000` rather than hardware-dependent NaN payloads, and the geometry pipeline saturates values before every float-to-integer conversion.
- **Integer assumptions (`src/core/assumptions.c`, `tests/assumptions.c`):** two's complement, 32-bit `int`, arithmetic right shift of negative integers, low-bit-preserving narrowing conversions, and little-endian byte order are verified both at compile time and at run time.
- **Sanitizer cleanliness:** the `sanitize` flake check runs the full suite under ASan, UBSan and `-fsanitize=float-cast-overflow` with `-fno-sanitize-recover=all` and without `-fwrapv`.
- **Depth export and debug draw IDs (`src/raster/depth.h`, `src/api/debug.c`):** depths stay in integer arithmetic from each vertex's `zq` through `persp.h`'s `W` plane and proven quotient (exact every perspective span — 4 pixels at 1x, 8 scaled pixels above 1x — and stepped linearly between, and exact at every pixel of a line) to the final binary32 bit pattern built with integer operations alone (`jbi_depth_bits` on CPU, `depth.glsl`'s `depth_bits` on Vulkan, reusing `persp.glsl`'s exact-corrected `persp_recip`, `persp_quot` and `persp_step`), so neither host FP rounding mode nor GPU device affects the bits. Debug draw IDs write each friendly draw's integer ID (`1..2^22`, exact in binary32 below `2^24`) as a constant depth (`JBI_ZC_CONST`, exponent `0`) onto the same plane, and `jb_frame_ids` decodes those bits with integer operations alone. Both are write-only, written by the worker owning each row (software) or invocation owning each pixel group (Vulkan) in draw order; nothing reads the plane while drawing, so enabling either changes no pixel (`demo_depth` and `jb_bench_check_depth*` check depth export against stored hashes, and `api_depth` and `api_debug` / `api_debug_vk` check against the same frames with the switch off; `test_parity`'s `depth` streams also compare `JBI_ZC_CONST` draws bit for bit between software and Vulkan).
- **Queue and band ordering (`src/raster/policy.c`, `src/soft/soft.c`):** multi-threaded rasterisation assigns interleaved 16-row bands exclusively to individual workers and rasterises every queued primitive in submission order. The shared queue policy (`src/raster/policy.c`) flushes automatically on 32x32 tile read-after-write or write-after-read hazards, and runs any primitive sampling its own destination tiles alone on the calling thread.

## What is compared

Thirteen sets of stored values live in the repository, and each renderer test build compares the ones that apply to it (`wasm`, `wasm-nosimd` and `wasm-threads` omit `demo_sources`) — no build only checks against itself:

| Stored values | Coverage | Tests |
|---|---|---|
| `tests/seed/` (`*.jbt`, `*.1x.png`, `*.2x.png`, `scaled/*.txt` and PNGs) | 28 golden scenes: VRAM hashes, frame hashes, `GPUREAD` outputs and final state at 1x, 2x, 3x, 4x and 8x ([tests/seed/CHANGES.md](../tests/seed/CHANGES.md)) | `seed_*`, `api_golden`, `api_golden_scale3` |
| `examples/demo/assets/*.jbt`, `*.jbm` and `sources/` | Demo textures, meshes and generated source art, byte for byte | `demo_assets`, `demo_sources` |
| `examples/demo/expected.txt` | Demo flight loop, scripted switch tour, single-switch, `all3` and `subdiv` runs (also with depth export on) | `demo`, `demo_4t`, `demo_depth`, `demo_web_module`, `demo_web_module_4t` |
| `examples/first-light/expected.txt` | `first-light` at 1x–3x, every switch individually and all together | `first_light`, `first_light_4t`, `first_light_web_module`, `first_light_web_module_4t` |
| `examples/first-light/expected-depth.txt` | `first-light` RGBA bytes plus `jb_frame_depth` float bytes at 1x, 2x, 3x, 4x and 8x across GTE/float, precise, perspective and widescreen | `first_light_depth`, `first_light_depth_4t`, `first_light_depth_vk` |
| `tests/console_scene/expected.txt` | Console-level `first-light` scene across scales and options | `console_scene`, `console_scene_4t` |
| `checks[]` in `tools/jb-bench/bench.c` | Short runs of all three benchmark workloads at 1x–3x, options off/on, 1–3 threads (also with depth export on) | `jb_bench_check`, `jb_bench_check_depth`, `jb_bench_check_vk`, `jb_bench_check_depth_vk` |
| `tests/determinism_threads.txt` | 4 hazard-heavy random GP0 streams and all 3 benchmark workloads (options off/on), plus a queue-overflow flood and all 28 seed scenes in sequence (options off only), at 1x–3x | `determinism_threads` |
| Hashes in `tests/geom_float.c` and `tests/geom_pipeline.c` | `jb_sinf`/`jb_cosf`/`jb_tanf` over 20,000 inputs, `jb_mat4` helpers, and 400 seeded 40-face 3D scenes on both GTE and float paths | `geom_float`, `geom_pipeline` |
| `tests/draw3d_scene.txt` | Friendly 3D scene (`jb_draw_mesh`, `jb_draw_billboard`, `jb_draw_line3d`, near-plane clipping, fog) across GTE/float, 1x–3x (including five subdivided runs up to 3x), options off/on, 1 and 4 threads | `draw3d_scene` |
| `tests/friendly_scene.txt` | Friendly 2D clipped scene across 1x–3x, options, mid-run widescreen switch and single-buffered 640x480 | `friendly_scene` |
| `tests/files/expected/` and hashes in `tests/api_files.c` | Byte-for-byte `jb-tex` and `jb-mesh` outputs for `tests/files/conversions.txt`, plus rendered frames through `.jbt`/`.jbm` loaders | `convert_*`, `api_files` |
| `tests/sprite_scene.txt` | Sprites (1:1, scaled, flipped, tiled, clipped), palette animation and text across 1x–3x, widescreen and 640x480 | `sprite_scene` |

### Systematic thread-count testing (`determinism_threads`)

`tests/determinism_threads.c` runs every case in `tests/determinism_threads.txt` on fresh contexts at **1, 2, 3, 4, 8 and 16 threads**, plus a run calling `jb_set_threads` mid-draw (`1 -> 16 -> 2 -> 8 -> 3 -> 4`), while cutting GP0 streams three ways (whole, word-by-word, and random chunk sizes). In threaded builds, any context log warning that fewer threads started than requested fails the case, preventing silent single-threaded fallback. Removing any one of the three queue-ordering rules in `src/raster/policy.c` breaks 22–27 cases of this test.

### Cross-backend parity (Vulkan: lavapipe and real GPUs)

The Vulkan compute backend (`jitterbug_vk`, [include/jitterbug_vk.h](../include/jitterbug_vk.h), `src/vk/`, supporting `1x`–`8x` — every scale `src/soft/` supports: 1x and scaled VRAM planes, transfers, stale-tile resolution, scanout, depth export, debug draw IDs, checkpoints, and all 1x and scaled drawing of fills, triangles, lines and rectangles, untextured, textured and perspective-correct) is compared byte for byte against the software backend on Mesa lavapipe with Khronos' validation layers (including synchronisation validation and shader storage accesses); for 0.6.2, Mesa lavapipe ran the full `ctest -L vk` suite (177/177, including the four new parity tests; 0.7.0 adds `api_debug_vk` and `JBI_ZC_CONST` draws in `test_parity`'s `depth` streams), while real-hardware Vulkan was verified with targeted runs on AMD Linux `radv` only (NVIDIA and Intel were not run for 0.6.2 or 0.7.0; historical full-matrix runs on Windows NVIDIA date from 0.3.2 and Windows Intel from 0.3.0):

- **Mesa lavapipe (every native flake check; 177/177 `ctest -L vk` at 0.6.2, plus `api_debug_vk` in 0.7.0):** `vk_backend` checks backend operations directly at `1x` and `2x`–`8x`, `vk_wide` checks `src/vk/shaders/wide.glsl` against `src/raster/wide.h` on the device, along with `src/vk/shaders/divide.glsl`'s `floor_div_est` and the perspective-correct values and divisions of `src/vk/shaders/persp.glsl` (`persp_recip`'s `precise` FP32 estimates corrected by integer remainders, plus integer `persp_quot` and `persp_step`, proved exact within the documented input bounds under any rounding mode Vulkan permits) against `src/raster/persp.h` and exact C division (including `persp_recip` at every normalised `M'`), `api_backend_*` and `vk_entry` verify the public API (`jb_vulkan`, forced and fallback modes, pipeline creation faults, device loss — including during depth export — and limits), and `jb_bench_check_vk` / `jb_bench_check_depth_vk` verify the benchmark hashes on Vulkan. The parity runner (`test_parity`: `parity_*_vk`, `parity_depth_<N>x*_vk`, `parity_px_shared_*_vk`, `parity_no_depth_share_*_vk` and `parity_vk_wide_*`, alongside `parity_*` on `soft` against `soft`) compares both raw VRAM planes, depth planes and returned observations (including `jb_frame_depth` scanouts and `JBI_ZC_CONST` constant integer depths) across all 28 seed scenes (at recorded scales and `3x`), every conformance list (`1x` and `2x`), seeded fuzz streams across `1x`–`8x` (covering drawing, depth export, transfers, checkpoints, stale tiles, raw plane writes, scale changes, mixed blocks and precise slivers, with `exact_1x` on and off and on 1 and 4 threads), plus integer-vertex scaled drawing streams against software (`parity_fuzz_draw_<N>x_int_vk`), 64-bit vs forced-128-bit triangle route checks on Vulkan (`parity_vk_wide_<N>x`, `parity_vk_wide_<N>x_int`) at `2x`–`8x` using `test_parity`'s defaults, forced workgroup-memory (`vk-px-shared`) and independent-depth (`vk-no-depth-share`) runs at `1x` and `3x`, and lavapipe 256-bit-vector line guards on x86-64 (`parity_lines*_lp256_vk`, `parity_seed_lines_lp256_vk`). Every backend-selection test runs in full on Vulkan (`seed_*_vk` for all 28 scenes, `seed_sequence*_vk`, `seed_scale3/4/8_vk`, `seed_multi_vk`, `seed_rtt_vk`, `checkpoint_vk`, `clut_cache_vk`, `gpu_smoke*_vk`, `seed_fixes_vk`), and in static builds `tests/vk_force.c` forces every `jb_create` context at every scale onto Vulkan for the public-API stored-hash scenes, self-checking API tests and example headless runners (`friendly_scene_vk`, `sprite_scene_vk`, `draw3d_scene_vk`, `api_golden_vk`, `api_frame_alpha_vk`, `api_depth_vk`, `api_debug_vk`, `console_scene*_vk`, `first_light*_vk`, `first_light_depth_vk`, `demo_vk`, `demo_4t_vk`, `demo_gaps_*_vk`, `demo_fade_*_vk`, `demo_pier_vk`; see [docs/testing.md](testing.md)).
- **AMD Radeon 610M (Linux, Mesa `radv`):** 0.6.2 (including depth export, the `PX_SHARED` workgroup-memory path and the depth-from-W-plane path) was verified on this GPU with targeted runs rather than the full matrix — `vk_backend` (3,006 checks), `test_parity` with `vk-px-shared` and `vk` across `all,depth,rescale`, and `jb-bench --backend vk --check` with depth off and on — and benchmarked in [docs/performance.md](performance.md#vulkan-performance-062) (0.6.0 depth export was also verified and benchmarked in [docs/performance.md](performance.md#depth-export-060)). Earlier, each change in the 0.3.2 phase passed the full Vulkan matrix (`ctest -L vk`, the device programs `vk_smoke`, `vk_wide`, `vk_backend`, `vk_entry`, `api_backend_*`, and `JB_TEST_BACKEND=vk -L backend`) with validation and synchronisation validation on both `radv` (Mesa 26.2.6) and lavapipe before landing; the final perspective change was rerun with `vk_wide` and `vk_backend` on both devices at `e158784`, and `jb-bench --backend vk --check` passed all 9 hashes on `radv`. An earlier 0.3.0 run of 1,760 parity fuzz streams (`all,vram,precise,preload` across `1x`/`2x`/`3x`/`4x`/`8x`, `exact_1x` on/off, 1 and 4 threads) also passed with 0 differences.
- **NVIDIA GeForce GTX 1050 Ti (Windows 10, driver `32.0.15.8278`, verified for 0.3.2 at `47e9c5a`; not yet rerun for 0.6.0 or 0.6.2):** on 2026-12-03, all 59/59 steps of `tools/windows/run.ps1 -Device NVIDIA` (MinGW-w64 GCC 16.2.0, UCRT, static, Release) passed with 0 differences, covering `vk_backend`, `vk_wide` (which passed on both devices in that run's device list, NVIDIA and Intel), `gpu_smoke`, `checkpoint`, parity fuzz (`1x`–`8x`, `exact_1x` on/off, 1 and 4 threads), scaled drawing fuzz (`2x`–`8x`), parity over all 28 seed traces (`1x`/`3x`/`8x`) and 13 conformance lists (`1x`/`2x`), seed replays against stored hashes (`1x`/`3x`/`4x`/`8x`), `first-light` forced onto Vulkan, and `jb-bench --backend vk --check`. Because the unplugged laptop's battery ran out after step 53 (before the first run could record its TDR count), the last 6 steps (`vk-seed-scale8`, `vk-first-light-1t`/`4t`, `vk-bench-check`, `bench-soft`, `bench-vk`) were rerun on mains power: 6/6 passed with 0 Display 4101 (TDR) events. An earlier 0.3.0 run (`eb75596`) also passed 59/59 steps with 0 TDR events.
- **Intel UHD Graphics 630 (Windows 10, driver `31.0.101.2145`, 0.3.0 run at `eb75596`, not rerun for 0.3.2, 0.6.0 or 0.6.2):** every correctness step that ran in the same Windows matrix passed with 0 differences and 0 TDR events (32 parity runs, seed replays, `first-light`, `jb-bench --check`; `vk_backend` hit the 20-minute step timeout before its test cases were subsequently made ~10x faster). In the 0.3.2 Windows run above, `vk_wide` also passed on this device in that run's device list, but the matrix was not rerun on Intel UHD 630.

## Where it is checked

`nix flake check` builds and tests all of the following using the pinned nixpkgs toolchains (gcc 16.2.0, clang 21.1.8, Emscripten 6.0.9 under Node 24.22.2, QEMU 11.1.2):

### Renderer test builds

| Check | Compiler and target | Execution environment | Hosts | Threads |
|---|---|---|---|---|
| `clang` | clang, Release (`-O3`), static | native build host | x86-64, aarch64 | 1–16 |
| `gcc` | gcc, Release (`-O3`), static | native build host | x86-64, aarch64 | 1–16 |
| `shared` | clang, Release (`-O3`), shared library | native build host | x86-64, aarch64 | 1–16 |
| `sanitize` | clang, Release, ASan + UBSan + libFuzzer | native build host | x86-64, aarch64 | 1–16 |
| `O0` | clang, Debug (`-O0`) | native build host | x86-64, aarch64 | 1–16 |
| `wasm` | Emscripten, `wasm32`, Release, `JB_WASM_THREADS=OFF`, `JB_WASM_SIMD=ON` | Node | x86-64, aarch64 | 1 |
| `wasm-nosimd` | Emscripten, `wasm32`, Release, `JB_WASM_THREADS=OFF`, `JB_WASM_SIMD=OFF` | Node | x86-64, aarch64 | 1 |
| `wasm-threads` | Emscripten, `wasm32`, Release, `JB_WASM_THREADS=ON`, `JB_WASM_SIMD=ON` | Node (pool of 16 Workers) | x86-64, aarch64 | 1–16 |
| `x86-64-v3` | clang, Release, `-march=x86-64-v3` | `qemu-x86_64 -cpu Haswell-v4` | x86-64 | 1–16 |
| `arm64` | gcc, `aarch64-linux` cross, Release | `qemu-aarch64` | x86-64 | 1–16 |
| `arm64-clang` | clang, `aarch64-linux` cross, Release | `qemu-aarch64` | x86-64 | 1–16 |
| `windows` | MinGW-w64 gcc (`ucrt64`), Windows x86-64 cross, Release, static, native Win32 threads | Wine (356 tests at 0.3.1; native Windows 10 runs also verified) | x86-64 | 1–16 |

`nix flake check` also runs eight other checks:

| Check | Purpose | Hosts |
|---|---|---|
| `conformance-record` | Re-records all 13 ps1-tests programs from pinned sources, compares the 10 checked-in recordings byte for byte, and checks fixture identities in `fixtures.txt` for all 13 (plus that none of the 3 fetched-only programs is checked in) | x86-64, aarch64 |
| `gte-cases` | Re-converts the 1150 GTE cases (`tools/gte-cases/regen.sh --check`) and compares | x86-64, aarch64 |
| `fuzz-diff` | Differential fuzzing against psxstack's GPU (strict, bounded, invariants, mutation self-test, ASan+UBSan) | x86-64, aarch64 |
| `probe` | Cross-compiles the MIPS I hardware probe PS-X EXE and verifies its header, memory map and ISA | x86-64 |
| `package` | Builds and tests the source tarball offline with CMake alone (driven by `flake.nix`), then verifies moved installs via `tests/package/check.cmake`: native static and shared (relative and absolute-inside-prefix layouts), shared-only `LIBDIR` equal to prefix (explicit `jitterbug_DIR`), static-only trailing-slash `LIBDIR`, and wasm32 (`find_package` plus separate source-tree `add_subdirectory`, no `pkg-config`) | x86-64, aarch64 |
| `package-nix` | Consumes `packages.default` and the shared Nix installs in place (without moving them) via `find_package` and `pkg-config` | x86-64, aarch64 |
| `browser-first-light` | Runs `examples/first-light/web/check-browser.mjs` in headless Chromium in the Nix sandbox against `expected.txt`, keys, layout and pause in threaded (COOP/COEP) and single-threaded (non-secure origin) modes, plus service-worker isolation, refusal, fallback and no-loop checks | x86-64, aarch64 |
| `browser-demo` | Runs `examples/demo/web/check-browser.mjs` in headless Chromium in the Nix sandbox against `expected.txt`, keys, buttons (including `Threads`), phone layout, pause and step in threaded and single-threaded modes, plus the same service-worker isolation, refusal, fallback and no-loop checks | x86-64, aarch64 |

### Native `aarch64-linux` run

In November 2026 (before `browser-first-light` and `browser-demo` were added), the `aarch64-linux` flake check suite as it stood then (`nix flake check -L` — `clang`, `gcc`, `shared`, `sanitize`, `O0`, `wasm`, `conformance-record`, `gte-cases`, `fuzz-diff`, `package` and `package-nix`) passed natively in an Apple silicon NixOS virtual machine (`aarch64-linux`), matching all checked-in hashes and passing `determinism_threads` across its test thread counts of 1, 2, 3, 4, 8 and 16 (and mid-draw thread-count changes). The native `clang` check was then rebuilt and run 20 times in a row (`nix build --rebuild .#checks.aarch64-linux.clang`) with no failure, to give intermittent memory-ordering bugs in `src/soft/workers.c` a chance to show under arm64's weak memory model — a VM runs on real arm64 cores, not emulated ones, which is what distinguishes it from `qemu-aarch64`. Routine checks on x86-64 hosts still use the `qemu-aarch64` cross builds above.

### Thread counts exercised across the suite

| Tests | Thread counts |
|---|---|
| `determinism_threads` | 1, 2, 3, 4, 8, 16, and changing mid-draw |
| `seed_NN-*`, `seed_sequence`, `seed_scale3/4/8`, `api_golden`, `api_golden_scale3` | Recorded count per scene (1–8) |
| `seed_sequence_1t/8t`, `seed_scale3_1t/8t`, `seed_scale4_1t/8t` | 1 and 8 forced |
| `seed_multi` | Two contexts at recorded counts on 1 and 2 threads |
| `seed_fixes` | 1 vs 2, 5 and 8 |
| `gpu_smoke`, `api_prim`, `api_records`, `friendly_scene`, `sprite_scene`, `draw3d_scene`, `api_draw3d` | 1 and 4 |
| `api_threads` | 0, 1, 2, 4, 16, then 8 and 1 via `jb_set_threads` |
| `api_depth` | 1, 2, 4 and 8 (comparing depths across thread counts at each scale) |
| `api_debug` | 1, 2, 4 and 8 (comparing debug draw IDs across thread counts at each scale) |
| `first_light/_4t`, `first_light_depth/_4t`, `demo/_4t`, `console_scene/_4t`, `*_web_module_4t` | 1 and 4 (`demo_depth` uses 4 where threads are built, 1 otherwise) |
| `parity_depth`, `parity_depth_3x`, `parity_depth_*_vk` | 3 (soft vs soft); 1 and 4 (soft vs Vulkan) |
| `jb_bench_check`, `jb_bench_check_depth` | 1, 2 and 3 |

### Build-specific test exclusions

No registered test is silently skipped in `nix flake check` (`JB_REQUIRE_PTY=ON` turns missing `/dev/ptmx` in `probe_pty_*` and `probe_line_*` into failures rather than skips). Tests not built in particular configurations:

- **Single-threaded (`wasm`, `wasm-nosimd` or `JB_THREADS=OFF`):** thread requests clamp to 1; multi-thread-only tests (`context_lifecycle`, `seed_multi`, `seed_sequence`, `seed_sequence_8t`, `seed_scale3_8t`, `seed_scale4_8t`, `*_4t`, `probe_pty_*`, `probe_line_*`, `parity_dropped_fill`, `*_4t_vk`, `*_8t_vk`, `seed_sequence_vk`, `seed_multi_vk`) are omitted, `seed_scale*` and `seed_scale*_vk` are replaced by `seed_scale*_1t` and `seed_scale*_1t_vk`, `demo_depth` runs on 1 thread instead of 4, and `seed_NN` runs with `--threads 1`. (`parity_jbc_2x_vk` still registers on one thread in single-threaded builds when real Vulkan tests are on; it is absent from WebAssembly builds only because WebAssembly builds the Vulkan stub.)
- **WebAssembly (`wasm`, `wasm-nosimd`, `wasm-threads`):** `exports` is omitted (WebAssembly has no separate read-only data segment for `nm`), `demo_sources`, POSIX-only `probe_cli_*`/`probe_pty_*`/`probe_line_*` and real Vulkan tests are omitted (WebAssembly builds the `jitterbug_vk` stub and runs `api_backend_stub` instead), and `first_light_web_module` and `demo_web_module` are added. `wasm-threads` (`JB_WASM_THREADS=ON`) additionally runs `context_lifecycle` (without `/proc/self/task` counting, as Web Workers stay in the pool), `seed_multi`, `seed_sequence`, `seed_sequence_8t`, `seed_scale3`/`4`/`8`, `seed_scale3_8t`, `seed_scale4_8t`, `first_light_4t`, `first_light_depth_4t`, `demo_4t`, `console_scene_4t`, `parity_dropped_fill`, `first_light_web_module_4t` and `demo_web_module_4t`, runs `demo_depth` on 4 threads, and exercises 1–16 threads in `determinism_threads` and `api_threads`.
- **Vulkan tests (`vk_smoke`, `vk_backend`, `vk_wide`, `api_backend_*`, `vk_entry`, `jb_bench_check_vk`, `jb_bench_check_depth_vk`, `*_vk`):** run in native checks with Vulkan and Mesa lavapipe (`clang`, `gcc`, `sanitize`, `shared`, `O0`), with `api_backend_no_loader`, `exports_vk` and `libdeps*` running wherever `jitterbug_vk` is built natively (`x86-64-v3` included), and the forced-Vulkan public-API and example tests (`tests/vk_force.c`, including `api_depth_vk`, `api_debug_vk` and `first_light_depth_vk`) omitted in `shared` builds.
- **`seed_measure`:** runs only on non-emulated native builds (tests `tools/seed-record/measure.sh`, not rendering).
- **Emulated checks (`x86-64-v3`, `arm64`, `arm64-clang`):** `flake.nix` verifies that every test command invokes `CMAKE_CROSSCOMPILING_EMULATOR` (or the host `cmake`), so binfmt registration is never relied upon.

## What `x86-64-v3` and `arm64` prove

### `x86-64-v3`

Compiled with `-O3 -march=x86-64-v3` (enabling SSE3–4.2, AVX, AVX2, BMI1/2, F16C, FMA, LZCNT, MOVBE, POPCNT, CMPXCHG16B, LAHF-SAHF, OSXSAVE) and run under `qemu-x86_64 -cpu Haswell-v4`. The check verifies three extra properties beyond the test hashes:

1. `test_isa --expect x86-64-v3` confirms all 15 compiler macros, CPUID flags, `xgetbv` XCR0 state, and inline-assembly execution of every instruction class (and `objdump` verifies every mnemonic is present in `test_isa`).
2. `objdump` confirms `libjitterbug.a` actually emits 256-bit `%ymm` AVX/AVX2 instructions (`grep -q '%ymm'`, logging the instruction count during the build).
3. `objdump` confirms `libjitterbug.a` contains **zero** fused multiply-add instructions (`vfn?m(add|sub)`), proving `-ffp-contract=off` prevented contraction. (In a 0.1 manual experiment replacing `-ffp-contract=off` with `-ffp-contract=fast`, clang fused 55 multiply-adds in the then-floating-point perspective-correct and precise-GTE paths; since 0.2.0 the software rasteriser is integer-only — perspective set-up and evaluation included — while host GTE projection recording, friendly maths, both geometry modes' set-up and clipping, and billboard set-up still use floating point, so `-ffp-contract=off` remains as a safeguard against inputs where FMA rounding would diverge.)

### `arm64` and `arm64-clang`

Cross-compiled for `aarch64-linux` with both gcc and clang and run under `qemu-aarch64` on an x86-64 host:

- **Integer path:** QEMU implements A64 integer semantics as specified, providing strong evidence that both compilers' aarch64 integer code produces identical pixels.
- **Floating-point paths and friendly maths:** under `qemu-aarch64`, floating-point rounding comes from QEMU's IEEE 754 emulation rather than native arm64 execution. The native run in an Apple silicon NixOS virtual machine (`aarch64-linux`) noted above produced the same hashes in default Linux FP mode; other arm64 machines have not been tested directly.
- **Worker-pool memory ordering:** x86-64 has a stronger memory model than arm64, so running `qemu-aarch64` on an x86-64 host cannot catch an overly weak atomic memory order in `src/soft/workers.c`. The pre-browser `aarch64-linux` check suite and 20 consecutive rebuilds of `checks.aarch64-linux.clang` in an Apple silicon NixOS virtual machine (`aarch64-linux`) noted above passed without failure; as with any concurrency testing, passing runs are evidence rather than proof of absence of races, and other arm64 machines have not been exercised.

## What is not checked

- **Broader arm64 testing:** only the pre-browser `aarch64-linux` check suite and 20 repeated `clang` rebuilds have been run natively, in an Apple silicon NixOS virtual machine (`aarch64-linux`); other arm64 machines have not been tested directly, and routine x86-64 checks still use `qemu-aarch64`.
- **Big-endian hosts** (refused at compile time).
- **macOS:** Windows x86-64 is verified on both MinGW-w64 UCRT (`checks.windows` under Wine — 356 tests at 0.3.1 — plus `packages.windows-vk-tests` / `tools/windows/run.ps1` natively on Windows 10 on NVIDIA and Intel GPUs) and native MSVC 19.44 (`/W4 /WX /fp:strict`, 331/331 tests passing on Windows 10 at 0.3.1, matching every stored hash); macOS is not yet built or tested.
- **32-bit targets other than `wasm32`** (`i686`, `armv7`).
- **Web browsers in hosted CI (and non-Chromium / mobile browsers):** `checks.<system>.browser-first-light` and `browser-demo` run `examples/first-light/web/check-browser.mjs` and `examples/demo/web/check-browser.mjs` in headless Chromium inside `nix flake check` (on `x86_64-linux` and `aarch64-linux`), verifying identical hashes, controls, layout, cross-origin isolation and fallback, whereas hosted CI runs only the `clang`, `wasm` and `wasm-threads` flake checks (and publishes `packages.demo-web` to GitHub Pages on pushes to `main`). Firefox and Safari (including cross-origin isolation via `coi-serviceworker.js`) and mobile browsers (where Emscripten's 2 GB maximum shared memory might fail and fall back) are not checked automatically, and the optional check expecting 30–70 frames of advance between two samples about a second apart (enabled by any non-empty `JB_CHECK_FPS`, e.g. `JB_CHECK_FPS=1`) is run by hand only.
- **Broader Vulkan driver coverage:** for 0.6.0 depth export and 0.6.2's new shader paths (`PX_SHARED` workgroup-memory pixels and depth-from-W-plane), Vulkan parity is verified on Mesa lavapipe and AMD Linux Mesa `radv` only; Windows NVIDIA (last run at 0.3.2) and Windows Intel (last run at 0.3.0) have not been rerun for 0.6.0 or 0.6.2, and Linux Intel (`anv`), macOS/MoltenVK and mobile/arm64 GPUs have not yet been tested.
- **Compiler versions outside the pinned flake.**

## Rerunning and updating hashes

```sh
nix flake check -L                                      # full suite across all checks
nix build -L .#checks.x86_64-linux.arm64                # one check
nix develop -c ctest --test-dir build -R determinism --output-on-failure
```

To test a native single-threaded build by hand:

```sh
nix develop -c sh -c 'cmake -S . -B build-nothreads -G Ninja -DJB_THREADS=OFF \
  -DJB_EXAMPLES=ON -DJB_TOOLS=ON -DJB_VULKAN=OFF &&
  cmake --build build-nothreads && ctest --test-dir build-nothreads --output-on-failure'
```

When a deliberate rendering fix changes pixels (never to hide a platform or thread-count mismatch), see [CONTRIBUTING.md](../CONTRIBUTING.md) and [docs/testing.md](testing.md) for the re-blessing workflow. To print replacement hash lines for `tests/determinism_threads.txt` to `stdout` (the command does not modify the file in place, and still fails if thread counts disagree):

```sh
build/tests/test_determinism_threads --record tests/determinism_threads.txt tests/seed/*.jbt
```
