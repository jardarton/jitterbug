/*
 * jb-view show: the window (raylib 6, its panel drawn by raygui 5), built
 * with JB_VIEW_WINDOW. Everything it shows or changes is ui.h's: this file
 * turns keys, clicks, drags and the panel's controls into jv_ui calls,
 * uploads the image when it is new and draws it, the panel, the readout,
 * the last save's commands and the help.
 *
 * The frame is shown at the largest whole multiple of its size that fits
 * beside the panel, nearest-neighbour (or, when even 1:1 does not fit, at
 * one in a whole number of its pixels), centred, with the readout under
 * it. The window waits for events (EnableEventWaiting) and jitterbug draws
 * only when the view asked for changes, so an idle viewer takes no CPU.
 *
 * --frames N closes it after N window frames (polled, not waiting), and
 * --screenshot FILE then writes what the window shows; --window-test draws
 * frames with switches changed in a hidden window and checks that what it
 * shows is the frame, pixel for pixel (status 77 where no window opens).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <raylib.h>

#include <raygui.h>
#include <rlgl.h>

#include "ui.h"

enum { PANEL_W = 290, BAR_H = 40, ROW = 18, PAD = 8 };

typedef struct win {
    Texture2D tex;
    int zoom_in, zoom_out; /* the image's pixel is zoom_in / zoom_out
                              window pixels: one of the two is 1 */
    int ox, oy;            /* the image's top left in the window */
    int dw, dh;            /* the size it is drawn at (the destination) */
    int area_w, area_h;    /* where the frame may go */
    int button;            /* a drag's (-1 none) */
    Vector2 press;
    int moved;           /* the press became a drag */
    Vector2 scroll;      /* the panel's */
    float panel_h;       /* its content's height, from the last frame */
    unsigned saves_seen; /* the commands box is up while saves differ */
} win;

/* Seconds, for the frame's time: raylib's clock, which runs once the
   window is open (-1 before: not timed). */
static double now(void)
{
    return IsWindowReady() ? GetTime() : -1.0;
}

/* ------------------------------------------------------------------------ */
/* Showing the frame */

static void upload(win *w, jv_ui *ui)
{
    Image img;

    if (!ui->fresh)
        return;
    ui->fresh = 0;
    if (w->tex.id != 0 && w->tex.width == ui->image.width && w->tex.height == ui->image.height) {
        UpdateTexture(w->tex, ui->image.rgba);
        return;
    }
    img.data = ui->image.rgba;
    img.width = ui->image.width;
    img.height = ui->image.height;
    img.mipmaps = 1;
    img.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
    if (w->tex.id != 0)
        UnloadTexture(w->tex);
    w->tex = LoadTextureFromImage(img);
    SetTextureFilter(w->tex, TEXTURE_FILTER_POINT);
}

/* Where the frame goes, for the window as it is now. */
static void place(win *w, const jv_ui *ui)
{
    int iw = ui->image.width > 0 ? ui->image.width : 1;
    int ih = ui->image.height > 0 ? ui->image.height : 1, k, sw, sh;

    w->area_w = GetScreenWidth() - (ui->panel ? PANEL_W : 0);
    w->area_h = GetScreenHeight() - BAR_H;
    w->area_w = w->area_w < 1 ? 1 : w->area_w;
    w->area_h = w->area_h < 1 ? 1 : w->area_h;
    k = w->area_w / iw < w->area_h / ih ? w->area_w / iw : w->area_h / ih;
    if (k >= 1) {
        w->zoom_in = k;
        w->zoom_out = 1;
    } else {
        for (k = 2; (iw + k - 1) / k > w->area_w || (ih + k - 1) / k > w->area_h; ++k)
            ;
        w->zoom_in = 1;
        w->zoom_out = k;
    }
    /* Shrunk: every zoom_out-th texel, the first texel each way included. */
    sw = w->zoom_out > 1 ? (iw + w->zoom_out - 1) / w->zoom_out : iw * w->zoom_in;
    sh = w->zoom_out > 1 ? (ih + w->zoom_out - 1) / w->zoom_out : ih * w->zoom_in;
    w->dw = sw;
    w->dh = sh;
    w->ox = (w->area_w - sw) / 2;
    w->oy = (w->area_h - sh) / 2;
}

/* The one transform between the window and the image: the texel the
   window's pixel (x, y) shows. Enlarged, each texel is zoom_in x zoom_in
   pixels; shrunk, pixel i shows texel i x zoom_out, which draw_frame's
   source rectangle puts under the pixel's centre (a pixel centre on a
   texel's edge would leave the choice to the GPU's rounding). 1, or 0 off
   the image. */
static int texel_at(const win *w, const jv_ui *ui, int x, int y, int *tx, int *ty)
{
    int dx = x - w->ox, dy = y - w->oy;

    if (dx < 0 || dy < 0 || dx >= w->dw || dy >= w->dh || x >= w->area_w || y >= w->area_h)
        return 0;
    *tx = w->zoom_out > 1 ? dx * w->zoom_out : dx / w->zoom_in;
    *ty = w->zoom_out > 1 ? dy * w->zoom_out : dy / w->zoom_in;
    return *tx < ui->image.width && *ty < ui->image.height;
}

/* The window's pixels [p0, p1) that show texel t along an axis drawn from
   o (shrunk: the pixel showing the texel at or before it). */
static void texel_span(const win *w, int t, int o, int *p0, int *p1)
{
    if (w->zoom_out > 1) {
        *p0 = o + t / w->zoom_out;
        *p1 = *p0 + 1;
    } else {
        *p0 = o + t * w->zoom_in;
        *p1 = *p0 + w->zoom_in;
    }
}

static int measure(const char *text, void *size)
{
    return MeasureText(text, *(const int *)size);
}

/* Text broken at spaces to lines width wide (jv_wrap_line): the height it
   took. */
static int wrapped(const char *s, int x, int y, int width, int size, Color c, int draw)
{
    char line[512];
    int top = y;
    size_t used;

    while ((used = jv_wrap_line(s, width, measure, &size, line, sizeof line)) > 0) {
        if (draw)
            DrawText(line, x, y, size, c);
        y += size + 3;
        s += used;
    }
    return y - top;
}

static void draw_frame(win *w, const jv_ui *ui)
{
    Rectangle src, dst;
    char text[700];
    int x, y;

    if (w->tex.id != 0) {
        src.x = 0;
        src.y = 0;
        src.width = (float)w->tex.width;
        src.height = (float)w->tex.height;
        if (w->zoom_out > 1) {
            /* Pixel i's centre on texel i x zoom_out's centre (texel_at). */
            src.x = src.y = 0.5f - (float)w->zoom_out / 2.0f;
            src.width = (float)(w->dw * w->zoom_out);
            src.height = (float)(w->dh * w->zoom_out);
        }
        dst.x = (float)w->ox;
        dst.y = (float)w->oy;
        dst.width = (float)w->dw;
        dst.height = (float)w->dh;
        DrawTexturePro(w->tex, src, dst, (Vector2){0, 0}, 0.0f, WHITE);
    }
    /* The pixel pinned, outlined where it is in the frame. */
    if (ui->pinned && ui->pin_x >= 0 && ui->pin_y >= 0 && ui->pin_x < ui->image.width &&
        ui->pin_y < ui->image.height) {
        int x0, x1, y0, y1;

        texel_span(w, ui->pin_x, w->ox, &x0, &x1);
        texel_span(w, ui->pin_y, w->oy, &y0, &y1);
        DrawRectangleLines(x0 - 2, y0 - 2, x1 - x0 + 4, y1 - y0 + 4, YELLOW);
    }
    /* The readout, and why not when there is none. */
    DrawRectangle(0, w->area_h, w->area_w, BAR_H, (Color){24, 24, 28, 255});
    /* inspect --at's line for the pixel, then where it is at 1x. */
    jv_ui_readout(ui, text, sizeof text);
    if (text[0] == '\0')
        snprintf(text, sizeof text, "%s",
                 "the mouse over the frame says what each pixel is; a "
                 "click pins it. h: help, Tab: panel");
    else if (jv_ui_picked(ui, &x, &y) && ui->view.on.scale > 1 && x >= 0 && y >= 0)
        snprintf(text + strlen(text), sizeof text - strlen(text), "   [1x (%d, %d)%s]",
                 x / ui->view.on.scale, y / ui->view.on.scale, ui->pinned ? ", pinned" : "");
    else if (ui->pinned)
        snprintf(text + strlen(text), sizeof text - strlen(text), "   [pinned]");
    wrapped(text, 6, w->area_h + 5, w->area_w - 12, 10, ui->pinned ? YELLOW : RAYWHITE, 1);
}

/* The last save's commands, over the frame until a key or a click. */
static void draw_commands(const win *w, const jv_ui *ui)
{
    int width = w->area_w - 24, h;

    if (ui->saves == w->saves_seen || ui->png_cmd == NULL || ui->inspect_cmd == NULL)
        return;
    h = 20 + wrapped(ui->png_cmd, 0, 0, width, 10, WHITE, 0) +
        wrapped(ui->inspect_cmd, 0, 0, width, 10, WHITE, 0) + 6;
    DrawRectangle(6, w->area_h - h - 6, w->area_w - 12, h, Fade(BLACK, 0.85f));
    DrawText("Saved; the same frame from a script:", 12, w->area_h - h, 10, YELLOW);
    h -= 14;
    h -= wrapped(ui->png_cmd, 12, w->area_h - h, width, 10, WHITE, 1);
    wrapped(ui->inspect_cmd, 12, w->area_h - h, width, 10, WHITE, 1);
}

static void draw_help(void)
{
    const char *keys, *what;
    int i, col = 0, y = 30, sw = GetScreenWidth(), sh = GetScreenHeight();

    DrawRectangle(0, 0, sw, sh, Fade(BLACK, 0.88f));
    DrawText("jb-view show: keys (h or Esc closes this)", 16, 10, 10, YELLOW);
    for (i = 0; jv_ui_key_help(i, &keys, &what); ++i) {
        if (y + 14 > sh) {
            y = 30;
            col += 440;
        }
        DrawText(keys, 16 + col, y, 10, YELLOW);
        DrawText(what, 130 + col, y, 10, RAYWHITE);
        y += 14;
    }
}

/* ------------------------------------------------------------------------ */
/* The panel */

typedef struct layout {
    float x, y, w;
} layout;

static Rectangle rect(float x, float y, float w, float h)
{
    Rectangle r;

    r.x = x;
    r.y = y;
    r.width = w;
    r.height = h;
    return r;
}

static void line(layout *l, const char *text)
{
    GuiLabel(rect(l->x, l->y, l->w, ROW), text);
    l->y += ROW - 4;
}

static void heading(layout *l, const char *text)
{
    l->y += 4;
    GuiLine(rect(l->x, l->y, l->w, ROW), text);
    l->y += ROW;
}

/* A label, and a toggle group for an int. */
static void group(layout *l, const char *label, const char *items, int *v)
{
    GuiLabel(rect(l->x, l->y, 74, ROW), label);
    GuiToggleGroup(rect(l->x + 76, l->y + 1, (l->w - 76 - 2 * 7) / 8, ROW - 2), items, v);
    l->y += ROW + 2;
}

static void group_wide(layout *l, const char *label, const char *items, int n, int *v)
{
    GuiLabel(rect(l->x, l->y, 74, ROW), label);
    GuiToggleGroup(rect(l->x + 76, l->y + 1, (l->w - 76 - (float)(n - 1) * 2) / (float)n, ROW - 2),
                   items, v);
    l->y += ROW + 2;
}

/* A check box whose change is a key's. */
static void check(layout *l, jv_ui *ui, const char *label, int on, int key)
{
    bool b = on != 0;

    GuiCheckBox(rect(l->x + 2, l->y + 3, ROW - 6, ROW - 6), label, &b);
    if ((int)b != (on != 0))
        jv_ui_key(ui, key, 0);
    l->y += ROW;
}

/* "label  < value >": the arrows step the setting. */
static void stepper(layout *l, jv_ui *ui, const char *label, const char *value, int what)
{
    GuiLabel(rect(l->x, l->y, 74, ROW), label);
    if (GuiButton(rect(l->x + 76, l->y + 1, 22, ROW - 2), "<"))
        jv_ui_step(ui, what, -1);
    GuiLabel(rect(l->x + 104, l->y, l->w - 134, ROW), value);
    if (GuiButton(rect(l->x + l->w - 24, l->y + 1, 22, ROW - 2), ">"))
        jv_ui_step(ui, what, 1);
    l->y += ROW + 2;
}

static int button(layout *l, float x, float w, const char *text)
{
    return GuiButton(rect(l->x + x, l->y + 1, w, ROW - 2), text);
}

static void stats(layout *l, const jv_ui *ui)
{
    const jb_stats *s = &ui->cap.stats;
    char t[640];

    heading(l, "Frame");
    snprintf(t, sizeof t, "%d x %d on %s", ui->cap.width, ui->cap.height,
             jb_backend_name(ui->view.jb));
    line(l, t);
    if (ui->frame_ms >= 0.0)
        snprintf(t, sizeof t, "jitterbug: %.2f ms (drawn and read back)", ui->frame_ms);
    else
        snprintf(t, sizeof t, "jitterbug: not timed");
    line(l, t);
    snprintf(t, sizeof t, "calls: %d, %d recorded, %d refused", s->draws, s->draws_recorded,
             s->draws_refused);
    line(l, t);
    if (ui->assets.kind == JV_MESH) {
        snprintf(t, sizeof t, "faces: %d given, %d recorded", s->faces, s->faces_recorded);
        line(l, t);
        snprintf(t, sizeof t, "  %d clipped, %d subdivided", s->faces_clipped, s->faces_subdivided);
        line(l, t);
    }
    snprintf(t, sizeof t, "culled: %d back, %d near, %d far", s->culled_back, s->culled_near,
             s->culled_far);
    line(l, t);
    snprintf(t, sizeof t, "  %d outside, %d empty, %d dropped", s->culled_outside, s->empty,
             s->dropped_full);
    line(l, t);
    snprintf(t, sizeof t, "records: %d of %d", s->records, s->records_limit);
    line(l, t);
    if (s->bucket_nearest >= 0)
        snprintf(t, sizeof t, "buckets used: %d..%d of %d", s->bucket_nearest, s->bucket_farthest,
                 s->buckets);
    else
        snprintf(t, sizeof t, "buckets used: none of %d", s->buckets);
    line(l, t);
    snprintf(t, sizeof t, "pixels: %lu with an ID, %lu none", ui->px_id, ui->px_none);
    line(l, t);
    snprintf(t, sizeof t, "draws with an ID: %lu", (unsigned long)ui->cap.count);
    line(l, t);
    snprintf(t, sizeof t, "  showing none: %lu (%lu blended)", (unsigned long)ui->unseen,
             (unsigned long)ui->unseen_blended);
    line(l, t);
    if (s->refused > 0) {
        char first[300];

        jv_first_refused(s, first, sizeof first);
        snprintf(t, sizeof t, "refused: %d; the first: %s", s->refused, first);
        l->y += (float)wrapped(t, (int)l->x, (int)l->y + 4, (int)l->w, 10, RED, 1) + 4;
    }
}

static void panel(win *w, jv_ui *ui)
{
    const float x0 = (float)(GetScreenWidth() - PANEL_W);
    Rectangle view, content;
    layout l;
    char t[200];
    int v, mesh = ui->assets.kind == JV_MESH, in_view;
    const char *name = strrchr(ui->cli->input, '/');

    content = rect(0, 0, PANEL_W - 14 - (float)GuiGetStyle(LISTVIEW, SCROLLBAR_WIDTH), w->panel_h);
    GuiScrollPanel(rect(x0, 0, PANEL_W, (float)GetScreenHeight()), NULL, content, &w->scroll,
                   &view);
    in_view = CheckCollisionPointRec(GetMousePosition(), view);
    if (!in_view)
        GuiLock();
    BeginScissorMode((int)view.x, (int)view.y, (int)view.width, (int)view.height);
    l.x = view.x + PAD + w->scroll.x;
    l.y = view.y + PAD + w->scroll.y;
    l.w = content.width - 2 * PAD;

    snprintf(t, sizeof t, "%s", name != NULL ? name + 1 : ui->cli->input);
    line(&l, t);
    heading(&l, "Context");
    v = ui->backend;
    group_wide(&l, "Backend (b)", "Software;Vulkan", 2, &v);
    ui->backend = v;
    v = ui->sw.scale - 1;
    group(&l, "Scale (1-8)", "1;2;3;4;5;6;7;8", &v);
    ui->sw.scale = v + 1;
    check(&l, ui, "Dithering (d)", ui->sw.dither, 'd');
    check(&l, ui, "Precise vertices (p)", ui->sw.precise, 'p');
    check(&l, ui, "Perspective-correct (c)", ui->sw.perspective, 'c');
    check(&l, ui, "Widescreen 16:9 (w)", ui->sw.widescreen, 'w');
    v = ui->sw.geometry;
    group_wide(&l, "Geometry (g)", "GTE;Float", 2, &v);
    ui->sw.geometry = v;
    if (ui->sw.subdivision > 0)
        snprintf(t, sizeof t, "%d px", ui->sw.subdivision);
    else
        snprintf(t, sizeof t, "off");
    stepper(&l, ui, "Subdiv (s)", t, JV_STEP_SUBDIVISION);
    if (ui->sw.threads > 0)
        snprintf(t, sizeof t, "%d", ui->sw.threads);
    else
        snprintf(t, sizeof t, "0 (one per CPU)");
    stepper(&l, ui, "Threads (t)", t, JV_STEP_THREADS);
    if (button(&l, 0, l.w, "Console's switches (0)"))
        jv_ui_key(ui, '0', 0);
    l.y += ROW + 2;

    heading(&l, "Scene");
    snprintf(t, sizeof t, "%02x%02x%02x", (unsigned)(ui->scene.clear & 0xff),
             (unsigned)(ui->scene.clear >> 8 & 0xff), (unsigned)(ui->scene.clear >> 16 & 0xff));
    stepper(&l, ui, "Clear (k)", t, JV_STEP_CLEAR);
    v = ui->mode;
    group_wide(&l, "View (v)", "Colour;IDs;Buckets", 3, &v);
    ui->mode = v;
    if (mesh) {
        check(&l, ui, "Lights (l)", ui->scene.lights, 'l');
        snprintf(t, sizeof t, "yaw %.1f, pitch %.1f, %s", (double)ui->scene.orbit.yaw,
                 (double)ui->scene.orbit.pitch,
                 ui->scene.orbit.distance > 0.0f ? "moved" : "framed");
        line(&l, t);
        if (button(&l, 0, l.w / 2 - 2, "Reset (r)"))
            jv_ui_key(ui, 'r', 0);
        if (button(&l, l.w / 2 + 2, l.w / 2 - 2, "Frame (f)"))
            jv_ui_key(ui, 'f', 0);
        l.y += ROW + 2;
        heading(&l, "Probes");
        check(&l, ui, "Every material opaque (a)", ui->draw.opaque, 'a');
        if (ui->draw.only_face >= 0)
            snprintf(t, sizeof t, "Face %d alone: off (o)", ui->draw.only_face);
        else
            snprintf(t, sizeof t, "Face under mouse alone (o)");
        if (button(&l, 0, l.w, t))
            jv_ui_key(ui, 'o', 0);
        l.y += ROW + 2;
        if (ui->draw.unblend_face >= 0)
            snprintf(t, sizeof t, "Face %d unblended: off (u)", ui->draw.unblend_face);
        else
            snprintf(t, sizeof t, "Unblend face under mouse (u)");
        if (button(&l, 0, l.w, t))
            jv_ui_key(ui, 'u', 0);
        l.y += ROW + 2;
    } else {
        snprintf(t, sizeof t, "%d (0..%d)", ui->scene.palette,
                 ui->view.palettes > 0 ? ui->view.palettes - 1 : 0);
        stepper(&l, ui, "Palette ([ ])", t, JV_STEP_PALETTE);
        snprintf(t, sizeof t, "%dx%s", jv_view_zoom(&ui->view, &ui->scene),
                 ui->scene.zoom > 0 ? "" : " (fits)");
        GuiLabel(rect(l.x, l.y, 74, ROW), "Zoom (+ -)");
        if (button(&l, 76, 22, "<"))
            jv_ui_wheel(ui, -1.0f);
        GuiLabel(rect(l.x + 104, l.y, l.w - 134, ROW), t);
        if (button(&l, l.w - 24, 22, ">"))
            jv_ui_wheel(ui, 1.0f);
        l.y += ROW + 2;
    }
    l.y += 4;
    if (button(&l, 0, l.w / 2 - 2, "Save (Ctrl+S)"))
        jv_ui_save(ui, NULL);
    if (button(&l, l.w / 2 + 2, l.w / 2 - 2, "Help (h)"))
        ui->help = 1;
    l.y += ROW + 2;
    if (ui->have_frame)
        stats(&l, ui);
    if (ui->message[0] != '\0') {
        heading(&l, "Said");
        l.y += (float)wrapped(ui->message, (int)l.x, (int)l.y, (int)l.w, 10, ORANGE, 1);
    }
    w->panel_h = l.y - (view.y + w->scroll.y) + PAD;
    EndScissorMode();
    GuiUnlock();
}

/* ------------------------------------------------------------------------ */
/* Input */

static void keys(win *w, jv_ui *ui)
{
    static const struct {
        int raylib, key;
    } special[] = {
        {KEY_LEFT, JV_KEY_LEFT}, {KEY_RIGHT, JV_KEY_RIGHT},     {KEY_UP, JV_KEY_UP},
        {KEY_DOWN, JV_KEY_DOWN}, {KEY_PAGE_UP, JV_KEY_PAGE_UP}, {KEY_PAGE_DOWN, JV_KEY_PAGE_DOWN},
        {KEY_TAB, JV_KEY_TAB},   {KEY_ESCAPE, JV_KEY_ESCAPE},   {KEY_F1, JV_KEY_F1},
    };
    int ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
    int shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT), c, any = 0;
    size_t i;

    for (i = 0; i < sizeof special / sizeof special[0]; ++i)
        if (IsKeyPressed(special[i].raylib) || IsKeyPressedRepeat(special[i].raylib)) {
            jv_ui_key(ui, special[i].key, shift ? JV_MOD_SHIFT : 0);
            any = 1;
        }
    if (ctrl && IsKeyPressed(KEY_S)) {
        jv_ui_key(ui, JV_KEY_SAVE, 0);
        any = 1;
    }
    while ((c = GetCharPressed()) != 0)
        if (!ctrl && c < 128) {
            jv_ui_key(ui, c, 0);
            any = 1;
        }
    if (any && !ctrl)
        w->saves_seen = ui->saves; /* a key after a save: its box goes */
}

/* The texel under the mouse, for the frame as it is placed now. */
static void hover(const win *w, jv_ui *ui)
{
    Vector2 m = GetMousePosition();
    int x = 0, y = 0;
    int over = m.x >= 0 && m.y >= 0 && texel_at(w, ui, (int)m.x, (int)m.y, &x, &y);

    jv_ui_hover(ui, over && !ui->help, x, y);
}

static void mouse(win *w, jv_ui *ui)
{
    static const int buttons[] = {MOUSE_BUTTON_LEFT, MOUSE_BUTTON_RIGHT, MOUSE_BUTTON_MIDDLE};
    Vector2 m = GetMousePosition(), d = GetMouseDelta();
    int x = 0, y = 0, in_area, i;
    int over = m.x >= 0 && m.y >= 0 && texel_at(w, ui, (int)m.x, (int)m.y, &x, &y);
    float unit = (float)w->zoom_in / (float)w->zoom_out * (float)ui->view.on.scale;

    in_area = m.x >= 0 && m.y >= 0 && m.x < (float)w->area_w && m.y < (float)w->area_h;
    jv_ui_hover(ui, over, x, y);
    if (w->button < 0) {
        for (i = 0; i < 3; ++i)
            if (in_area && IsMouseButtonPressed(buttons[i])) {
                w->button = buttons[i];
                w->press = m;
                w->moved = 0;
                w->saves_seen = ui->saves;
            }
        if (in_area)
            jv_ui_wheel(ui, GetMouseWheelMove());
        return;
    }
    if (!w->moved &&
        (m.x - w->press.x) * (m.x - w->press.x) + (m.y - w->press.y) * (m.y - w->press.y) > 9.0f) {
        w->moved = 1;
        d.x = m.x - w->press.x;
        d.y = m.y - w->press.y;
    }
    if (w->moved && (d.x != 0.0f || d.y != 0.0f))
        jv_ui_drag(ui, w->button == MOUSE_BUTTON_LEFT ? JV_DRAG_ORBIT : JV_DRAG_PAN, d.x, d.y,
                   unit);
    if (IsMouseButtonReleased(w->button)) {
        if (!w->moved && w->button == MOUSE_BUTTON_LEFT && over)
            jv_ui_pin(ui, x, y);
        w->button = -1;
    }
}

/* ------------------------------------------------------------------------ */
/* The loop */

static void present(win *w, jv_ui *ui)
{
    upload(w, ui);
    place(w, ui);
    /* The pointer may not have moved, but the frame under it may have (a
       new scale or size): the readout names the texel under it now. */
    if (!ui->help)
        hover(w, ui);
    BeginDrawing();
    ClearBackground((Color){12, 12, 14, 255});
    draw_frame(w, ui);
    draw_commands(w, ui);
    if (ui->panel)
        panel(w, ui);
    if (ui->help)
        draw_help();
}

/* The window's size at the start: the 1x frame twice over, the panel and
   the readout. */
static void start_size(const jv_ui *ui, int *width, int *height)
{
    int fw = 320, fh = 240;

    if (ui->cli->window_w > 0) {
        *width = ui->cli->window_w;
        *height = ui->cli->window_h;
        return;
    }
    jb_frame_size(ui->view.jb, &fw, &fh);
    *width = fw * 2 + PANEL_W;
    *height = fh * 2 + BAR_H;
    *width = *width < 640 ? 640 : *width;
    *height = *height < 680 ? 680 : *height;
}

static void style(void)
{
    GuiSetStyle(DEFAULT, TEXT_SIZE, 10);
    GuiSetStyle(DEFAULT, TEXT_SPACING, 1);
    GuiSetStyle(DEFAULT, BACKGROUND_COLOR, ColorToInt((Color){36, 36, 42, 255}));
    GuiSetStyle(LABEL, TEXT_COLOR_NORMAL, ColorToInt(RAYWHITE));
    GuiSetStyle(CHECKBOX, TEXT_COLOR_NORMAL, ColorToInt(RAYWHITE));
    GuiSetStyle(DEFAULT, LINE_COLOR, ColorToInt(GRAY));
}

static int window_test(jv_ui *ui);

int jv_show(const jv_cli *cli)
{
    static jv_ui ui;
    win w;
    int width, height, frames = 0, status, help, shown_panel;
    unsigned saves;

    if (cli->screenshot != NULL) {
        /* The screenshot is written over whatever is at its path: never
           an input (a link to one, or a hard link). */
        int i;

        for (i = -1; i < cli->texture_count; ++i)
            if (jv_same_file(cli->screenshot, i < 0 ? cli->input : cli->textures[i])) {
                jv_error("--screenshot %s is the input %s: not written over", cli->screenshot,
                         i < 0 ? cli->input : cli->textures[i]);
                return JV_EXIT_FAIL;
            }
    }
    status = jv_ui_open(&ui, cli, now);
    if (status != JV_EXIT_OK)
        return status;
    if (cli->window_test) {
        status = window_test(&ui);
        jv_ui_close(&ui);
        return status;
    }
    memset(&w, 0, sizeof w);
    w.button = -1;
    w.panel_h = 2000;
    start_size(&ui, &width, &height);
    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_WINDOW_RESIZABLE);
    InitWindow(width, height, "jb-view show");
    if (!IsWindowReady()) {
        jv_error("show: no window could be opened (no display?)");
        jv_ui_close(&ui);
        return JV_EXIT_FAIL;
    }
    SetWindowMinSize(320, 200);
    SetExitKey(KEY_NULL); /* Esc is the viewer's */
    style();
    if (ui.frame_ms < 0.0)
        ui.have_frame = 0; /* drawn again now that there is a clock */
    if (cli->frames > 0)
        SetTargetFPS(60);
    else
        EnableEventWaiting(); /* nothing to do until something happens */
    while (!ui.quit && !WindowShouldClose()) {
        keys(&w, &ui);
        if (!ui.help)
            mouse(&w, &ui);
        if (jv_ui_update(&ui) < 0) {
            status = JV_EXIT_FAIL;
            break;
        }
        help = ui.help;
        shown_panel = ui.panel;
        saves = ui.saves;
        present(&w, &ui);
        /* What the panel changed is drawn at once, not at the next event. */
        if (cli->frames == 0) {
            if (jv_ui_pending(&ui) || ui.help != help || ui.panel != shown_panel ||
                ui.saves != saves)
                DisableEventWaiting();
            else
                EnableEventWaiting();
        }
        if (cli->frames > 0 && ++frames >= cli->frames) {
            ui.quit = 1;
            if (cli->screenshot != NULL) {
                Image img;

                rlDrawRenderBatchActive(); /* what is drawn so far, to read */
                img = LoadImageFromScreen();
                if (!ExportImage(img, cli->screenshot)) {
                    jv_error("%s: cannot write it", cli->screenshot);
                    status = JV_EXIT_FAIL;
                }
                UnloadImage(img);
            }
        }
        EndDrawing();
    }
    if (w.tex.id != 0)
        UnloadTexture(w.tex);
    CloseWindow();
    jv_ui_close(&ui);
    return status;
}

/* ------------------------------------------------------------------------ */
/* --window-test */

/* What the window shows over the frame is the image, pixel for pixel
   (each of its pixels at the middle of the block it is drawn as). */
static int frame_shown(const win *w, const jv_ui *ui, const Image *screen, const char *what)
{
    const uint8_t *s = screen->data;
    int x, y, wrong = 0, tx, ty;

    if (screen->format != PIXELFORMAT_UNCOMPRESSED_R8G8B8A8) {
        printf("FAIL %s: read back as format %d\n", what, screen->format);
        return 0;
    }
    /* Each window pixel of the destination shows the texel texel_at says:
       what the window draws and what a click picks are one transform. */
    for (y = w->oy; y < w->oy + w->dh; ++y)
        for (x = w->ox; x < w->ox + w->dw; ++x) {
            const uint8_t *a, *b;

            if (x < 0 || y < 0 || x >= screen->width || y >= screen->height ||
                !texel_at(w, ui, x, y, &tx, &ty)) {
                ++wrong;
                continue;
            }
            a = ui->image.rgba + ((size_t)ty * (size_t)ui->image.width + (size_t)tx) * 4;
            b = s + ((size_t)y * (size_t)screen->width + (size_t)x) * 4;
            wrong += a[0] != b[0] || a[1] != b[1] || a[2] != b[2];
        }
    printf("%s %s: %d x %d shown as %d x %d (%d:%d), %d pixels differ\n", wrong ? "FAIL" : "ok  ",
           what, ui->image.width, ui->image.height, w->dw, w->dh, w->zoom_in, w->zoom_out, wrong);
    return wrong == 0;
}

static int window_test(jv_ui *ui)
{
    /* From 3x 16:9 (1281 x 720) the frame does not fit and is shown at a
       whole fraction: a half at 3x and 4x, a third at 6x, a quarter at 8x. */
    static const char *const steps[] = {"",  "2", "d", "v",  "w", "v", "c1",
                                        "v", "b", "3", "4v", "6", "8"};
    win w;
    size_t i;
    int failures = 0;

    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_WINDOW_HIDDEN);
    InitWindow(1200, 640, "jb-view show --window-test");
    if (!IsWindowReady()) {
        printf("SKIP: no window (no display)\n");
        return 77;
    }
    style();
    memset(&w, 0, sizeof w);
    w.button = -1;
    w.panel_h = 2000;
    SetMousePosition(400, 300); /* still over the frame through every step */
    for (i = 0; i < sizeof steps / sizeof steps[0]; ++i) {
        char what[96];
        const char *k;
        Image screen;
        int drawn, x = 0, y = 0, over;

        if (w.dw > 0)
            hover(&w, ui); /* as the loop's mouse() does, before the keys */
        for (k = steps[i]; *k; ++k)
            jv_ui_key(ui, (unsigned char)*k, 0);
        drawn = jv_ui_update(ui);
        if (drawn < 0) {
            printf("FAIL keys \"%s\": %s\n", steps[i], ui->message);
            ++failures;
            continue;
        }
        present(&w, ui);
        rlDrawRenderBatchActive();
        screen = LoadImageFromScreen();
        snprintf(what, sizeof what, "keys \"%s\" (%s, %s)", steps[i], jb_backend_name(ui->view.jb),
                 ui->mode == JV_SHOW_COLOUR ? "colour"
                 : ui->mode == JV_SHOW_IDS  ? "IDs"
                                            : "buckets");
        failures += !frame_shown(&w, ui, &screen, what);
        over = texel_at(&w, ui, (int)GetMousePosition().x, (int)GetMousePosition().y, &x, &y);
        if (ui->hover != over || (over && (ui->hover_x != x || ui->hover_y != y))) {
            printf("FAIL %s: the readout is of (%d, %d), the pointer over (%d, %d)\n", what,
                   ui->hover_x, ui->hover_y, x, y);
            ++failures;
        }
        UnloadImage(screen);
        EndDrawing();
    }
    if (jv_ui_update(ui) != 0) {
        printf("FAIL nothing changed, yet a frame was drawn\n");
        ++failures;
    }
    if (w.tex.id != 0)
        UnloadTexture(w.tex);
    CloseWindow();
    printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? JV_EXIT_FAIL : JV_EXIT_OK;
}
