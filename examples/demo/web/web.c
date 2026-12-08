/*
 * The demo in a browser: the scene behind a few functions that the page
 * (index.html) calls through the module emscripten builds (demo.js and
 * demo.wasm, or with JB_WASM_THREADS demo-threads.js and .wasm). No SDL,
 * no files. One thread unless the page asks for more (dm_web_set_threads),
 * which only the threaded module can start. The keyboard is the scene's
 * own (dm_key), so the page's keys and buttons, the window's keys and a
 * headless script all do the same thing.
 *
 *   dm_web_init(scale, precise, perspective, dither, widescreen, float,
 *               clut cache, fog)
 *                        the scene, at frame 0, not paused; 0 or a jb_result
 *   dm_web_key(key)      presses a key (a character code, as dm_key takes
 *                        it): 1, 0 for a key that is not one, or minus the
 *                        jb_result of switches the scene refused (the old
 *                        ones kept)
 *   dm_web_advance(step) the frame counter on by step unless paused
 *   dm_web_draw()        draws the current frame and returns where its RGBA
 *                        bytes are in the module's memory (0 on error)
 *   dm_web_width(), dm_web_height()   that frame's size in pixels
 *   dm_web_state()       the switches as bits: scale in bits 0-3, then
 *                        precise 4, perspective 5, dither 6, widescreen 7,
 *                        float 8, CLUT cache 9, fog 10, panel 11, paused 12
 *   dm_web_frame()       the current frame number
 *   dm_web_set_threads(n)  draws on n threads (1 to 64; the pixels are the
 *                        same at every count), now and after dm_web_init:
 *                        the threads running, which are fewer than n when
 *                        no more would start (a single-threaded module,
 *                        or the threaded one's pool of Workers used up),
 *                        or minus a jb_result
 */
#include <stdio.h>

#include <emscripten.h>

#include "scene.h"

/* What the module exports (EMSCRIPTEN_KEEPALIVE keeps them). */
int dm_web_init(int scale, int precise, int perspective, int dither, int wide, int flt, int cache,
                int fog);
int dm_web_key(int key);
void dm_web_advance(unsigned step);
const uint8_t *dm_web_draw(void);
int dm_web_width(void);
int dm_web_height(void);
int dm_web_state(void);
unsigned dm_web_frame(void);
int dm_web_set_threads(int threads);

/* The page has one scene. */
static dm_scene scene;
static dm_switches sw;
static int ready, paused, frame_w, frame_h;
static unsigned frame;
/* The threads asked for, and those that started (from the context's log:
   jb_set_threads draws on fewer, and says so, when no more would start). */
static int threads_wanted = 1, threads_running = 1;

static void web_log(void *user, const char *message)
{
    int started, asked;

    (void)user;
    if (sscanf(message, "jitterbug: started only %d of %d", &started, &asked) == 2)
        threads_running = started;
}

EMSCRIPTEN_KEEPALIVE int dm_web_init(int scale, int precise, int perspective, int dither, int wide,
                                     int flt, int cache, int fog)
{
    dm_switches console = DM_SWITCHES_CONSOLE;
    jb_result r;

    if (ready)
        dm_scene_free(&scene);
    sw = console;
    sw.scale = scale, sw.precise = precise, sw.perspective = perspective, sw.dither = dither;
    sw.widescreen = wide, sw.geometry = flt ? JB_GEOMETRY_FLOAT : JB_GEOMETRY_GTE;
    sw.clut_cache = cache, sw.fog = fog;
    sw.log = web_log;
    paused = 0, frame = 0;
    threads_running = threads_wanted;
    r = dm_scene_init(&scene, &sw, threads_wanted);
    ready = r == JB_OK;
    return (int)r;
}

EMSCRIPTEN_KEEPALIVE int dm_web_key(int key)
{
    dm_switches want = sw;
    jb_result r;

    if (!ready || !dm_key(key, &want, &paused, &frame))
        return 0;
    if ((r = dm_scene_set_switches(&scene, &want)) != JB_OK)
        return -(int)r;
    sw = want;
    return 1;
}

EMSCRIPTEN_KEEPALIVE void dm_web_advance(unsigned step)
{
    if (!paused)
        frame += step;
}

EMSCRIPTEN_KEEPALIVE const uint8_t *dm_web_draw(void)
{
    if (!ready || dm_scene_draw(&scene, frame, paused) != JB_OK)
        return 0;
    return dm_scene_frame(&scene, &frame_w, &frame_h);
}

EMSCRIPTEN_KEEPALIVE int dm_web_width(void)
{
    return frame_w;
}

EMSCRIPTEN_KEEPALIVE int dm_web_height(void)
{
    return frame_h;
}

EMSCRIPTEN_KEEPALIVE int dm_web_state(void)
{
    return sw.scale | sw.precise << 4 | sw.perspective << 5 | sw.dither << 6 | sw.widescreen << 7 |
           (sw.geometry == JB_GEOMETRY_FLOAT) << 8 | sw.clut_cache << 9 | sw.fog << 10 |
           sw.panel << 11 | paused << 12 | sw.subdivide << 13;
}

EMSCRIPTEN_KEEPALIVE unsigned dm_web_frame(void)
{
    return frame;
}

EMSCRIPTEN_KEEPALIVE int dm_web_set_threads(int threads)
{
    int before = threads_running;
    jb_result r;

    if (threads < 1 || threads > 64)
        return -(int)JB_ERROR_INVALID_ARGUMENT;
    if (!ready) {
        threads_wanted = threads;
        return threads;
    }
    if (threads == threads_wanted)
        return threads_running;
    threads_running = threads;
    if ((r = jb_set_threads(scene.jb, threads)) != JB_OK) {
        threads_running = before; /* the old threads kept */
        return -(int)r;
    }
    threads_wanted = threads;
    return threads_running;
}
