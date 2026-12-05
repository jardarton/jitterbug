/*
 * raylib-settings --self-test: every path the menu has, without a window.
 * It goes through the settings as a user clicking the menu would (rs_apply,
 * settings.h): each drawing switch, the threads and the scale, then
 * Vulkan with the automatic device, each device listed by its id, a device
 * that is not there (the fallback), and back to software. After each
 * change it draws the next frame and compares it byte for byte with the
 * same frame from a software context of its own that only ever has its
 * switches set, so a context made again carries the scene on where it was
 * and every backend and device draws the same pixels. Without Vulkan the
 * Vulkan steps check the fallback instead. Exit status 0 when every frame
 * matches and every step lands where it should, 1 otherwise.
 */
#include <stdio.h>
#include <string.h>

#include "selftest.h"
#include "settings.h"

static int failures;

static void fail(const char *step, const char *what)
{
    printf("FAIL %s: %s\n", step, what);
    ++failures;
}

/* Draws frame f on both and compares them. */
static void compare(rs_app *a, fl_scene *ref, unsigned f, const char *step)
{
    const uint8_t *p, *q;
    int w, h, rw, rh;

    if (fl_scene_draw(a->scene, f) != JB_OK || fl_scene_draw(ref, f) != JB_OK) {
        fail(step, "a frame failed");
        return;
    }
    p = fl_scene_frame(a->scene, &w, &h);
    q = fl_scene_frame(ref, &rw, &rh);
    if (p == NULL || q == NULL || w != rw || h != rh) {
        fail(step, "no frame, or not the reference's size");
        return;
    }
    if (memcmp(p, q, (size_t)w * (size_t)h * 4) != 0) {
        fail(step, "not the software reference's pixels");
        return;
    }
    printf("ok   %-28s %-48.48s %d x %d\n", step, jb_backend_name(a->scene->jb), w, h);
}

/* Applies want, sets the reference's switches to what the context now
   has, and compares the next frame. on_vulkan: 1 or 0 for where the
   context must be, -1 for either. */
static void step(rs_app *a, fl_scene *ref, const rs_settings *want, unsigned *f, int on_vulkan,
                 const char *name)
{
    jb_result r = rs_apply(a, want);

    if (r != JB_OK)
        fail(name, a->message);
    if (on_vulkan >= 0 && a->on_vulkan != on_vulkan)
        fail(name, on_vulkan ? "not on Vulkan" : "on Vulkan");
    if (fl_scene_set_switches(ref, &a->now.sw) != JB_OK)
        fail(name, "the reference refused the switches");
    *f += 17;
    compare(a, ref, *f, name);
    if (a->message[0])
        printf("       %s\n", a->message);
}

int rs_self_test(void)
{
    static rs_app app; /* large, and its scenes point into themselves */
    static fl_scene ref;
    rs_settings s;
    unsigned f = 0;
    int i, vulkan;

    rs_settings_console(&s);
    s.threads = 1;
    app.log_stderr = 1; /* validation errors, in the tests, fail them */
    if (rs_start(&app, &s) != JB_OK || fl_scene_init(&ref, &s.sw, 1) != JB_OK) {
        printf("FAIL start: %s\n", app.message);
        return 1;
    }
    vulkan = app.devices_result == JB_OK;
    printf("Vulkan: %s, %d device(s)\n", jb_result_string(app.devices_result), app.device_count);
    for (i = 0; i < app.device_count; ++i)
        printf("  %d: %s [%s]%s%s%s max %dx\n", app.devices[i].index, app.devices[i].name,
               app.devices[i].id, app.devices[i].preferred ? " preferred" : "",
               app.devices[i].usable ? "" : " unusable: ",
               app.devices[i].usable ? "" : app.devices[i].unusable, app.devices[i].max_scale);
    compare(&app, &ref, f, "software");

    /* The switches, one after another, and the threads. */
    s.sw.dither = 0, step(&app, &ref, &s, &f, 0, "dithering off");
    s.sw.precise = 1, s.sw.scale = 2, step(&app, &ref, &s, &f, 0, "precise, 2x");
    s.sw.perspective = 1, step(&app, &ref, &s, &f, 0, "perspective-correct");
    s.sw.clut_cache = 0, step(&app, &ref, &s, &f, 0, "CLUT cache off");
    s.sw.widescreen = 1, step(&app, &ref, &s, &f, 0, "widescreen");
    s.sw.geometry = JB_GEOMETRY_FLOAT, step(&app, &ref, &s, &f, 0, "float geometry");
    s.threads = 4, step(&app, &ref, &s, &f, 0, "4 threads");
    s.sw.scale = 3, step(&app, &ref, &s, &f, 0, "3x");

    /* Vulkan, with its own choice of device, then each device by its id:
       a usable one on Vulkan, an unusable one given the software backend. */
    s.backend = RS_VULKAN;
    step(&app, &ref, &s, &f, vulkan && rs_want_device(&app, &s) != NULL ? 1 : -1,
         "Vulkan, automatic");
    if (app.on_vulkan && rs_max_scale(&app, &s) != app.on.max_scale)
        fail("Vulkan, automatic", "the scale's cap is not the device's");
    s.sw.scale = 1, step(&app, &ref, &s, &f, -1, "Vulkan, 1x");
    for (i = 0; i < app.device_count; ++i) {
        char name[64];
        jb_vulkan_device d = app.devices[i];

        if (d.id[0] == 0)
            continue;
        snprintf(name, sizeof name, "Vulkan, device %d", d.index);
        snprintf(s.device, sizeof s.device, "%s", d.id);
        step(&app, &ref, &s, &f, d.usable, name);
        if (d.usable && strcmp(app.on.id, d.id) != 0)
            fail(name, "on another device");
    }
    /* A device that is not there: the software backend, and why. */
    snprintf(s.device, sizeof s.device, "%s", "00000000000000000000000000000000");
    step(&app, &ref, &s, &f, 0, "Vulkan, a missing device");
    if (app.message[0] == 0)
        fail("Vulkan, a missing device", "no message for the fallback");
    s.device[0] = 0, s.sw.dither = 1, step(&app, &ref, &s, &f, -1, "Vulkan again, dithering");

    s.backend = RS_SOFTWARE, step(&app, &ref, &s, &f, 0, "software again");
    s.sw = (fl_switches)FL_SWITCHES_CONSOLE;
    step(&app, &ref, &s, &f, 0, "the console's switches");

    rs_stop(&app);
    fl_scene_free(&ref);
    printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return failures != 0;
}
