# Console API Reference

Authoritative source: `include/jitterbug.h` (`The GPU's ports`, `VRAM`,
`Drawing`, `The ordering table`, `Geometry`, `Helpers`).

## When to Use the Console Level

Use the console level when you need:
- Direct PS1 homebrew porting or raw GP0/GP1 command-stream replay.
- Manual VRAM render targets, VRAM-to-VRAM copies, or raw 16-bit readbacks.
- Explicit ordering tables (`jb_ot`) or direct fixed-point GTE register control.
- Exact hardware conformance without friendly-level clipping or frame records.

Console-level calls act in call order on the 1024x512 VRAM. A backend may
queue primitives (worker threads, the GPU), but every call that reads pixels
(`jb_vram_read`, `jb_gpuread`, `jb_frame`, ...) waits for them, so the queue is
never visible. An ordering table (`jb_ot`) holds its records until
`jb_ot_draw` by design. Nothing here allocates except `jb_ot_create`.

## 1. GP0 / GP1 Ports and Initial State

`jb_create` starts a context with VRAM and every GTE register zeroed, drawing
state reset, **display disabled**, and **drawing area `(0,0)-(0,0)` (one
pixel)**. `GP1(00h)` resets the same GPU and display state (display off,
display area `(0,0)`, display mode, `GP0(E1h-E6h)` including draw area and
offset) but **keeps VRAM and the GTE registers**. Without
`jb_begin_frame`/`jb_end_frame`, you must set the draw area and enable the
display yourself:

- `jb_gp0(jb, words, count)` — streams raw 32-bit GP0 words (commands may be
  split arbitrarily across calls).
- `jb_gp1(jb, word)` — display control: `JB_GP1_RESET` (`00h`),
  `JB_GP1_RESET_COMMANDS` (`01h`), `JB_GP1_ACK_IRQ` (`02h`),
  `JB_GP1_DISPLAY_ENABLE(on)` (`03h`), `JB_GP1_DMA(dir)` (`04h`),
  `JB_GP1_DISPLAY_AREA(x, y)` (`05h`), `JB_GP1_DISPLAY_MODE(w, h)` (`08h`,
  OR `JB_GP1_MODE_24BIT` for 24-bit scanout). With a mode set, `GP1(07h)`
  gives `Y2 - Y1` display lines (240 for a non-positive range). Mode bits
  2 and 5 together double that, capped at 512 before scaling. A 256-line
  PAL range therefore gives 256 or 512 lines. Use the returned dimensions.
- `jb_gpuread(jb)` — reads VRAM-to-CPU (`GP0(C0h)`) words, or the register
  `GP1(10h + i)` latched: `i = 2` texture window, `3`/`4` draw area top-left /
  bottom-right, `5` draw offset, `7` GPU version.
- `jb_gpustat(jb)` — hardware status register (`0x14802000` after reset; bit 23
  set = display blanked).
- GP0 state word builders (`Helpers`): `JB_GP0_XY(x, y)`,
  `JB_GP0_DRAW_MODE(page_x, page_y, blend, depth, dither)`,
  `JB_GP0_TEXTURE_WINDOW(mx, my, ox, oy)`, `JB_GP0_DRAW_AREA_TOP_LEFT(x, y)`,
  `JB_GP0_DRAW_AREA_BOTTOM_RIGHT(x, y)`, `JB_GP0_DRAW_OFFSET(x, y)`,
  `JB_GP0_MASK(set, check)`, `JB_GP0_CLEAR_CACHE` (`01h`), `JB_GP0_IRQ` (`1Fh`).
  Macros like `JB_RGB_TO_15`, `JB_GP1_DISPLAY_MODE`, and `JB_GP0_DRAW_MODE`
  evaluate arguments multiple times — never pass side effects.

## 2. VRAM Transfers and CLUT Cache

- `jb_vram_load(jb, x, y, w, h, pixels)` — `GP0(A0h)` CPU -> VRAM (`uint16_t`
  15-bit pixels). Obeys `jb_set_mask` and wraps at 1024x512.
- `jb_vram_read(jb, x, y, w, h, pixels)` — `GP0(C0h)` + readback of 1x VRAM in
  one call (does not alter `jb_gpuread` or `jb_gpustat`). Above 1x with
  exact 1x off, reads can return averages of scaled pixels.
- `jb_vram_fill(jb, x, y, w, h, color)` — `GP0(02h)` fast fill (`JB_RGB`, mask
  bit written `0`, ignores draw area/offset/mask; `x` rounded down and `w` up to
  multiples of 16; `w 0..1023`, `h 0..511`, max `1024x511`).
- `jb_vram_copy(jb, src_x, src_y, dst_x, dst_y, w, h)` — `GP0(80h)` VRAM ->
  VRAM copy (obeys mask; preserves scaled detail above 1x).
- **CLUT cache pitfall:** writing over an active 4- or 8-bit palette with
  `jb_vram_load`, `jb_vram_fill`, or `jb_vram_copy` does **not** clear the
  hardware CLUT cache. Send `JB_GP0_CLEAR_CACHE` via `jb_gp0` afterwards (or
  disable the cache with `jb_set_clut_cache(jb, 0)`):

```c
uint32_t clear_clut = JB_GP0_CLEAR_CACHE;
jb_gp0(jb, &clear_clut, 1);
```

## 3. Immediate Primitives and Ordering Tables

- Drawing state: `jb_set_draw_area(jb, l, t, r, b)`, `jb_set_draw_offset(jb, x, y)`,
  `jb_set_texture_window(jb, mx, my, ox, oy)`, `jb_set_mask(jb, set, check)`,
  `jb_set_dither(jb, on)`.
- Immediate primitives: `jb_prim_poly`, `jb_prim_line`, `jb_prim_polyline`,
  `jb_prim_rect`. Remember `jb_poly` quads are in Z-order (`v[0]..v[3]`), and
  any polygon or line spanning more than `1023` in `x` or `511` in `y` is
  silently dropped by the GPU (as on hardware).
- Ordering table (`jb_ot`):
  - `jb_ot *ot = jb_ot_create(jb, buckets, max_records, &r)` (destroy with
    `jb_ot_destroy(ot)` **before** `jb_destroy(jb)`).
  - `jb_ot_clear(ot)`, `jb_ot_add_poly`, `jb_ot_add_line`, `jb_ot_add_polyline`
    (consumes `count - 1` records), `jb_ot_add_rect` (validate on add, copy
    struct and texture).
  - `jb_ot_draw(jb, ot)` draws bucket `buckets - 1` down to `0`, **FIFO**
    within each bucket (keeps call order, unlike PS1 SDK `addPrim` LIFO).

## 4. GTE Coprocessor

- Direct registers (`0..31` data, `32..63` control): `jb_gte_write(jb, reg, val)`,
  `jb_gte_read(jb, reg)`, `jb_gte_command(jb, cmd)` (25-bit `JB_GTE_*`
  immediate, e.g. `JB_GTE_RTPS`, `JB_GTE_RTPT`, `JB_GTE_NCLIP`, `JB_GTE_AVSZ3`,
  `JB_GTE_AVSZ4`, `JB_GTE_MVMVA`, `JB_GTE_NCDS`, `JB_GTE_NCDT`, with `JB_GTE_SF`,
  `JB_GTE_LM`, `JB_GTE_MX_*`, `JB_GTE_V_*`, `JB_GTE_CV_*`; check `JB_GTE_FLAG`
  bits `JB_GTE_FLAG_*`). `jb_gte_read` with `reg` outside `0..63` returns `0`
  and latches `JB_ERROR_INVALID_ARGUMENT`, so a `0` alone proves nothing.
- **Per-frame reset for enhancements:** call `jb_gte_begin_frame(jb)` once per
  frame before `RTPS`/`RTPT` when using `precise_vertices`, `perspective_correct`,
  or depth export at the console level so stale projections from the previous
  frame cannot match new vertices.
- Helpers (no allocation; fixed point 4.12 where `JB_GTE_ONE = 4096`):
  - `jb_gte_set_matrix(jb, which, &m)` (`JB_GTE_ROTATION`, `JB_GTE_LIGHT`,
    `JB_GTE_LIGHT_COLOR`), `jb_gte_set_vector(jb, which, x, y, z)`
    (`JB_GTE_TRANSLATION`, `JB_GTE_BACKGROUND`, `JB_GTE_FAR_COLOR`).
  - `jb_gte_project(jb, v, n, sxy, sz, &flag)` (`JB_GTE_SX`/`JB_GTE_SY` unpack
    `sxy`), `jb_gte_light(jb, kind, normals, n, color, rgb, &flag)`
    (`JB_GTE_LIGHT_NC`/`NCC`/`NCD`), `jb_gte_set_lights`,
    `jb_gte_set_light_directions`.
  - Context-free exact maths: `jb_gte_nclip`, `jb_gte_avsz3`, `jb_gte_avsz4`,
    `jb_isin`, `jb_icos` (angle in 4096ths of a turn), `jb_gte_rotation_matrix`,
    `jb_gte_mul_matrix`, `jb_gte_mul_vector`.

## 5. Mixing Console and Friendly Levels

- **Draw order in a frame:** Console calls made between `jb_begin_frame` and
  `jb_end_frame` act in call order on the back buffer, independently of the
  friendly records — landing **over** the clear and **under** all friendly
  draws (`JB_LAYER_BACKGROUND`, 3D scene, `JB_LAYER_OVERLAY`), which flush at
  `jb_end_frame`. A `jb_vram_read` mid-frame sees console drawing but no
  friendly draw yet.
- **VRAM isolation:** Reserve manual VRAM regions with `jb_vram_reserve` before
  calling `jb_texture_create` (and keep clear of the friendly display buffers at
  `(0,0)` and `(0,h)` or `(w,0)`).
- **State handoff:** `jb_begin_frame` sets draw area/offset to the back buffer
  and calls `jb_gte_begin_frame`. `jb_end_frame` restores draw area/offset to
  the back buffer before flushing and restores the console texture window after.
  Friendly 3D uses a separate internal GTE and never disturbs `jb_gte_*`
  registers.

## 6. What Refuses Values (The Range Rule)

Unlike raw `jb_gp0` (which masks low bits like hardware), console wrapper calls
validate every used field against hardware bit widths and return
`JB_ERROR_INVALID_ARGUMENT` with nothing changed:

| Call / Field | Valid range (outside -> `JB_ERROR_INVALID_ARGUMENT`) |
|---|---|
| `jb_vertex.x`, `y`; `jb_rect.x`, `y`; draw offset `x`, `y` | `-1024..1023` |
| `jb_rect.w`, `h`; `jb_vram_fill` `w`, `h` | `w: 0..1023`, `h: 0..511` (`0` draws/fills nothing) |
| `jb_vram_load`, `jb_vram_read`, `jb_vram_copy` | `x: 0..1023`, `y: 0..511`, `w: 1..1024`, `h: 1..512` |
| `jb_set_draw_area` | `left, right: 0..1023`, `top, bottom: 0..511` |
| `jb_set_texture_window` | `mask_x, mask_y, offset_x, offset_y: 0..31` |
| `color` (every used colour, except on a textured `raw` primitive, whose colours are ignored) | `0..0xFFFFFF` (rejects `JB_TINT_BLACK`!) |
| `u`, `v` (when textured) | `0..255` |
| `jb_texture` (console fields) | `page_x`: multiple of 64 (`0..960`); `page_y`: `0` or `256`; `depth`: `4`, `8`, or `15`; `clut_x`: multiple of 16 (`0..1008`) and `clut_y`: `0..511`, both ignored and unchecked at 15 bits |
| `jb_poly.vertices` / `jb_polyline.count` | `3` or `4` / `>= 2` |
| `jb_ot_create` | `buckets: 1..1048576`, `max_records: 1..16777216` |
| `jb_gte_write` / `jb_gte_read` | `reg: 0..63` |
| `jb_gte_command` | `0..0x1FFFFFF` (`JB_ERROR_UNSUPPORTED` for undocumented command numbers) |

## Minimal Console-Level Example

```c
#include <jitterbug.h>

/* On a context that draws no friendly frames: after jb_create (or GP1(00h))
   the draw area is the single pixel (0, 0) and the display is off. */
static jb_result draw_console_frame(jb_context *jb)
{
    jb_set_draw_area(jb, 0, 0, 319, 239);
    jb_set_draw_offset(jb, 0, 0);
    jb_vram_fill(jb, 0, 0, 320, 240, JB_RGB(16, 24, 48));

    jb_poly tri = {0};
    tri.vertices = 3;
    tri.gouraud = 1;
    tri.v[0] = (jb_vertex){.x = 160, .y = 32, .color = JB_RGB(255, 64, 64)};
    tri.v[1] = (jb_vertex){.x = 260, .y = 200, .color = JB_RGB(64, 255, 64)};
    tri.v[2] = (jb_vertex){.x = 60, .y = 200, .color = JB_RGB(64, 64, 255)};
    jb_prim_poly(jb, &tri);

    jb_gp1(jb, JB_GP1_DISPLAY_AREA(0, 0));
    jb_gp1(jb, JB_GP1_DISPLAY_ENABLE(1));
    return jb_check(jb, NULL); /* the first failure above, if any */
}
```
