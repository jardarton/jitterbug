/*
 * The bounds of a run of draws, and whether one draw or a pair
 * of triangles covers the whole box in a pass. The caller rules
 * out texture dependencies, transparent texels and blending.
 */
#ifndef JBI_RASTER_COVER_H
#define JBI_RASTER_COVER_H

#include "raster/setup.h"

typedef struct {
    int x0, y0, x1, y1; /* every write in [x0,x1) x [y0,y1) */
} jbi_draw_box;

/* Use the clip window for ordinary primitives. A wrapping fill
   makes its run ineligible (a bound beyond the VRAM). A draw
   spanning fewer than all the rows already included cannot
   possibly cover the final box. */
static inline int jbi_box_include(jbi_draw_box *box, const jbi_prim *p, int first)
{
    int l = p->clip_x0, r = p->clip_x1 + 1, t = p->clip_y0, b = p->clip_y1 + 1;

    if (p->kind == JBI_PRIM_FILL) {
        l = p->u.fill.x;
        t = p->u.fill.y;
        r = l + p->u.fill.w;
        b = t + p->u.fill.h;
    }
    if (first || l < box->x0)
        box->x0 = l;
    if (first || t < box->y0)
        box->y0 = t;
    if (first || r > box->x1)
        box->x1 = r;
    if (first || b > box->y1)
        box->y1 = b;
    return p->row0 <= box->y0 && p->row1 + 1 >= box->y1;
}

static inline int jbi_box_inside(const jbi_draw_box *box)
{
    return box->x0 >= 0 && box->y0 >= 0 && box->x1 <= JBI_VRAM_W && box->y1 <= JBI_VRAM_H &&
           box->x0 < box->x1 && box->y0 < box->y1;
}

/* The whole window is a conservative bound, even across a wrap
   of the incoming coordinates: offset <= (u & mask) | offset
   <= mask | offset. Leave wrapping pages to the ordinary path. */
static inline int jbi_direct_box(jbi_draw_box *box, const jbi_tex_source *t)
{
    if ((t->or_x | t->or_y) > 255 || (unsigned)t->tpx >= JBI_VRAM_W ||
        (unsigned)t->tpy >= JBI_VRAM_H)
        return 0;
    box->x0 = t->tpx + (int)t->or_x;
    box->y0 = t->tpy + (int)t->or_y;
    box->x1 = t->tpx + (int)((t->and_x & 255) | t->or_x) + 1;
    box->y1 = t->tpy + (int)((t->and_y & 255) | t->or_y) + 1;
    return jbi_box_inside(box);
}

typedef struct {
    int x, y;
} jbi_corner;

static inline jbi_corner jbi_corner_at(const jbi_prim *p, int i, int n)
{
    const jbi_vertex *v = &p->u.tri.v[i];
    jbi_corner c = {n == 1 ? v->x * 256 : p->u.tri.qx[i] * n,
                    n == 1 ? v->y * 256 : p->u.tri.qy[i] * n};

    return c;
}

static inline int64_t jbi_side(jbi_corner a, jbi_corner b, jbi_corner c)
{
    return (int64_t)(b.x - a.x) * (c.y - a.y) - (int64_t)(b.y - a.y) * (c.x - a.x);
}

/* Orient an edge so the triangle is on its positive side. The
   minimum over the rectangle is attained at the corner selected
   by the signs of dx and dy. At equality the top and left edges
   own the sample, as in the row walks (ceil, right excluded). */
static inline int jbi_edge_covers(jbi_corner a, jbi_corner b, int positive, const jbi_draw_box *box,
                                  int n)
{
    int dx = positive ? b.x - a.x : a.x - b.x;
    int dy = positive ? b.y - a.y : a.y - b.y;
    int x = dy > 0 ? box->x1 * n - 1 : box->x0 * n;
    int y = dx < 0 ? box->y1 * n - 1 : box->y0 * n;
    int64_t d = (int64_t)dx * (y * 256 - a.y) - (int64_t)dy * (x * 256 - a.x);

    return d > 0 || (d == 0 && (dy < 0 || (dy == 0 && dx > 0)));
}

/* A possible replacement. Exclude mask tests and missing depth
   writes. Check the record builders' vertex limits before testing
   edges. A texture still needs a separate opacity check. */
static inline int jbi_can_cover(const jbi_prim *p, const jbi_draw_box *box, int n, int depth)
{
    if (p->kind == JBI_PRIM_FILL)
        return p->u.fill.x <= box->x0 && p->u.fill.y <= box->y0 &&
               p->u.fill.x + p->u.fill.w >= box->x1 && p->u.fill.y + p->u.fill.h >= box->y1;
    if (p->check_mask || p->row0 > box->y0 || p->row1 + 1 < box->y1 || p->clip_x0 > box->x0 ||
        p->clip_x1 + 1 < box->x1 || p->clip_y0 > box->y0 || p->clip_y1 + 1 < box->y1 ||
        (depth &&
         (!(p->flags & JBI_F_DEPTH) || p->zmode < JBI_Z_FRONT || p->zmode > JBI_Z_VERTS)) ||
        ((p->flags & (JBI_F_TEXTURED | JBI_F_SEMI)) == JBI_F_SEMI))
        return 0;
    if (p->kind == JBI_PRIM_RECT)
        return p->u.rect.x <= box->x0 && p->u.rect.y <= box->y0 &&
               p->u.rect.x + p->u.rect.w >= box->x1 && p->u.rect.y + p->u.rect.h >= box->y1;
    if (p->kind != JBI_PRIM_TRI || (p->flags & (n == 1 ? JBI_F_NO_1X : JBI_F_NO_SCALED)))
        return 0;
    const jbi_vertex *v = p->u.tri.v;

    return !jbi_too_far(v, v + 1) && !jbi_too_far(v + 1, v + 2) && !jbi_too_far(v + 2, v);
}

/* The decoder emits a quad as (0,1,2), (1,2,3). Check the shared
   endpoints at the pass's precision and the two opposite vertices
   on opposite sides. Every sample inside the four remaining edges
   is then in at least one triangle, including on the diagonal. */
static inline int jbi_quad_covers(const jbi_prim *p, const jbi_prim *q, const jbi_draw_box *box,
                                  int n)
{
    jbi_corner a = jbi_corner_at(p, 0, n), b = jbi_corner_at(p, 1, n);
    jbi_corner c = jbi_corner_at(p, 2, n), d = jbi_corner_at(q, 2, n);
    jbi_corner u = jbi_corner_at(q, 0, n), v = jbi_corner_at(q, 1, n);
    int64_t s = jbi_side(b, c, a), t = jbi_side(b, c, d);

    if (b.x != u.x || b.y != u.y || c.x != v.x || c.y != v.y || !s || !t || (s > 0) == (t > 0))
        return 0;
    return jbi_edge_covers(a, b, s > 0, box, n) && jbi_edge_covers(c, a, s > 0, box, n) &&
           jbi_edge_covers(c, d, t > 0, box, n) && jbi_edge_covers(d, b, t > 0, box, n);
}

static inline int jbi_one_covers(const jbi_prim *p, const jbi_draw_box *box, int n)
{
    if (p->kind != JBI_PRIM_TRI)
        return 1;
    jbi_corner a = jbi_corner_at(p, 0, n), b = jbi_corner_at(p, 1, n);
    jbi_corner c = jbi_corner_at(p, 2, n);
    int64_t s = jbi_side(a, b, c);

    return s && jbi_edge_covers(a, b, s > 0, box, n) && jbi_edge_covers(b, c, s > 0, box, n) &&
           jbi_edge_covers(c, a, s > 0, box, n);
}

/* One primitive, or two consecutive triangles. No earlier write
   inside the box can be visible through an opaque replacement. */
static inline int jbi_cover_count(const jbi_prim *p, const jbi_prim *q, const jbi_draw_box *box,
                                  int n, int depth)
{
    if (!jbi_can_cover(q, box, n, depth))
        return 0;
    if (jbi_one_covers(q, box, n))
        return 1;
    if (p && p->kind == JBI_PRIM_TRI && jbi_can_cover(p, box, n, depth) &&
        jbi_quad_covers(p, q, box, n))
        return 2;
    return 0;
}
#endif
