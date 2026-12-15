/*
 * raylib-settings: the settings a menu changes, and how they reach the
 * context, without any platform code (main.c draws the menu, selftest.c
 * tests this layer without a window).
 *
 * What a jb_set_* call changes on a running context is changed with it:
 * the scale, the threads, the drawing switches (fl_scene_set_switches),
 * subdivision (jb_set_subdivision) and depth export (jb_set_depth_export,
 * for raylib's geometry composited with the frame: composite.h).
 * The backend and the Vulkan device are fixed when a context is made, so
 * changing either makes a new context, with the same switches; the scene
 * follows from its frame number alone (first-light's scene.h), so the
 * picture carries on where it was. A new context replaces the old one
 * only once it has drawn and read back a frame; until then, and when it
 * cannot, the old one goes on drawing.
 *
 * The device asked for is never swapped for another. A Vulkan context is
 * made with jb_config.backend_fallback, so where the device cannot be
 * used (no Vulkan, a device that is gone or lacks what is needed) the
 * software backend draws instead, the selection stays as it was, and
 * rs_app.fallback says why; so it does when a device fails while drawing
 * (JB_ERROR_DEVICE_LOST). rs_retry makes the same selection again.
 */
#ifndef RAYLIB_SETTINGS_H
#define RAYLIB_SETTINGS_H

#include <jitterbug_vk.h>

#include "scene.h"

enum { RS_SOFTWARE = 0, RS_VULKAN = 1 };
enum { RS_MAX_DEVICES = 16, RS_MAX_THREADS = 16, RS_MAX_SCALE = 8 };
/* The threshold the subdivision switch sets (jb_set_subdivision): faces
   with an edge longer than this many 1x pixels on the screen are cut. */
enum { RS_SUBDIVISION = 32 };

/* What the menu holds. */
typedef struct rs_settings {
    int backend;     /* RS_SOFTWARE or RS_VULKAN */
    char device[33]; /* a jb_vulkan_device.id, or "" for Vulkan's own choice */
    int threads;     /* jb_config.threads asked for: 0 for one per CPU */
    fl_switches sw;  /* the scale and the drawing switches (log: the layer's) */
    int subdivide;   /* jb_set_subdivision at RS_SUBDIVISION (not 0), or off */
    int depth;       /* jb_set_depth_export: on (not 0) or off */
} rs_settings;

/* The settings of a fresh console-like context: software, every switch as
   the console has it, no depth export, a thread per CPU. */
void rs_settings_console(rs_settings *s);

/* Where a selection stands in the device list (rs_device_state). */
enum {
    RS_DEVICE_NONE,     /* software: no device */
    RS_DEVICE_AUTO,     /* Vulkan's own choice (jb_config.backend_device NULL) */
    RS_DEVICE_USABLE,   /* a device listed, usable */
    RS_DEVICE_UNUSABLE, /* a device listed, without what the backend needs */
    RS_DEVICE_MISSING   /* an id the list does not have (gone, or not listed) */
};

typedef struct rs_app {
    /* Two scenes, so a new context is made, and draws, before the old one
       goes. They stay at these addresses for the context's life: a scene's
       meshes point at its own textures and vertices (fl_scene), so a
       scene is never copied or moved, and rs_app is not either. */
    fl_scene scenes[2];
    fl_scene *scene; /* the one drawing, one of scenes[] */
    /* The settings: backend and device as selected, the threads and
       switches as the context has them. */
    rs_settings now;
    int on_vulkan;       /* the context is on Vulkan */
    jb_vulkan_device on; /* its device (jb_vulkan_context_device), when on_vulkan */
    unsigned frame;      /* the scene frame last drawn (a new context draws it) */
    /* The devices, from rs_list_devices: device_count of them in devices[],
       of device_total there are, and jb_vulkan_devices' result
       (JB_ERROR_UNSUPPORTED: no Vulkan here). */
    jb_vulkan_device devices[RS_MAX_DEVICES];
    int device_count, device_total;
    jb_result devices_result;
    /* For the user, each "" when there is nothing to say:
         fallback  why the context is on software while Vulkan is selected
                   (for as long as it is);
         message   why the last change did not take, or not all of it;
         frame_error  why the last frame could not be drawn or read. */
    char fallback[512];
    char message[512];
    char frame_error[256];
    /* The context's messages while a context is made (jb_config.log),
       joined, for fallback and message; capturing while that is so. */
    char create_log[512];
    int capturing;
    /* A lost device whose software stand-in could not be made: nothing is
       drawn until rs_apply or rs_retry makes a context (no retry by
       itself, frame after frame). */
    int stalled;
    int log_stderr; /* every message to stderr as well (not 0) */
    /* Frames in flight (not 0; set before rs_start, and kept): rs_draw
       submits the frame it draws (jb_frame_submit, with its depths when
       depth export is on) and returns the one submitted before it
       (jb_frame_get), so that the device draws and reads back a frame
       while the next is built; a new context leaves the frame it drew in
       flight, which the next rs_draw returns. */
    int inflight;
    /* The projection of the frame rs_draw returned last
       (jb_frame_projection's as that frame was drawn: in flight, its
       jb_frame_result's), what the composite projects raylib's shapes
       with; proj_ok 0 where there is none (all of proj 0 then). */
    jb_projection proj;
    int proj_ok;
    /* The scene frame (tick) of the frame rs_draw returned last, which the
       composite animates its shapes for: with inflight, the one drawn by
       the call before (or by a new context), flying the one in flight. */
    unsigned shown_frame, flying_frame;
} rs_app;

/* Makes the first context, with want, and draws frame 0 on it. JB_OK, or
   why not (a->message; nothing to free then). */
jb_result rs_start(rs_app *a, const rs_settings *want);

/* Lists the Vulkan devices again (jb_vulkan_devices: as long as the
   drivers take to start, so when the menu opens or asks, not every
   frame). The selection is left as it is. */
void rs_list_devices(rs_app *a);

/* Where want's selection stands, RS_DEVICE_*, and in *device (when not
   NULL) its entry in the list, or NULL. */
int rs_device_state(const rs_app *a, const rs_settings *want, const jb_vulkan_device **device);

/* The largest scale want can have: on Vulkan the device's max_scale (the
   context's own device once it is on it, else the listed one, else 8:
   what jb_create then gives is capped again); on software 8. */
int rs_max_scale(const rs_app *a, const rs_settings *want);

/* Changes the context to want: the scale and threads clamped to their
   ranges (rs_max_scale), then the jb_set_* calls where they do it, or a
   new context where the backend or the device changes. a->now then says
   what the context has: want, or the settings it kept where a change was
   refused (a->message says why, and so does the result). */
jb_result rs_apply(rs_app *a, const rs_settings *want);

/* Makes the selection again (a->now), as a new context: after a fallback,
   a lost device, or a device listed again. */
jb_result rs_retry(rs_app *a);

/* Draws scene frame `frame` and reads it back: *pixels (jb_frame's, valid
   until the next call here or rs_apply, rs_retry or rs_stop), *w x *h,
   and with depth export on *depth, its depths (jb_frame_depth's, as
   long), the same size; NULL with it off; a->proj its projection and
   a->shown_frame its scene frame. With a->inflight, the frame submitted
   before (above), with its depths where depth export was on when it was
   drawn, and its own scene frame. JB_OK; or, with *pixels and
   *depth NULL and a->frame_error saying why, a frame that failed, which
   the caller does not show. A device that fails here
   (JB_ERROR_DEVICE_LOST) is replaced by a software context with the same
   settings, a->fallback saying so, which draws the frame instead. depth
   may be NULL (the depths are not read). */
jb_result rs_draw(rs_app *a, unsigned frame, const uint8_t **pixels, const float **depth, int *w,
                  int *h);

void rs_stop(rs_app *a);

#endif
