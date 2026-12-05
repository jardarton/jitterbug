/*
 * raylib-settings: first-light's scene (examples/first-light/scene.h)
 * drawn by jitterbug in a raylib window, with a settings menu drawn by
 * raygui over it at the window's own resolution.
 *
 * Each frame jitterbug draws goes to a raylib texture (UpdateTexture; the
 * texture is made again only when the frame's size changes), shown at the
 * largest whole multiple the window holds, nearest-neighbour, centred on
 * black. The scene advances one frame every 1/60 s, whatever the display's
 * rate. The menu changes the context through settings.h: jb_set_* calls
 * where they exist, a new context for a new backend or device.
 *
 * Keys: Tab or Esc opens and closes the menu (the mouse drives it); the
 * window's close button quits.
 *
 *   raylib-settings [--vulkan] [--menu] [--frames N] [--screenshot PATH]
 *   raylib-settings --self-test
 * --vulkan starts on Vulkan (automatic device); --menu starts with the menu
 * open; --frames N quits after N frames, and --screenshot PATH then saves
 * the last one, menu and all (a PNG). --self-test runs every menu path
 * without a window (selftest.c) and exits.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <raylib.h>

#include <raygui.h>
#include <rlgl.h>

#include "selftest.h"
#include "settings.h"

enum { MENU_W = 640, ROW = 32, PAD = 16, LABEL_W = 180 };

/* The frame, as a texture. */
typedef struct view {
    Texture2D tex;
    int w, h;
} view;

static void upload(view *v, const uint8_t *px, int w, int h)
{
    if (v->tex.id != 0 && v->w == w && v->h == h) {
        UpdateTexture(v->tex, px);
        return;
    }
    if (v->tex.id != 0)
        UnloadTexture(v->tex);
    {
        /* jb_frame's bytes are R, G, B, A: raylib's R8G8B8A8. */
        Image img = {(void *)px, w, h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};

        v->tex = LoadTextureFromImage(img);
    }
    SetTextureFilter(v->tex, TEXTURE_FILTER_POINT);
    v->w = w, v->h = h;
}

/* As large as a whole multiple fits, or for a frame larger than the
   window, shrunk to fit; centred, on whole pixels. */
static void show(const view *v)
{
    int sw = GetScreenWidth(), sh = GetScreenHeight(), k, dw, dh;
    Rectangle src = {0, 0, 0, 0}, dst;

    if (v->tex.id == 0)
        return;
    src.width = (float)v->w, src.height = (float)v->h;
    k = sw / v->w < sh / v->h ? sw / v->w : sh / v->h;
    if (k >= 1)
        dw = v->w * k, dh = v->h * k;
    else if (sw * v->h < sh * v->w)
        dw = sw, dh = sw * v->h / v->w;
    else
        dh = sh, dw = sh * v->w / v->h;
    dst.x = (float)((sw - dw) / 2), dst.y = (float)((sh - dh) / 2);
    dst.width = (float)dw, dst.height = (float)dh;
    DrawTexturePro(v->tex, src, dst, (Vector2){0, 0}, 0, WHITE);
}

typedef struct menu {
    int open;
    bool edit_scale, edit_threads;
    rs_settings ui; /* what the menu shows; rs_apply makes it so */
} menu;

static const char *type_name(int type)
{
    switch (type) {
    case JB_VULKAN_TYPE_INTEGRATED: return "integrated";
    case JB_VULKAN_TYPE_DISCRETE: return "discrete";
    case JB_VULKAN_TYPE_VIRTUAL: return "virtual";
    case JB_VULKAN_TYPE_CPU: return "CPU";
    default: return "other";
    }
}

static void check(Rectangle r, const char *text, int *on)
{
    bool b = *on != 0;

    GuiCheckBox(r, text, &b);
    *on = b;
}

static Rectangle rect(float x, float y, float w, float h)
{
    Rectangle r;

    r.x = x, r.y = y, r.width = w, r.height = h;
    return r;
}

/* The menu, drawn and clicked; m->ui changes as it is. v: the frame on
   show. 1 to quit. */
static int draw_menu(menu *m, rs_app *a, const view *v, double frame_ms)
{
    const jb_context *jb = a->scene->jb;
    const int devices = a->device_count, cap = rs_max_scale(a, &m->ui);
    float h = (float)(ROW * (17 + devices) + 3 * PAD), w = MENU_W, x, y, y0, cx, cw;
    char text[512];
    int i, quit = 0, backend = m->ui.backend;

    x = (float)(GetScreenWidth() - MENU_W) / 2, y = (float)(GetScreenHeight() - h) / 2;
    x = x < 0 ? 0 : (float)(int)x, y = y0 = y < 0 ? 0 : (float)(int)y;
    cx = x + PAD + LABEL_W, cw = w - 2 * PAD - LABEL_W;
    DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), Fade(BLACK, 0.4f));
    if (GuiWindowBox(rect(x, y, w, h), "Settings (Tab closes)"))
        m->open = 0;
    y += ROW + PAD;

    /* Backend, then the GPU: Automatic or one of the devices, usable ones
       only; the list is Vulkan's, so it is greyed out on software. */
    GuiLabel(rect(x + PAD, y, LABEL_W, ROW - 4), "Backend");
    GuiToggleGroup(rect(cx, y, cw / 2, ROW - 4), "Software;Vulkan", &backend);
    m->ui.backend = backend;
    y += ROW;
    GuiLabel(rect(x + PAD, y, LABEL_W, ROW - 4), "GPU");
    if (m->ui.backend != RS_VULKAN)
        GuiDisable();
    GuiSetStyle(TOGGLE, TEXT_ALIGNMENT, TEXT_ALIGN_LEFT);
    {
        const jb_vulkan_device *auto_dev = NULL;
        bool on = m->ui.device[0] == 0;

        for (i = 0; i < devices; ++i)
            if (a->devices[i].preferred)
                auto_dev = &a->devices[i];
        snprintf(text, sizeof text, "Automatic (%.26s)",
                 auto_dev ? auto_dev->name
                 : a->devices_result != JB_OK ? "no Vulkan here" : "no usable device");
        GuiToggle(rect(cx, y, cw, ROW - 4), text, &on);
        if (on)
            m->ui.device[0] = 0;
        y += ROW;
    }
    for (i = 0; i < devices; ++i) {
        const jb_vulkan_device *d = &a->devices[i];
        bool on = d->id[0] != 0 && strcmp(m->ui.device, d->id) == 0;
        int disabled = GuiGetState() == STATE_DISABLED;

        if (d->usable)
            snprintf(text, sizeof text, "%.30s, %s", d->name, type_name(d->type));
        else
            snprintf(text, sizeof text, "%.18s: no %s", d->name, d->unusable);
        if (!d->usable)
            GuiDisable();
        GuiToggle(rect(cx, y, cw, ROW - 4), text, &on);
        if (on && d->usable)
            snprintf(m->ui.device, sizeof m->ui.device, "%s", d->id);
        if (!disabled)
            GuiEnable();
        y += ROW;
    }
    GuiSetStyle(TOGGLE, TEXT_ALIGNMENT, TEXT_ALIGN_CENTER);
    GuiEnable();

    /* Scale (capped by the device), threads (the software backend's). */
    if (m->ui.sw.scale > cap)
        m->ui.sw.scale = cap;
    GuiLabel(rect(x + PAD, y, LABEL_W, ROW - 4), "Internal scale");
    if (GuiSpinner(rect(cx, y, 140, ROW - 4), NULL, &m->ui.sw.scale, 1, cap, m->edit_scale))
        m->edit_scale = !m->edit_scale;
    snprintf(text, sizeof text, "x  (up to %dx)", cap);
    GuiLabel(rect(cx + 150, y, cw - 150, ROW - 4), text);
    y += ROW;
    GuiLabel(rect(x + PAD, y, LABEL_W, ROW - 4), "Threads");
    if (a->on_vulkan)
        GuiDisable();
    if (GuiSpinner(rect(cx, y, 140, ROW - 4), NULL, &m->ui.threads, 0, RS_MAX_THREADS,
                   m->edit_threads))
        m->edit_threads = !m->edit_threads;
    GuiLabel(rect(cx + 150, y, cw - 150, ROW - 4),
             a->on_vulkan ? "(software only)" : "(0: one per CPU)");
    GuiEnable();
    y += ROW;

    /* The drawing switches, each a jb_set_* call. */
    GuiLabel(rect(x + PAD, y, LABEL_W, ROW - 4), "Switches");
    check(rect(cx, y + 4, 20, 20), "Dithering", &m->ui.sw.dither);
    y += ROW;
    check(rect(cx, y + 4, 20, 20), "Precise vertices (above 1x)", &m->ui.sw.precise);
    y += ROW;
    check(rect(cx, y + 4, 20, 20), "Perspective-correct textures", &m->ui.sw.perspective);
    y += ROW;
    check(rect(cx, y + 4, 20, 20), "CLUT cache", &m->ui.sw.clut_cache);
    y += ROW;
    check(rect(cx, y + 4, 20, 20), "Widescreen (16:9)", &m->ui.sw.widescreen);
    y += ROW;
    GuiLabel(rect(x + PAD, y, LABEL_W, ROW - 4), "Geometry");
    GuiToggleGroup(rect(cx, y, cw / 2, ROW - 4), "GTE;Float", &m->ui.sw.geometry);
    y += ROW;

    if (GuiButton(rect(cx, y, cw / 3 - 8, ROW - 4), "Rescan"))
        rs_list_devices(a);
    if (GuiButton(rect(cx + cw / 3, y, cw / 3 - 8, ROW - 4), "Console")) {
        rs_settings c;

        rs_settings_console(&c);
        c.backend = m->ui.backend, c.threads = m->ui.threads;
        memcpy(c.device, m->ui.device, sizeof c.device);
        m->ui = c;
    }
    if (GuiButton(rect(cx + 2 * cw / 3, y, cw / 3, ROW - 4), "Quit"))
        quit = 1;
    y += ROW + PAD / 2;

    /* Where it draws, and how fast. */
    GuiLine(rect(x + PAD, y, w - 2 * PAD, 8), NULL);
    y += 12;
    GuiLabel(rect(x + PAD, y, w - 2 * PAD, ROW - 4), jb_backend_name(jb));
    y += ROW - 4;
    if (a->on_vulkan)
        snprintf(text, sizeof text, "device %d, %s, id %.8s..., up to %dx", a->on.index,
                 type_name(a->on.type), a->on.id, a->on.max_scale);
    else if (a->now.threads == 0)
        snprintf(text, sizeof text, "the CPU, a thread per CPU");
    else
        snprintf(text, sizeof text, "the CPU, %d thread(s)", a->now.threads);
    GuiLabel(rect(x + PAD, y, w - 2 * PAD, ROW - 4), text);
    y += ROW - 4;
    snprintf(text, sizeof text, "%d x %d at %dx: %d x %d pixels, %.2f ms a frame",
             v->w / a->now.sw.scale, v->h / a->now.sw.scale, a->now.sw.scale, v->w, v->h,
             frame_ms);
    GuiLabel(rect(x + PAD, y, w - 2 * PAD, ROW - 4), text);
    y += ROW - 4;
    if (a->message[0]) {
        GuiSetStyle(DEFAULT, TEXT_WRAP_MODE, TEXT_WRAP_WORD);
        GuiSetStyle(DEFAULT, TEXT_ALIGNMENT_VERTICAL, TEXT_ALIGN_TOP);
        GuiSetStyle(LABEL, TEXT_COLOR_NORMAL, ColorToInt(MAROON));
        BeginScissorMode((int)x, (int)y, (int)w, (int)(y0 + h - y));
        GuiLabel(rect(x + PAD, y, w - 2 * PAD, 2 * ROW), a->message);
        EndScissorMode();
        GuiSetStyle(LABEL, TEXT_COLOR_NORMAL, GuiGetStyle(DEFAULT, TEXT_COLOR_NORMAL));
        GuiSetStyle(DEFAULT, TEXT_ALIGNMENT_VERTICAL, TEXT_ALIGN_MIDDLE);
        GuiSetStyle(DEFAULT, TEXT_WRAP_MODE, TEXT_WRAP_NONE);
    }
    return quit;
}

int main(int argc, char **argv)
{
    static rs_app app; /* its scenes point into themselves: it stays here */
    const double step = 1.0 / 60;
    rs_settings start;
    menu m;
    view v;
    const char *shot = NULL;
    double last, acc = 0, frame_ms = 0, hint_until;
    unsigned frame = 0, drawn = 0, max_frames = 0;
    int i, quit = 0, redraw = 1;

    rs_settings_console(&start);
    memset(&m, 0, sizeof m);
    memset(&v, 0, sizeof v);
    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--self-test") == 0 && argc == 2)
            return rs_self_test();
        else if (strcmp(argv[i], "--vulkan") == 0)
            start.backend = RS_VULKAN;
        else if (strcmp(argv[i], "--menu") == 0)
            m.open = 1;
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc)
            max_frames = (unsigned)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc)
            shot = argv[++i];
        else {
            fprintf(stderr, "usage: raylib-settings [--vulkan] [--menu] [--frames N] "
                            "[--screenshot PATH]\n       raylib-settings --self-test\n");
            return 2;
        }
    }

    app.log_stderr = 1;
    if (rs_start(&app, &start) != JB_OK) {
        fprintf(stderr, "raylib-settings: %s\n", app.message);
        return 1;
    }
    if (app.message[0])
        fprintf(stderr, "raylib-settings: %s\n", app.message);
    m.ui = app.now;

    SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_VSYNC_HINT);
    InitWindow(320 * 3, 240 * 3, "raylib-settings");
    if (!IsWindowReady()) {
        rs_stop(&app);
        return 1;
    }
    SetWindowMinSize(320, 240);
    SetExitKey(KEY_NULL); /* Esc is the menu's */
    SetTargetFPS(240);    /* a bound where vsync is not to be had */
    GuiSetStyle(DEFAULT, TEXT_SIZE, 20);
    GuiSetStyle(DEFAULT, TEXT_SPACING, 2);
    last = GetTime();
    hint_until = last + 5;

    while (!quit && !WindowShouldClose()) {
        double now = GetTime();

        if (IsKeyPressed(KEY_TAB) || IsKeyPressed(KEY_ESCAPE)) {
            m.open = !m.open;
            if (m.open)
                rs_list_devices(&app), m.ui = app.now;
            m.edit_scale = m.edit_threads = 0;
        }

        /* One scene frame each 1/60 s, at most four at once. */
        acc += now - last;
        last = now;
        if (acc > 4 * step)
            acc = 4 * step;
        for (; acc >= step; acc -= step)
            ++frame, redraw = 1;
        if (redraw) {
            double t0 = GetTime();
            const uint8_t *px;
            int w, h;

            if (fl_scene_draw(app.scene, frame) != JB_OK)
                fprintf(stderr, "raylib-settings: frame %u: %s\n", frame,
                        jb_error_string(app.scene->jb));
            if ((px = fl_scene_frame(app.scene, &w, &h)) != NULL)
                upload(&v, px, w, h);
            frame_ms = frame_ms * 0.9 + (GetTime() - t0) * 1000 * 0.1;
            redraw = 0;
        }

        BeginDrawing();
        ClearBackground(BLACK);
        show(&v);
        if (m.open)
            quit = draw_menu(&m, &app, &v, frame_ms);
        else if (now < hint_until)
            DrawText("Tab: settings", 8, GetScreenHeight() - 28, 20, LIGHTGRAY);
        if (max_frames != 0 && ++drawn == max_frames) {
            quit = 1;
            if (shot != NULL) {
                Image img;

                rlDrawRenderBatchActive(); /* what is drawn so far, to read */
                img = LoadImageFromScreen();

                if (!ExportImage(img, shot))
                    fprintf(stderr, "raylib-settings: cannot write %s\n", shot);
                UnloadImage(img);
            }
        }
        EndDrawing();

        /* What the menu changed reaches the context between frames; it
           shows what the context then has (a refusal puts it back). */
        if (m.open && rs_apply(&app, &m.ui) != JB_OK)
            fprintf(stderr, "raylib-settings: %s\n", app.message);
        if (m.open)
            m.ui = app.now;
    }

    if (v.tex.id != 0)
        UnloadTexture(v.tex);
    CloseWindow();
    rs_stop(&app);
    return 0;
}
