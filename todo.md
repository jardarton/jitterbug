# Todo

Planned work after 0.5.2. Behaviour that is a limit by design is recorded in [README.md](README.md#limitations) and [include/jitterbug.h](include/jitterbug.h).

## Planned after 0.5.2

Roughly in priority order:

- **Run the hardware probe on a real console.** `tools/probe` ([docs/probe.md](docs/probe.md)) has been verified in host simulation and in PCSX-Redux, not on a PlayStation; the docs state this wherever conformance is claimed. A run on a console (the operator recording its model and mainboard revision alongside the GPU revision and BIOS strings the probe reports) would check all 16 VRAM bits, the mask bit included, settle the seven open and confirmation lists in `tests/conformance/open/` and the testable assumptions in [docs/conformance.md](docs/conformance.md), and widen the conformance claim to what the runs verify.
- **Vulkan backend (`jitterbug_vk`) after 0.5.2.** 0.3 introduced the public Vulkan compute backend (1x–8x, byte-identical pixels verified on Mesa lavapipe and on AMD Linux `radv`, Windows NVIDIA and Windows Intel GPUs; [include/jitterbug_vk.h](include/jitterbug_vk.h)), 0.4 added device enumeration/selection and the WebAssembly stub, and 0.4.1 added finer `32x32` dispatch binning and wave-coherent perspective segments. Remaining work:
  - **Performance** ([docs/performance.md](docs/performance.md#why-vulkan-is-not-faster-yet)): overlapping frames / asynchronous read-back behind an opt-in API (such as `jb_frame_submit` / `jb_frame_get`), and a zero-copy `VkImage` hand-off for Vulkan host renderers.
  - **16x internal resolution** (above the current 8x limit).
  - **Mesa `anv` (Intel on Linux):** run the full Vulkan test matrix on Intel Linux hardware (only Windows Intel UHD 630 has been tested so far).
- **macOS support.** Windows x86-64 is now supported on both MinGW-w64 UCRT (`checks.windows`, native Win32 threads with no pthread dependency, 356 tests passing under Wine at 0.3.1; `packages.windows-vk-tests` / `tools/windows/run.ps1` verified natively on Windows 10 on NVIDIA and Intel GPUs; see [docs/testing.md](docs/testing.md#on-windows-toolswindows)) and native MSVC (`cl.exe` 19.44, `/W4 /WX /fp:strict`, two-word 128-bit integer fallback in `src/raster/wide.h`, native Win32 threads in `src/soft/workers.c`, 331/331 tests passing on Windows 10 at 0.3.1). Still to do: add macOS builds and tests.
- **Faster WebAssembly build (remaining work after 0.5.1).** 0.5.1 enabled WebAssembly SIMD by default (`JB_WASM_SIMD`), vectorised `jb_frame` widening, removed 128-bit library calls from the hot paths named in [CHANGELOG.md](CHANGELOG.md) (no longer showing up in the 3x demo profile, though cold fallbacks in `src/soft/raster_hires.c` and `src/geom/split.c` still reference `__divti3` and `__multi3`), and replaced power-of-two perspective step divisions with shifts, bringing `examples/demo` at 3x under Node from 17.45 to 15.04 ms/frame ([docs/performance.md](docs/performance.md#webassembly-050-vs-051)). What remains:
  - **WebAssembly threads:** parallelising rasterisation bands across cores is likely the biggest remaining improvement (not yet built or measured), but needs `SharedArrayBuffer` and cross-origin isolation (`COOP`/`COEP`) headers, which static hosts such as GitHub Pages cannot set.
  - **Per-pixel span loops (`hspan_*`):** the scaled span loops still dominate the 3x demo profile (the top three `hspan_*` functions take about 34%, and all `hspan_*` functions about 36%); vectorised and run-based span variants were tried and were slower on wasm under V8, so none was kept.
- **True-colour drawing.** Render directly at 24/32-bit colour depth (both backends keep 15-bit VRAM, so it needs a second pixel path in each).
- **Draw-only frames and transform interpolation helpers.** A draw-only frame mode that restores VRAM afterwards, paired with camera/transform blending helpers (with a cut threshold) for high-refresh-rate presentation.
- **`jb-view`.** A standalone viewer for `.jbt` textures and `.jbm` meshes with interactive controls for every runtime switch.
- **Depth buffer and higher precision on the Vulkan backend.** Optional Z-buffer and higher vertex/colour precision when running on Vulkan.
- **Compositing outputs (depth export).** An optional export-only per-pixel depth buffer for compositing jitterbug output into a host renderer without altering PS1 ordering-table rasterisation.
- **MDEC-style video decoder.** A decoder for full-motion video matching the console's 15-bit/24-bit look.
- **Language bindings.** Idiomatic bindings for Rust, Zig and Odin once the C API stabilises towards 1.0.
- **Real-PS1 backend via PSn00bSDK.** A separate implementation of the low-level calls targeting actual PlayStation hardware directly.
