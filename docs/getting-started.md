# Getting started

This guide covers building and installing jitterbug, linking it into your project, and drawing your first frame.

## Requirements

- **To build the library:** a C11 compiler (gcc or clang on Linux x86-64/arm64, Apple Clang on macOS arm64, MinGW-w64 for the Windows x86-64 cross build, or Emscripten for WebAssembly) and CMake 3.24 or newer.
- **To call the library:** a C99 or C++11 compiler. The public headers ([include/jitterbug.h](../include/jitterbug.h), and [include/jitterbug_vk.h](../include/jitterbug_vk.h) for the Vulkan backend) are strict C99 and compile cleanly as C++.
- **Optional (Vulkan backend):** Vulkan headers (`vulkan/vulkan.h`) and `glslang` (`glslangValidator` or `glslang`) at build time to compile the embedded SPIR-V shaders. No Vulkan loader is needed to link `jitterbug_vk`; at run time it opens the system's Vulkan loader dynamically and requires a device with Vulkan 1.2, `shaderInt64`, `timelineSemaphore` and a compute queue.
- **Optional (other):** Ninja (faster builds), `pkg-config`, SDL3 (only for the windowed examples), and Nix (provides a pinned development shell with every tool).

## Building and installing

From a source tarball or checkout:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/usr/local -DJB_TESTS=OFF -DJB_TOOLS=ON
cmake --build build
cmake --install build
```

To build and run the test suite from a checkout instead, omit `-DJB_TESTS=OFF` and run `ctest --test-dir build --output-on-failure` (see [docs/testing.md](testing.md) and [CONTRIBUTING.md](../CONTRIBUTING.md)).

Useful CMake options (defined in [CMakeLists.txt](../CMakeLists.txt)):

| Option | Default | Effect |
|---|---|---|
| `BUILD_SHARED_LIBS` | `OFF` | Build `libjitterbug.so` / `libjitterbug.0.100.dylib` (and `libjitterbug_vk.so` / `libjitterbug_vk.0.100.dylib` when Vulkan is enabled) instead of static archives. |
| `JB_VULKAN` | `AUTO` | `AUTO`, `ON` or `OFF`. Builds the optional Vulkan backend (`jitterbug_vk`) when Vulkan headers and `glslang` are found (`ON` requires them; `OFF` disables it). Under Emscripten, `AUTO` and `ON` build `jitterbug_vk` as a stub with the same header, target (`jitterbug::vulkan`) and `vulkan` package component whose `jb_vulkan` always fails with `JB_ERROR_UNSUPPORTED` (needing no Vulkan headers or `glslang`). |
| `JB_VULKAN_LOADER_DEFAULT` | empty | Fallback Vulkan loader path opened by `jitterbug_vk` if the platform's loader search finds none (on macOS, tried after `@rpath`, `/usr/local/lib` and `/opt/homebrew/lib`, and before falling back to `libMoltenVK.dylib`; overridden at run time by `JB_VULKAN_LOADER`). Used by the Nix flake packages. |
| `JB_THREADS` | `ON` (follows `JB_WASM_THREADS` under Emscripten) | Build the worker thread pool (POSIX pthreads / Win32 threads, or Emscripten Web Workers when `JB_WASM_THREADS=ON`). `OFF` removes the thread-library dependency. |
| `JB_WASM_THREADS` | `OFF` (Emscripten only) | Build WebAssembly targets with threads (`-pthread`, Web Workers from a pre-created pool; forces `JB_THREADS=ON` and adds `-pthread` to the installed target and `jitterbug.pc`). Requires a cross-origin isolated page (`SharedArrayBuffer`, COOP/COEP headers) in browsers; ignored elsewhere. |
| `JB_WASM_SIMD` | `ON` (Emscripten only) | Enable fixed-width WebAssembly SIMD (`-msimd128`, requiring Chrome 91+, Firefox 89+ or Safari 16.4+); ignored on native builds. Pass `OFF` for a scalar module targeting older engines with identical pixels. |
| `JB_TOOLS` | `OFF` | Build and install `jb-tex`, `jb-mesh`, `jb-view` and `jb-bench`. |
| `JB_VIEW_WINDOW` | `AUTO` | `AUTO`, `ON` or `OFF`. Build `jb-view show`'s interactive window when raylib 6 and raygui 5.0+ are found (`ON` is a fatal configure error if missing or under Emscripten; `AUTO` and `OFF` build headless under Emscripten). |
| `JB_EXAMPLES` | `OFF` | Build `first-light` and `demo` (headless, plus SDL3 windows if SDL3 is found), `afterglow` (headless, plus web page/module under Emscripten), `header-images`, `sort-debug` (headless), and `raylib-settings` (native builds when raylib 6, raygui 5.0+ and `jitterbug_vk` are found). |
| `JB_TESTS` | `ON` (top-level), `OFF` (subproject) | Build and register the CTest suite. |
| `JB_INSTALL` | `ON` (top-level), `OFF` (subproject) | Install the library (and `jitterbug_vk` when built), headers, CMake config, `.pc` files, licences and (with `JB_TOOLS`) tools. |

For the four install destinations (`CMAKE_INSTALL_LIBDIR`, `CMAKE_INSTALL_INCLUDEDIR`, `CMAKE_INSTALL_BINDIR` and `CMAKE_INSTALL_DATADIR`), relative paths always follow `cmake --install --prefix`, and if every absolute destination passes a lexical inside-prefix check against `CMAKE_INSTALL_PREFIX` (a mix of relative and absolute-inside-prefix destinations is allowed), the absolute ones are rewritten relative to the prefix so the install and its CMake package are relocatable. That rewrite is all-or-nothing across those four destinations: if any absolute destination fails the check, none of the absolute destinations is rewritten. Independently, `jitterbug.pc` derives `prefix` from `${pcfiledir}` and expresses eligible library and header paths relative to `${prefix}` when they pass the same check. The containment check rejects `..` in either path rather than resolving it. (Verified by `tests/package/check.cmake` in the `package` flake check.)

A build configured with `-DJB_SANITIZE=ON` is for running jitterbug's own tests and cannot be installed: with install rules enabled (the root with `JB_INSTALL=ON`, and each tool with `JB_INSTALL=ON` and `JB_TOOLS=ON`), a sanitizer build refuses installation before copying any files, including when installing a tool directory alone, because the sanitizer link flags do not travel with the installed library.

## Using jitterbug in your project

Every integration method below is tested against an installed build by [tests/package/check.cmake](../tests/package/check.cmake) and [tests/package/CMakeLists.txt](../tests/package/CMakeLists.txt).

### CMake `find_package`

```cmake
cmake_minimum_required(VERSION 3.24)
project(my_game LANGUAGES C)

find_package(jitterbug 0.100 REQUIRED)

add_executable(my_game main.c)
target_link_libraries(my_game PRIVATE jitterbug::jitterbug)
set_target_properties(my_game PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
```

To use the optional Vulkan backend as well, request the `vulkan` component and link `jitterbug::vulkan` (which brings `jitterbug::jitterbug` with it):

```cmake
find_package(jitterbug 0.100 REQUIRED COMPONENTS vulkan)

add_executable(my_game main.c)
target_link_libraries(my_game PRIVATE jitterbug::vulkan)
```

Or ask for it optionally so your project builds whether or not the install includes `jitterbug_vk`:

```cmake
find_package(jitterbug 0.100 REQUIRED OPTIONAL_COMPONENTS vulkan)
if(TARGET jitterbug::vulkan)
  target_link_libraries(my_game PRIVATE jitterbug::vulkan)
  target_compile_definitions(my_game PRIVATE MY_HAVE_VULKAN=1)
else()
  target_link_libraries(my_game PRIVATE jitterbug::jitterbug)
endif()
```

If jitterbug was installed to a custom prefix, pass `-DCMAKE_PREFIX_PATH=<prefix>` when configuring your project. Before 1.0 there is no API or ABI promise: CMake package version matching uses `SameMinorVersion` (`0.100.x` matches `0.100` alone) and both shared libraries use soversion `0.100`. See [stability.md](stability.md) for the 1.x compatibility policy and packaging rules. To [upgrade from 0.99.1](../CHANGELOG.md#upgrading-from-0991), change `find_package(jitterbug 0.99)` to `find_package(jitterbug 0.100)`, update both libraries together and rebuild your program. From 0.9, [CHANGELOG.md](../CHANGELOG.md#upgrading-from-094) lists the few other things to check.

### pkg-config

Export `PKG_CONFIG_PATH` pointing at the installed `pkgconfig` directory before running `pkg-config` (`lib/pkgconfig` or `lib64/pkgconfig` depending on `GNUInstallDirs`; an inline assignment on the `cc` command line would not apply to `$(pkg-config ...)`):

```sh
export PKG_CONFIG_PATH="<prefix>/lib/pkgconfig"   # or <prefix>/lib64/pkgconfig
```

For a shared library install (passing `-Wl,-rpath,...` so the binary finds `libjitterbug.so` from a custom prefix outside the dynamic loader's default search path, as `tests/package/check.cmake` does):

```sh
cc -std=c99 main.c $(pkg-config --cflags --libs jitterbug) \
  -Wl,-rpath,"$(pkg-config --variable=libdir jitterbug)" -o my_game
```

For a static library install (adds `-lm` and the thread library from `Libs.private`):

```sh
cc -std=c99 main.c $(pkg-config --cflags --libs --static jitterbug) -o my_game
```

To link the Vulkan backend as well, pass `jitterbug_vk` instead of `jitterbug` (`jitterbug_vk.pc` requires the matching version of `jitterbug` and adds `-ldl` for static links):

```sh
# Shared
cc -std=c99 main.c $(pkg-config --cflags --libs jitterbug_vk) \
  -Wl,-rpath,"$(pkg-config --variable=libdir jitterbug_vk)" -o my_game

# Static
cc -std=c99 main.c $(pkg-config --cflags --libs --static jitterbug_vk) -o my_game
```

### CMake `FetchContent` or `add_subdirectory`

Fetch jitterbug directly from CMake with `FetchContent`:

```cmake
include(FetchContent)
FetchContent_Declare(jitterbug
  GIT_REPOSITORY https://github.com/jardarton/jitterbug.git
  GIT_TAG v0.100.0
)
FetchContent_MakeAvailable(jitterbug)

add_executable(my_game main.c)
target_link_libraries(my_game PRIVATE jitterbug::jitterbug)
```

Or drop the jitterbug source tree into your repository and add it as a subproject:

```cmake
add_subdirectory(third_party/jitterbug)

add_executable(my_game main.c)
target_link_libraries(my_game PRIVATE jitterbug::jitterbug)
```

When built as a subproject, `JB_TESTS`, `JB_TOOLS`, `JB_EXAMPLES` and `JB_INSTALL` all default to `OFF`. If `JB_VULKAN` is `ON` (or `AUTO` and Vulkan headers plus `glslang` are present, or under Emscripten where the stub is built), the `jitterbug::vulkan` alias is also available and you can link it directly in place of `jitterbug::jitterbug`. Pass `-DJB_VULKAN=OFF` to skip building `jitterbug_vk`.

### Nix

jitterbug provides a Nix flake (`flake.nix`) for `x86_64-linux`, `aarch64-linux` and `aarch64-darwin` (Apple silicon macOS; no `x86_64-darwin`):

- `packages.default` builds and installs the static libraries (`libjitterbug.a` and `libjitterbug_vk.a`), headers, CMake package (with component `vulkan`), `jitterbug.pc`, `jitterbug_vk.pc` and tools (`jb-tex`, `jb-mesh`, `jb-view`, `jb-bench`). Add it to a derivation's `buildInputs` and consume it through `find_package(jitterbug 0.100)` (with `COMPONENTS vulkan` if needed) or `pkg-config` (verified by the `package-nix` flake check).
- **Nix Vulkan loader note:** on NixOS and in Nix builds on macOS, the store's `vulkan-loader` (`libvulkan.so.1` or `libvulkan.1.dylib`) is not on a default library path. The flake's native Vulkan-enabled packages (`packages.default`, `jb-view`, `raylib-settings`, etc.) are built with `JB_VULKAN_LOADER_DEFAULT` pointing at their pinned `vulkan-loader` in the Nix store, which `jitterbug_vk` tries automatically if the platform's loader search finds none — so Nix-built programs find the Vulkan loader without `LD_LIBRARY_PATH` / `DYLD_LIBRARY_PATH` or a wrapper (while `JB_VULKAN_LOADER` still overrides it). The loader default locates a loader only, not a driver: the loader still needs an installed Vulkan driver/ICD (system drivers on NixOS, or `VK_DRIVER_FILES` pointing to a driver manifest such as the flake's MoltenVK manifest on macOS).
- `devShells.default` (`nix develop`) provides CMake, Ninja, clang, pkg-config, SDL3, raylib, raygui, Emscripten, Node, and the Vulkan headers, loader, `glslang`, validation layers and `vulkan-tools` (plus `lldb` and the flake's MoltenVK on `aarch64-darwin`).
- `packages.afterglow-web`, `packages.demo-web` and `packages.first-light-web` build the ready-to-serve browser pages, and `packages.pages` the GitHub Pages site (Afterglow at its root, the archipelago demo under `archipelago/`); `packages.raylib-settings` builds the raylib 6 + raygui settings example; `packages.jb-view` builds `jb-view` with `show`'s interactive window (`JB_VIEW_WINDOW=ON`); `packages.bench` builds an optimised `jb-bench`; `packages.source` builds the reproducible source tarball; `packages.windows-vk-tests` (on `x86_64-linux`) cross-compiles the Windows x86-64 Vulkan test package; on `aarch64-darwin`, `packages.moltenvk` builds MoltenVK 1.4.2 against its pinned SPIRV-Cross and `packages.gpu-checks` (`vk-moltenvk`, `raylib-settings-gpu`) runs the opt-in Metal GPU tests.

### WebAssembly (Emscripten)

Configure with `emcmake`:

```sh
emcmake cmake -S . -B build-wasm -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DJB_TESTS=OFF -DJB_VULKAN=ON
cmake --build build-wasm
```

Under Emscripten, `JB_WASM_THREADS` is `OFF` by default (forcing `JB_THREADS=OFF`) so the default output runs in any compatible browser tab without requiring cross-origin isolation headers. Pass `-DJB_WASM_THREADS=ON` to build with WebAssembly threads instead: this forces `JB_THREADS=ON`, compiles and links with `-pthread` (also propagated through the installed `jitterbug::jitterbug` target and `jitterbug.pc`), and runs worker threads (rasterisation, large mesh draws and eligible `jb_frame` widening runs) on a pool of Web Workers created before the module starts (`-sPTHREAD_POOL_SIZE`, with `-sPTHREAD_POOL_SIZE_STRICT=2` so requesting more threads than the pool holds degrades cleanly and logs `"jitterbug: started only N of M"` on the software backend). In browsers, a threaded module requires cross-origin isolation (`Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: require-corp` headers for `SharedArrayBuffer`) and WebAssembly threads — roughly Chrome/Edge 92+, Firefox 89+ and Safari 16.4+ when combined with the default SIMD module (`JB_WASM_SIMD=ON`, which is a separate option) — and memory growth remains enabled (Emscripten's 2 GB default maximum shared memory on pages). `JB_WASM_SIMD` stays `ON` by default in both builds (ignored on native builds), adding `-msimd128` (requiring Chrome 91+, Firefox 89+ or Safari 16.4+ for the default single-threaded SIMD module); pass `-DJB_WASM_SIMD=OFF` for a scalar module targeting older engines with identical pixels. The flake's web pages (`packages.afterglow-web`, `packages.demo-web`, `packages.first-light-web`) ship both SIMD modules (single-threaded and threaded) alongside `coi-serviceworker.js` for static hosts and fall back to single-threaded automatically when isolation or threads are unavailable (see [examples/afterglow/README.md](../examples/afterglow/README.md#browser-webassembly) and [examples/demo/README.md](../examples/demo/README.md#browser-webassembly)). With `JB_VULKAN=ON` (or the default `AUTO`), `jitterbug_vk` builds as a WebAssembly stub (`src/vk/stub.c`) exposing the same header, `jitterbug::vulkan` target and `vulkan` CMake component without Vulkan headers or `glslang`: `jb_vulkan` always fails with `JB_ERROR_UNSUPPORTED` (and `jb_vulkan_devices` / `jb_vulkan_context_device` report no Vulkan), so one program can link `jitterbug::vulkan` everywhere and rely on `jb_config.backend_fallback = 1` to run on the software backend in the browser (pass `-DJB_VULKAN=OFF` to omit the stub). When using `find_package(jitterbug 0.100)` with Emscripten, pass both `-DCMAKE_PREFIX_PATH=<prefix>` and `-DCMAKE_FIND_ROOT_PATH=<prefix>`.

## Using the Vulkan backend

Include `<jitterbug_vk.h>` alongside `<jitterbug.h>` and pass `jb_vulkan` in `jb_config.backend`. Always zero the whole `jb_config` struct (`= {0}` or `memset`) before setting fields.

```c
#include <jitterbug.h>
#include <jitterbug_vk.h>
#include <stdio.h>

/* Forced Vulkan: fails with JB_ERROR_UNSUPPORTED if Vulkan cannot run here. */
jb_result r = JB_OK;
jb_config forced_cfg = {0};
forced_cfg.scale = 2;
forced_cfg.backend = jb_vulkan;
jb_context *forced = jb_create(&forced_cfg, &r);

/* Vulkan with software fallback: uses software when Vulkan is unsupported,
   while still failing on JB_ERROR_OUT_OF_MEMORY. */
jb_config cfg = {0};
cfg.scale = 2;
cfg.backend = jb_vulkan;
cfg.backend_fallback = 1;
jb_context *jb = jb_create(&cfg, &r);
if (jb)
    printf("drawing with %s\n", jb_backend_name(jb));
```

Because `jitterbug_vk` opens the Vulkan loader at run time rather than linking `libvulkan` (and builds as a stub under Emscripten), a program linking `jitterbug::vulkan` still starts on systems without Vulkan; with `backend_fallback = 1`, `jb_create` transparently returns a software context and logs why Vulkan was skipped. Use `jb_backend(jb)` (`JB_BACKEND_VULKAN` or `JB_BACKEND_SOFTWARE`) to check which backend was chosen, and `jb_backend_name(jb)` for logs and bug reports.

### Choosing a GPU

By default (`jb_config.backend_device` `NULL` or `""`, and `JB_VULKAN_DEVICE` unset or empty), `jitterbug_vk` picks the first usable device of the best type (discrete, integrated, virtual, CPU, then other; ties go to the first usable device in loader order; see [docs/api.md](api.md#backends)). To let a user pick a GPU in a settings menu, call `jb_vulkan_devices` to enumerate devices, pass a chosen `jb_vulkan_device.id` (or index or name substring) in `jb_config.backend_device`, and inspect the active context with `jb_vulkan_context_device`:

```c
jb_vulkan_device gpus[8];
jb_result list_r = JB_OK;
int n = jb_vulkan_devices(gpus, 8, &list_r);
for (int i = 0; i < n && i < 8; ++i) {
    if (gpus[i].usable)
        printf("%s%s\n", gpus[i].name, gpus[i].preferred ? " (automatic choice)" : "");
}

/* Reuse a saved gpus[i].id (wins over JB_VULKAN_DEVICE). */
jb_config cfg = {0};
cfg.backend = jb_vulkan;
cfg.backend_device = saved_id;   /* NULL or "" lets JB_VULKAN_DEVICE or automatic ranking choose */
cfg.backend_fallback = 1;
jb_context *jb = jb_create(&cfg, &r);
if (jb) {
    jb_vulkan_device active;
    if (jb_vulkan_context_device(jb, &active) == JB_OK)
        printf("using %s (id %s, max %dx)\n", active.name, active.id, active.max_scale);
}
```

Treat `jb_vulkan_device.id` (32 lowercase hex digits from Vulkan's `deviceUUID`) as a best-effort saved preference: Vulkan does not promise it stays unchanged across driver updates, and an id shared by two devices is refused as ambiguous (`JB_ERROR_UNSUPPORTED`; select by index instead). If a saved id no longer finds a device, clear `backend_device` (`NULL` or `""`) so a non-empty `JB_VULKAN_DEVICE` (if set) or automatic ranking (when `JB_VULKAN_DEVICE` is unset or empty too) selects the device, or keep it with `backend_fallback = 1` to fall back to software. See [include/jitterbug_vk.h](../include/jitterbug_vk.h) and [examples/raylib-settings/README.md](../examples/raylib-settings/README.md) for a complete settings-menu integration.

### Checking for device loss

A GPU device can fail after context creation (for example after a driver reset or out-of-memory error in a submission). When that happens, `jitterbug_vk` logs the failure once and latches `JB_ERROR_DEVICE_LOST`: subsequent calls stay harmless (reads return zeros, `jb_frame` returns a black frame, `jb_frame_depth` returns `+INFINITY`, `jb_frame_ids` returns `JB_DEBUG_ID_NONE`), `jb_set_scale`, `jb_set_depth_export` and a change of `jb_set_debug_ids` fail, and both `jb_check` and a valid `jb_end_frame` report `JB_ERROR_DEVICE_LOST` whenever no other error is latched.

```c
const char *detail = NULL;
jb_result err = jb_check(jb, &detail);   /* or check the return value of jb_end_frame(jb) */
if (err == JB_ERROR_DEVICE_LOST) {
    fprintf(stderr, "device lost: %s\n", detail);
    jb_destroy(jb);
    /* Recreate on Vulkan or fall back to software (cfg.backend = NULL). */
}
```

### Vulkan environment variables

Read when a Vulkan context is created (empty is treated as unset):

| Variable | Effect |
|---|---|
| `JB_VULKAN_DEVICE` | Override automatic device selection (see [Choosing a GPU](#choosing-a-gpu)) when `jb_config.backend_device` is unset or empty (`backend_device` wins when set). Checked in order: exactly 32 hex digits (any case) match `jb_vulkan_device.id` (ambiguous shared ids fail with `JB_ERROR_UNSUPPORTED`); else decimal digits alone pick that index in the loader's device list; else a case-sensitive substring picks the first device whose name contains it. Only that device is tried. |
| `JB_VULKAN_VALIDATION` | Set to `1` to enable `VK_LAYER_KHRONOS_validation` (with synchronisation validation). Its warnings and errors go to `jb_config.log` (or `stderr` if no log callback is set, all but the loader's general warnings). Fails with `JB_ERROR_UNSUPPORTED` if the layer is absent. |
| `JB_VULKAN_LOADER` | Authoritative loader filename or path to open instead of automatic search (fails with no further loader search if missing or lacking `vkGetInstanceProcAddr`, though `jb_config.backend_fallback = 1` still falls back to software on `JB_ERROR_UNSUPPORTED`; read as UTF-16 with long-path support on Windows). Without it, automatic search skips and closes any candidate lacking `vkGetInstanceProcAddr` (logging `"not a Vulkan loader; passed over"`) and stops at the first accepted library even if later Vulkan initialisation fails: on Linux/Unix `libvulkan.so.1` then `libvulkan.so`; on Windows `vulkan-1.dll` from `System32` alone (redirected to `SysWOW64` for a 32-bit process on 64-bit Windows); on macOS directory by directory in `@rpath/` (such as an app's `Contents/Frameworks`; dyld also checks its `DYLD_LIBRARY_PATH` override first for any path), `/usr/local/lib/` (LunarG SDK) and `/opt/homebrew/lib/` (Homebrew), trying `libvulkan.1.dylib` then `libvulkan.dylib` in each (never the current directory for these built-in candidates, unlike an explicit or compiled-in bare name); then `JB_VULKAN_LOADER_DEFAULT`; and on macOS, if no loader is found, `libMoltenVK.dylib` directly from the same three directories (no layers, so validation is unavailable; search order was traced with `DYLD_PRINT_SEARCHING`, while real LunarG SDK and Homebrew installs have not been verified directly — see [docs/testing.md](testing.md#on-macos)). |

## Verifying an install

This minimal C99 program is [tests/package/consumer.c](../tests/package/consumer.c), which `tests/package/check.cmake` builds and runs against every install (static, shared, Nix and wasm32), alongside [tests/package/consumer_vk.c](../tests/package/consumer_vk.c) when the `vulkan` component is installed. Its version check follows [include/jitterbug.h](../include/jitterbug.h) (`jb_version`) and [stability.md](stability.md#checking-the-version):

```c
#include <jitterbug.h>
#include <stdio.h>

int main(void)
{
    jb_result r = JB_OK;
    jb_context *jb = jb_create(NULL, &r);
    uint16_t pixel = 0;
    if (!jb) {
        printf("jb_create: %s\n", jb_result_string(r));
        return 1;
    }
    /* What <jitterbug.h> says of a library that fits it. */
#if JB_VERSION_MAJOR == 0
    if (jb_version() >> 8 != JB_VERSION >> 8) {
#else
    if (jb_version() >> 16 != JB_VERSION_MAJOR || jb_version() < JB_VERSION) {
#endif
        printf("library %s, header %u.%u.%u\n", jb_version_string(), JB_VERSION_MAJOR,
               JB_VERSION_MINOR, JB_VERSION_PATCH);
        jb_destroy(jb);
        return 1;
    }
    if (jb_vram_fill(jb, 0, 0, 16, 1, JB_RGB(255, 0, 0)) != JB_OK ||
        jb_vram_read(jb, 3, 0, 1, 1, &pixel) != JB_OK || pixel != 0x001f) {
        printf("pixel 0x%04x, expected 0x001f: %s\n", (unsigned)pixel, jb_error_string(jb));
        jb_destroy(jb);
        return 1;
    }
    {
        jb_frame_result f;

        if (jb_frame_submit(jb, 0) != JB_OK || jb_frame_pending(jb) != 1 ||
            jb_frame_get(jb, &f) != JB_OK || f.rgba == NULL || f.number != 1 ||
            f.stats == NULL) {
            printf("frame in flight: %s\n", jb_error_string(jb));
            jb_destroy(jb);
            return 1;
        }
    }
    jb_destroy(jb);
    printf("jitterbug %s: ok\n", jb_version_string());
    return 0;
}
```

## Drawing your first frame

Using the friendly level (`jb_begin_frame` / `jb_end_frame`), jitterbug manages double-buffered display areas in VRAM, clips 2D and 3D primitives, and places textures and its built-in 8x8 bitmap font automatically. The program below draws a dithered triangle, a semi-transparent panel and text into a 320x240 frame, then writes the RGBA8 pixels returned by `jb_frame` as a PPM image:

```c
#include <jitterbug.h>
#include <stdio.h>

int main(void)
{
    jb_result r = JB_OK;
    jb_config cfg = {0};
    cfg.scale = 1;
    cfg.width = 320;
    cfg.height = 240;

    jb_context *jb = jb_create(&cfg, &r);
    if (!jb) {
        fprintf(stderr, "jb_create: %s\n", jb_result_string(r));
        return 1;
    }

    jb_set_dither(jb, 1);
    if (jb_begin_frame(jb, JB_RGB(16, 24, 48)) != JB_OK) {
        fprintf(stderr, "jb_begin_frame: %s\n", jb_error_string(jb));
        jb_destroy(jb);
        return 1;
    }

    jb_poly tri = {0};
    tri.vertices = 3;
    tri.gouraud = 1;
    tri.v[0] = (jb_vertex){.x = 160, .y = 32, .color = JB_RGB(255, 96, 64)};
    tri.v[1] = (jb_vertex){.x = 264, .y = 200, .color = JB_RGB(64, 224, 128)};
    tri.v[2] = (jb_vertex){.x = 56, .y = 200, .color = JB_RGB(64, 128, 255)};
    jb_draw_poly(jb, &tri);

    jb_rect panel = {0};
    panel.x = 12;
    panel.y = 12;
    panel.w = 136;
    panel.h = 24;
    panel.color = JB_RGB(16, 24, 40);
    panel.blend = JB_BLEND_HALF;
    jb_draw_rect(jb, &panel);

    jb_draw_text(jb, 20, 20, JB_RGB(255, 240, 200), "HELLO JITTERBUG");

    /* The sticky error reports the first failure of the draws above. */
    if (jb_end_frame(jb) != JB_OK) {
        fprintf(stderr, "frame failed: %s\n", jb_error_string(jb));
        jb_destroy(jb);
        return 1;
    }

    int w = 0, h = 0;
    const uint8_t *rgba = jb_frame(jb, &w, &h);
    if (!rgba) {
        fprintf(stderr, "jb_frame: %s\n", jb_error_string(jb));
        jb_destroy(jb);
        return 1;
    }

    FILE *f = fopen("first-frame.ppm", "wb");
    if (!f) {
        perror("first-frame.ppm");
        jb_destroy(jb);
        return 1;
    }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; ++i) {
        fputc(rgba[i * 4 + 0], f);
        fputc(rgba[i * 4 + 1], f);
        fputc(rgba[i * 4 + 2], f);
    }
    fclose(f);

    jb_destroy(jb);
    return 0;
}
```

In a real game or tool, pass `rgba` directly to an SDL3 streaming texture (`SDL_PIXELFORMAT_RGBA32` / `SDL_PIXELFORMAT_ABGR8888`, see `examples/first-light/main_sdl.c`), a raylib texture (`examples/raylib-settings/main.c`), or a browser canvas `ImageData` (`examples/first-light/web/index.html`). On Vulkan, to overlap building frame `n + 1` with GPU drawing and read-back of frame `n`, replace `jb_frame` with `jb_frame_submit` / `jb_frame_get` ([docs/api.md](api.md#frames-in-flight)). To depth-test host 3D geometry against jitterbug's frame, enable `jb_set_depth_export(jb, 1)`, read matching linear view-space depth floats with `jb_frame_depth` right after `jb_frame`, and call `jb_frame_projection` under the same camera, geometry path and frame settings as the captured depth — checking its returned `jb_result` directly (it takes `const jb_context *`, does not latch into `jb_check`, and still returns `JB_OK` on a failed device, so it is not a device-health check; [docs/api.md](api.md#depth-export)) — or pass `JB_SUBMIT_DEPTH` to `jb_frame_submit` and read `f.depth` and `f.projection` together from `jb_frame_result`.

## Checking your output

When developing headlessly — in automated tests, CI or with a coding agent — you can inspect what jitterbug drew without opening a window:

- **Save a frame as PNG:** replace the manual PPM loop above with `jb_frame_save_png(jb, "first-frame.png")` right after `jb_end_frame(jb)` (uses jitterbug's own dependency-free, byte-deterministic PNG encoder; `jb_png_write` writes any RGBA8 buffer without a context). See [docs/api.md](api.md#saving-frames-as-png).
- **Check frame statistics:** call `jb_frame_stats(jb, &stats)` after `jb_end_frame(jb)` to see draw counts, refused calls (with the first refusal's function and detail), why items recorded nothing (`culled_back`, `culled_near`, `culled_far`, `culled_outside`, `empty`, `dropped_full`), record usage by layer and the ordering-table bucket range. Counting is always on, allocates nothing and changes no pixels ([docs/api.md](api.md#frame-statistics)).
- **Inspect assets from the command line (or interactively):** build with `-DJB_TOOLS=ON` and run `jb-view png`, `jb-view sheet` or `jb-view inspect` (`--strict` on all three; `--ids`, `--buckets` and face probes `--only-face`, `--opaque`, `--unblend-face` on `png` and `inspect`; `--json`, `--at X,Y` and `--fail-on-undrawn` on `inspect`) on any `.jbm` mesh or `.jbt` texture, or explore live with `jb-view show` when built with raylib 6 and raygui 5 (`nix build .#jb-view`) and save reproducible `png` and `inspect` commands ([docs/tools.md](tools.md#jb-view)).

## Next steps

- [examples/afterglow/README.md](../examples/afterglow/README.md) — jitterbug's flagship 74-second showcase reel (live at [https://jardarton.github.io/jitterbug/](https://jardarton.github.io/jitterbug/)): render-to-texture TVs in shared VRAM, a live 6x lens, live VRAM monitor, palette animation, CLUT cache and interactive WebAssembly player.
- [examples/first-light/README.md](../examples/first-light/README.md) — a small, self-contained 3D scene (spinning lit cube, animated palette, checkered floor, billboard star, 3D lines, HUD panel) with SDL3, headless and WebAssembly front-ends.
- [examples/raylib-settings/README.md](../examples/raylib-settings/README.md) — `first-light` inside a raylib 6 window with a live raygui settings menu (backend, Vulkan GPU selection, scale, threads and drawing switches) and raylib 3D shapes depth-tested against `jb_frame_depth`.
- [examples/demo/README.md](../examples/demo/README.md) — the sunset archipelago regression and benchmark scene (live at [https://jardarton.github.io/jitterbug/archipelago/](https://jardarton.github.io/jitterbug/archipelago/)) using `.jbt` textures, `.jbm` meshes, fog, palette-animated water and every runtime switch.
- [examples/sort-debug/README.md](../examples/sort-debug/README.md) — a headless terrain-and-billboards scene demonstrating `jb_billboard.sort_point`, debug draw IDs (`jb_set_debug_ids`, `jb_frame_ids`) and false-colour ID/bucket PNGs.
- [docs/api.md](api.md) — guided tour of the API by task.
- [docs/stability.md](stability.md) — API, ABI, pixel and file-format policy from 1.0.0.
- [docs/tools.md](tools.md) and [docs/formats.md](formats.md) — converting PNGs and OBJ/glTF models into `.jbt` and `.jbm` assets.
