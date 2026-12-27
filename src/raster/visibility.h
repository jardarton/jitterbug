/*
 * Omit hidden rows of triangles in a scaled pass with no texture
 * dependencies. Walk the commands backwards, marking one bit per
 * sample that a later draw replaces unconditionally. Colour, mask
 * and any exported depth must all be replaced. The forward pass
 * keeps its draw order and its original horizontal span endpoints,
 * including the anchors of perspective and depth interpolation.
 */
#ifndef JBI_RASTER_VISIBILITY_H
#define JBI_RASTER_VISIBILITY_H

#include <string.h>

#include "raster/defer.h"
#include "raster/edge.h"

/* Inclusive, bottom < 0 for an entirely hidden triangle. */
typedef struct {
    int16_t top, bottom;
} jbi_visible_rows;

typedef struct {
    unsigned char *bits;
    int x0, y0, stride;
} jbi_visibility;

/* Use the caller's spare storage. The row table precedes a bitmap
   of the scaled clip window, rounded up to whole words per row.
   Leave a spare word for an unaligned access on the final row. */
static inline int jbi_visibility_init(jbi_visibility *v, const jbi_draw_box *box, int n, int count,
                                      unsigned char *table, size_t space)
{
    int stride = (((box->x1 - box->x0) * n + 63) >> 6) * 8;
    size_t bytes = (size_t)stride * ((box->y1 - box->y0) * n);
    size_t header = (size_t)count * sizeof(jbi_visible_rows);

    if (header + bytes + 8 > space)
        return 0;
    v->bits = table + header;
    v->x0 = box->x0 * n;
    v->y0 = box->y0 * n;
    v->stride = stride;
    memset(v->bits, 0, bytes + 8);
    return 1;
}

/* Access the borrowed storage only as bytes. A nonzero return means
   at least one of the tested samples could still be visible. */
static inline int jbi_visible_word(unsigned char *p, uint64_t mask, int mark)
{
    uint64_t old, all;

    memcpy(&old, p, sizeof old);
    all = old | mask;
    if (mark)
        memcpy(p, &all, sizeof all);
    return all != old;
}

static inline int jbi_visible_span(unsigned char *row, int l, int end, int mark)
{
    /* At most seven leading bits in the first byte. On our
       little-endian hosts a short span then fits in one word,
       even across an aligned word boundary. The mask leaves
       neighbouring bytes (including the next row) untouched. */
    if (end - l <= 57) {
        uint64_t mask = ((UINT64_C(1) << (end - l)) - 1) << (l & 7);

        return jbi_visible_word(row + (l >> 3), mask, mark);
    }
    int first = l >> 6, last = (end - 1) >> 6;
    uint64_t a = UINT64_MAX << (l & 63);
    uint64_t b = UINT64_MAX >> (63 - ((end - 1) & 63));

    if (first == last)
        return jbi_visible_word(row + first * 8, a & b, mark);
    int any =
        jbi_visible_word(row + first * 8, a, mark) | jbi_visible_word(row + last * 8, b, mark);

    for (int i = first + 1; i < last; ++i)
        any |= jbi_visible_word(row + i * 8, UINT64_MAX, mark);
    return any != 0;
}

/* The same ceiling as jbi_hedge_column, relative to column x0.
   Step in unsigned arithmetic. The position at each sampled row
   fits in a signed word, even when a full row's step along an
   almost horizontal edge would overflow it. */
static inline uint64_t jbi_visible_start(int ax, int ay, int64_t step, int y, int x0)
{
    uint64_t unit = UINT64_C(1) << JBI_HEDGE_BITS;

    return (uint64_t)(ax - x0 * 256) * unit + (uint64_t)(y * 256 - ay) * (uint64_t)step +
           unit * 256 - 1;
}

/* The bits in [l, e), including the empty span. With both ends
   in 0..63 two table reads replace two variable shifts per row. */
static inline uint64_t jbi_visible_mask(int l, int e)
{
#define BITS(x)                                                                                    \
    UINT64_C(1) << (x), UINT64_C(2) << (x), UINT64_C(4) << (x), UINT64_C(8) << (x),               \
        UINT64_C(16) << (x), UINT64_C(32) << (x), UINT64_C(64) << (x), UINT64_C(128) << (x)
    static const uint64_t bit[64] = {
        BITS(0), BITS(8), BITS(16), BITS(24), BITS(32), BITS(40), BITS(48), BITS(56),
    };
#undef BITS

    return bit[e] - bit[l];
}

/* Mark every covered sample. Above and below the middle vertex
   each edge advances by one constant increment per row. */
static inline jbi_visible_rows jbi_visible_mark(const jbi_htri_rec *r, const jbi_visibility *v,
                                                const jbi_hedges *edges)
{
    int top = r->d.y0, end = r->d.y1 + 1, first = end, last = -1;
    int mid = r->my > 0 ? (r->my + 255) / 256 : 0;
    int lo = r->d.x0 - v->x0, hi = r->d.x1 + 1 - v->x0;
    /* Can one word hold both edge columns before clipping? Test
       ceil(x / 256) at the three vertices relative to its start.
       Every edge lies between its endpoints, and the clipped bounds
       lo and hi are inside the same interval (htri_shape). */
    int offset = lo & ~7;
    int origin = (v->x0 + offset) * 256 - 255;
    int narrow = (unsigned)((r->tx - origin) | (r->mx - origin) | (r->bx - origin)) < 64 * 256;
    int x0 = v->x0 + (narrow ? offset : 0);

    mid = mid < top ? top : mid > end ? end : mid;
    for (int part = 0; part < 2; ++part) {
        int y = part ? mid : top, stop = part ? end : mid;
        int x = part ? r->mx : r->tx, yq = part ? r->my : r->ty;
        int64_t step = part ? edges->mb : edges->tm;

        if (y >= stop)
            continue;
        uint64_t a = jbi_visible_start(r->tx, r->ty, edges->tb, y, x0);
        uint64_t b = jbi_visible_start(x, yq, step, y, x0);
        uint64_t da = (uint64_t)edges->tb * 256, db = (uint64_t)step * 256;
        unsigned char *row = v->bits + (y - v->y0) * v->stride;

        if (r->cross < 0) {
            uint64_t temp = a;

            a = b;
            b = temp;
            temp = da;
            da = db;
            db = temp;
        }
        if (narrow) {
            uint64_t clip = jbi_visible_mask(lo - offset, hi - offset);

            for (; y < stop; ++y, row += v->stride, a += da, b += db) {
                int l = (int)(a >> (JBI_HEDGE_BITS + 8));
                int e = (int)(b >> (JBI_HEDGE_BITS + 8));
                uint64_t mask = jbi_visible_mask(l, e) & clip;

                if (jbi_visible_word(row + (offset >> 3), mask, 1)) {
                    first = y < first ? y : first;
                    last = y;
                }
            }
            continue;
        }
        for (; y < stop; ++y, row += v->stride, a += da, b += db) {
            int l = (int)jbi_w_sar64(jbi_w_from_u64(a), JBI_HEDGE_BITS + 8);
            int e = (int)jbi_w_sar64(jbi_w_from_u64(b), JBI_HEDGE_BITS + 8);

            l = l < lo ? lo : l;
            e = e > hi ? hi : e;
            if (l < e && jbi_visible_span(row, l, e, 1)) {
                first = y < first ? y : first;
                last = y;
            }
        }
    }
    jbi_visible_rows rows = {(int16_t)(last < 0 ? 0 : first), (int16_t)last};

    return rows;
}

static inline int jbi_visible_row(const jbi_htri_rec *r, const jbi_visibility *v,
                                  const jbi_hedges *edges, int y)
{
    int l, end;

    jbi_htri_span(r, edges, y * 256, &l, &end);
    return l < end &&
           jbi_visible_span(v->bits + (y - v->y0) * v->stride, l - v->x0, end - v->x0, 0);
}

static inline jbi_visible_rows jbi_visible_edges(const jbi_htri_rec *r, const jbi_visibility *v,
                                                 const jbi_hedges *edges, int mark)
{
    jbi_visible_rows rows = {0, -1};

    if (mark)
        return jbi_visible_mark(r, v, edges);
    /* With no bits to set, stop at the first visible row from
       either end. Interior rows will be drawn anyway. */
    for (int y = r->d.y0; y <= r->d.y1; ++y)
        if (jbi_visible_row(r, v, edges, y)) {
            int last = r->d.y1;

            while (last > y && !jbi_visible_row(r, v, edges, last))
                --last;
            rows.top = (int16_t)y;
            rows.bottom = (int16_t)last;
            break;
        }
    return rows;
}

static inline jbi_visible_rows jbi_visible_triangle(const jbi_htri_rec *r, const jbi_visibility *v,
                                                    int mark)
{
    jbi_hedges edges = jbi_htri_edges(r);

    return jbi_visible_edges(r, v, &edges, mark);
}

#endif
