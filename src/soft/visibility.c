/* The scaled pass's visibility table in the unused command ring. */
#include "raster/visibility.h"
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

/* The bitmap holds just this job's bands, consecutively from the
   band starting at first. Adjust its origin between bands so the
   edge walk always uses the triangle's original scaled coordinates. */
static jbi_visible_rows visible_bands(jbi_htri_rec *r, jbi_visibility *v, const jbi_rows *rs,
                                      int first, int mark)
{
    jbi_visible_rows rows = {0, -1};
    int y = jbi_rows_next(rs, r->d.y0), last = r->d.y1;
    int size = 1 << rs->shift, step = rs->count * size;
    int base = y & ~(size - 1);

    if (y > last)
        return rows;
    jbi_hedges edges = jbi_htri_edges(r);

    v->y0 = base - (base - first) / step * size;
    for (; y <= last; base += step, y = base) {
        r->d.y0 = y;
        r->d.y1 = base + size - 1 < last ? base + size - 1 : last;
        jbi_visible_rows part = jbi_visible_edges(r, v, &edges, mark);

        if (part.bottom >= 0) {
            if (rows.bottom < 0)
                rows.top = part.top;
            rows.bottom = part.bottom;
        }
        v->y0 += step - size;
    }
    return rows;
}

const unsigned char *jbi_soft_visibility(const jbi_soft *s, int start, int count,
                                         const jbi_rows *rs)
{
    const jbi_low_history *h = &s->scaled->low;
    const jbi_draw_box *box = &h->run[h->runs - 1].box;
    int n = s->scale, first = 0;
    jbi_visibility vis;
    size_t space;
    unsigned char *table = scratch(s, &space);
    uint8_t classes[JBI_SOFT_COLOURS / 16] = {0};

    if (rs->count > 1) {
        /* Each slice has its own row table, bitmap and final spare
           word. Even unaligned accesses cannot reach another job.
           Count whole bands, including a partly clipped first one. */
        int begin = jbi_rows_next(rs, box->y0 * n) >> rs->shift;
        int last = (box->y1 * n - 1) >> rs->shift;
        jbi_draw_box packed = {box->x0 * n, 0, box->x1 * n, 0};

        space = (space / (size_t)rs->count) & ~(size_t)63;
        if (!space || begin > last)
            return NULL;
        table += (size_t)rs->index * space;
        first = begin << rs->shift;
        packed.y1 = (1 + (last - begin) / rs->count) << rs->shift;
        if (!jbi_visibility_init(&vis, &packed, 1, count, table, space))
            return NULL;
    } else if (!jbi_visibility_init(&vis, box, n, count, table, space))
        return NULL;
    for (int i = count - 1; i >= 0; --i) {
        const jbi_prim *p = jbi_soft_entry(s, start + i);
        jbi_htri_rec r;
        jbi_visible_rows rows = {0, -1};

        if (p->kind != JBI_PRIM_TRI)
            continue;
        if ((rs->count == 1 || jbi_rows_touch(rs, p->row0 * n, (p->row1 + 1) * n - 1)) &&
            jbi_htri_shape(&r, p, n)) {
            int mark = replaces(s, p, start + i, classes);

            rows = rs->count == 1 ? jbi_visible_triangle(&r, &vis, mark)
                                  : visible_bands(&r, &vis, rs, first, mark);
            /* The software rasteriser takes a clip in 1x rows. */
            if (rows.bottom >= 0) {
                rows.top = (int16_t)(rows.top / n);
                rows.bottom = (int16_t)(rows.bottom / n);
            }
        }
        memcpy(table + (size_t)i * sizeof rows, &rows, sizeof rows);
    }
    return table;
}
