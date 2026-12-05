# raylib-settings

[first-light](../first-light/README.md)'s scene, drawn by jitterbug inside a [raylib](https://www.raylib.com/) 6 window, with an in-game settings menu drawn by [raygui](https://github.com/raysan5/raygui) 5.0 at the window's full resolution over the low-resolution frame. It shows two things:

- **Embedding `jb_frame` in a raylib loop** (`main.c`): each frame's RGBA bytes go to a texture with `UpdateTexture` (the texture is made again only when the frame's size changes), drawn at the largest whole multiple the window holds, nearest-neighbour (`TEXTURE_FILTER_POINT`), letterboxed, in a resizable window. The scene advances at 60 frames a second, whatever the display's rate.
- **A settings menu on the device API** (`settings.c`, `include/jitterbug_vk.h`): the backend (software or Vulkan); the GPU, from `jb_vulkan_devices` (unusable devices greyed out with what they lack; "Automatic" leaves `jb_config.backend_device` NULL); the internal scale, 1x to 8x, capped by the device's `max_scale` on Vulkan; the software backend's threads; every drawing switch the friendly level has (dithering, precise vertices, perspective-correct textures, the CLUT cache, widescreen, GTE or float geometry); and a status line (`jb_backend_name`, the device from `jb_vulkan_context_device`, the frame size, the time a frame takes). Changes apply at once: with a `jb_set_*` call where there is one, with a new context for a new backend or device. The scene follows from its frame number alone, so a new context carries on where the old one was. Vulkan contexts are made with `backend_fallback`; when Vulkan cannot be used, the software backend draws, and the menu says why.

The scene is first-light's own `scene.c` (the `first_light_scene` library, made through `fl_scene_init_config`), not a copy.

## Building and running

The example is built with `-DJB_EXAMPLES=ON` when CMake finds raylib 6 (its CMake package) and `raygui.h`, and `jitterbug_vk` is built (`nix develop` provides all three):

```sh
nix develop -c cmake -S . -B build -G Ninja -DJB_EXAMPLES=ON
nix develop -c cmake --build build --target raylib-settings
build/examples/raylib-settings/raylib-settings
```

Or with Nix, which also runs the self-test on lavapipe as it builds:

```sh
nix build .#raylib-settings
result/bin/raylib-settings
```

`Tab` or `Esc` opens and closes the menu, which is driven by the mouse. The window's close button, or the menu's Quit, exits.

- `raylib-settings [--vulkan] [--menu] [--frames N] [--screenshot PATH]`: `--vulkan` starts on Vulkan with the automatic device, `--menu` starts with the menu open, `--frames N` quits after `N` frames, and `--screenshot PATH` then saves the last frame, menu included, as a PNG.
- `raylib-settings --self-test`: without a window, goes through every menu path (each switch, the threads and scale, Vulkan with the automatic device, each device by its id, a missing device, and back to software) and checks each frame against a software reference byte for byte. It runs as the `raylib_settings` test (on lavapipe with Khronos' validation layer where the Vulkan tests run).

A build outside the flake's package finds the Vulkan loader on the system's library path; where there is none (as in `nix develop` on NixOS), set `JB_VULKAN_LOADER` to `libvulkan.so.1`'s path, or the menu falls back to the software backend.
