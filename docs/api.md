# API tour

The public API lives in a single C99 header, [include/jitterbug.h](../include/jitterbug.h), which is also the complete reference; the optional Vulkan backend adds four functions (`jb_vulkan`, `jb_vulkan_devices`, `jb_vulkan_context_device`, `jb_vulkan_pipeline_cache`), `jb_vulkan_device`, `jb_vulkan_options` and `JB_VULKAN_TYPE_*` in its own header, [include/jitterbug_vk.h](../include/jitterbug_vk.h). Every symbol begins with `jb_` or `JB_`, the header compiles as strict C99 and C++11, and there is no global state.

This page groups the API by task and points to the matching section of [include/jitterbug.h](../include/jitterbug.h) for full parameter ranges, edge cases and error codes.

## Two levels of API

The library is organised in layers that share one context and one 1024x512 VRAM:

- **The friendly level** (`The frame`, `Textures`, `2D drawing`, `Sprites and text`, `Scene geometry`, `3D drawing`): manages double-buffered display areas, places textures and palettes in VRAM, records 2D layers and depth-sorted 3D draws, clips geometry against the near/far planes and the GPU's coordinate limits, and flushes everything at `jb_end_frame`. Most new programs start here.
- **The console level** (`The GPU's ports`, `VRAM`, `Drawing`, `The ordering table`, `Geometry`, `Helpers`): exposes the PlayStation GPU's GP0/GP1 command ports, raw VRAM transfers, unclipped primitives, explicit ordering tables and the fixed-point GTE coprocessor. Console-level calls execute immediately against VRAM and refuse values outside the hardware's bit widths.

Both levels work on the same `jb_context`. For example, [examples/demo](../examples/demo/README.md) draws its sky at the console level right after `jb_begin_frame` and everything else at the friendly level.

## Version and errors

Header section: `Results`.

- `JB_VERSION_MAJOR`, `JB_VERSION_MINOR`, `JB_VERSION_PATCH`, `JB_VERSION` — compile-time version macros.
- `jb_version()`, `jb_version_string()` — the version of the library in use. Before 1.0 it fits the header when the major and minor versions match (`jb_version() >> 8 == JB_VERSION >> 8`); from 1.0 when the major version matches and the library is not older ([stability.md](stability.md#checking-the-version)). Do not require `jb_version() == JB_VERSION`: that refuses every later patch release.
- `jb_result` — `JB_OK`, `JB_ERROR_INVALID_ARGUMENT`, `JB_ERROR_OUT_OF_MEMORY`, `JB_ERROR_UNSUPPORTED`, `JB_ERROR_DEVICE_LOST` (the backend's device failed; see [Backends](#backends)). No release before 2.0 adds a sixth. `jb_result_string(r)` gives a short constant string.
- `jb_error_string(jb)` — detail of the most recent failed call on `jb`.
- `jb_check(jb, &detail)` — sticky error. Every failing call on a mutable context latches the *first* failure until `jb_check` or `jb_end_frame` consumes and clears it, so once `jb_begin_frame` has succeeded, frame rendering code can draw unchecked and inspect `jb_end_frame(jb)` once at the end. Check `jb_begin_frame` itself. When it fails with no frame open, none is begun: `jb_end_frame` then returns `JB_ERROR_INVALID_ARGUMENT` for that, and leaves the sticky error to `jb_check`. Called while a frame is open it fails, and that frame stays open. Calls that take `const jb_context *` (such as `jb_frame_projection` and `jb_vulkan_context_device`) or fail because `jb == NULL` cannot mutate context state, so their failures are **not** latched by `jb_check` and leave `jb_error_string` unchanged.

The library never aborts, and diagnostics go only to `jb_config.log` if provided. Nothing is printed, with one exception: Vulkan validation messages asked for with `JB_VULKAN_VALIDATION=1` go to `stderr` when there is no log.

Rules for every call (the header's introduction has them in full):

- **Pointers you pass:** a call reads what its arguments point to before it returns and keeps no pointer to it, except `jb_config`'s callbacks and their user pointers. (`jb_texture_parse` fills a `desc` that points into your data.)
- **Pointers you get:** read them for as long as their description says; never write to them or free them.
- **Strings:** the library's own words are ASCII. A path, a label or a Vulkan device's name is repeated byte for byte in the encoding it came in, and long messages are cut to fit, perhaps inside a UTF-8 character, so a binding must not assume valid UTF-8.
- **Later releases:** before 1.0 any minor release may change the API and the ABI. From 1.0 struct layouts are fixed and later 1.x releases add calls and structs, not fields; see [stability.md](stability.md) for the full 1.x compatibility rules.

## Contexts, memory and threading

Header section: `Contexts`.

- `jb_create(const jb_config *config, jb_result *result)` — allocates and resets a context (`config == NULL` selects all defaults: the software backend, 1x scale, 320x240 display, auto thread count, console options on/off as on hardware, GTE geometry path, 8192 frame primitive records, 1024 ordering-table buckets).
- `jb_create_ex(const jb_config *config, const void *backend_options, jb_result *result)` — like `jb_create`, passing an optional backend-specific options pointer (such as `jb_vulkan_options` in `jitterbug_vk.h`) to `config->backend`; `NULL` is identical to `jb_create`, and the software backend ignores it.
- `jb_destroy(jb_context *jb)` — joins worker threads and frees all context memory; every pointer the context returned becomes invalid. Ordering tables are not freed with it: call `jb_ot_destroy` on them first.
- On x86-64, allow about 1.69 MiB for the software queue whenever the renderer uses multiple workers or a scale above 1x. Above 1x it also uses 1.85 MiB for a second command bank, saved palettes and tracking data, in addition to the scaled VRAM. Vulkan uses its own host queue and bins (about 9.2 MiB, or 10.4 MiB with depth). See [the memory breakdown](performance.md#renderer-performance-after-0991).
- **Custom allocator and logging:** pass `alloc`/`free`/`alloc_user` and `log`/`log_user` in `jb_config`. Steady-state frame loops make no allocations once capacities for the recurring workload have been reached (frame records from the first `jb_begin_frame`, scanout storage for the active scale and display size in `jb_frame`, and — when using multiple threads — the worker pool, per-worker capture scratch up to its cap, the per-face array for the largest mesh face count, and the pool's chunk marks for the largest parallel mesh draw, all allocated on the calling thread).
- **Callbacks (`log`, `alloc`, `free`):** they and their user data must stay valid until `jb_destroy` returns, or until `jb_create` returns `NULL`. They run on the thread that made the library call. They must not call jitterbug (except `jb_version`, `jb_version_string` and `jb_result_string`), and must return normally: no `longjmp`, no C++ exception. Worker threads may still be reading what the library call was given (a mesh, say), so they must not change, move or free it. A log message is valid only during the callback. A Windows program built with `/Gv` or `/Gz` defines them with `JB_CALL`, and uses it in its own types of pointers to jitterbug's functions.
- **Threading contract:** use a single `jb_context`, its ordering tables included, from one thread at a time. It may move to another thread as long as no two calls overlap, but a child process made by `fork` cannot use or destroy it. Distinct contexts are completely independent and may run concurrently on different threads. Internal worker threads handle software rasterisation, large mesh draws (`jb_draw_mesh` / `jb_draw_mesh_ex` with 16 faces or more), and `jb_frame` widening of shown BGR555 runs of at least two rows and 65,536 pixels on software or 1,048,576 pixels on Vulkan when multiple workers are available; they are hidden inside calls and never invoke user callbacks (the allocator included). For the same inputs and successful allocations in the supported floating-point environment, results — pixels, exported depths, debug draw IDs, `jb_frame_stats`, return values and error details — are identical at every thread count (internal optional allocations for parallel scratch or worker threads fall back silently if memory runs short, though allocation order itself differs by thread count). `jb_config.threads` / `jb_set_threads` specifies the requested worker count including the calling thread as worker 0 (so at most `count - 1` background OS threads start). On the software backend, mesh geometry and frame widening share the rasterising pool (which logs any thread-startup shortfall). On Vulkan contexts, `jb_config.threads` and `jb_set_threads` also set the requested count (`0` = one per CPU, up to 16) for a context-owned CPU worker pool started lazily at the first eligible mesh draw or widening run and joined in `jb_destroy`; it grows on higher requests (never shrinking until destroy, while lower requests cap active participation) and handles startup shortfalls silently, running in parallel with whichever workers started or serially if fewer than two slots are available.

## Backends

Header sections: `Contexts` in [include/jitterbug.h](../include/jitterbug.h), and [include/jitterbug_vk.h](../include/jitterbug_vk.h).

A context draws with the software backend (on the CPU) unless it is made with another. The Vulkan backend lives in a separate library, `jitterbug_vk`, which draws exactly the same pixels on a GPU, at every scale and with every option; every call behaves the same on either backend (a later 1.x release may add a single-backend option; see [stability.md](stability.md#how-the-api-grows)).

- `jb_config.backend` — `NULL` (the default) for the software backend, or a backend library's entry point: `jb_vulkan` from `jitterbug_vk.h`. The program links that library (CMake: `find_package(jitterbug 0.100 REQUIRED COMPONENTS vulkan)` and `jitterbug::vulkan`; pkg-config: `jitterbug_vk`); `libjitterbug` itself never loads or links it, and `jitterbug_vk` does not link Vulkan but opens the Vulkan loader when a context is made, so a program linking it still starts where Vulkan is missing. Under Emscripten, `jitterbug_vk` builds as a stub with the same header, target and functions whose `jb_vulkan` always fails with `JB_ERROR_UNSUPPORTED`, so one program links `jitterbug::vulkan` on every platform and uses `backend_fallback`.
- **Forced** (`backend_fallback = 0`, the default): the context is on that backend or `jb_create` fails — `JB_ERROR_UNSUPPORTED` when it cannot run here (no Vulkan loader, no device with Vulkan 1.2, `shaderInt64`, `timelineSemaphore` and a compute queue, a named device that is missing, ambiguous or unsuitable, a scale whose VRAM the device cannot hold, a driver that will not start, a `jitterbug_vk` of another release, or the Emscripten stub), `JB_ERROR_OUT_OF_MEMORY` when host or device memory runs out. It never falls back by itself.
- **Fallback** (`jb_config.backend_fallback = 1`): where the backend is unsupported, the context is made on the software backend with the same configuration, and the reason goes to the log. Running out of memory is still `JB_ERROR_OUT_OF_MEMORY`.
- `jb_config.backend_device` — `NULL` or `""` (the default) for the backend's own choice (on Vulkan, `JB_VULKAN_DEVICE` if set and non-empty, or automatic ranking only when both are unset/empty). Otherwise selects a Vulkan device (winning over `JB_VULKAN_DEVICE`): 32 hexadecimal digits in either case match `jb_vulkan_device.id` (an id shared by two devices is refused as ambiguous with `JB_ERROR_UNSUPPORTED`); else decimal digits alone match the device's `index` in the loader's list; else a case-sensitive substring matches the first device whose `name` contains it. Only that device is tried; missing, ambiguous or unsuitable devices fail with `JB_ERROR_UNSUPPORTED` (so `backend_fallback` applies). Ignored by the software backend; read only during `jb_create`.
- `jb_backend(jb)` — `JB_BACKEND_SOFTWARE` or `JB_BACKEND_VULKAN`: which backend the context got. It never changes during the context's life, `jb_set_scale` included.
- `jb_backend_name(jb)` — the backend as text for a log or a bug report: `"software"`, or `"Vulkan: "` and the device's name (such as `"Vulkan: AMD Radeon 610M (RADV GFX1036)"`).
- `jb_vulkan_devices(jb_vulkan_device *devices, int capacity, jb_result *result)` — enumerates the system's Vulkan devices in loader order into `jb_vulkan_device` structs (`name[256]`, 32-lowercase-hex-digit `id[33]` from `deviceUUID` or `""` below Vulkan 1.1, `index`, `type` from `JB_VULKAN_TYPE_OTHER`/`INTEGRATED`/`DISCRETE`/`VIRTUAL`/`CPU`, `vendor_id`, `device_id`, `usable`, `unusable` reason string, `max_scale` `1..8` or `0` when unusable, and `preferred` for the automatic-ranking winner). `usable` and `max_scale` describe driver-reported capabilities (no Vulkan device is created and no device memory is allocated), not a guarantee that `jb_create` will succeed (memory may still run short or a driver may refuse to start). Passing `devices == NULL` with `capacity == 0` counts devices; on success (`JB_OK`) returns the total count (including `0` when the system has no Vulkan devices; the count may exceed `capacity`), retrying a few times if the list grows mid-read. Returns `0` with `JB_ERROR_INVALID_ARGUMENT` when `capacity < 0` or `devices == NULL` with `capacity > 0` (native and Emscripten stub alike), `JB_ERROR_OUT_OF_MEMORY` on memory exhaustion, or `JB_ERROR_UNSUPPORTED` when no Vulkan loader/instance is available, when the device list never settles after retries (`VK_INCOMPLETE`), or on the Emscripten stub (for valid arguments). Opens the loader (`JB_VULKAN_LOADER`) and a temporary instance without validation (`JB_VULKAN_VALIDATION` is ignored), uses `malloc`, logs nothing and is thread-safe. Device `id`s are a best-effort saved preference: Vulkan does not promise `deviceUUID` stability across driver updates, and two rows may share an id (which then names neither); drop an unfound saved id (`backend_device = NULL` or `""`) so a non-empty `JB_VULKAN_DEVICE` (if set) or automatic ranking (when `JB_VULKAN_DEVICE` is unset or empty too) chooses the device.
- `jb_vulkan_context_device(const jb_context *jb, jb_vulkan_device *device)` — fills `*device` with the `jb_vulkan_device` a Vulkan context draws on (`usable` set, `index` as at creation, `preferred` set when it matches automatic ranking and `0` if another device could not be examined without allocating). Returns `JB_ERROR_INVALID_ARGUMENT` for `device == NULL` (both native and the Emscripten stub), and `JB_ERROR_UNSUPPORTED` for non-Vulkan contexts, mismatched releases, `jb == NULL`, or the Emscripten stub (with `device != NULL`). Makes no Vulkan call, so it still answers after device loss.
- `jb_vulkan_options` and `jb_vulkan_pipeline_cache(const jb_context *jb, void *data, size_t *size)` — pass a previously saved Vulkan pipeline cache blob via `jb_create_ex(&cfg, &vk_opts, &r)` to avoid repeating SPIR-V shader translation and speed up pipeline creation on platforms without a driver disk cache (such as iOS / MoltenVK), and read back the updated cache blob afterwards (`data == NULL` queries the byte size into `*size`; genuine caches from another driver or device are safely ignored by Vulkan).

```c
#include <jitterbug.h>
#include <jitterbug_vk.h>

jb_config cfg = {0};
jb_result result;
cfg.backend = jb_vulkan;     /* Vulkan, or JB_ERROR_UNSUPPORTED */
cfg.backend_fallback = 1;    /* or the software backend instead */
jb_context *jb = jb_create(&cfg, &result);
printf("drawing with %s\n", jb_backend_name(jb));
```

The Vulkan backend ranks usable devices as discrete GPU first, then integrated, virtual, CPU, and finally other (`JB_VULKAN_TYPE_OTHER`); ties go to the first usable device in loader order (`jb_vulkan_device.preferred`). Portability drivers (such as MoltenVK on macOS) are enumerated via `VK_KHR_portability_enumeration` when the loader offers it, and `VK_KHR_portability_subset` is enabled on devices that advertise it (with no subset features requested). Environment variables, read when a context is made, override defaults for development and support: `JB_VULKAN_DEVICE` (a 32-hex-digit device id, decimal index, or case-sensitive name substring, used when `jb_config.backend_device` is unset/empty; only that device is tried), `JB_VULKAN_VALIDATION=1` (Khronos' validation layer, messages to the log, or to `stderr` without one) and `JB_VULKAN_LOADER` (the Vulkan loader to open; authoritative, failing with no further loader search if it cannot be opened or lacks `vkGetInstanceProcAddr`, though `jb_config.backend_fallback = 1` still falls back to software on `JB_ERROR_UNSUPPORTED`). Without `JB_VULKAN_LOADER`, automatic search opens each candidate, skips and closes any library lacking `vkGetInstanceProcAddr` (logging `"not a Vulkan loader; passed over"`), and pins the first accepted loader — stopping the search once a library exports `vkGetInstanceProcAddr`, even if later Vulkan initialisation fails:

- **Linux / other Unix:** `libvulkan.so.1`, then `libvulkan.so`, then `JB_VULKAN_LOADER_DEFAULT` (if set at build time; the flake's native Vulkan-enabled packages name their own `vulkan-loader`, which is on no library path).
- **Windows:** `vulkan-1.dll` from `System32` alone (redirected to `SysWOW64` for a 32-bit process on 64-bit Windows; never the program's directory, the current directory or `PATH`), then `JB_VULKAN_LOADER_DEFAULT`.
- **macOS:** directory by directory — `@rpath/` (such as an app bundle's `Contents/Frameworks`; dyld also checks its `DYLD_LIBRARY_PATH` override first for any path), `/usr/local/lib/` (LunarG Vulkan SDK) and `/opt/homebrew/lib/` (Homebrew) — trying `libvulkan.1.dylib` then `libvulkan.dylib` in each (never the current working directory for these built-in candidates, unlike an explicit or compiled-in bare name); then `JB_VULKAN_LOADER_DEFAULT`; and finally `libMoltenVK.dylib` in the same three directories (opened directly when no loader is installed — it exports `vkGetInstanceProcAddr`, exposing its single device without layers, so `JB_VULKAN_VALIDATION=1` is unsupported there). On macOS, this search order was traced with `DYLD_PRINT_SEARCHING`; real LunarG SDK and Homebrew installs have not been verified directly ([docs/testing.md](testing.md#on-macos)).

Each context has its own Vulkan instance and device, so the threading contract above is unchanged; `jb_config.threads` and `jb_set_threads` set the requested worker count (including the calling thread as worker 0) for the Vulkan context's lazy CPU worker pool used by large mesh draws and eligible `jb_frame` widening runs (`1` keeps CPU geometry and widening on the calling thread while GPU raster work stays on Vulkan, `0` requests one per CPU up to 16, and results are identical for the same inputs and successful allocations).

- **Device loss:** a device that fails after creation (lost — for example when the driver resets a GPU whose work ran too long — or out of memory in a submission) is logged once and latched like any failure: from then on `jb_check` and a valid `jb_end_frame` return `JB_ERROR_DEVICE_LOST` whenever nothing else is latched. The context draws nothing more; its other calls stay harmless (reads give zeros, `jb_frame_depth` gives `+INFINITY`, `jb_frame_ids` gives `JB_DEBUG_ID_NONE`), `jb_set_scale`, `jb_set_depth_export` and a change of `jb_set_debug_ids` fail with `JB_ERROR_DEVICE_LOST`, and `jb_destroy` frees it. To go on drawing, make a new context. The software backend never fails this way.
- **Scales the device cannot hold:** `jb_set_scale` to a scale whose VRAM (or depth plane, when depth export or debug draw IDs are on) the device cannot hold (a limit, or the driver refusing it) is `JB_ERROR_UNSUPPORTED`; without memory it is `JB_ERROR_OUT_OF_MEMORY`. Either way the context keeps its old scale, picture and plane contents.
- **Zero the whole `jb_config`** (`= {0}` or `memset`) before setting fields: an indeterminate `backend` pointer is undefined behaviour.
- **Same release:** `jitterbug_vk` and `libjitterbug` must come from one release ([stability.md](stability.md#the-two-libraries)). Shared libraries of two releases refuse each other (`JB_ERROR_UNSUPPORTED`); static archives of two releases linked together cannot be told apart.

## Runtime switches

Header section: `Contexts` (`Drawing` for `jb_set_dither`, `Output` for `jb_set_depth_export`).

The renderer's runtime switches can be changed without recreating the context (15-bit colour, the 1024x512 VRAM model and back-to-front depth sorting have no switches in 0.100):

| Function | Config field | Default | At 1x | Above 1x |
|---|---|---|---|---|
| `jb_set_scale(jb, scale)` | `scale` | `1` | 1x VRAM | 2x–8x scaled picture beside 1x VRAM |
| `jb_set_threads(jb, n)` | `threads` | `0` (auto, up to 16) | Requested worker count `1–64` including the calling thread as worker 0 (at most `n - 1` OS threads started; clamped to `1` if `JB_THREADS=OFF`) for software rasterisation, large mesh draws (`>= 16` faces) and eligible `jb_frame` widening runs (at least two rows and 65,536 shown pixels on software or 1,048,576 on Vulkan, with multiple workers); on Vulkan contexts, sets the requested count for the lazily started CPU worker pool (grows on higher requests, caps active participation on lower ones); identical results for the same inputs and successful allocations | Same |
| `jb_set_precise_vertices(jb, on)` | `precise_vertices` | `0` (off) | No effect | Eligible polygons and lines (friendly 3D draws, cut vertices of clipped 2D polygons, and console-level vertices matching a recent GTE `RTPS`/`RTPT` projection) draw at sub-pixel positions; rectangles and unclipped friendly 2D vertices keep integer positions |
| `jb_set_perspective_correct(jb, on)` | `perspective_correct` | `0` (off) | Eligible textured triangles with vertex depths (friendly 3D faces, and console-level textured triangles whose vertices match recent GTE projections) draw perspective-correctly into 1x VRAM (no longer console output); friendly 2D vertices (which have no depth) and other textured triangles stay affine | Eligible textured triangles in the scaled picture. The separate exact 1x pass stays affine. With exact 1x off, read-back can reflect the scaled picture |
| `jb_set_dither(jb, on)` | — | `0` (off, as after GPU reset) | 4x4 dithering on shaded/modulated polygons and all lines | Affects 1x VRAM only; scaled pass never dithers |
| `jb_set_clut_cache(jb, on)` | `clut_cache_off` | on (`clut_cache_off = 0`) | Console CLUT cache on/off | Same |
| `jb_set_exact_1x(jb, on)` | — | `1` (on) | No effect | On (`1`): primitives rasterise into both 1x and scaled VRAMs. Off (`0`): primitives other than fills skip the 1x pass and resolve stale 1x tiles lazily by averaging scaled blocks on read-back, 4-/8-bit texture/CLUT reads, 24-bit scanout or `jb_set_scale` |
| `jb_set_widescreen(jb, on)` | `widescreen` | `0` (off) | Switches between `width` and 16:9 (`round(height * 16 / 9)`) next frame | Same |
| `jb_set_geometry(jb, mode)` | `geometry` | `JB_GEOMETRY_GTE` | `JB_GEOMETRY_GTE` or `JB_GEOMETRY_FLOAT` for friendly 3D draws | Same |
| `jb_set_frame_alpha(jb, mode)` | `frame_alpha` | `JB_FRAME_ALPHA_OPAQUE` (`0`) | `jb_frame` `A` bytes: `255` everywhere (`JB_FRAME_ALPHA_OPAQUE`) or from each pixel's VRAM mask bit (`JB_FRAME_ALPHA_MASK`); takes effect on the next `jb_frame`, rejects invalid modes with `JB_ERROR_INVALID_ARGUMENT` leaving the mode unchanged (same for `jb_config.frame_alpha`), persists across `GP1(00h)` and `jb_set_scale`, never allocates | Same (follows each scaled pixel's own mask bit) |
| `jb_set_depth_export(jb, on)` | — | `0` (off: nothing allocated) | A depth for every pixel `jb_frame` shows (`jb_frame_depth`), from the pass displayed: perspective-correct linear view depth, export only (no pixel changes) | Same, at the scaled picture's resolution |
| `jb_set_subdivision(jb, threshold)` | `subdivision` | `0` (off) | Cuts friendly mesh-face edges (`jb_draw_mesh`, `jb_draw_mesh_ex`) measured longer than the threshold (`8..1023` 1x pixels — projected length, or a view-space estimate when an end is nearer than the near plane — within the 4-halving depth cap and, on the GTE path, the 32-unit minimum span, so an edge can still remain longer) into smaller pieces in 1x VRAM (`0` = off; an invalid `jb_config.subdivision` makes `jb_create` fail with `JB_ERROR_INVALID_ARGUMENT`, whereas an invalid `jb_set_subdivision` call returns `JB_ERROR_INVALID_ARGUMENT` leaving the current threshold unchanged); applies to draws made after the call on both backends, with or without `perspective_correct`, persists across `GP1(00h)` and `jb_set_scale`, and does not affect the console level, 2D draws, billboards or 3D lines | Both (changes 1x VRAM and the scaled picture the same way) |

To enable `jb_set_widescreen(jb, 1)` at run time, reserve room for the wider buffers by setting `jb_config.widescreen = 1` at `jb_create`.

## Frames, layers and output

Header sections: `The frame`, `Output`.

- `jb_begin_frame(jb, clear_color)` — selects the back buffer (double-buffered in VRAM when two buffers fit, single-buffered for modes such as 640x480), sets the drawing area and offset, clears the back buffer to `clear_color` with mask bit `0`, resets the frame's record lists, sets the 2D layer to `JB_LAYER_OVERLAY`, and clears remembered GTE projections.
- `jb_set_layer(jb, layer)` — directs subsequent 2D draws to `JB_LAYER_BACKGROUND` (behind 3D) or `JB_LAYER_OVERLAY` (in front of 3D).
- `jb_end_frame(jb)` — flushes background draws (call order), 3D scene buckets (farthest to nearest, call order within each bucket), and overlay draws (call order), switches the display start (`GP1(05h)`), enables the display on the first frame, and returns and clears the sticky error.
- `jb_frame_size(jb, &w, &h)` — returns the frame dimensions in 1x pixels (useful for 2D layout across 4:3 and widescreen).
- `jb_frame(jb, &w, &h)` — scans out the display area at the current scale (draining queued Vulkan device work when the display is on; a disabled display returns black without a device read-back), and returns a pointer to tightly packed `R, G, B, A` bytes (the pointer stays valid until the next `jb_frame` or `jb_frame_save_png`, `GP1(00h)` or `jb_destroy`). To overlap building the next frame with Vulkan drawing and read-back instead, use [Frames in flight](#frames-in-flight) (`jb_frame_submit` / `jb_frame_get`), which returns these same bytes (while the backend stays healthy) without blocking on the submit. `R`, `G` and `B` do not depend on `jb_set_frame_alpha`; `A` follows the active mode (`jb_set_frame_alpha` takes effect on the next `jb_frame` and rejects any invalid mode with `JB_ERROR_INVALID_ARGUMENT` leaving the current mode unchanged, just as `jb_create` rejects an invalid `jb_config.frame_alpha`; `Output` in [include/jitterbug.h](../include/jitterbug.h)):
  - `JB_FRAME_ALPHA_OPAQUE` (default): `255` everywhere.
  - `JB_FRAME_ALPHA_MASK`: black with `A = 0` when the display is disabled (even in 24-bit mode); `255` on an enabled 24-bit display (which has no mask bit); otherwise `255` where the shown pixel's VRAM mask bit (bit 15) is set and `0` where it is clear. Above 1x, `A` follows each scaled pixel's own bit (for example, finer sloped edges). `A` is binary coverage (`0` or `255`), not blend opacity — semi-transparent primitives have already blended against VRAM.
  - **Friendly-level cutout recipe:** enable `JB_FRAME_ALPHA_MASK` (via `jb_config.frame_alpha` or `jb_set_frame_alpha`) on an enabled 15-bit display (`jb_set_mask` alone leaves output opaque; `jb_end_frame` enables the display on the first frame). Because `jb_begin_frame` clears with bit 15 off, calling `jb_set_mask(jb, 1, 0)` and leaving it on when `jb_end_frame` runs (recorded draws execute with the state active at `jb_end_frame`) gives `A = 255` on every drawn pixel and `A = 0` on untouched background. Even with mask-set off, semi-transparent texels (bit 15 set) and `jb_draw_text_blended` (whose palette entry has bit 15 set) still write bit 15 and appear with `A = 255`.

### Depth export

`jb_set_depth_export(jb, on)` and `jb_frame_depth(jb, &w, &h)` (header section `Output`; additive API with no `jb_config` field) give a host renderer a depth for every pixel `jb_frame` shows, so it can depth-test its own geometry against jitterbug's picture. It is export only: nothing reads depth while drawing, so draw order, VRAM and every pixel `jb_frame` returns are identical with it on or off, and off (the default) allocates nothing.

- **Values:** linear view-space depth, positive in front of the camera, for the host to convert through its own projection:
  - friendly-level 3D draws (meshes, billboards and 3D lines): world units on both geometry paths (`JB_GEOMETRY_GTE` interpolates from whole GTE `SZ` units — `z_far / 16384` world units or finer; `JB_GEOMETRY_FLOAT` keeps `1/256` of a GTE unit);
  - console-level polygons whose vertices match recent GTE projections (`jb_gte_begin_frame`; all three vertices of a triangle, or a quad as its two triangles, matched as `perspective_correct` matches them, whether or not `precise_vertices` or `perspective_correct` is on): GTE `SZ` units;
  - `0.0f` (in front of everything) for depthless drawing — friendly 2D draws in the overlay (`jb_draw_*`, sprites, text) and console rectangles, lines and unmatched polygons — so a HUD stays on top;
  - `+INFINITY` where nothing with a depth shows: the clear of `jb_begin_frame`, fills (`GP0(02h)`, `jb_vram_fill`), VRAM loads (`GP0(A0h)`) and copies (`GP0(80h)`), the friendly 2D background layer, pixels shown from outside the depth window, a disabled display and a failed device;
  - `0.0f` everywhere on an enabled 24-bit display (`GP1(08h)` bit 4), matching its opaque `A = 255` coverage.
- **Per-pixel rules:** the last primitive to draw a pixel wins in draw order. Pixels left untouched write no depth: mask-refused pixels (`jb_set_mask`), transparent `0x0000` texels and blended (semi-transparent) pixels; a semi-transparent primitive's opaque texels (bit 15 clear) write theirs. Depth is perspective-correct (`1/z` interpolated in screen space) whatever `jb_set_perspective_correct` says — exact every 8 scaled pixels along a row above 1x and every 4 at 1x, linear between, and exact at every pixel of a line — computed with integer arithmetic and integer binary32 conversion, bit-identical across thread counts and software vs Vulkan at 1x–8x. Above 1x it follows the scaled picture and its sub-pixel edges.
- **Coverage and storage:** a fixed VRAM window covering the frame buffers' columns (`w`, or `2w` when side by side, or the 16:9 width when `jb_config.widescreen` reserves it) by all 512 rows, at the active scale: `w * 512 * 4 * scale * scale` bytes (`640 KB` for 320 wide at 1x, `40 MB` at 8x). Console programs whose buffers sit elsewhere set `jb_config.width` and `height` to cover them. On Vulkan the plane lives in the palette pool's device-local buffer after scratch (so shaders keep four storage buffers); a plane whose pool buffer exceeds `maxStorageBufferRange` fails with `JB_ERROR_UNSUPPORTED`.
- **Lifecycle and errors:** primitives take the switch as it is when sent; friendly-frame records take it at `jb_end_frame`. Turning it on flushes queued work and fills the plane with `+INFINITY`; turning it off frees the plane and `jb_frame_depth`'s float buffer (invalidating its pointer). While [debug draw IDs](#debug-draw-ids) are on, the plane is theirs: `jb_set_depth_export` changes only the saved setting (which takes effect once debug IDs are turned off) and `jb_frame_depth` returns `NULL`. Persists across `GP1(00h)` (which keeps depths as it keeps VRAM) and `jb_set_scale`; a widescreen switch changes nothing. On `jb_set_depth_export`, errors leave the switch unchanged, except when the device fails during the change: `JB_ERROR_INVALID_ARGUMENT` (`jb == NULL`), `JB_ERROR_OUT_OF_MEMORY`, `JB_ERROR_UNSUPPORTED` (device limit or driver refusal), and `JB_ERROR_DEVICE_LOST` (during the change it can leave the switch changed: the error's detail says on or off); turning it off fails only on Vulkan, where the pool buffer is recreated without the plane. With depth export on, `jb_set_scale` allocates the new depth plane alongside scaled VRAM before changing anything (keeping the old scale, picture and depths on failure) and resets all depths to `+INFINITY` on success.
- **`jb_frame_depth(jb, &w, &h)`:** finishes queued work and reads the display area when called (call right after `jb_frame` for that frame), with the same dimensions, row order and wrapping as `jb_frame`. Returns `NULL` with `*w = *h = 0` when depth export is off, debug draw IDs are on (neither is an error) or `jb == NULL`, and `NULL` with `JB_ERROR_OUT_OF_MEMORY` latched for `jb_check` if its float buffer cannot be allocated (`width` and `height` may be `NULL`). The pointer stays valid until the next `jb_frame_depth`, `GP1(00h)`, `jb_set_depth_export(jb, 0)` or `jb_destroy`, allocated only when its buffer is too small for the frame or for the reserved size at the current scale.
#### Matching jitterbug's projection

Header section: `Scene geometry` (`jb_frame_projection`, `jb_projection`) in [include/jitterbug.h](../include/jitterbug.h).

To composite host 3D geometry against a friendly-level frame without copying jitterbug's camera and rasteriser rules by hand, call `jb_frame_projection(const jb_context *jb, jb_projection *out)`. It fills `jb_projection` with the ideal projection that friendly 3D draws made at that moment would use:

- **Matrices:** `view` (`jb_mat4_look_at` of the camera, `+x` right, `+y` up, looking down `-z`, clip `w = d = -z`), `proj` (view to clip space, OpenGL NDC `z` `-1..1`), and `proj_zo` (view to clip space, NDC `z` `0..1`), both column-major with each element computed in `double` and rounded to `float`. Both include the `+0.5` frame-pixel shift (`m[8] = -1 / frame_width`, `m[9] = 1 / frame_height`) between jitterbug's `(X / N, Y / N)` triangle-coverage samples and standard GPU pixel centres `(X + 0.5, Y + 0.5)`. The top edge of `jb_frame` is NDC `y = +1` (row `0`'s pixel centres lie at `1 - 1 / frame_height`, OpenGL orientation with row `0` at the top); in Vulkan (NDC `y` down), use a negative viewport height or negate `m[1]`, `m[5]`, `m[9]` and `m[13]`. A host that needs different near/far planes can replace `m[10]` and `m[14]`.
- **Camera and frame parameters:** `camera` (defaults applied), `geometry` (`JB_GEOMETRY_GTE` or `JB_GEOMETRY_FLOAT`), `width`/`height` (`jb_frame_size`, 1x pixels), `scale`, `frame_width`/`frame_height` (`width * scale`, `height * scale`), `subpixel` (`1` when `precise_vertices` is on and `scale > 1`, else `0`), `h` (projection distance in 1x pixels, rounded to a whole number on `JB_GEOMETRY_GTE`), `center_x`/`center_y` (`width / 2`, `height / 2`), `pixel_offset` (`0.5`), `clip_near`/`clip_far` (world units: `z_far` for far; on `JB_GEOMETRY_FLOAT`, `z_near * gte_scale` rounded to `float` then divided by `gte_scale`; on `JB_GEOMETRY_GTE`, `max(z_near, (floor(h / 2) + 1) / gte_scale)` where the GTE divide stops overflowing), and `gte_scale` (GTE units per world unit: the largest power of two up to `2^100` for which `z_far * scale <= 32767`).
- **Converting `jb_frame_depth` to window depth (0..1):** compute window depth from the active matrix's float `m[10]` and `m[14]` (so equal depths meet in exact arithmetic; GPU arithmetic and depth-buffer rounding can still decide near ties either way):
  - `d == +INFINITY` (nothing with a depth) or `d > clip_far`: write `1.0`.
  - `d == 0.0f` (in front of everything — overlay 2D draws such as a HUD): write `0.0`.
  - Otherwise: write `clamp(0.5 * (m[14] / d - m[10]) + 0.5, 0.0, 1.0)` for `proj`, or `clamp(m[14] / d - m[10], 0.0, 1.0)` for `proj_zo`.
  - **HUD ties (`LEQUAL` vs `LESS`):** under a `LEQUAL` depth test, a host fragment whose stored depth is `0.0` (at the near plane, or rounded/clamped to `0.0` by the GPU) draws over the HUD's `0.0f`. Use `LESS` where the HUD must win every tie.
- **When it holds and ideal vs rounded vertices:** `jb_frame_projection` reflects the context's state at the call (a frame drawn with two cameras has a projection for each; a widescreen toggle mid-frame takes effect on `jb_frame_size` and `jb_frame_projection` only after `jb_end_frame`; `scale` and `subpixel` take effect immediately here while frame records draw at `jb_end_frame`'s values). Call it once the frame's camera is set (or right after `jb_end_frame` if nothing changed since the draws) so it matches the camera, geometry path and frame settings of the captured depth. It assumes friendly-level scanout (not custom `GP1(05h)`/`GP1(08h)` overrides), does not depend on backend, threads, depth export, perspective-correct texturing, subdivision, dithering, model matrices, lights or fog, still returns `JB_OK` on a failed device (so a `JB_OK` return is not a device-health check), changes nothing, never allocates and never logs. The projection is ideal and does not model jitterbug's vertex quantisation (`1/256`-pixel rounding with `subpixel == 1`; whole 1x pixels or GTE `RTPS` integer truncation with `subpixel == 0`, and whole `SZ` or `1/256` GTE unit exported depths).
- **Errors (const exception):** zeroes `*out` (when non-`NULL`) and returns `JB_ERROR_INVALID_ARGUMENT` if `jb` or `out` is `NULL` or if the camera is one the active path's 3D draws refuse (tangent `0` in float; on GTE, `h` outside `1..65535` or `clip_near >= clip_far`), or `JB_ERROR_UNSUPPORTED` if `float` matrices cannot represent the projection (any non-finite matrix element; `m[0]` or `m[5]` zero or subnormal enough to move a point by more than `1/256` of a frame pixel across the frame; `clip_near` or `clip_far` mapped more than `1/4096` from window depth `0` or `1`; or `clip_near` underflowing to `0` in GTE units). **Because `jb` is `const`, failures are not latched by `jb_check` and leave `jb_error_string` unchanged** — check the returned `jb_result` directly, as an exception to jitterbug's usual latching rule.
- **Worked example:** [examples/raylib-settings](../examples/raylib-settings/README.md) (`examples/raylib-settings/composite.c`) composites animated raylib 3D shapes against `first-light` directly from `jb_frame_projection`.

## Saving frames as PNG

Header section: `Output` (`jb_frame_save_png`, `jb_png_write`) in [include/jitterbug.h](../include/jitterbug.h).

jitterbug includes its own dependency-free PNG encoder so frames and diagnostic images can be written without a window or external image library:

- **`jb_frame_save_png(jb, path)`** — uses the same scanout path as `jb_frame` (finishing queued work; any earlier `jb_frame` pointer becomes invalid) and writes the current display area at the active scale to `path` (creating or replacing it). Writes 8-bit `RGB` when `frame_alpha` is `JB_FRAME_ALPHA_OPAQUE`, or `RGBA` with `jb_frame`'s `A` channel when `JB_FRAME_ALPHA_MASK`. Working memory (~400 KB plus 4 bytes per pixel of image width) comes from the context's allocator and is freed before returning. Passing `jb == NULL` returns `JB_ERROR_INVALID_ARGUMENT` directly; with a non-null context, failures are latched by `jb_check` with `jb_error_string` detail naming `jb_frame_save_png` (including when the scanout pixel buffer runs out of memory): `JB_ERROR_INVALID_ARGUMENT` (`path == NULL`, or open/write/close failure — on a full disk `fflush`/`fclose` can fail and leave an incomplete file on disk), `JB_ERROR_OUT_OF_MEMORY` (no file created).
- **`jb_png_write(path, rgba, width, height, alpha)`** — writes any tightly packed `width x height` RGBA8 buffer with no context needed (`alpha != 0` writes `RGBA`; `alpha == 0` writes `RGB` without reading `A`), useful for contact sheets or false-colour `jb_frame_ids` maps. Working memory comes from `calloc`/`free`. Validates `path`/`rgba != NULL`, `width` and `height` in `1..65535`, and `width * height * 4` fitting in `size_t` (for 32-bit targets such as wasm32) before opening a file or allocating; returns `JB_ERROR_INVALID_ARGUMENT` or `JB_ERROR_OUT_OF_MEMORY` (with no context to latch into).
- **Deterministic bytes and container:** writes only the PNG signature, `IHDR`, `IDAT` chunks of at most 64 KiB each and `IEND` (no timestamps or text chunks), row filter `0`, and one zlib stream containing one fixed-Huffman deflate block (matching a pixel back, a row back and the last 3-byte hash match). Flat areas and repeated rows compress heavily; noise stays near raw size. For the same pixels, dimensions and channel count, the output bytes are identical across platforms, compilers, backends, scales and thread counts.
- **Paths:** passed directly to `fopen`. On Windows that uses the process's narrow (ANSI) code page rather than UTF-8 or wide paths; under Emscripten a filesystem must be mounted at `path` (`NODERAWFS` under Node, or `MEMFS`/`IDBFS` in a browser).

## Textures and VRAM placement

Header section: `Textures` (and `Helpers` for colour macros).

- `jb_texture_create(jb, &desc, &out)` — finds free space in VRAM (avoiding the display buffers and reserved regions), packs 4-, 8- or 15-bit texels into one texture page, uploads the texels and (for 4/8-bit) palette, clears the CLUT cache (`GP0(01h)`), and populates `jb_texture`.
- `jb_texture_destroy(jb, &tex)` — returns a placed texture's VRAM space to the placer. Draws do not check that a texture still exists: one made with a destroyed texture draws whatever its place in VRAM holds.
- `jb_palette_write(jb, &tex, first, count, colors)` — updates palette entries in place and sends `GP0(01h)` so the new colours take effect immediately even with the CLUT cache on.
- `jb_texture_write(jb, &tex, x, y, w, h, texels)` — updates a sub-rectangle of texels in place.
- `jb_vram_reserve(jb, x, y, w, h)` — permanently reserves a VRAM rectangle so the placer never puts friendly textures there (for custom render targets or manual VRAM layouts).
- `jb_palette_from_rgba(rgba, count, out)` — converts RGBA8 colours to 15-bit VRAM colours: alpha `0` becomes `0x0000` (`JB_TEXEL_TRANSPARENT`, never drawn), alpha `1..127` sets bit 15 (`JB_TEXEL_SEMI`, blends when the primitive blends), alpha `128..255` clears bit 15 except opaque black which becomes `0x8000` (`JB_TEXEL_BLACK`).

Set `jb_texture_desc.repeat = 1` for power-of-two textures (8..256 each way) that tile under the hardware texture window; friendly draws manage the texture window automatically and restore the console-level window at `jb_end_frame`.

## 2D drawing, sprites and text

Header sections: `2D drawing`, `Sprites and text`.

- `jb_draw_poly`, `jb_draw_line`, `jb_draw_polyline`, `jb_draw_rect` — record the same structs as `jb_prim_*` (`jb_poly`, `jb_line`, `jb_polyline`, `jb_rect`) into the current 2D layer, with positions in frame pixels of any `int` value. Primitives within the GPU's limits pass through unchanged; larger or off-screen ones are clipped and split into valid hardware pieces. Note that 2D quads in `jb_poly` use the GPU's Z vertex order (top-left, top-right, bottom-left, bottom-right), whereas 3D mesh quads in `jb_mesh_face` go anticlockwise around the face.
- `jb_draw_sprite(jb, &sprite)` — draws a texture or sub-rectangle at `(x, y)` with optional scaling, tint (`0` = `JB_NEUTRAL`, `JB_TINT_BLACK` = black), blend mode (`JB_BLEND_*`), `raw`, and `flip_x`/`flip_y`. 1:1 sprites emit a crisp hardware rectangle; scaled sprites emit a textured quad.
- `jb_draw_text(jb, x, y, color, text)`, `jb_draw_text_blended(jb, x, y, color, blend, text)` — draws ASCII text (with `\n` line breaks) in jitterbug's original 8x8 bitmap font. The font is placed into VRAM lazily on the first visible character drawn. `jb_text_size(text, &w, &h)` computes the pixel bounding box without a context.

## 3D scene geometry and drawing

Header sections: `Scene geometry`, `3D drawing`.

The friendly 3D world is right-handed with `+y` up, and the camera looks down `-z` in view space.

- **Deterministic float maths:** `jb_sinf`, `jb_cosf`, `jb_tanf`, `jb_vec3_dot`, `jb_vec3_cross`, `jb_vec3_normalize`, `jb_mat4_identity`, `jb_mat4_translate`, `jb_mat4_scale`, `jb_mat4_rotate_x/y/z`, `jb_mat4_mul`, `jb_mat4_trs`, `jb_mat4_look_at`, `jb_mat4_transform_point`. All avoid libm trigonometry so motion and transforms hash identically across platforms.
- **Scene state:** `jb_set_camera(jb, &cam)` (defaults: origin looking down `-z`, `fov_y = 60`, `z_near = 32`, `z_far = 4096`, optional explicit `projection` distance `H`), `jb_set_ambient(jb, color)` (defaults to full white so untextured/unlit setups are visible until lowered), `jb_set_light(jb, index, &light)` (up to 3 directional lights, `intensity` up to `7.99`), and `jb_set_fog(jb, color, start, end)` (depth cue linear in `1/z`).
- **3D draws:**
  - `jb_draw_mesh(jb, &mesh, &model)` and `jb_draw_mesh_ex(jb, &draw)` (adds `depth_bias`, per-draw `tint`, and per-draw `subdivision`: `0` inherits the context's current threshold — from `jb_config.subdivision` at creation or the latest `jb_set_subdivision` call — `JB_SUBDIVISION_OFF` (`-1`) disables subdivision for this draw, and `8..1023` sets this draw's own threshold in 1x pixels; any other value returns `JB_ERROR_INVALID_ARGUMENT`). Always zero the whole `jb_mesh_draw` struct (`= {0}`, a designated initialiser, or `memset`) before setting fields, just as for `jb_config`. Faces use `jb_mesh_face` (3 or 4 anticlockwise vertex indices) and `jb_material` (`texture`, `color`, `blend`, `unlit`, `raw`, `double_sided`).
  - `jb_draw_billboard(jb, &billboard)` — camera-facing textured or flat quad/rectangle with fog, `depth_bias` and optional world-space `sort_point` (see [Depth ordering and billboards](#depth-ordering-and-billboards)). Zero the whole `jb_billboard` struct (`= {0}`, a designated initialiser, or `memset`) before setting fields so `sort_point` starts `NULL`.
  - `jb_draw_line3d(jb, &line)` — Gouraud 3D line clipped at near/far planes and the frame, with fog and `depth_bias`.

In `JB_GEOMETRY_GTE` mode, unclipped faces go through the context's internal GTE arithmetic (without disturbing the user-facing `jb_gte_*` registers); in `JB_GEOMETRY_FLOAT` mode, the pipeline transforms positions in single-precision `float`, performs view-space calculations and clipping in `double`, and rounds to the same screen formats and depth buckets.

When subdivision is active (`jb_config.subdivision`, `jb_set_subdivision` or `jb_mesh_draw.subdivision`), mesh-face edges measured longer than the threshold in 1x pixels (projected length when both ends lie at or beyond the near plane, or a view-space estimate when an end is nearer) are cut in model space into smaller triangles and quads, within the limits (at most 4 halvings / 16 pieces per edge and 256 pieces per face, and on the GTE path only edges spanning at least 32 GTE input units on some axis, so an edge can still remain longer than the threshold), reducing affine texture wobble when `perspective_correct` is off. Faces of one draw sharing an edge (or across draws whose subdivision threshold, geometry mode, camera, model matrix and exact vertices match) get matching cuts with no T-junctions from mismatched cuts; draws that differ in threshold or geometry mode can mismatch. Subdivided faces are never back-face culled as a whole face (though a face or piece conservatively outside the view is rejected); single-sided pieces are culled by their own corners (or view-space orientation when clipped) while double-sided pieces skip facing culls, and every recorded piece goes into its face's ordering-table bucket (computed as for the face drawn double-sided, falling back to its clamped corner depths if the whole face is clipped away). See `3D drawing` ("Subdivided") in [include/jitterbug.h](../include/jitterbug.h) and [docs/design.md](design.md#automatic-polygon-subdivision).

### Depth ordering and billboards

Header section: `3D drawing` (`jb_billboard`) in [include/jitterbug.h](../include/jitterbug.h).

Friendly 3D draws are depth-sorted, not depth-tested, just as on the console. The scene has `jb_config.ot_size` buckets (default `1024`) over the camera's near-to-far range, flushed at `jb_end_frame` from farthest bucket to nearest and in call order within each bucket:

- **How each draw gets its bucket:** each vertex's depth is a whole number of GTE depth units rounded down (`SZ` on `JB_GEOMETRY_GTE`, the same floor of the unrounded depth on `JB_GEOMETRY_FLOAT`), on one shared bucket scale so switching geometry paths mid-frame preserves ordering — though the shared scale does not make GTE and float vertex depths identical (each path computes its own vertex depths). A **mesh face** is ordered by the average of its corners' depths (`AVSZ3`/`AVSZ4`-style: `OTZ = floor(12 * k * average / 4096)`, mapped linearly onto the buckets between the near and far planes' `OTZ`); **clipped polygons** sort on their resulting clipped vertices (a clipped quad's two triangles each sort on their own clipped vertices), a **3D line** sorts on its clipped endpoints' average, and a **billboard** sorts on its centre's single depth (unless `sort_point` is set).
- **The billboard-on-ground pitfall:** because a mesh face sorts by its corners' average while a billboard sorts by its centre, a billboard standing in the far half of a large ground face (for example grass tufts on 40-unit terrain quads) has a centre farther than the face's average depth, so it sorts behind the ground face and is painted over. Near a tie, whole-unit depth rounding and bucket quantisation flip the order from frame to frame as the camera moves, making billboards blink. On a real terrain scene with ~10,000 grass billboards, this produced noticeable blinking that required hand-made inspection tools to track down.

Two remedies are available:

1. **`depth_bias` (available since 0.1):** pull the billboard forward (negative `depth_bias`, in world units) by roughly the ground face's depth extent, applied only where the ground face faces the camera (pulling a billboard forward behind a crest causes its buried base to draw over the crest). Per-path rules differ slightly (`3D drawing` in [include/jitterbug.h](../include/jitterbug.h)):
   - On `JB_GEOMETRY_FLOAT`, `depth_bias` is added to each depth before rounding down, so a bias of any size orders the draw as if it were that much nearer or farther (negative biased depths count as they are in the average).
   - On `JB_GEOMETRY_GTE`, `depth_bias` is added to `OTZ` on its scale, rounded to the nearest (halves away from zero), as console code adds an offset — so a bias under half an `OTZ` step does nothing, and a bias that moves `OTZ` need not change the bucket.
2. **`jb_billboard.sort_point` (new in 0.7):** when non-`NULL`, the billboard is bucketed by the depth of that world-space point (clamped first to the near and far planes, then with `depth_bias` added), computed just as a mesh drawn in world coordinates (`model == NULL`) computes a vertex's depth:
   - On `JB_GEOMETRY_GTE`, for whole-number coordinates in `-32767..32767` that such a mesh's registers hold, by the GTE's own sum so `SZ` matches the mesh vertex exactly (otherwise in `double`, as for a centre).
   - On `JB_GEOMETRY_FLOAT`, in `float` (falling back to `double` if `float` overflows).
   - Because `sort_point` follows the mesh-vertex depth path rather than the centre path, passing `sort_point = &position` can round differently from `sort_point = NULL`; use `NULL` for the exact centre depth.
   - Only the bucket changes: drawing, culling, screen sizing, fog and exported depth (`jb_frame_depth`) still use `position` (the centre). A `sort_point` nearer than the near plane (including behind the eye) or beyond the far plane is clamped to that plane before `depth_bias` is applied and never culls the billboard; screen position plays no part (unlike a face corner cut at the guard band). Non-finite `sort_point` coordinates fail with `JB_ERROR_INVALID_ARGUMENT`.

**Facing-weighted ground-billboard heuristic:** draw the ground mesh before the billboards (so same-bucket ties draw billboards on top). Where the ground face faces the eye, pass the face's corner nearest the eye (by view depth) as `sort_point` so the billboard sorts no farther than the face's average. That guarantee holds for the corner nearest in the renderer's own rounded depths (`SZ` on `JB_GEOMETRY_GTE`, or `float` on `JB_GEOMETRY_FLOAT`): corners within a rounding of each other in float view depth can pick one a step farther, sorting behind the face, which a small negative `depth_bias` covers. Because a plain nearest corner would also pull tufts on a slope turning away behind a crest in front of a near bank, this heuristic blends `sort_point` back towards the billboard's centre as the face turns edge-on or away:

```text
k = smoothstep(0.04, 0.14, dot(n, normalize(eye - base)))
sort_point = centre + k * (corner - centre)
```

where `n` is the ground face's unit normal and `base` is the point the billboard stands on. Measured on the real ~10,000-billboard terrain scene over a 4-minute run at 30 fps (counting per-billboard single-frame visibility dips or pops of 100 pixels or more at 1x):

| Strategy | Visibility dips/pops (>= 100 px at 1x) | Notes |
|---|---:|---|
| Centre sorting (`sort_point == NULL`) | 177 | Far-half tufts disappear and blink |
| Hand-tuned `depth_bias` workaround | 60 | Needs per-scene tuning |
| Plain nearest corner | 1 | Buried bases draw over a near bank |
| Facing-weighted `sort_point` (heuristic above) | 33 | No crest or near-bank artefacts; the rest are billboards swapping with each other at tied depths |

```c
static float smoothstepf(float e0, float e1, float x)
{
    float t = (x - e0) / (e1 - e0);
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    return t * t * (3.0f - 2.0f * t);
}

/* Draw the ground mesh first, then each billboard standing on face (c0..c3). */
jb_vec3 sp = nearest_corner_by_view_depth(eye, target, c0, c1, c2, c3);
jb_vec3 to_eye = jb_vec3_normalize((jb_vec3){eye.x - base.x, eye.y - base.y, eye.z - base.z});
float k = smoothstepf(0.04f, 0.14f, jb_vec3_dot(face_normal, to_eye));
if (k < 1.0f) {
    sp.x = centre.x + k * (sp.x - centre.x);
    sp.y = centre.y + k * (sp.y - centre.y);
    sp.z = centre.z + k * (sp.z - centre.z);
}

jb_billboard tuft = {0};
tuft.position = centre;
tuft.width = 10.0f;
tuft.height = 14.0f;
tuft.tint = JB_RGB(230, 220, 60);
tuft.sort_point = &sp;
jb_draw_billboard(jb, &tuft);
```

See [examples/sort-debug](../examples/sort-debug/README.md) for a complete headless scene demonstrating centre sorting versus facing-weighted `sort_point` and inspecting the result with debug draw IDs.

## Debug draw IDs

Header section: `Debug draw IDs` in [include/jitterbug.h](../include/jitterbug.h).

Debug draw IDs record which friendly draw made the last eligible non-blended write to each pixel of a frame together with its sorting metadata, so you can see why one primitive drew over another without changing any pixel of the rendered picture (note that a semi-transparent draw blended over an opaque surface changes the visible colour without replacing the ID beneath, so the ID identifies the last non-blended write rather than necessarily the visible top draw). When off (the default), no plane or description table is allocated and no pixel changes (only a switch check per draw/record, a zero record ID write, and the debug metadata fields carried on frame records remain).

- **`jb_set_debug_ids(jb, on)`** — switches debug draw IDs on (any non-zero value) or off (`0`). Can only be changed between frames: calling it while a frame is begun — even with the same value as currently active — fails with `JB_ERROR_INVALID_ARGUMENT`, leaving the setting unchanged. Because IDs ride depth export's plane (writing a constant integer depth per record at exponent `0`, exact in IEEE 754 binary32 for every ID below `2^24`), they work identically on the software and Vulkan backends at every scale (`1x`–`8x`) and thread count, and follow depth export's VRAM window, memory footprint and `jb_set_scale` rules (a successful `jb_set_scale` clears the ID plane to `JB_DEBUG_ID_NONE` until redrawn; a failed `jb_set_scale` keeps the old scale and IDs). Turning debug IDs on creates (or resets) the plane to `JB_DEBUG_ID_NONE`; turning them off drops the plane, or re-creates it filled with `+INFINITY` if `jb_set_depth_export` is on. While debug IDs are on, `jb_frame_depth` returns `NULL` (not an error), and `jb_set_depth_export` updates only its saved setting to take effect once debug IDs are off. Fails with `JB_ERROR_OUT_OF_MEMORY`, `JB_ERROR_UNSUPPORTED` (device limit or driver refusal) or `JB_ERROR_DEVICE_LOST` as `jb_set_depth_export` does; if the device fails during the call after the plane was made or dropped, debug IDs are left switched and `jb_error_string` reports whether debug IDs are on or off (so flag, plane and error detail agree).
- **How IDs are assigned:** every friendly draw of a frame that records at least one primitive receives the next sequential ID `1, 2, ...` in call order — one ID per `jb_draw_poly`, `jb_draw_line`, `jb_draw_polyline`, `jb_draw_rect`, `jb_draw_sprite`, `jb_draw_text`, `jb_draw_text_blended`, `jb_draw_billboard` or `jb_draw_line3d` call, and one ID per face of `jb_draw_mesh` / `jb_draw_mesh_ex` in face order (all pieces and polygons of a clipped or subdivided face share its ID). Draws that record nothing (culled whole, off-screen, empty text, text with no visible glyphs, or dropped by a full frame) receive no ID, never allocate a description, and never fail for lack of description memory. A draw reserves room for its description only when its first record is about to be made (for text, after a visible glyph is found and before the bitmap font is placed into VRAM), failing cleanly with `JB_ERROR_OUT_OF_MEMORY` (latched; nothing recorded and VRAM untouched; a mesh draw stops at that face) if memory runs out. Since a frame holds at most `jb_config.max_primitives` records (`<= 2^22`), IDs never exceed binary32's exact integer range. Three special values appear in the ID frame:
  - `JB_DEBUG_ID_NONE` (`0`): no drawing primitive wrote the pixel (the clear of `jb_begin_frame`, fills, VRAM loads and copies, pixels outside the depth window, a disabled display, or a failed device).
  - `JB_DEBUG_ID_CONSOLE` (`0xFFFFFFFF`): a console-level drawing primitive (`jb_gp0`, `jb_prim_*`, `jb_ot_draw`), even drawn mid-frame, or an enabled 24-bit display (`GP1(08h)` bit 4).
  - `JB_DEBUG_ID_OTHER` (`0xFFFFFFFE`): a decoded friendly draw ID from an earlier frame shown outside the VRAM rectangle the last ended frame was drawn in (for example, the other double buffer exposed by a `GP1(08h)` display mode taller than the frame); only decoded friendly IDs outside that rectangle are remapped (`JB_DEBUG_ID_NONE` and `JB_DEBUG_ID_CONSOLE` stay unchanged), so earlier frame IDs are never confused with the current frame's draws of the same number.
- **Per-pixel write rule:** identical to depth export — the last eligible non-blended write to a pixel wins (not necessarily the visible top draw), while mask-kept pixels, transparent `0x0000` texels and semi-transparent blended pixels leave the ID beneath untouched (a semi-transparent primitive's opaque texels with bit 15 clear write their own ID).
- **`jb_frame_ids(jb, &w, &h)`** — finishes queued work and returns `w * h` `uint32_t` IDs matching `jb_frame`'s dimensions, row order and wrapping (call right after `jb_end_frame` and `jb_frame` for that frame). Returns `NULL` with `*w = *h = 0` when debug IDs are off (no error) or `jb == NULL`, and `NULL` with `JB_ERROR_OUT_OF_MEMORY` latched for `jb_check` on allocation failure (`width` and `height` may be `NULL`). The pointer stays valid until the next `jb_frame_ids`, `GP1(00h)`, `jb_set_debug_ids(jb, 0)` or `jb_destroy`. The IDs outlive their descriptions: look them up with `jb_debug_record` before the next `jb_end_frame`, after which an old ID may name another draw.
- **`jb_debug_label(jb, label)`** — copies `label` (`NULL` clears it) to tag subsequent friendly draws in the current frame; each `jb_begin_frame` starts with no label. Passing `jb == NULL` is invalid (`JB_ERROR_INVALID_ARGUMENT`). Otherwise it does nothing and returns `JB_OK` when debug IDs are off, so labels can stay in normal rendering code. With debug IDs on, it fails with `JB_ERROR_INVALID_ARGUMENT` if no frame is begun, and with `JB_ERROR_OUT_OF_MEMORY` (keeping the previous sticky label) if the copy cannot be allocated.
- **`jb_debug_record_count(jb)` and `jb_debug_record(jb, id, &out)`** — query the draws of the frame `jb_end_frame` ended last. `jb_debug_record_count` returns the last ID (`0` before the first ended frame with IDs on, when off, or for `jb == NULL`). `jb_debug_record` fills `jb_debug_draw`:
  - `id` — the draw ID itself.
  - `kind` — `JB_DEBUG_MESH_FACE`, `JB_DEBUG_BILLBOARD`, `JB_DEBUG_LINE3D` or `JB_DEBUG_2D`.
  - `label` — the label active at the draw, or `NULL` (valid until the next `jb_end_frame`, `jb_set_debug_ids(jb, 0)` or `jb_destroy`).
  - `bucket` — ordering-table bucket (`0..jb_config.ot_size - 1`, larger farther), or `-1` for 2D.
  - `otz` — the `OTZ` value before linear mapping onto buckets (including `depth_bias` on each path's rules), or `0` for 2D.
  - `depth_bias` — the draw's `depth_bias`, or `0` for 2D.
  - `face` — face index in the mesh, or `-1` for other draws.
  - `flags` — bitmask of `JB_DEBUG_CLIPPED` (a mesh face or piece drawn through the clipped path, or a 3D line cut at the near or far plane, the guard band, or clipped to the frame for spanning beyond the GPU's limits — a line within GPU limits that merely crosses the frame edge is clipped by the drawing area and not flagged, as for an exact mesh face), `JB_DEBUG_SUBDIVIDED` (a subdivided mesh face), `JB_DEBUG_SORT_POINT` (a billboard sorted by `sort_point`), and `JB_DEBUG_BUCKETS` (a face whose kept polygons went into more than one bucket, such as a clipped quad's two triangles; `bucket` and `otz` are then the first kept polygon's).
  - `layer` — `JB_LAYER_BACKGROUND` or `JB_LAYER_OVERLAY` for 2D draws, or `-1` for 3D draws.
  - `records` — number of frame primitive records the draw took.
  Errors (`jb` or `out` `NULL`, debug IDs off, or `id` not in `1..jb_debug_record_count(jb)`, including `JB_DEBUG_ID_NONE`, `JB_DEBUG_ID_CONSOLE` and `JB_DEBUG_ID_OTHER`) return `JB_ERROR_INVALID_ARGUMENT` (zeroing `*out` when `out` is non-`NULL`).

See [examples/sort-debug](../examples/sort-debug/README.md) for a headless program that writes false-colour `--ids` and `--buckets` PNG heatmaps and inspects individual pixels with `--at X,Y`.

## Frame statistics

Header section: `Frame statistics` (`jb_frame_stats`, `jb_stats`, `JB_STATS_RESULTS`) in [include/jitterbug.h](../include/jitterbug.h).

`jb_frame_stats(jb, &out)` reports what the friendly level did with the last ended frame's calls — how many draws succeeded or were refused, why items recorded nothing, and how much of the frame's record and bucket capacity was used — so automated tests and coding agents can diagnose missing geometry without watching a window.

- **Always on, fixed per-context storage, no pixel changes:** counting is always enabled (with debug draw IDs off or on), uses fixed per-context storage with no additional allocations, and never changes a pixel. Counts come solely from the calls and their geometry, so when the same operations succeed, the same calls produce identical counts across backends, scales (`1x`–`8x`), thread counts, and with `precise_vertices`, `perspective_correct`, dithering, CLUT cache, `frame_alpha`, depth export or debug draw IDs off or on (note that enabling debug draw IDs can introduce description-allocation `JB_ERROR_OUT_OF_MEMORY` failures if memory runs out). Settings that change geometry (`widescreen` width, geometry path, subdivision, camera) or cause calls to be refused change the counts accordingly.
- **Lifecycle and saturation:** counts apply **only inside a frame**. A successful `jb_begin_frame` resets every counter to `0`; calls until `jb_end_frame` accumulate in 64-bit counters and are published (each saturated at `INT_MAX`, including `frame`, never wrapping) when `jb_end_frame` finishes. Calls outside a frame (between frames, or on contexts that never begin a frame, console-level calls included) count nowhere. Calling `jb_frame_stats` mid-frame returns the previously ended frame's snapshot; before the first `jb_end_frame`, counts are `0` (`frame == 0`), `bucket_nearest` and `bucket_farthest` are `-1`, and `records_limit`/`buckets` reflect `jb_config`. Device loss changes none of this: calls are still counted and `device_lost == 1` indicates nothing recorded was drawn. Errors: `jb` or `out` `NULL` returns `JB_ERROR_INVALID_ARGUMENT` (zeroing `*out` when `out` is non-`NULL`; `out == NULL` is latched on `jb`).
- **New refusals only:** `refused` counts each new failure reported through the context's error path during the frame, even if another error is already latched by `jb_check`, each once, broken down by `jb_result` in `refused_results[JB_STATS_RESULTS]` (`JB_STATS_RESULTS == JB_ERROR_DEVICE_LOST + 1`, with `[JB_OK] == 0`); non-latching queries such as `jb_frame_projection` do not contribute. Re-reporting an earlier failure (`jb_check` or `jb_end_frame` returning the latched failure, or a failed device's passive `JB_ERROR_DEVICE_LOST`) is **not** counted; a call that fails with `JB_ERROR_DEVICE_LOST` itself (such as `jb_set_scale`) is counted. `first_refused_result`, `first_refused_function[48]` and `first_refused_detail[200]` record the first failure (`JB_OK` and `""` for none).
- **Items and unrecorded reasons:** each friendly 2D draw, billboard and 3D line call is one item, and each face of a mesh draw that gets as far as its faces is one item. An item that records at least one primitive counts as recorded (`draws_recorded` for calls, `faces_recorded` for mesh faces); an item that records nothing (and did not fail for another reason such as debug-description OOM or font OOM) is classified only when nothing was recorded and counts once under one of:
  - `culled_back` — mesh face facing away (including a face facing the eye in one output only that records nothing in that output);
  - `culled_near` — wholly nearer than the near plane (including behind the eye, and a 3D line rejected by the near plane);
  - `culled_far` — wholly beyond the far plane (including a 3D line rejected by the far plane);
  - `culled_outside` — wholly outside the frame or guard band (including a 3D line rejected by a guard-band plane and non-finite transformed 3D coordinates);
  - `empty` — zero-area polygon, zero-width/height rectangle, text with no inked glyph, or a polygon in the frame left out by clipping (a sliver thinner than a pixel where it is cut, a piece whose rounding leaves it no area, or the smaller of a primitive's two polygons where they overlap);
  - `dropped_full` — the frame hit `jb_config.max_primitives` on a record reservation before the item recorded its first primitive.
  When a clipped primitive records nothing, its polygon reasons (`culled_outside` vs `empty`) are judged at the positions clipping actually worked with (settled whole-pixel positions in the 1x pass and snapped seam vertices in the precise pass). A face with multiple reasons across triangles, subdivided pieces or passes takes the first in `culled_back`, `culled_near`, `culled_far`, `culled_outside`, `empty`.
- **Stopping at a full frame:** as in 0.7.0, filling the last slot succeeds; a draw stops with `JB_ERROR_OUT_OF_MEMORY` at its first failed record reservation. Already-recorded primitives remain and `jb_end_frame` renders that prefix; an item that recorded nothing before that failure counts as `dropped_full`, while a partially recorded draw increments both `draws_recorded` and `draws_refused` (and a mesh face that recorded at least one primitive before the failure counts as `faces_recorded`). In a mesh draw, mesh validation has already visited all faces up front and faces before the failed reservation can still be projected or culled; once a face hits a failed reservation, all remaining faces after it are counted as `dropped_full` without projection or clipping (so some may have been faces that would have been culled). A mesh draw stopped by any other failure counts its remaining faces nowhere.
- **Other fields in `jb_stats`:** `draws`, `draws_recorded`, `draws_refused`, `console_draws` (console-level drawing primitives issued during the frame: successful drawing `jb_prim_*` calls, completed fixed-length `jb_gp0` drawing commands — polygons, lines, rectangles — or the start of a GP0 polyline, and `jb_ot_draw` records, where a polyline is one record per segment; fills and VRAM transfers do not count), `faces`, `faces_recorded`, `faces_clipped`, `faces_subdivided`, `billboards_clipped` (recorded billboards whose quad was cut to the frame plus its 16-pixel margin, not every billboard crossing a frame edge; 1:1 rectangles never are), `lines3d_clipped`, `records` (`records_background + records_scene + records_overlay`), `records_limit`, `buckets`, `bucket_nearest` and `bucket_farthest` (`-1` if no scene records). As with every public struct, `jb_stats`'s layout is fixed from 1.0 ([stability.md](stability.md)).

## Frames in flight

Header section: `Frames in flight` (`jb_frame_submit`, `jb_frame_get`, `jb_frame_pending`, `jb_frame_ready`, `jb_frame_result`, `JB_FRAMES_IN_FLIGHT`, `JB_SUBMIT_DEPTH`, `JB_SUBMIT_IDS`) in [include/jitterbug.h](../include/jitterbug.h).

`jb_frame_submit` and `jb_frame_get` split `jb_frame` into two halves so a program can build the next frame while the Vulkan backend draws and reads back the one before. On Vulkan, synchronous `jb_frame` waits for the GPU to finish and read back before returning, leaving the GPU idle while the host builds the next frame; keeping up to `JB_FRAMES_IN_FLIGHT` (`2`) frames in flight lets CPU frame building and GPU drawing/read-back run at once. The API is opt-in and works on both friendly-level and console-level contexts: `jb_frame`, `jb_frame_depth`, `jb_frame_ids` and `jb_frame_stats` keep working unchanged whether frames are pending or not.

### The pipelined loop and draining

Submit each finished frame, and once `JB_FRAMES_IN_FLIGHT` (`2`) frames are pending, take the oldest one (`frame n - 1`) and present it while frame `n` runs on the GPU (the one-frame delay is a choice of this loop; a lone pending frame can be collected immediately):

```c
for (int tick = 0; tick < total_ticks; ++tick) {
    draw_scene(jb, tick);          /* jb_begin_frame .. jb_end_frame */
    if (jb_frame_submit(jb, 0) != JB_OK) {
        handle_error(jb);
        break;
    }

    if (jb_frame_pending(jb) == JB_FRAMES_IN_FLIGHT) {
        jb_frame_result f;
        if (jb_frame_get(jb, &f) != JB_OK || f.device_lost) {
            handle_error(jb);
            break;
        }
        present(f.rgba, f.width, f.height);   /* tick - 1 */
    }
}

/* Drain remaining pending frames when the loop stops or before a pause. */
while (jb_frame_pending(jb) > 0) {
    jb_frame_result f;
    if (jb_frame_get(jb, &f) != JB_OK || f.device_lost) {
        handle_error(jb);
        break;
    }
    present(f.rgba, f.width, f.height);
}
```

- **`jb_frame_submit(jb, flags)`:** snapshots what `jb_frame` would return at that moment — the display area, display mode, frame alpha mode and VRAM as left by everything sent before the call — plus `jb_frame_stats` and `jb_frame_projection` for settings at the submit. Pass `JB_SUBMIT_DEPTH` (`1`) to include `jb_frame_depth`'s floats (none, and no error, if depth export is off or debug IDs are on), or `JB_SUBMIT_IDS` (`2`) to include `jb_frame_ids`'s values (none, and no error, if debug IDs are off). While the backend stays healthy, nothing called afterwards — further drawing, VRAM writes, a new frame, `jb_set_scale` or any other switch — changes what was submitted (a later detected failure overrides pending pixels and any captured plane). On Vulkan it submits the read-back work and returns without waiting for that frame to finish (it can still wait on batch-ring backpressure if earlier submissions are still busy, or take the frame synchronously if the display is off or device memory or storage-buffer limits refuse a slot buffer). On the software backend it captures synchronously straight into the slot's host buffer during the call using its usual CPU rasterisation and worker threads (no extra copy; no speed-up). Errors, with nothing submitted: `JB_ERROR_INVALID_ARGUMENT` (`jb == NULL`, unknown flag bits, or `JB_FRAMES_IN_FLIGHT` frames already pending) or `JB_ERROR_OUT_OF_MEMORY` (host buffer allocation failed).
- **`jb_frame_get(jb, &out)`:** takes the oldest pending frame, waiting if the backend has not finished it, and fills `jb_frame_result`:
  - `rgba`, `width`, `height`: byte-for-byte identical to calling `jb_frame` at the submit while the backend stays healthy;
  - `depth`: as `jb_frame_depth` at the submit (same dimensions, while healthy), or `NULL`;
  - `ids`: as `jb_frame_ids` at the submit (while healthy), or `NULL`;
  - `stats`: pointer to `jb_frame_stats` as captured at the submit;
  - `projection`: pointer to `jb_frame_projection` for settings at the submit, or `NULL` if `jb_frame_projection` failed then;
  - `number`: 1-based wrapping `uint32_t` submission counter on this context (`1` for the first);
  - `device_lost`: `1` if the device had failed by the time the frame was taken, else `0`.
  Errors, with `*out` zeroed (when `out != NULL`): `JB_ERROR_INVALID_ARGUMENT` (`jb` or `out` `NULL`, or no frame pending).
- **`jb_frame_pending(jb)`:** returns the number of submitted frames not yet taken (`0..JB_FRAMES_IN_FLIGHT`; `0` for `jb == NULL`).
- **`jb_frame_ready(jb)`:** returns `0` for `jb == NULL` or an empty queue; with a frame pending, returns `1` for host-captured frames (including software and synchronous fallbacks), known backend failure, or finished device work, and `0` otherwise (including when device progress cannot be read). Never waits.

### Depth, projection and debug IDs in flight

- **Host 3D compositing:** pass `JB_SUBMIT_DEPTH` to `jb_frame_submit`. Because `jb_frame_result` carries `f.rgba`, `f.depth` and `f.projection` together from the exact submit moment (capturing camera, scale and widescreen settings *at submit*, so submit before changing the camera for the next frame), a host compositor uses `f.projection` directly rather than calling `jb_frame_projection(jb, ...)` later. If your host animates its own shapes by a frame or tick number, queue that tick alongside the submission so host shapes match the collected frame — see `examples/raylib-settings` (`--inflight`), which keeps `shown_frame` and `flying_frame` paired with the pending submission.
- **Debug draw IDs:** while the backend stays healthy, `f.ids` matches `jb_frame_ids` at the submit byte for byte (remapping previously recorded friendly IDs outside the last ended frame's rectangle to `JB_DEBUG_ID_OTHER`, while leaving `JB_DEBUG_ID_NONE` and `JB_DEBUG_ID_CONSOLE` as-is). However, `jb_debug_record` and `jb_debug_record_count` always describe the frame `jb_end_frame` ended *last*, which in a pipelined loop is already a newer frame by the time `jb_frame_get` returns. Collect and look up descriptions before the next `jb_end_frame` or disabling IDs, or copy the descriptions (including any labels) while that frame's table is current; `jb_frame_ids` is the synchronous alternative if you need IDs and descriptions immediately.

### What waits on Vulkan

On a healthy Vulkan device, actual synchronous device read-backs — `jb_frame` and `jb_frame_save_png` with the display on, `jb_frame_depth` and `jb_frame_ids` with an active plane on a shown 15-bit display, `jb_vram_read`, a completed `GP0(C0h)` command (whose transfer reads VRAM when issued; `jb_gpuread` only reads out those words), and partial-word paletted `jb_texture_write` calls — and settings switches that rebuild device buffers (`jb_set_scale` when it reaches buffer replacement; `jb_set_depth_export` and `jb_set_debug_ids` when they allocate, replace or drop the device plane — not same-value calls, early refusals, or `jb_set_depth_export` while debug IDs own the plane) drain all queued device work, pending frames included. Calls that skip a device copy do not guarantee a full drain, though submitting GPU work can still wait on batch-ring backpressure. After a full drain, `jb_frame_get` has no GPU execution left to wait for on already-pending frames (it still verifies marks and invalidates host-visible bytes; draining every frame removes the overlap). None of them takes, modifies or drops a pending frame, and each returns the state of the moment it was called. `jb_destroy` waits for the device and frees any pending frames.

### Device loss

On a failed device (`jb_check` or a valid `jb_end_frame` reports `JB_ERROR_DEVICE_LOST` once any earlier sticky error has been consumed):

- A valid `jb_frame_submit` with queue room and host memory succeeds (`JB_OK`), enqueuing a failed frame just as `jb_frame` returns a black frame; invalid flags, a full queue or host OOM still fail with their usual errors.
- Once the backend has failed — whether before the submit or while frames were in flight — **every** pending frame comes back from `jb_frame_get` with `JB_OK`, `device_lost = 1`, `rgba` black (`A` matching the frame's captured display and alpha mode), and `depth` `+INFINITY` or `ids` `JB_DEBUG_ID_NONE` only for whichever plane was actually captured (`NULL` otherwise), without waiting for or reading lost-device memory (even if that frame had already finished or been host-captured before the failure, because a lost Vulkan device's memory contents are undefined; captured `stats`, `projection` and `number` remain).
- `jb_frame_ready` returns `1` for any pending frame once the backend has failed (`0` when empty), because `jb_frame_get` waits for nothing.

Check `f.device_lost` (or `jb_check` / `jb_end_frame`) to detect loss and recreate the context.

### Pointer lifetime and memory

- **Pointer lifetime:** every pointer in `jb_frame_result` (`rgba`, `depth`, `ids`, `stats`, `projection`) belongs to the context and stays valid until the **next `jb_frame_get`** or **`jb_destroy`**. Calling `jb_frame_submit`, `jb_frame`, `jb_set_scale` or `GP1(00h)` does **not** invalidate the last `jb_frame_result` returned.
- **No allocation in `jb_frame_get`:** the context keeps `JB_FRAMES_IN_FLIGHT + 1` (`3`) rotating host buffer sets (one for the last frame returned and two for the up to two pending frames). `jb_frame_submit` grows a set's pixel and optional depth/ID buffers only when they are too small for the frame or for the reserved size at the current scale, and starts any workers for parallel widening. `jb_frame_get` never allocates. It widens on the workers available at collection, or on the calling thread alone.
- **Memory cost:** up to three RGBA8 buffers and three optional shared depth/ID buffers, sized per set to its retained high-water mark (including any reserved widescreen dimensions, kept until `jb_destroy`). At `320x240` `8x` with no larger reservation, one RGBA8 or auxiliary host buffer is `18.75 MiB` (`56.25 MiB` for three of one kind). On Vulkan, two slot read-back buffers grow separately in whole MiB (packed scaled 15-bit colour plus any copied depth/ID plane, or packed 1x 24-bit colour alone — e.g. `10 MiB` colour-only or `29 MiB` with depth/IDs for shown 15-bit `320x240` `8x`; 24-bit planes are synthesised on the host) and stay allocated until `jb_destroy`. When frames in flight are never used, none of this memory is allocated.

## Asset files

Header sections: `Textures` (texture files), `3D drawing` (mesh files). Formats are specified in [docs/formats.md](formats.md) and produced by the tools in [docs/tools.md](tools.md).

- **Textures (`.jbt`):**
  - `jb_texture_parse(jb, data, size, &desc, &palettes)` — validates a 2-byte-aligned `.jbt` buffer in place and fills a `jb_texture_desc` pointing into it, plus the count of animation palettes (for `jb_palette_write`).
  - `jb_texture_load_mem(jb, data, size, &out)` — validates and uploads into VRAM (any alignment, no allocation).
  - `jb_texture_load(jb, path, &out)` — reads a file (up to 64 MB) and loads it.
- **Meshes (`.jbm`):**
  - `jb_mesh_load_mem(jb, data, size, textures, texture_count, &out)` — validates a `.jbm` buffer, checks bound texture sizes against each slot, and allocates a `jb_mesh` from the context's allocator.
  - `jb_mesh_load(jb, path, textures, texture_count, &out)` — file convenience wrapper.
  - `jb_mesh_destroy(jb, &mesh)` — frees a loaded mesh (any remaining meshes are freed on `jb_destroy`).

## Console level: GP0/GP1, VRAM, primitives, ordering tables and GTE

Header sections: `The GPU's ports`, `VRAM`, `Drawing`, `The ordering table`, `Geometry`, `Helpers`.

For homebrew code, console-style pipelines, or exact hardware testing:

- **Ports:** `jb_gp0(jb, words, count)` (streamable word-by-word or in arbitrary chunks), `jb_gp1(jb, word)`, `jb_gpuread(jb)`, `jb_gpustat(jb)`. Word builder macros live in `Helpers` (`JB_GP0_*`, `JB_GP1_*`).
- **Display height.** With a `GP1(08h)` mode active, `GP1(07h)` sets the height to `Y2 - Y1` lines. Send the two commands in either order. A non-positive range uses 240 lines. Setting both mode bits 2 and 5 doubles the height, capped at 512 lines before scaling. For a 256-line PAL range, `JB_GP1_DISPLAY_MODE(320, 240)` gives 320x256 and `JB_GP1_DISPLAY_MODE(320, 480)` gives 320x512. `GP1(00h)` restores the configured dimensions and the default 240-line range.
- **VRAM transfers:** `jb_vram_load` (`GP0(A0h)`), `jb_vram_read` (`GP0(C0h)`), `jb_vram_fill` (`GP0(02h)`), `jb_vram_copy` (`GP0(80h)`). All four obey hardware VRAM wrapping; `jb_vram_load` and `jb_vram_copy` obey the mask settings (`jb_set_mask`), `jb_vram_fill` ignores mask settings and writes mask bit `0`, and `jb_vram_read` reads 1x VRAM without applying mask settings. Remember to send `JB_GP0_CLEAR_CACHE` (`GP0(01h)`) after rewriting a palette in place with `jb_vram_load` or `jb_vram_fill` while the CLUT cache is enabled.
- **Immediate primitives and GPU state:** `jb_prim_poly`, `jb_prim_line`, `jb_prim_polyline`, `jb_prim_rect`, plus `jb_set_draw_area`, `jb_set_draw_offset`, `jb_set_texture_window`, `jb_set_mask`, `jb_set_dither`. Arguments outside hardware bit ranges return `JB_ERROR_INVALID_ARGUMENT`.
- **Ordering table:** `jb_ot_create`, `jb_ot_destroy`, `jb_ot_clear`, `jb_ot_add_poly`, `jb_ot_add_line`, `jb_ot_add_polyline`, `jb_ot_add_rect`, `jb_ot_draw`. Draws buckets from highest to lowest, FIFO within each bucket. Destroy a table before its context.
- **GTE coprocessor:** `jb_gte_write`, `jb_gte_read`, `jb_gte_command` (all 22 documented `JB_GTE_*` commands, exact `FLAG` bits), `jb_gte_begin_frame` (clears remembered sub-pixel projections and depths for `precise_vertices`, `perspective_correct` and depth export). Convenience helpers: `jb_gte_set_matrix`, `jb_gte_set_vector`, `jb_gte_project`, `jb_gte_light`, `jb_gte_set_lights`, `jb_gte_set_light_directions`, pure `jb_gte_nclip` / `jb_gte_avsz3` / `jb_gte_avsz4`, and fixed-point maths `jb_isin`, `jb_icos`, `jb_gte_rotation_matrix`, `jb_gte_mul_matrix`, `jb_gte_mul_vector`.

## Known limits

Documented in [include/jitterbug.h](../include/jitterbug.h) (`Contexts`, `2D drawing`, `3D drawing`):

- **Column 1023 (and 1022 in GTE mode) on 1024-wide frames:** hardware polygon vertices stop at `1023` and the fill rule omits right edges, so polygons cannot fill column `1023` of a 1024-wide frame (lines and rectangles can). In GTE mode, a face with an edge lying on the right edge of the guard band at `x = 1023` also stops at column `1022`.
- **Sub-unit slivers:** when a polygon exceeds the GPU's limits and is clipped, a sliver less than about one unit wide where it crosses the clip rectangle may lose pixels or be dropped rather than fold over.
- **Extra records for cut polygons:** a clipped polygon with a vertex whose sub-pixel position is more than a pixel away from its whole-pixel position uses a second set of records for the precise-vertices pass (at any scale, because switches can change before `jb_end_frame`), which counts against `jb_config.max_primitives`.
- **GTE register bounds:** in `JB_GEOMETRY_GTE` mode, extreme fog sharpness (`DQA`/`DQB` overflow), tiny `z_far` below `H/2 + 1` GTE units, or mesh coordinates that overflow `int16_t` after view-scale folding are refused with a diagnostic naming the limit.
- **Automatic polygon subdivision limits:** separate draws meeting along a shared edge with different thresholds, different geometry modes (the float path has no 32-unit span rule), or one subdivided and one not can T-junction and crack; at whole-pixel positions, rounding can turn over pieces less than about 2 pixels thick so neighbours overlap by a pixel (far rarer with `precise_vertices`); on the GTE path, each new vertex rounds by up to half a GTE input unit on each axis, so very thin faces can still have a piece turned over and their outline moved; recorded subdivided pieces count against `jb_config.max_primitives` (a full frame returns `JB_ERROR_OUT_OF_MEMORY` and keeps what was recorded before); and a cut quad can interpolate colours and `u, v` differently from the GPU's single diagonal — any new centre (created only on a four-edge split) averages its four corners, while other split patterns use edge midpoints.
