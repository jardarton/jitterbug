# Design and architecture

jitterbug is a standalone C library that renders 3D and 2D scenes with the PlayStation GPU's arithmetic, memory model and visual rules. This page describes how the codebase is structured, how its subsystems work together, the design choices made for 0.1–0.3, and what is intentionally out of scope.

## Architecture

```text
your program ── include/jitterbug.h (jb_*) [+ include/jitterbug_vk.h] ──┐
                  │                                                      │
     ┌────────────┴────────────┐   ┌──────────────────┐   ┌───────────┐ │
     │ friendly API (src/api)  │   │ geometry         │   │ VRAM &    │ │
     │ frames, layers, textures│   │ (src/geom)       │   │ console   │ │
     │ sprites, font, files    │◄─►│ GTE, float maths,│   │ GP0/GP1,  │ │
     └────────────┬────────────┘   │ clip, splitter   │   │ OT        │ │
                  │                └────────┬─────────┘   └─────┬─────┘ │
                  └───────────────┬─────────┴───────────────────┘       │
                                  ▼                                     │
                       ┌──────────────────────┐                         │
                       │ core (src/core)      │                         │
                       │ GPU state, GP0/GP1   │                         │
                       │ decode, prim records,│                         │
                       │ VRAM placer          │                         │
                       └──────────┬───────────┘                         │
                          jbi_backend (src/core/backend.h)              │
                        ┌─────────┴──────────────────────────┐          │
                        ▼                                    ▼          │
             ┌──────────────────────┐             ┌───────────────────┐ │
             │ software backend     │             │ Vulkan backend    │ │
             │ (src/soft,           │             │ (src/vk,          │ │
             │  libjitterbug)       │             │  libjitterbug_vk) │ │
             │ 1x exact + 2x–8x,    │             │ 1x–8x compute     │ │
             │ worker bands, scanout│             └─────────┬─────────┘ │
             └──┬────────────────┬──┘                       │           │
                │                └────────────┬─────────────┘           │
                │                             ▼                         │
                │               ┌───────────────────────────┐           │
                │               │ shared raster (src/raster)│           │
                │               │ set-up records, wide ints,│           │
                │               │ perspective, queue policy │           │
                │               └───────────────────────────┘           │
                └────────────────────── RGBA8 frame (jb_frame) ─────────┘
```

The public headers (`include/jitterbug.h` and `include/jitterbug_vk.h`) are strict C99 and compile as C++. The implementation (`src/`) is C11 (for `<stdatomic.h>` in the worker pool) compiled with hidden symbol visibility so shared libraries export only `JB_API` and `JB_VK_API` functions. All state lives inside `jb_context`; there are no globals and no writable static data.

## Core

Directory: `src/core/`.

- **State and decode (`context.c`, `gp0.c`, `prim.h`):** holds the GPU's drawing state (`GP0(E1h)`–`GP0(E6h)`: texture page, texture window, draw area, draw offset, mask settings, dithering), the display state (`GP1(00h)`–`GP1(1Fh)`), the GP0 command stream state machine (so words can be split arbitrarily across `jb_gp0` calls), and decodes drawing commands into internal `jbi_prim` records.
- **VRAM layout and placement (`layout.c`, `placer.c`):** tracks the 1024x512 16-bit VRAM budget. It computes the display buffer rectangles for single- or double-buffered frames (including optional 16:9 widescreen reservation) and places friendly textures and palettes using deterministic first-fit search: texels top-down within 64/128/256-pixel texture pages, palettes column-by-column from row 511 upwards on 16-pixel x boundaries, falling back to pairwise search when texels and palette contend for the same space.
- **Backend interface and selection (`backend.h`, `config.h`, `src/api/create.c`):** the core never touches pixel memory directly. All rendering and VRAM operations cross `jbi_backend`: `submit`, `fill`, `load`, `store`, `store_1x`, `copy`, `flush`, `scanout`, plus configuration (`configure`, `set_threads`, `set_exact_1x`, `set_clut_cache`, `clear_cache`) and status flags (`lost`, `refused`). An optional checkpoint lets the backend roll back VRAM and rendering caches after a temporary pass, while the core restores its GP0 drawing registers. Public `jb_create` defaults to the software backend (`jb_config.backend == NULL`) or invokes a backend library's entry point (`jb_backend_fn`, such as `jb_vulkan`); tests may also inject an internal `jbi_backend_factory` via `jbi_api_create`. The per-primitive set-up, wide-integer helpers, perspective maths and queue policy shared by every backend live in `src/raster/`.
- **Test-only backend operations (`backend.h`, `jbi_backend_test`):** an optional table attached to a backend instance (never called by the core) exposing the low-level operations the seed traces and parity runner need (`plane_size`, `read_raw`, `write_raw`, `resolve`, `lowres_resolve`, `lowres_mark`, `replicate`, `persp_spans`). Raw reads and writes follow the *released work* rule: a backend that records commands finishes only what the queue policy has already released (and transfers), leaving queued primitives queued, so any two backends running in the same queue mode agree on every raw plane read.

## Display and frame output

Files: `src/api/display.c`, `src/api/frame.c`, `src/soft/scanout.c`.

- **Arbitrary display rectangles:** on hardware, `GP1(08h)` selects one of a few fixed modes (256, 320, 368, 512 or 640 wide; 240 or 480 high). jitterbug supports those modes via `jb_gp1`, and also allows any rectangle up to 1024x512 via `jb_config.width` and `height` (for example, 427x240 for 16:9 widescreen). The 24-bit display mode (`GP1(08h)` bit 4) is supported as well.
- **Double buffering in VRAM:** `jb_begin_frame` and `jb_end_frame` alternate between two display-sized buffers inside VRAM (stacked vertically when `2 * height <= 512`, side by side when `2 * width <= 1024`, or single-buffered otherwise, as 640x480 console games did). The texture placer automatically stays out of these buffers.
- **Frame output:** `jb_frame` flushes pending work, scans out the display rectangle at the active scale, and converts 15-bit BGR555 (widening each 5-bit channel by `c << 3 | c >> 2`) or 24-bit RGB into tightly packed RGBA8 (`A = 255`). The widening loop converts in disjoint halves from the back so the compiler can vectorise it in place. The library never creates a window or talks to a display server.

## Shared raster code

Directory: `src/raster/`.

What every backend shares so a future GPU backend executes the same rules as `src/soft/`:

- **Per-primitive set-up records (`setup.c`, `setup.h`):** builds flat, pointer-free, fixed-width records with an `std430`-compatible layout (verified by static assertions on every field offset and size) for the 1x and scaled passes of triangles, rectangles, lines and fills. `setup.h` specifies each kind's per-pixel rules in closed form so a shader can compute any pixel from its record alone.
- **Perspective-correct interpolation (`persp.h`):** exact integer perspective texturing and shading. Triangle records carry the compact barycentric form (`jbi_persp_rec`, 64-bit set-up); the software backend expands each record into 128-bit planes once per triangle and steps them along each row.
- **Wide-integer helpers (`wide.h`):** the 64- and 128-bit operations of per-pixel and per-row work, implemented both on `__int128` (which `src/soft` runs by default) and on two 64-bit words that a shader can mirror (`-DJBI_WIDE_WORDS` runs the two-word implementation in `src/soft`).
- **Queue policy (`policy.c`, `policy.h`):** a backend-neutral state machine holding no pixels or VRAM pointers. A backend reports each primitive, fill, transfer, checkpoint and configuration change in command order and acts on the ordered events it emits (`FLUSH`, `PALETTE_MOVE`, `SNAPSHOT`, `RESOLVE`, `STALE`, `QUEUE`, `ALONE`, `DRAW`, `PALETTE_SAVE`, `PALETTE_RESTORE`). It decides CLUT cache state, palette-pool slot allocation (minimum 512 entries), 32x32-pixel tile hazards (including both affine and perspective read bounds), stale 1x tiles and self-sampling detection once for every backend.

## Software backend and threading

Directory: `src/soft/`.

The software backend is both the default renderer and the exact reference implementation:

- **Dual VRAM above 1x (`soft.c`, `raster.c`, `raster_hires.c`, `transfer.c`):** every context owns a 1 MB 1024x512 16-bit VRAM at 1x. Above 1x (2x–8x), a second scaled VRAM (`1 MB * scale * scale`) sits beside it. Public contexts (`jb_create`) always enable exact 1x read-back, so primitives draw into both VRAMs (lazy reconstruction of stale 1x tiles from scaled VRAM exists only as an internal backend mode, `jbi_set_exact_1x`). 4- and 8-bit textures and palettes are always read from 1x VRAM, while 15-bit textures drawn in VRAM can be sampled at sub-texel detail from scaled VRAM.
- **Exact integer rasterisation (`raster.c`, `raster_hires.c`, `raster.h`):** the 1x (`raster.c`) and scaled (`raster_hires.c`) span loops draw from the shared set-up records (`src/raster/setup.h`), using integer arithmetic only. Above 1x, `raster_hires.c` applies the same 12-bit gradient and half-unit rules sampled at scaled pixel centres, using 64-bit arithmetic for ordinary triangles and 128-bit intermediates via `src/raster/wide.h` (plus `__int128` clamp-run helpers) for very thin precise triangles. For `perspective_correct`, both passes expand the record's barycentric perspective data (`src/raster/persp.h`) into 128-bit planes and step them along each row, with one 64-bit division per attribute at each exact evaluation point, so the software rasteriser uses no floating point at all.
- **Deterministic multi-threading (`soft.c`, `workers.c`):**
  - The queue follows the shared queue policy (`src/raster/policy.h`), acting on its events while `soft.c` owns the VRAMs, primitive queue and worker pool.
  - With 1 thread at 1x, primitives rasterise immediately as submitted (`DRAW`).
  - With multiple threads (or above 1x), primitives collect in a queue (up to 8192 entries) until the policy flushes: an explicit flush, a VRAM transfer, a full queue or palette pool, or a 32x32-pixel tile hazard. A primitive that samples its own destination tiles cannot be split safely across concurrent bands and is rasterised alone on the calling thread (`ALONE`), row by row.
  - On flush, worker `i` of `K` rasterises every queued primitive in queue order for interleaved 16-row bands `i, i + K, ...`. Because every pixel belongs to exactly one worker and receives primitives in submission order, the pixels never depend on thread count.
- **The CLUT cache (`soft.c`, `src/raster/policy.c`):** because worker threads rasterise later than commands arrive, the queue policy tracks the cached palette and assigns slots in the backend's palette pool; on its `SNAPSHOT` event, `soft.c` copies the active palette (16 entries for 4-bit, 256 for 8-bit) out of 1x VRAM into the pool. Subsequent primitives reusing the cached palette read that pool slot and create no tile hazard on the CLUT's VRAM address.
- **Thread shim (`workers.c`):** all platform threading is isolated to `workers.c` (POSIX pthreads plus C11 atomics, spinning briefly before sleeping on a condition variable between bursts). Built with `-DJB_THREADS=OFF` (always so for Emscripten), `workers.c` compiles with `JBI_NO_THREADS`: no thread headers, no thread library, every job runs on the calling thread.

## Vulkan backend

Directory: `src/vk/` (companion library `jitterbug_vk`, public header `include/jitterbug_vk.h`).

### Two libraries, entry point and fallback

- **Two separate libraries:** `libjitterbug` never loads or links `libjitterbug_vk` (nor `libvulkan`, nor `dlopen`), so programs that only want the software renderer stay dependency-free. `libjitterbug_vk` links `libjitterbug` publicly, exports only `jb_vulkan`, and opens the platform's Vulkan loader at run time (`src/vk/dynlib.c`, `loader.c`) with per-backend function tables so it keeps no writable global state and lets programs linking it start on systems without Vulkan. In a static build, `libjitterbug_vk.a` shares the four internal core sources it uses (`alloc.c`, `policy.c`, `setup.c`, `workers.c`) from `libjitterbug.a`; in a shared build, `libjitterbug_vk.so` compiles its own hidden copy (since `libjitterbug.so` exports only `JB_API`), links with `$ORIGIN`/`@loader_path` RPATH to find `libjitterbug` beside it, and builds with `-z defs` on Linux to prove it is self-contained.
- **Entry point and release check (`src/vk/entry.c`, `src/core/config.h`):** `jb_config.backend` takes an opaque entry-point function pointer (`jb_backend_fn`, i.e. `jb_vulkan`) rather than a descriptor struct or internal factory table. A function pointer avoids relocated global data (keeping both libraries' writable-data checks clean) and keeps all internal types out of `include/jitterbug.h`. The opaque `jb_backend_request` passed to it begins with a fixed three-member prefix (`version`, `backend_version`, `status`) frozen across releases: `jb_vulkan` checks `req->version == JB_VERSION` before reading anything else and refuses another release's core with `JB_ERROR_UNSUPPORTED` (catching shared libraries updated independently; static archives from mismatched releases cannot be told apart and must come from one release).
- **Fallback for unsupported only:** by default (`backend_fallback = 0`), a Vulkan backend that cannot run fails `jb_create` with `JB_ERROR_UNSUPPORTED` (no loader, no suitable device, unsupported scale, driver init failure or release mismatch) or `JB_ERROR_OUT_OF_MEMORY` (host or device memory exhausted). With `backend_fallback = 1`, `jb_create` falls back to the software backend **only** on `JB_ERROR_UNSUPPORTED`, logging the reason. Out-of-memory errors still return `JB_ERROR_OUT_OF_MEMORY` rather than falling back, because silently switching to software would hide a failing custom allocator or fail the same way on host memory.

### Drawing, VRAM and checkpoints

`jitterbug_vk` implements `jbi_backend` on a Vulkan 1.2 compute queue (`shaderInt64` and `timelineSemaphore`), compiling its GLSL compute shaders under `src/vk/shaders/` to embedded SPIR-V at build time with `glslang`.

`src/vk/` supports every scale `src/soft/` supports (`1x`–`8x`; `16x` and a zero-copy `VkImage` hand-off are deferred): device-local 1x and scaled VRAM planes and palette pool (with 1 MiB of scratch inside the pool's buffer so shaders bind at most four storage buffers per stage, Vulkan's guaranteed minimum), batch submission and timeline-semaphore synchronisation, transfers (`load`, `store`, `store_1x`, `copy`), 15- and 24-bit scanout, configuration, stale-tile resolution, checkpoints, the test-only operations, and all 1x and scaled drawing bit-exact with `src/soft/` — fills, triangles (untextured, textured and perspective-correct), lines and polylines, and rectangles (untextured and textured). Every submitted primitive passes through `src/raster/policy.h` in the software backend's mode for the same configuration so released work matches `src/soft/` on raw reads; nothing is left undrawn (`jbi_vk_unsupported_draws` stays 0 at every scale).

Above `1x`, a second device-local buffer holds the scaled plane (`hvram[]` at binding 3; `scaled.c`, `vram.glsl`): `512N x 512N` 32-bit words (two pixels a word; 4 MiB at `2x` to 64 MiB at `8x`). Its size is checked against `maxStorageBufferRange` (a scale beyond the device's limit or refused by the driver for a non-memory reason is reported via `jbi_backend.refused` as `JB_ERROR_UNSUPPORTED` at creation and in `jb_set_scale`, keeping the old scale and picture on resize). On `configure` at a new scale, the backend waits for the device to finish, releases any checkpoint copy of the old scaled plane, allocates the new plane before freeing the old one — keeping the old scale and picture on out-of-memory — rebinds descriptor sets, and fills the plane from `1x` VRAM with `replicate.comp`; configuring at the same scale also rebuilds from `1x`. Loads (`load.comp`) use a plane-generic shader with block size `b` (`1` at `1x`, `N` scaled) and per-pixel mask checks on each plane. Copies run on both planes, with `copy_rows.comp` staging each overlapping row in scratch (a scaled row of up to 8192 pixels exceeds guaranteed shared memory). Above `1x`, `store` averages each `N x N` block on the device (`average.comp` into scratch, then readback), while `store_1x` reads the `1x` plane; 15-bit scaled scanout copies only the displayed pixels directly in the frame's layout in bands fitting the 1 MiB readback buffer (one `memcpy` per band), and 24-bit scanout reads `1x` rows and repeats each pixel `N x N` on the CPU. With `exact_1x` off, the queue policy's `RESOLVE` event runs one `average.comp` dispatch over the listed stale tiles on the device in command order, with no CPU round trip.

All primitives share one CPU-side queue (`draw.c`). When a policy event arrives, each primitive becomes one set-up record per pass it draws in (`src/raster/setup.h`, fixing active options such as dithering at that moment): its `1x` record (omitted for non-fills when the `1x` plane skips them under `exact_1x` off) and, above `1x`, its scaled record (`jbi_htri_rec`, `jbi_rect_rec`, `jbi_hline_rec`, `jbi_fill_rec`). Records of both passes are binned in event order into `32x32`-pixel `1x` tiles: at `1x`, a fill's wrapped rectangle, a triangle's span reach on each tile row (`jbi_vk_tri_tiles`), a line's exact drawn tiles (`jbi_vk_line_tiles`), or a rectangle's bounds; above `1x`, the `1x` tiles holding the scaled pixels the record may write (`jbi_vk_htri_tiles`, `jbi_vk_hline_tiles`, a rectangle's bounds, or a wrapped fill). `QUEUE` collects records until `FLUSH`. On one thread at `1x` (`DRAW`), released records accumulate and drain before any later command (raw reads, `write_raw`, or a `QUEUE` after a mode change), so consecutive `DRAW`s share dispatches while keeping the *released work* rule. Each chunk packs as many queued records as fit into a `JBI_VK_CHUNK` staging slice (always at least one) together with per-tile headers and record-offset lists, then dispatches `src/vk/shaders/draw.comp` (with `rect_line.glsl`, `scaled.glsl`, `texture.glsl`, and `wide.glsl` for 64- and 128-bit arithmetic, including `jbi_w_subw64`, `jbi_w_shl64`, `jbi_w_sar64` and `jbi_w2_join`) once per pass: `1` workgroup of 128 invocations per listed tile at `1x`, and `n` workgroups per tile at scale `n` (one per 32 of the tile's `32n` scaled rows). Each invocation owns `4n` words (`8n` pixels) of one row, draws them eight pixels at a time in queue order using `setup.h`'s closed forms, and writes back changed words. Single-word ownership orders writes without atomics or interlocks, and global memory barriers order dispatches with one another and with surrounding transfers and palette copies. Invocations locate their pixels using shifts and multiplies alone, and scaled shaders divide by the scale through a reciprocal (`div_n` in `scaled.glsl`): on Mesa 26.3 lavapipe with 256-bit vectors, a division plus remainder by the push-constant scale in `draw.comp`'s `main` miscompiled so `1x` lines also drew on the row above their own (`tests/vk_miscompile/` preserves that shader and `parity_lines*_lp256_vk` guard against it).

`texture.glsl` and `scaled.glsl` fetch 4- and 8-bit texels from `1x` VRAM through the texture window, while 15-bit texels come from `1x` VRAM at `1x` and from the scaled plane (`hvram[]`) at their sub-texel above `1x` (raw or modulated; rectangles step from their top-left corner, by `-1` where flipped, mirroring sub-texels). Scaled triangles compute 128-bit affine attributes via `wide.glsl` at each invocation's first covered pixel, step by `sx` and clamp to each attribute's 40-bit range; dithering in the scaled pass uses the `1x` pixel grid `(x / n, y / n)`. Cached 4- and 8-bit palettes come from the device-local palette pool at the slot named in each record (`jbi_rec_draw.clut`); only `SNAPSHOT`, `PALETTE_MOVE`, `PALETTE_SAVE` and `PALETTE_RESTORE` buffer copies write the pool in event order after the barrier, and every dispatch reading a slot is recorded before any event that may overwrite it, so slots stay valid across batches in flight without CPU waits. With the CLUT cache off, CLUT entries are read live from `1x` VRAM, wrapping at `x = 1024`. Perspective-correct triangles (`JBI_RM_PERSP`) evaluate exact values at each segment's ends from their record's `jbi_persp_rec` — at 32 fractional bits across `persp_span_1x` pixels at `1x`, and 40 fractional bits across `persp_span` scaled pixels above `1x` — and step linearly across the segment, matching `src/soft/`. Because a tiled dispatch reads VRAM words owned by other workgroups, no record in it may write a tile another reads: the queue policy enforces this for queued work, and `draw.c` applies the same rule to runs of released `DRAW`s using the run's bins and `jbi_policy_read_tiles`, flushing before any clashing record. Any primitive that reads tiles it writes itself — the policy's `ALONE` events, a self-sampling released `DRAW`, or a queued self-sampling primitive above `1x` on one thread — is dispatched to one invocation (`pc.serial` in `draw.comp`) that draws rows top to bottom and pixels left to right, whole `1x` pass before its scaled pass, writing each pixel to its plane before the next is drawn. Held serial records queued above `1x` on one thread stay in the queue and run in their place only when the policy releases the queue (`FLUSH`), so raw plane reads before then match `src/soft/`.

### Bounded submissions and completion marks

- **Bounded submissions (`vk_state.h`, `batch.c`, `draw.c`, `transfer.c`, `scaled.c`):** OS drivers reset a GPU when a single submission runs too long (`amdgpu` after ~10 s, Windows TDR after 2 s). Every command counts its estimated work in tiled-pixel units against a per-batch budget (`JBI_VK_BATCH_WORK = 2^24`) and flushes the batch before exceeding it. Oversized commands are cut into ordered pieces: serial draws by rows (and long rows by 8-pixel groups), large tiled records by tiles, copies/loads/replicates/averaged stores by rows, stale-tile resolves by tiles, and checkpoint plane copies by 64 KiB bands. The largest uncut piece is one 8x perspective-correct tile (`2^19` units, 1/32 of the budget).
- **Completion marks and device loss (`batch.c`, `transfer.c`):** after `amdgpu` drops a lost context's work, timeline semaphore waits can still return `VK_SUCCESS`, which would otherwise hand back uninitialised or stale readback memory as drawn pixels. To prevent silent corruption, a small host-visible marks buffer holds a completion mark for each batch plus a readback mark, each in a 256-byte slot of its own (whole `nonCoherentAtomSize` blocks, so invalidating one never touches a mark a still-running submission writes), all zeroed by the host at creation; every flush and invalidate covers whole atoms of only the bytes needed. Each batch ends by writing its timeline value to its mark (checked after the wait before batch reuse and before any readback), and each readback writes its own sequence mark after copying pixels. Any missing mark fails the backend with `VK_ERROR_DEVICE_LOST`, sets `jbi_backend.lost`, latches `JB_ERROR_DEVICE_LOST` for `jb_check`/`jb_end_frame`, returns zeros on reads, and tears down the confirmed lost device cleanly at `jb_destroy`.

Checkpoints (`checkpoint_begin` and `checkpoint_rollback` in `vk.c`) copy both planes whole on the device (`1 MiB` at `1x`, plus `N^2 MiB` for the scaled plane above `1x`, matching `src/soft/`'s saved VRAM footprint). Each saved plane is allocated on the first `begin` and kept until teardown (or, for the scaled copy, until the scale changes) so it outlives every batch in flight. `begin` runs the queue policy's `begin` (flushing queued draws, saving stale-tile marks and recording `PALETTE_SAVE` into the pool's saved area) and then records device copies of the active planes into their saved copies (ordered after any released draws and pending load by the usual barrier). `rollback` drops all work still held on the CPU (queued and released records and any pending load) rather than drawing it, runs the policy's `rollback` (restoring stale-tile marks and `PALETTE_RESTORE` back to slot 0), and records device copies of the saved planes back over VRAM. Nothing passes through the CPU and there is no checkpoint-specific wait or readback (only the usual batch backpressure, waiting for a batch's previous submission before reusing it, can wait). A `begin` whose saved plane cannot be allocated, or whose device has failed, fails cleanly without starting a checkpoint; a `rollback` on a failed device logs that VRAM was not restored.

## Geometry and the polygon splitter

Directory: `src/geom/`.

- **GTE (`gte.c`, `fixed.c`, `precise.c`):** software implementation of all 22 documented GTE commands with the console's integer precision, register packing, saturation and `FLAG` behaviour. Each context has two independent GTE instances: the public one driven by `jb_gte_*`, and a private one used by the friendly 3D pipeline so the two never clobber each other's registers. For console-level `jb_prim_*` calls with `precise_vertices` or `perspective_correct` enabled, `precise.c` records projected sub-pixel positions and depths keyed by integer screen coordinate; friendly-level records carry their own sub-pixel positions and depths directly without a lookup table.
- **Deterministic float maths (`fmath.c`):** `jb_sinf`, `jb_cosf`, `jb_tanf` and the vector/matrix helpers use only `+`, `-`, `*`, `/` and `sqrtf` (correctly rounded IEEE 754 operations), with `-ffp-contract=off` and canonical quiet NaN (`0x7FC00000`), avoiding libm's platform-dependent trigonometric implementations.
- **3D pipeline (`pipeline.c`, `scene.c`):** transforms, lights (up to 3 directional lights + ambient), fogs (linear in `1/z`), culls, and sorts meshes, billboards and 3D lines into the frame's ordering table. Facing is judged per output (whole pixels for 1x and non-precise scaled output; drawn sub-pixel positions for the precise scaled pass) so nearly edge-on neighbours do not crack apart. Faces that cross the near/far planes or the GTE's guard band are clipped cleanly in view space (near/far) and screen space (guard band), keeping shared edges consistent between neighbours.
- **Screen-space polygon splitter (`split.c`, `split.h`):** hardware primitives are limited to coordinates in `-1024..1023` and spans of at most 1023x511 pixels. Any friendly 2D or 3D polygon within those limits passes through untouched. Any polygon exceeding them is clipped exactly to a tile guard-band rectangle (up to 1023x511 pixels centred on the frame, or on each half of a frame taller than 511 pixels), then triangulated by exact ear clipping after rounding cut vertices. Edges that fit within the GPU's limits are kept whole (using small "ear" triangles whose excess lies outside the drawing area) so clipped polygons meet passed-through neighbours without seams. All splitter arithmetic is 64- and 128-bit integer maths.

## Runtime options

All non-console enhancements are off by default so a fresh context starts with the console's look (except dithering, which starts off just as after a hardware `GP1(00h)` reset and is enabled with `jb_set_dither(jb, 1)`):

- `scale` (1x–8x)
- `precise_vertices` (sub-pixel vertex positions above 1x)
- `perspective_correct` (perspective-correct texture and colour interpolation)
- `dither` (4x4 dithering on shaded/modulated polygons and lines at 1x)
- `clut_cache` (hardware palette caching on/off)
- `widescreen` (16:9 display width reservation and toggle)
- `geometry` (`JB_GEOMETRY_GTE` fixed-point vs `JB_GEOMETRY_FLOAT`)

## Design choices for 0.1

These choices were made for 0.1 and still hold in 0.3, with 0.3 adding the optional Vulkan backend:

1. **Software backend as reference, Vulkan as an optional companion.** The software renderer stays the exact reference and ships inside a small, dependency-free `libjitterbug`. The 0.3 Vulkan compute backend lives in a separate `libjitterbug_vk` that reproduces the software pixels byte for byte and opens the Vulkan loader at run time, so programs never take a hard dependency on Vulkan.
2. **WebAssembly as a first-class target.** Hobby and game-jam developers frequently publish on the web, and a browser demo lets anyone inspect the renderer without building anything. Because browser threads require cross-origin isolation headers that static hosts often omit, the Emscripten build is single-threaded by default.
3. **Claim only what is tested.** Hardware conformance and determinism statements are bounded strictly by what the automated test suite and real-console dumps verify ([conformance.md](conformance.md), [determinism.md](determinism.md)).
4. **No global state and no steady-state per-frame allocation.** Contexts are self-contained and accept custom allocators. Frame records are allocated on demand on the first `jb_begin_frame` and scanout storage is allocated (and grown if scale or display size increases) on demand in `jb_frame`, so steady-state frame loops never call `malloc`.

## Out of scope

- **Engine features:** no scene graph, physics, audio, input, windowing, editor, or asset pipeline beyond `jb-tex` and `jb-mesh`.
- **Console emulation:** jitterbug does not emulate a CPU, BIOS, CD-ROM, DMA controller, or run existing PlayStation software.
- **Hardware timing and revision quirks:** GPUSTAT busy/ready timing, memory bandwidth, the texture cache (which affects speed rather than pixels), display interlacing, and differences between GPU silicon revisions are not modelled.
- **Game-specific code or assets:** everything authored by this project (examples, demo art, bitmap font, seed traces and converter test inputs) is original. The conformance test suite also includes real-console reference dumps, logs and GTE cases from `ps1-tests` under its MIT licence, and fetches three lists embedding third-party images locally for testing without checking them into the repository ([third_party/ps1-tests/README.md](../third_party/ps1-tests/README.md)).
