/*
 * api_debug: debug draw IDs (jb_set_debug_ids, jb_frame_ids,
 * jb_debug_label, jb_debug_record, jb_debug_record_count) through
 * <jitterbug.h> alone, on the backend jb_create gives: registered as it is
 * (the software backend) and with jb_create forced onto Vulkan
 * (vk_force.c). Self-checking, no stored hashes.
 *
 *   off          NULL and 0 x 0 from jb_frame_ids, labels a no-op, no
 *                records, every error path, NULL contexts
 *   scene        at 1x, 3x, 2x and 8x, GTE and float paths, 1 and 4
 *                threads, precise vertices and perspective-correct
 *                texturing off and on: the IDs of a background rectangle,
 *                a mesh face, a blended face over it (which keeps the
 *                face's ID beneath), a billboard, a 3D line, an overlay
 *                rectangle, a console rectangle drawn during the frame
 *                (JB_DEBUG_ID_CONSOLE) and the clear (JB_DEBUG_ID_NONE),
 *                in both buffers; the records' kinds, labels, layers,
 *                faces, biases and the order of their buckets and OTZ
 *   threads      the scene's IDs at 1, 2, 4 and 8 threads: the same
 *   colours      jb_frame's bytes the same with debug IDs on and off
 *   texels       a billboard's transparent texels and a blended one's
 *                semi-transparent texels keep the ID beneath, opaque
 *                texels write their own; pixels the mask check keeps
 *                keep theirs
 *   flags        a floor through the near plane (JB_DEBUG_CLIPPED, and
 *                JB_DEBUG_BUCKETS where its two triangles sort apart), a
 *                subdivided face (JB_DEBUG_SUBDIVIDED, many records, one
 *                ID), a billboard with a sort point (JB_DEBUG_SORT_POINT,
 *                the bucket and OTZ of a billboard at that point), depth
 *                bias moving OTZ, a face culled taking no ID; 3D lines cut
 *                at the near and far planes, the band and to the frame
 *                (JB_DEBUG_CLIPPED), and not over the frame's edge alone
 *   toggles      with depth export: jb_frame_depth NULL while on, export's
 *                setting changed meanwhile and holding after, every depth
 *                +INFINITY after; a change of scale; a 24-bit and a
 *                disabled display
 *   memory       the context's allocator failing in jb_set_debug_ids, in
 *                a draw's description (that draw fails and takes no ID,
 *                text with VRAM untouched; draws that record nothing never
 *                fail), in jb_debug_label (the label before kept) and in
 *                jb_frame_ids
 *   regressions  a polygon the splitter leaves out tells nothing of its
 *                face's description; the other buffer's IDs are
 *                JB_DEBUG_ID_OTHER; the recipe's near tie between corners
 *                and its depth_bias
 */
#include "api_test.h"

static jb_context *make(int scale, int threads)
{
    jb_config c;

    memset(&c, 0, sizeof c);
    c.scale = scale;
    c.threads = threads;
    return must_create(&c);
}

/* The ID jb_frame_ids gives at the centre of 1x pixel (x, y). */
static uint32_t id_at(jb_context *jb, int scale, int x, int y)
{
    int w = 0, h = 0;
    const uint32_t *ids = jb_frame_ids(jb, &w, &h);

    if (ids == NULL || x * scale >= w || y * scale >= h)
        return 0xdeadbeefu;
    return ids[(size_t)(y * scale + scale / 2) * (size_t)w + (size_t)(x * scale + scale / 2)];
}

static int check_id(const char *what, jb_context *jb, int scale, int x, int y, uint32_t want)
{
    uint32_t got = id_at(jb, scale, x, y);

    if (check(what, (long long)got, (long long)want))
        return 1;
    printf("  (%s at %d, %d, %dx)\n", what, x, y, scale);
    return 0;
}

/* Every ID of the frame is id. */
static void check_all(const char *what, jb_context *jb, uint32_t id)
{
    int w = 0, h = 0, bad = 0;
    const uint32_t *ids = jb_frame_ids(jb, &w, &h);
    size_t i;

    check(what, ids != NULL, 1);
    if (ids == NULL)
        return;
    for (i = 0; i < (size_t)w * (size_t)h; ++i)
        bad += ids[i] != id;
    check(what, bad, 0);
}

static jb_debug_draw record(jb_context *jb, uint32_t id)
{
    jb_debug_draw d;

    check("jb_debug_record", jb_debug_record(jb, id, &d), JB_OK);
    return d;
}

static int same_label(const char *got, const char *want)
{
    return got == NULL ? want == NULL : want != NULL && strcmp(got, want) == 0;
}

/* ------------------------------------------------------------------------ */
/* A quad of 400 x 400 units facing the camera (as api_depth's) */

static const jb_gte_vec quad_pos[4] = {
    {-200, -200, 0}, {200, -200, 0}, {200, 200, 0}, {-200, 200, 0}};
static const jb_mesh_face quad_face[1] = {{{0, 1, 2, 3}, 4, 0}};

static void quad_mesh(jb_mesh *mesh, jb_material *m, int blend)
{
    memset(m, 0, sizeof *m);
    m->color = JB_RGB(200, 100, 50);
    m->blend = blend;
    m->unlit = 1;
    m->double_sided = 1;
    memset(mesh, 0, sizeof *mesh);
    mesh->vertex_count = 4;
    mesh->positions = quad_pos;
    mesh->face_count = 1;
    mesh->faces = quad_face;
    mesh->material_count = 1;
    mesh->materials = m;
}

static void draw_quad_ex(jb_context *jb, float x, float z, float size, int blend, float bias,
                         int subdivision)
{
    jb_material m;
    jb_mesh mesh;
    jb_mat4 t = jb_mat4_translate(x, 0.0f, z), s = jb_mat4_scale(size, size, 1.0f);
    jb_mat4 model = jb_mat4_mul(&t, &s);
    jb_mesh_draw d;

    quad_mesh(&mesh, &m, blend);
    memset(&d, 0, sizeof d);
    d.mesh = &mesh;
    d.model = &model;
    d.depth_bias = bias;
    d.subdivision = subdivision;
    check("jb_draw_mesh_ex", jb_draw_mesh_ex(jb, &d), JB_OK);
}

static void draw_quad(jb_context *jb, float x, float z, float size, int blend)
{
    draw_quad_ex(jb, x, z, size, blend, 0.0f, 0);
}

/* The scene: IDs 1 to 6 in this order. */
static void scene_frame(jb_context *jb)
{
    jb_rect r;
    jb_billboard bb;
    jb_line3d ln;

    check("begin", jb_begin_frame(jb, JB_RGB(10, 20, 30)), JB_OK);
    /* 1: the background layer's rectangle */
    memset(&r, 0, sizeof r);
    jb_set_layer(jb, JB_LAYER_BACKGROUND);
    r.w = 40;
    r.h = 40;
    r.color = JB_RGB(0, 200, 0);
    check("background rect", jb_draw_rect(jb, &r), JB_OK);
    jb_set_layer(jb, JB_LAYER_OVERLAY);
    /* 2: a face 1000 units away, about 42 pixels across, centred; 3: a
       blended one nearer, over its left part */
    check("label", jb_debug_label(jb, "ground"), JB_OK);
    draw_quad(jb, 0.0f, -1000.0f, 0.5f, JB_BLEND_NONE);
    check("label again", jb_debug_label(jb, "ground"), JB_OK);
    draw_quad_ex(jb, -60.0f, -600.0f, 0.1f, JB_BLEND_HALF, -2.5f, 0);
    /* 4: a billboard at 800 */
    check("label", jb_debug_label(jb, "tuft"), JB_OK);
    memset(&bb, 0, sizeof bb);
    bb.position.y = 150.0f;
    bb.position.z = -800.0f;
    bb.width = 40.0f;
    bb.height = 40.0f;
    bb.tint = JB_RGB(255, 255, 255);
    check("billboard", jb_draw_billboard(jb, &bb), JB_OK);
    /* 5: a 3D line */
    check("label off", jb_debug_label(jb, NULL), JB_OK);
    memset(&ln, 0, sizeof ln);
    ln.a.x = -300.0f;
    ln.a.y = -100.0f;
    ln.a.z = -500.0f;
    ln.b.x = 300.0f;
    ln.b.y = -100.0f;
    ln.b.z = -1500.0f;
    ln.color_a = ln.color_b = JB_RGB(255, 255, 0);
    check("line3d", jb_draw_line3d(jb, &ln), JB_OK);
    /* 6: the overlay's rectangle */
    r.y = 200;
    r.w = 30;
    r.h = 30;
    r.color = JB_RGB(255, 0, 255);
    check("overlay rect", jb_draw_rect(jb, &r), JB_OK);
    /* a console rectangle, drawn at once over the clear */
    r.x = 250;
    r.y = 200;
    r.w = 20;
    r.h = 20;
    r.color = JB_RGB(0, 0, 255);
    check("console rect", jb_prim_rect(jb, &r), JB_OK);
    check("end", jb_end_frame(jb), JB_OK);
}

/* The 3D line's ID (5) in column x, rows 125 to 171 (api_depth's
   line_in_column), or 0. */
static uint32_t line_in_column(jb_context *jb, int scale, int x)
{
    int w = 0, h = 0, y;
    const uint32_t *ids = jb_frame_ids(jb, &w, &h);

    if (ids == NULL)
        return 0;
    for (y = 125 * scale; y < 172 * scale; ++y)
        if (ids[(size_t)y * (size_t)w + (size_t)(x * scale + scale / 2)] == 5)
            return 5;
    return 0;
}

static void check_scene_ids(jb_context *jb, int scale, const char *buf)
{
    char what[96];

#define ID(name, x, y, want)                                                                  \
    do {                                                                                      \
        snprintf(what, sizeof what, "%s: %s", buf, name);                                     \
        check_id(what, jb, scale, x, y, want);                                                \
    } while (0)
    ID("background", 20, 20, 1);
    ID("face", 170, 110, 2);
    ID("face under the blend", 142, 120, 2);
    ID("clear under the blend", 128, 120, JB_DEBUG_ID_NONE);
    ID("billboard", 160, 81, 4);
    ID("overlay", 15, 215, 6);
    ID("console", 260, 210, JB_DEBUG_ID_CONSOLE);
    ID("clear", 300, 10, JB_DEBUG_ID_NONE);
#undef ID
    snprintf(what, sizeof what, "%s: line", buf);
    check(what, line_in_column(jb, scale, 118), 5);
}

static void scene(int scale, int threads, int geometry, int options)
{
    jb_context *jb = make(scale, threads);
    int before = api_t.failures, w = 0, h = 0;
    jb_debug_draw d[7];
    uint32_t i;

    jb_set_geometry(jb, geometry);
    jb_set_precise_vertices(jb, options);
    jb_set_perspective_correct(jb, options);
    check("on", jb_set_debug_ids(jb, 1), JB_OK);
    check("on again", jb_set_debug_ids(jb, 1), JB_OK);
    check("no records before a frame", (long long)jb_debug_record_count(jb), 0);
    check_all("disabled display: none", jb, JB_DEBUG_ID_NONE);
    scene_frame(jb);
    check("the size", jb_frame_ids(jb, &w, &h) != NULL && w == 320 * scale && h == 240 * scale,
          1);
    check_scene_ids(jb, scale, "first buffer");
    check("records", (long long)jb_debug_record_count(jb), 6);
    for (i = 1; i <= 6; ++i)
        d[i] = record(jb, i);
    check("1: id", (long long)d[1].id, 1);
    check("1: 2D", d[1].kind, JB_DEBUG_2D);
    check("1: background", d[1].layer, JB_LAYER_BACKGROUND);
    check("1: no bucket", d[1].bucket, -1);
    check("1: no face", d[1].face, -1);
    check("1: no label", d[1].label == NULL, 1);
    check("1: one record", d[1].records, 1);
    check("2: mesh face", d[2].kind, JB_DEBUG_MESH_FACE);
    check("2: face 0", d[2].face, 0);
    check("2: label", same_label(d[2].label, "ground"), 1);
    check("2: 3D", d[2].layer, -1);
    check("2: a bucket", d[2].bucket >= 0 && d[2].bucket < 1024, 1);
    check("2: exact", (long long)d[2].flags, 0);
    check("2: bias", d[2].depth_bias == 0.0f, 1);
    check("3: mesh face", d[3].kind, JB_DEBUG_MESH_FACE);
    check("3: label", same_label(d[3].label, "ground"), 1);
    check("3: bias", d[3].depth_bias == -2.5f, 1);
    check("3: nearer", d[3].bucket < d[2].bucket && d[3].otz < d[2].otz, 1);
    check("4: billboard", d[4].kind, JB_DEBUG_BILLBOARD);
    check("4: label", same_label(d[4].label, "tuft"), 1);
    check("4: between", d[4].otz > d[3].otz && d[4].otz < d[2].otz, 1);
    check("4: buckets in order", d[4].bucket >= d[3].bucket && d[4].bucket <= d[2].bucket, 1);
    check("4: no face", d[4].face, -1);
    check("5: line", d[5].kind, JB_DEBUG_LINE3D);
    check("5: no label", d[5].label == NULL, 1);
    check("6: 2D", d[6].kind, JB_DEBUG_2D);
    check("6: overlay", d[6].layer, JB_LAYER_OVERLAY);
    check("6: no label", d[6].label == NULL, 1);
    /* The next frame draws into the other buffer, and shows it. */
    scene_frame(jb);
    check_scene_ids(jb, scale, "second buffer");
    check("records again", (long long)jb_debug_record_count(jb), 6);
    check("off", jb_set_debug_ids(jb, 0), JB_OK);
    check("off: no IDs", jb_frame_ids(jb, &w, &h) == NULL && w == 0 && h == 0, 1);
    check("off: no records", (long long)jb_debug_record_count(jb), 0);
    if (api_t.failures > before)
        printf("  (in %dx, %d threads, geometry %d, options %d)\n", scale, threads, geometry,
               options);
    jb_destroy(jb);
}

/* The scene's IDs at 1, 2, 4 and 8 threads: the same. */
static void threads(int scale)
{
    uint32_t *first = NULL;
    size_t n = 0;
    int t;

    for (t = 1; t <= 8; t *= 2) {
        jb_context *jb = make(scale, t);
        const uint32_t *ids;
        int w = 0, h = 0;

        jb_set_precise_vertices(jb, 1);
        jb_set_perspective_correct(jb, 1);
        jb_set_debug_ids(jb, 1);
        scene_frame(jb);
        ids = jb_frame_ids(jb, &w, &h);
        if (!check("threads: IDs", ids != NULL, 1)) {
            jb_destroy(jb);
            break;
        }
        if (first == NULL) {
            n = (size_t)w * (size_t)h;
            first = must_alloc(n * sizeof *first);
            memcpy(first, ids, n * sizeof *first);
        } else if (!check("threads: the same IDs",
                          (size_t)w * (size_t)h == n &&
                              memcmp(first, ids, n * sizeof *first) == 0,
                          1)) {
            printf("  (%d threads at %dx)\n", t, scale);
        }
        jb_destroy(jb);
    }
    free(first);
}

/* jb_frame with debug IDs off and on: the same bytes. */
static void colours(int scale, int options)
{
    jb_context *a = make(scale, 1), *b = make(scale, 1);
    const uint8_t *fa;
    uint8_t *keep = NULL;
    const uint8_t *fb;
    int wa = 0, ha = 0, wb = 0, hb = 0;

    jb_set_precise_vertices(a, options);
    jb_set_perspective_correct(a, options);
    jb_set_precise_vertices(b, options);
    jb_set_perspective_correct(b, options);
    check("colours: on", jb_set_debug_ids(b, 1), JB_OK);
    scene_frame(a);
    scene_frame(b);
    fa = jb_frame(a, &wa, &ha);
    if (fa != NULL) {
        keep = must_alloc((size_t)wa * ha * 4);
        memcpy(keep, fa, (size_t)wa * ha * 4);
    }
    fb = jb_frame(b, &wb, &hb);
    if (!check("colours: the same frame", keep != NULL && fb != NULL && wa == wb && ha == hb &&
                                              memcmp(keep, fb, (size_t)wa * ha * 4) == 0,
               1))
        printf("  (%dx, options %d)\n", scale, options);
    free(keep);
    jb_destroy(a);
    jb_destroy(b);
}

/* ------------------------------------------------------------------------ */

static jb_texture texture15(jb_context *jb, int w, int h, const uint16_t *texel)
{
    jb_texture_desc d;
    jb_texture t;

    memset(&d, 0, sizeof d);
    d.width = w;
    d.height = h;
    d.depth = JB_TEX_15BIT;
    d.texels = texel;
    memset(&t, 0, sizeof t);
    check("texture", jb_texture_create(jb, &d, &t), JB_OK);
    return t;
}

/* Over the face at 1000 (ID 1), a billboard at 800, 80 units (about 21
   pixels) across, of two texels: transparent and opaque (ID 2); then the
   same blended, semi-transparent and opaque. The mask check: a console
   rectangle with the mask bit, under a face drawn with the check on. */
static void texels(int scale)
{
    static const uint16_t clear_red[2] = {0x0000, 0x001f};
    static const uint16_t semi_red[2] = {0x83e0, 0x001f};
    jb_context *jb = make(scale, 1);
    jb_texture t1, t2;
    jb_billboard bb;
    jb_rect r;
    int before = api_t.failures;

    jb_set_debug_ids(jb, 1);
    t1 = texture15(jb, 2, 1, clear_red);
    t2 = texture15(jb, 2, 1, semi_red);
    memset(&bb, 0, sizeof bb);
    bb.position.z = -800.0f;
    bb.width = 80.0f;
    bb.height = 80.0f;
    bb.texture = &t1;
    jb_begin_frame(jb, 0);
    draw_quad(jb, 0.0f, -1000.0f, 0.5f, JB_BLEND_NONE);
    check("texels: billboard", jb_draw_billboard(jb, &bb), JB_OK);
    jb_end_frame(jb);
    check_id("transparent texel: the face's", jb, scale, 154, 120, 1);
    check_id("opaque texel: the billboard's", jb, scale, 166, 120, 2);
    bb.texture = &t2;
    bb.blend = JB_BLEND_HALF;
    jb_begin_frame(jb, 0);
    draw_quad(jb, 0.0f, -1000.0f, 0.5f, JB_BLEND_NONE);
    check("texels: blended billboard", jb_draw_billboard(jb, &bb), JB_OK);
    jb_end_frame(jb);
    check_id("semi-transparent texel: the face's", jb, scale, 154, 120, 1);
    check_id("blended billboard's opaque texel: its own", jb, scale, 166, 120, 2);
    /* the mask check */
    jb_begin_frame(jb, 0);
    memset(&r, 0, sizeof r);
    r.x = 150;
    r.y = 110;
    r.w = 20;
    r.h = 20;
    r.color = JB_RGB(0, 0, 255);
    jb_set_mask(jb, 1, 0);
    check("mask: console rect", jb_prim_rect(jb, &r), JB_OK);
    jb_set_mask(jb, 0, 1);
    draw_quad(jb, 0.0f, -1000.0f, 0.5f, JB_BLEND_NONE);
    jb_end_frame(jb);
    jb_set_mask(jb, 0, 0);
    check_id("mask: kept", jb, scale, 160, 120, JB_DEBUG_ID_CONSOLE);
    check_id("mask: drawn", jb, scale, 145, 120, 1);
    if (api_t.failures > before)
        printf("  (texels at %dx)\n", scale);
    jb_destroy(jb);
}

/* ------------------------------------------------------------------------ */

/* A floor 1400 units deep at y -100, from behind the eye to far ahead. */
static void draw_floor(jb_context *jb)
{
    static const jb_gte_vec pos[4] = {
        {-400, -100, 200}, {400, -100, 200}, {400, -100, -1200}, {-400, -100, -1200}};
    static const jb_mesh_face face[1] = {{{0, 1, 2, 3}, 4, 0}};
    jb_material m;
    jb_mesh mesh;

    memset(&m, 0, sizeof m);
    m.color = JB_RGB(90, 90, 90);
    m.unlit = 1;
    m.double_sided = 1;
    memset(&mesh, 0, sizeof mesh);
    mesh.vertex_count = 4;
    mesh.positions = pos;
    mesh.face_count = 1;
    mesh.faces = face;
    mesh.material_count = 1;
    mesh.materials = &m;
    check("floor", jb_draw_mesh(jb, &mesh, NULL), JB_OK);
}

static void flags(int geometry)
{
    jb_context *jb = make(1, 1);
    jb_billboard bb;
    jb_vec3 at = {50.0f, -100.0f, -400.0f};
    jb_debug_draw d;
    int before = api_t.failures;

    jb_set_geometry(jb, geometry);
    jb_set_debug_ids(jb, 1);
    jb_begin_frame(jb, 0);
    draw_floor(jb);                                      /* 1 */
    draw_quad_ex(jb, 0.0f, -1000.0f, 0.5f, 0, 0.0f, 16); /* 2 */
    draw_quad(jb, 0.0f, 100.0f, 0.5f, JB_BLEND_NONE);    /* behind the eye: none */
    memset(&bb, 0, sizeof bb);
    bb.position.z = -900.0f;
    bb.width = 20.0f;
    bb.sort_point = &at;
    check("flags: billboard", jb_draw_billboard(jb, &bb), JB_OK); /* 3 */
    bb.position = at;
    bb.sort_point = NULL;
    check("flags: billboard at the point", jb_draw_billboard(jb, &bb), JB_OK); /* 4 */
    draw_quad_ex(jb, 0.0f, -1000.0f, 0.5f, 0, -100.0f, 0); /* 5 */
    draw_quad_ex(jb, 0.0f, -1000.0f, 0.5f, 0, 100.0f, 0);  /* 6 */
    check("flags: end", jb_end_frame(jb), JB_OK);
    check("flags: draws", (long long)jb_debug_record_count(jb), 6);
    d = record(jb, 1);
    check("floor: clipped", (d.flags & JB_DEBUG_CLIPPED) != 0, 1);
    check("floor: not subdivided", (d.flags & JB_DEBUG_SUBDIVIDED) != 0, 0);
    check("floor: its two triangles' records", d.records >= 2, 1);
    {
        jb_debug_draw s = record(jb, 2);

        check("subdivided: flag", (long long)s.flags, JB_DEBUG_SUBDIVIDED);
        check("subdivided: many records", s.records > 4, 1);
        check("subdivided: face 0", s.face, 0);
    }
    {
        jb_debug_draw a = record(jb, 3), b = record(jb, 4);

        check("sort point: flag", (long long)a.flags, JB_DEBUG_SORT_POINT);
        check("sort point: a billboard there's bucket", a.bucket, b.bucket);
        check("sort point: a billboard there's OTZ", a.otz, b.otz);
        check("at the point: no flag", (long long)b.flags, 0);
    }
    {
        jb_debug_draw n = record(jb, 5), f = record(jb, 6), s = record(jb, 2);

        check("bias: nearer and farther", n.otz < s.otz && f.otz > s.otz, 1);
        check("bias: kept", n.depth_bias == -100.0f && f.depth_bias == 100.0f, 1);
    }
    if (api_t.failures > before)
        printf("  (flags, geometry %d)\n", geometry);
    jb_destroy(jb);
}

/* The floor's quad, cut by the near plane into two triangles of different
   buckets: JB_DEBUG_BUCKETS, and its ID on its pixels. */
static void two_buckets(int geometry)
{
    jb_context *jb = make(1, 1);
    jb_debug_draw d;

    jb_set_geometry(jb, geometry);
    jb_set_debug_ids(jb, 1);
    jb_begin_frame(jb, 0);
    draw_floor(jb);
    jb_end_frame(jb);
    d = record(jb, 1);
    check("two buckets: flag", (d.flags & JB_DEBUG_BUCKETS) != 0, 1);
    check_id("two buckets: the floor's", jb, 1, 160, 230, 1);
    jb_destroy(jb);
}

/* JB_DEBUG_CLIPPED on 3D lines: cut at the near plane, the far plane, the
   band around the screen, or by the splitter for spanning more than the GPU
   draws; not for a line within the limits that only crosses the frame's
   edge (the drawing area clips it, as an exact face). */
static void line_flags(int geometry)
{
    static const struct {
        const char *what;
        float ax, ay, az, bx, by, bz;
        unsigned flags;
    } lines[] = {
        {"inside", -100.0f, 0.0f, -500.0f, 100.0f, 0.0f, -500.0f, 0u},
        {"through the near plane", 20.0f, 10.0f, 100.0f, 20.0f, 10.0f, -500.0f,
         JB_DEBUG_CLIPPED},
        {"through the far plane", 0.0f, 10.0f, -1000.0f, 0.0f, 10.0f, -6000.0f,
         JB_DEBUG_CLIPPED},
        {"across the band", -1000.0f, 0.0f, -100.0f, 1000.0f, 0.0f, -100.0f, JB_DEBUG_CLIPPED},
        {"longer than the GPU draws", -500.0f, 0.0f, -200.0f, 500.0f, 0.0f, -200.0f,
         JB_DEBUG_CLIPPED},
        {"over the frame's edge", 0.0f, 0.0f, -500.0f, 1000.0f, 0.0f, -500.0f, 0u},
    };
    const int n = (int)(sizeof lines / sizeof lines[0]);
    jb_context *jb = make(1, 1);
    int before = api_t.failures, i;

    jb_set_geometry(jb, geometry);
    jb_set_debug_ids(jb, 1);
    jb_begin_frame(jb, 0);
    for (i = 0; i < n; ++i) {
        jb_line3d ln;

        memset(&ln, 0, sizeof ln);
        ln.a.x = lines[i].ax, ln.a.y = lines[i].ay, ln.a.z = lines[i].az;
        ln.b.x = lines[i].bx, ln.b.y = lines[i].by, ln.b.z = lines[i].bz;
        ln.color_a = ln.color_b = JB_RGB(255, 255, 255);
        check(lines[i].what, jb_draw_line3d(jb, &ln), JB_OK);
    }
    check("line flags: end", jb_end_frame(jb), JB_OK);
    check("line flags: draws", (long long)jb_debug_record_count(jb), n);
    for (i = 0; i < n; ++i) {
        jb_debug_draw d = record(jb, (uint32_t)i + 1);

        check(lines[i].what, d.kind, JB_DEBUG_LINE3D);
        check(lines[i].what, (long long)d.flags, (long long)lines[i].flags);
    }
    if (api_t.failures > before)
        printf("  (line flags, geometry %d)\n", geometry);
    jb_destroy(jb);
}

/* ------------------------------------------------------------------------ */

static void off(void)
{
    jb_context *jb = make(1, 1);
    jb_debug_draw d;
    int w = 7, h = 7;

    check("off: NULL", jb_frame_ids(jb, &w, &h) == NULL && w == 0 && h == 0, 1);
    check("off: NULL without sizes", jb_frame_ids(jb, NULL, NULL) == NULL, 1);
    check("off: label outside a frame", jb_debug_label(jb, "x"), JB_OK);
    check("off: count", (long long)jb_debug_record_count(jb), 0);
    check("off: record", jb_debug_record(jb, 1, &d), JB_ERROR_INVALID_ARGUMENT);
    check("off: record zeroed", d.id == 0 && d.label == NULL && d.kind == 0, 1);
    check("off: the record's error", jb_check(jb, NULL), JB_ERROR_INVALID_ARGUMENT);
    check("off: off again", jb_set_debug_ids(jb, 0), JB_OK);
    jb_begin_frame(jb, 0);
    check("off: label in a frame", jb_debug_label(jb, "x"), JB_OK);
    draw_quad(jb, 0.0f, -1000.0f, 0.5f, JB_BLEND_NONE);
    check("off: frame", jb_end_frame(jb), JB_OK);
    check("off: still no count", (long long)jb_debug_record_count(jb), 0);
    /* NULL contexts */
    check("NULL: set", jb_set_debug_ids(NULL, 1), JB_ERROR_INVALID_ARGUMENT);
    check("NULL: ids", jb_frame_ids(NULL, &w, &h) == NULL && w == 0 && h == 0, 1);
    check("NULL: label", jb_debug_label(NULL, "x"), JB_ERROR_INVALID_ARGUMENT);
    check("NULL: record", jb_debug_record(NULL, 1, &d), JB_ERROR_INVALID_ARGUMENT);
    check("NULL: count", (long long)jb_debug_record_count(NULL), 0);
    /* on: switching within a frame, and the record's errors */
    check("on", jb_set_debug_ids(jb, 1), JB_OK);
    jb_begin_frame(jb, 0);
    check("on: set in a frame", jb_set_debug_ids(jb, 0), JB_ERROR_INVALID_ARGUMENT);
    check_str("on: set in a frame's detail", jb_error_string(jb),
              "jb_set_debug_ids: a frame is begun (switch between frames)");
    draw_quad(jb, 0.0f, -1000.0f, 0.5f, JB_BLEND_NONE);
    check("on: no record before the frame ends", jb_debug_record(jb, 1, &d),
          JB_ERROR_INVALID_ARGUMENT);
    jb_end_frame(jb);
    check("on: one", (long long)jb_debug_record_count(jb), 1);
    check("on: out NULL", jb_debug_record(jb, 1, NULL), JB_ERROR_INVALID_ARGUMENT);
    check("on: 0", jb_debug_record(jb, 0, &d), JB_ERROR_INVALID_ARGUMENT);
    check("on: console", jb_debug_record(jb, JB_DEBUG_ID_CONSOLE, &d),
          JB_ERROR_INVALID_ARGUMENT);
    check("on: past the last", jb_debug_record(jb, 2, &d), JB_ERROR_INVALID_ARGUMENT);
    check("on: label outside a frame", jb_debug_label(jb, "x"), JB_ERROR_INVALID_ARGUMENT);
    check("on: the first", jb_debug_record(jb, 1, &d), JB_OK);
    jb_check(jb, NULL);
    jb_destroy(jb);
}

static float depth_at(jb_context *jb, int scale, int x, int y)
{
    int w = 0, h = 0;
    const float *z = jb_frame_depth(jb, &w, &h);

    if (z == NULL)
        return -1.0f;
    return z[(size_t)(y * scale + scale / 2) * (size_t)w + (size_t)(x * scale + scale / 2)];
}

/* Debug IDs and depth export; scale changes; the display. */
static void toggles(int scale)
{
    jb_context *jb = make(scale, 1);
    const float *z;
    int w = 0, h = 0, before = api_t.failures, other = scale == 1 ? 2 : 1;
    size_t i, far = 0;

    /* with depth export on: its plane holds IDs, every pixel none */
    check("export on", jb_set_depth_export(jb, 1), JB_OK);
    scene_frame(jb);
    check("export: a depth", depth_at(jb, scale, 170, 110) == 1000.0f, 1);
    check("ids on over export", jb_set_debug_ids(jb, 1), JB_OK);
    check("export: no depths meanwhile", jb_frame_depth(jb, &w, &h) == NULL && w == 0, 1);
    check_all("ids on over export: none", jb, JB_DEBUG_ID_NONE);
    scene_frame(jb);
    check_scene_ids(jb, scale, "over export");
    /* export's setting changed meanwhile, and holding after */
    check("export off meanwhile", jb_set_depth_export(jb, 0), JB_OK);
    check_scene_ids(jb, scale, "export off meanwhile");
    check("export on meanwhile", jb_set_depth_export(jb, 1), JB_OK);
    check_scene_ids(jb, scale, "export on meanwhile");
    check("ids off", jb_set_debug_ids(jb, 0), JB_OK);
    z = jb_frame_depth(jb, &w, &h);
    check("export after: on", z != NULL && w == 320 * scale, 1);
    for (i = 0; z != NULL && i < (size_t)w * (size_t)h; ++i) {
        uint32_t b;

        memcpy(&b, &z[i], sizeof b);
        far += b == 0x7f800000u;
    }
    check("export after: every depth +INFINITY", (long long)far, (long long)w * h);
    scene_frame(jb);
    check("export after: depths again", depth_at(jb, scale, 170, 110) == 1000.0f, 1);
    /* on over export, export off meanwhile: no plane after */
    check("ids on", jb_set_debug_ids(jb, 1), JB_OK);
    check("export off", jb_set_depth_export(jb, 0), JB_OK);
    check("ids off", jb_set_debug_ids(jb, 0), JB_OK);
    check("export off after", jb_frame_depth(jb, &w, &h) == NULL, 1);
    /* a change of scale: none until drawn again */
    check("ids on alone", jb_set_debug_ids(jb, 1), JB_OK);
    scene_frame(jb);
    check("scale", jb_set_scale(jb, other), JB_OK);
    check_all("scale: none", jb, JB_DEBUG_ID_NONE);
    scene_frame(jb);
    check_scene_ids(jb, other, "new scale");
    /* a 24-bit display: the console's; disabled: none */
    gp1(jb, JB_GP1_DISPLAY_MODE(320, 240) | JB_GP1_MODE_24BIT);
    check_all("24-bit: console", jb, JB_DEBUG_ID_CONSOLE);
    gp1(jb, JB_GP1_DISPLAY_MODE(320, 240));
    gp1(jb, JB_GP1_DISPLAY_ENABLE(0));
    check_all("disabled: none", jb, JB_DEBUG_ID_NONE);
    if (api_t.failures > before)
        printf("  (toggles at %dx)\n", scale);
    jb_destroy(jb);
}

/* ------------------------------------------------------------------------ */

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

static void out_of_memory(int scale)
{
    failing f = {0, 0};
    jb_config c;
    jb_context *jb;
    jb_rect r;
    int k, i, w = 0, h = 0, before = api_t.failures;
    jb_result got = JB_ERROR_UNSUPPORTED;
    uint16_t *vram0 = must_alloc((size_t)1024 * 512 * 2), *vram1 = must_alloc((size_t)1024 * 512 * 2);

    memset(&c, 0, sizeof c);
    c.scale = scale;
    c.threads = 1;
    c.alloc = failing_alloc;
    c.free = failing_free;
    c.alloc_user = &f;
    jb = must_create(&c);
    for (k = 1; k < 64; ++k) {
        f.count = 0, f.fail_at = k;
        got = jb_set_debug_ids(jb, 1);
        f.fail_at = 0;
        if (got == JB_OK)
            break;
        check("jb_set_debug_ids without memory", got, JB_ERROR_OUT_OF_MEMORY);
        check("jb_set_debug_ids without memory: off", jb_frame_ids(jb, NULL, NULL) == NULL, 1);
    }
    check("jb_set_debug_ids", got, JB_OK);
    jb_check(jb, NULL);
    /* The descriptions' first room: 64 draws; the 65th's growing fails. */
    jb_begin_frame(jb, 0);
    memset(&r, 0, sizeof r);
    r.w = 2;
    r.h = 2;
    for (i = 0; i < 64; ++i) {
        r.x = 2 * i;
        jb_draw_rect(jb, &r);
    }
    /* Draws that record nothing need no room, and never fail for it: an
       off-screen rectangle, empty text, text off the frame, a mesh whose
       face is behind the eye, with the next allocation failing. */
    f.count = 0, f.fail_at = 1;
    r.x = -100;
    check("no room: an off-screen rect", jb_draw_rect(jb, &r), JB_OK);
    check("no room: empty text", jb_draw_text(jb, 10, 10, JB_RGB(255, 255, 255), ""), JB_OK);
    check("no room: text off the frame",
          jb_draw_text(jb, -100, -100, JB_RGB(255, 255, 255), "A"), JB_OK);
    draw_quad(jb, 0.0f, 100.0f, 0.5f, JB_BLEND_NONE);
    check("no room: nothing allocated", f.count, 0);
    f.fail_at = 0;
    check("no room: no error", jb_check(jb, NULL), JB_OK);
    /* The 65th: the frame's first text, which would place the font in
       VRAM; failing for its description first, it changes nothing. */
    jb_vram_read(jb, 0, 0, 1024, 512, vram0);
    f.count = 0, f.fail_at = 1;
    got = jb_draw_text(jb, 200, 100, JB_RGB(255, 255, 255), "A");
    f.fail_at = 0;
    check("a draw without memory for its description", got, JB_ERROR_OUT_OF_MEMORY);
    jb_vram_read(jb, 0, 0, 1024, 512, vram1);
    check("a draw without memory: VRAM as it was",
          memcmp(vram0, vram1, (size_t)1024 * 512 * sizeof *vram0) == 0, 1);
    r.x = 220;
    r.y = 100;
    check("the next draw", jb_draw_rect(jb, &r), JB_OK);
    /* A label without memory keeps the one before. */
    check("a label", jb_debug_label(jb, "first"), JB_OK);
    f.count = 0, f.fail_at = 1;
    got = jb_debug_label(jb, "a label far too long to fit in the room the first label left "
                             "in the frame's strings, which were made for sixty-four bytes");
    f.fail_at = 0;
    check("jb_debug_label without memory", got, JB_ERROR_OUT_OF_MEMORY);
    r.x = 240;
    check("a draw after", jb_draw_rect(jb, &r), JB_OK);
    check("the frame's error", jb_end_frame(jb), JB_ERROR_OUT_OF_MEMORY);
    check("draws with IDs", (long long)jb_debug_record_count(jb), 66);
    /* the first jb_frame_ids allocates its frame */
    f.count = 0, f.fail_at = 1;
    check("jb_frame_ids without memory", jb_frame_ids(jb, &w, &h) == NULL && w == 0, 1);
    f.fail_at = 0;
    check("jb_frame_ids without memory: the error", jb_check(jb, NULL), JB_ERROR_OUT_OF_MEMORY);
    check("jb_frame_ids after", jb_frame_ids(jb, &w, &h) != NULL && w == 320 * scale, 1);
    check_id("the failed draw: none", jb, scale, 200, 100, JB_DEBUG_ID_NONE);
    check_id("the next draw: 65", jb, scale, 220, 100, 65);
    check_id("the draw after the label: 66", jb, scale, 240, 100, 66);
    {
        jb_debug_draw d = record(jb, 66);

        check("the draw after the label: the label before", same_label(d.label, "first"), 1);
    }
    if (api_t.failures > before)
        printf("  (without memory at %dx)\n", scale);
    free(vram0);
    free(vram1);
    jb_destroy(jb);
}


/* ------------------------------------------------------------------------ */
/* Regressions */

/* A quad the near plane cuts into its two GPU triangles, one of which the
   frame's splitter leaves out (off the frame): the face's description is
   the drawn triangle's (its bucket and OTZ, one bucket), as that triangle
   drawn alone gives. 512 buckets. */
static void dropped_polygon(int geometry)
{
    static const jb_gte_vec pos[4] = {
        {-900, 0, 100}, {-850, -180, -1000}, {-400, 0, -1000}, {-850, 180, -1000}};
    static const jb_mesh_face quad[1] = {{{0, 1, 2, 3}, 4, 0}};
    static const jb_mesh_face tris[2] = {{{0, 1, 3, 0}, 3, 0}, {{1, 2, 3, 0}, 3, 0}};
    jb_config c;
    jb_context *jb;
    jb_material m;
    jb_mesh mesh;
    jb_debug_draw q, t;
    char what[96];

    memset(&c, 0, sizeof c);
    c.ot_size = 512;
    jb = must_create(&c);
    jb_set_geometry(jb, geometry);
    jb_set_debug_ids(jb, 1);
    memset(&m, 0, sizeof m);
    m.unlit = 1;
    m.double_sided = 1;
    memset(&mesh, 0, sizeof mesh);
    mesh.vertex_count = 4;
    mesh.positions = pos;
    mesh.face_count = 1;
    mesh.faces = quad;
    mesh.material_count = 1;
    mesh.materials = &m;
    jb_begin_frame(jb, 0);
    check("dropped polygon: the quad", jb_draw_mesh(jb, &mesh, NULL), JB_OK);
    jb_end_frame(jb);
    check("dropped polygon: one draw", (long long)jb_debug_record_count(jb), 1);
    q = record(jb, 1);
    mesh.faces = tris;
    mesh.face_count = 2;
    jb_begin_frame(jb, 0);
    check("dropped polygon: its triangles", jb_draw_mesh(jb, &mesh, NULL), JB_OK);
    jb_end_frame(jb);
    snprintf(what, sizeof what, "dropped polygon (geometry %d): one triangle drawn", geometry);
    check(what, (long long)jb_debug_record_count(jb), 1);
    t = record(jb, 1);
    snprintf(what, sizeof what, "dropped polygon (geometry %d): the drawn one's bucket",
             geometry);
    check(what, q.bucket, t.bucket);
    snprintf(what, sizeof what, "dropped polygon (geometry %d): its OTZ", geometry);
    check(what, q.otz, t.otz);
    snprintf(what, sizeof what, "dropped polygon (geometry %d): one bucket, clipped", geometry);
    check(what, (long long)q.flags, JB_DEBUG_CLIPPED);
    check("dropped polygon: its records", q.records, t.records);
    jb_destroy(jb);
}

/* A display mode taller than the frame shows the other buffer too: its
   IDs are an earlier frame's (JB_DEBUG_ID_OTHER), never read as this
   frame's draws of the same number. Buffers at (0, 0) and (0, 240); the
   second frame is shown from row 240, so display row 272 + k shows VRAM
   row k, the first frame's. */
static void other_buffer(int scale)
{
    jb_context *jb = make(scale, 1);
    jb_rect r;
    jb_debug_draw d;
    int w = 0, h = 0;

    jb_set_debug_ids(jb, 1);
    gp1(jb, JB_GP1_DISPLAY_MODE(320, 480));
    memset(&r, 0, sizeof r);
    r.w = 20;
    r.h = 40;
    jb_begin_frame(jb, 0);
    jb_debug_label(jb, "old");
    r.x = 10;
    jb_draw_rect(jb, &r);
    jb_end_frame(jb);
    jb_begin_frame(jb, 0);
    jb_debug_label(jb, "new");
    r.x = 100;
    r.y = 10;
    jb_draw_rect(jb, &r);
    jb_end_frame(jb);
    check("other buffer: the frame shown 480 high",
          jb_frame_ids(jb, &w, &h) != NULL && h == 480 * scale, 1);
    check_id("other buffer: this frame's rect", jb, scale, 105, 20, 1);
    check_id("other buffer: the earlier frame's rect", jb, scale, 15, 280, JB_DEBUG_ID_OTHER);
    check_id("other buffer: the earlier frame's clear", jb, scale, 200, 300, JB_DEBUG_ID_NONE);
    d = record(jb, 1);
    check("other buffer: ID 1 is this frame's", same_label(d.label, "new"), 1);
    jb_destroy(jb);
}

/* jb_billboard's recipe at a near tie: the quad's corners (50, -20, -610)
   and (50, 620, -1090) are at one view depth in float, but the GTE's SZ
   puts the second a step farther than the quad's average: the billboard
   sorts a bucket behind the quad, and a small negative depth_bias (one
   world unit) puts it in front, as the header says. GTE path, far 3000,
   65536 buckets. */
static void near_tie(void)
{
    static const jb_gte_vec pos[4] = {
        {-50, -20, -610}, {50, -20, -610}, {50, 620, -1090}, {-50, 620, -1090}};
    static const jb_mesh_face face[1] = {{{0, 1, 2, 3}, 4, 0}};
    jb_config c;
    jb_context *jb;
    jb_camera cam;
    jb_material m;
    jb_mesh mesh;
    jb_billboard bb;
    jb_vec3 corner = {50.0f, 620.0f, -1090.0f};
    jb_debug_draw q, a, b;

    memset(&c, 0, sizeof c);
    c.ot_size = 65536;
    jb = must_create(&c);
    memset(&cam, 0, sizeof cam);
    cam.eye.y = 600.0f;
    cam.eye.z = -450.0f;
    cam.target.y = 597.0f;
    cam.target.z = -454.0f;
    cam.z_far = 3000.0f;
    jb_set_camera(jb, &cam);
    jb_set_debug_ids(jb, 1);
    memset(&m, 0, sizeof m);
    m.unlit = 1;
    m.double_sided = 1;
    memset(&mesh, 0, sizeof mesh);
    mesh.vertex_count = 4;
    mesh.positions = pos;
    mesh.face_count = 1;
    mesh.faces = face;
    mesh.material_count = 1;
    mesh.materials = &m;
    memset(&bb, 0, sizeof bb);
    bb.position.y = 300.0f;
    bb.position.z = -850.0f;
    bb.width = 10.0f;
    bb.sort_point = &corner;
    jb_begin_frame(jb, 0);
    check("near tie: the quad", jb_draw_mesh(jb, &mesh, NULL), JB_OK);
    check("near tie: the billboard", jb_draw_billboard(jb, &bb), JB_OK);
    bb.depth_bias = -1.0f;
    check("near tie: the billboard biased", jb_draw_billboard(jb, &bb), JB_OK);
    jb_end_frame(jb);
    check("near tie: three draws", (long long)jb_debug_record_count(jb), 3);
    q = record(jb, 1);
    a = record(jb, 2);
    b = record(jb, 3);
    check("near tie: the quad unclipped", (long long)q.flags, 0);
    if (!check("near tie: the corner a step behind", a.bucket > q.bucket, 1) ||
        !check("near tie: biased in front", b.bucket < q.bucket, 1))
        printf("  (quad %d, billboard %d, biased %d)\n", q.bucket, a.bucket, b.bucket);
    jb_destroy(jb);
}

/* api_debug [--short]: --short (the Vulkan run, on lavapipe) checks 1x and
   3x, on one thread but where threads are compared. */
int main(int argc, char **argv)
{
    static const int scales[] = {1, 3, 2, 8};
    int ns = argc > 1 && strcmp(argv[1], "--short") == 0 ? 2 : 4, nt = ns == 2 ? 1 : 4;
    int si, t, g, o;

    off();
    for (si = 0; si < ns; ++si)
        for (t = 1; t <= nt; t += 3)
            for (g = 0; g < 2; ++g)
                for (o = 0; o < 2; ++o)
                    scene(scales[si], t, g, o);
    for (si = 0; si < ns; ++si) {
        threads(scales[si]);
        colours(scales[si], si & 1);
        texels(scales[si]);
        toggles(scales[si]);
        out_of_memory(scales[si]);
    }
    flags(JB_GEOMETRY_GTE);
    flags(JB_GEOMETRY_FLOAT);
    two_buckets(JB_GEOMETRY_GTE);
    two_buckets(JB_GEOMETRY_FLOAT);
    line_flags(JB_GEOMETRY_GTE);
    line_flags(JB_GEOMETRY_FLOAT);
    dropped_polygon(JB_GEOMETRY_GTE);
    dropped_polygon(JB_GEOMETRY_FLOAT);
    near_tie();
    for (si = 0; si < ns; ++si)
        other_buffer(scales[si]);
    return finish("api_debug");
}
