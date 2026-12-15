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
 *
 * Then the composite's camera match (composite.h: jb_frame_projection's
 * matrices), on a software context of its own: camera_match, below. Then
 * frames in flight (rs_app.inflight): in_flight, below. Exit status 0
 * when every check passes, 1 otherwise.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "composite.h"
#include "selftest.h"
#include "settings.h"

static int failures, vulkan_frames, depth_frames, vulkan_depth_frames, vulkan_in_flight;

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

/*
 * The composite's camera match (composite.h): world points of the scene
 * projected by the matrices raylib draws with, jb_frame_projection's taken
 * right after the frame, land on the pixels jitterbug draws them at, with
 * the depths it exports there.
 *
 * Pixel X of the frame is OpenGL's from X to X + 1, sampled at its centre,
 * window position X + 1/2: so a window position x is the sample position
 * x - 1/2, in pixels. A point projects to a sample position between
 * samples; the depth there lies between the depths of the samples around
 * it (on a surface 1/depth is linear across the screen, so depth is
 * monotonic between samples). So a point checks out when its view depth
 * d lies within [lo - tol, hi + tol], lo and hi the least and greatest
 * depth of the pixels from floor(s - r) to ceil(s + r) each way, s its
 * sample position: with precise vertices above 1x r is 0 (the samples
 * either side), jitterbug's vertices being where the projection puts
 * them (to 1/256 of a pixel); without them jitterbug moves every vertex
 * to a whole 1x pixel (up to a 1x pixel, rounding down), so r is a 1x
 * pixel at the frame's scale. A projection a pixel or more out lands on
 * samples whose depths do not bracket d: on the floor a 1x row is 19
 * world units deeper than the one above it at 1000 units and 94 at 2000.
 *
 * tol, 0.5 world units plus 0.1% of d, is what jitterbug's own arithmetic
 * may differ by from the exact depth: on the GTE path each vertex's depth
 * is a whole SZ (z_far / 16384 = 0.25 world units for this camera), and
 * the cube's are those of a rotation in 4.12 and positions in whole GTE
 * units (under 0.1 more); depths are exact every 8 scaled pixels along a
 * row (every 4 at 1x) and linear between, which on the cube's slanted
 * faces errs by up to 16 g^2 / d for a depth step g a pixel (a few tenths
 * of a unit there; nothing on the floor, whose depth is the same along a
 * row); the float path keeps 1/256 of a GTE unit.
 *
 * The edges check the other way (the floor's depth tells nothing of its
 * columns): two points on an edge of the floor project to a line on the
 * screen, and in the row (or column) of a sample, the first sample past
 * that line by more than r (and 1/128 of a pixel, for jitterbug's 1/256;
 * and where vertices move, as much again as a move of r along the line
 * moves a slanted edge across it) shows the floor (a depth) on the inside
 * and the sky (+INFINITY) on the outside.
 *
 * Then raylib's bar (rs_shapes) against the frame: of points along its
 * axis, some are in front of what jitterbug drew there and some behind
 * it (inside the cube), so the composite hides it both ways.
 */
static double worst; /* the largest miss past the bracket, world units */
static int points;

/* The least and greatest depth of the pixels from floor(s - r) to
   ceil(s + r) each way around sample position (sx, sy); 0 where one is
   outside the frame or not a surface (+INFINITY, or 0.0f in front). */
static int bracket(const float *z, int w, int h, double sx, double sy, double r, double *lo,
                   double *hi)
{
    int x0 = (int)floor(sx - r), x1 = (int)ceil(sx + r);
    int y0 = (int)floor(sy - r), y1 = (int)ceil(sy + r), i, j;

    if (x0 < 0 || y0 < 0 || x1 >= w || y1 >= h)
        return 0;
    *lo = INFINITY, *hi = 0;
    for (j = y0; j <= y1; ++j)
        for (i = x0; i <= x1; ++i) {
            double d = z[(size_t)j * (size_t)w + (size_t)i];

            if (!(d > 0 && d < 1e30))
                return 0;
            *lo = d < *lo ? d : *lo, *hi = d > *hi ? d : *hi;
        }
    return 1;
}

static void surface_point(const jb_projection *v, const float *z, jb_vec3 p, double r,
                          const char *what, const char *step)
{
    double win[4], lo, hi, tol, miss;
    char text[256];

    rs_project(v, p, win);
    tol = 0.5 + 0.001 * win[3];
    if (!bracket(z, v->frame_width, v->frame_height, win[0] - 0.5, win[1] - 0.5, r, &lo, &hi)) {
        snprintf(text, sizeof text, "%s (%g, %g, %g) at (%.2f, %.2f): no surface around it", what,
                 p.x, p.y, p.z, win[0], win[1]);
        fail(step, text);
        return;
    }
    miss = win[3] < lo ? lo - win[3] : win[3] > hi ? win[3] - hi : 0;
    worst = miss > worst ? miss : worst;
    ++points;
    if (miss > tol) {
        snprintf(text, sizeof text,
                 "%s (%g, %g, %g) at (%.2f, %.2f), depth %.3f: the pixels around it %.3f..%.3f",
                 what, p.x, p.y, p.z, win[0], win[1], win[3], lo, hi);
        fail(step, text);
    }
    /* The window depth the frame shader gives jitterbug's depth there is
       the one raylib's own geometry would have at that depth. */
    if (fabs(rs_window_depth(v, (float)win[3]) - win[2]) > 1e-6)
        fail(step, "the shader's window depth is not the projection's");
}

/* The pixel (x, y) of z: its depth, or -1 outside the frame. */
static double at(const jb_projection *v, const float *z, int x, int y)
{
    if (x < 0 || y < 0 || x >= v->frame_width || y >= v->frame_height)
        return -1;
    return z[(size_t)y * (size_t)v->frame_width + (size_t)x];
}

/* The floor's edge through a and b, the floor on its side dir: +1 where
   it is towards greater x (across: a left or right edge; the row of a's
   sample) or y (down: a far edge; the column of a's sample). */
static void edge_point(const jb_projection *v, const float *z, jb_vec3 a, jb_vec3 b,
                       int across, int dir, double r, const char *step)
{
    double wa[4], wb[4], u0, u1, t0, t1, e, in, out, m;
    char text[256];
    int line, ie, oe;

    rs_project(v, a, wa);
    rs_project(v, b, wb);
    /* In sample positions: t along the line of samples, u across it. */
    u0 = (across ? wa[0] : wa[1]) - 0.5, u1 = (across ? wb[0] : wb[1]) - 0.5;
    t0 = (across ? wa[1] : wa[0]) - 0.5, t1 = (across ? wb[1] : wb[0]) - 0.5;
    line = (int)floor(t0 + 0.5);
    e = u0 + (u1 - u0) * (line - t0) / (t1 - t0); /* the edge, in that line */
    /* A vertex moved by r along the line moves a slanted edge across it
       by r times its slope. */
    m = r * (1 + fabs((u1 - u0) / (t1 - t0))) + 1.0 / 128;
    ie = dir > 0 ? (int)floor(e + m) + 1 : (int)ceil(e - m) - 1;
    oe = dir > 0 ? (int)ceil(e - m) - 1 : (int)floor(e + m) + 1;
    in = across ? at(v, z, ie, line) : at(v, z, line, ie);
    out = across ? at(v, z, oe, line) : at(v, z, line, oe);
    ++points;
    if (!(in > 0 && in < 1e30) || !(out > 1e30)) {
        snprintf(text, sizeof text,
                 "the floor's edge through (%g, %g, %g) at %.2f in %s %d: inside %d %g, "
                 "outside %d %g",
                 a.x, a.y, a.z, e, across ? "row" : "column", line, ie, in, oe, out);
        fail(step, text);
    }
}

/* Points of raylib's bar in front of and behind jitterbug's picture. */
static void bar_both_ways(const jb_projection *v, const float *z, unsigned f, const char *step)
{
    rs_shape shapes[RS_SHAPES];
    int i, front = 0, behind = 0;

    rs_shapes(f, shapes);
    for (i = 0; i <= 40; ++i) {
        jb_vec3 p = {(float)(i - 20) / 40.0f, 0, 0};
        double win[4], d;

        p = jb_mat4_transform_point(&shapes[RS_SHAPE_BAR].model, p);
        rs_project(v, p, win);
        if ((d = at(v, z, (int)floor(win[0]), (int)floor(win[1]))) < 0)
            continue;
        front += win[3] < d - 2;
        behind += d > 0 && win[3] > d + 2;
    }
    if (front == 0 || behind == 0) {
        char text[128];

        snprintf(text, sizeof text, "frame %u: the bar is not both in front (%d points) and "
                 "behind (%d)", f, front, behind);
        fail(step, text);
    }
}

static void camera_match(void)
{
    static const unsigned frames[] = {0, 300, 700};
    static const float floor_x[] = {-450, 450}, floor_z[] = {-900, -1300, -1800};
    const jb_camera cam = fl_scene_camera();
    fl_switches sw = FL_SWITCHES_CONSOLE;
    fl_scene sc;
    int scale, wide, geometry, precise, i, j, k, configs = 0;
    unsigned fi;

    if (fl_scene_init(&sc, &sw, 1) != JB_OK || jb_set_depth_export(sc.jb, 1) != JB_OK) {
        fail("camera match", "no software context with depth export");
        return;
    }
    for (scale = 1; scale <= 3; ++scale)
        for (wide = 0; wide < 2; ++wide)
            for (geometry = 0; geometry < 2; ++geometry)
                for (precise = 0; precise < 2; ++precise) {
                    char step[64];
                    jb_projection v;
                    const float *z;
                    int w, h, zw, zh;
                    double r;

                    snprintf(step, sizeof step, "camera match %dx%s %s%s", scale,
                             wide ? " 16:9" : "", geometry ? "float" : "GTE",
                             precise ? " precise" : "");
                    sw.scale = scale, sw.widescreen = wide, sw.precise = precise;
                    sw.geometry = geometry ? JB_GEOMETRY_FLOAT : JB_GEOMETRY_GTE;
                    if (fl_scene_set_switches(&sc, &sw) != JB_OK) {
                        fail(step, "switches refused");
                        continue;
                    }
                    for (fi = 0; fi < sizeof frames / sizeof frames[0]; ++fi) {
                        unsigned f = frames[fi];
                        jb_mat4 cube = fl_scene_cube(f);

                        if (fl_scene_draw(&sc, f) != JB_OK ||
                            fl_scene_frame(&sc, &w, &h) == NULL ||
                            (z = jb_frame_depth(sc.jb, &zw, &zh)) == NULL || zw != w ||
                            zh != h) {
                            fail(step, "no frame, or its depths not its size");
                            continue;
                        }
                        /* Right after the frame, nothing changed since. */
                        if (jb_frame_projection(sc.jb, &v) != JB_OK) {
                            fail(step, "no projection");
                            continue;
                        }
                        if (v.frame_width != w || v.frame_height != h || v.scale != scale ||
                            v.geometry != sw.geometry || v.subpixel != (precise && scale > 1) ||
                            v.camera.projection != cam.projection) {
                            fail(step, "the projection is not the frame's");
                            continue;
                        }
                        /* a 1x pixel where vertices are moved to whole
                           1x pixels */
                        r = v.subpixel ? 0 : scale;
                        /* The floor's surface, away from the cube. */
                        for (i = 0; i < 2; ++i)
                            for (j = 0; j < 3; ++j) {
                                jb_vec3 p = {floor_x[i], FL_FLOOR_Y, floor_z[j]};
                                surface_point(&v, z, p, r, "the floor", step);
                            }
                        /* The cube's faces that face the camera, at their
                           centres. */
                        for (k = 0; k < 6; ++k) {
                            jb_vec3 c = {0, 0, 0}, o = {0, 0, 0}, n;
                            float half = k & 1 ? (float)-FL_CUBE : (float)FL_CUBE;

                            if (k >> 1 == 0)
                                c.x = half;
                            else if (k >> 1 == 1)
                                c.y = half;
                            else
                                c.z = half;
                            c =jb_mat4_transform_point(&cube, c);
                            o = jb_mat4_transform_point(&cube, o);
                            n.x = c.x - o.x, n.y = c.y - o.y, n.z = c.z - o.z;
                            /* the eye at the origin: facing when -c . n is
                               well above 0 (not seen edge-on) */
                            if (-(c.x * n.x + c.y * n.y + c.z * n.z) >
                                0.3f * FL_CUBE * sqrtf(c.x * c.x + c.y * c.y + c.z * c.z))
                                surface_point(&v, z, c, r, "a face of the cube", step);
                        }
                        /* The floor's edges: left and right where they
                           are in the frame, and the far one. */
                        for (i = 0; i < 2; ++i) {
                            float x = i ? (float)FL_FLOOR_X : (float)-FL_FLOOR_X;
                            jb_vec3 side = {x, FL_FLOOR_Y, -1100}, side2 = {x, FL_FLOOR_Y, -1500};
                            edge_point(&v, z, side, side2, 1, i ? -1 : 1, r, step);
                        }
                        {
                            /* its right end: the cube is in front of
                               the left one in some of these frames */
                            jb_vec3 far = {620, FL_FLOOR_Y, FL_FLOOR_FAR};
                            jb_vec3 far2 = {0, FL_FLOOR_Y, FL_FLOOR_FAR};

                            edge_point(&v, z, far, far2, 0, 1, r, step);
                        }
                        bar_both_ways(&v, z, f, step);
                    }
                    ++configs;
                }
    fl_scene_free(&sc);
    printf("ok   camera match: %d settings, %d points, at most %.3f world units past the "
           "pixels around a point\n",
           configs, points, worst);
}

/*
 * Frames in flight (rs_app.inflight): each frame rs_draw returns is the
 * one drawn by the call before it (or, after a new context, the frame it
 * drew), so it is compared with the software reference's frame of that
 * draw, kept as it was then: its size and bytes, its depths where depth
 * export was on when it was drawn (none where it was off), its
 * projection (rs_app.proj) with the reference's jb_frame_projection then,
 * and its scene frame (rs_app.shown_frame, which the composite animates
 * its shapes for) with that draw's, the frames advancing unevenly (17,
 * 22, 27 at a time) as a window's ticks do.
 * Through live switches (the frame in flight drawn before them), new
 * contexts (backend and scale, whose own frame is in flight then), depth
 * export off and on, on Vulkan where there is one.
 */
typedef struct {
    uint8_t *px;
    float *z;
    int w, h, proj_ok;
    jb_projection proj;
    unsigned tick; /* the scene frame it is */
} kept;

static void kept_free(kept *k)
{
    free(k->px);
    free(k->z);
    memset(k, 0, sizeof *k);
}

/* The reference's frame f, drawn now and kept. */
static void keep_ref(fl_scene *ref, int depth, unsigned f, kept *k)
{
    const uint8_t *q;
    const float *rz;
    int zw, zh;

    kept_free(k);
    k->tick = f;
    if (fl_scene_draw(ref, f) != JB_OK || (q = fl_scene_frame(ref, &k->w, &k->h)) == NULL) {
        fail("in flight", "the reference's frame failed");
        return;
    }
    k->px = malloc((size_t)k->w * k->h * 4);
    if (k->px != NULL)
        memcpy(k->px, q, (size_t)k->w * k->h * 4);
    if (depth && (rz = jb_frame_depth(ref->jb, &zw, &zh)) != NULL &&
        (k->z = malloc((size_t)zw * zh * sizeof *rz)) != NULL)
        memcpy(k->z, rz, (size_t)zw * zh * sizeof *rz);
    memset(&k->proj, 0, sizeof k->proj);
    k->proj_ok = jb_frame_projection(ref->jb, &k->proj) == JB_OK;
}

static void in_flight(void)
{
    static rs_app app; /* large, and its scenes must not move (settings.h) */
    static fl_scene ref;
    rs_settings s;
    kept prev;
    unsigned f = 0;
    int step;

    memset(&prev, 0, sizeof prev);
    rs_settings_console(&s);
    s.threads = 1, s.depth = 1;
    app.log_stderr = 1;
    app.inflight = 1;
    if (rs_start(&app, &s) != JB_OK || fl_scene_init(&ref, &s.sw, 1) != JB_OK ||
        jb_set_depth_export(ref.jb, 1) != JB_OK) {
        printf("FAIL in flight: start: %s\n", app.message);
        ++failures;
        return;
    }
    keep_ref(&ref, s.depth, app.frame, &prev); /* rs_start's, in flight */
    for (step = 0; step < 9; ++step) {
        const fl_scene *before = app.scene;
        const char *name = "";
        int k;

        switch (step) {
        case 0: name = "in flight, software"; break;
        case 1: name = "in flight, 2x (live)"; s.sw.scale = 2; break;
        case 2: name = "in flight, depth off"; s.depth = 0; break;
        case 3: name = "in flight, depth on, 16:9"; s.depth = 1, s.sw.widescreen = 1; break;
        case 4: name = "in flight, Vulkan"; s.backend = RS_VULKAN; break;
        case 5: name = "in flight, Vulkan, 3x"; s.sw.scale = 3; break;
        case 6: name = "in flight, Vulkan, 4 threads"; s.threads = 4; break;
        case 7: name = "in flight, Vulkan, precise"; s.sw.precise = 1; break;
        default: name = "in flight, software again"; s.backend = RS_SOFTWARE; break;
        }
        if (rs_apply(&app, &s) != JB_OK)
            fail(name, app.message);
        if (fl_scene_set_switches(&ref, &app.now.sw) != JB_OK ||
            jb_set_depth_export(ref.jb, app.now.depth) != JB_OK)
            fail(name, "the reference refused the switches");
        /* A new context left its own frame in flight, drawn with these
           switches; the old one's went with it. */
        if (app.scene != before)
            keep_ref(&ref, app.now.depth, app.frame, &prev);
        for (k = 0; k < 3; ++k) {
            const uint8_t *p;
            const float *z;
            int w, h;

            f += 17 + 5 * (unsigned)k;
            if (rs_draw(&app, f, &p, &z, &w, &h) != JB_OK) {
                fail(name, app.frame_error);
            } else if (app.shown_frame != prev.tick) {
                fail(name, "not the scene frame of the draw before");
            } else if (w != prev.w || h != prev.h || prev.px == NULL ||
                       memcmp(p, prev.px, (size_t)w * h * 4) != 0) {
                fail(name, "not the reference's frame of the draw before");
            } else if ((z != NULL) != (prev.z != NULL) ||
                       (z != NULL && memcmp(z, prev.z, (size_t)w * h * sizeof *z) != 0)) {
                fail(name, "not the reference's depths of the draw before");
            } else if (app.proj_ok != prev.proj_ok ||
                       (prev.proj_ok && memcmp(&app.proj, &prev.proj, sizeof prev.proj) != 0)) {
                fail(name, "not the reference's projection of the draw before");
            } else {
                vulkan_in_flight += app.on_vulkan;
                if (k == 0)
                    printf("ok   %-28s %-48.48s %d x %d%s\n", name,
                           jb_backend_name(app.scene->jb), w, h, z != NULL ? ", depths" : "");
            }
            keep_ref(&ref, app.now.depth, f, &prev);
        }
    }
    kept_free(&prev);
    rs_stop(&app);
    fl_scene_free(&ref);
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
    camera_match();
    in_flight();
    if (require_vulkan && vulkan_in_flight == 0)
        fail("--require-vulkan", "no frame in flight was compared on Vulkan");
    printf("%s: %d failure(s), %d frame(s) compared on Vulkan, %d with depths (%d on Vulkan)\n",
           failures ? "FAIL" : "PASS", failures, vulkan_frames, depth_frames,
           vulkan_depth_frames);
    return failures != 0;
}
