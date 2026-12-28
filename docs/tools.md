# Tools

jitterbug includes four command-line tools:

- **`jb-tex`** — converts a PNG image into a `.jbt` texture (`4`-, `8`- or `15`-bit, with quantisation, optional Floyd-Steinberg dithering and palette-animation frames).
- **`jb-mesh`** — converts an OBJ or glTF 2.0 model into a `.jbm` mesh with integer positions, 4.12 normals, vertex colours, texel coordinates and texture slots.
- **`jb-view`** — draws a `.jbm` mesh or `.jbt` texture headlessly as PNGs (`png`), switch-comparison contact sheets (`sheet`) or diagnostic text/JSON reports (`inspect`), or shows it live in an interactive window (`show`, when built with raylib 6 and raygui 5) that prints scriptable `png` and `inspect` commands for any saved view.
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
- `nix build` (`packages.default`) installs the library and all four tools under `result/bin/` (its `jb-view` is built without raylib, so without `show`'s window).
- `nix build .#jb-view` builds `result/bin/jb-view` with `show`'s interactive window (`JB_VIEW_WINDOW=ON`, raylib 6, raygui 5 and Vulkan support). Running the window requires the system's OpenGL driver (on NixOS, `/run/opengl-driver`).
- `nix build .#bench` installs a Release `jb-bench` binary on its own.

`jb-view show`'s window is controlled by the CMake cache option `JB_VIEW_WINDOW` (`AUTO`, `ON` or `OFF`; default `AUTO`), using shared detection in `cmake/raylib.cmake`: under `AUTO`, CMake enables the window on native builds if raylib 6 and `raygui.h` 5.0 or later are found (`nix develop` provides both) and builds headless otherwise or under Emscripten; `ON` requires raylib 6 and `raygui.h` 5.0+ and is a fatal configure error if missing or under Emscripten; `OFF` omits the window. All four tools also compile under Emscripten and run under Node (`node jb-tex.js ...`); under Emscripten `jb-view show` has no window, while `png`, `sheet`, `inspect` and `show --self-test` still run.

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

Draws a `.jbm` mesh (with optional `.jbt` textures for its slots) or a `.jbt` texture through jitterbug — headlessly to write PNGs or diagnostic reports (`png`, `sheet`, `inspect`) for automated checks, CI and coding agents, or live in an interactive window (`show`) to explore an asset and save scriptable `png` and `inspect` commands. Written in strict C99 against `<jitterbug.h>` (and `<jitterbug_vk.h>` when `jitterbug_vk` is built) with no external image libraries (uses jitterbug's own `jb_png_write`), linking raylib 6 and raygui 5 only for `show`'s window (`JB_VIEW_WINDOW`).

```sh
jb-view png     [options] INPUT [TEXTURE.jbt]... (-o FILE | --ids FILE | --buckets FILE)...
jb-view sheet   [options] INPUT [TEXTURE.jbt]... -o FILE.png
jb-view inspect [options] INPUT [TEXTURE.jbt]...
jb-view show    [options] INPUT [TEXTURE.jbt]...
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
| `--strict` | off | (`png`, `sheet`, `inspect`; not `show`) Always draws with debug draw IDs enabled (so `png`, `sheet` and `inspect` agree) and fails with exit status `5` if any texture slot fell back to the checker or the frame (or any cell of a `sheet`) has nothing drawn. |

### Probe options (`png`, `inspect` and `show`)

For a `.jbm` mesh (valid numeric probe options are ignored for a `.jbt` texture; malformed values still fail with status `2`), three options isolate or unblend faces to inspect hidden or semi-transparent draws (not accepted by `sheet`):

| Option | Effect |
|---|---|
| `--only-face N` | Draw mesh face `N` alone (`0` is the file's first). Its debug draw record still reports its real mesh face index `N` (not `0`). |
| `--opaque` | Draw every material with blending off (so blended faces write debug draw IDs). |
| `--unblend-face N` | Draw face `N` with its blending off and every other face as it is (the same single-face probe `inspect` runs on blended no-ID faces). |

With `--opaque`, `--unblend-face N` changes nothing because every face is already opaque (and no spare material slot is needed). A negative face index or one above `1073741824` fails CLI parsing with status `2`; an index past the end of the mesh exits with status `1`, as does `--unblend-face N` (without `--opaque`) on a blended face when the mesh has all `65536` materials used by faces and no spare slot free.

### Verbs

- **`png`:** writes one frame as PNGs — at least one of `-o FILE` (RGB frame at the active scale), `--ids FILE` (debug draw IDs in false colour: a per-ID hashed colour for each draw, black where no pixel has an ID — the clear, or only blended writes — and white for `JB_DEBUG_ID_CONSOLE` or `JB_DEBUG_ID_OTHER`), and `--buckets FILE` (a first-bucket map: each pixel coloured by the scene bucket of the draw whose ID it has — for a multi-bucket face, its first kept polygon's bucket — from the frame's nearest used bucket red, through green, to its farthest blue across `jb_frame_stats`'s bucket range, with a single used bucket mapping to red; a face whose polygons went into several buckets, such as a clipped quad's two triangles, is hatched with its colour and white in `2 x 2` checks; black where no 3D draw's ID is). Accepts `--only-face`, `--opaque` and `--unblend-face` for meshes. Output destinations must differ (compared as above). Prints each written file and its dimensions.
- **`sheet`:** renders one frame per cell across multiple runtime-switch combinations into a single PNG (`-o FILE` required), with each cell labelled on one line above it in jitterbug's 8x8 bitmap font (for example `"2x gte precise"`). Without `--cell` or `--rows`/`--cols`, it draws 8 default cells in 4 columns: `base`, `dither`, `perspective`, `subdivision=32`, `2x`, `2x,precise`, `float`, `widescreen`.
  - Pass `--cell SPEC` up to 64 times, or a grid via `--rows LIST` and/or `--cols LIST` (specs separated by `/`, up to 64 cells total; cannot be combined with `--cell`; either `--rows` or `--cols` may be omitted and defaults to `base`; within each cell, column changes apply after row changes), `--columns N` (`1..64`; overrides the default of `4`, or the `--cols` count for a grid) and `--cell-scale N` (`1..8`, default `1`).
  - A `SPEC` is a comma-separated list of changes over the command-line switches: `base` (or `-`), `Nx` or `scale=N`, `dither`, `precise`, `perspective` (`persp`), `widescreen` (`16:9`) — each boolean also accepting `=on`, `=1`, `=off`, `=0` or `no-NAME` — `subdivision=T` (`subdiv=T`, `off`/`0` or `8..1023`), `gte`, `float`, `geometry=gte|float`.
  - Cells are rescaled to `--cell-scale`: higher-scale cells whose scale is a multiple of `--cell-scale` average whole `k x k` blocks, lower-scale cells repeat pixels, and scales that are not multiples of each other take the source pixel under each output pixel's centre.
  - Labels sit on one line, and each column is as wide as its widest cell or label (for example a `16:9` cell or a label wider than a small frame), left-aligned. The sheet's total size is computed before any cell is drawn; a sheet exceeding `65535` pixels either way or `256 MiB` is refused before rendering (exit status `1`). Prints the output file, dimensions and cell count.
- **`inspect`:** draws the frame with debug draw IDs enabled (changing no pixels) and writes a structured report to `stdout` (and optional `-o`, `--ids`, `--buckets` PNGs):
  - Options: `--json` (JSON instead of text), `--at X,Y` (up to `64` pixel probes at scaled frame coordinates, each coordinate `0..1048576`, printing RGB colour and the debug draw ID at that pixel — the last eligible non-blended write, not necessarily the last visible contributor to RGB when semi-transparent draws blended over it), `--fail-on-undrawn` (exit status `4` when the probe-based check finds any recorded draw showing no pixel), `--limit N` (`0..1073741824`; draws and undrawn entries listed in text output; default `40`, `0` for all; JSON always lists all), and the probe options `--only-face N`, `--opaque` and `--unblend-face N`.
  - The report covers: input and texture slots, settings, active probes (`probes:` line in text output and `"probes"` object in `--json`, emitted only for meshes when at least one probe option is passed — without probe options, text and JSON output remain byte-identical to 0.8.0 apart from the version string), frame size and clear colour, backend, camera and model bounds (for meshes), listed frame statistics from `jb_frame_stats` (draw calls, refusals by result with the first refusal's function and detail, mesh faces given/recorded/clipped/subdivided, unrecorded counts by reason with the unexamined-faces note printed when `dropped_full > 0`, records by layer, bucket range — neither text nor JSON includes `frame` or `device_lost`, and text omits `billboards_clipped` and `lines3d_clipped`, which JSON includes), pixel totals (those with a draw's ID, console, earlier frames, `no ID` for the clear or only blended writes, and `not the clear colour`, counting only real RGB differences from the 5-bit-widened clear colour), every draw with an ID (`id`, `kind`, `face`, `material`, `bucket`, `otz`, `records`, `pixels`, flags `clipped`/`subdivided`/`sort-point`/`buckets`/`blended`), and undrawn draws.
  - Because semi-transparent pixels write no debug ID, each recorded blended draw with no final ID pixels is probed one by one: the frame is drawn again with only that face's blending off and every other face unchanged (so a translucent face in front stays translucent, keeping `--only-face` if set), up to the first `256` such faces. Probing uses a temporary material slot of the face's own — one past the last when the mesh has fewer than `65536` materials, or an unused material slot at `65536` materials. If its ID then shows, it counts as drawn (`(N with its blending off)` in text, `pixels_unblended_in_place` in JSON). Any blended draws with no final ID pixels beyond the first `256` are left unprobed (`(not probed)` in text, `pixels_unblended_in_place: null` in JSON, counted in `undrawn_not_probed`) and not counted as undrawn; if all `65536` materials are used by faces (no free slot), such faces cannot be probed and are reported as unknown (`not known, not counted` in text, `pixels_unblended_in_place: null` and `undrawn_unknown` in JSON) and not counted as undrawn either.
  - When a probe option is active, `inspect`'s own in-place blend probes adjust to keep the requested frame honest:
    - Under `--opaque`, every material is already opaque, so `inspect` runs no in-place blend probes; any recorded draw with no final ID pixels counts as undrawn (with no `(with its blending off)` / `(not probed)` text note and no `pixels_unblended_in_place` JSON key). Solo classification of up to `256` undrawn mesh faces still runs to report `"hidden"` vs `"no pixels"`.
    - Under `--unblend-face N` (without `--opaque`), if face `N` was originally blended and has no final ID pixels, it reports `0` (`(0 with its blending off)` / `pixels_unblended_in_place: 0`) and counts as undrawn (an already-opaque face `N` with no final ID pixels counts as undrawn with no `pixels_unblended_in_place` key); any *other* originally blended recorded draw with no final ID pixels is not probed — even if face `N` was already opaque — because `--unblend-face` holds the single probe material slot, so it is reported as `(not probed)` (`not known, not counted` in text, `pixels_unblended_in_place: null` in JSON), counted in `undrawn_unknown`, and not counted as undrawn.
  - For meshes, up to the first `256` undrawn faces are each drawn again alone with blending off and classified as `"hidden"` (draws pixels alone: overdrawn or sorted behind) or `"no pixels"` (too small/thin to cover a pixel or only transparent texels; beyond `256`: `"not drawn alone"`); an undrawn texture sprite was already the frame's only draw and is labelled `"no pixels"` without redrawing.
  - `--json` emits one JSON object with top-level keys `tool`, `version`, `input` (including `checker_slots` for meshes), `settings`, optional `probes` (`{"only_face": N|null, "opaque": bool, "unblend_face": N|null}`, present only for meshes when a probe option is given), `backend`, `frame`, `camera` (present for meshes), `stats`, `pixels` (`total`, `drawn`, `no_id`, `console`, `earlier`, `not_clear_colour`), `draws` (with optional `pixels_unblended_in_place`), `undrawn`, `undrawn_not_probed`, `undrawn_unknown`, `at` (with `what` as `"no id"`, `"console"`, `"earlier frame"`, `"draw"` or `"outside"`), and `status` (the report's decision before `stdout` is flushed — scripts must still check the process exit code in case writing `stdout` fails with status `1`). JSON strings are UTF-8: valid UTF-8 sequences are written as-is, while invalid bytes and control characters (`< 0x20` and `0x7f`) are escaped as `\u00XX`.

### Interactive viewer (`show`)

`jb-view show` opens a raylib/raygui window on the same core (`view.h`) so a person can orbit a `.jbm` mesh (or zoom/step palettes on a `.jbt` texture), toggle every runtime switch, backend, view mode and face probe live, inspect pixels under the pointer, and hand any finding off with `Ctrl+S` as a saved PNG, machine-readable JSON state file, and exact `jb-view png` / `jb-view inspect` commands that a CI script or coding agent can replay byte for byte.

The window starts resizable at twice the 1x frame size plus the 290 px panel and 40 px readout bar (at least `640 x 680`, minimum resizable size `320 x 200`, overridable with `--window WxH`). The frame is drawn nearest-neighbour (`TEXTURE_FILTER_POINT`) centred at the largest integer multiple that fits beside the panel and above the readout bar, or shrunk by the smallest integer divisor `k >= 2` (showing every `k`-th texel from texel `0`, sharing one transform between display and mouse picking) when 1:1 does not fit. `show` always opens its context with debug draw IDs on and `16:9` widescreen room reserved (neither changes any pixel), waits for events rather than polling (when `--frames` is not set), and only re-renders through jitterbug when something drawn changes (cycling colour / IDs / first-bucket views reuses the captured frame without redrawing jitterbug). If a frame draw or image allocation fails after a good frame is already shown, the previous image stays on show while readout, face picking and saving are refused (there is no persistent stale badge; the error appears under **Said**) until a fresh frame succeeds, and any view change redraws afresh rather than reusing the old capture; after a backend switch (`b`), failure of the first capture on the new backend exits with status `1` instead.

#### Keys and mouse

Orbit input wraps yaw to `(-180, 180]` and clamps pitch to `-89..89`; `x`/`y`/`z` wrap only the axis turned; pan and zoom do not normalise angles, and `r` restores the original command-line values. Interactive wheel/key zoom stays above distance `1e-3` (the CLI's `--distance` takes any positive float written below `1e30`), and any pan or zoom whose value the command line could not reproduce is refused with a message.

| Input | Effect |
|---|---|
| `left drag` | Orbit round the target. |
| `right` / `middle drag` | Pan the target (tracking the pointer at the target's depth). |
| `wheel` | Move closer or farther; for a texture, zoom in or out (manual zoom `1..64`; auto-fit is uncapped). |
| `click` | Pin the readout to the clicked pixel (`Esc` unpins). |
| `Left` / `Right` | Orbit yaw by `5` degrees. |
| `Up` / `Down` | Orbit pitch higher or lower by `5` degrees (`-89..89`). |
| `Shift+arrows` | Pan the target (by `16` 1x pixels). |
| `+`, `=`, `-`, `PgUp`, `PgDn` | Move closer or farther; for a texture, zoom in or out by `1`. |
| `x`, `y`, `z` (`X`, `Y`, `Z`) | Rotate the model `15` degrees about `x`, `y` or `z` (uppercase reverses). |
| `r` | Reset camera, model rotation and texture zoom to their starting CLI values. |
| `f` | Frame again: bounds' centre and auto-fit distance (keeping any explicit `--fov`), or auto-fit zoom for a texture. |
| `1`–`8` | Set internal scale (`1x`–`8x`). |
| `d` | Toggle dithering. |
| `p` | Toggle precise vertices (above `1x`). |
| `c` | Toggle perspective-correct texturing. |
| `w` | Toggle `16:9` widescreen. |
| `s` / `S` | Step subdivision forward/back (`off`, `8`, `16`, `32`, `64`, `128`, `256`, `512`, `1023`). |
| `g` | Toggle geometry path (`GTE` / `Float`). |
| `t` | Step worker threads (`0` one per CPU, `1`, `2`, `4`, `8`, `16`). |
| `0` | Reset every runtime switch to console defaults (keeps thread count). |
| `b` | Switch backend between software and Vulkan (opens a new context carrying current switches; falls back to software with a message if Vulkan is unavailable). |
| `l` | Toggle lights on or off (`--no-lights`). |
| `k` | Cycle clear colour: as given on CLI, black (`000000`), white (`ffffff`), magenta (`ff00ff`). |
| `v` | Cycle view mode: colour, debug draw IDs, first-bucket map. |
| `[` / `]` | Step a texture's palette backward/forward (wraps around). |
| `o` | Toggle `--only-face` on the mesh face at the pinned or hovered pixel (off if already active). |
| `u` | Toggle `--unblend-face` on the blended mesh face at the pinned or hovered pixel (off if already active; when the pixel shows no ID on a mesh with blended materials and opaque is off, runs an all-opaque redraw behind the scenes and picks the face that owns the pixel there). |
| `a` | Toggle `--opaque` (every material opaque so blended faces write debug IDs). |
| `n` | Clear all probes (`only-face`, `opaque`, `unblend-face` off). |
| `Ctrl+S` | Save the view on show (PNG + JSON) and print its `png` and `inspect` commands. |
| `Tab`, `m` | Toggle the side panel. |
| `h`, `?`, `F1` | Toggle the on-screen key help overlay. |
| `Esc` | Close the help overlay if open, else unpin a pinned pixel, else quit. |
| `q` | Quit. |

#### Panel

The scrollable 290 px right-hand raygui panel (toggled with `Tab` or `m`) exposes many of the keyboard actions and live telemetry:

- **Context:** Backend (`Software`/`Vulkan`), Scale (`1`–`8`), Dithering, Precise vertices, Perspective-correct, Widescreen 16:9, Geometry (`GTE`/`Float`), Subdiv (`off` / `8`–`1023` px), Threads (`0 (one per CPU)`, `1`, `2`, `4`, `8`, `16`) and `Console's switches (0)`.
- **Scene:** Clear colour (`RRGGBB` stepper), View (`Colour`/`IDs`/`Buckets`); for a mesh: Lights, live `yaw`/`pitch` and `framed`/`moved` status (indicating whether `distance` is explicit), `Reset (r)` and `Frame (f)`; for a texture: Palette (`[ ]`) and Zoom (`+ -`, noting `(fits)` when auto-fitted).
- **Probes** (meshes only): `Every material opaque (a)`, `Face under mouse alone (o)` (or `Face N alone: off (o)`), and `Unblend face under mouse (u)` (or `Face N unblended: off (u)`). Click a pixel to pin it before clicking a face-probe button, since moving the pointer onto the panel clears hover.
- **Actions:** `Save (Ctrl+S)` and `Help (h)` buttons.
- **Frame (stats):** dimensions and active backend name, jitterbug draw, readback and CPU image-generation time in milliseconds (or `not timed` when no clock is available), draw calls (`draws`, `recorded`, `refused`), mesh faces (`given`, `recorded`, `clipped`, `subdivided`), culled/unrecorded counts (`back`, `near`, `far`, `outside`, `empty`, `dropped`), records (`used of limit`), buckets used (`nearest..farthest of buckets`), pixel counts (`with an ID`, `none`), draws with an ID and how many show no pixel (including how many of those are blended), plus the first refusal in red when `refused > 0`.
- **Said:** the latest refusal, Vulkan fallback reason or save status.

#### Readout and pinning

The 40 px bar beneath the frame displays the exact line `jb-view inspect --at X,Y` prints (`at (X, Y): colour ...`, produced by the same function `jv_at_line`) for the pixel under the mouse, or for the pinned pixel once pinned by left-clicking the frame or passing `--at X,Y`. At scales above `1x`, the bar appends `[1x (x/s, y/s)]` (and `, pinned` when pinned; `[pinned]` at `1x`). A pinned pixel is outlined in yellow on the frame and its readout text turns yellow. When the frame changes beneath a stationary pointer (for example after changing scale or resizing), the hover readout updates immediately to the texel now under the pointer. Changing scale moves a pin to the matching position in the picture (`pin * new_scale / old_scale`) and drops it if it falls outside the new frame.

#### Saving and JSON schema (`Ctrl+S`)

Pressing `Ctrl+S` (or clicking **Save**) writes the currently displayed image (`colour`, `ids` or `buckets`) as a PNG and, beside it (replacing a trailing `.png` with `.json`, or appending `.json`), one line of JSON describing the saved view:

- **No overwrites:** both names are reserved with exclusive creation (`O_CREAT | O_EXCL` on POSIX, `_O_EXCL` on Windows) so a save never overwrites a file that already exists, and never writes over an input file or when the PNG and JSON resolve to the same file (detecting links on POSIX, normalised full paths on Windows). With no `-o`, saves use `jb-view-N.png` (`N = 1..99999`) in the working directory, skipping numbers another save has taken (either `.png` or `.json`); with `-o FILE`, if either `FILE` or its `.json` already exists the save is refused. On failure, cleanup of any newly created sibling is best-effort. Nothing is saved while the frame on show is stale or if any state value cannot round-trip through the CLI.
- **Printed output and overlay:** on success, `show` prints to `stdout`:
  1. `saved FILE: W x H, VIEW (and FILE.json)` (`VIEW` is `colour`, `draw IDs` or `first-bucket map`),
  2. the readout line (`at (X, Y): ...`) if a pixel is pinned or hovered,
  3. the POSIX shell-quoted `jb-view png ...` command (using `-o`, `--ids` or `--buckets` matching the active view mode, and placing `--` before files if any input starts with `-`) that reproduces the saved PNG byte for byte,
  4. the POSIX shell-quoted `jb-view inspect ...` command (including `--at X,Y` only when the picked pixel lies inside the frame), and
  5. the one-line JSON written to `FILE.json`.

  The two commands are also shown in a box at the bottom of the frame area until a handled key (without `Ctrl`) or a mouse press in the frame area.
- **JSON schema (`jb_view_show: 1`):** one JSON object per file with top-level keys:
  - `tool` (`"jb-view"`), `version` (jitterbug version string), `jb_view_show` (`1`, the schema version), `png` (saved PNG path), `view` (`"colour"`, `"ids"` or `"buckets"`).
  - Shared with `inspect --json`: `input`, `settings`, `probes` (always present in `show`'s JSON, unlike `inspect --json`), `backend`, `frame`, `camera` (meshes only), `stats`, `pixels`.
  - Viewer state: `threads` (requested thread count), `lights` (boolean), `backend_asked` (`"software"` or `"vulkan"`), for a mesh `orbit` (`{"yaw", "pitch", "distance", "target", "fov", "rotate"}`, where `distance`, `target` and `fov` are each independently `null` when framed or unset — `f` clears `distance` and `target` without clearing an explicit `fov`) or for a texture `zoom` (effective zoom) and `zoom_asked` (`0` when auto-fitted), `pinned` (boolean), and `at` (an entry in `inspect --json`'s `at` format — including `{"x": X, "y": Y, "what": "outside"}` when a pinned pixel is outside the frame — or `null` when no pixel is picked).
  - `commands`: `{"png": {...}, "inspect": {...}}`, each containing `"argv"` (array of argument strings) and `"line"` (the POSIX shell-quoted command line). Because JSON strings escape non-UTF-8 bytes as `\u00XX`, whenever any argument in a command is not valid UTF-8, that command object also includes `"argv_hex"`: an array of lowercase hex strings holding each argument's exact bytes losslessly.
- **Replaying saved commands:** run from the original working directory (or remap the paths) with the same assets and a compatible `jb-view`, substituting the real binary for `argv[0]` if `jb-view` is not on `PATH`. To verify a saved PNG without overwriting it, point the `png` command's output operand (`-o`, `--ids` or `--buckets` value) at a fresh scratch file (`png` overwrites existing files). To get JSON from the saved `inspect` command, insert `--json` right after `inspect` (appended after `--`, it becomes a filename). For non-UTF-8 paths on POSIX, hex-decode every `argv_hex` element to bytes and run the argument vector directly. Note two replay limits: a saved frame can contain renderer refusals (so replaying `png` or `inspect` can write the matching PNG and return status `3`), and a Vulkan view emits `--backend vulkan` rather than `--require-vulkan` (so it can fall back to software with status `0`; check `backend` in the report, or add `--require-vulkan`, when the backend matters).

#### `show` options

`show` accepts all common runtime switches (except `--strict`), camera/texture options and probe options (`--only-face`, `--opaque`, `--unblend-face`), plus:

| Option | Effect |
|---|---|
| `-o FILE` | Destination path for saves (`Ctrl+S`); refused if `FILE` or its `.json` already exists. Default `jb-view-N.png` in the working directory. |
| `--at X,Y` | Pin pixel `(X, Y)` of the frame at the starting scale (if repeated, `show` uses the first). |
| `--keys KEYS` | Press each literal bound character in `KEYS` at start-up in order (not key names like `Esc` or `Ctrl+S`; updates the frame between keys, so pair with `--at X,Y` for `o` or `u` since there is no hover yet; e.g. `--keys v2d`). A string starting with `-` followed by a non-digit, non-`.` character (such as `-v` or `--`) is refused by the option-value guard, and unknown characters exit with status `2`. |
| `--window WxH` | Initial window size (`64..16384` each way; default `max(640, frame_w * 2 + 290)` by `max(680, frame_h * 2 + 40)`). |
| `--frames N` | Poll at 60 FPS instead of event waiting and close after showing at most `N` window frames (`1..1073741824`, for scripts); quitting earlier writes no screenshot. |
| `--screenshot FILE` | Requires `--frames N` (else status `2`): writes the whole window (panel included) on the last frame via raylib's `ExportImage`, which picks the format from `FILE`'s extension (e.g. `.png`, `.bmp`). Refuses to overwrite any input file (status `1`; detects symlinks and hard links on POSIX only — on Windows, normalised full paths are compared without following links). |
| `--self-test` | Fixture test for `jb-view`'s tests (not a validator for arbitrary input): drives `show`'s state layer (`ui.c`) without a window in every build, assuming default size and switches and a mesh face at the centre, and removes files under its `-o` prefix (default `jb-view-self-test`) before reusing them (use a scratch prefix). Exercises keys, drags, wheel, view modes, readout/probes, failure/stale recovery, saves, range limits, wrapping and backend switching; runs each saved `png` command for byte equality and parses each `inspect` command (the CTest harness runs both externally and checks selected JSON values when `python3` is present). With `--require-vulkan` on a mesh, tests Vulkan saves/replay and image equality when switching backends. Exits `0` on pass, `1` on failure. |
| `--window-test` | Requires `JB_VIEW_WINDOW` (cannot be combined with `--self-test`, status `2`): opens a fixed hidden `1200 x 640` window and changes frame size (enlarged and shrunk to `1/2`, `1/3`, `1/4` without resizing the OS window), switches, view modes and backend, checks every displayed frame pixel against `texel_at`, verifies the hover readout follows scale/size changes and checks that idle updates draw nothing. Prints `SKIP` and exits `77` when no window can open (CTest marks it skipped). |

#### Builds without a window

When `jb-view` is built without `JB_VIEW_WINDOW` (`JB_VIEW_WINDOW=OFF`, raylib 6 or raygui 5.0+ not found under `AUTO`, or Emscripten under `AUTO`/`OFF`), `jb-view show` prints a message to `stderr` and exits with status `1` (`jb-view help show` prints `This build has no window.` instead of `This build has a window.`). The headless verbs (`png`, `sheet`, `inspect`) and `jb-view show --self-test` behave identically in every build.

### Exit statuses and determinism

| Status | Meaning |
|---|---|
| `0` | Done (for `show`, even if a displayed frame had renderer refusals or a save was refused). |
| `1` | Input could not be read or loaded (or `--palette` is out of range, `--only-face`/`--unblend-face` is past the end of the mesh, or `--unblend-face` without `--opaque` has no free material slot), output could not be written (`stdout` included; on POSIX, `SIGPIPE` is ignored so a closed pipe fails cleanly with status `1`), no context/frame could be made (including frame setup failures before drawing, device loss or capture/allocation failure), a `sheet` would exceed `65535` pixels either way or `256 MiB`, normal `show` was invoked in a build without `JB_VIEW_WINDOW` or could not open a window, `show --screenshot` targets an input file, or `show --self-test` / `--window-test` failed (message on `stderr`). |
| `2` | Invalid command line (including negative or `> 1073741824` `--only-face`/`--unblend-face` values, or malformed numeric probe options even for a texture), duplicate output destinations, `--require-vulkan` with `--backend software`, invalid orbit parameters, a camera refused by `jb_set_camera` before drawing, an unknown character in `show --keys`, `show --screenshot` without `--frames`, or `show --self-test` combined with `--window-test`; the message names the offending options. |
| `3` | Headless verbs (`png`, `sheet`, `inspect`): library refused calls while drawing (in any cell of a `sheet`; new failures only, as `jb_frame_stats` counts them, including cameras that pass `jb_set_camera` but hit draw-time GTE limits). Partial outputs and the report are still written when capture and writing succeed (otherwise status `1` is returned); `stderr` names the first refusal. (`show` reports refusals in the viewer and still exits `0`.) |
| `4` | `inspect --fail-on-undrawn`: probe-based diagnosis found recorded draws showing no pixel (excluding unprobed faces beyond `256` and unprobable `65536`-material or `--unblend-face`-held faces). |
| `5` | `--strict`: a texture slot was drawn with the checker, or the frame (or a `sheet` cell) has nothing drawn (every pixel is the clear colour, with no draw's ID — `--strict` always enables debug IDs so `png`, `sheet` and `inspect` agree). |
| `77` | `show --window-test` only: hidden window could not open (prints `SKIP`, which CTest marks as skipped; normal `show` with no display exits `1`). |

When several conditions hold, exit status precedence is `1 > 3 > 5 > 4` (`1` wins over `3`, `3` over `5`, and `5` over `4`).

PNGs and reports are designed to be byte-for-byte deterministic for the same inputs and options across platforms, thread counts and backends (differing only in the backend name between software and Vulkan); automated tests verify 1-vs-4-thread determinism (`jb_view_same`), software-vs-Vulkan headless parity (`jb_view_vk`, comparing PNGs, sheets and JSON reports ignoring `"backend"`), Vulkan `show` saves/replay and image equality across backend switches (`jb_view_show_vk`), and byte-identical PNG replay plus readout and selected JSON checks for `show`'s saved views (`jb_view_show*`).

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
| `--no-exact-1x` | off | Call `jb_set_exact_1x(jb, 0)`. Above 1x, skip the separate 1x drawing pass for non-fill primitives. Reads of stale 1x tiles average the scaled pixels, so VRAM contents can differ. Has no effect at 1x. |
| `--depth` | off | Enable depth export (`jb_set_depth_export(jb, 1)`) in every context and read `jb_frame_depth` after `jb_frame` on every timed frame (counted inside `jb_frame`'s time; with `--inflight`, passes `JB_SUBMIT_DEPTH` to `jb_frame_submit`). Give it before `--check` to verify the stored hashes with depth export on (`jb_bench_check_depth`, and `jb_bench_check_depth_vk` with `--backend vk`). |
| `--inflight` | off | Run the pipelined frames-in-flight loop (`jb_frame_submit` / `jb_frame_get`, two frames in flight): warms up synchronously, times draw plus submit alone on the first timed step and draw/submit/get thereafter (without the synchronous loop's `jb_vram_read` probe), and drains the final frame untimed (still checking it for device loss or missing depth); the "`jb_frame` alone" column is the submit and get time. (The standalone harness in [docs/performance.md](performance.md#frames-in-flight-090) starts timing with the last warm-up frame in flight and includes the final drain.) Give it before `--check` to verify the stored hashes with frames in flight (`jb_bench_check_inflight`, and `jb_bench_check_inflight_vk` with `--backend vk`). |
| `--frames N` | `120` | Timed frames per configuration. |
| `--warmup N` | `10` | Untimed warm-up frames before timing. |
| `--max-time S` | `10` | Stop a configuration early after `S` seconds once at least 30 frames have been timed. |
| `--markdown` | — | Format results as Markdown tables. |
| `--csv` | — | Format results as CSV. |
| `--stats` | — | Print primitive counts, pixel areas and overdraw for each workload without timing. |
| `--quick` | — | Short run: `--scales 1,2 --threads 1,0 --frames 20 --warmup 3` (`--threads 1` under single-threaded Emscripten; `--threads 1,0` with `JB_WASM_THREADS=ON`). |
| `--check` | — | Draw short deterministic runs and verify their frame hashes against stored values (exit status `1` on mismatch). Times nothing; registered as `jb_bench_check` in CTest (plus `jb_bench_check_depth` with `--depth`, `jb_bench_check_inflight` with `--inflight --depth`, `jb_bench_check_vk` with `--backend vk`, `jb_bench_check_depth_vk` with `--backend vk --depth`, and `jb_bench_check_inflight_vk` with `--backend vk --inflight --depth` — pass `--backend vk`, `--depth` and `--inflight` before `--check`). |

To see whether a change is faster, compare two builds with `tools/jb-bench/compare.sh OLD_BENCH NEW_BENCH [options]`. It runs both in turn, five rounds (`ROUNDS`) at 1x, 2x and 4x on one thread, and prints each configuration's lowest median and the ratio, in about a minute. `jb-bench` options go to both, as `--backend vk` or `--workloads heavy`:

```sh
cp build/tools/jb-bench/jb-bench /tmp/old-bench   # before the change
tools/jb-bench/compare.sh /tmp/old-bench build/tools/jb-bench/jb-bench
```
