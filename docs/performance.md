# Performance

[Current renderer comparison](#renderer-performance-after-0991) covers the changes since 0.99.1, including per-workload timings, example scenes and memory costs.

Frame times of the software renderer (natively on Linux x86-64, macOS arm64, Windows x86-64 and as `wasm32` under Node and in headless Chromium, single-threaded and threaded) and the Vulkan backend (`jitterbug_vk`), by internal scale and thread count. Measurements come from `jb-bench` ([docs/tools.md](tools.md)) and `examples/demo` drivers (`demo-headless`, the web page driver, and a wrapped timing driver). They are observations from test machines, not pass/fail tests: nothing in `ctest` or `nix flake check` asserts a frame rate. The desktop software tables and demo scene frame times below were measured on version 0.1.0 (while the machine carried other background work); the laptop tables were measured on an earlier pre-0.1 build before the conformance fixes and have not been re-measured; [Automatic polygon subdivision](#automatic-polygon-subdivision) was measured on 0.5.0; [WebAssembly (0.5.0 vs 0.5.1)](#webassembly-050-vs-051) compares 0.5.0 against 0.5.1 (with and without SIMD, plus the native effect on `jb-bench` and the demo); [WebAssembly threads (0.5.3)](#webassembly-threads-053) compares single-threaded and threaded WebAssembly across 1–8 threads (`examples/demo` under Node and headless Chromium 157, and `jb-bench` under Node); the [Vulkan backend](#vulkan-backend) section reports 0.4.0 against 0.4.1 on AMD `radv`, alongside the earlier 0.3.1 against `main` (`e158784`, the 0.3.2 code) comparison on AMD `radv` and 0.3.1 (`2997ae0`) against 0.3.2 (`47e9c5a`) on a Windows 10 laptop with an NVIDIA GeForce GTX 1050 Ti (not yet re-measured for 0.4.1 or 0.6.2); [Depth export (0.6.0)](#depth-export-060) compares 0.5.3 against 0.6.0 with depth export off and on (software, Vulkan `radv` and lavapipe); [Vulkan performance (0.6.2)](#vulkan-performance-062) compares 0.6.1 against 0.6.2 on AMD `radv` and Mesa lavapipe with depth export off and on; [Mesh geometry and frame widening on worker threads (0.8.2)](#mesh-geometry-and-frame-widening-on-worker-threads-082) compares 0.8.1 against 0.8.2 on `examples/demo` (software and Vulkan `radv`) and `jb-bench` (software); [Frames in flight (0.9.0)](#frames-in-flight-090) compares synchronous `jb_frame` against the opt-in `jb_frame_submit` / `jb_frame_get` loop on `radv`, lavapipe and software; [Apple M4 (macOS, MoltenVK, 0.9.2)](#apple-m4-macos-moltenvk-092) reports the first arm64 and macOS figures (software and Vulkan via MoltenVK, with depth export off and on and frames in flight); [Tiled work weights (Apple M4, after 0.9.3)](#tiled-work-weights-apple-m4-after-093) compares 0.9.3 against the fix for its `heavy` 1x anomaly on MoltenVK; and [Vector rows (after 0.99.0)](#vector-rows-after-0990) compares 0.99.0 against the software renderer's vector rows on x86-64, and [Geometry and set-up (after 0.99.0)](#geometry-and-set-up-after-0990) the work before the pixels with the build before it. [Wider software rows](#wider-software-rows) measures the further gain on a CPU with AVX-512. [Perspective rows and scaled Vulkan drawing](#perspective-rows-and-scaled-vulkan-drawing) covers the later changes.

> **Note (0.2.0 / 0.5.1 / 0.5.3):** the desktop tables below were measured on 0.1.0 (without WebAssembly SIMD or threads) and the laptop tables on a pre-0.1 build; neither has been re-measured as a full matrix since. Since 0.2.0, perspective-correct texturing uses exact integer arithmetic instead of `double` ([CHANGELOG.md](../CHANGELOG.md)). In a before/after `jb-bench` comparison of 0.1.2 against 0.2.0 with `options on` (which enables both `precise_vertices` and `perspective_correct`), frames took about 9–27% longer — for example, `heavy` 8x all threads 7.9 → 9.0 ms, `fill` 8x all threads 13.3 → 16.8 ms, and `first-light` 8x 1 thread 18.6 → 21.4 ms — while frames with `options off` were unchanged. For the most recent WebAssembly figures (0.5.1 and 0.5.3 — SIMD, no-SIMD, threaded, and the 2.1–7.2% single-threaded native speedup with options on in 0.5.1; not yet re-measured for 0.8.2), see [WebAssembly (0.5.0 vs 0.5.1)](#webassembly-050-vs-051) and [WebAssembly threads (0.5.3)](#webassembly-threads-053).

For the latest Apple M4 measurements, see [0.99.1 to 0.100.0](#0991-to-01000).

## What is measured

- **Whole frame cost:** elapsed time from the first call of a frame (`jb_gte_begin_frame`) until `jb_frame` returns the RGBA8 pixels — including the caller's GTE traffic, culling, ordering-table sorting and `jb_prim_*` calls. `jb_frame`'s own share (scanout and BGR555-to-RGBA8 conversion after workers finish) is timed separately.
- **Sampling and table format:** each `jb-bench` run plays 10 untimed warm-up frames followed by 120 timed frames in a fixed deterministic order (`frame k = (37k + 11) mod 360`), stopping early after 10 s once at least 30 frames have completed. The historical software tables below report `median (p10-p90) fps` from a single run; the [WebAssembly (0.5.0 vs 0.5.1)](#webassembly-050-vs-051) `jb-bench` figures report the minimum of per-run medians over interleaved rounds (3 rounds for wasm, 2 for native); and the [Vulkan backend](#vulkan-backend) tables report medians in ms per frame (from three interleaved rounds on Linux `radv`, and from `tools/windows/run.ps1`'s `jb-bench` steps on Windows 10 GTX 1050 Ti: `--frames 60 --warmup 5 --max-time 2`, single runs for software and 0.3.2, and the mean of two runs for 0.3.1).
- **Threads:** `1`, `2`, `4`, `8`, and `auto` (`threads = 0`, one per logical CPU up to 16). Threads are not pinned.
- **Options:** `off` is the console look (integer path); `on` enables both `precise_vertices` and `perspective_correct`.
- **Clock:** `CLOCK_MONOTONIC` on POSIX (`QueryPerformanceCounter` on Windows, `performance.now()` under Emscripten).

### Workloads

All three workloads are deterministic, integer-only, 320x240 double-buffered scenes using the public API (`jb-bench --stats` over frames 0–359 at 1x):

| Workload | Prims/frame (min–max) | Triangles | On screen | Textured 4/8/15-bit | Semi-transparent | Rects | Lines | px/tri | px/rect | Overdraw |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|
| `first-light` | 56 (55–57) | 11 | 11 | 30% / 49% / 21% | 19 | 31 | 20 | 8866 | 122.8 | 1.29 |
| `heavy` | 1674 (1542–1842) | 1428 | 1394 | 68% / 26% / 6% | 400 | 346 | 125 | 87 | 125.5 | 2.16 |
| `fill` | 4 (4–4) | 8 | 8 | 25% / 50% / 25% | 4 | 0 | 0 | 38400 | 0.0 | 4.00 |

("Prims" counts drawing commands, where a quad is one; overdraw is total covered pixels divided by 76,800, excluding the per-frame `jb_vram_fill` clear.)

- **`first-light`:** the console-level `first-light` scene (`tests/console_scene/scene.c`) — a light scene with a floor quad, lit cube, sprite, line ring and HUD panel.
- **`heavy`:** a synthetic flight over procedural terrain (`tools/jb-bench/heavy.c`) using GTE `RTPT`/`RTPS`/`NCLIP`/`AVSZ`/`NCCT`, a 1024-bucket ordering table, 4- and 8-bit Gouraud-textured terrain, semi-transparent palette-animated water, lit blocks, 15-bit backdrop, additive sprites, Gouraud lines and a HUD.
- **`fill`:** fill-rate worst case — four full-screen tilted Gouraud-textured semi-transparent quads (4-, 8- and 15-bit across all four blend modes), projected via the GTE so `precise_vertices` and `perspective_correct` apply.

## How to measure your own

To compare two builds, use [`tools/jb-bench/compare.sh`](tools.md#jb-bench) (about a minute). For the numbers themselves:

```sh
# Optimised native benchmark via Nix (Release, no -march)
nix build .#bench
result/bin/jb-bench --markdown          # full matrix (~10 minutes on a fast desktop)
result/bin/jb-bench --quick             # quick subset
result/bin/jb-bench --stats             # workload statistics only
result/bin/jb-bench --csv               # CSV output

# wasm32 under Node (single-threaded, scales 1-3 by default; SIMD enabled by default since 0.5.1)
nix build .#checks.x86_64-linux.wasm -o wasm-result
nix develop -c node wasm-result/jb-bench.js --markdown

# wasm32 with threads under Node (JB_WASM_THREADS=ON, defaults to threads 1,2,4,8,0 and scales 1-3)
nix build .#checks.x86_64-linux.wasm-threads -o wasm-threads-result
nix develop -c node wasm-threads-result/jb-bench.js --markdown

# wasm32 without SIMD (scalar fallback, JB_WASM_SIMD=OFF)
nix build .#checks.x86_64-linux.wasm-nosimd -o wasm-nosimd-result
nix develop -c node wasm-nosimd-result/jb-bench.js --markdown

# Plain CMake build (includes --backend vk when Vulkan headers and glslang are found)
cmake -S . -B build-rel -G Ninja -DCMAKE_BUILD_TYPE=Release -DJB_TOOLS=ON
cmake --build build-rel
build-rel/tools/jb-bench/jb-bench
build-rel/tools/jb-bench/jb-bench --backend vk   # Vulkan backend (select GPU with JB_VULKAN_DEVICE)
```

Note that `packages.bench` (`nix build .#bench`) builds with `JB_VULKAN=OFF`; `packages.default` (`nix build`, `result/bin/jb-bench`) includes `--backend vk`. See [docs/tools.md](tools.md#jb-bench) for all `jb-bench` options.

## Desktop (AMD Ryzen 7 7700X)

- **CPU:** AMD Ryzen 7 7700X (8 cores, 16 logical CPUs online, boost up to 5.58 GHz, 32 MB L3), `amd-pstate-epp` (`powersave`, EPP `balance_performance`, boost on), 32 GB RAM.
- **OS & builds:** Linux 6.18.56 (NixOS), x86-64, jitterbug 0.1.0. Native: `nix build .#bench` (`packages.bench`, Release, Clang 21.1.8, `-O3 -DNDEBUG -ffp-contract=off`, no `-march`, standard Nix hardening). Wasm: the 0.1.0 `checks.x86_64-linux.wasm` build of `jb-bench.js` (Release, Emscripten 6.0.9, Clang 22.1.8, `-O3 -DNDEBUG`, single-threaded, measured without SIMD — since 0.5.1 `checks.wasm` builds with SIMD and `checks.wasm-nosimd` is the no-SIMD build) under Node.
- **Background load:** measured while the machine was running other work on 16 logical CPUs — 1-minute load average 5.21 before / 3.98 after the native run, and 3.98 before / 3.40 after the wasm run (roughly 3–4 during measurement). Multi-threaded runs are sensitive to competing CPU load because workers spin briefly before sleeping, which can inflate 8- and 16-thread medians on sub-millisecond configurations (for example `fill` 1x at 8 threads) and widen p90 tails at higher thread counts.
- **Hardening check:** an earlier check on this machine comparing the Nix-hardened binary against an unhardened Clang Release build over 36 configurations gave a median ratio of 1.008 (range 0.98–1.04; one outlier of 1.11 on `fill` 8x 16 threads).

### Native — `first-light`, options off (console)

| Scale | 1 thread | 2 threads | 4 threads | 8 threads | auto (16) |
|---|---|---|---|---|---|
| 1x | 0.32 (0.31-0.32) 3154 | 0.18 (0.18-0.19) 5499 | 0.11 (0.11-0.12) 9007 | 0.07 (0.07-0.08) 13709 | 0.08 (0.08-0.09) 12222 |
| 2x | 1.08 (1.03-1.12) 924 | 0.60 (0.58-0.62) 1659 | 0.36 (0.35-0.38) 2769 | 0.24 (0.23-0.25) 4110 | 0.24 (0.23-0.25) 4199 |
| 3x | 1.97 (1.87-2.04) 507 | 1.12 (1.07-1.57) 894 | 0.67 (0.64-0.71) 1490 | 0.47 (0.45-0.62) 2129 | 0.45 (0.43-0.46) 2245 |
| 4x | 3.18 (3.01-3.30) 314 | 1.80 (1.72-1.86) 554 | 1.08 (1.03-1.12) 926 | 0.72 (0.70-0.75) 1383 | 0.73 (0.70-0.75) 1372 |
| 6x | 6.65 (6.26-6.95) 150 | 3.80 (3.59-3.93) 263 | 2.28 (2.17-2.49) 438 | 1.54 (1.47-2.16) 650 | 1.51 (1.46-1.56) 663 |
| 8x | 12.16 (11.34-12.70) 82 | 6.80 (6.43-7.23) 147 | 4.46 (4.21-4.82) 224 | 3.11 (2.92-3.58) 322 | 2.99 (2.82-3.26) 335 |

### Native — `first-light`, options on (precise + perspective)

| Scale | 1 thread | 2 threads | 4 threads | 8 threads | auto (16) |
|---|---|---|---|---|---|
| 1x | 0.53 (0.52-0.54) 1890 | 0.29 (0.28-0.30) 3449 | 0.18 (0.17-0.19) 5559 | 0.11 (0.11-0.12) 8853 | 0.12 (0.11-0.14) 8230 |
| 2x | 1.55 (1.51-1.61) 643 | 0.84 (0.81-0.87) 1185 | 0.49 (0.47-0.51) 2051 | 0.32 (0.31-0.33) 3128 | 0.30 (0.29-0.31) 3344 |
| 3x | 2.98 (2.86-3.08) 336 | 1.62 (1.56-1.67) 618 | 0.94 (0.90-0.98) 1064 | 0.63 (0.60-0.74) 1590 | 0.55 (0.54-0.56) 1817 |
| 4x | 4.90 (4.70-5.06) 204 | 2.68 (2.59-2.77) 373 | 1.53 (1.48-1.58) 654 | 0.97 (0.94-1.00) 1034 | 0.89 (0.86-0.93) 1124 |
| 6x | 10.46 (10.00-10.81) 96 | 5.70 (5.49-5.90) 175 | 3.28 (3.15-3.50) 305 | 2.06 (2.00-2.13) 485 | 1.84 (1.80-1.96) 543 |
| 8x | 18.80 (17.92-19.38) 53 | 10.42 (9.98-10.79) 96 | 6.12 (5.81-6.58) 163 | 4.05 (3.86-4.49) 247 | 3.68 (3.40-4.03) 271 |

### Native — `heavy`, options off (console)

| Scale | 1 thread | 2 threads | 4 threads | 8 threads | auto (16) |
|---|---|---|---|---|---|
| 1x | 1.06 (1.01-1.11) 942 | 0.83 (0.79-0.86) 1212 | 0.64 (0.61-0.67) 1555 | 0.58 (0.55-0.61) 1720 | 0.66 (0.59-0.75) 1518 |
| 2x | 3.94 (3.73-4.12) 254 | 2.36 (2.25-2.49) 423 | 1.55 (1.46-1.64) 647 | 1.09 (1.01-1.34) 915 | 1.12 (1.06-1.20) 891 |
| 3x | 6.91 (6.52-7.21) 145 | 3.96 (3.76-4.14) 252 | 2.37 (2.26-2.48) 422 | 1.62 (1.54-1.88) 619 | 1.57 (1.51-1.74) 638 |
| 4x | 10.81 (10.19-11.30) 92 | 5.98 (5.68-6.26) 167 | 3.50 (3.33-3.66) 285 | 2.36 (2.21-3.22) 423 | 2.22 (2.09-2.39) 451 |
| 6x | 21.23 (19.97-22.15) 47 | 11.52 (10.85-11.99) 87 | 6.65 (6.27-6.94) 150 | 4.02 (3.84-4.21) 249 | 3.92 (3.74-4.24) 255 |
| 8x | 36.27 (34.29-37.88) 28 | 19.52 (18.39-20.56) 51 | 11.21 (10.66-11.77) 89 | 7.08 (6.54-9.88) 141 | 6.84 (6.54-7.27) 146 |

### Native — `heavy`, options on (precise + perspective)

| Scale | 1 thread | 2 threads | 4 threads | 8 threads | auto (16) |
|---|---|---|---|---|---|
| 1x | 1.62 (1.54-1.70) 617 | 1.17 (1.11-1.22) 855 | 0.90 (0.85-0.96) 1106 | 0.88 (0.80-0.95) 1141 | 0.83 (0.76-0.91) 1203 |
| 2x | 4.80 (4.54-5.00) 209 | 2.85 (2.72-2.98) 351 | 1.89 (1.78-2.04) 530 | 1.30 (1.21-1.53) 771 | 1.32 (1.25-1.39) 756 |
| 3x | 8.61 (8.16-9.01) 116 | 4.90 (4.64-5.13) 204 | 2.97 (2.79-3.43) 336 | 1.97 (1.88-2.28) 508 | 1.82 (1.74-1.96) 548 |
| 4x | 13.69 (12.84-14.32) 73 | 7.54 (7.11-7.88) 133 | 4.41 (4.15-4.75) 227 | 2.88 (2.70-3.85) 348 | 2.57 (2.43-2.96) 390 |
| 6x | 28.15 (26.34-29.46) 36 | 15.02 (14.04-15.75) 67 | 8.54 (8.00-8.92) 117 | 5.12 (4.82-5.41) 195 | 4.55 (4.34-5.00) 220 |
| 8x | 48.13 (44.92-50.26) 21 | 25.45 (23.95-26.61) 39 | 14.76 (13.77-15.67) 68 | 8.76 (8.25-11.37) 114 | 7.93 (7.44-8.91) 126 |

### Native — `fill`, options off (console)

| Scale | 1 thread | 2 threads | 4 threads | 8 threads | auto (16) |
|---|---|---|---|---|---|
| 1x | 1.28 (1.28-1.30) 778 | 0.70 (0.70-0.73) 1419 | 0.37 (0.37-0.47) 2691 | 0.28 (0.20-0.34) 3594 | 0.19 (0.19-0.19) 5328 |
| 2x | 4.98 (4.96-5.01) 201 | 2.57 (2.56-2.59) 388 | 1.41 (1.40-1.44) 708 | 0.76 (0.76-1.24) 1307 | 0.74 (0.73-0.74) 1354 |
| 3x | 9.36 (9.33-9.40) 107 | 4.89 (4.87-4.91) 205 | 2.66 (2.64-2.70) 376 | 1.46 (1.45-1.47) 686 | 1.40 (1.39-1.41) 714 |
| 4x | 15.26 (15.17-15.34) 66 | 7.83 (7.81-7.87) 128 | 4.15 (4.13-4.17) 241 | 2.40 (2.39-4.03) 416 | 2.33 (2.32-2.34) 429 |
| 6x | 32.15 (31.99-32.51) 31 | 16.68 (16.56-17.76) 60 | 8.98 (8.92-9.32) 111 | 5.08 (5.04-7.96) 197 | 4.95 (4.93-6.53) 202 |
| 8x | 56.49 (56.20-56.87) 18 | 29.05 (28.87-29.61) 34 | 15.67 (15.50-16.18) 64 | 8.93 (8.64-9.12) 112 | 8.85 (8.52-9.52) 113 |

### Native — `fill`, options on (precise + perspective)

| Scale | 1 thread | 2 threads | 4 threads | 8 threads | auto (16) |
|---|---|---|---|---|---|
| 1x | 2.85 (2.83-2.87) 351 | 1.53 (1.52-1.54) 654 | 0.79 (0.78-0.91) 1266 | 0.42 (0.41-0.42) 2408 | 0.31 (0.31-0.32) 3189 |
| 2x | 8.19 (8.16-8.23) 122 | 4.18 (4.16-4.20) 239 | 2.30 (2.27-2.64) 435 | 1.22 (1.21-1.23) 820 | 1.00 (0.99-1.00) 1002 |
| 3x | 16.50 (16.44-16.59) 61 | 8.53 (8.51-8.57) 117 | 4.61 (4.59-4.67) 217 | 2.47 (2.45-2.50) 405 | 1.99 (1.98-2.13) 502 |
| 4x | 28.05 (27.94-28.20) 36 | 14.20 (14.15-14.24) 70 | 7.42 (7.39-7.52) 135 | 4.21 (4.17-5.79) 238 | 3.36 (3.35-3.59) 297 |
| 6x | 61.00 (60.76-61.20) 16 | 30.82 (30.74-30.94) 32 | 16.62 (16.38-17.30) 60 | 9.24 (9.08-12.63) 108 | 7.28 (7.23-9.20) 137 |
| 8x | 106.85 (106.52-107.21) 9 | 54.43 (54.25-55.18) 18 | 28.88 (28.53-29.46) 35 | 15.60 (15.39-18.19) 64 | 13.01 (12.55-14.91) 77 |

### `jb_frame` scanout share (desktop)

In 0.1.0, `jb_frame` ran serially on the calling thread and wrote 19.7 MB of RGBA at 8x (320x240) (since 0.8.2, the software backend widens shown 15-bit frames straight from its VRAM plane and shares widening of eligible runs of at least `2^20` shown BGR555 pixels (`1` Mpx) across multiple available workers; see [Mesh geometry and frame widening on worker threads (0.8.2)](#mesh-geometry-and-frame-widening-on-worker-threads-082)). Historical 0.1.0 median `jb_frame` time and share of the frame on `heavy`, options off:

| Scale | 1 thread | auto (16) |
|---|---:|---:|
| 1x | 0.02 ms (2%) | 0.02 ms (3%) |
| 2x | 0.07 ms (2%) | 0.07 ms (6%) |
| 3x | 0.16 ms (2%) | 0.17 ms (11%) |
| 4x | 0.28 ms (3%) | 0.30 ms (13%) |
| 6x | 0.65 ms (3%) | 0.66 ms (17%) |
| 8x | 1.36 ms (4%) | 1.34 ms (20%) |

On the lighter `first-light` workload (options off, auto (16)), `jb_frame` reaches 44% of the frame at 8x (1.33 ms out of 2.99 ms). (Vectorising `jb_frame`'s in-place 16-to-32-bit widening in disjoint halves originally cut `jb_frame` by ~5x, from 6.11 ms down to 1.18 ms at 8x on an idle machine, making whole 16-thread frames 1.8x faster at 4x and 8x; all tables above include this optimisation.)

### `wasm32` under Node (desktop, 0.1.0, without SIMD), 1 thread

| Workload | Options | 1x | 2x | 3x |
|---|---|---|---|---|
| `first-light` | off | 0.51 (0.50-0.52) 1949 | 1.77 (1.72-1.84) 566 | 3.35 (3.25-3.43) 298 |
| `first-light` | on | 0.75 (0.74-0.77) 1327 | 2.29 (2.24-2.36) 436 | 4.57 (4.43-4.69) 219 |
| `heavy` | off | 1.38 (1.33-1.43) 723 | 5.03 (4.79-5.20) 199 | 8.96 (8.53-9.31) 112 |
| `heavy` | on | 2.16 (2.04-2.24) 464 | 6.14 (5.81-6.37) 163 | 11.07 (10.48-11.51) 90 |
| `fill` | off | 1.82 (1.82-1.84) 548 | 6.75 (6.74-6.77) 148 | 12.85 (12.77-12.90) 78 |
| `fill` | on | 3.62 (3.61-3.63) 276 | 10.66 (10.64-10.69) 94 | 21.53 (21.49-21.57) 46 |

In that 0.1.0 wasm build (before 0.2.0's exact integer perspective texturing and 0.5.1's WebAssembly SIMD), `jb_frame` took 0.12 / 0.41 / 0.92 ms at 1x / 2x / 3x (0.93 ms on `fill` with options on at 3x), and single-threaded wasm was ~1.3x slower than native on `heavy` (`heavy` off: 1.30x at 1x, 1.28x at 2x, 1.30x at 3x; 1.27–1.42x on `fill`, and 1.42–1.70x on `first-light`, where the unvectorised `jb_frame` scanout was a larger share of the frame). Canvas upload (`putImageData`) is not included. See [WebAssembly (0.5.0 vs 0.5.1)](#webassembly-050-vs-051) for the 0.5.1 SIMD and no-SIMD figures (and build `checks.wasm-nosimd` to measure the scalar fallback directly).

## Laptop (Intel Core i5-8250U)

> **Note:** these laptop figures were measured on an earlier pre-0.1 build before the conformance fixes (CLUT cache and 12-bit polygon/line interpolation) and have not been re-measured on 0.1.0. Based on the desktop re-measurement, expect scaled integer-path times (2x–8x, options off) to be roughly 6–8% higher on 0.1.0, with 1x and float-option timings largely unchanged.

A 2017 laptop running native and wasm builds of that earlier revision:

- **CPU:** Intel Core i5-8250U (4 cores, 8 threads, 1.6 GHz base, turbo to 3.4 GHz, 6 MB L3), `intel_pstate` (`powersave`, EPP `balance_performance`, turbo on), mains power.
- **OS & runtime:** Linux 6.18.60 (NixOS), x86-64; Node 24.22.2. Machine idle during measurement. `auto` is 8 threads here.

### Native — `heavy`, options off (console)

| Scale | 1 thread | 2 threads | 4 threads | 8 threads | auto (8) |
|---|---|---|---|---|---|
| 1x | 2.52 (2.41-2.64) 397 | 2.05 (1.95-2.22) 487 | 1.79 (1.58-2.12) 559 | 1.78 (1.67-1.92) 560 | 1.72 (1.61-1.92) 581 |
| 2x | 8.52 (8.10-8.93) 117 | 5.37 (5.09-5.70) 186 | 3.58 (3.39-3.79) 280 | 3.26 (3.10-3.50) 306 | 3.26 (3.09-3.50) 307 |
| 3x | 14.70 (13.89-15.45) 68 | 8.67 (8.21-9.12) 115 | 5.41 (5.11-8.08) 185 | 4.98 (4.72-5.45) 201 | 4.99 (4.70-5.39) 200 |
| 4x | 23.17 (21.87-24.23) 43 | 13.67 (12.94-14.31) 73 | 7.81 (7.39-8.29) 128 | 7.53 (7.06-7.89) 133 | 7.47 (7.03-7.90) 134 |
| 6x | 44.43 (41.93-46.07) 23 | 25.49 (24.11-26.71) 39 | 15.97 (14.26-16.63) 63 | 13.91 (13.16-15.49) 72 | 13.86 (13.13-15.59) 72 |
| 8x | 73.42 (69.80-76.86) 14 | 42.35 (40.25-44.11) 24 | 25.56 (24.28-26.51) 39 | 23.75 (22.89-24.97) 42 | 24.02 (22.99-25.27) 42 |

### Native — `heavy`, options on (precise + perspective)

| Scale | 1 thread | 2 threads | 4 threads | 8 threads | auto (8) |
|---|---|---|---|---|---|
| 1x | 4.32 (4.05-4.48) 231 | 3.11 (2.92-3.27) 322 | 2.41 (2.21-3.00) 414 | 2.35 (2.21-2.52) 425 | 2.39 (2.29-2.63) 418 |
| 2x | 11.56 (10.79-12.00) 87 | 7.01 (6.61-7.33) 143 | 4.65 (4.35-6.41) 215 | 4.17 (3.99-4.56) 240 | 4.22 (3.93-4.60) 237 |
| 3x | 20.62 (19.26-21.49) 48 | 12.11 (11.33-12.60) 83 | 7.08 (6.73-7.44) 141 | 6.50 (6.14-6.84) 154 | 6.56 (6.17-7.04) 152 |
| 4x | 32.85 (30.64-34.12) 30 | 18.79 (17.64-19.54) 53 | 10.76 (10.08-11.85) 93 | 9.89 (9.33-10.51) 101 | 9.91 (9.32-10.35) 101 |
| 6x | 65.07 (60.72-67.93) 15 | 36.26 (33.83-37.77) 28 | 21.96 (20.73-23.08) 46 | 19.76 (18.85-20.73) 51 | 19.86 (18.89-20.89) 50 |
| 8x | 108.78 (101.92-112.74) 9 | 60.44 (57.07-62.78) 17 | 36.49 (34.49-37.90) 27 | 32.87 (31.11-34.88) 30 | 32.79 (31.12-34.16) 30 |

### Native — `first-light` and `fill`, options off

| Workload | Scale | 1 thread | 2 threads | 4 threads | 8 threads |
|---|---|---|---|---|---|
| `first-light` | 1x | 0.70 (0.68-0.71) 1434 | 0.40 (0.39-0.41) 2489 | 0.25 (0.24-0.25) 4054 | 0.25 (0.24-0.25) 4026 |
| `first-light` | 2x | 2.27 (2.19-2.35) 441 | 1.28 (1.23-1.31) 782 | 0.81 (0.76-1.28) 1235 | 0.79 (0.76-0.82) 1271 |
| `first-light` | 4x | 6.72 (6.38-6.96) 149 | 4.03 (3.87-4.17) 248 | 2.63 (2.54-2.72) 380 | 2.67 (2.56-2.84) 374 |
| `first-light` | 8x | 26.19 (24.77-27.05) 38 | 15.74 (14.96-16.59) 64 | 10.76 (10.41-11.10) 93 | 10.79 (10.44-11.24) 93 |
| `fill` | 1x | 2.87 (2.86-2.87) 349 | 1.56 (1.52-1.63) 639 | 0.81 (0.81-1.02) 1229 | 0.74 (0.73-0.74) 1357 |
| `fill` | 2x | 10.47 (10.34-10.67) 95 | 5.47 (5.40-5.57) 183 | 3.01 (2.95-3.08) 332 | 2.84 (2.79-3.11) 352 |
| `fill` | 4x | 33.47 (32.90-33.82) 30 | 17.74 (17.44-18.06) 56 | 9.16 (9.05-9.33) 109 | 9.14 (8.86-10.23) 109 |
| `fill` | 8x | 121.10 (120.91-122.05) 8 | 64.05 (63.81-65.39) 16 | 35.37 (35.07-36.22) 28 | 33.94 (33.48-38.68) 29 |

With options on, `fill` on the laptop takes 64.3 / 33.1 / 17.5 / 16.2 ms at 4x (1 / 2 / 4 / 8 threads) and 244.9 / 126.1 / 67.2 / 58.9 ms at 8x. `jb_frame` takes 0.04 / 0.17 / 0.4–0.5 / 0.8–1.2 / 2.2–3.1 / 4.2–5.3 ms at 1x / 2x / 3x / 4x / 6x / 8x.

### `wasm32` under Node (laptop, pre-0.1, without SIMD), 1 thread

| Workload | Options | 1x | 2x | 3x |
|---|---|---|---|---|
| `first-light` | off | 1.05 (1.02-1.06) 953 | 3.80 (3.68-4.01) 263 | 7.26 (7.08-7.44) 138 |
| `first-light` | on | 2.02 (1.98-2.07) 495 | 5.87 (5.71-6.02) 170 | 11.92 (11.63-12.27) 84 |
| `heavy` | off | 3.04 (2.92-3.19) 329 | 12.29 (11.57-12.75) 81 | 21.27 (20.07-22.12) 47 |
| `heavy` | on | 5.57 (5.23-5.83) 180 | 16.33 (15.36-17.04) 61 | 29.98 (28.32-31.44) 33 |
| `fill` | off | 3.97 (3.97-3.98) 252 | 14.75 (14.69-14.87) 68 | 28.05 (27.71-28.60) 36 |
| `fill` | on | 11.28 (11.17-11.29) 89 | 29.22 (29.15-29.38) 34 | 60.38 (60.20-60.90) 17 |

`jb_frame` in wasm on the laptop takes 0.23 / 0.76 / 1.75 ms at 1x / 2x / 3x.

## Cost of the conformance fixes

The 0.1.0 desktop tables above include all conformance fixes ([docs/conformance.md](conformance.md)): the CLUT cache, 12-bit polygon and line interpolation, and the scaled triangle set-up's fast 64-bit path with a 128-bit fallback for very thin slivers (`tests/hires_wide.c`). Comparing the 0.1.0 desktop re-measurement against the earlier pre-fix desktop baseline (bearing in mind the 0.1.0 run carried a background load average of roughly 3–4 on 16 logical CPUs, which mostly affects 8- and 16-thread medians and p90 tails):

- **Scaled console path (`options off`, 2x–8x, native):** `heavy` moved up by roughly 6–8% on 1–4 threads (for example, 4x 1 thread `10.07` → `10.81` ms, +7.3%; 4x 4 threads `3.26` → `3.50` ms, +7.4%; 8x 1 thread `33.79` → `36.27` ms, +7.3%), and `first-light` by 3–8% on 1 thread (`3.00` → `3.18` ms at 4x, `11.23` → `12.16` ms at 8x).
- **1x native, `fill`, float options (`options on`) and `wasm32`:** effectively unchanged within noise. `heavy` at 1x on 1 thread moved from `1.07` to `1.06` ms; `heavy` with options on at 2x–8x moved by +0.6–1.8% on 1–2 threads; `fill` with options off was flat to ~2% faster (`57.49` → `56.49` ms at 8x on 1 thread); and single-threaded `wasm32` under Node was flat to ~4% faster (`heavy` off at 2x `5.25` → `5.03` ms, 3x `9.15` → `8.96` ms).

Two isolated before-and-after measurements taken on the desktop when the fixes landed explain that split:

- **CLUT cache (`heavy`, options off, Clang Release, two runs each):**

| Revision | 1 thread, 1x | 4 threads, 1x | 1 thread, 4x | 4 threads, 4x |
|---|---|---|---|---|
| Before CLUT cache | 1.05, 1.05 ms | 0.62, 0.62 ms | 9.86, 9.88 ms | 3.18, 3.18 ms |
| With CLUT cache | 1.05, 1.07 ms | 0.64, 0.64 ms | 9.53, 9.59 ms | 3.15, 3.14 ms |

  Within run-to-run noise at 1x and roughly 3% faster at 4x on 1 thread (cached palettes eliminate CLUT tile hazards).

- **12-bit polygon interpolation (first implementation, GCC Release, options off, 4x):** `heavy` moved from 9.92 to 10.75 ms (+8.4%) on 1 thread and 3.25 to 3.51 ms (+8.0%) on 4 threads; `first-light` moved from 3.47 to 3.54 ms (+2.0%) on 1 thread and 1.17 to 1.20 ms (+2.6%) on 4 threads; 1x was unchanged (1.09 ms). Even with the 64-bit fast path for ordinary scaled triangles in 0.1.0, the 12-bit interpolation accounts for the ~6–8% net increase on scaled integer `heavy` frames.

## Demo scene frame times (0.1.0)

Measured on 0.1.0 with `demo-headless` (CMake Release, Clang; wasm built without SIMD) over the full 2,768-frame archipelago loop (~10,400 terrain triangles submitted to the GTE per frame from ~80 chunks, plus sea, pier, lighthouse, stones, trees, sky and haze) on the Ryzen 7 7700X desktop shared with other builds (observations measured under background load; see [examples/demo/README.md](../examples/demo/README.md), the 0.5.0 vs 0.5.1 WebAssembly demo comparison [below](#webassembly-050-vs-051), and the 0.8.2 native software and Vulkan demo comparison [below](#mesh-geometry-and-frame-widening-on-worker-threads-082)):

| Scale | 1 thread | 16 threads | `wasm32`, Node, 1 thread |
|---|---:|---:|---:|
| 1x (320x240) | 4.7 ms | 4.4 ms | 6.4 ms |
| 2x (640x480) | 8.7 ms | 6.0 ms | 11.4 ms |
| 3x (960x720) | — | — | 16.7 ms |
| 4x (1280x960) | 18.7 ms | 10.0 ms | 23.9 ms |

## Automatic polygon subdivision

Measured on an x86-64 Linux desktop (Release builds, 0.5.0). Every piece not conservatively rejected outside the view is projected on its own, and every piece that survives culling is lit and recorded; only recorded pieces use the frame's record budget (`jb_config.max_primitives`, library default `8,192`), so tighter thresholds trade more records and CPU geometry time for less affine texture wobble.

### Affine wobble vs threshold

Mean `|Δu| + |Δv|` texel error against perspective-correct texturing over pixels covered in both images of the single 1x grazing textured floor fixture (`tests/api_draw3d.c`, GTE path; the float path is nearly identical):

| Threshold | Mean `|Δu| + |Δv|` error | Records |
|---|---:|---:|
| Off (`0`) | 50.8 | 16 |
| 256 px | 10.7 | 22 |
| 128 px | 1.4 | 35 |
| 64 px | 1.05 | 52 |
| 32 px | 0.99 | 93 |
| 16 px | 0.98 | 163 |

On this fixture, below about 16 px the 16-pieces-per-edge cap (4 halvings) limits further gains.

### Cost on `examples/demo`

Recorded primitives across the full 2,768-frame demo loop (`examples/demo` itself runs with `jb_config.max_primitives = 32,768`, above the library default of `8,192`):

| Threshold | Mean records | Peak records | Notes |
|---|---:|---:|---|
| Off (`0`) | 5,471 | 7,068 | Default |
| 32 px | 5,724 | 7,391 | Demo's `S` key (`+4.6%` mean records; about `+19%` CPU time in Release on 1 thread) |
| 16 px | 7,300 | 9,594 | Peak exceeds the library default `max_primitives` (`8,192`; within the demo's `32,768`) |
| 8 px | 13,554 | 18,756 | Exceeds the library default `max_primitives` (`8,192`; within the demo's `32,768`) |

## WebAssembly (0.5.0 vs 0.5.1)

0.5.1 enables fixed-width WebAssembly SIMD by default (`JB_WASM_SIMD=ON`, `-msimd128`), widens `jb_frame`'s 15-bit scanout eight pixels a step with `<wasm_simd128.h>`, replaces three hot 128-bit operations (`hstep` division, `jbi_persp_quot` variable shift, and small-difference `orient()` determinants in `src/geom/split.c`) with exact forms that avoid 128-bit compiler-rt library calls on those hot paths, and turns power-of-two perspective piece-step divisions into shifts. Pixels, records and stored hashes are unchanged (both wasm configurations pass the stored-hash tests that apply to them).

- **Machine & load:** AMD Ryzen 7 7700X, Linux 6.18.66, Node 24.22.2, on a shared machine carrying a load average of about 5–6 throughout, so these are observations rather than exact figures.
- **Builds:** Local builds using the flake's compiler and SIMD settings, without the fetched conformance fixtures. Wasm: Emscripten 6.0.9 (Clang 22.1.8), Release, `-O3 -DNDEBUG -ffp-contract=off` (`JB_WASM_SIMD=ON` vs `OFF`). Native: Clang 21.1.8, Release, no `-march`. To measure the scalar WebAssembly fallback yourself, use `checks.wasm-nosimd`.
- **Method:** `jb-bench` figures are the minimum of per-run medians over interleaved runs (3 rounds for wasm, 2 for native, default 120 frames after 10 warm-up). The demo is timed by a driver that calls `dm_web_draw` the way the web page does, with console switches, after 20 warm-up frames: at 3x, the mean of two interleaved 2,768-frame runs' means for every build (0.5.0, 0.5.1 SIMD, 0.5.1 without SIMD and native); at 1x, 2x and 4x, one 1,384-frame run per build sampling every second frame. Canvas upload (`putImageData`) is not included.

### Wasm `jb-bench`, 1 thread, ms/frame

Each cell is `0.5.0` / `0.5.1 SIMD` / `0.5.1 without SIMD`:

| Workload | Options | 1x | 2x | 3x |
|---|---|---|---|---|
| `first-light` | off | 0.53 / 0.39 / 0.53 | 1.88 / 1.31 / 1.87 | 3.73 / 2.42 / 3.70 |
| `first-light` | on | 1.08 / 0.80 / 0.95 | 3.04 / 2.23 / 2.81 | 6.17 / 4.45 / 5.66 |
| `heavy` | off | 1.46 / 1.26 / 1.45 | 5.66 / 4.78 / 5.53 | 9.99 / 8.43 / 9.87 |
| `heavy` | on | 3.68 / 3.05 / 3.33 | 9.90 / 8.10 / 8.85 | 17.34 / 14.36 / 15.65 |
| `fill` | off | 1.90 / 1.49 / 1.90 | 7.10 / 5.95 / 7.15 | 13.49 / 11.28 / 13.46 |
| `fill` | on | 5.59 / 4.20 / 4.72 | 14.57 / 11.50 / 13.06 | 30.19 / 23.56 / 26.73 |

On `first-light` with options off, `jb_frame` alone drops from `0.13` → `0.03` ms at 1x, `0.43` → `0.11` ms at 2x and `1.02` → `0.27` ms at 3x with SIMD (remaining `0.13` / `0.43` / `1.01` ms without SIMD).

### Demo under Node, mean ms/frame

Each cell is `0.5.0` / `0.5.1 SIMD` / `0.5.1 without SIMD` (at 3x, mean of two 2,768-frame runs' means; at 1x, 2x and 4x, one 1,384-frame run per build sampling every second frame):

| Scale | Mean ms/frame |
|---|---|
| 1x | 7.27 / 6.74 / 6.85 |
| 2x | 12.89 / 11.14 / 11.81 |
| 3x | 17.45 (median 17.30) / 15.04 (median 14.85) / 16.57 (median 16.48) |
| 4x | 23.51 / 20.06 / 22.48 |

The older `16.7` ms at 3x figure in the 0.1.0 table above came from a different run; the comparable 0.5.0 figure on this machine is `17.45` ms (two runs' means: `17.46` and `17.43` ms).

### Native effect (0.5.0 vs 0.5.1)

The exact integer rewrites also help native perspective-correct rendering:

- **Demo at 3x, 1 thread:** unchanged (`12.77` → `12.72` ms, mean of two 2,768-frame runs' means: `12.72`/`12.81` before, `12.68`/`12.75` after).
- **`jb-bench` (1x, 2x, 3x, 4x and 8x):** unchanged within noise with options off. With options on, 1-thread rows are **2.1–7.2% faster** across every workload and scale (for example, `fill` on, 8x, 1 thread: `122.3` → `115.2` ms; `heavy` on, 3x, 1 thread: `10.48` → `10.14` ms); `auto`-thread rows are mixed within noise on the loaded machine (ranging from `2.9%` slower to `7.8%` faster, including three small `first-light` regressions at 1x–3x).

### Profile, limits and browser requirement

- **Where time goes (demo, 3x):** rasterising takes about 60% of the frame and geometry about 31%. The top functions are the scaled span loops (the top three `hspan_*` functions take about 34%, and all `hspan_*` functions about 36%) and `run_worker`. The 128-bit library calls no longer show up in the 3x demo profile (cold fallback paths in `src/soft/raster_hires.c` and `src/geom/split.c` still reference `__divti3` and `__multi3` in `libjitterbug.a`).
- **Why the span loops were not vectorised:** the per-pixel span loops — CLUT texel fetch, texel cache branch and five 64-bit attribute steps — dominate. Vectorised and run-based span variants were tried and were slower on WebAssembly under V8, so none was kept there. x86-64 and arm64 have had vector rows since [Vector rows (after 0.99.0)](#vector-rows-after-0990).
- **Threads:** implemented in 0.5.3 (`JB_WASM_THREADS=ON`) — see [WebAssembly threads (0.5.3)](#webassembly-threads-053) below.
- **Browser requirement:** fixed-width WebAssembly SIMD (`JB_WASM_SIMD=ON`, the default) needs Chrome 91+, Firefox 89+ or Safari 16.4+ (single-threaded), or roughly Chrome/Edge 92+, Firefox 89+ and Safari 16.4+ with cross-origin isolation for the threaded module. The web pages (`packages.afterglow-web`, `packages.demo-web`, `packages.first-light-web`, the live site) ship both SIMD modules with no non-SIMD fallback; pass `-DJB_WASM_SIMD=OFF` to build a scalar module for older engines.

## WebAssembly threads (0.5.3)

0.5.3 adds `-DJB_WASM_THREADS=ON`, running `src/soft/workers.c` on a pre-created pool of Web Workers (`-pthread`, `-sPTHREAD_POOL_SIZE`, `-sPTHREAD_POOL_SIZE_STRICT=2`) while keeping `JB_WASM_SIMD=ON` and memory growth (`-sALLOW_MEMORY_GROWTH=1`, which measured no cost on the 3x demo against a fixed 256 MB heap at 1 and 8 threads). Pixels and every stored hash are identical at every thread count.

- **Machine & load:** AMD Ryzen 7 7700X (8 cores, 16 threads), Node 24.22.2 (and headless Chromium 157 for the browser table), on a shared machine carrying a load average of 6–12, so these are observations rather than exact figures.
- **Demo method:** timed as in [examples/demo/README.md](../examples/demo/README.md) (through `dm_web_draw`, console switches, after warm-up). Pairs in the tables below are two interleaved runs.

### Demo under Node, mean ms/frame

| Scale | Single-threaded module | Threaded 1 | 2 | 4 | 8 |
|---|---:|---:|---:|---:|---:|
| 1x | 6.70 | — | 6.80 | 6.53 | 6.67 |
| 2x | 11.16 | — | 9.70 | 8.69 | 7.83 |
| 3x | 15.08 / 15.23 (0.5.2: 15.04) | 15.27 / 15.08 | 12.02 / 11.79 | 10.48 / 10.45 | 8.89 / 8.91 |
| 4x | 20.16 | 20.20 / 20.26 | — | — | 10.31 / 10.28 |

The threaded module costs nothing at 1 thread compared with the single-threaded module. At 3x, 12 threads measured `8.79`–`8.87` ms and 16 threads `9.29`–`9.31` ms, which is why the web pages cap the default thread count (and `?threads=`) at 8.

### Demo at 3x in headless Chromium 157

| Mode | ms/frame (two rounds) |
|---|---:|
| Single-threaded module | 14.83 / 14.88 |
| Threaded, 1 thread | 14.85 / 14.78 |
| 2 threads | 11.39 / 11.58 |
| 4 threads | 10.08 / 10.11 |
| 8 threads | 8.64 / 8.61 |

**Why the demo scaled less than `jb-bench` in 0.5.3:** at the time of those measurements, geometry and submission ran serially on one thread, taking about 6 ms per frame (at 3x, a fit gave about 8 ms serial and 7 ms parallel; native builds scaled about the same — 18.7 → 10.0 ms at 4x on 16 threads in the 0.1.0 table above — so the limit was the serial/parallel work split rather than WebAssembly). Since 0.8.2, mesh draws of 16 faces or more run their faces on worker threads and `jb_frame` shares widening of eligible runs of at least `2^20` shown BGR555 pixels (`1` Mpx) across multiple available workers ([Mesh geometry and frame widening on worker threads (0.8.2)](#mesh-geometry-and-frame-widening-on-worker-threads-082)); WebAssembly has not yet been re-measured for 0.8.2. On a browser's main thread, Emscripten busy-waits instead of calling `Atomics.wait` while the main thread is blocked waiting on a mutex or condition variable (for rasterisation's mandatory `jbi_pool_run` join; ordered jobs let worker 0 compute chunks between merges and use bounded spin loops that yield while waiting on active workers), so one core spins while blocked rather than continuously across the frame.

### `jb-bench` in WebAssembly (Node), ms/frame

Single-threaded build (`JB_WASM_THREADS=OFF`) against threaded build (`JB_WASM_THREADS=ON`) at 1, 2, 4 and 8 threads, with the 8-thread speed-up over the single-threaded build:

| Workload | Options | Scale | Single | 1 | 2 | 4 | 8 | Speed-up (8t) |
|---|---|---|---:|---:|---:|---:|---:|---:|
| `first-light` | off | 1x | 0.40 | 0.40 | 0.32 | 0.21 | 0.20 | 1.99x |
| `first-light` | off | 2x | 1.31 | 1.31 | 0.75 | 0.51 | 0.48 | 2.74x |
| `first-light` | off | 3x | 2.45 | 2.47 | 1.35 | 1.06 | 0.85 | 2.89x |
| `first-light` | on | 1x | 0.81 | 0.81 | 0.47 | 0.42 | 0.32 | 2.51x |
| `first-light` | on | 2x | 2.24 | 2.23 | 1.30 | 0.97 | 0.69 | 3.22x |
| `first-light` | on | 3x | 4.52 | 4.53 | 2.41 | 1.76 | 1.30 | 3.47x |
| `heavy` | off | 1x | 1.29 | 1.31 | 1.07 | 0.98 | 0.91 | 1.42x |
| `heavy` | off | 2x | 4.82 | 4.71 | 2.99 | 2.40 | 1.80 | 2.67x |
| `heavy` | off | 3x | 8.41 | 8.46 | 4.96 | 3.34 | 2.80 | 3.00x |
| `heavy` | on | 1x | 3.10 | 3.11 | 2.16 | 1.92 | 1.70 | 1.83x |
| `heavy` | on | 2x | 8.27 | 8.11 | 4.95 | 4.18 | 2.85 | 2.90x |
| `heavy` | on | 3x | 14.31 | 14.28 | 8.32 | 6.43 | 4.45 | 3.21x |
| `fill` | off | 1x | 1.50 | 1.49 | 0.83 | 0.45 | 0.42 | 3.57x |
| `fill` | off | 2x | 5.96 | 5.97 | 3.18 | 2.04 | 1.62 | 3.68x |
| `fill` | off | 3x | 11.29 | 11.32 | 6.02 | 3.83 | 3.08 | 3.66x |
| `fill` | on | 1x | 4.22 | 4.27 | 2.29 | 1.30 | 1.09 | 3.86x |
| `fill` | on | 2x | 11.52 | 11.56 | 6.02 | 3.58 | 3.08 | 3.74x |
| `fill` | on | 3x | 23.60 | 23.84 | 12.54 | 7.48 | 6.35 | 3.72x |

## Vulkan backend

On the Ryzen 7 7700X's integrated Radeon 610M (`radv`, `threads = 1`), 0.4.1's finer `32x32` dispatch bins and wave-coherent perspective segments speed up 0.4.0 by up to **2.54x** at 8x with options off (level at 1x) and **1.19x–3.74x** across 1x–8x with `precise_vertices` and `perspective_correct` on (`heavy` 8x drops from `50.00` to `19.68` ms off and from `190.91` to `51.06` ms on; `fill` 8x on drops from `147.62` to `79.68` ms). Compared against the 0.3.2 software measurements on the same Ryzen 7 7700X (not re-run in the 0.4.1 session), multi-threaded software across all 16 logical CPUs is still faster on every row on this 2-CU integrated GPU, while Vulkan 0.4.1 now beats single-threaded software on every `fill` and `first-light` scale (options off and on), on `heavy` at 4x (`8.16` vs `10.62` ms) and 8x (`19.68` vs `35.74` ms) with options off, and matches 1 thread on `heavy` at 8x with options on (`51.06` vs `51.16` ms).

The earlier 0.3.2 release had already sped up 0.3.1 on one thread by 2.1x–8.1x with options off and 3.8x–17.0x with options on on the Radeon 610M (`radv`), and by about 1.3x–2.2x at 8x on a discrete Windows 10 NVIDIA GeForce GTX 1050 Ti (`heavy` 1x on 1 thread dropping from `32.08` to `5.04` ms off and `75.55` to `8.01` ms on). On that discrete GTX 1050 Ti, 0.3.2 beat all 12 CPU threads on `fill` with options on at 4x (`14.24` vs `16.07` ms) and 8x (`52.96` vs `62.94` ms) and was much faster than one CPU thread on fill-heavy work (`fill` on 8x: `52.96` vs `377.61` ms), while `heavy` remained about level with one CPU thread and 3–5x slower than 12 threads; the GTX 1050 Ti has **not** been re-measured for 0.4.1.

### Linux desktop (AMD Ryzen 7 7700X + Radeon 610M iGPU, `radv`, 0.4.0 vs 0.4.1)

- **Machine & driver:** Linux x86-64, AMD Ryzen 7 7700X (16 logical CPUs) with its integrated AMD Radeon 610M (`radv`).
- **Method:** 0.4.0 compared against 0.4.1 on `threads = 1`, three interleaved rounds, median ms per frame, round-to-round spread ≤ 5.4%. `jb-bench --backend vk --check` passes all 9 hashes on `radv`. (`first-light` options off at 1x is `0.215` → `0.216` ms, within noise.)

#### Vulkan 0.4.0 → 0.4.1 (`threads = 1`), median ms/frame

| Workload | Options | 1x | 2x | 4x | 8x |
|---|---|---:|---:|---:|---:|
| `heavy` | off | 1.50 → 1.49 | 5.53 → 4.91 | 13.24 → 8.16 | 50.00 → 19.68 |
| `heavy` | on | 5.91 → 4.96 | 14.86 → 8.94 | 50.37 → 18.93 | 190.91 → 51.06 |
| `fill` | off | 0.34 → 0.34 | 1.98 → 1.90 | 6.90 → 6.53 | 28.32 → 25.18 |
| `fill` | on | 2.72 → 1.84 | 9.12 → 5.46 | 35.22 → 20.12 | 147.62 → 79.68 |
| `first-light` | off | 0.21 → 0.22 | 0.89 → 0.82 | 3.94 → 2.65 | 18.58 → 10.10 |
| `first-light` | on | 0.71 → 0.53 | 2.30 → 1.50 | 9.24 → 5.03 | 39.95 → 18.94 |

On `heavy` at 8x, record evaluations per covered pixel dropped 7.3x, from about 19.7 with `32x32` 1x tiles to about 2.7 with bins. Across bin shapes measured on this GPU (`16x64` to `128x32`), `32x32` was fastest or within 3% on every row except `first-light` options off at 8x (where `64x32` was ~10% faster, at a 10–14% cost on `heavy`). Hoisting `persp_segment` to the top of a per-segment loop so lanes of a wave call it together cut `fill` options on at 8x from `132` to `79.5` ms on its own.

### Linux desktop (AMD Ryzen 7 7700X + Radeon 610M iGPU, `radv`, 0.3.1 vs `main` at `e158784` / 0.3.2)

- **Machine & driver:** Linux 6.18.56 x86-64, AMD Ryzen 7 7700X (16 logical CPUs) with its integrated AMD Radeon 610M (Mesa 26.2.6 `radv`, reported as `"RADV RAPHAEL_MENDOCINO"`), Vulkan loader 1.4.363 (`JB_VULKAN_DEVICE=RADV`).
- **Build & method:** `main` at commit `e158784` (the 0.3.2 code, not a release tag) compared against 0.3.1. `jb-bench` built Release with Clang 21.1.8 (`-O3`, `-DJB_VULKAN=ON -DJB_TOOLS=ON`), three interleaved rounds, median ms per frame, load under 2 and GPU idle at every block edge. Vulkan round-to-round spread was ≤ 5.8%; single-threaded software `heavy` was bimodal (up to 13%). The software backend was unchanged between 0.3.1 and `e158784` (spot-checked 0.97–1.01 at 2x), and `jb-bench --backend vk --check` passes all 9 hashes on `radv`.
- **Threads:** Vulkan columns show `threads = 1`. On `main` (`e158784`), `threads = auto` matches `threads = 1` within 0.17 ms across every row (`heavy` 1x is 1.47 ms off / 5.99 ms on). In 0.3.1, `threads = auto` was much faster on `heavy` 1x (shown in parentheses) because 1x single-threaded CLUT snapshots split dispatches, while elsewhere it was within 0.25 ms at 1x (`first-light` 1x: 0.49 ms off / 3.05 ms on; `fill` 1x: 0.78 ms off / 11.56 ms on) and within about 1.4% above 1x (largest differences at `first-light` 2x: `3.74` vs `3.69` ms off, and `11.07` vs `11.20` ms on).

#### Options off (console), median ms/frame

| Workload | Scale | soft 1t | soft auto | Vulkan 0.3.1 | Vulkan `main` (`e158784`) |
|---|---:|---:|---:|---:|---:|
| `heavy` | 1x | 1.20 | 0.70 | 11.80 (6.14 auto) | 1.45 |
| `heavy` | 2x | 4.39 | 1.13 | 21.24 | 5.46 |
| `heavy` | 4x | 10.62 | 2.20 | 49.10 | 13.21 |
| `heavy` | 8x | 35.74 | 6.78 | 152.28 | 49.77 |
| `first-light` | 1x | 0.32 | 0.08 | 0.53 | 0.21 |
| `first-light` | 2x | 1.09 | 0.24 | 3.69 | 0.88 |
| `first-light` | 4x | 3.18 | 0.69 | 11.10 | 3.87 |
| `first-light` | 8x | 12.12 | 3.02 | 39.10 | 18.37 |
| `fill` | 1x | 1.28 | 0.19 | 0.86 | 0.33 |
| `fill` | 2x | 4.97 | 0.73 | 6.81 | 1.98 |
| `fill` | 4x | 14.97 | 2.31 | 23.31 | 6.86 |
| `fill` | 8x | 55.10 | 9.00 | 88.40 | 28.10 |

#### Options on (`precise_vertices` + `perspective_correct`), median ms/frame

| Workload | Scale | soft 1t | soft auto | Vulkan 0.3.1 | Vulkan `main` (`e158784`) |
|---|---:|---:|---:|---:|---:|
| `heavy` | 1x | 1.91 | 0.90 | 100.03 (32.08 auto) | 5.90 |
| `heavy` | 2x | 5.34 | 1.42 | 78.65 | 14.84 |
| `heavy` | 4x | 14.91 | 2.85 | 267.61 | 50.18 |
| `heavy` | 8x | 51.16 | 8.82 | 975.37 | 191.00 |
| `first-light` | 1x | 0.58 | 0.14 | 3.30 | 0.70 |
| `first-light` | 2x | 1.65 | 0.33 | 11.20 | 2.29 |
| `first-light` | 4x | 5.29 | 0.98 | 38.42 | 9.18 |
| `first-light` | 8x | 20.22 | 4.01 | 149.15 | 39.69 |
| `fill` | 1x | 3.13 | 0.40 | 11.74 | 2.72 |
| `fill` | 2x | 8.82 | 1.18 | 41.28 | 9.12 |
| `fill` | 4x | 30.15 | 4.07 | 158.37 | 35.22 |
| `fill` | 8x | 115.37 | 15.90 | 643.70 | 147.44 |

#### Shader statistics and `jb_create` times (`radv`)

Draw pipeline statistics (`RADV_DEBUG=shaderstats`, cold cache):

| Version / pipeline | VGPRs | SGPR spills | Waves/SIMD | Instructions | Code size (B) |
|---|---:|---:|---:|---:|---:|
| 0.3.1 draw (single pipeline) | 256 | 1,744 | 4 | 90,439 | 491,344 |
| `main` (`e158784`) `DRAW_1X` | 40 | 0 | 24 | 3,944 | 18,752 |
| `main` (`e158784`) `DRAW_1X_PERSP` | 96 | 15 | 10 | 8,115 | 41,648 |
| `main` (`e158784`) `DRAW_SCALED` | 64 | 18 | 16 | 8,686 | 42,632 |
| `main` (`e158784`) `DRAW_SCALED_PERSP` | 96 | 104 | 10 | 13,917 | 71,056 |

Median Vulkan `jb_create` time (ms):

| Scale | 0.3.1 cold cache | `main` (`e158784`) cold | 0.3.1 warm cache | `main` (`e158784`) warm |
|---|---:|---:|---:|---:|
| 1x | 605 | 432 | 69 | 67 |
| 4x | 604 | 843 | 69 | 68 |

0.3.2 (`main` at `e158784`) builds every draw pipeline the scale needs at `jb_create` / `jb_set_scale` (two at 1x, four above 1x), so cold-cache creation at 4x is slower than 0.3.1's single pipeline, warm-cache creation is unchanged, and there is no compile pause at a first scaled or perspective draw.

### Windows 10 laptop (Intel Core i7-8750H + NVIDIA GeForce GTX 1050 Ti, 0.3.2 at `47e9c5a`; not re-measured for 0.4.1)

> **Note:** the Windows 10 GTX 1050 Ti figures below are from the 0.3.1 vs 0.3.2 session on 2026-12-03 and have not yet been re-measured for 0.4.1.

- **Machine & driver:** Windows 10 laptop, Intel Core i7-8750H (12 logical CPUs) + NVIDIA GeForce GTX 1050 Ti, driver `32.0.15.8278` (Intel UHD Graphics 630 also present; not benchmarked).
- **Build & method:** 0.3.2 Windows test package (commit `47e9c5a`; MinGW-w64 GCC 16.2.0, UCRT, static, Release) compared against Vulkan 0.3.1 (commit `2997ae0`) on the same GPU in the same session on 2026-12-03, using `tools/windows/run.ps1`'s `jb-bench` steps (`--scales 1,2,4,8 --threads 1,0 --options off,on --frames 60 --warmup 5 --max-time 2`, median ms per frame). The software (`soft`) and Vulkan 0.3.2 columns are from one run; the Vulkan 0.3.1 column is the mean of two runs taken on the same GPU before and after 0.3.2. Measured on mains power while the laptop charged from 12%, which may have limited performance. `jb-bench --backend vk --check` passed on this GPU.
- **Noise at 1x and threads:** on Windows, numbers under about 3 ms at 1x are noisy (for example, Vulkan 0.3.2 `first-light` off at 1x is `0.46` ms on 1 thread vs `2.94` ms on `auto`, and `first-light` on at 1x is `5.05` ms vs `3.19` ms at 2x), so do not draw conclusions from those rows. On 0.3.1 at `heavy` 1x, `threads = auto` (shown in parentheses) was much faster than `threads = 1` because 1x single-threaded CLUT snapshots split dispatches. Above 1x, Vulkan 0.3.2 `1t` and `auto` track closely.

#### Options off (console), median ms/frame

| Workload | Scale | soft 1t | soft auto (12) | Vulkan 0.3.1 (1t) | Vulkan 0.3.2 (1t) | Vulkan 0.3.2 (auto) |
|---|---:|---:|---:|---:|---:|---:|
| `heavy` | 1x | 2.20 | 1.60 | 32.08 (4.77 auto) | 5.04 | 4.12 |
| `heavy` | 2x | 8.30 | 2.79 | 15.42 | 13.58 | 12.17 |
| `heavy` | 4x | 21.89 | 6.06 | 31.96 | 22.80 | 20.50 |
| `heavy` | 8x | 71.03 | 18.87 | 86.20 | 64.04 | 59.23 |
| `first-light` | 1x | 0.69 | 0.27 | 2.43 | 0.46 | 2.94 |
| `first-light` | 2x | 2.25 | 0.72 | 2.60 | 2.59 | 3.15 |
| `first-light` | 4x | 7.06 | 2.36 | 7.86 | 5.94 | 7.78 |
| `first-light` | 8x | 25.91 | 10.40 | 25.74 | 19.49 | 18.33 |
| `fill` | 1x | 2.88 | 0.73 | 1.21 | 3.76 | 3.47 |
| `fill` | 2x | 10.32 | 1.97 | 4.53 | 3.53 | 4.15 |
| `fill` | 4x | 31.68 | 8.94 | 13.72 | 10.11 | 9.31 |
| `fill` | 8x | 114.78 | 24.98 | 49.59 | 33.36 | 35.31 |

#### Options on (`precise_vertices` + `perspective_correct`), median ms/frame

| Workload | Scale | soft 1t | soft auto (12) | Vulkan 0.3.1 (1t) | Vulkan 0.3.2 (1t) | Vulkan 0.3.2 (auto) |
|---|---:|---:|---:|---:|---:|---:|
| `heavy` | 1x | 5.10 | 2.43 | 75.55 (11.00 auto) | 8.01 | 8.94 |
| `heavy` | 2x | 13.87 | 3.82 | 23.19 | 17.20 | 17.44 |
| `heavy` | 4x | 40.41 | 9.04 | 76.26 | 45.12 | 45.37 |
| `heavy` | 8x | 139.26 | 28.50 | 282.76 | 143.32 | 144.35 |
| `first-light` | 1x | 1.84 | 0.50 | 2.31 | 5.05 | 5.34 |
| `first-light` | 2x | 4.60 | 1.00 | 4.93 | 3.19 | 3.14 |
| `first-light` | 4x | 16.64 | 3.46 | 13.47 | 7.57 | 7.72 |
| `first-light` | 8x | 62.63 | 14.93 | 42.52 | 24.62 | 24.57 |
| `fill` | 1x | 11.07 | 2.08 | 3.89 | 2.37 | 1.87 |
| `fill` | 2x | 27.24 | 4.84 | 9.52 | 5.43 | 5.43 |
| `fill` | 4x | 97.94 | 16.07 | 31.22 | 14.24 | 13.73 |
| `fill` | 8x | 377.61 | 62.94 | 118.91 | 52.96 | 54.23 |

Earlier 0.3.0 figures measured on this laptop (commit `eb75596`, same driver) are superseded by the same-session 0.3.1 vs 0.3.2 comparison above.

### Why Vulkan is not faster yet

0.3.2 removed the earlier shader and batching bottlenecks (1x single-threaded CLUT snapshot dispatch splits, 128-bit arithmetic for ordinary scaled triangles, 64-bit integer divisions in scaled edges/lines and perspective texturing, monolithic draw shader register pressure, per-snapshot copies, and unconditional banded scanout read-backs — scanout now normally takes one read-back a frame, falling back to bands only if read-back buffer growth is refused). 0.4.1 then largely solved the coarse-binning bottleneck by binning tiled dispatches into `32x32`-pixel bins of their own plane (cutting record evaluations per covered pixel on `heavy` at 8x from about 19.7 with `32x32` 1x tiles to about 2.7 with bins, a 7.3x reduction) and hoisting `persp_segment` out of the per-pixel loop so lanes of a wave evaluate perspective segments together (cutting `fill` options on at 8x on `radv` from `132` to `79.5` ms on its own). 0.6.2 then tackled the remaining per-pixel shader work, depth-export work and read-back copies (workgroup-memory pixels on GPUs, 32-bit clamping of colour and paletted-texel integer parts in the 64-bit affine path, confining `draw_serial` to `PERSP` pipelines, segment-wise depth and W-plane sharing, direct `scanout_rgba` widening and coalesced depth copies), speeding up `radv` at 2x–8x by 22–37% with depth off and options off, 8–13% with depth off and options on, and 24–37% with depth on ([Vulkan performance (0.6.2)](#vulkan-performance-062)). 0.9.0 added opt-in frames in flight (`jb_frame_submit` / `jb_frame_get`) and raised the batch ring from 3 to 6, overlapping host frame building with GPU drawing and read-back for +7% to +105% on `radv` ([Frames in flight (0.9.0)](#frames-in-flight-090)). What remains:

- **Integrated GPU vs multi-threaded CPU (and unmeasured discrete 0.4.1–0.9.0):** on the Ryzen 7 7700X + integrated Radeon 610M (`radv`, two compute units), with frames in flight in 0.9.0 Vulkan beats single-threaded software on every measured workload and scale (measured at 1x, 3x and 8x) and beats 8-thread software on `fill` (1x, 3x and 8x) and on `heavy` and `first-light` at 1x, while 8-thread software still stays ahead on `examples/demo` (`5.84` vs `4.90` ms at 3x, down from a `2.4x` gap synchronously to `1.19x`) and on `heavy` and `first-light` at 3x and 8x on this 2-CU iGPU. Synchronous `jb_frame` still leaves the GPU idle while the host builds the next frame. The discrete GTX 1050 Ti has not yet been re-measured since 0.3.2: on 0.3.2 it already beat all 12 CPU threads on `fill` with options on at 4x (`14.24` vs `16.07` ms; `13.73` ms on `auto`) and 8x (`52.96` vs `62.94` ms; `54.23` ms on `auto`) and was much faster than one CPU thread on fill-heavy work (`fill` on 8x: `52.96` vs `377.61` ms), while `heavy` remained about level with one CPU thread and 3–5x slower than 12 threads; 0.4.1–0.9.0 have not yet been measured on the GTX 1050 Ti.
- **Per-bin serial ordering:** coarse `32x32` 1x-tile binning is no longer the main gap (`heavy` at 8x is down to about 2.7 record evaluations per covered pixel), but each `32x32` bin's invocations still evaluate every record touching that bin serially in queue order to preserve PS1 draw order without atomics or a depth buffer. Wider bin shapes trade a ~10% gain on `first-light` options off at 8x for a 10–14% cost on `heavy`, and `16x16` bins (possible since `draw.comp`'s workgroups are 32 invocations of eight pixels) were up to 10% slower with options off ([Vulkan start-up and drawing (after 0.99.0)](#vulkan-start-up-and-drawing-after-0990)).
- **Synchronous `jb_frame` (addressed as opt-in in 0.9.0):** plain `jb_frame` (and `jb_frame_depth`) remain synchronous for callers that want immediate pixels with zero latency. Callers that can tolerate one frame of overlap should use `jb_frame_submit` / `jb_frame_get` ([Frames in flight (0.9.0)](#frames-in-flight-090)), which also reads depth in the same submission (`JB_SUBMIT_DEPTH`).
- **No zero-copy `VkImage` hand-off yet:** frames are still read back to CPU memory and widened to RGBA8 on the CPU rather than handed straight to a Vulkan host renderer. With frames in flight, CPU widening is off the critical path for GPU-bound frames, but the read-back copy itself still sits in GPU busy time and the host still uploads RGBA8 back to its renderer.
- **Remaining per-pixel shader work with perspective texturing or depth export on:** with perspective-correct texturing off, turning depth export on still adds +72–166% at 2x–8x on `radv` because depth evaluation adds per-segment quotients and per-pixel binary32 conversion to a shader that otherwise does no perspective arithmetic; and on the scaled path, 0.6.1 profiling observed about 2.9 `persp_at` evaluations per 8 pixels against once per 8-pixel span on software (the software default span at 1x is 4 pixels; subgroup-shuffle endpoint sharing between lanes was not attempted because of bit-exactness risk across varying wave sizes).
- **Serial self-sampling draws:** primitives that sample their own destination tiles still run on a single GPU lane to preserve exact pixel order.

Remaining planned Vulkan performance work (see [todo.md](../todo.md)):

1. Expose a zero-copy `VkImage` hand-off for Vulkan host renderers.
2. Reduce the remaining per-pixel depth cost with perspective-correct texturing off, and revisit dropped ideas only if hardware or shader structure changes.

## Summary and limits

The first three bullets summarise the historical software tables (0.1.0 desktop and pre-0.1 laptop) above; see [WebAssembly (0.5.0 vs 0.5.1)](#webassembly-050-vs-051) and [WebAssembly threads (0.5.3)](#webassembly-threads-053) for WebAssembly figures, [Vulkan backend](#vulkan-backend), [Vulkan performance (0.6.2)](#vulkan-performance-062) and [Frames in flight (0.9.0)](#frames-in-flight-090) for x86-64 Vulkan figures, [Mesh geometry and frame widening on worker threads (0.8.2)](#mesh-geometry-and-frame-widening-on-worker-threads-082) for 0.8.2 parallel mesh geometry and `jb_frame` widening figures, and [Apple M4 (macOS, MoltenVK, 0.9.2)](#apple-m4-macos-moltenvk-092) for arm64 macOS software and MoltenVK figures.

- **Thread scaling (historical software tables):** large scales scale cleanly up to physical core count (`heavy` off at 8x reaches 5.1x speedup on 8 threads of the desktop, `fill` off 6.3x; with options on, 5.5x and 6.9x on 8 threads, rising to 6.1x and 8.2x on 16). SMT threads add little with console options off (at most ~6%, with small regressions at lower scales under background load) and roughly 8–21% with options on at 3x–8x. At 1x, serial work (caller geometry, queue bookkeeping and `jb_frame`) caps `heavy` speedup under 2x.
- **Options overhead (historical software tables, 0.1.0):** enabling both `precise_vertices` and `perspective_correct` added roughly 22–33% on `heavy` at 2x–8x (53% at 1x) on 1 thread, and 65–90% on `fill` at 2x–8x (123% at 1x) before 0.2.0 switched perspective-correct texturing to exact integer arithmetic (see the 0.2.0 note at the top of this page).
- **60 fps envelope (16.7 ms budget, `heavy`, options off, historical software tables):**
  - Desktop (0.1.0): 4x on 1 thread (10.8 ms), 8x on 4+ threads (11.2 ms on 4); wasm32 under Node holds 1x–3x (9.0 ms at 3x).
  - Laptop (pre-0.1): 3x on 1 thread (14.7 ms), 4x on 2+ threads (13.7 ms on 2, 7.8 ms on 4), 6x on 4–8 threads (16.0 / 13.9 ms), while 8x peaks at 42 fps (23.8 ms); wasm32 under Node holds 1x and 2x (12.3 ms at 2x), not 3x (21.3 ms).
- **Limits of these numbers:** four machines are covered across this page — two x86-64 Linux machines (the 0.1.0 desktop and pre-0.1 laptop software tables, the 0.5.0 vs 0.5.1 and 0.5.3 desktop WebAssembly measurements, the desktop `radv` comparisons of 0.3.1 against `main` at `e158784` and 0.4.0 against 0.4.1, the 0.6.0 depth-export runs on software, `radv` and lavapipe, the 0.6.1 vs 0.6.2 Vulkan comparison on `radv` and lavapipe, the 0.8.1 vs 0.8.2 parallel mesh-geometry and widening runs on software and `radv`, and the 0.9.0 frames-in-flight runs on `radv`, lavapipe and software), one Windows 10 x86-64 laptop (0.3.2 software and 0.3.1 vs 0.3.2 NVIDIA GTX 1050 Ti figures, measured while charging from 12% and not yet re-measured for 0.4.1, 0.6.0, 0.6.2, 0.8.2 or 0.9.0), and one macOS arm64 machine (Mac mini M4 with Apple Clang 21.0.0 and MoltenVK 1.4.2 on 0.9.2, covering `jb-bench` software and Vulkan with depth export and frames in flight on an idle machine) — with no Linux arm64 hardware, no Intel Mac, no Firefox/Safari browser and no mobile device measured; WebAssembly has not yet been re-measured for 0.8.2 or 0.9.0; `jb-bench` workloads are synthetic; browser canvas upload time is not included in the Node runs (the headless Chromium 157 demo table includes the page's canvas draw loop); the 0.1.0 desktop software `jb-bench` runs, the 0.5.0 vs 0.5.1 comparison, the 0.5.3 WebAssembly thread runs, the 0.6.0 depth-export runs, the 0.6.1 vs 0.6.2 Vulkan runs, the 0.8.1 vs 0.8.2 runs and the 0.9.0 runs were taken while the machine carried other background work (load average ~3–5 on 0.1.0, ~5–6 on 0.5.0 vs 0.5.1, 6–12 on 0.5.3, 7–14 on 0.6.0, 1-minute load average 5.7–9.0 on 0.6.2, 7.3–24.1 / 11–43 / 15.7–23.1 on 0.8.2, and 6.3–16.5 with median 9.3 on 0.9.0, on 16 logical CPUs); and the laptop tables still come from an earlier pre-0.1 build before the conformance fixes.

## Depth export (0.6.0)

Measured with `jb-bench` (`--depth` enables depth export and times `jb_frame_depth` after `jb_frame`, inside `jb_frame`'s time) and `examples/demo` (`demo-headless --depth 1`) on the AMD Ryzen 7 7700X desktop (shared machine at load average 7–14, so differences under about 3% are noise), against 0.5.3 built the same way. `jb-bench` figures are the best of three `--frames 80` runs, in ms/frame.

- **Depth export off (no measurable cost):** across every `jb-bench` workload at 1x and 3x on 1 and 8 threads (options off and on), depth export off stays within −3% to +2% of 0.5.3 (one +4% outlier on `heavy` options off at 3x on 1 thread did not reproduce in other rounds), on both software and Vulkan (`radv` and lavapipe, within ±5% given lavapipe's noise). The non-depth Vulkan draw shader module is 9% larger than in 0.5.3, so context creation on lavapipe takes 3–5% longer (the depth shader lives in a second module, compiled into pipelines only when depth export is enabled). Off allocates nothing for depth: the Vulkan queue allocates room for triangle depth records (168 bytes for each of a triangle's two records, 2.6 MiB for 8,192 primitives) only while depth export is on and frees it when turned off. The sole permanent memory increase is 16 bytes per `jbi_prim` (200 to 216 bytes on x86-64): 128 KiB in an 8,192-primitive queue.
- **Software backend, depth on vs off:** per-pixel cost comes from evaluating perspective-correct depth (one quotient per perspective span along each row) and integer binary32 conversion per pixel; `jb_frame_depth` at 3x adds about 0.3 ms over `jb_frame` alone.

| Workload | Options | 1x, 1 thread | 1x, 8 threads | 3x, 1 thread | 3x, 8 threads |
|---|---|---:|---:|---:|---:|
| `first-light` | off | 0.392 → 0.608 (+55%) | 0.158 → 0.223 (+41%) | 2.369 → 4.365 (+84%) | 0.727 → 1.296 (+78%) |
| `first-light` | on | 0.624 → 0.821 (+32%) | 0.226 → 0.278 (+23%) | 3.450 → 5.443 (+58%) | 0.972 → 1.610 (+66%) |
| `heavy` | off | 1.181 → 1.754 (+49%) | 0.735 → 0.987 (+34%) | 7.768 → 11.387 (+47%) | 2.402 → 3.579 (+49%) |
| `heavy` | on | 2.008 → 2.510 (+25%) | 1.068 → 1.246 (+17%) | 9.900 → 13.501 (+36%) | 3.062 → 4.076 (+33%) |
| `fill` | off | 1.671 → 2.604 (+56%) | 0.442 → 0.660 (+49%) | 10.960 → 18.419 (+68%) | 2.856 → 4.767 (+67%) |
| `fill` | on | 3.231 → 4.068 (+26%) | 0.845 → 1.042 (+23%) | 17.927 → 25.532 (+42%) | 4.385 → 6.788 (+55%) |

- **Vulkan, depth on vs off (1 thread):** on `radv` (the 7700X's Radeon 610M), depth on adds **+35–51%** with options on and **+80–256%** with options off (every dispatch runs the depth pipelines, whose depth interpolation adds register pressure like the perspective-correct pipelines; `jb_frame_depth` read-back adds 0.1 ms at 1x and 0.45 ms at 3x). On lavapipe, depth on adds **+21–58%** (options on) and **+35–113%** (options off). Planned ways to reduce the Vulkan depth-on cost are tracked in [todo.md](../todo.md).

> **Correction (0.6.2):** the 0.6.0 numbers above remain as measured, but the diagnosis in that bullet (blaming every dispatch running the depth pipelines and register pressure, with a constant-depth pipeline as the fix) was wrong. Profiling 0.6.1 showed constant-depth dispatches accounted for under 10% of the depth-on cost; the real causes were managing depth segments inside the triangle pixel loop with 64-bit multiply/add stepping, a duplicate W-plane evaluation alongside perspective-correct texturing, and a `draw_pipe` bug that bound depth pipelines to the 1x pass above 1x. See [Vulkan performance (0.6.2)](#vulkan-performance-062) for the fix and updated figures.

### `examples/demo` (240 ticks, total seconds including start-up)

| Backend | Scale, threads | 0.5.3 | Depth off | Depth on |
|---|---|---:|---:|---:|
| soft | 1x, 1 | 1.335 | 1.348 | 1.533 (+14%) |
| soft | 1x, 8 | 1.195 | 1.213 | 1.277 (+5%) |
| soft | 3x, 1 | 3.761 | 3.768 | 4.918 (+31%) |
| soft | 3x, 8 | 2.202 | 2.221 | 2.525 (+14%) |
| Vulkan, radv | 1x | 2.197 | 2.297 | 3.197 (+39%) |
| Vulkan, radv | 3x | 4.613 | 4.647 | 6.898 (+48%) |
| Vulkan, lavapipe | 1x | 2.030 | 2.075 | 2.828 (+36%) |
| Vulkan, lavapipe | 3x | 4.953 | 4.998 | 6.965 (+39%) |

## Vulkan performance (0.6.2)

0.6.2 speeds up the Vulkan backend (`jitterbug_vk`) across scaled workloads and depth export without changing the public API, ABI, stored pixels, hashes or exported depth values: the stored RGBA hashes from `jb-bench --backend vk --check` match 0.6.1 with depth export off and on, and separate Vulkan parity tests compare the depth planes and depth scanouts against software.

### Why Vulkan was slow and what changed

Profiling 0.6.1 on the Ryzen 7 7700X's integrated Radeon 610M (`radv`, 2 CUs) showed where time went:

1. **GPU draw commands took roughly 65–96% of frame time in the profiled scaled `radv` cases.** Per-invocation 8-pixel arrays indexed by a computed column compiled to select trees; scaled triangles ran 64-bit arithmetic per pixel; dithering ran even when dithering was off; `draw_serial` was inlined into all eight tiled pipelines (`42–107 KB` of code, up to `150` scalar-register spills, with `DRAW_SCALED_PERSP_Z` using 128 VGPRs); and on the 0.6.1 scaled path `persp_at` ran about 2.9 times per 8 pixels against once per 8-pixel span on software (4 pixels at 1x).
2. **Depth export cost was triangle-loop depth stepping and duplicate W-plane work, not constant-depth dispatches.** In the 0.6.1 investigation, constant-depth dispatches accounted for under 10% of the depth-on cost. The 0.6.1 shader already evaluated exact depth at segment endpoints, but it checked and updated the cached segment inside the pixel loop and resolved each pixel with a 64-bit multiply/add; it also evaluated a duplicate W plane alongside perspective-correct texturing, and a `draw_pipe` bug tested `s->zwin > 0` instead of the active pass's depth window (`depth_zw`), binding depth pipelines to the 1x pass above 1x even though it writes no depths there.
3. **Read-back overhead:** `jb_frame` copied the 15-bit frame out of the Vulkan read-back buffer and then widened it in place to RGBA8; in 0.6.1 profiling, the 8x depth-off `radv` runs showed about 2–4.3 ms of inter-frame GPU idle; and with depth export on, `jb_frame_depth` added a second synchronous round trip emitting one `VkBufferCopy` region per in-window row run (`1,920` regions for the benchmark's 240-row display at 8x).
4. **Refuted or dropped (0.6.1 investigation):** removing `coherent` changed ~0% above 1x, Wave32 changed under 1.5%, and lavapipe showed substantial intra-batch gaps (about 11–45% of frame time; barrier cost itself was not isolated). Starting the depth copy inside `jb_frame`'s submission (−2 to −6% at 1x, +1 to +3% at 8x, larger read-back buffer), a fill-only shader (±3% on `radv`, mixed on lavapipe; memory writes dominate), a larger submission work budget (`JBI_VK_BATCH_WORK` `2^25` or `2^26`: neither larger budget gave a consistent gain, and under the original work-to-time estimate the watchdog margin would fall from about 20x to 10x at `2^25` or to 5x at `2^26`) and deriving scaled tiles from the bin mask (no gain) were all dropped.

0.6.2 addresses the measured causes with five changes:

- **Workgroup memory for pixels (`PX_SHARED`):** `draw.comp` stores each invocation's 8 pixels (and 8 depths when depth export is on) in workgroup memory on GPUs (`4 KiB` per workgroup, `8 KiB` with depth, within Vulkan's 16 KiB minimum), avoiding register select trees. CPU devices (lavapipe) keep per-invocation arrays because workgroup memory slowed lavapipe by up to 16%.
- **Scaled triangles (`scaled.glsl`):** the 64-bit affine path clamps colour and 4/8-bit paletted-texel integer parts in 32 bits, moves the 128-bit wide route into its own function, computes sub-texel offsets only for 15-bit textures, skips dithering when off, and reuses 4/8-bit texels from pixel to pixel when the coordinate repeats.
- **Serial path confined to `PERSP` pipelines:** `draw_serial` is compiled only into the perspective-correct pipelines (which all serial dispatches now take), roughly halving the non-`PERSP` pipelines and removing their register spills without adding new pipelines (~0.2 s of cold `jb_create` each on `radv`).
- **Segment-wise depth, W-plane sharing and `draw_pipe` fix:** triangle depth is set up a segment at a time outside the pixel loop alongside perspective-correct values and stepped with a 32-bit add per pixel instead of a 64-bit multiply/add, and the common-range binary32 conversion avoids the separate rounding-carry and exponent-clamping branches. When triangle setup (`depth_share`) confirms matching geometry planes, anchor and span and an exact `2^k` relation between the W planes (always true for console triangles), depth reuses the texture W plane's normalisation and reciprocal (`depth_quot_w`); on CPU devices, not in the 1x pass (`DEPTH_SHARE`, since lavapipe's LLVM miscompiled that pipeline with it on Sapphire Rapids-class CPUs). The 1x pass above 1x now uses non-depth pipelines (bit-identical, no clear standalone speedup).
- **Direct widening and coalesced depth copies:** `jb_frame` widens 15-bit frames straight from the Vulkan read-back buffer into RGBA8 (`scanout_rgba`), removing the intermediate copy, and `jb_frame_depth` merges row runs that are contiguous in both buffers (within a work piece and read-back band) instead of emitting one `VkBufferCopy` region per in-window row run (`1,920` regions for the benchmark's 240-row display at 8x). Across the whole-release 0.6.1 vs 0.6.2 comparison on `radv`, median `jb_frame` (scanout) time dropped from `2.51–2.61` to `2.09–2.17` ms at 8x with depth off, and (including `jb_frame_depth`) from `5.48–6.48` to `4.46–5.57` ms at 8x and `0.17–0.21` to `0.12–0.15` ms at 1x with depth on.

### Method and headline numbers

- **Builds:** 0.6.1 (`a601cd4`) against the 0.6.2 renderer code (`0e827fc`, measured before the version bump `7c95997`, which changes only `JB_VERSION_PATCH`), `jb-bench` built Release with GCC 16.2.0 (`-O3 -DNDEBUG`) on Linux 6.18.66 x86-64.
- **Devices:** AMD Radeon 610M (the Ryzen 7 7700X's iGPU, `"RADV RAPHAEL_MENDOCINO"`, Mesa 26.3.0 `radv`, 2 CUs) and Mesa lavapipe (`llvmpipe`, LLVM 21.1.8, 256 bits).
- **Settings & conditions:** `threads = 1`, `--frames 60 --warmup 5 --max-time 3` (60 frames is a target; `--max-time 3` stopped some 8x `radv` rows early, at no fewer than 30 timed frames), three interleaved rounds, reporting the median of the per-round medians in ms/frame, with the median `jb_frame` (scanout) time in ms in brackets (scanout and widening, plus `jb_frame_depth` when depth export is on). Scales `1x`, `2x`, `4x`, `8x` on `radv` and `1x`, `2x`, `3x` on lavapipe; options `off` and `on`; depth export `off` and `on`. Measured on a shared machine carrying background work (1-minute load average `5.7–9.0` across runs; 5–15 minute averages ~7–12). Round-to-round spread was at most `5.5%` on `radv` and up to `18.4%` on lavapipe (lavapipe's 1x rows are noise).

Headline results on `radv`:

- **Depth export off:** **−22% to −37%** at 2x–8x with options off, **−8% to −13%** at 2x–8x with options on, and level at 1x (**−1% to −4%**).
- **Depth export on:** **−11% to −28%** at 1x and **−24% to −37%** at 2x–8x across every workload and option setting.
- **Depth export cost (depth on vs depth off):**
  - **Options on, 2x–8x:** fell from **+34%–49%** in 0.6.1 to **+9%–29%** in 0.6.2 (at 1x, from **+36%–51%** to **+9%–19%**; for example, `first-light` options on at 8x: `19.459 → 28.439` ms in 0.6.1 vs `16.902 → 21.727` ms in 0.6.2; `heavy` options on at 8x: `52.132 → 72.710` ms vs `46.655 → 54.477` ms).
  - **Options off, 2x–8x:** moved from **+82%–168%** in 0.6.1 to **+72%–166%** in 0.6.2 (at 1x, from **+113%–249%** to **+86%–159%**; for example, `first-light` options off at 8x: `10.451 → 22.561` ms in 0.6.1 vs `7.611 → 16.107` ms in 0.6.2). Both depth-off and depth-on frames sped up by 22–37%, so relative depth-export overhead at 2x–8x remained substantial, with larger reductions at 2x than at 8x (for example, `fill` 2x fell from `+143%` to `+116%` and `first-light` 2x from `+102%` to `+80%`), even though absolute depth-on time dropped 26–37% in every options-off row (`heavy` 8x: `44.018 → 30.434` ms; `fill` 8x: `68.090 → 42.751` ms).

Headline results on lavapipe: depth off **−2% to −31%** at 2x–3x and level at 1x (noise); depth on **−1% to −20%** across 1x–3x (**−9% to −19%** at 2x–3x); no row regressed beyond noise.

### `radv` (Radeon 610M), median of 3 interleaved rounds, ms/frame (bracketed: median `jb_frame` scanout time in ms, plus `jb_frame_depth` when depth is on), `threads = 1`

| Workload | Options | Scale | Depth off 0.6.1 | Depth off 0.6.2 | Δ | Depth on 0.6.1 | Depth on 0.6.2 | Δ |
|---|---|---|---:|---:|---:|---:|---:|---:|
| `first-light` | off | 1x | 0.212 (0.06) | 0.209 (0.06) | -1% | 0.509 (0.17) | 0.388 (0.12) | -24% |
| `first-light` | off | 2x | 0.843 (0.16) | 0.658 (0.16) | -22% | 1.707 (0.40) | 1.184 (0.30) | -31% |
| `first-light` | off | 4x | 2.588 (0.58) | 1.939 (0.56) | -25% | 5.502 (1.35) | 3.917 (1.15) | -29% |
| `first-light` | off | 8x | 10.451 (2.51) | 7.611 (2.09) | -27% | 22.561 (6.48) | 16.107 (5.57) | -29% |
| `first-light` | on | 1x | 0.539 (0.07) | 0.531 (0.07) | -1% | 0.813 (0.18) | 0.633 (0.13) | -22% |
| `first-light` | on | 2x | 1.534 (0.17) | 1.378 (0.17) | -10% | 2.283 (0.40) | 1.683 (0.30) | -26% |
| `first-light` | on | 4x | 5.061 (0.62) | 4.448 (0.57) | -12% | 7.496 (1.38) | 5.724 (1.19) | -24% |
| `first-light` | on | 8x | 19.459 (2.54) | 16.902 (2.12) | -13% | 28.439 (5.49) | 21.727 (4.50) | -24% |
| `heavy` | off | 1x | 1.486 (0.07) | 1.428 (0.08) | -4% | 3.163 (0.19) | 2.815 (0.14) | -11% |
| `heavy` | off | 2x | 4.403 (0.20) | 3.453 (0.19) | -22% | 8.001 (0.48) | 5.944 (0.36) | -26% |
| `heavy` | off | 4x | 8.269 (0.68) | 6.221 (0.59) | -25% | 15.910 (1.45) | 11.675 (1.23) | -27% |
| `heavy` | off | 8x | 20.901 (2.57) | 14.519 (2.12) | -31% | 44.018 (5.49) | 30.434 (4.58) | -31% |
| `heavy` | on | 1x | 5.060 (0.09) | 5.019 (0.09) | -1% | 7.010 (0.21) | 5.651 (0.15) | -19% |
| `heavy` | on | 2x | 9.229 (0.24) | 8.335 (0.21) | -10% | 12.489 (0.50) | 9.492 (0.36) | -24% |
| `heavy` | on | 4x | 19.161 (0.70) | 17.663 (0.61) | -8% | 26.379 (1.44) | 19.961 (1.21) | -24% |
| `heavy` | on | 8x | 52.132 (2.61) | 46.655 (2.17) | -11% | 72.710 (5.54) | 54.477 (4.61) | -25% |
| `fill` | off | 1x | 0.343 (0.07) | 0.332 (0.07) | -3% | 1.197 (0.18) | 0.861 (0.13) | -28% |
| `fill` | off | 2x | 1.903 (0.17) | 1.355 (0.17) | -29% | 4.632 (0.45) | 2.932 (0.33) | -37% |
| `fill` | off | 4x | 6.561 (0.66) | 4.335 (0.58) | -34% | 16.827 (1.44) | 10.517 (1.23) | -37% |
| `fill` | off | 8x | 25.435 (2.58) | 16.085 (2.13) | -37% | 68.090 (5.48) | 42.751 (4.46) | -37% |
| `fill` | on | 1x | 1.844 (0.08) | 1.811 (0.08) | -2% | 2.509 (0.19) | 1.970 (0.14) | -21% |
| `fill` | on | 2x | 5.444 (0.20) | 5.033 (0.19) | -8% | 7.312 (0.47) | 5.508 (0.35) | -25% |
| `fill` | on | 4x | 20.124 (0.70) | 18.439 (0.61) | -8% | 27.375 (1.45) | 20.772 (1.23) | -24% |
| `fill` | on | 8x | 80.049 (2.58) | 72.700 (2.12) | -9% | 107.811 (5.60) | 81.787 (4.76) | -24% |

Max round-to-round spread: 5.5%.

### Lavapipe (`llvmpipe`, LLVM 21.1.8, 256 bits), median of 3 interleaved rounds, ms/frame (bracketed: median `jb_frame` scanout time in ms, plus `jb_frame_depth` when depth is on), `threads = 1`

| Workload | Options | Scale | Depth off 0.6.1 | Depth off 0.6.2 | Δ | Depth on 0.6.1 | Depth on 0.6.2 | Δ |
|---|---|---|---:|---:|---:|---:|---:|---:|
| `first-light` | off | 1x | 0.324 (0.08) | 0.331 (0.08) | +2% | 0.500 (0.14) | 0.451 (0.11) | -10% |
| `first-light` | off | 2x | 1.259 (0.22) | 1.093 (0.22) | -13% | 1.894 (0.38) | 1.552 (0.30) | -18% |
| `first-light` | off | 3x | 2.545 (0.45) | 1.943 (0.42) | -24% | 3.865 (0.81) | 3.182 (0.66) | -18% |
| `first-light` | on | 1x | 0.480 (0.09) | 0.483 (0.08) | +1% | 0.671 (0.14) | 0.555 (0.11) | -17% |
| `first-light` | on | 2x | 1.679 (0.23) | 1.550 (0.21) | -8% | 2.354 (0.40) | 1.915 (0.32) | -19% |
| `first-light` | on | 3x | 3.336 (0.47) | 2.982 (0.43) | -11% | 4.809 (0.86) | 3.977 (0.68) | -17% |
| `heavy` | off | 1x | 1.668 (0.09) | 1.638 (0.09) | -2% | 2.416 (0.15) | 2.308 (0.12) | -4% |
| `heavy` | off | 2x | 5.005 (0.24) | 4.394 (0.22) | -12% | 6.737 (0.46) | 6.120 (0.35) | -9% |
| `heavy` | off | 3x | 7.868 (0.49) | 6.411 (0.43) | -19% | 10.786 (0.90) | 9.850 (0.72) | -9% |
| `heavy` | on | 1x | 2.724 (0.09) | 2.704 (0.09) | -1% | 3.606 (0.16) | 3.319 (0.13) | -8% |
| `heavy` | on | 2x | 6.941 (0.25) | 6.782 (0.23) | -2% | 8.905 (0.46) | 7.930 (0.36) | -11% |
| `heavy` | on | 3x | 11.088 (0.51) | 10.866 (0.45) | -2% | 14.713 (0.93) | 12.966 (0.76) | -12% |
| `fill` | off | 1x | 0.500 (0.09) | 0.503 (0.09) | +1% | 1.077 (0.15) | 1.061 (0.12) | -1% |
| `fill` | off | 2x | 2.846 (0.24) | 2.023 (0.22) | -29% | 4.515 (0.42) | 3.720 (0.34) | -18% |
| `fill` | off | 3x | 5.706 (0.49) | 3.936 (0.44) | -31% | 9.524 (0.87) | 7.817 (0.72) | -18% |
| `fill` | on | 1x | 1.317 (0.10) | 1.314 (0.09) | -0% | 1.917 (0.16) | 1.533 (0.12) | -20% |
| `fill` | on | 2x | 4.479 (0.24) | 4.336 (0.22) | -3% | 6.482 (0.44) | 5.406 (0.35) | -17% |
| `fill` | on | 3x | 9.582 (0.50) | 9.196 (0.43) | -4% | 15.268 (0.91) | 12.887 (0.75) | -16% |

Max round-to-round spread: 18.4% (lavapipe's 1x rows are noise).

## Mesh geometry and frame widening on worker threads (0.8.2)

0.8.2 moves two previously serial stages onto worker threads while keeping the public API, ABI, and — for identical inputs and successful allocations in the supported floating-point environment — pixels, exported depths, debug draw IDs, frame statistics and stored hashes unchanged ([docs/design.md](design.md#software-backend-and-threading), [docs/determinism.md](determinism.md#how-the-code-keeps-it)):

- **Parallel mesh geometry:** `jb_draw_mesh` and `jb_draw_mesh_ex` calls of 16 faces or more on a context with more than one available worker slot split their faces across worker threads in chunks and replay the captured records in face order on the calling thread before the call returns. Software contexts borrow their rasterising pool; Vulkan contexts create a lazy context-owned CPU worker pool sized by `jb_config.threads` / `jb_set_threads`.
- **Direct and parallel `jb_frame` widening:** the software backend now widens shown 15-bit frames straight from its VRAM plane (`scanout_rgba`) instead of copying the 15-bit frame first (matching Vulkan), and eligible runs of at least 2 rows and `2^20` shown BGR555 pixels (`1` Mpx; e.g. unwrapped 320x240 at 4x and above) share their rows across multiple available workers on both backends.

### Method and conditions

- **Machine and load:** AMD Ryzen 7 7700X (8 cores, 16 threads) with integrated RADV RAPHAEL_MENDOCINO (Radeon 610M), Linux 6.18.66. The machine was shared and heavily loaded throughout: 1-minute load average at the start of runs was `7.3–24.1` (median `18.7`) for the software demo runs, `12.3–31.4` at recorded run endpoints for the GCC `jb-bench` table (`11.4–43.4` across the combined GCC and Clang `jb-bench` runs), and `15.7–23.1` (median `19.5`) for the Vulkan demo runs. Treat every figure below as an observation rather than an exact measurement.
- **Builds:** Release, no `-march`, `JB_WERROR=ON`, built with GCC 16.2.0 and Clang 21.1.8 from `nix develop`. **Before:** `1bdbac0` (0.8.1 plus a test fix). **After:** the 0.8.2 parallel mesh-geometry and widening implementation before the final review fixes and version bump (its `jb-bench` CSVs still identify as `0.8.1`).
- **Demo method:** a standalone driver calling `dm_scene_draw` and `dm_scene_frame` directly (console switches, no subdivision) with `-Wl,--wrap` hooks around the API and pool calls; 20 warm-up frames, then 346 timed frames (every 8th frame of the 2,768-frame loop) at 1x and 3x and 120 timed frames (every 23rd) at 8x, measured with `CLOCK_MONOTONIC`. Three interleaved rounds (scale, threads, before/after) for software and two interleaved rounds for Vulkan; each column reports the independent minimum for that metric and build across rounds (not all columns from one chosen round, and speed-ups are the ratio of the independent frame minima). "Mesh draws" is total time inside `jb_draw_mesh_ex`; "`jb_frame` less raster pool" on software is `jb_frame` minus the time spent in `jbi_pool_run` rasterising jobs (so it covers scanout and widening — including the parallel widening job after 0.8.2 — and, on 1 thread where `jbi_pool_run` is not used, software rasterising on the calling thread as well).
- **`jb-bench` method:** `--workloads first-light,heavy,fill --scales 3,4,8 --threads 1,8,16 --options off --frames 60 --warmup 5 --max-time 3`, before and after interleaved, two rounds, reporting the minimum of the per-round medians.

### Where caller time went before (demo, 3x, 8 threads, GCC)

Measured in a separate initial baseline profiling set with the same wrapped driver (best of two baseline rounds) and `perf` (`-e task-clock:u --call-graph fp`, filtered to the calling thread):

| Part | ms per frame |
|---|---:|
| Whole frame | 7.06 |
| `jb_draw_mesh_ex` (282 calls, about 12,500 faces, about 5,500 records) | 3.71 |
| — of which per-face geometry (`jbi_geom_face`: GTE, lighting, clipping) | about 2.6 |
| — of which splitter and record creation (`jbi_draw3d_add_face`) | about 0.95 |
| — of which per-draw checks and set-up, statistics, debug IDs | about 0.14 |
| The demo's own work and palette writes | about 0.55 |
| `jb_end_frame` (ordering-table walk: GP0 words, decode, queue policy, set-up) | 0.55 |
| `jb_frame` rasterising (worker pool) | 1.99 |
| `jb_frame` scanout and widening (serial) | 0.26 |

In that initial baseline profiling set (separate from the A/B tables below), the worker pool sat idle for about 5.0 ms of the 7.06 ms frame (71%), and for 91% of the frame at 1x; at 8x, serial scanout and widening took 2.0–2.3 ms (about 55% widening and 45% copying the 15-bit frame).

### Demo, software backend, ms per frame

Independent per-metric minima over three interleaved rounds (load average 7.3–24.1, median 18.7):

| Compiler | Scale | Threads | Frame before | Frame after | Speed-up | Mesh draws before | Mesh draws after | `jb_frame` less raster pool before | `jb_frame` less raster pool after |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|
| clang | 1x | 1 | 7.42 | 7.77 | 0.95x | 5.11 | 5.39 | 0.04 | 0.03 |
| clang | 1x | 4 | 7.97 | 5.23 | 1.53x | 5.32 | 2.57 | 0.04 | 0.03 |
| clang | 1x | 8 | 8.58 | 5.90 | 1.46x | 5.28 | 1.94 | 0.04 | 0.04 |
| clang | 1x | 16 | 9.25 | 5.70 | 1.62x | 4.99 | 2.02 | 0.04 | 0.04 |
| clang | 3x | 1 | 16.22 | 17.51 | 0.93x | 5.02 | 5.21 | 9.66 | 10.66 |
| clang | 3x | 4 | 11.70 | 6.72 | 1.74x | 5.27 | 1.98 | 0.32 | 0.23 |
| clang | 3x | 8 | 7.29 | 4.70 | 1.55x | 4.02 | 1.49 | 0.24 | 0.20 |
| clang | 3x | 16 | 8.54 | 5.65 | 1.51x | 4.17 | 1.51 | 0.25 | 0.21 |
| clang | 8x | 4 | 20.24 | 16.23 | 1.25x | 4.17 | 1.79 | 2.04 | 0.91 |
| clang | 8x | 8 | 16.38 | 12.74 | 1.29x | 4.01 | 1.51 | 2.00 | 0.85 |
| clang | 8x | 16 | 16.22 | 12.05 | 1.35x | 4.10 | 1.52 | 2.05 | 0.82 |
| gcc | 1x | 1 | 5.87 | 6.17 | 0.95x | 3.77 | 3.94 | 0.06 | 0.03 |
| gcc | 1x | 4 | 5.00 | 3.32 | 1.51x | 3.61 | 1.85 | 0.06 | 0.03 |
| gcc | 1x | 8 | 6.76 | 4.21 | 1.60x | 4.39 | 1.64 | 0.07 | 0.03 |
| gcc | 1x | 16 | 8.39 | 5.69 | 1.48x | 4.38 | 1.73 | 0.08 | 0.03 |
| gcc | 3x | 1 | 16.66 | 17.26 | 0.97x | 4.69 | 5.08 | 10.26 | 10.41 |
| gcc | 3x | 4 | 11.96 | 9.61 | 1.24x | 5.01 | 2.55 | 0.34 | 0.30 |
| gcc | 3x | 8 | 11.12 | 8.33 | 1.34x | 4.90 | 1.85 | 0.33 | 0.30 |
| gcc | 3x | 16 | 13.05 | 9.43 | 1.38x | 4.74 | 1.85 | 0.36 | 0.30 |
| gcc | 8x | 4 | 24.34 | 19.74 | 1.23x | 4.57 | 1.98 | 2.47 | 1.01 |
| gcc | 8x | 8 | 20.19 | 17.20 | 1.17x | 4.67 | 1.85 | 2.51 | 1.03 |
| gcc | 8x | 16 | 24.24 | 21.77 | 1.11x | 5.16 | 2.23 | 2.83 | 1.14 |

The 1-thread rows take the unchanged serial mesh-geometry path (direct 15-bit scanout still applies); measured whole frames were 3.6–8.0% slower (`16.22 → 17.51` ms on Clang at 3x is +8.0%), which is hard to separate from the heavy background load. On 1 thread at 3x, software rasterising runs on the calling thread outside `jbi_pool_run`, so it appears inside the "`jb_frame` less raster pool" column.

At 3x on 8 threads (Clang), mesh draw time dropped from 4.02 ms to 1.49 ms (whole frame 7.29 → 4.70 ms, 1.55x); at 8x on 8 threads, parallel mesh geometry and parallel widening together cut the frame from 16.38 to 12.74 ms (1.29x), with `jb_frame` less raster pool dropping from 2.00 to 0.85 ms. What remains of mesh draws on the calling thread is the in-order replay of captured records (measured at about 0.5 ms in the earlier prototype profile), per-draw set-up and job start/close across about 282 mesh draws per frame (44 faces on average; about 48 are below 16 faces and stay serial, leaving about 234 eligible ordered jobs per frame, or ~281 / ~234 in the 8x sample), and the calling thread's own share of the faces.

### `jb-bench`, software backend, GCC, ms per frame

`jb-bench`'s workloads use the console-level API rather than `jb_draw_mesh`, so only `jb_frame` changes: the software backend widens straight from its VRAM plane at every scale, and at 4x and 8x (1.2 and 4.9 Mpx, each unwrapped frame one eligible run of `>= 2^20` shown BGR555 pixels) the rows are shared across multiple available workers. Minimum of per-round medians over two interleaved rounds (load average 12.3–31.4 at recorded run endpoints):

| Workload | Scale | Threads | Frame before | Frame after | `jb_frame` before | `jb_frame` after |
|---|---|---|---:|---:|---:|---:|
| `first-light` | 3x | 1 | 2.44 | 2.38 | 0.22 | 0.18 |
| `first-light` | 3x | 8 | 0.74 | 0.72 | 0.19 | 0.16 |
| `first-light` | 3x | 16 | 0.83 | 0.81 | 0.18 | 0.16 |
| `first-light` | 4x | 1 | 4.02 | 4.00 | 0.42 | 0.42 |
| `first-light` | 4x | 8 | 1.23 | 0.95 | 0.36 | 0.08 |
| `first-light` | 4x | 16 | 1.29 | 1.05 | 0.34 | 0.07 |
| `first-light` | 8x | 1 | 15.25 | 14.61 | 1.95 | 1.71 |
| `first-light` | 8x | 8 | 4.95 | 3.97 | 1.69 | 0.74 |
| `first-light` | 8x | 16 | 4.89 | 3.75 | 1.73 | 0.71 |
| `heavy` | 3x | 1 | 7.76 | 7.62 | 0.26 | 0.22 |
| `heavy` | 3x | 8 | 2.40 | 2.35 | 0.21 | 0.17 |
| `heavy` | 3x | 16 | 2.71 | 2.44 | 0.22 | 0.17 |
| `heavy` | 4x | 1 | 12.48 | 12.07 | 0.48 | 0.45 |
| `heavy` | 4x | 8 | 3.64 | 3.34 | 0.39 | 0.11 |
| `heavy` | 4x | 16 | 3.85 | 3.48 | 0.40 | 0.11 |
| `heavy` | 8x | 1 | 41.83 | 41.67 | 2.12 | 1.83 |
| `heavy` | 8x | 8 | 11.82 | 10.55 | 2.08 | 0.84 |
| `heavy` | 8x | 16 | 11.19 | 9.99 | 2.07 | 0.81 |
| `fill` | 3x | 1 | 11.10 | 11.03 | 0.23 | 0.20 |
| `fill` | 3x | 8 | 2.78 | 2.84 | 0.21 | 0.18 |
| `fill` | 3x | 16 | 2.55 | 2.85 | 0.21 | 0.24 |
| `fill` | 4x | 1 | 18.21 | 18.03 | 0.46 | 0.46 |
| `fill` | 4x | 8 | 4.57 | 4.31 | 0.37 | 0.13 |
| `fill` | 4x | 16 | 4.32 | 4.17 | 0.41 | 0.12 |
| `fill` | 8x | 1 | 65.62 | 64.86 | 1.99 | 1.69 |
| `fill` | 8x | 8 | 17.08 | 16.01 | 1.92 | 0.82 |
| `fill` | 8x | 16 | 13.88 | 12.95 | 1.88 | 0.78 |

The Clang `jb-bench` rounds were omitted because background load spiked mid-run in round 1 (`11.4 → 19.5`) and stayed high across round 2 (`31.4–43.4`, with its second "after" pass at `35.0–43.4`).

### Demo on Vulkan, RADV RAPHAEL_MENDOCINO (Radeon 610M), GCC, ms per frame

Vulkan contexts now create a lazy context-owned CPU worker pool for mesh faces and eligible `jb_frame` widening runs, sized by `jb_config.threads` / `jb_set_threads`; at 1 thread CPU mesh geometry and widening stay on the calling thread while GPU raster work stays on Vulkan. Independent per-metric minima over two interleaved rounds (load average 15.7–23.1, median 19.5):

| Compiler | Scale | Threads | Frame before | Frame after | Speed-up | Mesh draws before | Mesh draws after | `jb_frame` before | `jb_frame` after |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|
| gcc | 1x | 1 | 10.89 | 10.99 | 0.99x | 5.51 | 5.61 | 3.60 | 3.56 |
| gcc | 1x | 8 | 10.97 | 7.82 | 1.40x | 5.44 | 2.22 | 3.57 | 3.54 |
| gcc | 3x | 1 | 16.38 | 16.10 | 1.02x | 5.75 | 5.57 | 8.01 | 7.95 |
| gcc | 3x | 8 | 16.05 | 12.72 | 1.26x | 5.46 | 1.98 | 7.91 | 7.89 |
| gcc | 8x | 1 | 26.06 | 26.35 | 0.99x | 5.34 | 5.45 | 17.84 | 17.94 |
| gcc | 8x | 8 | 26.47 | 22.58 | 1.17x | 5.52 | 2.08 | 17.98 | 17.34 |

On Vulkan, "`jb_frame`" is the whole call, dominated by GPU wait and read-back; at 8x on 8 threads, with parallel widening enabled, minimum whole-call `jb_frame` time was 17.34 ms against 17.98 ms before, while parallel mesh geometry cut mesh draws from 5.52 to 2.08 ms.

### What still runs on one thread

- **Ordering-table walk and console-level submission:** the walk in `jb_end_frame` (0.55 ms on the GCC 3x/8t software demo baseline; Vulkan `jb_end_frame` is higher because it also records GPU commands) and console-level `jb_prim_*` submission (in a caller-thread `perf` profile of `jb-bench`'s `heavy` at 1x on 8 threads, about 45% of caller samples alongside about 40% application/GTE work and about 10% pool rasterising) remain serial on the calling thread. Pipelining rasterisation of queued batches while the caller continues submitting would overlap these, and requires the shared queue policy (`src/raster/policy.c`) to track batches in flight (not yet implemented; see [todo.md](../todo.md)).
- **Per-draw mesh overhead:** the demo makes about 282 mesh draws per frame (~234 of them `>= 16` faces, each starting and closing an ordered pool job and replaying its captured records in order). Batching consecutive mesh draws would remove that per-draw overhead, but would require meshes to stay live past `jb_draw_mesh` and defer full-frame errors past the call that filled the frame, so it would need an opt-in API.
- **The host program's own work.**

## Frames in flight (0.9.0)

0.9.0 adds opt-in frames in flight (`jb_frame_submit` / `jb_frame_get`, `JB_FRAMES_IN_FLIGHT = 2`) and raises the Vulkan batch ring (`JBI_VK_BATCHES`) from `3` to `6` (`12 MiB` of staging buffers), letting a program build frame `n + 1` while the Vulkan backend draws and reads back frame `n`, with byte-identical output to `jb_frame` while the backend stays healthy ([docs/api.md](api.md#frames-in-flight), [docs/design.md](design.md)).

### Method and conditions

- **Build:** 0.9.0 implementation (`c491fcb`, before the final review fixes on `6867dbb`), CMake Release (`-O3 -DNDEBUG`), GCC 16.2.0, `JB_WERROR=ON`, static libraries.
- **Machine and devices:** Linux 6.18.66, AMD Ryzen 7 7700X (8 cores, 16 logical CPUs); AMD Radeon 610M (`RADV RAPHAEL_MENDOCINO`, Mesa 26.3.0 `radv`), Mesa lavapipe (`llvmpipe`, LLVM 21.1.8, 256 bits), and the software backend.
- **Load:** the machine was shared and busy. Across the 720 runs (0 errors), the 1-minute load average at each run's start was **6.3–16.5 (median 9.3)** on 16 logical CPUs (it had been ~55 a few minutes before the first round from other work on the machine, and fell during it). Treat every figure as an observation rather than an exact measurement.
- **Harness:** a standalone driver calling only the public API, running `examples/demo`'s scene (`DM_SWITCHES_CONSOLE`, `320x240`) and `jb-bench`'s three console-level workloads (options off), forcing contexts onto Vulkan with `-Wl,--wrap=jb_create` and selecting the device via `JB_VULKAN_DEVICE`. Frames follow `jb-bench`'s fixed order (`(37k + 11) mod 360`), with 5 warm-up frames and 60 timed frames (30 for lavapipe and software at 8x), no depth export and no hashing during timed runs:
  - **`jb_frame`:** draw, then `jb_frame` (the synchronous loop).
  - **`in flight`:** draw, `jb_frame_submit(jb, 0)`, then `jb_frame_get` of the frame before (two in flight); timing begins with the last warm-up frame still pending, and the final pending frame is drained inside the timed span. Wall time per frame is timed span divided by timed frames.
- **Rounds:** five interleaved rounds (every configuration once per round, `jb_frame` and in-flight adjacent with their order alternating) at 1x, 3x and 8x. The tables below give each configuration's **minimum over the five rounds**, in ms per frame; gain is `100 × (sync_ms / inflight_ms − 1)` computed before display rounding.
- **Verification:** in a separate verification pass across all 72 device/workload/scale/thread configurations, each run drew 5 warm-up and 12 measured frames and accumulated one FNV-1a hash over the ordered RGBA stream (including warm-up frames); the sync and in-flight hashes matched in every configuration (0 mismatches).
- **Lavapipe timestamp-query caveat:** during prototype profiling (which used GPU timestamp queries to separate CPU busy and GPU busy time), reading timestamp results (`vkGetQueryPoolResults`) suppressed overlap on lavapipe, whereas comparable `radv` runs retained their overlap. The final 0.9.0 measurements below come from the uninstrumented public-API harness with no timestamp queries, and product code never reads queries in the frame path.

### `radv` (Radeon 610M), ms per frame (minimum of 5 rounds)

| Workload | Scale | 1 thread: `jb_frame` | in flight | gain | 8 threads: `jb_frame` | in flight | gain |
|---|---:|---:|---:|---:|---:|---:|---:|
| `demo` | 1x | 8.68 | 5.14 | +69% | 5.91 | 3.19 | +85% |
| `demo` | 3x | 14.25 | 6.96 | +105% | 11.81 | 5.84 | +102% |
| `demo` | 8x | 24.77 | 15.48 | +60% | 21.64 | 15.69 | +38% |
| `heavy` | 1x | 1.42 | 0.71 | +99% | 1.45 | 0.70 | +105% |
| `heavy` | 3x | 4.91 | 3.06 | +61% | 4.87 | 3.06 | +59% |
| `heavy` | 8x | 14.69 | 11.61 | +27% | 13.91 | 11.78 | +18% |
| `fill` | 1x | 0.29 | 0.23 | +26% | 0.29 | 0.23 | +27% |
| `fill` | 3x | 2.59 | 2.30 | +13% | 2.62 | 2.30 | +14% |
| `fill` | 8x | 16.00 | 14.04 | +14% | 15.04 | 14.04 | +7% |
| `first-light` | 1x | 0.18 | 0.11 | +58% | 0.18 | 0.11 | +57% |
| `first-light` | 3x | 1.18 | 0.87 | +35% | 1.17 | 0.87 | +34% |
| `first-light` | 8x | 7.47 | 5.79 | +29% | 6.59 | 5.97 | +10% |

### Lavapipe (`llvmpipe`, LLVM 21.1.8, 256 bits), ms per frame (minimum of 5 rounds)

| Workload | Scale | 1 thread: `jb_frame` | in flight | gain | 8 threads: `jb_frame` | in flight | gain |
|---|---:|---:|---:|---:|---:|---:|---:|
| `demo` | 1x | 7.32 | 5.76 | +27% | 5.14 | 3.72 | +38% |
| `demo` | 3x | 14.52 | 9.53 | +52% | 12.33 | 9.67 | +27% |
| `demo` | 8x | 33.98 | 28.26 | +20% | 31.39 | 29.10 | +8% |
| `heavy` | 1x | 1.55 | 0.99 | +56% | 1.67 | 1.08 | +55% |
| `heavy` | 3x | 6.38 | 5.28 | +21% | 6.35 | 5.20 | +22% |
| `heavy` | 8x | 21.91 | 20.86 | +5% | 21.54 | 21.28 | +1% |
| `fill` | 1x | 0.47 | 0.44 | +7% | 0.47 | 0.43 | +9% |
| `fill` | 3x | 3.88 | 3.73 | +4% | 3.81 | 3.75 | +2% |
| `fill` | 8x | 21.53 | 20.72 | +4% | 20.60 | 20.95 | -2% |
| `first-light` | 1x | 0.28 | 0.26 | +8% | 0.28 | 0.25 | +12% |
| `first-light` | 3x | 1.88 | 1.64 | +15% | 1.93 | 1.67 | +16% |
| `first-light` | 8x | 10.70 | 9.84 | +9% | 10.13 | 10.18 | -1% |

### Software backend, ms per frame (minimum of 5 rounds)

| Workload | Scale | 1 thread: `jb_frame` | in flight | gain | 8 threads: `jb_frame` | in flight | gain |
|---|---:|---:|---:|---:|---:|---:|---:|
| `demo` | 1x | 5.48 | 5.42 | +1% | 2.68 | 2.68 | +0% |
| `demo` | 3x | 13.57 | 13.49 | +1% | 4.92 | 4.90 | +0% |
| `demo` | 8x | 48.84 | 48.81 | +0% | 13.74 | 13.72 | +0% |
| `heavy` | 1x | 1.17 | 1.17 | -0% | 0.73 | 0.75 | -2% |
| `heavy` | 3x | 7.51 | 7.54 | -0% | 2.38 | 2.40 | -1% |
| `heavy` | 8x | 40.12 | 40.26 | -0% | 10.41 | 10.30 | +1% |
| `fill` | 1x | 1.65 | 1.66 | -0% | 0.41 | 0.41 | -1% |
| `fill` | 3x | 11.01 | 10.97 | +0% | 2.72 | 2.73 | -0% |
| `fill` | 8x | 64.13 | 64.32 | -0% | 15.88 | 15.85 | +0% |
| `first-light` | 1x | 0.36 | 0.36 | -0% | 0.12 | 0.12 | -1% |
| `first-light` | 3x | 2.31 | 2.29 | +1% | 0.71 | 0.70 | +1% |
| `first-light` | 8x | 14.23 | 14.27 | -0% | 3.92 | 3.97 | -1% |

### What the numbers show

- **`radv` gains across every row (+7% to +105%):** workloads with a roughly even CPU/GPU split gain most — `examples/demo` reaches **+105%** at 3x on 1 thread (`14.25 → 6.96` ms) and **+102%** on 8 threads (`11.81 → 5.84` ms), and `heavy` at 1x reaches **+99% / +105%** (`1.42 → 0.71` / `1.45 → 0.70` ms). GPU-bound rows (`fill` at 3x–8x, `heavy` and `demo` at 8x) gain the CPU share (+7% to +60%).
- **Why the batch ring grew from 3 to 6:** in 3-round prototype comparisons with 3 batches (`JBI_VK_BATCHES = 3`), multi-submission frames (`examples/demo` at 3x averages about 3 submissions per frame) stalled on batch-ring backpressure when opening a batch for frame `n + 1`, limiting the 3x 1-thread gain to +50% (`14.24 → 9.49` ms) and 8x 1-thread to +29% (`24.90 → 19.23` ms). Raising `JBI_VK_BATCHES` to `6` cut 3x ring wait to about `0.01` ms/frame (lifting prototype gain to +107% at 3x and +59% at 8x; heavier 8x frames still waited `4.83–8.09` ms on the ring, and synchronous timings stayed comparable within run variation); the final 5-round measurements above reach **+105%** at 3x and **+60%** at 8x on 1 thread.
- **Lavapipe (+1% to +56%, −2% to −1% on 8x 8-thread `fill`/`first-light`):** lavapipe executes its "GPU" on the same CPU, so overlap helps most where host building and software Vulkan work do not already saturate all cores (`demo` and `heavy` at 1x–3x).
- **Software (−2% to +1%):** `jb_frame_submit` captures synchronously straight into the slot's host buffer with no extra copy, so there is no overlap and no measurable overhead.
- **`radv` in flight vs software:** on 1 thread, `radv` in flight beats software on every measured workload and scale (`demo` 3x `6.96` vs `13.49` ms, 8x `15.48` vs `48.81` ms). On 8 threads, `radv` in flight beats software on `fill` (1x–8x) and on `heavy` and `first-light` at 1x, while 8-thread software stays ahead on `demo` (`4.90` vs `5.84` ms at 3x; `13.72` vs `15.69` ms at 8x), `heavy` at 3x–8x and `first-light` at 3x–8x on this 2-CU integrated GPU — shrinking the `demo` 3x gap from `2.4x` synchronously to `1.19x`.

## Apple M4 (macOS, MoltenVK, 0.9.2)

The first arm64 and macOS figures: the software backend on the M4's CPU and the Vulkan backend on its GPU through MoltenVK, with depth export off and on and with frames in flight.

- **Machine:** Mac mini (`Mac16,10`), Apple M4 (10 CPU cores: 4 performance + 6 efficiency, 10 logical CPUs), 16 GB unified memory; the GPU is the M4's own 10-core GPU (`"Apple M4"`).
- **OS & build:** macOS 27.3 (Darwin 27.3.0, arm64); jitterbug 0.9.2 (`04842dd`), `jb-bench` built Release with Apple clang 21.0.0 (`clang-2100.5.3.3`, `-O3 -DNDEBUG`), static libraries.
- **Vulkan:** the Khronos loader 1.4.363 (nixpkgs `vulkan-loader`, the build's `JB_VULKAN_LOADER_DEFAULT`) with MoltenVK 1.4.2 built against the SPIRV-Cross revision it pins (`6c09849`, as the flake's `packages.<darwin>.moltenvk`), named by `VK_DRIVER_FILES`; implicit layers off, no validation.
- **Settings:** `--scales 1,2,4,8 --options off,on --frames 60 --warmup 5 --max-time 3` (60 frames is a target: `--max-time 3` stopped the slowest 1-thread software rows early — `fill` options on at 8x, and with depth export `heavy` options on and `fill` at 8x — at no fewer than 30 timed frames); Vulkan at `threads = 1`, software at 1 and 10 threads (`threads = 0`, one per logical CPU); depth export off and on (`--depth`); Vulkan synchronous (`jb_frame`) and in flight (`--inflight`, `jb_frame_submit` / `jb_frame_get`, two in flight).
- **Method:** the 0.6.2 method across six interleaved rounds (each round runs every configuration once: Vulkan, Vulkan depth, software, software depth, Vulkan in flight, Vulkan in flight with depth), reporting each row's **minimum over the six per-round medians**, in ms per frame. In brackets is the median of the frame's last call: `jb_frame` (scanout and widening, plus `jb_frame_depth` with depth) for software and synchronous Vulkan, and `jb_frame_submit` plus `jb_frame_get` for frames in flight, which includes waiting for the frame before.
- **Load:** the machine was otherwise idle, with no other builds or tests running. The 1-minute load average at the start of each round was 2.38, 2.67, 2.74, 3.22, 3.09 and 2.69. Across all 36 runs it was 2.26–3.65, median 2.73, mostly `jb-bench` itself; it fell to 1.51 shortly after the last round. The 15-minute average was still falling from earlier work, 8.17 → 5.75 over the 8½ minutes of the run.
- **Round-to-round spread:** the median spread is 1–2% in every column. Software at 1 and 10 threads stays within 10% at most. Vulkan reached 32% (synchronous `first-light` options off 2x) and 18% (in flight, the same row), in one noisy round; the minimum ignores it.

### Software backend, minimum of 6 interleaved rounds, ms/frame (bracketed: median `jb_frame` time in ms, plus `jb_frame_depth` when depth is on)

| Workload | Options | Scale | 1 thread | 10 threads | 1 thread, depth | 10 threads, depth |
|---|---|---|---:|---:|---:|---:|
| `first-light` | off | 1x | 0.178 (0.02) | 0.118 (0.02) | 0.332 (0.02) | 0.162 (0.03) |
| `first-light` | off | 2x | 0.628 (0.07) | 0.268 (0.08) | 1.361 (0.08) | 0.429 (0.10) |
| `first-light` | off | 4x | 1.855 (0.26) | 0.495 (0.07) | 4.757 (0.34) | 1.164 (0.17) |
| `first-light` | off | 8x | 7.942 (1.51) | 1.856 (0.42) | 19.136 (2.02) | 4.610 (0.93) |
| `first-light` | on | 1x | 0.429 (0.02) | 0.174 (0.02) | 0.586 (0.02) | 0.219 (0.03) |
| `first-light` | on | 2x | 1.163 (0.07) | 0.368 (0.08) | 1.898 (0.08) | 0.542 (0.10) |
| `first-light` | on | 4x | 3.950 (0.26) | 0.873 (0.07) | 6.946 (0.34) | 1.561 (0.17) |
| `first-light` | on | 8x | 15.957 (1.49) | 3.279 (0.41) | 27.647 (2.00) | 6.138 (0.93) |
| `heavy` | off | 1x | 0.680 (0.02) | 0.559 (0.02) | 1.058 (0.02) | 0.699 (0.03) |
| `heavy` | off | 2x | 2.446 (0.07) | 1.040 (0.08) | 3.664 (0.08) | 1.368 (0.09) |
| `heavy` | off | 4x | 6.773 (0.26) | 1.936 (0.08) | 11.352 (0.34) | 2.984 (0.16) |
| `heavy` | off | 8x | 23.552 (1.53) | 5.554 (0.41) | 40.580 (1.98) | 9.643 (0.92) |
| `heavy` | on | 1x | 1.384 (0.02) | 0.807 (0.02) | 1.691 (0.02) | 0.891 (0.03) |
| `heavy` | on | 2x | 3.652 (0.07) | 1.339 (0.08) | 4.773 (0.08) | 1.646 (0.10) |
| `heavy` | on | 4x | 10.624 (0.26) | 2.766 (0.08) | 15.175 (0.34) | 3.753 (0.16) |
| `heavy` | on | 8x | 37.733 (1.54) | 8.271 (0.41) | 55.683 (1.99) | 12.483 (0.92) |
| `fill` | off | 1x | 1.040 (0.02) | 0.257 (0.02) | 1.471 (0.02) | 0.386 (0.03) |
| `fill` | off | 2x | 3.097 (0.07) | 0.730 (0.07) | 6.675 (0.09) | 1.434 (0.10) |
| `fill` | off | 4x | 8.575 (0.26) | 1.825 (0.08) | 23.002 (0.38) | 4.665 (0.18) |
| `fill` | off | 8x | 30.073 (1.53) | 6.583 (0.43) | 88.212 (1.85) | 17.274 (0.90) |
| `fill` | on | 1x | 2.287 (0.02) | 0.548 (0.02) | 3.257 (0.02) | 0.764 (0.03) |
| `fill` | on | 2x | 6.657 (0.07) | 1.388 (0.07) | 10.501 (0.09) | 2.135 (0.10) |
| `fill` | on | 4x | 22.893 (0.26) | 4.404 (0.10) | 38.077 (0.41) | 7.329 (0.18) |
| `fill` | on | 8x | 86.138 (1.50) | 15.804 (0.41) | 147.677 (2.10) | 26.784 (0.92) |

### Vulkan on the M4 GPU (MoltenVK 1.4.2), minimum of 6 interleaved rounds, ms/frame (bracketed: median `jb_frame` time in ms, plus `jb_frame_depth` when depth is on; in flight, median `jb_frame_submit` + `jb_frame_get` time), `threads = 1`

| Workload | Options | Scale | `jb_frame` | `jb_frame`, depth | in flight | in flight, depth |
|---|---|---|---:|---:|---:|---:|
| `first-light` | off | 1x | 0.501 (0.18) | 0.763 (0.41) | 0.218 (0.21) | 0.235 (0.22) |
| `first-light` | off | 2x | 0.712 (0.28) | 1.085 (0.53) | 0.308 (0.30) | 0.378 (0.37) |
| `first-light` | off | 4x | 1.294 (0.54) | 2.038 (1.01) | 0.578 (0.56) | 0.834 (0.82) |
| `first-light` | off | 8x | 3.041 (1.47) | 5.328 (2.60) | 1.520 (1.50) | 3.269 (3.24) |
| `first-light` | on | 1x | 0.627 (0.20) | 0.903 (0.43) | 0.213 (0.20) | 0.242 (0.23) |
| `first-light` | on | 2x | 0.821 (0.25) | 1.193 (0.53) | 0.359 (0.35) | 0.431 (0.42) |
| `first-light` | on | 4x | 1.593 (0.55) | 2.416 (1.05) | 0.819 (0.81) | 1.258 (1.24) |
| `first-light` | on | 8x | 4.316 (1.43) | 6.435 (2.63) | 2.883 (2.85) | 4.294 (4.26) |
| `heavy` | off | 1x | 1.345 (0.22) | 2.407 (0.43) | 0.560 (0.20) | 1.333 (0.55) |
| `heavy` | off | 2x | 2.164 (0.32) | 3.100 (0.57) | 0.997 (0.44) | 1.679 (1.00) |
| `heavy` | off | 4x | 2.864 (0.58) | 4.615 (1.00) | 1.374 (0.79) | 2.901 (1.93) |
| `heavy` | off | 8x | 5.430 (1.46) | 9.610 (2.58) | 3.151 (2.48) | 6.977 (5.41) |
| `heavy` | on | 1x | 3.582 (0.21) | 5.481 (0.46) | 2.764 (1.10) | 4.519 (2.64) |
| `heavy` | on | 2x | 3.400 (0.31) | 4.429 (0.55) | 2.144 (1.43) | 2.981 (1.15) |
| `heavy` | on | 4x | 4.993 (0.53) | 6.595 (1.01) | 3.576 (1.92) | 4.903 (2.63) |
| `heavy` | on | 8x | 10.428 (1.46) | 14.056 (2.59) | 8.096 (5.68) | 12.683 (7.97) |
| `fill` | off | 1x | 0.572 (0.21) | 0.888 (0.43) | 0.167 (0.17) | 0.217 (0.21) |
| `fill` | off | 2x | 0.897 (0.29) | 1.616 (0.60) | 0.365 (0.36) | 0.704 (0.70) |
| `fill` | off | 4x | 1.800 (0.58) | 3.446 (1.04) | 0.935 (0.93) | 2.378 (2.38) |
| `fill` | off | 8x | 4.745 (1.45) | 11.316 (2.62) | 3.224 (3.22) | 9.371 (9.36) |
| `fill` | on | 1x | 0.793 (0.20) | 1.223 (0.47) | 0.376 (0.37) | 0.484 (0.48) |
| `fill` | on | 2x | 1.472 (0.30) | 1.929 (0.56) | 0.913 (0.91) | 1.190 (1.19) |
| `fill` | on | 4x | 3.663 (0.56) | 5.433 (1.04) | 2.921 (2.92) | 4.304 (4.30) |
| `fill` | on | 8x | 12.591 (1.49) | 17.639 (2.61) | 11.276 (11.27) | 18.025 (17.98) |

### What the numbers show (Apple M4)

- **The ~0.18–0.22 ms round trip at 1x:** a synchronous Vulkan frame ends with `jb_frame` submitting the batch, waiting for MoltenVK and Metal to finish it and reading the frame back. That costs about `0.18–0.22` ms whatever the workload (the bracketed `jb_frame` times at 1x), so at 1x synchronous Vulkan loses to software: `first-light` options off `0.501` ms against `0.178` on 1 thread and `0.118` on 10 threads. Frames in flight hide that wait behind the next frame's drawing: `first-light` 1x `0.501 → 0.218` ms (+130%), `heavy` options off 1x `1.345 → 0.560` (+140%) and `fill` options off 1x `0.572 → 0.167` (+243%).
- **Vulkan against 10-thread software, options off:**
  - **8x, in flight:** Vulkan beats 10-thread software on all three workloads: `first-light` `1.520` vs `1.856` ms, `heavy` `3.151` vs `5.554` (1.76x) and `fill` `3.224` vs `6.583` (2.04x — up to 2.0x on `fill`).
  - **8x, synchronous:** Vulkan is ahead only on `fill` (`4.745`), level on `heavy` (`5.430`) and behind on `first-light` (`3.041`).
  - **1x:** software stays ahead except on `fill` in flight (`0.167` vs `0.257`).
- **Options on:**
  - **`fill` 8x:** Vulkan stays ahead: `12.591` ms synchronous and `11.276` in flight, against `15.804` for 10-thread software.
  - **`heavy` 8x:** Vulkan is level with 10-thread software in flight (`8.096` vs `8.271` ms; synchronous is `10.428`).
  - **Anomaly — `heavy` 1x:** on Vulkan, `heavy` with options on at 1x (`3.582` ms synchronous, `2.764` in flight, against `1.384` for 1-thread software) takes longer than its own 2x frame (`3.400` synchronous, `2.144` in flight; with depth export, `5.481` vs `4.429` synchronous and `4.519` vs `2.981` in flight). An earlier loaded run showed the same (`3.526` against `3.363`), so this is reproducible. It was a work-accounting bug, fixed after 0.9.3: see [Tiled work weights (Apple M4, after 0.9.3)](#tiled-work-weights-apple-m4-after-093).
- **Depth export:**
  - **Vulkan:** at 8x it adds the depth read-back: `fill` options off goes from `4.745` to `11.316` ms synchronous and from `3.224` to `9.371` in flight.
  - **Software:** depth costs more there, `fill` options off at 8x going from `6.583` to `17.274` ms on 10 threads and from `30.073` to `88.212` on 1 thread.
  - **Which backend wins:** with depth, Vulkan in flight beats 10-thread software at 4x–8x on every workload with options off, and on `first-light` and `fill` with options on; with options on, `heavy` stays faster on software (`3.753` vs `4.903` ms at 4x, and `12.483` vs `12.683` at 8x).

## Tiled work weights (Apple M4, after 0.9.3)

Fixing the [`heavy` 1x anomaly](#what-the-numbers-show-apple-m4): the Vulkan backend cuts its drawing into submissions of a bounded amount of work (`JBI_VK_BATCH_WORK`, `2^24` units) by an estimate of each record's cost (`src/vk/draw.c`, `tiled_work`). Through 0.9.3, a perspective-correct triangle drawn tiled at 1x was charged the serial 1x weight, `32` units a pixel (`64` with depth export), four times its measured tiled cost (`8` at a span of 1, `2` at 8) and four times what the same triangle costs in the scaled pass. Gemini 4 Neon (through Antigravity) found this and measured the rest of this paragraph with scratch harnesses; the cause was then checked against the code. `heavy` with options on at 1x was estimated at more work than at 2x, about `79` million units (`158` million with depth) against `36` million. Its one 1x draw dispatch was cut into 5–9 dispatches, each a strip of the screen behind a barrier, and into 6–12 submissions, more than the batch ring's 6, so the CPU waited mid-frame. On the M4's 10 GPU cores a strip leaves most of them idle: GPU timestamps on one frame gave `1.21` ms for the uncut dispatch against `2.67` ms for the five cut ones (`1.38` against `4.54` ms with depth). On the 2-compute-unit Radeon 610M a strip already fills the GPU, which is why `radv` never showed it.

Tiled records now weigh by their span in both passes (`8` at a span of 1, the scaled pass's old weight at every span, `5` at 2, `3` at 3–4 and `2` above; the default spans are 4 at 1x and 8 scaled), and a depth sharing the triangle's W plane adds a quarter rather than doubling it. Serial drawing (`draw_serial`) keeps its weights. Pixels are unchanged: `jb-bench --check` (with `--depth` and `--inflight`) and `packages.aarch64-darwin.gpu-checks` (87 `vk`-labelled and 31 device/API tests) pass on the M4.

The table below was measured on the same Mac mini as above (macOS 27.3, MoltenVK 1.4.2, Nix loader, implicit layers off), with `jb-bench --backend vk --scales 1,2,4,8 --threads 1 --options off,on --frames 60 --warmup 5 --max-time 3`, 0.9.3 (`8a3324d`) against the fix, both built Release with clang 21.1.8 from the dev shell, alternating the two builds over three rounds of all four modes, with no other builds or tests running. Each cell is the minimum over the three rounds' medians, ms/frame. `first-light`, which has few perspective-correct pixels, moved within the rounds' noise (−11% to +8%); rows with options off and no depth draw the same submissions before and after, so their differences are noise too.

| Workload | Options | Scale | `jb_frame` | `jb_frame`, depth | in flight | in flight, depth |
| `heavy` | off | 1x | 1.390 → 1.410 (+1%) | 2.408 → 2.046 (-15%) | 0.568 → 0.566 (-0%) | 1.321 → 0.796 (-40%) |
| `heavy` | off | 2x | 2.194 → 2.202 (+0%) | 3.145 → 3.104 (-1%) | 0.988 → 1.007 (+2%) | 1.661 → 1.572 (-5%) |
| `heavy` | off | 4x | 2.861 → 2.831 (-1%) | 4.631 → 4.435 (-4%) | 1.370 → 1.370 (+0%) | 2.900 → 2.618 (-10%) |
| `heavy` | off | 8x | 5.469 → 5.413 (-1%) | 9.749 → 9.339 (-4%) | 3.176 → 3.169 (-0%) | 6.818 → 6.371 (-7%) |
| `heavy` | on | 1x | 3.594 → 2.594 (-28%) | 5.473 → 3.225 (-41%) | 2.759 → 1.685 (-39%) | 4.447 → 1.980 (-55%) |
| `heavy` | on | 2x | 3.382 → 3.256 (-4%) | 4.498 → 3.814 (-15%) | 2.150 → 1.961 (-9%) | 3.003 → 2.320 (-23%) |
| `heavy` | on | 4x | 4.958 → 4.667 (-6%) | 6.612 → 5.762 (-13%) | 3.580 → 3.117 (-13%) | 4.909 → 3.913 (-20%) |
| `heavy` | on | 8x | 10.379 → 9.872 (-5%) | 14.116 → 13.066 (-7%) | 8.124 → 7.365 (-9%) | 11.376 → 9.683 (-15%) |
| `fill` | off | 1x | 0.517 → 0.568 (+10%) | 0.906 → 0.901 (-1%) | 0.175 → 0.170 (-3%) | 0.220 → 0.223 (+1%) |
| `fill` | off | 2x | 0.812 → 0.904 (+11%) | 1.611 → 1.606 (-0%) | 0.366 → 0.359 (-2%) | 0.705 → 0.708 (+0%) |
| `fill` | off | 4x | 1.628 → 1.754 (+8%) | 3.403 → 3.264 (-4%) | 0.936 → 0.915 (-2%) | 2.377 → 2.092 (-12%) |
| `fill` | off | 8x | 4.701 → 4.742 (+1%) | 11.395 → 10.482 (-8%) | 3.222 → 3.178 (-1%) | 9.165 → 7.741 (-16%) |
| `fill` | on | 1x | 0.747 → 0.789 (+6%) | 1.204 → 1.247 (+4%) | 0.376 → 0.370 (-2%) | 0.495 → 0.444 (-10%) |
| `fill` | on | 2x | 1.468 → 1.379 (-6%) | 1.930 → 1.956 (+1%) | 0.901 → 0.900 (-0%) | 1.190 → 1.104 (-7%) |
| `fill` | on | 4x | 3.663 → 3.559 (-3%) | 5.401 → 4.591 (-15%) | 2.939 → 2.714 (-8%) | 4.214 → 3.530 (-16%) |
| `fill` | on | 8x | 12.550 → 11.658 (-7%) | 17.678 → 16.001 (-9%) | 11.142 → 10.134 (-9%) | 15.551 → 13.582 (-13%) |

- **`heavy` options on, 1x:** 28–55% faster in every column, and now faster than its own 2x frame (`2.594` against `3.256` ms synchronous, `1.685` against `1.961` in flight).
- **Elsewhere:** perspective-correct and depth-export frames at 2x–8x gain 4–23% from fewer cuts (`heavy` options on, depth export, in flight: `3.003` → `2.320` ms at 2x), and depth export with options off gains at 1x (`heavy` in flight, depth: `1.321` → `0.796` ms).
- **Not measured:** AMD `radv`, lavapipe, NVIDIA and Intel. The change lowers the estimate for large spans, so a full submission holds more drawing there than before, though no more than the measured `~90` ms of tiled drawing on the Radeon 610M that `JBI_VK_BATCH_WORK` was sized for.

## 0.99.0 to 0.99.1

What the changes in the sections below add up to: AMD Ryzen 7 7700X, GCC 16.2.0 Release builds of 0.99.0 (`88ee327`) and 0.99.1's code (`faa00fc`), on 2026-12-26, with two of its 16 logical CPUs busy with other work. Pixels are the same.

| | 0.99.0 | 0.99.1 | Times as fast |
|---|---:|---:|---:|
| `examples/demo`, 1x, 1 thread | 5.5 ms | 2.6 ms | 2.1 |
| `examples/demo`, 1x, 4 threads | 3.0 ms | 2.2 ms | 1.4 |
| `examples/demo`, 2x, 1 thread | 10.1 ms | 5.3 ms | 1.9 |
| `examples/demo`, 2x, 4 threads | 5.0 ms | 3.6 ms | 1.4 |
| `examples/demo`, 3x, 1 thread | 14.5 ms | 7.6 ms | 1.9 |
| `examples/demo`, 3x, 4 threads | 7.4 ms | 5.5 ms | 1.3 |
| 111 frames of `examples/afterglow` (1x, 3x, Guided), 1 thread | 3.25 s | 1.88 s | 1.7 |
| The same, 4 threads | 1.53 s | 1.00 s | 1.5 |

The demo's rows are the least of six interleaved runs of 100 frames, start-up and the hash of each frame included; Afterglow's the least of three. `tools/jb-bench/compare.sh` over its 18 cases (`first-light`, `heavy` and `fill`, options off and on, 1x, 2x and 4x), as geometric means: 2.35 times as fast on 1 thread, 2.05 on 4 and 2.11 on 8. By vector instructions, on one thread and a busy machine: 2.05 with SSE2 alone (`JBI_NO_AVX512`, `JBI_NO_AVX2`), 2.41 with AVX2 and 2.61 with AVX-512.

## Vector rows (after 0.99.0)

On x86-64 and arm64 the software renderer draws triangles and rectangles eight pixels at a time (`src/soft/vspan.c`; [design.md](design.md#software-backend-and-threading)). Pixels, depths and stored hashes are unchanged. The original SSE2 and NEON paths work as follows.

- **Affine rows:** attributes step in 64-bit lanes exactly as the scalar loops step them. The texture window, texel addresses, modulation, dithering, blending, masking and depth writes run in 16-bit lanes; only the texel loads are scalar.
- **Perspective-correct rows:** the 128-bit planes and the exact quotients are evaluated two attributes to a vector, with one 64-bit division for all of a point's attributes instead of one each.
- **Rectangles:** above 1x each 4- or 8-bit texel is fetched once for the block of scaled pixels that shows it.
- **Interpolated depth:** converted four pixels at a time, and not evaluated where a segment wrote no depth.

**Method:** AMD Ryzen 7 7700X, GCC 16.2.0 Release builds of 0.99.0 (`88ee327`) and the change, on a shared machine (load average 4–9). Three interleaved rounds of each configuration; each cell is the least of the rounds, ms a frame: `jb-bench`'s median over 60 frames (`--warmup 1`), and for `demo-headless` (`--step 20`) the wall time of 65 frames less that of 5, over 60. Runs with one thread were taken four at a time, with four threads one at a time.

| Workload | Options | Scale | 1 thread | 1 thread, depth | 4 threads | 4 threads, depth |
|---|---|---|---|---|---|---|
| `first-light` | off | 1x | 0.36 → 0.13 | 0.58 → 0.29 | 0.14 → 0.08 | 0.29 → 0.12 |
| `first-light` | off | 2x | 1.27 → 0.55 | 2.11 → 0.99 | 0.56 → 0.32 | 0.92 → 0.45 |
| `first-light` | off | 3x | 2.39 → 1.07 | 4.41 → 2.41 | 0.80 → 0.57 | 2.07 → 1.03 |
| `first-light` | off | 4x | 4.14 → 2.08 | 7.71 → 4.23 | 1.02 → 0.53 | 2.34 → 1.47 |
| `first-light` | on | 1x | 0.60 → 0.29 | 0.83 → 0.45 | 0.24 → 0.17 | 0.30 → 0.19 |
| `first-light` | on | 2x | 1.79 → 0.90 | 2.63 → 1.35 | 0.58 → 0.48 | 1.14 → 0.51 |
| `first-light` | on | 3x | 3.53 → 1.92 | 5.50 → 3.25 | 1.48 → 0.83 | 1.70 → 1.06 |
| `first-light` | on | 4x | 6.05 → 3.70 | 9.75 → 5.55 | 1.49 → 0.94 | 2.76 → 1.81 |
| `heavy` | off | 1x | 1.17 → 0.86 | 1.78 → 1.40 | 0.76 → 0.65 | 0.99 → 0.96 |
| `heavy` | off | 2x | 4.40 → 2.39 | 6.02 → 3.54 | 1.81 → 1.23 | 2.65 → 1.75 |
| `heavy` | off | 3x | 7.58 → 3.54 | 11.38 → 6.20 | 3.43 → 2.13 | 5.39 → 3.15 |
| `heavy` | off | 4x | 12.15 → 5.24 | 18.37 → 9.99 | 4.73 → 2.61 | 8.10 → 4.69 |
| `heavy` | on | 1x | 2.01 → 1.80 | 2.55 → 2.23 | 1.26 → 1.10 | 1.42 → 1.23 |
| `heavy` | on | 2x | 5.51 → 4.21 | 7.12 → 5.32 | 2.80 → 2.14 | 3.61 → 2.66 |
| `heavy` | on | 3x | 10.02 → 6.82 | 13.41 → 9.39 | 4.01 → 2.99 | 6.66 → 4.48 |
| `heavy` | on | 4x | 16.12 → 10.22 | 22.14 → 15.36 | 6.74 → 4.43 | 9.71 → 5.55 |
| `fill` | off | 1x | 1.69 → 0.51 | 2.61 → 1.36 | 0.49 → 0.20 | 0.79 → 0.49 |
| `fill` | off | 2x | 6.73 → 2.65 | 10.07 → 5.56 | 1.98 → 1.21 | 3.89 → 1.81 |
| `fill` | off | 3x | 11.94 → 5.78 | 20.42 → 10.74 | 4.44 → 2.10 | 7.24 → 4.11 |
| `fill` | off | 4x | 19.77 → 10.00 | 35.71 → 19.74 | 7.19 → 3.79 | 11.55 → 7.17 |
| `fill` | on | 1x | 3.44 → 1.58 | 4.40 → 2.32 | 0.91 → 0.53 | 1.77 → 1.07 |
| `fill` | on | 2x | 10.31 → 5.09 | 13.75 → 7.28 | 3.64 → 2.08 | 3.74 → 2.78 |
| `fill` | on | 3x | 19.66 → 10.47 | 29.31 → 15.39 | 6.57 → 3.27 | 10.54 → 6.44 |
| `fill` | on | 4x | 33.61 → 19.31 | 47.61 → 25.48 | 9.46 → 6.67 | 16.58 → 9.39 |
| `examples/demo` | — | 1x | 7.02 → 6.65 | 7.63 → 7.80 | 3.40 → 3.22 | 3.85 → 3.62 |
| `examples/demo` | — | 2x | 12.09 → 9.84 | 14.23 → 11.63 | 6.18 → 5.33 | 7.18 → 6.27 |
| `examples/demo` | — | 3x | 17.22 → 12.74 | 20.77 → 14.96 | 9.26 → 7.66 | 10.33 → 8.68 |

- **Instructions a frame** (`perf stat`, user mode, one thread, less start-up), steadier than times on a busy machine: `fill` 2x off 138 → 57 million, `fill` 2x on 221 → 114, `heavy` 2x off 87 → 49, `heavy` 2x on 114 → 78, `heavy` 1x off 24 → 17, demo 3x 288 → 200 and with depth 383 → 253.
- **Slower in one case:** a primitive whose bounds touch its own texture page (or a CLUT in VRAM) keeps the scalar loops, now one a texture depth rather than one a mode: a 200 x 200 Gouraud, dithered triangle there takes 1.1 to 1.4 times as long as before.
- **Where it gains least:** `heavy` with options on, whose perspective-correct rows are short, and the demo at 1x, where geometry takes most of the frame (its 1x depth cell at one thread is noise: instructions fall 8%).
- **Size:** the rasterisers' code falls from 431 to 346 KB, as the scalar loops no longer need a copy for every mode.
- **WebAssembly** keeps the scalar loops, with the same speed as before (`heavy` 2x off 4.66 → 4.66 ms, on 7.95 → 7.89, `fill` 2x on 11.56 → 11.50; Node 24, the least of four interleaved rounds).
- **Apple M4:** `tools/jb-bench/compare.sh` with three rounds, one thread, Apple clang, on a busy machine: 1.55 times as fast over its 18 configurations, from 1.08 times (`heavy` 1x on) to 2.6 (`fill` 1x off); `heavy` 4x off 7.46 → 4.18 ms, `fill` 2x on 7.01 → 3.95.
- **Not measured:** Intel and Windows.
- **Tried and not kept:** 128-bit vectors built for AVX2 and BMI2 (`-march=x86-64-v3`) take 5–13% fewer instructions but gain at most 8% in cycles, too little for a second copy of the code and a run-time choice; scalar loops for rows of up to 4 pixels, stepping a triangle's edges from row to row without dividing, a reciprocal for the last perspective segment's steps, and waking the worker pool without its lock when no worker sleeps were all within 1–2%; vector `jb_frame` widening saved 2% of a frame.

## Geometry and set-up (after 0.99.0)

What a frame costs before its pixels are drawn: mesh faces, the GTE and primitive set-up. Pixels, depths, IDs, statistics and stored hashes are unchanged.

- **Mesh faces on the GTE path (`src/geom/pipeline.c`):** a face that needs no clipping is projected, judged and lit by the GTE's arithmetic directly, instead of through register writes and commands with the projection then repeated in `double` for the sub-pixel positions.
- **Both paths:** vertices are kept for the faces that share them (7–9% of a 1x demo frame), the clipping planes are made once a draw, and colours, normals and light are worked out only for faces that are drawn, the light once for a flat face.
- **The splitter (`src/geom/split.c`):** a triangle with a corner inside the frame needs no separating-line test, and a polygon passed through is judged once and not copied.
- **The GTE (`src/geom/gte.c`), for console-level code:** `RTPS` and `RTPT` take one pass where nothing but `IR0` saturates, and matrix products test for 44-bit overflow only where the translation allows one.
- **Set-up:** fills, and depth fills above 1x, are loops the compiler vectorises; a triangle's unused gradients are not divided; 1x rows start without a store-forwarding stall.

**Method:** Ryzen 7 7700X, Release builds of `8ffb374` and the change. The machine was heavily loaded (load average 47–65 on 16 logical CPUs), so the figures are user-mode cycles (`perf stat`, one thread): the lesser of two interleaved rounds, 155 frames less 5, `demo-headless --step 12`. Million cycles a frame:

| Workload | 1x | 2x | 3x |
|---|---|---|---|
| `examples/demo`, GTE path, GCC 16.2.0 | 47.2 → 27.5 (-42%) | 71.7 → 51.6 (-28%) | 90.6 → 71.2 (-21%) |
| the same, `--float 1` | 37.5 → 27.3 (-27%) | 61.9 → 51.6 (-17%) | 81.2 → 71.3 (-12%) |
| the same, `--depth 1` | — | — | 116.7 → 96.9 (-17%) |
| GTE path, Clang | 48.4 → 26.4 (-45%) | — | 94.3 → 72.3 (-23%) |
| `--float 1`, Clang | 35.2 → 26.1 (-26%) | — | 80.4 → 72.4 (-10%) |
| `heavy`, options off, GCC | 7.22 → 6.75 (-6%) | 22.1 → 21.2 (-4%) | 33.4 → 32.8 (-2%) |
| `heavy`, options on, GCC | 14.5 → 14.6 (+1%) | — | 55.5 → 55.2 (-1%) |

- **`heavy` gains little:** it calls the GTE itself, and its frame is mostly rasterising and the benchmark's own work. Its instructions fall 1–7%.
- **Four threads:** wall times were too noisy on that machine to give a figure. The least of seven interleaved runs of the demo went 14.2 → 10.3 ms at 1x and 18.8 → 17.0 at 3x (`--float 1`: 11.4 → 8.7, and 18.6 → 18.5).
- **At 3x** 12% of the demo's profile before the change is `demo-headless` hashing its frames, not the library.
- **Tried and not kept:** stepping triangle edges from row to row without dividing (again within noise); a larger smallest draw for the workers than 16 faces, now that a face costs less (no clear difference under load; worth measuring on an idle machine).
- **Not built:** set-up records shared between workers. Building them again accounts for a few per cent of the demo's cycles at 3x on four threads, and a shared record would have to cross cores. Nor one evaluation of the W plane for both perspective and depth: the depth rows' own plane is one 128-bit addition every eight pixels, under 1% of a 3x frame with both; their time goes to the quotients.

**A second round**, against the merged build (`d9c1b1e`, with the wider rows and the fix to the vertex cache). Same method, the least of three rounds, load average 24–30, `demo-headless` on one thread, million user cycles a frame:

| Workload | 1x | 2x | 3x |
|---|---|---|---|
| GTE path, GCC | 25.3 → 19.8 (-22%) | 47.0 → 42.4 (-10%) | 63.2 → 58.5 (-7%) |
| `--float 1`, GCC | 26.1 → 20.0 (-23%) | 48.1 → 42.4 (-12%) | 64.1 → 58.7 (-8%) |
| GTE path, `--depth 1`, GCC | — | — | 80.4 → 74.2 (-8%) |
| GTE path, Clang | 25.7 → 20.5 (-20%) | — | 65.3 → 59.9 (-8%) |

- **Faces beyond the frame:** about a third of the polygons the pipeline gave in the demo lay wholly off the frame, lit and then culled by the splitter. A mesh draw now leaves such a face out as soon as its corners are placed, with the reasons the statistics had for it (`jbi_geom_draw.frame_only`).
- **Whole faces in the frame** are written once, into their record, instead of through a zeroed template, the splitter's vertices and two copies (`add_plain` in `src/api/draw3d.c`): 5% at 1x on its own.
- **Three threads:** the least of nine interleaved runs went 4.65 → 4.32 ms at 1x and 11.1 → 10.1 at 3x. `heavy` runs the same instructions as before.
- **Not built, after profiling:** the light kept with a vertex (light is 1.5% of a 1x frame) and each vertex placed once a draw, or several at once with vectors (placing is about 2%).
- **Tried and not kept:** fewer copies between a record and the GP0 decoder (1%, within noise); again, a larger smallest draw for the workers.

## Vulkan start-up and drawing (after 0.99.0)

0.99.0 (`88ee327`) against the changes below, on the Ryzen 7 7700X desktop: its integrated Radeon 610M (Mesa 26.3.0 `radv`) and Mesa lavapipe. Pixels, depths and hashes are unchanged. The machine was shared (1-minute load average 3 to 21), so the two builds always alternated.

**Making the pipelines.** `draw.comp` was one SPIR-V module of 184 KB (203 KB with depth export), and specialisation constants chose each of its eight pipelines. A driver compiles a whole module before it drops what the constants rule out, eight times over. CMake now compiles it once for each pipeline (`JB_PERSP`, `JB_SCALED`, `JB_DEPTH_EXPORT`), into 50 to 135 KB each. On `radv` the module change alone left the machine code of seven of the eight byte for byte what it was; the eighth now reads the 1x plane, which it never writes, as read-only. The static library grew from 614 to 1003 KB.

`jb_create` (with "depth", and then `jb_set_depth_export`), one process each, median ms of 4 or 5 cold runs (an empty Mesa shader cache) and three warm ones after each:

| Device | Scale | Cold | Warm |
|---|---|---:|---:|
| `radv` | 1x | 266 → 160 (-40%) | 30 → 29 |
| `radv` | 4x | 540 → 381 (-29%) | 30 → 30 |
| `radv` | 4x, depth | 1394 → 929 (-33%) | 31 → 32 |
| lavapipe | 1x | 267 → 131 (-51%) | 252 → 114 (-55%) |
| lavapipe | 4x | 508 → 328 (-36%) | 488 → 302 (-38%) |
| lavapipe | 4x, depth | 1335 → 759 (-43%) | 1314 → 748 (-43%) |

**Perspective-correct values** (`persp.glsl`, `persp_at_w`). Each attribute was a sum of three 128-bit products, normalised by a 128-bit shift. The three products are now shifted once, to 32 fractional bits, and each attribute is summed in 64 bits. That gives the same floor except when the fraction is within 765 units of `2^-32` of the next integer (about one value in five million) or a product does not fit; then the 128-bit sum is taken as before. `vk_wide` holds triangles that come out wrong without that exact route.

**Workgroups of 32** invocations, four for each `32x32` bin, instead of one of 128.

`jb-bench --backend vk --threads 1 --frames 40 --warmup 3 --max-time 1.5` on `radv` (`--frames 30 --max-time 1` with `--depth`), median of three alternating rounds' medians, ms/frame:

| Workload | Options | Scale | Depth off | Depth on |
|---|---|---|---:|---:|
| `first-light` | off | 1x | 0.23 → 0.20 (-13%) | 0.38 → 0.38 (+0%) |
| `first-light` | off | 2x | 0.67 → 0.64 (-4%) | 1.15 → 1.11 (-3%) |
| `first-light` | off | 4x | 2.00 → 1.82 (-9%) | 3.77 → 3.72 (-1%) |
| `first-light` | off | 8x | 8.05 → 7.09 (-12%) | 15.45 → 15.07 (-2%) |
| `first-light` | on | 1x | 0.52 → 0.39 (-25%) | 0.61 → 0.49 (-20%) |
| `first-light` | on | 2x | 1.42 → 1.05 (-26%) | 1.66 → 1.33 (-20%) |
| `first-light` | on | 4x | 4.53 → 3.37 (-26%) | 5.56 → 4.49 (-19%) |
| `first-light` | on | 8x | 16.80 → 12.57 (-25%) | 20.58 → 16.82 (-18%) |
| `heavy` | off | 1x | 1.37 → 1.33 (-3%) | 2.74 → 2.62 (-4%) |
| `heavy` | off | 2x | 3.64 → 3.61 (-1%) | 5.80 → 5.94 (+2%) |
| `heavy` | off | 4x | 6.36 → 6.09 (-4%) | 11.01 → 10.57 (-4%) |
| `heavy` | off | 8x | 15.62 → 13.92 (-11%) | 29.04 → 27.43 (-6%) |
| `heavy` | on | 1x | 4.57 → 3.21 (-30%) | 4.96 → 3.60 (-27%) |
| `heavy` | on | 2x | 8.90 → 6.28 (-29%) | 9.64 → 7.17 (-26%) |
| `heavy` | on | 4x | 17.67 → 12.36 (-30%) | 19.21 → 13.82 (-28%) |
| `heavy` | on | 8x | 46.19 → 31.46 (-32%) | 51.83 → 37.68 (-27%) |
| `fill` | off | 1x | 0.34 → 0.31 (-9%) | 0.85 → 0.80 (-6%) |
| `fill` | off | 2x | 1.33 → 1.31 (-2%) | 2.93 → 2.85 (-3%) |
| `fill` | off | 4x | 4.35 → 4.30 (-1%) | 10.28 → 10.01 (-3%) |
| `fill` | off | 8x | 16.25 → 16.03 (-1%) | 39.62 → 38.19 (-4%) |
| `fill` | on | 1x | 1.80 → 1.17 (-35%) | 1.97 → 1.31 (-34%) |
| `fill` | on | 2x | 5.04 → 3.57 (-29%) | 5.48 → 3.97 (-28%) |
| `fill` | on | 4x | 18.36 → 12.76 (-31%) | 20.15 → 14.31 (-29%) |
| `fill` | on | 8x | 71.10 → 49.06 (-31%) | 79.50 → 56.04 (-30%) |

- **Options on:** 25–35% faster with depth export off, 18–34% with it on.
- **Options off:** level to 13% faster. The one slower median (`heavy` at 2x with depth, +2%) was 5% faster in a longer run of six rounds.
- **lavapipe:** level within its noise at 1x and 3x. A frame of `first-light` with options on at 3x takes 2.5% more instructions and the same cycles.
- **Not measured:** NVIDIA, Intel and Apple GPUs.

**Tried and dropped:** `spirv-opt -O` on top of the eight modules (under 5% off their compile time, larger modules, a new build tool); macros for `wide.glsl`'s one-line helpers (about 5%); an in-memory `VkPipelineCache` (not built: no two pipelines of a context are alike, and Mesa's disk cache already serves the next process); the non-perspective pipeline for the bins of a mixed dispatch without a perspective-correct triangle (40% of them in `heavy`, no gain); no barrier between the 1x and the scaled pass (none); `16x16` bins up to 4x (up to 10% slower with options off); workgroups of 64 (2% slower than 32 on average); a cheaper reciprocal and plane steps in `persp.glsl` (about 1%).

**The Vulkan tests** now share a device and its pipelines wherever a case tests neither (`jbi_vk_shared_create`), with every case and check kept. User seconds under CTest on lavapipe with validation, the two builds run side by side: `vk_entry` 48.6 → 7.9, `vk_backend_1` 43.3 → 32.7, `_2` 45.7 → 41.9 (mostly drawing), `_3` 28.5 → 5.8, `_4` 31.2 → 6.4, `api_backend_vulkan` 6.3 → 3.4, `api_backend_devices` 7.5 → 3.5 (these two from the modules alone).

## Wider software rows

Starting from `c9fc507` (the vector rows above), on a Ryzen 7 7700X, Linux, GCC 16.2, CMake Release, one thread pinned to one logical CPU. The machine was shared. Three alternating rounds of `tools/jb-bench/compare.sh OLD NEW --frames 25`, then the same with `--depth`. Each cell is the lowest median in ms per frame. Across the 18 cases at 1x, 2x and 4x the geometric mean of new time over old was 0.779 without depth and 0.748 with it.

| Workload | Options | Scale | Without depth | With depth |
|---|---|---:|---:|---:|
| first-light | off | 4x | 3.404 → 2.646 | 7.032 → 5.544 |
| heavy | off | 1x | 1.338 → 1.316 | 2.276 → 2.267 |
| heavy | on | 4x | 16.262 → 12.405 | 23.809 → 19.078 |
| fill | on | 1x | 2.648 → 1.530 | 3.854 → 2.624 |
| fill | on | 4x | 30.154 → 18.991 | 42.386 → 29.299 |

On Afterglow at 3x, perspective values took 49% of sampled CPU cycles and fetching texels another 11%. On AVX-512, all five attributes now step together between exact points. Gouraud affine rows keep eight pixels of each attribute in a register. Gathering pairs of VRAM words paid inside the row loop on this 7700X. Gather throughput varies with the CPU and its microcode. Calling a separate gather function per block slowed affine fill by 6%. Depth conversion uses a leading-zero count per lane. Unmasked copies that fit within a row can use `memmove` on every CPU when there is no depth to write.

`perf stat`, best of three interleaved pairs including start-up and hashing, with identical example hashes. Afterglow at 3x (24 frames, stride 89) took 411 → 296 million cycles and 1,000 → 584 million instructions per frame. The demo at 3x with both options and depth (41 frames, stride 62) took 152 → 125 million cycles and 338 → 264 million instructions. The demo at 1x with options off was level at 52 million cycles, with much of the time spent in geometry.

## Perspective rows and scaled Vulkan drawing

Starting at `d9c1b1e`, on a shared Ryzen 7 7700X running Linux, GCC 16.2 Release. The table gives millions of cycles per frame from `perf stat` on one pinned thread. Each comparison alternated builds with AVX-512 disabled and took the lowest count on each side. The 3x examples include start-up and hashing.

| Change | Case | Before | After |
|---|---|---:|---:|
| Write segments directly into the SSE2 row | fill 1x on | 13.18 | 11.87 |
| AVX2 over those SSE2 rows | Afterglow 3x | 363 | 299 |
| Byte loads and palette shuffles on AVX2 | Afterglow 3x | 309 | 291 |
| Prepare the depth numerator once per row | fill 3x on with depth | 83.8 | 80.8 |

Two pairs for the first change, three for the others. Afterglow ran 24 frames at stride 89. Against `d9c1b1e` compiled for x86-64-v3 the AVX2 rows including byte loads took 286 instead of 345 million cycles there. No other CPU was timed. **Tried and not kept:** idle workers that sleep after 1,024 polls instead of 4,000 cut the 1x demo's aggregate cycles with four threads from 54 to 45 million, but frames of a tenth of a millisecond (`first-light` at 1x, two threads) took 15% longer or more.

Across `jb-bench` with both options on at 1x through 4x, the revised SSE2 path saved 5% of cycles against `d9c1b1e` on SSE2, with or without depth. AVX2 saved another 25% without depth and 19% with depth. Geometric means of 12 ratios each, three runs per build in rotating order, 25 frames plus three warm-ups counted by `perf stat`. The AVX2 path adds 17 KiB of code to `vspan.o` in the full build. Define `JBI_NO_AVX512` to exercise AVX2, and both `JBI_NO_AVX512` and `JBI_NO_AVX2` for SSE2.

On the Radeon 610M with Mesa 26.3 `radv`, the scaled perspective shader reads planes prepared by the CPU. Median GPU busy time from timestamps in three alternating rounds at 3x, after three warm-up frames, fell from 46.85 to 40.63 ms for Afterglow (29 frames at stride 66), and 14.34 to 12.70 ms for the demo with both options and depth (39 frames at stride 58). These are GPU times only. CPU submission took about 0.4 ms more per frame in those examples. Of 18 `jb-bench` cases at 2x through 4x with both options on, only first-light at 2x with depth looked slower in the short runs. Seven longer pairs of 220 frames gave 1.18 → 1.07 ms there.

## 0.99.1 to 0.100.0

Apple M4, macOS 27.3, arm64, Clang 21.1.8 (`-O3 -DNDEBUG`), MoltenVK 1.4.2, 2026-12-28. The builds were `70f2f59` (0.99.1) and `d2648a6` (0.100.0 before the version bump). The Mac was shared, so small differences can be noise.

**Vulkan start-up.** Reusing the pipeline cache roughly halved median context creation time. Each case ran in 12 fresh processes at 2x with one thread, after a warm-up launch, in balanced order. The timer covered the creation call alone. The saved cache was already in memory and system caches were left warm.

| Context creation | Median (ms) | Range (ms) |
|---|---:|---:|
| 0.99.1 | 58.09 | 53.27–83.22 |
| 0.100.0, default | 59.18 | 52.94–78.49 |
| 0.100.0, `jb_create_ex` with a saved cache | 27.79 | 23.01–35.63 |

**Drawing above 1x.** The table gives frame time as a percentage of 0.99.1's time (lower is better). Each row is the geometric mean of 12 ratios, covering `first-light`, `fill` and `heavy` at 2x and 4x with options off and on. Each case used the median of six interleaved `jb-bench` runs, taking the median of 60 synchronous frames after five warm-up frames in each run, with depth export off.

| Renderer | 0.100.0, default | 0.100.0, `--no-exact-1x` |
|---|---:|---:|
| Software, four threads | 88.8% | 87.2% |
| Vulkan, one thread | 95.1% | 87.2% |

Default Vulkan results varied. Taking the fastest run of each case, as the comparison script does, gives 105.4% and 88.1% for Vulkan and 92.3% and 83.9% for software.

In a longer Vulkan run (`--backend vk --threads 1 --workloads heavy --options on --scales 2 --warmup 12 --frames 240`, six rounds), frame time went from 4.983 ms in 0.99.1 to 4.809 ms in 0.100.0, or 3.389 ms with `--no-exact-1x`. That last option calls `jb_set_exact_1x(jb, 0)`. Skipping the separate 1x pass for non-fill primitives can change the contents of 1x VRAM when the renderer averages scaled pixels on demand. Leave exact 1x on for console-accurate read-back.

## Renderer performance after 0.99.1

Compared `70f2f59` (0.99.1) with `c33df3b` on a Ryzen 7 7700X using its integrated Radeon 610M (RADV RAPHAEL_MENDOCINO). The two binaries ran the same three 320×240 workloads. Each row below gives the geometric mean of the speed-ups across both option settings and the three scales.

| Workload | CPU, 1 worker | CPU, 4 workers | Vulkan, synchronous | Vulkan, in flight |
|---|---:|---:|---:|---:|
| All 18 | 2.33× | 2.11× | 2.73× | 2.73× |
| First Light | 2.30× | 2.33× | 2.77× | 2.63× |
| Heavy | 2.22× | 1.84× | 3.11× | 3.46× |
| Fill | 2.47× | 2.20× | 2.36× | 2.24× |

### Timing method

Both builds used Clang 21.1.8, Release (`-O3 -DNDEBUG`), the project's normal instruction selection and the same Vulkan driver. The CPU supports AVX-512 including IFMA and VBMI. Each cell below is the median of three alternating run medians in milliseconds per frame, baseline → branch. The benchmark reports milliseconds to three decimal places. Each run used six warm-up frames and 97 measured frames. The order of builds reversed each round. CPU runs were pinned to logical CPU 6 or 2,3,5,6. Vulkan used one application worker with no affinity restriction.

Options on selects precise vertices and perspective correction. Depth export was off in this matrix. In-flight figures measure throughput using `--inflight`, so compare each column with its own baseline. These results describe one machine and driver.

| Workload | Scale | Options | CPU, 1 | CPU, 4 | Vulkan, sync | Vulkan, in flight |
|---|---:|---|---:|---:|---:|---:|
| First Light | 1× | off | 0.103 → 0.050 | 0.055 → 0.027 | 0.199 → 0.096 | 0.105 → 0.055 |
| First Light | 1× | on | 0.224 → 0.095 | 0.096 → 0.039 | 0.378 → 0.138 | 0.278 → 0.096 |
| First Light | 2× | off | 0.459 → 0.191 | 0.190 → 0.071 | 0.618 → 0.222 | 0.435 → 0.161 |
| First Light | 2× | on | 0.675 → 0.275 | 0.249 → 0.094 | 0.916 → 0.296 | 0.747 → 0.230 |
| First Light | 4× | off | 1.450 → 0.654 | 0.391 → 0.190 | 1.792 → 0.653 | 1.274 → 0.553 |
| First Light | 4× | on | 2.244 → 0.955 | 0.592 → 0.268 | 3.005 → 0.901 | 2.371 → 0.801 |
| Heavy | 1× | off | 0.724 → 0.466 | 0.536 → 0.382 | 1.347 → 0.708 | 0.646 → 0.414 |
| Heavy | 1× | on | 1.449 → 0.675 | 0.847 → 0.523 | 3.145 → 1.047 | 2.156 → 0.532 |
| Heavy | 2× | off | 2.090 → 0.948 | 1.020 → 0.529 | 3.451 → 1.068 | 1.952 → 0.573 |
| Heavy | 2× | on | 3.254 → 1.190 | 1.396 → 0.669 | 6.030 → 1.438 | 3.854 → 0.703 |
| Heavy | 4× | off | 4.304 → 1.975 | 1.585 → 0.825 | 6.012 → 1.960 | 3.711 → 1.168 |
| Heavy | 4× | on | 7.171 → 2.658 | 2.393 → 1.085 | 10.962 → 2.888 | 8.544 → 1.870 |
| Fill | 1× | off | 0.439 → 0.197 | 0.136 → 0.057 | 0.312 → 0.155 | 0.220 → 0.122 |
| Fill | 1× | on | 1.219 → 0.432 | 0.349 → 0.146 | 1.166 → 0.380 | 1.069 → 0.341 |
| Fill | 2× | off | 2.164 → 0.886 | 0.640 → 0.281 | 1.301 → 0.685 | 1.128 → 0.627 |
| Fill | 2× | on | 3.602 → 1.332 | 1.030 → 0.444 | 3.106 → 1.058 | 2.881 → 0.998 |
| Fill | 4× | off | 7.212 → 3.417 | 1.850 → 1.043 | 4.323 → 2.468 | 3.646 → 2.345 |
| Fill | 4× | on | 12.676 → 4.918 | 3.233 → 1.522 | 11.041 → 3.847 | 10.366 → 3.723 |

For example, run these commands in each checkout's pinned shell. Repeat for `first-light`, `heavy` and `fill`, scales 1, 2 and 4, options off and on. Use `--threads 4` with `taskset -c 2,3,5,6` for the four-worker run. Add `--inflight` to the Vulkan command for the last column.

```sh
cmake -S . -B build-perf -G Ninja -DCMAKE_BUILD_TYPE=Release -DJB_TOOLS=ON -DJB_VULKAN=ON
cmake --build build-perf --target jb-bench
bench=build-perf/tools/jb-bench/jb-bench
taskset -c 6 "$bench" --workloads heavy --scales 4 --options on --threads 1 --warmup 6 --frames 97 --csv
"$bench" --backend vk --workloads heavy --scales 4 --options on --threads 1 --warmup 6 --frames 97 --csv
```

### Moving scenes

Alternating three rounds of the headless binaries (`demo-headless` / `demo-headless-vk` with `--step 31`, `afterglow-headless` / `afterglow-headless-vk` with `--step 25`), subtracting a 5-frame start-up run from an 85-frame run to obtain milliseconds per frame over 80 frames (including per-frame hashing). One worker per process. Both builds produced identical hashes in every case.

| Scene | Scale | Settings | CPU | Vulkan |
|---|---:|---|---:|---:|
| Archipelago | 1× | off | 2.513 → 2.014 (1.25×) | 4.891 → 2.959 (1.65×) |
| Archipelago | 1× | on | 3.375 → 2.323 (1.45×) | 7.786 → 3.790 (2.05×) |
| Archipelago | 3× | on | 10.249 → 5.830 (1.76×) | 17.984 → 8.548 (2.10×) |
| Archipelago | 3× | on + depth | 11.940 → 6.545 (1.82×) | 20.946 → 9.819 (2.13×) |
| Afterglow | 1× | scene defaults | 5.023 → 3.040 (1.65×) | 11.890 → 7.890 (1.51×) |
| Afterglow | 3× | scene defaults | 35.696 → 15.332 (2.33×) | 54.187 → 22.038 (2.46×) |

### Where the time went

- CPU cycle samples on this branch still put most of the scaled Heavy raster cost in vector shading. In a late profile before the neutral lighting changes, the affine triangle loop accounted for 50% of single-worker Heavy cycles at 4× with options off. The grouped perspective loop accounted for 41% at 3× with options on. Short rows now share vector work across several rows. Long ones reuse interpolation endpoints. Packed fixed-point steps use the wider fallback whenever a bound fails.
- Vulkan timestamp comparisons isolated bin processing, perspective interpolation and frame transfer. The host now packs only the required planes, and the shader distributes short rows across lanes. On integrated devices, mapped reads and direct RGBA output avoid some host copies. Driver compilation and synchronisation still matter for short frames.
- Both backends can defer the exact 1× pass while drawing at higher scales. Visibility and [the ordering rules](design.md#exact-work-that-can-wait) determine which work can be skipped. The tests compare colour and depth, later VRAM reads and the scalar reference. No timing threshold is a correctness test.

### Memory costs

On this 64-bit build each software primitive takes 216 bytes. The 8,192-entry queue takes 1,769,472 bytes when using multiple workers or scaling. Above 1× a further 1,944,016 bytes hold the second bank, saved palettes and tracking data. Visibility borrows unused space in the command ring. The scaled pixel plane itself takes scale squared MiB.

The Vulkan host queue reserves 7,471,104 bytes for records (8,716,288 with depth) plus 2,183,192 bytes for binning and indexing. These figures exclude VRAM, staging, read-back, frame and driver allocations. Large synchronous frames on an integrated GPU can also retain a mapped RGBA buffer of four bytes per scaled pixel, rounded up to whole MiB. See [context memory](api.md#contexts-memory-and-threading).
