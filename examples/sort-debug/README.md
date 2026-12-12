# sort-debug

A headless C99 example demonstrating jitterbug's back-to-front depth sorting for billboards on terrain (`jb_billboard.sort_point`) and per-pixel debug draw IDs (`jb_set_debug_ids`, `jb_frame_ids`, `jb_debug_label`, `jb_debug_record`, `jb_debug_record_count`).

The scene renders a 16x24 grid of 40-unit rolling-terrain quads (with a central crest) and 400 yellow grass-tuft billboards standing on the quads, using a 4096-bucket ordering table and strict C99 against `<jitterbug.h>` alone (with the vendored `stb_image_write` for optional PNG output).

## Building and running

Built automatically when `JB_EXAMPLES=ON` (requires no windowing library; works natively and under Node in Emscripten builds):

```sh
nix develop -c cmake -S . -B build -G Ninja -DJB_EXAMPLES=ON
nix develop -c cmake --build build
```

Compare default centre sorting with facing-weighted sort points at pixel `(124, 192)`, where a tuft stands in the far half of its ground quad:

```sh
build/examples/sort-debug/sort-debug --at 124,192
build/examples/sort-debug/sort-debug --sort-point --at 124,192 \
  --ids ids.png --buckets buckets.png
```

With default centre sorting, pixel `(124, 192)` reports `mesh face "terrain"` because the tuft's centre lies farther than its quad's average depth; with `--sort-point`, it reports `billboard "tufts"` with the `sort-point` flag and the total visible tuft-pixel count increases.

## Command-line options

```text
sort-debug [--sort-point] [--float] [--scale N] [--ids FILE.png]
           [--buckets FILE.png] [--at X,Y]...
```

| Option | Effect |
|---|---|
| `--sort-point` | Sort each tuft by its ground quad's corner nearest the eye where the quad faces the eye, blended back towards the tuft's centre as the quad turns edge-on or away (the facing-weighted heuristic in `jb_billboard`'s comment and [docs/api.md](../../docs/api.md#depth-ordering-and-billboards)). |
| `--float` | Use `JB_GEOMETRY_FLOAT` instead of the default `JB_GEOMETRY_GTE`. |
| `--scale N` | Render at scale `N` (`1`–`8`, default `1`). |
| `--ids FILE.png` | Write a false-colour PNG of `jb_frame_ids`: a hashed colour per draw ID, black for `JB_DEBUG_ID_NONE` and white for `JB_DEBUG_ID_CONSOLE`. |
| `--buckets FILE.png` | Write a bucket-heatmap PNG across the scene's active bucket range: red for the nearest bucket in use through green to blue for the farthest, black for pixels with no 3D draw. Uses each draw's reported (first kept) bucket from `jb_debug_record`, so it cannot recover the per-polygon bucket of a multi-bucket face (`JB_DEBUG_BUCKETS`). |
| `--at X,Y` | Inspect pixel `(X, Y)` (in scaled frame coordinates; repeatable up to 16 times). Prints full metadata (draw ID, kind, label, bucket, `OTZ`, `depth_bias`, face index and flags) only when the pixel holds a valid draw ID (`no draw` for `JB_DEBUG_ID_NONE`, `the console level` for `JB_DEBUG_ID_CONSOLE`); out-of-frame coordinates are accepted and reported as `outside the W x H frame`. |

PNGs are written via a checked `stbi_write_png_to_func` writer (checking every `fwrite` and `fclose`, since `stb_image_write`'s own file writer ignores write and close failures) before anything is printed to `stdout`; if any PNG cannot be opened, written or closed (or a library call fails), `sort-debug` prints a diagnostic to `stderr` and exits with status `1` without printing the summary. Invalid command-line arguments exit with status `2`.

## Tests

When `JB_TESTS=ON` and `JB_EXAMPLES=ON`, `examples/sort-debug/CMakeLists.txt` registers five CTest smoke tests on all platforms, plus a sixth (`sort_debug_png_full`) where `/dev/full` exists (not on Windows or Emscripten):

- `sort_debug` — runs `--at 124,192` on the default GTE path and checks that pixel `(124, 192)` is painted over by `mesh face "terrain"` (CTest checks this centre-sorting baseline only on the GTE path).
- `sort_debug_sort_point` — runs `--sort-point --at 124,192` and checks that `billboard "tufts"` wins with the `sort-point` flag.
- `sort_debug_float` — runs `--float --sort-point --at 124,192` and checks the same on the float geometry path.
- `sort_debug_2x` — runs `--scale 2 --sort-point --at 249,385 --ids ... --buckets ...`, verifying both PNGs are written before checking the output line.
- `sort_debug_png_refused` — passes an unopenable `--ids` path (`no-such-directory/ids.png`) and checks (`WILL_FAIL`) that `sort-debug` fails.
- `sort_debug_png_full` — registered only where `/dev/full` exists and not on Windows or Emscripten (`EXISTS /dev/full AND NOT WIN32 AND NOT EMSCRIPTEN`): writes `--ids /dev/full` and checks (`WILL_FAIL`) that the checked PNG writer catches the write/close failure and fails the run.
