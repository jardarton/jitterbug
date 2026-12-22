# Stability

> **This policy takes effect with jitterbug 1.0.0.** At 0.10.0 there is no API or ABI promise yet: any 0.x minor release may break either, shared libraries use soversion `0.10`, CMake package matching uses `SameMinorVersion`, and [CHANGELOG.md](../CHANGELOG.md) records every break.

What a program or package that uses jitterbug 1.0 can rely on in every later 1.x release, and what may still change.

## In short

- **Source:** code that uses the 1.0 headers as documented compiles against every 1.x.
- **Binaries:** a program linked to the 1.0 shared libraries runs unchanged with those of any later 1.x.
- **The two libraries are one product:** always install `libjitterbug` and `libjitterbug_vk` from the same release.
- **Pixels:** the same on every backend and platform within a release. A later minor release may change them, and says so.
- **Files:** every 1.x reads valid version 1 `.jbt` and `.jbm` files.
- **Removal:** nothing is removed before 2.0.

## Source compatibility

Code that uses [include/jitterbug.h](../include/jitterbug.h) and [include/jitterbug_vk.h](../include/jitterbug_vk.h) as they document compiles, as C99 or C++11, against every later 1.x. This covers all of the public API, the maths, PNG, debug ID and statistics calls included: names, signatures, struct layouts, the values of constants, and the documented meaning and lifetime of what goes in and comes out.

Names that begin with `jb_` or `JB_` are reserved for jitterbug. Later releases add more of them.

Not covered:

- code that requires one exact version, such as `jb_version() == JB_VERSION`;
- builds that turn new compiler warnings into errors (`-Werror`);
- compiling the headers with non-default struct packing or `-fshort-enums`;
- anything else in the source tree, such as `src/`, the tests and the examples.

The CMake package and target names (`jitterbug`, `jitterbug::jitterbug`, `jitterbug::vulkan` and the `vulkan` component), the pkg-config names (`jitterbug` and `jitterbug_vk`), and the environment variables `JB_VULKAN_DEVICE` and `JB_VULKAN_LOADER` are covered like the API.

## Binary compatibility

A program built against the 1.0 shared libraries runs, without rebuilding, with the shared libraries of any later 1.x release on the same target (operating system, processor and C ABI).

Every exported function and callback type uses `JB_CALL` (`__cdecl` on Windows, empty elsewhere). A Windows program built with another default calling convention (MSVC's `/Gv` or `/Gz`) is covered too, provided it puts `JB_CALL` on its own callbacks and in its own types of pointers to jitterbug's functions (as for `GetProcAddress`):

```c
static void JB_CALL on_log(void *user, const char *message);
jb_vec3 (JB_CALL *cross)(jb_vec3 a, jb_vec3 b) = jb_vec3_cross;
```

Binary compatibility does not work backwards: a program built against 1.3 may need functions that 1.2 does not have.

Static libraries and WebAssembly builds have the source promise only: rebuild and relink to update.

### Checking the version

From 1.0, a library fits the headers a program was built with when it has the same major version and is not older:

```c
if (jb_version() >> 16 != JB_VERSION_MAJOR || jb_version() < JB_VERSION) {
    /* another major version, or older than the headers */
}
```

Before 1.0, it fits when the major and minor versions are the same: `jb_version() >> 8 == JB_VERSION >> 8`.

## How the API grows

- **Structs never change.** Every public struct keeps its 1.0 size, alignment, field layout and tail padding. New features come as new functions and new structs.
- **Constants keep their values**, except limits, which may rise but never fall.
- **Refused values may be accepted later.** A mode, flag or size that returns an error in one release can work in the next.
- **An option may exist on one backend only.** A backend without it returns `JB_ERROR_UNSUPPORTED`. Every option in 1.0 works on both.
- **New values may come back.** Ignore flag bits you do not know, and have a default case for kinds and backend numbers.
- **`jb_result` keeps its five values.** `JB_STATS_RESULTS` stays `5`. A new kind of failure uses one of those five codes, with the detail in `jb_error_string`.

Always zero a whole struct before setting its fields.

## The two libraries

`libjitterbug` and `libjitterbug_vk` share private data, so they must come from the same release, patch version included. Shared libraries from different releases refuse each other: `jb_create` returns `JB_ERROR_UNSUPPORTED` and logs both versions (with `jb_config.backend_fallback` set, the program then draws in software), and `jb_vulkan_context_device` returns `JB_ERROR_UNSUPPORTED`.

Static libraries of two releases linked into one program cannot be told apart. Take both from one release.

## Pixels

- **Within one release**, the same calls draw the same pixels on every backend, thread count and supported platform ([determinism.md](determinism.md) has the exact scope).
- **A minor release** (1.1, 1.2) may change pixels, for example to match the console better. The changelog lists every such change.
- **A patch release** (1.0.1) changes pixels only to fix a platform or driver that disagreed with the reference.

The same rule covers where textures are placed in VRAM and the exact results of the maths functions. A PNG file's decoded pixels follow it too, but the bytes of the file may change in any release.

If you store hashes or reference images of frames, expect to renew some of them after a minor release.

## Files

Every 1.x reads every valid version 1 `.jbt` and `.jbm` file, within the limits in [formats.md](formats.md).

Not covered: malformed files, files of a newer format version read by an older library, and the exact output of the converters (`jb-tex` and `jb-mesh`), which may improve.

## Callbacks

These rules apply to the `log`, `alloc` and `free` functions in `jb_config`, and to their user pointers (`Callbacks` in [include/jitterbug.h](../include/jitterbug.h) has them in full):

- **Keep them valid** until `jb_destroy` returns, or until `jb_create` returns `NULL`. `jb_destroy` calls `free` and may call `log`.
- **Threads:** they are called on the thread that made the library call, never on worker threads. Contexts used on different threads may call theirs at the same time.
- **Do not call jitterbug or a backend library**, for any context, except `jb_version`, `jb_version_string` and `jb_result_string`.
- **Return normally.** Do not `longjmp` or throw a C++ exception out of one.
- **Do not change, move or free** what the enclosing call was given (a mesh, say): worker threads may still be reading it.
- **Copy log messages you want to keep.** The text is valid only during the callback.
- **Use `JB_CALL`** on Windows when building with a default calling convention other than `__cdecl` (`/Gv` or `/Gz`).

## Lifetimes, threads and strings

The introduction and `jb_destroy` in [include/jitterbug.h](../include/jitterbug.h) (and [include/jitterbug_vk.h](../include/jitterbug_vk.h)) state these rules in full:

- **Pointers and ordering tables:** calls keep no pointer passed to them unless documented (`jb_config`'s callbacks and user pointers, `jb_texture_parse`). Never write to or free memory the library returns. `jb_destroy` does not free ordering tables: destroy them first with `jb_ot_destroy`.
- **Threads and `fork`:** use a context (and its ordering tables) from one thread at a time. A context may move between threads as long as no two calls overlap, and different contexts are independent. A child process made by `fork` cannot use or destroy its parent's contexts.
- **Unloading:** do not unload `libjitterbug` or a backend library while a context exists. Constant strings (`jb_version_string`, `jb_result_string`, `jb_vulkan_device.unusable`) stay valid only while their library is loaded.
- **Strings:** strings end with a `0` byte, and the library's own words are ASCII. Caller paths and labels, and Vulkan device names from drivers, are repeated byte for byte in the encoding they came in (on Windows, the ANSI code page for paths). Error details and log messages are cut to fit, possibly inside a UTF-8 character, so returned strings are not guaranteed valid UTF-8.

## What may change in any release

- the wording of log messages, error details and other text meant for people (compare `jb_result` and `jb_backend`, not text);
- counts that depend on the implementation, such as how many records a clipped shape takes in `jb_stats`;
- speed, memory use, and when memory is allocated, unless a call documents it;
- everything internal to the libraries.

## Deprecation

A function or constant that has a better replacement may be marked deprecated in a 1.x release, in the header and the changelog. It keeps working for the rest of 1.x. Only 2.0 can remove it.

## Platforms

Platforms are listed in the [README](../README.md#limitations). A later 1.x may add one. The promises here hold for builds of the supported platforms with the documented build options.

## For packagers

- **Upgrade both libraries together.** Ship `libjitterbug` and `libjitterbug_vk` from one source release. If they are separate packages, make the Vulkan one depend on the exact version of the other, as `jitterbug_vk.pc` does.
- **Sonames** are `libjitterbug.so.1` and `libjitterbug_vk.so.1` for all of 1.x (0.10 uses `0.10`). On macOS the names are `libjitterbug.1.dylib` and `libjitterbug_vk.1.dylib` (`0.10` at 0.10).
- **No ELF symbol versions** are used, for all of 1.x.
- **CMake:** `find_package(jitterbug 1.N)` accepts any 1.x from 1.N on, and no other major version (0.10 uses `SameMinorVersion`).
- **Windows:** from 1.0 the DLLs will be `jitterbug-1.dll` and `jitterbug_vk-1.dll`, with MinGW and MSVC alike, and import libraries will keep unversioned names. These names come with 1.0 and are not built yet (0.10 builds `libjitterbug.dll` and `libjitterbug_vk.dll` under MinGW).
- Programs built against 0.x must be rebuilt for 1.0.

## What enforces this policy

[docs/testing.md](testing.md#the-abis-tables-and-symbol-lists) and [ABI checks](testing.md#abi-checks) describe how each check works. `checks.abi` and `checks.old-binary` currently compare against `v0.9.4` (pinned in `flake.nix`) and will move to `1.0.0` at release.

| Promise | Check | Where it runs |
|---|---|---|
| C99 and C++11 headers, signatures, struct layouts (64-bit LP64/LLP64 and wasm32), constants, helper macros and `jb_result`'s five values | `header_cxx`, `version`, `abi_layout`, `abi_layout_cxx` (`tests/abi/tables.h`, `-Werror=missing-field-initializers`, `-Werror=switch`) and `abi_layout_bites_*` | Hosted CI (`clang`, `wasm`, `wasm-threads` on Linux; `clang`, `shared` on macOS) and local `nix flake check` (all builds; `abi_layout_bites_*` except Emscripten and MSVC) |
| Shared-library ABI compatibility against the baseline release | `checks.abi` (`tests/abi/abidiff.sh` on unstripped `libjitterbug.so` and `libjitterbug_vk.so` with debug info, plus planted breaks) | Hosted CI and local `nix flake check` (`x86_64-linux`) |
| Old C99 and C++11 binaries running unchanged on new shared libraries (padding poisoned with `0xA5`, callbacks, maths, GTE, Vulkan, fallback) | `checks.old-binary` (`tests/abi/consumer.c`, `tests/abi/old_binary.sh` on software and lavapipe, plus recompilation against current headers and planted breaks) | Hosted CI and local `nix flake check` (`x86_64-linux`) |
| Exported symbol lists and no writable global state | `exports`, `exports_vk`, `exports_bites_{removed,added}` (`tests/exports.cmake` against `tests/abi/*.symbols`) | Hosted CI (header vs list and static check on Linux and macOS `clang`; dylib exports on macOS `shared`); local `nix flake check` adds ELF `shared` and PE `windows-dll` |
| Matched-pair release handshake and core-import boundary (`jb_backend`, `jb_version` only) | `abi_layout` (handshake prefix), `vk_entry` (`test_requests`), `checks.old-binary` (`skew` mode and `vk-handshake` break), `exports_vk` and `exports_bites_import` (`tests/abi/jitterbug_vk.imports` on shared builds) | Hosted CI (`abi_layout`, `vk_entry`, `old-binary` on Linux; `exports_vk` imports on macOS `shared`); local `nix flake check` adds ELF `shared` and PE `windows-dll` imports |
| Windows DLL exports, imports, runtime smoke test and `JB_CALL` on every declaration, callback and definition | `checks.windows-dll` (`exports`, `exports_vk`, `abi_layout`, `abi_layout_cxx`, `dll_consumer` under Wine; `tests/abi/convention.sh` under vectorcall default and `no-call-*` breaks) | Local `nix flake check` only (`x86_64-linux`) |
| CMake package and target names, `pkg-config` names, version rules and library dependencies | `checks.package` and `checks.package-nix` (`tests/package/check.cmake`, `tests/package/CMakeLists.txt`, `tests/package/libdeps.cmake`) | Local `nix flake check` only (Linux and macOS) |
| `JB_VULKAN_DEVICE` and `JB_VULKAN_LOADER` | `api_backend_devices`, `api_backend_devices_env`, `api_backend_no_loader`, `api_backend_fake_*` and `vk_entry` | Hosted CI (Linux `clang`; `old-binary` and macOS `api_backend_no_loader` test `JB_VULKAN_LOADER`) and local `nix flake check` (`package` also tests `JB_VULKAN_LOADER`) |
| Same pixels, VRAM placement and maths within a release | Stored-hash suites (`seed_*`, `determinism_threads`, `geom_float`, `geom_pipeline`, `placer`, examples, `jb-bench --check`), `conformance_*`, `gte_test_all`, `parity_*_vk` and `vk_backend_*` | Hosted CI (Linux `clang`, `wasm`, `wasm-threads`; macOS `clang`, `shared` without GPU) and local `nix flake check` (adds `gcc`, `sanitize`, `O0`, `x86-64-v3`, `arm64*`, `windows`, `afterglow-reel`, `fuzz-diff`, `conformance-record`) |
| Reading version-1 `.jbt` and `.jbm` files | `checks.old-binary` loads `rocks8.jbt` and `box.jbm` from the baseline release; `api_files` and `convert_*` test the current tree's `tests/files/expected/` | Hosted CI (`old-binary` on Linux; `api_files` and `convert_*` on Linux, macOS and WebAssembly) and local `nix flake check` |

### What no automated check covers

- **A new struct or constant omitted from `tests/abi/tables.h`:** `tests/abi/tables.py --check` is not run by CTest or `flake.nix`. While `exports` catches any new function missing from `tests/abi/*.symbols`, a new struct or constant stays unpinned until someone runs `tests/abi/tables.py`.
- **Pixel-change policy across releases:** stored-hash tests and `old-binary` catch unintended pixel changes, but nothing enforces that a deliberate pixel change lands only in a minor release (never a patch) or has a changelog entry.
- **Real MSVC and real Windows or GPU hardware in CI:** `checks.windows` and `checks.windows-dll` cross-compile with MinGW-w64 under Wine, and `convention.sh` simulates `/Gv` with Clang rather than running `cl.exe`. Native MSVC builds and real Windows or macOS GPUs are checked by hand ([docs/testing.md](testing.md)).
- **Broad historical `.jbt` and `.jbm` fixtures:** `checks.old-binary` reads only two baseline files (`rocks8.jbt` and `box.jbm`). The rest of `tests/files/expected/` pins current converter output and moves if a converter changes (`convert.cmake -DREGEN=ON`), rather than holding separate frozen version-1 files for every depth, flag and layout.
- **Cross-architecture binary upgrades and caller-side runtime rules:** `checks.abi` and `checks.old-binary` run on `x86_64-linux` only (not arm64, macOS or Windows). Caller-side undefined behaviour — calling jitterbug from a callback, mutating inputs while workers read them, unloading a library while a context exists, or using a context after `fork` — is not checked at run time.
- **The 1.0 Windows DLL names:** `jitterbug-1.dll` and `jitterbug_vk-1.dll` are not built or checked yet.
