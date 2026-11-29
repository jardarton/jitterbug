# Todo

Planned work after 0.3. Behaviour that is a limit by design is recorded in [README.md](README.md#limitations) and [include/jitterbug.h](include/jitterbug.h).

## Planned after 0.3

Roughly in priority order:

- **Run the hardware probe on a real console.** `tools/probe` ([docs/probe.md](docs/probe.md)) has been verified in host simulation and in PCSX-Redux, not on a PlayStation; the docs state this wherever conformance is claimed. A run on a console (the operator recording its model and mainboard revision alongside the GPU revision and BIOS strings the probe reports) would check all 16 VRAM bits, the mask bit included, settle the seven open and confirmation lists in `tests/conformance/open/` and the testable assumptions in [docs/conformance.md](docs/conformance.md), and widen the conformance claim to what the runs verify.
- **Vulkan backend (`jitterbug_vk`) after 0.3.** 0.3 ships the public Vulkan compute backend (1x–8x, byte-identical pixels verified on Mesa lavapipe and on AMD Linux `radv`, Windows NVIDIA and Windows Intel GPUs; [include/jitterbug_vk.h](include/jitterbug_vk.h)). Remaining work:
  - **Performance** ([docs/performance.md](docs/performance.md#why-vulkan-is-not-faster-yet)): a 64-bit fast path for ordinary scaled triangles in the compute shader, CLUT slot assignment so 1x single-threaded released runs do not split dispatches on every palette snapshot, overlapping frames / asynchronous read-back, and a zero-copy `VkImage` hand-off for Vulkan host renderers.
  - **16x internal resolution** (above the current 8x limit).
  - **Device-selection API:** enumerate and choose a Vulkan device programmatically for a game's settings menu (`JB_VULKAN_DEVICE` handles overrides meanwhile).
  - **WebAssembly stub `jitterbug_vk`:** a stub library for platforms without Vulkan whose `jb_vulkan` always fails with `JB_ERROR_UNSUPPORTED`, so programs can link `jitterbug::vulkan` everywhere and rely on `backend_fallback`.
  - **Mesa `anv` (Intel on Linux):** run the full Vulkan test matrix on Intel Linux hardware (only Windows Intel UHD 630 has been tested so far).
- **macOS and Windows support.** Windows x86-64 now has a MinGW-w64 UCRT cross build of the Vulkan test programs (`checks.windows`, using winpthreads, with 66 software tests passing under Wine and `packages.windows-vk-tests` / `tools/windows/run.ps1` verified natively on Windows 10 on NVIDIA and Intel GPUs; see [docs/testing.md](docs/testing.md#on-windows-toolswindows)). Still to do: build and run the rest of the test suite on Windows, add macOS builds and tests, add a native Win32 thread shim in `src/soft/workers.c` for MSVC, and replace or guard the GNU extensions used in the core for MSVC: a portable 128-bit integer fallback (`src/raster/wide.h` already provides two-word `jbi_w2_*` operations for the per-pixel helpers under `-DJBI_WIDE_WORDS`, though `jbi_i128` itself still aliases `__int128`, while `src/geom/split.c` and the CPU-only set-up and clamp-run helpers in `src/raster/setup.c` and `src/soft/raster_hires.c` still use `__int128` natively), and portable macros for `__attribute__((...))` (`noinline`, `always_inline`, `format`).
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
