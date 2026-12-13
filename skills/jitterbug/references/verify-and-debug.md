# Verification and Debugging Reference

Authoritative sources: `include/jitterbug.h` (`Output`, `Debug draw IDs`,
`Frame statistics`, `3D drawing`) and `tools/jb-view/`.

Because coding agents cannot watch a live window, verify every jitterbug render
by writing and visually inspecting PNGs (clean stats and spot ID probes do not
rule out sort-order bugs), reading `jb_frame_stats`, inspecting draw IDs when
sorting fails, and running `jb-view` on assets.

## 1. Writing and Inspecting PNGs (`jb_frame_save_png` and `jb_png_write`)

Jitterbug includes its own deterministic PNG encoder (no external library).
When inspecting a 1x `320x240` frame visually, nearest-neighbour upscale it
first (e.g. 3x to `960x720`) so pixel-level sorting defects, clipped slivers,
and text are clearly legible.

- `jb_frame_save_png(jb_context *jb, const char *path)`:
  - Calls `jb_frame` internally (finishing queued work and **invalidating any
    earlier `jb_frame` pointer**), then writes an RGB PNG in
    `JB_FRAME_ALPHA_OPAQUE` mode or an RGBA PNG in `JB_FRAME_ALPHA_MASK` mode.
  - Call right after `jb_end_frame`. Errors (NULL args, I/O open/write/close
    failures -> `JB_ERROR_INVALID_ARGUMENT`; allocation failure ->
    `JB_ERROR_OUT_OF_MEMORY`) are latched on `jb` (`jb_check`,
    `jb_error_string`).
- `jb_png_write(const char *path, const uint8_t *rgba, int width, int height, int alpha)`:
  - Standalone (no context needed). `rgba` is tightly packed `R, G, B, A`,
    `width`/`height` in `1..65535`. Writes RGBA if `alpha != 0`, else RGB (`A`
    ignored). Useful for false-colour ID/bucket images or side-by-side strips.
- **Paths:** passed straight to C `fopen` (ANSI code page on Windows; requires
  a mounted filesystem such as `NODERAWFS`/`MEMFS` under Emscripten).

## 2. Frame Statistics (`jb_frame_stats`)

Always active, zero allocation, and deterministic across backends, scales, and
thread counts. Counts are zeroed at `jb_begin_frame`, accumulated only inside a
frame (saturating at `INT_MAX`), and published by `jb_end_frame`. Calling
`jb_frame_stats(jb, &st)` inside a frame returns the *previously* ended frame's
stats (before the first `jb_end_frame`: `frame = 0`, `bucket_nearest = -1`,
`bucket_farthest = -1`).

### Complete `jb_stats` Field Guide

| Field(s) | Meaning & how to diagnose |
|---|---|
| `frame` | Number of ended frames (`1` for the first, `0` before any). |
| `device_lost` | `1` if the Vulkan device failed by `jb_end_frame` (nothing was drawn). |
| `draws`, `draws_recorded`, `draws_refused` | Friendly `jb_draw_*` calls made, how many recorded >= 1 primitive, and how many returned an error. |
| `console_draws` | Console-level primitives drawn inside the frame (`jb_prim_*`, `jb_gp0` draw commands, `jb_ot_draw` records). |
| `refused` | Total *new* failing calls on `jb` during the frame (not re-reports from `jb_check`/`jb_end_frame`). |
| `refused_results[JB_STATS_RESULTS]` | Breakdown of `refused` indexed by `jb_result` (`JB_STATS_RESULTS = JB_ERROR_DEVICE_LOST + 1`; index `JB_OK` is 0). |
| `first_refused_result`, `first_refused_function[48]`, `first_refused_detail[200]` | Result code, function name (`"jb_draw_mesh"`), and detail string of the first refusal (`JB_OK` / `""` if none). |
| `culled_back` | Mesh faces rejected for facing away (wrong winding or camera behind single-sided face). |
| `culled_near` | Items wholly nearer than `clip_near` (or behind the camera; 3D lines rejected by the near plane). |
| `culled_far` | Items wholly beyond `z_far` (including 3D lines rejected by the far plane). |
| `culled_outside` | Items wholly outside the frame / guard band (including 3D lines rejected by a guard-band plane or non-finite after transform). |
| `empty` | Degenerate/zero-area polygons, 0-sized rects, inkless text, or polygons in the frame left out by clipping (slivers, rounding, or overlap). |
| `dropped_full` | Items dropped because `records == records_limit` (`jb_config.max_primitives`). When a mesh hits the limit, remaining faces stop and all count as `dropped_full` without culling checks. |
| `faces`, `faces_recorded`, `faces_clipped`, `faces_subdivided` | Mesh faces processed, recorded, routed through the clipped path (`JB_DEBUG_CLIPPED`), and cut by subdivision (`JB_DEBUG_SUBDIVIDED`). |
| `billboards_clipped`, `lines3d_clipped` | Recorded billboards cut to the frame; recorded 3D lines cut at planes/band/frame. |
| `records`, `records_limit` | Primitive records used vs `jb_config.max_primitives`. |
| `records_background`, `records_scene`, `records_overlay` | Per-layer record breakdown (sums to `records`). |
| `buckets`, `bucket_nearest`, `bucket_farthest` | `jb_config.ot_size`, and min (`0` nearest) / max bucket used by 3D scene records (`-1` if none). |

When a clipped primitive records nothing, its polygon reasons (`culled_outside`
vs `empty`) are judged at the positions clipping used (settled whole-pixel
positions in the 1x pass; snapped seam vertices in the precise pass), and
classification only runs when nothing was recorded. When a multi-piece item (a
quad's two triangles or a subdivided face) records nothing for mixed reasons, it
counts once under the first matching reason in priority order: `culled_back` ->
`culled_near` -> `culled_far` -> `culled_outside` -> `empty`.

```c
static void log_frame_stats(jb_context *jb)
{
    jb_stats st;
    if (jb_frame_stats(jb, &st) != JB_OK)
        return;
    printf("frame=%d draws=%d/%d refused=%d records=%d/%d buckets=%d..%d/%d\n",
           st.frame, st.draws_recorded, st.draws, st.refused,
           st.records, st.records_limit, st.bucket_nearest, st.bucket_farthest, st.buckets);
    if (st.refused > 0)
        printf("  first refusal: %s (%s): %s\n", st.first_refused_function,
               jb_result_string((jb_result)st.first_refused_result), st.first_refused_detail);
    if (st.culled_back || st.culled_near || st.culled_far ||
        st.culled_outside || st.empty || st.dropped_full)
        printf("  unrecorded: back=%d near=%d far=%d out=%d empty=%d full=%d\n",
               st.culled_back, st.culled_near, st.culled_far,
               st.culled_outside, st.empty, st.dropped_full);
}
```

## 3. Debug Draw IDs (`jb_set_debug_ids`, `jb_frame_ids`, `jb_debug_record`)

Use debug draw IDs to find out exactly which draw wrote a pixel and what bucket
/ OTZ it sorted into:

- **Toggle between frames only:** `jb_set_debug_ids(jb, 1)` fails with
  `JB_ERROR_INVALID_ARGUMENT` if called inside a frame (even with the same
  value). It shares depth export's plane: while IDs are on, `jb_frame_depth`
  returns `NULL` (not an error).
- **Label draws:** `jb_debug_label(jb, "terrain")` tags subsequent friendly
  draws in the current frame (`NULL` clears; reset each `jb_begin_frame`; no-op
  returning `JB_OK` when IDs are off, so labels can stay in normal code).
- **ID assignment:** every friendly draw that records >= 1 primitive gets
  `1..jb_debug_record_count(jb)` in call order (one ID per mesh face in face
  order; pieces of a clipped/subdivided face share its ID). Special pixel values:
  - `JB_DEBUG_ID_NONE` (`0`): clear, fills, loads/copies, outside plane, disabled/lost.
  - `JB_DEBUG_ID_CONSOLE` (`0xFFFFFFFFu`): console-level primitive or 24-bit display.
  - `JB_DEBUG_ID_OTHER` (`0xFFFFFFFEu`): friendly draw from an earlier frame outside the current buffer rectangle.
- **CRITICAL CAVEAT — last eligible non-blended write:** IDs follow depth
  export's write rule. Semi-transparent/blended pixels (`JB_BLEND_*` on
  untextured primitives, or bit-15 texels on blended textured primitives),
  transparent `0x0000` texels, and mask-kept pixels **do not write their ID** —
  the opaque ID underneath stays. Only opaque writes (including opaque bit-15-clear
  texels on a blended textured primitive) overwrite the pixel's ID. Therefore a
  blended billboard or overlay changes pixel colour without replacing the ID.
- **Inspecting records:** `jb_debug_record(jb, id, &d)` fills `jb_debug_draw`:
  - `id`, `kind` (`JB_DEBUG_MESH_FACE`, `JB_DEBUG_BILLBOARD`, `JB_DEBUG_LINE3D`, `JB_DEBUG_2D`),
    `label` (valid until next `jb_end_frame`, `jb_set_debug_ids(jb, 0)`, or `jb_destroy`),
    `bucket` (`-1` for 2D), `otz` (`0` for 2D), `depth_bias`, `face` (`-1` except mesh face),
    `flags` (`JB_DEBUG_CLIPPED`, `JB_DEBUG_SUBDIVIDED`, `JB_DEBUG_SORT_POINT`, `JB_DEBUG_BUCKETS`),
    `layer` (`JB_LAYER_*`, `-1` for 3D), `records`.
- **Proving "X draws over Y" (coverage-mask overlap check):** single-pixel ID
  probes can miss partial occlusion (e.g. a ground quad cutting across the
  bottom of a mesh or billboard). To prove X draws cleanly over Y everywhere
  they overlap:
  1. Render a frame with **only X** (debug IDs on) and record its coverage mask
     (`ids[i] != JB_DEBUG_ID_NONE`).
  2. Render a frame with **only Y** and record its coverage mask.
  3. Render the **full scene** and verify that at every overlap pixel
     (`mask_X[i] && mask_Y[i]`), `ids[i]` belongs to X's label/IDs.
  (If X is blended, temporarily run the mask check with `JB_BLEND_NONE` since
  blended pixels do not overwrite the ID plane.)

```c
static void inspect_pixel(jb_context *jb, int x, int y)
{
    int w = 0, h = 0;
    const uint32_t *ids = jb_frame_ids(jb, &w, &h);
    if (!ids || x < 0 || y < 0 || x >= w || y >= h)
        return;
    uint32_t id = ids[(size_t)y * (size_t)w + (size_t)x];
    jb_debug_draw d;
    if (id == JB_DEBUG_ID_NONE) {
        printf("(%d,%d): clear/none\n", x, y);
    } else if (id == JB_DEBUG_ID_CONSOLE) {
        printf("(%d,%d): console primitive\n", x, y);
    } else if (id != JB_DEBUG_ID_OTHER && jb_debug_record(jb, id, &d) == JB_OK) {
        printf("(%d,%d): id=%u label=%s kind=%d face=%d bucket=%d otz=%d bias=%g flags=0x%x\n",
               x, y, (unsigned)d.id, d.label ? d.label : "(none)", d.kind,
               d.face, d.bucket, (int)d.otz, (double)d.depth_bias, d.flags);
    }
}
```

## 4. `jb-view` Headless Inspection Tool

Build with `-DJB_TOOLS=ON` (`<build>/tools/jb-view/jb-view`). Deterministic
across platforms, thread counts, and backends.

```sh
jb-view png     [options] INPUT [TEXTURE.jbt]... -o FILE.png
jb-view sheet   [options] INPUT [TEXTURE.jbt]... -o FILE.png
jb-view inspect [options] INPUT [TEXTURE.jbt]...
jb-view help [VERB]
```

`INPUT` is a `.jbm` mesh (followed by `.jbt` files in texture-slot order;
missing slots render with a checker) or a `.jbt` texture. Options and files may
appear in any order; `--` ends options (so filenames starting with `-` work).
Option values that look like options (except negative numbers) and duplicate
output paths (`-o`, `--ids`, `--buckets`) are refused with status `2`.

### Common Options (All Verbs)

- **Switches (console look default):** `--scale 1..8` (1), `--dither`,
  `--perspective`, `--precise`, `--subdivision 0|8..1023` (0), `--widescreen`,
  `--geometry gte|float` (`gte`), `--backend software|vulkan` (`software`;
  falls back to software with stderr note unless `--require-vulkan`),
  `--require-vulkan` (no fallback, status `1`; combining with
  `--backend software` is a usage error, status `2`), `--threads 0..64` (0),
  `--size WxH` (`320x240`, up to `1024x512`), `--clear RRGGBB` (`202838`),
  `--max-primitives N` (`8192`), `--ot-size N` (`1024`), `--strict` (exit
  status `5` if any texture slot fell back to the checker or the frame / any
  `sheet` cell has nothing drawn).
- **Camera (`.jbm` only):** `--yaw A` (`35`), `--pitch A` (`25`, `-89..89`),
  `--distance D` (auto-framed), `--target X,Y,Z` (bounds centre), `--fov A` (`60`),
  `--rotate X,Y,Z`, `--no-lights`. Validated before drawing: non-finite values
  in `float`, eye on target, or a field of view too narrow fail with status `2`
  naming the offending options.
- **Texture (`.jbt` only):** `--palette K` (`0`), `--zoom 1..64` (auto-fit to
  9/10 of the frame; `1` draws a 1:1 rectangle, larger draws a scaled sprite via
  `jb_draw_sprite` with uneven GPU texel steps — texels are not exact `N x N`
  pixels).

### Verb-Specific Options

- **`png`** (at least one output required; paths must differ): `-o FILE` (RGB
  frame), `--ids FILE` (false-colour draw IDs: black where no pixel has an ID —
  clear or only blended writes — white for console), `--buckets FILE`
  (first-bucket map using `jb_frame_stats`'s bucket range: nearest used red ->
  green -> farthest used blue; multi-bucket faces hatched with white in `2x2`
  checks; black where no 3D draw's ID is).
- **`sheet`**: `-o FILE` (required), `--cell SPEC` (up to 64; default 8 cells:
  `base`, `dither`, `perspective`, `subdivision=32`, `2x`, `2x,precise`,
  `float`, `widescreen`), or `--rows LIST --cols LIST` (slash-separated specs),
  `--columns N` (default 4 or `--cols` count), `--cell-scale 1..8` (1).
  Spec tokens (comma-separated): `base`/`-`, `Nx`/`scale=N`, `dither`, `precise`,
  `perspective`/`persp`, `widescreen`/`16:9` (with `=on`, `=off`, `no-NAME`),
  `subdivision=T`/`subdiv=T` (`off`/`0`), `gte`, `float`, `geometry=gte|float`.
  Sheet dimensions are computed before rendering; sheets over `65535` px either
  way or `256 MiB` are refused (status `1`). Labels sit on one line and each
  column is as wide as its widest cell or label; non-multiple scales sample the
  source pixel under each output pixel's centre.
- **`inspect`**: `--json`, `--at X,Y` (up to 64; scaled frame coordinates),
  `--fail-on-undrawn`, `--limit N` (text report draw limit, default 40, `0` all;
  JSON always lists all), plus `-o`, `--ids`, `--buckets`. Each blended face
  showing no ID is probed one by one with only its own blending off and every
  other face unchanged (capped at `256`; reported as
  `pixels_unblended_in_place`, or `null` and counted in `undrawn_not_probed`
  beyond `256` without being counted as undrawn). Up to the first 256 undrawn
  draws are re-drawn alone unblended to classify `"hidden"` (overdrawn / sorted
  behind) vs `"no pixels"` (too small or transparent). JSON strings are UTF-8
  with invalid bytes and control characters written as `\u00XX`.

### `inspect --json` Top-Level Schema

- `tool` (`"jb-view"`), `version` (jitterbug version string)
- `input`: `{path, kind:"mesh", vertices, faces, materials, blended_materials, slots:[{texture, width, height}], checker_slots}` or `{path, kind:"texture", width, height, depth, palettes, palette}`
- `settings`: `{scale, geometry, dither, precise, perspective, subdivision, widescreen, width, height, clear}`
- `backend`: `jb_backend_name` string
- `frame`: `{width, height}`
- `camera` (meshes only): `{eye, target, fov, near, far, centre, radius}`
- `stats`: all `jb_stats` counters (`draws`, `draws_recorded`, `draws_refused`, `console_draws`, `refused`, `refused_results` map, `first_refused` `{result, function, detail}` or `null`, `culled_back`, `culled_near`, `culled_far`, `culled_outside`, `empty`, `dropped_full`, `faces`, `faces_recorded`, `faces_clipped`, `faces_subdivided`, `billboards_clipped`, `lines3d_clipped`, `records`, `records_limit`, `records_background`, `records_scene`, `records_overlay`, `buckets`, `bucket_nearest`, `bucket_farthest`)
- `pixels`: `{total, drawn, no_id, console, earlier, not_clear_colour}` (`no_id` covers clear and blended-only pixels)
- `draws`: array of `{id, kind, face, material, bucket, otz, records, pixels, flags, [pixels_unblended_in_place]}` (`pixels_unblended_in_place` is an integer when probed, or `null` if past the 256-face cap)
- `undrawn`: array of `{id, kind, face, bucket, reason}` (`"hidden"`, `"no pixels"`, `"not drawn alone"`)
- `undrawn_not_probed`: count of blended no-ID draws past the 256 probe cap (not counted in `undrawn`)
- `at`: array of `{x, y, colour, id, what, [draw]}` (`what` is `"no id"` with `id: 0`, `"console"`, `"earlier frame"`, `"draw"` with `draw`, or `"outside"`)
- `status`: exit code integer

### Exit Statuses (CI Gating)

| Status | Meaning |
|---|---|
| `0` | Success (no refusals; and clean under `--strict` / `--fail-on-undrawn` if passed). |
| `1` | Input read/load failed, output write failed (`stdout` included), context/frame failed (`--require-vulkan` fails here), or `sheet` exceeds `65535` px either way / `256 MiB`. |
| `2` | Bad command-line usage (including `--require-vulkan` + `--backend software`, option-like values, duplicate output paths) or unusable camera options (names the options). |
| `3` | Library refused calls during drawing (in any cell of a `sheet`); outputs/report are still written and stderr names the first refusal. |
| `4` | `inspect --fail-on-undrawn`: at least one draw recorded primitives but showed no pixel. |
| `5` | `--strict`: a texture slot fell back to the placeholder checker, or the frame (or a `sheet` cell) has nothing drawn (every pixel is the clear colour with no draw's ID). |

Precedence when multiple conditions occur: **`1 > 3 > 5 > 4`**. For CI gating,
pass `--strict` on `png`/`sheet`/`inspect` (and `--fail-on-undrawn` on
`inspect`) so missing textures, blank frames, refused calls, and hidden draws
all fail non-zero.

## 5. Fixing Sort-Order Problems (`depth_bias`, Tiling, and `sort_point`)

- **The general average-depth problem (meshes and billboards alike):** every 3D
  face sorts by the average depth of its vertices (billboards by their centre
  unless `sort_point` is set). A large ground quad spanning near-to-far has an
  average depth nearer than objects standing on its far half — so it sorts in
  front of far meshes and the lower halves of billboards alike.
- **Remedies:**
  - **Push ground back with a positive `depth_bias` (`jb_draw_mesh_ex`):**
    a large positive bias on the ground mesh shifts its bucket behind objects
    resting on it (draw ground before objects on it too, since same-bucket ties
    draw in call order).
  - **Tile large surfaces:** split big ground quads or walls into smaller tiles
    so each face's average depth stays close to the objects on it.
  - **Increase `jb_config.ot_size`:** up to `JB_LIMIT_OT_SIZE` (`65536`) if
    distant surfaces share coarse buckets.
  - **Use `jb_billboard.sort_point` for billboards on sloped/tiled ground**
    (below).
- **How `depth_bias` works (`jb_mesh_draw`, `jb_billboard`, `jb_line3d`):**
  - **Units & range:** world units (`negative` = nearer, `positive` = farther).
    Any finite `float` is accepted (non-finite fails with
    `JB_ERROR_INVALID_ARGUMENT`); the resulting bucket clamps to
    `0..ot_size - 1`, so `depth_bias` handles both small decal/shadow offsets
    and large positive biases that force a ground plane to the back buckets.
  - **Scope:** affects **only** the sorting bucket / `OTZ` — never geometry,
    clipping, fog, or `jb_frame_depth`.
  - **Per geometry path:** on `JB_GEOMETRY_GTE`, `depth_bias` is converted to
    `OTZ` units and added to `OTZ` rounded to nearest (halves away from zero),
    so biases smaller than half an `OTZ` step have no effect and moving `OTZ`
    only changes draw order when it crosses a bucket boundary. On
    `JB_GEOMETRY_FLOAT`, it is added to each vertex's depth before flooring to
    GTE depth units (biased depths nearer than the eye stay negative in the
    average), shifting the draw as if it were that much nearer or farther.
- **`jb_billboard.sort_point` (billboards on ground faces):** when a large
  ground face cannot simply be biased behind everything (e.g. undulating
  terrain where a near crest should hide a tuft behind it), pass a world-space
  `sort_point` (bucket only; sizing, culling, fog, and depth export still use
  `position`). Draw the ground first, then blend toward the ground face's
  corner nearest the eye only while the face faces the camera:
  ```text
  k = smoothstep(0.04, 0.14, dot(n, normalize(eye - base)))
  sort_point = centre + k * (nearest_corner - centre)
  ```
  Add a small negative `depth_bias` if near-tied corners round onto a farther step.

## 6. Troubleshooting

| Symptom | Likely cause | Confirm with |
|---|---|---|
| Completely blank / clear colour only | Draw calls refused, wrong winding (`culled_back`), behind camera (`culled_near`), past `z_far` (`culled_far`), or off-screen (`culled_outside`). | `jb_frame_stats` (`refused`, `first_refused_*`, `culled_*`, `empty`) or `jb-view inspect --strict` (exits `5` when nothing is drawn). |
| Checkerboard texture on mesh in `jb-view` | Missing `.jbt` argument for one or more `.jbm` texture slots. | `jb-view inspect --strict` (exits `5`, reports `input.checker_slots`). |
| Console-level frame is all black | Display never enabled (`JB_GP1_DISPLAY_ENABLE(1)`) or draw area still reset `(0,0)-(0,0)`. | `jb_gpustat(jb)` (bit 23 = disabled); `jb_vram_read` on target pixels. |
| Part of scene missing / truncated | Frame hit `jb_config.max_primitives` (especially with subdivision or many sprites). | `jb_end_frame` returns `JB_ERROR_OUT_OF_MEMORY`; `st.dropped_full > 0` and `st.records == st.records_limit`. |
| Mesh completely white / blown out | Ambient left at default `JB_RGB(255,255,255)` while adding directional lights, or textured material colour set to `255` instead of `JB_NEUTRAL` (`128`). | Check `jb_set_ambient`, `jb_material.color`, `jb-view png --no-lights`. |
| Black holes in sprite / texture | Black texel/palette entry encoded as `0x0000` (`JB_TEXEL_TRANSPARENT`) instead of `0x8000` (`JB_TEXEL_BLACK`). | `jb-view png tex.jbt -o out.png` over a coloured `--clear`. |
| Palette update has no effect | Console-level `jb_vram_load`/`jb_vram_fill` without `JB_GP0_CLEAR_CACHE`; or friendly `jb_palette_write` called twice mid-frame (only last write exists at `jb_end_frame`). | `jb_set_clut_cache(jb, 0)` test; verify palette state at `jb_end_frame`. |
| Wrong draw order / ground over objects / blinking billboards | Large ground face average depth nearer than objects on its far half, coarse `ot_size`, or wrong call order on tied buckets. | Visually inspect the PNG; prove overlap with per-object coverage masks + `jb_frame_ids` + `jb_debug_record`; fix with positive `depth_bias` on ground, tiling, or `sort_point`. |
| Blended draw missing from `jb_frame_ids` | Semi-transparent pixels do not overwrite the ID plane (non-blended write rule). | Re-test with that face's blending off while keeping other faces unchanged (as `jb-view inspect` does one by one in `pixels_unblended_in_place`). |
| GTE path refuses draw, float path works | Mesh coords overflow `int16_t` after view-scale folding, `z_far <= H/2+1` GTE units, or fog too sharp (`DQA`/`DQB`). | `st.first_refused_detail` / `jb_error_string(jb)`; compare `jb-view inspect --geometry gte` vs `float`. |
| `jb_frame_depth` returns `NULL` | Depth export is off, or `jb_set_debug_ids` is currently on (debug IDs own the plane). | Check `jb_set_debug_ids(jb, 0)` and `jb_set_depth_export(jb, 1)` return values. |
| Vulkan frames suddenly turn black | GPU device lost/reset. | `jb_end_frame` / `jb_check` returns `JB_ERROR_DEVICE_LOST`, `st.device_lost == 1`. |
