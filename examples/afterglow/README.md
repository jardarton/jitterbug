# Afterglow

It is 2:13 a.m. in a closed TV repair shop. Follow the camera from the wet street, across the workbench and into a broadcast. Five programs share the same 1024 × 512 VRAM as the shop that receives them. The camera returns through a different set.

The 74-second reel runs at 30 fps. The geometry, 4-bit textures, palettes and bitmap captions come from C. The player has no video, downloaded assets or network dependency. A procedural stereo soundtrack follows the same frame clock in the browser and the Guided movie.

## Watch or experiment

Open `build-afterglow/web/index.html` in a browser with WebAssembly SIMD support. The file works offline. Guided starts automatically unless reduced motion is enabled. Space or a click on the picture toggles playback. Scrub to a frame or use 0–9 to jump to segments A–J.

- **Sound** starts muted. Click the speaker beside Play to hear the street, the sign and the sets. The browser remembers this preference when storage is available. On later visits audio still waits for a gesture. It follows the picture through seeks and mode changes.
- **Guided** holds the dithered 1× street for eight seconds. Two-second steps take the raster to 2×, 3× and back through 2× to 1×. In the aisle, compare bent grout lines on the affine left with straight ones on the perspective-correct right. A second sweep compares 1× and enhanced rendering on the return trip. Choose any manual mode or change a switch to take control. The Guided button restores the tour at the current frame.
- **Try this** changes one setting. Each segment has its own cue. If the subject has left the frame, the player can seek to its example.
- **PS1 · 1×** draws a dithered, affine 320 × 240 image with snapped vertices. **Enhanced · 3×** draws at 960 × 720 with precise vertices and perspective-correct textures.
- **Compare** renders the same frame twice. Drag the diagonal divider or use the arrow keys while it has focus. The left side uses snapped, affine geometry. The perspective and precision switches control the right side.
- **Under the hood** exposes dithering, perspective, precision, subdivision, fog, the CLUT cache, widescreen and draw IDs. The 16:9 framing widens the shop camera and crops the vertical overscan. The lens, full-screen broadcasts and handover retain their original projection. Draw IDs colour the last opaque writer in the final pass. The counts include the live programs and both sides of a comparison. Equal counts appear once.
- **Frame proof** compares FNV-1a 64 over uncompressed RGBA8 against the native reference. Guided includes the actual C captions and composites. Compare reports its 1× side. Custom settings have no reference. The test suite independently hashes the displayed canvases and the bytes returned by WebAssembly. The reference run exercises native software and WebAssembly. It does not certify a Vulkan run.

One worker owns the single-threaded WebAssembly renderer. It draws ahead during inexpensive sections to sustain 30 fps through the resolution steps and split views. A short buffer builds at startup and after certain seeks. The millisecond readout measures rendering, while fps measures presentation. Enhanced, Compare and slower devices may play below 30 fps. The player preserves each frame.

## Sound

The C program exports the camera’s distance through the glass, the sign’s projected position, its brightness, the failing I and all cue times. The same JavaScript synthesizer renders these controls in a second worker and in Node. Each one-second chunk uses sample-indexed noise and a short filter lead-in so chunks can be generated in any order. The player starts with the chunk at the playhead, queues adjacent buffers on the Web Audio clock and resynchronizes if drift exceeds 40 ms. No audio files are embedded in the player.

## Reproduce the build

Run these commands at the repository root. The native build uses C99, CMake and Ninja. Movie export needs Node, sha256sum and FFmpeg with libx264, AAC, drawtext, ebur128 and showspectrumpic. The standalone player needs Emscripten, Node and a Chromium executable for the checks.

```sh
root=$(pwd)
demo="$root/examples/afterglow"
nix develop -c "$demo/build.sh"
nix shell nixpkgs#ffmpeg-full nixpkgs#nodejs -c "$demo/motion.sh"
nix develop -c "$demo/wasm.sh"
node "$demo/check-player.cjs" --playthrough
```

- `motion.sh --check` checks all three presets against the reference without writing images. `--record` replaces the reference after two independent native passes agree. `--encode` uses existing PNGs.
- `audio.sh` runs automatically during movie export. Use it on its own to compare two WAV renders and refresh the loudness log and spectrogram.
- `wasm.sh` compares every tenth Guided and plain frame with native before embedding the program and reference table. Rebuild the player after updating the reference.
- `check-player.cjs` uses Chromium over a private DevTools pipe. Set `CHROMIUM` to override its executable. Omit `--playthrough` to skip both real-time loops. The player test also exercises every switch, the contextual hints, dragging, seeking, chapters, hash readouts the phone layout, trusted audio activation, mute, seek drift and samples from both synthesizers.
- `build-afterglow/afterglow 1|3|guided DIRECTORY [FIRST [STEP]]` renders an inclusive first frame followed by the specified stride. Use an existing directory or `-` for hashes alone. Set `AFTERGLOW_TIMES=1` for timings on stderr. The `camera` subcommand writes the frame, eye XYZ, target XYZ and projection per tick. The `cues` subcommand emits the JSON controls for the synthesizer.

## In the repository's build

With `-DJB_EXAMPLES=ON`, CMake builds the reel with the library's own warning and determinism flags (`examples/afterglow/CMakeLists.txt`):

- `afterglow-headless` renders frames without a window: `--guided` or `--scale S` (1 to 8), `--start N`, `--frames N`, `--step N`, `--threads N`, `--png DIRECTORY` (`NNN.png`, or `1x-NNN.png`, `3x-NNN.png` and `guided-NNN.png` when `--expect` plays all three runs), `--expect expected.txt` (with neither `--guided` nor `--scale`, all three runs) or `--record expected.txt`. The target `afterglow_record` writes `expected.txt` again.
- The tests `afterglow` (one thread a context), `afterglow_4t` (four), `afterglow_vk` (every context forced onto Vulkan on lavapipe) and, under Emscripten, `afterglow_web_module` and `afterglow_web_module_4t` (the page's module under Node) check every 23rd frame of each run against `expected.txt` (`JB_AFTERGLOW_STEP`). Under Emscripten `afterglow_reference` checks the JavaScript's reader of `expected.txt` (`web/reference.cjs`), and `afterglow_page` checks that the page in the build's `web/` has every file it loads and that its own `worker.js` and module draw matching frames. The flake's `checks.afterglow-reel` checks every frame natively.
- Under Emscripten, `afterglow-web` builds the page's module (`afterglow.js`, or `afterglow-threads.js` with `-DJB_WASM_THREADS=ON`) and `afterglow-page` the pages (`web/assemble.cjs`): `web/index.html` with its renderer worker beside it (`web/renderer.js`, which takes the threaded module where the page is cross-origin isolated, and `worker.js`), `coi-serviceworker.js`, and the single file `web/afterglow-offline.html`.

```sh
nix build .#afterglow-web -o afterglow-web    # the served page, both modules, and afterglow-offline.html
python3 -m http.server -d afterglow-web 8000  # coi-serviceworker.js isolates it after one reload: threaded
nix build -L .#checks.x86_64-linux.browser-afterglow   # web/check-browser.cjs in headless Chromium
```

`packages.pages` is the published site: this page at its root and [the archipelago demo](../demo/README.md) under `archipelago/`.

## Outputs

All generated files are under `build-afterglow/`.

| File | Contents |
|---|---|
| `reel.mp4` | Guided promo with C overlays and 192 kb/s stereo AAC |
| `soundtrack.wav`, `spectrogram.png` | 48 kHz stereo PCM master and full-reel frequency plot |
| `cues.json`, `audio.sha256`, `loudness.log`, `aac-loudness.log` | C control data, repeat hashes and EBU R128 measurements |
| `sweep-floor.png` | Three full-size Guided frames along the tiled aisle |
| `reel-plain.mp4` | Silent 1× console reel enlarged with nearest sampling |
| `reel-3x.mp4` | Silent 3× enhanced reel |
| `banner.png` | Clean 1× and 3× diagonal split at frame 1396 |
| `segments.png` | One labelled frame per segment |
| `reel-sheet.png` | 148 Guided samples at 15-frame intervals in reading order |
| `boundaries.png` | Six frames about each segment boundary and the end of static |
| `native/`, `enhanced/`, `guided/` | Lossless RGB source frames |
| `web/index.html` | Standalone player |
| `player-desktop.png`, `player-phone.png` | Guided at 1440 × 960 and 390 × 844 |
| `camera.txt`, `timing-*.log`, `chromium-*.json` | Motion samples, native timing logs and browser loop measurements |
| `expected.txt`, `wasm/hashes.txt` | Full native reference and sampled WebAssembly results |

## C entry point

Include `afterglow.h`. An optional `afterglow_prepare()` call allocates the cropped lens context and small divider labels before playback. `render(frame, flags, scale)` accepts frames 0–2219 and scales 1–8. The returned RGBA8 storage is valid until the next render or shutdown. One player owns all contexts. Call `afterglow_shutdown()` to release them.

| Flag | Value | Effect |
|---|---:|---|
| DITHER | 1 | 4 × 4 console dither |
| FOG | 2 | Depth cueing and ridge palette fade |
| PERSPECTIVE | 4 | Perspective-correct UVs |
| SUBDIVIDE | 8 | Subdivide edges over 48 native pixels |
| PRECISE | 16 | Subpixel vertices above 1× |
| CACHE_OFF | 32 | Bypass the CLUT cache |
| DEBUG_IDS | 64 | Enable last-writer IDs |
| GUIDED | 128 | Select the tour preset and its internal scale schedule |
| WIDE | 256 | Adjust the shop projection for the player's 16:9 crop |

Use flags 3 at 1×, 23 at 3×, or 131 at 1× for Guided. Manual output is 320 × scale by 240 × scale. Guided always returns 960 × 720. `afterglow_hash(pixels, output_scale)` therefore takes 3 for Guided. Every inspection frame draws a fresh 52 × 52 view at 6× with a mask-bit stencil. A 2× magnifier on the 3× output needs six samples per original pixel. Guided uses a 1× surround. Manual modes keep their chosen resolution and switches during inspection.
