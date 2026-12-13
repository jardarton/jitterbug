# Friendly API Reference

Authoritative source: `include/jitterbug.h` (`Contexts`, `Output`, `The frame`,
`Textures`, `2D drawing`, `Sprites and text`, `Scene geometry`, `3D drawing`).

## 1. Contexts, Frames, Layers, and Output

- Create with `jb_create(&cfg, &r)` (`NULL` config = all defaults: software
  backend, 1x scale, 320x240 display, auto threads up to 16, GTE geometry,
  `JB_DEFAULT_MAX_PRIMITIVES` (8192) records, `JB_DEFAULT_OT_SIZE` (1024)
  buckets, all enhancements off). Always zero-initialise `jb_config` whole.
- Free with `jb_destroy(jb)` (joins worker threads and frees all loaded meshes
  and context memory; invalidates `jb_frame`/`jb_frame_depth`/`jb_frame_ids`
  pointers).
- Frame cycle:
  1. `jb_begin_frame(jb, clear_color)` — picks back buffer (double-buffered
     at `(0,0)` and `(0,h)` if `2*h <= 512`, else `(0,0)` and `(w,0)` if
     `2*w <= 1024`, else single-buffered at `(0,0)`), clears it with mask bit 0,
     resets records, sets 2D layer to `JB_LAYER_OVERLAY`, and calls
     `jb_gte_begin_frame`.
  2. `jb_set_layer(jb, JB_LAYER_BACKGROUND)` for 2D behind 3D, or
     `JB_LAYER_OVERLAY` (default) for 2D in front of 3D. 3D draws always go to
     the scene ordering table.
  3. `jb_end_frame(jb)` — flushes background (call order) -> 3D scene
     (farthest bucket to nearest, call order within each bucket) -> overlay
     (call order), switches display start (`GP1(05h)`), enables display on the
     first frame, and returns/clears the sticky error (matching
     `jb_error_string(jb)` on failure).
  4. `jb_frame(jb, &w, &h)` — returns tightly packed `R, G, B, A` bytes at
     `width * scale` x `height * scale`. Use `jb_frame_size(jb, &w1x, &h1x)` for
     1x logical frame dimensions (useful across 4:3 and widescreen).

### Cutout Alpha Over a Host Picture

Set `JB_FRAME_ALPHA_MASK` (`jb_config.frame_alpha` or `jb_set_frame_alpha`) and
leave `jb_set_mask(jb, 1, 0)` on when `jb_end_frame` runs. `jb_begin_frame`
clears with bit 15 off (`A = 0`), while drawn pixels write bit 15 (`A = 255`).
`A` is binary coverage (`0` or `255`), not blend opacity.

```c
jb_config cfg = {0};
cfg.frame_alpha = JB_FRAME_ALPHA_MASK;
jb_context *jb = jb_create(&cfg, NULL);

jb_set_mask(jb, 1, 0);
jb_begin_frame(jb, JB_RGB(0, 0, 0));
jb_draw_text(jb, 8, 8, JB_RGB(255, 255, 255), "OVERLAY");
if (jb_end_frame(jb) == JB_OK) {
    int w = 0, h = 0;
    const uint8_t *rgba = jb_frame(jb, &w, &h); /* A is 255 on ink, 0 on clear */
    (void)rgba;
}
jb_destroy(jb);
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
- **Textured modulation (`128` = `1.0x`):** textured `jb_material.color`,
  textured `jb_billboard.tint`, `jb_sprite.tint`, and `jb_mesh_draw.tint`
  (which multiplies any mesh's material or vertex colours before lighting) use
  `JB_NEUTRAL` (`JB_RGB(128, 128, 128)`) to leave texels/colours unchanged
  (`value * color / 128`, saturated at `255`; `255` brightens by ~2x). In all
  four fields (`jb_material.color`, `jb_mesh_draw.tint`, `jb_billboard.tint`,
  `jb_sprite.tint`), `0` means `JB_NEUTRAL` and `JB_TINT_BLACK` (`0xFF000000u`)
  means black. Set `raw = 1` on a textured draw to skip colour modulation.
- **15-bit quantisation on readback:** 15-bit VRAM keeps each channel's top 5
  bits (`c >> 3`), and `jb_frame` widens 5-bit channels back to 8-bit via
  `(c5 << 3) | (c5 >> 2)` (e.g. untextured `JB_RGB(255, 210, 80)` reads back as
  `(255, 214, 82)`).
- **15-bit VRAM texels & palette entries:** `JB_RGB15(r, g, b)` (5-bit channels
  `0..31`). `JB_TEXEL_TRANSPARENT` (`0x0000`) is never drawn;
  `JB_TEXEL_BLACK` (`0x8000`) is opaque black (blends when the primitive
  blends); OR `JB_TEXEL_SEMI` (`0x8000`) on entries that should blend under
  `JB_BLEND_*`. `jb_palette_from_rgba(rgba, count, out)` converts RGBA8:
  alpha `0` -> `0x0000`, `1..127` -> bit 15 set, `128..255` -> opaque (black
  mapped to `0x8000`).

### Creating, Updating, and Loading Textures and Meshes

- `jb_texture_create(jb, &desc, &tex)` places texels (1..256 each way;
  `JB_TEX_4BIT`, `JB_TEX_8BIT`, or `JB_TEX_15BIT`) and palette (16 or 256
  `uint16_t` entries) in free VRAM, packs 4/8-bit texels automatically, and
  clears the CLUT cache. Up to 1024 live textures per context (including the
  built-in font once used). Set `desc.repeat = 1` for power-of-two 8..256
  tiling textures.
- `jb_texture_write` updates a texel sub-rectangle; `jb_palette_write` updates
  palette entries in place and clears the CLUT cache. Both act immediately —
  because friendly draws sample VRAM at `jb_end_frame`, rewriting a palette
  mid-frame changes all draws of that texture in the same frame.
- `jb_texture_destroy(jb, &tex)` returns VRAM space to the placer.
- `jb_vram_reserve(jb, x, y, w, h)` permanently keeps the placer out of a VRAM
  rectangle (call before placing textures).
- `.jbt` files: `jb_texture_load(jb, path, &tex)`, `jb_texture_load_mem(jb,
  data, size, &tex)`, or `jb_texture_parse(jb, data, size, &desc, &palettes)`
  (requires 2-byte-aligned `data`; exposes multiple animation palettes at
  `desc.palette + k * entries` for `jb_palette_write`).
- `.jbm` files: `jb_mesh_load(jb, path, textures, slot_count, &mesh)` /
  `jb_mesh_load_mem(...)` bind one `jb_texture` per slot in order (sizes must
  match each slot exactly). Free with `jb_mesh_destroy(jb, &mesh)`.

```c
/* Procedural 4-bit repeating texture + palette animation via .jbt */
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
td.texels = texels;
td.palette = pal;
td.repeat = 1;

jb_texture checker;
jb_texture_create(jb, &td, &checker);

/* Loading a .jbt and binding it to a 1-slot .jbm mesh: */
jb_texture tex;
jb_mesh mesh;
if (jb_texture_load(jb, "rock.jbt", &tex) == JB_OK &&
    jb_mesh_load(jb, "stone.jbm", &tex, 1, &mesh) == JB_OK) {
    /* draw mesh ... */
    jb_mesh_destroy(jb, &mesh);
    jb_texture_destroy(jb, &tex);
}
```

## 3. 2D Drawing, Sprites, and Text

### 2D Primitives

- `jb_draw_poly`, `jb_draw_line`, `jb_draw_polyline`, `jb_draw_rect` accept any
  `int` frame-pixel coordinates and clip primitives that exceed hardware limits.
- **Quad winding difference:** 2D `jb_poly` quads (`vertices = 4`) use hardware
  **Z-order** (`v[0]` TL, `v[1]` TR, `v[2]` BL, `v[3]` BR). 3D `jb_mesh_face`
  quads go **anticlockwise** around the face.
- **Page-relative UVs:** `jb_poly` and `jb_rect` take texel coordinates in the
  texture page, so add `tex.u` and `tex.v` (for non-repeat textures). `jb_sprite`
  offsets from the texture's corner automatically.
- Blend modes: `JB_BLEND_NONE`, `JB_BLEND_HALF` (`B/2+F/2`), `JB_BLEND_ADD`
  (`B+F`), `JB_BLEND_SUB` (`B-F`), `JB_BLEND_QUARTER` (`B+F/4`). On textured
  primitives, only texels with bit 15 (`JB_TEXEL_SEMI`) blend.

### Sprites and Text

- `jb_draw_sprite(jb, &sp)`: draws `(sp.u, sp.v, src_w, src_h)` within
  `sp.texture` at `(sp.x, sp.y)` sized `w x h`. `src_w`/`src_h == 0` means the
  rest of the texture; `w`/`h == 0` means 1:1 with source (never empty — skip
  the draw call instead of passing 0 to hide a sprite). 1:1 draws a crisp
  un-dithered rectangle; scaled draws a textured quad.
- `jb_draw_text(jb, x, y, color, text)` and `jb_draw_text_blended(jb, x, y,
  color, blend, text)` draw ASCII 32..126 (`\n` advances 8 px down; bytes outside
  32..126 draw `?`) in jitterbug's 8x8 bitmap font (placed in VRAM lazily on the
  first visible glyph). `jb_text_size(text, &w, &h)` needs no context.

```c
jb_sprite sp = {0};
sp.texture = &checker;
sp.x = 24;
sp.y = 24;
sp.w = 64;
sp.h = 64;
sp.src_w = 32; /* repeat texture: tiles 2x2 */
sp.src_h = 32;
sp.raw = 1;
jb_draw_sprite(jb, &sp);

int tw = 0, th = 0;
jb_text_size("SCORE: 100", &tw, &th);
jb_draw_text_blended(jb, 320 - tw - 8, 8, JB_RGB(255, 224, 128), JB_BLEND_HALF, "SCORE: 100");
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
  `max(z_near, (floor(H / 2) + 1) / gte_scale)`.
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
    - `uv` is per-vertex (`uv[2*i]`, `uv[2*i+1]`), not per face-corner — so a textured cube whose faces need independent UVs (or hard normals) needs **24 vertices** (4 per face), not 8 shared corners.
    - For a non-repeat texture (`repeat == 0`), every referenced vertex must satisfy `u < texture->width` and `v < texture->height` (e.g. `0..15` for a 16x16 texture; `16` is out of range), or `jb_draw_mesh` / `jb_draw_mesh_ex` **refuses the draw** with `JB_ERROR_INVALID_ARGUMENT`. Repeat textures accept `0..255` and wrap via the texture window.
    - **Winding:** `jb_mesh_face` vertices go **anticlockwise (CCW)** as seen from the front/outside; for quads, jitterbug converts CCW `v[0], v[1], v[2], v[3]` into hardware Z-order `v[0], v[1], v[3], v[2]` (unlike 2D `jb_poly` which takes Z-order directly). Clockwise faces on single-sided materials are backface-culled (`culled_back`).
  - `jb_draw_mesh_ex(jb, &draw)` adds `depth_bias` (world units; any finite float; negative = nearer, positive = farther — e.g. positive bias on a large ground mesh to keep it behind objects standing on it), `tint` (`0` = `JB_NEUTRAL`, `JB_TINT_BLACK` = black), and `subdivision` (`0` = inherit context threshold, `JB_SUBDIVISION_OFF` (`-1`) = off, `8..1023` = edge-length threshold in 1x pixels). Zero `jb_mesh_draw` whole before setting fields.

```c
/* Hand-built textured quad (CCW from +z; for a 16x16 non-repeat texture,
 * valid UVs are 0..15, not 16. A textured cube needs 24 vertices: 4/face). */
static const jb_gte_vec quad_pos[4] = {
    {-64, -64, 0}, { 64, -64, 0}, { 64,  64, 0}, {-64,  64, 0}
};
static const jb_gte_vec quad_nrm[4] = {
    {0, 0, JB_GTE_ONE}, {0, 0, JB_GTE_ONE},
    {0, 0, JB_GTE_ONE}, {0, 0, JB_GTE_ONE}
};
static const uint8_t quad_uv[4 * 2] = {
    0, 15,  15, 15,  15, 0,  0, 0
};
static const jb_mesh_face quad_faces[1] = {
    {.v = {0, 1, 2, 3}, .vertices = 4, .material = 0}
};
jb_material quad_mat = {
    .texture = &tex, .color = JB_NEUTRAL, .blend = JB_BLEND_NONE,
    .unlit = 0, .raw = 0, .double_sided = 0
};
jb_mesh quad_mesh = {
    .vertex_count = 4, .positions = quad_pos, .normals = quad_nrm,
    .colors = NULL, .uv = quad_uv,
    .face_count = 1, .faces = quad_faces,
    .material_count = 1, .materials = &quad_mat
};
```
- **Billboards (`jb_draw_billboard`):** camera-facing quad/rectangle at
  `position` sized `width x height` world units (`height = 0` derives aspect from
  `tw x th`; `tw`/`th = 0` = rest of texture). Zero `jb_billboard` whole before
  setting fields (`sort_point` must start `NULL` if unused).
- **3D Lines (`jb_draw_line3d`):** Gouraud line `a` -> `b` with `color_a`,
  `color_b`, `blend`, `depth_bias`, clipped at near/far planes and frame.

```c
jb_camera cam = {0};
cam.eye = (jb_vec3){0.0f, 120.0f, 400.0f};
cam.target = (jb_vec3){0.0f, 0.0f, 0.0f};
cam.z_near = 32.0f;
cam.z_far = 4096.0f;
jb_set_camera(jb, &cam);

jb_set_ambient(jb, JB_RGB(64, 64, 80));
jb_light sun = {{0.4f, -0.8f, -0.4f}, JB_RGB(255, 240, 210), 1.4f};
jb_set_light(jb, 0, &sun);
jb_set_fog(jb, JB_RGB(16, 24, 48), 800.0f, 3600.0f);

jb_mat4 model = jb_mat4_rotate_y(0.5f);
jb_mesh_draw md = {0};
md.mesh = &mesh;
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
```

## 5. Runtime Switches

All switches change on a live context without recreating it:

| Setter | `jb_config` field | Default | Effect & timing |
|---|---|---|---|
| `jb_set_scale(jb, 1..8)` | `scale` | `1` | Resizes scaled VRAM; 1x VRAM preserved. |
| `jb_set_threads(jb, 0..64)` | `threads` | `0` (auto <= 16) | Worker count; pixels identical. |
| `jb_set_precise_vertices(jb, on)` | `precise_vertices` | `0` | Sub-pixel vertices above 1x only (applied at `jb_end_frame`). |
| `jb_set_perspective_correct(jb, on)` | `perspective_correct` | `0` | Perspective texturing: 1x VRAM at 1x, scaled plane only above 1x (`jb_end_frame`). |
| `jb_set_dither(jb, on)` | — | `0` | 4x4 PS1 dithering on 1x VRAM only (`jb_end_frame`). |
| `jb_set_clut_cache(jb, on)` | `clut_cache_off` | on (`0`) | Hardware CLUT cache emulation (`jb_end_frame`). |
| `jb_set_widescreen(jb, on)` | `widescreen` | `0` | Needs `cfg.widescreen = 1` at creation; takes effect next `jb_begin_frame`. |
| `jb_set_geometry(jb, mode)` | `geometry` | `JB_GEOMETRY_GTE` | `JB_GEOMETRY_GTE` or `JB_GEOMETRY_FLOAT` (per 3D draw at call time). |
| `jb_set_frame_alpha(jb, mode)` | `frame_alpha` | `JB_FRAME_ALPHA_OPAQUE` | `OPAQUE` or `MASK`; applies on next `jb_frame`. |
| `jb_set_subdivision(jb, 0\|8..1023)` | `subdivision` | `0` | Cuts large mesh faces in model space (per mesh draw at call time). |

## 6. Depth Export and `jb_frame_projection` (Host Compositing)

Enable `jb_set_depth_export(jb, 1)` to export a linear view-space depth float
per pixel matching `jb_frame` (`jb_frame_depth(jb, &w, &h)` right after
`jb_frame`):

- **Depth values:** friendly 3D draws write positive world-space view depth
  (`-z_view`); overlay 2D draws (HUD) and 24-bit displays write `0.0f` (in front
  of everything); clear, background 2D, VRAM fills/loads/copies, disabled
  displays, and pixels outside the depth window read `+INFINITY`. Blended pixels,
  transparent texels, and mask-kept pixels do not overwrite depth.
- **Note:** while `jb_set_debug_ids(jb, 1)` is active, it owns the depth plane
  and `jb_frame_depth` returns `NULL`.

Call `jb_frame_projection(jb, &proj)` to obtain the exact ideal matrices and
parameters that friendly 3D draws use, so a host renderer (OpenGL, Vulkan,
D3D, Metal) does not have to reimplement jitterbug's half-pixel offset or GTE
near-plane rules:

- **`jb_projection` fields:** `view`, `proj` (column-major, NDC `z` in `-1..1`,
  OpenGL), `proj_zo` (NDC `z` in `0..1`), `camera` (defaults applied), `geometry`,
  `width`, `height`, `scale`, `frame_width`, `frame_height`, `subpixel` (1 when
  `precise_vertices` on and `scale > 1`), `h`, `center_x`, `center_y`,
  `pixel_offset` (`0.5`), `clip_near`, `clip_far`, `gte_scale`.
- **When to call:** inside a frame after `jb_set_camera` (and before any
  widescreen/scale/precise change), or right after `jb_end_frame` if none of
  those changed. Because `jb` is `const`, errors (`JB_ERROR_INVALID_ARGUMENT`
  for unusable cameras; `JB_ERROR_UNSUPPORTED` if float matrices lose required
  accuracy) are **not** latched on the context.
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

jb_set_depth_export(jb, 1);
jb_begin_frame(jb, JB_RGB(16, 24, 48));
jb_set_camera(jb, &cam);
jb_draw_mesh(jb, &mesh, NULL);

jb_projection proj;
if (jb_end_frame(jb) == JB_OK && jb_frame_projection(jb, &proj) == JB_OK) {
    int w = 0, h = 0;
    const uint8_t *rgba = jb_frame(jb, &w, &h);
    const float *depth = jb_frame_depth(jb, &w, &h);
    if (rgba && depth) {
        double center_z = to_gl_window_depth(&proj, depth[(h / 2) * w + (w / 2)]);
        (void)center_z; /* upload rgba + converted depth to host GPU, render with proj.view & proj.proj */
    }
}
```
