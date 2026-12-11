/*
 * raylib-settings: the composite's arithmetic, without raylib (main.c
 * draws with it, selftest.c tests it without a window).
 *
 * raylib draws its own geometry into a render texture the size of
 * jb_frame, depth-tested against jitterbug's picture: the frame's colours
 * go in first with jb_frame_depth's depths as each pixel's depth, then
 * raylib's shapes with an ordinary depth test. For the two to meet, raylib
 * must project the world as jitterbug does, to the same pixels and the
 * same depths. rs_view_make builds the matrices that do so from the
 * jb_camera the scene sets.
 *
 * How jitterbug maps the world to the frame (src/geom/pipeline.c): view
 * space is jb_mat4_look_at(eye, target, up) (x right, y up, looking down
 * -z); a point at view depth d = -z is at 1x frame position
 *
 *     px = w / 2 + H x / d,    py = h / 2 - H y / d    (y down)
 *
 * w x h the frame's 1x size (427 wide for widescreen), H the projection
 * distance in 1x pixels: the camera's projection, or h / 2 / tan(fov_y /
 * 2) computed in float with jb_tanf; on the GTE path (jb_set_geometry)
 * rounded to a whole number, as the GTE's H register is. Square pixels.
 * A frame at scale N samples its pixel (X, Y) at 1x position (X / N, Y /
 * N) (src/soft/raster_hires.c), where OpenGL samples a pixel at its
 * centre, (X + 1/2, Y + 1/2): so OpenGL's window position of a point is N
 * px + 1/2, and the projection below has that half pixel in it (the
 * column of z in x and y, -1 / W and 1 / Ht for the frame W x Ht scaled
 * pixels). Depth is OpenGL's, from z_near (window depth 0) to z_far (1).
 */
#ifndef RAYLIB_SETTINGS_COMPOSITE_H
#define RAYLIB_SETTINGS_COMPOSITE_H

#include <jitterbug.h>

typedef struct rs_view {
    jb_mat4 view;          /* world to view: jitterbug's own (jb_mat4_look_at) */
    jb_mat4 proj;          /* view to clip, OpenGL's conventions (window y up) */
    jb_camera camera;      /* the camera, its defaults filled in */
    double h;              /* the projection distance H, 1x pixels */
    int width, height;     /* the frame, in its own pixels (jb_frame's) */
    int scale;             /* its scale */
} rs_view;

/*
 * The view of cam (jb_set_camera's, its zeros the defaults) for a frame
 * width x height at scale (jb_frame's size and the context's scale), on
 * geometry path geometry (JB_GEOMETRY_GTE or _FLOAT). 1, or 0 for a
 * camera jb_set_camera would refuse or a size that is not a whole
 * multiple of scale.
 */
int rs_view_make(rs_view *v, const jb_camera *cam, int geometry, int width, int height,
                 int scale);

/*
 * A world point through the view: its OpenGL window position in the
 * frame's pixels with y down (win[0], win[1]: pixel (X, Y) has its centre
 * at X + 1/2, Y + 1/2), its window depth (win[2], 0 at z_near, 1 at
 * z_far) and its view depth d (win[3], world units, positive in front).
 */
void rs_view_project(const rs_view *v, jb_vec3 p, double win[4]);

/*
 * The window depth a depth from jb_frame_depth is given (what the frame
 * shader writes as gl_FragDepth): through the projection, held to 0..1;
 * +INFINITY (nothing with a depth) and anything past 1e30 is 1, 0.0f
 * (in front of everything: the HUD) and below is 0. The shader does the
 * same in float.
 */
double rs_view_window_depth(const rs_view *v, float d);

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
