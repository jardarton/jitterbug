---
name: jitterbug
description: >
  Use when writing, reviewing, or debugging C, C++, or bindings calling the
  jitterbug C API (`jitterbug.h`, `jitterbug_vk.h`, `jb_*` / `JB_*`), building
  or linking PS1 / PlayStation-style retro software renderer programs with
  jitterbug, converting `.jbt`/`.jbm` assets, or inspecting and verifying
  jitterbug frames headless.
---

# Jitterbug (0.8)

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
  (call order) and shows the buffer -> `jb_frame` or `jb_frame_save_png`.
- **Sticky errors:** Failing calls return a `jb_result` and latch the *first*
  failure until `jb_check` or `jb_end_frame` clears it. Draw unchecked and check
  `jb_end_frame(jb)` once (`jb_error_string(jb)` gives detail). Nothing aborts
  or prints.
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
    jb_begin_frame(jb, JB_RGB(16, 24, 48));

    jb_poly tri = {0};
    tri.vertices = 3;
    tri.gouraud = 1;
    tri.v[0] = (jb_vertex){.x = 160, .y = 40, .color = JB_RGB(255, 96, 64)};
    tri.v[1] = (jb_vertex){.x = 256, .y = 200, .color = JB_RGB(64, 224, 128)};
    tri.v[2] = (jb_vertex){.x = 64, .y = 200, .color = JB_RGB(64, 128, 255)};
    jb_draw_poly(jb, &tri);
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
    jb_frame_stats(jb, &st);
    printf("draws=%d recorded=%d refused=%d records=%d/%d\n",
           st.draws, st.draws_recorded, st.refused, st.records, st.records_limit);

    jb_destroy(jb);
    return 0;
}
```

## Top Pitfalls

1. **Zero-initialise growing structs whole:** Always zero `jb_config`,
   `jb_mesh_draw`, and `jb_billboard` (`= {0}` or `memset`) before setting
   fields — they grow at the end across releases (indeterminate `backend` or
   `sort_point` is UB).
2. **Frame pairing & deferred state:** Friendly draws fail outside
   `jb_begin_frame`/`jb_end_frame`. `dither`, `mask`, `clut_cache`,
   `precise_vertices`, `perspective_correct`, and `depth_export` apply as set at
   `jb_end_frame`; camera, lights, fog, `geometry`, and `subdivision` apply when
   each 3D draw is recorded.
3. **Pointer lifetimes:** `jb_frame`, `jb_frame_depth`, and `jb_frame_ids`
   pointers belong to the context and become invalid on the next call to the
   same getter (`jb_frame_save_png` calls `jb_frame`), `GP1(00h)`, disabling the
   feature, or `jb_destroy`.
4. **`max_primitives` full frames:** Default `JB_DEFAULT_MAX_PRIMITIVES` (8192)
   records; clipped/subdivided polygons take multiple. Full frames drop draws
   with `JB_ERROR_OUT_OF_MEMORY` (`st.dropped_full > 0`).
5. **Depth sorting, not a Z-buffer:** 3D draws sort into `jb_config.ot_size`
   buckets (default 1024) by average vertex depth (billboards by centre unless
   `sort_point` is set); ties and crossing faces draw in call order. A large
   ground face's average depth can be nearer than meshes or billboards on its
   far half, sorting over them — push ground back with positive `depth_bias`
   (`jb_draw_mesh_ex`), tile it into smaller faces, or set `sort_point` on
   billboards.
6. **VRAM textures & palettes:** `0x0000` (`JB_TEXEL_TRANSPARENT`) is skipped;
   opaque black is `0x8000` (`JB_TEXEL_BLACK`); bit 15 (`JB_TEXEL_SEMI`) blends
   when the primitive blends. Modulated colour `128` (`JB_NEUTRAL`) leaves
   texels unchanged (not 255). Friendly draws sample VRAM at `jb_end_frame`, so
   mid-frame palette rewrites affect earlier draws too. Console-level in-place
   palette writes need `JB_GP0_CLEAR_CACHE` (`GP0(01h)`) while CLUT cache is on.
7. **Threading:** Use one `jb_context` from one thread at a time. Distinct
   contexts are independent and thread-safe concurrently; `log`/`alloc`/`free`
   callbacks run on the calling thread.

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
4. **Prove draw order with debug IDs:** enable `jb_set_debug_ids(jb, 1)`
   (between frames), tag with `jb_debug_label`, and inspect `jb_frame_ids` +
   `jb_debug_record`. To prove "X draws over Y", render X and Y alone to get
   their coverage masks, then check IDs in the full frame over the overlap.
5. **Check assets with `jb-view`:** run `jb-view png|sheet|inspect` on
   `.jbm`/`.jbt` assets for switches, sorting, refusals, undrawn faces, and
   CI gating (`--strict`, `--fail-on-undrawn`).

## References

- [`references/friendly-api.md`](references/friendly-api.md) — Frames,
  textures/assets, 2D, sprites/text, 3D scene/meshes/billboards/lines, runtime
  switches, depth export, and `jb_frame_projection` for host compositing.
- [`references/console-api.md`](references/console-api.md) — GP0/GP1, VRAM
  transfers, immediate primitives, ordering tables, GTE, mixing with friendly
  frames, and hardware range rules.
- [`references/build-and-link.md`](references/build-and-link.md) — CMake
  (`find_package 0.8`, `FetchContent`, `add_subdirectory`), `pkg-config`,
  Vulkan (`jitterbug_vk`), Emscripten, Nix dev shell, and `jb-tex`/`jb-mesh`.
- [`references/verify-and-debug.md`](references/verify-and-debug.md) —
  `jb_frame_save_png`/`jb_png_write`, every `jb_stats` field, debug draw IDs
  (including the non-blended write caveat), `jb-view` CLI/JSON/exit codes,
  `depth_bias`/`sort_point`, and troubleshooting.
