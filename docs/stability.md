# Stability

> **This policy takes effect with jitterbug 1.0.0.** Until then, any 0.x minor release may break the API or ABI. In 0.100.0, shared libraries use soversion `0.100` and CMake package matching uses `SameMinorVersion`. [CHANGELOG.md](../CHANGELOG.md) records every break.

What a program or package that uses jitterbug 1.0 can rely on in every later 1.x release, and what may still change.

## In short

- **Source:** code that uses the 1.0 headers as documented compiles against every 1.x.
- **Binaries:** a program linked to the 1.0 shared libraries runs unchanged with those of any later 1.x.
- **The two libraries are one product:** `libjitterbug_vk` is optional, but where it is installed it must come from the same release as `libjitterbug`.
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

A program built against the 1.0 shared libraries runs, without rebuilding, with the shared libraries of any later 1.x release. That holds for the same target (operating system, processor and C ABI), normal struct packing and the library's own calling convention.

Every exported function and callback type uses `JB_CALL` (`__cdecl` on Windows, empty elsewhere). A Windows program built with another default calling convention (MSVC's `/Gv` or `/Gz`) is covered too, provided it puts `JB_CALL` on its own callbacks and in its own types of pointers to jitterbug's functions (as for `GetProcAddress`):

```c
static void JB_CALL on_log(void *user, const char *message);
jb_vec3 (JB_CALL *cross)(jb_vec3 a, jb_vec3 b) = jb_vec3_cross;
```

Binary compatibility does not work backwards: a program built against 1.3 may need functions that 1.2 does not have.

Static libraries and WebAssembly builds have the source promise only: to update, relink your program with the new library, and rebuild it if you also use the new headers.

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
- **Constants keep their values**, except the version numbers, and limits, which may rise but never fall.
- **Refused values may be accepted later.** A mode, flag or size that returns an error in one release can work in the next.
- **An option may exist on one backend only.** A backend without it returns `JB_ERROR_UNSUPPORTED`. Every option in 1.0 works on both.
- **New values may come back.** Ignore flag bits you do not know, and have a default case for kinds and backend numbers.
- **`jb_result` keeps its five values.** `JB_STATS_RESULTS` stays `5`. A new kind of failure uses one of those five codes, with the detail in `jb_error_string`.

Zero the whole of `jb_config` and `jb_mesh_draw` before setting fields. For other structs, set every field, or zero them too.

## The two libraries

`libjitterbug` and `libjitterbug_vk` share private data, so they must come from the same release, patch version included. Shared libraries from different releases refuse each other. When `jb_create` is asked for a Vulkan backend of another release:

- it names both versions in the log, if there is a log callback;
- without `jb_config.backend_fallback` it returns `NULL`, with the result `JB_ERROR_UNSUPPORTED`;
- with it, it makes a software context instead.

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

- **Upgrade both libraries together.** `libjitterbug` alone is a complete install. If you ship `libjitterbug_vk` too, build both from one source release. If they are separate packages, make the Vulkan one depend on the exact version of the other, as `jitterbug_vk.pc` does.
- **Sonames** are `libjitterbug.so.1` and `libjitterbug_vk.so.1` for all of 1.x (0.100 uses `0.100`). On macOS the names are `libjitterbug.1.dylib` and `libjitterbug_vk.1.dylib` (`0.100` at 0.100).
- **No ELF symbol versions** are used, for all of 1.x.
- **CMake:** `find_package(jitterbug 1.N)` accepts any 1.x from 1.N on, and no other major version (0.100 uses `SameMinorVersion`).
- **Windows:** from 1.0 the DLLs will be `jitterbug-1.dll` and `jitterbug_vk-1.dll`, with MinGW and MSVC alike, and import libraries will keep unversioned names. These names come with 1.0 and are not built yet (0.100 builds `libjitterbug.dll` and `libjitterbug_vk.dll` under MinGW).
- Programs built against 0.x must be rebuilt for 1.0.

## What enforces this policy

[docs/testing.md](testing.md#the-abis-tables-and-symbol-lists) describes how the checks work. "CI" is the Ubuntu workflow, run on every push to `main` and every pull request. "Full check" is `nix flake check` on x86-64 Linux, run by hand before a release; it includes everything CI runs on Linux.

`abi` and `old-binary` compare with earlier releases, today 0.9.4 and 0.10.0. From 1.0 on, 1.0.0 replaces both.

| Promise | Checks | Where |
|---|---|---|
| Struct layouts, constants, signatures, helper macros, the five `jb_result` values | `abi_layout`, `abi_layout_cxx`; `abi` also fails when a type, constant or macro in the headers is not pinned | CI |
| The headers compile as C99 and C++11 | the library's own tests, `header_cxx` | CI |
| No function disappears | `exports`, `exports_vk` against `tests/abi/*.symbols` | CI for the headers and static libraries. The full Linux check covers Linux and Windows shared libraries. Local macOS checks cover dylibs. |
| Old programs run with new shared libraries | `abi` (`abidiff`), `old-binary` (a program built with the earlier release, on software and lavapipe) | CI, Linux x86-64 only |
| Libraries of two releases refuse each other when a context is made | `old-binary`, `vk_entry`; `abi_layout` pins what the two exchange first, and `exports_vk` the two core functions the backend may use | CI; `exports_vk` on shared libraries as above |
| `JB_CALL` on every function and callback | `windows-dll` | Full check |
| CMake and pkg-config names, CMake's version rules | `package`, `package-nix` | Full check |
| `JB_VULKAN_DEVICE`, `JB_VULKAN_LOADER` | `api_backend_*` | CI |
| Same pixels, texture placement and maths within a release | stored frame hashes, comparisons between the backends, `api_texture`, `geom_float`, `geom_pipeline` ([determinism.md](determinism.md)) | CI for part of the platforms; full check for the rest |
| Version 1 files stay readable | `api_files` loads a set of files that never changes (`tests/files/v1/`) and compares all they say with stored hashes | CI |

### What no check covers

- **Pixel changes across releases:** the stored hashes catch an unintended change to what the tests draw. Nothing checks that a deliberate one is in a minor release and in the changelog.
- **Meaning:** the checks see names, layouts, values and results. They do not notice a function that keeps its signature but changes what an untested argument does.
- **Every possible file:** the fixed files are samples of the formats: each texture depth, repeating textures, several palettes, triangles and quads, one and two texture slots, and sections in another order with gaps.
- **A second version check:** `jb_vulkan_context_device` and `jb_vulkan_pipeline_cache` also refuse a context of another release. No test reaches that, since such a context cannot be made.
- **Old programs outside Linux x86-64:** `abi` and `old-binary` do not run on arm64, macOS or Windows.
- **Real MSVC and GPUs:** the full check uses MinGW and Wine for Windows, and a software driver for Vulkan. Tests on MSVC and real GPUs are started by hand ([testing.md](testing.md)).
- **Your side of the contract:** nothing at run time stops a callback from calling jitterbug, or a program from using a context after `fork`.
- **The Windows DLL names of 1.0,** which do not exist yet.
