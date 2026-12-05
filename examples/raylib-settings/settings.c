/*
 * raylib-settings: the settings and the context (settings.h). C99, the
 * public API only.
 */
#include "settings.h"

#include <stdio.h>
#include <string.h>

/* The context's messages: the last two kept, and on stderr when the
   program asks. */
static void rs_log(void *user, const char *message)
{
    rs_app *a = user;

    if (a->log_stderr)
        fprintf(stderr, "raylib-settings: %s\n", message);
    memcpy(a->log[0], a->log[1], sizeof a->log[0]);
    snprintf(a->log[1], sizeof a->log[1], "%s", message);
}

/* The reason a context was refused or given the fallback, as the log
   gave it: the message before the last (the last says what was done). */
static const char *reason(const rs_app *a)
{
    return a->log[0][0] ? a->log[0] : a->log[1][0] ? a->log[1] : "no detail";
}

static int same_switches(const fl_switches *a, const fl_switches *b)
{
    return a->scale == b->scale && a->precise == b->precise &&
           a->perspective == b->perspective && a->dither == b->dither &&
           a->widescreen == b->widescreen && a->geometry == b->geometry &&
           a->clut_cache == b->clut_cache;
}

void rs_settings_console(rs_settings *s)
{
    const fl_switches console = FL_SWITCHES_CONSOLE;

    memset(s, 0, sizeof *s);
    s->backend = RS_SOFTWARE;
    s->sw = console;
}

void rs_list_devices(rs_app *a)
{
    int n = jb_vulkan_devices(a->devices, RS_MAX_DEVICES, &a->devices_result);

    a->device_count = n < RS_MAX_DEVICES ? n : RS_MAX_DEVICES;
}

const jb_vulkan_device *rs_want_device(const rs_app *a, const rs_settings *want)
{
    int i;

    if (want->backend != RS_VULKAN)
        return NULL;
    for (i = 0; i < a->device_count; ++i)
        if (want->device[0] ? strcmp(a->devices[i].id, want->device) == 0
                            : a->devices[i].preferred)
            return &a->devices[i];
    return NULL;
}

int rs_max_scale(const rs_app *a, const rs_settings *want)
{
    const jb_vulkan_device *d;

    if (want->backend != RS_VULKAN)
        return 8;
    /* Already on the device want names: the context knows its own. */
    if (a->on_vulkan && a->now.backend == RS_VULKAN && strcmp(a->now.device, want->device) == 0)
        return a->on.max_scale;
    d = rs_want_device(a, want);
    return d != NULL && d->usable ? d->max_scale : 8; /* otherwise the fallback's */
}

/* A new context with want, in the slot the scene is not in; the old one
   goes once the new one is made. */
static jb_result recreate(rs_app *a, const rs_settings *want)
{
    fl_scene *next = a->scene == &a->scenes[0] ? &a->scenes[1] : &a->scenes[0];
    rs_settings s = *want;
    jb_config c;
    jb_result r;
    int cap = rs_max_scale(a, want);

    if (a->scene == NULL)
        next = &a->scenes[0];
    if (s.sw.scale > cap)
        s.sw.scale = cap;
    memset(&c, 0, sizeof c);
    c.threads = s.threads;
    if (s.backend == RS_VULKAN) {
        c.backend = jb_vulkan;
        c.backend_fallback = 1;
        c.backend_device = s.device[0] ? s.device : NULL;
    }
    a->log[0][0] = a->log[1][0] = 0;
    if ((r = fl_scene_init_config(next, &s.sw, &c)) != JB_OK) {
        snprintf(a->message, sizeof a->message, "cannot make the context (%s): %s",
                 jb_result_string(r), a->log[1][0] ? a->log[1] : "no detail");
        return r;
    }
    if (a->scene != NULL)
        fl_scene_free(a->scene);
    a->scene = next;
    a->now = s;
    a->on_vulkan = jb_backend(next->jb) == JB_BACKEND_VULKAN;
    if (!a->on_vulkan || jb_vulkan_context_device(next->jb, &a->on) != JB_OK)
        memset(&a->on, 0, sizeof a->on), a->on_vulkan = 0;
    if (s.backend == RS_VULKAN && !a->on_vulkan)
        snprintf(a->message, sizeof a->message, "Vulkan unavailable, drawing in software: %s",
                 reason(a));
    else if (s.sw.scale != want->sw.scale)
        snprintf(a->message, sizeof a->message, "scale %dx is this device's largest", cap);
    return JB_OK;
}

jb_result rs_start(rs_app *a, const rs_settings *want)
{
    rs_settings s = *want;
    int log_stderr = a->log_stderr;

    memset(a, 0, sizeof *a);
    a->log_stderr = log_stderr;
    rs_list_devices(a);
    s.sw.log = rs_log, s.sw.log_user = a;
    return recreate(a, &s);
}

jb_result rs_apply(rs_app *a, const rs_settings *want)
{
    rs_settings s = *want;
    jb_result r;

    s.sw.log = rs_log, s.sw.log_user = a;
    if (s.backend != a->now.backend ||
        (s.backend == RS_VULKAN && strcmp(s.device, a->now.device) != 0)) {
        a->message[0] = 0;
        return recreate(a, &s);
    }
    if (s.threads == a->now.threads && same_switches(&s.sw, &a->now.sw))
        return JB_OK;
    a->message[0] = 0;
    if (s.threads != a->now.threads) {
        if ((r = jb_set_threads(a->scene->jb, s.threads)) != JB_OK) {
            snprintf(a->message, sizeof a->message, "threads: %s",
                     jb_error_string(a->scene->jb));
            return r;
        }
        a->now.threads = s.threads;
    }
    if (!same_switches(&s.sw, &a->now.sw)) {
        /* All or nothing: on a refusal (a scale the device cannot hold)
           the switches go back to what the context had. */
        if ((r = fl_scene_set_switches(a->scene, &s.sw)) != JB_OK) {
            snprintf(a->message, sizeof a->message, "%s", jb_error_string(a->scene->jb));
            fl_scene_set_switches(a->scene, &a->now.sw);
            return r;
        }
        a->now.sw = s.sw;
    }
    return JB_OK;
}

void rs_stop(rs_app *a)
{
    if (a->scene != NULL)
        fl_scene_free(a->scene);
    a->scene = NULL;
}
