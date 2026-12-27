/*
 * The queue policy (policy.h). Taken from the software backend's queue
 * (src/soft/soft.c), whose rules it keeps; the software backend is its
 * first user.
 */
#include <assert.h>
#include <string.h>

#include "raster/policy.h"

/* ------------------------------------------------------------------------ */
/* Tiles */

/* Columns of w pixels from x, with 0 <= x < 1024 and 1 <= w <= 1024.
   On a wrap the two ends of the row are both included. */
static uint32_t columns(int x, int w)
{
    int first = x >> JBI_TILE_SHIFT;
    int last = (x + w - 1) >> JBI_TILE_SHIFT;
    uint32_t lo = UINT32_MAX << first;
    uint32_t hi = UINT32_MAX >> (JBI_TILE_COLS - 1 - (last & (JBI_TILE_COLS - 1)));

    return last < JBI_TILE_COLS ? lo & hi : lo | hi;
}

void jbi_tiles_mark(jbi_tiles *t, int x, int y, int w, int h)
{
    int y0, y1, r;
    uint32_t m;

    if (w <= 0 || h <= 0)
        return;
    if (w >= JBI_VRAM_W)
        x = 0, w = JBI_VRAM_W;
    if (h >= JBI_VRAM_H)
        y = 0, h = JBI_VRAM_H;
    x &= JBI_VRAM_W - 1;
    y &= JBI_VRAM_H - 1;
    y0 = y >> JBI_TILE_SHIFT;
    y1 = (y + h - 1) >> JBI_TILE_SHIFT;
    m = columns(x, w);
    for (r = y0; r <= y1; ++r)
        t->row[r & (JBI_TILE_ROWS - 1)] |= m;
}

static int rect_meets(const jbi_tiles *t, int x, int y, int w, int h)
{
    jbi_tiles probe = {{0}};

    jbi_tiles_mark(&probe, x, y, w, h);
    return jbi_tiles_meet(&probe, t);
}

void jbi_policy_prim_bounds(const jbi_prim *p, int *x, int *y, int *w, int *h)
{
    int x0, x1;

    switch (p->kind) {
    case JBI_PRIM_FILL:
        *x = p->u.fill.x;
        *y = p->u.fill.y;
        *w = p->u.fill.w;
        *h = p->u.fill.h;
        return;
    case JBI_PRIM_RECT:
        x0 = p->u.rect.x;
        x1 = p->u.rect.x + p->u.rect.w - 1;
        break;
    case JBI_PRIM_TRI: {
        const jbi_vertex *v = p->u.tri.v;
        x0 = v[0].x < v[1].x ? v[0].x : v[1].x;
        x0 = v[2].x < x0 ? v[2].x : x0;
        x1 = v[0].x > v[1].x ? v[0].x : v[1].x;
        x1 = v[2].x > x1 ? v[2].x : x1;
        --x0;
        ++x1;
        /* The columns of the sub-pixel positions (prim.h), as the decoder
           does for the rows. */
        for (int i = 0; i < 3; ++i) {
            int q = jbi_q_pixel(p->u.tri.qx[i]);
            x0 = q < x0 ? q : x0;
            x1 = q > x1 ? q : x1;
        }
        break;
    }
    default: {
        const jbi_vertex *v = p->u.line.v;
        x0 = (v[0].x < v[1].x ? v[0].x : v[1].x) - 1;
        x1 = (v[0].x > v[1].x ? v[0].x : v[1].x) + 1;
        for (int i = 0; i < 2; ++i) {
            int q = jbi_q_pixel(p->u.line.qx[i]);
            x0 = q < x0 ? q : x0;
            x1 = q + 1 > x1 ? q + 1 : x1;
        }
        break;
    }
    }
    if (x0 < p->clip_x0)
        x0 = p->clip_x0;
    if (x1 > p->clip_x1)
        x1 = p->clip_x1;
    *x = x0;
    *y = p->row0;
    *w = x1 - x0 + 1;
    *h = p->row1 - p->row0 + 1;
}

/* Entries a 4- or 8-bit primitive's palette has. */
static int clut_entries(const jbi_prim *p)
{
    return p->depth == 8 ? 256 : 16;
}

void jbi_policy_read_tiles(const jbi_prim *p, jbi_tiles *out, int clut)
{
    int u0, u1, v0, v1, cols;

    if (!(p->flags & JBI_F_TEXTURED))
        return;
    if (p->kind == JBI_PRIM_TRI) {
        const jbi_vertex *v = p->u.tri.v;
        u0 = v[0].u < v[1].u ? v[0].u : v[1].u;
        u0 = v[2].u < u0 ? v[2].u : u0;
        u1 = v[0].u > v[1].u ? v[0].u : v[1].u;
        u1 = v[2].u > u1 ? v[2].u : u1;
        v0 = v[0].v < v[1].v ? v[0].v : v[1].v;
        v0 = v[2].v < v0 ? v[2].v : v0;
        v1 = v[0].v > v[1].v ? v[0].v : v[1].v;
        v1 = v[2].v > v1 ? v[2].v : v1;
        /* A perspective-correct pass (the scaled one, or the 1x one at
           1x) samples the perspective attributes, which differ from the
           affine ones for a clipped polygon's pieces (prim.h); the affine
           pass, and a perspective set-up that fails, sample v[]. */
        if (p->flags & JBI_F_PERSP) {
            for (int i = 0; i < 3; ++i) {
                int pu = p->u.tri.pattr[i][0], pv = p->u.tri.pattr[i][1];
                u0 = pu < u0 ? pu : u0;
                u1 = pu > u1 ? pu : u1;
                v0 = pv < v0 ? pv : v0;
                v1 = pv > v1 ? pv : v1;
            }
        }
    } else {
        int w = p->u.rect.w, h = p->u.rect.h;
        u0 = p->flip_x ? p->u.rect.u - w + 1 : p->u.rect.u;
        u1 = u0 + w - 1;
        v0 = p->flip_y ? p->u.rect.v - h + 1 : p->u.rect.v;
        v1 = v0 + h - 1;
    }
    if (u0 < 0 || u1 > 255 || p->tex.and_x != 0xff || p->tex.or_x != 0)
        u0 = 0, u1 = 255;
    if (v0 < 0 || v1 > 255 || p->tex.and_y != 0xff || p->tex.or_y != 0)
        v0 = 0, v1 = 255;
    if (p->depth == 4) {
        u0 >>= 2, u1 >>= 2, cols = 16;
    } else if (p->depth == 8) {
        u0 >>= 1, u1 >>= 1, cols = 256;
    } else {
        cols = 0;
    }
    jbi_tiles_mark(out, p->tex.tpx + u0, p->tex.tpy + v0, u1 - u0 + 1, v1 - v0 + 1);
    if (cols != 0 && clut)
        jbi_tiles_mark(out, p->tex.clut_x, p->tex.clut_y, cols, 1);
}

/* ------------------------------------------------------------------------ */
/* Events */

static void emit(const jbi_policy *pol, jbi_policy_event *e)
{
    pol->sink(pol->user, e);
}

static jbi_policy_event event(int kind)
{
    jbi_policy_event e;

    memset(&e, 0, sizeof e);
    e.kind = kind;
    e.slot = -1;
    return e;
}

int jbi_policy_skips_1x(const jbi_policy *pol)
{
    return pol->scaled && !pol->exact_1x;
}

/* The pool reused but for the cached palette, which moves to the start:
   nothing queued refers to it any more. */
static void pool_restart(jbi_policy *pol)
{
    if (pol->clut_valid && pol->clut_at != 0) {
        jbi_policy_event e = event(JBI_POLICY_PALETTE_MOVE);

        e.from = pol->clut_at;
        e.slot = 0;
        e.n = pol->clut_n;
        emit(pol, &e);
        pol->clut_at = 0;
    }
    pol->pool_used = pol->clut_valid ? pol->clut_n : 0;
}

/* The queue just drawn: its tiles forgotten, and the pool restarted.
   Without a queue the sink can still hold DRAWs unless it supplied
   finish_draws and just finished them (jbi_policy_flush). */
static void drained(jbi_policy *pol)
{
    pol->queued = 0;
    memset(&pol->dirty, 0, sizeof pol->dirty);
    memset(&pol->dirty_1x, 0, sizeof pol->dirty_1x);
    memset(&pol->reads, 0, sizeof pol->reads);
    if (pol->queue_max > 0)
        pool_restart(pol);
}

void jbi_policy_flush(jbi_policy *pol)
{
    if (pol->queued > 0) {
        jbi_policy_event e = event(JBI_POLICY_FLUSH);

        e.count = pol->queued;
        e.fills_only_1x = jbi_policy_skips_1x(pol);
        e.tiles = &pol->dirty;
        e.tiles_1x = &pol->dirty_1x;
        emit(pol, &e);
    } else if (!pol->queue_max && pol->finish_draws) {
        pol->finish_draws(pol->user);
        /* No DRAW still needs an older palette. Making room now keeps
           a wrap from splitting the next run of layers. */
        if (pol->pool_used > pol->pool_size / 2)
            pool_restart(pol);
    }
    drained(pol);
}

/* Fills in the stale tiles among t, after the queue is drawn. */
static void resolve_tiles(jbi_policy *pol, const jbi_tiles *t)
{
    jbi_tiles todo;
    jbi_policy_event e;
    int r, any = 0;

    for (r = 0; r < JBI_TILE_ROWS; ++r) {
        todo.row[r] = t->row[r] & pol->stale.row[r];
        any |= todo.row[r] != 0;
    }
    if (!any)
        return;
    jbi_policy_flush(pol);
    e = event(JBI_POLICY_RESOLVE);
    e.tiles = &todo;
    emit(pol, &e);
    pol->stale_any = 0;
    for (r = 0; r < JBI_TILE_ROWS; ++r) {
        pol->stale.row[r] &= ~todo.row[r];
        pol->stale_any |= pol->stale.row[r] != 0;
    }
}

void jbi_policy_resolve(jbi_policy *pol, int x, int y, int w, int h)
{
    jbi_tiles t = {{0}};

    if (!pol->stale_any || !pol->scaled)
        return;
    jbi_tiles_mark(&t, x, y, w, h);
    resolve_tiles(pol, &t);
}

/* Every stale tile filled in, and none stale. */
static void resolve_all(jbi_policy *pol)
{
    jbi_policy_resolve(pol, 0, 0, JBI_VRAM_W, JBI_VRAM_H);
    memset(&pol->stale, 0, sizeof pol->stale);
    pol->stale_any = 0;
}

static void mark_stale_tiles(jbi_policy *pol, const jbi_tiles *t)
{
    jbi_policy_event e = event(JBI_POLICY_STALE);

    for (int r = 0; r < JBI_TILE_ROWS; ++r)
        pol->stale.row[r] |= t->row[r];
    pol->stale_any = 1;
    e.tiles = t;
    emit(pol, &e);
}

void jbi_policy_mark_stale(jbi_policy *pol, int x, int y, int w, int h)
{
    jbi_tiles t = {{0}};

    if (!jbi_policy_skips_1x(pol))
        return;
    jbi_tiles_mark(&t, x, y, w, h);
    mark_stale_tiles(pol, &t);
}

/* ------------------------------------------------------------------------ */
/* The CLUT cache */

/* Whether primitive p (4- or 8-bit) loads its palette. */
static int clut_misses(const jbi_policy *pol, const jbi_prim *p)
{
    return !pol->clut_valid || p->tex.clut_x != pol->clut_x || p->tex.clut_y != pol->clut_y ||
           clut_entries(p) > pol->clut_n;
}

/* A snapshot reads just one row, possibly across the right edge. */
static int clut_dirty(const jbi_policy *pol, const jbi_prim *p)
{
    int row = (p->tex.clut_y & (JBI_VRAM_H - 1)) >> JBI_TILE_SHIFT;
    int x = p->tex.clut_x & (JBI_VRAM_W - 1);

    return (pol->dirty.row[row] & columns(x, clut_entries(p))) != 0;
}

/*
 * The pool slot of the palette p draws with, copied out of the 1x VRAM
 * first when load is set: VRAM there must be as the commands before p
 * left it. Each load takes the next slots. Queued, a load that does not
 * fit flushes first. Drawn at once (no queue), nothing the policy holds
 * refers to the pool, but a sink that holds DRAWs to draw them together
 * (policy.h, "The pool") reads each one's slot later. Until those draws
 * are finished, every load gets slots of its own. A load that wraps to
 * the start must finish any DRAWs still using those slots first.
 */
static int clut_use(jbi_policy *pol, const jbi_prim *p, int load)
{
    if (load) {
        jbi_policy_event e = event(JBI_POLICY_SNAPSHOT);
        int n = clut_entries(p);

        if (pol->pool_used + n > pol->pool_size) {
            if (pol->queue_max == 0)
                pol->pool_used = 0;
            else
                jbi_policy_flush(pol);
        }
        /* After a flush at most the cached 256 entries are in use, and the
           pool holds at least two such palettes (JBI_POLICY_POOL_MIN). */
        assert(pol->pool_used + n <= pol->pool_size);
        pol->clut_valid = 0; /* the flush keeps no palette that is replaced */
        e.x = p->tex.clut_x;
        e.y = p->tex.clut_y;
        e.n = n;
        e.first = e.x + n > JBI_VRAM_W ? JBI_VRAM_W - e.x : n;
        e.slot = pol->pool_used;
        emit(pol, &e);
        pol->clut_at = pol->pool_used;
        pol->pool_used += n;
        pol->clut_valid = 1;
        pol->clut_x = p->tex.clut_x;
        pol->clut_y = p->tex.clut_y;
        pol->clut_n = n;
    }
    return pol->clut_at;
}

/* ------------------------------------------------------------------------ */
/* Primitives */

static void draw_now(jbi_policy *pol, const jbi_prim *p, int slot)
{
    jbi_policy_event e = event(JBI_POLICY_DRAW);

    e.prim = p;
    e.slot = slot;
    emit(pol, &e);
}

void jbi_policy_submit(jbi_policy *pol, const jbi_prim *p)
{
    jbi_tiles own = {{0}}; /* the tiles p may write */
    jbi_policy_event e;
    int x, y, w, h, alone = 0, slot = -1;
    /* A 4- or 8-bit primitive reads its CLUT from VRAM as it draws (live,
       the cache off), or now (load, a cache miss), or not at all. Every
       one decoded counts for the cache, also one that draws nothing. */
    int paletted = (p->flags & JBI_F_TEXTURED) && (p->depth == 4 || p->depth == 8);
    int live = paletted && !pol->clut_cache;
    int load = paletted && pol->clut_cache && clut_misses(pol, p);

    if (pol->queue_max == 0) {
        /* No queue: no hazards, and nothing stale without a scaled VRAM. */
        if (paletted && !live)
            slot = clut_use(pol, p, load);
        if (p->row0 <= p->row1)
            draw_now(pol, p, slot);
        return;
    }
    if (p->row0 > p->row1) {
        /* Nothing to draw; the cache still sees the primitive. */
        if (load) {
            if (pol->queued > 0 && clut_dirty(pol, p))
                jbi_policy_flush(pol);
            if (jbi_policy_skips_1x(pol) && pol->stale_any)
                jbi_policy_resolve(pol, p->tex.clut_x, p->tex.clut_y, clut_entries(p), 1);
            clut_use(pol, p, 1);
        }
        return;
    }
    /* Compute the texture footprint once. Only a live palette belongs
       to the draw's reads. A snapshot is finished before drawing starts. */
    jbi_tiles reads = {{0}};

    jbi_policy_read_tiles(p, &reads, live);
    jbi_policy_prim_bounds(p, &x, &y, &w, &h);
    jbi_tiles_mark(&own, x, y, w, h);
    /* Queued primitives are drawn together, so one that reads what a
       queued one writes (RAW), or writes what a queued one reads (WAR),
       waits for the queue to be drawn. A cache load reads the CLUT now. */
    if (pol->queued > 0 &&
        (jbi_tiles_meet(&reads, &pol->dirty) || (load && clut_dirty(pol, p)) ||
         jbi_tiles_meet(&own, &pol->reads)))
        jbi_policy_flush(pol);
    if (pol->split && (p->flags & JBI_F_TEXTURED) && jbi_tiles_meet(&reads, &own)) {
        /* Reading its own pixels: drawn alone, in row order. */
        alone = 1;
        jbi_policy_flush(pol);
    }
    /* The scaled pass reads 4- and 8-bit texels and CLUTs at 1x, and a
       cache load reads the CLUT. */
    if (jbi_policy_skips_1x(pol) && pol->stale_any && paletted) {
        jbi_tiles t = reads;

        if (load)
            jbi_tiles_mark(&t, p->tex.clut_x, p->tex.clut_y, clut_entries(p), 1);
        resolve_tiles(pol, &t);
    }
    if (paletted && !live)
        slot = clut_use(pol, p, load);
    if (jbi_policy_skips_1x(pol) && p->kind != JBI_PRIM_FILL)
        mark_stale_tiles(pol, &own);
    else
        for (int r = 0; r < JBI_TILE_ROWS; ++r)
            pol->dirty_1x.row[r] |= own.row[r];
    for (int r = 0; r < JBI_TILE_ROWS; ++r)
        pol->dirty.row[r] |= own.row[r];
    if (p->flags & JBI_F_TEXTURED)
        for (int r = 0; r < JBI_TILE_ROWS; ++r)
            pol->reads.row[r] |= reads.row[r];
    e = event(alone ? JBI_POLICY_ALONE : JBI_POLICY_QUEUE);
    e.prim = p;
    e.slot = slot;
    if (alone) {
        e.count = 1;
        e.fills_only_1x = jbi_policy_skips_1x(pol);
        e.tiles = &pol->dirty;
        e.tiles_1x = &pol->dirty_1x;
        emit(pol, &e);
        drained(pol);
        return;
    }
    emit(pol, &e);
    if (++pol->queued == pol->queue_max)
        jbi_policy_flush(pol);
}

void jbi_policy_fill_record(jbi_prim *p, int x, int y, int w, int h, uint16_t color)
{
    memset(p, 0, sizeof *p);
    p->kind = JBI_PRIM_FILL;
    p->flags = 0;
    p->depth = 0;
    p->u.fill.color = color;
    p->u.fill.x = x;
    p->u.fill.y = y;
    p->u.fill.w = w;
    p->u.fill.h = h;
    p->clip_x0 = 0;
    p->clip_y0 = 0;
    p->clip_x1 = JBI_VRAM_W - 1;
    p->clip_y1 = JBI_VRAM_H - 1;
    if (y + h > JBI_VRAM_H) {
        p->row0 = 0;
        p->row1 = JBI_VRAM_H - 1;
    } else {
        p->row0 = (int16_t)y;
        p->row1 = (int16_t)(y + h - 1);
    }
}

void jbi_policy_fill(jbi_policy *pol, int x, int y, int w, int h, uint16_t color)
{
    jbi_prim p;

    jbi_policy_fill_record(&p, x, y, w, h, color);
    jbi_policy_submit(pol, &p);
}

/* ------------------------------------------------------------------------ */
/* Transfers, configuration, checkpoints */

void jbi_policy_load(jbi_policy *pol)
{
    jbi_policy_flush(pol);
}

void jbi_policy_store(jbi_policy *pol)
{
    jbi_policy_flush(pol);
}

void jbi_policy_store_1x(jbi_policy *pol, int x, int y, int w, int h)
{
    jbi_policy_flush(pol);
    jbi_policy_resolve(pol, x, y, w, h);
}

/* Stale 1x source pixels: the destination's are stale too. */
void jbi_policy_copy(jbi_policy *pol, int sx, int sy, int dx, int dy, int w, int h)
{
    jbi_policy_flush(pol);
    if (pol->stale_any && rect_meets(&pol->stale, sx, sy, w, h))
        jbi_policy_mark_stale(pol, dx, dy, w, h);
}

void jbi_display_area(int w0, int h0, int rgb24_mode, int *w, int *h, int *rgb24)
{
    *w = JBI_DISPLAY_DEFAULT_W;
    *h = JBI_DISPLAY_DEFAULT_H;
    *rgb24 = 0;
    if (w0 > 0 && h0 > 0) {
        *w = w0;
        *h = h0;
        *rgb24 = rgb24_mode != 0;
    }
    if (*h > JBI_DISPLAY_MAX_H)
        *h = JBI_DISPLAY_MAX_H;
    if (*w > (*rgb24 ? JBI_DISPLAY_MAX_W24 : JBI_DISPLAY_MAX_W))
        *w = *rgb24 ? JBI_DISPLAY_MAX_W24 : JBI_DISPLAY_MAX_W;
}

/* 15-bit display above 1x reads the scaled VRAM; 24-bit display, and any
   at 1x, the 1x VRAM: in 24-bit mode three bytes a pixel, from the byte
   address of (x, y). */
void jbi_policy_scanout(jbi_policy *pol, int x, int y, int w, int h, int rgb24, int enabled)
{
    jbi_policy_flush(pol);
    if (enabled && (rgb24 || !pol->scaled))
        jbi_policy_resolve(pol, x & (JBI_VRAM_W - 1), y, rgb24 ? (w * 3 + 1) / 2 : w, h);
}

void jbi_policy_configure(jbi_policy *pol)
{
    jbi_policy_flush(pol);
    resolve_all(pol);
}

void jbi_policy_set_exact_1x(jbi_policy *pol, int exact)
{
    jbi_policy_configure(pol);
    pol->exact_1x = exact != 0;
}

void jbi_policy_set_mode(jbi_policy *pol, int queue, int split, int scaled)
{
    assert(pol->queued == 0);
    assert(queue >= 0 && (queue > 0 || !scaled));
    /* Stale tiles must be filled in from the scaled VRAM they were marked
       for (jbi_policy_configure) before it goes or another comes. */
    assert((scaled != 0) == pol->scaled || !pol->stale_any);
    if ((scaled != 0) != pol->scaled) {
        memset(&pol->stale, 0, sizeof pol->stale);
        pol->stale_any = 0;
    }
    /* A queue begins with the pool as a flush leaves it, the cached
       palette at its start (a PALETTE_MOVE where it is not), as if the
       DRAWs before had used slot 0 alone: where the pool fills, and so
       where the queue flushes for it, is the queue's own and no DRAW's. */
    if (pol->queue_max == 0 && queue > 0)
        pool_restart(pol);
    pol->queue_max = queue;
    pol->split = split != 0;
    pol->scaled = scaled != 0;
}

void jbi_policy_set_clut_cache(jbi_policy *pol, int on)
{
    jbi_policy_flush(pol);
    pol->clut_cache = on != 0;
    pol->clut_valid = 0;
}

/* Queued primitives keep the palettes they have. */
void jbi_policy_clear_cache(jbi_policy *pol)
{
    pol->clut_valid = 0;
}

void jbi_policy_checkpoint_begin(jbi_policy *pol)
{
    assert(!pol->saved.active);
    jbi_policy_flush(pol);
    pol->saved.stale = pol->stale;
    pol->saved.stale_any = pol->stale_any;
    pol->saved.clut_valid = pol->clut_valid;
    pol->saved.clut_x = pol->clut_x;
    pol->saved.clut_y = pol->clut_y;
    pol->saved.clut_n = pol->clut_n;
    pol->saved.active = 1;
    if (pol->clut_valid) {
        jbi_policy_event e = event(JBI_POLICY_PALETTE_SAVE);

        e.slot = pol->clut_at;
        e.n = pol->clut_n;
        emit(pol, &e);
    }
}

void jbi_policy_checkpoint_rollback(jbi_policy *pol)
{
    assert(pol->saved.active);
    jbi_policy_flush(pol);
    pol->stale = pol->saved.stale;
    pol->stale_any = pol->saved.stale_any;
    pol->clut_valid = pol->saved.clut_valid;
    pol->clut_x = pol->saved.clut_x;
    pol->clut_y = pol->saved.clut_y;
    pol->clut_n = pol->saved.clut_n;
    pol->clut_at = 0;
    pol->pool_used = pol->clut_valid ? pol->clut_n : 0;
    pol->saved.active = 0;
    if (pol->clut_valid) {
        jbi_policy_event e = event(JBI_POLICY_PALETTE_RESTORE);

        e.slot = 0;
        e.n = pol->clut_n;
        emit(pol, &e);
    }
}

int jbi_policy_init(jbi_policy *pol, int pool_size, int exact_1x, jbi_policy_sink sink,
                    void *user)
{
    if (pool_size < JBI_POLICY_POOL_MIN)
        return 0;
    memset(pol, 0, sizeof *pol);
    pol->sink = sink;
    pol->user = user;
    pol->pool_size = pool_size;
    pol->exact_1x = exact_1x != 0;
    pol->clut_cache = 1;
    return 1;
}
