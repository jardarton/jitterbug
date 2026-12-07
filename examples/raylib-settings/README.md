# raylib-settings

[first-light](../first-light/README.md)'s scene, drawn by jitterbug inside a [raylib](https://www.raylib.com/) 6 window, with an in-game settings menu drawn by [raygui](https://github.com/raysan5/raygui) 5.0 at the window's full resolution over the low-resolution frame. It shows two things:

- **Embedding `jb_frame` in a raylib loop** (`main.c`): each frame's RGBA bytes go to a texture with `UpdateTexture`, drawn at the largest whole multiple the window holds, nearest-neighbour (`TEXTURE_FILTER_POINT`), letterboxed, in a resizable window. A new texture is made only when the frame's size changes, and the old one is kept until the new one exists. The bytes belong to the context, so they are copied before any setting changes. A frame that fails is not shown: the last good one stays, and the menu says why. The scene advances at 60 frames a second, whatever the display's rate.
- **A settings menu on the device API** (`settings.c`, `include/jitterbug_vk.h`). It offers:
  - the backend (software or Vulkan);
  - the GPU, from `jb_vulkan_devices`: unusable devices are greyed out with what they lack, a selected device the list no longer has is shown as not found, and "Automatic" leaves `jb_config.backend_device` NULL (jitterbug's choice, or `JB_VULKAN_DEVICE`). Hovering a device shows its full name, index and id;
  - the internal scale, 1x to 8x, capped by the device's `max_scale` on Vulkan;
  - the threads requested of the software backend;
  - every drawing switch the friendly level has (dithering, precise vertices, perspective-correct textures, the CLUT cache, widescreen, subdivision of faces longer than 32 pixels with `jb_set_subdivision`, GTE or float geometry);
  - a status line: `jb_backend_name`, the device the context is on from `jb_vulkan_context_device`, the frame size and the time a frame takes.

  Changes apply at once: with a `jb_set_*` call where there is one, and with a new context for a new backend or device. A new context replaces the old one only once it has drawn and read back a frame. The scene follows from its frame number alone, so a new context carries on where the old one was. The device selected is never swapped for another. Where Vulkan or that device cannot be used, or the device fails while drawing, the software backend draws (`backend_fallback`), the menu says why, and Retry tries the same selection again. The menu fits the window and scrolls with the mouse wheel when the window is too small for it.

The scene is first-light's own `scene.c` (the `first_light_scene` library, made through `fl_scene_init_config`), not a copy.

## Building and running

The example is built with `-DJB_EXAMPLES=ON` when CMake finds raylib 6 (its CMake package) and a `raygui.h` of raygui 5.0 or later, and `jitterbug_vk` is built (`nix develop` provides all three):

```sh
nix develop -c cmake -S . -B build -G Ninja -DJB_EXAMPLES=ON
nix develop -c cmake --build build --target raylib-settings
build/examples/raylib-settings/raylib-settings
```

Or with Nix, which also runs the self-test on lavapipe as it builds (`checks.raylib-settings`):

```sh
nix build .#raylib-settings
result/bin/raylib-settings
```

`Tab` or `Esc` opens and closes the menu, which is driven by the mouse. The window's close button, or the menu's Quit, exits.

- `raylib-settings [--vulkan] [--menu] [--frames N] [--screenshot PATH]`: `--vulkan` starts on Vulkan with the automatic device, `--menu` starts with the menu open, `--frames N` quits after `N` frames, and `--screenshot PATH` then saves the last frame, menu included, as a PNG.
- `raylib-settings --self-test [--require-vulkan]`: a test of the settings layer (`settings.c`, not the menu's drawing), without a window. It makes the changes the menu makes: each switch (subdivision included, then kept on for the Vulkan steps), the threads and scale (out of range too), Vulkan with the automatic device, each device by its id, a missing device, a retry, and back to software. After each change it checks the settings the context has, its backend and device, the fallback's reason, and the frame's size and bytes against a software reference. Without Vulkan it checks the fallback instead; `--require-vulkan` fails unless some frame was compared on Vulkan. It runs as the `raylib_settings` test, with `--require-vulkan` on lavapipe with Khronos' validation layer where the Vulkan tests run.

A build outside the flake's package finds the Vulkan loader on the system's library path. Where there is none (as in `nix develop` on NixOS), set `JB_VULKAN_LOADER` to `libvulkan.so.1`'s path, or the menu falls back to the software backend.
