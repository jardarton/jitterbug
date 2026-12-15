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
 * With depth export on (the menu's "Composite raylib geometry", on at the
 * start) raylib draws shapes of its own among the scene's, depth-tested
 * against it (composite.h): into a render texture the frame's size, first
 * the frame's colours with its depths (jb_frame_depth) as each pixel's
 * depth, through raylib's projection, then the shapes, lit, with an
 * ordinary depth test; the render texture is then shown as the frame is.
 * The menu can show the depths instead, in grey.
 *
 * Keys: Tab or Esc opens and closes the menu (the mouse drives it, the
 * wheel scrolls it where the window is too small for it); the window's
 * close button quits.
 *
 *   raylib-settings [--vulkan] [--menu] [--scale N] [--widescreen]
 *                   [--no-composite] [--depth-view] [--inflight]
 *                   [--frames N] [--screenshot PATH]
 *   raylib-settings --self-test [--require-vulkan]
 *   raylib-settings --gl-test
 * --vulkan starts on Vulkan (automatic device); --menu starts with the menu
 * open; --scale N and --widescreen start at that scale and 16:9;
 * --no-composite starts with depth export and raylib's shapes off;
 * --depth-view starts showing the depths; --inflight draws with frames in
 * flight (settings.h, rs_app.inflight: each frame shown a frame later,
 * while the next is drawn, with the depths and projection it was drawn
 * with); --frames N quits after N frames,
 * and --screenshot PATH then saves the last one, menu and all (a PNG).
 * --self-test tests the settings layer and the composite's arithmetic
 * without a window (selftest.c) and exits; --gl-test draws composites in
 * a hidden window and checks their pixels (gl_test, below).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <raylib.h>

#include <raygui.h>
#include <rlgl.h>

#include "composite.h"
#include "selftest.h"
#include "settings.h"

/* The frame, as a texture; with depth export its depths as another
   (R32F, one float a pixel) and the render texture they are composited
   in, all the frame's size. */
typedef struct view {
    Texture2D tex, depth;
    RenderTexture2D target; /* colour and a depth buffer */
    int w, h;
    int has_depth;   /* depth holds the frame on show's depths */
    int composited;  /* target holds the composite, shown instead of tex */
    unsigned frame;  /* the scene frame on show */
    /* jitterbug's projection for it (rs_app.proj: jb_frame_projection's
       as it was drawn): the camera, the scale and the path it was drawn
       with */
    jb_projection proj;
    char error[128]; /* why the last frame could not be uploaded, or "" */
} view;

/* Copies the frame's bytes into the texture, and its depths (NULL: none)
   into the depth texture. A new size needs new textures: the old ones
   stay (and are shown) until the new ones exist. */
static void upload(view *v, const uint8_t *px, const float *z, int w, int h, unsigned frame)
{
    /* jb_frame's bytes are R, G, B, A: raylib's R8G8B8A8. */
    Image img = {(void *)px, w, h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
    Image zimg = {(void *)z, w, h, 1, PIXELFORMAT_UNCOMPRESSED_R32};
    Texture2D t, d;
    RenderTexture2D rt;
    unsigned fmt, glf, glt;

    v->has_depth = 0;
    if (v->tex.id == 0 || v->w != w || v->h != h) {
        if ((t = LoadTextureFromImage(img)).id == 0) {
            snprintf(v->error, sizeof v->error, "cannot make a %d x %d texture", w, h);
            return;
        }
        SetTextureFilter(t, TEXTURE_FILTER_POINT);
        if (v->tex.id != 0)
            UnloadTexture(v->tex);
        if (v->depth.id != 0)
            UnloadTexture(v->depth);
        if (v->target.id != 0)
            UnloadRenderTexture(v->target);
        memset(&v->depth, 0, sizeof v->depth);
        memset(&v->target, 0, sizeof v->target);
        v->tex = t, v->w = w, v->h = h;
    } else {
        UpdateTexture(v->tex, px);
    }
    v->frame = frame;
    v->error[0] = 0;
    if (z == NULL)
        return;
    /* The depths: an R32F texture, sampled by the frame shader texel for
       pixel, and the render texture they go into. */
    if (v->depth.id == 0) {
        rlGetGlTextureFormats(PIXELFORMAT_UNCOMPRESSED_R32, &fmt, &glf, &glt);
        if (fmt == 0 || (d = LoadTextureFromImage(zimg)).id == 0) {
            snprintf(v->error, sizeof v->error, "no float textures here: nothing composited");
            return;
        }
        SetTextureFilter(d, TEXTURE_FILTER_POINT);
        v->depth = d;
    } else {
        UpdateTexture(v->depth, z);
    }
    if (v->target.id == 0) {
        /* Complete, with its depth buffer, or nothing is composited (the
           colour frame is shown as it is without depth export). */
        rt = LoadRenderTexture(w, h);
        if (rt.id == 0 || rt.texture.id == 0 || rt.depth.id == 0 ||
            !rlFramebufferComplete(rt.id)) {
            snprintf(v->error, sizeof v->error, "cannot make a %d x %d render texture", w, h);
            if (rt.id != 0)
                UnloadRenderTexture(rt);
            return;
        }
        SetTextureFilter(rt.texture, TEXTURE_FILTER_POINT);
        v->target = rt;
    }
    v->has_depth = 1;
}

/* jitterbug's projection of the frame rs_draw returned (rs_app.proj: taken
   as it was drawn, with the camera, the path and the switches it was
   drawn with, in flight too): what the composite projects raylib's shapes
   with. None (all 0, so nothing is composited) if it could not be had. */
static void frame_projection(view *v, const rs_app *a)
{
    if (a->proj_ok)
        v->proj = a->proj;
    else
        memset(&v->proj, 0, sizeof v->proj);
}

/* The composite's shaders (GLSL 330, raylib's desktop OpenGL), sharing
   the depth view's shading. ndc: OpenGL's z_ndc = ndc.x + ndc.y / d for
   a view depth d (jb_projection's proj). */
#define SHADE_GLSL                                                                               \
    "uniform vec2 ndc;\n"                                                                        \
    "uniform vec2 range;\n" /* z_near, z_far: the depth view's grey */                           \
    "uniform int depth_view;\n"                                                                  \
    "out vec4 finalColor;\n"                                                                     \
    /* The depth view: 0.0f (in front: the HUD) white, +INFINITY dark violet, \
       surfaces from light grey near to dark far. */                                            \
    "vec3 shade(float d) {\n"                                                                    \
    "    if (!(d <= 1e30)) return vec3(0.16, 0.06, 0.28);\n"                                     \
    "    if (d <= 0.0) return vec3(1.0);\n"                                                      \
    "    return vec3(0.9 * (1.0 - sqrt(clamp((d - range.x) / (range.y - range.x), 0.0, 1.0))));\n" \
    "}\n"

/* The frame: its colours (or its depths in grey), and its depths through
   the projection as the window depth: +INFINITY (and anything past 1e30)
   the far plane, 0.0f and below the near one, decided before any divide
   (as rs_window_depth). */
static const char frame_fs[] =
    "#version 330\n"
    "in vec2 fragTexCoord;\n"
    "in vec4 fragColor;\n"
    "uniform sampler2D texture0;\n"
    "uniform sampler2D depth;\n" SHADE_GLSL
    "void main() {\n"
    "    float d = texture(depth, fragTexCoord).r, z;\n"
    "    if (!(d <= 1e30)) z = 1.0;\n"
    "    else if (d <= 0.0) z = 0.0;\n"
    "    else z = clamp(0.5 * (ndc.x + ndc.y / d) + 0.5, 0.0, 1.0);\n"
    "    gl_FragDepth = z;\n"
    "    finalColor = depth_view != 0 ? vec4(shade(d), 1.0) : texture(texture0, fragTexCoord);\n"
    "}\n";

/* raylib's shapes, lit simply by first-light's lights (its scene.c): a
   warm key light 1.6 times full, a blue rim light and a dim ambient. */
static const char shape_vs[] =
    "#version 330\n"
    "in vec3 vertexPosition;\n"
    "in vec3 vertexNormal;\n"
    "uniform mat4 mvp;\n"
    "uniform mat4 matNormal;\n"
    "out vec3 normal;\n"
    "void main() {\n"
    "    normal = (matNormal * vec4(vertexNormal, 0.0)).xyz;\n"
    "    gl_Position = mvp * vec4(vertexPosition, 1.0);\n"
    "}\n";
static const char shape_fs[] =
    "#version 330\n"
    "in vec3 normal;\n"
    "uniform vec4 colDiffuse;\n" SHADE_GLSL
    "void main() {\n"
    "    vec3 n = normalize(normal);\n"
    "    vec3 key = normalize(vec3(0.45, -0.65, -0.61)), rim = normalize(vec3(-0.8, 0.2, 0.56));\n"
    "    vec3 light = vec3(19.0, 19.0, 29.0) / 255.0\n"
    "        + 1.6 * vec3(1.0, 236.0 / 255.0, 204.0 / 255.0) * max(dot(n, -key), 0.0)\n"
    "        + vec3(56.0, 96.0, 191.0) / 255.0 * max(dot(n, -rim), 0.0);\n"
    "    float d = ndc.y / (2.0 * gl_FragCoord.z - 1.0 - ndc.x);\n"
    "    finalColor = depth_view != 0 ? vec4(shade(d), 1.0)\n"
    "                                 : vec4(min(colDiffuse.rgb * light, vec3(1.0)), 1.0);\n"
    "}\n";

/* What the composite draws with, made once the window is open. */
typedef struct composite {
    Shader frame, shape;
    int frame_depth, frame_ndc, frame_range, frame_view;
    int shape_ndc, shape_range, shape_view;
    Mesh mesh[RS_SHAPES];
    Material material;
    int ready;
    char error[128]; /* why there is no composite, or "" */
} composite;

/* A shader that loaded (raylib gives its default one, which is not to be
   unloaded, for one that did not compile), unloaded. */
static void unload_shader(Shader sh)
{
    if (sh.id != 0 && sh.id != rlGetShaderIdDefault())
        UnloadShader(sh);
}

static void composite_load(composite *c)
{
    int gl = rlGetVersion();

    memset(c, 0, sizeof *c);
    /* The shaders are GLSL 330: raylib built for desktop OpenGL 3.3 (or
       4.3, which raylib drives with GLSL 330); one built for OpenGL 2.1
       or ES passes the build's version check but cannot run them. */
    if (gl != RL_OPENGL_33 && gl != RL_OPENGL_43) {
        snprintf(c->error, sizeof c->error,
                 "raylib is built for %s, and the composite's shaders need OpenGL 3.3 "
                 "(GLSL 330): nothing composited",
                 gl == RL_OPENGL_21 ? "OpenGL 2.1" : gl == RL_OPENGL_ES_20 ? "OpenGL ES 2.0"
                 : gl == RL_OPENGL_ES_30 ? "OpenGL ES 3.0" : "OpenGL 1.1");
        return;
    }
    c->frame = LoadShaderFromMemory(NULL, frame_fs);
    c->shape = LoadShaderFromMemory(shape_vs, shape_fs);
    if (!IsShaderValid(c->frame) || !IsShaderValid(c->shape) ||
        c->frame.id == rlGetShaderIdDefault() || c->shape.id == rlGetShaderIdDefault()) {
        snprintf(c->error, sizeof c->error, "the composite's shaders did not compile");
        unload_shader(c->frame);
        unload_shader(c->shape);
        memset(&c->frame, 0, sizeof c->frame);
        memset(&c->shape, 0, sizeof c->shape);
        return;
    }
    c->frame_depth = GetShaderLocation(c->frame, "depth");
    c->frame_ndc = GetShaderLocation(c->frame, "ndc");
    c->frame_range = GetShaderLocation(c->frame, "range");
    c->frame_view = GetShaderLocation(c->frame, "depth_view");
    c->shape_ndc = GetShaderLocation(c->shape, "ndc");
    c->shape_range = GetShaderLocation(c->shape, "range");
    c->shape_view = GetShaderLocation(c->shape, "depth_view");
    /* Unit shapes (composite.h), placed by rs_shapes' matrices. */
    c->mesh[RS_SHAPE_BAR] = GenMeshCube(1, 1, 1);
    c->mesh[RS_SHAPE_BALL] = GenMeshSphere(1, 16, 24);
    c->mesh[RS_SHAPE_POST] = GenMeshCylinder(1, 1, 20);
    c->material = LoadMaterialDefault();
    c->material.shader = c->shape;
    c->ready = 1;
}

static void composite_unload(composite *c)
{
    int i;

    if (!c->ready)
        return;
    for (i = 0; i < RS_SHAPES; ++i)
        UnloadMesh(c->mesh[i]);
    c->material.shader = (Shader){rlGetShaderIdDefault(), rlGetShaderLocsDefault()};
    UnloadMaterial(c->material);
    unload_shader(c->frame);
    unload_shader(c->shape);
}

/* A jb_mat4 (column-major) as raylib's Matrix, whose mN is element N of
   the column-major array. */
static Matrix matrix(const jb_mat4 *a)
{
    const float *m = a->m;
    Matrix r = {m[0], m[4], m[8], m[12], m[1], m[5], m[9], m[13],
                m[2], m[6], m[10], m[14], m[3], m[7], m[11], m[15]};

    return r;
}

/*
 * The composite of the frame on show (v->has_depth) into v->target: the
 * frame with its depths, then raylib's shapes in scene frame v->frame
 * through jitterbug's projection of it (v->proj), depth-tested.
 * depth_view: the depths in grey instead of the colours. Leaves
 * v->composited 0 where it cannot.
 */
static void draw_composite(view *v, const composite *c, int depth_view)
{
    const jb_projection *p = &v->proj;
    rs_shape shapes[RS_SHAPES];
    Camera3D c3;
    float ndc[2], range[2];
    int i, dv = depth_view != 0;

    v->composited = 0;
    if (!c->ready || !v->has_depth || p->frame_width != v->w || p->frame_height != v->h)
        return;
    /* z_ndc = -p10 + p14 / d (composite.c, rs_window_depth) */
    ndc[0] = -p->proj.m[10], ndc[1] = p->proj.m[14];
    range[0] = p->camera.z_near, range[1] = p->camera.z_far;

    BeginTextureMode(v->target);
    ClearBackground(BLACK); /* the depth buffer too, to 1 */
    /* The frame, writing its depths: the depth test on (it passes: the
       buffer was cleared to 1 and the test is <=), as OpenGL writes depth
       only with it on. */
    rlDrawRenderBatchActive();
    rlEnableDepthTest();
    BeginShaderMode(c->frame);
    SetShaderValueTexture(c->frame, c->frame_depth, v->depth);
    SetShaderValue(c->frame, c->frame_ndc, ndc, SHADER_UNIFORM_VEC2);
    SetShaderValue(c->frame, c->frame_range, range, SHADER_UNIFORM_VEC2);
    SetShaderValue(c->frame, c->frame_view, &dv, SHADER_UNIFORM_INT);
    DrawTexture(v->tex, 0, 0, WHITE);
    EndShaderMode();

    /* The shapes: raylib's 3D mode for its state (the depth test, the
       matrix stack), with jitterbug's matrices in place of the ones
       BeginMode3D makes from the Camera3D, which would miss the half
       pixel and round fov_y differently. The Camera3D is the same camera
       all the same: position, target, up, and the vertical field of view
       of H over the frame's 1x height; its planes the ones jitterbug
       clips at on the path the frame was drawn with. */
    memset(&c3, 0, sizeof c3);
    c3.position = (Vector3){p->camera.eye.x, p->camera.eye.y, p->camera.eye.z};
    c3.target = (Vector3){p->camera.target.x, p->camera.target.y, p->camera.target.z};
    c3.up = (Vector3){p->camera.up.x, p->camera.up.y, p->camera.up.z};
    c3.fovy = (float)(2 * atan(0.5 * p->height / p->h) * RAD2DEG);
    c3.projection = CAMERA_PERSPECTIVE;
    rlSetClipPlanes(p->clip_near, p->clip_far);
    BeginMode3D(c3);
    rlSetMatrixProjection(matrix(&p->proj));
    rlSetMatrixModelview(matrix(&p->view));
    SetShaderValue(c->shape, c->shape_ndc, ndc, SHADER_UNIFORM_VEC2);
    SetShaderValue(c->shape, c->shape_range, range, SHADER_UNIFORM_VEC2);
    SetShaderValue(c->shape, c->shape_view, &dv, SHADER_UNIFORM_INT);
    rs_shapes(v->frame, shapes);
    for (i = 0; i < RS_SHAPES; ++i) {
        Material m = c->material;
        uint32_t col = shapes[i].color;

        m.maps[MATERIAL_MAP_DIFFUSE].color =
            (Color){(unsigned char)(col & 255), (unsigned char)(col >> 8 & 255),
                    (unsigned char)(col >> 16 & 255), 255};
        DrawMesh(c->mesh[shapes[i].kind], m, matrix(&shapes[i].model));
    }
    EndMode3D(); /* the depth test off again */
    rlSetClipPlanes(RL_CULL_DISTANCE_NEAR, RL_CULL_DISTANCE_FAR);
    EndTextureMode();
    v->composited = 1;
}

/* As large as a whole multiple fits, or for a frame larger than the
   window, shrunk to fit; centred, on whole pixels. The composite where
   there is one (a render texture, upside down to raylib's 2D drawing). */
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
    if (v->composited) {
        src.height = -src.height;
        DrawTexturePro(v->target.texture, src, dst, (Vector2){0, 0}, 0, WHITE);
    } else {
        DrawTexturePro(v->tex, src, dst, (Vector2){0, 0}, 0, WHITE);
    }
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
    int depth_view; /* the composite's depths in grey instead of colours */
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
static int draw_menu(menu *m, rs_app *a, const view *v, const composite *comp, double frame_ms)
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
    /* Depth export, for raylib's shapes among the scene's. */
    check(&l, "Composite raylib geometry", &m->ui.depth);
    if (!m->ui.depth)
        GuiDisable();
    check(&l, "Show depth (greyscale)", &m->depth_view);
    GuiEnable();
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
        c.backend = m->ui.backend, c.threads = m->ui.threads, c.depth = m->ui.depth;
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
    if (a->now.depth && comp->error[0])
        para(&l, comp->error, RED);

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

/*
 * --gl-test: the composite drawn by OpenGL, checked pixel by pixel, in a
 * hidden window. --self-test checks the arithmetic; this checks that the
 * GL path uses it: the frame's depths written (gl_FragDepth, with the
 * depth test on) and raylib's shapes depth-tested against them.
 *
 * For fixed scene frames on a software context (so every machine has the
 * same picture; Vulkan's depths are software's, --self-test checks that),
 * at 1x 4:3 and at 2x 16:9 with precise vertices: points along each
 * shape's axis (rs_shapes; short of its ends, whose pixels can fall at
 * its silhouette's edge), projected by rs_project to a pixel, compared
 * with the depth jitterbug exported there. A point in front of that
 * depth (by 10 units: the pixel's centre is up to a pixel from the point)
 * puts its shape on the pixel, whose surface along that ray is no
 * farther than the point: the composite's pixel is not the frame's. A
 * point behind it (by 10 units too) by more than the shape can come
 * towards the eye along the ray (its half-width over the sine of the
 * ray's angle with the axis; the ball's radius and the point's height in
 * it) leaves the shape hidden: the pixel is the frame's own. With the
 * frame's depths not written (no depth test while the frame is drawn) or
 * the shapes not depth-tested, the hidden points fail. Most other pixels, where no shape is, are the frame's too
 * (which also checks the render texture's rows are read the right way
 * up). Each setting needs some points of each kind.
 *
 * Exit status 0 when every check passes, 1 otherwise, 77 (skipped) when
 * no window opens (no display).
 */
static int gl_failures;

static void gl_fail(const char *what)
{
    printf("FAIL %s\n", what);
    ++gl_failures;
}

static void gl_check(const view *v, const Image *img, const uint8_t *px, const float *z,
                     const char *name, int *hidden, int *shown)
{
    static const struct {
        int kind, axis;  /* the unit mesh's axis: 0 x, 1 y, -1 none (the ball) */
        float lo, hi, r; /* along it, and how far its surface is from it */
    } part[] = {{RS_SHAPE_BAR, 0, -0.45f, 0.45f, 22.7f},
                {RS_SHAPE_POST, 1, 0.05f, 0.95f, 36.0f},
                {RS_SHAPE_BALL, 1, -0.6f, 0.6f, 0.0f}};
    const unsigned char *out = img->data;
    const jb_projection *pr = &v->proj;
    rs_shape shapes[RS_SHAPES];
    char text[256];
    long same = 0;
    int i, k, x, y;

    if (pr->frame_width != v->w || pr->frame_height != v->h) {
        gl_fail("no projection of the frame");
        return;
    }
    rs_shapes(v->frame, shapes);
    for (i = 0; i < 3; ++i) {
        const rs_shape *s = &shapes[part[i].kind];
        jb_vec3 dir;
        double al;

        dir.x = s->model.m[part[i].axis * 4], dir.y = s->model.m[part[i].axis * 4 + 1];
        dir.z = s->model.m[part[i].axis * 4 + 2];
        al = sqrt((double)dir.x * dir.x + (double)dir.y * dir.y + (double)dir.z * dir.z);
        for (k = 0; k <= 40; ++k) {
            float t = part[i].lo + (part[i].hi - part[i].lo) * (float)k / 40.0f;
            jb_vec3 p = {0, 0, 0};
            double win[4], dj, reach, sn, rx, ry, rz, rl, cx, cy, cz;
            const unsigned char *o;
            const uint8_t *f;
            int differs;

            if (part[i].axis == 0)
                p.x = t;
            else
                p.y = t;
            p = jb_mat4_transform_point(&s->model, p);
            rs_project(pr, p, win);
            x = (int)floor(win[0]), y = (int)floor(win[1]);
            if (x < 0 || y < 0 || x >= v->w || y >= v->h || win[3] <= pr->clip_near)
                continue;
            dj = z[(size_t)y * (size_t)v->w + (size_t)x];
            /* How much nearer than p the shape's surface can be on this
               pixel's ray: the ball's radius and p's height in it; for
               the bar and the post their half-width over the sine of the
               ray's angle with their axis. */
            rx = p.x - pr->camera.eye.x, ry = p.y - pr->camera.eye.y;
            rz = p.z - pr->camera.eye.z;
            rl = sqrt(rx * rx + ry * ry + rz * rz);
            if (part[i].kind == RS_SHAPE_BALL) {
                reach = 90.0 * (1 + fabs(t));
            } else {
                cx = (ry * dir.z - rz * dir.y) / (rl * al);
                cy = (rz * dir.x - rx * dir.z) / (rl * al);
                cz = (rx * dir.y - ry * dir.x) / (rl * al);
                sn = sqrt(cx * cx + cy * cy + cz * cz);
                if (sn < 0.2)
                    continue;
                reach = part[i].r / sn;
            }
            o = out + ((size_t)(v->h - 1 - y) * (size_t)v->w + (size_t)x) * 4;
            f = px + ((size_t)y * (size_t)v->w + (size_t)x) * 4;
            differs = o[0] != f[0] || o[1] != f[1] || o[2] != f[2];
            if (win[3] < dj - 10) {
                ++*shown;
                if (!differs) {
                    snprintf(text, sizeof text,
                             "%s frame %u: shape %d at pixel (%d, %d), depth %.1f, in front of "
                             "%.1f, not drawn",
                             name, v->frame, part[i].kind, x, y, win[3], dj);
                    gl_fail(text);
                }
            } else if (dj < 1e30 && win[3] - reach > dj + 10) {
                ++*hidden;
                if (differs) {
                    snprintf(text, sizeof text,
                             "%s frame %u: shape %d at pixel (%d, %d), depth %.1f (at least %.1f), "
                             "behind %.1f, drawn over it",
                             name, v->frame, part[i].kind, x, y, win[3], win[3] - reach, dj);
                    gl_fail(text);
                }
            }
        }
    }
    for (y = 0; y < v->h; ++y)
        for (x = 0; x < v->w; ++x) {
            const unsigned char *o = out + ((size_t)(v->h - 1 - y) * (size_t)v->w + (size_t)x) * 4;
            const uint8_t *f = px + ((size_t)y * (size_t)v->w + (size_t)x) * 4;

            same += o[0] == f[0] && o[1] == f[1] && o[2] == f[2];
        }
    if (same * 10 < (long)v->w * v->h * 7) {
        snprintf(text, sizeof text, "%s frame %u: only %ld of %d pixels are the frame's", name,
                 v->frame, same, v->w * v->h);
        gl_fail(text);
    }
}

static int gl_test(void)
{
    static rs_app app; /* its scenes must not move (settings.h) */
    static composite comp;
    static const unsigned frames[] = {60, 200, 330, 470};
    rs_settings s;
    view v;
    int c, hidden, shown;
    unsigned fi;

    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_WINDOW_HIDDEN);
    InitWindow(320, 240, "raylib-settings --gl-test");
    if (!IsWindowReady()) {
        printf("SKIP: no window (no display)\n");
        return 77;
    }
    composite_load(&comp);
    if (!comp.ready) {
        printf("FAIL %s\n", comp.error);
        CloseWindow();
        return 1;
    }
    rs_settings_console(&s);
    s.threads = 1, s.depth = 1;
    app.log_stderr = 1;
    memset(&v, 0, sizeof v);
    if (rs_start(&app, &s) != JB_OK) {
        printf("FAIL start: %s\n", app.message);
        composite_unload(&comp);
        CloseWindow();
        return 1;
    }
    for (c = 0; c < 2; ++c) {
        const char *name = c ? "2x 16:9 precise" : "1x";

        s.sw.scale = c ? 2 : 1, s.sw.widescreen = c, s.sw.precise = c;
        if (rs_apply(&app, &s) != JB_OK) {
            gl_fail(app.message);
            continue;
        }
        hidden = shown = 0;
        for (fi = 0; fi < sizeof frames / sizeof frames[0]; ++fi) {
            const uint8_t *px;
            const float *z;
            Image img;
            int w, h;

            if (rs_draw(&app, frames[fi], &px, &z, &w, &h) != JB_OK || z == NULL) {
                gl_fail(app.frame_error);
                continue;
            }
            upload(&v, px, z, w, h, app.shown_frame);
            frame_projection(&v, &app);
            draw_composite(&v, &comp, 0);
            if (!v.composited) {
                gl_fail(v.error[0] ? v.error : "not composited");
                continue;
            }
            img = LoadImageFromTexture(v.target.texture);
            if (img.data == NULL || img.width != w || img.height != h ||
                img.format != PIXELFORMAT_UNCOMPRESSED_R8G8B8A8) {
                gl_fail("the composite not read back");
            } else {
                gl_check(&v, &img, px, z, name, &hidden, &shown);
            }
            UnloadImage(img);
        }
        printf("%s   %-16s %d points hidden behind the frame, %d in front of it\n",
               hidden >= 3 && shown >= 3 ? "ok" : "FAIL", name, hidden, shown);
        if (hidden < 3 || shown < 3)
            ++gl_failures;
    }
    if (v.tex.id != 0)
        UnloadTexture(v.tex);
    if (v.depth.id != 0)
        UnloadTexture(v.depth);
    if (v.target.id != 0)
        UnloadRenderTexture(v.target);
    composite_unload(&comp);
    rs_stop(&app);
    CloseWindow();
    printf("%s: %d failure(s)\n", gl_failures ? "FAIL" : "PASS", gl_failures);
    return gl_failures != 0;
}

int main(int argc, char **argv)
{
    static rs_app app; /* its scenes must not move (settings.h): it stays here */
    static composite comp;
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
    start.depth = 1; /* the composite, at once */
    memset(&m, 0, sizeof m);
    memset(&v, 0, sizeof v);
    m.content_h = 1000; /* until it is first drawn */
    if (argc >= 2 && strcmp(argv[1], "--self-test") == 0) {
        if (argc == 2 || (argc == 3 && strcmp(argv[2], "--require-vulkan") == 0))
            return rs_self_test(argc == 3);
        argc = 0; /* the usage, below */
    }
    if (argc == 2 && strcmp(argv[1], "--gl-test") == 0)
        return gl_test();
    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--vulkan") == 0)
            start.backend = RS_VULKAN;
        else if (strcmp(argv[i], "--menu") == 0)
            m.open = 1;
        else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc)
            start.sw.scale = (int)strtol(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--widescreen") == 0)
            start.sw.widescreen = 1;
        else if (strcmp(argv[i], "--no-composite") == 0)
            start.depth = 0;
        else if (strcmp(argv[i], "--depth-view") == 0)
            m.depth_view = 1;
        else if (strcmp(argv[i], "--inflight") == 0)
            app.inflight = 1;
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc)
            max_frames = (unsigned)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc)
            shot = argv[++i];
        else
            break;
    }
    if (i < argc || argc == 0) {
        fprintf(stderr, "usage: raylib-settings [--vulkan] [--menu] [--scale N] [--widescreen]\n"
                        "                       [--no-composite] [--depth-view] [--inflight]\n"
                        "                       [--frames N] [--screenshot PATH]\n"
                        "       raylib-settings --self-test [--require-vulkan]\n"
                        "       raylib-settings --gl-test\n");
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
    composite_load(&comp);
    if (comp.error[0])
        fprintf(stderr, "raylib-settings: %s\n", comp.error);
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
            const float *z;
            int w, h;

            /* A frame that failed is not shown: the last good one stays. */
            if (rs_draw(&app, frame, &px, &z, &w, &h) == JB_OK) {
                upload(&v, px, z, w, h, app.shown_frame);
                frame_projection(&v, &app);
            }
            frame_ms = frame_ms * 0.9 + (GetTime() - t0) * 1000 * 0.1;
            redraw = 0;
            /* The menu shows a failure; stderr gets it once, not each frame. */
            if (strcmp(reported, app.frame_error) != 0) {
                if (app.frame_error[0])
                    fprintf(stderr, "raylib-settings: %s\n", app.frame_error);
                snprintf(reported, sizeof reported, "%s", app.frame_error);
            }
        }

        /* The composite, at the frame's own resolution, before the window's
           drawing; only while depth export is on (off, the example is as
           it was without it). */
        v.composited = 0;
        if (app.now.depth)
            draw_composite(&v, &comp, m.depth_view);

        BeginDrawing();
        ClearBackground(BLACK);
        show(&v);
        if (m.open) {
            quit = draw_menu(&m, &app, &v, &comp, frame_ms);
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
    if (v.depth.id != 0)
        UnloadTexture(v.depth);
    if (v.target.id != 0)
        UnloadRenderTexture(v.target);
    composite_unload(&comp);
    CloseWindow();
    rs_stop(&app);
    return 0;
}
