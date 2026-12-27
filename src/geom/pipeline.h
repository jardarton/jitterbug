/*
 * The friendly 3D pipeline, without drawing: from a mesh, a model matrix
 * and the scene (scene.h) to screen-space polygons with everything a
 * primitive record needs (include/jitterbug.h, jb_set_geometry). Pure
 * functions: the only state they touch is the GTE they are given (the
 * scene's private one) and their outputs.
 *
 * How a mesh draw uses it (jb_draw_mesh, src/api/draw3d.c):
 *
 *   1. jbi_geom_check_mesh(mesh, &extent, ...): refuse a bad mesh, and
 *      learn its largest coordinate.
 *   2. jbi_geom_begin(&d, scene, model, w, h, ot_size, extent, ...): the
 *      per-draw set-up: model x view in float, and for the GTE path its
 *      quantisation into the GTE's registers (refused, with a detail, when
 *      out of the GTE's range). w x h is the back buffer's size; ot_size
 *      the scene's ordering-table buckets.
 *   3. jbi_geom_load(&scene->gte, &d): those registers into the private
 *      GTE (GTE path; nothing for the float path).
 *   4. For each face: jbi_geom_face(&scene->gte, &d, mesh, i, polys) gives
 *      0 (culled: a back face, or nothing left after clipping), 1 (the
 *      face itself, or a clipped triangle) or 2 (a clipped quad, as its two
 *      GPU triangles): convex polygons of 3 to JBI_GEOM_POLY_MAX vertices
 *      in the face's cyclic order, each with its ordering-table bucket. The polygon's
 *      positions are relative to the buffer's top-left and lie within
 *      -1024..1023, but its extent may be more than the GPU draws (1023 x
 *      511) and it may lie partly or wholly off the display. draw3d.c
 *      calls it through jbi_geom_mesh_face, which with the draw's
 *      subdivision threshold (d->subdivision) cuts a face too long on the
 *      screen into pieces and gives each piece's polygons the same way
 *      (Subdivision, below).
 *   5. (jbi_geom_poly_prims(&poly, prims) gives the polygon as the
 *      console's triangles and quads, a quad's vertices in the console's
 *      Z order as jb_poly takes them, for a caller that wants primitives;
 *      the frame's splitter takes the polygon itself.)
 *   6. The polygon then goes through the frame's screen-space splitter
 *      (jbi_frame_add_poly, src/api/frame.h; draw3d.c passes the polygon
 *      itself, or an exact quad's two triangles when it is too big to pass
 *      whole), which cuts it to the GPU's extent limits and
 *      to the display (interpolating colours, u, v, sub-pixel positions
 *      and depths linearly in screen space) and culls what is off screen,
 *      and becomes a record in the scene's ordering table at the polygon's
 *      bucket, with the material's texture (u, v here are within the
 *      texture's own rectangle; the record adds the texture's offset),
 *      blend and raw flag.
 *
 * Billboards and 3D lines use jbi_geom_point and jbi_geom_segment after
 * jbi_geom_begin (with the model matrix of their space, NULL for world).
 *
 * Units. GTE units are the camera's view space scaled by
 * jbi_geom_draw.scale (a power of two, the largest putting z_far at 32767
 * or less), x right, y down, z forward: the space the GTE's IR1-3 and SZ
 * are in, for both paths, so depths in records mean the same either way.
 */
#ifndef JBI_GEOM_PIPELINE_H
#define JBI_GEOM_PIPELINE_H

#include <stddef.h>
#include <stdint.h>

#include <jitterbug.h>

#include "geom/gte.h"
#include "geom/scene.h"

/* The most vertices a clipped face has: a quad cut by six planes. */
enum { JBI_GEOM_POLY_MAX = 10 };
/* The most primitives jbi_geom_poly_prims makes of one polygon. */
enum { JBI_GEOM_PRIMS_MAX = 4 };
/* Sub-pixel positions are in 1/JBI_GEOM_SUBPIXEL pixels. */
enum { JBI_GEOM_SUBPIXEL = 256 };
/* The screen positions the pipeline keeps to: the GTE's SX, SY range, the
   whole of the largest frame (1024 wide). A clipped vertex whose truncated
   projection lands a pixel or two outside is saturated to it, as the GTE
   saturates SX and SY. */
enum { JBI_GEOM_GUARD_MIN = -1024, JBI_GEOM_GUARD_MAX = 1023 };

/* The GTE's registers for one draw, as jbi_geom_load writes them. */
typedef struct jbi_gte_regs {
    jb_gte_matrix rt;  /* model to GTE units, x 2^-shift */
    int32_t tr[3];     /* the model's origin in GTE units */
    int32_t h;         /* 1..65535 */
    int32_t ofx, ofy;  /* 16.16: the display's centre */
    int16_t zsf3, zsf4;
    jb_gte_matrix llm; /* towards each light, in model space (rows) */
    jb_gte_matrix lcm; /* light colours (columns) */
    int32_t bk[3];     /* ambient */
    int32_t fc[3];     /* fog colour, channel x 16 */
    int16_t dqa;
    int32_t dqb;
} jbi_gte_regs;

/* The set-up for one draw (jbi_geom_begin). */
typedef struct jbi_geom_draw {
    int mode; /* JB_GEOMETRY_* */
    int width, height, ot_size;
    float scale; /* GTE units a view-space unit */
    /* GTE path */
    jbi_gte_regs r;
    int shift;          /* vertices are multiplied by 2^shift before the GTE */
    int32_t near_z;     /* ceil(near_f), at most far_z: where ordering starts */
    int32_t far_z;      /* the farthest: floor(far_f) */
    int32_t otz_near, otz_far; /* the OTZ of near_z and far_z, which both
                                  paths' ordering maps onto the buckets */
    double near_f, far_f; /* the GTE path's clip planes, GTE units, not
                             rounded: max(z_near x scale, H / 2 + 1) and
                             z_far x scale */
    int fog;
    /* Per draw, set by the caller after jbi_geom_begin (0 by default):
       bias, GTE units added to the depth a polygon is sorted by (not to
       its geometry); tint, JB_RGB multiplying the vertices' colours / 128
       before lighting (0: none; JB_TINT_BLACK, its channels 0: black). */
    double bias;
    uint32_t tint;
    /* Per draw, set by the caller after jbi_geom_begin (0 by default):
       the subdivision threshold, 0 for none, else the longest edge in
       pixels a face keeps, 8..1023 (jbi_geom_mesh_face). */
    int subdivision;
    /* Per draw, set by the caller after jbi_geom_begin (NULL by default):
       where the pipeline ORs in JBI_GEOM_NOTE_* bits telling what it did to
       the draw's faces, points and segments (the frame's statistics, debug
       draw IDs); NULL for none. Writing them is all the pipeline does with
       it. */
    unsigned *notes;
    /* Per draw, set by the caller after jbi_geom_begin (0 by default): 1
       for a caller that only draws into the width x height frame. A whole
       face (exact, not a piece) beyond one of its sides in both outputs
       then gives no polygon, and notes OUTSIDE or EMPTY as the frame's
       splitter would. */
    int frame_only;
    /* Float path, and both paths' float transforms. g: model to GTE
       units, 3 rows of 4 (the last column the translation). */
    float g[3][4];
    double fh;            /* projection distance, pixels (H unrounded) */
    float fofx, fofy;     /* the centre, pixels */
    float fnear, ffar;    /* GTE units: z_near and z_far scaled */
    float lto[JBI_LIGHTS][3];  /* towards each light, model space (0 off) */
    float lcol[JBI_LIGHTS][3]; /* light levels per channel, 1.0 = 255 */
    float amb[3];
    double fog_near, fog_far; /* GTE units */
    float fog_color[3];
    /* What placing a vertex takes of the above, made once (place_set_up in
       pipeline.c), in the path's units: the near and far planes, the
       projection distance, and the guard band's sides (x h + z guard[0] >=
       0 and so on: planes()). The GTE path's: TR x 4096, H x 4096 x 256 and
       OFX, OFY in 1/256 pixels. */
    double place_near, place_far, place_h, guard[4];
    int64_t tr12[3];
    double h20, of8[2];
    /* Per draw, set by the caller after jbi_geom_begin (NULL by default):
       the mesh's vertices as placed for the faces before, so that faces
       that share a vertex place it once. Empty (jbi_geom_cache_clear)
       before the draw's first face, for one mesh and one thread; what it
       holds changes no result. */
    struct jbi_geom_cache *cache;
} jbi_geom_draw;

/* A vertex placed: transformed and projected, lit on first use. */
typedef struct jbi_geom_placed {
    double p[3];     /* its view position: the GTE path's sums (GTE units x
                        4096), the float path's GTE units */
    double zf;       /* jbi_geom_vertex's, as x, y, sx, sy and z are */
    int x, y;
    int32_t sx, sy, z;
    int16_t ir0;     /* GTE path with fog: its depth cue, 0..4096 */
    uint8_t finite;  /* float path: every coordinate is */
    uint8_t exact;   /* inside every plane, and nothing saturated on the
                        GTE; else only p and finite are used */
    uint32_t color_key, color; /* exact mesh vertex, color_key 0 until lit */
} jbi_geom_placed;

/* Direct mapped by the vertex's index: a mesh's faces use neighbours. */
enum { JBI_GEOM_CACHE = 128 };
typedef struct jbi_geom_cache {
    int32_t index[JBI_GEOM_CACHE]; /* the vertex in each place, -1 none */
    jbi_geom_placed v[JBI_GEOM_CACHE];
} jbi_geom_cache;

void jbi_geom_cache_clear(jbi_geom_cache *c);

/* jbi_geom_draw.notes:
     CUT      a segment was cut at a plane, near, far or the guard band
              (jbi_geom_segment);
     BACK     a face, a GPU triangle of one, or a piece culled for facing
              away;
     NEAR     something culled for lying wholly nearer than the near plane
              (behind the eye too), or a clipped triangle cut away there;
     FAR      the same beyond the far plane;
     OUTSIDE  the same beyond the guard band (or the frame's planes a
              subdivided piece is judged by), or with coordinates that are
              not finite once transformed.
   EMPTY is the frame's (src/api/stats.c), for what had nothing to draw;
   the pipeline's only with frame_only. */
enum {
    JBI_GEOM_NOTE_CUT = 1,
    JBI_GEOM_NOTE_BACK = 2,
    JBI_GEOM_NOTE_NEAR = 4,
    JBI_GEOM_NOTE_FAR = 8,
    JBI_GEOM_NOTE_OUTSIDE = 16,
    JBI_GEOM_NOTE_EMPTY = 32
};

/* A screen vertex, ready for a record. */
typedef struct jbi_geom_vertex {
    int x, y;       /* whole pixels from the buffer's top-left (SX, SY) */
    int32_t sx, sy; /* the same in 1/JBI_GEOM_SUBPIXEL pixels, unrounded
                       to whole pixels (within a pixel of x, y) */
    int32_t z;      /* view depth, GTE units (SZ), at least 1 */
    double zf;      /* the same unrounded (float path; GTE path SZ too) */
    uint32_t color; /* JB_RGB */
    int u, v;       /* texel coordinates within the material's texture */
    /* The perspective-correct attributes: the same as color, u, v at a
       face's own vertices and where a near or far plane cut it; where the
       guard band cut it, color, u, v are screen-linear (affine, as the
       console and the frame's splitter would have them) and these
       view-linear (as perspective-correct texturing needs them). */
    uint32_t pcolor;
    int pu, pv;
} jbi_geom_vertex;

/* A face after the pipeline: a convex polygon, the face's cyclic order. */
typedef struct jbi_geom_poly {
    int n;      /* 3..JBI_GEOM_POLY_MAX */
    int bucket; /* 0..ot_size-1, larger farther */
    int32_t otz; /* the OTZ bucket came from, with the bias (debug IDs) */
    int piece;   /* a piece of a face subdivision cut (jbi_geom_mesh_face) */
    /* 1 when the face needed no clipping (GTE path: every vertex inside
       the near and far planes and nothing saturated): its vertices are
       then exactly the GTE's results. */
    int exact;
    /* The outputs that draw it (JBI_GEOM_PASS_*), 0 for both: a face that
       faces the eye at whole pixels but not at its sub-pixel positions,
       or the other way round, is drawn only by the output that sees its
       front (the 1x pass, and the scaled one without precise vertices, by
       the whole-pixel positions; the scaled one with precise vertices by
       the sub-pixel ones). */
    int passes;
    const jb_material *material;
    jbi_geom_vertex v[JBI_GEOM_POLY_MAX];
} jbi_geom_poly;

/* The outputs of jbi_geom_poly.passes, the same values as
   JBI_SPLIT_PASS_1X and JBI_SPLIT_PASS_PRECISE (src/geom/split.h). */
enum { JBI_GEOM_PASS_1X = 1, JBI_GEOM_PASS_PRECISE = 2 };

/* A console polygon: a triangle, or a quad in the console's Z order. */
typedef struct jbi_geom_prim {
    int vertices; /* 3 or 4 */
    jbi_geom_vertex v[4];
} jbi_geom_prim;

/*
 * Checks a mesh for drawing (fn names the public call in the detail):
 * mesh and positions not NULL, counts in range (vertex_count 1..65536,
 * face_count 0 or more, material_count 1..65536 when there are faces),
 * faces of 3 or 4
 * vertices with indices and materials in range, faces and materials not
 * NULL where there are faces, colours (materials' and vertices') at most
 * 0xFFFFFF, blend modes JB_BLEND_*. *extent (extent not NULL) gets the
 * largest absolute position coordinate. JB_OK, or JB_ERROR_INVALID_ARGUMENT
 * with the detail.
 */
jb_result jbi_geom_check_mesh(const jb_mesh *mesh, const char *fn, int *extent, char *detail,
                              size_t n);

/*
 * The camera's part of the set-up, which jbi_geom_begin and
 * jb_frame_projection share (one source for where the 3D draws project
 * and clip): no model matrix, lights or fog.
 *
 * jbi_geom_scale: GTE units a world unit for a camera with this z_far,
 *   the largest power of two (2^-149 .. 2^100) with z_far x scale <= 32767.
 * jbi_geom_view_setup: *v for scene's camera and path and a w x h frame,
 *   as jbi_geom_begin describes them: fh, H (fh rounded, halves away from
 *   zero; 70000 where fh is larger), the centre, the planes in GTE units
 *   (fnear, ffar the float path's; near_f, far_f the GTE path's). Errors
 *   as jbi_geom_begin's for these (with the detail when detail is not
 *   NULL; nothing is formatted without it).
 */
typedef struct jbi_geom_view {
    int mode;      /* JB_GEOMETRY_* */
    float scale;   /* GTE units a world unit */
    double fh;     /* projection distance, pixels, unrounded */
    int32_t h;     /* the GTE's H */
    float fofx, fofy;
    float fnear, ffar;
    double near_f, far_f;
} jbi_geom_view;

float jbi_geom_scale(float z_far);
jb_result jbi_geom_view_setup(jbi_geom_view *v, const jbi_scene *scene, int w, int h,
                              const char *fn, char *detail, size_t n);

/*
 * The per-draw set-up for scene's camera, lights, fog and path, model
 * (NULL: the identity), a w x h buffer (1..1024 x 1..512) and ot_size
 * buckets (1..65536), for a mesh whose largest coordinate is extent (0
 * for none), or with extent JBI_GEOM_NO_MESH for points and segments
 * only, which transform in double and never use the rotation and
 * translation: then those are not set up (left 0) and none of their
 * limits refuses the draw. In the GTE path:
 *   - model x view, scaled by d->scale and turned to the GTE's axes (y
 *     down, z forward), becomes the rotation in 4.12 with the scale
 *     folded in, divided by 2^shift for the smallest shift (0..15) that
 *     brings every element within -32768..32767 (so -8..8); the mesh's
 *     vertices are multiplied by 2^shift, which extent must allow
 *     (extent x 2^shift <= 32767). The translation rounds to an int32 and
 *     must lie within +-(2^31 - 2^20), where the GTE's 44-bit sums cannot
 *     overflow.
 *   - H = round(h / 2 / tan(fov_y / 2)), 1..65535. OFX, OFY the buffer's
 *     centre (w / 2, h / 2) in 16.16.
 *   - near_f = max(z_near x scale, H / 2 + 1) (the GTE's divide limit)
 *     and far_f = z_far x scale, the clip planes, unrounded, near_f <
 *     far_f (GTE path; a range within one integer depth is valid); near_z
 *     and far_z their ceiling and floor (near_z at most far_z), the depths
 *     both paths' ordering maps onto the buckets.
 *   - ZSF3 = 4 k and ZSF4 = 3 k, so AVSZ3 and AVSZ4 both make OTZ =
 *     12 k x average SZ / 4096 (one scale for triangles and quads), k the
 *     largest (at most 8191) keeping far_z's OTZ within 16 bits; otz_near
 *     and otz_far the OTZ at near_z and far_z, between which OTZ is mapped
 *     linearly onto the buckets.
 *   - The light matrix: each light's direction turned into model space
 *     by the transpose of the model's rotation (its 3 x 3 part with each
 *     column normalised), x 4096; the light colour matrix and background
 *     colour (c x 4096 + 127) / 255 a channel, as jb_gte_set_lights.
 *   - Fog: DQA = round(-256 zn zf / ((zf - zn) H)) (16 bits, with the
 *     integer H the GTE is given) and DQB = round(2^24 zf / (zf - zn)) (32
 *     bits) for its start and end in GTE units (computed in double), so
 *     that IR0 = 4096 zf (z - zn) / (z (zf - zn)); FC the colour x 16.
 * The float path computes none of the GTE's registers (and so refuses
 * none of their limits). Every conversion to an integer here and in the
 * faces saturates first, so no input makes one undefined.
 * Errors (GTE path only; the float path needs none of these): any of
 * those out of range, and a model matrix that is not finite, as
 * JB_ERROR_INVALID_ARGUMENT with the detail (prefixed by fn).
 */
enum { JBI_GEOM_NO_MESH = -1 };

jb_result jbi_geom_begin(jbi_geom_draw *d, const jbi_scene *scene, const jb_mat4 *model, int w,
                         int h, int ot_size, int extent, const char *fn, char *detail, size_t n);

/* Writes d's registers into g (GTE path): rotation, translation, H, OFX,
   OFY, ZSF3, ZSF4, light, light colour, background and far colours, DQA,
   DQB. Nothing for the float path. */
void jbi_geom_load(jbi_gte *g, const jbi_geom_draw *d);

/*
 * Face face of mesh (checked by jbi_geom_check_mesh with d's extent)
 * through d's path, into *out; 1 for a polygon, 0 when it is culled.
 *
 * GTE path, giving what the GTE's commands give with d loaded (exact
 * faces are computed by the same arithmetic without its registers, but for
 * the screen FIFO, SXY0-2, left as the commands leave it: place_gte in
 * pipeline.c; clipped ones are lit on g). The face's vertices in the
 * console's Z order (cyclic 0 1 3 2 for a quad), multiplied by 2^shift, are
 * projected: with fog each as by RTPS (for its own IR0), else three as by
 * RTPT and a quad's fourth by RTPS; NCLIP is of the first three, then
 * AVSZ3 or AVSZ4. If no vertex saturated anything (FLAG's MAC, IR1, IR2, SZ,
 * divide and SX/SY bits) and every vertex is inside the six clipping
 * planes below (tested on the exact sums: depth within near_f..far_f, the
 * exact screen position within JBI_GEOM_GUARD_MIN..MAX), the face is
 * exact: culled when MAC0 >= 0 (front faces go anticlockwise, which on the
 * y-down screen is MAC0 < 0; for a quad whose MAC0 is 0, NCLIP of its
 * second triangle, cyclic 1 2 3) unless double-sided; bucket from OTZ; positions SXY; colours per vertex by NCCS (lit, no
 * fog), NCDS (lit, fog; IR0 that vertex's), DPCS (unlit, fog) or the
 * colour itself (unlit), from the vertex's normal or the face's flat one.
 * Otherwise the face is clipped in GTE units (from the GTE's exact 44-bit
 * sums) as its GPU triangles (a quad's two, cyclic 0 1 3 and 1 2 3, so the
 * GPU's diagonal stays), each culled by the sign of its triple product
 * (the sign NCLIP gives, and right for vertices behind the camera too),
 * against the near and far planes and the planes beyond which a vertex
 * would leave JBI_GEOM_GUARD_MIN..MAX on the screen. At a cut, colours
 * (before lighting), normals and u, v are interpolated twice: in view
 * space (the perspective-correct set, pcolor, pu, pv) and, at the guard
 * band's planes, which stand for cutting in screen space, by the fraction
 * along the screen (the affine set, color, u, v; in view space at the near
 * and far planes too); the point's coordinate across a guard plane is put
 * on the plane exactly; a vertex on a plane is kept once. Then every vertex left is projected by the GTE's
 * own divide (jbi_gte_divide) with the truncations and saturations of
 * RTPS (IR1 and IR2 to 16 bits; SX and SY to -1024..1023: the truncated
 * depth can carry a vertex a few pixels past the guard band near the
 * camera) and lit on the GTE as an exact face's are (NCCS, NCDS, DPCS)
 * with its own IR0 = (DQA q + DQB) >> 12; bucket from the average SZ on
 * the same OTZ scale as AVSZ.
 *
 * Float path: the same steps in floating point (g untouched; the view
 * transform and lighting in float, clipping and projection in double; a
 * face with a coordinate that is not finite is culled),
 * with the triple product's sign for culling, lighting that saturates as
 * the GTE's does and is moved by fog before it saturates to 255 (as NCDS
 * does), fog (1/start - 1/z) / (1/start - 1/end), and positions rounded to
 * 1/256 pixel (whole pixels rounded down from those). exact is 1 when no
 * plane cut the face.
 *
 * Sub-pixel positions: the GTE path's are the projection of its exact
 * sums (OF + x H / z), or the GTE's own 16.16 fraction where those stray
 * more than a pixel from it, computed exactly as the GTE's record for
 * precise vertices computes them (src/geom/gte.c), so the same vertices
 * projected by console code with precise_vertices on get the same ones.
 * Clipping computes a point on an edge from the edge's ends in a fixed
 * order, so faces that share an edge share the points cut on it.
 */
int jbi_geom_face(jbi_gte *g, const jbi_geom_draw *d, const jb_mesh *mesh, int face,
                  jbi_geom_poly out[2]);

/*
 * Subdivision (include/jitterbug.h, jb_set_subdivision): a face too long
 * on the screen cut into pieces in model space, each projected, lit and
 * clipped as a face is, so that each piece is textured affinely over a
 * shorter span and wobbles less.
 *
 * Edges. An edge is split at its middle when it is longer than
 * d->subdivision pixels (edge_long in pipeline.c, the metric; it reads
 * the two ends alone, in either order), on the GTE path spans at least
 * JBI_GEOM_SUBDIV_SPAN of the GTE's input units on some axis, and has
 * levels left: each of a
 * face's own edges starts with JBI_GEOM_SUBDIV_LEVELS, and each half of a
 * split edge has one level fewer than the edge, so an edge of the mesh is
 * cut into at most 2^JBI_GEOM_SUBDIV_LEVELS pieces, at the same points by
 * every face that has it (no T-junctions, no cracks). Inside a face, the
 * edges a split adds get one level fewer than the most any edge split
 * there had, so every piece of the next step has fewer levels on every
 * edge that can still split, and a face is cut at most
 * JBI_GEOM_SUBDIV_LEVELS steps deep: at most JBI_GEOM_PIECES_MAX
 * (4^JBI_GEOM_SUBDIV_LEVELS) pieces, each step making at most four of one.
 *
 * Steps. A triangle with one edge split becomes two triangles (from the
 * middle to the opposite corner), with two a triangle and a quad (the
 * corner between them cut off), with three four triangles. A quad (cyclic
 * order) with two opposite edges split becomes two quads (joining their
 * middles), with all four four quads (joining them through the average of
 * its corners). Otherwise, turned so that the split edges are its edges
 * 0, 1, ... in order: with one, the triangle (m0 v1 v2) and the quad (v0
 * m0 v2 v3); with two neighbouring edges, the triangles (m0 v1 m1) and
 * (m1 v2 v3) and the quad (v0 m0 m1 v3); with three, the triangles (m0 v1
 * m1), (m1 v2 m2) and (m0 m1 m2) and the quad (v0 m0 m2 v3) (mk the middle
 * of edge k). Each piece keeps the face's direction round it.
 *
 * Vertices. The new ones are exact averages of their edge's ends (and the
 * quad's centre of its four corners), positions, colours (before
 * lighting), u, v and normals alike, in 1/256 units, which hold them
 * exactly at every depth; then rounded for the pipeline: a position (x
 * 2^shift) to the GTE's integers, or exact as the float path's float;
 * colours and u, v to whole numbers; a normal that is not the same at
 * both ends brought back to length 4096 (the average of two unit normals
 * is shorter, and would darken). Every rounding is to the nearest, halves
 * away from zero, so it is the same from either end. A vertex of the face
 * itself is the face's, unchanged.
 */
enum { JBI_GEOM_SUBDIV_LEVELS = 4, JBI_GEOM_PIECES_MAX = 256 };
/* GTE path: an edge is cut only where its ends' GTE inputs (VX, VY, VZ:
   model x 2^shift) differ by at least this on some axis (edge_cut in
   pipeline.c says why). */
enum { JBI_GEOM_SUBDIV_SPAN = 32 };

/* A vertex of a face or of one of its pieces, as the paths are given it. */
typedef struct jbi_geom_pvert {
    int gv[3];         /* GTE path: VX, VY, VZ: the model position x 2^shift */
    float fp[3];       /* float path: the model position */
    jb_gte_vec normal; /* 4.12 */
    uint32_t color;    /* JB_RGB, before lighting, with the draw's tint */
    int u, v;          /* texel coordinates within the material's texture */
} jbi_geom_pvert;

/* A piece: a triangle or a quad, its vertices going round it as the
   face's go (cyclic order, not the GPU's Z order). */
typedef struct jbi_geom_piece {
    int n;
    jbi_geom_pvert v[4];
} jbi_geom_piece;

/* fn's answer: 0 to go on, anything else to stop there with it. */
typedef int (*jbi_geom_piece_fn)(void *user, const jbi_geom_piece *piece);
typedef int (*jbi_geom_emit_fn)(void *user, const jbi_geom_poly *p, int count);

/*
 * The pieces of face face of mesh (checked) by d's threshold
 * (d->subdivision, not 0), each given to fn in a fixed order; the face
 * itself as one piece when no edge of it splits. Returns 0, or fn's
 * answer that stopped it. *count (count not NULL) gets the pieces given.
 */
int jbi_geom_subdivide(const jbi_geom_draw *d, const jb_mesh *mesh, int face,
                       jbi_geom_piece_fn fn, void *user, int *count);

/*
 * Whether the edge between model positions a and b (x 256: 1/256 units
 * of the mesh's coordinates) is longer than threshold pixels on the
 * screen, by d's path (edge_long in pipeline.c says how it is measured).
 */
int jbi_geom_edge_long(const jbi_geom_draw *d, const int32_t a[3], const int32_t b[3],
                       int threshold);

/*
 * A face of a mesh draw: jbi_geom_face's polygons given to emit (count
 * 1 or 2), nothing for a culled face; with d->subdivision, a face with an
 * edge longer than that is cut (jbi_geom_subdivide) and each piece goes
 * through the same path as a face, with two differences:
 *   - Culling is the piece's own, never the face's: each of its GPU
 *     triangles is judged as a face is, by its own corners in each output
 *     (exact pieces; a quad whose rounding turned one triangle over
 *     becomes the triangles that face the eye, cyclic 0 1 3 and 1 2 3) or
 *     by its orientation in view space (clipped ones). A face seen almost
 *     edge on, which its corners (or even its exact orientation) turn
 *     away, can have pieces whose rounded corners face the eye where no
 *     neighbour covers, and culling it whole opened gaps along subdivided
 *     ridges. A piece wholly beyond one of the planes of what the frame
 *     shows (its pixels and 8 more each way, the near and far planes) is
 *     left out, and not cut further: nothing of it can show, along its
 *     edges either.
 *   - Ordering is the face's: every piece goes in the bucket the face has
 *     drawn double-sided (for a face the planes cut into two polygons, the
 *     bucket of the average depth of all their vertices; for one they cut
 *     away whole, whose pieces can still reach inside, its corners' depths
 *     held within near_z..far_z), in the order the pieces are made.
 * Each piece's polygons (1 or 2) are given to emit together. Returns 0,
 * or emit's answer (not 0) that stopped it.
 */
int jbi_geom_mesh_face(jbi_gte *g, const jbi_geom_draw *d, const jb_mesh *mesh, int face,
                       jbi_geom_emit_fn emit, void *user);

/*
 * A polygon as console primitives into out (JBI_GEOM_PRIMS_MAX): 3
 * vertices are a triangle; 4 a quad (cyclic 0 1 2 3 as Z order 0 1 3 2);
 * more a fan of quads from vertex 0 with a triangle last for an odd count.
 * Returns how many.
 */
int jbi_geom_poly_prims(const jbi_geom_poly *p, jbi_geom_prim *out);

/*
 * A point p of the draw's model space (float), for billboards: 1 and *out
 * (position, depth; color 0, u v 0) when it lies within the near and far
 * planes and the guard band, else 0. The GTE path projects it with the
 * GTE's divide and truncations from its float view position.
 */
int jbi_geom_point(const jbi_geom_draw *d, jb_vec3 p, jbi_geom_vertex *out);

/*
 * A segment from a to b (model space, float) with colours ca and cb
 * (JB_RGB), for 3D lines: clipped to the near and far planes and the
 * guard band, projected as jbi_geom_point, fogged (GTE path: by DPCS on
 * g), into out[0..1] with *bucket from its average depth (and *otz, otz
 * not NULL, the OTZ it came from with the bias). 1, or 0 when nothing is
 * left. A segment left with an end cut at a plane notes JBI_GEOM_NOTE_CUT.
 */
int jbi_geom_segment(jbi_gte *g, const jbi_geom_draw *d, jb_vec3 a, jb_vec3 b, uint32_t ca,
                     uint32_t cb, jbi_geom_vertex out[2], int *bucket, int32_t *otz);

/*
 * For billboards: the bucket of something at v's depth (as jbi_geom_point
 * gives it: SZ in the GTE path, the unrounded depth in the float path), as
 * a face whose vertices are all there gets it, with d->bias; and color
 * (JB_RGB) fogged at that depth as a vertex there is (GTE path: DPCS on g
 * with that depth's IR0), or color itself without fog. *otz (otz not
 * NULL) gets the OTZ the bucket came from, with the bias, as
 * jbi_geom_poly.otz.
 */
int jbi_geom_bucket(const jbi_geom_draw *d, const jbi_geom_vertex *v, int32_t *otz);
/*
 * For a billboard's sort point (jb_billboard.sort_point): the bucket of
 * model-space point p's depth, as jbi_geom_bucket gives it for a vertex
 * there, the depth computed as a mesh drawn with model NULL computes its
 * vertex's (the GTE path: the GTE's sum with that mesh's registers, for a
 * point such a mesh can hold, else in double; the float path: in float,
 * else in double), and held within the near and far planes
 * (near_f..far_f on the GTE path, fnear..ffar on the float path), where a
 * face's corner beyond them is cut; a point behind the eye counts as at
 * the near plane. Its screen position plays no part: never culled.
 */
int jbi_geom_sort_bucket(const jbi_geom_draw *d, jb_vec3 p, int32_t *otz);
uint32_t jbi_geom_fog(jbi_gte *g, const jbi_geom_draw *d, uint32_t color,
                      const jbi_geom_vertex *v);

#endif
