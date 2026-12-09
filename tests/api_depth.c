/*
 * api_depth: depth export (jb_set_depth_export, jb_frame_depth) through
 * <jitterbug.h> alone, on the backend jb_create gives: registered as it is
 * (the software backend) and with jb_create forced onto Vulkan
 * (vk_force.c). Self-checking, no stored hashes.
 *
 *   lifecycle   jb NULL; off: NULL and 0 x 0, not an error; on: the
 *               display's size at the scale, +INFINITY before any frame
 *               (display disabled); the same pointer from call to call;
 *               GP1(00h) keeps it on; a change of scale: +INFINITY at the
 *               new size; off again: NULL
 *   friendly    at 1x, 2x, 3x and 8x, GTE and float paths, 1 and 4
 *               threads, with precise vertices and perspective-correct
 *               textures off and on: a mesh quad facing the camera at 1000
 *               world units gives exactly 1000.0f; a blended quad nearer
 *               over part of it leaves its depth; a billboard at 800 units
 *               exactly 800.0f; the background layer's rectangle and the
 *               clear +INFINITY, the overlay's 0.0f; a 3D line from 500 to
 *               1500 units 750 (the harmonic mean, not the linear 1000)
 *               within 1% at its middle on the screen; both buffers
 *   colours     the same frames with depth export off and on: jb_frame's
 *               bytes equal
 *   threads     the friendly frame's depths at 1, 2, 4 and 8 threads, at
 *               each scale: the same floats
 *   console     a quad whose vertices the GTE projected (RTPT) gives
 *               their SZ (1000.0f where all three of its first triangle's
 *               are 1000; between 1000 and 1500 in its second); a polygon
 *               the GTE did not project, a rectangle and a line 0.0f;
 *               fills and loads +INFINITY; pixels the mask check keeps
 *               keep their depth; a 24-bit display 0.0f everywhere, a
 *               disabled one +INFINITY
 *   2D draws    jb_draw_poly and jb_draw_line past the GPU's limits and
 *               the frame's edges, and a scaled jb_draw_sprite across its
 *               corner, all cut by the splitter: 0.0f in the overlay,
 *               +INFINITY in the background (their vertices carry no
 *               depth, and none is read: valgrind found one read
 *               uninitialised)
 *   semi        a semi-transparent textured quad at SZ 1000 over a
 *               rectangle: its opaque texels 1000.0f, its transparent
 *               (0x0000) and blended (bit 15) ones the rectangle's 0.0f
 *   copies      jb_vram_copy +INFINITY where it copies, the mask check
 *               keeping its pixels' depths; the source keeps its own
 *   widescreen  jb_set_widescreen on and off: the depth frame 427 or 320
 *               wide, drawn where the display is
 *   toggled     jb_set_depth_export on or off within a frame: as it is at
 *               jb_end_frame
 *   extreme     z_far about 3e38 and 2e-26 (the GTE scale's exponent at
 *               both ends), both geometry paths: a quad's depth within a
 *               GTE unit of where it is
 *   memory      the context's allocator failing (on Vulkan, only the host
 *               memory it takes): jb_set_depth_export on fails and leaves
 *               it off, jb_frame_depth NULL and then the frame, and
 *               jb_set_scale with each of its allocations failing in turn
 *               keeps the scale, the depths and the picture as they were
 */
#include "api_test.h"

#include <math.h>

static uint32_t bits_of(float f)
{
    uint32_t b;

    memcpy(&b, &f, sizeof b);
    return b;
}

#define FAR_BITS 0x7f800000u

/* The depth jb_frame_depth gives at the centre of 1x pixel (x, y). */
static float depth_at(jb_context *jb, int scale, int x, int y)
{
    int w = 0, h = 0;
    const float *z = jb_frame_depth(jb, &w, &h);

    if (z == NULL || x * scale >= w || y * scale >= h)
        return -1.0f;
    return z[(size_t)(y * scale + scale / 2) * (size_t)w + (size_t)(x * scale + scale / 2)];
}

static int check_depth(const char *what, jb_context *jb, int scale, int x, int y, float want)
{
    float got = depth_at(jb, scale, x, y);

    if (check(what, (long long)bits_of(got), (long long)bits_of(want)))
        return 1;
    printf("  (%s at %d, %d, %dx: %g, want %g)\n", what, x, y, scale, (double)got, (double)want);
    return 0;
}

/* Every depth of the frame is the bits b. */
static void check_all(const char *what, jb_context *jb, uint32_t b)
{
    int w = 0, h = 0, bad = 0;
    const float *z = jb_frame_depth(jb, &w, &h);
    size_t i;

    check(what, z != NULL, 1);
    if (z == NULL)
        return;
    for (i = 0; i < (size_t)w * (size_t)h; ++i)
        bad += bits_of(z[i]) != b;
    check(what, bad, 0);
}

static jb_context *make(int scale, int threads)
{
    jb_config c;

    memset(&c, 0, sizeof c);
    c.scale = scale;
    c.threads = threads;
    return must_create(&c);
}

/* ------------------------------------------------------------------------ */

static void lifecycle(void)
{
    jb_context *jb = make(1, 1);
    int w = -1, h = -1;
    const float *a, *b;

    check("NULL", jb_set_depth_export(NULL, 1), JB_ERROR_INVALID_ARGUMENT);
    check("NULL frame", jb_frame_depth(NULL, &w, &h) == NULL, 1);
    check("off: NULL", jb_frame_depth(jb, &w, &h) == NULL, 1);
    check("off: width", w, 0);
    check("off: height", h, 0);
    check("off: no error", jb_check(jb, NULL), JB_OK);
    check("on", jb_set_depth_export(jb, 1), JB_OK);
    check("on again", jb_set_depth_export(jb, 7), JB_OK);
    a = jb_frame_depth(jb, &w, &h);
    check("on: width", w, 320);
    check("on: height", h, 240);
    check_all("on: nothing shown", jb, FAR_BITS);
    b = jb_frame_depth(jb, NULL, NULL);
    check("same pointer", a == b, 1);
    gp1(jb, 0x00000000u);
    check("GP1(00h) keeps it", jb_frame_depth(jb, NULL, NULL) != NULL, 1);
    check("scale 2", jb_set_scale(jb, 2), JB_OK);
    jb_frame_depth(jb, &w, &h);
    check("2x: width", w, 640);
    check("2x: height", h, 480);
    gp1(jb, 0x03000000u);
    check_all("2x: all far", jb, FAR_BITS);
    check("off", jb_set_depth_export(jb, 0), JB_OK);
    check("off: NULL again", jb_frame_depth(jb, &w, &h) == NULL, 1);
    check("off: 0 wide", w, 0);
    check("no error", jb_check(jb, NULL), JB_OK);
    jb_destroy(jb);
}

/* ------------------------------------------------------------------------ */

static const jb_gte_vec quad_pos[4] = {
    {-200, -200, 0}, {200, -200, 0}, {200, 200, 0}, {-200, 200, 0}};
static const jb_mesh_face quad_face[1] = {{{0, 1, 2, 3}, 4, 0}};

/* The quad with the model matrix model. */
static void draw_quad_model(jb_context *jb, const jb_mat4 *model, int blend)
{
    jb_material m;
    jb_mesh mesh;

    memset(&m, 0, sizeof m);
    m.color = JB_RGB(200, 100, 50);
    m.blend = blend;
    m.unlit = 1;
    m.double_sided = 1;
    memset(&mesh, 0, sizeof mesh);
    mesh.vertex_count = 4;
    mesh.positions = quad_pos;
    mesh.face_count = 1;
    mesh.faces = quad_face;
    mesh.material_count = 1;
    mesh.materials = &m;
    if (!check("jb_draw_mesh", jb_draw_mesh(jb, &mesh, model), JB_OK)) {
        const char *why = "";

        jb_check(jb, &why);
        printf("  (%s)\n", why);
    }
}

static void draw_quad(jb_context *jb, float x, float z, float size, int blend)
{
    jb_mat4 t = jb_mat4_translate(x, 0.0f, z), s = jb_mat4_scale(size, size, 1.0f);
    jb_mat4 model = jb_mat4_mul(&t, &s);

    draw_quad_model(jb, &model, blend);
}

/* The friendly frame. */
static void friendly_frame(jb_context *jb)
{
    jb_rect r;
    jb_billboard bb;
    jb_line3d ln;

    check("begin", jb_begin_frame(jb, JB_RGB(10, 20, 30)), JB_OK);
    memset(&r, 0, sizeof r);
    jb_set_layer(jb, JB_LAYER_BACKGROUND);
    r.w = 40;
    r.h = 40;
    r.color = JB_RGB(0, 200, 0);
    check("background rect", jb_draw_rect(jb, &r), JB_OK);
    jb_set_layer(jb, JB_LAYER_OVERLAY);
    /* 1000 units away, 200 wide (about 42 pixels at H 208), centred */
    draw_quad(jb, 0.0f, -1000.0f, 0.5f, JB_BLEND_NONE);
    /* nearer and blended, over its left part */
    draw_quad(jb, -60.0f, -600.0f, 0.1f, JB_BLEND_HALF);
    memset(&bb, 0, sizeof bb);
    bb.position.y = 150.0f;
    bb.position.z = -800.0f;
    bb.width = 40.0f;
    bb.height = 40.0f;
    bb.tint = JB_RGB(255, 255, 255);
    check("billboard", jb_draw_billboard(jb, &bb), JB_OK);
    memset(&ln, 0, sizeof ln);
    ln.a.x = -300.0f;
    ln.a.y = -100.0f;
    ln.a.z = -500.0f;
    ln.b.x = 300.0f;
    ln.b.y = -100.0f;
    ln.b.z = -1500.0f;
    ln.color_a = ln.color_b = JB_RGB(255, 255, 0);
    check("line3d", jb_draw_line3d(jb, &ln), JB_OK);
    r.y = 200;
    r.w = 30;
    r.h = 30;
    r.color = JB_RGB(255, 0, 255);
    check("overlay rect", jb_draw_rect(jb, &r), JB_OK);
    check("end", jb_end_frame(jb), JB_OK);
}

/* The 3D line's depth in column x, whichever row it is in there. */
static float line_in_column(jb_context *jb, int scale, int x)
{
    int w = 0, h = 0, y;
    const float *z = jb_frame_depth(jb, &w, &h);

    if (z == NULL)
        return -1.0f;
    /* the line runs from about row 162 down the screen to 134 */
    for (y = 125 * scale; y < 172 * scale; ++y) {
        float d = z[(size_t)y * (size_t)w + (size_t)(x * scale + scale / 2)];

        if (d > 400.0f && d < 1600.0f)
            return d;
    }
    return -1.0f;
}

static void friendly(int scale, int threads, int geometry, int options)
{
    jb_context *jb = make(scale, threads);
    int before = api_t.failures;
    float mid;

    jb_set_geometry(jb, geometry);
    jb_set_precise_vertices(jb, options);
    jb_set_perspective_correct(jb, options);
    check("on", jb_set_depth_export(jb, 1), JB_OK);
    friendly_frame(jb);
    check_depth("quad at 1000", jb, scale, 170, 110, 1000.0f);
    check_depth("quad under the blend", jb, scale, 142, 120, 1000.0f);
    check_depth("billboard at 800", jb, scale, 160, 81, 800.0f);
    check_depth("background far", jb, scale, 20, 20, INFINITY);
    check_depth("clear far", jb, scale, 300, 10, INFINITY);
    check_depth("overlay front", jb, scale, 15, 215, 0.0f);
    /* the line's middle on the screen, (35.2 + 201.6) / 2 */
    mid = line_in_column(jb, scale, 118);
    if (!check("line: perspective-correct", mid > 742.0f && mid < 758.0f, 1))
        printf("  (line middle %g, want about 750)\n", (double)mid);
    /* The next frame draws into the other buffer, and shows it. */
    friendly_frame(jb);
    check_depth("second buffer: quad", jb, scale, 170, 110, 1000.0f);
    check_depth("second buffer: overlay", jb, scale, 15, 215, 0.0f);
    check_depth("second buffer: clear", jb, scale, 300, 10, INFINITY);
    if (api_t.failures > before)
        printf("  (in %dx, %d threads, geometry %d, options %d)\n", scale, threads, geometry,
               options);
    jb_destroy(jb);
}

/* jb_frame with depth export off and on: the same bytes. */
static void colours(int scale, int threads, int options)
{
    jb_context *a = make(scale, threads), *b = make(scale, threads);
    int wa = 0, ha = 0, wb = 0, hb = 0, k;
    uint8_t *ca;
    const uint8_t *fa, *fb;

    for (k = 0; k < 2; ++k) {
        jb_context *jb = k ? b : a;

        jb_set_precise_vertices(jb, options);
        jb_set_perspective_correct(jb, options);
    }
    check("on", jb_set_depth_export(b, 1), JB_OK);
    friendly_frame(a);
    friendly_frame(b);
    fa = jb_frame(a, &wa, &ha);
    ca = must_alloc((size_t)wa * (size_t)ha * 4);
    if (fa != NULL)
        memcpy(ca, fa, (size_t)wa * (size_t)ha * 4);
    fb = jb_frame(b, &wb, &hb);
    check("colours: size", wa == wb && ha == hb, 1);
    check("colours: the same",
          fa != NULL && fb != NULL && memcmp(ca, fb, (size_t)wa * (size_t)ha * 4) == 0, 1);
    free(ca);
    jb_destroy(a);
    jb_destroy(b);
}

/* The friendly frame's depth at 1, 2, 4 and 8 threads: the same floats. */
static void threads(int scale)
{
    float *first = NULL;
    int t, w0 = 0, h0 = 0;

    for (t = 1; t <= 8; t *= 2) {
        jb_context *jb = make(scale, t);
        int w = 0, h = 0;
        const float *z;

        jb_set_perspective_correct(jb, 1);
        check("on", jb_set_depth_export(jb, 1), JB_OK);
        friendly_frame(jb);
        z = jb_frame_depth(jb, &w, &h);
        check("threads: depth", z != NULL, 1);
        if (z != NULL && first == NULL) {
            first = must_alloc((size_t)w * (size_t)h * sizeof *first);
            memcpy(first, z, (size_t)w * (size_t)h * sizeof *first);
            w0 = w;
            h0 = h;
        } else if (z != NULL) {
            check("threads: the same depths",
                  w == w0 && h == h0 && memcmp(first, z, (size_t)w * (size_t)h * sizeof *z) == 0,
                  1);
        }
        jb_destroy(jb);
    }
    free(first);
}

/* ------------------------------------------------------------------------ */

/* A 15-bit texture of w x h texels, each texel[i % n]. */
static jb_texture texture15(jb_context *jb, int w, int h, const uint16_t *texel, int n)
{
    uint16_t pix[64 * 64];
    jb_texture_desc d;
    jb_texture t;
    int i;

    for (i = 0; i < w * h; ++i)
        pix[i] = texel[i % n];
    memset(&d, 0, sizeof d);
    d.width = w;
    d.height = h;
    d.depth = JB_TEX_15BIT;
    d.texels = pix;
    memset(&t, 0, sizeof t);
    check("texture", jb_texture_create(jb, &d, &t), JB_OK);
    return t;
}

/* The friendly level's 2D draws that the splitter cuts (jb_draw_poly and
   jb_draw_line past the GPU's limits and the frame's edges, a scaled
   jb_draw_sprite across the frame's corner): their pieces 0.0f in the
   overlay, +INFINITY in the background, the clear +INFINITY. Their
   vertices have no depth: none is read (valgrind, the sanitizers). */
static void draws2d(int scale)
{
    static const uint16_t white = 0x7fff;
    jb_context *jb = make(scale, 1);
    jb_texture t;
    jb_poly p;
    jb_line l;
    jb_sprite s;
    int i, before = api_t.failures;

    check("on", jb_set_depth_export(jb, 1), JB_OK);
    t = texture15(jb, 16, 16, &white, 1);
    check("begin", jb_begin_frame(jb, JB_RGB(0, 0, 0)), JB_OK);
    /* the background: a quad over the right half, 1300 x 800, cut */
    jb_set_layer(jb, JB_LAYER_BACKGROUND);
    memset(&p, 0, sizeof p);
    p.vertices = 4;
    p.gouraud = 1;
    p.v[0].x = 200, p.v[0].y = -300;
    p.v[1].x = 1000, p.v[1].y = -280;
    p.v[2].x = 220, p.v[2].y = 500;
    p.v[3].x = 1010, p.v[3].y = 510;
    for (i = 0; i < 4; ++i)
        p.v[i].color = JB_RGB(40 * i, 255 - 40 * i, 90);
    check("background poly", jb_draw_poly(jb, &p), JB_OK);
    /* the overlay: a quad over the top left, 1300 wide, cut */
    jb_set_layer(jb, JB_LAYER_OVERLAY);
    p.v[0].x = -600, p.v[0].y = -300;
    p.v[1].x = 120, p.v[1].y = -300;
    p.v[2].x = -600, p.v[2].y = 100;
    p.v[3].x = 700, p.v[3].y = 80;
    check("overlay poly", jb_draw_poly(jb, &p), JB_OK);
    /* a Gouraud line across the frame from far outside it, row 180 */
    memset(&l, 0, sizeof l);
    l.gouraud = 1;
    l.v[0].x = -1000, l.v[0].y = 180;
    l.v[1].x = 1000, l.v[1].y = 180;
    l.v[0].color = JB_RGB(255, 0, 0);
    l.v[1].color = JB_RGB(0, 0, 255);
    check("line", jb_draw_line(jb, &l), JB_OK);
    /* a sprite 16 x 16 shown 64 x 64 over the bottom right corner */
    memset(&s, 0, sizeof s);
    s.texture = &t;
    s.x = 290, s.y = 210;
    s.w = 64, s.h = 64;
    check("scaled sprite", jb_draw_sprite(jb, &s), JB_OK);
    check("end", jb_end_frame(jb), JB_OK);
    check_depth("2D: overlay poly", jb, scale, 10, 10, 0.0f);
    check_depth("2D: background poly", jb, scale, 280, 100, INFINITY);
    check_depth("2D: line", jb, scale, 160, 180, 0.0f);
    check_depth("2D: beside the line", jb, scale, 160, 186, INFINITY);
    check_depth("2D: scaled sprite", jb, scale, 310, 230, 0.0f);
    check_depth("2D: clear", jb, scale, 60, 220, INFINITY);
    if (api_t.failures > before)
        printf("  (2D draws at %dx)\n", scale);
    jb_destroy(jb);
}

/* ------------------------------------------------------------------------ */

static void console(int scale)
{
    jb_context *jb = make(scale, 1);
    static const jb_gte_vec v[4] = {
        {-100, -100, 0}, {100, -100, 0}, {-100, 100, 0}, {100, 100, 500}};
    jb_gte_matrix rot;
    uint32_t sxy[4];
    uint16_t sz[4], pix[16];
    jb_poly p;
    jb_rect r;
    jb_line l;
    float d;
    int i;

    check("on", jb_set_depth_export(jb, 1), JB_OK);
    gp1(jb, 0x03000000u);
    check("area", jb_set_draw_area(jb, 0, 0, 319, 239), JB_OK);
    check_all("console: nothing yet", jb, FAR_BITS);
    memset(&rot, 0, sizeof rot);
    rot.m[0][0] = rot.m[1][1] = rot.m[2][2] = 4096;
    jb_gte_set_matrix(jb, JB_GTE_ROTATION, &rot);
    jb_gte_set_vector(jb, JB_GTE_TRANSLATION, 0, 0, 1000);
    jb_gte_write(jb, JB_GTE_OFX, 160u << 16);
    jb_gte_write(jb, JB_GTE_OFY, 120u << 16);
    jb_gte_write(jb, JB_GTE_H, 200);
    jb_gte_begin_frame(jb);
    check("project", jb_gte_project(jb, v, 4, sxy, sz, NULL), JB_OK);
    check("SZ", sz[0] == 1000 && sz[1] == 1000 && sz[2] == 1000 && sz[3] == 1500, 1);
    /* On the screen: (140, 100), (180, 100), (140, 140) at SZ 1000 and
       (173, 133) at 1500. Pixels the mask check keeps: loaded with bit
       15 (depth +INFINITY). */
    for (i = 0; i < 16; ++i)
        pix[i] = 0x801f;
    check("load", jb_vram_load(jb, 156, 112, 4, 4, pix), JB_OK);
    jb_set_mask(jb, 0, 1);
    memset(&p, 0, sizeof p);
    p.vertices = 4;
    for (i = 0; i < 4; ++i) {
        p.v[i].x = JB_GTE_SX(sxy[i]);
        p.v[i].y = JB_GTE_SY(sxy[i]);
        p.v[i].color = JB_RGB(255, 255, 255);
    }
    check("poly", jb_prim_poly(jb, &p), JB_OK);
    jb_set_mask(jb, 0, 0);
    check_depth("console: SZ 1000", jb, scale, 148, 106, 1000.0f);
    check_depth("console: kept by the mask", jb, scale, 157, 113, INFINITY);
    d = depth_at(jb, scale, 172, 128);
    if (!check("console: second triangle between", d > 1000.0f && d < 1500.0f, 1))
        printf("  (%g at %dx)\n", (double)d, scale);
    /* A polygon the GTE did not project, a rectangle, a line: in front. */
    p.vertices = 3;
    p.v[0].x = 10, p.v[0].y = 180;
    p.v[1].x = 60, p.v[1].y = 180;
    p.v[2].x = 10, p.v[2].y = 230;
    check("unprojected poly", jb_prim_poly(jb, &p), JB_OK);
    check_depth("console: unprojected", jb, scale, 20, 190, 0.0f);
    memset(&r, 0, sizeof r);
    r.x = 250, r.y = 10, r.w = 20, r.h = 20;
    r.color = JB_RGB(1, 2, 3);
    check("rect", jb_prim_rect(jb, &r), JB_OK);
    check_depth("console: rect", jb, scale, 255, 15, 0.0f);
    memset(&l, 0, sizeof l);
    l.v[0].x = 250, l.v[0].y = 100;
    l.v[1].x = 300, l.v[1].y = 100;
    l.v[0].color = l.v[1].color = JB_RGB(9, 9, 9);
    check("line", jb_prim_line(jb, &l), JB_OK);
    check_depth("console: line", jb, scale, 270, 100, 0.0f);
    /* A fill and a load put content in place without a depth. */
    check("fill", jb_vram_fill(jb, 96, 64, 32, 16, JB_RGB(5, 5, 5)), JB_OK);
    check_depth("console: fill", jb, scale, 100, 70, INFINITY);
    check("load 2", jb_vram_load(jb, 250, 10, 4, 4, pix), JB_OK);
    check_depth("console: load", jb, scale, 251, 11, INFINITY);
    check_depth("console: rect beside the load", jb, scale, 260, 20, 0.0f);
    /* 24-bit: covering; disabled: nothing shown. */
    gp1(jb, 0x08000010u);
    check_all("console: 24-bit", jb, 0u);
    gp1(jb, 0x08000000u);
    gp1(jb, 0x03000001u);
    check_all("console: disabled", jb, FAR_BITS);
    jb_destroy(jb);
}

/* ------------------------------------------------------------------------ */

/* GTE projection as console() sets it: identity rotation, translation
   (0, 0, 1000), the screen's centre at (160, 120), H 200. */
static void gte_setup(jb_context *jb)
{
    jb_gte_matrix rot;

    memset(&rot, 0, sizeof rot);
    rot.m[0][0] = rot.m[1][1] = rot.m[2][2] = 4096;
    jb_gte_set_matrix(jb, JB_GTE_ROTATION, &rot);
    jb_gte_set_vector(jb, JB_GTE_TRANSLATION, 0, 0, 1000);
    jb_gte_write(jb, JB_GTE_OFX, 160u << 16);
    jb_gte_write(jb, JB_GTE_OFY, 120u << 16);
    jb_gte_write(jb, JB_GTE_H, 200);
}

/* A semi-transparent textured quad at SZ 1000 over a rectangle in front
   (0.0f): its texels, in columns of ten pixels, transparent (0x0000),
   opaque, semi-transparent (bit 15) and opaque again. Only the opaque
   ones write their depth; the transparent and the blended keep what is
   beneath. */
static void textured_semi(int scale)
{
    static const jb_gte_vec v[4] = {{-200, -200, 0}, {0, -200, 0}, {-200, 0, 0}, {0, 0, 0}};
    static const uint16_t cols[4] = {0x0000, 0x03e0, 0x801f, 0x7c00};
    jb_context *jb = make(scale, 1);
    jb_texture t;
    jb_poly p;
    jb_rect r;
    uint32_t sxy[4];
    uint16_t sz[4], pix[40];
    int i, before = api_t.failures;

    check("on", jb_set_depth_export(jb, 1), JB_OK);
    gp1(jb, 0x03000000u);
    check("area", jb_set_draw_area(jb, 0, 0, 319, 239), JB_OK);
    for (i = 0; i < 40; ++i)
        pix[i] = cols[i / 10];
    t = texture15(jb, 40, 1, pix, 40);
    memset(&r, 0, sizeof r);
    r.x = 100, r.y = 60, r.w = 100, r.h = 100;
    r.color = JB_RGB(10, 200, 30);
    check("rect beneath", jb_prim_rect(jb, &r), JB_OK);
    gte_setup(jb);
    jb_gte_begin_frame(jb);
    check("project", jb_gte_project(jb, v, 4, sxy, sz, NULL), JB_OK);
    /* (120, 80) to (160, 120), all at SZ 1000 */
    memset(&p, 0, sizeof p);
    p.vertices = 4;
    p.blend = JB_BLEND_HALF;
    p.texture = &t;
    for (i = 0; i < 4; ++i) {
        p.v[i].x = JB_GTE_SX(sxy[i]);
        p.v[i].y = JB_GTE_SY(sxy[i]);
        p.v[i].color = JB_RGB(128, 128, 128);
        p.v[i].u = t.u + (i & 1 ? 39 : 0);
        p.v[i].v = t.v;
    }
    check("textured semi-transparent quad", jb_prim_poly(jb, &p), JB_OK);
    check_depth("semi: transparent texels keep it", jb, scale, 124, 100, 0.0f);
    check_depth("semi: opaque texels write theirs", jb, scale, 134, 100, 1000.0f);
    check_depth("semi: blended texels keep it", jb, scale, 144, 100, 0.0f);
    check_depth("semi: opaque again", jb, scale, 155, 100, 1000.0f);
    check_depth("semi: the rect beside", jb, scale, 180, 100, 0.0f);
    if (api_t.failures > before)
        printf("  (textured semi-transparent at %dx)\n", scale);
    jb_destroy(jb);
}

/* jb_vram_copy: what it copies is +INFINITY; with the mask check on, the
   pixels whose mask bit keeps them keep their depth too. */
static void copies(int scale)
{
    jb_context *jb = make(scale, 1);
    jb_rect r;
    int before = api_t.failures;

    check("on", jb_set_depth_export(jb, 1), JB_OK);
    gp1(jb, 0x03000000u);
    check("area", jb_set_draw_area(jb, 0, 0, 319, 239), JB_OK);
    memset(&r, 0, sizeof r);
    r.w = 20, r.h = 20;
    r.color = JB_RGB(200, 0, 0);
    /* (10, 10) with the mask bit set, (40, 10) and (10, 60) without */
    jb_set_mask(jb, 1, 0);
    r.x = 10, r.y = 10;
    check("masked rect", jb_prim_rect(jb, &r), JB_OK);
    jb_set_mask(jb, 0, 0);
    r.x = 40;
    check("rect", jb_prim_rect(jb, &r), JB_OK);
    r.x = 10, r.y = 60;
    check("rect 2", jb_prim_rect(jb, &r), JB_OK);
    check_depth("copy: drawn", jb, scale, 15, 15, 0.0f);
    /* over both of the first two, checking the mask */
    jb_set_mask(jb, 0, 1);
    check("copy checking the mask", jb_vram_copy(jb, 200, 150, 10, 10, 50, 20), JB_OK);
    check_depth("copy: kept by the mask", jb, scale, 15, 15, 0.0f);
    check_depth("copy: copied over", jb, scale, 45, 15, INFINITY);
    /* without the check, over the third */
    jb_set_mask(jb, 0, 0);
    check("copy", jb_vram_copy(jb, 200, 150, 10, 60, 20, 20), JB_OK);
    check_depth("copy: copied without the check", jb, scale, 15, 65, INFINITY);
    /* a copy of drawn pixels does not carry their depth */
    r.x = 100, r.y = 100;
    check("rect 3", jb_prim_rect(jb, &r), JB_OK);
    check("copy of drawn pixels", jb_vram_copy(jb, 100, 100, 150, 100, 20, 20), JB_OK);
    check_depth("copy: the source keeps its", jb, scale, 105, 105, 0.0f);
    check_depth("copy: the copy has none", jb, scale, 155, 105, INFINITY);
    if (api_t.failures > before)
        printf("  (copies at %dx)\n", scale);
    jb_destroy(jb);
}

/* A frame with one overlay rectangle at (x, 20), 20 x 20. */
static void rect_frame(jb_context *jb, int x)
{
    jb_rect r;

    memset(&r, 0, sizeof r);
    r.x = x, r.y = 20, r.w = 20, r.h = 20;
    r.color = JB_RGB(0, 0, 255);
    check("begin", jb_begin_frame(jb, JB_RGB(10, 20, 30)), JB_OK);
    check("rect", jb_draw_rect(jb, &r), JB_OK);
    check("end", jb_end_frame(jb), JB_OK);
}

/* jb_set_widescreen on and off with depth export on: the depth frame's
   size follows the display, and the plane holds both widths. */
static void widescreen(int scale)
{
    jb_config c;
    jb_context *jb;
    int w = 0, h = 0, before = api_t.failures;

    memset(&c, 0, sizeof c);
    c.scale = scale;
    c.threads = 1;
    c.widescreen = 1;
    jb = must_create(&c);
    check("widescreen off", jb_set_widescreen(jb, 0), JB_OK);
    check("on", jb_set_depth_export(jb, 1), JB_OK);
    rect_frame(jb, 300);
    jb_frame_depth(jb, &w, &h);
    check("320 wide", w == 320 * scale && h == 240 * scale, 1);
    check_depth("320: rect", jb, scale, 305, 25, 0.0f);
    check("widescreen on", jb_set_widescreen(jb, 1), JB_OK);
    rect_frame(jb, 400);
    jb_frame_depth(jb, &w, &h);
    check("427 wide", w == 427 * scale && h == 240 * scale, 1);
    check_depth("427: rect", jb, scale, 405, 25, 0.0f);
    check_depth("427: clear", jb, scale, 305, 25, INFINITY);
    check("widescreen off again", jb_set_widescreen(jb, 0), JB_OK);
    rect_frame(jb, 10);
    rect_frame(jb, 300);
    jb_frame_depth(jb, &w, &h);
    check("320 wide again", w == 320 * scale && h == 240 * scale, 1);
    check_depth("320 again: rect", jb, scale, 305, 25, 0.0f);
    check_depth("320 again: clear", jb, scale, 15, 25, INFINITY);
    if (api_t.failures > before)
        printf("  (widescreen at %dx)\n", scale);
    jb_destroy(jb);
}

/* jb_set_depth_export within a frame: the frame's records take it as it
   is at jb_end_frame. */
static void toggle_in_frame(int scale)
{
    jb_context *jb = make(scale, 1);
    int before = api_t.failures;

    /* off at the draws, on at the end: their depths */
    check("begin", jb_begin_frame(jb, JB_RGB(0, 0, 0)), JB_OK);
    draw_quad(jb, 0.0f, -1000.0f, 0.5f, JB_BLEND_NONE);
    check("on in the frame", jb_set_depth_export(jb, 1), JB_OK);
    check("end", jb_end_frame(jb), JB_OK);
    check_depth("toggled on: quad", jb, scale, 170, 110, 1000.0f);
    check_depth("toggled on: clear", jb, scale, 300, 10, INFINITY);
    /* on at the draws, off at the end: none; on again, all far */
    check("begin 2", jb_begin_frame(jb, JB_RGB(0, 0, 0)), JB_OK);
    draw_quad(jb, 0.0f, -1000.0f, 0.5f, JB_BLEND_NONE);
    check("off in the frame", jb_set_depth_export(jb, 0), JB_OK);
    check("end 2", jb_end_frame(jb), JB_OK);
    check("toggled off: none", jb_frame_depth(jb, NULL, NULL) == NULL, 1);
    check("on after", jb_set_depth_export(jb, 1), JB_OK);
    check_all("toggled off: nothing drawn with depth", jb, FAR_BITS);
    if (api_t.failures > before)
        printf("  (toggled within a frame at %dx)\n", scale);
    jb_destroy(jb);
}

/* The camera's z_far at the extremes of its exponent: about 3e38 (GTE
   units 2^113 world units: the smallest scale) and 2e-26 (2^-100, the
   largest), a quad facing the camera at half of it, on both geometry
   paths: its depth within one GTE unit (1/16384 of z_far) of where it is,
   at its corner and centre. */
static void extreme_far(int scale)
{
    static const float fars[2] = {3e38f, 2e-26f};
    int k, g;

    for (k = 0; k < 2; ++k)
        for (g = 0; g < 2; ++g) {
            jb_context *jb = make(scale, 1);
            jb_camera cam;
            float z_far = fars[k], at = z_far * 0.5f, d, tol = z_far / 16384.0f;
            int before = api_t.failures;

            memset(&cam, 0, sizeof cam);
            cam.z_far = z_far;
            cam.z_near = z_far / 100.0f;
            check("camera", jb_set_camera(jb, &cam), JB_OK);
            jb_set_geometry(jb, g);
            check("on", jb_set_depth_export(jb, 1), JB_OK);
            check("begin", jb_begin_frame(jb, JB_RGB(0, 0, 0)), JB_OK);
            /* at / 10 wide, some 20 pixels at the default view's 60
               degrees, scaled alike in z (the GTE's matrix elements
               within its range) */
            {
                jb_mat4 t = jb_mat4_translate(0.0f, 0.0f, -at);
                jb_mat4 sc = jb_mat4_scale(at / 4000.0f, at / 4000.0f, at / 4000.0f);
                jb_mat4 model = jb_mat4_mul(&t, &sc);

                draw_quad_model(jb, &model, JB_BLEND_NONE);
            }
            if (!check("end", jb_end_frame(jb), JB_OK)) {
                const char *why = "";

                jb_check(jb, &why);
                printf("  (z_far %g, geometry %d: %s)\n", (double)z_far, g, why);
            }
            d = depth_at(jb, scale, 160, 120);
            if (!check("extreme z_far: the quad's depth", d > at - tol && d < at + tol, 1))
                printf("  (z_far %g, geometry %d, %dx: %g, want %g)\n", (double)z_far, g, scale,
                       (double)d, (double)at);
            d = depth_at(jb, scale, 300, 10);
            check("extreme z_far: the clear", (long long)bits_of(d), FAR_BITS);
            if (api_t.failures > before)
                printf("  (extreme z_far %g at %dx, geometry %d)\n", (double)z_far, scale, g);
            jb_destroy(jb);
        }
}

/* An allocator whose n-th allocation from now fails (0: none). */
typedef struct {
    long count, fail_at;
} failing;

static void *failing_alloc(void *user, size_t size)
{
    failing *f = user;

    if (f->fail_at > 0 && ++f->count == f->fail_at)
        return NULL;
    return malloc(size);
}

static void failing_free(void *user, void *ptr)
{
    (void)user;
    free(ptr);
}

/* Without memory, through the context's allocator (on Vulkan, the host
   memory it takes; the device's own may never fail): jb_set_depth_export
   on fails and leaves it off; jb_frame_depth gives NULL and then the
   frame; jb_set_scale fails, the k-th allocation of the change failing
   in turn, leaving the scale and every depth as they were (and the
   picture), until the change succeeds, all +INFINITY at the new size. */
static void out_of_memory(int from, int to)
{
    failing f = {0, 0};
    jb_config c;
    jb_context *jb;
    const float *z;
    float *was = NULL;
    uint8_t *pic = NULL;
    int w = 0, h = 0, fw = 0, fh = 0, k, r, before = api_t.failures;
    const uint8_t *fr;

    memset(&c, 0, sizeof c);
    c.scale = from;
    c.threads = 1;
    c.alloc = failing_alloc;
    c.free = failing_free;
    c.alloc_user = &f;
    jb = must_create(&c);
    for (k = 1; k < 64; ++k) {
        f.count = 0, f.fail_at = k;
        r = jb_set_depth_export(jb, 1);
        f.fail_at = 0;
        if (r == JB_OK)
            break;
        check("jb_set_depth_export without memory", r, JB_ERROR_OUT_OF_MEMORY);
        check("jb_set_depth_export without memory: off", jb_frame_depth(jb, NULL, NULL) == NULL,
              1);
    }
    check("jb_set_depth_export", r, JB_OK);
    jb_check(jb, NULL); /* the failures above, latched */
    friendly_frame(jb);
    f.count = 0, f.fail_at = 1;
    z = jb_frame_depth(jb, &w, &h);
    f.fail_at = 0;
    check("jb_frame_depth without memory: NULL", z == NULL && w == 0 && h == 0, 1);
    check("jb_frame_depth without memory: the error", jb_check(jb, NULL),
          JB_ERROR_OUT_OF_MEMORY);
    check("jb_frame_depth without memory: once", jb_check(jb, NULL), JB_OK);
    z = jb_frame_depth(jb, &w, &h);
    check("jb_frame_depth after", z != NULL && w == 320 * from && h == 240 * from, 1);
    if (z == NULL)
        goto done;
    was = must_alloc((size_t)w * h * sizeof *was);
    memcpy(was, z, (size_t)w * h * sizeof *was);
    fr = jb_frame(jb, &fw, &fh);
    pic = must_alloc((size_t)fw * fh * 4);
    if (fr != NULL)
        memcpy(pic, fr, (size_t)fw * fh * 4);
    for (k = 1; k < 64; ++k) {
        int w2 = 0, h2 = 0;

        f.count = 0, f.fail_at = k;
        r = jb_set_scale(jb, to);
        f.fail_at = 0;
        if (r == JB_OK)
            break;
        check("jb_set_scale without memory", r, JB_ERROR_OUT_OF_MEMORY);
        jb_check(jb, NULL);
        z = jb_frame_depth(jb, &w2, &h2);
        if (!check("jb_set_scale without memory: the depths as they were",
                   z != NULL && w2 == w && h2 == h &&
                       memcmp(z, was, (size_t)w * h * sizeof *was) == 0,
                   1))
            printf("  (allocation %d failing, %dx to %dx)\n", k, from, to);
        fr = jb_frame(jb, &w2, &h2);
        check("jb_set_scale without memory: the picture as it was",
              fr != NULL && w2 == fw && h2 == fh && memcmp(fr, pic, (size_t)fw * fh * 4) == 0, 1);
    }
    check("jb_set_scale", r, JB_OK);
    z = jb_frame_depth(jb, &w, &h);
    check("jb_set_scale: the new size", z != NULL && w == 320 * to && h == 240 * to, 1);
    check_all("jb_set_scale: all far", jb, FAR_BITS);
done:
    if (api_t.failures > before)
        printf("  (without memory, %dx to %dx)\n", from, to);
    free(was);
    free(pic);
    jb_destroy(jb);
}

/* api_depth [--short]: --short (the Vulkan run, on lavapipe) checks 1x
   and 3x, on one thread but where threads are compared. */
int main(int argc, char **argv)
{
    static const int scales[] = {1, 3, 2, 8};
    int ns = argc > 1 && strcmp(argv[1], "--short") == 0 ? 2 : 4, nt = ns == 2 ? 1 : 4;
    int si, t, g, o;

    lifecycle();
    for (si = 0; si < ns; ++si)
        for (t = 1; t <= nt; t += 3)
            for (g = 0; g < 2; ++g)
                for (o = 0; o < 2; ++o)
                    friendly(scales[si], t, g, o);
    for (si = 0; si < ns; ++si)
        for (o = 0; o < 2; ++o)
            colours(scales[si], si == 2 ? 4 : 1, o);
    for (si = 0; si < ns; ++si)
        threads(scales[si]);
    for (si = 0; si < ns; ++si)
        console(scales[si]);
    for (si = 0; si < ns; ++si) {
        draws2d(scales[si]);
        textured_semi(scales[si]);
        copies(scales[si]);
        widescreen(scales[si]);
        toggle_in_frame(scales[si]);
        extreme_far(scales[si]);
    }
    out_of_memory(1, 2);
    out_of_memory(2, 3);
    out_of_memory(3, 1);
    return finish("api_depth");
}
