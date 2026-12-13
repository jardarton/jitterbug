/*
 * raylib-settings: the composite's arithmetic, without raylib (main.c
 * draws with it, selftest.c tests it without a window).
 *
 * raylib draws its own geometry into a render texture the size of
 * jb_frame, depth-tested against jitterbug's picture: the frame's colours
 * go in first with jb_frame_depth's depths as each pixel's depth, then
 * raylib's shapes with an ordinary depth test. For the two to meet, raylib
 * must project the world as jitterbug does, to the same pixels and the
 * same depths: it takes jitterbug's own projection, jb_frame_projection
 * (include/jitterbug.h), right after the frame is drawn, and draws with
 * its view and proj matrices (OpenGL's conventions, the half pixel
 * between jitterbug's samples and OpenGL's pixel centres in them; depth
 * from the active path's near plane, window depth 0, to z_far, 1).
 */
#ifndef RAYLIB_SETTINGS_COMPOSITE_H
#define RAYLIB_SETTINGS_COMPOSITE_H

#include <jitterbug.h>

/*
 * A world point through p's view and proj: its OpenGL window position in
 * the frame's pixels with y down (win[0], win[1]: pixel (X, Y) has its
 * centre at X + 1/2, Y + 1/2), its window depth (win[2], 0 at the near
 * plane, 1 at the far one) and its view depth d (win[3], world units,
 * positive in front).
 */
void rs_project(const jb_projection *p, jb_vec3 pt, double win[4]);

/*
 * The window depth a depth from jb_frame_depth is given (what the frame
 * shader writes as gl_FragDepth): through p's proj, held to 0..1;
 * +INFINITY (nothing with a depth) and anything past 1e30 is 1, 0.0f
 * (in front of everything: the HUD) and below is 0, as the header's
 * branches have it. The shader does the same in float. A shape fragment
 * exactly at the near plane would tie the HUD's 0 and, under raylib's
 * LEQUAL depth test, draw over it; none of the scene's comes near it.
 */
double rs_window_depth(const jb_projection *p, float d);

/* raylib's shapes: a bar through the cube, a ball sinking into the floor
   and a post standing through it. */
enum { RS_SHAPE_BAR, RS_SHAPE_BALL, RS_SHAPE_POST, RS_SHAPES };

typedef struct rs_shape {
    int kind;       /* RS_SHAPE_*: the mesh, at unit size (main.c) */
    jb_mat4 model;  /* the unit mesh to the world */
    uint32_t color; /* JB_RGB */
} rs_shape;

/*
 * The shapes in scene frame `frame`, following from the frame number
 * alone, as the scene does: the bar turns through the cube (fl_scene_cube),
 * so that it is partly inside it and partly in front of and behind it;
 * the ball bobs through the floor; the post stands through the floor,
 * swaying. The unit meshes: a cube 1 on a side, centred; a sphere of
 * radius 1; a cylinder of radius 1 from y 0 to y 1.
 */
void rs_shapes(unsigned frame, rs_shape out[RS_SHAPES]);

#endif
