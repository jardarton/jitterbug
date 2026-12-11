# Testing and verification

This guide maps jitterbug's test suite and the tools behind it so that when a change breaks a test you can tell what failed, why it failed, and how to re-bless legitimately when a deliberate fix changes pixels or converter output.

## Running the test suite

Inside the pinned Nix shell:

```sh
nix develop -c cmake -S . -B build -G Ninja -DJB_TOOLS=ON -DJB_EXAMPLES=ON
nix develop -c cmake --build build
nix develop -c ctest --test-dir build --output-on-failure
```

A plain CMake build tests the ten checked-in `ps1-tests` conformance programs. To include the three fetched-only programs (`rectangles`, `texture-overflow`, `vram-to-vram-overlap`), build their lists once and pass the path to CMake:

```sh
nix build .#conformance-lists -o conformance-lists
nix develop -c cmake -S . -B build -G Ninja -DJB_TOOLS=ON -DJB_EXAMPLES=ON \
  -DJB_CONFORMANCE_FETCHED="$PWD/conformance-lists"
nix develop -c cmake --build build
nix develop -c ctest --test-dir build --output-on-failure
```

For everyday work, run the parallel `quick-check` subset of the flake checks:

```sh
nix build -L --no-link .#quick-check -j 9 --cores 8
```

`packages.<system>.quick-check` is a `linkFarm` referencing a curated subset of `checks.<system>.*` so its members build in parallel and share store results with `nix flake check` in both directions: a second run, or a full `nix flake check` afterwards, does not rebuild any of them, and `nix flake check` itself does not build `quick-check`. `-j 9` starts all members at once (9 on x86-64 build machines, 8 elsewhere; Nix's default `max-jobs` would run them one or a few at a time); `--cores 8` sets each build's `NIX_BUILD_CORES`, controlling both compile and CTest parallelism. Lower both `-j` and `--cores` on machines with fewer cores or less memory for builds.

Measured on an x86-64 machine with 8 cores and 16 threads (Ryzen 7 7700X) after a change in `src/`, `quick-check` takes about 18–19 minutes from cold (17–22 minutes depending on background load) and at most ~15 GB of build memory, against 40–90 minutes for `nix flake check -L`. Once built, `quick-check` is a no-op.

- **Covered by `quick-check`:** `clang` and `gcc` (with `-Werror` and the full CTest suite, including the Vulkan tests on lavapipe), `wasm`, `wasm-nosimd` and `wasm-threads` (wasm32 under Node: single-threaded with and without SIMD, and threaded with SIMD), `fuzz-diff` (differential fuzzing against `psxstack`), `conformance-record` and `gte-cases`, plus `windows` (MinGW-w64 and software tests under Wine) on x86-64 build machines only.
- **Left out:** `sanitize` (ASan/UBSan, 25 minutes alone), `shared` (exports check), `O0`, `x86-64-v3`, `arm64` and `arm64-clang` under QEMU, `package` and `package-nix`, `browser-first-light` and `browser-demo`, `raylib-settings`, and `probe`.
- **Adding `sanitize`:** when a change touches memory handling or integer arithmetic, `sanitize` is the first check to add alongside `quick-check` (about 30 minutes on the same machine; replace `x86_64-linux` with `aarch64-linux` on arm64):

```sh
nix build -L --no-link .#quick-check .#checks.x86_64-linux.sanitize -j 10 --cores 6
```

Before a release or tag, and whenever a change touches anything `quick-check` leaves out (packaging or install rules, exported symbols, the browser pages, arm64- or x86-64-v3-specific code, `examples/raylib-settings`, or `tools/probe`), run the full flake check:

```sh
nix flake check -L
```

### Flake checks (`flake.nix`)

| Check | What it builds and verifies |
|---|---|
| `clang` | Static library, tools, examples and full CTest suite with Clang, `-DJB_WERROR=ON`, `JB_VULKAN=ON` (lavapipe with validation layers), all 13 conformance programs, `JB_REQUIRE_PTY=ON` |
| `gcc` | Same with GCC |
| `sanitize` | Same with Clang + ASan/UBSan/`float-cast-overflow` (`JB_SANITIZE=ON`) and `JB_LIBFUZZER=ON` (`fuzz_files_libfuzzer`, 200,000 runs); also verifies `cmake --install` (whole build and each tool directory) refuses to install before copying any files |
| `shared` | Shared library build (`BUILD_SHARED_LIBS=ON`), verifying only `JB_API` symbols are exported (`exports`, plus `exports_vk` for `jitterbug_vk`'s three `JB_VK_API` symbols) |
| `O0` | Debug (`-O0`) Clang build checked against the exact same stored hashes |
| `wasm` | Single-threaded Emscripten (`wasm32`) build with WebAssembly SIMD (`JB_WASM_SIMD=ON`, `JB_WASM_THREADS=OFF`, the defaults) and `-DJB_VULKAN=ON` (the WebAssembly `jitterbug_vk` stub, tested by `api_backend_stub`) tested under Node, including example web modules |
| `wasm-nosimd` | Same without WebAssembly SIMD (`-DJB_WASM_SIMD=OFF`), verifying the scalar WebAssembly build (including `jbi_frame_rgba`'s scalar loop) under Node; all wasm configurations pass the stored-hash tests that apply to them |
| `wasm-threads` | Multi-threaded Emscripten (`wasm32`) build (`-DJB_WASM_THREADS=ON`, `JB_WASM_SIMD=ON`, `-DJB_VULKAN=ON`, pool of 16 Workers) tested under Node (~2.5 minutes, 365 tests): runs the multi-threaded tests single-threaded wasm omits (`context_lifecycle` without `/proc/self/task` counting, `seed_multi`, `seed_sequence`, `seed_sequence_8t`, `seed_scale3`/`4`/`8`, `seed_scale3_8t`, `seed_scale4_8t`, `first_light_4t`, `demo_4t`, `console_scene_4t`, `parity_dropped_fill`, `first_light_web_module_4t`, `demo_web_module_4t`), and exercises 1–16 threads in `determinism_threads` and `api_threads` |
| `x86-64-v3` | Clang `-O3 -march=x86-64-v3` run under QEMU Haswell-v4 (x86-64 hosts): verifies AVX/AVX2 instructions are emitted, no fused multiply-adds appear in `libjitterbug.a`, `isa --expect x86-64-v3` passes, and every stored hash matches |
| `arm64`, `arm64-clang` | Cross-compiled `aarch64-linux` with GCC and Clang, run under QEMU user-mode emulation (x86-64 hosts) |
| `windows` | Cross-compiled Windows x86-64 with MinGW-w64 GCC for the UCRT (`pkgsCross.ucrt64`, statically linked, native Win32 threads with no pthread dependency), building the full test suite, tools, examples and Vulkan test programs with `-DJB_WERROR=ON` and `JB_VK_TEST_PROGRAMS=ON`, each executable checked to import only Windows' own DLLs; all registered tests run under Wine without Vulkan (356 at 0.3.1; x86-64 hosts) |
| `conformance-record` | Re-records all 13 `ps1-tests` programs from pinned inputs, compares the 10 checked-in recordings (lists, dumps, logs and licence) byte for byte, checks fixture identities in `tests/conformance/fixtures.txt` for all 13, and verifies none of the 3 fetched-only programs is checked in |
| `fuzz-diff` | Differential fuzzing against `psxstack`'s software GPU (strict, bounded, invariants, transcripts, fixed cases, mutation self-test and sanitized run) |
| `gte-cases` | Re-converts `third_party/ps1-tests/gte/test-all.txt` from pinned `ps1-tests` and verifies byte-for-byte identity |
| `probe` | Builds the MIPS I hardware probe (`probe.exe`) and checks its PS-X EXE header, memory map and MIPS I-only disassembly (x86-64 hosts) |
| `package` | Unpacks the source release tarball, builds and runs CTest offline with CMake alone (driven by `flake.nix`; 10 checked-in conformance programs, no fetched fixtures or `noRebless`), then runs `tests/package/check.cmake` on moved installs: native static and shared (each with relative and absolute-inside-prefix layouts, the latter via `cmake --install --prefix`), shared only with `LIBDIR` equal to the prefix (using an explicit `jitterbug_DIR`), static only with a trailing-slash `LIBDIR`, and wasm32 with `-DVULKAN=ON` (the WebAssembly stub: `find_package` plus a separate source-tree `add_subdirectory` test, no `pkg-config`); native runs test `find_package`, `pkg-config` (C only) and source-tree `add_subdirectory` |
| `package-nix` | Consumes the flake's existing static and shared installs in place (without moving them) via `find_package` and `pkg-config` |
| `browser-first-light` | Serves `packages.first-light-web` on loopback and runs `examples/first-light/web/check-browser.mjs` in headless Chromium in the Nix sandbox (`x86_64-linux` and `aarch64-linux`; not run by hosted CI): verifies every `expected.txt` hash, frame advancement, keys, layout and pause in both threaded mode (with COOP/COEP headers) and single-threaded mode (non-secure origin), plus service-worker isolation (one reload), refused service worker, missing `first-light-threads.wasm` fallback, missing Worker script (15 s deadline fallback) and headerless service worker (one reload, no loop) |
| `browser-demo` | Same for `packages.demo-web` and `examples/demo/web/check-browser.mjs`: verifies every `expected.txt` hash, frame advancement, keys, buttons (including `Threads` when threaded), phone layout, pause and step in threaded and single-threaded modes, plus the same service-worker isolation, refusal, fallback (missing `demo-threads.wasm` and 15 s Worker deadline) and no-loop checks |
| `raylib-settings` | Builds `examples/raylib-settings` (`packages.raylib-settings`) with `-DJB_WERROR=ON -DJB_VULKAN=ON` (the only flake build with raylib 6 and raygui 5.0), runs `raylib-settings --self-test --require-vulkan` on lavapipe with Khronos' validation layer, and runs `raylib-settings --gl-test` on Mesa's `llvmpipe` under `xvfb-run` (requiring exit status `0`, not skipped) (`x86_64-linux` and `aarch64-linux`) |

By default `check-browser.mjs` checks that frames advance; when running either script by hand, any non-empty `JB_CHECK_FPS` value (for example `JB_CHECK_FPS=1`) enables a check expecting 30–70 frames of advance between two samples about a second apart (see the header comment in each `check-browser.mjs` for the by-hand command). Hosted CI runs only the `clang`, `wasm` and `wasm-threads` flake checks (and publishes `packages.demo-web` to GitHub Pages on pushes to `main`), not the browser checks.

Every library test build (`clang`, `gcc`, `sanitize`, `shared`, `O0`, `wasm`, `wasm-nosimd`, `wasm-threads`, `x86-64-v3`, `arm64`, `arm64-clang`, `windows`; not `package`) also verifies (`noRebless`) that no CTest entry invokes `rebless.sh`, `--bless` (except `seed_bless_source`, which verifies refusal) or `--record-scale`.

Single-threaded builds (`JB_THREADS=OFF`, including Emscripten without `JB_WASM_THREADS`) omit multi-thread-only tests (`context_lifecycle`, `seed_multi`, `seed_sequence`, `seed_sequence_8t`, `seed_scale3_8t`, `seed_scale4_8t`, `first_light_4t`, `first_light_depth_4t`, `demo_4t`, `console_scene_4t`, `probe_pty_*`, `probe_line_*`, `parity_dropped_fill`, `parity_*_4t_vk`, `seed_sequence_vk`, `seed_sequence_8t_vk`, `seed_scale3_vk`, `seed_scale4_vk`, `seed_scale8_vk`, `seed_multi_vk`, `demo_4t_vk`, `console_scene_4t_vk`, `first_light_4t_vk`), run `demo_depth` on 1 thread instead of 4, register `seed_scale*_1t` and `seed_scale*_1t_vk` in place of `seed_scale*` and `seed_scale*_vk`, and force `--threads 1` on seed replay. (Threaded Emscripten builds with `JB_WASM_THREADS=ON` run the non-POSIX, non-Vulkan multi-threaded tests plus `first_light_web_module_4t` and `demo_web_module_4t`, with `context_lifecycle` skipping `/proc/self/task` counting since Web Workers persist in the pool. MSVC builds also omit `persp_exact` and `depth_exact`, which use `__int128`.)

## Map of the test suite

| Area | CTest names | What they check |
|---|---|---|
| Header, build & platform | `version`, `header_cxx`, `assumptions`, `isa`, `exports`, `exports_vk`, `libdeps`, `libdeps_vk`, `libdeps_bites`, `vk_smoke` | Strict C99 and C++11 compliance of `jitterbug.h` and `jitterbug_vk.h`; integer/float assumptions; CPU ISA checks; shared symbol exports and zero writable globals (`exports`, and `exports_vk` confirming `jitterbug_vk` exports only its three `JB_VK_API` functions — `jb_vulkan`, `jb_vulkan_devices`, `jb_vulkan_context_device` — holds no writable data and defines no fault hook `jbi_vk_faulted`); `libdeps`, `libdeps_vk` and `libdeps_bites` (`tests/package/libdeps.cmake`) confirming `jitterbug` refers to no Vulkan, `jitterbug_vk` or `dlopen` and `jitterbug_vk` refers to no Vulkan and does not link `libvulkan`; Vulkan device smoke test verifying Vulkan 1.2, a compute queue, `shaderInt64` and `timelineSemaphore` (`vk_smoke`) |
| Core & software backend | `backend_factory`, `gte`, `gte_precise`, `gpu_smoke`, `gpu_smoke_stub`, `seed_rtt`, `seed_persp`, `persp_exact`, `seed_fixes`, `context_lifecycle`, `rules`, `clut_cache`, `hires_slivers`, `hires_lines`, `hires_wide` | Context backend factory selection, no silent fallback and `JB_ERROR_UNSUPPORTED`/`JB_ERROR_OUT_OF_MEMORY` mapping (`backend_factory`); hand-worked GTE and precise-vertex cases; basic GP0 drawing; render-to-texture above 1x; unbiased perspective vertex values and clamping (`seed_persp`); exact integer perspective evaluator against an exact rational reference including both old `double` failures (`persp_exact`); seed defect and tile-hazard regressions including perspective read bounds (`seed_fixes`: queued 15-bit write then read at 1x/2x and stale 4-bit reads at 2x with exact 1x off); thread lifecycle; rules beyond public dumps (`rules.c`); CLUT cache across queues/threads; 128-bit scaled slivers, rational scaled line rounding, and narrow vs wide triangle set-ups |
| Shared raster | `raster_wide`, `raster_records`, `queue_policy` | Wide-integer helpers (`src/raster/wide.h`) on `__int128` (including `jbi_w_shr_lo`) and on two 64-bit words (checking the fallback's `jbi_w2_shr` primitive separately) against `tests/wide_vectors.h` and random inputs (`raster_wide`); pixels recomputed from shared set-up records by `src/raster/setup.h`'s closed forms (using two-word arithmetic for scaled and perspective values) against the software span loops, plus independent coverage checks from each primitive and its clip window (`raster_records`); queue-policy event sequences (`src/raster/policy.h`) for crafted streams covering the CLUT cache, pool limits, hazards, stale tiles, self-sampling and checkpoints (`queue_policy`) |
| Vulkan backend & public API | `vk_backend`, `vk_wide`, `api_backend_no_loader`, `api_backend_stub`, `api_backend_no_driver`, `api_backend_no_device`, `api_backend_vulkan`, `api_backend_devices`, `api_backend_devices_env`, `api_backend_no_devices`, `api_backend_no_int64`, `api_backend_limit`, `api_backend_fake_*`, `vk_entry`, `jb_bench_check_vk`, `jb_bench_check_depth_vk` | Byte-for-byte parity of `jitterbug_vk` against `src/soft/` on lavapipe (or `JB_VK_TEST_DEVICE`) at `1x` and `2x`–`8x` (1 and 4 threads) through backend operations (`vk_backend`): fills, triangles (untextured, textured, perspective extremes and 128-bit scaled slivers), lines and rectangles, crowded tiles, dispatch/queue-capacity/budget splits (`test_work_split`: every serial 8-pixel group, bin, transfer row, resolve tile and checkpoint band its own submission; `test_bins_worst`: worst-case 8x staging, chunking and bin splitting, comparing both planes after each step and asserting the submission work budget via `jbi_vk_stats.work_budget` and `work_peak`; `test_depth_readback_work`: a depth read-back staying within a small work budget and matching `src/soft/`), depth export across scale changes whose device allocations or scaled pipelines fail in turn while keeping the old scale's depths (`test_depth_scale_faults`), edge/clipped/full-VRAM cases, CLUT snapshots in command order (including released-run slot wrap and queue hand-off in `test_released_snapshots`, and batched snapshot runs in `test_snapshot_runs`), self-sampling serial draws, released-run hazards, scaled triangle 64-bit/128-bit routes and exact line quotients (`test_scaled_routes`), perspective pipeline selection across every dispatch route (`test_persp_pipelines`), shared perspective segment ends (`test_persp_segments`), perspective divisions at their edges (`test_persp_divisions`), loads, copies, averaged `store`, `store_1x`, 15- and 24-bit scanout at every scale (`test_scanout_scales`), direct 15-bit-to-RGBA8 `scanout_rgba` compared in both alpha modes (opaque and mask) against widened software output across the 12 display-area fixtures (including banded scanout) while checking that 24-bit areas are declined, plus a separate fault test checking black output with the expected alpha after a backend failure, and multi-read-back banded scanout for 15-bit frames at `3x` and `8x` (`test_scanout_bands`; 24-bit packing reads the `1x` plane and fits in 1 MiB), stale tiles, `HIRES_REPLICATE`, thread reporting, scale-to-scale `configure`, released-vs-queued ordering, CPU tile- and bin-marking checks for every record kind (square bin sides `4`–`128` pixels where the grid fits at the tested scale — minimum `32` at `8x` — against brute force per pixel at `1x`–`8x`, including rectangles and fills in `test_rect_fill_bins`), checkpoints, zero undrawn primitives, device stats, fault-injected failure/teardown and read-back buffer growth/shrink/refusal paths (`test_readback_faults`) via `jitterbug_vk_faults`, and completion/read-back mark loss detection (`test_readback_mark`, `test_dropped_submission`); device compute test (`vk_wide`) of `src/vk/shaders/wide.glsl` against `src/raster/wide.h`, plus `tests/vk_persp.comp` checking `src/vk/shaders/persp.glsl` (`persp_at`, `persp_recip` including an exhaustive sweep over all `2^30` normalised `M'` values in `[2^30, 2^31)`, `persp_quot`, `persp_step`) and `src/vk/shaders/divide.glsl` (`floor_div_est` at its edges) against C; strict-C99 public-API forced, fallback, WebAssembly stub and device-selection tests (`api_backend_*`: missing loader, Emscripten stub under Node in `api_backend_stub`, missing driver, unmatched device, success with byte-identical pixels and host OOM with no fallback, device listing and selection by id/index/name and `JB_VULKAN_DEVICE` precedence in `api_backend_devices` and `api_backend_devices_env`, plus Linux `tests/vk_fake_loader.c` wrapping the real loader for zero devices, missing `shaderInt64`, a 5 MB `maxStorageBufferRange` limit on creation and `jb_set_scale`, and multi-device scenarios `api_backend_fake_devices_dup`, `rank`, `tie`, `capacity`, `unusable`, `dup`, `incomplete`, `unsettled`, `unrelated`, `vanish`, `no_destroy`); internal fault-injected `jb_vulkan` entry-point tests (`vk_entry`: release mismatch, host/device OOM, driver init failure, scaled-plane refusal, device loss — including `jb_vulkan_context_device` still answering after loss, and `test_depth_lost` covering device loss during `jb_set_depth_export` and queued before `jb_frame_depth` — dropped submissions reporting `JB_ERROR_DEVICE_LOST`, pipeline creation/shader-module faults in `test_pipelines`, and `jb_vulkan_devices` enumeration/instance faults in `test_devices`); and `jb-bench --backend vk --check` with and without `--depth` against the stored hashes (`jb_bench_check_vk`, `jb_bench_check_depth_vk`) |
| Backend parity | `parity_seed`, `parity_seed_scale3`, `parity_jbc`, `parity_jbc_2x`, `parity_fuzz_phase2`, `parity_fuzz_phase3`, `parity_fuzz_lines_rects`, `parity_fuzz_tex`, `parity_fuzz_all`, `parity_fuzz_all_3x`, `parity_fuzz_vram_3x`, `parity_fuzz_draw_3x`, `parity_broken_copy*`, `parity_dropped_fill`, `parity_merged_loads`, `parity_phantom_undrawn`, `parity_phantom_undrawn_reference`, `backend_phantom_undrawn`, `vk_force_undrawn`, `vk_force_undrawn_teardown`, `backend_broken_copy`, `parity_vk_missing`, `backend_vk_missing`, `parity_fuzz_phase2_vk`, `parity_fuzz_phase2_4t_vk`, `parity_seed_phase2_vk`, `parity_jbc_phase2_vk`, `parity_fuzz_phase3_vk`, `parity_fuzz_phase3_4t_vk`, `parity_seed_phase3_vk`, `parity_seed_phase3_4t_vk`, `parity_jbc_phase3_vk`, `parity_fuzz_phase4_vk`, `parity_fuzz_phase4_4t_vk`, `parity_fuzz_phase5_vk`, `parity_fuzz_phase5_4t_vk`, `parity_fuzz_lines_rects_vk`, `parity_fuzz_lines_rects_4t_vk`, `parity_fuzz_tex_vk`, `parity_fuzz_tex_4t_vk`, `parity_seed_phase4_vk`, `parity_seed_phase4_4t_vk`, `parity_jbc_vk`, `parity_jbc_4t_vk`, `seed_*_vk` (all 28 seed scenes), `checkpoint_vk`, `clut_cache_vk`, `gpu_smoke_vk`, `gpu_smoke_stub_vk`, `seed_fixes_vk`, `seed_rtt_vk`, `seed_sequence_vk`, `seed_sequence_1t_vk`, `seed_sequence_8t_vk`, `seed_scale3_vk`, `seed_scale4_vk`, `seed_scale8_vk`, `seed_multi_vk`, `parity_seed_vk`, `parity_seed_scale3_vk`, `parity_jbc_2x_vk`, `parity_fuzz_all_3x_vk`, `parity_fuzz_vram_<N>x_vk`, `parity_fuzz_vram_<N>x_stale_vk`, `parity_fuzz_vram_<N>x_4t_vk`, `parity_fuzz_vram_<N>x_stale_4t_vk` (N = 2, 3, 4, 8), `parity_fuzz_draw_<N>x_vk`, `parity_fuzz_draw_<N>x_4t_vk`, `parity_fuzz_draw_<N>x_int_vk`, `parity_vk_wide_<N>x`, `parity_vk_wide_<N>x_int` (N = 2 to 8), `parity_fuzz_mixed_<N>x_vk`, `parity_fuzz_mixed_<N>x_stale_vk`, `parity_fuzz_mixed_<N>x_4t_vk`, `parity_fuzz_mixed_<N>x_stale_4t_vk` (N = 2 to 8), `parity_lines_lp256_vk`, `parity_lines_3x_lp256_vk`, `parity_seed_lines_lp256_vk`, `parity_vk_phantom_undrawn`, `parity_vk_phantom_undrawn_reference`, `parity_depth`, `parity_depth_3x`, `parity_depth_<N>x_vk`, `parity_depth_<N>x_4t_vk` (N = 1, 2, 3, 4, 8), `parity_px_shared_1x_vk`, `parity_px_shared_3x_vk`, `parity_no_depth_share_1x_vk`, `parity_no_depth_share_3x_vk` | Byte-for-byte comparison between reference (`soft`, or `vk-wide` for `parity_vk_wide_*`) and candidate backends across seed traces, conformance lists and seeded fuzz streams; self-tests against deliberately broken software and Vulkan backends (`soft-broken-copy`, `soft-drop-last-fill`, `soft-merged-loads`, `soft-phantom-undrawn`, `vk-phantom-undrawn`, `JB_VK_FORCE_PHANTOM=1`); test-only Vulkan backend variants `vk-px-shared` (forcing GPU workgroup-memory pixels `PX_SHARED` on CPU devices such as lavapipe in `parity_px_shared_1x_vk` and `parity_px_shared_3x_vk`) and `vk-no-depth-share` (evaluating every triangle's depth independently without W-plane sharing in `parity_no_depth_share_1x_vk` and `parity_no_depth_share_3x_vk`); refusal when `vk` is requested without `jitterbug_vk`; full Vulkan parity across phases 2–6 (`1x`–`8x`, `exact_1x` on and off, 1 and 4 threads, every seed scene, every conformance list at `1x` and `2x` including `JB_FRAME_ALPHA_MASK` at the end, VRAM/draw/mixed fuzz streams including the `alpha` scanout feature, integer-vertex scaled draws, 64-bit vs forced-128-bit `vk-wide` triangle route checks, and lavapipe 256-bit line guards); depth export's planes and every scanout's depth as `jb_frame_depth` reads it (the fuzz feature `depth`: a window of 64 to 640 columns, untextured and textured triangles given depths, untextured triangles and single lines with depths of their own at any exponent, operations drawn far, fills, loads, copies, stores, scanouts wrapping at the plane's edges, checkpoints, stale tiles and scale changes) compared bit for bit with soft's at `1x`–`8x` on 1 and 4 threads; and every backend-selection test run in full on Vulkan (`seed_*_vk`, `seed_sequence*_vk`, `seed_scale*_vk`, `seed_multi_vk`, `seed_rtt_vk`, `checkpoint_vk`, `clut_cache_vk`, `gpu_smoke*_vk`, `seed_fixes_vk`) on lavapipe |
| Public API & geometry | `api_stream`, `api_errors`, `api_read`, `api_frame`, `api_frame_alpha`, `api_frame_alpha_vk`, `api_depth`, `api_depth_vk`, `depth_exact`, `frame_widen`, `api_robust`, `api_prim`, `api_vram`, `api_gte`, `api_options`, `api_gte_helpers`, `api_threads`, `api_draw_mode`, `placer`, `api_texture`, `font`, `api_draw2d`, `api_friendly`, `api_records`, `api_draw3d`, `geom_float`, `geom_pipeline`, `geom_subdiv`, `split_fuzz`, `friendly_scene`, `sprite_scene`, `draw3d_scene`, `*_duplicate`, `console_scene`, `console_scene_4t`, `friendly_scene_vk`, `sprite_scene_vk`, `draw3d_scene_vk`, `console_scene_vk`, `console_scene_4t_vk` | Every public API surface, error/allocator failure handling, depth export (`api_depth`, and forced-Vulkan `api_depth_vk`: lifecycle and errors, exact depths of camera-facing meshes and billboards in world units on both geometry paths (also with `z_far` at both ends of its exponent) and of console polygons the GTE projected, the 3D line's perspective-correct middle, pixels that write none (the mask check, transparent and blended texels of a semi-transparent primitive), copies, front and far classes (the friendly 2D draws cut by the splitter among them), widescreen switched, depth export toggled within a frame, the context's allocator failing in `jb_set_depth_export`, `jb_frame_depth` and `jb_set_scale` with everything kept, colours unchanged and the same depths at every thread count; `depth_exact`: `src/raster/depth.h`'s quotients against exact ones and its binary32 conversion against the host's correctly rounded one), coverage alpha (`api_frame_alpha` and forced-Vulkan `api_frame_alpha_vk`: 1x, 2x, 3x, 4x and 8x, 24-bit, disabled display, no allocation on switch, friendly cutout recipe, blended text and 16:9 clears), `jb_frame` 15-bit-to-RGBA8 widening (`frame_widen` in `tests/frame_widen.c`, checking `jbi_frame_rgba` in `src/api/display.c` against a scalar reference across all 65,536 16-bit VRAM words (BGR555 plus the mask bit) in both alpha modes, lengths 0–80 plus odd large lengths, misaligned starts and disabled display, run in every build with tests enabled so the WebAssembly SIMD path and scalar loop match byte for byte), VRAM placer against brute-force model, deterministic float maths, automatic mesh subdivision (`geom_subdiv` in `tests/geom_subdiv.c`: split counts against thresholds and the 4-level / 256-piece cap, endpoint-only edge metric across the near plane and in either order, matching shared-edge cuts with no T-junctions and exact areas on a grazing floor and closed boxes, piece bounds over seeded faces, per-piece culling with face buckets and out-of-frame rejection, and `jb_config`/`jb_set_subdivision`/`jb_mesh_draw` validation, refusals, precedence and full-frame handling; plus subdivision cases in `api_draw3d`: affine-only console-equivalence runs comparing exact pieces against console code into the face's bucket at 1x without precise vertices, selected 2x/3x precise runs, and fog in selected 1x/2x cases — comparing 1x VRAM on every frame while skipping the scaled comparison where the two outputs disagree on a piece's visibility; interior coverage checks excluding samples next to the outline; overlap checks allowing whole-pixel double-draws only within the padded bounds of thin pieces under 2 pixels thick, plus a separate 2x precise GTE sliver case capping model-space-rounding overlap at 184 pixels; and falling mean `|Δu| + |Δv|` texel error on a 1x grazing floor), screen-space polygon splitter invariants, stored-hash 2D/3D friendly scenes (including the five subdivided runs in `tests/draw3d_scene.txt` covering GTE and float paths at 1x, 2x and 3x with precise vertices and perspective-correct texturing, also run on Vulkan via `draw3d_scene_vk`) and the console-level scene (including every scale forced onto Vulkan via `tests/vk_force.c` in static builds) |
| Seed golden traces | `seed_00-*`..`seed_27-*`, `seed_sequence`, `seed_sequence_1t`, `seed_sequence_8t`, `seed_scale3*`, `seed_scale4*`, `seed_scale8*`, `seed_multi`, `api_golden`, `api_golden_scale3`, `api_golden_vk`, `api_golden_scale3_vk`, `seed_compare_*`, `seed_bless_source`, `seed_measure`, `seed_audit_compare` | 28 recorded scenes at 1x, 2x, 3x, 4x and 8x across thread counts and through the public API (including all 28 scenes forced onto Vulkan in static builds via `api_golden_vk`), plus re-blessing and audit self-tests |
| Conformance & GTE | `conformance_<name>`, `conformance_<name>_2x`, `conformance_<name>_3x`, `conformance_selftest`, `conformance_refuse_*`, `gte_test_all`, `gte_test_all_partial`, `gte_test_all_no_case` | 10 checked-in (13 with `JB_CONFORMANCE_FETCHED`) `ps1-tests` GPU programs against console dumps/logs at 1x and in the 1x VRAM of 2x/3x contexts, fixture-binding refusals, and 1150 console GTE cases |
| Determinism | `determinism_threads` | Random streams and `jb-bench` workloads (options off and on), plus queue floods and seed scenes (options off only), at 1x–3x across 1, 2, 3, 4, 8 and 16 threads and mid-stream thread changes against `tests/determinism_threads.txt` |
| Fuzzing & robustness | `fuzz_robust`, `line_clip`, `fuzz_files`, `fuzz_files_libfuzzer` | Crash/memory-safety fuzzing of GP0/GP1/API and `.jbt`/`.jbm` loaders, plus exact evaluation of clipped lines |
| Files & converters | `convert_*`, `jb_tex_*`, `jb_mesh_*`, `api_files` | Byte-for-byte pinned `jb-tex` and `jb-mesh` outputs, CLI refusals without leaks, and loader round trips |
| Examples | `first_light*`, `demo*`, `raylib_settings`, `raylib_settings_gl` | Stored frame hashes across threads (and with depth export: `first_light_depth`, `first_light_depth_4t`, `first_light_depth_vk` against `examples/first-light/expected-depth.txt`, frames and depths at 1x–8x; `demo_depth`, every demo run with depth export on giving its frames' stored hashes; `jb_bench_check_depth`, `jb_bench_check_depth_vk` likewise for the benchmark's), wasm modules (1 thread, and 4 threads in `first_light_web_module_4t` / `demo_web_module_4t` with `JB_WASM_THREADS=ON`) and runs at every scale forced onto Vulkan in static builds (`first_light_vk`, `first_light_4t_vk`, `demo_vk`, `demo_4t_vk`, `demo_gaps_*_vk`, `demo_fade_*_vk`, `demo_pier_vk`; `examples/demo/expected.txt` includes the `subdiv` run toggling `S`), asset/source determinism, demo gap/fade/pier checks (including subdivided runs `demo_gaps_1x_subdivide`, `demo_gaps_2x_precise_float_subdivide` and `demo_pier_subdivide`), headless CLI checks, `raylib-settings --self-test` (`raylib_settings`, covering subdivision, depth export including pixel/depth parity and `rs_view_make` camera matching alongside the other switches, and getting `--require-vulkan`, the `vk` label and the configured Vulkan test environment — lavapipe or `JB_VK_TEST_DEVICE`, with validation per `JB_VK_TEST_VALIDATION` — when Vulkan tests are configured), and `raylib-settings --gl-test` (`raylib_settings_gl`, checking real OpenGL composite pixels in a hidden window at 1x 4:3 and 2x 16:9 precise; skipped with exit status `77` when no display is available). `checks.raylib-settings` runs `raylib-settings --self-test --require-vulkan` on lavapipe with validation and `raylib-settings --gl-test` on Mesa's `llvmpipe` under `xvfb-run` |
| Hardware probe | `probe_sim_*`, `probe_host_*`, `probe_runner_*`, `probe_cli_*`, `probe_pty_*`, `probe_line_*`, `conformance_probe_*` | Loopback simulation of `probe.c` and `jbh_session.c`, fault/malformed/timeout handling, runner binding, PTY/TCP time limits and (once console results exist) real-console references |

## Seed traces and re-blessing

`tests/seed/` holds 28 traces (`00-fill_convention.jbt` through `27-persp_threads.jbt`) and golden PNGs originally captured from the test program of the software GPU that jitterbug's core was seeded from (an earlier private project), plus the hardware-conformance fixes documented in [tests/seed/CHANGES.md](../tests/seed/CHANGES.md). Their binary layout and replay rules are specified in [tests/seed/FORMAT.md](../tests/seed/FORMAT.md).

When a `seed_*` test fails, `test_seed_replay` writes `*.png.out` images into `build/tests/seed-out/` so you can inspect the visual difference.

### Legitimate re-blessing

Re-blessing is permitted **only** for a deliberate renderer fix that is intended to change pixels, backed by evidence (a console dump, or psx-spx where none exists). Never re-bless to make a compiler, thread count, optimisation level or refactoring pass.

As a narrow exception, a deliberate change to a non-console option with no hardware reference (such as perspective-correct texturing) may re-bless without console evidence, provided the evidence shows the change is confined and correct: an exact reference checking the new computation, a swap test showing the old implementation behind the new code reproduces every previous stored hash, every changed hash coming from an observation that includes the option's output, every run without the option remaining byte-identical, and an entry in [tests/seed/CHANGES.md](../tests/seed/CHANGES.md) with the measured sizes. Otherwise the console-evidence rule applies.

`test_seed_replay` refuses `--bless` and `--record-scale` directly into the source tree's `tests/seed/` (and `tests/seed/scaled/`). `seed_bless_source` exercises the `--bless` refusal, and `flake.nix` enforces via `noRebless` that no CTest entry in the library test builds re-blesses.

To measure and re-bless a deliberate fix:

```sh
# 1. Save the replayer from before your fix
cp build/tests/test_seed_replay build/test_seed_replay_before

# 2. Apply the fix and rebuild
nix develop -c cmake --build build

# 3. Measure every changed pixel across the 28-scene sequence at all affected scales
#    (default is the recorded 1x/2x scales and 3x; pass e.g. "1 3 4 8" to include 4x and 8x —
#    0.2.0's seed changes were at 8x only)
tools/seed-record/measure.sh build/test_seed_replay_before build/tests/test_seed_replay "1 3 4 8"

# 4. Verify every changed pixel lies within the fix's envelope,
#    then record the evidence and counts in tests/seed/CHANGES.md.

# 5. Re-bless tests/seed/
tools/seed-record/rebless.sh build
```

What each script does:

- **`tools/seed-record/measure.sh OLD NEW [SCALES]`** (default `SCALES="1 3"` for the recorded 1x/2x scales and 3x; pass all affected scales, e.g. `"1 3 4 8"`, as 0.2.0's changes were at 8x only): runs all 28 scenes in `tools/seed-record/scenes.txt` in sequence with both replayers (`--dump` and `--compare`) and prints a `DIFF` line for every capture whose VRAM differs (pixel count, bounding box, per-channel 5-bit delta range, pixels moving by more than 1 step, and mask-bit changes). Raw dumps stay in the scratch directory (`WORK` environment variable) for inspection. It fails if either replayer exits with anything other than 0 or 1, does not replay all 28 scenes, dumps a different image set, or misses any reference (`seed_compare_*` and `seed_measure` test these safeguards).
- **`tools/seed-record/rebless.sh BUILD`**: works on a copy of `tests/seed/` in its scratch directory (`WORK`), runs `test_seed_replay --bless` (rewriting only CAPTURE hashes, prelude start hashes, `STORE` pixels and `PRESENT` frames while preserving ops, preludes and standalone flags), encodes end-state `.raw` dumps to PNG with `tools/seed-record/vram2png.py --check`, regenerates `scaled/{3,4,8}x.txt` and 3x PNGs via `--record-scale`, verifies every scene alone and in sequence at recorded scales, 3x, 4x and 8x, and finally installs the verified directory by staging a checked copy beside `tests/seed/`, renaming the old `tests/seed/` aside and renaming the staged copy into place. If anything fails before the swap, `tests/seed/` is untouched; if the second rename fails, `rebless.sh` attempts to move the old directory back, and if rollback fails too it prints the backup path to restore by hand.
- **`tools/seed-record/seedcheck.c`**: standalone C99 trace reader written from [tests/seed/FORMAT.md](../tests/seed/FORMAT.md) alone (`cc -std=c99 -o seedcheck tools/seed-record/seedcheck.c`).

### Updating other stored hashes

If a deliberate renderer fix changes pixels in other stored-hash tests, inspect the diffs, record the cause in [tests/seed/CHANGES.md](../tests/seed/CHANGES.md), and update each affected file in the same commit:

- `tests/determinism_threads.txt`: check the header comment in `tests/determinism_threads.c` / run `test_determinism_threads --print`.
- `tests/friendly_scene.txt`, `tests/sprite_scene.txt`, `tests/draw3d_scene.txt`: run `test_<name> --print`.
- `tests/seed_rtt.c`: update the four hashes documented in the file.
- `tests/console_scene/expected.txt`: preserved baseline for the console-level scene; `test_console_scene --expect` prints the current hashes to update by hand if needed.
- `examples/first-light/expected.txt`: `nix develop -c cmake --build build --target first_light_record`.
- `examples/first-light/expected-depth.txt`: `nix develop -c cmake --build build --target first_light_depth_record`.
- `examples/demo/expected.txt`: `nix develop -c cmake --build build --target demo_record`.
- `tools/jb-bench/bench.c` (`checks[]`): run `jb-bench --check` and inspect the reported hashes.

### Polygon-interpolation audit (`tools/seed-record/audit/`)

The audit verifies pixel by pixel that the 1x triangle-interpolation fix logged in [tests/seed/CHANGES.md](../tests/seed/CHANGES.md) moved only pixels within its allowed envelope, failing closed on anything else:

```sh
nix develop -c tools/seed-record/audit/audit.sh [TREE]
```

`audit.sh` copies `TREE` (default: a temporary git worktree of `HEAD`) twice under `WORK` (needs ~3 GB of scratch space, cleaned up unless `KEEP=1`), applies `instrument.patch` to both and `old.patch` (pre-fix 1x triangle interpolation) to one, builds `test_seed_replay` in each, replays the 28-scene sequence on one thread with `JB_AUDIT=1` to capture the last 16 primitive events at every differing 1x pixel, and runs `compare.c`. Exit status `1` indicates pixels outside the envelope (up to 25 listed per reason); exit status `2` indicates invalid inputs. `tools/seed-record/audit/selftest.c` tests `compare.c` on synthetic captures in every build as `seed_audit_compare`.

What `compare.c` does not verify: that recorded texels match VRAM at the recorded coordinates, that coordinates/8-bit colours match the primitive's vertices (only movement between runs is bounded), that recorded primitive state flags match GP0 words, or scaled VRAM (which `old.patch` does not revert).

## Conformance tests and the recorder

`tests/conformance/` replays recorded command lists (`.jbc`, [tests/conformance/FORMAT.md](../tests/conformance/FORMAT.md)) of 13 `ps1-tests` GPU programs through the public API at 1x, and again in the 1x VRAM of 2x (4 threads) and 3x (3 threads) contexts. When a run fails a VRAM, check, read, wait or main-loop check, `conformance` writes `NAME.ours.png` into `build/tests/conformance/conformance-out/` (or `/2x`, `/3x`), and writes `NAME.diff.png` as well when a reference VRAM image exists (dump and probe fixtures; log-only fixtures have no reference image).

### Checked-in vs fetched-only programs

This repository never checks in lists or dumps containing third-party images (anything other than geometry, colours or pixels computed by the test program itself):

| Programs | Images loaded | Disposition |
|---|---|---|
| `triangle`, `quad`, `lines`, `transparency`, `uv-interpolation`, `clipping`, `texture-flip`, `clut-cache`, `mask-bit`, `gp0-e1` | None (textures/CLUTs are computed in code) | Checked in (`repo`) |
| `rectangles` | `lena.h` (`lena.tim`, 128 x 128 photograph crop) | Fetched-only (`fetched`) |
| `texture-overflow` | `lena.h` and `cube.h` (`cube.tim`, origin unrecorded) | Fetched-only (`fetched`) |
| `vram-to-vram-overlap` | PSn00bSDK debug font (`FntLoad`, MPL-2.0) | Fetched-only (`fetched`) |

See [third_party/ps1-tests/README.md](../third_party/ps1-tests/README.md) for licence details.

### How `tools/conformance-record` works

Each `ps1-tests` GPU program is a PSn00bSDK program. `tools/conformance-record/` fetches each program and its common GPU helper (`common/gpu.c` or `gpu.cpp`, `common/gpu.h`) from the `ps1-tests` commit that last changed its dump or log (`tools/conformance-record/programs.txt`; `mask-bit` is recorded from commit `79dfb13` and checked word-for-word against its log-era commit `d190785` via `jbc-words`), and compiles them unmodified on the host with Clang against a clean-room shim (`include/`, `src/`) written from psx-spx and observed PSn00bSDK behaviour (pinned at `b0659ad85b7aa6e74d2c3eac29281636a0c2bc5e`):

- **Clang-only hooks:** `-fsanitize-coverage=inline-8bit-counters,trace-loads,trace-stores` intercepts direct MMIO stores/loads on the mapped `1F801000h` page (`clut-cache`), `-finstrument-functions` records `CALL` annotations on `ps1-tests`' common library, and Clang's left-to-right argument evaluation matches `clipping`'s `rand()` colour order.
- **Determinism flags:** `-fsigned-char`, `-ftrivial-auto-var-init=zero`, `-fwrapv`, `-fno-strict-aliasing`, `-ffp-contract=off -O1`, and `-include include/jbrec_prelude.h`.
- **Uninitialised fields:** unset packet fields become `0` instead of console stack garbage. The only unset field reaching VRAM is the fourth vertex colour of `lines`' two Gouraud polylines, handled by `tests/conformance/lines.exclude` (64 pixels; see [docs/conformance.md](conformance.md)).
- **Main loop & checks:** recording stops at the fourth `VSync(0)` (frames 2, 3 and 4 must emit identical words; frame 2 becomes `LOOP`). For `mask-bit` and `gp0-e1`, each `assertEquals` becomes an `EXPECT` op matched in order against `psx.log`.
- **Unknowns recorded:** `ResetGraph` reads NTSC (GPUSTAT bit 20 = 0), unset stack bytes are 0, exact console build timing is not captured, and the upstream console model is unrecorded.

To regenerate the checked-in lists, dumps and logs:

```sh
tools/conformance-record/regen.sh           # from flake inputs (stage recorder edits first)
tools/conformance-record/regen.sh --local   # from local git clones (PS1_TESTS_REPO, PSN00BSDK_REPO)
```

`record.sh` records every program twice and requires byte-identical outputs. If a list or reference changes, update `WORDS`, `CHECKSUM` or `REFSUM` in `tests/conformance/fixtures.txt` from the generated `fixtures-identity.txt`. The `conformance-record` flake check enforces that all checked-in files and `fixtures.txt` match a fresh recording from pinned inputs and that no fetched-only program or PSn00bSDK file is checked in.

## Open-question lists and console probe results

### `tests/conformance/open/`

Seven small hand-built `.jbc` experiments (`tools/fuzz-diff/open_lists.c`, generated by `fuzz-diff open-lists DIR`) isolate rules where jitterbug and `psxstack` disagree and no `ps1-tests` dump decides (see [docs/conformance.md](conformance.md)). Four are **open** (neither dumps nor psx-spx specify the rule) and three are **confirmations** (psx-spx gives the direction jitterbug follows):

| List | Kind | Experiment | Reading VRAM |
|---|---|---|---|
| `offset-wrap` | open | White 16 x 8 control rect at `(8, 8)` with offset `0`; then offset `x = 1000` and red 1023 x 8 rect at vertex `(40, 100)` (`sum = 1040`) | Red at `x = 0..14`, rows `100..107` (120 px): 11-bit wrap (`-1008`, `psxstack`). Nothing there: unwrapped (jitterbug) |
| `quad-order` | confirmation | Opaque Gouraud quad with exact 12-bit gradients (doubled area 4096) and overlapping triangles: `v0=(164,112)` red, `v1=(100,96)` & `v2=(100,160)` green, `v3=(164,144)` blue | Blue in overlap: `v1 v2 v3` drawn last (psx-spx, jitterbug). Red: `v0 v1 v2` drawn last (`psxstack`) |
| `raw-gouraud-dither` | confirmation | Raw-textured Gouraud triangle (`GP0(35h)`) with constant texel `(21, 13, 6)` drawn at `(20, 20)` undithered and at offset `(64, 0)` dithered | Copies equal: raw is undithered (psx-spx, jitterbug). Second copy 1 step lower on negative dither entries: dithered (`psxstack`) |
| `dither-semi` | open | Over background `10`, equal-colour Gouraud triangle `(99, 99, 99)` dithered: opaque control at `(8, 8)`, mode 0 semi-transparent at `(72, 8)` | Semi-transparent `10` only at dither `-4`, else `11`: dither to 5 bits then blend (jitterbug). `10` at `-4, -3, -2`: blend in 8 bits then dither (`psxstack`) |
| `modulated-semi-quarter` | confirmation | Texels `t = 1..31` (bit 15 set) in mode 3 (`B + F/4`) over `8`: colour `(127, 100, 64)` on row 100, control colour `128` on row 102 | Row 100 = `8 + ((t*c/128)/4)`: quarter after modulation (psx-spx, jitterbug). `8 + ((t/4)*c/128)`: quarter before (`psxstack`, differs in 21 of 31 px) |
| `modulated-semi-saturate` | open | Same texels in mode 0 (`(B + F)/2`) over `8` with colour `255` on row 100 (`t * 255 / 128 > 31` for `t >= 17`) | `19` for all `t >= 17`: saturated before blend (jitterbug). Rising up to `31`: saturated after (`psxstack`) |
| `gouraud-texture-pairs` | open | Opaque, undithered Gouraud modulated triangle `(0,200)-(31,200)-(0,216)`, texel `31`, red `0` to `248` (8 per pixel) | Every pixel has its own ramp value (jitterbug). Pixel `2k+1 == 2k`: colour sampled per pixel pair (`psxstack`) |

`tests/conformance/open/fixtures.txt` records each list's size and FNV-1a checksum (`fuzz/NAME`, `PASSES=0`, `EXPECTS=0`). Every build runs all seven through the probe's host simulation (`probe_sim_open_*`, `probe_runner_open_*`), and `fuzz-diff play` confirms each separates jitterbug from `psxstack` solely on its single unknown.

### `tests/conformance/probe/`

No console has run the hardware probe yet, so `tests/conformance/probe/fixtures.txt` currently has no entries. Once console results are captured (see [docs/probe.md](probe.md)):

- Save `NAME.jbpr` (unchanged output of `jbprobe send --fixtures ...`) and `NAME.console.txt` (`jbprobe info NAME.jbpr` plus physical model number, mainboard revision, region, cable, date and operator).
- Add `NAME ps1-tests` or `NAME open` to `tests/conformance/probe/fixtures.txt`. CMake automatically adds `conformance_probe_NAME` comparing all 16 bits of VRAM, every read and every check against the console result, refusing non-console or unclean files.
- Never check in `.jbpr` files for the three fetched-only `ps1-tests` programs (`rectangles`, `texture-overflow`, `vram-to-vram-overlap`), because their VRAM contains the same third-party images.

## Differential fuzzing (`tools/fuzz-diff/`)

`tools/fuzz-diff` drives seeded `GP0` streams through both jitterbug and [psxstack](https://github.com/gascarcella/psxstack)'s `psyq/gpu.c` (MIT, pinned at `40071978ec43f76757a5e7fc5c89ee680bccd3bb` in `tools/fuzz-diff/pin.sh` and `flake.nix`; fetched at build time, never vendored). `psxstack` is an independent proxy matched against PCSX-Redux, **never** ground truth — console dumps and psx-spx always decide disagreements.

After every command (including prelude fills, background loads, state words and `GP0(01h)`), all 16 bits of all `1024 x 512` VRAM pixels and every `GPUREAD` word during `C0h` transfers are compared, and under `GP0(E6h)` bit 1 each side is checked independently to ensure no pixel with bit 15 set changed.

### Three modes

- **`strict`:** a subset of `GP0` constructed so none of the nine known rule differences (D1–D9: interpolation precision, Gouraud-textured pixel pairs, line/raw/flat-modulated dithering, dither-vs-blend order, modulated semi-transparent saturation/quartering, line rounding/clipping, quad triangle order, 11-bit offset wrap, and unmodelled rectangle flips/CLUT cache/overlapping copies) can fire. Any single-bit VRAM or `GPUREAD` difference, or any protected pixel write on either side, fails.
- **`bounded`:** arbitrary Gouraud untextured polygons (non-overlapping quads) and constant-texel textured polygons where D1 (12-bit truncated gradients vs exact plane) may cause up to 1 five-bit channel step difference per pixel. Each bounded polygon must leave VRAM identical outside its bounding box, write the exact same pixel footprint (measured by re-running the command with bit 15 cleared in the box and `E6h` bit 0 forced on), leave all protected pixels untouched, match mask bits, and stay within 1 channel step inside the box. The reference then syncs its box to jitterbug so subsequent commands start from identical VRAM (so bounded mode bounds single commands, not multi-command drift).
- **`run` (exploratory):** full generator with feature ablation and hypothesis labels (`rect-flip`, `offset-wrap`, `own-clut`, `copy-overlap`, `lines`, `colour-interp`, `uv-interp`, `quad-order`, `flat-texture-dither`, `raw-gouraud-dither`, `dither-semi`, `modulated-semi`) for triage only — never a pass criterion.

### Running `fuzz-diff` locally

```sh
nix develop -c cmake -S tools/fuzz-diff -B build-fuzz -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DPSXSTACK_DIR=<path-to-psxstack-checkout>
nix develop -c cmake --build build-fuzz

build-fuzz/fuzz-diff strict --seed 1 --streams 600
build-fuzz/fuzz-diff bounded --seed 1 --streams 200
build-fuzz/fuzz-diff repro 1 0 --mode strict --out repros
build-fuzz/fuzz-diff play repros/*.jbc
build-fuzz/fuzz-diff invariants
build-fuzz/fuzz-diff hash --streams 300 | diff - tools/fuzz-diff/hashes.txt
nix develop -c sh tools/fuzz-diff/selftest.sh <path-to-psxstack-checkout> build-fuzz/selftest
sh tools/fuzz-diff/cases.sh build-fuzz/fuzz-diff build-fuzz/cases
```

Set `FD_SHOW=x,y,w,h` to inspect pixels after `repro` or `words`, and pass `-DJB_SANITIZE=ON` to build jitterbug and `fuzz-diff` (not `psxstack`'s `gpu.c`) under ASan and UBSan.

### Self-tests and what `checks.fuzz-diff` runs

`checks.fuzz-diff` verifies:
1. Stream-generator determinism (`hash --streams 300` against `tools/fuzz-diff/hashes.txt`).
2. `strict` (seed 1, 600 streams), `bounded` (seed 1, 200 streams), `invariants` (synthetic mask-check invariant tests, including the case where both sides violate it identically), whole-stream transcript round trips (`repro --whole` + `play`), and `cases.sh`.
3. **Mutation self-test (`selftest.sh` / `mutate.sh`):** compiles ten temporary copies of jitterbug each injecting one deliberate bug (`line-clip`, `gouraud-tex`, `uv-varies`, `avg-up`, `outside-right`, `stray-above`, `near-drop`, `prelude-stray`, `read-last`, `mask-through`), verifying that each is caught by the exact expected mode (or `tests/line_clip.c` for `line-clip`, which `psxstack` cannot referee) and that its saved `.jbc` reproducer fails under `play`.
4. A sanitized build running `hash`, `strict` (100 streams), `bounded` (40 streams), `invariants`, `cases.sh` and 20 exploratory streams with shrinking.

On seed `20261121`, extended parallel runs executed 30,000 strict streams (2,991,080 drawing commands plus 810,008 transfers) and 10,000 bounded streams (1,196,784 polygons) with 0 failures.

### What differential fuzzing cannot check

Because `psxstack` differs from console dumps on several rules (verified by `fuzz-diff conformance`: it differs on `triangle`, `lines`, `uv-interpolation`, `texture-flip`, `clut-cache` and `vram-to-vram-overlap`), other tests cover what it cannot referee:
- Lines and line clipping: `lines` dump, `tests/rules.c`, `tests/line_clip.c`.
- Rectangle flips, CLUT cache, overlapping copies, exact interpolation: `tests/conformance/`, `tests/rules.c`, `tests/clut_cache.c`.
- Open questions: `tests/conformance/open/` (awaiting console probe runs).
- Crash safety on malformed GP0/GP1 streams: `tests/fuzz_robust.c` and `tests/api_robust.c`.

## Backend selection, Vulkan tests and the parity runner

### Selecting a backend (`JB_TEST_BACKEND`)

Tests built against `jb_test_backend` (`tests/backend_select.h`: `seed_replay`, `seed_multi`, `seed_rtt`, `seed_fixes`, `gpu_smoke`, `gpu_smoke_stub`, `checkpoint`, `clut_cache` and `test_parity`) choose their backend from `JB_TEST_BACKEND`. `clut_cache` is built from the library's sources (like `test_parity`) so it can create contexts on the chosen backend via `jbi_api_create`.

- `soft` (also when unset or empty): the software backend.
- `vk`: the Vulkan backend (`src/vk/`), when built (`JB_TEST_VK`). If the build has no Vulkan backend or creation fails, the test exits with status `2` rather than falling back to `soft` (`parity_vk_missing`, `backend_vk_missing`).
- `vk-wide`: the Vulkan backend with `jbi_vk_options.force_wide` (`FORCE_WIDE` shader specialisation), forcing every affine scaled triangle down the 128-bit route as the reference for checking the 64-bit scaled triangle route (`parity_vk_wide_<N>x`, `parity_vk_wide_<N>x_int`).
- Deliberately broken or phantom backends for self-testing the harness:
  - `soft-broken-copy`: flips the low red bit of the first destination pixel after every VRAM-to-VRAM copy (`parity_broken_copy`, `parity_broken_copy_seed`, `backend_broken_copy`).
  - `soft-drop-last-fill`: drops a held fill when finished by an explicit flush, proving queued work is flushed and checked at the end of a stream (`parity_dropped_fill`, threaded builds only).
  - `soft-merged-loads`: drops the first row of a load arriving straight after another load with no intervening operation (not even a raw read), proving batching-only faults are caught by the plain run (`parity_merged_loads` on `tests/parity/merged-loads.jbc`).
  - `soft-phantom-undrawn`: draws everything as `soft` does but, once given a primitive, reports one undrawn draw, proving `test_parity` and backend-selection runners fail a run with undrawn primitives (`parity_phantom_undrawn`, `parity_phantom_undrawn_reference`, `backend_phantom_undrawn`).
  - `vk-phantom-undrawn`: the Vulkan backend, drawing everything, that counts every rectangle among its undrawn primitives (`jbi_vk_options.phantom_rects`), proving the same guard on Vulkan's own counter (`parity_vk_phantom_undrawn`, `parity_vk_phantom_undrawn_reference`).

Any unknown name also exits with status `2`. If a backend leaves primitives undrawn (`jbi_vk_unsupported_draws`, read through `jbt_unsupported_draws`), the run fails rather than passing by luck: `test_parity` reports the input as differing, every other runner on the backend selection (`test_seed_replay`, and so `seed_multi` and the seed sequences, `seed_rtt`, `seed_fixes`, `gpu_smoke`, `gpu_smoke_stub`, `checkpoint`, `clut_cache`) prints `FAIL ... did not draw` and exits with status `1` (`jbt_destroy`, `jbt_note_undrawn`; `backend_phantom_undrawn` checks it), and `tests/vk_force.c` prints `jb_vk_force: N primitives not drawn on Vulkan` and exits with status `1`. `src/vk/` now draws every primitive at every scale (`1x`–`8x`), so nothing is left undrawn in normal runs; the phantom backends (`soft-phantom-undrawn`, `vk-phantom-undrawn`) and `JB_VK_FORCE_PHANTOM=1` keep the guards exercised.

Every backend-selection test now runs in full on Vulkan at every scale (`checkpoint_vk`, `clut_cache_vk`, `gpu_smoke_vk`, `gpu_smoke_stub_vk`, `seed_fixes_vk`, `seed_rtt_vk`, all 28 `seed_*_vk`, `seed_sequence*_vk`, `seed_scale3_vk`, `seed_scale4_vk`, `seed_scale8_vk` and `seed_multi_vk`):

- `test_checkpoint`, `test_clut_cache`, `test_gpu_smoke`, `test_gpu_smoke_stub` and `test_seed_fixes` still accept `--1x` to run only their 1x cases, though CTest no longer uses it now that `src/vk/` draws scaled passes.
- `test_seed_multi TRACE_DIR [SCENE SCENE]...` still accepts optional scene pairs (without `.jbt`); `seed_multi_vk` now runs `seed_multi`'s own default seven pairs (mixing 1x and 2x scenes, precise tables, perspective and multi-threaded runs) on two Vulkan contexts interleaved and concurrently on two threads. `seed_sequence_vk`, `seed_sequence_1t_vk` and `seed_sequence_8t_vk` replay all 28 seed scenes in sequence (as recorded and with 1 and 8 threads forced), and `seed_scale3_vk`, `seed_scale4_vk` and `seed_scale8_vk` replay the sequence against `tests/seed/scaled/`.

### Forced-Vulkan public API and example tests (`tests/vk_force.c`)

The stored-hash API scenes and the examples' headless runners compile against `<jitterbug.h>` alone, where `jb_create` defaults to a software context. `tests/vk_force.c` (static library `jb_vk_force`, linked with `-Wl,--wrap=jb_create -Wl,--wrap=jb_destroy`) intercepts `jb_create` and `jb_destroy` at link time so those programs run unchanged on Vulkan: every context, at any scale, is created through the real `jb_create` with `jb_config.backend = jb_vulkan` and `backend_fallback = 0` (checked via `jb_backend`), and `jb_set_scale` keeps the context on Vulkan. At exit it prints how many contexts were made on Vulkan and sums `jbi_vk_unsupported_draws` across destroyed and still-live contexts; if none was made on Vulkan it prints `jb_vk_force: no context on Vulkan` (failing CTest alongside any `Vulkan validation error`), and if any primitive was left undrawn it prints `jb_vk_force: N primitives not drawn on Vulkan` and exits with status `1` even when the program returned `0`. Setting `JB_VK_FORCE_PHANTOM=1` routes `jb_config.backend` through an entry point with `jbi_vk_options.phantom_rects` so `vk_force_undrawn` and `vk_force_undrawn_teardown` verify that guard with contexts both destroyed and left live.

`jb_vk_force` and its tests are omitted in shared-library builds (`BUILD_SHARED_LIBS=ON`), because the undrawn-primitive guard reads internal backend state that the shared library hides. In static builds with lavapipe (or `JB_VK_TEST_DEVICE`) they register every run at every scale of `friendly_scene_vk`, `sprite_scene_vk`, `draw3d_scene_vk`, `api_golden_vk` and `api_golden_scale3_vk` (all 28 seed scenes through the public API, as recorded and at 3x), `api_frame_alpha_vk`, `api_depth_vk` (`--short`), `console_scene_vk` and `console_scene_4t_vk`, `first_light_vk`, `first_light_4t_vk` and `first_light_depth_vk`, `jb_bench_check_vk` and `jb_bench_check_depth_vk` (which link `jitterbug_vk` directly via `jb_config.backend` and therefore also run in shared builds), and all of `examples/demo`: `demo_vk` and `demo_4t_vk` (including `tour`, which switches `1x -> 2x -> 4x -> 3x -> 1x`), `demo_gaps_*_vk` (1x and 2x in 4:3 and widescreen, 2x and 4x precise, both geometry paths), `demo_fade_1x_vk`, `demo_fade_2x_vk` and `demo_pier_vk`.

### CTest labels

| Label | Tests |
|---|---|
| `backend` | Every test that honours `JB_TEST_BACKEND` (including the `parity_*` and `*_vk` backend runs); e.g. `JB_TEST_BACKEND=vk ctest --test-dir build -L backend` |
| `parity` | All `test_parity` tests, including the `vk` parity and phantom-undrawn checks |
| `phase2` | Parity tests restricted to 1x transfers, fills, mask settings and scanout (`parity_fuzz_phase2`, `parity_fuzz_phase2_vk`, `parity_fuzz_phase2_4t_vk`, `parity_seed_phase2_vk`, `parity_jbc_phase2_vk`) |
| `phase3` | Parity tests and Vulkan seed replays adding 1x untextured triangles and mid-stream reconfiguration (`parity_fuzz_phase3`, `parity_fuzz_phase3_vk`, `parity_fuzz_phase3_4t_vk`, `parity_seed_phase3_vk`, `parity_seed_phase3_4t_vk`, `parity_jbc_phase3_vk`, `seed_00-fill_convention_vk`, `seed_01-shared_edges_vk`, `seed_02-gouraud_and_dither_vk`) |
| `phase4` | Parity tests and Vulkan seed replays covering all 1x drawing — lines, rectangles, textured triangles and rectangles, CLUT cache, perspective-correct texturing, every 1x conformance list and every 1x seed scene, on one thread and on four (`parity_fuzz_lines_rects`, `parity_fuzz_tex`, `parity_jbc`, `parity_fuzz_phase4_vk`, `parity_fuzz_phase4_4t_vk`, `parity_fuzz_lines_rects_vk`, `parity_fuzz_lines_rects_4t_vk`, `parity_fuzz_tex_vk`, `parity_fuzz_tex_4t_vk`, `parity_seed_phase4_vk`, `parity_seed_phase4_4t_vk`, `parity_jbc_vk`, `parity_jbc_4t_vk`, `seed_03-textures_vk`..`seed_08-transfers_and_order_vk`, `seed_10-scene_vk`, `seed_21-persp_floor_1x_vk`..`seed_23-persp_clamp_1x_vk`) |
| `phase5` | Parity tests adding 1x checkpoints (`parity_fuzz_all`, `parity_fuzz_phase5_vk`, `parity_fuzz_phase5_4t_vk`), `jb_bench_check_vk` and `jb_bench_check_depth_vk`, plus in static builds the forced-Vulkan public-API scenes and examples via `tests/vk_force.c` (`friendly_scene_vk`, `sprite_scene_vk`, `draw3d_scene_vk`, `api_golden_vk`, `api_golden_scale3_vk`, `api_frame_alpha_vk`, `api_depth_vk`, `console_scene_vk`, `console_scene_4t_vk`, `first_light_vk`, `first_light_4t_vk`, `first_light_depth_vk`, `demo_vk`, `demo_4t_vk`, `demo_gaps_*_vk`, `demo_fade_*_vk`, `demo_pier_vk`, also labelled `phase6`) |
| `phase6` | Scaled parity tests, the full Vulkan backend-selection matrix, the lavapipe 256-bit line guards and the forced-Vulkan scenes and examples: `parity_seed`, `parity_seed_scale3`, `parity_jbc_2x`, `parity_fuzz_all_3x`, `parity_fuzz_vram_3x`, `parity_fuzz_draw_3x`, `parity_fuzz_vram_<N>x*_vk` (`N` = 2, 3, 4, 8), `parity_fuzz_draw_<N>x*_vk` (`N` = 2..8, including `parity_fuzz_draw_<N>x_int_vk`), `parity_vk_wide_<N>x` and `parity_vk_wide_<N>x_int` (`N` = 2..8), `parity_fuzz_mixed_<N>x*_vk` (`N` = 2..8), `parity_lines_lp256_vk`, `parity_lines_3x_lp256_vk`, `parity_seed_lines_lp256_vk` (x86-64, `LP_NATIVE_VECTOR_WIDTH=256`), `parity_seed_vk`, `parity_seed_scale3_vk`, `parity_jbc_2x_vk`, `parity_fuzz_all_3x_vk`, the scaled `seed_*_vk` scenes (`11-hires_skip_1x`..`20-hires_threads`, `24-persp_floor_2x`..`27-persp_threads`), `checkpoint_vk`, `clut_cache_vk`, `gpu_smoke_vk`, `gpu_smoke_stub_vk`, `seed_fixes_vk`, `seed_rtt_vk`, `seed_sequence*_vk`, `seed_scale*_vk`, `seed_multi_vk`, `vk_force_undrawn`, `vk_force_undrawn_teardown`, `jb_bench_check_vk`, `jb_bench_check_depth_vk`, and the forced-Vulkan scenes and examples |
| `vk` | All Vulkan backend variants (via `JB_TEST_BACKEND=vk`, `tests/vk_force.c`, `jb-bench --backend vk`, or `raylib-settings --self-test --require-vulkan`): every `*_vk` test across `phase2`–`phase6` plus `parity_depth_<N>x_vk` and `parity_depth_<N>x_4t_vk` (`N` = 1, 2, 3, 4, 8; forced-Vulkan API/example tests omitted in shared-library builds), `parity_px_shared_1x_vk`, `parity_px_shared_3x_vk`, `parity_no_depth_share_1x_vk`, `parity_no_depth_share_3x_vk`, `parity_vk_wide_<N>x` and `parity_vk_wide_<N>x_int` (`N` = 2..8), `seed_09-display_24bit_vk`, `vk_force_undrawn`, `vk_force_undrawn_teardown`, `parity_vk_phantom_undrawn`, `parity_vk_phantom_undrawn_reference`, and `raylib_settings` (when the Vulkan test environment is configured, using lavapipe or `JB_VK_TEST_DEVICE` with validation per `JB_VK_TEST_VALIDATION`) |

### Vulkan test environment and validation

Under CTest, `vk_smoke`, `vk_backend`, `vk_wide` and the `vk`-labelled tests run against Mesa's software driver (unless `JB_VK_TEST_DEVICE` names another device: "Running the Vulkan tests on a GPU" below; `JB_LAVAPIPE_ICD`, setting `VK_DRIVER_FILES`, `VK_ICD_FILENAMES`, `VK_LOADER_LAYERS_DISABLE=~implicit~` and `tests/lsan.supp` for driver-internal leaks). Unless `JB_VK_TEST_VALIDATION=OFF`, when `JB_VK_LAYER_PATH` is set (or `VkLayer_khronos_validation.json` is found; required when `JB_VULKAN=ON` and `JB_LAVAPIPE_ICD` is set, or `JB_VK_TEST_VALIDATION=ON`), CTest sets `VK_ADD_LAYER_PATH` and enables Khronos' validation layer (`--validation` on `vk_backend` and `vk_wide`, `JB_VULKAN_VALIDATION=1` on the `vk`-labelled tests). Synchronisation validation is always enabled alongside it: via `VK_EXT_layer_settings` with both `validate_sync` and `syncval_shader_accesses_heuristic` (so the layer also checks compute shaders' storage-buffer reads and writes; a layer without that setting ignores it), or via `VK_EXT_validation_features` revision 4+ (which has no shader-access switch); a layer lacking both is refused with `JBI_VK_UNSUPPORTED`, and any `Vulkan validation error` fails the test. On x86-64, `parity_lines_lp256_vk`, `parity_lines_3x_lp256_vk` and `parity_seed_lines_lp256_vk` additionally set `LP_NATIVE_VECTOR_WIDTH=256` to guard against the Mesa 26.3 lavapipe 8-wide vector miscompile recorded in `tests/vk_miscompile/`. In `flake.nix`, `checks.raylib-settings` specifically runs `raylib-settings --self-test --require-vulkan` on lavapipe with Khronos' validation layer, followed by `raylib-settings --gl-test` on Mesa's `llvmpipe` under `xvfb-run`.

Three runtime environment variables configure `src/vk/loader.c`:

- `JB_VULKAN_DEVICE`: overridden by `jbi_vk_options.device` or a non-empty `jb_config.backend_device` (`backend_device` overrides only `JB_VULKAN_DEVICE`); otherwise overrides automatic device selection (discrete, integrated, virtual, CPU, then other, with ties going to the first usable device in loader order; see [docs/api.md](api.md#backends)). Checked in order: 32 hexadecimal digits (any case) match `jb_vulkan_device.id` (an id shared by two devices is refused as ambiguous); else decimal digits alone pick an index in the loader's device list; else a case-sensitive substring matches the first device whose name contains it. A forced device is the only one tried and fails with `JB_ERROR_UNSUPPORTED` (`JBI_VK_UNSUPPORTED`) if missing, ambiguous or unsuitable.
- `JB_VULKAN_VALIDATION`: set to `1` to enable `VK_LAYER_KHRONOS_validation` with synchronisation validation; validation is enabled whenever either `jbi_vk_options.validation` is set or `JB_VULKAN_VALIDATION=1` (messages go to the context log, or `stderr` if none is set; fails with `JB_ERROR_UNSUPPORTED` if the layer is absent).
- `JB_VULKAN_LOADER`: when `jbi_vk_options.loader` is `NULL`, overrides the Vulkan loader filename or path opened by `src/vk/dynlib.c` (read as UTF-16 with long-path support on Windows).

On Linux, `tests/vk_fake_loader.c` (`libjb_vk_fake_loader.so`, passed via `JB_VULKAN_LOADER`) wraps the real `libvulkan.so.1` so `api_backend_*` can test multi-device ranking, selection, limits and loader faults on a single-device host (backing synthetic handles with lavapipe where present, else the loader's first device):

- `JB_FAKE_VULKAN`: `no-devices` (`vkEnumeratePhysicalDevices` returns count `0` with `VK_SUCCESS`), `no-int64` (every device lacks `shaderInt64`), `storage=BYTES` (overrides `maxStorageBufferRange` to `BYTES`), or `no-destroy-instance` (`vkGetInstanceProcAddr` returns `NULL` for `vkDestroyInstance`, tested with LeakSanitizer disabled in `api_backend_fake_no_destroy`).
- `JB_FAKE_DEVICES`: comma-separated `TYPE:NAME:BYTE[:FLAGS]` list (up to 8 devices) replacing the real device list in order, where `TYPE` is `d` (discrete), `i` (integrated), `v` (virtual), `c` (CPU) or `o` (other); `NAME` is `deviceName`; `BYTE` is two hex digits repeated 16 times as `deviceUUID` (equal bytes create ambiguous duplicate ids); and optional `FLAGS` may contain `n` (lacks `shaderInt64`) and `h` (reports `2^28` queue families so a bounded allocator runs out of memory probing that device).
- `JB_FAKE_INCOMPLETE`: with `JB_FAKE_DEVICES` naming at least two fake devices, for each instance the first `K` enumerations (`K = atoi(JB_FAKE_INCOMPLETE)`) report one fewer device on the count query and return `VK_INCOMPLETE` on the fill (testing retries in `api_backend_fake_incomplete` and refusal when a list never settles in `api_backend_fake_unsettled`).
- `JB_FAKE_VANISH`: with `JB_FAKE_DEVICES`, tested by presence (`getenv("JB_FAKE_VANISH") != NULL`): returns `0` with `VK_SUCCESS` on the fill after the count query (if `JB_FAKE_INCOMPLETE` is also set with at least two fake devices, the count query is still subject to it; tested in `api_backend_fake_vanish`).

### Running the Vulkan tests on a GPU

The flake's checks and a default build run every Vulkan test on lavapipe. To run the same tests on a real device instead, configure a build with `JB_VK_TEST_DEVICE` (a CMake cache entry, or an environment variable of that name read when the build is configured). Its value is passed to the tests as `JB_VULKAN_DEVICE`: part of the device's name as `vulkaninfo --summary` prints it (case-sensitive), or its index in the loader's list (non-empty strings are checked, so index `0` works). Clearing `JB_LAVAPIPE_ICD` is optional, since the device switch takes precedence over it:

```sh
nix develop -c cmake -S . -B build-gpu -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DJB_TOOLS=ON -DJB_EXAMPLES=ON -DJB_VULKAN=ON -DJB_VK_TEST_DEVICE=RADV
nix develop -c cmake --build build-gpu
nix develop -c ctest --test-dir build-gpu -R '^vk_(smoke|wide|backend|entry)$|^api_backend_' --output-on-failure
nix develop -c ctest --test-dir build-gpu -L vk -j4 --output-on-failure
JB_TEST_BACKEND=vk nix develop -c ctest --test-dir build-gpu -L backend -j4 --output-on-failure
```

- `JB_VK_TEST_DEVICE`: `RADV` for AMD's Mesa driver, `Intel` (for example `Intel(R) Arc` or `Intel(R) UHD`) for Mesa's `anv`, `NVIDIA` for Nvidia's driver, or an index. `vk_smoke`, `vk_backend` and `api_backend_vulkan` check that they ran on the device it names (by name; for an index `api_backend_vulkan` checks any `"Vulkan: "` name).
- `JB_VK_TEST_ICD`: optionally, one driver manifest (`*_icd.*.json`) the tests load alone (`VK_DRIVER_FILES`), for example `/run/opengl-driver/share/vulkan/icd.d/radeon_icd.x86_64.json`, `intel_icd.x86_64.json` or Nvidia's `nvidia_icd.json`. It is empty by default, so the tests use the loader's own drivers (on NixOS, `/run/opengl-driver`), and the loader may log one line per driver it skips.
- `JB_VK_TEST_VALIDATION`: `AUTO` (default) uses Khronos' validation layer where it is found (`JB_VK_LAYER_PATH`, set by `nix develop`) and requires it only on lavapipe with `JB_VULKAN=ON`; `ON` requires it on any device; `OFF` runs without it (where the layer is not installed, or for timings: the layer's synchronisation validation makes a run several times slower).

The tests expect the same pixels on every device, so any failure on a GPU is a bug. Some are much slower on a GPU than on lavapipe: a self-sampling primitive is drawn serially by one invocation (historical 0.3.0 work-weight measurements on the integrated Radeon 610M recorded in `src/vk/draw.c` were around 0.4 µs a pixel at 1x and 1.3 µs in the scaled pass), so `vk_backend` keeps what it draws serially small (its perspective-correct extremes mostly through small clip windows, an eighth of VRAM at 8x, the budget-of-one runs on small primitives) and takes about 3 minutes on `radv` with validation, printing each part's time as it ends. Every command's work is counted and cut into submissions of bounded work (`src/vk/vk_state.h`, `JBI_VK_BATCH_WORK = 2^24`: serial draws by rows, and a row too long for one submission by its groups of eight pixels; a tiled primitive over too many bins by bins via `draw_bins_apart`; copies, loads, the scaled plane made and averaged stores by rows, resolves by tiles, a checkpoint's planes by bands; an uncut tiled `32x32` perspective-correct bin is `8,192` units in the scaled pass (down from `524,288` for an `8x` scaled tile) and `32,768` units at `1x`, and the largest uncut pieces overall are a `1x` load row at `8x` at `66,560` units and — tied at `65,536` units — a perspective-correct serial 8-pixel group (`1x` or scaled) and an `8x` stale-tile resolve, each under 1/250 of a submission); this work budget is intended to avoid GPU watchdog resets (such as `amdgpu` after 10 s or Windows after 2 s, `TdrDelay`), rather than to guarantee a specific submission duration (the weights in `src/vk/draw.c` and `src/vk/vk_state.h` were originally calibrated from historical 0.3.0 measurements on the integrated Radeon 610M). If a device is lost all the same, the backend fails with `VK_ERROR_DEVICE_LOST` (`jbi_vk_failure`, and `JB_ERROR_DEVICE_LOST` from `jb_check`) at the next submission, or as soon as a submission is found not to have run (radv's waits still succeed after amdgpu drops a lost context's work): each submission's last command writes its timeline value to a mark of its own, checked after the wait before its batch is reused and before anything is read back, and each readback writes one too (all marks zeroed at creation), so no pixels of a dropped submission are returned as drawn, and the kernel log (`journalctl -k`) names the process whose submission timed out (on Windows, the System event log's Display event 4101).

The parity fuzz can be run on the device directly, with the environment CTest would give it:

```sh
nix develop -c sh -c '
  export JB_VULKAN_DEVICE=RADV VK_ADD_LAYER_PATH="$JB_VK_LAYER_PATH" JB_VULKAN_VALIDATION=1
  build-gpu/tests/test_parity --backend vk --scale 8 --threads 4 --require-threads 4 \
    --exact-1x 0 fuzz 1 50 300 all,vram,precise,preload
'
```

#### Real-GPU results

- **AMD Radeon 610M (Linux, Mesa `radv`):** 0.6.2 (including depth export, the `PX_SHARED` workgroup-memory path and the depth-from-W-plane path) was verified on this GPU with targeted runs rather than the full matrix — `vk_backend` (3,006 checks), parity with `vk-px-shared` and `vk` across `all,depth,rescale`, and `jb-bench --backend vk --check` with depth off and on — alongside the full `ctest -L vk` run (177/177, including the four new parity tests) on Mesa lavapipe, and benchmarked in [docs/performance.md](performance.md#vulkan-performance-062) (0.6.0 depth export was also verified and benchmarked in [docs/performance.md](performance.md#depth-export-060)). Earlier, each change in the 0.3.2 phase passed the full Vulkan matrix (`ctest -L vk`, the device programs `vk_smoke`, `vk_wide`, `vk_backend`, `vk_entry`, `api_backend_*`, and `JB_TEST_BACKEND=vk -L backend`) with validation and synchronisation validation on both `radv` (Mesa 26.2.6) and lavapipe before landing; the final perspective change was rerun with `vk_wide` and `vk_backend` on both devices at `e158784`, and `jb-bench --backend vk --check` passed all 9 hashes on `radv`. An earlier 0.3.0 run of 1,760 parity fuzz streams (`all,vram,precise,preload`, `1x`/`2x`/`3x`/`4x`/`8x`, `exact_1x` on/off, 1 and 4 threads) also produced 0 differences, and the lavapipe miscompile shader does not reproduce on `radv`.
- **NVIDIA GeForce GTX 1050 Ti (Windows 10, driver `32.0.15.8278`, verified for 0.3.2 at `47e9c5a`; not yet rerun for 0.6.0 or 0.6.2):** on 2026-12-03, all 59/59 steps of `tools/windows/run.ps1 -Device NVIDIA` (0.3.2 Windows test package; MinGW-w64 GCC 16.2.0, UCRT, static, Release) passed with 0 differences. The unplugged laptop's battery ran out after step 53 (before the first run's TDR count was recorded), so the last 6 steps (`vk-seed-scale8`, `vk-first-light-1t`/`4t`, `vk-bench-check`, `bench-soft`, `bench-vk`) were rerun on mains power: 6/6 passed with 0 Display 4101 (TDR) events. `vk_wide` passed on both devices in that run's device list (NVIDIA and Intel). An earlier 0.3.0 run (`eb75596`) also passed 59/59 steps with 0 Display 4101 (TDR) events (before bounded submissions, 15 steps failed with Windows TDR resets).
- **Intel UHD Graphics 630 (Windows 10, driver `31.0.101.2145`, 0.3.0 run at `eb75596`, not rerun for 0.3.2, 0.6.0 or 0.6.2):** every correctness step that ran passed (32 parity runs with 0 differences, seed replays, `first-light`, `jb-bench --check`), with 0 TDR events; `vk_backend` hit the 20-minute step timeout before its slow parts were made ~10x faster, and benchmarks were not run. In the 0.3.2 Windows run above, `vk_wide` also passed on this device in that run's device list, but the matrix was not rerun on Intel UHD 630.
- **Software backend on Windows (MinGW UCRT build):** reproduces every stored hash both natively and under Wine.

### On Windows (`tools/windows`)

`nix build .#windows-vk-tests` (x86-64 hosts) gives `result/jitterbug-win/` and `result/jitterbug-win.zip`: the Windows build of `checks.windows` (MinGW-w64 GCC for the UCRT, `-ffp-contract=off`, CMake's Release, linked statically, so it needs only Windows 10 or later and its Vulkan driver's `vulkan-1.dll`, which `src/vk/dynlib.c` opens by its full path in the system directory (`GetSystemDirectoryW`, the loaded module's file checked with `GetModuleFileNameW`) and pins, as `RTLD_NODELETE` keeps `libvulkan` mapped; `JB_VULKAN_LOADER` is read as UTF-16 with long-path support), packaged by `tools/windows/package.sh`:

- `bin/`: `test_parity`, `test_vk_backend`, `test_vk_wide`, `test_seed_replay`, `test_checkpoint`, `test_gpu_smoke`, `jb-bench`, `first-light-headless` and `first-light-headless-vk` (`.exe`, all writing `stdout` unbuffered so a timed-out step keeps its log);
- `data/`: the seed traces with their golden images and `scaled/` references, the conformance lists `parity_jbc` plays (the fetched ones too, with their notices) and `examples/first-light/expected.txt`;
- `run.ps1`, `build-info.txt` (compiler, flags, commit) and `licenses/`.

On the Windows machine, with no validation layer needed (`-Validation` asks for one):

```powershell
Get-ChildItem -Recurse jitterbug-win | Unblock-File   # if it was downloaded through a browser
cd jitterbug-win
powershell -ExecutionPolicy Bypass -File run.ps1                 # lists the devices
powershell -ExecutionPolicy Bypass -File run.ps1 -Device NVIDIA  # runs the matrix on one
```

`-Device` is passed on as `JB_VULKAN_DEVICE` (a substring of the name, case-sensitive, or an index), and implicit layers (overlays) are off (`VK_LOADER_LAYERS_DISABLE=~implicit~`, as on Linux) unless `-KeepImplicitLayers` is given. The run plays the software renderer alone against the stored hashes first (seed sequences at 1x and at 3x, 4x and 8x, `gpu_smoke`, `checkpoint`, `first-light`, `jb-bench --check`), then on Vulkan (`JB_TEST_BACKEND=vk`): `vk_backend` (with `--expect-device` for a name), `vk_wide`, `gpu_smoke`, `checkpoint`, the parity fuzz at 1x, 2x, 3x, 4x and 8x with `exact_1x` on and off on one thread and four (every feature, with `vram`, `precise` and `preload` above 1x, its own seeds from 20001, which ctest's lavapipe runs do not play), the scaled pass's drawing streams at 2x to 8x, parity over the seed traces (1x, `--alone` on four threads, 3x, 8x) and the conformance lists (1x on one and four threads, 2x), the seed replays (as recorded, 1 and 8 threads forced, 3x, 4x, 8x) and `first-light-headless-vk` on one thread and four, and `jb-bench --backend vk --check`; and `jb-bench` at 1x, 2x, 4x and 8x on soft and on Vulkan. Each step writes `results/<device>-<time>/NN-step.log` (and any mismatch images under `out/`), and `summary.txt` there has every step's result and time, the pass and fail counts, the machine, the Display 4101 events (GPU resets, TDRs) the System log has from the run (each one a lost device, which the step then running must have failed with) and the bench tables. `-Quick` plays a quarter of the fuzz seeds without the 8x steps or the bench, `-SeedScale N` multiplies the fuzz seeds, `-Only REGEX` picks steps (failing with exit status 2 if nothing matches), and `-TimeoutMinutes` (20) stops a step that hangs and records the timeout in its log and summary.

Not on Windows yet: the POSIX-only probe CLI and pseudo-terminal tests (`jbprobe`, `probe_pty_*`, `probe_line_*`) and `context_lifecycle`'s Linux `/proc/self/task` thread count. Native MSVC (`cl.exe` 19.44, `/W4 /WX /fp:strict`, `JB_VULKAN=OFF`) was verified on Windows 10 at 0.3.1 with 331/331 tests passing (byte-identical hashes).

### The parity runner (`tests/parity.c`)

`test_parity` replays the same stream on a reference backend (`--reference`, default `soft`) and a candidate (`--backend`, default `JB_TEST_BACKEND` or `soft`), requiring byte-for-byte agreement on both raw VRAM planes (`read_raw`) and every returned value (stored pixels, `GPUREAD`/`GPUSTAT` words, scanout bytes, frames and return values). Alongside `soft` and `vk`, `tests/backend_select.c` registers test-only Vulkan variants: `vk-wide` (forcing the 128-bit scaled-triangle route), `vk-px-shared` (forcing `PX_SHARED` workgroup-memory pixels on CPU devices such as lavapipe, tested by `parity_px_shared_1x_vk` and `parity_px_shared_3x_vk`), `vk-no-depth-share` (forcing independent depth evaluation without W-plane sharing, tested by `parity_no_depth_share_1x_vk` and `parity_no_depth_share_3x_vk`), and `vk-phantom-undrawn` (self-test).

By default (`--run both`), each input is played twice:

- **`plain`:** compared only at the stream's own observation points (trace captures, stores, scanouts, `GPUREAD`/`GPUSTAT` reads, return values) and at the end, keeping natural batching intact.
- **`instrumented`:** also compares the raw planes before and after operations that can finish queued work or resolve stale tiles, before and after checkpoint begin and rollback, and at conformance pass boundaries. Frequent points (after seed GP0 commands and at conformance waits) are sampled (the first, every 256th, and for waits the last); pass `--exhaustive` to check every one.

Running both matters because reading raw planes makes a recording backend finish released work, which can split batches and hide batching-only faults (as `parity_merged_loads` demonstrates). When either run differs (and not because of undrawn primitives), `test_parity` replays the input in localising mode (`--per-op`, flushing queued work and comparing planes after every operation) unless `--no-localise` is given, printing a `LOCALISED` line naming the first diverging operation — or stating that the difference depends on batching if the per-operation replay agrees throughout.

Three input modes are supported:

- **`seed TRACE.jbt...`:** replays seed traces in sequence (or individually from their preludes with `--alone`), with optional `--scale S` and `--threads N`.
- **`jbc LIST.jbc...`:** replays conformance lists through the public API's internal factory entry point (`jbi_api_create`), with `--scale S`, `--threads N` and `--passes P` (default `3`), and at the end compares the full `JB_FRAME_ALPHA_MASK` frame between both backends, checks every pixel's `R`/`G`/`B` bytes against the opaque frame, and checks `A` against the read-back 1x VRAM mask bits at each scaled block's top-left pixel.
- **`fuzz FIRST LAST OPS FEATURES`:** generates seeded random streams for seeds `FIRST..LAST` of `OPS` operations each, restricted to a comma-separated list of features (`fill`, `load`, `store`, `copy`, `mask`, `scanout`, `tri`, `line`, `rect`, `tex`, `cache`, `config`, `checkpoint`, `stale`, `raw`, `rescale`, `blocks`, `precise`, `preload`, `alpha`, `depth`) or named sets (`phase2` = `fill,load,store,copy,mask,scanout`; `phase3` = `phase2,tri,config`; `phase4` = `phase3,line,rect,tex,cache`; `all` = `phase4,checkpoint`; `vram` = `phase2,checkpoint,config,stale,raw,rescale,blocks`, everything except primitives), with `--scale S`, `--threads N`, `--exact-1x 0|1` and `--require-threads N` (refusing to run unless both contexts actually run on `N` threads). `tri` emits untextured flat and Gouraud triangles and quads (equal-colour Gouraud included) across small, large, huge, coordinate-extreme and crowded hot-spot bursts, with semi-transparency, dithering, drawing areas (including one-pixel, empty and full-VRAM) and full 11-bit offsets; `line` emits flat and Gouraud lines and polylines (up to 8 vertices) across short, long (including over the 1023x511 limit), horizontal, vertical, diagonal, one-pixel, steep/shallow, coordinate-extreme, drawing-area-edge and crowded bursts, with the same drawing areas and offsets; `rect` emits untextured rectangles of every size (up to 1023x511 and empty) at coordinate extremes, drawing-area edges and crowded bursts, with the same drawing areas and offsets; `tex` emits textured triangles and rectangles — texturing only the shapes the stream names (only triangles when `tri` is listed without `rect`, only rectangles the other way round) — across 4-, 8- and 15-bit depths, raw and modulated, with texture windows, transparent/semi-transparent texel loads, a few stream-local CLUTs (at the hot spot and at `x = 1008`/`992` where 8-bit CLUTs wrap at `x = 1024`, with transfers landing on them), the hot spot's texture page for self-sampling, perspective-correct triangles via `jbi_gp0_subpixel` (extreme depths, affine fallback, custom attributes, one-pass draws, toggled perspective mapping and seeded spans), and (with `rect`) textured rectangles placed, sized and crowded like untextured ones, flipped in x/y and starting at `u = 0` or `255` (`256` when x-flipped); `cache` switches and clears the CLUT cache; `config` calls `jbi_configure` mid-stream with dithering default, off or on and occasionally switches between 1 and 4 threads (included in `phase3`, `phase4`, `all` and `vram`, not `phase2`); `checkpoint` begins a checkpoint (`jbi_checkpoint_begin`), lets other operations run inside it, and at later checkpoint ops mostly rolls back (followed in texturing streams by 1–3 textured ops naming the last texture page and CLUT generated before begin so the restored palette is exercised), or checks that nested `begin` and mid-checkpoint `jbi_configure`, `jbi_set_threads` and CLUT-cache changes are refused; a stream may also end inside an active checkpoint (rolled back or left active); `stale` marks random rectangles stale (`LOWRES_MARK`), resolves (`LOWRES_RESOLVE`, `VRAM_GET`) and switches `exact_1x` (refused inside a checkpoint); `raw` issues `POKE` (`write_raw`) of random pixels into either plane (making scaled blocks hold distinct pixels and planes diverge) and `HIRES_REPLICATE`, both outside checkpoints; `rescale` calls `jbi_configure` mid-stream to change scale (`1x`–`5x` and occasionally `8x`, refused inside a checkpoint), rebuilding the scaled plane from `1x` while `config` returns to the stream's scale; `blocks` (above `1x`, outside checkpoints) `POKE`s scaled blocks with distinct pixels and a top-left mask bit opposite the rest, then reads them back through `store` and (after marking stale) `store_1x`, testing averaging and resolve on mixed blocks; `depth` turns depth export on (a window of 64 to 640 columns by the seed) and compares the depth planes with the VRAM planes and every scanout's display area as `jb_frame_depth` reads it, giving untextured triangles depths by the console's rule and now and then, like single lines, depths of their own at an exponent of their own (`JBI_ZC_VERTS`), and drawing some operations far; `precise` gives every triangle, quad and single line sub-pixel positions via `jbi_gp0_subpixel` (used above `1x`), with a quarter of polygons as slivers of doubled area `1` in `1/256` pixels (requiring 128-bit scaled values) and occasional one-pass draws; `preload` creates contexts at `1x`, loads all of VRAM and configures to the stream's scale so the scaled plane holds texels and CLUTs even when the stream loads nothing more; `alpha` also widens every scanout through `jbi_frame_rgba`, picking `JB_FRAME_ALPHA_OPAQUE` or `JB_FRAME_ALPHA_MASK` from a separate seeded sequence (leaving the stream's operations unchanged), comparing both backends and checking the reference's `A` bytes against its scanout's mask bits (enabled on `parity_fuzz_phase2`, `parity_fuzz_vram_3x`, `parity_fuzz_phase2*_vk`, `parity_fuzz_vram_*_vk`, `parity_fuzz_mixed_*_vk` and `tools/windows/run.ps1`).

Running the Vulkan parity tests through CTest or directly:

```sh
nix develop -c ctest --test-dir build -L vk --output-on-failure
nix develop -c ctest --test-dir build -L phase6 --output-on-failure

# Directly inside nix develop (which sets JB_LAVAPIPE_ICD and JB_VK_LAYER_PATH):
nix develop -c sh -c '
  export VK_DRIVER_FILES="$JB_LAVAPIPE_ICD" VK_ADD_LAYER_PATH="$JB_VK_LAYER_PATH" \
         JB_VULKAN_VALIDATION=1
  build/tests/test_parity --backend vk fuzz 1 16 300 all
  build/tests/test_parity --backend vk --scale 3 --threads 4 --require-threads 4 \
    --exact-1x 0 fuzz 1001 1008 300 all,vram,precise,preload
  build/tests/test_parity --backend vk --passes 8 --scale 2 --threads 4 \
    jbc tests/conformance/*.jbc
  build/tests/test_parity --backend vk seed tests/seed/*.jbt
  build/tests/test_parity --backend vk --scale 3 seed tests/seed/*.jbt
'
```

## File, converter and loader tests

`tests/files/` pins `jb-tex` and `jb-mesh` outputs byte for byte across every platform and build:

- `tests/files/inputs/`: original PNG, OBJ/MTL and glTF/GLB inputs generated deterministically by `tests/files/make-inputs.py` (including deliberately malformed files).
- `tests/files/conversions.txt`: list of `jb-tex` and `jb-mesh` invocations run as `convert_<output>` tests via `tests/files/convert.cmake`.
- `tests/files/expected/`: pinned `.jbt` and `.jbm` files compared byte for byte, also used by `api_files` (loader round trips and frame hashes), `fuzz_files` (seeded mutation fuzzing under CTest), and `fuzz_files_libfuzzer` (when `-DJB_LIBFUZZER=ON` with Clang).
- `jb_tex_*` and `jb_mesh_*`: CLI refusal tests verifying exact exit status `1`, diagnostic text and zero sanitizer/leak reports.

After a deliberate change to a converter (or after running `python3 tests/files/make-inputs.py tests/files/inputs`), regenerate the expected files and inspect the diff:

```sh
nix develop -c cmake --build build
nix develop -c cmake -DBUILD="$PWD/build" -DREGEN=ON -P tests/files/convert.cmake
```

If rendered pixels from the test files change, `build/tests/test_api_files tests/files --print` prints the updated frame hashes and `--ppm PATH` writes frames for visual inspection.

## Package and install tests

`checks.package` and `checks.package-nix` verify what a downstream user gets from an installed jitterbug, using `tests/package/check.cmake`:

- **Tarball build and tests (`checks.package`, driven by `flake.nix`, not `check.cmake`):** unpacks the source release tarball, configures and builds it offline with CMake alone, and runs its CTest suite (without `JB_CONFORMANCE_FETCHED` and without `noRebless`).
- **Moved-install paths (`checks.package`, via `tests/package/check.cmake`):** installs jitterbug into a prefix, **moves** the prefix to verify relocatability, checks that installed files (`include/jitterbug.h`, `jitterbugConfig.cmake`, `jitterbugConfigVersion.cmake`, `jitterbugTargets.cmake`, `jitterbug.pc`, tools and licences under `share/licenses/jitterbug/`, plus `include/jitterbug_vk.h`, `jitterbugVulkanTargets.cmake`, `jitterbug_vk.pc` and `libjitterbug_vk` when `-DVULKAN=ON`, or none of them when `-DVULKAN=OFF`) are present and contain no build/source/original-prefix paths or internal targets (`jb_build_flags`, `jb_internal`, `jb_vk_internal`, `jb_vk_core`, `jitterbug_vk_faults`), verifies library dependencies with `tests/package/libdeps.cmake`, and verifies that removing `jitterbug_vk` breaks only lookups requesting `COMPONENTS vulkan` while core-only `find_package(jitterbug 0.6)` still succeeds, across separate paths:
  - **Native static and shared:** each tested with and without the Vulkan backend, with a relative layout and with `CMAKE_INSTALL_LIBDIR`, `INCLUDEDIR`, `BINDIR` and `DATADIR` given as absolute paths inside the prefix (installed via `cmake --install --prefix` and verified to write nothing into the originally configured prefix).
  - **`LIBDIR` equal to the prefix:** shared build only, locating the package with an explicit `jitterbug_DIR`.
  - **Trailing-slash `LIBDIR`:** static build only.
  - **WebAssembly (Emscripten):** built with `-DVULKAN=ON` (the WebAssembly `jitterbug_vk` stub, linking only `jitterbug::jitterbug`), testing `find_package` against the moved install plus a separate source-tree `add_subdirectory` consumer (running `consumer_vk` and `consumer_vk_cxx` under Node as the no-Vulkan path), with no `pkg-config`.
- **Consumers built and run in `checks.package`:**
  - `find_package(jitterbug 0.6)` (and `COMPONENTS vulkan` when enabled) against the moved install: `tests/package/consumer.c` (strict C99) and `consumer_cxx` (C++11), plus `consumer_vk.c` and `consumer_vk_cxx` (testing `jb_vulkan`, `jb_vulkan_devices` and `jb_vulkan_context_device`, run both with no Vulkan loader / on the WebAssembly stub and on lavapipe) when Vulkan is enabled.
  - `pkg-config` against the moved install (native builds only, not Emscripten): `tests/package/consumer.c` (and `consumer_vk.c` with `jitterbug_vk.pc` when Vulkan is enabled; `--static` for static builds, verifying `-lm` and `-ldl`).
  - `add_subdirectory` directly against the source tree (not the moved install): `tests/package/consumer.c` and `consumer_cxx` (plus `consumer_vk` and `consumer_vk_cxx` when Vulkan is enabled).
- **Existing Nix installs (`checks.package-nix`):** invokes `tests/package/check.cmake` with `-DPREFIX=... -DVULKAN=ON -DLOADER_DEFAULT=ON` on the flake's existing static (`packages.default`) and shared installs in place without moving them, verifying the installed files and running `find_package` and `pkg-config` consumers (including Vulkan consumers on lavapipe with `LD_LIBRARY_PATH` unset to prove `JB_VULKAN_LOADER_DEFAULT` finds the store's `vulkan-loader`).

Separately, `checks.sanitize` verifies that `cmake --install` on a `-DJB_SANITIZE=ON` build — both for the full build and for each tool directory (`tools/jb-tex`, `tools/jb-mesh`, `tools/jb-bench`) on its own — fails with an error before copying any files.
