# Tools

jitterbug includes four command-line tools:

- **`jb-tex`** — converts a PNG image into a `.jbt` texture (`4`-, `8`- or `15`-bit, with quantisation, optional Floyd-Steinberg dithering and palette-animation frames).
- **`jb-mesh`** — converts an OBJ or glTF 2.0 model into a `.jbm` mesh with integer positions, 4.12 normals, vertex colours, texel coordinates and texture slots.
- **`jb-view`** — draws a `.jbm` mesh or `.jbt` texture headlessly and writes PNGs (`png`), switch-comparison contact sheets (`sheet`) or diagnostic text/JSON reports (`inspect`).
- **`jb-bench`** — times the software renderer (or, with `--backend vk`, the Vulkan backend) across fixed workloads, internal scales, thread counts and runtime options.

The binary formats written by `jb-tex` and `jb-mesh` are documented in [docs/formats.md](formats.md).

## Building and installing

Pass `-DJB_TOOLS=ON` when configuring CMake (`jb-tex`, `jb-mesh` and `jb-view` are also built automatically when `JB_TESTS=ON`):

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DJB_TOOLS=ON
cmake --build build
cmake --install build   # installs into <prefix>/bin/
```

With Nix:
- `nix build` (`packages.default`) installs the library and all four tools under `result/bin/`.
- `nix build .#bench` installs a Release `jb-bench` binary on its own.

All four tools also compile under Emscripten and run under Node (`node jb-tex.js ...`).

## `jb-tex`

Converts a PNG image (`1..256` pixels in each dimension) into a `.jbt` file for `jb_texture_load`, `jb_texture_load_mem` or `jb_texture_parse`.

```sh
jb-tex [--depth 4|8|15] [--dither] [--repeat] [--frame PNG]... INPUT.png OUTPUT.jbt
```

| Option | Effect |
|---|---|
| `--depth 4\|8\|15` | Texel colour depth: `4`-bit (16-colour palette), `8`-bit (256-colour palette, the default) or `15`-bit direct colour. |
| `--dither` | Diffuse quantisation error to neighbouring pixels using Floyd-Steinberg dithering. |
| `--repeat` | Mark the texture as repeating (tiling) under the hardware texture window. Width and height must be powers of two in `8..256`. |
| `--frame PNG` | Derive an additional palette for the same texels from another PNG of the same dimensions, for palette animation (`4`- and `8`-bit only). May be given up to 256 times, in frame order; `jb_texture_parse` exposes all palettes for `jb_palette_write`. |
| `-h`, `--help` | Print usage and exit. |

### How a PNG becomes a texture

1. **15-bit colour conversion:** each pixel is converted to a 15-bit VRAM colour identically to `jb_palette_from_rgba`: each RGB channel keeps its top 5 bits; alpha `0` becomes `0x0000` (transparent, never drawn); alpha `1..127` sets bit 15 (semi-transparent when the primitive blends); alpha `128..255` is opaque, with opaque black encoded as `0x8000` so it is not treated as transparent.
2. **15-bit output (`--depth 15`):** the converted colours are written directly as texels. With `--dither`, each channel selects the 5-bit value whose displayed 8-bit expansion (`c << 3 | c >> 2`, matching `jb_frame`) is nearest to the pixel's 8-bit value plus accumulated error, diffusing `7/16` right, `3/16` down-left, `5/16` down (each truncated toward zero) and the remaining error (`1/16` plus the division remainder) down-right. Transparent pixels neither receive nor diffuse error.
3. **Paletted output (`--depth 4` or `8`):** if any pixel is transparent, palette entry `0` is reserved as `0x0000` and transparent pixels take index `0`. If the remaining distinct colours fit within the available entries, they are kept verbatim in sorted value order. Otherwise, jitterbug's own median-cut quantiser selects the palette: colours with and without the semi-transparency bit start in separate boxes, and the box with the largest `(widest channel range) * (pixel count)` is split at the pixel-weighted median of that channel until the target number of boxes is reached; each entry is its box's pixel-weighted mean rounded to the nearest integer. Without `--dither`, every pixel maps to the nearest entry with the matching semi-transparency bit by least squared difference in 5-bit channels (ties to the lower index). With `--dither`, matching compares the pixel's 8-bit channels plus accumulated error against each entry's expanded 8-bit channels (`c << 3 | c >> 2`), diffusing the error with the same Floyd-Steinberg weights and down-right remainder.
4. **Animation frames (`--frame`):** for each additional PNG, palette entry `i` is the mean of that frame's 5-bit colours over all pixels assigned index `i`, preserving entry `i`'s semi-transparency bit; if an opaque entry averages to `0x0000`, bit 15 is set (`0x8000`) so it stays opaque black rather than encoding transparency. The transparent entry and any unused entry remain unchanged from the first palette; the frame PNG's alpha channel is ignored.

### Determinism

`jb-tex` uses integer arithmetic throughout (including PNG decoding via `third_party/stb`), so the same PNG and flags produce identical `.jbt` bytes on every supported platform. Its outputs are pinned byte for byte in `tests/files/expected/` and checked by `convert_*` tests.

## `jb-mesh`

Converts Wavefront OBJ (with MTL) or glTF 2.0 (`.gltf` or `.glb`) into a `.jbm` file for `jb_mesh_load` or `jb_mesh_load_mem`.

```sh
jb-mesh [options] INPUT.obj|INPUT.gltf|INPUT.glb OUTPUT.jbm
```

| Option | Effect |
|---|---|
| `--texture MATERIAL=FILE` | Assign texture `FILE` (`.jbt` or `.png`) to `MATERIAL` so its `u, v` coordinates are mapped to that texture's size (and, for a `.jbt`, its repeat flag). Each distinct `FILE` creates a texture slot numbered from `0` in command-line order; pass textures to `jb_mesh_load` in that same order. |
| `--scale S` | Multiply vertex positions by `S` (default `1`). |
| `--fit N` | Scale positions uniformly so the largest absolute coordinate equals `N`. |
| `--no-normals` | Omit vertex normals (faces are lit using their flat face normals). |
| `--no-colors` | Omit vertex colours. |
| `--blend MATERIAL=MODE` | Set semi-transparency mode: `none`, `half`, `add`, `sub` or `quarter`. |
| `--unlit MATERIAL`, `--lit MATERIAL` | Disable or enable lighting for `MATERIAL` (lit by default). |
| `--raw MATERIAL` | Draw textured faces without colour modulation. |
| `--double-sided MATERIAL`, `--single-sided MATERIAL` | Disable or enable backface culling for `MATERIAL` (single-sided by default). |
| `-h`, `--help` | Print usage and exit. |

`MATERIAL` names a material as given in the input file, `default` for OBJ faces without a material, `#k` for unnamed (or duplicate-named) glTF material index `k`, or `*` for every material. Options apply in command-line order over settings from the input file. Naming a material that does not exist is an error that lists the available material names. On success, `jb-mesh` prints a summary of what it wrote, including the texture slot list.

### Supported input formats

- **Wavefront OBJ** (`tools/jb-mesh/obj.c`, jitterbug's own reader):
  - Statements read: `v` (with optional vertex colour `v x y z r g b`), `vt`, `vn`, `f` (`v`, `v/vt`, `v//vn`, `v/vt/vn`, including negative indices), `usemtl`, `mtllib` (MTL: `newmtl`, `Kd`, `d`, `Tr`, and `map_Kd`, which only records that a texture was mentioned), `#` comments, and backslash line continuations (before LF or CRLF). Unknown directives (`o`, `g`, `s`, etc.) are ignored.
  - On `usemtl`, `newmtl` and `mtllib` lines, `#` starts a comment only when preceded by a space or tab and followed by a space, a tab or the end of the line (so `usemtl red # note` names `red`, while `Material #1` and `mat#1` stay whole). Only the numeric directives (`v`, `vt`, `vn`, `Kd`, `d`, `Tr`) and `f` stop at any `#` that begins a token; `map_Kd` only records that a texture was mentioned, and unknown directives are ignored.
  - Triangles and quads are kept as triangles and quads, bypassing ear clipping and its area and normal checks. Faces of 5 to 1024 corners are cut into triangles by ear clipping, projected along the dominant axis of the face's Newell normal, so concave faces convert cleanly (the old first-corner fan is preserved only for strictly convex faces; collinear corners can change the triangulation).
  - `vt` vertical coordinates are flipped (`1 - v`) because OBJ places `(0, 0)` at the bottom-left.
  - Refused with `path:line`: faces of 5 to 1024 corners with zero area or a non-finite Newell normal (`a face of N corners with no area`), faces of 5 to 1024 corners where ear clipping fails (`a face of N corners that cannot be cut into triangles (does it cross itself?)`), faces with more than 1024 corners, and `usemtl` or `newmtl` lines with no name.
  - Known reader limits: self-intersection is not checked explicitly (some self-crossing faces are refused, while others can produce overlapping triangles); faces with holes are not supported; and collinear corners can cause a refusal.
- **glTF 2.0** (`tools/jb-mesh/gltf.c`, via `third_party/cgltf` 1.15):
  - Reads `.gltf` (external or data-URI buffers) and `.glb`.
  - Traverses the default scene's nodes, baking each node's world transform into positions (and inverse transpose into normals, reversing triangle winding on mirroring transforms).
  - Reads `POSITION`, `NORMAL`, `TEXCOORD_0`, `COLOR_0` (RGB), triangle lists/strips/fans, base colour factor, `doubleSided`, `alphaMode` `BLEND`, and `KHR_materials_unlit`.
  - Points and lines are refused; skins, morph targets and other extensions are ignored.

If a material references a texture in its MTL or glTF file but is given no `--texture` option, `jb-mesh` prints a warning and writes the material untextured.

### Output quantisation

- **Positions:** scaled and rounded to the nearest integer (halves away from zero). Coordinates outside `-32768..32767` fail with a message naming the face and suggesting a smaller `--scale` or `--fit`.
- **Normals:** normalised, multiplied by `4096`, and rounded to `i16` (`-4096..4096`). If some corners lack normals, they receive their face's flat normal.
- **Colours:** for textured materials, a factor of `1.0` maps to `128` (`JB_NEUTRAL`); for untextured materials, `1.0` maps to `255`. Vertex colours multiply the material colour; corners without a vertex colour inherit the material colour. Pure black material tints are encoded as `JB_TINT_BLACK`.
- **Texel coordinates (`u, v`):** mapped to `[0, width - 1]` and `[0, height - 1]` with `(0, 0)` at the top-left (`1.0` maps to the last texel). Values within half a texel outside `0..1` clamp to the edge; larger excursions are errors unless the assigned `.jbt` has `--repeat`, in which case each face's coordinates are shifted by whole repeats so its minimum lies in the first tile and its span fits within 256 texels.
- **Deduplication:** identical corners (position, normal, colour, `u, v`) are merged into shared vertices in order of first appearance, up to the 65,536-vertex limit.

### Determinism

`jb-mesh` uses jitterbug's own decimal number parser built from IEEE 754 `double` arithmetic (also plugged into `cgltf` via `CGLTF_ATOF`) instead of the C library's `strtod`/`atof`, compiles with `-ffp-contract=off`, and uses only `sqrt` from libm. The same inputs produce identical `.jbm` bytes across compilers and architectures (verified by the `convert_*` tests in `tests/files/`).

## `jb-view`

Draws a `.jbm` mesh (with optional `.jbt` textures for its slots) or a `.jbt` texture headlessly through jitterbug and writes PNGs or diagnostic reports, for automated checks, CI and coding agents. Written in strict C99 against `<jitterbug.h>` (and `<jitterbug_vk.h>` when `jitterbug_vk` is built) with no external image libraries (uses jitterbug's own `jb_png_write`).

```sh
jb-view png     [options] INPUT [TEXTURE.jbt]... (-o FILE | --ids FILE | --buckets FILE)...
jb-view sheet   [options] INPUT [TEXTURE.jbt]... -o FILE.png
jb-view inspect [options] INPUT [TEXTURE.jbt]...
jb-view help [VERB]   # or jb-view VERB --help
```

Options and files may appear in any order; `--` ends option parsing so every remaining argument is treated as a file (including names starting with `-`). Option values that look like options (such as `-o --ids`; negative numbers are accepted as values) are refused with exit status `2`. Output paths (`-o`, `--ids`, `--buckets`) are compared by destination before anything is written (status `2` if any two refer to the same file): on POSIX, existing files are compared by file identity (`stat` device and inode, catching hard links too) and otherwise `.`, `..`, parent directories and symbolic links (up to 16 levels, including dangling links) are resolved; on Windows, paths are compared by full path without regard to case (links are not followed).

### Inputs, lighting and framing

- **Input detection:** `INPUT` is a `.jbm` mesh or a `.jbt` texture, identified by its magic bytes; each input file must be strictly smaller than `64 MiB`.
- **Mesh texture slots:** trailing `.jbt` files bind to the mesh's texture slots in slot order (up to 256 files; `jb-mesh` prints the slot order). Any slot left unbound is drawn with a 4-bit two-colour checker of that slot's size (reported on `stderr`, and failing with exit status `5` under `--strict`). By default a mesh is lit with ambient `JB_RGB(72, 72, 72)` and one directional light (`JB_RGB(184, 184, 184)`) from the viewer's upper left; `--no-lights` uses context defaults (full ambient, no directional light).
- **Mesh camera framing:** by default the camera frames the mesh's bounding sphere whole inside the requested `--size` aspect (`320x240`, i.e. 4:3, by default; custom `--size WxH` uses `W / H` and fits within the narrower half-angle), while `--widescreen` replaces the display width with 16:9 without reframing (revealing more at the sides). It looks at the bounds' centre from `--yaw 35` degrees round (`+y`, `0` looking down `-z` at `+z`) and `--pitch 25` degrees up (`-89..89`), `--fov 60` degrees, with `z_near` and `z_far` fitted just around the bounds. Override with `--yaw A`, `--pitch A`, `--distance D`, `--target X,Y,Z`, `--fov A`, `--rotate X,Y,Z` (turns the model about its bounds' centre in x, y, z order) and `--no-lights` (all ignored for textures). Before drawing, orbit parameters and the resulting camera are validated through `jb_set_camera`: combinations that fail orbit construction (not finite in `float`, the eye on its target in `float`, a field of view whose tangent is `0` in `float`, or collapsed near/far planes) or that `jb_set_camera` refuses (such as an `up` vector rounded parallel to the view direction, or a non-finite view matrix) fail with exit status `2` and name the offending options. Cameras that pass `jb_set_camera` but hit draw-time GTE limits (such as `H` outside `1..65535`, e.g. `--fov 0.1` at default size on GTE) are refused during drawing and exit with status `3`.
- **Textures:** a `.jbt` input is drawn alone as a centred 2D raw, unblended sprite. `--palette K` (`0..65534`; status `2` outside that range, status `1` if the texture has no palette `K`) selects animation palette `K` (default `0`, for `jb-tex --frame`); `--zoom N` (`1..64`) draws the texture `N` times its size (default: the largest integer fitting within 90% of the frame, minimum `1`, so oversized textures still draw at zoom `1` and can be cropped). `--zoom 1` draws a 1:1 rectangle (each texel one pixel); larger zooms draw a scaled sprite (`jb_draw_sprite`), a quad interpolating from the first to the last texel centres that the GPU steps unevenly — so texels are not all `N x N` pixels (coverage variation is not limited to one pixel, and the last texel of a row or column can be narrower).

### Runtime switches (all verbs)

The console look (`1x`, GTE path, switches off) is the default:

| Option | Default | Effect |
|---|---|---|
| `--scale N` | `1` | Internal resolution (`1..8`). |
| `--dither` | off | Enable 4x4 dithering (`jb_set_dither`). |
| `--perspective` | off | Perspective-correct texturing. |
| `--precise` | off | Precise sub-pixel vertices (above 1x). |
| `--subdivision T` | `0` | Cut mesh edges longer than `T` 1x pixels (`0` off, or `8..1023`). |
| `--widescreen` | off | 16:9 display width (`427 x 240` for 240 lines). |
| `--geometry gte\|float` | `gte` | Friendly 3D geometry path. |
| `--backend software\|vulkan` | `software` | Backend (aliases `soft` and `vk` are also accepted); falls back to software with a message on `stderr` if `jitterbug_vk` is absent or `jb_create` returns `JB_ERROR_UNSUPPORTED` (not on Vulkan out-of-memory, which fails with status `1`). |
| `--require-vulkan` | off | Require Vulkan with no fallback (exit status `1` if unavailable); combining it with `--backend software` (or `soft`) is a usage error (status `2`). |
| `--threads N` | `0` | Rasterising threads (`0` auto, or `1..64`); output is identical at every count. |
| `--size WxH` | `320x240` | Display size in 1x pixels (up to `1024x512`). |
| `--clear RRGGBB` | `202838` | Frame clear colour in hex (optional leading `#`). |
| `--max-primitives N` | `8192` | `jb_config.max_primitives` (`1..4194304`); smaller limits test full-frame refusals. |
| `--ot-size N` | `1024` | `jb_config.ot_size` (`1..65536`). |
| `--strict` | off | Always draws with debug draw IDs enabled (so `png`, `sheet` and `inspect` agree) and fails with exit status `5` if any texture slot fell back to the checker or the frame (or any cell of a `sheet`) has nothing drawn. |

### Verbs

- **`png`:** writes one frame as PNGs — at least one of `-o FILE` (RGB frame at the active scale), `--ids FILE` (debug draw IDs in false colour: a per-ID hashed colour for each draw, black where no pixel has an ID — the clear, or only blended writes — and white for `JB_DEBUG_ID_CONSOLE` or `JB_DEBUG_ID_OTHER`), and `--buckets FILE` (a first-bucket map: each pixel coloured by the scene bucket of the draw whose ID it has — for a multi-bucket face, its first kept polygon's bucket — from the frame's nearest used bucket red, through green, to its farthest blue across `jb_frame_stats`'s bucket range, with a single used bucket mapping to red; a face whose polygons went into several buckets, such as a clipped quad's two triangles, is hatched with its colour and white in `2 x 2` checks; black where no 3D draw's ID is). Output destinations must differ (compared as above). Prints each written file and its dimensions.
- **`sheet`:** renders one frame per cell across multiple runtime-switch combinations into a single PNG (`-o FILE` required), with each cell labelled on one line above it in jitterbug's 8x8 bitmap font (for example `"2x gte precise"`). Without `--cell` or `--rows`/`--cols`, it draws 8 default cells in 4 columns: `base`, `dither`, `perspective`, `subdivision=32`, `2x`, `2x,precise`, `float`, `widescreen`.
  - Pass `--cell SPEC` up to 64 times, or a grid via `--rows LIST` and/or `--cols LIST` (specs separated by `/`, up to 64 cells total; cannot be combined with `--cell`; either `--rows` or `--cols` may be omitted and defaults to `base`; within each cell, column changes apply after row changes), `--columns N` (`1..64`; overrides the default of `4`, or the `--cols` count for a grid) and `--cell-scale N` (`1..8`, default `1`).
  - A `SPEC` is a comma-separated list of changes over the command-line switches: `base` (or `-`), `Nx` or `scale=N`, `dither`, `precise`, `perspective` (`persp`), `widescreen` (`16:9`) — each boolean also accepting `=on`, `=1`, `=off`, `=0` or `no-NAME` — `subdivision=T` (`subdiv=T`, `off`/`0` or `8..1023`), `gte`, `float`, `geometry=gte|float`.
  - Cells are rescaled to `--cell-scale`: higher-scale cells whose scale is a multiple of `--cell-scale` average whole `k x k` blocks, lower-scale cells repeat pixels, and scales that are not multiples of each other take the source pixel under each output pixel's centre.
  - Labels sit on one line, and each column is as wide as its widest cell or label (for example a `16:9` cell or a label wider than a small frame), left-aligned. The sheet's total size is computed before any cell is drawn; a sheet exceeding `65535` pixels either way or `256 MiB` is refused before rendering (exit status `1`). Prints the output file, dimensions and cell count.
- **`inspect`:** draws the frame with debug draw IDs enabled (changing no pixels) and writes a structured report to `stdout` (and optional `-o`, `--ids`, `--buckets` PNGs):
  - Options: `--json` (JSON instead of text), `--at X,Y` (up to `64` pixel probes at scaled frame coordinates, each coordinate `0..1048576`, printing RGB colour and the debug draw ID at that pixel — the last eligible non-blended write, not necessarily the last visible contributor to RGB when semi-transparent draws blended over it), `--fail-on-undrawn` (exit status `4` when the probe-based check finds any recorded draw showing no pixel), and `--limit N` (`0..1073741824`; draws and undrawn entries listed in text output; default `40`, `0` for all; JSON always lists all).
  - The report covers: input and texture slots, settings, frame size and clear colour, backend, camera and model bounds (for meshes), listed frame statistics from `jb_frame_stats` (draw calls, refusals by result with the first refusal's function and detail, mesh faces given/recorded/clipped/subdivided, unrecorded counts by reason with the unexamined-faces note printed when `dropped_full > 0`, records by layer, bucket range — neither text nor JSON includes `frame` or `device_lost`, and text omits `billboards_clipped` and `lines3d_clipped`, which JSON includes), pixel totals (those with a draw's ID, console, earlier frames, `no ID` for the clear or only blended writes, and `not the clear colour`, counting only real RGB differences from the 5-bit-widened clear colour), every draw with an ID (`id`, `kind`, `face`, `material`, `bucket`, `otz`, `records`, `pixels`, flags `clipped`/`subdivided`/`sort-point`/`buckets`/`blended`), and undrawn draws.
  - Because semi-transparent pixels write no debug ID, each blended face showing no ID is probed one by one: the frame is drawn again with only that face's blending off and every other face unchanged (so a translucent face in front stays translucent), up to the first `256` such faces. Probing uses a temporary material slot of the face's own — one past the last when the mesh has fewer than `65536` materials, or an unused material slot at `65536` materials. If its ID then shows, it counts as drawn (`(N with its blending off)` in text, `pixels_unblended_in_place` in JSON). Any blended faces showing no ID beyond the first `256` are left unprobed (`(not probed)` in text, `pixels_unblended_in_place: null` in JSON, counted in `undrawn_not_probed`) and not counted as undrawn; if all `65536` materials are used by faces (no free slot), such faces cannot be probed and are reported as unknown (`not known, not counted` in text, `pixels_unblended_in_place: null` and `undrawn_unknown` in JSON) and not counted as undrawn either. For meshes, up to the first `256` undrawn faces are each drawn again alone with blending off and classified as `"hidden"` (draws pixels alone: overdrawn or sorted behind) or `"no pixels"` (too small/thin to cover a pixel or only transparent texels; beyond `256`: `"not drawn alone"`); an undrawn texture sprite was already the frame's only draw and is labelled `"no pixels"` without redrawing.
  - `--json` emits one JSON object with top-level keys `tool`, `version`, `input` (including `checker_slots` for meshes), `settings`, `backend`, `frame`, `camera` (present for meshes), `stats`, `pixels` (`total`, `drawn`, `no_id`, `console`, `earlier`, `not_clear_colour`), `draws` (with optional `pixels_unblended_in_place`), `undrawn`, `undrawn_not_probed`, `undrawn_unknown`, `at` (with `what` as `"no id"`, `"console"`, `"earlier frame"`, `"draw"` or `"outside"`), and `status` (the report's decision before `stdout` is flushed — scripts must still check the process exit code in case writing `stdout` fails with status `1`). JSON strings are UTF-8: valid UTF-8 sequences are written as-is, while invalid bytes and control characters (`< 0x20` and `0x7f`) are escaped as `\u00XX`.

### Exit statuses and determinism

| Status | Meaning |
|---|---|
| `0` | Done. |
| `1` | Input could not be read or loaded (or `--palette` absent from the texture), output could not be written (`stdout` included; on POSIX, `SIGPIPE` is ignored so a closed pipe fails cleanly with status `1`), no context/frame could be made (including frame setup failures before drawing, device loss or capture/allocation failure), or a `sheet` would exceed `65535` pixels either way or `256 MiB` (message on `stderr`). |
| `2` | Invalid command line, duplicate output destinations, `--require-vulkan` with `--backend software`, invalid orbit parameters, or a camera refused by `jb_set_camera` before drawing; the message names the offending options. |
| `3` | Library refused calls while drawing (in any cell of a `sheet`; new failures only, as `jb_frame_stats` counts them, including cameras that pass `jb_set_camera` but hit draw-time GTE limits). Partial outputs and the report are still written when capture and writing succeed (otherwise status `1` is returned); `stderr` names the first refusal. |
| `4` | `inspect --fail-on-undrawn`: probe-based diagnosis found recorded draws showing no pixel (excluding unprobed faces beyond `256` and unprobable `65536`-material faces). |
| `5` | `--strict`: a texture slot was drawn with the checker, or the frame (or a `sheet` cell) has nothing drawn (every pixel is the clear colour, with no draw's ID — `--strict` always enables debug IDs so `png`, `sheet` and `inspect` agree). |

When several conditions hold, exit status precedence is `1 > 3 > 5 > 4` (`1` wins over `3`, `3` over `5`, and `5` over `4`).

PNGs and reports are designed to be byte-for-byte deterministic for the same inputs and options across platforms, thread counts and backends (differing only in the backend name between software and Vulkan); automated tests verify 1-vs-4-thread determinism (`jb_view_same`) and software-vs-Vulkan parity (`jb_view_vk`, differing only in `"backend"` on the tested configurations).

## `jb-bench`

Times the software renderer on three deterministic 320x240 workloads (`first-light`, `heavy` and `fill`) through the public API, or the Vulkan backend with `--backend vk`. See [docs/performance.md](performance.md) for workload descriptions and published results.

```sh
jb-bench [options]
```

| Option | Default | Effect |
|---|---|---|
| `--workloads LIST` | `first-light,heavy,fill` | Comma-separated subset of workloads to run. |
| `--scales LIST` | `1,2,3,4,6,8` (`1,2,3` under Emscripten) | Comma-separated internal scales (`1..8`). |
| `--threads LIST` | `1,2,4,8,0` (`1` under single-threaded Emscripten; `1,2,4,8,0` when built with `JB_WASM_THREADS=ON`) | Comma-separated thread counts (`0` = auto, one per CPU up to 16). |
| `--options LIST` | `off,on` | `off` (console defaults) and/or `on` (precise vertices + perspective-correct textures). |
| `--backend NAME` | `soft` | `soft`, or `vk` in builds with the Vulkan backend (`jitterbug_vk`, which `jb-bench` then links): every context is made on Vulkan through `jb_config.backend = jb_vulkan` (never falling back to software; the reason a context cannot be made goes to stderr), on the device the backend chooses or the one `JB_VULKAN_DEVICE` names, which is printed with the machine; the thread count then picks the queue policy's mode (one: each primitive drawn at once; more: queued), as for `soft`. Give it before `--check` to check the hashes on Vulkan (`jb_bench_check_vk`). |
| `--depth` | off | Enable depth export (`jb_set_depth_export(jb, 1)`) in every context and read `jb_frame_depth` after `jb_frame` on every timed frame (counted inside `jb_frame`'s time). Give it before `--check` to verify the stored hashes with depth export on (`jb_bench_check_depth`, and `jb_bench_check_depth_vk` with `--backend vk`). |
| `--frames N` | `120` | Timed frames per configuration. |
| `--warmup N` | `10` | Untimed warm-up frames before timing. |
| `--max-time S` | `10` | Stop a configuration early after `S` seconds once at least 30 frames have been timed. |
| `--markdown` | — | Format results as Markdown tables. |
| `--csv` | — | Format results as CSV. |
| `--stats` | — | Print primitive counts, pixel areas and overdraw for each workload without timing. |
| `--quick` | — | Short run: `--scales 1,2 --threads 1,0 --frames 20 --warmup 3` (`--threads 1` under single-threaded Emscripten; `--threads 1,0` with `JB_WASM_THREADS=ON`). |
| `--check` | — | Draw short deterministic runs and verify their frame hashes against stored values (exit status `1` on mismatch). Times nothing; registered as `jb_bench_check` in CTest (plus `jb_bench_check_depth` with `--depth`, `jb_bench_check_vk` with `--backend vk`, and `jb_bench_check_depth_vk` with both — pass `--backend vk` and `--depth` before `--check`). |
