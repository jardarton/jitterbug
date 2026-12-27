/*
 * Omit hidden rows of triangles in a scaled pass with no texture
 * dependencies. Walk the commands backwards, marking one bit per
 * sample that a later draw replaces unconditionally. Colour, mask
 * and any exported depth must all be replaced. The forward pass
 * keeps its draw order and its original horizontal span endpoints,
 * including the anchors of perspective and depth interpolation.
 */
#include <string.h>

#include "raster/edge.h"
#include "soft/soft_state.h"

/* keep_low has already saved the entire pass, including a possible
   hidden prefix. Find the largest contiguous unused part of either
   bank. Leave the bank with any saved repeat images alone. */
static unsigned char *scratch(const jbi_soft *s, size_t *space)
{
    int left = JBI_SOFT_RING - s->scaled->low.kept;
    int pos = (s->head + s->queued) & (JBI_SOFT_RING - 1);
    int reserved = -1;
    unsigned char *best = NULL;

    for (int i = 0; i < JBI_SOFT_REPEATS; ++i)
        if (s->cache.entry[i].saved)
            reserved = s->cache.bank;
    *space = 0;
    while (left) {
        int count = JBI_SOFT_QUEUE_MAX - pos % JBI_SOFT_QUEUE_MAX;

        if (count > left)
            count = left;
        if (pos / JBI_SOFT_QUEUE_MAX != reserved && (size_t)count * sizeof(jbi_prim) > *space) {
            *space = (size_t)count * sizeof(jbi_prim);
            best = (unsigned char *)jbi_soft_entry(s, pos);
        }
        left -= count;
        pos = (pos + count) & (JBI_SOFT_RING - 1);
    }
    return best;
}

/* Classify each distinct bound palette once. keep_low assigned slots
   in this run in multiples of 16, sharing only identical palettes of
   the same size. A live palette or direct texture proves nothing. */
static int replaces(const jbi_soft *s, const jbi_prim *p, int index, uint8_t *classes)
{
    enum { HOLES = 1, MASKED, SOLID };
    int semi = (p->flags & JBI_F_SEMI) != 0;

    if (p->check_mask || (s->hires.zplane && (!(p->flags & JBI_F_DEPTH) || p->zmode < JBI_Z_FRONT ||
                                              p->zmode > JBI_Z_VERTS)))
        return 0;
    if (!(p->flags & JBI_F_TEXTURED))
        return !semi;
    if (!p->tex.clut || (p->depth != 4 && p->depth != 8))
        return 0;
    int slot = s->scaled->slot[index & (JBI_SOFT_RING - 1)] % JBI_SOFT_COLOURS / 16;

    if (!classes[slot]) {
        int holes = 0, any = 0;

        for (int i = 0; i < 1 << p->depth; ++i) {
            holes |= p->tex.clut[i] == 0;
            any |= p->tex.clut[i];
        }
        classes[slot] = holes ? HOLES : (any & 0x8000) ? MASKED : SOLID;
    }
    return classes[slot] == SOLID || (!semi && classes[slot] == MASKED);
}

/* Access the borrowed storage only as bytes. A nonzero return means
   at least one of the tested samples could still be visible. */
static inline uint64_t test_word(unsigned char *p, uint64_t mask, int mark)
{
    uint64_t old;

    memcpy(&old, p, sizeof old);
    if (mark) {
        uint64_t all = old | mask;

        memcpy(p, &all, sizeof all);
    }
    return mask & ~old;
}

static inline int test_span(unsigned char *row, int l, int end, int mark)
{
    int first = l >> 6, last = (end - 1) >> 6;
    uint64_t a = UINT64_MAX << (l & 63);
    uint64_t b = UINT64_MAX >> (63 - ((end - 1) & 63));

    if (first == last)
        return test_word(row + first * 8, a & b, mark) != 0;
    uint64_t any = test_word(row + first * 8, a, mark) | test_word(row + last * 8, b, mark);

    for (int i = first + 1; i < last; ++i)
        any |= test_word(row + i * 8, UINT64_MAX, mark);
    return any != 0;
}

static jbi_visible_rows visible(const jbi_htri_rec *r, unsigned char *bits, int stride, int x0,
                                int y0, int mark)
{
    jbi_hedges edges = jbi_htri_edges(r);
    int first = r->d.y1 + 1, last = -1;
    jbi_visible_rows rows = {0, -1};

    for (int y = r->d.y0; y <= r->d.y1; ++y) {
        int l, end;

        jbi_htri_span(r, &edges, y * 256, &l, &end);
        if (l >= end || !test_span(bits + (y - y0) * stride, l - x0, end - x0, mark))
            continue;
        if (y < first)
            first = y;
        last = y;
        if (!mark) {
            /* With no bits to set, stop at the first visible row
               from either end. Interior rows will be drawn anyway. */
            for (int j = r->d.y1; j > y; --j) {
                jbi_htri_span(r, &edges, j * 256, &l, &end);
                if (l < end && test_span(bits + (j - y0) * stride, l - x0, end - x0, 0)) {
                    last = j;
                    break;
                }
            }
            break;
        }
    }
    if (last >= first) {
        rows.top = (int16_t)(first / r->n);
        rows.bottom = (int16_t)(last / r->n);
    }
    return rows;
}

const unsigned char *jbi_soft_visibility(const jbi_soft *s, int start, int count)
{
    const jbi_low_history *h = &s->scaled->low;
    const jbi_draw_box *box = &h->run[h->runs - 1].box;
    int n = s->scale, x0 = box->x0 * n, y0 = box->y0 * n;
    int stride = ((box->x1 * n - x0 + 63) >> 6) * 8;
    size_t bytes = (size_t)stride * (box->y1 * n - y0);
    size_t header = (size_t)count * sizeof(jbi_visible_rows), space;
    unsigned char *table = scratch(s, &space), *bits;
    uint8_t classes[JBI_SOFT_COLOURS / 16] = {0};

    if (header + bytes > space)
        return NULL;
    bits = table + header;
    memset(bits, 0, bytes);
    for (int i = count - 1; i >= 0; --i) {
        const jbi_prim *p = jbi_soft_entry(s, start + i);
        jbi_htri_rec r;
        jbi_visible_rows rows = {0, -1};

        if (p->kind != JBI_PRIM_TRI)
            continue;
        if (jbi_htri_shape(&r, p, n))
            rows = visible(&r, bits, stride, x0, y0, replaces(s, p, start + i, classes));
        memcpy(table + (size_t)i * sizeof rows, &rows, sizeof rows);
    }
    return table;
}
