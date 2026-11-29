# Todo

Planned work after 0.1. Behaviour that is a limit by design is recorded in [README.md](README.md#limitations) and [include/jitterbug.h](include/jitterbug.h).

## Planned after 0.1

Roughly in priority order:

- **Run the hardware probe on a real console.** `tools/probe` ([docs/probe.md](docs/probe.md)) has been verified in host simulation and in PCSX-Redux, not on a PlayStation; 0.1 states this wherever it claims conformance. A run on a console (the operator recording its model and mainboard revision alongside the GPU revision and BIOS strings the probe reports) would check all 16 VRAM bits, the mask bit included, settle the seven open and confirmation lists in `tests/conformance/open/` and the testable assumptions in [docs/conformance.md](docs/conformance.md), and widen the conformance claim to what the runs verify.
- **Vulkan backend (`jitterbug_vk`).** *In progress* (`src/vk/`): our own C11 compute backend behind `jbi_backend` (`src/core/backend.h`) that reproduces the software backend bit for bit from the shared raster records and queue policy (`src/raster/`), with exact byte-for-byte parity (not tolerances) verified by the parity runner (`tests/parity.c`) on Mesa lavapipe with validation layers. Uses our own runtime `libvulkan` loader (no `volk`, no `parallel-psx`, no writable globals), so callers can fall back cleanly to software when Vulkan is unavailable. All scales the software backend supports (1x–8x) are complete — 1x and scaled VRAM planes, transfers, stale-tile resolution, scanout, checkpoints, the test-only operations and all 1x and scaled drawing (fills, triangles, lines and rectangles, untextured, textured and perspective-correct); the public API, packaging and real-hardware runs are to come, with 16x scaling and a zero-copy `VkImage` hand-off deferred.
- **macOS and Windows support.** Build and test on both platforms, add a Win32 thread shim in `src/soft/workers.c`, and replace or guard the GNU extensions used in the core for MSVC: a portable 128-bit integer fallback (`src/raster/wide.h` already provides two-word `jbi_w2_*` operations for the per-pixel helpers under `-DJBI_WIDE_WORDS`, though `jbi_i128` itself still aliases `__int128`, while `src/geom/split.c` and the CPU-only set-up and clamp-run helpers in `src/raster/setup.c` and `src/soft/raster_hires.c` still use `__int128` natively), and portable macros for `__attribute__((...))` (`noinline`, `always_inline`, `format`).
- **Automatic polygon subdivision.** Optional subdivision of large polygons to tame affine texture wobble when perspective-correct texturing is off.
- **Faster WebAssembly build.** WASM SIMD or faster hot loops: the single-threaded build without SIMD takes about 16.7 ms a frame for `examples/demo` at 3x under Node, the edge of 60 fps on a fast desktop core ([docs/performance.md](docs/performance.md)).
- **True-colour drawing.** Render directly at 24/32-bit colour depth (both backends keep 15-bit VRAM, so it needs a second pixel path in each).
- **Draw-only frames and transform interpolation helpers.** A draw-only frame mode that restores VRAM afterwards, paired with camera/transform blending helpers (with a cut threshold) for high-refresh-rate presentation.
- **`jb-view`.** A standalone viewer for `.jbt` textures and `.jbm` meshes with interactive controls for every runtime switch.
- **A raylib example.** Demonstrate embedding `jb_frame` inside a raylib loop alongside the existing SDL3 and browser examples.
- **Depth buffer and higher precision on the Vulkan backend.** Optional Z-buffer and higher vertex/colour precision when running on Vulkan.
- **Compositing outputs (coverage alpha and depth export).** Optional scanout mode mapping VRAM bit 15 to alpha (`0`/`255`) in `jb_frame` for clean cutouts, plus an optional export-only per-pixel depth buffer for compositing jitterbug output into a host renderer without altering PS1 ordering-table rasterisation.
- **MDEC-style video decoder.** A decoder for full-motion video matching the console's 15-bit/24-bit look.
- **Language bindings.** Idiomatic bindings for Rust, Zig and Odin once the C API stabilises towards 1.0.
- **Real-PS1 backend via PSn00bSDK.** A separate implementation of the low-level calls targeting actual PlayStation hardware directly.
