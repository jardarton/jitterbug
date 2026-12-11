# raylib-settings

[first-light](../first-light/README.md)'s scene, drawn by jitterbug inside a [raylib](https://www.raylib.com/) 6 window, with an in-game settings menu drawn by [raygui](https://github.com/raysan5/raygui) 5.0 at the window's full resolution over the low-resolution frame. It shows three things:

- **Embedding `jb_frame` in a raylib loop** (`main.c`): each frame's RGBA bytes go to a texture with `UpdateTexture`, drawn at the largest whole multiple the window holds, nearest-neighbour (`TEXTURE_FILTER_POINT`), letterboxed, in a resizable window. A new texture is made only when the frame's size changes, and the old one is kept until the new one exists. The bytes belong to the context, so they are copied before any setting changes. A frame that fails is not shown: the last good one stays, and the menu says why. The scene advances at 60 frames a second, whatever the display's rate.
- **A settings menu on the device API** (`settings.c`, `include/jitterbug_vk.h`). It offers:
  - the backend (software or Vulkan);
  - the GPU, from `jb_vulkan_devices`: unusable devices are greyed out with what they lack, a selected device the list no longer has is shown as not found, and "Automatic" leaves `jb_config.backend_device` NULL (jitterbug's choice, or `JB_VULKAN_DEVICE`). Hovering a device shows its full name, index and id;
  - the internal scale, 1x to 8x, capped by the device's `max_scale` on Vulkan;
  - the threads requested of the software backend;
  - every drawing switch the friendly level has (dithering, precise vertices, perspective-correct textures, the CLUT cache, widescreen, subdivision of faces longer than 32 pixels with `jb_set_subdivision`, GTE or float geometry);
  - "Composite raylib geometry" (on at the start), which is `jb_set_depth_export`, and "Show depth (greyscale)" (below);
  - a status line: `jb_backend_name`, the device the context is on from `jb_vulkan_context_device`, the frame size and the time a frame takes.

  Changes apply at once: with a `jb_set_*` call where there is one, and with a new context for a new backend or device. A new context replaces the old one only once it has drawn and read back a frame. The scene follows from its frame number alone, so a new context carries on where the old one was. The device selected is never swapped for another. Where Vulkan or that device cannot be used, or the device fails while drawing, the software backend draws (`backend_fallback`), the menu says why, and Retry tries the same selection again. The menu fits the window and scrolls with the mouse wheel when the window is too small for it.

- **raylib's own 3D geometry depth-tested against jitterbug's picture** (`composite.c`, `main.c`), with depth export on. Three raylib shapes, animated from the scene's frame number and lit by first-light's lights in a small shader, cross the scene's surfaces: a bar turning through the cube (inside it, in front of it and behind it), a ball bobbing through the floor and a post standing through it. Each frame is composited at the frame's own resolution into a render texture with a depth buffer: first a full-frame quad of the frame's colours whose fragment shader writes `gl_FragDepth` from `jb_frame_depth`'s linear depths (an R32F texture) through raylib's projection (`+INFINITY` to 1, `0.0f` to 0, so the HUD stays on top), then the shapes with an ordinary depth test. The render texture is shown as the frame is otherwise. "Show depth" draws the same depths in grey (the background dark violet, the HUD white). With the switch off nothing is composited.

  raylib's projection is built from the scene's `jb_camera` (`fl_scene_camera`) by `rs_view_make`, to map view space to the frame's pixels exactly as jitterbug does: jitterbug's own view matrix (`jb_mat4_look_at`); `x / d` and `y / d` times the projection distance `H` (the camera's `projection`, or from `fov_y` with `jb_tanf`, rounded to a whole number on the GTE path) about the 1x frame's centre (427 wide in widescreen), square pixels; `z_near` and `z_far` as OpenGL's depth range; and the half pixel between jitterbug's sampling of scaled pixel `X` at `X / N` and OpenGL's at its centre. The geometry is drawn in raylib's 3D mode with those matrices in place of the ones `BeginMode3D` makes. It is at the PS1 frame's resolution too. The matrices are jitterbug's ideal projection and its sample centres: they do not follow its quantised vertices (whole 1x pixels without precise vertices, the GTE's whole depths) or the GTE path's clipping, so where those move a surface by a fraction of a pixel or a depth step, the composite follows the exported depths, not the shapes' own idea of the surface.

The scene is first-light's own `scene.c` (the `first_light_scene` library, made through `fl_scene_init_config`), not a copy.

## Building and running

The example is built with `-DJB_EXAMPLES=ON` when CMake finds raylib 6 (its CMake package) and a `raygui.h` of raygui 5.0 or later, and `jitterbug_vk` is built (`nix develop` provides all three). The composite's shaders are GLSL 330, so they need raylib built for desktop OpenGL 3.3 (raylib's default, `GRAPHICS_API_OPENGL_33`, or 4.3); a raylib 6 built for OpenGL 2.1 or ES passes the build's check, and then the example shows the frame without composite and the menu says why (`rlGetVersion`).

```sh
nix develop -c cmake -S . -B build -G Ninja -DJB_EXAMPLES=ON
nix develop -c cmake --build build --target raylib-settings
build/examples/raylib-settings/raylib-settings
```

Or with Nix, which also runs the self-test on lavapipe and the GL test on Mesa's llvmpipe under Xvfb as it builds (`checks.raylib-settings`):

```sh
nix build .#raylib-settings
result/bin/raylib-settings
```

`Tab` or `Esc` opens and closes the menu, which is driven by the mouse. The window's close button, or the menu's Quit, exits.

- `raylib-settings [--vulkan] [--menu] [--scale N] [--widescreen] [--no-composite] [--depth-view] [--frames N] [--screenshot PATH]`: `--vulkan` starts on Vulkan with the automatic device, `--menu` starts with the menu open, `--scale N` and `--widescreen` start at that scale and 16:9, `--no-composite` starts with depth export and raylib's shapes off, `--depth-view` starts showing the depths, `--frames N` quits after `N` frames, and `--screenshot PATH` then saves the last frame, menu included, as a PNG.
- `raylib-settings --gl-test`: the composite drawn by OpenGL in a hidden window, for fixed scene frames on software at 1x and at 2x 16:9: points along the shapes' axes in front of the depth jitterbug exports at their pixel must show the shape there, points behind it (by more than the shape's surface can come nearer along that ray) must leave the frame's own pixel, and most other pixels must be the frame's. It fails with the frame's depths not written or the shapes not depth-tested. It runs as the `raylib_settings_gl` test, skipped (exit status 77) where no window opens.
- `raylib-settings --self-test [--require-vulkan]`: a test of the settings layer (`settings.c`, not the menu's drawing), without a window. It makes the changes the menu makes: each switch (subdivision included, then kept on for the Vulkan steps), depth export (on from there, off and on again on Vulkan), the threads and scale (out of range too), Vulkan with the automatic device, each device by its id, a missing device, a retry, and back to software. After each change it checks the settings the context has, its backend and device, the fallback's reason, the frame's size and bytes against a software reference, and with depth export its depths' size and bytes too (none without it). Without Vulkan it checks the fallback instead; `--require-vulkan` fails unless some frame, and some frame's depths, were compared on Vulkan. Then it checks the camera match on software at 1x to 3x, 4:3 and 16:9, both geometry paths, with and without precise vertices: points of the floor and of the cube's faces projected by `rs_view_make`'s matrices must have their view depth between the exported depths of the pixels around them (within half a world unit and 0.1%; within a 1x pixel more where vertices are snapped to whole pixels), the floor's edges must fall between the right pixels, and raylib's bar must be partly in front of and partly behind the picture. It runs as the `raylib_settings` test, with `--require-vulkan` on lavapipe with Khronos' validation layer where the Vulkan tests run.

A build outside the flake's package finds the Vulkan loader on the system's library path. Where there is none (as in `nix develop` on NixOS), set `JB_VULKAN_LOADER` to `libvulkan.so.1`'s path, or the menu falls back to the software backend.
