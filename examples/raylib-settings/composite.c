/*
 * raylib-settings: the composite's arithmetic (composite.h). C99, the
 * public API only.
 */
#include "composite.h"

#include <math.h>
#include <string.h>

#include "scene.h"

#define TURN 6.2831853f /* radians */

int rs_view_make(rs_view *v, const jb_camera *cam, int geometry, int width, int height,
                 int scale)
{
    jb_camera k;
    double h, n, f, w1, h1;
    float *p;

    memset(v, 0, sizeof *v);
    if (cam != NULL)
        k = *cam;
    else
        memset(&k, 0, sizeof k);
    if (scale < 1 || width <= 0 || height <= 0 || width % scale != 0 || height % scale != 0)
        return 0;
    /* jb_set_camera's defaults (include/jitterbug.h). */
    if (k.eye.x == 0 && k.eye.y == 0 && k.eye.z == 0 && k.target.x == 0 && k.target.y == 0 &&
        k.target.z == 0)
        k.target.z = -1;
    if (k.up.x == 0 && k.up.y == 0 && k.up.z == 0)
        k.up.y = 1;
    if (k.fov_y == 0)
        k.fov_y = 60;
    if (k.z_near == 0)
        k.z_near = 32;
    if (k.z_far == 0)
        k.z_far = 4096;
    if (!(k.fov_y > 0 && k.fov_y < 180) || !(k.projection >= 0) || !(k.z_near > 0) ||
        !(k.z_far > k.z_near))
        return 0;
    w1 = (double)(width / scale);
    h1 = (double)(height / scale);

    /* H as src/geom/pipeline.c (jbi_geom_begin) makes it: the projection
       given, or from fov_y in float with the library's tangent; on the
       GTE path rounded to a whole number (halves away from zero), the
       value of the GTE's H register. */
    if (k.projection > 0) {
        h = (double)k.projection;
    } else {
        float fov = k.fov_y * 0.017453292f, t = jb_tanf(fov * 0.5f);
        float fh = (float)(height / scale) * 0.5f / t;

        h = (double)fh;
    }
    if (geometry == JB_GEOMETRY_GTE)
        h = floor(h + 0.5);
    if (!(h > 0 && h < 1e30))
        return 0;

    v->view = jb_mat4_look_at(k.eye, k.target, k.up);
    v->camera = k;
    v->h = h;
    v->width = width;
    v->height = height;
    v->scale = scale;

    /* Clip x = 2H/w x - z/W: x / w_clip with w_clip = d = -z is 2 px / w - 1
       + 1/W, the window position (x_ndc + 1) W / 2 = N px + 1/2. y alike,
       up: window y from the top is N py + 1/2. Depth OpenGL's, z_near to
       -1 and z_far to 1. */
    n = (double)k.z_near;
    f = (double)k.z_far;
    p = v->proj.m;
    memset(p, 0, sizeof v->proj.m);
    p[0] = (float)(2 * h / w1);
    p[5] = (float)(2 * h / h1);
    p[8] = (float)(-1.0 / width);
    p[9] = (float)(1.0 / height);
    p[10] = (float)(-(f + n) / (f - n));
    p[11] = -1;
    p[14] = (float)(-2 * f * n / (f - n));
    return 1;
}

/* m x (x, y, z, w), in double. */
static void mul(const jb_mat4 *m, const double in[4], double out[4])
{
    int r, c;

    for (r = 0; r < 4; ++r) {
        out[r] = 0;
        for (c = 0; c < 4; ++c)
            out[r] += (double)m->m[c * 4 + r] * in[c];
    }
}

void rs_view_project(const rs_view *v, jb_vec3 p, double win[4])
{
    double world[4], eye[4], clip[4];

    world[0] = p.x, world[1] = p.y, world[2] = p.z, world[3] = 1;
    mul(&v->view, world, eye);
    mul(&v->proj, eye, clip);
    /* w_clip = -z_view = d */
    win[0] = (clip[0] / clip[3] + 1) * 0.5 * v->width;
    win[1] = (1 - clip[1] / clip[3]) * 0.5 * v->height;
    win[2] = (clip[2] / clip[3] + 1) * 0.5;
    win[3] = clip[3];
}

double rs_view_window_depth(const rs_view *v, float d)
{
    double z;

    if (!(d <= 1e30f)) /* +INFINITY: the far plane and beyond */
        return 1;
    if (d <= 0) /* 0.0f: in front of everything */
        return 0;
    /* z_ndc = (p10 z + p14) / -z, z = -d */
    z = 0.5 * (-(double)v->proj.m[10] + (double)v->proj.m[14] / (double)d) + 0.5;
    return z < 0 ? 0 : z > 1 ? 1 : z;
}

void rs_shapes(unsigned frame, rs_shape out[RS_SHAPES])
{
    jb_mat4 cube = fl_scene_cube(frame);
    float t = frame / 1024.0f;
    jb_vec3 at, turn, size;

    memset(out, 0, sizeof(rs_shape) * RS_SHAPES);
    /* The bar: 600 long, through the cube's centre, turning about y the
       other way from the cube and rocking, so that its ends come in
       front of the cube and go behind it, and it passes through faces. */
    at.x = cube.m[12], at.y = cube.m[13], at.z = cube.m[14];
    turn.x = 0, turn.y = -t * 3 * TURN, turn.z = 0.35f * jb_sinf(t * 5 * TURN);
    size.x = 600, size.y = 32, size.z = 32;
    out[0].kind = RS_SHAPE_BAR;
    out[0].model = jb_mat4_trs(at, turn, size);
    out[0].color = JB_RGB(220, 64, 48);
    /* The ball: radius 90, to the left and behind, bobbing from mostly
       under the floor to mostly above it. */
    at.x = -340, at.y = FL_FLOOR_Y + 70 * jb_sinf(t * 4 * TURN), at.z = -1050;
    turn.x = turn.y = turn.z = 0;
    size.x = size.y = size.z = 90;
    out[1].kind = RS_SHAPE_BALL;
    out[1].model = jb_mat4_trs(at, turn, size);
    out[1].color = JB_RGB(64, 200, 96);
    /* The post: radius 36, 480 tall from 160 under the floor, to the
       right and behind, swaying. */
    at.x = 330, at.y = FL_FLOOR_Y - 160, at.z = -1250;
    turn.x = 0.12f * jb_sinf(t * 2 * TURN), turn.y = 0, turn.z = 0.2f * jb_cosf(t * 3 * TURN);
    size.x = size.z = 36, size.y = 480;
    out[2].kind = RS_SHAPE_POST;
    out[2].model = jb_mat4_trs(at, turn, size);
    out[2].color = JB_RGB(232, 184, 64);
}
