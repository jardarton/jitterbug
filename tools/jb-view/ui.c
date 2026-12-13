/*
 * jb-view show's state, without a window (ui.h).
 */
#include "ui.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void say(jv_ui *ui, const char *fmt, ...)
#if defined(__MINGW_PRINTF_FORMAT)
    __attribute__((format(__MINGW_PRINTF_FORMAT, 2, 3)))
#elif defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

static void say(jv_ui *ui, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(ui->message, sizeof ui->message, fmt, ap);
    va_end(ap);
}

static void forget_commands(jv_ui *ui);
static int cli_takes(float f);

/* ------------------------------------------------------------------------ */
/* Keys */

enum {
    A_NONE,
    A_YAW,
    A_PITCH,
    A_PAN_X,
    A_PAN_Y,
    A_CLOSER,
    A_FARTHER,
    A_TURN_X,
    A_TURN_Y,
    A_TURN_Z,
    A_RESET,
    A_FRAME,
    A_SCALE,
    A_DITHER,
    A_PRECISE,
    A_PERSPECTIVE,
    A_WIDESCREEN,
    A_SUBDIV,
    A_GEOMETRY,
    A_THREADS,
    A_CONSOLE,
    A_BACKEND,
    A_LIGHTS,
    A_CLEAR,
    A_VIEW,
    A_PALETTE,
    A_ALONE,
    A_UNBLEND,
    A_OPAQUE,
    A_NO_PROBES,
    A_SAVE,
    A_PANEL,
    A_HELP,
    A_ESCAPE,
    A_QUIT
};

/* A key and what it does; keys and what name a line of the help, which
   the lines after it with none share. Key 0: the mouse, in the help alone. */
typedef struct bind {
    int key, mods, act, arg;
    const char *keys, *what;
} bind;

static const bind binds[] = {
    {0, 0, A_NONE, 0, "left drag", "turn round the target"},
    {0, 0, A_NONE, 0, "right/middle drag", "move the target"},
    {0, 0, A_NONE, 0, "wheel", "closer or farther; a texture: zoom"},
    {0, 0, A_NONE, 0, "click", "pin the readout to a pixel (Esc unpins)"},
    {JV_KEY_LEFT, 0, A_YAW, -1, "Left Right", "turn round the target, 5 degrees"},
    {JV_KEY_RIGHT, 0, A_YAW, 1, NULL, NULL},
    {JV_KEY_UP, 0, A_PITCH, 1, "Up Down", "look from higher or lower"},
    {JV_KEY_DOWN, 0, A_PITCH, -1, NULL, NULL},
    {JV_KEY_LEFT, JV_MOD_SHIFT, A_PAN_X, -1, "Shift+arrows", "move the target"},
    {JV_KEY_RIGHT, JV_MOD_SHIFT, A_PAN_X, 1, NULL, NULL},
    {JV_KEY_UP, JV_MOD_SHIFT, A_PAN_Y, 1, NULL, NULL},
    {JV_KEY_DOWN, JV_MOD_SHIFT, A_PAN_Y, -1, NULL, NULL},
    {'+', 0, A_CLOSER, 0, "+ - PgUp PgDn", "closer, farther; a texture: zoom in, out"},
    {'=', 0, A_CLOSER, 0, NULL, NULL},
    {JV_KEY_PAGE_UP, 0, A_CLOSER, 0, NULL, NULL},
    {'-', 0, A_FARTHER, 0, NULL, NULL},
    {JV_KEY_PAGE_DOWN, 0, A_FARTHER, 0, NULL, NULL},
    {'x', 0, A_TURN_X, 1, "x y z", "turn the model 15 degrees about x, y, z (X Y Z back)"},
    {'X', 0, A_TURN_X, -1, NULL, NULL},
    {'y', 0, A_TURN_Y, 1, NULL, NULL},
    {'Y', 0, A_TURN_Y, -1, NULL, NULL},
    {'z', 0, A_TURN_Z, 1, NULL, NULL},
    {'Z', 0, A_TURN_Z, -1, NULL, NULL},
    {'r', 0, A_RESET, 0, "r", "the camera and the model as they started"},
    {'f', 0, A_FRAME, 0, "f", "frame again: the bounds' centre, the distance that fits"},
    {'1', 0, A_SCALE, 1, "1-8", "the scale"},
    {'2', 0, A_SCALE, 2, NULL, NULL},
    {'3', 0, A_SCALE, 3, NULL, NULL},
    {'4', 0, A_SCALE, 4, NULL, NULL},
    {'5', 0, A_SCALE, 5, NULL, NULL},
    {'6', 0, A_SCALE, 6, NULL, NULL},
    {'7', 0, A_SCALE, 7, NULL, NULL},
    {'8', 0, A_SCALE, 8, NULL, NULL},
    {'d', 0, A_DITHER, 0, "d", "dithering"},
    {'p', 0, A_PRECISE, 0, "p", "precise vertices (above 1x)"},
    {'c', 0, A_PERSPECTIVE, 0, "c", "perspective-correct texturing"},
    {'w', 0, A_WIDESCREEN, 0, "w", "16:9"},
    {'s', 0, A_SUBDIV, 1, "s S", "subdivision: off, 8, 16 ... 512, 1023 (S back)"},
    {'S', 0, A_SUBDIV, -1, NULL, NULL},
    {'g', 0, A_GEOMETRY, 0, "g", "geometry: the GTE's or float"},
    {'t', 0, A_THREADS, 0, "t", "threads: 0 (one per CPU), 1, 2, 4, 8, 16"},
    {'0', 0, A_CONSOLE, 0, "0", "every switch as the console has it (threads kept)"},
    {'b', 0, A_BACKEND, 0, "b", "backend: software or Vulkan (a new context)"},
    {'l', 0, A_LIGHTS, 0, "l", "the lights, or none (colours and texels unlit)"},
    {'k', 0, A_CLEAR, 0, "k", "the clear colour: as given, black, white, magenta"},
    {'v', 0, A_VIEW, 0, "v", "view: colour, debug draw IDs, first-bucket map"},
    {']', 0, A_PALETTE, 1, "[ ]", "a texture's palette: the last, the next"},
    {'[', 0, A_PALETTE, -1, NULL, NULL},
    {'o', 0, A_ALONE, 0, "o", "the face under the mouse alone, or every face"},
    {'u', 0, A_UNBLEND, 0, "u", "the blended face there with its blending off, or not"},
    {'a', 0, A_OPAQUE, 0, "a", "every material opaque (blended faces show IDs)"},
    {'n', 0, A_NO_PROBES, 0, "n", "no probes: the frame as the file has it"},
    {JV_KEY_SAVE, 0, A_SAVE, 0, "Ctrl+S", "save the view; print its png, inspect commands"},
    {JV_KEY_TAB, 0, A_PANEL, 0, "Tab m", "the panel"},
    {'m', 0, A_PANEL, 0, NULL, NULL},
    {'h', 0, A_HELP, 0, "h ? F1", "this help"},
    {'?', 0, A_HELP, 0, NULL, NULL},
    {JV_KEY_F1, 0, A_HELP, 0, NULL, NULL},
    {JV_KEY_ESCAPE, 0, A_ESCAPE, 0, "Esc", "close the help, unpin, or quit"},
    {'q', 0, A_QUIT, 0, "q", "quit"},
};

enum { BINDS = sizeof binds / sizeof binds[0] };

int jv_ui_key_help(int i, const char **keys, const char **what)
{
    int k;

    for (k = 0; k < BINDS; ++k)
        if (binds[k].keys != NULL && i-- == 0) {
            *keys = binds[k].keys;
            *what = binds[k].what;
            return 1;
        }
    return 0;
}

void jv_ui_print_keys(FILE *f)
{
    const char *keys, *what;
    int i;

    for (i = 0; jv_ui_key_help(i, &keys, &what); ++i)
        fprintf(f, "  %-19s %s\n", keys, what);
}

/* ------------------------------------------------------------------------ */
/* The view */

static int mesh(const jv_ui *ui)
{
    return ui->assets.kind == JV_MESH;
}

static int on_vulkan(const jv_ui *ui)
{
    return ui->view.jb != NULL && jb_backend(ui->view.jb) == JB_BACKEND_VULKAN;
}

static int backend_now(const jv_ui *ui)
{
    return on_vulkan(ui) ? JV_BACKEND_VULKAN : JV_BACKEND_SOFTWARE;
}

/* Vulkan's messages: why it is not used. The software backend's would only
   repeat the refusals the frame's statistics give. */
static void ui_log(void *user, const char *message)
{
    jv_ui *ui = user;

    fprintf(stderr, "jb-view: %s\n", message);
    say(ui, "%s", message);
}

/* The view for ui->backend and ui->sw, with IDs on; ui->backend then the
   one it draws on. */
static int open_view(jv_ui *ui, int require, char *err, size_t n)
{
    jv_setup s = ui->cli->setup;

    s.backend = ui->backend;
    s.require_backend = require && ui->backend == JV_BACKEND_VULKAN;
    s.reserve_widescreen = 1;
    s.log = ui->backend == JV_BACKEND_VULKAN ? ui_log : NULL;
    s.log_user = ui;
    if (!jv_view_open(&ui->view, &ui->assets, &s, &ui->sw, err, n))
        return 0;
    if (!jv_view_ids(&ui->view, 1, err, n)) {
        jv_view_close(&ui->view);
        return 0;
    }
    ui->backend_asked = s.backend;
    ui->backend = backend_now(ui);
    ui->have_frame = 0;
    return 1;
}

int jv_ui_open(jv_ui *ui, const jv_cli *cli, double (*clock)(void))
{
    char err[512];
    int n;

    memset(ui, 0, sizeof *ui);
    ui->cli = cli;
    ui->clock = clock;
    ui->frame_ms = -1;
    ui->panel = 1;
    ui->sw = cli->sw;
    ui->scene = cli->scene;
    ui->draw = cli->draw;
    ui->backend = cli->setup.backend;
    if (!jv_assets_load(&ui->assets, cli->input, cli->textures, cli->texture_count, err,
                        sizeof err)) {
        jv_error("%s", err);
        return JV_EXIT_FAIL;
    }
    if (!open_view(ui, cli->setup.require_backend, err, sizeof err)) {
        jv_error("%s", err);
        jv_assets_free(&ui->assets);
        return JV_EXIT_FAIL;
    }
    n = ui->view.palettes > 0 ? ui->view.palettes : 1;
    if (mesh(ui) && !jv_view_camera_check(&ui->view, &ui->scene.orbit, err, sizeof err)) {
        jv_error("no camera can be made: %s", err);
        jv_ui_close(ui);
        return JV_EXIT_USAGE;
    }
    if (!mesh(ui) && cli->scene.palette >= n) {
        jv_error("--palette %d: %s has %d palette%s (0..%d)", cli->scene.palette, cli->input,
                 ui->view.palettes, ui->view.palettes == 1 ? "" : "s", n - 1);
        jv_ui_close(ui);
        return JV_EXIT_FAIL;
    }
    if (!jv_draw_ok(cli, &ui->view)) {
        jv_ui_close(ui);
        return JV_EXIT_FAIL;
    }
    if (!mesh(ui))
        jv_draw_default(&ui->draw);
    if (ui->view.placeholders > 0)
        jv_error("%d of %s's %d texture slot%s given no .jbt: drawn with a checker",
                 ui->view.placeholders, cli->input, ui->assets.slots,
                 ui->assets.slots == 1 ? "" : "s");
    if (cli->at_count > 0)
        jv_ui_pin(ui, cli->at[0][0], cli->at[0][1]);
    if (cli->keys != NULL) {
        const char *k;

        for (k = cli->keys; *k; ++k) {
            /* Each on the frame the keys before it make (o and u take the
               face at the pixel pinned). */
            if (jv_ui_update(ui) < 0) {
                jv_ui_close(ui);
                return JV_EXIT_FAIL;
            }
            if (!jv_ui_key(ui, (unsigned char)*k, 0)) {
                jv_error("--keys %s: '%c' is no key of show's (jb-view help show)", cli->keys, *k);
                jv_ui_close(ui);
                return JV_EXIT_USAGE;
            }
        }
    }
    return JV_EXIT_OK;
}

void jv_ui_close(jv_ui *ui)
{
    jv_capture_free(&ui->cap);
    jv_image_free(&ui->image);
    free(ui->pixels);
    forget_commands(ui);
    if (ui->view.jb != NULL)
        jv_view_close(&ui->view);
    jv_assets_free(&ui->assets);
}

/* ------------------------------------------------------------------------ */
/* Asking */

/* An angle in degrees as -180 (not included) to 180, in constant time
   whatever its size (fmod is exact). */
static float wrap180(float a)
{
    double d = fmod((double)a, 360.0);

    if (d > 180.0)
        d -= 360.0;
    else if (d <= -180.0)
        d += 360.0;
    return (float)d;
}

/* An angle reduced, then turned by delta degrees, then reduced. */
static float turn(float a, float delta)
{
    return wrap180(wrap180(a) + delta);
}

/* Values the command line reads back: none so small that strtod calls it
   an underflow. */
static float tidy(float f)
{
    return f > -1e-20f && f < 1e-20f ? 0.0f : f;
}

static jb_vec3 vec(float x, float y, float z)
{
    jb_vec3 r;

    r.x = tidy(x);
    r.y = tidy(y);
    r.z = tidy(z);
    return r;
}

void jv_ui_drag(jv_ui *ui, int how, float dx, float dy, float unit)
{
    jv_orbit *o = &ui->scene.orbit;

    if (!mesh(ui))
        return;
    if (how == JV_DRAG_ORBIT) {
        /* A drag right turns the model right: the eye goes left. */
        o->yaw = tidy(turn(o->yaw, -dx * 0.4f));
        o->pitch = tidy(o->pitch + dy * 0.4f);
        o->pitch = o->pitch > 89.0f ? 89.0f : o->pitch < -89.0f ? -89.0f : o->pitch;
    } else {
        /* The target moves against the drag by what the mouse went over at
           the target's distance, so what is there stays under it. */
        jv_camera cam;
        jb_vec3 fwd, right, up, moved;
        const jb_vec3 *e, *t;
        float k;

        if (!(unit > 0.0f) || !jv_view_camera(&ui->view, o, &cam, NULL, 0))
            return;
        e = &cam.camera.eye;
        t = &cam.camera.target;
        k = 2.0f * cam.distance * jb_tanf(cam.camera.fov_y * (3.14159265f / 360.0f)) /
            (float)ui->view.setup.height / unit;
        fwd = jb_vec3_normalize(vec(t->x - e->x, t->y - e->y, t->z - e->z));
        right = jb_vec3_normalize(jb_vec3_cross(fwd, cam.camera.up));
        up = jb_vec3_cross(right, fwd);
        moved = vec(t->x - (right.x * dx - up.x * dy) * k, t->y - (right.y * dx - up.y * dy) * k,
                    t->z - (right.z * dx - up.z * dy) * k);
        /* Only to where the command line can say: a save gives it back. */
        if (!cli_takes(moved.x) || !cli_takes(moved.y) || !cli_takes(moved.z)) {
            say(ui, "the target would be outside what --target takes (below 1e30 each way): "
                    "not moved");
            return;
        }
        o->has_target = 1;
        o->target = moved;
    }
}

void jv_ui_wheel(jv_ui *ui, float steps)
{
    float f = 1.0f - 0.1f * steps;

    if (steps == 0.0f)
        return;
    if (!mesh(ui)) {
        int z = jv_view_zoom(&ui->view, &ui->scene) + (steps > 0.0f ? 1 : -1);

        ui->scene.zoom = z < 1 ? 1 : z > 64 ? 64 : z;
        return;
    }
    if (ui->scene.orbit.distance <= 0.0f) {
        jv_camera cam;

        if (!jv_view_camera(&ui->view, &ui->scene.orbit, &cam, NULL, 0))
            return;
        ui->scene.orbit.distance = cam.distance;
    }
    f = f < 0.5f ? 0.5f : f > 2.0f ? 2.0f : f;
    f *= ui->scene.orbit.distance;
    if (f > 1e-3f && cli_takes(f))
        ui->scene.orbit.distance = f;
    else
        say(ui, "the distance would be outside what --distance takes: not changed");
}

void jv_ui_hover(jv_ui *ui, int on, int x, int y)
{
    ui->hover = on;
    ui->hover_x = x;
    ui->hover_y = y;
}

void jv_ui_pin(jv_ui *ui, int x, int y)
{
    ui->pinned = 1;
    ui->pin_x = x;
    ui->pin_y = y;
}

int jv_ui_picked(const jv_ui *ui, int *x, int *y)
{
    if (ui->pinned) {
        *x = ui->pin_x;
        *y = ui->pin_y;
        return 1;
    }
    *x = ui->hover_x;
    *y = ui->hover_y;
    return ui->hover;
}

int jv_ui_face(const jv_ui *ui)
{
    const jv_capture *c = &ui->cap;
    int x, y;
    uint32_t id;

    if (!ui->have_frame || ui->stale || c->ids == NULL || !jv_ui_picked(ui, &x, &y) || x < 0 ||
        y < 0 || x >= c->width || y >= c->height)
        return -1;
    id = c->ids[(size_t)y * (size_t)c->width + (size_t)x];
    if (id == JB_DEBUG_ID_NONE || id > c->count || c->records[id].kind != JB_DEBUG_MESH_FACE)
        return -1;
    return c->records[id].face;
}

/* The value after v in a list (dir 1), or before it (-1), round the end;
   v may lie between two. */
static int step(const int *list, int n, int v, int dir)
{
    int i;

    if (dir > 0) {
        for (i = 0; i < n; ++i)
            if (list[i] > v)
                return list[i];
        return list[0];
    }
    for (i = n - 1; i >= 0; --i)
        if (list[i] < v)
            return list[i];
    return list[n - 1];
}

/* The face at the pixel pinned or under the mouse where it shows no ID (a
   blended face writes none): the face whose ID is there in the same view
   drawn with every material opaque, or -1. */
static int blended_face(jv_ui *ui)
{
    jv_capture c;
    jv_draw d = ui->shown_draw;
    int x, y, f = -1;
    uint32_t id;
    char err[512];

    if (!ui->have_frame || ui->stale || !jv_ui_picked(ui, &x, &y) || x < 0 || y < 0 ||
        x >= ui->cap.width || y >= ui->cap.height)
        return -1;
    d.opaque = 1;
    d.unblend_face = -1;
    if (!jv_view_capture(&ui->view, &ui->shown_scene, &d, &c, err, sizeof err)) {
        say(ui, "%.500s", err);
        return -1;
    }
    if (c.width == ui->cap.width && c.height == ui->cap.height) {
        id = c.ids[(size_t)y * (size_t)c.width + (size_t)x];
        if (id != JB_DEBUG_ID_NONE && id <= c.count && c.records[id].kind == JB_DEBUG_MESH_FACE)
            f = c.records[id].face;
    }
    jv_capture_free(&c);
    return f;
}

static void probe_face(jv_ui *ui, int alone)
{
    int *field = alone ? &ui->draw.only_face : &ui->draw.unblend_face, f;

    if (!mesh(ui)) {
        say(ui, "a texture has no faces");
        return;
    }
    if (*field >= 0) {
        *field = -1;
        return;
    }
    f = jv_ui_face(ui);
    if (f < 0 && !alone && ui->view.blended > 0 && !ui->draw.opaque)
        f = blended_face(ui);
    if (f < 0)
        say(ui, "no mesh face at that pixel");
    else if (!alone && !jv_face_blends(&ui->view, f))
        say(ui, "face %d does not blend", f);
    else if (!alone && !jv_view_can_probe(&ui->view))
        say(ui, "no material slot free for the probe (65536 materials, all used)");
    else
        *field = f;
}

void jv_ui_step(jv_ui *ui, int what, int dir)
{
    static const int subdivisions[] = {0, 8, 16, 32, 64, 128, 256, 512, 1023};
    static const int threads[] = {0, 1, 2, 4, 8, 16};
    int n;

    switch (what) {
    case JV_STEP_SUBDIVISION:
        ui->sw.subdivision = step(subdivisions, 9, ui->sw.subdivision, dir);
        break;
    case JV_STEP_THREADS:
        ui->sw.threads = step(threads, 6, ui->sw.threads, dir);
        break;
    case JV_STEP_PALETTE:
        n = ui->view.palettes;
        if (mesh(ui) || n < 2)
            say(ui, "%s",
                mesh(ui) ? "a mesh has no palette to step" : "the texture has one palette");
        else
            ui->scene.palette = (ui->scene.palette + dir + n) % n;
        break;
    case JV_STEP_CLEAR: {
        const uint32_t clears[] = {ui->cli->scene.clear, JB_RGB(0, 0, 0), JB_RGB(255, 255, 255),
                                   JB_RGB(255, 0, 255)};

        ui->clear_step = (ui->clear_step + dir + 4) % 4;
        ui->scene.clear = clears[ui->clear_step];
        break;
    }
    }
}

int jv_ui_key(jv_ui *ui, int key, int mods)
{
    jv_orbit *o = &ui->scene.orbit;
    jv_switches *sw = &ui->sw;
    const bind *b = NULL;
    int k, n;

    for (k = 0; k < BINDS && b == NULL; ++k)
        if (binds[k].key == key && binds[k].mods == (mods & JV_MOD_SHIFT))
            b = &binds[k];
    if (b == NULL || key == 0)
        return 0;
    switch (b->act) {
    case A_YAW:
        jv_ui_drag(ui, JV_DRAG_ORBIT, (float)b->arg * 12.5f, 0.0f, 1.0f); /* 5 degrees */
        break;
    case A_PITCH:
        jv_ui_drag(ui, JV_DRAG_ORBIT, 0.0f, (float)b->arg * 12.5f, 1.0f);
        break;
    case A_PAN_X:
        jv_ui_drag(ui, JV_DRAG_PAN, -16.0f * (float)b->arg, 0.0f, 1.0f); /* 16 1x pixels */
        break;
    case A_PAN_Y:
        jv_ui_drag(ui, JV_DRAG_PAN, 0.0f, 16.0f * (float)b->arg, 1.0f);
        break;
    case A_CLOSER:
    case A_FARTHER:
        jv_ui_wheel(ui, b->act == A_CLOSER ? 1.0f : -1.0f);
        break;
    case A_TURN_X:
        o->rotate.x = turn(o->rotate.x, 15.0f * (float)b->arg);
        break;
    case A_TURN_Y:
        o->rotate.y = turn(o->rotate.y, 15.0f * (float)b->arg);
        break;
    case A_TURN_Z:
        o->rotate.z = turn(o->rotate.z, 15.0f * (float)b->arg);
        break;
    case A_RESET:
        *o = ui->cli->scene.orbit;
        ui->scene.zoom = ui->cli->scene.zoom;
        break;
    case A_FRAME:
        o->distance = 0.0f;
        o->has_target = 0;
        ui->scene.zoom = 0;
        break;
    case A_SCALE:
        sw->scale = b->arg;
        break;
    case A_DITHER:
        sw->dither = !sw->dither;
        break;
    case A_PRECISE:
        sw->precise = !sw->precise;
        break;
    case A_PERSPECTIVE:
        sw->perspective = !sw->perspective;
        break;
    case A_WIDESCREEN:
        sw->widescreen = !sw->widescreen;
        break;
    case A_SUBDIV:
        jv_ui_step(ui, JV_STEP_SUBDIVISION, b->arg);
        break;
    case A_GEOMETRY:
        sw->geometry = sw->geometry == JB_GEOMETRY_GTE ? JB_GEOMETRY_FLOAT : JB_GEOMETRY_GTE;
        break;
    case A_THREADS:
        jv_ui_step(ui, JV_STEP_THREADS, 1);
        break;
    case A_CONSOLE:
        n = sw->threads;
        jv_switches_default(sw);
        sw->threads = n;
        break;
    case A_BACKEND:
        ui->backend = on_vulkan(ui) ? JV_BACKEND_SOFTWARE : JV_BACKEND_VULKAN;
        break;
    case A_LIGHTS:
        ui->scene.lights = !ui->scene.lights;
        break;
    case A_CLEAR:
        jv_ui_step(ui, JV_STEP_CLEAR, 1);
        break;
    case A_VIEW:
        ui->mode = (ui->mode + 1) % 3;
        break;
    case A_PALETTE:
        jv_ui_step(ui, JV_STEP_PALETTE, b->arg);
        break;
    case A_ALONE:
    case A_UNBLEND:
        probe_face(ui, b->act == A_ALONE);
        break;
    case A_OPAQUE:
        ui->draw.opaque = mesh(ui) && !ui->draw.opaque;
        break;
    case A_NO_PROBES:
        jv_draw_default(&ui->draw);
        break;
    case A_SAVE:
        jv_ui_save(ui, NULL);
        break;
    case A_PANEL:
        ui->panel = !ui->panel;
        break;
    case A_HELP:
        ui->help = !ui->help;
        break;
    case A_ESCAPE:
        if (ui->help)
            ui->help = 0;
        else if (ui->pinned)
            ui->pinned = 0;
        else
            ui->quit = 1;
        break;
    case A_QUIT:
        ui->quit = 1;
        break;
    }
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Drawing */

static int switches_same(const jv_switches *a, const jv_switches *b)
{
    return a->scale == b->scale && a->dither == b->dither && a->precise == b->precise &&
           a->perspective == b->perspective && a->widescreen == b->widescreen &&
           a->subdivision == b->subdivision && a->geometry == b->geometry &&
           a->threads == b->threads;
}

static int vec_same(const jb_vec3 *a, const jb_vec3 *b)
{
    return a->x == b->x && a->y == b->y && a->z == b->z;
}

static int orbit_same(const jv_orbit *a, const jv_orbit *b)
{
    return a->yaw == b->yaw && a->pitch == b->pitch && a->distance == b->distance &&
           a->has_target == b->has_target && (!a->has_target || vec_same(&a->target, &b->target)) &&
           a->fov == b->fov && vec_same(&a->rotate, &b->rotate);
}

static int scene_same(const jv_scene *a, const jv_scene *b)
{
    return a->clear == b->clear && a->lights == b->lights && a->palette == b->palette &&
           a->zoom == b->zoom && orbit_same(&a->orbit, &b->orbit);
}

static int draw_same(const jv_draw *a, const jv_draw *b)
{
    return a->only_face == b->only_face && a->opaque == b->opaque &&
           a->unblend_face == b->unblend_face;
}

int jv_ui_pending(const jv_ui *ui)
{
    return ui->view.jb != NULL &&
           (!ui->have_frame || ui->backend != backend_now(ui) ||
            !switches_same(&ui->sw, &ui->view.on) || !scene_same(&ui->scene, &ui->drawn_scene) ||
            !draw_same(&ui->draw, &ui->drawn_draw) || ui->mode != ui->drawn_mode);
}

/* A new backend: a new context, with the switches asked for; where it
   cannot be made, the one before again. 1, or 0 with none left. */
static int reopen(jv_ui *ui)
{
    int want = ui->backend, before = backend_now(ui);
    char err[512];

    jv_view_close(&ui->view);
    ui->message[0] = '\0';
    if (open_view(ui, 0, err, sizeof err)) {
        if (ui->backend != want) {
            char why[sizeof ui->message];

            /* Vulkan's reason, which open_view left in message. */
            snprintf(why, sizeof why, "%s", ui->message[0] ? ui->message : "no Vulkan here");
            say(ui, "Vulkan asked for; the software backend draws instead: %.400s", why);
        } else {
            say(ui, "a new context: %.400s", jb_backend_name(ui->view.jb));
        }
        return 1;
    }
    say(ui, "no context on %s: %.400s", want == JV_BACKEND_VULKAN ? "Vulkan" : "software", err);
    ui->backend = before;
    if (open_view(ui, 0, err, sizeof err))
        return 1;
    jv_error("no context left: %s", err);
    return 0;
}

/* The image mode shows of cap, into *im. 1, or 0 with message. */
static int make_image(jv_ui *ui, const jv_capture *cap, int mode, jv_image *im)
{
    int ok;

    if (ui->fail_next == JV_UI_FAIL_IMAGE) {
        ui->fail_next = 0;
        say(ui, "no memory for the image (a test's failure)");
        return 0;
    }
    if (mode == JV_SHOW_IDS) {
        ok = jv_ids_image(im, cap);
    } else if (mode == JV_SHOW_BUCKETS) {
        ok = jv_buckets_image(im, cap);
    } else {
        ok = jv_image_alloc(im, cap->width, cap->height, 0);
        if (ok)
            memcpy(im->rgba, cap->rgba, (size_t)im->width * (size_t)im->height * 4);
    }
    if (!ok)
        say(ui, "no memory for the image");
    return ok;
}

/* What the frame's IDs say: inspect's pixel counts, and the draws that
   show no pixel. */
static void count(jv_ui *ui)
{
    const jv_capture *c = &ui->cap;
    unsigned long *px = calloc((size_t)c->count + 1, sizeof *px);
    uint32_t id;

    free(ui->pixels);
    ui->pixels = px;
    ui->px_none = ui->px_console = ui->px_other = ui->px_id = 0;
    ui->unseen = ui->unseen_blended = 0;
    if (px == NULL)
        return;
    jv_capture_pixels(c, px, &ui->px_none, &ui->px_console, &ui->px_other);
    ui->px_id = (unsigned long)c->width * (unsigned long)c->height - ui->px_none - ui->px_console -
                ui->px_other;
    for (id = 1; id <= c->count; ++id)
        if (px[id] == 0) {
            ++ui->unseen;
            ui->unseen_blended += (uint32_t)jv_face_blends(&ui->view, c->records[id].face);
        }
}

int jv_ui_update(jv_ui *ui)
{
    char err[512];
    int draw = !ui->have_frame, scale = ui->view.on.scale, ok = 1;
    jv_capture cap;
    jv_image im;
    double t0 = 0.0;

    if (ui->view.jb == NULL)
        return -1;
    if (ui->backend != backend_now(ui)) {
        if (!reopen(ui))
            return -1;
        draw = 1;
    }
    if (!switches_same(&ui->sw, &ui->view.on)) {
        if (!jv_view_apply(&ui->view, &ui->sw, err, sizeof err)) {
            say(ui, "refused: %.500s", err);
            ui->sw = ui->view.on;
        }
        draw = 1;
    }
    if (ui->view.on.scale != scale) {
        /* The same place in the picture at the new scale; a pin that is
           then outside the frame is dropped. */
        int fw = 0, fh = 0, s2 = ui->view.on.scale;

        jb_frame_size(ui->view.jb, &fw, &fh);
        ui->pin_x = (int)((long)ui->pin_x * s2 / scale);
        ui->pin_y = (int)((long)ui->pin_y * s2 / scale);
        if (ui->pin_x < 0 || ui->pin_y < 0 || ui->pin_x >= fw * s2 || ui->pin_y >= fh * s2)
            ui->pinned = 0;
        ui->hover_x = (int)((long)ui->hover_x * s2 / scale);
        ui->hover_y = (int)((long)ui->hover_y * s2 / scale);
    }
    if (mesh(ui) && (!ui->have_frame || !orbit_same(&ui->scene.orbit, &ui->drawn_scene.orbit)) &&
        !jv_view_camera_check(&ui->view, &ui->scene.orbit, err, sizeof err)) {
        say(ui, "no camera: %.500s", err);
        if (ui->have_frame)
            ui->scene.orbit = ui->shown_scene.orbit;
    }
    draw =
        draw || !scene_same(&ui->scene, &ui->drawn_scene) || !draw_same(&ui->draw, &ui->drawn_draw);
    if (!draw && ui->mode == ui->drawn_mode)
        return 0;
    /* The frame (or the same one again), and its image: committed together
       with what they were drawn with (shown_*), or neither. A failure is
       not tried again until something changes; then the one on show is
       stale (no readout, picking or save) until a frame is drawn afresh:
       a change of view alone draws again too, not the image of the frame
       before, which was drawn with other settings. */
    if (ui->stale)
        draw = 1;
    memset(&cap, 0, sizeof cap);
    memset(&im, 0, sizeof im);
    if (draw) {
        if (ui->clock != NULL)
            t0 = ui->clock();
        if (ui->fail_next == JV_UI_FAIL_CAPTURE) {
            ui->fail_next = 0;
            snprintf(err, sizeof err, "no frame (a test's failure)");
            ok = 0;
        } else {
            ok = jv_view_capture(&ui->view, &ui->scene, &ui->draw, &cap, err, sizeof err);
        }
        if (!ok)
            say(ui, "%.500s", err);
    }
    ok = ok && make_image(ui, draw ? &cap : &ui->cap, ui->mode, &im);
    if (!ok) {
        jv_capture_free(&cap);
        ui->drawn_scene = ui->scene;
        ui->drawn_draw = ui->draw;
        ui->drawn_mode = ui->mode;
        ui->stale = 1;
        if (ui->have_frame)
            return 0;
        jv_error("%s", ui->message);
        return -1;
    }
    if (draw) {
        if (ui->clock != NULL)
            ui->frame_ms = t0 >= 0.0 ? (ui->clock() - t0) * 1000.0 : -1.0;
        jv_capture_free(&ui->cap);
        ui->cap = cap;
        ui->have_frame = 1;
        ++ui->drawn;
        count(ui);
        if (cap.stats.refused > 0) {
            char first[300];

            jv_first_refused(&cap.stats, first, sizeof first);
            say(ui, "%d call%s refused; the first: %s", cap.stats.refused,
                cap.stats.refused == 1 ? "" : "s", first);
        }
    }
    jv_image_free(&ui->image);
    ui->image = im;
    ui->drawn_scene = ui->scene;
    ui->drawn_draw = ui->draw;
    ui->drawn_mode = ui->mode;
    ui->shown_scene = ui->scene;
    ui->shown_draw = ui->draw;
    ui->shown_mode = ui->mode;
    if (draw) {
        ui->shown_sw = ui->view.on;
        ui->shown_vulkan = on_vulkan(ui);
    }
    ui->stale = 0;
    ui->fresh = 1;
    return 1;
}

void jv_ui_readout(const jv_ui *ui, char *out, size_t size)
{
    int x, y;

    out[0] = '\0';
    if (ui->have_frame && !ui->stale && jv_ui_picked(ui, &x, &y))
        jv_at_line(&ui->view, &ui->cap, x, y, out, size);
}

/* ------------------------------------------------------------------------ */
/* Commands */

void jv_args_free(jv_args *a)
{
    int i;

    for (i = 0; i < a->n; ++i)
        free(a->v[i]);
    free(a->v);
    memset(a, 0, sizeof *a);
}

static void push(jv_args *a, const char *fmt, ...)
#if defined(__MINGW_PRINTF_FORMAT)
    __attribute__((format(__MINGW_PRINTF_FORMAT, 2, 3)))
#elif defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

/* One argument more, formatted; a->failed when there is no memory. */
static void push(jv_args *a, const char *fmt, ...)
{
    va_list ap;
    int n;
    char *p;

    if (a->failed)
        return;
    va_start(ap, fmt);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (a->n == a->cap) {
        int cap = a->cap ? a->cap * 2 : 32;
        char **v = n < 0 ? NULL : realloc(a->v, sizeof *v * (size_t)cap);

        if (v == NULL) {
            a->failed = 1;
            return;
        }
        a->v = v;
        a->cap = cap;
    }
    p = n < 0 ? NULL : malloc((size_t)n + 1);
    if (p == NULL) {
        a->failed = 1;
        return;
    }
    va_start(ap, fmt);
    vsnprintf(p, (size_t)n + 1, fmt, ap);
    va_end(ap);
    a->v[a->n++] = p;
}

/* The shortest text that reads back as f (strtod, then float, as the
   options are read) and that the options take (below 1e30 in size): 1, or
   0 for a float no such text gives (nothing else is written instead). */
static int number(float f, char *out, size_t size)
{
    static const double edge = 9.9999999999999986e29; /* the largest double below 1e30 */
    int prec;
    double d;

    if (f > -1e9f && f < 1e9f && f == (float)(long)f) {
        snprintf(out, size, "%ld", (long)f); /* whole: "20", not "2e+01" */
        return 1;
    }
    for (prec = 1; prec <= 17; ++prec) {
        snprintf(out, size, "%.*g", prec, (double)f);
        d = strtod(out, NULL);
        if ((float)d == f && d > -1e30 && d < 1e30)
            return 1;
    }
    /* The float nearest 1e30 is above it, yet the largest double below
       1e30 rounds to it. */
    snprintf(out, size, "%.17g", f < 0.0f ? -edge : edge);
    return (float)strtod(out, NULL) == f;
}

/* Whether the command line can take f back exactly. */
static int cli_takes(float f)
{
    char t[40];

    return number(f, t, sizeof t);
}

static void push_number(jv_args *a, float f)
{
    char n[40];

    if (!number(f, n, sizeof n)) {
        a->failed = a->range = 1;
        return;
    }
    push(a, "%s", n);
}

static void push_vec(jv_args *a, const jb_vec3 *v)
{
    char x[40], y[40], z[40];

    if (!number(v->x, x, sizeof x) || !number(v->y, y, sizeof y) || !number(v->z, z, sizeof z)) {
        a->failed = a->range = 1;
        return;
    }
    push(a, "%s,%s,%s", x, y, z);
}

static void push_files(jv_args *a, const jv_cli *cli)
{
    int i;

    push(a, "%s", cli->input);
    for (i = 0; i < cli->texture_count; ++i)
        push(a, "%s", cli->textures[i]);
}

/* The pixel the readout is of, when it is in the frame (the only one a
   command names). */
static int picked_in_frame(const jv_ui *ui, int *x, int *y)
{
    return jv_ui_picked(ui, x, y) && *x >= 0 && *y >= 0 && *x < ui->cap.width &&
           *y < ui->cap.height;
}

int jv_ui_command(const jv_ui *ui, int inspect, const char *path, jv_args *a)
{
    const jv_cli *cli = ui->cli;
    const jv_switches *sw = &ui->shown_sw;
    const jv_scene *sc = &ui->shown_scene;
    const jv_setup *su = &cli->setup;
    jv_scene start;
    int i, dash = cli->input[0] == '-', x, y;
    uint32_t c = sc->clear;

    memset(a, 0, sizeof *a);
    jv_scene_default(&start);
    /* Files named with a '-' after "--", all of them in order. */
    for (i = 0; i < cli->texture_count; ++i)
        dash |= cli->textures[i][0] == '-';
    push(a, "jb-view");
    push(a, "%s", inspect ? "inspect" : "png");
    if (!dash)
        push_files(a, cli);
    if (sw->scale != 1)
        push(a, "--scale"), push(a, "%d", sw->scale);
    if (sw->dither)
        push(a, "--dither");
    if (sw->perspective)
        push(a, "--perspective");
    if (sw->precise)
        push(a, "--precise");
    if (sw->subdivision > 0)
        push(a, "--subdivision"), push(a, "%d", sw->subdivision);
    if (sw->widescreen)
        push(a, "--widescreen");
    if (sw->geometry == JB_GEOMETRY_FLOAT)
        push(a, "--geometry"), push(a, "float");
    if (sw->threads != 0)
        push(a, "--threads"), push(a, "%d", sw->threads);
    if (ui->shown_vulkan)
        push(a, "--backend"), push(a, "vulkan");
    if (su->width != 320 || su->height != 240)
        push(a, "--size"), push(a, "%dx%d", su->width, su->height);
    if (c != start.clear)
        push(a, "--clear"), push(a, "%02x%02x%02x", (unsigned)(c & 0xff), (unsigned)(c >> 8 & 0xff),
                                 (unsigned)(c >> 16 & 0xff));
    if (su->max_primitives > 0)
        push(a, "--max-primitives"), push(a, "%d", su->max_primitives);
    if (su->ot_size > 0)
        push(a, "--ot-size"), push(a, "%d", su->ot_size);
    if (mesh(ui)) {
        const jv_orbit *o = &sc->orbit;
        const jv_draw *d = &ui->shown_draw;

        if (o->yaw != start.orbit.yaw)
            push(a, "--yaw"), push_number(a, o->yaw);
        if (o->pitch != start.orbit.pitch)
            push(a, "--pitch"), push_number(a, o->pitch);
        if (o->distance > 0.0f)
            push(a, "--distance"), push_number(a, o->distance);
        if (o->has_target)
            push(a, "--target"), push_vec(a, &o->target);
        if (o->fov > 0.0f)
            push(a, "--fov"), push_number(a, o->fov);
        if (o->rotate.x != 0.0f || o->rotate.y != 0.0f || o->rotate.z != 0.0f)
            push(a, "--rotate"), push_vec(a, &o->rotate);
        if (!sc->lights)
            push(a, "--no-lights");
        if (d->only_face >= 0)
            push(a, "--only-face"), push(a, "%d", d->only_face);
        if (d->opaque)
            push(a, "--opaque");
        if (d->unblend_face >= 0)
            push(a, "--unblend-face"), push(a, "%d", d->unblend_face);
    } else {
        if (sc->palette != 0)
            push(a, "--palette"), push(a, "%d", sc->palette);
        if (sc->zoom > 0)
            push(a, "--zoom"), push(a, "%d", sc->zoom);
    }
    if (inspect) {
        if (picked_in_frame(ui, &x, &y))
            push(a, "--at"), push(a, "%d,%d", x, y);
    } else {
        push(a, "%s",
             ui->shown_mode == JV_SHOW_IDS       ? "--ids"
             : ui->shown_mode == JV_SHOW_BUCKETS ? "--buckets"
                                                 : "-o");
        push(a, "%s", path);
    }
    if (dash) {
        push(a, "--");
        push_files(a, cli);
    }
    if (a->failed) {
        int range = a->range;

        jv_args_free(a);
        a->range = range;
    }
    return a->v != NULL;
}

char *jv_args_line(const jv_args *a)
{
    static const char safe[] =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-+=./,:@%";
    size_t size = 1, k;
    char *line, *p;
    int i;

    for (i = 0; i < a->n; ++i)
        size += 3 + 4 * strlen(a->v[i]); /* ' ', the quotes, '\'' for each byte */
    line = p = malloc(size);
    if (line == NULL)
        return NULL;
    for (i = 0; i < a->n; ++i) {
        const char *s = a->v[i];

        if (i > 0)
            *p++ = ' ';
        if (*s != '\0' && strspn(s, safe) == strlen(s)) {
            for (k = 0; s[k]; ++k)
                *p++ = s[k];
            continue;
        }
        *p++ = '\'';
        for (; *s; ++s) {
            if (*s == '\'') {
                memcpy(p, "'\\''", 4);
                p += 4;
            } else {
                *p++ = *s;
            }
        }
        *p++ = '\'';
    }
    *p = '\0';
    return line;
}

/* A command as JSON: {"argv": [...], "line": "..."}, and "argv_hex" where
   an argument is not valid UTF-8 (jv_ui_save). */
static void json_command(FILE *f, const jv_args *a, const char *line)
{
    int i, utf8 = 1;
    const unsigned char *s;

    fputs("{\"argv\": [", f);
    for (i = 0; i < a->n; ++i) {
        fputs(i ? ", " : "", f);
        jv_json_str(f, a->v[i]);
        utf8 &= jv_utf8_valid(a->v[i]);
    }
    fputs("], \"line\": ", f);
    jv_json_str(f, line);
    if (!utf8) {
        fputs(", \"argv_hex\": [", f);
        for (i = 0; i < a->n; ++i) {
            fputs(i ? ", \"" : "\"", f);
            for (s = (const unsigned char *)a->v[i]; *s; ++s)
                fprintf(f, "%02x", *s);
            fputs("\"", f);
        }
        fputs("]", f);
    }
    fputs("}", f);
}

static void json_number(FILE *f, float v)
{
    char n[40];

    /* The save's commands were made first, so every value is one they
       take; the plain value otherwise. */
    if (!number(v, n, sizeof n))
        snprintf(n, sizeof n, "%.9g", (double)v);
    fputs(n, f);
}

static void json_vec(FILE *f, const jb_vec3 *v)
{
    fputs("[", f);
    json_number(f, v->x);
    fputs(", ", f);
    json_number(f, v->y);
    fputs(", ", f);
    json_number(f, v->z);
    fputs("]", f);
}

/* What was on show when it was saved, as one line of JSON: the keys and
   values inspect --json has where it has them. */
static void json_state(const jv_ui *ui, FILE *f, const char *png)
{
    static const char *const views[] = {"colour", "ids", "buckets"};
    const jv_view *v = &ui->view;
    const jv_scene *sc = &ui->shown_scene;
    const jv_capture *cap = &ui->cap;
    jv_cli clear = *ui->cli;
    jv_view shown = *v; /* the switches of the frame on show */
    int x, y;

    clear.scene.clear = sc->clear;
    shown.on = ui->shown_sw;
    fputs("{\"tool\": \"jb-view\", \"version\": ", f);
    jv_json_str(f, jb_version_string());
    fprintf(f, ", \"jb_view_show\": %d, \"png\": ", JV_UI_JSON_VERSION);
    jv_json_str(f, png);
    fprintf(f, ", \"view\": \"%s\", \"input\": ", views[ui->shown_mode]);
    jv_json_input(f, v, ui->cli->input, sc->palette);
    fputs(", \"settings\": ", f);
    jv_json_settings(f, &shown, sc->clear);
    fprintf(f, ", \"threads\": %d, \"lights\": %s, \"probes\": ", ui->shown_sw.threads,
            jv_json_bool(sc->lights));
    jv_json_probes(f, v, &ui->shown_draw);
    fprintf(f, ", \"backend_asked\": \"%s\", \"backend\": ",
            ui->backend_asked == JV_BACKEND_VULKAN ? "vulkan" : "software");
    jv_json_str(f, jb_backend_name(v->jb));
    fprintf(f, ", \"frame\": {\"width\": %d, \"height\": %d}", cap->width, cap->height);
    if (mesh(ui)) {
        const jv_orbit *o = &sc->orbit;
        jv_camera cam;

        fputs(", \"orbit\": {\"yaw\": ", f);
        json_number(f, o->yaw);
        fputs(", \"pitch\": ", f);
        json_number(f, o->pitch);
        fputs(", \"distance\": ", f);
        if (o->distance > 0.0f)
            json_number(f, o->distance);
        else
            fputs("null", f);
        fputs(", \"target\": ", f);
        if (o->has_target)
            json_vec(f, &o->target);
        else
            fputs("null", f);
        fputs(", \"fov\": ", f);
        if (o->fov > 0.0f)
            json_number(f, o->fov);
        else
            fputs("null", f);
        fputs(", \"rotate\": ", f);
        json_vec(f, &o->rotate);
        fputs("}", f);
        if (jv_view_camera(v, o, &cam, NULL, 0)) {
            fputs(", \"camera\": ", f);
            jv_json_camera(f, &cam);
        }
    } else {
        fprintf(f, ", \"zoom\": %d, \"zoom_asked\": %d", jv_view_zoom(v, sc), sc->zoom);
    }
    fputs(", \"stats\": ", f);
    jv_json_stats(f, &cap->stats, ", ");
    fputs(", \"pixels\": ", f);
    jv_json_pixels(f, (unsigned long)cap->width * (unsigned long)cap->height, ui->px_none,
                   ui->px_console, ui->px_other, jv_coloured_pixels(&clear, cap));
    fprintf(f, ", \"pinned\": %s, \"at\": ", jv_json_bool(ui->pinned));
    if (jv_ui_picked(ui, &x, &y) && ui->pixels != NULL)
        jv_json_at(f, v, cap, x, y, ui->pixels, NULL); /* "outside" outside the frame */
    else
        fputs("null", f);
    fputs(", \"commands\": {\"png\": ", f);
    json_command(f, &ui->png_args, ui->png_cmd);
    fputs(", \"inspect\": ", f);
    json_command(f, &ui->inspect_args, ui->inspect_cmd);
    fputs("}}\n", f);
}

/* path with .png (or nothing) replaced by .json, allocated; NULL without
   memory. */
static char *json_path(const char *path)
{
    size_t n = strlen(path);
    char *out;

    if (n >= 4 && strcmp(path + n - 4, ".png") == 0)
        n -= 4;
    out = malloc(n + 6);
    if (out != NULL) {
        memcpy(out, path, n);
        strcpy(out + n, ".json");
    }
    return out;
}

/* The two files a save would write: neither one of the inputs, nor each
   other. 1, or 0 with a message. */
static int destinations_ok(jv_ui *ui, const char *png, const char *json)
{
    const jv_cli *cli = ui->cli;
    const char *both[2];
    int i, k;

    both[0] = png;
    both[1] = json;
    if (jv_same_file(png, json)) {
        say(ui, "%.250s and %.250s are one file: nothing saved", png, json);
        return 0;
    }
    for (k = 0; k < 2; ++k)
        for (i = -1; i < cli->texture_count; ++i) {
            const char *in = i < 0 ? cli->input : cli->textures[i];

            if (jv_same_file(both[k], in)) {
                say(ui, "%.250s is the input %.250s: nothing saved", both[k], in);
                return 0;
            }
        }
    return 1;
}

/* The save's commands for png: 1, or 0 with a message. */
static int make_commands(jv_ui *ui, const char *png)
{
    forget_commands(ui);
    if (jv_ui_command(ui, 0, png, &ui->png_args) && jv_ui_command(ui, 1, NULL, &ui->inspect_args) &&
        (ui->png_cmd = jv_args_line(&ui->png_args)) != NULL &&
        (ui->inspect_cmd = jv_args_line(&ui->inspect_args)) != NULL)
        return 1;
    say(ui, "%s",
        ui->png_args.range || ui->inspect_args.range
            ? "a value is outside what the command line takes: nothing saved (no command "
              "could give it back)"
            : "no memory for the save's commands: nothing saved");
    return 0;
}

static void forget_commands(jv_ui *ui)
{
    jv_args_free(&ui->png_args);
    jv_args_free(&ui->inspect_args);
    free(ui->png_cmd);
    free(ui->inspect_cmd);
    ui->png_cmd = ui->inspect_cmd = NULL;
}

int jv_ui_save(jv_ui *ui, const char *path)
{
    static const char *const what[] = {"colour", "draw IDs", "first-bucket map"};
    char name[1100], text[600], *json = NULL;
    const char *prefix = ui->save_prefix != NULL ? ui->save_prefix : "jb-view-";
    const char *given = path != NULL ? path : ui->cli->out;
    FILE *fj = NULL, *fp;
    int n, taken, ok = 0;

    if (!ui->have_frame || ui->stale) {
        say(ui, "%s",
            ui->have_frame ? "the frame on show is not the one asked for (it failed): "
                             "nothing saved"
                           : "nothing drawn to save");
        return 0;
    }
    /* Both names taken by creating the files anew (jv_create_new), never
       over a file or through a link there, so two viewers never write one
       name: a default name taken first by another is passed over for the
       next N; a given one is refused. Everything else is worked out before
       anything is written. */
    for (n = 1; fj == NULL && n < 100000; ++n) {
        if (given == NULL)
            snprintf(name, sizeof name, "%.1000s%d.png", prefix, n);
        path = given != NULL ? given : name;
        free(json);
        json = json_path(path);
        if (json == NULL) {
            say(ui, "no memory: nothing saved");
            goto done;
        }
        if (!make_commands(ui, path))
            goto done;
        if (!destinations_ok(ui, path, json)) {
            if (given != NULL)
                goto done;
            continue;
        }
        fp = jv_create_new(path, &taken);
        if (fp != NULL) {
            fclose(fp);
            fj = jv_create_new(json, &taken);
            if (fj == NULL)
                remove(path); /* the .png given up with its .json */
        }
        if (fj == NULL && (!taken || given != NULL)) {
            say(ui,
                taken ? "%.400s is there already: not written over, nothing saved (give "
                        "another -o, or remove it)"
                      : "%.400s cannot be made: nothing saved",
                fp == NULL ? path : json);
            goto done;
        }
    }
    if (fj == NULL) {
        say(ui, "no name %.400sN.png free here", prefix);
        goto done;
    }
    if (!jv_write_png(path, &ui->image)) {
        say(ui, "%.400s: cannot write it", path);
        fclose(fj);
        remove(json);
        remove(path);
        goto done;
    }
    json_state(ui, fj, path);
    if (fclose(fj) != 0) {
        say(ui, "%.400s: cannot write it", json);
        remove(json);
        remove(path);
        goto done;
    }
    printf("saved %s: %d x %d, %s (and %s)\n", path, ui->image.width, ui->image.height,
           what[ui->shown_mode], json);
    jv_ui_readout(ui, text, sizeof text);
    if (text[0] != '\0')
        printf("%s\n", text); /* inspect --at's line */
    printf("%s\n%s\n", ui->png_cmd, ui->inspect_cmd);
    json_state(ui, stdout, path);
    fflush(stdout);
    say(ui, "saved %.400s", path);
    ++ui->saves;
    ok = 1;
done:
    if (!ok)
        forget_commands(ui);
    free(json);
    return ok;
}

size_t jv_wrap_line(const char *s, int width, int (*measure)(const char *, void *), void *user,
                    char *line, size_t size)
{
    size_t max = size - 1, n = 0, fit = 0, used;

    /* Whole words while they fit, every scan bounded by the line's size. */
    while (s[n] != '\0' && n < max) {
        size_t e = n;

        while (e < max && s[e] == ' ')
            ++e;
        while (e < max && s[e] != '\0' && s[e] != ' ')
            ++e;
        memcpy(line, s, e);
        line[e] = '\0';
        if (fit > 0 && measure(line, user) > width)
            break;
        fit = n = e;
    }
    memcpy(line, s, fit);
    line[fit] = '\0';
    for (used = fit; s[used] == ' ';)
        ++used;
    return used;
}
