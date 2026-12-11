/*
 * raylib-settings --self-test: the settings layer (settings.h) without a
 * window. Not the menu itself: it makes the changes the menu's controls
 * make, through rs_apply and rs_retry, in turn: each drawing switch and
 * subdivision (left on for the Vulkan steps after it), depth export (on
 * from there, through 4:3 and back, and off and on again on Vulkan), the
 * threads, the scale (out of range too), then Vulkan with the automatic
 * device, each device listed by its id, a device that is not there, a
 * retry, and back to software.
 *
 * After each change it checks what the context then has (rs_app.now,
 * which backend and device it is on, the fallback's reason where there
 * must be one) against what the change should give, then draws the next
 * frame and compares its size and bytes with the same frame from a
 * software context of its own given those expected switches, and with
 * depth export on its depths (jb_frame_depth: the frame's size, the same
 * bytes), without it that there are none: so a context made again
 * carries the scene on where it was, every backend and device draws the
 * same pixels and depths, and a setting the layer dropped shows. Without
 * Vulkan the Vulkan steps check the fallback instead; with
 * --require-vulkan (the tests on lavapipe, the flake's package) at least
 * one frame, and one frame's depths, must have been compared on Vulkan.
 * Exit status 0 when every check passes, 1 otherwise.
 */
#include <stdio.h>
#include <string.h>

#include "selftest.h"
#include "settings.h"

static int failures, vulkan_frames, depth_frames, vulkan_depth_frames;

static void fail(const char *step, const char *what)
{
    printf("FAIL %s: %s\n", step, what);
    ++failures;
}

static void fail_int(const char *step, const char *what, int got, int want)
{
    char text[128];

    snprintf(text, sizeof text, "%s is %d, not %d", what, got, want);
    fail(step, text);
}

/* What the context has, against what it should. */
static void check_now(const rs_app *a, const rs_settings *e, const char *step)
{
    const rs_settings *n = &a->now;

    if (n->backend != e->backend)
        fail_int(step, "the backend selected", n->backend, e->backend);
    if (strcmp(n->device, e->device) != 0)
        fail(step, "the device selected changed");
    if (n->threads != e->threads)
        fail_int(step, "threads", n->threads, e->threads);
    if (n->sw.scale != e->sw.scale)
        fail_int(step, "the scale", n->sw.scale, e->sw.scale);
    if (n->sw.precise != e->sw.precise || n->sw.perspective != e->sw.perspective ||
        n->sw.dither != e->sw.dither || n->sw.widescreen != e->sw.widescreen ||
        n->sw.geometry != e->sw.geometry || n->sw.clut_cache != e->sw.clut_cache ||
        !n->subdivide != !e->subdivide)
        fail(step, "a drawing switch is not as set");
    if (!n->depth != !e->depth)
        fail_int(step, "depth export", n->depth, e->depth);
}

/* Draws frame f on both and compares their sizes and bytes, and with
   depth export (e->depth) their depths' sizes and bytes; without it, that
   there are none. */
static void compare(rs_app *a, fl_scene *ref, const rs_settings *e, unsigned f, const char *step)
{
    const fl_switches *sw = &e->sw;
    const uint8_t *p, *q;
    const float *z, *rz;
    int w, h, rw, rh, ew = (sw->widescreen ? 427 : 320) * sw->scale, eh = 240 * sw->scale;
    int zw, zh;

    if (rs_draw(a, f, &p, &z, &w, &h) != JB_OK) {
        fail(step, a->frame_error);
        return;
    }
    if (fl_scene_draw(ref, f) != JB_OK || (q = fl_scene_frame(ref, &rw, &rh)) == NULL) {
        fail(step, "the reference's frame failed");
        return;
    }
    if (w != ew || h != eh || rw != ew || rh != eh) {
        char text[128];

        snprintf(text, sizeof text, "%d x %d (the reference %d x %d), not %d x %d", w, h, rw, rh,
                 ew, eh);
        fail(step, text);
        return;
    }
    if (memcmp(p, q, (size_t)w * (size_t)h * 4) != 0) {
        fail(step, "not the software reference's pixels");
        return;
    }
    if (!e->depth) {
        if (z != NULL || jb_frame_depth(a->scene->jb, &zw, &zh) != NULL || zw != 0 || zh != 0)
            fail(step, "depths with depth export off");
    } else if (z == NULL) {
        fail(step, "no depths with depth export on");
        return;
    } else {
        /* rs_draw checked the size against the frame's; the reference's
           are read here, after its jb_frame, as rs_draw reads them. */
        if ((rz = jb_frame_depth(ref->jb, &zw, &zh)) == NULL || zw != w || zh != h) {
            fail(step, "the reference's depths are missing or not the frame's size");
            return;
        }
        if (memcmp(z, rz, (size_t)w * (size_t)h * sizeof *z) != 0) {
            fail(step, "not the software reference's depths");
            return;
        }
        depth_frames += 1;
        vulkan_depth_frames += a->on_vulkan;
    }
    vulkan_frames += a->on_vulkan;
    printf("ok   %-28s %-48.48s %d x %d%s\n", step, jb_backend_name(a->scene->jb), w, h,
           e->depth ? ", depths" : "");
}

/*
 * One change: want through rs_apply (or rs_retry, want NULL), then the
 * checks. expect: what the context should then have (NULL: want).
 * on_vulkan: 1 or 0 for where the context must be, -1 for either; on
 * software with Vulkan selected, fallback must say why.
 */
static void change(rs_app *a, fl_scene *ref, const rs_settings *want, const rs_settings *expect,
                   unsigned *f, int on_vulkan, const char *name)
{
    jb_result r = want != NULL ? rs_apply(a, want) : rs_retry(a);

    if (expect == NULL)
        expect = want;
    if (r != JB_OK)
        fail(name, a->message);
    check_now(a, expect, name);
    if (on_vulkan >= 0 && a->on_vulkan != on_vulkan)
        fail(name, on_vulkan ? "not on Vulkan" : "on Vulkan");
    if (a->now.backend == RS_VULKAN && !a->on_vulkan && a->fallback[0] == 0)
        fail(name, "on software with Vulkan selected, and no reason given");
    if (a->now.backend == RS_SOFTWARE && a->fallback[0] != 0)
        fail(name, "a fallback's reason with software selected");
    if (fl_scene_set_switches(ref, &expect->sw) != JB_OK ||
        jb_set_subdivision(ref->jb, expect->subdivide ? RS_SUBDIVISION : 0) != JB_OK ||
        jb_set_depth_export(ref->jb, expect->depth) != JB_OK)
        fail(name, "the reference refused the switches");
    *f += 17;
    compare(a, ref, expect, *f, name);
    if (a->fallback[0])
        printf("       fallback: %s\n", a->fallback);
    if (a->message[0])
        printf("       message: %s\n", a->message);
}

int rs_self_test(int require_vulkan)
{
    static rs_app app; /* large, and its scenes must not move (settings.h) */
    static fl_scene ref;
    static const char missing[] = "00000000000000000000000000000000";
    rs_settings s, e;
    unsigned f = 0;
    int i, vulkan, usable = -1;

    rs_settings_console(&s);
    s.threads = 1;
    app.log_stderr = 1; /* validation errors, in the tests, fail them */
    if (rs_start(&app, &s) != JB_OK || fl_scene_init(&ref, &s.sw, 1) != JB_OK) {
        printf("FAIL start: %s\n", app.message);
        return 1;
    }
    vulkan = app.devices_result == JB_OK;
    printf("Vulkan: %s, %d device(s)\n", jb_result_string(app.devices_result), app.device_total);
    for (i = 0; i < app.device_count; ++i) {
        printf("  %d: %s [%s]%s%s%s max %dx\n", app.devices[i].index, app.devices[i].name,
               app.devices[i].id, app.devices[i].preferred ? " preferred" : "",
               app.devices[i].usable ? "" : " unusable: ",
               app.devices[i].usable ? "" : app.devices[i].unusable, app.devices[i].max_scale);
        if (app.devices[i].usable && app.devices[i].id[0])
            usable = i;
    }
    check_now(&app, &s, "software");
    compare(&app, &ref, &s, f, "software");

    /* The switches, one after another, and the threads. */
    s.sw.dither = 0, change(&app, &ref, &s, NULL, &f, 0, "dithering off");
    s.sw.precise = 1, s.sw.scale = 2, change(&app, &ref, &s, NULL, &f, 0, "precise, 2x");
    s.sw.perspective = 1, change(&app, &ref, &s, NULL, &f, 0, "perspective-correct");
    s.sw.clut_cache = 0, change(&app, &ref, &s, NULL, &f, 0, "CLUT cache off");
    s.sw.widescreen = 1, change(&app, &ref, &s, NULL, &f, 0, "widescreen");
    s.sw.geometry = JB_GEOMETRY_FLOAT, change(&app, &ref, &s, NULL, &f, 0, "float geometry");
    s.subdivide = 1, change(&app, &ref, &s, NULL, &f, 0, "subdivision");
    /* Depth export (the composite's), on from here to the end but for a
       step off on Vulkan: its depths the frame's size through every
       change of scale, widescreen, backend and device, and the same as
       software's on each. */
    s.depth = 1, change(&app, &ref, &s, NULL, &f, 0, "depth export");
    s.sw.widescreen = 0, change(&app, &ref, &s, NULL, &f, 0, "depth, 4:3");
    s.sw.widescreen = 1, change(&app, &ref, &s, NULL, &f, 0, "depth, widescreen");
    s.threads = 4, change(&app, &ref, &s, NULL, &f, 0, "4 threads");
    s.sw.scale = 3, change(&app, &ref, &s, NULL, &f, 0, "3x");
    /* Out of range, as a text box could give: clamped. */
    e = s, s.sw.scale = 0, e.sw.scale = 1;
    change(&app, &ref, &s, &e, &f, 0, "scale 0: 1x");
    e = s, s.sw.scale = 99, s.threads = 99, e.sw.scale = RS_MAX_SCALE, e.threads = RS_MAX_THREADS;
    change(&app, &ref, &s, &e, &f, 0, "scale 99, threads 99: most");
    s.sw.scale = 3, s.threads = 4, change(&app, &ref, &s, NULL, &f, 0, "3x, 4 threads");

    /* Vulkan, with its own choice of device. */
    s.backend = RS_VULKAN;
    change(&app, &ref, &s, NULL, &f, vulkan && usable >= 0 ? 1 : 0, "Vulkan, automatic");
    if (app.on_vulkan && rs_max_scale(&app, &s) != app.on.max_scale)
        fail("Vulkan, automatic", "the scale's cap is not the device's");
    s.sw.scale = 1, change(&app, &ref, &s, NULL, &f, -1, "Vulkan, 1x");
    s.depth = 0, change(&app, &ref, &s, NULL, &f, -1, "Vulkan, depth export off");
    s.sw.scale = 2, change(&app, &ref, &s, NULL, &f, -1, "Vulkan, 2x, no depth");
    s.depth = 1, change(&app, &ref, &s, NULL, &f, -1, "Vulkan, depth export on");
    s.sw.widescreen = 0, change(&app, &ref, &s, NULL, &f, -1, "Vulkan, depth, 4:3");
    s.sw.widescreen = 1, s.sw.scale = 1;
    change(&app, &ref, &s, NULL, &f, -1, "Vulkan, depth, 16:9, 1x");
    /* Each device by its id: a usable one on Vulkan, on that very device;
       an unusable one on software, still selected. */
    for (i = 0; i < app.device_count; ++i) {
        char name[64];
        jb_vulkan_device d = app.devices[i];

        if (d.id[0] == 0)
            continue;
        snprintf(name, sizeof name, "Vulkan, device %d", d.index);
        snprintf(s.device, sizeof s.device, "%s", d.id);
        change(&app, &ref, &s, NULL, &f, d.usable, name);
        if (d.usable && strcmp(app.on.id, d.id) != 0)
            fail(name, "on another device");
    }
    if (usable >= 0) {
        snprintf(s.device, sizeof s.device, "%s", app.devices[usable].id);
        change(&app, &ref, &s, NULL, &f, 1, "Vulkan, a usable device");
        change(&app, &ref, NULL, &s, &f, 1, "retry on it");
        if (strcmp(app.on.id, s.device) != 0)
            fail("retry on it", "on another device");
    }

    /* A device that is not there: software, the selection kept and shown
       as missing, and why; a switch changed live keeps the reason; a
       retry tries the same device again and never another. */
    snprintf(s.device, sizeof s.device, "%s", missing);
    change(&app, &ref, &s, NULL, &f, 0, "Vulkan, a missing device");
    if (rs_device_state(&app, &app.now, NULL) != RS_DEVICE_MISSING)
        fail("Vulkan, a missing device", "not shown as missing");
    s.sw.dither = 1, change(&app, &ref, &s, NULL, &f, 0, "missing, dithering on");
    change(&app, &ref, NULL, &s, &f, 0, "missing, retry");
    s.device[0] = 0, s.sw.scale = 2;
    change(&app, &ref, &s, NULL, &f, vulkan && usable >= 0 ? 1 : 0, "Vulkan, automatic again");

    s.backend = RS_SOFTWARE, change(&app, &ref, &s, NULL, &f, 0, "software again");
    s.sw = (fl_switches)FL_SWITCHES_CONSOLE, s.subdivide = 0, s.depth = 0;
    change(&app, &ref, &s, NULL, &f, 0, "the console's switches");

    if (require_vulkan && vulkan_frames == 0)
        fail("--require-vulkan", "no frame was compared on Vulkan");
    if (require_vulkan && vulkan_depth_frames == 0)
        fail("--require-vulkan", "no depths were compared on Vulkan");
    rs_stop(&app);
    fl_scene_free(&ref);
    printf("%s: %d failure(s), %d frame(s) compared on Vulkan, %d with depths (%d on Vulkan)\n",
           failures ? "FAIL" : "PASS", failures, vulkan_frames, depth_frames,
           vulkan_depth_frames);
    return failures != 0;
}
