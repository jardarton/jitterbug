/*
 * raylib-settings: first-light's scene (examples/first-light/scene.h)
 * drawn by jitterbug in a raylib window, with a settings menu drawn by
 * raygui over it at the window's own resolution.
 *
 * Each frame jitterbug draws goes to a raylib texture (UpdateTexture; a
 * new texture only when the frame's size changes, the old one kept until
 * the new one exists), shown at the largest whole multiple the window
 * holds, nearest-neighbour, centred on black. The scene advances one frame
 * every 1/60 s, whatever the display's rate. The menu changes the context
 * through settings.h: jb_set_* calls where they exist, a new context for a
 * new backend or device. A frame that fails is not shown (the last good
 * one stays) and the menu says why.
 *
 * Keys: Tab or Esc opens and closes the menu (the mouse drives it, the
 * wheel scrolls it where the window is too small for it); the window's
 * close button quits.
 *
 *   raylib-settings [--vulkan] [--menu] [--frames N] [--screenshot PATH]
 *   raylib-settings --self-test [--require-vulkan]
 * --vulkan starts on Vulkan (automatic device); --menu starts with the menu
 * open; --frames N quits after N frames, and --screenshot PATH then saves
 * the last one, menu and all (a PNG). --self-test tests the settings layer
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

/* The frame, as a texture. */
typedef struct view {
    Texture2D tex;
    int w, h;
    char error[128]; /* why the last frame could not be uploaded, or "" */
} view;

/* Copies the frame's bytes into the texture. A new size needs a new
   texture: the old one stays (and is shown) until the new one exists. */
static void upload(view *v, const uint8_t *px, int w, int h)
{
    /* jb_frame's bytes are R, G, B, A: raylib's R8G8B8A8. */
    Image img = {(void *)px, w, h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
    Texture2D t;

    if (v->tex.id != 0 && v->w == w && v->h == h) {
        UpdateTexture(v->tex, px);
        v->error[0] = 0;
        return;
    }
    t = LoadTextureFromImage(img);
    if (t.id == 0) {
        snprintf(v->error, sizeof v->error, "cannot make a %d x %d texture", w, h);
        return;
    }
    SetTextureFilter(t, TEXTURE_FILTER_POINT);
    if (v->tex.id != 0)
        UnloadTexture(v->tex);
    v->tex = t, v->w = w, v->h = h;
    v->error[0] = 0;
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
    rs_settings ui; /* what the menu shows; rs_apply makes it so */
    /* The spinners' values while typed into: they reach ui only when the
       edit ends (Enter, or a click elsewhere), clamped, never half-typed
       (an empty box is 0). */
    bool edit_scale, edit_threads;
    int scale_draft, threads_draft;
    int retry; /* make the selection again (Retry, or its row clicked) */
    Vector2 scroll;
    float content_h; /* the content's height, as last drawn */
} menu;

/* The menu's measures, at u = 1 (a small window) or 2. */
typedef struct layout {
    int u;
    float row, pad, x, y, w, cx, cw; /* row height; left, top, width; controls' column */
    char hover[512];                 /* the full text of what the mouse is over, or "" */
    int in_view;                     /* the mouse is over the menu's content */
} layout;

static Rectangle rect(float x, float y, float w, float h)
{
    Rectangle r;

    r.x = x, r.y = y, r.width = w, r.height = h;
    return r;
}

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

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

/* text, then suffix, in buf: text cut with "..." where both would be
   wider than width at the menu's font (cut between UTF-8 characters). */
static const char *fit(char *buf, size_t size, const char *text, const char *suffix, float width)
{
    size_t len = strlen(text), n = len;

    for (;;) {
        snprintf(buf, size, "%.*s%s%s", (int)n, text, n < len ? "..." : "", suffix);
        if (n == 0 || GuiGetTextWidth(buf) <= width)
            return buf;
        do
            --n;
        while (n > 0 && ((unsigned char)text[n] & 0xc0) == 0x80);
    }
}

/* The full text for the hover box, when the mouse is over r. */
static void hover(layout *l, Rectangle r, const char *text)
{
    if (l->in_view && CheckCollisionPointRec(GetMousePosition(), r))
        snprintf(l->hover, sizeof l->hover, "%s", text);
}

static void label(layout *l, const char *text)
{
    GuiLabel(rect(l->x, l->y, l->cx - l->x, l->row), text);
}

/* A line of text across the menu, cut to fit; the full text on hover. */
static void line(layout *l, const char *text)
{
    char buf[512];
    Rectangle r = rect(l->x, l->y, l->w, l->row);

    GuiLabel(r, fit(buf, sizeof buf, text, "", l->w - 4 * l->u));
    hover(l, r, text);
    l->y += l->row;
}

/* Wrapped text across the menu, in a colour. */
static void para(layout *l, const char *text, Color color)
{
    /* raygui advances a wrapped line by the text's size and the spacing;
       a line more than the width needs, for the words wrapping early. */
    float lh = (float)(GuiGetStyle(DEFAULT, TEXT_SIZE) + GuiGetStyle(DEFAULT, TEXT_LINE_SPACING));
    int lines = GuiGetTextWidth(text) / (int)(l->w - 8 * l->u) + 2;

    GuiSetStyle(DEFAULT, TEXT_WRAP_MODE, TEXT_WRAP_WORD);
    GuiSetStyle(DEFAULT, TEXT_ALIGNMENT_VERTICAL, TEXT_ALIGN_TOP);
    GuiSetStyle(LABEL, TEXT_COLOR_NORMAL, ColorToInt(color));
    GuiLabel(rect(l->x, l->y, l->w, lines * lh + 4 * l->u), text);
    GuiSetStyle(LABEL, TEXT_COLOR_NORMAL, GuiGetStyle(DEFAULT, TEXT_COLOR_NORMAL));
    GuiSetStyle(DEFAULT, TEXT_ALIGNMENT_VERTICAL, TEXT_ALIGN_MIDDLE);
    GuiSetStyle(DEFAULT, TEXT_WRAP_MODE, TEXT_WRAP_NONE);
    l->y += lines * lh + 6 * l->u;
}

static void check(layout *l, const char *text, int *on)
{
    bool b = *on != 0;
    float box = 10.0f * l->u;

    GuiCheckBox(rect(l->cx, l->y + (l->row - box) / 2, box, box), text, &b);
    *on = b;
    l->y += l->row;
}

/* One row of the GPU list: a toggle, selected when on; clicked, it
   selects (returns 1). disabled: greyed out, not clickable. */
static int gpu_row(layout *l, const char *text, const char *suffix, const char *full, int on,
                   int disabled)
{
    char buf[512];
    Rectangle r = rect(l->cx, l->y, l->cw, l->row - 2 * l->u);
    bool b = on != 0;
    int was = GuiGetState(), clicked;

    if (disabled)
        GuiDisable();
    clicked = GuiToggle(r, fit(buf, sizeof buf, text, suffix, l->cw - 12 * l->u), &b) != 0;
    GuiSetState(was);
    hover(l, r, full);
    l->y += l->row;
    return clicked && !disabled;
}

/* The GPU list: Automatic, the devices listed, the selection where the
   list does not have it, and how many the list left out. */
static void gpu_list(layout *l, menu *m, rs_app *a)
{
    const char *env = getenv("JB_VULKAN_DEVICE");
    const jb_vulkan_device *sel;
    char text[512], full[512];
    int i, state = rs_device_state(a, &m->ui, &sel), here;
    /* The context is on the selection: clicking it again does nothing;
       otherwise (a fallback, a lost device) it tries it again. */
    int on_it = a->on_vulkan && m->ui.backend == RS_VULKAN &&
                strcmp(a->now.device, m->ui.device) == 0;

    if (a->devices_result != JB_OK)
        snprintf(text, sizeof text, "Automatic: no Vulkan here");
    else if (env != NULL && env[0])
        snprintf(text, sizeof text, "Automatic: JB_VULKAN_DEVICE=%s", env);
    else
        snprintf(text, sizeof text, "Automatic: Vulkan's default");
    snprintf(full, sizeof full,
             "jb_config.backend_device NULL: jitterbug chooses (a discrete GPU first),\n"
             "or JB_VULKAN_DEVICE where it is set");
    if (gpu_row(l, text, "", full, state == RS_DEVICE_AUTO, 0)) {
        if (state == RS_DEVICE_AUTO && !on_it)
            m->retry = 1;
        m->ui.device[0] = 0;
    }
    for (i = 0; i < a->device_count; ++i) {
        const jb_vulkan_device *d = &a->devices[i];
        char suffix[64];
        int selected = sel == d;

        here = a->on_vulkan && strcmp(a->on.id, d->id) == 0;
        if (d->usable)
            snprintf(suffix, sizeof suffix, ", %s%s", type_name(d->type), here ? " (in use)" : "");
        else
            snprintf(suffix, sizeof suffix, ": no %s", d->unusable);
        if (d->usable)
            snprintf(full, sizeof full, "%s\nindex %d, %s, id %s\nscales up to %dx%s", d->name,
                     d->index, type_name(d->type), d->id, d->max_scale,
                     d->preferred ? "; jitterbug's own choice where nothing names one" : "");
        else
            snprintf(full, sizeof full, "%s\nindex %d, %s, id %s\nunusable: no %s", d->name,
                     d->index, type_name(d->type), d->id[0] ? d->id : "(none)", d->unusable);
        if (gpu_row(l, d->name, suffix, full, selected, !d->usable && !selected)) {
            if (selected && !on_it)
                m->retry = 1;
            snprintf(m->ui.device, sizeof m->ui.device, "%s", d->id);
        }
    }
    if (state == RS_DEVICE_MISSING) {
        snprintf(text, sizeof text, "%.8s... not found: Rescan, Retry", m->ui.device);
        snprintf(full, sizeof full, "The device selected, id %s,\nis not in the list now",
                 m->ui.device);
        if (gpu_row(l, text, "", full, 1, 0) && !on_it)
            m->retry = 1;
    }
    if (a->device_total > a->device_count) {
        snprintf(text, sizeof text, "(%d more devices not listed)",
                 a->device_total - a->device_count);
        GuiLabel(rect(l->cx, l->y, l->cw, l->row), text);
        l->y += l->row;
    }
}

/* The menu, drawn and clicked; m->ui changes as it is. v: the frame on
   show. 1 to quit. */
static int draw_menu(menu *m, rs_app *a, const view *v, double frame_ms)
{
    const int sw = GetScreenWidth(), sh = GetScreenHeight(), u = sw >= 700 && sh >= 560 ? 2 : 1;
    const float sbw = (float)GuiGetStyle(LISTVIEW, SCROLLBAR_WIDTH);
    const float bw = (float)GuiGetStyle(DEFAULT, BORDER_WIDTH);
    const float title = RAYGUI_WINDOWBOX_STATUSBAR_HEIGHT; /* the scroll panel's title bar */
    float pw = (float)(320 * u), ph = m->content_h + title + 2 * bw + 2, ox, oy, half;
    Rectangle panel, content, viewr;
    static layout l; /* static: its hover text is large */
    char text[512];
    int quit = 0, backend = m->ui.backend, cap;

    GuiSetStyle(DEFAULT, TEXT_SIZE, 10 * u);
    GuiSetStyle(DEFAULT, TEXT_SPACING, u);
    GuiSetStyle(DEFAULT, TEXT_LINE_SPACING, 3 * u);
    pw = pw > sw ? (float)sw : pw;
    ph = ph > sh ? (float)sh : ph;
    panel = rect((float)(int)((sw - pw) / 2), (float)(int)((sh - ph) / 2), pw, ph);
    /* As wide as the panel less a scrollbar, so it never scrolls sideways. */
    content = rect(0, 0, pw - 2 * bw - sbw, m->content_h);
    DrawRectangle(0, 0, sw, sh, Fade(BLACK, 0.4f));
    GuiScrollPanel(panel, "Settings (Tab closes)", content, &m->scroll, &viewr);
    ox = viewr.x - bw + m->scroll.x, oy = viewr.y - bw + m->scroll.y;

    memset(&l, 0, sizeof l);
    l.u = u, l.row = 16.0f * u, l.pad = 6.0f * u;
    l.x = ox + l.pad, l.y = oy + l.pad, l.w = content.width - 2 * l.pad;
    l.cx = l.x + 86 * u, l.cw = l.x + l.w - l.cx;
    half = (l.cw - 2 * u) / 2;
    l.in_view = CheckCollisionPointRec(GetMousePosition(), viewr);
    /* Controls scrolled out of view are drawn clipped, and must not take
       clicks meant for the title bar or the scrollbar over them. */
    if (!l.in_view)
        GuiLock();
    BeginScissorMode((int)viewr.x, (int)viewr.y, (int)viewr.width, (int)viewr.height);

    label(&l, "Backend");
    GuiToggleGroup(rect(l.cx, l.y, half, l.row - 2 * u), "Software;Vulkan", &backend);
    m->ui.backend = backend;
    l.y += l.row;
    /* The GPU list is Vulkan's: greyed out on software. */
    label(&l, "GPU");
    if (m->ui.backend != RS_VULKAN)
        GuiDisable();
    GuiSetStyle(TOGGLE, TEXT_ALIGNMENT, TEXT_ALIGN_LEFT);
    gpu_list(&l, m, a);
    GuiSetStyle(TOGGLE, TEXT_ALIGNMENT, TEXT_ALIGN_CENTER);
    GuiEnable();

    /* The scale, capped by the device now selected; the threads asked of
       the software backend (Vulkan has none to ask for). */
    cap = rs_max_scale(a, &m->ui);
    if (!m->edit_scale)
        m->scale_draft = m->ui.sw.scale;
    label(&l, "Internal scale");
    if (GuiSpinner(rect(l.cx, l.y, 70.0f * u, l.row - 2 * u), NULL, &m->scale_draft, 1, cap,
                   m->edit_scale))
        m->edit_scale = !m->edit_scale;
    if (!m->edit_scale)
        m->ui.sw.scale = clampi(m->scale_draft, 1, cap);
    snprintf(text, sizeof text, "x (up to %dx)", cap);
    GuiLabel(rect(l.cx + 74.0f * u, l.y, l.cw - 74.0f * u, l.row), text);
    l.y += l.row;
    if (!m->edit_threads)
        m->threads_draft = m->ui.threads;
    label(&l, "Threads");
    if (a->on_vulkan)
        GuiDisable();
    if (GuiSpinner(rect(l.cx, l.y, 70.0f * u, l.row - 2 * u), NULL, &m->threads_draft, 0,
                   RS_MAX_THREADS, m->edit_threads))
        m->edit_threads = !m->edit_threads;
    if (!m->edit_threads)
        m->ui.threads = clampi(m->threads_draft, 0, RS_MAX_THREADS);
    GuiLabel(rect(l.cx + 74.0f * u, l.y, l.cw - 74.0f * u, l.row),
             a->on_vulkan ? "requested (software only)" : "requested (0: one per CPU)");
    GuiEnable();
    l.y += l.row;

    /* The drawing switches, each a jb_set_* call. */
    label(&l, "Switches");
    check(&l, "Dithering", &m->ui.sw.dither);
    check(&l, "Precise vertices (above 1x)", &m->ui.sw.precise);
    check(&l, "Perspective-correct textures", &m->ui.sw.perspective);
    check(&l, "CLUT cache", &m->ui.sw.clut_cache);
    check(&l, "Widescreen (16:9)", &m->ui.sw.widescreen);
    check(&l, "Subdivision (faces over 32 px)", &m->ui.subdivide);
    label(&l, "Geometry");
    GuiToggleGroup(rect(l.cx, l.y, half, l.row - 2 * u), "GTE;Float", &m->ui.sw.geometry);
    l.y += l.row + l.pad / 2;

    if (GuiButton(rect(l.cx, l.y, half, l.row - 2 * u), "Rescan GPUs"))
        rs_list_devices(a);
    if (m->ui.backend != RS_VULKAN)
        GuiDisable();
    if (GuiButton(rect(l.cx + half + 2 * u, l.y, half, l.row - 2 * u), "Retry"))
        m->retry = 1;
    GuiEnable();
    l.y += l.row;
    if (GuiButton(rect(l.cx, l.y, half, l.row - 2 * u), "Console switches")) {
        rs_settings c;

        rs_settings_console(&c);
        c.backend = m->ui.backend, c.threads = m->ui.threads;
        memcpy(c.device, m->ui.device, sizeof c.device);
        m->ui = c;
    }
    if (GuiButton(rect(l.cx + half + 2 * u, l.y, half, l.row - 2 * u), "Quit"))
        quit = 1;
    l.y += l.row + l.pad;

    /* Where it draws, and how fast; then what went wrong. */
    GuiLine(rect(l.x, l.y, l.w, 4.0f * u), NULL);
    l.y += 6.0f * u;
    line(&l, jb_backend_name(a->scene->jb));
    if (a->on_vulkan) {
        snprintf(text, sizeof text, "device %d, %s, up to %dx, id %s", a->on.index,
                 type_name(a->on.type), a->on.max_scale, a->on.id);
    } else if (a->now.threads == 0) {
        snprintf(text, sizeof text, "on the CPU, threads requested: one per CPU");
    } else {
        snprintf(text, sizeof text, "on the CPU, threads requested: %d", a->now.threads);
    }
    line(&l, text);
    snprintf(text, sizeof text, "%d x %d pixels at %dx, %.2f ms a frame", v->w, v->h,
             a->now.sw.scale, frame_ms);
    line(&l, text);
    if (a->fallback[0])
        para(&l, a->fallback, ORANGE);
    if (a->message[0])
        para(&l, a->message, MAROON);
    if (a->frame_error[0])
        para(&l, a->frame_error, RED);
    if (v->error[0])
        para(&l, v->error, RED);

    EndScissorMode();
    GuiUnlock();
    m->content_h = l.y - oy + l.pad;

    /* The full text of what the mouse is over, above everything. */
    if (l.hover[0] && !m->edit_scale && !m->edit_threads) {
        float size = (float)GuiGetStyle(DEFAULT, TEXT_SIZE);
        Vector2 t = MeasureTextEx(GuiGetFont(), l.hover, size, (float)u), p = GetMousePosition();
        Rectangle box = rect(p.x + 12, p.y + 12, t.x + 12.0f * u, t.y + 8.0f * u);

        box.x = box.x + box.width > sw ? sw - box.width : box.x;
        box.y = box.y + box.height > sh ? p.y - box.height - 4 : box.y;
        box.x = box.x < 0 ? 0 : box.x, box.y = box.y < 0 ? 0 : box.y;
        DrawRectangleRec(box, GetColor((unsigned)GuiGetStyle(DEFAULT, BACKGROUND_COLOR)));
        DrawRectangleLinesEx(box, 1, GetColor((unsigned)GuiGetStyle(DEFAULT, LINE_COLOR)));
        DrawTextEx(GuiGetFont(), l.hover, (Vector2){box.x + 6.0f * u, box.y + 4.0f * u}, size,
                   (float)u, GetColor((unsigned)GuiGetStyle(LABEL, TEXT_COLOR_NORMAL)));
    }
    return quit;
}

int main(int argc, char **argv)
{
    static rs_app app; /* its scenes must not move (settings.h): it stays here */
    const double step = 1.0 / 60;
    rs_settings start;
    menu m;
    view v;
    const char *shot = NULL;
    char reported[256] = "";
    double last, acc = 0, frame_ms = 0, hint_until;
    unsigned frame = 0, drawn = 0, max_frames = 0;
    int i, quit = 0, redraw = 1;

    rs_settings_console(&start);
    memset(&m, 0, sizeof m);
    memset(&v, 0, sizeof v);
    m.content_h = 1000; /* until it is first drawn */
    if (argc >= 2 && strcmp(argv[1], "--self-test") == 0) {
        if (argc == 2 || (argc == 3 && strcmp(argv[2], "--require-vulkan") == 0))
            return rs_self_test(argc == 3);
        argc = 0; /* the usage, below */
    }
    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--vulkan") == 0)
            start.backend = RS_VULKAN;
        else if (strcmp(argv[i], "--menu") == 0)
            m.open = 1;
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc)
            max_frames = (unsigned)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc)
            shot = argv[++i];
        else
            break;
    }
    if (i < argc || argc == 0) {
        fprintf(stderr, "usage: raylib-settings [--vulkan] [--menu] [--frames N] "
                        "[--screenshot PATH]\n"
                        "       raylib-settings --self-test [--require-vulkan]\n");
        return 2;
    }

    app.log_stderr = 1;
    if (rs_start(&app, &start) != JB_OK) {
        fprintf(stderr, "raylib-settings: %s\n", app.message);
        return 1;
    }
    if (app.fallback[0])
        fprintf(stderr, "raylib-settings: %s\n", app.fallback);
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
    last = GetTime();
    hint_until = last + 5;

    while (!quit && !WindowShouldClose()) {
        double now = GetTime();

        if (IsKeyPressed(KEY_TAB) || IsKeyPressed(KEY_ESCAPE)) {
            m.open = !m.open;
            if (m.open)
                rs_list_devices(&app), m.ui = app.now;
            m.edit_scale = m.edit_threads = 0; /* a half-typed value is dropped */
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

            /* A frame that failed is not shown: the last good one stays. */
            if (rs_draw(&app, frame, &px, NULL, &w, &h) == JB_OK)
                upload(&v, px, w, h);
            frame_ms = frame_ms * 0.9 + (GetTime() - t0) * 1000 * 0.1;
            redraw = 0;
            /* The menu shows a failure; stderr gets it once, not each frame. */
            if (strcmp(reported, app.frame_error) != 0) {
                if (app.frame_error[0])
                    fprintf(stderr, "raylib-settings: %s\n", app.frame_error);
                snprintf(reported, sizeof reported, "%s", app.frame_error);
            }
        }

        BeginDrawing();
        ClearBackground(BLACK);
        show(&v);
        if (m.open) {
            quit = draw_menu(&m, &app, &v, frame_ms);
        } else if (app.frame_error[0] || v.error[0]) {
            DrawText("A frame failed: Tab for why", 8, GetScreenHeight() - 28, 20, RED);
        } else if (app.fallback[0]) {
            DrawText("Vulkan not used: Tab for why", 8, GetScreenHeight() - 28, 20, ORANGE);
        } else if (now < hint_until) {
            DrawText("Tab: settings", 8, GetScreenHeight() - 28, 20, LIGHTGRAY);
        }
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

        /* What the menu changed reaches the context between frames. The
           frame's bytes (jb_frame's) belong to the context: a new backend
           or device frees it and a new scale reallocates them, so they
           were copied into the texture above, before any change, and are
           not kept. The menu then shows what the context has (a refusal
           puts a control back; a->message says why). */
        if (m.open) {
            rs_apply(&app, &m.ui);
            if (m.retry)
                rs_retry(&app);
            m.retry = 0;
            m.ui = app.now;
        }
    }

    if (v.tex.id != 0)
        UnloadTexture(v.tex);
    CloseWindow();
    rs_stop(&app);
    return 0;
}
