/*
 * raylib-settings: the composite's arithmetic (composite.h). C99, the
 * public API only.
 */
#include "composite.h"

#include <string.h>

#include "scene.h"

#define TURN 6.2831853f /* radians */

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

void rs_project(const jb_projection *p, jb_vec3 pt, double win[4])
{
    double world[4], eye[4], clip[4];

    world[0] = pt.x, world[1] = pt.y, world[2] = pt.z, world[3] = 1;
    mul(&p->view, world, eye);
    mul(&p->proj, eye, clip);
    /* w_clip = -z_view = d */
    win[0] = (clip[0] / clip[3] + 1) * 0.5 * p->frame_width;
    win[1] = (1 - clip[1] / clip[3]) * 0.5 * p->frame_height;
    win[2] = (clip[2] / clip[3] + 1) * 0.5;
    win[3] = clip[3];
}

double rs_window_depth(const jb_projection *p, float d)
{
    double z;

    if (!(d <= 1e30f)) /* +INFINITY: the far plane and beyond */
        return 1;
    if (d <= 0) /* 0.0f: in front of everything */
        return 0;
    /* z_ndc = (p10 z + p14) / -z, z = -d */
    z = 0.5 * (-(double)p->proj.m[10] + (double)p->proj.m[14] / (double)d) + 0.5;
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
