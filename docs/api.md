# API tour

The public API lives in a single C99 header, [include/jitterbug.h](../include/jitterbug.h), which is also the complete reference; the optional Vulkan backend adds three functions (`jb_vulkan`, `jb_vulkan_devices`, `jb_vulkan_context_device`), `jb_vulkan_device` and `JB_VULKAN_TYPE_*` in its own header, [include/jitterbug_vk.h](../include/jitterbug_vk.h). Every symbol begins with `jb_` or `JB_`, the header compiles as strict C99 and C++11, and there is no global state.

This page groups the API by task and points to the matching section of [include/jitterbug.h](../include/jitterbug.h) for full parameter ranges, edge cases and error codes.

## Two levels of API

The library is organised in layers that share one context and one 1024x512 VRAM:

- **The friendly level** (`The frame`, `Textures`, `2D drawing`, `Sprites and text`, `Scene geometry`, `3D drawing`): manages double-buffered display areas, places textures and palettes in VRAM, records 2D layers and depth-sorted 3D draws, clips geometry against the near/far planes and the GPU's coordinate limits, and flushes everything at `jb_end_frame`. Most new programs start here.
- **The console level** (`The GPU's ports`, `VRAM`, `Drawing`, `The ordering table`, `Geometry`, `Helpers`): exposes the PlayStation GPU's GP0/GP1 command ports, raw VRAM transfers, unclipped primitives, explicit ordering tables and the fixed-point GTE coprocessor. Console-level calls execute immediately against VRAM and refuse values outside the hardware's bit widths.

Both levels work on the same `jb_context`. For example, [examples/demo](../examples/demo/README.md) draws its sky at the console level right after `jb_begin_frame` and everything else at the friendly level.

## Version and errors

Header section: `Results`.

- `JB_VERSION_MAJOR`, `JB_VERSION_MINOR`, `JB_VERSION_PATCH`, `JB_VERSION` — compile-time version macros (`0.7.0`).
- `jb_version()`, `jb_version_string()` — runtime version check.
- `jb_result` — `JB_OK`, `JB_ERROR_INVALID_ARGUMENT`, `JB_ERROR_OUT_OF_MEMORY`, `JB_ERROR_UNSUPPORTED`, `JB_ERROR_DEVICE_LOST` (the backend's device failed; see [Backends](#backends)). `jb_result_string(r)` gives a short constant string.
- `jb_error_string(jb)` — detail of the most recent failed call on `jb`.
- `jb_check(jb, &detail)` — sticky error. Every failing call on a context latches the *first* failure until `jb_check` or `jb_end_frame` consumes and clears it, so frame rendering code can draw unchecked and inspect `jb_end_frame(jb)` once at the end.

The library never aborts and never prints to `stdout` or `stderr`; diagnostics go only to `jb_config.log` if provided.

## Contexts, memory and threading

Header section: `Contexts`.

- `jb_create(const jb_config *config, jb_result *result)` — allocates and resets a context (`config == NULL` selects all defaults: the software backend, 1x scale, 320x240 display, auto thread count, console options on/off as on hardware, GTE geometry path, 8192 frame primitive records, 1024 ordering-table buckets).
- `jb_destroy(jb_context *jb)` — joins worker threads and frees all context memory.
- **Custom allocator and logging:** pass `alloc`/`free`/`alloc_user` and `log`/`log_user` in `jb_config`. After warm-up (first `jb_begin_frame` and first `jb_frame` at a given scale/size), drawing a frame makes no allocations.
- **Threading contract:** use a single `jb_context` from one thread at a time. Distinct contexts are completely independent and may run concurrently on different threads. Internal rasterisation worker threads are hidden inside calls and never invoke user callbacks.

## Backends

Header sections: `Contexts` in [include/jitterbug.h](../include/jitterbug.h), and [include/jitterbug_vk.h](../include/jitterbug_vk.h).

A context draws with the software backend (on the CPU) unless it is made with another. The Vulkan backend lives in a separate library, `jitterbug_vk`, which draws exactly the same pixels on a GPU, at every scale and with every option; every call behaves the same on either backend.

- `jb_config.backend` — `NULL` (the default) for the software backend, or a backend library's entry point: `jb_vulkan` from `jitterbug_vk.h`. The program links that library (CMake: `find_package(jitterbug 0.7 REQUIRED COMPONENTS vulkan)` and `jitterbug::vulkan`; pkg-config: `jitterbug_vk`); `libjitterbug` itself never loads or links it, and `jitterbug_vk` does not link Vulkan but opens the Vulkan loader when a context is made, so a program linking it still starts where Vulkan is missing. Under Emscripten, `jitterbug_vk` builds as a stub with the same header, target and functions whose `jb_vulkan` always fails with `JB_ERROR_UNSUPPORTED`, so one program links `jitterbug::vulkan` on every platform and uses `backend_fallback`.
- **Forced** (`backend_fallback = 0`, the default): the context is on that backend or `jb_create` fails — `JB_ERROR_UNSUPPORTED` when it cannot run here (no Vulkan loader, no device with Vulkan 1.2, `shaderInt64`, `timelineSemaphore` and a compute queue, a named device that is missing, ambiguous or unsuitable, a scale whose VRAM the device cannot hold, a driver that will not start, a `jitterbug_vk` of another release, or the Emscripten stub), `JB_ERROR_OUT_OF_MEMORY` when host or device memory runs out. It never falls back by itself.
- **Fallback** (`jb_config.backend_fallback = 1`): where the backend is unsupported, the context is made on the software backend with the same configuration, and the reason goes to the log. Running out of memory is still `JB_ERROR_OUT_OF_MEMORY`.
- `jb_config.backend_device` — `NULL` or `""` (the default) for the backend's own choice (on Vulkan, `JB_VULKAN_DEVICE` if set and non-empty, or automatic ranking only when both are unset/empty). Otherwise selects a Vulkan device (winning over `JB_VULKAN_DEVICE`): 32 hexadecimal digits in either case match `jb_vulkan_device.id` (an id shared by two devices is refused as ambiguous with `JB_ERROR_UNSUPPORTED`); else decimal digits alone match the device's `index` in the loader's list; else a case-sensitive substring matches the first device whose `name` contains it. Only that device is tried; missing, ambiguous or unsuitable devices fail with `JB_ERROR_UNSUPPORTED` (so `backend_fallback` applies). Ignored by the software backend; read only during `jb_create`.
- `jb_backend(jb)` — `JB_BACKEND_SOFTWARE` or `JB_BACKEND_VULKAN`: which backend the context got. It never changes during the context's life, `jb_set_scale` included.
- `jb_backend_name(jb)` — the backend as text for a log or a bug report: `"software"`, or `"Vulkan: "` and the device's name (such as `"Vulkan: AMD Radeon 610M (RADV GFX1036)"`).
- `jb_vulkan_devices(jb_vulkan_device *devices, int capacity, jb_result *result)` — enumerates the system's Vulkan devices in loader order into `jb_vulkan_device` structs (`name[256]`, 32-lowercase-hex-digit `id[33]` from `deviceUUID` or `""` below Vulkan 1.1, `index`, `type` from `JB_VULKAN_TYPE_OTHER`/`INTEGRATED`/`DISCRETE`/`VIRTUAL`/`CPU`, `vendor_id`, `device_id`, `usable`, `unusable` reason string, `max_scale` `1..8` or `0` when unusable, and `preferred` for the automatic-ranking winner). `usable` and `max_scale` describe driver-reported capabilities (no Vulkan device is created and no device memory is allocated), not a guarantee that `jb_create` will succeed (memory may still run short or a driver may refuse to start). Passing `devices == NULL` with `capacity == 0` counts devices; on success (`JB_OK`) returns the total count (including `0` when the system has no Vulkan devices; the count may exceed `capacity`), retrying a few times if the list grows mid-read. Returns `0` with `JB_ERROR_INVALID_ARGUMENT` when `capacity < 0` or `devices == NULL` with `capacity > 0` (native and Emscripten stub alike), `JB_ERROR_OUT_OF_MEMORY` on memory exhaustion, or `JB_ERROR_UNSUPPORTED` when no Vulkan loader/instance is available, when the device list never settles after retries (`VK_INCOMPLETE`), or on the Emscripten stub (for valid arguments). Opens the loader (`JB_VULKAN_LOADER`) and a temporary instance without validation (`JB_VULKAN_VALIDATION` is ignored), uses `malloc`, logs nothing and is thread-safe. Device `id`s are a best-effort saved preference: Vulkan does not promise `deviceUUID` stability across driver updates, and two rows may share an id (which then names neither); drop an unfound saved id (`backend_device = NULL` or `""`) so a non-empty `JB_VULKAN_DEVICE` (if set) or automatic ranking (when `JB_VULKAN_DEVICE` is unset or empty too) chooses the device.
- `jb_vulkan_context_device(const jb_context *jb, jb_vulkan_device *device)` — fills `*device` with the `jb_vulkan_device` a Vulkan context draws on (`usable` set, `index` as at creation, `preferred` set when it matches automatic ranking and `0` if another device could not be examined without allocating). Returns `JB_ERROR_INVALID_ARGUMENT` for `device == NULL` (both native and the Emscripten stub), and `JB_ERROR_UNSUPPORTED` for non-Vulkan contexts, mismatched releases, `jb == NULL`, or the Emscripten stub (with `device != NULL`). Makes no Vulkan call, so it still answers after device loss.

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

The Vulkan backend ranks usable devices as discrete GPU first, then integrated, virtual, CPU, and finally other (`JB_VULKAN_TYPE_OTHER`); ties go to the first usable device in loader order (`jb_vulkan_device.preferred`). Environment variables, read when a context is made, override defaults for development and support: `JB_VULKAN_DEVICE` (a 32-hex-digit device id, decimal index, or case-sensitive name substring, used when `jb_config.backend_device` is unset/empty; only that device is tried), `JB_VULKAN_VALIDATION=1` (Khronos' validation layer, messages to the log) and `JB_VULKAN_LOADER` (the Vulkan loader to open). Without `JB_VULKAN_LOADER` the platform's loader names are tried, then the one the build was given (CMake `JB_VULKAN_LOADER_DEFAULT`; the flake's packages name their own `vulkan-loader`, which is on no library path). Each context has its own Vulkan instance and device, so the threading contract above is unchanged.

- **Device loss:** a device that fails after creation (lost — for example when the driver resets a GPU whose work ran too long — or out of memory in a submission) is logged once and latched like any failure: from then on `jb_check` and `jb_end_frame` return `JB_ERROR_DEVICE_LOST` whenever nothing else is latched. The context draws nothing more; its other calls stay harmless (reads give zeros, `jb_frame_depth` gives `+INFINITY`, `jb_frame_ids` gives `JB_DEBUG_ID_NONE`), `jb_set_scale`, `jb_set_depth_export` and `jb_set_debug_ids` fail with `JB_ERROR_DEVICE_LOST`, and `jb_destroy` frees it. To go on drawing, make a new context. The software backend never fails this way.
- **Scales the device cannot hold:** `jb_set_scale` to a scale whose VRAM (or depth plane, when depth export or debug draw IDs are on) the device cannot hold (a limit, or the driver refusing it) is `JB_ERROR_UNSUPPORTED`; without memory it is `JB_ERROR_OUT_OF_MEMORY`. Either way the context keeps its old scale, picture and plane contents.
- **Zero the whole `jb_config`** (`= {0}` or `memset`) before setting fields: `jb_config` grows at its end between releases, and an indeterminate `backend` pointer is undefined behaviour.
- **Same release:** `jitterbug_vk` and `libjitterbug` must come from one release. Shared libraries of two releases are told apart (`JB_ERROR_UNSUPPORTED`, logged); static archives of two releases linked together cannot be.

## Runtime switches

Header section: `Contexts` (`Drawing` for `jb_set_dither`, `Output` for `jb_set_depth_export`).

The renderer's runtime switches can be changed without recreating the context (15-bit colour, the 1024x512 VRAM model and back-to-front depth sorting have no switches in 0.7):

| Function | Config field | Default | At 1x | Above 1x |
|---|---|---|---|---|
| `jb_set_scale(jb, scale)` | `scale` | `1` | 1x VRAM | 2x–8x scaled picture beside 1x VRAM |
| `jb_set_threads(jb, n)` | `threads` | `0` (auto, up to 16) | 1–64 threads (clamped to 1 if `JB_THREADS=OFF`) | Same |
| `jb_set_precise_vertices(jb, on)` | `precise_vertices` | `0` (off) | No effect | Eligible polygons and lines (friendly 3D draws, cut vertices of clipped 2D polygons, and console-level vertices matching a recent GTE `RTPS`/`RTPT` projection) draw at sub-pixel positions; rectangles and unclipped friendly 2D vertices keep integer positions |
| `jb_set_perspective_correct(jb, on)` | `perspective_correct` | `0` (off) | Eligible textured triangles with vertex depths (friendly 3D faces, and console-level textured triangles whose vertices match recent GTE projections) draw perspective-correctly into 1x VRAM (no longer console output); friendly 2D vertices (which have no depth) and other textured triangles stay affine | Scaled picture only for eligible textured triangles (1x VRAM stays affine) |
| `jb_set_dither(jb, on)` | — | `0` (off, as after GPU reset) | 4x4 dithering on shaded/modulated polygons and all lines | Affects 1x VRAM only; scaled pass never dithers |
| `jb_set_clut_cache(jb, on)` | `clut_cache_off` | on (`clut_cache_off = 0`) | Console CLUT cache on/off | Same |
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
- `jb_frame(jb, &w, &h)` — waits for pending work, scans out the display area at the current scale, and returns a pointer to tightly packed `R, G, B, A` bytes (the pointer stays valid until the next `jb_frame`, `GP1(00h)` or `jb_destroy`). `R`, `G` and `B` do not depend on `jb_set_frame_alpha`; `A` follows the active mode (`jb_set_frame_alpha` takes effect on the next `jb_frame` and rejects any invalid mode with `JB_ERROR_INVALID_ARGUMENT` leaving the current mode unchanged, just as `jb_create` rejects an invalid `jb_config.frame_alpha`; `Output` in [include/jitterbug.h](../include/jitterbug.h)):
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
- **Lifecycle and errors:** primitives take the switch as it is when sent; friendly-frame records take it at `jb_end_frame`. Turning it on flushes queued work and fills the plane with `+INFINITY`; turning it off frees the plane and `jb_frame_depth`'s float buffer (invalidating its pointer). While [debug draw IDs](#debug-draw-ids) are on, the plane is theirs: `jb_set_depth_export` changes only the saved setting (which takes effect once debug IDs are turned off) and `jb_frame_depth` returns `NULL`. Persists across `GP1(00h)` (which keeps depths as it keeps VRAM) and `jb_set_scale`; a widescreen switch changes nothing. On `jb_set_depth_export`, errors leave the switch unchanged: `JB_ERROR_INVALID_ARGUMENT` (`jb == NULL`), `JB_ERROR_OUT_OF_MEMORY`, `JB_ERROR_UNSUPPORTED` (device limit or driver refusal), and `JB_ERROR_DEVICE_LOST` (including loss during the call); turning it off fails only on Vulkan, where the pool buffer is recreated without the plane. With depth export on, `jb_set_scale` allocates the new depth plane alongside scaled VRAM before changing anything (keeping the old scale, picture and depths on failure) and resets all depths to `+INFINITY` on success.
- **`jb_frame_depth(jb, &w, &h)`:** finishes queued work and reads the display area when called (call right after `jb_frame` for that frame), with the same dimensions, row order and wrapping as `jb_frame`. Returns `NULL` with `*w = *h = 0` when depth export is off, debug draw IDs are on (neither is an error) or `jb == NULL`, and `NULL` with `JB_ERROR_OUT_OF_MEMORY` if its float buffer cannot be allocated (`width` and `height` may be `NULL`). The pointer stays valid until the next `jb_frame_depth`, `GP1(00h)`, `jb_set_depth_export(jb, 0)` or `jb_destroy`, allocating only when a frame exceeds previous or reserved size.
- **Matching jitterbug's projection:** to composite 3D geometry against a friendly-level frame, build the host camera to match `src/geom/pipeline.c` and the rasteriser's pixel centres:
  - **View space and 1x projection:** apply `jb_set_camera`'s defaults first (zero `eye`/`target`, zero `up`, `fov_y`, `z_near`, `z_far`; see `Scene geometry` in [include/jitterbug.h](../include/jitterbug.h)). View space is `jb_mat4_look_at(eye, target, up)` (`+x` right, `+y` up, looking down `-z`), with view depth `d = -z` positive in front of the camera. For a 1x frame of `w x h` square pixels (`jb_frame_size`, assuming normal friendly-level scanout rather than a custom `GP1(08h)` display mode — see `The frame` in [include/jitterbug.h](../include/jitterbug.h); e.g. `427 x 240` in widescreen, `y` down), view-space `(x, y, -d)` maps to `px = w / 2 + H · x / d`, `py = h / 2 − H · y / d`. The projection distance `H` (in 1x pixels) is `camera.projection` when `> 0`, otherwise `(float)h * 0.5f / t` with `float t = jb_tanf((fov_y * 0.017453292f) * 0.5f)` (only the quotient is retried in `double` if `float` overflows; a zero `t` is rejected). On `JB_GEOMETRY_GTE`, `H` is rounded to the nearest integer (halves away from zero, matching the GTE's `H` register; draws require `1 <= H <= 65535` and the effective near plane strictly before `z_far`).
  - **Pixel sampling and the half-pixel term:** at scale `N` (`1`–`8`), jitterbug samples frame pixel `(X, Y)` at 1x position `(X / N, Y / N)` for triangle coverage (scaled affine colours and texture coordinates use `X / N + 1/(2N) − 1/2`; `src/soft/raster.c`, `src/soft/raster_hires.c`, `src/raster/setup.c`, `src/vk/shaders/scaled.glsl`), whereas hosts using standard single-sample pixel centres (OpenGL, Vulkan, Direct3D 10+) sample pixel `(X, Y)` at `(X + 1/2, Y + 1/2)`. A host targeting a `W x Ht` frame (`W = N · w`, `Ht = N · h`) therefore maps `(px, py)` to window coordinates `(N · px + 1/2, N · py + 1/2)` (y down) — a `+1/2` frame-pixel shift at every scale (including `1x`). In a column-major OpenGL-style clip projection (`y` up, NDC `[-1, 1]`), that adds `-1 / W` to the `z` column of `x` (`m[8]`) and `+1 / Ht` to the `z` column of `y` (`m[9]`).
  - **Effective near plane on the GTE path:** `JB_GEOMETRY_GTE` scales view space by `sc`, the largest power of two up to `2^100` with `z_far * sc <= 32767` (`sc = 4` for the default `z_far = 4096`). Because the GTE's divide overflows at depth `<= H / 2`, the GTE path clips at `max(z_near * sc, floor(H / 2) + 1)` GTE units — i.e., `max(z_near, (floor(H / 2) + 1) / sc)` in world units (`32.25` world units for `H = 256` with default `z_near = 32, z_far = 4096`; for a 240-pixel-high frame at `60°`, `H = 208` gives a divide minimum of `26.25`, so the effective near plane stays `z_near = 32`). `JB_GEOMETRY_FLOAT` clips at `z_near` directly. A host that must match GTE clipping too uses that effective near plane in its projection and the same projection when converting `jb_frame_depth` to `gl_FragDepth`.
  - **Quantisation and worked example:** these matrices match jitterbug's ideal projection and sample centres, not vertex quantisation (integer 1x vertices always at `1x` and whenever `precise_vertices` is off, `1/256`-pixel sub-pixel vertices above `1x` with `precise_vertices` on, and whole GTE `SZ` vertex depths); where quantisation shifts a surface slightly, the depth test follows jitterbug's exported depths. See [examples/raylib-settings/README.md](../examples/raylib-settings/README.md) (`examples/raylib-settings/composite.c`, `rs_view_make`) for a worked example of the ideal projection and depth conversion for that scene (it uses the camera's own near/far planes rather than GTE near clipping and omits the `double` fallback for extreme `fov_y`).

## Textures and VRAM placement

Header section: `Textures` (and `Helpers` for colour macros).

- `jb_texture_create(jb, &desc, &out)` — finds free space in VRAM (avoiding the display buffers and reserved regions), packs 4-, 8- or 15-bit texels into one texture page, uploads the texels and (for 4/8-bit) palette, clears the CLUT cache (`GP0(01h)`), and populates `jb_texture`.
- `jb_texture_destroy(jb, &tex)` — returns a placed texture's VRAM space to the placer.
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
  - `jb_draw_mesh(jb, &mesh, &model)` and `jb_draw_mesh_ex(jb, &draw)` (adds `depth_bias`, per-draw `tint`, and per-draw `subdivision`: `0` inherits the context's current threshold — from `jb_config.subdivision` at creation or the latest `jb_set_subdivision` call — `JB_SUBDIVISION_OFF` (`-1`) disables subdivision for this draw, and `8..1023` sets this draw's own threshold in 1x pixels; any other value returns `JB_ERROR_INVALID_ARGUMENT`). Always zero the whole `jb_mesh_draw` struct (`= {0}`, a designated initialiser, or `memset`) before setting fields, just as for `jb_config`: it grows at its end between releases. Faces use `jb_mesh_face` (3 or 4 anticlockwise vertex indices) and `jb_material` (`texture`, `color`, `blend`, `unlit`, `raw`, `double_sided`).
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
- **`jb_frame_ids(jb, &w, &h)`** — finishes queued work and returns `w * h` `uint32_t` IDs matching `jb_frame`'s dimensions, row order and wrapping (call right after `jb_end_frame` and `jb_frame` for that frame). Returns `NULL` with `*w = *h = 0` when debug IDs are off (no error) or `jb == NULL`, and `NULL` with `JB_ERROR_OUT_OF_MEMORY` on allocation failure (`width` and `height` may be `NULL`). The pointer stays valid until the next `jb_frame_ids`, `GP1(00h)`, `jb_set_debug_ids(jb, 0)` or `jb_destroy`.
- **`jb_debug_label(jb, label)`** — copies `label` (`NULL` clears it) to tag subsequent friendly draws in the current frame; each `jb_begin_frame` starts with no label. Passing `jb == NULL` is invalid (`JB_ERROR_INVALID_ARGUMENT`). Otherwise it does nothing and returns `JB_OK` when debug IDs are off, so labels can stay in normal rendering code. With debug IDs on, it fails with `JB_ERROR_INVALID_ARGUMENT` if no frame is begun, and with `JB_ERROR_OUT_OF_MEMORY` (keeping the previous sticky label) if the copy cannot be allocated.
- **`jb_debug_record_count(jb)` and `jb_debug_record(jb, id, &out)`** — query the draws of the frame `jb_end_frame` ended last. `jb_debug_record_count` returns the last ID (`0` before the first ended frame with IDs on, when off, or for `jb == NULL`). `jb_debug_record` fills `jb_debug_draw`:
  - `id` — the draw ID itself.
  - `kind` — `JB_DEBUG_MESH_FACE`, `JB_DEBUG_BILLBOARD`, `JB_DEBUG_LINE3D` or `JB_DEBUG_2D`.
  - `label` — the label active at the draw, or `NULL` (valid until the next `jb_end_frame`, `jb_set_debug_ids(jb, 0)` or `jb_destroy`).
  - `bucket` — ordering-table bucket (`0..jb_config.ot_size - 1`, larger farther), or `-1` for 2D.
  - `otz` — the `OTZ` value before linear mapping onto buckets (including `depth_bias` on each path's rules), or `0` for 2D.
  - `depth_bias` — the draw's `depth_bias`, or `0` for 2D.
  - `face` — face index in the mesh, or `-1` for other draws.
  - `flags` — bitmask of `JB_DEBUG_CLIPPED` (a mesh face or piece drawn through the clipped path — not yet set for 3D lines; see [todo.md](../todo.md)), `JB_DEBUG_SUBDIVIDED` (a subdivided mesh face), `JB_DEBUG_SORT_POINT` (a billboard sorted by `sort_point`), and `JB_DEBUG_BUCKETS` (a face whose kept polygons went into more than one bucket, such as a clipped quad's two triangles; `bucket` and `otz` are then the first kept polygon's).
  - `layer` — `JB_LAYER_BACKGROUND` or `JB_LAYER_OVERLAY` for 2D draws, or `-1` for 3D draws.
  - `records` — number of frame primitive records the draw took.
  Errors (`jb` or `out` `NULL`, debug IDs off, or `id` not in `1..jb_debug_record_count(jb)`, including `JB_DEBUG_ID_NONE`, `JB_DEBUG_ID_CONSOLE` and `JB_DEBUG_ID_OTHER`) return `JB_ERROR_INVALID_ARGUMENT` (zeroing `*out` when `out` is non-`NULL`).

See [examples/sort-debug](../examples/sort-debug/README.md) for a headless program that writes false-colour `--ids` and `--buckets` PNG heatmaps and inspects individual pixels with `--at X,Y`.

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
- **VRAM transfers:** `jb_vram_load` (`GP0(A0h)`), `jb_vram_read` (`GP0(C0h)`), `jb_vram_fill` (`GP0(02h)`), `jb_vram_copy` (`GP0(80h)`). All four obey hardware VRAM wrapping; `jb_vram_load` and `jb_vram_copy` obey the mask settings (`jb_set_mask`), `jb_vram_fill` ignores mask settings and writes mask bit `0`, and `jb_vram_read` reads 1x VRAM without applying mask settings. Remember to send `JB_GP0_CLEAR_CACHE` (`GP0(01h)`) after rewriting a palette in place with `jb_vram_load` or `jb_vram_fill` while the CLUT cache is enabled.
- **Immediate primitives and GPU state:** `jb_prim_poly`, `jb_prim_line`, `jb_prim_polyline`, `jb_prim_rect`, plus `jb_set_draw_area`, `jb_set_draw_offset`, `jb_set_texture_window`, `jb_set_mask`, `jb_set_dither`. Arguments outside hardware bit ranges return `JB_ERROR_INVALID_ARGUMENT`.
- **Ordering table:** `jb_ot_create`, `jb_ot_destroy`, `jb_ot_clear`, `jb_ot_add_poly`, `jb_ot_add_line`, `jb_ot_add_polyline`, `jb_ot_add_rect`, `jb_ot_draw`. Draws buckets from highest to lowest, FIFO within each bucket.
- **GTE coprocessor:** `jb_gte_write`, `jb_gte_read`, `jb_gte_command` (all 22 documented `JB_GTE_*` commands, exact `FLAG` bits), `jb_gte_begin_frame` (clears remembered sub-pixel projections and depths for `precise_vertices`, `perspective_correct` and depth export). Convenience helpers: `jb_gte_set_matrix`, `jb_gte_set_vector`, `jb_gte_project`, `jb_gte_light`, `jb_gte_set_lights`, `jb_gte_set_light_directions`, pure `jb_gte_nclip` / `jb_gte_avsz3` / `jb_gte_avsz4`, and fixed-point maths `jb_isin`, `jb_icos`, `jb_gte_rotation_matrix`, `jb_gte_mul_matrix`, `jb_gte_mul_vector`.

## Known limits

Documented in [include/jitterbug.h](../include/jitterbug.h) (`Contexts`, `2D drawing`, `3D drawing`):

- **Column 1023 (and 1022 in GTE mode) on 1024-wide frames:** hardware polygon vertices stop at `1023` and the fill rule omits right edges, so polygons cannot fill column `1023` of a 1024-wide frame (lines and rectangles can). In GTE mode, a face with an edge lying on the right edge of the guard band at `x = 1023` also stops at column `1022`.
- **Sub-unit slivers:** when a polygon exceeds the GPU's limits and is clipped, a sliver less than about one unit wide where it crosses the clip rectangle may lose pixels or be dropped rather than fold over.
- **Extra records for cut polygons:** a clipped polygon with a vertex whose sub-pixel position is more than a pixel away from its whole-pixel position uses a second set of records for the precise-vertices pass (at any scale, because switches can change before `jb_end_frame`), which counts against `jb_config.max_primitives`.
- **GTE register bounds:** in `JB_GEOMETRY_GTE` mode, extreme fog sharpness (`DQA`/`DQB` overflow), tiny `z_far` below `H/2 + 1` GTE units, or mesh coordinates that overflow `int16_t` after view-scale folding are refused with a diagnostic naming the limit.
- **Automatic polygon subdivision limits:** separate draws meeting along a shared edge with different thresholds, different geometry modes (the float path has no 32-unit span rule), or one subdivided and one not can T-junction and crack; at whole-pixel positions, rounding can turn over pieces less than about 2 pixels thick so neighbours overlap by a pixel (far rarer with `precise_vertices`); on the GTE path, each new vertex rounds by up to half a GTE input unit on each axis, so very thin faces can still have a piece turned over and their outline moved; recorded subdivided pieces count against `jb_config.max_primitives` (a full frame returns `JB_ERROR_OUT_OF_MEMORY` and keeps what was recorded before); and a cut quad can interpolate colours and `u, v` differently from the GPU's single diagonal — any new centre (created only on a four-edge split) averages its four corners, while other split patterns use edge midpoints.
