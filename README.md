<p align="center">
  <img src="docs/images/logo.png" alt="jitterbug">
</p>

<p align="center">
  <a href="https://github.com/jardarton/jitterbug/actions/workflows/ci.yml"><img src="https://github.com/jardarton/jitterbug/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/licence-Zlib-blue.svg" alt="Licence: Zlib"></a>
</p>

<p align="center">
  <img src="docs/images/banner.png" alt="Afterglow frame 1980 split diagonally between jitterbug's 1x PlayStation look (left) and 4x enhanced look (right) across three TVs showing live kelp, sunset and aurora worlds">
</p>

<p align="center">
  <strong><a href="https://jardarton.github.io/jitterbug/">Watch Afterglow live in your browser</a></strong> — a 74-second continuous camera take through a rainy-night TV repair shop rendered in WebAssembly by jitterbug, with live PlayStation GPU switches and native-hash verification (the <a href="https://jardarton.github.io/jitterbug/archipelago/">archipelago demo</a> remains at <code>/archipelago/</code>).
</p>

**jitterbug** is a standalone C99/C11 PlayStation 1 (PS1 / PSX) software renderer — with an optional Vulkan compute backend that draws the exact same pixels — for new PS1-style games, homebrew, and native ports or clean-room reimplementations. It is a renderer, not an engine: it renders headlessly to an RGBA8 frame buffer with no GPU or window required, so you bring your own game loop, window, input and audio — or drop it straight into SDL3, raylib, a browser canvas or automated visual tests.

## Why jitterbug

- **The console's own rules, not a shader imitation.** Rather than faking the look in floating-point shaders, jitterbug implements the GPU's integer rules: fill convention, 12-bit attribute gradients, 15-bit colour with 4x4 dithering, 4- and 8-bit palette textures, the four semi-transparency blend modes, mask bits, the CLUT cache and back-to-front depth sorting.
- **Classic artefacts on runtime switches.** Toggle internal resolution (1x–8x), sub-pixel vertices, perspective-correct texturing, automatic polygon subdivision, 4x4 dithering, the CLUT cache, 16:9 widescreen, fixed-point GTE vs float geometry, coverage alpha and depth export on the fly without recreating the context (15-bit colour, shared VRAM and depth sorting are part of the renderer in 0.10; [docs/api.md](docs/api.md)).
- **The real VRAM.** Textures, palettes and display buffers share one 1024x512 16-bit VRAM, so palette animation, render-to-texture and VRAM-to-VRAM copies behave as on the console ([docs/design.md](docs/design.md)).
- **Same pixels everywhere — CPU or Vulkan.** An integer-only software rasteriser and 1x console path paired with deterministic IEEE 754 host maths (`-ffp-contract=off` / `/fp:strict`) produces identical frame hashes — and identical exported depths — across GCC, Clang and MSVC, x86-64, aarch64 and wasm32, and from 1 to 16 worker threads. The optional Vulkan backend (`jitterbug_vk`, [include/jitterbug_vk.h](include/jitterbug_vk.h)) reproduces the same pixels and depths byte for byte at 1x–8x across Mesa lavapipe, AMD Linux (`radv`), Windows NVIDIA/Intel and macOS Apple silicon via MoltenVK ([docs/determinism.md](docs/determinism.md)). Opt-in frames in flight (`jb_frame_submit` / `jb_frame_get`) overlap host frame building with Vulkan GPU drawing and read-back for identical bytes ([docs/api.md](docs/api.md#frames-in-flight)).
- **Checkable output without a window.** Always-on frame statistics (`jb_frame_stats`), a dependency-free deterministic PNG writer (`jb_frame_save_png`, `jb_png_write`), per-pixel debug draw IDs (`jb_set_debug_ids`) and `jb-view` (`png`, `sheet`, `inspect`, plus an interactive `show` window when built with raylib and raygui) let CI, coding agents and humans inspect frames and diagnose missing draws ([docs/api.md](docs/api.md#frame-statistics), [docs/tools.md](docs/tools.md#jb-view)).
- **One C99 header, no dependencies.** Strict C99 and C++11 public header ([include/jitterbug.h](include/jitterbug.h)), C11 core, no third-party runtime dependencies, no global state, and WebAssembly built in. `libjitterbug` never loads or links Vulkan; `jitterbug_vk` is optional and loads the Vulkan loader at run time so programs still start without Vulkan.

## Two API levels

- **High-level 3D/2D API (for new PS1-style games):** double-buffered frames, automatic VRAM placement, camera, lights, fog, clipping, `.jbm` meshes, `.jbt` textures, sprites, an original 8x8 bitmap font, and live switches for 1x–8x, widescreen, sub-pixel vertices, perspective-correct texturing and automatic polygon subdivision ([docs/api.md](docs/api.md)).
- **Console-level API (for ports, static recompilations, reimplementations and homebrew):** direct GP0/GP1 command words, GPUREAD/GPUSTAT, 1024x512 16-bit VRAM transfers, ordering tables and fixed-point GTE (COP2) operations.

At 1x, jitterbug reproduces the real-console results published by [ps1-tests](https://github.com/JaCzekanski/ps1-tests) for 13 named GPU programs (11 VRAM dumps compared pixel for pixel on the 15 colour bits they carry, excluding 64 uninitialised-colour pixels in `lines`, plus 2 console logs) and 1150 GTE cases; our own hardware probe ([docs/probe.md](docs/probe.md)) has not yet been run on a console, and scaled output (2x–8x) is faithful to the console's rules rather than exact ([docs/conformance.md](docs/conformance.md)).

## A taste of the API

```c
#include <jitterbug.h>

int main(void)
{
    jb_context *jb = jb_create(NULL, NULL);
    if (!jb) return 1;

    jb_set_dither(jb, 1);
    jb_begin_frame(jb, JB_RGB(16, 24, 48));

    jb_poly tri = {
        .vertices = 3, .gouraud = 1,
        .v = {
            {.x = 160, .y = 32,  .color = JB_RGB(255, 96, 64)},
            {.x = 264, .y = 200, .color = JB_RGB(64, 224, 128)},
            {.x = 56,  .y = 200, .color = JB_RGB(64, 128, 255)},
        },
    };
    jb_draw_poly(jb, &tri);
    jb_draw_text(jb, 16, 16, JB_RGB(255, 240, 200), "HELLO JITTERBUG");
    jb_end_frame(jb);

    int w = 0, h = 0;
    const uint8_t *rgba = jb_frame(jb, &w, &h); /* upload to SDL, raylib or a canvas */
    (void)rgba;

    jb_destroy(jb);
    return 0;
}
```

For a 3D lit scene see [first-light](examples/first-light/README.md), [Afterglow](examples/afterglow/README.md) (the [live showcase reel](https://jardarton.github.io/jitterbug/)) and [the archipelago demo](examples/demo/README.md) (the regression and benchmark scene, [live at `/archipelago/`](https://jardarton.github.io/jitterbug/archipelago/)); for raw GP0/GP1/GTE packets and the rest of the library see the [API tour](docs/api.md) and [include/jitterbug.h](include/jitterbug.h).

## Quick start

Add jitterbug to a CMake project with `FetchContent`:

```cmake
include(FetchContent)
FetchContent_Declare(jitterbug
  GIT_REPOSITORY https://github.com/jardarton/jitterbug.git
  GIT_TAG v0.10.0
)
FetchContent_MakeAvailable(jitterbug)

target_link_libraries(my_game PRIVATE jitterbug::jitterbug)
# Or link jitterbug::vulkan for the optional Vulkan backend (brings jitterbug::jitterbug).
```

When built as a subproject, tests, tools, examples and install rules default to `OFF`, so only `jitterbug::jitterbug` (and `jitterbug::vulkan` if Vulkan headers and `glslang` are found, or as a stub under Emscripten) is built. For `find_package(jitterbug 0.10)` (with `COMPONENTS vulkan`), `add_subdirectory`, `pkg-config`, Nix and Emscripten (WebAssembly), see [docs/getting-started.md](docs/getting-started.md).

## Limitations

What jitterbug does not do, by design or not yet (planned work is tracked in [todo.md](todo.md)):

- **A renderer, not an engine.** No windowing, input, audio, physics or scene graph; it produces an RGBA8 frame buffer for your own loop.
- **No depth buffer for drawing.** Ordering is by back-to-front depth sorting (an ordering table), just as on the console, so intersecting polygons can sort imperfectly. `jb_billboard.sort_point` (paired with a facing-weighted nearest-corner heuristic) helps keep ground-standing billboards in front of their face, per-pixel debug draw IDs (`jb_set_debug_ids` / `jb_frame_ids`) show which draw made the last non-blended write to any pixel ([docs/api.md](docs/api.md#debug-draw-ids), [examples/sort-debug](examples/sort-debug/README.md)), and export-only per-pixel depth (`jb_set_depth_export` / `jb_frame_depth`) lets a host renderer depth-test its own geometry against jitterbug's picture without changing how jitterbug draws ([docs/api.md](docs/api.md#depth-export), [examples/raylib-settings](examples/raylib-settings/README.md)).
- **15-bit drawing colour and shared VRAM.** Primitives draw in 15-bit colour (dithered at 1x) into one 1024x512 16-bit VRAM shared by display buffers, palettes and textures (up to 256x256 per page); true-colour drawing is not in 0.10.
- **Vulkan backend scope in 0.10.** `jitterbug_vk` matches the software backend's pixels, exported depths and debug draw IDs at 1x–8x and overlaps host building with GPU drawing and read-back via opt-in frames in flight (`jb_frame_submit` / `jb_frame_get`, [docs/performance.md](docs/performance.md#frames-in-flight-090)), but still reads frames back to CPU memory. 16x scaling and a zero-copy `VkImage` hand-off are not in 0.10.
- **Platforms.** Tested on Linux (`x86_64-linux` and `aarch64-linux`), macOS arm64 (Apple silicon — software renderer and Vulkan via MoltenVK; Intel Macs `x86_64-darwin` are not built or tested), WebAssembly (Emscripten, single-threaded and threaded), and Windows x86-64 (MinGW-w64 UCRT under Wine and natively on Windows 10 GPUs, plus native MSVC). See [docs/determinism.md](docs/determinism.md) and [docs/testing.md](docs/testing.md) for exact coverage.
- **Not a console emulator.** Does not emulate a PlayStation CPU, BIOS, CD-ROM, DMA or GPU timing, and does not run existing PlayStation software — it is a rendering backend you link into your own C/C++ game or native port.

## Status

**0.10.0** — prepares the stable 1.0 API. The headers now say what a program may rely on: the rules for callbacks, how long pointers stay valid, how contexts move between threads, how to check the library's version, and that struct layouts are fixed from 1.0 (later releases add calls, not fields). Every function and callback type names its calling convention (`JB_CALL`), which matters only to Windows programs built with another default (`/Gv`, `/Gz`). Apart from that and the version numbers the API is unchanged from 0.9.4, and it draws the same pixels, but the shared libraries' soversion is now `0.10`: change `find_package(jitterbug 0.9)` to `find_package(jitterbug 0.10)`, rebuild, and read [Upgrading from 0.9.4](CHANGELOG.md#upgrading-from-094). There is no API or ABI promise before 1.0; [docs/stability.md](docs/stability.md) sets out the compatibility policy that takes effect at 1.0.0. See [CHANGELOG.md](CHANGELOG.md) for release details and [todo.md](todo.md) for the roadmap.

## Documentation

- [FAQ](FAQ.md) — short answers to common questions
- [Getting started](docs/getting-started.md) — installing, linking and drawing a first frame
- [API tour](docs/api.md) — guided tour by task; [include/jitterbug.h](include/jitterbug.h) is the full reference
- [Stability](docs/stability.md) — API, ABI, pixel and file-format policy from 1.0.0
- [Design](docs/design.md) — architecture, VRAM, threading and scope
- [Formats](docs/formats.md) & [Tools](docs/tools.md) — `.jbt`/`.jbm` formats, `jb-tex`, `jb-mesh`, `jb-view` and `jb-bench`
- [Agent skill](skills/jitterbug/SKILL.md) — concise guide for coding agents using jitterbug and `jb-view`
- [Conformance](docs/conformance.md) & [Hardware probe](docs/probe.md) — console evidence, fitted rules, open questions and the MIPS probe
- [Determinism](docs/determinism.md) & [Performance](docs/performance.md) — cross-platform verification and benchmark numbers
- [Examples](examples/afterglow/README.md) — [Afterglow](examples/afterglow/README.md), [the archipelago demo](examples/demo/README.md), [first-light](examples/first-light/README.md), [raylib-settings](examples/raylib-settings/README.md) and [sort-debug](examples/sort-debug/README.md)
- [Testing](docs/testing.md), [Contributing](CONTRIBUTING.md) & [Todo](todo.md) — test suite, philosophy, rules and roadmap
- [Changelog](CHANGELOG.md) & [Security](SECURITY.md) — release history and vulnerability reporting

## Licence

Zlib licence; see [LICENSE](LICENSE). Vendored dependencies under `third_party/` keep their own licences (see `third_party/*/README.md`). "PlayStation" is a trademark of Sony Interactive Entertainment; this project is not affiliated with Sony.
