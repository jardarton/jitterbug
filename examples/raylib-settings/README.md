# raylib-settings

[first-light](../first-light/README.md)'s shared scene (`first_light_scene`, created with `fl_scene_init_config`) running inside a [raylib](https://www.raylib.com/) 6 window, with an in-game [raygui](https://github.com/raysan5/raygui) 5.0 settings menu drawn at full window resolution over the frame and raylib 3D shapes composited against jitterbug's exported depth.

## What it shows

- **Embedding `jb_frame` in a raylib loop (`main.c`):** each frame's RGBA8 pixels are uploaded to a raylib texture (`LoadTextureFromImage` on first upload or size change, `UpdateTexture` to reuse it) and drawn nearest-neighbour (`TEXTURE_FILTER_POINT`) at the largest whole multiple the window holds (or shrunk to fit if the frame exceeds the window), centred on black in a resizable window. The colour texture is kept until a replacement at a new size succeeds, and the depth texture and composite render target are allocated lazily when compositing is on; bytes are uploaded before any setting change invalidates `jb_frame`'s buffer. If a frame fails to draw or read back, the last good frame stays on screen and the menu reports the reason. The animation targets 60 ticks a second independently of the display refresh rate, capping catch-up at four ticks after a stall.
- **A live settings menu on the device API (`settings.c`, [include/jitterbug_vk.h](../../include/jitterbug_vk.h)):**
  - **Backend and GPU:** switch between software and Vulkan, and pick a GPU from `jb_vulkan_devices`. Unusable devices are greyed out with the missing capability (except a currently selected one, which stays clickable to retry), a saved selection missing from the list is flagged as not found, and "Automatic" leaves `jb_config.backend_device` `NULL` (using `JB_VULKAN_DEVICE` if set, otherwise automatic ranking). Hovering a row shows the full name, index, type and id, plus `max_scale` for usable devices or the missing capability for unusable ones.
  - **Scale and threads:** internal scale from `1x` to `8x` (capped by the selected device's `max_scale` on Vulkan) and requested software thread count (`0`–`16`, where `0` is automatic: one per CPU, capped at `16`).
  - **Drawing switches:** dithering, precise vertices (above `1x`), perspective-correct textures, CLUT cache, widescreen (`16:9`), 32-pixel subdivision (`jb_set_subdivision`), GTE vs float geometry, `"Composite raylib geometry"` (`jb_set_depth_export`, on at start), and `"Show depth (greyscale)"`.
  - **Status and recovery:** shows `jb_backend_name`, the active Vulkan device (`jb_vulkan_context_device`) or requested CPU threads, frame dimensions and smoothed frame time. Changes use `jb_set_*` where supported; backend or device changes create a new context and swap only after it draws and reads back a frame (and its depths when depth export is on), continuing seamlessly from the scene's frame number. A selected device is never silently swapped for another: when Vulkan or that device cannot be created, `backend_fallback` starts the software backend instead; when a Vulkan device is lost mid-frame (`JB_ERROR_DEVICE_LOST`), the example tries to recreate the context on software itself (keeping the last good frame on screen if that fails too). In either case the menu explains why and **Retry** tries the selection again. The menu fits small windows and scrolls with the mouse wheel.
- **Depth-tested 3D compositing (`composite.c`, `main.c`):** with `"Composite raylib geometry"` on, three animated raylib shapes driven by the scene frame number and lit by `first-light`'s lights cross jitterbug's surfaces — a red bar turning through the cube, a green ball bobbing through the floor and a gold post swaying through the floor. Each frame is composited at jitterbug's frame resolution into a depth-buffered render texture:
  1. A full-frame quad samples the uploaded RGBA frame and R32F `jb_frame_depth` textures, writing `gl_FragDepth` through raylib's projection (`+INFINITY` maps to `1.0`, `0.0f` to `0.0` so the HUD stays on top).
  2. Raylib draws its 3D shapes with an ordinary depth test using matrices built from `fl_scene_camera()` by `rs_view_make`, matching jitterbug's view matrix (`jb_mat4_look_at`), projection distance `H` (from `projection` or `fov_y` via `jb_tanf`, rounded to a whole number on `JB_GEOMETRY_GTE`), 1x frame centre (`427` wide in widescreen), square pixels, the camera's own `z_near`..`z_far` depth range, and the half-pixel shift between jitterbug's `(X / N, Y / N)` triangle-coverage sampling and OpenGL's `(X + 1/2, Y + 1/2)` pixel centres (see [docs/api.md](../../docs/api.md#depth-export)).

  `rs_view_make` is a worked example of the ideal projection and depth conversion for this scene (omitting the library's `double` fallback for extreme `fov_y`); it does not model vertex quantisation (integer 1x vertices at `1x` or without `precise_vertices`, `1/256`-pixel vertices above `1x` with `precise_vertices`, whole GTE `SZ` depths) or GTE near clipping (`first-light` clips at `32.25` on GTE vs `32` here). Where those shift a surface slightly, the composite follows the exported depths; a host that must match GTE clipping too uses the effective near plane in its projection and the same projection for converting depth. `"Show depth (greyscale)"` renders the combined depths in grey (background dark violet, HUD white). With the composite switch off, depth export is disabled and jitterbug's frame is displayed directly.

## Building and running

Built with `-DJB_EXAMPLES=ON` when CMake finds raylib 6 (CMake package), `raygui.h` (raygui 5.0 or later) and `jitterbug_vk` (`nix develop` provides all three):

```sh
nix develop -c cmake -S . -B build -G Ninja -DJB_EXAMPLES=ON
nix develop -c cmake --build build --target raylib-settings
build/examples/raylib-settings/raylib-settings
```

Or with Nix, which also runs `--self-test --require-vulkan` on lavapipe and `--gl-test` on Mesa's `llvmpipe` under Xvfb (`checks.raylib-settings`):

```sh
nix build .#raylib-settings
result/bin/raylib-settings
```

The composite shaders are GLSL 330 and require raylib built for desktop OpenGL 3.3 (`GRAPHICS_API_OPENGL_33`, raylib's default) or 4.3. A raylib 6 built for OpenGL 2.1 or OpenGL ES still builds, but skips compositing at run time (without disabling depth export) and reports why in the menu (`rlGetVersion`); shader compile failures, missing float textures and incomplete framebuffers fall back the same way.

Outside the Nix package, `jitterbug_vk` searches the system library path for the Vulkan loader; where none is on the default path (such as inside `nix develop` on NixOS), set `JB_VULKAN_LOADER` to the full path of `libvulkan.so.1` or the example will fall back to software.

## Controls and options

Press `Tab` or `Esc` to toggle the mouse-driven settings menu. Close the window or click **Quit** to exit.

- `raylib-settings [--vulkan] [--menu] [--scale N] [--widescreen] [--no-composite] [--depth-view] [--frames N] [--screenshot PATH]`
  - `--vulkan`: start on Vulkan (automatic device).
  - `--menu`: start with the settings menu open.
  - `--scale N`, `--widescreen`: start at scale `N` and in `16:9`.
  - `--no-composite`: start with depth export and raylib shapes off.
  - `--depth-view`: start in greyscale depth view (takes effect while compositing is active).
  - `--frames N`: exit after `N` window draws.
  - `--screenshot PATH`: save the last drawn window frame (menu included) via raylib's `ExportImage` when `--frames N` finishes (use a `.png` extension for PNG).
- `raylib-settings --self-test [--require-vulkan]` (CTest `raylib_settings`): headless test of `settings.c` and `composite.c` without opening a window. Walks through every switch in the settings layer (not the GUI-only greyscale depth view), depth export across aspect ratios, scales and Vulkan devices, out-of-range clamping, automatic and per-id Vulkan selection, missing-device fallback and retry, checking context state plus pixel and depth parity against a software reference (`--require-vulkan` fails unless at least one frame and its depths were compared on Vulkan; CTest adds it when Vulkan tests are configured, alongside Khronos' validation layer when validation is configured). Then checks `rs_view_make`'s camera match on software across `1x`–`3x`, `4:3` and `16:9`, GTE and float geometry, with and without precise vertices: projected floor and cube-face depths must lie within the surrounding exported depths (within `0.5 + 0.1% · d` world units, widened by one 1x pixel when vertices snap), `rs_view_window_depth` must match projected window depth, floor edges must fall between floor and `+INFINITY` sky pixels, and the bar must lie partly in front of and partly behind jitterbug's picture.
- `raylib-settings --gl-test` (CTest `raylib_settings_gl`): draws real OpenGL composites in a hidden window on software across four fixed frames at `1x` `4:3` and `2x` `16:9` precise, checking selected samples along each shape's axis against jitterbug's exported depth with a 10-world-unit margin (samples in front must change the pixel's RGB from the frame's own, and samples behind by more than the shape's surface reach must keep it — without checking which shape drew or its exact colour) and checking that at least 70% of pixels per frame keep the frame's RGB. Exits with status `77` (skipped by CTest) if no window can open (failing if a window opens without a working compositor); `checks.raylib-settings` runs it under `xvfb-run` on Mesa's `llvmpipe`.
