/*
 * Exact 1x work above 1x. Both backends can keep released primitives
 * after drawing their scaled pixels. The runs, one per policy FLUSH,
 * must have no texture dependencies within or between runs. Their only
 * remaining dependencies are then at the destination pixel itself:
 * blending and masking, preserved by drawing in order. A later fill
 * replacing a whole prefix can discard it, even if other runs also
 * write some of its pixels.
 *
 * The backends hold the primitives, the saved palettes and a fixed
 * number of runs each (at most JBI_LOW_RUNS). A transfer, snapshot or
 * display fetch checks the same tile hazards before touching 1x VRAM.
 * Checkpoints and a change of scale or exactness finish all the runs.
 */
#ifndef JBI_RASTER_DEFER_H
#define JBI_RASTER_DEFER_H

#include <assert.h>
#include <string.h>

#include "raster/policy.h"
#include "raster/setup.h"

typedef struct {
    int x0, y0, x1, y1; /* every write in [x0,x1) x [y0,y1) */
} jbi_draw_box;

static inline void jbi_box_include(jbi_draw_box *box, const jbi_prim *p, int first)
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
}

static inline int jbi_box_inside(const jbi_draw_box *box)
{
    return box->x0 >= 0 && box->y0 >= 0 && box->x1 <= JBI_VRAM_W && box->y1 <= JBI_VRAM_H &&
           box->x0 < box->x1 && box->y0 < box->y1;
}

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

enum { JBI_LOW_RUNS = 16 };

typedef struct {
    jbi_tiles reads, writes;
    jbi_draw_box box;
    int count, bank; /* primitives and the bank of saved palettes */
} jbi_low_run;

typedef struct {
    jbi_low_run run[JBI_LOW_RUNS]; /* oldest first */
    int runs, kept, next; /* run count, primitive count and next palette bank */
} jbi_low_history;

/* Only at a leading, unconditional fill. Pixel containment matters:
   one untouched column may share a tile with the replacement. */
static inline void jbi_low_replace(jbi_low_history *h, const jbi_prim *p)
{
    jbi_draw_box fill;
    int n = 0;

    if (p->kind != JBI_PRIM_FILL)
        return;
    jbi_box_include(&fill, p, 1);
    if (!jbi_box_inside(&fill))
        return;
    while (n < h->runs) {
        const jbi_draw_box *b = &h->run[n].box;

        if (b->x0 < fill.x0 || b->y0 < fill.y0 || b->x1 > fill.x1 || b->y1 > fill.y1)
            break;
        h->kept -= h->run[n++].count;
    }
    h->runs -= n;
    if (n && h->runs)
        memmove(h->run, h->run + n, (size_t)h->runs * sizeof *h->run);
}

static inline int jbi_low_conflicts(const jbi_low_history *h, const jbi_tiles *reads,
                                    const jbi_tiles *writes)
{
    for (int i = 0; i < h->runs; ++i) {
        const jbi_low_run *g = &h->run[i];

        if (jbi_tiles_meet(&g->writes, reads) || (writes && jbi_tiles_meet(&g->reads, writes)))
            return 1;
    }
    return 0;
}

/* A direct write must also follow all pending writes to its pixels. */
static inline int jbi_low_touches(const jbi_low_history *h, int x, int y, int w, int height,
                                  int write)
{
    jbi_tiles tiles = {{0}};

    jbi_tiles_mark(&tiles, x, y, w, height);
    return jbi_low_conflicts(h, &tiles, write ? &tiles : NULL);
}

/* Only the oldest runs leave, so the next bank is free whenever
   there is room for a run. The backend has already saved its palettes. */
static inline void jbi_low_append(jbi_low_history *h, const jbi_draw_box *box,
                                  const jbi_policy *pol, int count, int banks)
{
    jbi_low_run *g;

    assert(h->runs < banks && banks <= JBI_LOW_RUNS && count > 0);
    g = &h->run[h->runs++];
    g->box = *box;
    g->reads = pol->reads;
    g->writes = pol->dirty;
    g->count = count;
    g->bank = h->next;
    h->next = (h->next + 1) % banks;
    h->kept += count;
}

#endif
