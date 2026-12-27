/*
 * Repeated opaque backgrounds. A triangle independent of its own
 * writes can reuse its shaded pixels, even if the program
 * has changed or cleared its render target since. Save just the covered
 * spans, before later draws can touch them, and replay in list order.
 * Each worker reads and writes only its rows, as in the rasteriser.
 *
 * Pixel storage uses byte copies in an idle bank of the command ring,
 * the unused upper half of the 1x queue, or the back of the palette
 * allocation in DRAW mode. Reaching that space in enqueue or changing
 * modes invalidates the cache first.
 */
#include "soft/soft_state.h"

#include <string.h>

#include "raster/edge.h"

enum {
    BANK = JBI_SOFT_QUEUE_MAX * sizeof(jbi_prim),
    MIN_PIXELS = 4096,
    MIN_BYTES = MIN_PIXELS * sizeof(uint16_t)
};

enum { NO_DEPTH, ONE_DEPTH, ALL_DEPTHS };

typedef struct {
    uint16_t l, r;
    int off;
} Run;

void jbi_soft_repeat(const jbi_soft *s, const jbi_rows *rows, const jbi_prim *p,
                     const jbi_repeat_job *job)
{
    const int end = job->y + job->rows;
    int scale = s->scale;
    uint16_t *vram = scale == 1 ? s->vram : s->hvram;
    uint32_t *plane = scale == 1 ? s->target.zplane : s->hires.zplane;
    int width = JBI_VRAM_W * scale, zw = scale == 1 ? s->target.zw : s->hires.zw;

    if (job->save || job->partial) {
        jbi_prim tail;

        if (!job->save) {
            /* Cutting only between whole rows preserves every segment
               origin on the rows left for the rasteriser. */
            tail = *p;
            tail.clip_y0 = (int16_t)(end / s->scale);
            p = &tail;
        }
        if (scale == 1)
            jbi_raster_prim(p, rows, &s->target);
        else
            jbi_raster_prim_hires(p, rows, &s->hires);
    }
    for (int y = jbi_rows_next(rows, job->y); y < end; y = jbi_rows_next(rows, y + 1)) {
        Run row;
        uint16_t *pix;
        size_t bytes;

        memcpy(&row, job->data + (size_t)(y - job->y) * sizeof row, sizeof row);
        if (row.l >= row.r)
            continue;
        pix = vram + (size_t)y * width + row.l;
        bytes = (size_t)(row.r - row.l) * sizeof *pix;
        if (job->save)
            memcpy(job->data + row.off, pix, bytes);
        else
            memcpy(pix, job->data + row.off, bytes);
        if (job->depth && row.l < zw) {
            int r = row.r < zw ? row.r : zw;
            uint32_t *z = plane + (size_t)y * zw;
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
static int depth_storage(const jbi_depth_rec *z)
{
    jbi_persp plane;
    jbi_w128 gx;

    jbi_depth_plane(&plane, z);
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
    /* A DRAW has no queue hazard check. Even one overlapping word
       could feed back into the next pixel of the triangle. */
    if (s->scale == 1 && x <= p->clip_x1 && x + w > p->clip_x0 && box.y0 <= p->row1 &&
        box.y1 > p->row0)
        return -1;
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

static int candidate(const jbi_prim *p, int excluded)
{
    return p->row1 - p->row0 >= 63 && p->kind == JBI_PRIM_TRI && (p->flags & JBI_F_GOURAUD) &&
           !p->check_mask && !(p->flags & (JBI_F_SEMI | excluded)) &&
           (!(p->flags & JBI_F_TEXTURED) || ((p->depth == 4 || p->depth == 8) && p->tex.clut));
}

/* Plan a capture with the rasteriser's actual setup, including its
   chosen depth mode. For 1x, put the sorted integer edges in units of
   1/256 pixel. Both edge routines take the exact ceiling (edge.h). */
static int prepare(const jbi_soft *s, const jbi_prim *p, jbi_repeat *slot, unsigned char *data,
                   size_t cap)
{
    jbi_pass ps = {s->scale, s->hires.dither, 1, s->hires.persp_span, s->palettes};
    jbi_htri_rec h;
    jbi_depth_rec z;
    int varying;

    if (s->scale == 1) {
        jbi_tri_rec r;

        ps.dither = !s->target.dither_off;
        ps.persp_span = s->target.persp_span;
        if (!jbi_rec_tri(&r, p, &ps))
            return 0;
        varying = s->target.zplane && jbi_rec_tri_z(&z, &r, p, &ps);
        h.d = r.d;
        h.n = 1;
        h.cross = r.cross;
        h.tx = r.tx * 256;
        h.ty = r.ty * 256;
        h.mx = r.mx * 256;
        h.my = r.my * 256;
        h.bx = r.bx * 256;
        h.by = r.by * 256;
    } else {
        if (!jbi_rec_htri(&h, p, &ps))
            return 0;
        varying = s->hires.zplane && jbi_rec_htri_z(&z, &h, p, &ps);
    }
    slot->depth = varying ? depth_storage(&z) : NO_DEPTH;
    if (s->zplane && (h.d.mode & JBI_RM_ZCONST))
        slot->depth = ONE_DEPTH;
    slot->y = h.d.y0 - p->clip_y0 * s->scale;
    return mark_rows(slot, data, cap, &h, s->zwin * s->scale);
}

/* With no queue there is no list to search. Remember two recent
   candidates separately from the two images, so a stream of changing
   geometry cannot evict a repeated pair. Promote only on a second
   sighting, then replace the less recently used image. */
enum {
    IMAGES = 2,
    IMAGE_BYTES = (JBI_SOFT_PALETTE_POOL - JBI_SOFT_DRAW_PALETTES) * sizeof(uint16_t) / IMAGES
};

static int direct_slot(jbi_repeat_cache *c, const jbi_prim *p)
{
    int i;

    _Static_assert(JBI_SOFT_REPEATS == IMAGES * 2, "an image and a candidate per slot");
    for (i = 0; i < JBI_SOFT_REPEATS; ++i)
        if (c->entry[i].seen && same_tri(p, &c->entry[i].key))
            break;
    if (i == JBI_SOFT_REPEATS) {
        jbi_repeat *next = &c->entry[IMAGES + c->recent];

        next->key = *p;
        next->seen = 1;
        c->recent ^= 1;
        return -1;
    }
    if (i >= IMAGES) {
        c->entry[i].seen = 0;
        i = c->victim;
        c->entry[i].key = *p;
        c->entry[i].seen = 1;
        c->entry[i].saved = 0;
    }
    c->victim = i ^ 1;
    return i;
}

int jbi_soft_repeat_1x(jbi_soft *s, const jbi_rows *rows, const jbi_prim *p)
{
    const jbi_vertex *v = p->u.tri.v;
    int area, i, hit, bytes;
    jbi_repeat *slot;
    unsigned char *data;

    if (s->raw || s->checkpoint.active || !(p->flags & JBI_F_TEXTURED) ||
        !candidate(p, JBI_F_NO_1X))
        return 0;
    /* Twice the unclipped area. Thin triangles cannot pay for the
       source snapshot, however many rows they cross. */
    area = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y);
    if (area > -2 * MIN_PIXELS && area < 2 * MIN_PIXELS)
        return 0;
    i = direct_slot(&s->cache, p);
    if (i < 0)
        return 0;
    slot = s->cache.entry + i;
    data = (unsigned char *)(s->palettes + JBI_SOFT_DRAW_PALETTES) + i * IMAGE_BYTES;
    hit = slot->saved;
    slot->saved = 0;
    bytes = same_data(s, p, data, IMAGE_BYTES, &hit);
    if (bytes < 0 || (!hit && !prepare(s, p, slot, data + bytes, (size_t)(IMAGE_BYTES - bytes))))
        return 0;
    slot->saved = 1;
    jbi_repeat_job job = {data + bytes, 0, slot->y + p->clip_y0, slot->rows,
                          slot->partial, slot->depth, !hit};

    jbi_soft_repeat(s, rows, p, &job);
    return 1;
}

int jbi_soft_repeats(jbi_soft *s, int start, int count, jbi_repeat_job *jobs)
{
    jbi_repeat_cache *cache = &s->cache;
    int which[JBI_SOFT_REPEATS], found = 0, used = 0, reset = 0, n = 0;
    int bank, capacity;
    unsigned char *base;
    const jbi_prim *queue;

    if (s->scaled) {
        const jbi_low_history *h = &s->scaled->low;
        int first = (s->head + s->queued + JBI_SOFT_RING - h->kept) & (JBI_SOFT_RING - 1);

        /* keep_low has included this pass, so all the live commands
           must fit in a single bank, including any hidden prefix. */
        if (first % JBI_SOFT_QUEUE_MAX + h->kept > JBI_SOFT_QUEUE_MAX)
            return 0;
        bank = !(first / JBI_SOFT_QUEUE_MAX);
        capacity = BANK;
        base = bank ? (unsigned char *)&s->scaled->second : (unsigned char *)s->queue;
        queue = (bank ? s->queue : s->scaled->second) + (start & (JBI_SOFT_QUEUE_MAX - 1));
    } else {
        /* At 1x the queue starts at zero. Borrow its upper half
           until enqueue reaches it, even if some draws are hidden. */
        if (s->queued > JBI_SOFT_QUEUE_MAX / 2)
            return 0;
        bank = 0;
        capacity = BANK / 2;
        base = (unsigned char *)s->queue + capacity;
        queue = s->queue + start;
    }
    if (cache->bank != bank) {
        memset(cache, 0, sizeof *cache);
        cache->bank = bank;
    }
    /* Bound the search in long lists of small objects. Give the
       costlier textured triangles first choice of the space. */
    for (int i = 0; i < count && i < 128 && found < JBI_SOFT_REPEATS; ++i) {
        if (candidate(queue + i, s->scaled ? JBI_F_NO_SCALED : JBI_F_NO_1X)) {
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
        if (capacity - used < MIN_BYTES)
            continue;
        if (p->flags & JBI_F_TEXTURED) {
            bytes = same_data(s, p, base + used, capacity - used, &hit);
            if (bytes < 0)
                continue;
        }
        if (!hit) {
            /* Repacking here can overwrite subsequent entries even
               if this one ends up too small to be worth saving. */
            reset = 1;
            if (!prepare(s, p, slot, base + used + bytes, (size_t)(capacity - used - bytes)))
                continue;
            slot->offset = used;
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
