/*
 * api_projection: jb_frame_projection through <jitterbug.h> alone, against
 * what the 3D draws actually draw, on the backend jb_create gives:
 * registered as it is (the software backend) and with jb_create forced
 * onto Vulkan (vk_force.c). Self-checking, no stored hashes.
 *
 *   fields      before the first frame, in a frame and after it: the
 *               width as jb_frame_size gives it (a widescreen switch in a
 *               frame showing only after it), the scale and subpixel at
 *               once, the camera with its defaults, h rounded on the GTE
 *               path alone, the planes (the GTE path's near one where its
 *               divide stops overflowing), and the matrices' elements as
 *               the header lists them; fog the GTE refuses does not
 *               matter
 *   errors      NULL arguments; a camera the GTE path refuses (h past
 *               65535, its near plane not nearer than the far one) on
 *               that path but not on the float one, *out all zero, and
 *               nothing latched
 *   markers     on both paths, at 1x to 4x (--short: 1x and 3x), with
 *               widescreen and precise vertices off and on, for two
 *               cameras (H 256 from the origin; a turned, rolled one with
 *               its field of view, so a fractional h on the float path):
 *               small triangles facing the camera with a corner at a
 *               world point, their edges along the screen's axes. The
 *               point through proj x view, as a host projects it, gives
 *               the first column and row jitterbug covers: with subpixel
 *               the first pixel whose host centre is at or past it (up
 *               to the 1/256 pixel rounding), else, on the float path, the
 *               floor of its 1x position; on the GTE path exactly the
 *               GTE's own result for h and the centre in its registers
 *               (jb_gte_project), within the header's bound of that
 *               floor. Every pixel of a triangle has the depth clip w
 *               gives (exactly, on the GTE path, for a point a whole GTE
 *               unit deep), and the window depth of the header's formula
 *               is proj's and proj_zo's
 *   floor       the same configurations: a large floor seen at a slant;
 *               every pixel's depth against the ray through its host
 *               centre, unprojected through the inverse of proj x view
 *               and met with the floor's plane (with whole pixels, within
 *               the depths a one-pixel move of the floor spans)
 *   near        a wall across the view at depths either side of the GTE
 *               path's near plane (32.25 for H 256, z_near 10): drawn or
 *               not as clip_near says, on each path
 */
#include "api_test.h"

#include <math.h>

/* ------------------------------------------------------------------------ */
/* Small maths, in double */

typedef struct dvec {
    double x, y, z;
} dvec;

static dvec dv(double x, double y, double z)
{
    dvec v;

    v.x = x, v.y = y, v.z = z;
    return v;
}

static dvec sub(dvec a, dvec b)
{
    return dv(a.x - b.x, a.y - b.y, a.z - b.z);
}

static dvec cross(dvec a, dvec b)
{
    return dv(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}

static dvec unit(dvec a)
{
    double l = sqrt(a.x * a.x + a.y * a.y + a.z * a.z);

    return dv(a.x / l, a.y / l, a.z / l);
}

/* m x (x, y, z, w), m a jb_mat4 (column-major), in double. */
static void mul4(const jb_mat4 *m, const double in[4], double out[4])
{
    int r, c;

    for (r = 0; r < 4; ++r) {
        out[r] = 0;
        for (c = 0; c < 4; ++c)
            out[r] += (double)m->m[c * 4 + r] * in[c];
    }
}

/* a x b, 4 x 4 row-major in double, from jb_mat4s. */
static void prod(const jb_mat4 *a, const jb_mat4 *b, double out[4][4])
{
    int r, c, k;

    for (r = 0; r < 4; ++r)
        for (c = 0; c < 4; ++c) {
            out[r][c] = 0;
            for (k = 0; k < 4; ++k)
                out[r][c] += (double)a->m[k * 4 + r] * (double)b->m[c * 4 + k];
        }
}

/* The inverse of m (Gauss-Jordan with partial pivoting); 0 if singular. */
static int invert(double m[4][4], double inv[4][4])
{
    double a[4][8];
    int r, c, k;

    for (r = 0; r < 4; ++r)
        for (c = 0; c < 8; ++c)
            a[r][c] = c < 4 ? m[r][c] : (c - 4 == r ? 1.0 : 0.0);
    for (c = 0; c < 4; ++c) {
        int p = c;

        for (r = c + 1; r < 4; ++r)
            if (fabs(a[r][c]) > fabs(a[p][c]))
                p = r;
        if (fabs(a[p][c]) < 1e-300)
            return 0;
        for (k = 0; k < 8; ++k) {
            double t = a[c][k];

            a[c][k] = a[p][k], a[p][k] = t;
        }
        for (r = 0; r < 4; ++r) {
            double f = a[r][c] / a[c][c];

            if (r == c)
                continue;
            for (k = 0; k < 8; ++k)
                a[r][k] -= f * a[c][k];
        }
    }
    for (r = 0; r < 4; ++r)
        for (c = 0; c < 4; ++c)
            inv[r][c] = a[r][c + 4] / a[r][r];
    return 1;
}

/* ------------------------------------------------------------------------ */
/* The host's side: a world point through proj x view */

typedef struct hostpt {
    double sx, sy; /* window position less pixel_offset: jitterbug's sample
                      coordinates, frame pixels, y down */
    double px, py; /* the same in 1x pixels */
    double d;      /* clip w: the view depth */
    double zgl, zzo; /* window depth through proj and through proj_zo */
} hostpt;

static hostpt host_project(const jb_projection *p, dvec w)
{
    double world[4], eye[4], clip[4], clip_zo[4];
    hostpt o;

    world[0] = w.x, world[1] = w.y, world[2] = w.z, world[3] = 1;
    mul4(&p->view, world, eye);
    mul4(&p->proj, eye, clip);
    mul4(&p->proj_zo, eye, clip_zo);
    o.d = clip[3];
    o.sx = (clip[0] / clip[3] + 1) * 0.5 * p->frame_width - p->pixel_offset;
    o.sy = (1 - clip[1] / clip[3]) * 0.5 * p->frame_height - p->pixel_offset;
    o.px = o.sx / p->scale;
    o.py = o.sy / p->scale;
    o.zgl = (clip[2] / clip[3] + 1) * 0.5;
    o.zzo = clip_zo[2] / clip_zo[3];
    return o;
}

/* The header's window depth for a view depth d. */
static double window_depth(const jb_projection *p, double d)
{
    double n = p->clip_near, f = p->clip_far;

    return f * (d - n) / ((f - n) * d);
}

/* The window depth a host writes for a jb_frame_depth value d, by the
   header's branches, from the matrix's own float m[10] and m[14]. */
static double host_window_depth(const jb_projection *p, float d, int zo)
{
    const jb_mat4 *m = zo ? &p->proj_zo : &p->proj;
    double z;

    if (!(d < INFINITY))
        return 1;
    if (d == 0.0f)
        return 0;
    z = (double)m->m[14] / (double)d - (double)m->m[10];
    z = zo ? z : 0.5 * z + 0.5;
    return z < 0 ? 0 : z > 1 ? 1 : z;
}

/* The window depth the host's own geometry has at view depth d, through
   the matrix (as host_project, for a point on the axis). */
static double matrix_window_depth(const jb_projection *p, double d, int zo)
{
    double eye[4], clip[4];

    eye[0] = 0, eye[1] = 0, eye[2] = -d, eye[3] = 1;
    mul4(zo ? &p->proj_zo : &p->proj, eye, clip);
    return zo ? clip[2] / clip[3] : (clip[2] / clip[3] + 1) * 0.5;
}

/* ------------------------------------------------------------------------ */
/* Cameras, and the camera's own axes (computed here, not from view) */

static jb_camera camera_a(void)
{
    jb_camera c;

    memset(&c, 0, sizeof c);
    c.target.z = -1; /* the default view, spelt out for axes_of */
    c.up.y = 1;
    c.projection = 256;
    return c;
}

static jb_camera camera_b(void)
{
    jb_camera c;

    memset(&c, 0, sizeof c);
    c.eye.x = 120, c.eye.y = 90, c.eye.z = 260;
    c.target.x = -40, c.target.y = -10, c.target.z = -700;
    c.up.x = 0.1f, c.up.y = 1, c.up.z = 0;
    c.fov_y = 52;
    c.z_near = 20;
    c.z_far = 3000;
    return c;
}

/* H 255.5: a tie, 256 on the GTE path (halves away from zero), 255.5 on
   the float one. */
static jb_camera camera_c(void)
{
    jb_camera c = camera_a();

    c.projection = 255.5f;
    return c;
}

static jb_camera camera_n(int cam)
{
    return cam == 1 ? camera_b() : cam == 2 ? camera_c() : camera_a();
}

typedef struct axes {
    dvec eye, r, u, b; /* the camera's position, right, up and back */
} axes;

static axes axes_of(const jb_camera *c)
{
    axes a;
    dvec f;

    a.eye = dv(c->eye.x, c->eye.y, c->eye.z);
    f = unit(sub(dv(c->target.x, c->target.y, c->target.z), a.eye));
    a.r = unit(cross(f, dv(c->up.x, c->up.y, c->up.z)));
    a.u = cross(a.r, f);
    a.b = dv(-f.x, -f.y, -f.z);
    return a;
}

/* The world point at view-space v. */
static dvec world_of(const axes *a, dvec v)
{
    return dv(a->eye.x + a->r.x * v.x + a->u.x * v.y + a->b.x * v.z,
              a->eye.y + a->r.y * v.x + a->u.y * v.y + a->b.y * v.z,
              a->eye.z + a->r.z * v.x + a->u.z * v.y + a->b.z * v.z);
}

/* The model matrix putting model space's origin at view-space v, its axes
   along the camera's. */
static jb_mat4 model_at(const axes *a, dvec v)
{
    jb_mat4 m;
    dvec w = world_of(a, v);

    memset(&m, 0, sizeof m);
    m.m[0] = (float)a->r.x, m.m[1] = (float)a->r.y, m.m[2] = (float)a->r.z;
    m.m[4] = (float)a->u.x, m.m[5] = (float)a->u.y, m.m[6] = (float)a->u.z;
    m.m[8] = (float)a->b.x, m.m[9] = (float)a->b.y, m.m[10] = (float)a->b.z;
    m.m[12] = (float)w.x, m.m[13] = (float)w.y, m.m[14] = (float)w.z;
    m.m[15] = 1;
    return m;
}

static jb_context *make(int scale)
{
    jb_config c;

    memset(&c, 0, sizeof c);
    c.scale = scale;
    c.widescreen = 1;
    return must_create(&c);
}

static void draw_mesh(jb_context *jb, const jb_gte_vec *pos, int nv, const jb_mesh_face *faces,
                      int nf, const jb_mat4 *model, const char *what)
{
    jb_material m;
    jb_mesh mesh;

    memset(&m, 0, sizeof m);
    m.color = JB_RGB(255, 255, 255);
    m.unlit = 1;
    m.double_sided = 1;
    memset(&mesh, 0, sizeof mesh);
    mesh.vertex_count = nv;
    mesh.positions = pos;
    mesh.face_count = nf;
    mesh.faces = faces;
    mesh.material_count = 1;
    mesh.materials = &m;
    if (!check(what, jb_draw_mesh(jb, &mesh, model), JB_OK)) {
        const char *why = "";

        jb_check(jb, &why);
        printf("  (%s)\n", why);
    }
}

static int expect_ok(const char *what, jb_result r)
{
    return check(what, r, JB_OK);
}

static int near_d(const char *what, double got, double want, double tol)
{
    ++api_t.checks;
    if (fabs(got - want) <= tol)
        return 1;
    if (++api_t.failures <= 40)
        printf("FAIL %s: got %.9g, want %.9g (within %g)\n", what, got, want, tol);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* The fields */

static void fields(void)
{
    jb_context *jb = make(1);
    jb_projection p;
    jb_camera c;
    double n, f;
    int w = 0, h = 0;

    /* Before the first frame: the first frame's, at 16:9 (the context
       starts with widescreen, jb_config). */
    check("before: ok", jb_frame_projection(jb, &p), JB_OK);
    check("before: width", p.width, 427);
    check("before: height", p.height, 240);
    check("before: scale", p.scale, 1);
    check("before: frame_width", p.frame_width, 427);
    check("before: frame_height", p.frame_height, 240);
    check("before: subpixel", p.subpixel, 0);
    check("before: geometry", p.geometry, JB_GEOMETRY_GTE);
    /* the default camera: 60 degrees, 32 to 4096, from the origin */
    near_d("before: fov_y", p.camera.fov_y, 60, 0);
    near_d("before: z_near", p.camera.z_near, 32, 0);
    near_d("before: z_far", p.camera.z_far, 4096, 0);
    near_d("before: up", p.camera.up.y, 1, 0);
    near_d("before: target", p.camera.target.z, -1, 0);
    /* 120 / tan(30 degrees) = 207.85, the GTE's 208 */
    near_d("before: h", p.h, 208, 0);
    near_d("before: centre x", p.center_x, 213.5, 0);
    near_d("before: centre y", p.center_y, 120, 0);
    near_d("before: pixel_offset", p.pixel_offset, 0.5, 0);
    near_d("before: gte_scale", p.gte_scale, 4, 0);
    /* 105 GTE units is 26.25, nearer than z_near */
    near_d("before: clip_near", p.clip_near, 32, 0);
    near_d("before: clip_far", p.clip_far, 4096, 0);
    near_d("before: view", p.view.m[0], 1, 0);
    near_d("before: view z", p.view.m[10], 1, 0);
    /* The elements as the header lists them. */
    n = p.clip_near, f = p.clip_far;
    near_d("proj m[0]", p.proj.m[0], (float)(2 * 208.0 / 427), 0);
    near_d("proj m[5]", p.proj.m[5], (float)(2 * 208.0 / 240), 0);
    near_d("proj m[8]", p.proj.m[8], (float)(-1.0 / 427), 0);
    near_d("proj m[9]", p.proj.m[9], (float)(1.0 / 240), 0);
    near_d("proj m[10]", p.proj.m[10], (float)(-(f + n) / (f - n)), 0);
    near_d("proj m[11]", p.proj.m[11], -1, 0);
    near_d("proj m[14]", p.proj.m[14], (float)(-2 * f * n / (f - n)), 0);
    near_d("proj m[15]", p.proj.m[15], 0, 0);
    near_d("proj_zo m[10]", p.proj_zo.m[10], (float)(-f / (f - n)), 0);
    near_d("proj_zo m[14]", p.proj_zo.m[14], (float)(-f * n / (f - n)), 0);
    near_d("proj_zo m[0]", p.proj_zo.m[0], p.proj.m[0], 0);
    near_d("proj_zo m[9]", p.proj_zo.m[9], p.proj.m[9], 0);

    /* The float path: h unrounded. */
    expect_ok("float", jb_set_geometry(jb, JB_GEOMETRY_FLOAT));
    check("float: ok", jb_frame_projection(jb, &p), JB_OK);
    check("float: geometry", p.geometry, JB_GEOMETRY_FLOAT);
    near_d("float: h", p.h, 207.846, 0.001);
    check("float: h not whole", p.h != floor(p.h), 1);
    near_d("float: clip_near", p.clip_near, 32, 0);
    expect_ok("gte", jb_set_geometry(jb, JB_GEOMETRY_GTE));

    /* H 256: the GTE path's near plane at 129 GTE units, 32.25 world
       units; the float path's at z_near. */
    c = camera_a();
    expect_ok("camera a", jb_set_camera(jb, &c));
    check("a: ok", jb_frame_projection(jb, &p), JB_OK);
    near_d("a: h", p.h, 256, 0);
    near_d("a: clip_near", p.clip_near, 32.25, 0);
    near_d("a: camera projection", p.camera.projection, 256, 0);
    expect_ok("float", jb_set_geometry(jb, JB_GEOMETRY_FLOAT));
    jb_frame_projection(jb, &p);
    near_d("a float: clip_near", p.clip_near, 32, 0);
    near_d("a float: h", p.h, 256, 0);
    expect_ok("gte", jb_set_geometry(jb, JB_GEOMETRY_GTE));
    /* H 255.5, a tie: 256 on the GTE path, 255.5 on the float one. */
    c = camera_c();
    expect_ok("camera c", jb_set_camera(jb, &c));
    jb_frame_projection(jb, &p);
    near_d("c: GTE h, the tie away from zero", p.h, 256, 0);
    expect_ok("float", jb_set_geometry(jb, JB_GEOMETRY_FLOAT));
    jb_frame_projection(jb, &p);
    near_d("c: float h", p.h, 255.5, 0);
    expect_ok("gte", jb_set_geometry(jb, JB_GEOMETRY_GTE));
    /* z_far 3000: GTE units x 8 */
    c = camera_b();
    expect_ok("camera b", jb_set_camera(jb, &c));
    jb_frame_projection(jb, &p);
    near_d("b: gte_scale", p.gte_scale, 8, 0);
    near_d("b: clip_far", p.clip_far, 3000, 0);
    near_d("b: h whole", p.h, floor(p.h), 0);
    /* (floor(h / 2) + 1) / 8 */
    near_d("b: clip_near", p.clip_near, floor(p.h / 2 + 1) / 8 > 20 ? floor(p.h / 2 + 1) / 8 : 20,
           0);
    jb_set_camera(jb, NULL);

    /* In a frame the frame's width; a widescreen switch shows after it. */
    expect_ok("narrow", jb_set_widescreen(jb, 0));
    jb_frame_projection(jb, &p);
    check("narrow: width", p.width, 320);
    near_d("narrow: centre", p.center_x, 160, 0);
    expect_ok("begin", jb_begin_frame(jb, 0));
    expect_ok("wide in a frame", jb_set_widescreen(jb, 1));
    jb_frame_projection(jb, &p);
    jb_frame_size(jb, &w, &h);
    check("in frame: width", p.width, 320);
    check("in frame: jb_frame_size", w, 320);
    /* the camera at once, also in a frame */
    c = camera_a();
    expect_ok("camera in frame", jb_set_camera(jb, &c));
    jb_frame_projection(jb, &p);
    near_d("in frame: camera", p.h, 256, 0);
    /* the scale and precise vertices at once */
    expect_ok("2x", jb_set_scale(jb, 2));
    expect_ok("precise", jb_set_precise_vertices(jb, 1));
    jb_frame_projection(jb, &p);
    check("2x: scale", p.scale, 2);
    check("2x: frame_width", p.frame_width, 640);
    check("2x: frame_height", p.frame_height, 480);
    check("2x: subpixel", p.subpixel, 1);
    near_d("2x: m[8]", p.proj.m[8], (float)(-1.0 / 640), 0);
    near_d("2x: m[9]", p.proj.m[9], (float)(1.0 / 480), 0);
    expect_ok("end", jb_end_frame(jb));
    jb_frame_projection(jb, &p);
    check("after: width", p.width, 427);
    check("after: frame_width", p.frame_width, 854);
    expect_ok("1x", jb_set_scale(jb, 1));
    jb_frame_projection(jb, &p);
    check("1x precise: subpixel", p.subpixel, 0);

    /* Fog too sharp for the GTE's depth cue refuses draws, not this. */
    expect_ok("fog", jb_set_fog(jb, JB_RGB(1, 2, 3), 1000, 1000.5f));
    check("sharp fog: ok", jb_frame_projection(jb, &p), JB_OK);
    expect_ok("begin", jb_begin_frame(jb, 0));
    {
        jb_line3d ln;

        memset(&ln, 0, sizeof ln);
        ln.a.z = -100, ln.b.z = -200, ln.b.x = 10;
        check("sharp fog: a draw refused", jb_draw_line3d(jb, &ln), JB_ERROR_INVALID_ARGUMENT);
    }
    jb_end_frame(jb);
    jb_set_fog(jb, 0, 0, 0);
    check("no error left", jb_check(jb, NULL), JB_OK);
    jb_destroy(jb);
}

static int all_zero(const jb_projection *p)
{
    static const jb_projection z;

    return memcmp(p, &z, sizeof z) == 0;
}

static void errors(void)
{
    jb_context *jb = make(1);
    jb_projection p;
    jb_camera c;

    memset(&p, 0x55, sizeof p);
    check("NULL jb", jb_frame_projection(NULL, &p), JB_ERROR_INVALID_ARGUMENT);
    check("NULL jb: zeroed", all_zero(&p), 1);
    check("NULL out", jb_frame_projection(jb, NULL), JB_ERROR_INVALID_ARGUMENT);

    /* h past the GTE's 65535: the GTE path refuses, the float path not. */
    memset(&c, 0, sizeof c);
    c.projection = 70000;
    expect_ok("h 70000", jb_set_camera(jb, &c));
    memset(&p, 0x55, sizeof p);
    check("h 70000: GTE", jb_frame_projection(jb, &p), JB_ERROR_INVALID_ARGUMENT);
    check("h 70000: zeroed", all_zero(&p), 1);
    expect_ok("float", jb_set_geometry(jb, JB_GEOMETRY_FLOAT));
    check("h 70000: float", jb_frame_projection(jb, &p), JB_OK);
    near_d("h 70000: float h", p.h, 70000, 0);
    near_d("h 70000: float clip_near", p.clip_near, 32, 0);
    /* h 65535: the GTE's near plane at 32768 GTE units, past its far one
       at 16384 */
    c.projection = 65535;
    expect_ok("h 65535", jb_set_camera(jb, &c));
    check("h 65535: float", jb_frame_projection(jb, &p), JB_OK);
    expect_ok("gte", jb_set_geometry(jb, JB_GEOMETRY_GTE));
    check("h 65535: GTE", jb_frame_projection(jb, &p), JB_ERROR_INVALID_ARGUMENT);
    /* not latched, the detail unchanged; the draw says why */
    check("not latched", jb_check(jb, NULL), JB_OK);
    check_str("no detail", jb_error_string(jb), "");
    expect_ok("begin", jb_begin_frame(jb, 0));
    {
        jb_line3d ln;

        memset(&ln, 0, sizeof ln);
        ln.a.z = -100, ln.b.z = -200;
        check("the draw refuses", jb_draw_line3d(jb, &ln), JB_ERROR_INVALID_ARGUMENT);
    }
    check("the draw latches", jb_end_frame(jb), JB_ERROR_INVALID_ARGUMENT);
    jb_destroy(jb);
}

/* ------------------------------------------------------------------------ */
/* Markers */

/* A right triangle with its right angle at view-space v, its legs k
   along x and k down y: on the screen, a corner with a horizontal top edge
   and a vertical left one. With half (sc the GTE scale), the triangle is
   half a GTE unit nearer than v, its mesh scaled by 1 / (2 sc) and lifted
   one unit: on the GTE path its depth sums then end in a half, so SZ
   (rounded down) is not the depth. Returns the view-space corner. */
static dvec draw_marker(jb_context *jb, const axes *a, dvec v, int k, int half, double sc)
{
    jb_gte_vec pos[3];
    static const jb_mesh_face face = {{0, 1, 2, 0}, 3, 0};
    jb_mat4 model = model_at(a, v), s = jb_mat4_scale(1, 1, 1);
    int m = half ? (int)(2 * sc) : 1;

    if (half) {
        s = jb_mat4_scale((float)(0.5 / sc), (float)(0.5 / sc), (float)(0.5 / sc));
        model = jb_mat4_mul(&model, &s);
    }
    memset(pos, 0, sizeof pos);
    pos[0].z = pos[1].z = pos[2].z = (int16_t)(half ? 1 : 0);
    pos[1].x = (int16_t)(k * m);
    pos[2].y = (int16_t)(-k * m);
    draw_mesh(jb, pos, 3, &face, 1, &model, "marker");
    return dv(v.x, v.y, v.z + (half ? 0.5 / sc : 0));
}

/* The GTE's own whole-pixel position of view-space v (GTE units: v x
   scale, y and z turned to the GTE's axes) with p's h and centre in its
   registers, as console code would project it. */
static void gte_whole(jb_context *g, const jb_projection *p, dvec v, int *x, int *y, int *sz)
{
    jb_gte_matrix one;
    jb_gte_vec in;
    uint32_t sxy = 0;
    uint16_t z = 0;

    memset(&one, 0, sizeof one);
    one.m[0][0] = one.m[1][1] = one.m[2][2] = JB_GTE_ONE;
    jb_gte_set_matrix(g, JB_GTE_ROTATION, &one);
    jb_gte_set_vector(g, JB_GTE_TRANSLATION, 0, 0, 0);
    jb_gte_write(g, JB_GTE_H, (uint32_t)p->h);
    jb_gte_write(g, JB_GTE_OFX, (uint32_t)(int32_t)(p->center_x * 65536));
    jb_gte_write(g, JB_GTE_OFY, (uint32_t)(int32_t)(p->center_y * 65536));
    /* the GTE's IR and SZ: its sums rounded down */
    in.x = (int16_t)floor(v.x * p->gte_scale + 1e-9);
    in.y = (int16_t)floor(-v.y * p->gte_scale + 1e-9);
    in.z = (int16_t)floor(-v.z * p->gte_scale + 1e-9);
    jb_gte_project(g, &in, 1, &sxy, &z, NULL);
    *x = JB_GTE_SX(sxy);
    *y = JB_GTE_SY(sxy);
    *sz = z;
}

/* The first column and row of marker colour in the box, frame pixels; 0
   if none. */
static int first_covered(const uint8_t *px, int fw, int fh, int left, int top, int right,
                         int bottom, int *cx, int *cy)
{
    int x, y, found = 0;

    *cx = right, *cy = bottom;
    left = left < 0 ? 0 : left, top = top < 0 ? 0 : top;
    right = right >= fw ? fw - 1 : right, bottom = bottom >= fh ? fh - 1 : bottom;
    for (y = top; y <= bottom; ++y)
        for (x = left; x <= right; ++x)
            if (px[((size_t)y * (size_t)fw + (size_t)x) * 4] > 128) {
                found = 1;
                *cx = x < *cx ? x : *cx;
                *cy = y < *cy ? y : *cy;
            }
    return found;
}

/* No whole-pixel position given (column_ok). */
enum { NO_WHOLE = -1048576 };

/* Whether the first column (or row) c is what s (the host's sample
   coordinate, frame pixels) predicts: with subpixel, ceil(s) give or take
   the 1/256 rounding; otherwise scale x the whole 1x position, which
   whole (the GTE's, or -1 for the floor of the float path) says, the
   float path's within its 1/256 rounding of the floor. */
static int column_ok(const jb_projection *p, int c, double s, int whole)
{
    double t = p->scale / 512.0 + 1e-4, e = 1.0 / 512 + 1e-4, x = s / p->scale;

    if (p->subpixel)
        return c >= (int)ceil(s - t) && c <= (int)ceil(s + t);
    if (whole != NO_WHOLE)
        return c == whole * p->scale;
    return c >= (int)floor(x - e) * p->scale && c <= (int)floor(x + e) * p->scale;
}

static double worst_d;
static int marker_count;

static void markers(int scale, int cam, int geometry, int wide, int precise)
{
    static const double depths[] = {150.25, 700.5, 1333.25, 2210.75};
    jb_context *jb = make(scale), *g = make(1);
    jb_camera c = camera_n(cam);
    axes a = axes_of(&c);
    jb_projection p;
    const uint8_t *px;
    const float *z;
    char what[160];
    int fw = 0, fh = 0, zw = 0, zh = 0, i, j, n = 0;
    dvec pts[9];
    int ks[9];

    snprintf(what, sizeof what, "markers %dx cam %c %s%s%s", scale, 'a' + cam,
             geometry ? "float" : "GTE", wide ? " 16:9" : "", precise ? " precise" : "");
    jb_set_geometry(jb, geometry);
    jb_set_widescreen(jb, wide);
    jb_set_precise_vertices(jb, precise);
    jb_set_depth_export(jb, 1);
    expect_ok("camera", jb_set_camera(jb, &c));
    expect_ok("begin", jb_begin_frame(jb, 0));
    if (!expect_ok(what, jb_frame_projection(jb, &p)))
        goto done;
    check("subpixel", p.subpixel, precise && scale > 1);
    /* A 3 x 3 grid of points over the frame, at fractional positions and
       depths from 150 to 2210, each a whole GTE unit (1/8 or 1/4 of a
       world unit) in view space; every other one half a unit nearer
       (draw_marker). */
    for (j = 0; j < 3; ++j)
        for (i = 0; i < 3; ++i) {
            double d = depths[(i + j) % 4], sx = p.width * (0.15 + 0.33 * i) + 0.37 * i + 0.21;
            double sy = p.height * (0.15 + 0.33 * j) + 0.29 * j + 0.43, q = p.gte_scale;
            dvec v = dv(floor((sx - p.center_x) * d / p.h * q + 0.5) / q,
                        floor((p.center_y - sy) * d / p.h * q + 0.5) / q, -d);

            /* legs of about 7 1x pixels */
            ks[n] = (int)ceil(7 * d / p.h);
            pts[n] = draw_marker(jb, &a, v, ks[n], n & 1, q);
            ++n;
        }
    expect_ok("end", jb_end_frame(jb));
    px = jb_frame(jb, &fw, &fh);
    z = jb_frame_depth(jb, &zw, &zh);
    check("frame size", fw, p.frame_width);
    check("frame height", fh, p.frame_height);
    if (!check("markers: frame and depths read back, the same size",
               px != NULL && z != NULL && zw == fw && zh == fh, 1))
        goto done;
    for (i = 0; i < n; ++i) {
        hostpt hp = host_project(&p, world_of(&a, pts[i]));
        int x0, y0, gx = NO_WHOLE, gy = NO_WHOLE, sz = 0, x, y, bad = 0, badw = 0, seen = 0;
        double maxd = 0, tol, want, q = p.gte_scale;

        if (!check("marker: the host's projection finite",
                   isfinite(hp.sx) && isfinite(hp.sy) && isfinite(hp.d) && hp.d > 0, 1))
            continue;

        if (!first_covered(px, fw, fh, (int)floor(hp.sx) - 3 * scale, (int)floor(hp.sy) - 3 * scale,
                           (int)ceil(hp.sx) + 6 * scale, (int)ceil(hp.sy) + 6 * scale, &x0, &y0)) {
            check("a marker drawn", 0, 1);
            printf("  (%s: point %d at %.3f, %.3f)\n", what, i, hp.sx, hp.sy);
            continue;
        }
        if (geometry == JB_GEOMETRY_GTE && !p.subpixel) {
            gte_whole(g, &p, pts[i], &gx, &gy, &sz);
            /* The header's bound: the floor, give or take |px - cx| / SZ
               (away from the centre) and h / SZ (left and up). */
            check("GTE: SZ is the depth rounded down", sz, (int)floor(-pts[i].z * q + 1e-9));
            ++api_t.checks;
            if (!(gx <= floor(hp.px) + fabs(hp.px - p.center_x) / sz + 1e-9 &&
                  gx >= floor(hp.px) - fabs(hp.px - p.center_x) / sz - p.h / sz - 1e-9 - 1 &&
                  gy <= floor(hp.py) + fabs(hp.py - p.center_y) / sz + 1e-9 &&
                  gy >= floor(hp.py) - fabs(hp.py - p.center_y) / sz - p.h / sz - 1e-9 - 1) &&
                ++api_t.failures <= 40)
                printf("FAIL %s: GTE (%d, %d) not within the bound of (%.4f, %.4f), SZ %d\n",
                       what, gx, gy, hp.px, hp.py, sz);
        }
        ++api_t.checks;
        if ((!column_ok(&p, x0, hp.sx, gx) || !column_ok(&p, y0, hp.sy, gy)) &&
            ++api_t.failures <= 40)
            printf("FAIL %s: point %d at host sample (%.4f, %.4f), 1x (%.4f, %.4f): first "
                   "pixel (%d, %d)%s\n",
                   what, i, hp.sx, hp.sy, hp.px, hp.py, x0, y0,
                   gx != NO_WHOLE ? " (the GTE's whole position below)" : "");
        ++marker_count;
        /* Every pixel of the marker: on the GTE path exactly SZ (the
           view depth rounded down to a whole GTE unit), on the float path
           the view depth to 1/256 of one; clip w, from float matrices,
           within float's rounding of the view depth. */
        want = geometry == JB_GEOMETRY_GTE ? floor(-pts[i].z * q + 1e-9) / q : -pts[i].z;
        tol = geometry == JB_GEOMETRY_GTE ? 0 : 1 / (256 * q) + 1e-6 * hp.d;
        near_d("clip w is the view depth", hp.d, -pts[i].z, 4e-7 * hp.d);
        for (y = y0; y < y0 + 4 * scale; ++y)
            for (x = x0; x < x0 + 4 * scale - (y - y0); ++x) {
                double dd;

                if (x >= fw || y >= fh || px[((size_t)y * (size_t)fw + (size_t)x) * 4] <= 128)
                    continue;
                dd = z[(size_t)y * (size_t)fw + (size_t)x];
                ++seen;
                /* a sample must be a finite depth in front, and every
                   comparison below fails on NaN */
                if (!(isfinite(dd) && dd > 0)) {
                    ++bad;
                    continue;
                }
                maxd = fabs(dd - hp.d) > maxd ? fabs(dd - hp.d) : maxd;
                bad += !(fabs(dd - want) <= tol);
                /* The window depth a host writes for that exported sample
                   (the header's branches, the matrix's float m[10] and
                   m[14]) is its own geometry's at that depth, and the
                   point's own to within the depth the sample differs by. */
                {
                    int zo;

                    for (zo = 0; zo < 2; ++zo) {
                        double hw = host_window_depth(&p, (float)dd, zo);
                        double pw = zo ? hp.zzo : hp.zgl;
                        double slope = (zo ? 1.0 : 0.5) * fabs(zo ? p.proj_zo.m[14] : p.proj.m[14]) /
                                       (dd * dd);

                        badw += !(fabs(hw - matrix_window_depth(&p, dd, zo)) <= 1e-7);
                        badw += !(fabs(hw - pw) <= slope * (fabs(dd - hp.d) + 1e-3) + 1e-7);
                    }
                }
            }
        worst_d = maxd > worst_d ? maxd : worst_d;
        check("marker: depth samples read", seen > 0, 1);
        if (!check("marker depth", bad, 0))
            printf("  (%s: point %d, want %.6f, clip w %.6f, off by up to %.6f)\n", what, i, want,
                   hp.d, maxd);
        check("marker: the host's window depth of each sample", badw, 0);
        /* proj, proj_zo and the header's ideal formula agree at clip w. */
        near_d("window depth, proj", hp.zgl, window_depth(&p, hp.d), 2e-6);
        near_d("window depth, proj_zo", hp.zzo, window_depth(&p, hp.d), 2e-6);
    }
done:
    jb_destroy(g);
    jb_destroy(jb);
}

/* ------------------------------------------------------------------------ */
/* The floor */

#define FLOOR_Y -150

static void floor_test(int scale, int cam, int geometry, int wide, int precise)
{
    /* World coordinates, model NULL: x -2000..2000, z 200..-2800. */
    static const jb_gte_vec pos[4] = {
        {-2000, FLOOR_Y, 200}, {2000, FLOOR_Y, 200}, {2000, FLOOR_Y, -2800}, {-2000, FLOOR_Y, -2800}};
    static const jb_mesh_face face = {{0, 1, 2, 3}, 4, 0};
    jb_context *jb = make(scale);
    jb_camera c = camera_n(cam);
    jb_projection p;
    const float *z;
    double pv[4][4], inv[4][4];
    char what[160];
    int fw = 0, fh = 0, x, y, k, bad = 0, seen = 0;
    double worst = 0;

    snprintf(what, sizeof what, "floor %dx cam %c %s%s%s", scale, 'a' + cam,
             geometry ? "float" : "GTE", wide ? " 16:9" : "", precise ? " precise" : "");
    jb_set_geometry(jb, geometry);
    jb_set_widescreen(jb, wide);
    jb_set_precise_vertices(jb, precise);
    jb_set_depth_export(jb, 1);
    expect_ok("camera", jb_set_camera(jb, &c));
    expect_ok("begin", jb_begin_frame(jb, 0));
    if (!expect_ok(what, jb_frame_projection(jb, &p)))
        goto done;
    draw_mesh(jb, pos, 4, &face, 1, NULL, "floor");
    expect_ok("end", jb_end_frame(jb));
    jb_frame(jb, NULL, NULL);
    z = jb_frame_depth(jb, &fw, &fh);
    prod(&p.proj, &p.view, pv);
    if (z == NULL || fw != p.frame_width || !invert(pv, inv)) {
        check("floor: depths", 0, 1);
        goto done;
    }
    for (y = 0; y < fh; y += 1 + (y & 1)) /* most rows, to keep it quick */
        for (x = 0; x < fw; ++x) {
            /* The floor's depth at host window position (wx, wy), y down,
               from the ray through it; < 0 where the ray misses the
               floor's middle (a margin from its edges). */
            double lo = INFINITY, hi = 0, got = z[(size_t)y * (size_t)fw + (size_t)x], tol;
            double reach = p.subpixel ? 1.0 / 256 + 1e-3 : 1 + 1.0 / 256;
            int ok = 1;

            for (k = 0; k < 4 && ok; ++k) {
                /* the corners of the samples a vertex rounding could move
                   the floor here from: 0 to reach 1x pixels right and
                   down with whole pixels, either way with sub-pixel ones */
                double ox = (k & 1 ? reach : p.subpixel ? -reach : 0) * p.scale;
                double oy = (k & 2 ? reach : p.subpixel ? -reach : 0) * p.scale;
                double wx = x + p.pixel_offset + ox, wy = y + p.pixel_offset + oy;
                double ndc[2], a4[4], b4[4], wa[3], wb[3], t, pt[3], d;
                int r, cc;

                ndc[0] = 2 * wx / p.frame_width - 1;
                ndc[1] = 1 - 2 * wy / p.frame_height;
                for (r = 0; r < 4; ++r) {
                    double na[4] = {ndc[0], ndc[1], -1, 1}, nb[4] = {ndc[0], ndc[1], 1, 1};

                    a4[r] = b4[r] = 0;
                    for (cc = 0; cc < 4; ++cc)
                        a4[r] += inv[r][cc] * na[cc], b4[r] += inv[r][cc] * nb[cc];
                }
                for (r = 0; r < 3; ++r)
                    wa[r] = a4[r] / a4[3], wb[r] = b4[r] / b4[3];
                if (wa[1] == wb[1]) {
                    ok = 0;
                    break;
                }
                t = (FLOOR_Y - wa[1]) / (wb[1] - wa[1]);
                for (r = 0; r < 3; ++r)
                    pt[r] = wa[r] + t * (wb[r] - wa[r]);
                if (t < 0 || pt[0] < -1900 || pt[0] > 1900 || pt[2] > 100 || pt[2] < -2700) {
                    ok = 0;
                    break;
                }
                {
                    dvec wp = dv(pt[0], pt[1], pt[2]);
                    hostpt hp = host_project(&p, wp);

                    d = hp.d;
                }
                if (d < p.clip_near + 1 || d > p.clip_far - 1) {
                    ok = 0;
                    break;
                }
                lo = d < lo ? d : lo, hi = d > hi ? d : hi;
            }
            if (!ok)
                continue;
            ++seen;
            /* a whole SZ at each vertex on the GTE path, depth linear
               between exact ones every 8 (4 at 1x) pixels along a row,
               the GTE's 4.12 rotation */
            tol = (geometry == JB_GEOMETRY_GTE ? 1.5 / p.gte_scale : 0.05) + 0.002 * hi;
            if (!(got >= lo - tol && got <= hi + tol)) {
                double m = got < lo ? lo - got : got - hi;

                worst = m > worst ? m : worst;
                if (++bad <= 3)
                    printf("  (%s: pixel (%d, %d) depth %.4f, the floor there %.4f..%.4f)\n",
                           what, x, y, got, lo, hi);
            }
        }
    check("floor: pixels checked", seen > p.frame_width * p.frame_height / 8, 1);
    if (!check("floor: depths within the projection's", bad, 0))
        printf("  (%s: %d of %d pixels, up to %.4f past)\n", what, bad, seen, worst);
done:
    jb_destroy(jb);
}

/* ------------------------------------------------------------------------ */
/* The near and far planes */

static uint32_t bits_of(float f)
{
    uint32_t b;

    memcpy(&b, &f, sizeof b);
    return b;
}

/* A wall across the view at view depth d, and an overlay rectangle in the
   frame's top-left corner: *centre the wall's centre pixel's exported
   depth (+INFINITY where it was not drawn), *overlay the rectangle's. */
static void wall(int geometry, double d, jb_projection *p, float *centre, float *overlay)
{
    static const jb_gte_vec pos[4] = {{-200, -200, 0}, {200, -200, 0}, {200, 200, 0}, {-200, 200, 0}};
    static const jb_mesh_face face = {{0, 1, 2, 3}, 4, 0};
    jb_context *jb = make(1);
    jb_camera c;
    axes a;
    jb_mat4 model;
    jb_rect r;
    const float *z;
    int w = 0, h = 0;

    memset(&c, 0, sizeof c);
    c.target.z = -1;
    c.up.y = 1;
    c.projection = 256;
    c.z_near = 10;
    a = axes_of(&c);
    model = model_at(&a, dv(0, 0, -d));
    jb_set_geometry(jb, geometry);
    jb_set_widescreen(jb, 0);
    jb_set_depth_export(jb, 1);
    expect_ok("camera", jb_set_camera(jb, &c));
    expect_ok("begin", jb_begin_frame(jb, 0));
    expect_ok("projection", jb_frame_projection(jb, p));
    draw_mesh(jb, pos, 4, &face, 1, &model, "wall");
    memset(&r, 0, sizeof r);
    r.w = r.h = 4;
    r.color = JB_RGB(255, 0, 0);
    expect_ok("overlay rect", jb_draw_rect(jb, &r));
    expect_ok("end", jb_end_frame(jb));
    jb_frame(jb, NULL, NULL);
    z = jb_frame_depth(jb, &w, &h);
    *centre = *overlay = -1.0f;
    if (check("wall: depths read back", z != NULL && w == 320 && h == 240, 1)) {
        *centre = z[(size_t)(h / 2) * (size_t)w + (size_t)(w / 2)];
        *overlay = z[(size_t)1 * (size_t)w + 1];
    }
    jb_destroy(jb);
}

static void planes(void)
{
    /* whole GTE units (1/4 of a world unit here), which the GTE path's
       translation keeps: either side of the GTE path's near plane
       (32.25), the float path's (10) and the far one (4096) */
    static const double ds[] = {9.75, 10.25, 20, 31.75, 32, 32.25, 32.5, 33, 4095.75, 4096.25};
    jb_projection p;
    int g, i, zo;

    for (g = 0; g < 2; ++g)
        for (i = 0; i < (int)(sizeof ds / sizeof ds[0]); ++i) {
            float got, over;
            int drawn;
            char what[96];

            wall(g, ds[i], &p, &got, &over);
            drawn = ds[i] >= p.clip_near && ds[i] <= p.clip_far;
            snprintf(what, sizeof what, "planes: %s wall at %g, clip_near %g, clip_far %g",
                     g ? "float" : "GTE", ds[i], p.clip_near, p.clip_far);
            if (i == 0) {
                near_d(g ? "near: float clip_near" : "near: GTE clip_near", p.clip_near,
                       g ? 10 : 32.25, 0);
                near_d("far: clip_far", p.clip_far, 4096, 0);
            }
            /* the overlay's 0.0f exactly, written 0 by the host */
            check("overlay: 0.0f", (long long)bits_of(over), 0);
            for (zo = 0; zo < 2; ++zo)
                near_d("overlay: window depth 0", host_window_depth(&p, over, zo), 0, 0);
            if (drawn) {
                double wd;

                near_d(what, got, ds[i], 1e-3);
                for (zo = 0; zo < 2; ++zo) {
                    wd = host_window_depth(&p, got, zo);
                    check("drawn: window depth inside 0..1", wd > 0 && wd < 1, 1);
                    near_d("drawn: window depth the matrix's", wd,
                           matrix_window_depth(&p, got, zo), 1e-7);
                }
            } else {
                /* nothing there: +INFINITY exactly, written 1 */
                check(what, (long long)bits_of(got), 0x7f800000);
                for (zo = 0; zo < 2; ++zo)
                    near_d("empty: window depth 1", host_window_depth(&p, got, zo), 1, 0);
            }
        }
    /* The planes are the matrices' -1 and 1 (0 and 1). */
    {
        float got, over;
        jb_mat4 v = jb_mat4_identity();
        jb_projection q;
        axes a;
        jb_camera c;
        hostpt hn, hf;

        wall(JB_GEOMETRY_GTE, 40, &p, &got, &over);
        q = p;
        memset(&c, 0, sizeof c);
        c.target.z = -1;
        c.up.y = 1;
        a = axes_of(&c);
        q.view = v;
        hn = host_project(&q, world_of(&a, dv(0, 0, -q.clip_near)));
        hf = host_project(&q, world_of(&a, dv(0, 0, -q.clip_far)));
        near_d("near plane: proj 0", hn.zgl, 0, 1e-6);
        near_d("near plane: proj_zo 0", hn.zzo, 0, 1e-6);
        near_d("far plane: proj 1", hf.zgl, 1, 1e-6);
        near_d("far plane: proj_zo 1", hf.zzo, 1, 1e-6);
    }
}

/* ------------------------------------------------------------------------ */
/* Cameras the draws take whose projection float cannot hold, and one the
   identity model could not express */

static void unusable_case(const char *what, const jb_camera *c, int geometry, jb_result want,
                          int draws)
{
    static const jb_gte_vec pos[3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    static const jb_mesh_face face = {{0, 1, 2, 0}, 3, 0};
    jb_context *jb = make(1);
    jb_projection p;
    jb_mat4 model = jb_mat4_translate(0, 0, -100);

    jb_set_geometry(jb, geometry);
    expect_ok(what, jb_set_camera(jb, c));
    memset(&p, 0x55, sizeof p);
    check(what, jb_frame_projection(jb, &p), want);
    if (want != JB_OK)
        check("unusable: zeroed", all_zero(&p), 1);
    check("unusable: not latched", jb_check(jb, NULL), JB_OK);
    if (draws) {
        /* the draws take the camera all the same */
        expect_ok("begin", jb_begin_frame(jb, 0));
        if (c->eye.x != 0)
            model = jb_mat4_translate(c->eye.x, 0, -0.5f);
        draw_mesh(jb, pos, 3, &face, 1, &model, "unusable: a draw");
        jb_end_frame(jb);
    }
    jb_destroy(jb);
}

static void unusable(void)
{
    jb_camera c;

    /* A field of view so narrow that 2 h / width overflows float (h from
       the double fallback): the float path draws; the GTE path refuses
       its h. */
    memset(&c, 0, sizeof c);
    c.fov_y = 1e-37f;
    unusable_case("fov 1e-37, float", &c, JB_GEOMETRY_FLOAT, JB_ERROR_UNSUPPORTED, 1);
    unusable_case("fov 1e-37, GTE", &c, JB_GEOMETRY_GTE, JB_ERROR_INVALID_ARGUMENT, 0);
    /* Planes a float step apart, far away: m[14] overflows. */
    memset(&c, 0, sizeof c);
    c.z_near = 1e32f;
    c.z_far = nextafterf(1e32f, INFINITY);
    unusable_case("planes a step apart, float", &c, JB_GEOMETRY_FLOAT, JB_ERROR_UNSUPPORTED, 0);
    unusable_case("planes a step apart, GTE", &c, JB_GEOMETRY_GTE, JB_ERROR_UNSUPPORTED, 0);
    /* A near plane that is 0 in the GTE units of the far one (float
       path); the GTE path's is H / 2 + 1 and holds. */
    memset(&c, 0, sizeof c);
    c.z_near = 0x1p-149f;
    c.z_far = 1e38f;
    unusable_case("near underflows, float", &c, JB_GEOMETRY_FLOAT, JB_ERROR_UNSUPPORTED, 0);
    unusable_case("near underflows, GTE", &c, JB_GEOMETRY_GTE, JB_OK, 0);
    /* An h so small that 2 h / width is 0 in float. */
    memset(&c, 0, sizeof c);
    c.projection = 0x1p-149f;
    unusable_case("h 2^-149, float", &c, JB_GEOMETRY_FLOAT, JB_ERROR_UNSUPPORTED, 0);
    unusable_case("h 2^-149, GTE", &c, JB_GEOMETRY_GTE, JB_ERROR_INVALID_ARGUMENT, 0);
    /* Planes a float step apart near the eye, H 60: every depth term is
       finite and not 0, but they cancel, so that the near plane would map
       to window depth -0.83 (proj) and -0.33 (proj_zo); both paths draw. */
    memset(&c, 0, sizeof c);
    c.projection = 60;
    c.z_near = 1.5f;
    c.z_far = nextafterf(1.5f, INFINITY);
    unusable_case("planes cancel, float", &c, JB_GEOMETRY_FLOAT, JB_ERROR_UNSUPPORTED, 1);
    unusable_case("planes cancel, GTE", &c, JB_GEOMETRY_GTE, JB_ERROR_UNSUPPORTED, 1);
    /* Close planes that float still maps: 1000 to 1001. */
    memset(&c, 0, sizeof c);
    c.z_near = 1000;
    c.z_far = 1001;
    unusable_case("planes 1000 to 1001, float", &c, JB_GEOMETRY_FLOAT, JB_OK, 0);
    unusable_case("planes 1000 to 1001, GTE", &c, JB_GEOMETRY_GTE, JB_OK, 0);
    /* An h whose 2 h / width is subnormal in float, nonzero but with too
       few bits: a point at x 240 of a 320-wide frame would land at 260.5.
       An h of 1e-30, small but normal, holds. */
    memset(&c, 0, sizeof c);
    c.projection = 0x1p-142f;
    unusable_case("h 2^-142, float", &c, JB_GEOMETRY_FLOAT, JB_ERROR_UNSUPPORTED, 0);
    c.projection = 1e-30f;
    unusable_case("h 1e-30, float", &c, JB_GEOMETRY_FLOAT, JB_OK, 0);
    /* An eye so far out that view x gte_scale is not finite: no draw's
       model need be the identity, and one whose model brings the mesh to
       the eye draws; the projection does not depend on either. */
    memset(&c, 0, sizeof c);
    c.eye.x = c.target.x = 1e36f;
    c.target.z = -1;
    c.z_near = 0.125f;
    c.z_far = 1.0f;
    unusable_case("eye at 1e36, float", &c, JB_GEOMETRY_FLOAT, JB_OK, 1);
    unusable_case("eye at 1e36, GTE", &c, JB_GEOMETRY_GTE, JB_OK, 0);
}

/* The header's example of the GTE's divide: h 60, IR1 and SZ 101, OFX
   160, at 219, not the ideal 220. */
static void gte_divide(void)
{
    jb_context *g = make(1);
    jb_gte_matrix one;
    jb_gte_vec in = {101, 0, 101};
    uint32_t sxy = 0;

    memset(&one, 0, sizeof one);
    one.m[0][0] = one.m[1][1] = one.m[2][2] = JB_GTE_ONE;
    jb_gte_set_matrix(g, JB_GTE_ROTATION, &one);
    jb_gte_write(g, JB_GTE_H, 60);
    jb_gte_write(g, JB_GTE_OFX, 160u << 16);
    jb_gte_project(g, &in, 1, &sxy, NULL, NULL);
    check("the GTE's divide: h 60, IR1 = SZ = 101", JB_GTE_SX(sxy), 219);
    jb_destroy(g);
}

/* api_projection [--short]: --short (the Vulkan run, on lavapipe) checks
   1x and 3x. */
int main(int argc, char **argv)
{
    static const int scales[] = {1, 3, 2, 4};
    int ns = argc > 1 && strcmp(argv[1], "--short") == 0 ? 2 : 4;
    int si, cam, g, wide, precise;

    fields();
    errors();
    unusable();
    gte_divide();
    for (si = 0; si < ns; ++si)
        for (cam = 0; cam < 3; ++cam)
            for (g = 0; g < 2; ++g)
                for (wide = 0; wide < 2; ++wide)
                    for (precise = 0; precise < 2; ++precise) {
                        markers(scales[si], cam, g, wide, precise);
                        floor_test(scales[si], cam, g, wide, precise);
                    }
    planes();
    printf("markers: %d checked; their depths at most %.6f world units from clip w\n",
           marker_count, worst_d);
    return finish("api_projection");
}
