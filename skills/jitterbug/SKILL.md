---
name: jitterbug
description: >
  Use for the jitterbug C99 PlayStation-GPU renderer: calling or binding
  `jitterbug.h`/`jitterbug_vk.h`, building or linking jitterbug, converting its
  assets with `jb-tex`/`jb-mesh`, or inspecting its frames with `jb-view` or
  the frame/debug APIs.
---

# Jitterbug (1.0)

`jitterbug` is a C99 PlayStation-GPU-style software (and optional Vulkan)
renderer with deterministic output and no global state.

## Mental Model

- **Two API levels, one context, one 1024x512 VRAM:** Each `jb_context` owns
  one 1024x512 16-bit VRAM (plus an optional 2x–8x scaled plane). The **friendly
  level** double-buffers frames, places textures/palettes, clips 2D/3D geometry,
  and depth-sorts 3D draws. The **console level** drives GP0/GP1, raw VRAM
  transfers, immediate primitives, ordering tables, and the fixed-point GTE.
- **Friendly frame lifecycle:** `jb_begin_frame` selects and clears the back
  buffer -> draws record into `JB_LAYER_BACKGROUND`, the 3D scene ordering
  table, or `JB_LAYER_OVERLAY` -> `jb_end_frame` flushes background (call
  order), 3D scene (far-to-near buckets, call order per bucket), then overlay
  (call order) and shows the buffer -> `jb_frame` or `jb_frame_save_png` (or
  `jb_frame_submit` / `jb_frame_get` for frames in flight on Vulkan).
- **Sticky errors:** Most calls that can fail return a `jb_result`; the others
  document their failure value (`jb_frame`: `NULL`). The context, unless the
  call takes it `const`, latches the *first* failure until
  `jb_check(jb, &detail)` or a valid `jb_end_frame` takes it. Check `jb_begin_frame` itself: its first call allocates the
  frame's records and can fail, and `jb_end_frame` without a begun frame
  returns its own `JB_ERROR_INVALID_ARGUMENT` ("no frame begun"), leaving the
  sticky error to `jb_check`. Once a frame has begun, draws can go unchecked:
  `jb_end_frame` returns the first failure since the last check, and
  `jb_error_string(jb)` its detail. Nothing aborts, and nothing prints (but Vulkan validation messages,
  when `JB_VULKAN_VALIDATION=1` and there is no log).
- **Console look by default:** All enhancements start off (`scale = 1`,
  `precise_vertices = 0`, `perspective_correct = 0`, `geometry = JB_GEOMETRY_GTE`,
  `subdivision = 0`, `widescreen = 0`, `clut_cache_off = 0`,
  `frame_alpha = JB_FRAME_ALPHA_OPAQUE`). Dithering also starts off (as after
  `GP1(00h)`); call `jb_set_dither(jb, 1)` for 1x dithering.

## Minimal Correct Program

```c
#include <jitterbug.h>
#include <stdio.h>

int main(void)
{
    jb_result r = JB_OK;
    jb_config cfg = {0};
    cfg.width = 320;
    cfg.height = 240;

    jb_context *jb = jb_create(&cfg, &r);
    if (!jb) {
        fprintf(stderr, "jb_create: %s\n", jb_result_string(r));
        return 1;
    }

    jb_set_dither(jb, 1);
    if (jb_begin_frame(jb, JB_RGB(16, 24, 48)) != JB_OK) {
        fprintf(stderr, "begin frame: %s\n", jb_error_string(jb));
        jb_destroy(jb);
        return 1;
    }

    jb_poly tri = {0};
    tri.vertices = 3;
    tri.gouraud = 1;
    tri.v[0] = (jb_vertex){.x = 160, .y = 40, .color = JB_RGB(255, 96, 64)};
    tri.v[1] = (jb_vertex){.x = 256, .y = 200, .color = JB_RGB(64, 224, 128)};
    tri.v[2] = (jb_vertex){.x = 64, .y = 200, .color = JB_RGB(64, 128, 255)};
    jb_draw_poly(jb, &tri); /* unchecked: a failure is latched for jb_end_frame */
    jb_draw_text(jb, 12, 12, JB_RGB(255, 240, 200), "HELLO JITTERBUG");

    if (jb_end_frame(jb) != JB_OK) {
        fprintf(stderr, "frame failed: %s\n", jb_error_string(jb));
        jb_destroy(jb);
        return 1;
    }
    if (jb_frame_save_png(jb, "frame.png") != JB_OK) {
        fprintf(stderr, "save png: %s\n", jb_error_string(jb));
        jb_destroy(jb);
        return 1;
    }

    jb_stats st;
    if (jb_frame_stats(jb, &st) == JB_OK)
        printf("draws=%d recorded=%d refused=%d records=%d/%d\n", st.draws,
               st.draws_recorded, st.refused, st.records, st.records_limit);

    jb_destroy(jb);
    return 0;
}
```

## Top Pitfalls

1. **Zero-initialise input structs whole:** Always zero `jb_config`,
   `jb_mesh_draw`, and `jb_billboard` (`= {0}` or `memset`) before setting
   fields (an indeterminate `backend` or `sort_point` is UB).
2. **Frame pairing & deferred state:** Friendly draws fail outside
   `jb_begin_frame`/`jb_end_frame`. `dither`, `mask`, `clut_cache`,
   `precise_vertices`, `perspective_correct`, and `depth_export` apply as set at
   `jb_end_frame`; camera, lights, fog, `geometry`, and `subdivision` apply when
   each 3D draw is recorded.
3. **Pointer lifetimes:** `jb_frame` stays valid until the next `jb_frame`
   (`jb_frame_save_png` calls it), `GP1(00h)`, or `jb_destroy`; toggling depth
   export, debug IDs, or frame alpha leaves it valid. `jb_frame_depth` and
   `jb_frame_ids` follow the same rule with their own getter, and also end at
   `jb_set_depth_export(jb, 0)` and `jb_set_debug_ids(jb, 0)` respectively.
   `jb_frame_get` pointers (`jb_frame_result`) stay valid until the next
   `jb_frame_get` or `jb_destroy` (neither `jb_frame_submit` nor `GP1(00h)`
   invalidates them). `jb_destroy` ends every pointer the context returned but
   does not free ordering tables: `jb_ot_destroy` them first. Never free what
   the library returns.
4. **`max_primitives` full frames:** Default `JB_DEFAULT_MAX_PRIMITIVES` (8192)
   records; clipped/subdivided faces take several. The draw that finds the
   frame full fails with `JB_ERROR_OUT_OF_MEMORY` (detail: "the frame is
   full ... raise jb_config.max_primitives") and keeps what it recorded.
   Confirm with that detail and `st.records == st.records_limit`;
   `dropped_full` counts only items that recorded nothing.
5. **Depth sorting, not a Z-buffer:** 3D draws sort as whole records into
   `ot_size` buckets (default 1024) by average vertex depth (billboards by
   centre unless `sort_point` is set); only ties within a bucket use call
   order, and clipped quads can span buckets. Keep large ground faces behind
   objects with positive `depth_bias`, tiling, or billboard `sort_point`.
6. **VRAM textures & palettes:** `0x0000` (`JB_TEXEL_TRANSPARENT`) is skipped;
   `0x8000` (`JB_TEXEL_BLACK`) is visible black that blends when the draw
   blends (use near-black with bit 15 clear, e.g. `0x0421`, to stay opaque).
   Modulated colour `128` (`JB_NEUTRAL`) leaves undithered texels unchanged.
   Friendly draws record a texture's location, not its texels, and sample
   VRAM at `jb_end_frame`: keep textures live and unreused until then, and use
   separate textures for mid-frame palette variants. Console-level in-place
   palette writes need `JB_GP0_CLEAR_CACHE` while the CLUT cache is on.
7. **Threading:** Use one `jb_context` from one thread at a time. Distinct
   contexts are independent and thread-safe concurrently. A context may move to
   another thread if no two calls on it overlap (its `jb_ot` calls count), but
   not into a forked child.
8. **Callbacks (`log`/`alloc`/`free`):** They run on the calling thread, at the
   same time for contexts on different threads. Keep them and their user data
   valid until `jb_destroy` returns. Never call jitterbug from one (except
   `jb_version`, `jb_version_string`, `jb_result_string`), `longjmp` or throw
   out of one, and never change, move or free in one what the library call was
   given (a mesh, say): workers may still read it. Copy a log message to keep
   it. Windows programs built with `/Gv` or `/Gz` define them with `JB_CALL`,
   and use it in their own types of pointers to jitterbug's functions.
9. **Version check:** the library fits when
   `jb_version() >> 16 == JB_VERSION_MAJOR && jb_version() >= JB_VERSION`.
   Do not ask for the exact version.
10. **Strings in bindings:** paths, labels and Vulkan device names come back
    byte for byte, and long messages are cut, perhaps inside a character: do
    not assume valid UTF-8.

## Verification Loop (Headless)

Agents cannot watch a window. Always verify renders with this loop:

1. **Render & save PNG:** `jb_frame_save_png(jb, "out.png")` after `jb_end_frame`.
2. **Inspect the PNG visually:** nearest-neighbour upscale small frames (e.g.
   3x on 320x240) before viewing. Clean stats and passing ID probes do **not**
   rule out sort-order bugs — looking at the image catches ground/mesh
   overdraw immediately.
3. **Read `jb_frame_stats`:** check `refused`, `first_refused_function`,
   `first_refused_detail`, and unrecorded counts (`culled_back`, `culled_near`,
   `culled_far`, `culled_outside`, `empty`, `dropped_full`).
4. **Prove opaque draw order with debug IDs:** enable `jb_set_debug_ids(jb, 1)`
   (between frames), tag with `jb_debug_label`, and inspect `jb_frame_ids` +
   `jb_debug_record`. Blended pixels write no ID, so prove "X draws over Y" in
   an opaque pass (`JB_BLEND_NONE` on X, Y, and anything that could cover
   them): X's and Y's solo ID masks must overlap, and X's IDs must cover that
   overlap in the full frame. Check blended looks in the colour pass.
5. **Check assets with `jb-view`:** agents use the headless verbs
   `jb-view png|sheet|inspect` on `.jbm`/`.jbt` assets for switches, sorting,
   probes (`--only-face`, `--opaque`, `--unblend-face`), refusals, undrawn
   faces, and CI gating (`--strict`, `--fail-on-undrawn`). A human can also
   explore live in `jb-view show` and press `Ctrl+S` to save a PNG, a `.json`
   state file, and exact `png`/`inspect` commands — treat those saved commands
   and JSON as the hand-off and replay them headlessly with `png`/`inspect`.

## References

- [`references/friendly-api.md`](references/friendly-api.md) — Frames, frames in
  flight, textures, 2D/sprites/text, 3D meshes/billboards/lines, switches, depth
  export, and `jb_frame_projection`.
- [`references/console-api.md`](references/console-api.md) — GP0/GP1, VRAM
  transfers, immediate primitives, ordering tables, GTE, mixing, and range rules.
- [`references/build-and-link.md`](references/build-and-link.md) — CMake,
  `pkg-config`, Vulkan (`jitterbug_vk`), Emscripten, Nix/lavapipe, and
  `jb-tex`/`jb-mesh`.
- [`references/verify-and-debug.md`](references/verify-and-debug.md) — PNGs,
  `jb_stats`, debug draw IDs, `jb-view` CLI/JSON/exit codes, `depth_bias` /
  `sort_point`, and troubleshooting.
