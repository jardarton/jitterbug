/* Exact triangle edge columns from a slope calculated once per edge.
   Vertices are ordered by y. A horizontal edge is never selected. */
#ifndef JBI_RASTER_EDGE_H
#define JBI_RASTER_EDGE_H

#include "raster/setup.h"
#include "raster/wide.h"

enum { JBI_EDGE_BITS = 18, JBI_HEDGE_BITS = 38 };

/* At 1x the first column is ceil(ax + (y - ay) dx / dy). Round
   dx / dy down, subtracting dy - 1 before a negative division.
   At any row on this edge the result before the ceiling is low by
   less than dy / 2^18 < 1 / dy, since dy <= 511. The exact value is
   either integral or at least 1 / dy above an integer, so the ceiling
   is unchanged. |dx| <= 1023 and |x| <= 2048 (setup.c). */
static inline int jbi_edge_step(int dx, int dy)
{
    int num = dx * (1 << JBI_EDGE_BITS);

    return dy ? (num - (dx < 0 ? dy - 1 : 0)) / dy : 0;
}

static inline int jbi_edge_column(int ax, int ay, int step, int y)
{
    int unit = 1 << JBI_EDGE_BITS;
    int v = ax * unit + (y - ay) * step;

    return (int)jbi_w_sar64(v + unit - 1, JBI_EDGE_BITS);
}

typedef struct {
    int tb, tm, mb;
} jbi_edges;

static inline jbi_edges jbi_tri_edges(const jbi_tri_rec *r)
{
    jbi_edges e = {jbi_edge_step(r->bx - r->tx, r->by - r->ty),
                   jbi_edge_step(r->mx - r->tx, r->my - r->ty),
                   jbi_edge_step(r->bx - r->mx, r->by - r->my)};
    return e;
}

static inline void jbi_tri_span(const jbi_tri_rec *r, const jbi_edges *e, int y, int *l, int *end)
{
    int xl = jbi_edge_column(r->tx, r->ty, e->tb, y);
    int xr = y < r->my ? jbi_edge_column(r->tx, r->ty, e->tm, y)
                       : jbi_edge_column(r->mx, r->my, e->mb, y);

    if (r->cross < 0) {
        int tmp = xl;
        xl = xr;
        xr = tmp;
    }
    *l = xl < r->d.x0 ? r->d.x0 : xl;
    *end = xr > r->d.x1 + 1 ? r->d.x1 + 1 : xr;
}

/* Scaled vertices and yq are in 1/256 scaled pixels. For scale n
   both differences are multiples of n, so the exact edge position
   in these units has denominator at most dy / n <= 131392. The
   error is less than dy / 2^38 <= 8 * 131392 / 2^38 < 1 / 131392.
   Dividing by 256 before the ceiling still cannot cross a boundary.
   |dx| <= 8 * 262464 and |ax| <= 8 * (2^19 + 288), so the numerator
   and the products at rows on the edge fit in signed 64 bits. */
static inline int64_t jbi_hedge_step(int dx, int dy)
{
    int64_t num = dx * ((int64_t)1 << JBI_HEDGE_BITS);

    _Static_assert(JBI_MAX_SCALE <= 8, "scaled edge precision");
    return dy ? (num - (dx < 0 ? dy - 1 : 0)) / dy : 0;
}

static inline int jbi_hedge_column(int ax, int ay, int64_t step, int64_t yq)
{
    int64_t unit = (int64_t)1 << JBI_HEDGE_BITS;
    int64_t v = ax * unit + (yq - ay) * step;

    return (int)jbi_w_sar64(v + 256 * unit - 1, JBI_HEDGE_BITS + 8);
}

/* The same row bounds for rasterisation and copying a previously
   shaded span. A horizontal edge has no rows. */
typedef struct {
    int64_t tb, tm, mb;
} jbi_hedges;

static inline jbi_hedges jbi_htri_edges(const jbi_htri_rec *r)
{
    jbi_hedges e = {jbi_hedge_step(r->bx - r->tx, r->by - r->ty),
                    jbi_hedge_step(r->mx - r->tx, r->my - r->ty),
                    jbi_hedge_step(r->bx - r->mx, r->by - r->my)};
    return e;
}

static inline void jbi_htri_span(const jbi_htri_rec *r, const jbi_hedges *e, int64_t yq, int *l,
                                 int *end)
{
    int xl = jbi_hedge_column(r->tx, r->ty, e->tb, yq);
    int xr = yq < r->my ? jbi_hedge_column(r->tx, r->ty, e->tm, yq)
                         : jbi_hedge_column(r->mx, r->my, e->mb, yq);

    if (r->cross < 0) {
        int tmp = xl;
        xl = xr;
        xr = tmp;
    }
    *l = xl < r->d.x0 ? r->d.x0 : xl;
    *end = xr > r->d.x1 + 1 ? r->d.x1 + 1 : xr;
}

#endif
