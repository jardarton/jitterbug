/*
 * raylib-settings: the settings and the context (settings.h). C99, the
 * public API only.
 */
#include "settings.h"

#include <stdio.h>
#include <string.h>

/* The contexts' messages: on stderr when the program asks, and while a
   context is made, joined into create_log, which is what fallback and
   message quote. The validation layer's warnings (JB_VULKAN_VALIDATION,
   for developing jitterbug, as the tests run) are not reasons and are
   left out of it. */
static void rs_log(void *user, const char *message)
{
    rs_app *a = user;
    size_t n = strlen(a->create_log);

    if (a->log_stderr)
        fprintf(stderr, "raylib-settings: %s\n", message);
    if (!a->capturing || strstr(message, "validation warning") != NULL)
        return;
    if (n + 4 < sizeof a->create_log)
        snprintf(a->create_log + n, sizeof a->create_log - n, "%s%s", n ? " / " : "", message);
}

static const char *create_log(const rs_app *a)
{
    return a->create_log[0] ? a->create_log : "no detail";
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

    a->device_total = n;
    a->device_count = n < RS_MAX_DEVICES ? n : RS_MAX_DEVICES;
}

int rs_device_state(const rs_app *a, const rs_settings *want, const jb_vulkan_device **device)
{
    int i;

    if (device != NULL)
        *device = NULL;
    if (want->backend != RS_VULKAN)
        return RS_DEVICE_NONE;
    if (want->device[0] == 0)
        return RS_DEVICE_AUTO;
    for (i = 0; i < a->device_count; ++i)
        if (strcmp(a->devices[i].id, want->device) == 0) {
            if (device != NULL)
                *device = &a->devices[i];
            return a->devices[i].usable ? RS_DEVICE_USABLE : RS_DEVICE_UNUSABLE;
        }
    return RS_DEVICE_MISSING;
}

int rs_max_scale(const rs_app *a, const rs_settings *want)
{
    const jb_vulkan_device *d;
    int i;

    if (want->backend != RS_VULKAN)
        return RS_MAX_SCALE;
    /* On the selection already: the context knows its own device. */
    if (a->on_vulkan && a->now.backend == RS_VULKAN && strcmp(a->now.device, want->device) == 0)
        return a->on.max_scale;
    if (rs_device_state(a, want, &d) == RS_DEVICE_AUTO)
        for (i = 0; i < a->device_count; ++i)
            if (a->devices[i].preferred)
                d = &a->devices[i]; /* likely, not certain (JB_VULKAN_DEVICE) */
    return d != NULL && d->usable ? d->max_scale : RS_MAX_SCALE;
}

static void clamp(const rs_app *a, rs_settings *s)
{
    int cap = rs_max_scale(a, s);

    s->threads = s->threads < 0 ? 0 : s->threads > RS_MAX_THREADS ? RS_MAX_THREADS : s->threads;
    s->sw.scale = s->sw.scale < 1 ? 1 : s->sw.scale > cap ? cap : s->sw.scale;
}

/*
 * Reads back the frame sc drew: *pixels (jb_frame's), *w x *h, and with
 * depth its depths (jb_frame_depth's, the same size; depth NULL: not
 * read), then takes the context's sticky error (jb_check), so that a
 * readback that failed, or a device lost while reading (whose buffers are
 * still there, black and +INFINITY), is not taken for a frame. JB_OK; or
 * the failure, why it in why, and nothing in *pixels and *depth.
 */
static jb_result read_back(fl_scene *sc, int with_depth, const uint8_t **pixels,
                           const float **depth, int *w, int *h, char *why, size_t n)
{
    const char *detail = "";
    jb_result r = JB_OK;
    int dw, dh;

    if (depth != NULL)
        *depth = NULL;
    if ((*pixels = fl_scene_frame(sc, w, h)) == NULL) {
        r = JB_ERROR_OUT_OF_MEMORY;
        snprintf(why, n, "not read back");
    } else if (with_depth && depth != NULL &&
               ((*depth = jb_frame_depth(sc->jb, &dw, &dh)) == NULL || dw != *w || dh != *h)) {
        if (*depth == NULL) {
            r = JB_ERROR_OUT_OF_MEMORY;
            snprintf(why, n, "no depths");
        } else {
            r = JB_ERROR_UNSUPPORTED;
            snprintf(why, n, "depths %d x %d for a frame %d x %d", dw, dh, *w, *h);
        }
    }
    /* Whatever failed is latched; and a device lost reading back is
       latched too (from then on), the reads themselves being "done". */
    {
        jb_result c = jb_check(sc->jb, &detail);

        if (c != JB_OK) {
            r = c;
            snprintf(why, n, "%s", detail[0] ? detail : jb_result_string(c));
        }
    }
    if (r != JB_OK) {
        *pixels = NULL, *w = *h = 0;
        if (depth != NULL)
            *depth = NULL;
    }
    return r;
}

/*
 * In flight (rs_app.inflight): the frame sc drew (scene frame tick)
 * submitted, with its depths where with_depth, and the oldest in flight
 * taken: as read_back, its pixels, its depths where it has them, its
 * projection into a->proj and its scene frame into a->shown_frame. A
 * frame the device had failed on is JB_ERROR_DEVICE_LOST.
 */
static jb_result take_in_flight(rs_app *a, fl_scene *sc, unsigned tick, int with_depth,
                                const uint8_t **pixels, const float **depth, int *w, int *h,
                                char *why, size_t n)
{
    const char *detail = "";
    jb_frame_result f;
    jb_result r = jb_frame_submit(sc->jb, with_depth ? JB_SUBMIT_DEPTH : 0), c;
    unsigned before = a->flying_frame;

    if (depth != NULL)
        *depth = NULL;
    *pixels = NULL;
    if (r == JB_OK) {
        a->flying_frame = tick; /* the one now in flight */
        r = jb_frame_get(sc->jb, &f);
    }
    if (r == JB_OK)
        a->shown_frame = before;
    if (r == JB_OK && f.device_lost) {
        r = JB_ERROR_DEVICE_LOST;
        snprintf(why, n, "the device failed");
    } else if (r == JB_OK) {
        *pixels = f.rgba, *w = f.width, *h = f.height;
        if (depth != NULL)
            *depth = f.depth;
        a->proj_ok = f.projection != NULL;
        if (a->proj_ok)
            a->proj = *f.projection;
        else
            memset(&a->proj, 0, sizeof a->proj);
    }
    if ((c = jb_check(sc->jb, &detail)) != JB_OK) {
        r = c;
        snprintf(why, n, "%s", detail[0] ? detail : jb_result_string(c));
    } else if (r != JB_OK && why[0] == 0) {
        snprintf(why, n, "%s", jb_error_string(sc->jb));
    }
    if (r != JB_OK) {
        *pixels = NULL, *w = *h = 0;
        if (depth != NULL)
            *depth = NULL;
    }
    return r;
}

/* The projection of the frame just drawn and read back (not in flight). */
static void take_projection(rs_app *a)
{
    a->proj_ok = jb_frame_projection(a->scene->jb, &a->proj) == JB_OK;
    if (!a->proj_ok)
        memset(&a->proj, 0, sizeof a->proj);
}

/*
 * A new context with want, in the slot the scene is not in. It is made at
 * 1x, so the scale cannot decide which backend it gets, then given want's
 * switches, the scale capped by the device it is on, then it draws and
 * reads back the current frame, and its depths with depth export
 * (read_back). Only then does it replace the old one;
 * on any failure it is freed and the old one goes on as it was, a->message
 * saying why. software_why: make a software context whatever want's
 * backend, and that is the fallback's reason (a lost device).
 */
static jb_result recreate(rs_app *a, const rs_settings *want, const char *software_why)
{
    fl_scene *next = a->scene == &a->scenes[0] ? &a->scenes[1] : &a->scenes[0];
    rs_settings s = *want;
    fl_switches first;
    jb_vulkan_device dev;
    jb_config c;
    jb_result r;
    int vulkan = s.backend == RS_VULKAN && software_why == NULL, on_vulkan, cap, w, h;
    char note[160] = "", why[256] = "";
    const uint8_t *px;
    const float *z;

    clamp(a, &s);
    memset(&c, 0, sizeof c);
    c.threads = s.threads;
    if (vulkan) {
        c.backend = jb_vulkan;
        c.backend_fallback = 1;
        c.backend_device = s.device[0] ? s.device : NULL;
    }
    first = s.sw;
    first.scale = 1;
    a->create_log[0] = 0;
    a->capturing = 1;
    if ((r = fl_scene_init_config(next, &first, &c)) != JB_OK) {
        a->capturing = 0;
        snprintf(a->message, sizeof a->message, "cannot make the context (%s): %.400s",
                 jb_result_string(r), create_log(a));
        return r;
    }
    memset(&dev, 0, sizeof dev);
    on_vulkan = jb_backend(next->jb) == JB_BACKEND_VULKAN &&
                jb_vulkan_context_device(next->jb, &dev) == JB_OK;
    cap = on_vulkan ? dev.max_scale : RS_MAX_SCALE;
    if (s.sw.scale > cap) {
        snprintf(note, sizeof note, "%dx is this device's largest scale", cap);
        s.sw.scale = cap;
    }
    if ((r = fl_scene_set_switches(next, &s.sw)) != JB_OK) {
        snprintf(note, sizeof note, "%dx refused (%s), drawing at 1x", s.sw.scale,
                 jb_error_string(next->jb));
        s.sw.scale = 1;
        r = fl_scene_set_switches(next, &s.sw);
    }
    if (r == JB_OK)
        r = jb_set_subdivision(next->jb, s.subdivide ? RS_SUBDIVISION : 0);
    if (r == JB_OK && s.depth)
        r = jb_set_depth_export(next->jb, 1);
    if (r == JB_OK)
        r = fl_scene_draw(next, a->frame);
    if (r != JB_OK)
        snprintf(why, sizeof why, "%s", jb_error_string(next->jb));
    else
        r = read_back(next, s.depth, &px, &z, &w, &h, why, sizeof why);
    a->capturing = 0;
    if (r != JB_OK) {
        snprintf(a->message, sizeof a->message,
                 "the new context could not draw (%s: %s); the old one goes on",
                 jb_result_string(r), why);
        fl_scene_free(next);
        return r;
    }

    /* In flight, that frame is left in flight for the next rs_draw (the
       pipeline started again on this context). */
    if (a->inflight && (r = jb_frame_submit(next->jb, s.depth ? JB_SUBMIT_DEPTH : 0)) == JB_OK)
        a->flying_frame = a->frame;
    else if (a->inflight) {
        snprintf(a->message, sizeof a->message,
                 "the new context could not submit its frame (%s: %s); the old one goes on",
                 jb_result_string(r), jb_error_string(next->jb));
        fl_scene_free(next);
        return r;
    }

    /* Its first frame is drawn: it replaces the old one (and the frames
       the old one had in flight go with it). */
    if (a->scene != NULL)
        fl_scene_free(a->scene);
    a->scene = next;
    a->now = s;
    a->on_vulkan = on_vulkan;
    a->on = dev;
    a->stalled = 0;
    a->frame_error[0] = 0;
    if (software_why != NULL)
        snprintf(a->fallback, sizeof a->fallback, "%s", software_why);
    else if (vulkan && !on_vulkan)
        snprintf(a->fallback, sizeof a->fallback, "Vulkan not used, drawing in software: %.400s",
                 create_log(a));
    else
        a->fallback[0] = 0;
    snprintf(a->message, sizeof a->message, "%s", note);
    return JB_OK;
}

jb_result rs_start(rs_app *a, const rs_settings *want)
{
    rs_settings s = *want;
    int log_stderr = a->log_stderr, inflight = a->inflight;

    memset(a, 0, sizeof *a);
    a->log_stderr = log_stderr;
    a->inflight = inflight;
    rs_list_devices(a);
    s.sw.log = rs_log, s.sw.log_user = a;
    return recreate(a, &s, NULL);
}

jb_result rs_retry(rs_app *a)
{
    return recreate(a, &a->now, NULL);
}

/* jb_set_depth_export, a->now.depth following it; a refusal leaves it as
   it was (include/jitterbug.h), a->message saying why. */
static jb_result set_depth(rs_app *a, int on)
{
    jb_result r = jb_set_depth_export(a->scene->jb, on);

    if (r != JB_OK) {
        snprintf(a->message, sizeof a->message, "depth export %s: %s", on ? "on" : "off",
                 jb_error_string(a->scene->jb));
        return r;
    }
    a->now.depth = on;
    return JB_OK;
}

jb_result rs_apply(rs_app *a, const rs_settings *want)
{
    rs_settings s = *want;
    jb_result r;

    s.sw.log = rs_log, s.sw.log_user = a;
    if (s.backend != a->now.backend ||
        (s.backend == RS_VULKAN && strcmp(s.device, a->now.device) != 0))
        return recreate(a, &s, NULL);
    clamp(a, &s);
    if (s.threads == a->now.threads && same_switches(&s.sw, &a->now.sw) &&
        !s.subdivide == !a->now.subdivide && !s.depth == !a->now.depth)
        return JB_OK;
    a->message[0] = 0;
    /* Depth export off first and on last, so that a new scale is never
       made with a plane it is about to lose, nor without the plane it is
       about to gain. */
    if (!s.depth && a->now.depth && (r = set_depth(a, 0)) != JB_OK)
        return r;
    if (!s.subdivide != !a->now.subdivide) {
        /* Only a threshold out of range is refused, and this one is not. */
        if ((r = jb_set_subdivision(a->scene->jb, s.subdivide ? RS_SUBDIVISION : 0)) != JB_OK) {
            snprintf(a->message, sizeof a->message, "subdivision: %s",
                     jb_error_string(a->scene->jb));
            return r;
        }
        a->now.subdivide = s.subdivide;
    }
    if (s.threads != a->now.threads) {
        if ((r = jb_set_threads(a->scene->jb, s.threads)) != JB_OK) {
            snprintf(a->message, sizeof a->message, "threads: %s",
                     jb_error_string(a->scene->jb));
            return r;
        }
        a->now.threads = s.threads;
    }
    if (!same_switches(&s.sw, &a->now.sw)) {
        /* fl_scene_set_switches stops at the first refusal (the scale, the
           widescreen display, the geometry path, in that order; the rest
           cannot fail), so those before it may have changed: all of them
           are set back to what the context had, which it took before. */
        if ((r = fl_scene_set_switches(a->scene, &s.sw)) != JB_OK) {
            char why[256];

            snprintf(why, sizeof why, "%s", jb_error_string(a->scene->jb));
            snprintf(a->message, sizeof a->message, "%s", why);
            if (fl_scene_set_switches(a->scene, &a->now.sw) != JB_OK)
                snprintf(a->message, sizeof a->message, "%s; the old switches too: %s", why,
                         jb_error_string(a->scene->jb));
            return r;
        }
        a->now.sw = s.sw;
    }
    if (s.depth && !a->now.depth && (r = set_depth(a, 1)) != JB_OK)
        return r;
    return JB_OK;
}

jb_result rs_draw(rs_app *a, unsigned frame, const uint8_t **pixels, const float **depth, int *w,
                  int *h)
{
    jb_result r;
    char why[256] = "";

    *pixels = NULL, *w = *h = 0;
    if (depth != NULL)
        *depth = NULL;
    if (a->stalled)
        return JB_ERROR_DEVICE_LOST;
    r = fl_scene_draw(a->scene, frame);
    a->frame = frame;
    if (r != JB_OK)
        snprintf(why, sizeof why, "%s", jb_error_string(a->scene->jb));
    else if (a->inflight)
        r = take_in_flight(a, a->scene, frame, a->now.depth, pixels, depth, w, h, why,
                           sizeof why);
    else if ((r = read_back(a->scene, a->now.depth, pixels, depth, w, h, why, sizeof why)) ==
             JB_OK) {
        /* The frame, and its depths read right after it (jb_frame_depth
           reads the plane when it is called), its projection and frame. */
        take_projection(a);
        a->shown_frame = frame;
    }
    if (r == JB_ERROR_DEVICE_LOST && a->on_vulkan) {
        char lost[512];

        snprintf(lost, sizeof lost,
                 "%.256s failed while drawing (device lost): drawing in software; "
                 "Retry tries it again", a->on.name);
        if (recreate(a, &a->now, lost) != JB_OK) {
            snprintf(a->frame_error, sizeof a->frame_error,
                     "device lost, and no software context instead: %.200s", a->message);
            a->stalled = 1;
            return r;
        }
        /* recreate drew this frame on the new context and read it back
           (in flight, left it in flight: taken now) */
        if (a->inflight)
            r = take_in_flight(a, a->scene, frame, a->now.depth, pixels, depth, w, h, why,
                               sizeof why);
        else if ((r = read_back(a->scene, a->now.depth, pixels, depth, w, h, why, sizeof why)) ==
                 JB_OK)
            take_projection(a), a->shown_frame = frame;
    }
    if (r != JB_OK) {
        snprintf(a->frame_error, sizeof a->frame_error, "frame %u: %s", frame, why);
        return r;
    }
    a->frame_error[0] = 0;
    return JB_OK;
}

void rs_stop(rs_app *a)
{
    if (a->scene != NULL)
        fl_scene_free(a->scene);
    a->scene = NULL;
}
