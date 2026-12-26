# Contributing to jitterbug

This page covers the project's philosophy, how to report bugs, how to build and check jitterbug, the rules every change must follow, how to change the public API, how the repository is organised and how golden files are updated.

## Philosophy

jitterbug has a narrow, deliberate goal: render 3D and 2D graphics by the original PlayStation GPU's rules in a small, self-contained C library. Changes are judged against five principles:

- **The console's evidenced rules first.** At 1x, hardware behaviour comes from real-console dumps first and [psx-spx](https://psx-spx.consoledev.net/graphicsprocessingunitgpu/) second, never from guesswork or emulator source code ([docs/conformance.md](docs/conformance.md)).
- **Every enhancement behind a switch, defaulting to the console.** All non-console enhancements (`scale > 1`, `precise_vertices`, `perspective_correct`, `widescreen`, `JB_GEOMETRY_FLOAT`, `subdivision`, `depth_export`) are off by default, the hardware CLUT cache starts on (`clut_cache_off = 0`), and dithering starts off (`jb_set_dither(jb, 0)`) as after a hardware `GP1(00h)` reset, so a fresh context matches the console ([docs/api.md](docs/api.md)). Enhancements must not alter 1x console behaviour when off.
- **A small, stable C99 API with no global state.** The public interface is strict C99 / C++11 ([include/jitterbug.h](include/jitterbug.h), plus [include/jitterbug_vk.h](include/jitterbug_vk.h) for the optional Vulkan backend) with opaque contexts, zero writable global state and no third-party runtime dependencies. jitterbug stays a renderer, not an engine or emulator ([docs/design.md](docs/design.md)).
- **Same pixels everywhere.** The software rasteriser (perspective-correct texturing and depth export included) and the 1x console path use integer arithmetic only, while the friendly layer and GTE projection recording (`precise_vertices` / `perspective_correct` / `depth_export`) use deterministic IEEE 754 maths (`-ffp-contract=off`), so identical calls produce identical pixels across compilers, architectures and thread counts ([docs/determinism.md](docs/determinism.md)).
- **Original assets only.** Everything authored for this repository is original; no commercial game assets, names or game-specific workarounds belong here.

Contributions that fit these principles — evidence-backed conformance fixes, bug fixes with regression tests, platform support, documentation improvements and items listed in [todo.md](todo.md) — are welcome. Changes that pull in engine features, add runtime dependencies, trade away determinism, break 1x console rules or include non-original assets will be declined.

## Reporting a bug

Before opening an issue, check [FAQ.md](FAQ.md) and [todo.md](todo.md) to see whether the behaviour is an intentional limitation or planned work. For security vulnerabilities (such as crashes or out-of-bounds reads on untrusted `.jbt`/`.jbm` files or GP0/GP1 streams), report them privately following [SECURITY.md](SECURITY.md) rather than opening a public issue.

A useful bug report includes:

- **Version:** `jb_version_string()` (or the release tag / commit; see [CHANGELOG.md](CHANGELOG.md)).
- **Platform and build:** operating system, CPU architecture, compiler and version, and CMake flags (such as `CMAKE_BUILD_TYPE`, `JB_THREADS`, `JB_VULKAN`, `JB_SANITIZE` or Emscripten).
- **Renderer settings:** backend (`jb_backend_name(jb)`), internal `scale`, active runtime switches (`precise_vertices`, `perspective_correct`, `dither`, `clut_cache`, `widescreen`, `geometry`, `frame_alpha`, `subdivision`, `depth_export`) and thread count (`threads`).
- **Minimal reproducer:** the smallest C program, asset or GP0/GP1 command list that triggers the problem.
- **Observed output:** a screenshot, PNG or frame hash alongside what you expected to see.
- **Hardware evidence (for conformance bugs):** a real-console VRAM dump or log (for example from `ps1-tests` or [docs/probe.md](docs/probe.md)), or the relevant section of [psx-spx](https://psx-spx.consoledev.net/graphicsprocessingunitgpu/).

## Building

Development uses a pinned Nix shell so every contributor builds with the same toolchains and libraries. Run build commands inside `nix develop`:

```sh
nix develop -c cmake -S . -B build -G Ninja -DJB_TOOLS=ON -DJB_EXAMPLES=ON
nix develop -c cmake --build build
nix develop -c ctest --test-dir build --output-on-failure
```

You can also configure and build directly with CMake 3.24+ and a C11 compiler (GCC or Clang) outside Nix. Plain builds test the ten checked-in conformance programs; on Linux, to include the three fetched-only programs as well, pass `-DJB_CONFORMANCE_FETCHED` pointing at the output of `nix build .#conformance-lists` (see [docs/testing.md](docs/testing.md)).

### Building on macOS

Apple silicon (`aarch64-darwin`) is supported natively, both inside Nix and with Xcode's Apple Clang:

- **With Nix (`nix develop`):** `flake.nix` provides `aarch64-darwin` outputs (no `x86_64-darwin`). `nix develop` includes CMake, Ninja, Clang, `lldb`, SDL3, raylib, raygui, Emscripten, Node, `vulkan-headers`, `vulkan-loader`, `glslang`, `vulkan-validation-layers` and the flake's MoltenVK, and sets `JB_VK_TEST_DEVICE=Apple`, `JB_VK_TEST_ICD` and `JB_VK_LAYER_PATH` so a plain configure inside `nix develop` builds and tests Vulkan on the Mac's GPU with validation.
  - **Sanitizer note on macOS 27:** nixpkgs' LLVM 21 ASan runtime (used by `nix develop`'s Clang) hangs when instrumented binaries start on macOS 27 (stalling CMake's compiler test or any instrumented binary). Run local `-DJB_SANITIZE=ON` builds with Apple Clang outside `nix develop`, or run `.#checks.aarch64-darwin.sanitize` (which uses LLVM 22).
- **Without Nix (Apple Clang / Xcode):** with CMake 3.24+ and Xcode's Clang, a plain `cmake -S . -B build && cmake --build build && ctest --test-dir build --output-on-failure` builds and tests the software renderer (Ninja is not installed by default; configure prints `"Vulkan backend disabled"` unless Vulkan headers and `glslang` are installed, e.g. via the LunarG Vulkan SDK or Homebrew). See [docs/testing.md](docs/testing.md#on-macos) for Vulkan setup, GPU checks and GUI display caveats.

### CMake options

| Option | Default | Effect |
|---|---|---|
| `JB_TESTS` | `ON` (top-level) | Build and register the CTest suite |
| `JB_TOOLS` | `OFF` | Build `jb-bench`, `jb-tex`, `jb-mesh` and `jb-view` (`jb-tex`, `jb-mesh` and `jb-view` are also built when `JB_TESTS=ON`) |
| `JB_VIEW_WINDOW` | `AUTO` | `AUTO`, `ON` or `OFF`; build `jb-view show`'s interactive window when raylib 6 and raygui 5.0+ are found via `cmake/raylib.cmake` (`ON` is a fatal configure error if missing or under Emscripten; `AUTO` and `OFF` build headless under Emscripten so `jb-view show` exits `1`) |
| `JB_EXAMPLES` | `OFF` | Build `examples/first-light` and `examples/demo` (headless, plus SDL3 windows when SDL3 is found), `examples/afterglow` (headless, plus web page/module under Emscripten), `examples/header-images`, `examples/sort-debug` (headless), and `examples/raylib-settings` (native builds when raylib 6, raygui 5.0+ and `jitterbug_vk` are found) |
| `JB_SANITIZE` | `OFF` | Enable AddressSanitizer, UndefinedBehaviorSanitizer and `float-cast-overflow` (with install rules enabled — `JB_INSTALL=ON` at the root, and `JB_INSTALL=ON` with `JB_TOOLS=ON` for tools — refuses `cmake --install` before copying any files, including when installing a tool directory alone) |
| `JB_WERROR` | `OFF` | Treat compiler warnings as errors |
| `JB_THREADS` | `ON` | Enable worker threads for rasterisation (under Emscripten, follows `JB_WASM_THREADS`: forced `OFF` by default, `ON` when `JB_WASM_THREADS=ON`) |
| `JB_WASM_THREADS` | `OFF` | Build WebAssembly targets with threads (`-pthread`, Web Workers from a pre-created pool; forces `JB_THREADS=ON` and adds `-pthread` to the installed target and `jitterbug.pc`); Emscripten only, requires cross-origin isolation in browsers |
| `JB_WASM_SIMD` | `ON` | Enable fixed-width WebAssembly SIMD (`-msimd128`, requiring Chrome 91+, Firefox 89+ or Safari 16.4+) under Emscripten; ignored elsewhere. Pass `OFF` for a scalar build targeting older engines (same pixels) |
| `JB_INSTALL` | `ON` (top-level) | Install `jitterbug` (and `jitterbug_vk` when built), public headers, CMake package (with component `vulkan`), `.pc` files and licences |
| `JB_VULKAN` | `AUTO` | `AUTO`, `ON` or `OFF`; builds the optional `jitterbug_vk` library (`include/jitterbug_vk.h`, `src/vk/`, opening the Vulkan loader at run time for Vulkan 1.2 with `shaderInt64` and `timelineSemaphore` on a compute queue; requires Vulkan headers and `glslang` to compile its shaders) and, with `JB_LAVAPIPE_ICD` or `JB_VK_TEST_DEVICE`, its tests. Under Emscripten, `AUTO` or `ON` builds `jitterbug_vk` as a stub (`src/vk/stub.c`, requiring no Vulkan headers or `glslang`) whose `jb_vulkan` always fails with `JB_ERROR_UNSUPPORTED` |
| `JB_VULKAN_LOADER_DEFAULT` | empty | Fallback Vulkan loader path opened by `jitterbug_vk` when the platform's loader search finds none (on macOS, tried after `@rpath`, `/usr/local/lib` and `/opt/homebrew/lib`, and before falling back to `libMoltenVK.dylib`; overridden at run time by `JB_VULKAN_LOADER`; set by the Nix flake packages) |
| `JB_LAVAPIPE_ICD` | `$ENV{JB_LAVAPIPE_ICD}` | Path to Mesa's lavapipe ICD (`lvp_icd.*.json`) for running the Vulkan tests without a GPU (set in `nix develop` on Linux) |
| `JB_VK_LAYER_PATH` | `$ENV{JB_VK_LAYER_PATH}` | Directory of `VkLayer_khronos_validation.json` for Khronos' validation layer in the Vulkan tests (set in `nix develop`; required when `JB_VULKAN=ON` and `JB_LAVAPIPE_ICD` is set, searched otherwise) |
| `JB_VK_TEST_DEVICE` | `$ENV{JB_VK_TEST_DEVICE}` | Run the Vulkan tests on the device whose name contains this (or at this index) instead of lavapipe (set to `Apple` in `nix develop` on macOS; [docs/testing.md](docs/testing.md#running-the-vulkan-tests-on-a-gpu)) |
| `JB_VK_TEST_ICD` | `$ENV{JB_VK_TEST_ICD}` | With `JB_VK_TEST_DEVICE`, restricts the driver manifest the Vulkan tests load when a Vulkan loader is used (`VK_DRIVER_FILES` / `VK_ICD_FILENAMES`; default: the loader's own drivers; set to the flake's MoltenVK manifest in `nix develop` on macOS) |
| `JB_VK_TEST_MOLTENVK` | empty | macOS only: path to `libMoltenVK.dylib` for the Vulkan tests (`api_backend_moltenvk`, `api_backend_moltenvk_alone`, and `DYLD_LIBRARY_PATH` setup in MoltenVK-alone mode when CMake finds no loader; default: `library_path` from an existing `JB_VK_TEST_ICD` manifest when it ends in `libMoltenVK.dylib`, else found via `DYLD_LIBRARY_PATH` / standard library paths) |
| `JB_VK_TEST_VALIDATION` | `AUTO` | `AUTO`, `ON` or `OFF`: the Vulkan tests with Khronos' validation layer where found (required on lavapipe with `JB_VULKAN=ON`), always (fatal on macOS MoltenVK-alone mode with no loader), or never |
| `JB_VK_TEST_SUITE` | `FULL` | `FULL`, `HOST` or `SHARED`: Vulkan test suite scope when a test device is configured (`FULL` runs every Vulkan test, as in `clang`; `HOST` tests host C code paths with `vk_backend_1..4`, `vk_entry`, `api_backend_*`, `parity_seed_vk`, `parity_depth_3x_vk` and example/bench Vulkan checks, as in `gcc` and `sanitize`; `SHARED` runs only the Vulkan tests that link `libjitterbug_vk`, as in `shared`) |
| `JB_VK_TEST_PROGRAMS` | `OFF` | Build the Vulkan test programs (`test_vk_backend`, `test_vk_wide`, forced-Vulkan API/example test programs including `first-light-headless-vk` and `demo-headless-vk`) without `JB_LAVAPIPE_ICD` or `JB_VK_TEST_DEVICE`, to run on another machine's drivers, without registering them as tests (the Windows package, `nix build .#windows-vk-tests`) |
| `JB_DETERMINISM_SHORT` | `OFF` | Run `determinism_threads` at 1 and 4 threads (`--short`) and fewer repeats of the examples' runs; every flake check but `clang` and `wasm-threads` does ([docs/testing.md](docs/testing.md#flake-checks-flakenix)) |
| `JB_DEMO_GEOM_TESTS` | `ON` | Register `examples/demo`'s CPU geometry gap, fade and pier checks (only `clang` and `wasm` run them; `demo_inflight` checks every frame's hash in each build) |
| `JB_CONFORMANCE_FETCHED` | empty | Path to `nix build .#conformance-lists`, adding the three fetched-only conformance tests |
| `JB_LIBFUZZER` | `OFF` | Build and run the file loaders' libFuzzer target (Clang only) |
| `JB_REQUIRE_PTY` | `OFF` | Fail rather than skip the pseudo-terminal probe tests when no PTY is available |

For a WebAssembly build with Emscripten (`JB_WASM_THREADS` is `OFF` by default — pass `-DJB_WASM_THREADS=ON` for threads with `-pthread` and Web Workers, needing a cross-origin isolated page in browsers; `JB_WASM_SIMD` is `ON` by default, enabling `-msimd128` for Chrome 91+, Firefox 89+ and Safari 16.4+, or Chrome/Edge 92+ with threads; pass `-DJB_WASM_SIMD=OFF` for a scalar build without SIMD; `-DJB_VULKAN=ON`, as the flake does, builds the `jitterbug_vk` stub and runs `api_backend_stub` under Node; pass `-DJB_VULKAN=OFF` to omit the stub):

```sh
nix develop -c emcmake cmake -S . -B build-web -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DJB_TESTS=ON -DJB_EXAMPLES=ON -DJB_TOOLS=ON -DJB_VULKAN=ON
nix develop -c cmake --build build-web
nix develop -c ctest --test-dir build-web --output-on-failure
```

## Checks and CI

After an edit, one build and its tests without Vulkan take about a minute ([docs/testing.md](docs/testing.md#running-the-test-suite)). Before opening a pull request, run the parallel `quick-check` flake subset:

```sh
nix build -L --no-link .#quick-check -j 9 --cores 8
```

`quick-check` references a curated subset of the flake checks' own derivations (`clang` with `-Werror` and the full CTest suite, including Vulkan on lavapipe on Linux; `gcc` with `-Werror`, the full CPU suite and `JB_VK_TEST_SUITE=HOST` on Linux; `wasm`, `wasm-nosimd` and `wasm-threads`; `fuzz-diff` and `conformance-record` on Linux; `gte-cases`; `jb-view` with `show`'s window on Xvfb and lavapipe on Linux, or without GPU/window server on macOS; and on x86-64 Linux build machines `windows` under Wine — 10 members on `x86_64-linux`, 9 on `aarch64-linux`, 7 on `aarch64-darwin`), so cached results are shared with `nix flake check` in both directions: a second run, or a full check afterwards, does not rebuild them. `-j 9` limits concurrent build jobs to nine (raise to `-j 10` to allow all ten x86-64 members to build concurrently) and `--cores 8` sets each build's `NIX_BUILD_CORES` (compile and test parallelism); lower both on machines with fewer cores or less memory. Measured on an x86-64 machine with 8 cores and 16 threads (Ryzen 7 7700X) after a source change (with the pre-warmed Emscripten cache already in `/nix/store`), before `jb-view` joined, `quick-check` took about 9–10 minutes (against ~24 minutes for the previous 21 checks — now 27 on `x86_64-linux`, 19 on `aarch64-linux`, 14 GPU-less checks on `aarch64-darwin` — of `nix flake check -L`, and is a no-op once built).

`quick-check` leaves out `sanitize` (ASan/UBSan). Add it when a change touches memory handling or integer arithmetic (replace `x86_64-linux` with `aarch64-linux` or `aarch64-darwin` on arm64):

```sh
nix build -L --no-link .#quick-check .#checks.x86_64-linux.sanitize -j 10 --cores 6
```

Before a release or tag, and whenever a change touches anything `quick-check` leaves out — the public headers, packaging or install rules, exported symbols, the browser pages, the whole Afterglow reel (`afterglow-reel`), arm64- or x86-64-v3-specific code, `examples/raylib-settings`, or `tools/probe` — run the full local check (and on Apple silicon, the opt-in GPU checks too):

```sh
nix flake check -L
nix build -L --no-link .#gpu-checks   # Apple silicon macOS: Vulkan tests and raylib-settings on Metal via MoltenVK
```

This builds and tests the library across Clang, GCC, ASan+UBSan (with the libFuzzer run and install refusal; LLVM 22 on macOS), a shared library (checking exported symbols), `-O0`, WebAssembly under Node single-threaded with and without SIMD and with threads (`wasm`, `wasm-nosimd`, `wasm-threads`, all with the `jitterbug_vk` stub), `examples/raylib-settings` (`raylib-settings`), `tools/jb-view` with `show`'s window (`jb-view`), the GTE cases (`gte-cases`), the full Afterglow reel (`afterglow-reel`), and the source release tarball and installed packages (`find_package`, `pkg-config` and `add_subdirectory`). On Linux it also runs `browser-first-light`, `browser-demo` and `browser-afterglow` in headless Chromium, `conformance-record` and `fuzz-diff`, and (on `x86_64-linux`) `x86-64-v3`, `arm64`, `arm64-clang`, `windows` and `windows-dll` (MinGW-w64 under Wine) and `probe` (MIPS I). See [docs/testing.md](docs/testing.md) and [docs/determinism.md](docs/determinism.md) for details.

Hosted CI runs a GitHub Actions workflow on pushes to `main`, on pull requests and by manual dispatch that builds and tests a small subset of the flake's checks: on `ubuntu-24.04` the Linux Clang, WebAssembly and ABI checks (`clang`, `wasm`, `wasm-threads`, `abi`, `old-binary`), on `ubuntu-24.04-arm` the GCC check on arm64 hardware (`.#checks.aarch64-linux.gcc`), and on `macos-15` (Apple silicon) the GPU-less macOS Clang and shared checks (`.#checks.aarch64-darwin.clang` and `.#checks.aarch64-darwin.shared`). On pushes to `main` it also publishes the site (`packages.pages`) to GitHub Pages: Afterglow (`packages.afterglow-web`, with both modules, its renderer worker, `coi-serviceworker.js` and `afterglow-offline.html`) at [https://jardarton.github.io/jitterbug/](https://jardarton.github.io/jitterbug/), and the archipelago demo (`packages.demo-web`) at [https://jardarton.github.io/jitterbug/archipelago/](https://jardarton.github.io/jitterbug/archipelago/). Local verification uses `quick-check` for everyday work and the full `nix flake check -L` (plus `.#gpu-checks` on Apple silicon) before releases and for changes touching anything `quick-check` leaves out.

## Project rules

Every change must keep these rules:

1. **Generic only.** No code, assets, names or data from any specific commercial game. Demo scenes and test assets are original.
2. **Clean-room hardware implementation.** Code is written from public hardware documentation ([psx-spx](https://psx-spx.consoledev.net/graphicsprocessingunitgpu/)). Never copy code from emulators under copyleft or non-commercial licences (the Mednafen/Beetle core, PCSX-Redux, DuckStation, SwanStation). Their output may be used as a test reference.
3. **Vendored code.** Third-party code lives under `third_party/<name>/` with its own `LICENSE` file, and that directory's `README.md` records its origin, version, licence and any local changes.
4. **Public API.** The public API is [include/jitterbug.h](include/jitterbug.h) (and [include/jitterbug_vk.h](include/jitterbug_vk.h) for `jb_vulkan`): strict C99 (and valid C++11+), prefix `jb_`, opaque context, no global writable state.
5. **Software backend as reference.** The software backend is the reference renderer. Changes to it must keep the conformance and golden-image tests identical, unless the change is a deliberate fix — in which case the tests and goldens are updated in the same commit with their evidence, and an entry is added to [tests/seed/CHANGES.md](tests/seed/CHANGES.md) whenever the seed traces change.
6. **Integer-only exact path and order of authority.** The exact 1x path uses integer arithmetic only. Never enable `-ffast-math` (the build rejects it). Real-hardware dumps outrank psx-spx, and psx-spx outranks any emulator (see [docs/conformance.md](docs/conformance.md)).
7. **Pinned shell and flake checks.** Build inside `nix develop -c ...`, run `nix build -L --no-link .#quick-check -j 9 --cores 8` for everyday work (adding `sanitize` with `-j 10 --cores 6` when touching memory handling or integer arithmetic), and run the full `nix flake check -L` before a release or tag and when changing anything `quick-check` leaves out.

Documentation uses British English (colour, rasterise, licence as a noun). The library is licensed under the Zlib licence ([LICENSE](LICENSE)); code under `third_party/` keeps its own notices.

## Changing the API

[docs/stability.md](docs/stability.md) states the compatibility promise that takes effect with 1.0.0. Before 1.0, any minor release may still break the API or ABI, and every break is recorded in [CHANGELOG.md](CHANGELOG.md); from 1.0 onwards, changes in 1.x must keep both compatible.

### What may never change in 1.x

- Existing function names, signatures, callback typedefs and the `JB_CALL` calling convention.
- Existing public struct layouts: size, alignment, field order, types, offsets and tail padding. Never add a field to an existing struct, not even in tail padding; new features come as new functions and new structs (or setters).
- Existing constant values and helper-macro results, but for the version numbers. Limits (`JB_LIMIT_*`) may rise, never fall.
- `jb_result` and its five values (`JB_STATS_RESULTS == 5`). Map new failure causes to an existing code and put the detail in `jb_error_string`.
- Existing CMake package and target names, `pkg-config` names, and `JB_VULKAN_DEVICE` / `JB_VULKAN_LOADER`.
- `tests/abi/jitterbug_vk.imports` (`jb_backend` and `jb_version`): `jitterbug_vk` must not import any other core symbol, so it can always refuse a mismatched core at its handshake.
- Nothing is removed before 2.0. Never edit an existing row of `tests/abi/tables.h` or delete a name from `tests/abi/*.symbols` to silence a failing test — undo the breaking change instead. The one exception is the row of a `JB_LIMIT_*` that is raised on purpose.
- The files in `tests/files/v1/`: every 1.x must read them.

### Adding a function, struct or constant

1. Declare it in [include/jitterbug.h](include/jitterbug.h) or [include/jitterbug_vk.h](include/jitterbug_vk.h) using the `jb_` / `JB_` prefix, valid as strict C99 and C++11, with no global writable state. Write a struct as `typedef struct jb_name {`, and end a callback type's name in `_fn`: `tests/abi/tables.py` refuses anything else.
2. Put `JB_CALL` on every new function declaration (with `JB_API` or `JB_VK_API`), every definition (including `src/vk/stub.c` for a `jitterbug_vk` function), and every new callback typedef and matching internal typedef.
3. Add each new function's name, in sorted order, to `tests/abi/jitterbug.symbols` or `tests/abi/jitterbug_vk.symbols`.
4. Regenerate `tests/abi/tables.h` with an unwrapped Clang and inspect the diff to confirm that only new rows were added (`checks.abi` fails while any is missing). A macro with parameters is not in the tables: add `ABI_MACRO` rows for it to `tests/abi_layout.c`.

   ```sh
   clang=$(nix build --no-link --print-out-paths --inputs-from . nixpkgs#clang.cc | head -n 1)
   tests/abi/tables.py "$clang/bin/clang"
   ```

   Pass `--check` to verify `tests/abi/tables.h` without writing to it.
5. Document the addition in the header, [docs/api.md](docs/api.md) and [CHANGELOG.md](CHANGELOG.md) under `## Unreleased`.

### Deprecating

Mark a superseded function or constant deprecated in its header comment and in [CHANGELOG.md](CHANGELOG.md), naming the replacement. Keep it working and exported for the rest of 1.x; only 2.0 may remove it.

### Pixel changes

Within a release, all backends, thread counts and supported platforms must draw the same pixels. Any deliberate change to pixels, VRAM texture placement, deterministic maths results or decoded PNG pixels requires a **minor** release (`1.N.0`), evidence (see [Re-blessing golden files](#re-blessing-golden-files)) and a [CHANGELOG.md](CHANGELOG.md) entry. A **patch** release (`1.N.P`) may change pixels only to fix a platform or driver that disagreed with the reference. If a deliberate pixel change alters hashes in `tests/abi/consumer.c`, add the new hash as a second line of the same name in `tests/abi/consumer_hashes.h` and keep the baseline's line.

### Checks to run

After any change to the public headers, symbols or packaging, verify the tables and run the ABI and packaging checks (on `x86_64-linux`; on `aarch64-darwin`, run `.#checks.aarch64-darwin.shared`, `.#checks.aarch64-darwin.package` and `.#checks.aarch64-darwin.package-nix`):

```sh
clang=$(nix build --no-link --print-out-paths --inputs-from . nixpkgs#clang.cc | head -n 1)
tests/abi/tables.py "$clang/bin/clang" --check
nix build -L --no-link .#checks.x86_64-linux.abi .#checks.x86_64-linux.old-binary \
  .#checks.x86_64-linux.shared .#checks.x86_64-linux.windows-dll \
  .#checks.x86_64-linux.package .#checks.x86_64-linux.package-nix
```

In a local CMake build (`build/`), you can also run the fast in-tree ABI tests directly:

```sh
nix develop -c ctest --test-dir build -R '^(version|header_cxx|abi_layout|exports)' --output-on-failure
```

Before a release or tag, run the full `nix flake check -L` (and `.#gpu-checks` on Apple silicon). See [docs/testing.md](docs/testing.md#the-abis-tables-and-symbol-lists) and [docs/testing.md](docs/testing.md#abi-checks).

## Repository layout

```
include/jitterbug.h     public C99/C++ API (the API reference)
include/jitterbug_vk.h  public C99/C++ header for the optional Vulkan backend (jb_vulkan, device enumeration/selection)
src/core/               context, GP0 state and command decode, backend interface, VRAM layout and placer
src/raster/             shared per-primitive set-up records, wide-integer, perspective and depth helpers, queue policy
src/soft/               software backend: 1x and scaled VRAMs, rasterisers (scalar, and vector rows in vspan.c), transfers, worker pool, scanout
src/vk/                 Vulkan compute backend (jitterbug_vk): entry.c, devices.c, stub.c (WebAssembly), dynlib.c, loader, device, 1x and scaled (2x–8x) VRAMs, transfers, drawing (draw.c, scaled.c, shaders/), bounded submissions, checkpoints, scanout
src/geom/               GTE, deterministic float maths, 3D pipeline, screen-space splitter, scene state
src/api/                jb_* entry points, 2D/3D friendly layer, bitmap font, .jbt/.jbm loaders
cmake/                  installed CMake config, pkg-config templates (jitterbug.pc, jitterbug_vk.pc), and shared raylib/raygui detection (raylib.cmake, raygui.c)
tools/                  jb-tex, jb-mesh, jb-view, jb-bench, plus test/conformance/fuzzing/probe tools and tools/windows/ (Windows package script and run.ps1)
examples/               afterglow (headless and WebAssembly player), demo and first-light (SDL3, headless, and WebAssembly pages), header-images, sort-debug (headless) and raylib-settings (raylib 6 + raygui)
tests/                  unit tests, seed traces, conformance fixtures, GTE cases, file/package tests
third_party/            vendored code and console test data (cgltf, stb, ps1-tests, coi-serviceworker)
docs/                   guides, design, conformance, determinism, performance, testing, probe
flake.nix               pinned toolchains, packages and full check suite
CMakeLists.txt          top-level CMake build and install rules
```

## Re-blessing golden files

Never re-bless golden images or stored hashes to silence a compiler, optimisation level, thread count or refactoring failure. Re-blessing is permitted only for a deliberate fix that is meant to change pixels, backed by evidence (a console dump, or psx-spx where none exists).

As a narrow exception, a deliberate change to a non-console option that has no hardware reference (such as perspective-correct texturing) may re-bless without console evidence, provided the evidence shows the change is confined and correct:

- an exact reference checking the new computation;
- a swap test showing the old implementation behind the new code reproduces every previous stored hash;
- every changed hash coming from an observation that includes the option's output;
- every run without the option remaining byte-identical; and
- a [tests/seed/CHANGES.md](tests/seed/CHANGES.md) entry recording the measured sizes.

Keep the console-evidence rule in all other cases.

Before re-blessing the seed goldens in `tests/seed/`:

1. Measure the pixel-level change between the build before the fix and the build after it with `tools/seed-record/measure.sh` across all affected scales (its default is the recorded 1x/2x scales and 3x; pass e.g. `"1 3 4 8"` to cover 4x and 8x as well), and verify every changed pixel falls within what the fix is allowed to change.
2. Record the evidence and per-scene accounting in [tests/seed/CHANGES.md](tests/seed/CHANGES.md).
3. Run `tools/seed-record/rebless.sh <build-dir>` to rewrite and verify a copy of the traces, PNGs and scaled references, then install it into `tests/seed/` by moving the old directory aside and renaming the staged copy into place (rolling back if the second rename fails, or reporting the backup path if rollback fails too).
4. Update any other affected stored hashes (determinism, example scenes, benchmark checks) and commit the code, updated goldens and `CHANGES.md` entry together.

See [docs/testing.md](docs/testing.md) for the exact commands for every test fixture and stored hash file.
