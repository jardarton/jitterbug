# Friendly API Reference

Authoritative source: `include/jitterbug.h` (`Contexts`, `Output`, `The frame`,
`Textures`, `2D drawing`, `Sprites and text`, `Scene geometry`, `3D drawing`,
`Frames in flight`).

The snippets fit together: `assets_load` makes the textures and mesh that
`draw_hud`, `draw_scene`, and `render_for_compositing` take, and
`assets_free` releases them after the last frame that draws them.

## 1. Contexts, Frames, Layers, and Output

- Create with `jb_create(&cfg, &r)` (`NULL` config = all defaults: software
  backend, 1x scale, 320x240 display, auto threads up to 16, GTE geometry,
  `JB_DEFAULT_MAX_PRIMITIVES` (8192) records, `JB_DEFAULT_OT_SIZE` (1024)
  buckets, all enhancements off). Always zero-initialise `jb_config` whole.
- Free with `jb_destroy(jb)` (joins worker threads, frees loaded meshes and
  all context memory, but not ordering tables: `jb_ot_destroy` them first;
  invalidates every pointer the context returned).
- Frame cycle:
  1. `jb_begin_frame(jb, clear_color)` — **check its result**. Its first call
     allocates the frame's records and can fail with `JB_ERROR_OUT_OF_MEMORY`;
     with no frame begun, `jb_end_frame` returns a new
     `JB_ERROR_INVALID_ARGUMENT` ("no frame begun"), and `jb_check` still has
     the first failure since the last check. On success it picks the back buffer, clears it
     with mask bit 0, empties the records, makes the 2D layer
     `JB_LAYER_OVERLAY`, and calls `jb_gte_begin_frame`. Buffers are fixed at
     creation from the **reserved** width `w` (the larger of `jb_config.width`
     and, with `jb_config.widescreen`, the 16:9 width, even while widescreen
     is toggled off): two at `(0,0)` and `(0,h)` if `2*h <= 512`, else at
     `(0,0)` and `(w,0)` if `2*w <= 1024`, else one at `(0,0)`.
  2. `jb_set_layer(jb, JB_LAYER_BACKGROUND)` for 2D behind 3D, or
     `JB_LAYER_OVERLAY` (default) for 2D in front of 3D. 3D draws always go to
     the scene ordering table. Draws can go unchecked; `jb_check(jb, &detail)`
     takes the first latched failure at any point.
  3. `jb_end_frame(jb)` — flushes background (call order) -> 3D scene
     (farthest bucket to nearest, call order within each bucket) -> overlay
     (call order), shows the buffer (`GP1(05h)`), enables the display after
     the first frame, and returns and clears the sticky error
     (`jb_error_string(jb)` then gives that failure's detail).
  4. `jb_frame(jb, &w, &h)` — tightly packed `R, G, B, A` bytes of the display
     as scanned out: the display size times `scale`, including a size set by
     an explicit `GP1(08h)` display mode. `jb_frame_size(jb, &w1x, &h1x)` is
     the 1x size frames draw at (for 2D layout): inside a frame, that frame's;
     between frames, the next frame's. `NULL` from `jb_frame` means
     `JB_ERROR_OUT_OF_MEMORY` (latched).

### Cutout Alpha Over a Host Picture

Set `JB_FRAME_ALPHA_MASK` (`jb_config.frame_alpha` or `jb_set_frame_alpha`) and
leave `jb_set_mask(jb, 1, 0)` on when `jb_end_frame` runs. `jb_begin_frame`
clears with bit 15 off (`A = 0`), while drawn pixels write bit 15 (`A = 255`).
`A` is binary coverage (`0` or `255`), not blend opacity.

```c
static int render_cutout_overlay(void)
{
    jb_result r = JB_OK;
    jb_config cfg = {0};
    cfg.frame_alpha = JB_FRAME_ALPHA_MASK;
    jb_context *jb = jb_create(&cfg, &r);
    if (!jb) {
        fprintf(stderr, "jb_create: %s\n", jb_result_string(r));
        return 1;
    }

    jb_set_mask(jb, 1, 0); /* must still be on at jb_end_frame */
    if (jb_begin_frame(jb, JB_RGB(0, 0, 0)) != JB_OK) {
        fprintf(stderr, "begin frame: %s\n", jb_error_string(jb));
        jb_destroy(jb);
        return 1;
    }
    jb_draw_text(jb, 8, 8, JB_RGB(255, 255, 255), "OVERLAY");

    int w = 0, h = 0;
    const uint8_t *rgba = NULL;
    if (jb_end_frame(jb) != JB_OK || !(rgba = jb_frame(jb, &w, &h))) {
        fprintf(stderr, "frame: %s\n", jb_error_string(jb));
        jb_destroy(jb);
        return 1;
    }
    /* A is 255 on ink, 0 on the clear: composite rgba (w x h) over the host
       picture here, before the next jb_frame or jb_destroy. */
    jb_destroy(jb);
    return 0;
}
```

## 2. Textures, Palettes, and Asset Loading

### Colour Scales

- **Untextured draws (`0..255` scale, `255` = full):** fills, untextured 2D
  primitives, 3D lines, text, lights, ambient, fog, **and untextured
  `jb_material.color` / untextured `jb_billboard.tint` (`texture == NULL`)**
  take direct `JB_RGB(r, g, b)` values (`0..0xFFFFFF`) where `255` is full
  brightness. Note: in `jb_material.color` and `jb_billboard.tint`, `0` still
  defaults to `JB_NEUTRAL` (`128, 128, 128`, mid-grey), so pass `JB_TINT_BLACK`
  (`0xFF000000u`) for black and `JB_RGB(255, ...)` for full brightness.
- **Texel modulation (`128` = `1.0x`):** a textured draw's colour (textured
  `jb_material.color` after lighting, textured `jb_billboard.tint`,
  `jb_sprite.tint`) multiplies each 5-bit texel channel: undithered,
  `min(31, (texel5 * colour8) >> 7)`, so `JB_NEUTRAL` leaves texels unchanged
  and `255` nearly doubles them. With dithering on (1x), the dither offset is
  added to `(texel5 * colour8) >> 4` before the result is cut to 5 bits, so
  even a neutral colour can change texels; `raw = 1` skips modulation.
- **Mesh tint (`jb_mesh_draw.tint`):** a different stage: it multiplies each
  vertex's 8-bit input colour (from `jb_mesh.colors` or `jb_material.color`)
  by `tint / 128`, saturated at `255`, **before** lighting.
- In `jb_material.color`, `jb_mesh_draw.tint`, `jb_billboard.tint`, and
  `jb_sprite.tint`, `0` means `JB_NEUTRAL` and `JB_TINT_BLACK` (`0xFF000000u`)
  means black.
- **15-bit quantisation on readback:** 15-bit VRAM keeps each channel's top 5
  bits (`c >> 3`), and `jb_frame` widens 5-bit channels back to 8-bit via
  `(c5 << 3) | (c5 >> 2)` (e.g. untextured `JB_RGB(255, 210, 80)` reads back as
  `(255, 214, 82)`).
- **15-bit VRAM texels & palette entries:** `JB_RGB15(r, g, b)` (5-bit channels
  `0..31`, bit 15 clear). `0x0000` (`JB_TEXEL_TRANSPARENT`) is never drawn.
  `0x8000` (`JB_TEXEL_BLACK`) is visible black, but bit 15 makes it blend
  when the draw blends; use a near-black with bit 15 clear (`JB_RGB15(1, 1,
  1)` = `0x0421`) where black must stay opaque. OR `JB_TEXEL_SEMI` (`0x8000`)
  into entries that should blend under `JB_BLEND_*`.
  `jb_palette_from_rgba(rgba, count, out)` converts RGBA8: alpha `0` ->
  `0x0000`, `1..127` -> bit 15 set, `128..255` -> bit 15 clear (except black,
  which becomes `0x8000` so it is drawn).

### Creating, Updating, and Loading Textures and Meshes

- `jb_texture_create(jb, &desc, &tex)` places texels (1..256 each way;
  `JB_TEX_4BIT`, `JB_TEX_8BIT`, or `JB_TEX_15BIT`) and palette (16 or 256
  `uint16_t` entries) in free VRAM, packs 4/8-bit texels automatically, and
  clears the CLUT cache. Up to 1024 live textures per context (including the
  built-in font once used). Set `desc.repeat = 1` for power-of-two 8..256
  tiling textures.
- **What is copied and what must stay live:**
  - `jb_texture_create`, `jb_texture_write`, and `jb_palette_write` copy their
    texel and palette arrays into VRAM at once.
  - A friendly draw copies its structs and the `jb_texture` handle (the
    texture's place), **not** the texels: VRAM is sampled at `jb_end_frame`.
    Do not destroy a texture, or let its space be reused, before the
    `jb_end_frame` of the last frame that draws it.
  - So one texture cannot show two palette states in one frame: a palette
    rewritten between two draws shows its last colours in both. Use separate
    textures (separate CLUTs) for variants within a frame.
  - `jb_mesh_load`/`jb_mesh_load_mem` copy the file's arrays and the
    `jb_texture` handles for its slots, not texture contents; the bound
    textures must stay live for every frame that draws the mesh, or it
    shows whatever their place in VRAM holds.
- `jb_texture_destroy(jb, &tex)` returns VRAM space to the placer. A draw with a
  destroyed texture is not refused: it shows what that VRAM holds by then.
- `jb_vram_reserve(jb, x, y, w, h)` permanently keeps the placer out of a VRAM
  rectangle (call before placing textures).
- `.jbt` files: `jb_texture_load(jb, path, &tex)`, `jb_texture_load_mem(jb,
  data, size, &tex)`, or `jb_texture_parse(jb, data, size, &desc, &palettes)`
  (requires 2-byte-aligned `data`; exposes multiple animation palettes at
  `desc.palette + k * entries` for `jb_palette_write`).
- `.jbm` files: `jb_mesh_load(jb, path, textures, slot_count, &mesh)` /
  `jb_mesh_load_mem(...)` bind one `jb_texture` per slot in order; a texture
  whose width or height differs from its slot's fails the load. Free with
  `jb_mesh_destroy(jb, &mesh)` (`jb_destroy` frees any left).

```c
typedef struct demo_assets {
    jb_texture checker; /* procedural 16 x 16 4-bit repeat texture */
    jb_texture rock;    /* rock.jbt, bound to stone.jbm's slot 0 */
    jb_mesh stone;
} demo_assets;

/* 0 with everything loaded; 1 with nothing left allocated. */
static int assets_load(jb_context *jb, demo_assets *a)
{
    static const uint16_t pal[16] = {
        JB_TEXEL_TRANSPARENT, JB_RGB15(24, 24, 24), JB_RGB15(10, 12, 16)
    };
    uint8_t texels[16 * 16];
    for (int i = 0; i < 16 * 16; ++i)
        texels[i] = (uint8_t)((((i & 15) >> 3) ^ ((i >> 4) >> 3)) ? 1 : 2);

    jb_texture_desc td = {0};
    td.width = 16;
    td.height = 16;
    td.depth = JB_TEX_4BIT;
    td.texels = texels; /* copied into VRAM by jb_texture_create */
    td.palette = pal;
    td.repeat = 1;

    memset(a, 0, sizeof *a);
    if (jb_texture_create(jb, &td, &a->checker) != JB_OK) {
        fprintf(stderr, "checker: %s\n", jb_error_string(jb));
        return 1;
    }
    if (jb_texture_load(jb, "rock.jbt", &a->rock) != JB_OK) {
        fprintf(stderr, "rock.jbt: %s\n", jb_error_string(jb));
        jb_texture_destroy(jb, &a->checker);
        return 1;
    }
    if (jb_mesh_load(jb, "stone.jbm", &a->rock, 1, &a->stone) != JB_OK) {
        fprintf(stderr, "stone.jbm: %s\n", jb_error_string(jb));
        jb_texture_destroy(jb, &a->rock);
        jb_texture_destroy(jb, &a->checker);
        return 1;
    }
    return 0;
}

/* After the last jb_end_frame that draws them; before jb_destroy. */
static void assets_free(jb_context *jb, demo_assets *a)
{
    jb_mesh_destroy(jb, &a->stone);
    jb_texture_destroy(jb, &a->rock);
    jb_texture_destroy(jb, &a->checker);
}
```

## 3. 2D Drawing, Sprites, and Text

### 2D Primitives

- `jb_draw_poly`, `jb_draw_line`, `jb_draw_polyline`, `jb_draw_rect` accept any
  `int` frame-pixel coordinates and clip primitives that exceed hardware limits.
- **Quad winding difference:** 2D `jb_poly` quads (`vertices = 4`) use hardware
  **Z-order** (`v[0]` TL, `v[1]` TR, `v[2]` BL, `v[3]` BR). 3D `jb_mesh_face`
  quads go **anticlockwise** around the face.
- **2D `jb_poly` / `jb_rect` UVs** are page coordinates `0..255`. For a
  non-repeat texture, add `tex.u`, `tex.v` to texel coordinates inside the
  texture (its texels are `tex.u .. tex.u + width - 1`). For a repeat texture
  (`tex.repeat != 0`), any `0..255` repeats the texture, tiled from the
  page's `(0, 0)`, so tile-relative UVs work. `jb_sprite` offsets from the
  texture's corner itself.
- Blend modes: `JB_BLEND_NONE`, `JB_BLEND_HALF` (`B/2+F/2`), `JB_BLEND_ADD`
  (`B+F`), `JB_BLEND_SUB` (`B-F`), `JB_BLEND_QUARTER` (`B+F/4`). On textured
  primitives, only texels with bit 15 (`JB_TEXEL_SEMI`) blend.

### Sprites and Text

- `jb_draw_sprite(jb, &sp)`: draws `(sp.u, sp.v, src_w, src_h)` within
  `sp.texture` at `(sp.x, sp.y)` sized `w x h`. `src_w`/`src_h == 0` means the
  rest of the texture; `w`/`h == 0` means 1:1 with source (never empty — skip
  the draw call instead of passing 0 to hide a sprite). 1:1 draws a crisp
  un-dithered rectangle; scaled draws a textured quad. A repeat texture's
  source may run past its edge to the page's last texel, tiling it.
- `jb_draw_text(jb, x, y, color, text)` and `jb_draw_text_blended(jb, x, y,
  color, blend, text)` draw ASCII 32..126 (`\n` advances 8 px down; bytes outside
  32..126 draw `?`) in jitterbug's 8x8 bitmap font (placed in VRAM lazily on the
  first visible glyph). `jb_text_size(text, &w, &h)` needs no context.

```c
/* Between jb_begin_frame (succeeded) and jb_end_frame; checker stays live
   until that jb_end_frame. Failures are latched for jb_end_frame. */
static void draw_hud(jb_context *jb, const jb_texture *checker)
{
    jb_sprite sp = {0};
    sp.texture = checker;
    sp.x = 24;
    sp.y = 24;
    sp.w = 64;
    sp.h = 64;
    sp.src_w = 32; /* past the 16 x 16 texture: a repeat texture tiles 2 x 2 */
    sp.src_h = 32;
    sp.raw = 1;
    jb_draw_sprite(jb, &sp);

    int fw = 0, fh = 0, tw = 0, th = 0;
    jb_frame_size(jb, &fw, &fh); /* 1x frame size; 427 wide with widescreen on */
    jb_text_size("SCORE: 100", &tw, &th);
    jb_draw_text_blended(jb, fw - tw - 8, 8, JB_RGB(255, 224, 128), JB_BLEND_HALF,
                         "SCORE: 100");
}
```

## 4. 3D Scene, Camera, Lights, Fog, Meshes, Billboards, and Lines

World space is right-handed with `+y` up; in view space the camera looks down
`-z`. All `jb_sinf`, `jb_cosf`, `jb_tanf`, `jb_vec3_*`, and `jb_mat4_*` helpers
are deterministic across platforms. `jb_mat4` is column-major (`p' = M * p`):
`jb_mat4_identity(void)`, `jb_mat4_translate(float x, float y, float z)`,
`jb_mat4_scale(float x, float y, float z)`, `jb_mat4_rotate_x(float radians)`,
`jb_mat4_rotate_y(float radians)`, `jb_mat4_rotate_z(float radians)`,
`jb_mat4_mul(const jb_mat4 *a, const jb_mat4 *b)` (`NULL` = identity; applies
`b` then `a`), `jb_mat4_trs(jb_vec3 t, jb_vec3 r, jb_vec3 s)` (`T * Rz * Ry *
Rx * S`, radians), `jb_mat4_look_at(jb_vec3 eye, jb_vec3 target, jb_vec3 up)`,
and `jb_mat4_transform_point(const jb_mat4 *m, jb_vec3 p)`.

- **Camera (`jb_set_camera`):** defaults are `eye = (0,0,0)`, `target = (0,0,0)`
  (looks down `-z`), `up = (0,1,0)`, `fov_y = 60`, `z_near = 32`, `z_far = 4096`.
  Setting `projection > 0` sets the projection distance `H` in 1x pixels directly
  (overriding `fov_y`). On `JB_GEOMETRY_GTE`, view space scales by a power of two
  putting `z_far <= 32767`, and the effective near plane is
  `max(z_near, (floor(H / 2) + 1) / gte_scale)`. `jb_set_camera` refuses
  non-finite values, an eye on its target, and similar; a camera it accepts
  can still be refused by the 3D draws (on the GTE path, `H` outside
  `1..65535`, e.g. a very narrow `fov_y`).
- **Lights (`jb_set_ambient`, `jb_set_light`):** a new context starts with
  ambient `JB_RGB(255, 255, 255)` and all 3 directional lights (`0..2`) off.
  **Lower ambient** when adding directional lights or they add on top of full
  white. `jb_light.direction` is the direction light travels (`(0, -1, 0)` shines
  down); `intensity == 0` means `1.0` (up to `7.99`; fade out via `color`, not
  `intensity`). Pass `NULL` or `color = 0` to turn a light off.
- **Fog (`jb_set_fog(jb, color, start, end)`):** console depth cue linear in
  `1/z`; `end = 0` disables fog. On the GTE path, overly sharp fog (`start` too
  close to `end`) can overflow `DQA`/`DQB` and make 3D draws fail.
- **Meshes (`jb_draw_mesh`, `jb_draw_mesh_ex`):**
  - `jb_mesh`:
    - `int vertex_count` (`1..65536`), `const jb_gte_vec *positions` (`int16_t x, y, z` model-space positions)
    - `const jb_gte_vec *normals` (optional; 4.12 unit vectors of length `JB_GTE_ONE` = `4096`; `NULL` = flat face normals)
    - `const uint32_t *colors` (optional; per-vertex `JB_RGB`, replaces `jb_material.color`; `NULL` = use material colour)
    - `const uint8_t *uv` (optional; flat per-vertex byte array of `2 * vertex_count` bytes: `u = uv[2*i]`, `v = uv[2*i+1]`; `NULL` = `(0, 0)`)
    - `int face_count` (`>= 0`), `const jb_mesh_face *faces`
    - `int material_count` (`1..65536` when `face_count > 0`), `const jb_material *materials`
  - `jb_mesh_face`: `uint16_t v[4]` (vertex indices), `uint16_t vertices` (`3` or `4`), `uint16_t material` (index into `materials`).
  - `jb_material`: `const jb_texture *texture` (`NULL` = untextured), `uint32_t color` (`JB_RGB`; `0` = `JB_NEUTRAL`, `JB_TINT_BLACK` = black), `int blend` (`JB_BLEND_*`), `int unlit` (non-zero skips lighting), `int raw` (textured only: skips colour modulation), `int double_sided` (non-zero disables backface culling).
  - **Per-vertex UVs, UV bounds, and winding:**
    - `uv` is per-vertex (`uv[2*i]`, `uv[2*i+1]`), not per face-corner — so a textured cube whose faces need independent UVs (or hard normals) needs **24 vertices** (4 per face), not 8 shared corners. Mesh UVs count from the texture's corner (no `tex.u` offset).
    - For a non-repeat texture with a size (`width > 0` and `height > 0`, as every created or loaded texture has), every referenced vertex must satisfy `u < width` and `v < height` (`0..15` for a 16x16 texture; `16` is out of range), or `jb_draw_mesh` / `jb_draw_mesh_ex` **refuses the draw** with `JB_ERROR_INVALID_ARGUMENT`. Repeat textures accept `0..255` and wrap; a hand-made `jb_texture` with width or height `0` is not checked against a size.
    - **Winding:** `jb_mesh_face` vertices go **anticlockwise (CCW)** as seen from the front/outside; for quads, jitterbug converts CCW `v[0], v[1], v[2], v[3]` into hardware Z-order `v[0], v[1], v[3], v[2]` (unlike 2D `jb_poly` which takes Z-order directly). Clockwise faces on single-sided materials are backface-culled (`culled_back`).
  - `jb_draw_mesh_ex(jb, &draw)` adds `depth_bias` (world units; any finite float; negative = nearer, positive = farther — e.g. positive bias on a large ground mesh to keep it behind objects standing on it), `tint` (above), and `subdivision` (`0` = inherit context threshold, `JB_SUBDIVISION_OFF` (`-1`) = off, `8..1023` = edge-length threshold in 1x pixels). Zero `jb_mesh_draw` whole before setting fields.

```c
/* tex: a live 16 x 16 non-repeat texture, so u, v run 0..15 (16 is refused).
   Draws one frame; on failure jb_error_string(jb) has the detail. */
static jb_result draw_textured_quad(jb_context *jb, const jb_texture *tex)
{
    static const jb_gte_vec pos[4] = {
        {-64, -64, 0}, {64, -64, 0}, {64, 64, 0}, {-64, 64, 0} /* CCW seen from +z */
    };
    static const jb_gte_vec nrm[4] = {
        {0, 0, JB_GTE_ONE}, {0, 0, JB_GTE_ONE}, {0, 0, JB_GTE_ONE}, {0, 0, JB_GTE_ONE}
    };
    static const uint8_t uv[4 * 2] = {0, 15, 15, 15, 15, 0, 0, 0};
    static const jb_mesh_face face = {.v = {0, 1, 2, 3}, .vertices = 4, .material = 0};

    jb_material mat = {0};
    mat.texture = tex;
    mat.color = JB_NEUTRAL;
    jb_mesh mesh = {0};
    mesh.vertex_count = 4;
    mesh.positions = pos;
    mesh.normals = nrm;
    mesh.uv = uv;
    mesh.face_count = 1;
    mesh.faces = &face;
    mesh.material_count = 1;
    mesh.materials = &mat;

    jb_camera cam = {0};
    cam.eye = (jb_vec3){0.0f, 0.0f, 240.0f}; /* on the +z side, facing the quad */
    cam.z_near = 32.0f;
    cam.z_far = 1024.0f;

    jb_result r = jb_set_camera(jb, &cam);
    if (r == JB_OK)
        r = jb_begin_frame(jb, JB_RGB(16, 24, 48));
    if (r != JB_OK)
        return r;
    jb_draw_mesh(jb, &mesh, NULL); /* mesh, mat and tex are read until here... */
    return jb_end_frame(jb);       /* ...and tex's VRAM is sampled here */
}
```

- **Billboards (`jb_draw_billboard`):** camera-facing quad/rectangle at
  `position` sized `width x height` world units (`height = 0` derives aspect from
  `tw x th`; `tw`/`th = 0` = rest of texture). Zero `jb_billboard` whole before
  setting fields (`sort_point` must start `NULL` if unused).
- **3D Lines (`jb_draw_line3d`):** Gouraud line `a` -> `b` with `color_a`,
  `color_b`, `blend`, `depth_bias`, clipped at near/far planes and frame.

```c
/* Between jb_begin_frame (succeeded) and jb_end_frame; mesh and the textures
   bound to its materials stay live until that jb_end_frame. */
static void draw_scene(jb_context *jb, const jb_mesh *mesh)
{
    jb_camera cam = {0};
    cam.eye = (jb_vec3){0.0f, 120.0f, 400.0f};
    cam.target = (jb_vec3){0.0f, 0.0f, 0.0f};
    cam.z_near = 32.0f;
    cam.z_far = 4096.0f;
    jb_set_camera(jb, &cam);

    jb_set_ambient(jb, JB_RGB(64, 64, 80)); /* lower than the default full white */
    jb_light sun = {{0.4f, -0.8f, -0.4f}, JB_RGB(255, 240, 210), 1.4f};
    jb_set_light(jb, 0, &sun);
    jb_set_fog(jb, JB_RGB(16, 24, 48), 800.0f, 3600.0f);

    jb_mat4 model = jb_mat4_rotate_y(0.5f);
    jb_mesh_draw md = {0};
    md.mesh = mesh;
    md.model = &model;
    md.depth_bias = -4.0f;
    md.subdivision = 32;
    jb_draw_mesh_ex(jb, &md);

    jb_billboard bb = {0};
    bb.position = (jb_vec3){0.0f, 80.0f, 0.0f};
    bb.width = 48.0f;
    bb.height = 48.0f;
    bb.tint = JB_RGB(255, 220, 96);
    bb.blend = JB_BLEND_ADD;
    jb_draw_billboard(jb, &bb);

    jb_line3d axis = {
        {0.0f, 0.0f, 0.0f}, {0.0f, 100.0f, 0.0f},
        JB_RGB(255, 64, 64), JB_RGB(255, 255, 64), JB_BLEND_NONE, 0.0f
    };
    jb_draw_line3d(jb, &axis);
}
```

## 5. Runtime Switches

All switches change on a live context without recreating it:

| Setter | `jb_config` field | Default | Effect & timing |
|---|---|---|---|
| `jb_set_scale(jb, 0..8)` | `scale` | `1` | `0` or `1` = 1x; negative -> `INVALID_ARGUMENT`, above 8 -> `UNSUPPORTED`. Remakes the scaled picture from the kept 1x VRAM; a depth or ID plane is emptied until redrawn. |
| `jb_set_threads(jb, 0..64)` | `threads` | `0` (auto <= 16) | Requested worker count including the caller as worker 0 (at most `n - 1` OS threads started; software rasterisation, large mesh draws and eligible `jb_frame` widening runs on both backends; lazily started on Vulkan and grows only); results identical for the same inputs and successful allocations. |
| `jb_set_precise_vertices(jb, on)` | `precise_vertices` | `0` | Sub-pixel vertices above 1x only (applied at `jb_end_frame`). |
| `jb_set_perspective_correct(jb, on)` | `perspective_correct` | `0` | Perspective texturing: 1x VRAM at 1x, scaled plane only above 1x (`jb_end_frame`). |
| `jb_set_dither(jb, on)` | — | `0` | 4x4 PS1 dithering on 1x VRAM only (`jb_end_frame`). |
| `jb_set_clut_cache(jb, on)` | `clut_cache_off` | on (`0`) | Hardware CLUT cache emulation (`jb_end_frame`). |
| `jb_set_exact_1x(jb, on)` | — | `1` | Above 1x, turn off to skip the separate 1x pass for non-fill primitives. Averaging scaled pixels on demand can change VRAM read-back, indexed textures, palettes and 24-bit display. |
| `jb_set_widescreen(jb, on)` | `widescreen` | `0` | Needs `cfg.widescreen = 1` at creation (else `UNSUPPORTED`). Frames draw at the new width from the next `jb_begin_frame`; the display takes it at that frame's `jb_end_frame` (at once before the first frame). An explicit `GP1(08h)` mode keeps its own size. |
| `jb_set_geometry(jb, mode)` | `geometry` | `JB_GEOMETRY_GTE` | `JB_GEOMETRY_GTE` or `JB_GEOMETRY_FLOAT` (per 3D draw at call time). |
| `jb_set_frame_alpha(jb, mode)` | `frame_alpha` | `JB_FRAME_ALPHA_OPAQUE` | `OPAQUE` or `MASK`; applies on next `jb_frame`. |
| `jb_set_subdivision(jb, 0\|8..1023)` | `subdivision` | `0` | Cuts large mesh faces in model space (per mesh draw at call time). |

## 6. Depth Export and `jb_frame_projection` (Host Compositing)

`jb_set_depth_export(jb, 1)` (check the result: it allocates) exports a linear
view-space depth per pixel; read it with `jb_frame_depth(jb, &w, &h)` right
after `jb_frame` (same size).

- **Values:** each pixel keeps the depth of the **last** draw that wrote it,
  in draw order like its colour, not the nearest. Friendly 3D draws write
  positive view depth in world units. Console polygons whose vertices match
  recent GTE projections write `SZ` in **GTE units**, not the world units the
  `jb_frame_projection` formula below assumes. Overlay 2D draws (HUD), other
  console primitives, and 24-bit displays write `0.0f` (in front of
  everything). The clear, background 2D, VRAM fills/loads/copies, disabled
  displays, and pixels outside the depth window read `+INFINITY`. Blended
  pixels, transparent `0x0000` texels, and mask-kept pixels write nothing.
- **Off, or failed:** `jb_frame_depth` returns `NULL` with no error while depth
  export is off or debug IDs are on (they take the plane). With export on and
  IDs off, `NULL` means `JB_ERROR_OUT_OF_MEMORY`: check `jb_check` with nothing
  else latched (straight after `jb_end_frame`) to tell the two apart.
- **Empty planes:** after `jb_set_scale`, or when debug IDs are turned off,
  every depth is `+INFINITY` until drawn again.

Call `jb_frame_projection(jb, &proj)` to obtain the exact ideal matrices and
parameters that friendly 3D draws use, so a host renderer (OpenGL, Vulkan,
D3D, Metal) does not have to reimplement jitterbug's half-pixel offset or GTE
near-plane rules:

- **`jb_projection` fields:** `view`, `proj` (column-major, NDC `z` in `-1..1`,
  OpenGL), `proj_zo` (NDC `z` in `0..1`), `camera` (defaults applied), `geometry`,
  `width`, `height`, `scale`, `frame_width`, `frame_height`, `subpixel` (1 when
  `precise_vertices` on and `scale > 1`), `h`, `center_x`, `center_y`,
  `pixel_offset` (`0.5`), `clip_near`, `clip_far`, `gte_scale`.
- **Current state, not frame history:** it describes the context as it is at
  the call. Take one per camera and geometry path used, inside the frame,
  after `jb_set_camera`, with `scale` and `precise_vertices` already as they
  will be at `jb_end_frame`. Calling it after `jb_end_frame` is right only if
  none of that (nor widescreen) has changed since the draws. A display area
  moved with `GP1(05h)` or a `GP1(08h)` mode of another size is not
  reflected.
- **Errors are not latched:** `JB_ERROR_INVALID_ARGUMENT` for a camera the
  path's draws refuse, `JB_ERROR_UNSUPPORTED` when float matrices cannot hold
  it; `*out` is zeroed and the latch and `jb_error_string(jb)` are untouched.
  Report the returned result (`jb_result_string`), never `jb_error_string`.
- **Vulkan Y-axis:** `proj`/`proj_zo` have NDC `+y` up; for Vulkan either use a
  negative viewport height or negate `m[1]`, `m[5]`, `m[9]`, `m[13]`.
- **Converting exported depth `d` to host window depth `0..1`:**
  - `d == +INFINITY` (or `!(d <= 1e30f)`): `1.0`.
  - `d <= 0.0f` (overlay HUD): `0.0` (use a `LESS` depth test if the HUD must
    win ties against host geometry at the near plane; `LEQUAL` lets host `0.0`
    overwrite HUD `0.0`).
  - Through `proj` (`-1..1`): `clamp(0.5 * (proj.m[14] / d - proj.m[10]) + 0.5, 0, 1)`.
  - Through `proj_zo` (`0..1`): `clamp(proj_zo.m[14] / d - proj_zo.m[10], 0, 1)`.

```c
static double to_gl_window_depth(const jb_projection *p, float d)
{
    if (!(d <= 1e30f))
        return 1.0;
    if (d <= 0.0f)
        return 0.0;
    double z = 0.5 * ((double)p->proj.m[14] / (double)d - (double)p->proj.m[10]) + 0.5;
    return z < 0.0 ? 0.0 : (z > 1.0 ? 1.0 : z);
}

/* jb with debug IDs off; mesh (and its textures) live. */
static int render_for_compositing(jb_context *jb, const jb_camera *cam, const jb_mesh *mesh)
{
    if (jb_set_depth_export(jb, 1) != JB_OK || jb_set_camera(jb, cam) != JB_OK ||
        jb_begin_frame(jb, JB_RGB(16, 24, 48)) != JB_OK) {
        fprintf(stderr, "setup: %s\n", jb_error_string(jb));
        return 1;
    }
    /* Taken now: the camera and geometry path of the draws below, and the
       scale and precise setting that will hold at jb_end_frame. */
    jb_projection proj;
    jb_result pr = jb_frame_projection(jb, &proj);
    if (pr != JB_OK) { /* not latched: jb_error_string(jb) is not about this */
        fprintf(stderr, "jb_frame_projection: %s\n", jb_result_string(pr));
        jb_end_frame(jb);
        return 1;
    }
    jb_draw_mesh(jb, mesh, NULL);
    if (jb_end_frame(jb) != JB_OK) {
        fprintf(stderr, "end frame: %s\n", jb_error_string(jb));
        return 1;
    }

    int w = 0, h = 0, dw = 0, dh = 0;
    const uint8_t *rgba = jb_frame(jb, &w, &h);
    const float *depth = rgba ? jb_frame_depth(jb, &dw, &dh) : NULL; /* dw, dh == w, h */
    if (!rgba || !depth) {
        const char *why = NULL;
        if (jb_check(jb, &why) == JB_OK) /* nothing latched since jb_end_frame */
            why = "depth export off, or debug IDs on";
        fprintf(stderr, "readback: %s\n", why);
        return 1;
    }
    double centre = to_gl_window_depth(&proj, depth[(size_t)(dh / 2) * (size_t)dw + (size_t)(dw / 2)]);
    (void)centre; /* upload rgba and the converted depths; draw with proj.view, proj.proj */
    return 0;
}
```

## 7. Frames in Flight (Asynchronous Vulkan Read-Back)

`jb_frame_submit(jb, flags)` and `jb_frame_get(jb, &out)` split `jb_frame` into
two halves so a program can build frame `n + 1` while the Vulkan backend draws
and reads back frame `n` (`JB_FRAMES_IN_FLIGHT = 2`; opt-in, works on both
friendly and console contexts, byte-identical to `jb_frame` / `jb_frame_depth` /
`jb_frame_ids` / `jb_frame_stats` / `jb_frame_projection` at the submit while
the backend stays healthy). On the software backend, `jb_frame_submit` captures
synchronously straight into the slot's host buffer with no speed-up
(`jb_frame_ready` returns `1` whenever a frame is pending).

- **Flags (`jb_frame_submit`):** `0`, `JB_SUBMIT_DEPTH` (`1`), and/or
  `JB_SUBMIT_IDS` (`2`). Requesting depth when depth export is off (or debug IDs
  are on), or IDs when debug IDs are off, yields `NULL` in `jb_frame_result`
  with no error.
- **`jb_frame_result`:** `rgba`, `width`, `height`, `depth` (or `NULL`), `ids`
  (or `NULL`), `stats`, `projection` (for settings at submit, or `NULL` if
  `jb_frame_projection` failed then), `number` (1-based wrapping `uint32_t`
  submission count), `device_lost`.
  - For compositing, use `f.depth` and `f.projection` from `jb_frame_result`
    directly (and queue your own animation tick with the submit so host shapes
    match the collected frame).
  - For debug IDs, `jb_debug_record` describes the frame `jb_end_frame` ended
    *last*: collect and look up descriptions before the next `jb_end_frame` or
    disabling IDs (or copy them while current); `jb_frame_ids` is the
    synchronous alternative.
- **Pointer lifetime and allocations:** `jb_frame_result` pointers stay valid
  until the **next `jb_frame_get`** or **`jb_destroy`** (rotating across `3`
  host buffer sets; `jb_frame_submit` and `GP1(00h)` do not invalidate them).
  `jb_frame_submit` allocates on demand; `jb_frame_get` never allocates.
- **Device loss:** once the backend has failed, a valid submit with room and
  host memory still enqueues a failed frame (`JB_OK`), every pending frame comes
  back with `JB_OK`, `device_lost = 1`, black `rgba` (in its captured
  alpha/display mode), and `+INFINITY` depth or `JB_DEBUG_ID_NONE` IDs only for
  whichever plane was captured (`NULL` otherwise) without waiting (captured
  metadata remains), and `jb_frame_ready` returns `1` for any pending frame (`0`
  when empty). Check `f.device_lost` or `jb_check` (once any earlier sticky
  error is consumed).
- **What waits on Vulkan:** on a healthy device, actual synchronous device
  read-backs (`jb_frame`/`jb_frame_save_png` with display on,
  `jb_frame_depth`/`jb_frame_ids` with an active plane on a shown 15-bit
  display, `jb_vram_read`, completed `GP0(C0h)`, partial-word paletted
  `jb_texture_write`) and buffer-rebuilding switches (`jb_set_scale` reaching
  buffer replacement; `jb_set_depth_export`/`jb_set_debug_ids` allocating,
  replacing or dropping the device plane — not same-value calls, early refusals,
  or `jb_set_depth_export` while debug IDs own the plane) drain all queued
  device work including pending frames without dropping them. Skipping a copy
  does not guarantee a full drain, though submitting GPU work can still hit
  batch-ring backpressure.

```c
static int run_inflight_loop(jb_context *jb, const jb_mesh *mesh, int ticks)
{
    for (int t = 0; t < ticks; ++t) {
        if (jb_begin_frame(jb, JB_RGB(16, 24, 48)) != JB_OK)
            return 1;
        draw_scene(jb, mesh);
        if (jb_end_frame(jb) != JB_OK || jb_frame_submit(jb, JB_SUBMIT_DEPTH) != JB_OK)
            return 1;
        if (jb_frame_pending(jb) == JB_FRAMES_IN_FLIGHT) {
            jb_frame_result f;
            if (jb_frame_get(jb, &f) != JB_OK || f.device_lost)
                return 1;
            /* Present f.rgba (f.width x f.height), f.depth and f.projection
               (tick t - 1) here; valid until the next jb_frame_get. */
        }
    }
    while (jb_frame_pending(jb) > 0) {
        jb_frame_result f;
        if (jb_frame_get(jb, &f) != JB_OK || f.device_lost)
            return 1;
        /* Present remaining drained frame(s). */
    }
    return 0;
}
```
