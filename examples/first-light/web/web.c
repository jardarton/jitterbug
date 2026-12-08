/*
 * first-light in a browser: the scene behind six functions that the page
 * (index.html) calls through the module emscripten builds
 * (first-light.js and first-light.wasm, or with JB_WASM_THREADS
 * first-light-threads.js and .wasm). No SDL, no files. One thread unless
 * the page asks for more (fl_web_set_threads), which only the threaded
 * module can start. The switches are, in order: scale, precise,
 * perspective, dither, widescreen, float (the float geometry path), CLUT
 * cache.
 *
 *   fl_web_init(switches...)          the scene; 0 or a jb_result
 *   fl_web_set_switches(switches...)
 *   fl_web_draw(frame)   draws frame number `frame` and returns where its
 *                        RGBA bytes are in the module's memory (0 on error)
 *   fl_web_width(), fl_web_height()   that frame's size in pixels
 *   fl_web_set_threads(n)  draws on n threads (1 to 64; the pixels are the
 *                        same at every count), now and after fl_web_init:
 *                        the threads running, which are fewer than n when
 *                        no more would start (a single-threaded module,
 *                        or the threaded one's pool of Workers used up),
 *                        or minus a jb_result
 */
#include <stdio.h>

#include <emscripten.h>

#include "scene.h"

/* What the module exports (EMSCRIPTEN_KEEPALIVE keeps them). */
int fl_web_init(int scale, int precise, int perspective, int dither, int wide, int flt,
                int cache);
int fl_web_set_switches(int scale, int precise, int perspective, int dither, int wide, int flt,
                        int cache);
const uint8_t *fl_web_draw(unsigned frame);
int fl_web_width(void);
int fl_web_height(void);
int fl_web_set_threads(int threads);

/* The page has one scene. */
static fl_scene scene;
static int ready, frame_w, frame_h;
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

static fl_switches switches(int scale, int precise, int perspective, int dither, int wide,
                            int flt, int cache)
{
    fl_switches sw;

    sw.scale = scale;
    sw.precise = precise;
    sw.perspective = perspective;
    sw.dither = dither;
    sw.widescreen = wide;
    sw.geometry = flt ? JB_GEOMETRY_FLOAT : JB_GEOMETRY_GTE;
    sw.clut_cache = cache;
    sw.log = web_log;
    sw.log_user = NULL;
    return sw;
}

EMSCRIPTEN_KEEPALIVE int fl_web_init(int scale, int precise, int perspective, int dither,
                                     int wide, int flt, int cache)
{
    fl_switches sw = switches(scale, precise, perspective, dither, wide, flt, cache);
    jb_result r;

    if (ready)
        fl_scene_free(&scene);
    threads_running = threads_wanted;
    r = fl_scene_init(&scene, &sw, threads_wanted);
    ready = r == JB_OK;
    return (int)r;
}

EMSCRIPTEN_KEEPALIVE int fl_web_set_switches(int scale, int precise, int perspective, int dither,
                                             int wide, int flt, int cache)
{
    fl_switches sw = switches(scale, precise, perspective, dither, wide, flt, cache);

    return ready ? (int)fl_scene_set_switches(&scene, &sw) : (int)JB_ERROR_INVALID_ARGUMENT;
}

EMSCRIPTEN_KEEPALIVE const uint8_t *fl_web_draw(unsigned frame)
{
    if (!ready || fl_scene_draw(&scene, frame) != JB_OK)
        return 0;
    return fl_scene_frame(&scene, &frame_w, &frame_h);
}

EMSCRIPTEN_KEEPALIVE int fl_web_width(void)
{
    return frame_w;
}

EMSCRIPTEN_KEEPALIVE int fl_web_height(void)
{
    return frame_h;
}

EMSCRIPTEN_KEEPALIVE int fl_web_set_threads(int threads)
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
