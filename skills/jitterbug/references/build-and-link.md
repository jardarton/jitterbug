# Build, Link, Backends, and Assets

Authoritative sources: `CMakeLists.txt`, `cmake/jitterbugConfig.cmake.in`,
`cmake/*.pc.in`, `include/jitterbug_vk.h`, `flake.nix`, `tools/jb-tex`,
`tools/jb-mesh`.

Building jitterbug requires CMake >= 3.24 and a C11 compiler. Consumers only
need a C99 or C++11 compiler.

## 0. Build and Install from Source

```sh
cmake -S . -B build -G Ninja -DJB_TOOLS=ON -DJB_TESTS=OFF \
  -DCMAKE_INSTALL_PREFIX=<prefix>
cmake --build build
cmake --install build
```

- **Install directory (`lib/` vs `lib64/`):** on some Linux systems CMake
  installs libraries, CMake configs, and `.pc` files into `<prefix>/lib64/`
  rather than `<prefix>/lib/`. Passing `-DCMAKE_PREFIX_PATH=<prefix>` to a
  consumer's CMake configure finds `jitterbug` automatically in either
  location (for `pkg-config`, point `PKG_CONFIG_PATH` at the directory that
  holds `jitterbug.pc`).
- **macOS (Apple silicon, `aarch64-darwin`):** supported natively with Apple
  Clang (Xcode) and CMake 3.24+ (omit `-G Ninja` if Ninja is not installed;
  without Vulkan headers and `glslang`, configure builds the software renderer
  alone), or inside `nix develop` (which includes Ninja, MoltenVK and the
  Vulkan test environment). Intel Macs (`x86_64-darwin`) are not built or
  tested.
- **Hosts without a C toolchain (Nix dev shell):** run the configure, build,
  and install commands inside the repo's dev shell (`nix develop -c …`), and
  use the same shell to build a consumer app outside the repo (e.g.
  `nix develop /path/to/jitterbug -c cmake …`).
- **Harmless linker messages in `nix develop`:** `ld` lines like
  `skipping incompatible …mipsel…libatomic.so` (or `…mipsel…libgcc_s.so.1`)
  come from the cross-toolchain paths bundled in the dev shell and are
  harmless.

## 1. CMake Integration

### `find_package` (1.0)

Uses `SameMajorVersion` compatibility (soversion `1`): any 1.x install
satisfies `find_package(jitterbug 1.0)`, while a request for `0.100` or `2.0`
fails.

```cmake
cmake_minimum_required(VERSION 3.24)
project(my_app LANGUAGES C)

find_package(jitterbug 1.0 REQUIRED)
add_executable(my_app main.c)
target_link_libraries(my_app PRIVATE jitterbug::jitterbug)
set_target_properties(my_app PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
```

With the optional Vulkan backend (`jitterbug::vulkan` brings
`jitterbug::jitterbug` with it):

```cmake
# Required Vulkan backend component:
find_package(jitterbug 1.0 REQUIRED COMPONENTS vulkan)
target_link_libraries(my_app PRIVATE jitterbug::vulkan)

# Or optional:
find_package(jitterbug 1.0 REQUIRED OPTIONAL_COMPONENTS vulkan)
if(TARGET jitterbug::vulkan)
  target_link_libraries(my_app PRIVATE jitterbug::vulkan)
  target_compile_definitions(my_app PRIVATE HAVE_JITTERBUG_VK=1)
else()
  target_link_libraries(my_app PRIVATE jitterbug::jitterbug)
endif()
```

Pass `-DCMAKE_PREFIX_PATH=<prefix>` for a custom install prefix.

### `FetchContent` and `add_subdirectory`

When included as a subproject, `JB_TESTS`, `JB_TOOLS`, `JB_EXAMPLES`, and
`JB_INSTALL` default to `OFF`. Both `jitterbug::jitterbug` and (when built)
`jitterbug::vulkan` are defined as aliases.

```cmake
include(FetchContent)
FetchContent_Declare(jitterbug
  GIT_REPOSITORY https://github.com/jardarton/jitterbug.git
  GIT_TAG v1.0.0
)
FetchContent_MakeAvailable(jitterbug)
target_link_libraries(my_app PRIVATE jitterbug::jitterbug)
```

Offline, use a local checkout with `add_subdirectory`:

```cmake
add_subdirectory(third_party/jitterbug)
target_link_libraries(my_app PRIVATE jitterbug::jitterbug)
```

### Key CMake Options When Building Jitterbug

| Option | Default | Effect |
|---|---|---|
| `BUILD_SHARED_LIBS` | `OFF` | Build shared libs (`libjitterbug.so.1`, `libjitterbug_vk.so.1` on Linux; install IDs `@rpath/libjitterbug.1.dylib` and `@rpath/libjitterbug_vk.1.dylib`, compatibility and current version `1.0.0`, beside unversioned `.dylib` link names on macOS; `jitterbug-1.dll` and `jitterbug_vk-1.dll` on Windows) instead of static archives. |
| `JB_VULKAN` | `AUTO` | `AUTO`, `ON`, or `OFF`. Needs Vulkan headers + `glslangValidator`/`glslang` at build time (stub under Emscripten). |
| `JB_THREADS` | `ON` | Worker threads for software rasterisation, large mesh draws and eligible `jb_frame` widening runs on both backends (`OFF` drops pthread dependency; forced by `JB_WASM_THREADS` under Emscripten). |
| `JB_TOOLS` | `OFF` | Build/install `jb-tex`, `jb-mesh`, `jb-view`, `jb-bench`. |
| `JB_VIEW_WINDOW` | `AUTO` | `AUTO`, `ON`, or `OFF`. Build `jb-view show`'s interactive window when raylib 6 and raygui 5.0+ are found (`ON` is a fatal configure error if missing or under Emscripten; `AUTO` and `OFF` build headless under Emscripten). |
| `JB_EXAMPLES` | `OFF` | Build `first-light`, `demo`, `afterglow`, `header-images`, `sort-debug`, and (on native builds with raylib 6, raygui 5.0+ and `jitterbug_vk`) `raylib-settings`. |
| `JB_TESTS` | `ON` top-level / `OFF` subproject | Build CTest suite (also builds `jb-tex`, `jb-mesh`, `jb-view`). |
| `JB_INSTALL` | `ON` top-level / `OFF` subproject | Install libs, headers, CMake config, `.pc` files, licences, and tools. |
| `JB_SANITIZE` | `OFF` | ASan + UBSan + `float-cast-overflow` for tests; **refuses `cmake --install`**. |
| `JB_VULKAN_LOADER_DEFAULT` | `""` | Fallback Vulkan loader path if platform names fail (used by Nix packages). |

## 2. `pkg-config`

Point `PKG_CONFIG_PATH` at the directory that holds `jitterbug.pc`; with
`GNUInstallDirs` that is `<prefix>/lib/pkgconfig` on some systems and
`<prefix>/lib64/pkgconfig` on others, so look before exporting it.

```sh
export PKG_CONFIG_PATH="$(dirname "$(find <prefix> -name jitterbug.pc)")"

# Default install (BUILD_SHARED_LIBS=OFF: static archives only).
# --static adds Libs.private (-lm, and a thread library where libc lacks one):
cc -std=c99 main.c $(pkg-config --cflags --libs --static jitterbug) -o my_app

# Shared install (BUILD_SHARED_LIBS=ON):
cc -std=c99 main.c $(pkg-config --cflags --libs jitterbug) \
  -Wl,-rpath,"$(pkg-config --variable=libdir jitterbug)" -o my_app

# Vulkan backend (jitterbug_vk.pc requires jitterbug of the same version;
# --static adds -ldl):
cc -std=c99 main.c $(pkg-config --cflags --libs --static jitterbug_vk) -o my_app
```

`--static` only adds private dependencies; it does not make the linker
choose `libjitterbug.a` when `libjitterbug.so` sits in the same directory
(the linker prefers the shared library). To link statically from such a
prefix, pass the archive path or `-Wl,-Bstatic -ljitterbug -Wl,-Bdynamic`.

## 3. Optional Vulkan Backend (`jitterbug_vk`)

Include `<jitterbug_vk.h>` (which includes `<jitterbug.h>`) and link
`jitterbug::vulkan` (`jitterbug_vk`). `jitterbug_vk` does **not** link
`libvulkan` — it opens the platform loader dynamically at `jb_create`, so a
binary still starts on systems without Vulkan. Runtime requires Vulkan 1.2,
`shaderInt64`, `timelineSemaphore`, and a compute queue. `jitterbug_vk` and
`libjitterbug` must come from the same release.

```c
#include <jitterbug.h>
#include <jitterbug_vk.h>
#include <stdio.h>

static void log_line(void *user, const char *message)
{
    (void)user;
    fprintf(stderr, "%s\n", message);
}

static jb_context *create_with_vulkan_fallback(void)
{
    jb_config cfg = {0};
    jb_result r = JB_OK;

    cfg.scale = 2;
    cfg.backend = jb_vulkan;
    cfg.backend_fallback = 1; /* software on JB_ERROR_UNSUPPORTED */
    cfg.log = log_line;       /* the reason for a fallback goes here */
    jb_context *jb = jb_create(&cfg, &r);
    if (!jb) {
        fprintf(stderr, "jb_create: %s\n", jb_result_string(r));
        return NULL;
    }
    printf("backend: %s (id=%d)\n", jb_backend_name(jb), jb_backend(jb));
    if (jb_backend(jb) == JB_BACKEND_VULKAN) {
        jb_vulkan_device dev;
        if (jb_vulkan_context_device(jb, &dev) == JB_OK)
            printf("GPU: %s (max %dx)\n", dev.name, dev.max_scale);
    }
    return jb;
}
```

- **Fallback rule:** `backend_fallback = 1` falls back to software on
  `JB_ERROR_UNSUPPORTED` (missing loader, unsuitable/missing device, or
  Emscripten stub); `JB_ERROR_OUT_OF_MEMORY` still fails. The reason goes to
  `jb_config.log`, so with no log callback a fallback is silent: check
  `jb_backend(jb)`.
- **Device selection:** default picks the first usable GPU ranked discrete ->
  integrated -> virtual -> CPU -> other (`JB_VULKAN_TYPE_*`). Enumerate with
  `jb_vulkan_devices(gpus, cap, &r)` (call in settings UI, not per frame). Set
  `jb_config.backend_device` (wins over `JB_VULKAN_DEVICE`) to a 32-hex-digit
  `id`, decimal loader `index`, or case-sensitive `name` substring.
- **Pipeline cache.** Query the byte count with `jb_vulkan_pipeline_cache(jb,
  NULL, &size)`, then pass a buffer and its capacity to retrieve the data.
  On the next launch, set `pipeline_cache` and `pipeline_cache_size` in a
  zero-initialised `jb_vulkan_options` and pass it to `jb_create_ex`. Only
  reuse bytes obtained from `jb_vulkan_pipeline_cache`.
- **Device loss:** once the device fails, `jb_check` and a valid `jb_end_frame`
  return `JB_ERROR_DEVICE_LOST` whenever nothing else is latched (an earlier
  sticky error comes out first, so call `jb_check` until it returns `JB_OK` or
  `JB_ERROR_DEVICE_LOST`). `jb_stats.device_lost` only says whether the last
  ended frame was lost. Destroy the context and recreate (on Vulkan or with
  `cfg.backend = NULL` for software).
- **Environment variables (read at `jb_create`):** `JB_VULKAN_DEVICE`,
  `JB_VULKAN_VALIDATION=1` (Khronos validation + sync validation, to the log
  or, without one, `stderr`; fails if layer absent), `JB_VULKAN_LOADER`
  (authoritative override loader filename/path, no further loader search, though `backend_fallback = 1` still
  falls back to software on `JB_ERROR_UNSUPPORTED`). Without `JB_VULKAN_LOADER`,
  automatic search skips libraries lacking `vkGetInstanceProcAddr` and stops at
  the first accepted library even if later Vulkan initialisation fails; on macOS
  it checks `@rpath/` (e.g. app `Contents/Frameworks`; `DYLD_LIBRARY_PATH` is a
  separate dyld override checked first), `/usr/local/lib/` (LunarG SDK) and
  `/opt/homebrew/lib/` (Homebrew) directory by directory (never the current
  directory for these built-in candidates), then `JB_VULKAN_LOADER_DEFAULT`,
  then `libMoltenVK.dylib` directly in those same three directories (no
  layers/validation).

## 4. Emscripten (WebAssembly)

```sh
emcmake cmake -S . -B build-wasm -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DJB_TESTS=OFF -DJB_VULKAN=ON
cmake --build build-wasm
```

- `JB_WASM_THREADS` defaults to `OFF` (forcing `JB_THREADS=OFF`) so pages run
  without cross-origin isolation. `-DJB_WASM_THREADS=ON` compiles/links with
  `-pthread` (propagated by the target and `.pc`), requiring COOP/COEP headers
  (`SharedArrayBuffer`). When drawing on the browser page thread, pre-allocate
  the Web Worker pool (`-sPTHREAD_POOL_SIZE`), because a browser cannot start
  new workers while the page thread blocks waiting for them; Node can spawn
  workers on demand.
- `JB_WASM_SIMD` defaults to `ON` (`-msimd128`); pass `-DJB_WASM_SIMD=OFF` for
  a scalar build with identical pixels.
- With `JB_VULKAN=AUTO` or `ON`, `jitterbug_vk` builds as a stub with the same
  header, `jitterbug::vulkan` target, and `vulkan` component whose `jb_vulkan`
  always returns `JB_ERROR_UNSUPPORTED` — so one codebase links
  `jitterbug::vulkan` everywhere and relies on `backend_fallback = 1`.
- For `find_package(jitterbug 1.0)` under Emscripten, pass **both**
  `-DCMAKE_PREFIX_PATH=<prefix>` and `-DCMAKE_FIND_ROOT_PATH=<prefix>`.
- File I/O (`jb_frame_save_png`, `jb_*_load`) uses C `fopen`: mount a
  filesystem (`NODERAWFS` under Node, or `MEMFS`/`IDBFS` in browsers).

## 5. Nix Dev Shell and Flake

- **Dev shell:** `nix develop` provides CMake, Ninja, clang, pkg-config, SDL3,
  raylib, raygui, Emscripten, Node, Vulkan headers/loader/glslang/validation
  layers. On Linux it exports `JB_LAVAPIPE_ICD` and `JB_VK_LAYER_PATH` for
  CMake's headless Vulkan test setup on Mesa lavapipe; on macOS
  (`aarch64-darwin`) it exports `JB_VK_TEST_DEVICE=Apple`, `JB_VK_TEST_ICD`
  (the flake's MoltenVK manifest) and `JB_VK_LAYER_PATH` (note: `-DJB_SANITIZE=ON`
  under the darwin dev shell's Clang 21 hangs when instrumented binaries start
  on macOS 27 — use Apple Clang outside `nix develop` or
  `.#checks.aarch64-darwin.sanitize`).
- **Standalone Vulkan in the dev shell:** the CMake test variables above do not
  configure the Vulkan loader or `VK_DRIVER_FILES` for a program run by hand,
  and the dev shell's `vulkan-loader` is on no library path (an unconfigured
  run may pick up a host loader/driver install if present, or fail if none is
  found). Configure the loader and driver manifest separately:
  - **Linux:** name `libvulkan.so.1` by absolute path and pin the driver to
    lavapipe (without `VK_DRIVER_FILES` the loader may pick a host GPU):
    ```sh
    nix develop -c sh -c 'JB_VULKAN_LOADER="$(pkg-config --variable=libdir vulkan)/libvulkan.so.1" \
      VK_DRIVER_FILES="$JB_LAVAPIPE_ICD" \
      build/tools/jb-view/jb-view inspect --require-vulkan model.jbm'
    ```
    The report's `backend` line then reads `Vulkan: llvmpipe (...)`.
  - **macOS (`aarch64-darwin`):** the dev shell sets `JB_VK_TEST_ICD` (not
    `VK_DRIVER_FILES`), so pass both the store loader (`libvulkan.1.dylib`) and
    MoltenVK's manifest:
    ```sh
    nix develop -c sh -c 'JB_VULKAN_LOADER="$(pkg-config --variable=libdir vulkan)/libvulkan.1.dylib" \
      VK_DRIVER_FILES="$JB_VK_TEST_ICD" \
      build/tools/jb-view/jb-view inspect --require-vulkan model.jbm'
    ```
  For a local build, configuring
  `-DJB_VULKAN_LOADER_DEFAULT=<absolute loader path>` builds the loader path in
  (leaving only `VK_DRIVER_FILES` to choose the driver manifest); the flake's
  native Vulkan-enabled packages already set `JB_VULKAN_LOADER_DEFAULT`, which
  finds the loader only (not a driver).
- **Quick build with tools in Nix shell:**
  ```sh
  nix develop -c cmake -S . -B build -G Ninja -DJB_TOOLS=ON -DJB_TESTS=OFF
  nix develop -c cmake --build build
  ```
  (The `skipping incompatible …mipsel…libatomic` / `libgcc_s` linker lines
  printed in the dev shell are harmless.)
- **Flake packages:** `nix build` (`packages.default`) installs static
  `libjitterbug.a`, `libjitterbug_vk.a`, headers, CMake/`pkg-config` files, and
  tools (`jb-tex`, `jb-mesh`, `jb-view` without raylib, `jb-bench`), pinning
  `JB_VULKAN_LOADER_DEFAULT` so NixOS/Nix binaries find the Vulkan loader
  without `LD_LIBRARY_PATH` / `DYLD_LIBRARY_PATH` (the loader still needs a
  system driver or `VK_DRIVER_FILES`, e.g. `"$JB_VK_TEST_ICD"` in the macOS dev
  shell). `nix build .#jb-view` builds
  `jb-view` with `show`'s interactive window (`JB_VIEW_WINDOW=ON`). On
  `aarch64-darwin`, `nix build -L --no-link .#gpu-checks` runs the opt-in Metal
  Vulkan checks (`vk-moltenvk`, `raylib-settings-gpu`).

## 6. Converting Assets with `jb-tex` and `jb-mesh`

Build both tools with `-DJB_TOOLS=ON` (binaries in `<build>/tools/jb-tex/jb-tex`
and `<build>/tools/jb-mesh/jb-mesh`, or installed under `<prefix>/bin/`).

### `jb-tex`: PNG -> `.jbt`

```sh
jb-tex [--depth 4|8|15] [--dither] [--repeat] [--frame PNG]... INPUT.png OUTPUT.jbt
```

- Input dimensions: `1..256` each way (`--repeat` requires powers of two in
  `8..256`).
- `--depth 4|8|15`: 4-bit (16 colours), 8-bit (256, default), or 15-bit direct.
- `--dither`: Floyd-Steinberg quantisation dithering.
- `--frame PNG`: additional palette frame(s) sharing the first image's texels
  (4/8-bit only; repeatable; every frame PNG must match the first image's exact
  dimensions; inspect with `jb_texture_parse` and animate via
  `jb_palette_write`).
- Alpha mapping matches `jb_palette_from_rgba`: `0` -> `0x0000` (transparent),
  `1..127` -> bit 15 set (semi-transparent when blended), `128..255` -> opaque
  (opaque black encoded as `0x8000`).

### `jb-mesh`: OBJ / glTF / GLB -> `.jbm`

```sh
jb-mesh [options] INPUT.obj|INPUT.gltf|INPUT.glb OUTPUT.jbm
```

- `--texture MATERIAL=FILE`: map `MATERIAL`'s UVs to `FILE`'s (`.jbt` or `.png`)
  dimensions (and `.jbt` repeat flag). A `.jbm` holds no texels: a `.png`
  given here supplies only its size. Convert it with `jb-tex` (same size,
  `--repeat` if the UVs should tile) and bind the `.jbt` at run time. Each
  distinct `FILE` is a numbered slot from `0` in command-line order (`jb-mesh`
  prints them): pass `jb_texture` handles in that order to `jb_mesh_load`. A
  texture of the wrong size fails the load (and `jb-view` exits `1`);
  `jb-view` draws a checker only for a slot given no file.
- `--scale S` (default `1`), or `--fit N`: scale so the largest `|coordinate|`
  becomes `N`. Positions are then rounded, and any outside `int16_t`
  (`-32768..32767`) is an error, not clamped, so keep `N <= 32767` (e.g.
  `--fit 256`).
- `--no-normals` (flat face lighting), `--no-colors` (drop vertex colours).
- `--blend MATERIAL=MODE`: `none`, `half`, `add`, `sub`, or `quarter`.
- `--unlit MATERIAL` / `--lit MATERIAL` (default lit), `--raw MATERIAL` (no
  colour modulation on textured faces), `--double-sided MATERIAL` /
  `--single-sided MATERIAL` (default single-sided). Options apply after what
  the file says: glTF `doubleSided`, `KHR_materials_unlit`, and
  `alphaMode: "BLEND"` (`half`), and OBJ dissolve `d < 1` (`half`), are
  imported first.
- `MATERIAL` is the material name, `default` (faces without a material), `#k`
  (glTF material `k` without a name of its own), or `*` (all materials).
  Options apply in order.
