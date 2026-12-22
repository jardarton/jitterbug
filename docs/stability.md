# Stability

> **Draft. This policy takes effect with jitterbug 1.0.0.** Until then there is no API or ABI promise: any 0.x minor release may break either, and [CHANGELOG.md](../CHANGELOG.md) says when one does.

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

The CMake target and package names, the pkg-config names, and the environment variables `JB_VULKAN_DEVICE` and `JB_VULKAN_LOADER` are covered like the API.

## Binary compatibility

A program built against the 1.0 shared libraries runs, without rebuilding, with the shared libraries of any later 1.x release. It must be the same target (operating system, processor and C ABI) and use the default calling convention.

It does not work backwards: a program built against 1.3 may need functions that 1.2 does not have.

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

- **Structs never change.** Every public struct keeps its 1.0 size and fields. New features come as new functions and new structs.
- **Constants keep their values**, except limits, which may rise but never fall.
- **Refused values may be accepted later.** A mode, flag or size that returns an error in one release can work in the next.
- **An option may exist on one backend only.** A backend without it returns `JB_ERROR_UNSUPPORTED`. Every option in 1.0 works on both.
- **New values may come back.** Ignore flag bits you do not know, and have a default case for kinds and backend numbers.
- **`jb_result` keeps its five values.** A new kind of failure uses one of them, with the detail in `jb_error_string`.

Always zero a whole struct before setting its fields.

## The two libraries

`libjitterbug` and `libjitterbug_vk` share private data, so they must come from the same release, patch version included. A Vulkan backend from another release refuses to start: `jb_create` returns `JB_ERROR_UNSUPPORTED` and the log says why. With `jb_config.backend_fallback` set, the program then draws in software.

Static libraries of two releases linked into one program cannot be told apart. Take both from one release.

## Pixels

- **Within one release**, the same calls draw the same pixels on every backend, thread count and supported platform ([determinism.md](determinism.md) has the exact scope).
- **A minor release** (1.1, 1.2) may change pixels, for example to match the console better. The changelog lists every such change.
- **A patch release** (1.0.1) changes pixels only to fix one platform that disagreed with the others.

The same rule covers where textures are placed in VRAM and the exact results of the maths functions. A PNG file's pixels follow it too, but the bytes of the file may change in any release.

If you store hashes or reference images of frames, expect to renew some of them after a minor release.

## Files

Every 1.x reads every valid version 1 `.jbt` and `.jbm` file, within the limits in [formats.md](formats.md).

Not covered: malformed files, files of a newer format version read by an older library, and the exact output of the converters, which may improve.

## Callbacks

These rules apply to the `log`, `alloc` and `free` functions in `jb_config`, and to their user pointers:

- **Keep them valid** until `jb_destroy` returns, or until `jb_create` returns `NULL`. `jb_destroy` calls `free` and may call `log`.
- **Threads:** they are called on the thread that called the library, never on its worker threads. Contexts used on different threads may call them at the same time.
- **Do not call jitterbug from a callback**, except `jb_version`, `jb_version_string` and `jb_result_string`.
- **Return normally.** Do not `longjmp` or throw a C++ exception out of one.
- **Copy log messages you want to keep.** The text is valid only during the callback.

Never free memory the library returns, or write to it. The headers say how long each pointer stays valid.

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
- **Sonames** are `libjitterbug.so.1` and `libjitterbug_vk.so.1` for all of 1.x (0.x used `0.MINOR`). On macOS the names follow the same scheme.
- **No ELF symbol versions** are used, for all of 1.x.
- **CMake:** `find_package(jitterbug 1.N)` accepts any 1.x from 1.N on, and no other major version.
- **Windows:** from 1.0 the DLLs are `jitterbug-1.dll` and `jitterbug_vk-1.dll`, with MinGW and MSVC alike. Import libraries have no version in their names.
- Programs built against 0.x must be rebuilt for 1.0.

## Open points in this draft

- Which automated checks back each promise. This page will name them once they exist.
