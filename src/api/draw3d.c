/*
 * The friendly 3D draws (include/jitterbug.h, 3D drawing): jb_draw_mesh,
 * jb_draw_mesh_ex, jb_draw_billboard and jb_draw_line3d. Each runs the
 * geometry pipeline (src/geom/pipeline.h) on the scene's private GTE and
 * records what comes out into the frame's scene buckets (src/api/frame.h),
 * through the frame's screen-space splitter (src/geom/split.h), with the
 * vertices' sub-pixel positions and depths in the records for precise
 * vertices and perspective-correct texturing, and with both the affine and
 * the perspective-correct attributes where the pipeline's guard band cut
 * a face. A whole face that the splitter would pass through is recorded at
 * once (add_plain), and one beyond the frame gives no polygon at all
 * (jbi_geom_draw.frame_only). A mesh draw's faces go through
 * jbi_geom_mesh_face, which cuts those too long on the screen into pieces
 * at the draw's subdivision threshold (jb_mesh_draw.subdivision, else the
 * context's). And
 * jb_frame_projection, the projection those draws would use, from the
 * same per-draw set-up.
 *
 * A mesh draw of PAR_MIN_FACES faces or more, with workers to share them
 * (src/api/pool.c), has its faces done on the workers as an ordered job
 * (src/soft/workers.h, jbi_pool_ordered): each worker does a chunk of
 * faces at a time on its own copy of the loaded private GTE and of the
 * draw's set-up, as far as records captured instead of recorded
 * (frame.h), and the calling thread replays each face's records, in face
 * order, as the faces become ready, through the same calls as drawing the
 * face itself would make (the frame's statistics and debug draw IDs
 * included). So the draw records what it would on one thread, and stops
 * where it would: at the first record a full frame refuses, with the
 * notes the face had there (captured at each polygon) and the faces after
 * counted dropped; faces worked out beyond it are thrown away. A face's
 * geometry reads only the GTE's control registers jbi_geom_load wrote,
 * never data registers left by an earlier face (the tests poison them
 * between faces: jbi_api_parallel_test), so it is the same on any copy. A
 * face whose capture finds no room is done again on the calling thread
 * (on its own copy of the loaded GTE: the scene's is only read while the
 * job runs),
 * as is a draw whose scratch cannot be had, or into a frame already full
 * (which records nothing, and should cost nothing). The workers compute
 * in the caller's floating-point environment.
 */
#include <string.h>

#include "api/frame.h"
#include "geom/pipeline.h"
#include "raster/depth.h"
#include "soft/workers.h"

/* The splitter takes a face's polygon whole. */
typedef char jbi_poly_max_fits[(int)JBI_GEOM_POLY_MAX <= (int)JBI_SPLIT_MAX_IN ? 1 : -1];
/* A face's outputs are the splitter's passes. */
typedef char jbi_passes_match[(int)JBI_GEOM_PASS_1X == (int)JBI_SPLIT_PASS_1X &&
                                      (int)JBI_GEOM_PASS_PRECISE == (int)JBI_SPLIT_PASS_PRECISE
                                  ? 1
                                  : -1];

static jb_result not_in_frame(jb_context *jb, const char *fn)
{
    return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                        "%s: no frame begun (call jb_begin_frame first)", fn);
}

static int finite(float x)
{
    return x - x == 0.0f;
}

static int finite3(jb_vec3 v)
{
    return finite(v.x) && finite(v.y) && finite(v.z);
}

static int power_of_two(int x)
{
    return x >= 8 && x <= 256 && (x & (x - 1)) == 0;
}

/*
 * A texture's fields: those a textured polygon has, checked as jb_prim_poly
 * checks them, and the friendly ones the 3D draws compute texel coordinates
 * from (jb_texture: u, v 0..255; width, height 0..256, 0 for a hand-made
 * texture, which means "to the page's edge"; the rectangle within the page;
 * a repeat texture laid out as jb_texture_create lays one out), before any
 * arithmetic is done with them.
 */
static jb_result check_texture(jb_context *jb, const char *fn, const jb_texture *t)
{
    jb_poly p;
    jb_result r;

    memset(&p, 0, sizeof p);
    p.vertices = 3;
    p.texture = t;
    p.raw = 1;
    r = jbi_check_poly(jb, fn, &p, 0);
    if (r != JB_OK)
        return r;
    if (t->u < 0 || t->u > 255 || t->v < 0 || t->v > 255 || t->width < 0 || t->width > 256 ||
        t->height < 0 || t->height > 256 || t->u + t->width > 256 || t->v + t->height > 256)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                            "%s: the texture's rectangle (%d, %d) %d x %d is not within its page "
                            "(u, v 0..255, width and height 0..256)",
                            fn, t->u, t->v, t->width, t->height);
    if (t->repeat && (!power_of_two(t->width) || !power_of_two(t->height) ||
                      t->u % t->width != 0 || t->v % t->height != 0))
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                            "%s: a repeat texture must be a power of two 8..256 each way, at a "
                            "multiple of its size in the page; this one is (%d, %d) %d x %d",
                            fn, t->u, t->v, t->width, t->height);
    return JB_OK;
}

/* The per-draw set-up, failing with its detail; bias in world units. */
static jb_result begin(jb_context *jb, const char *fn, jbi_geom_draw *d, const jb_mat4 *model,
                       int extent, float bias, uint32_t tint)
{
    jbi_geom_draw *world = &jb->api->world[extent == JBI_GEOM_NO_MESH];
    int w, h, ot = jbi_frame_ot_size(jb);

    /* With no model, the transform, lights and planes last until a scene
       setter (scene.c) or a change of frame size. The GTE still needs
       each mesh to fit after shifting. On a miss, including an extent
       that will fail, let jbi_geom_begin do the full checks in order. */
    jbi_frame_size(jb, &w, &h);
    if (model == NULL && world->width == w && world->height == h && world->ot_size == ot &&
        (world->mode != JB_GEOMETRY_GTE || extent <= (32767 >> world->shift))) {
        *d = *world;
    } else {
        char detail[200];
        jb_result r = jbi_geom_begin(d, &jb->api->scene, model, w, h, ot, extent, fn, detail,
                                     sizeof detail);

        if (r != JB_OK)
            return jbi_api_fail(jb, r, "%s", detail);
        if (model == NULL)
            *world = *d;
    }
    d->bias = (double)bias * (double)d->scale;
    d->tint = tint;
    jbi_geom_load(&jb->api->scene.gte, d);
    {
        /* Depth export's exponent (src/raster/depth.h): its depths are GTE
           units x 256, and GTE units are world units x d->scale, a power
           of two (jbi_geom_begin): 8 plus its exponent, read from its bits
           (a normal float: at least 2^-113 for any finite z_far). */
        uint32_t bits;

        memcpy(&bits, &d->scale, sizeof bits);
        jb->api->draw_zexp = 8 + (int)((bits >> 23) & 0xff) - 127;
    }
    return JB_OK;
}

/* A vertex's exported depth (src/raster/depth.h): its unrounded view depth
   (the GTE path's SZ; the float path's own) in 1/256 GTE units, rounded,
   held to 1..JBI_ZQ_MAX. */
static int zq_of(const jbi_geom_vertex *g)
{
    double q = (g->zf > 0.0 ? g->zf : (double)g->z) * 256.0;

    if (!(q >= 1.0))
        return 1;
    if (q >= (double)JBI_ZQ_MAX)
        return JBI_ZQ_MAX;
    return (int)(q + 0.5);
}

/* A texel coordinate in the page: within the texture's rectangle from its
   corner, or as it is for a repeat texture, which the texture window wraps
   (both checked by check_texture, so no overflow). */
static int page_coord(const jb_texture *t, int c, int origin)
{
    int p = t == NULL || t->repeat ? c : origin + c;

    return p > 255 ? 255 : p;
}

/*
 * A pipeline vertex as the splitter takes it, with both attribute sets:
 * the affine (u, v, r, g, b) and the perspective-correct (pu, pv, pr, pg,
 * pb), which differ where the pipeline's guard band cut the face (there
 * the affine set is screen-linear and the perspective one view-linear).
 */
static void split_vertex(const jbi_geom_vertex *g, const jb_texture *t, jbi_split_vertex *o)
{
    o->x = g->x;
    o->y = g->y;
    o->qx = g->sx;
    o->qy = g->sy;
    o->z = g->z;
    o->zq = zq_of(g);
    o->r = (int)(g->color & 0xff);
    o->g = (int)((g->color >> 8) & 0xff);
    o->b = (int)((g->color >> 16) & 0xff);
    o->u = page_coord(t, g->u, t ? t->u : 0);
    o->v = page_coord(t, g->v, t ? t->v : 0);
    o->pu = page_coord(t, g->pu, t ? t->u : 0);
    o->pv = page_coord(t, g->pv, t ? t->v : 0);
    o->pr = (int)(g->pcolor & 0xff);
    o->pg = (int)((g->pcolor >> 8) & 0xff);
    o->pb = (int)((g->pcolor >> 16) & 0xff);
}

/* A template polygon record for a material. */
static void poly_template(jbi_record *t, const jb_material *m, int gouraud)
{
    memset(t, 0, sizeof *t);
    t->kind = JBI_REC_POLY;
    t->u.poly.gouraud = gouraud;
    t->u.poly.blend = m->blend;
    t->u.poly.raw = m->texture != NULL && m->raw;
    if (m->texture != NULL) {
        t->textured = 1;
        t->tex = *m->texture;
        t->window = 1;
        t->tw = jbi_record_window(m->texture);
    }
}

/* A face's polygon from the pipeline as the splitter's vertices, with its
   record template. */
static void face_poly(const jbi_geom_poly *p, jbi_split_vertex *v, jbi_record *tmpl)
{
    const jb_material *m = p->material;
    int i, gouraud = 0;

    for (i = 0; i < p->n; i++) {
        split_vertex(&p->v[i], m->texture, &v[i]);
        gouraud |= p->v[i].color != p->v[0].color || p->v[i].pcolor != p->v[0].color;
    }
    poly_template(tmpl, m, gouraud);
    tmpl->passes = (uint8_t)p->passes; /* the outputs that draw it, 0 for both (frame.c) */
}

/* A face from the pipeline (count polygons) into the scene, as one
   primitive: an exact quad as the console's two triangles, the two
   polygons of a face the pipeline cut as its two GPU triangles together
   (src/api/frame.h), so that no pixel is drawn twice across their
   diagonal, whatever their buckets. Two polygons for outputs of their own
   (a subdivided piece: its quad in one, a triangle in the other) are two
   primitives: the splitter judges a primitive's polygons against each
   other before the outputs apply, and would leave out a polygon of one
   output for overlapping one the other output draws. */
jb_result jbi_draw3d_add_face(jb_context *jb, const char *fn, const jbi_geom_poly *p, int count)
{
    return jbi_draw3d_add_face_cap(jb, fn, p, count, NULL);
}

/*
 * Whether the splitter would pass polygon p of 3 or 4 vertices through,
 * told cheaply: every vertex in the GPU's range and all within its limits
 * of each other, and one of its GPU triangles (a quad's, cyclic 0 1 3 and
 * 1 3 2) with area and a corner strictly inside the frame, so not culled
 * (src/geom/split.c, tri_misses), by the whole-pixel positions. 0 says
 * nothing: the splitter decides.
 */
static JBI_ALWAYS_INLINE int plain_poly(const jb_context *jb, const jbi_geom_poly *p, int n)
{
    static const int tris[2][3] = {{0, 1, 3}, {1, 3, 2}};
    const jbi_geom_vertex *v = p->v;
    int x0 = v[0].x, x1 = x0, y0 = v[0].y, y1 = y0, w = jb->api->frame_w, h = jb->api->res_h;
    int k, t;

    for (k = 1; k < n; ++k) {
        x0 = v[k].x < x0 ? v[k].x : x0;
        x1 = v[k].x > x1 ? v[k].x : x1;
        y0 = v[k].y < y0 ? v[k].y : y0;
        y1 = v[k].y > y1 ? v[k].y : y1;
    }
    if (x0 < -1024 || x1 > 1023 || y0 < -1024 || y1 > 1023 || x1 - x0 > 1023 || y1 - y0 > 511)
        return 0;
    for (t = 0; t < n - 2; ++t) {
        const jbi_geom_vertex *a = &v[n == 3 ? 0 : tris[t][0]];
        const jbi_geom_vertex *b = &v[n == 3 ? 1 : tris[t][1]];
        const jbi_geom_vertex *c = &v[n == 3 ? 2 : tris[t][2]];

        if ((b->x - a->x) * (c->y - a->y) == (c->x - a->x) * (b->y - a->y))
            continue;
        if ((a->x > 0 && a->x < w && a->y > 0 && a->y < h) ||
            (b->x > 0 && b->x < w && b->y > 0 && b->y < h) ||
            (c->x > 0 && c->x < w && c->y > 0 && c->y < h))
            return 1;
    }
    return 0;
}

/* An exact polygon the splitter would pass through (plain_poly) recorded
   as it would be from face_poly's template and vertices (frame.c,
   poly_piece), written once, in its place. */
static JBI_ALWAYS_INLINE jb_result add_plain(jb_context *jb, const char *fn,
                                              const jbi_geom_poly *p, jbi_capture *cap, int n)
{
    static const int zorder[4] = {0, 1, 3, 2};
    const jb_material *m = p->material;
    const jb_texture *t = m->texture;
    unsigned dflags = p->piece ? (unsigned)JB_DEBUG_SUBDIVIDED : 0u;
    int u0 = t != NULL ? t->u : 0, v0 = t != NULL ? t->v : 0, gouraud = 0, i;
    jb_result res;
    jbi_record *r = jbi_frame_slot(jb, fn, p->bucket, p->otz, dflags, cap, &res);

    if (r == NULL)
        return res;
    for (i = 1; i < n; ++i)
        gouraud |= p->v[i].color != p->v[0].color;
    r->kind = JBI_REC_POLY;
    r->sub = 1;
    r->window = r->textured = t != NULL;
    r->passes = (uint8_t)p->passes;
    r->area = 0;
    r->dflags = (uint8_t)dflags;
    r->zexp = (int16_t)jb->api->draw_zexp;
    r->otz = p->otz;
    r->e3 = r->e4 = 0;
    if (t != NULL) {
        r->tex = *t;
        r->tw = t->repeat ? jbi_record_window(t) : JBI_NO_WINDOW;
    } else {
        memset(&r->tex, 0, sizeof r->tex);
        r->tw = 0;
    }
    r->sp.known = (1u << n) - 1;
    r->sp.positions = 0;
    r->sp.has_pattr = 1;
    r->sp.skip = 0;
    r->u.poly.vertices = n;
    r->u.poly.gouraud = gouraud;
    r->u.poly.blend = m->blend;
    r->u.poly.texture = NULL;
    r->u.poly.raw = t != NULL && m->raw;
    for (i = 0; i < n; ++i) {
        const jbi_geom_vertex *g = &p->v[n == 4 ? zorder[i] : i];
        jb_vertex *o = &r->u.poly.v[i];

        o->x = g->x;
        o->y = g->y;
        o->color = gouraud ? g->color : p->v[0].color;
        o->u = page_coord(t, g->u, u0);
        o->v = page_coord(t, g->v, v0);
        r->sp.v[i].x = g->sx;
        r->sp.v[i].y = g->sy;
        r->sp.v[i].z = g->z;
        r->sp.zq[i] = zq_of(g);
        r->sp.pattr[i][0] = (uint8_t)o->u;
        r->sp.pattr[i][1] = (uint8_t)o->v;
        r->sp.pattr[i][2] = (uint8_t)(o->color & 0xff);
        r->sp.pattr[i][3] = (uint8_t)(o->color >> 8 & 0xff);
        r->sp.pattr[i][4] = (uint8_t)(o->color >> 16 & 0xff);
    }
    if (i < 4) {
        memset(&r->u.poly.v[i], 0, sizeof r->u.poly.v[i]);
        memset(&r->sp.v[i], 0, sizeof r->sp.v[i]);
        r->sp.zq[i] = 0;
        memset(r->sp.pattr[i], 0, sizeof r->sp.pattr[i]);
    }
    return JB_OK;
}

jb_result jbi_draw3d_add_face_cap(jb_context *jb, const char *fn, const jbi_geom_poly *p,
                                  int count, jbi_capture *cap)
{
    jbi_split_vertex v[2][JBI_GEOM_POLY_MAX];
    jbi_record tmpl[2];
    const jbi_split_vertex *pv[2];
    const jbi_record *pt[2];
    int k, n[2], where[2];

    if (count == 2 && p[0].passes != 0 && p[1].passes != 0 && p[0].passes != p[1].passes) {
        jb_result r = jbi_draw3d_add_face_cap(jb, fn, &p[0], 1, cap);

        return r != JB_OK ? r : jbi_draw3d_add_face_cap(jb, fn, &p[1], 1, cap);
    }
    /* Keep the corner count fixed through the bounds and area
       tests and the stores in GPU order. */
    if (count == 1 && p->exact) {
        if (p->n == 3 && plain_poly(jb, p, 3))
            return add_plain(jb, fn, p, cap, 3);
        if (p->n == 4 && plain_poly(jb, p, 4))
            return add_plain(jb, fn, p, cap, 4);
    }
    for (k = 0; k < count; k++) {
        face_poly(&p[k], v[k], &tmpl[k]);
        tmpl[k].zexp = (int16_t)jb->api->draw_zexp;
        /* For debug IDs, the polygon's own OTZ and what the pipeline did
           to it, told by each record the splitter makes of it. */
        tmpl[k].otz = p[k].otz;
        tmpl[k].dflags = (uint8_t)((p[k].exact ? 0u : (unsigned)JB_DEBUG_CLIPPED) |
                                   (p[k].piece ? (unsigned)JB_DEBUG_SUBDIVIDED : 0u));
        pv[k] = v[k];
        pt[k] = &tmpl[k];
        n[k] = p[k].n;
        where[k] = p[k].bucket;
    }
    if (count == 1 && p->exact && p->n == 4) {
        /* The console's quad: whole when its two triangles (cyclic 0 1 3
           and 1 3 2) meet the GPU's limits, else the two triangles (as
           jbi_frame_add_triangles takes them). */
        jbi_split_vertex a[3], b[3];
        const jbi_split_vertex *ab[2];
        int three[2] = {3, 3};

        if (jbi_split_triangle_fits(&v[0][0], &v[0][1], &v[0][3]) &&
            jbi_split_triangle_fits(&v[0][1], &v[0][3], &v[0][2])) {
            n[0] = 4;
            return jbi_frame_add_polys_cap(jb, fn, where, pt, pv, n, 1, 1, cap);
        }
        a[0] = v[0][0], a[1] = v[0][1], a[2] = v[0][3];
        b[0] = v[0][1], b[1] = v[0][2], b[2] = v[0][3];
        ab[0] = a;
        ab[1] = b;
        pt[1] = pt[0];
        where[1] = where[0];
        return jbi_frame_add_polys_cap(jb, fn, where, pt, ab, three, 2, 1, cap);
    }
    return jbi_frame_add_polys_cap(jb, fn, where, pt, pv, n, count, 1, cap);
}

/* jbi_geom_mesh_face's polygons into the frame: jbi_draw3d_add_face,
   stopping at the first failure (kept in r). */
typedef struct face_sink {
    jb_context *jb;
    const char *fn;
    jb_result r;
} face_sink;

static int sink_face(void *user, const jbi_geom_poly *p, int count)
{
    face_sink *s = (face_sink *)user;

    s->r = jbi_draw3d_add_face(s->jb, s->fn, p, count);
    return s->r != JB_OK;
}

/* ------------------------------------------------------------------------ */
/* Mesh faces on the workers */

/* The default smallest draw that goes to the workers, and the chunk size
   (faces / 4 a worker, 1..PAR_CHUNK_MAX); the scratch's limits a worker:
   at most PAR_REC_MAX records captured in one draw (and twice the events),
   beyond which faces are done again on the calling thread. */
enum { PAR_MIN_FACES = 16, PAR_CHUNK_MAX = 8, PAR_REC_MIN = 64, PAR_REC_MAX = 2048 };

typedef struct par_worker {
    jbi_capture cap;
    int rec_want; /* the records it should have room for next (grows when full) */
    unsigned serial; /* the draw its copies below are for */
    jbi_gte g;
    jbi_geom_draw d;
    jbi_geom_cache cache; /* the vertices it placed for this draw */
    unsigned notes;
} par_worker;

typedef struct par_face {
    int worker, first, n; /* its events in that worker's capture */
    unsigned notes;       /* at its end */
    int ok;               /* captured whole */
    int full;             /* not, for want of room */
} par_face;

struct jbi_par {
    par_worker w[JBI_POOL_MAX];
    par_face *face;
    int face_cap;
    unsigned serial;
};

typedef struct par_job {
    jb_context *jb;
    const char *fn;
    const jbi_geom_draw *d;
    const jb_mesh *mesh;
    float bias;
    int poison;
    unsigned serial;
    jb_result r;
} par_job;

/* The private GTE's data registers overwritten (jbi_api_parallel_test),
   from a seed: nothing a face, billboard or line does may read them before
   writing them. */
static void poison_gte(jbi_gte *g, unsigned seed)
{
    uint32_t h = seed * 2654435761u + 0x9e3779b9u;
    int k;

    for (k = 0; k < 32; ++k) {
        h ^= h >> 15;
        h *= 2246822519u;
        h ^= h >> 13;
        jbi_gte_write_data(g, k, h);
    }
}

static int par_grow(jb_context *jb, par_worker *w, int recs)
{
    int evs = 2 * recs + 32;

    if (recs > w->cap.rec_cap) {
        jbi_record *r = jbi_calloc(&jb->alloc, (size_t)recs, sizeof *r);

        if (r == NULL)
            return 0;
        jbi_free(&jb->alloc, w->cap.rec);
        w->cap.rec = r;
        w->cap.rec_cap = recs;
    }
    if (evs > w->cap.ev_cap) {
        jbi_cap_ev *e = jbi_calloc(&jb->alloc, (size_t)evs, sizeof *e);

        if (e == NULL)
            return 0;
        jbi_free(&jb->alloc, w->cap.ev);
        w->cap.ev = e;
        w->cap.ev_cap = evs;
    }
    return 1;
}

/* Scratch for a draw of faces on workers: 0 without memory (the draw is
   then done on the calling thread). */
static int par_fit(jb_context *jb, int workers, int faces)
{
    struct jbi_api *a = jb->api;
    struct jbi_par *p = a->par;
    int k, share = faces / workers + (faces % workers != 0);
    int max = a->par_rec_max > 0 && a->par_rec_max < PAR_REC_MAX ? a->par_rec_max : PAR_REC_MAX;

    if (p == NULL) {
        p = a->par = jbi_calloc(&jb->alloc, 1, sizeof *p);
        if (p == NULL)
            return 0;
    }
    if (faces > p->face_cap) {
        par_face *f = jbi_calloc(&jb->alloc, (size_t)faces, sizeof *f);

        if (f == NULL)
            return 0;
        jbi_free(&jb->alloc, p->face);
        p->face = f;
        p->face_cap = faces;
    }
    for (k = 0; k < workers; ++k) {
        par_worker *w = &p->w[k];
        /* Room for twice its share of the faces' records, more where a
           draw filled it before. */
        int want = share > PAR_REC_MAX ? PAR_REC_MAX : 2 * share + PAR_REC_MIN;

        if (want < w->rec_want)
            want = w->rec_want;
        if (want > max)
            want = max;
        if (!par_grow(jb, w, want) && (w->cap.rec_cap == 0 || w->cap.ev_cap == 0))
            return 0;
        w->cap.nev = 0;
        w->cap.nrec = 0;
        w->cap.full = 0;
    }
    return 1;
}

void jbi_draw3d_free(jb_context *jb)
{
    struct jbi_par *p = jb->api->par;
    int k;

    if (p == NULL)
        return;
    for (k = 0; k < JBI_POOL_MAX; ++k) {
        jbi_free(&jb->alloc, p->w[k].cap.rec);
        jbi_free(&jb->alloc, p->w[k].cap.ev);
    }
    jbi_free(&jb->alloc, p->face);
    jbi_free(&jb->alloc, p);
    jb->api->par = NULL;
}

typedef struct par_emitter {
    const par_job *job;
    par_worker *w;
} par_emitter;

/* jbi_geom_mesh_face's polygons captured, each followed by a mark of the
   face's notes so far; 1 (stop) when the capture is full. */
static int par_emit(void *user, const jbi_geom_poly *p, int count)
{
    par_emitter *e = (par_emitter *)user;

    if (jbi_draw3d_add_face_cap(e->job->jb, e->job->fn, p, count, &e->w->cap) != JB_OK)
        return 1;
    return !jbi_capture_mark(&e->w->cap, e->w->notes);
}

/* Faces first..first+n-1 on worker index (jbi_pool_ordered's work). */
static void par_work(void *ctx, int index, int first, int n)
{
    par_job *job = (par_job *)ctx;
    struct jbi_par *p = job->jb->api->par;
    par_worker *w = &p->w[index];
    par_emitter e;
    int i;

    if (w->serial != job->serial) {
        /* Its copies for this draw: the loaded GTE, and the set-up with its
           own notes. */
        w->serial = job->serial;
        w->g = job->jb->api->scene.gte;
        w->d = *job->d;
        w->d.notes = &w->notes;
        w->d.cache = &w->cache;
        jbi_geom_cache_clear(&w->cache);
    }
    e.job = job;
    e.w = w;
    for (i = first; i < first + n; ++i) {
        par_face *f = &p->face[i];

        f->worker = index;
        f->first = w->cap.nev;
        f->ok = 0;
        if (!w->cap.full) {
            if (job->poison)
                poison_gte(&w->g, (unsigned)i);
            w->notes = 0;
            f->ok = jbi_geom_mesh_face(&w->g, &w->d, job->mesh, i, par_emit, &e) == 0 &&
                    !w->cap.full;
            f->notes = w->notes;
        }
        f->full = w->cap.full;
        f->n = w->cap.nev - f->first;
    }
}

/* Face i into the frame on the calling thread (jbi_pool_ordered's merge),
   as draw_mesh's loop does it: 1 when the draw stops there. */
static int par_merge(void *ctx, int i)
{
    par_job *job = (par_job *)ctx;
    jb_context *jb = job->jb;
    struct jbi_par *p = jb->api->par;
    const par_face *f = &p->face[i];
    unsigned notes = 0;
    jb_result r;

    jbi_stats_item_begin(jb, JB_DEBUG_MESH_FACE);
    jbi_debug_begin(jb, JB_DEBUG_MESH_FACE, i, job->bias);
    if (f->ok) {
        r = jbi_capture_replay(jb, job->fn, &p->w[f->worker].cap, f->first, f->n, &notes);
        if (r == JB_OK)
            notes = f->notes;
    } else {
        /* Not captured whole: done here, as on one thread, and the worker
           that ran out of room gets more for the next draw. On a copy of
           the loaded GTE: the scene's is read by workers still starting
           (par_work), and a face reads only what the draw loaded. */
        jbi_geom_draw d = *job->d;
        jbi_gte g = jb->api->scene.gte;
        face_sink sink;

        if (f->full)
            p->w[f->worker].rec_want = 2 * p->w[f->worker].cap.rec_cap;
        sink.jb = jb;
        sink.fn = job->fn;
        sink.r = JB_OK;
        d.notes = &notes;
        if (job->poison)
            poison_gte(&g, (unsigned)i);
        jbi_geom_mesh_face(&g, &d, job->mesh, i, sink_face, &sink);
        r = sink.r;
    }
    jbi_stats_why(jb, notes);
    if (r != JB_OK) {
        jbi_stats_faces_dropped(jb, r, job->mesh->face_count - i - 1);
        job->r = r;
        return 1;
    }
    jbi_stats_item_end(jb, 0);
    return 0;
}

/* The draw's faces on the workers, if it should be: 1 with *res the draw's
   result, or 0 to leave it to the calling thread. */
static int par_draw(jb_context *jb, const char *fn, const jbi_geom_draw *d, const jb_mesh *mesh,
                    float bias, jb_result *res)
{
    struct jbi_api *a = jb->api;
    int min = a->par_min_faces > 0 ? a->par_min_faces : PAR_MIN_FACES;
    int faces = mesh->face_count, workers, chunk;
    jbi_pool *pool;
    par_job job;

    if (faces < min || a->frame_ot->count >= a->frame_ot->max_records)
        return 0;
    pool = jbi_api_pool(jb, &workers);
    if (pool == NULL || workers < 2 || !par_fit(jb, workers, faces))
        return 0;
    chunk = a->par_chunk > 0 ? a->par_chunk : faces / (4 * workers);
    chunk = chunk < 1 ? 1 : a->par_chunk <= 0 && chunk > PAR_CHUNK_MAX ? PAR_CHUNK_MAX : chunk;
    job.jb = jb;
    job.fn = fn;
    job.d = d;
    job.mesh = mesh;
    job.bias = bias;
    job.poison = a->par_poison;
    job.serial = ++a->par->serial;
    if (job.serial == 0) {
        int k;

        for (k = 0; k < JBI_POOL_MAX; ++k)
            a->par->w[k].serial = 0;
        job.serial = a->par->serial = 1;
    }
    job.r = JB_OK;
    jbi_pool_ordered(pool, workers, faces, chunk, par_work, par_merge, &job);
    *res = job.r;
    return 1;
}

static jb_result draw_mesh(jb_context *jb, const char *fn, const jb_mesh_draw *draw)
{
    char detail[200];
    const jb_mesh *mesh;
    jbi_geom_draw d;
    face_sink sink;
    jb_result r;
    int extent, i, sub;
    unsigned notes;

    if (!jbi_frame_active(jb))
        return not_in_frame(jb, fn);
    if (draw == NULL)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "%s: draw is NULL", fn);
    if (!finite(draw->depth_bias))
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "%s: depth_bias is not finite", fn);
    if (draw->tint > 0xffffffu && draw->tint != JB_TINT_BLACK)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "%s: tint 0x%lx is above 0xFFFFFF",
                            fn, (unsigned long)draw->tint);
    if (draw->subdivision != 0 && draw->subdivision != JB_SUBDIVISION_OFF &&
        !jbi_scene_subdivision_valid(draw->subdivision))
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                            "%s: subdivision %d is not 0, JB_SUBDIVISION_OFF (-1) or %d..%d", fn,
                            draw->subdivision, JBI_SUBDIVISION_MIN, JBI_SUBDIVISION_MAX);
    mesh = draw->mesh;
    r = jbi_geom_check_mesh(mesh, fn, &extent, detail, sizeof detail);
    if (r != JB_OK)
        return jbi_api_fail(jb, r, "%s", detail);
    for (i = 0; mesh->face_count > 0 && i < mesh->material_count; i++)
        if (mesh->materials[i].texture != NULL) {
            r = check_texture(jb, fn, mesh->materials[i].texture);
            if (r != JB_OK)
                return r;
        }
    if (mesh->face_count == 0)
        return JB_OK;
    r = begin(jb, fn, &d, draw->model, extent, draw->depth_bias, draw->tint);
    if (r != JB_OK)
        return r;
    sub = draw->subdivision == 0 ? jb->api->scene.subdivision : draw->subdivision;
    d.subdivision = sub > 0 ? sub : 0;
    d.frame_only = 1;
    if (par_draw(jb, fn, &d, mesh, draw->depth_bias, &r))
        return r;
    sink.jb = jb;
    sink.fn = fn;
    sink.r = JB_OK;
    d.notes = &notes;
    /* No later face can reuse a single face's vertices. */
    if (mesh->face_count > 1) {
        d.cache = &jb->api->placed;
        jbi_geom_cache_clear(d.cache);
    }
    for (i = 0; i < mesh->face_count; i++) {
        /* Each face one item of the frame's statistics, with what the
           pipeline found (api.h). */
        jbi_stats_item_begin(jb, JB_DEBUG_MESH_FACE);
        jbi_debug_begin(jb, JB_DEBUG_MESH_FACE, i, draw->depth_bias);
        notes = 0;
        if (jb->api->par_poison)
            poison_gte(&jb->api->scene.gte, (unsigned)i);
        jbi_geom_mesh_face(&jb->api->scene.gte, &d, mesh, i, sink_face, &sink);
        jbi_stats_why(jb, notes);
        if (sink.r != JB_OK) {
            /* Stopped, as without statistics: a full frame drops the faces
               after this one too, counted so without looking at them. */
            jbi_stats_faces_dropped(jb, sink.r, mesh->face_count - i - 1);
            return sink.r;
        }
        jbi_stats_item_end(jb, 0);
    }
    return JB_OK;
}

/* Each mesh draw is counted for the frame's statistics (api.h), its faces
   the items. */
jb_result JB_CALL jb_draw_mesh_ex(jb_context *jb, const jb_mesh_draw *draw)
{
    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    jbi_stats_mesh_begin(jb);
    return jbi_stats_mesh_end(jb, draw_mesh(jb, "jb_draw_mesh_ex", draw));
}

jb_result JB_CALL jb_draw_mesh(jb_context *jb, const jb_mesh *mesh, const jb_mat4 *model)
{
    jb_mesh_draw draw;

    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    memset(&draw, 0, sizeof draw);
    draw.mesh = mesh;
    draw.model = model;
    jbi_stats_mesh_begin(jb);
    return jbi_stats_mesh_end(jb, draw_mesh(jb, "jb_draw_mesh", &draw));
}

/* ------------------------------------------------------------------------ */
/* Billboards */

/* Nearest integer, halves up; saturated at +-2^62 and 0 for NaN, so the
   conversion is always defined. */
static int64_t round64(double x)
{
    const double lim = 4611686018427387904.0;
    int64_t i;

    x = !(x == x) ? 0.0 : x > lim ? lim : x < -lim ? -lim : x;
    i = (int64_t)(x + 0.5);
    return (double)i > x + 0.5 ? i - 1 : i;
}

/* A span of a billboard on one axis: pixels lo..hi, texel coordinates ta
   at lo and tb at hi (whole numbers). */
typedef struct span {
    double lo, hi, ta, tb;
} span;

/* The pixels a texel step across before a billboard's clipped span is cut
   along texel boundaries rather than moved out to a whole texel (below). */
enum { SPAN_STEP = 16, MAX_SPANS = 96 };

static double floor_dbl(double x)
{
    double i = (double)round64(x);

    return i > x ? i - 1.0 : i;
}

/*
 * The parts of a billboard's span on one axis to draw within cmin..cmax:
 * centred at c, hw either side, its texel coordinates ta at c - hw and tb
 * at c + hw (whole numbers). As spans whose texel coordinates are whole
 * numbers, so that the GPU, which interpolates whole-number coordinates
 * and rounds to the nearest texel, shows each texel where the whole
 * billboard would: clipping must not move a texel boundary (rounding a
 * cut's coordinate would). Uncut, the span itself. Cut, with a texel step
 * of SPAN_STEP pixels or less: moved out from the cut to the next whole
 * texel, at most a step beyond it. With a larger step (a magnified
 * texture): cut at the texel boundaries into spans of one texel each, its
 * coordinate constant, as many as there are texels in view. Returns the
 * spans (0 when none shows), at most MAX_SPANS; *cut set (never cleared)
 * when they are not the whole span from c - hw to c + hw.
 *
 * Every position is the centre plus an offset from it (the texel at
 * coordinate u is at c + (u - tm) step, tm the middle coordinate), and
 * every coordinate the middle one plus the cut's offset from the centre
 * over the step, never from an end: a billboard so wide that its ends,
 * c -+ hw, do not keep c (hw 1e20 pixels) still puts each boundary where
 * it is, a small offset from the centre, which is in view.
 */
/* The texel (ta..tb) a position x shows, x an offset off from the
   centre: the k with (k - 0.5 - tm) step <= off < (k + 0.5 - tm) step,
   decided by comparing offsets, which are exact enough, not by the
   coordinate tm + off / step, which a huge step rounds onto a boundary. */
static double texel_at(double off, double tm, double step, double ta, double tb)
{
    double k = floor_dbl(tm + off / step + 0.5);
    int i;

    for (i = 0; i < 4 && k > ta && (k - 0.5 - tm) * step > off; i++)
        k -= 1.0;
    for (i = 0; i < 4 && k < tb && (k + 0.5 - tm) * step <= off; i++)
        k += 1.0;
    return k < ta ? ta : k > tb ? tb : k;
}

static int spans(double c, double hw, double ta, double tb, double cmin, double cmax, span *out,
                 int *cut)
{
    double lo = c - hw, hi = c + hw, tm = (ta + tb) * 0.5, step, vl, vr, k, kf, kl;
    int n = 0;

    if (!(hi > cmin && lo < cmax))
        return 0;
    if ((lo >= cmin && hi <= cmax) || tb == ta) {
        out[0].lo = lo > cmin ? lo : cmin;
        out[0].hi = hi < cmax ? hi : cmax;
        out[0].ta = ta;
        out[0].tb = tb;
        *cut |= out[0].lo != lo || out[0].hi != hi;
        return 1;
    }
    step = 2.0 * hw / (tb - ta);
#define POS(u) (c + ((u) - tm) * step)
#define TEX(x) (tm + ((x) - c) / step)
    if (step <= (double)SPAN_STEP) {
        out[0].lo = lo;
        out[0].ta = ta;
        out[0].hi = hi;
        out[0].tb = tb;
        if (lo < cmin) {
            k = floor_dbl(TEX(cmin));
            k = k < ta ? ta : k;
            out[0].ta = k;
            out[0].lo = POS(k);
        }
        if (hi > cmax) {
            k = -floor_dbl(-TEX(cmax));
            k = k > tb ? tb : k;
            out[0].tb = k;
            out[0].hi = POS(k);
        }
        *cut |= out[0].ta != ta || out[0].tb != tb;
        return 1;
    }
    vl = lo > cmin ? lo : cmin;
    vr = hi < cmax ? hi : cmax;
    *cut = 1; /* in texel-wide spans, at least one end in view moved */
    kf = texel_at(vl - c, tm, step, ta, tb);
    kl = texel_at(vr - c, tm, step, ta, tb);
    for (k = kf; k <= kl && n < MAX_SPANS; k += 1.0) {
        out[n].lo = k == kf ? vl : POS(k - 0.5);
        out[n].hi = k == kl ? vr : POS(k + 0.5);
        out[n].ta = out[n].tb = k;
        n++;
    }
#undef POS
#undef TEX
    return n;
}

static jb_result draw_billboard(jb_context *jb, const jb_billboard *b)
{
    static const char fn[] = "jb_draw_billboard";
    const jb_texture *t;
    jbi_geom_draw d;
    jbi_geom_vertex c;
    jbi_record tmpl;
    jb_result r;
    double k, depth, pw, ph, cx, cy, hei;
    int32_t otz;
    int u0 = 0, v0 = 0, tw = 1, th = 1, bucket, fw, fh;
    uint32_t tint;
    unsigned notes = 0;

    if (b == NULL)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "%s: billboard is NULL", fn);
    if (!jbi_frame_active(jb))
        return not_in_frame(jb, fn);
    t = b->texture;
    if (t != NULL) {
        r = check_texture(jb, fn, t);
        if (r != JB_OK)
            return r;
    }
    if (!finite3(b->position) || !finite(b->width) || !finite(b->height) ||
        !finite(b->depth_bias) || !(b->width > 0.0f) || b->height < 0.0f)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                            "%s: position, size and depth_bias must be finite, width above 0 "
                            "and height 0 or more",
                            fn);
    if (b->sort_point != NULL && !finite3(*b->sort_point))
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "%s: sort_point is not finite", fn);
    if (b->tint > 0xffffffu && b->tint != JB_TINT_BLACK)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "%s: tint 0x%lx is above 0xFFFFFF", fn,
                            (unsigned long)b->tint);
    if (b->blend < JB_BLEND_NONE || b->blend > JB_BLEND_QUARTER)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "%s: blend %d is not a JB_BLEND_* mode",
                            fn, b->blend);
    /* The texels shown: (u, v), tw x th within the texture (0: to its
       edge). The origin is checked first, then the size against what is
       left, so nothing here can overflow. */
    if (t != NULL) {
        int tex_w = t->width > 0 ? t->width : 256 - t->u;
        int tex_h = t->height > 0 ? t->height : 256 - t->v;

        if (b->u < 0 || b->v < 0 || b->u >= tex_w || b->v >= tex_h || b->tw < 0 || b->th < 0 ||
            b->tw > tex_w - b->u || b->th > tex_h - b->v)
            return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                                "%s: texels (%d, %d) %d x %d are not within the texture's %d x %d",
                                fn, b->u, b->v, b->tw, b->th, tex_w, tex_h);
        u0 = b->u;
        v0 = b->v;
        tw = b->tw > 0 ? b->tw : tex_w - b->u;
        th = b->th > 0 ? b->th : tex_h - b->v;
    }
    r = begin(jb, fn, &d, NULL, JBI_GEOM_NO_MESH, b->depth_bias, 0);
    if (r != JB_OK)
        return r;
    d.notes = &notes;
    if (!jbi_geom_point(&d, b->position, &c)) {
        /* nearer than the near plane, beyond the far one, or far off
           screen: which, for the frame's statistics */
        jbi_stats_why(jb, notes);
        return JB_OK;
    }
    /* Pixels a world unit at its depth: the GTE path's SZ, the float
       path's unrounded depth (as its sorting and fog use). */
    depth = d.mode == JB_GEOMETRY_GTE ? (double)c.z : c.zf;
    k = (d.mode == JB_GEOMETRY_GTE ? (double)d.r.h : d.fh) * (double)d.scale / depth;
    hei = b->height > 0.0f ? (double)b->height : (double)b->width * (double)th / (double)tw;
    pw = (double)b->width * k;
    ph = hei * k;
    cx = (double)c.sx / 256.0;
    cy = (double)c.sy / 256.0;
    tint = b->tint == 0 ? JB_NEUTRAL : b->tint == JB_TINT_BLACK ? 0 : b->tint;
    if (jb->api->par_poison)
        poison_gte(&jb->api->scene.gte, 0x7f4a7c15u);
    tint = jbi_geom_fog(&jb->api->scene.gte, &d, tint, &c);
    /* Sorted by its centre's depth, or its sort point's (held within the
       planes, its position on the screen no matter); everything else by
       the centre. */
    bucket = b->sort_point != NULL ? jbi_geom_sort_bucket(&d, *b->sort_point, &otz)
                                   : jbi_geom_bucket(&d, &c, &otz);
    jbi_debug_begin(jb, JB_DEBUG_BILLBOARD, -1, b->depth_bias);
    memset(&tmpl, 0, sizeof tmpl);
    tmpl.otz = otz;
    tmpl.dflags = b->sort_point != NULL ? (uint8_t)JB_DEBUG_SORT_POINT : 0u;
    /* Depth export: the billboard's depth, the same at every corner. */
    tmpl.zexp = (int16_t)jb->api->draw_zexp;
    tmpl.sp.zq[0] = zq_of(&c);
    if (t != NULL) {
        tmpl.textured = 1;
        tmpl.tex = *t;
        tmpl.window = 1;
        tmpl.tw = jbi_record_window(t);
    }
    if (t != NULL && pw < 1e6 && ph < 1e6 && round64(pw) == tw && round64(ph) == th) {
        /* One texel a pixel: a rectangle, as crisp as a sprite. */
        tmpl.kind = JBI_REC_RECT;
        tmpl.u.rect.x = (int)round64(cx - (double)tw * 0.5);
        tmpl.u.rect.y = (int)round64(cy - (double)th * 0.5);
        tmpl.u.rect.w = tw;
        tmpl.u.rect.h = th;
        tmpl.u.rect.color = tint;
        tmpl.u.rect.blend = b->blend;
        tmpl.u.rect.raw = b->raw != 0;
        tmpl.u.rect.u = page_coord(t, u0, t->u);
        tmpl.u.rect.v = page_coord(t, v0, t->v);
        return jbi_frame_add_rect(jb, fn, bucket, &tmpl);
    }
    jbi_frame_size(jb, &fw, &fh);
    {
        /* Quads over the texels' rectangle, the corners at u0 and
           u0 + tw - 1 (v likewise): the GPU rounds an interpolated texel
           coordinate to the nearest, so a corner one further would let the
           last row and column sample the texel beyond the crop. Clipped to
           the frame (with a margin) before it becomes fixed point, so a
           billboard of any size shows the part in view, with its texel
           boundaries where they would be uncut (spans()). */
        span sx[MAX_SPANS], sy[MAX_SPANS];
        int cut = 0;
        int nx = spans(cx, pw * 0.5, (double)u0, (double)(u0 + tw - 1), -16.0, (double)fw + 16.0,
                       sx, &cut);
        int ny = spans(cy, ph * 0.5, (double)v0, (double)(v0 + th - 1), -16.0, (double)fh + 16.0,
                       sy, &cut);
        int i, ix, iy;

        /* For the frame's statistics: none of it in view, or cut to the
           frame's margin (spans()). */
        if (nx == 0 || ny == 0)
            jbi_stats_why(jb, JBI_GEOM_NOTE_OUTSIDE);
        else if (cut)
            jbi_stats_flag(jb, JB_DEBUG_CLIPPED);
        tmpl.kind = JBI_REC_POLY;
        tmpl.u.poly.gouraud = 0;
        tmpl.u.poly.blend = b->blend;
        tmpl.u.poly.raw = t != NULL && b->raw;
        for (iy = 0; iy < ny; iy++)
            for (ix = 0; ix < nx; ix++) {
                jbi_split_vertex q[4];

                for (i = 0; i < 4; i++) {
                    jbi_split_vertex *o = &q[i];
                    int right = i == 1 || i == 2, bottom = i >= 2;

                    memset(o, 0, sizeof *o);
                    o->qx = round64((right ? sx[ix].hi : sx[ix].lo) * 256.0);
                    o->qy = round64((bottom ? sy[iy].hi : sy[iy].lo) * 256.0);
                    o->x = (int)((o->qx + 128) >> 8);
                    o->y = (int)((o->qy + 128) >> 8);
                    o->z = c.z;
                    o->zq = zq_of(&c);
                    o->r = o->pr = (int)(tint & 0xff);
                    o->g = o->pg = (int)((tint >> 8) & 0xff);
                    o->b = o->pb = (int)((tint >> 16) & 0xff);
                    if (t != NULL) {
                        o->u = o->pu =
                            page_coord(t, (int)round64(right ? sx[ix].tb : sx[ix].ta), t->u);
                        o->v = o->pv =
                            page_coord(t, (int)round64(bottom ? sy[iy].tb : sy[iy].ta), t->v);
                    }
                }
                r = jbi_frame_add_poly(jb, fn, bucket, &tmpl, q, 4);
                if (r != JB_OK)
                    return r;
            }
        return JB_OK;
    }
}

/* Each billboard is counted for the frame's statistics (api.h): one
   item. */
jb_result JB_CALL jb_draw_billboard(jb_context *jb, const jb_billboard *b)
{
    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    jbi_stats_draw_begin(jb, JB_DEBUG_BILLBOARD);
    return jbi_stats_draw_end(jb, draw_billboard(jb, b));
}

/* ------------------------------------------------------------------------ */
/* 3D lines */

static jb_result draw_line3d(jb_context *jb, const jb_line3d *line)
{
    static const char fn[] = "jb_draw_line3d";
    jbi_geom_draw d;
    jbi_geom_vertex e[2];
    jbi_split_vertex a, b;
    jbi_record tmpl;
    jb_result r;
    int32_t otz;
    int bucket;
    unsigned notes = 0;

    if (line == NULL)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "%s: line is NULL", fn);
    if (!jbi_frame_active(jb))
        return not_in_frame(jb, fn);
    if (!finite3(line->a) || !finite3(line->b) || !finite(line->depth_bias))
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                            "%s: a position or depth_bias is not finite", fn);
    if (line->color_a > 0xffffffu || line->color_b > 0xffffffu)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                            "%s: color_a 0x%lx or color_b 0x%lx is above 0xFFFFFF", fn,
                            (unsigned long)line->color_a, (unsigned long)line->color_b);
    if (line->blend < JB_BLEND_NONE || line->blend > JB_BLEND_QUARTER)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "%s: blend %d is not a JB_BLEND_* mode",
                            fn, line->blend);
    r = begin(jb, fn, &d, NULL, JBI_GEOM_NO_MESH, line->depth_bias, 0);
    if (r != JB_OK)
        return r;
    d.notes = &notes;
    if (jb->api->par_poison)
        poison_gte(&jb->api->scene.gte, 0x2545f491u);
    if (!jbi_geom_segment(&jb->api->scene.gte, &d, line->a, line->b, line->color_a,
                          line->color_b, e, &bucket, &otz)) {
        jbi_stats_why(jb, notes); /* which plane, for the frame's statistics */
        return JB_OK;
    }
    jbi_debug_begin(jb, JB_DEBUG_LINE3D, -1, line->depth_bias);
    split_vertex(&e[0], NULL, &a);
    split_vertex(&e[1], NULL, &b);
    memset(&tmpl, 0, sizeof tmpl);
    tmpl.zexp = (int16_t)jb->api->draw_zexp;
    tmpl.otz = otz;
    /* For debug IDs: cut at a plane (near, far, the guard band), or by the
       splitter to the frame, as a mesh face's clipped path cuts it. */
    tmpl.dflags = (notes & JBI_GEOM_NOTE_CUT) || !jbi_split_line_fits(&a, &b)
                      ? (uint8_t)JB_DEBUG_CLIPPED
                      : 0u;
    tmpl.kind = JBI_REC_LINE;
    tmpl.u.line.gouraud = e[0].color != e[1].color;
    tmpl.u.line.blend = line->blend;
    return jbi_frame_add_line(jb, fn, bucket, &tmpl, &a, &b);
}

/* Each 3D line is counted for the frame's statistics (api.h): one item. */
jb_result JB_CALL jb_draw_line3d(jb_context *jb, const jb_line3d *line)
{
    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    jbi_stats_draw_begin(jb, JB_DEBUG_LINE3D);
    return jbi_stats_draw_end(jb, draw_line3d(jb, line));
}

/* ------------------------------------------------------------------------ */
/* The projection (jb_frame_projection) */

/* The perspective matrix of jb_projection: view space to clip space, the
   half pixel in its third column, depth -1..1 (zo 0) or 0..1 (zo 1).
   Each element is computed in double, then rounded to float; 0 when the
   float matrix is not the projection a host can use (jb_frame_projection
   refuses it): an element not finite, the x or y scale moving a point
   more than JBI_PROJ_PIXEL frame pixels anywhere across the frame (a
   subnormal or zero scale), or the near and far planes not mapped to
   window depths 0 and 1 within JBI_PROJ_DEPTH (planes so close that the
   depth terms cancel). */
#define JBI_PROJ_PIXEL (1.0 / 256.0)
#define JBI_PROJ_DEPTH (1.0 / 4096.0)

static double abs_d(double x)
{
    return x < 0.0 ? -x : x;
}

/* The window depth the float m[10], m[14] give view depth d. */
static double window_depth(const jb_mat4 *m, int zo, double d)
{
    double z = (double)m->m[14] / d - (double)m->m[10];

    return zo ? z : 0.5 * z + 0.5;
}

/* Whether float x stands for exact within JBI_PROJ_PIXEL over extent
   pixels (its relative error times the extent). */
static int scale_holds(float x, double exact, double extent)
{
    return x != 0.0f && abs_d(((double)x - exact) / exact) * extent <= JBI_PROJ_PIXEL;
}

static int clip_matrix(const jb_projection *p, int zo, jb_mat4 *m)
{
    double n = p->clip_near, f = p->clip_far;
    double sx = 2.0 * p->h / (double)p->width, sy = 2.0 * p->h / (double)p->height;
    int i;

    memset(m, 0, sizeof *m);
    m->m[0] = (float)sx;
    m->m[5] = (float)sy;
    /* x: (2 center_x / width - 1) + 2 pixel_offset / frame_width at w 1,
       times w = -z; center_x is width / 2. y likewise, up. */
    m->m[8] = (float)(-2.0 * p->pixel_offset / (double)p->frame_width);
    m->m[9] = (float)(2.0 * p->pixel_offset / (double)p->frame_height);
    m->m[10] = (float)(zo ? -f / (f - n) : -(f + n) / (f - n));
    m->m[11] = -1.0f;
    m->m[14] = (float)(zo ? -f * n / (f - n) : -2.0 * f * n / (f - n));
    for (i = 0; i < 16; i++)
        if (!(m->m[i] - m->m[i] == 0.0f))
            return 0;
    /* x_ndc is m[0] x / d: a relative error e moves a point by e x its
       distance from the centre, at most the frame's size (and the guard
       band beyond it) in frame pixels. */
    if (!scale_holds(m->m[0], sx, 2.0 * (double)p->frame_width) ||
        !scale_holds(m->m[5], sy, 2.0 * (double)p->frame_height))
        return 0;
    return m->m[14] != 0.0f && abs_d(window_depth(m, zo, n)) <= JBI_PROJ_DEPTH &&
           abs_d(window_depth(m, zo, f) - 1.0) <= JBI_PROJ_DEPTH;
}

jb_result JB_CALL jb_frame_projection(const jb_context *jb, jb_projection *out)
{
    jbi_geom_view v;
    int w, h, gte;

    if (out != NULL)
        memset(out, 0, sizeof *out);
    if (jb == NULL || out == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    /* The camera's part of the set-up a 3D draw made now would have
       (jbi_geom_begin): no model matrix, lights or fog, which refuse a
       draw but play no part in where it lands; no detail formatted. */
    jb_frame_size(jb, &w, &h);
    if (jbi_geom_view_setup(&v, &jb->api->scene, w, h, NULL, NULL, 0) != JB_OK)
        return JB_ERROR_INVALID_ARGUMENT;
    gte = v.mode == JB_GEOMETRY_GTE;
    out->view = jb->api->scene.view;
    out->camera = jb->api->scene.camera;
    out->geometry = v.mode;
    out->width = w;
    out->height = h;
    out->scale = jbi_scale(jb);
    out->frame_width = w * out->scale;
    out->frame_height = h * out->scale;
    out->subpixel = out->scale > 1 && jb->api->precise_vertices;
    /* The focal length each path's planes and positions use (pipeline.c,
       focal()); the centre its OFX and OFY, and fofx, fofy. */
    out->h = gte ? (double)v.h : v.fh;
    out->center_x = (double)v.fofx;
    out->center_y = (double)v.fofy;
    out->pixel_offset = 0.5;
    out->gte_scale = (double)v.scale;
    out->clip_near = (gte ? v.near_f : (double)v.fnear) / out->gte_scale;
    out->clip_far = (gte ? v.far_f : (double)v.ffar) / out->gte_scale;
    /* A camera the draws take whose projection float cannot hold (a
       field of view so narrow that h x 2 / width overflows, an h so small
       that it rounds to 0, planes so close that the depth terms overflow,
       a near plane that underflowed to 0 in the GTE units of a far one). */
    if (!(out->clip_near > 0.0 && out->clip_far > out->clip_near && out->clip_far < 1e300) ||
        !clip_matrix(out, 0, &out->proj) || !clip_matrix(out, 1, &out->proj_zo)) {
        memset(out, 0, sizeof *out);
        return JB_ERROR_UNSUPPORTED;
    }
    return JB_OK;
}
