/*
 * api_stats: the frame's statistics (jb_frame_stats) through <jitterbug.h>
 * alone, on the backend jb_create gives: registered as it is (the
 * software backend) and with jb_create forced onto Vulkan (vk_force.c),
 * where every count must come out the same. Self-checking, no stored
 * hashes.
 *
 *   before     a context with no frame ended: frame 0, every count 0,
 *              buckets -1, the limits; jb or out NULL
 *   scene      one frame of items with known fates, every count checked:
 *              2D draws recorded, off the frame and empty (rectangles,
 *              polygons, lines, a polyline, texts, sprites); mesh faces
 *              recorded, facing away, nearer than the near plane, beyond
 *              the far one, beyond the band, off the frame inside it,
 *              with no area, clipped and subdivided; billboards and 3D
 *              lines the same way, cut and not; console-level primitives
 *              (jb_prim_*, jb_gp0's commands, jb_ot_draw's records);
 *              refused calls with the first one's name and detail; the
 *              records by layer and the buckets
 *   same       the scene's counts the same at 1x, 2x and 3x, at 1 and 4
 *              threads, with precise vertices and perspective-correct
 *              texturing, and with debug draw IDs on
 *   full       a frame that fills: each draw stopping at it and failing
 *              once, the items dropped (a mesh's faces after the one that
 *              found it full among them), the first failure
 *   reset      in a frame, the last frame's counts; calls between frames
 *              in none; jb_begin_frame refused in a frame counted; the
 *              frame number
 *   names      the first refusal's function for other calls
 *   reasons    a sliver the clipping leaves out (empty), coordinates not
 *              finite once transformed (outside), a billboard at the
 *              frame's edge whose quad is left whole (not cut), a clipped
 *              face judged at the positions the clipping uses (empty, not
 *              outside), a 3D line with an end on the near plane (near,
 *              not far)
 *   description  no memory for the first debug description: refused,
 *              under no reason, the mesh's later faces nowhere
 *   prefix     a frame capped short of its draws: its records and IDs a
 *              prefix of a roomy frame's
 */
#include "api_test.h"

static jb_context *make(int scale, int threads, int max_primitives)
{
    jb_config c;

    memset(&c, 0, sizeof c);
    c.scale = scale;
    c.threads = threads;
    c.max_primitives = max_primitives;
    return must_create(&c);
}

static jb_stats stats_of(jb_context *jb)
{
    jb_stats s;

    check("jb_frame_stats", jb_frame_stats(jb, &s), JB_OK);
    return s;
}

/* ------------------------------------------------------------------------ */
/* Geometry (the default camera: at the origin looking down -z, 60 degrees,
   near 32, far 4096; 320 x 240) */

static const jb_gte_vec quad_ccw[4] = {
    {-200, -200, 0}, {200, -200, 0}, {200, 200, 0}, {-200, 200, 0}};
static const jb_gte_vec quad_cw[4] = {
    {-200, -200, 0}, {-200, 200, 0}, {200, 200, 0}, {200, -200, 0}};
static const jb_gte_vec quad_flat[4] = {
    {-200, 0, 0}, {0, 0, 0}, {200, 0, 0}, {100, 0, 0}};
static const jb_mesh_face one_face[1] = {{{0, 1, 2, 3}, 4, 0}};

static jb_result quad(jb_context *jb, const jb_gte_vec *pos, int double_sided, float x, float y,
                      float z, float size, int subdivision)
{
    jb_material m;
    jb_mesh mesh;
    jb_mat4 t = jb_mat4_translate(x, y, z), s = jb_mat4_scale(size, size, size);
    jb_mat4 model = jb_mat4_mul(&t, &s);
    jb_mesh_draw d;

    memset(&m, 0, sizeof m);
    m.color = JB_RGB(200, 100, 50);
    m.unlit = 1;
    m.double_sided = double_sided;
    memset(&mesh, 0, sizeof mesh);
    mesh.vertex_count = 4;
    mesh.positions = pos;
    mesh.face_count = 1;
    mesh.faces = one_face;
    mesh.material_count = 1;
    mesh.materials = &m;
    memset(&d, 0, sizeof d);
    d.mesh = &mesh;
    d.model = &model;
    d.subdivision = subdivision;
    return jb_draw_mesh_ex(jb, &d);
}

/* A floor through the near plane (api_debug's): drawn clipped. */
static jb_result floor_quad(jb_context *jb)
{
    static const jb_gte_vec pos[4] = {
        {-400, -100, 200}, {400, -100, 200}, {400, -100, -1200}, {-400, -100, -1200}};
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
    mesh.faces = one_face;
    mesh.material_count = 1;
    mesh.materials = &m;
    return jb_draw_mesh(jb, &mesh, NULL);
}

static jb_result billboard(jb_context *jb, float x, float z, float width)
{
    jb_billboard b;

    memset(&b, 0, sizeof b);
    b.position.x = x;
    b.position.z = z;
    b.width = width;
    b.tint = JB_RGB(255, 255, 255);
    return jb_draw_billboard(jb, &b);
}

static jb_result line3d(jb_context *jb, float ax, float az, float bx, float bz)
{
    jb_line3d l;

    memset(&l, 0, sizeof l);
    l.a.x = ax;
    l.a.y = 10.0f;
    l.a.z = az;
    l.b.x = bx;
    l.b.y = 10.0f;
    l.b.z = bz;
    l.color_a = l.color_b = JB_RGB(255, 255, 0);
    return jb_draw_line3d(jb, &l);
}

static jb_rect rect_at(int x, int y, int w, int h)
{
    jb_rect r;

    memset(&r, 0, sizeof r);
    r.x = x;
    r.y = y;
    r.w = w;
    r.h = h;
    r.color = JB_RGB(0, 200, 0);
    return r;
}

static jb_poly triangle(int x0, int y0, int x1, int y1, int x2, int y2)
{
    jb_poly p;

    memset(&p, 0, sizeof p);
    p.vertices = 3;
    p.v[0].x = x0, p.v[0].y = y0;
    p.v[1].x = x1, p.v[1].y = y1;
    p.v[2].x = x2, p.v[2].y = y2;
    p.v[0].color = JB_RGB(255, 0, 0);
    return p;
}

/* ------------------------------------------------------------------------ */

static void before(void)
{
    jb_context *jb = make(1, 1, 0);
    jb_stats s;
    int i, zero;

    memset(&s, 0x5a, sizeof s);
    check("before: ok", jb_frame_stats(jb, &s), JB_OK);
    check("before: frame", s.frame, 0);
    check("before: limit", s.records_limit, 8192);
    check("before: buckets", s.buckets, 1024);
    check("before: nearest", s.bucket_nearest, -1);
    check("before: farthest", s.bucket_farthest, -1);
    check("before: no function", s.first_refused_function[0], 0);
    check("before: no detail", s.first_refused_detail[0], 0);
    zero = s.draws == 0 && s.records == 0 && s.refused == 0 && s.console_draws == 0 &&
           s.faces == 0 && s.dropped_full == 0 && s.device_lost == 0;
    for (i = 0; i < JB_STATS_RESULTS; ++i)
        zero = zero && s.refused_results[i] == 0;
    check("before: counts 0", zero, 1);
    memset(&s, 0x5a, sizeof s);
    check("NULL context", jb_frame_stats(NULL, &s), JB_ERROR_INVALID_ARGUMENT);
    check("NULL context: zeroed", s.frame == 0 && s.records_limit == 0, 1);
    check("NULL out", jb_frame_stats(jb, NULL), JB_ERROR_INVALID_ARGUMENT);
    check("NULL out: latched", jb_check(jb, NULL), JB_ERROR_INVALID_ARGUMENT);
    jb_destroy(jb);
}

/*
 * The scene. Its draws, in order, with their fates:
 *   2D, recorded:  background rect (1 record), polyline (2), text "ok"
 *                  (2), sprite (1)
 *   2D, outside:   rect, triangle, line, text off the frame, sprite
 *   2D, empty:     rect of width 0, triangle with no area, texts "" and
 *                  " \n "
 *   meshes:        visible, facing one way and the other (one of the two
 *                  culled back), behind the eye (near), beyond the far
 *                  plane (far), beyond the band and off the frame inside
 *                  it (outside), flat (empty), the floor (clipped), a
 *                  subdivided face, and a mesh of no faces (no item)
 *   billboards:    visible, huge (cut), behind, beyond the far plane,
 *                  beyond the band, off the frame
 *   3D lines:      visible, through the near plane (cut), behind, beyond,
 *                  beyond the band, off the frame
 *   refused:       jb_draw_rect(NULL), jb_draw_mesh(NULL mesh),
 *                  jb_set_layer(7)
 *   console:       jb_prim_rect, a GP0 triangle, a GP0 state word, a GP0
 *                  polyline, a table of 2 records
 */
static void scene_frame(jb_context *jb, const jb_texture *tex)
{
    jb_rect r;
    jb_poly p;
    jb_line l;
    jb_vertex pl[3];
    jb_polyline poly;
    jb_sprite sp;
    jb_mesh none;
    jb_ot *ot;
    uint32_t words[8];

    check("begin", jb_begin_frame(jb, 0), JB_OK);
    /* 2D */
    jb_set_layer(jb, JB_LAYER_BACKGROUND);
    r = rect_at(0, 0, 40, 40);
    check("rect", jb_draw_rect(jb, &r), JB_OK);
    jb_set_layer(jb, JB_LAYER_OVERLAY);
    memset(pl, 0, sizeof pl);
    pl[0].x = 10, pl[0].y = 100, pl[1].x = 50, pl[1].y = 120, pl[2].x = 90, pl[2].y = 100;
    memset(&poly, 0, sizeof poly);
    poly.v = pl;
    poly.count = 3;
    check("polyline", jb_draw_polyline(jb, &poly), JB_OK);
    check("text", jb_draw_text(jb, 10, 10, JB_RGB(255, 255, 255), "ok"), JB_OK);
    memset(&sp, 0, sizeof sp);
    sp.texture = tex;
    sp.x = 200;
    sp.y = 200;
    check("sprite", jb_draw_sprite(jb, &sp), JB_OK);
    r = rect_at(400, 10, 10, 10);
    check("rect outside", jb_draw_rect(jb, &r), JB_OK);
    p = triangle(500, 10, 540, 10, 520, 40);
    check("triangle outside", jb_draw_poly(jb, &p), JB_OK);
    memset(&l, 0, sizeof l);
    l.v[0].x = 10, l.v[0].y = 300, l.v[1].x = 60, l.v[1].y = 320;
    check("line outside", jb_draw_line(jb, &l), JB_OK);
    check("text outside", jb_draw_text(jb, -1000, 10, JB_RGB(255, 255, 255), "hi"), JB_OK);
    sp.x = -500;
    check("sprite outside", jb_draw_sprite(jb, &sp), JB_OK);
    r = rect_at(10, 10, 0, 10);
    check("rect empty", jb_draw_rect(jb, &r), JB_OK);
    p = triangle(10, 10, 50, 50, 90, 90);
    check("triangle empty", jb_draw_poly(jb, &p), JB_OK);
    check("text empty", jb_draw_text(jb, 10, 10, JB_RGB(255, 255, 255), ""), JB_OK);
    check("text blank", jb_draw_text(jb, 10, 10, JB_RGB(255, 255, 255), " \n "), JB_OK);
    /* meshes */
    check("face", quad(jb, quad_ccw, 1, 0.0f, 0.0f, -1000.0f, 0.5f, 0), JB_OK);
    check("face one way", quad(jb, quad_ccw, 0, 0.0f, 0.0f, -1000.0f, 0.5f, 0), JB_OK);
    check("face the other", quad(jb, quad_cw, 0, 0.0f, 0.0f, -1000.0f, 0.5f, 0), JB_OK);
    check("face behind", quad(jb, quad_ccw, 1, 0.0f, 0.0f, 500.0f, 0.5f, 0), JB_OK);
    check("face beyond", quad(jb, quad_ccw, 1, 0.0f, 0.0f, -8000.0f, 1.0f, 0), JB_OK);
    check("face beyond the band", quad(jb, quad_ccw, 1, 6000.0f, 0.0f, -500.0f, 0.5f, 0),
          JB_OK);
    check("face off the frame", quad(jb, quad_ccw, 1, 1200.0f, 0.0f, -500.0f, 0.5f, 0), JB_OK);
    check("face flat", quad(jb, quad_flat, 1, 0.0f, 0.0f, -1000.0f, 0.5f, 0), JB_OK);
    check("floor", floor_quad(jb), JB_OK);
    check("subdivided", quad(jb, quad_ccw, 1, 0.0f, 0.0f, -1000.0f, 0.5f, 16), JB_OK);
    memset(&none, 0, sizeof none);
    none.vertex_count = 4;
    none.positions = quad_ccw;
    check("no faces", jb_draw_mesh(jb, &none, NULL), JB_OK);
    /* billboards */
    check("billboard", billboard(jb, 0.0f, -800.0f, 40.0f), JB_OK);
    check("billboard huge", billboard(jb, 0.0f, -100.0f, 1000.0f), JB_OK);
    check("billboard behind", billboard(jb, 0.0f, 100.0f, 40.0f), JB_OK);
    check("billboard beyond", billboard(jb, 0.0f, -9000.0f, 40.0f), JB_OK);
    check("billboard beyond the band", billboard(jb, 9000.0f, -500.0f, 40.0f), JB_OK);
    check("billboard off the frame", billboard(jb, 1500.0f, -500.0f, 20.0f), JB_OK);
    /* 3D lines */
    check("line3d", line3d(jb, -100.0f, -500.0f, 100.0f, -500.0f), JB_OK);
    check("line3d through near", line3d(jb, 20.0f, 100.0f, 20.0f, -500.0f), JB_OK);
    check("line3d behind", line3d(jb, 0.0f, 100.0f, 10.0f, 200.0f), JB_OK);
    check("line3d beyond", line3d(jb, 0.0f, -6000.0f, 10.0f, -7000.0f), JB_OK);
    check("line3d beyond the band", line3d(jb, 9000.0f, -500.0f, 9100.0f, -500.0f), JB_OK);
    check("line3d off the frame", line3d(jb, 1200.0f, -500.0f, 1300.0f, -500.0f), JB_OK);
    /* refused */
    check("rect NULL", jb_draw_rect(jb, NULL), JB_ERROR_INVALID_ARGUMENT);
    check("mesh NULL", jb_draw_mesh(jb, NULL, NULL), JB_ERROR_INVALID_ARGUMENT);
    check("layer 7", jb_set_layer(jb, 7), JB_ERROR_INVALID_ARGUMENT);
    /* console */
    r = rect_at(250, 200, 20, 20);
    check("console rect", jb_prim_rect(jb, &r), JB_OK);
    words[0] = 0x20ff0000u;
    words[1] = xy(300, 10);
    words[2] = xy(310, 10);
    words[3] = xy(300, 20);
    words[4] = 0xe1000000u;
    check("gp0 triangle and state", jb_gp0(jb, words, 5), JB_OK);
    words[0] = 0x4800ff00u;
    words[1] = xy(300, 30);
    words[2] = xy(310, 30);
    words[3] = xy(310, 40);
    words[4] = 0x55555555u;
    check("gp0 polyline", jb_gp0(jb, words, 5), JB_OK);
    ot = jb_ot_create(jb, 4, 4, NULL);
    check("table", ot != NULL, 1);
    if (ot != NULL) {
        r = rect_at(280, 200, 5, 5);
        jb_ot_add_rect(ot, 0, &r);
        jb_ot_add_rect(ot, 1, &r);
        check("table drawn", jb_ot_draw(jb, ot), JB_OK);
        jb_ot_destroy(ot);
    }
    check("end: the first refusal", jb_end_frame(jb), JB_ERROR_INVALID_ARGUMENT);
}

static void check_scene(const jb_stats *s)
{
    check("frame", s->frame, 1);
    check("device", s->device_lost, 0);
    /* 2D: 4 recorded, 5 outside, 4 empty and the refused rect; meshes: 10
       of a face, the one of none and the refused one; 6 billboards; 6
       lines */
    check("draws", s->draws, 14 + 12 + 6 + 6);
    check("draws recorded", s->draws_recorded, 4 + 4 + 2 + 2);
    check("draws refused", s->draws_refused, 2);
    check("console draws", s->console_draws, 1 + 1 + 1 + 2);
    check("refused", s->refused, 3);
    check("refused: invalid", s->refused_results[JB_ERROR_INVALID_ARGUMENT], 3);
    check("refused: other", s->refused_results[JB_ERROR_OUT_OF_MEMORY], 0);
    check("refused: first", s->first_refused_result, JB_ERROR_INVALID_ARGUMENT);
    check_str("refused: function", s->first_refused_function, "jb_draw_rect");
    check_str("refused: detail", s->first_refused_detail, "jb_draw_rect: rect is NULL");
    check("culled back", s->culled_back, 1);
    check("culled near", s->culled_near, 1 + 1 + 1);
    check("culled far", s->culled_far, 1 + 1 + 1);
    check("culled outside", s->culled_outside, 5 + 2 + 2 + 2);
    check("empty", s->empty, 4 + 1);
    check("dropped full", s->dropped_full, 0);
    check("faces", s->faces, 10);
    check("faces recorded", s->faces_recorded, 4);
    check("faces clipped", s->faces_clipped, 1);
    check("faces subdivided", s->faces_subdivided, 1);
    check("billboards cut", s->billboards_clipped, 1);
    check("lines cut", s->lines3d_clipped, 1);
    check("records by layer", s->records_background + s->records_scene + s->records_overlay,
          s->records);
    check("records background", s->records_background, 1);
    check("records overlay", s->records_overlay, 2 + 2 + 1);
    check("records scene", s->records_scene >= 4 + 2 + 2, 1);
    check("limit", s->records_limit, 8192);
    check("buckets", s->buckets, 1024);
    check("bucket range",
          s->bucket_nearest >= 0 && s->bucket_nearest < s->bucket_farthest &&
              s->bucket_farthest < 1024,
          1);
}

static void make_texture(jb_context *jb, jb_texture *t)
{
    uint16_t texels[16 * 16];
    jb_texture_desc d;
    int i;

    for (i = 0; i < 16 * 16; ++i)
        texels[i] = JB_RGB15(31, (i & 15) * 2, 0);
    memset(&d, 0, sizeof d);
    d.width = 16;
    d.height = 16;
    d.depth = JB_TEX_15BIT;
    d.texels = texels;
    check("texture", jb_texture_create(jb, &d, t), JB_OK);
}

static jb_stats scene(int scale, int threads, int geometry, int options, int ids)
{
    jb_context *jb = make(scale, threads, 0);
    jb_texture tex;
    jb_stats s;
    int before_failures = api_t.failures;

    jb_set_geometry(jb, geometry);
    jb_set_precise_vertices(jb, options);
    jb_set_perspective_correct(jb, options);
    check("debug IDs", jb_set_debug_ids(jb, ids), JB_OK);
    make_texture(jb, &tex);
    scene_frame(jb, &tex);
    s = stats_of(jb);
    check_scene(&s);
    if (api_t.failures > before_failures)
        printf("  (scene at %dx, %d threads, geometry %d, options %d, ids %d)\n", scale, threads,
               geometry, options, ids);
    jb_destroy(jb);
    return s;
}

/* The scene's counts, the same whatever draws them. */
static void same(int geometry, int short_run)
{
    static const int scales[] = {1, 2, 3};
    jb_stats first = scene(1, 1, geometry, 0, 0), s;
    int i, t, o;

    for (i = 0; i < (short_run ? 2 : 3); ++i)
        for (t = 1; t <= 4; t += 3)
            for (o = 0; o < 2; ++o) {
                s = scene(scales[i], t, geometry, o, o);
                if (!check("same counts", memcmp(&s, &first, sizeof s), 0))
                    printf("  (at %dx, %d threads, options %d, geometry %d)\n", scales[i], t, o,
                           geometry);
            }
}

/* A frame of 8 records: 5 rectangles, a text of which 3 characters fit
   (recorded), then a mesh of 3 faces (its first finds the frame full, the
   other two counted dropped unseen), a rectangle and a polyline, all
   dropped, each draw failing once. */
static void full(void)
{
    static const jb_gte_vec pos[8] = {{-200, -200, 0}, {-100, -200, 0}, {-100, -100, 0},
                                      {-200, -100, 0}, {100, 100, 0},   {200, 100, 0},
                                      {200, 200, 0},   {100, 200, 0}};
    static const jb_mesh_face faces[3] = {
        {{0, 1, 2, 3}, 4, 0}, {{4, 5, 6, 7}, 4, 0}, {{0, 1, 2, 0}, 3, 0}};
    jb_context *jb = make(1, 1, 8);
    jb_material m;
    jb_mesh mesh;
    jb_mat4 model = jb_mat4_translate(0.0f, 0.0f, -1000.0f);
    jb_rect r = rect_at(5, 5, 5, 5);
    jb_vertex pl[3];
    jb_polyline poly;
    const char *detail = NULL;
    jb_stats s;
    int i;

    memset(&m, 0, sizeof m);
    m.color = JB_RGB(200, 100, 50);
    m.unlit = 1;
    m.double_sided = 1;
    memset(&mesh, 0, sizeof mesh);
    mesh.vertex_count = 8;
    mesh.positions = pos;
    mesh.face_count = 3;
    mesh.faces = faces;
    mesh.material_count = 1;
    mesh.materials = &m;
    memset(pl, 0, sizeof pl);
    pl[0].x = 10, pl[0].y = 100, pl[1].x = 50, pl[1].y = 120, pl[2].x = 90, pl[2].y = 100;
    memset(&poly, 0, sizeof poly);
    poly.v = pl;
    poly.count = 3;
    jb_begin_frame(jb, 0);
    for (i = 0; i < 5; ++i)
        check("full: rect", jb_draw_rect(jb, &r), JB_OK);
    check("full: text", jb_draw_text(jb, 10, 10, JB_RGB(255, 255, 255), "abcdef"),
          JB_ERROR_OUT_OF_MEMORY);
    check("full: mesh", jb_draw_mesh(jb, &mesh, &model), JB_ERROR_OUT_OF_MEMORY);
    check("full: rect dropped", jb_draw_rect(jb, &r), JB_ERROR_OUT_OF_MEMORY);
    check("full: polyline dropped", jb_draw_polyline(jb, &poly), JB_ERROR_OUT_OF_MEMORY);
    check("full: the first failure", jb_check(jb, &detail), JB_ERROR_OUT_OF_MEMORY);
    check_str("full: detail", detail,
              "jb_draw_text: the frame is full (8 records); raise jb_config.max_primitives");
    jb_end_frame(jb);
    s = stats_of(jb);
    check("full: records", s.records, 8);
    check("full: limit", s.records_limit, 8);
    check("full: items dropped", s.dropped_full, 3 + 1 + 1);
    check("full: draws", s.draws, 9);
    check("full: recorded", s.draws_recorded, 6);
    check("full: refused draws", s.draws_refused, 4);
    check("full: refused", s.refused, 4);
    check("full: refused by result", s.refused_results[JB_ERROR_OUT_OF_MEMORY], 4);
    check_str("full: first function", s.first_refused_function, "jb_draw_text");
    check("full: faces", s.faces, 3);
    check("full: faces recorded", s.faces_recorded, 0);
    check("full: no other reason", s.culled_back + s.culled_near + s.culled_far +
                                       s.culled_outside + s.empty,
          0);
    jb_destroy(jb);
}

static void reset(void)
{
    jb_context *jb = make(1, 1, 0);
    jb_rect r = rect_at(5, 5, 5, 5);
    uint32_t words[4];
    jb_stats s;
    int i;

    /* The console level before any frame: counted nowhere. */
    words[0] = 0x20ff0000u;
    words[1] = xy(300, 10);
    words[2] = xy(310, 10);
    words[3] = xy(300, 20);
    for (i = 0; i < 100; ++i) {
        jb_prim_rect(jb, &r);
        jb_gp0(jb, words, 4);
        jb_draw_rect(jb, &r); /* refused: no frame */
    }
    jb_begin_frame(jb, 0);
    jb_draw_rect(jb, &r);
    jb_draw_rect(jb, NULL);
    /* Reported again, not new: jb_check's, and jb_end_frame's below. */
    check("reset: reported again", jb_check(jb, NULL), JB_ERROR_INVALID_ARGUMENT);
    jb_draw_rect(jb, NULL);
    check("reset: the end reports it", jb_end_frame(jb), JB_ERROR_INVALID_ARGUMENT);
    s = stats_of(jb);
    check("reset: frame 1", s.frame, 1);
    check("reset: none of the console's before it", s.console_draws, 0);
    check("reset: frame 1 draws", s.draws, 3);
    check("reset: frame 1 refused", s.refused, 2);
    /* Between frames: counted in no frame. */
    jb_prim_rect(jb, &r);
    check("reset: outside a frame", jb_draw_rect(jb, &r), JB_ERROR_INVALID_ARGUMENT);
    check("reset: clear colour", jb_begin_frame(jb, 0x1000000u), JB_ERROR_INVALID_ARGUMENT);
    check("reset: still frame 1", stats_of(jb).draws, 3);
    jb_begin_frame(jb, 0);
    s = stats_of(jb);
    check("reset: in a frame, the last one's", s.frame == 1 && s.draws == 3, 1);
    check("reset: begin in a frame", jb_begin_frame(jb, 0), JB_ERROR_INVALID_ARGUMENT);
    jb_draw_rect(jb, &r);
    jb_draw_rect(jb, &r);
    jb_draw_rect(jb, &r);
    check("reset: the failures between frames", jb_end_frame(jb), JB_ERROR_INVALID_ARGUMENT);
    s = stats_of(jb);
    check("reset: frame 2", s.frame, 2);
    check("reset: frame 2 draws", s.draws, 3);
    check("reset: frame 2 records", s.records, 3);
    check("reset: frame 2 refused", s.refused, 1);
    check("reset: frame 2 console", s.console_draws, 0);
    check_str("reset: frame 2 first", s.first_refused_function, "jb_begin_frame");
    jb_begin_frame(jb, 0);
    jb_end_frame(jb);
    s = stats_of(jb);
    check("reset: frame 3", s.frame == 3 && s.draws == 0 && s.refused == 0 && s.records == 0 &&
                                s.bucket_nearest == -1 && s.first_refused_detail[0] == 0,
          1);
    jb_destroy(jb);
}

/* The first refusal's function, for calls of other kinds. */
static void names(void)
{
    jb_context *jb = make(1, 1, 0);
    jb_camera cam;
    jb_stats s;

    memset(&cam, 0, sizeof cam);
    cam.target.z = -1.0f;
    cam.fov_y = 200.0f; /* outside 0..180 */
    jb_begin_frame(jb, 0);
    jb_set_camera(jb, &cam);
    jb_set_scale(jb, -1);
    jb_end_frame(jb);
    s = stats_of(jb);
    check_str("names: camera", s.first_refused_function, "jb_set_camera");
    check("names: both", s.refused, 2);
    jb_destroy(jb);
}

/* The reasons the scene does not reach. */
static void reasons(void)
{
    jb_context *jb = make(1, 1, 0);
    jb_texture tex;
    jb_billboard b;
    jb_poly p = triangle(-1700, 72, 2403, 75, 2399, 75);
    jb_stats s;
    uint16_t texels[9];
    jb_texture_desc d;
    int i;

    /* A sliver: an area (12 pixels of 4100 across), in the frame, which
       the clipping leaves out where it is cut, thinner than a pixel. */
    jb_begin_frame(jb, 0);
    check("sliver", jb_draw_poly(jb, &p), JB_OK);
    jb_end_frame(jb);
    s = stats_of(jb);
    check("sliver: empty", s.empty, 1);
    check("sliver: not outside", s.culled_outside, 0);
    check("sliver: nothing", s.records, 0);
    /* Coordinates past float's range once transformed (the float path;
       the GTE path refuses such a matrix). */
    jb_set_geometry(jb, JB_GEOMETRY_FLOAT);
    jb_begin_frame(jb, 0);
    check("not finite", quad(jb, quad_ccw, 1, 0.0f, 0.0f, -1000.0f, 3e36f, 0), JB_OK);
    jb_end_frame(jb);
    s = stats_of(jb);
    check("not finite: outside", s.culled_outside, 1);
    check("not finite: a face", s.faces, 1);
    check("not finite: refused nothing", s.refused, 0);
    /* A billboard near the frame's edge whose quad spans() leaves whole
       (x -18 .. 6 against the margin's -16): not cut. */
    for (i = 0; i < 9; ++i)
        texels[i] = JB_RGB15(31, 0, 0);
    memset(&d, 0, sizeof d);
    d.width = d.height = 3;
    d.depth = JB_TEX_15BIT;
    d.texels = texels;
    check("3 x 3 texture", jb_texture_create(jb, &d, &tex), JB_OK);
    memset(&b, 0, sizeof b);
    b.texture = &tex;
    b.position.x = -166.0f;
    b.position.z = -208.0f;
    b.width = b.height = 24.0f;
    jb_begin_frame(jb, 0);
    check("billboard at the edge", jb_draw_billboard(jb, &b), JB_OK);
    jb_end_frame(jb);
    s = stats_of(jb);
    check("billboard at the edge: recorded", s.records, 1);
    check("billboard at the edge: not cut", s.billboards_clipped, 0);
    jb_destroy(jb);
}

static jb_context *make_32(int geometry)
{
    jb_config c;
    jb_context *jb;

    memset(&c, 0, sizeof c);
    c.width = 32;
    c.height = 32;
    jb = must_create(&c);
    check("32 x 32: geometry", jb_set_geometry(jb, geometry), JB_OK);
    return jb;
}

/* A clipped face judged at the positions the clipping works with: a
   triangle whose given positions miss the frame in one pass but which,
   settled to whole pixels and with its seam vertex on its integer
   position in the precise pass, has no area in either: empty, not off
   the frame. */
static void clipped_positions(void)
{
    static const jb_gte_vec pos[3] = {{-377, 2926, -16}, {-19, 952, -15}, {441, 8192, -21}};
    static const jb_mesh_face face[1] = {{{0, 1, 2, 0}, 3, 0}};
    jb_context *jb = make_32(JB_GEOMETRY_GTE);
    jb_camera cam;
    jb_material m;
    jb_mesh mesh;
    jb_mat4 t = jb_mat4_translate(0.0f, 8.0f, 0.0f), sc = jb_mat4_scale(1.0f, 1.0f / 2048.0f, 1.0f);
    jb_mat4 model = jb_mat4_mul(&t, &sc);
    jb_stats s;

    memset(&cam, 0, sizeof cam);
    cam.target.z = -1.0f;
    cam.up.y = 1.0f;
    cam.projection = 28.0f;
    cam.z_near = 1.0f;
    cam.z_far = 32767.0f;
    check("clipped positions: camera", jb_set_camera(jb, &cam), JB_OK);
    memset(&m, 0, sizeof m);
    m.unlit = 1;
    m.double_sided = 1;
    memset(&mesh, 0, sizeof mesh);
    mesh.vertex_count = 3;
    mesh.positions = pos;
    mesh.face_count = 1;
    mesh.faces = face;
    mesh.material_count = 1;
    mesh.materials = &m;
    jb_begin_frame(jb, 0);
    check("clipped positions: draw", jb_draw_mesh(jb, &mesh, &model), JB_OK);
    jb_end_frame(jb);
    s = stats_of(jb);
    check("clipped positions: nothing", s.records, 0);
    check("clipped positions: empty", s.empty, 1);
    check("clipped positions: not outside", s.culled_outside, 0);
    jb_destroy(jb);
}

/* A 3D line nearer than the near plane but for one end on it: rejected
   at the near plane, so counted nearer, not beyond the far one. */
static void line_on_near(void)
{
    jb_context *jb = make_32(JB_GEOMETRY_FLOAT);
    jb_line3d l;
    jb_stats s;

    memset(&l, 0, sizeof l);
    l.a.y = 3.0f;
    l.a.z = -32.0f; /* the default near plane */
    l.b.x = -5.0f;
    l.b.y = 9.0f;
    l.b.z = -4.0f;
    l.color_a = l.color_b = JB_RGB(255, 255, 255);
    jb_begin_frame(jb, 0);
    check("line on near: draw", jb_draw_line3d(jb, &l), JB_OK);
    jb_end_frame(jb);
    s = stats_of(jb);
    check("line on near: nothing", s.records, 0);
    check("line on near: near", s.culled_near, 1);
    check("line on near: not far", s.culled_far, 0);
    jb_destroy(jb);
}

/* The context's allocator, failing while fail_alloc is set. */
static int fail_alloc;

static void *test_alloc(void *user, size_t size)
{
    (void)user;
    return fail_alloc ? NULL : malloc(size);
}

static void test_free(void *user, void *p)
{
    (void)user;
    free(p);
}

/* No memory for the first debug description: the draw fails, a mesh at
   its first face, which counts as refused and under no reason; the faces
   after it count nowhere. */
static void description_memory(void)
{
    static const jb_gte_vec pos[8] = {{-200, -200, 0}, {-100, -200, 0}, {-100, -100, 0},
                                      {-200, -100, 0}, {100, 100, 0},   {200, 100, 0},
                                      {200, 200, 0},   {100, 200, 0}};
    static const jb_mesh_face faces[2] = {{{0, 1, 2, 3}, 4, 0}, {{4, 5, 6, 7}, 4, 0}};
    jb_config c;
    jb_context *jb;
    jb_material m;
    jb_mesh mesh;
    jb_mat4 model = jb_mat4_translate(0.0f, 0.0f, -1000.0f);
    jb_stats s;

    memset(&c, 0, sizeof c);
    c.alloc = test_alloc;
    c.free = test_free;
    jb = must_create(&c);
    memset(&m, 0, sizeof m);
    m.unlit = 1;
    m.double_sided = 1;
    memset(&mesh, 0, sizeof mesh);
    mesh.vertex_count = 8;
    mesh.positions = pos;
    mesh.face_count = 2;
    mesh.faces = faces;
    mesh.material_count = 1;
    mesh.materials = &m;
    check("description: IDs on", jb_set_debug_ids(jb, 1), JB_OK);
    jb_begin_frame(jb, 0);
    fail_alloc = 1;
    check("description: mesh", jb_draw_mesh(jb, &mesh, &model), JB_ERROR_OUT_OF_MEMORY);
    fail_alloc = 0;
    jb_end_frame(jb);
    s = stats_of(jb);
    check("description: refused", s.refused_results[JB_ERROR_OUT_OF_MEMORY], 1);
    check("description: draw refused", s.draws_refused, 1);
    check("description: the face reached", s.faces, 1);
    check("description: not dropped", s.dropped_full, 0);
    check("description: no reason", s.culled_back + s.culled_near + s.culled_far +
                                         s.culled_outside + s.empty,
          0);
    check("description: nothing", s.records, 0);
    jb_destroy(jb);
}

/* Non-overlapping draws: rectangles, a text and a mesh. */
static void prefix_frame(jb_context *jb)
{
    static const jb_gte_vec pos[4] = {{-50, -50, 0}, {50, -50, 0}, {50, 50, 0}, {-50, 50, 0}};
    static const jb_mesh_face faces[1] = {{{0, 1, 2, 3}, 4, 0}};
    jb_material m;
    jb_mesh mesh;
    jb_mat4 model = jb_mat4_translate(0.0f, -60.0f, -500.0f);
    int i;

    memset(&m, 0, sizeof m);
    m.unlit = 1;
    m.double_sided = 1;
    m.color = JB_RGB(0, 0, 200);
    memset(&mesh, 0, sizeof mesh);
    mesh.vertex_count = 4;
    mesh.positions = pos;
    mesh.face_count = 1;
    mesh.faces = faces;
    mesh.material_count = 1;
    mesh.materials = &m;
    jb_begin_frame(jb, 0);
    for (i = 0; i < 4; ++i) {
        jb_rect r = rect_at(10 + 20 * i, 10, 10, 10);

        jb_draw_rect(jb, &r);
    }
    jb_draw_text(jb, 10, 200, JB_RGB(255, 255, 255), "IDs");
    jb_draw_mesh(jb, &mesh, &model);
    jb_end_frame(jb);
}

/* A frame capped short of its draws records a prefix of what a roomy one
   records: the same IDs and descriptions for the draws it took whole (its
   last one may have fewer records), each such draw's pixels its ID. */
static void prefix(void)
{
    static const int xs[4] = {15, 35, 55, 75};
    jb_context *roomy = make(1, 1, 0), *capped = make(1, 1, 5);
    uint32_t n, i;
    jb_stats s;
    int k;

    jb_set_debug_ids(roomy, 1);
    jb_set_debug_ids(capped, 1);
    prefix_frame(roomy);
    prefix_frame(capped);
    n = jb_debug_record_count(capped);
    s = stats_of(capped);
    check("prefix: records", s.records, 5);
    check("prefix: draws", (long long)n, 5);
    check("prefix: roomy", (long long)jb_debug_record_count(roomy), 6);
    check("prefix: dropped", s.dropped_full, 1);
    for (i = 1; i <= n; ++i) {
        jb_debug_draw a, b;

        jb_debug_record(roomy, i, &a);
        jb_debug_record(capped, i, &b);
        check("prefix: the same draw", a.kind == b.kind && a.face == b.face &&
                                           a.bucket == b.bucket && a.otz == b.otz &&
                                           a.flags == b.flags && a.layer == b.layer,
              1);
        check("prefix: records", i < n ? b.records == a.records : b.records <= a.records, 1);
    }
    for (k = 0; k < 4; ++k) {
        int w = 0, h = 0;
        const uint32_t *ids = jb_frame_ids(capped, &w, &h);
        uint32_t got = ids != NULL ? ids[10 * w + xs[k]] : 0;

        ids = jb_frame_ids(roomy, &w, &h);
        check("prefix: the rectangle's ID", (long long)got,
              ids != NULL ? (long long)ids[10 * w + xs[k]] : -1);
        check("prefix: its own", (long long)got, k + 1);
    }
    jb_destroy(roomy);
    jb_destroy(capped);
}

int main(int argc, char **argv)
{
    int short_run = argc > 1 && strcmp(argv[1], "--short") == 0;

    before();
    same(JB_GEOMETRY_GTE, short_run);
    same(JB_GEOMETRY_FLOAT, short_run);
    full();
    reset();
    names();
    reasons();
    clipped_positions();
    line_on_near();
    description_memory();
    prefix();
    return finish("api_stats");
}
