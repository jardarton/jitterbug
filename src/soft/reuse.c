/*
 * Repeated opaque backgrounds. A scaled pass independent of its own
 * writes can reuse the shaded pixels of a triangle, even if the program
 * has changed or cleared its render target since. Save just the covered
 * spans, before later draws can touch them, and replay in list order.
 * Each worker reads and writes only its rows, as in the rasteriser.
 *
 * The pixel store borrows an idle bank of the command ring. All accesses
 * to it are by byte copy. Reaching a bank in enqueue invalidates the
 * cache before its space can become commands again.
 */
#include "soft/soft_state.h"

#include <string.h>

#include "raster/edge.h"

enum { BANK = JBI_SOFT_QUEUE_MAX * sizeof(jbi_prim), MIN_BYTES = 4096 * sizeof(uint16_t) };

enum { NO_DEPTH, ONE_DEPTH, ALL_DEPTHS };

typedef struct {
    uint16_t l, r;
    int off;
} Run;

void jbi_soft_repeat(const jbi_soft *s, const jbi_rows *rows, const jbi_prim *p,
                     const jbi_repeat_job *job)
{
    const int end = job->y + job->rows;

    if (job->save)
        jbi_raster_prim_hires(p, rows, &s->hires);
    else if (job->partial) {
        /* Clipping away whole rows keeps all interpolation origins,
           including the first perspective endpoint on every row. */
        jbi_prim tail = *p;

        tail.clip_y0 = (int16_t)(end / s->scale);
        jbi_raster_prim_hires(&tail, rows, &s->hires);
    }
    for (int y = jbi_rows_next(rows, job->y); y < end; y = jbi_rows_next(rows, y + 1)) {
        Run row;
        uint16_t *pix;
        size_t bytes;

        memcpy(&row, job->data + (size_t)(y - job->y) * sizeof row, sizeof row);
        if (row.l >= row.r)
            continue;
        pix = s->hvram + (size_t)y * s->hires.width + row.l;
        bytes = (size_t)(row.r - row.l) * sizeof *pix;
        if (job->save)
            memcpy(job->data + row.off, pix, bytes);
        else
            memcpy(pix, job->data + row.off, bytes);
        if (job->depth && row.l < s->hires.zw) {
            int r = row.r < s->hires.zw ? row.r : s->hires.zw;
            uint32_t *z = s->hires.zplane + (size_t)y * s->hires.zw;
            unsigned char *data = job->data + row.off + bytes;
            size_t count = job->depth == ONE_DEPTH ? 1 : (size_t)(r - row.l);

            if (job->save)
                memcpy(data, z + row.l, count * sizeof *z);
            else if (job->depth == ONE_DEPTH) {
                uint32_t v;

                memcpy(&v, data, sizeof v);
                for (int x = row.l; x < r; ++x)
                    z[x] = v;
            } else
                memcpy(z + row.l, data, count * sizeof *z);
        }
    }
}

/* A constant depth, or a depth plane with zero horizontal step,
   needs just one exact sample per row. In the latter case every
   segment endpoint has the same denominator on that row. */
static int depth_storage(const jbi_htri_rec *r, const jbi_prim *p, const jbi_pass *ps)
{
    jbi_depth_rec z;
    jbi_persp plane;
    jbi_w128 gx;

    if (r->d.mode & JBI_RM_ZCONST)
        return ONE_DEPTH;
    if (!jbi_rec_htri_z(&z, r, p, ps))
        return NO_DEPTH;
    jbi_depth_plane(&plane, &z);
    gx = jbi_w_words(plane.gx[0]);
    return (gx.lo | gx.hi) == 0 ? ONE_DEPTH : ALL_DEPTHS;
}

/* A table of runs followed by their packed pixels. If space runs
   out, end on a whole 1x row so that the rest can be drawn as usual. */
static int mark_rows(jbi_repeat *slot, unsigned char *buf, size_t cap, const jbi_htri_rec *r,
                     int zw)
{
    jbi_hedges edges = jbi_htri_edges(r);
    size_t header = (size_t)(r->d.y1 - r->d.y0 + 1) * sizeof(Run);
    size_t space = header, used = header;
    int end = r->d.y0;

    if (header > cap)
        return 0;
    for (int y = r->d.y0; y <= r->d.y1; ++y) {
        int xl, xr;

        jbi_htri_span(r, &edges, y * 256, &xl, &xr);
        if (xl >= xr)
            xl = xr = 0;
        Run row = {(uint16_t)xl, (uint16_t)xr, (int)space};

        space += (size_t)(xr - xl) * sizeof(uint16_t);
        if (slot->depth && xl < xr && xl < zw) {
            int n = (xr < zw ? xr : zw) - xl;

            space += (slot->depth == ONE_DEPTH ? 1 : (size_t)n) * sizeof(uint32_t);
        }
        if (space > cap)
            break;
        memcpy(buf, &row, sizeof row);
        buf += sizeof row;
        if (y == r->d.y1 || (y + 1) % r->n == 0) {
            used = space;
            end = y + 1;
        }
    }
    if (used - header < MIN_BYTES)
        return 0;
    slot->rows = end - r->d.y0;
    slot->partial = end <= r->d.y1;
    slot->bytes = (int)used;
    return 1;
}

/* Snapshot the actual CLUT and every possible source word in the
   texture window. Equal addresses alone say nothing about either.
   Every entry must write a pixel, even if it is never sampled. */
static int same_data(const jbi_soft *s, const jbi_prim *p, unsigned char *dst, int available,
                     int *hit)
{
    int colours = 1 << p->depth;
    int div = 16 / p->depth;
    jbi_draw_box box;
    int w, x, bytes;

    if (!jbi_direct_box(&box, &p->tex))
        return -1;
    x = p->tex.tpx + (box.x0 - p->tex.tpx) / div;
    w = p->tex.tpx + (box.x1 - 1 - p->tex.tpx) / div + 1 - x;
    bytes = (colours + w * (box.y1 - box.y0)) * 2;
    if (bytes > available)
        return -1;
    if (*hit && memcmp(dst, p->tex.clut, (size_t)colours * 2))
        *hit = 0;
    if (!*hit) {
        for (int i = 0; i < colours; ++i)
            if (!p->tex.clut[i])
                return -1;
        memcpy(dst, p->tex.clut, (size_t)colours * 2);
    }
    dst += colours * 2;
    for (int y = box.y0; y < box.y1; ++y) {
        const uint16_t *tex = s->vram + (size_t)y * JBI_VRAM_W + x;
        if (*hit && memcmp(dst, tex, (size_t)w * 2))
            *hit = 0;
        if (!*hit)
            memcpy(dst, tex, (size_t)w * 2);
        dst += w * 2;
    }
    return bytes;
}

/* A whole number of dither periods vertically (double buffering)
   preserves edge rounding and shading. Inspect only active fields:
   in particular, affine triangles need no perspective attributes. */
static int same_tri(const jbi_prim *p, const jbi_prim *q)
{
    int dy = p->clip_y0 - q->clip_y0;

    if (dy % 4 || p->clip_y1 - q->clip_y1 != dy || p->row0 - q->row0 != dy ||
        p->row1 - q->row1 != dy || p->clip_x0 != q->clip_x0 || p->clip_x1 != q->clip_x1 ||
        p->flags != q->flags || p->dither != q->dither || p->set_mask != q->set_mask)
        return 0;
    if (p->flags & JBI_F_DEPTH) {
        if (p->zmode != q->zmode ||
            (p->zmode == JBI_Z_VERTS && (p->zexp != q->zexp || memcmp(p->zq, q->zq, sizeof p->zq))))
            return 0;
    }
    for (int i = 0; i < 3; ++i) {
        const jbi_vertex *a = p->u.tri.v + i, *b = q->u.tri.v + i;

        if (p->u.tri.qx[i] != q->u.tri.qx[i] || p->u.tri.qy[i] - q->u.tri.qy[i] != dy * 256 ||
            a->x != b->x || a->y - b->y != dy || a->r != b->r || a->g != b->g || a->b != b->b ||
            ((p->flags & JBI_F_TEXTURED) && (a->u != b->u || a->v != b->v)))
            return 0;
    }
    if (p->flags & JBI_F_TEXTURED) {
        const jbi_tex_source *a = &p->tex, *b = &q->tex;

        if (p->depth != q->depth || a->tpx != b->tpx || a->tpy != b->tpy || a->and_x != b->and_x ||
            a->or_x != b->or_x || a->and_y != b->and_y || a->or_y != b->or_y)
            return 0;
        if ((p->flags & JBI_F_PERSP) &&
            (memcmp(p->u.tri.z, q->u.tri.z, sizeof p->u.tri.z) ||
             memcmp(p->u.tri.pattr, q->u.tri.pattr, sizeof p->u.tri.pattr)))
            return 0;
    }
    return 1;
}

static int candidate(const jbi_prim *p)
{
    return p->row1 - p->row0 >= 63 && p->kind == JBI_PRIM_TRI && (p->flags & JBI_F_GOURAUD) &&
           !p->check_mask && !(p->flags & (JBI_F_SEMI | JBI_F_NO_SCALED)) &&
           (!(p->flags & JBI_F_TEXTURED) || ((p->depth == 4 || p->depth == 8) && p->tex.clut));
}

int jbi_soft_repeats(jbi_soft *s, int start, int count, jbi_repeat_job *jobs)
{
    jbi_repeat_cache *cache = &s->scaled->cache;
    const jbi_low_history *h = &s->scaled->low;
    int first = (s->head + s->queued + JBI_SOFT_RING - h->kept) & (JBI_SOFT_RING - 1);
    int bank = !(first / JBI_SOFT_QUEUE_MAX);
    int which[JBI_SOFT_REPEATS], found = 0, used = 0, reset = 0, n = 0;
    unsigned char *base;
    const jbi_prim *queue;

    /* keep_low has included this pass, so all the live commands
       must fit in a single bank, including any hidden prefix. */
    if (first % JBI_SOFT_QUEUE_MAX + h->kept > JBI_SOFT_QUEUE_MAX)
        return 0;
    base = bank ? (unsigned char *)&s->scaled->second : (unsigned char *)s->queue;
    queue = (bank ? s->queue : s->scaled->second) + (start & (JBI_SOFT_QUEUE_MAX - 1));
    if (cache->bank != bank) {
        memset(cache, 0, sizeof *cache);
        cache->bank = bank;
    }
    /* Bound the search in long lists of small objects. Give the
       costlier textured triangles first choice of the space. */
    for (int i = 0; i < count && i < 128 && found < JBI_SOFT_REPEATS; ++i) {
        if (candidate(queue + i)) {
            int at = found++;

            if (queue[i].flags & JBI_F_TEXTURED)
                while (at && !(queue[which[at - 1]].flags & JBI_F_TEXTURED)) {
                    which[at] = which[at - 1];
                    --at;
                }
            which[at] = i;
        }
    }
    for (int i = 0; i < found; ++i) {
        const jbi_prim *p = queue + which[i];
        jbi_repeat *slot = cache->entry + i;
        int origin = p->clip_y0 * s->scale, bytes = 0;
        int hit = slot->saved && !reset && slot->offset == used;

        slot->saved = 0;
        if (!slot->seen || !same_tri(p, &slot->key)) {
            slot->key = *p;
            slot->seen = 1;
            continue;
        }
        if (BANK - used < MIN_BYTES)
            continue;
        if (p->flags & JBI_F_TEXTURED) {
            bytes = same_data(s, p, base + used, BANK - used, &hit);
            if (bytes < 0)
                continue;
        }
        if (!hit) {
            jbi_pass ps = {s->scale, s->hires.dither, 1, s->hires.persp_span, s->palettes};
            jbi_htri_rec r;

            /* Repacking here can overwrite subsequent entries even
               if this one ends up too small to be worth saving. */
            reset = 1;
            if (!jbi_rec_htri(&r, p, &ps))
                continue;
            slot->depth = s->hires.zplane ? depth_storage(&r, p, &ps) : NO_DEPTH;
            if (!mark_rows(slot, base + used + bytes, (size_t)(BANK - used - bytes), &r,
                           s->hires.zw))
                continue;
            slot->offset = used;
            slot->y = r.d.y0 - origin;
        }
        slot->saved = 1;
        int at = n++;

        while (at && jobs[at - 1].index > which[i]) {
            jobs[at] = jobs[at - 1];
            --at;
        }
        jobs[at] = (jbi_repeat_job){
            base + used + bytes, which[i], slot->y + origin, slot->rows, slot->partial,
            slot->depth,         !hit};
        used += bytes + slot->bytes;
    }
    /* A pass with no new captures (a separate clear, for instance)
       leaves all other snapshots untouched. */
    if (reset) {
        for (int i = found; i < JBI_SOFT_REPEATS; ++i)
            cache->entry[i].saved = 0;
    }
    return n;
}
