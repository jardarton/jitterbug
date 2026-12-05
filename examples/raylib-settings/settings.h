/*
 * raylib-settings: the settings a menu changes, and how they reach the
 * context, without any platform code (main.c draws the menu, selftest.c
 * goes through it without a window).
 *
 * What a jb_set_* call changes on a running context is changed with it:
 * the scale, the threads and the drawing switches (fl_scene_set_switches).
 * The backend and the Vulkan device are fixed when a context is made, so
 * changing either makes a new context, with the same switches; the scene
 * follows from its frame number alone (first-light's scene.h), so the
 * picture carries on where it was. A Vulkan context is made with
 * jb_config.backend_fallback: where it cannot be made, the software
 * backend draws instead, and rs_app.message says why.
 */
#ifndef RAYLIB_SETTINGS_H
#define RAYLIB_SETTINGS_H

#include <jitterbug_vk.h>

#include "scene.h"

enum { RS_SOFTWARE = 0, RS_VULKAN = 1 };
enum { RS_MAX_DEVICES = 8, RS_MAX_THREADS = 16 };

/* What the menu holds. */
typedef struct rs_settings {
    int backend;     /* RS_SOFTWARE or RS_VULKAN */
    char device[33]; /* a jb_vulkan_device.id, or "" for Vulkan's own choice */
    int threads;     /* jb_config.threads: 0 for one per CPU */
    fl_switches sw;  /* the scale and the drawing switches (log: rs_start's) */
} rs_settings;

/* The settings of a fresh console-like context: software, every switch as
   the console has it, a thread per CPU. */
void rs_settings_console(rs_settings *s);

typedef struct rs_app {
    fl_scene scenes[2]; /* two, so a new context is made before the old goes */
    fl_scene *scene;    /* the one drawing, one of scenes[] */
    rs_settings now;    /* the settings the context has (backend: as asked) */
    int on_vulkan;      /* the context is on Vulkan (not given the fallback) */
    jb_vulkan_device on;    /* its device, when on_vulkan */
    /* The devices, from rs_list_devices: device_count of them in devices[]
       (more there may be beyond RS_MAX_DEVICES), and jb_vulkan_devices'
       result (JB_ERROR_UNSUPPORTED: no Vulkan here). */
    jb_vulkan_device devices[RS_MAX_DEVICES];
    int device_count;
    jb_result devices_result;
    /* For the user: the last change's outcome where it is not the one
       asked for (a fallback, a refusal), "" otherwise; and the context's
       last two messages since one was last made (jb_config.log): with a
       fallback, the reason and then the fallback itself. */
    char message[512];
    char log[2][256];
    int log_stderr; /* the messages go to stderr as well (not 0) */
} rs_app;

/* Makes the first context, with want. JB_OK, or why not (nothing to free
   then). */
jb_result rs_start(rs_app *a, const rs_settings *want);

/* Lists the Vulkan devices again (jb_vulkan_devices: as long as the
   drivers take to start, so when the menu opens, not every frame). */
void rs_list_devices(rs_app *a);

/* The device want would be on, from the list: its id, or for "" the
   preferred one. NULL for software, or one the list does not have. */
const jb_vulkan_device *rs_want_device(const rs_app *a, const rs_settings *want);

/* The largest scale want can have: the device's max_scale on Vulkan (the
   context's own device once it is on it), else 8. */
int rs_max_scale(const rs_app *a, const rs_settings *want);

/* Changes the context to want: the jb_set_* calls where they do it, a new
   context where the backend or the device changes (the scale first capped
   by rs_max_scale). a->now then says what the context has: want, or the
   settings it kept where a change was refused (a->message says why, and
   so does the result). */
jb_result rs_apply(rs_app *a, const rs_settings *want);

void rs_stop(rs_app *a);

#endif
