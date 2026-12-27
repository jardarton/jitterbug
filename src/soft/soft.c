/*
 * The software backend (soft.h): internal resolution and parallel
 * rasterisation, the scaled VRAM, the primitive queue and the worker bands.
 *
 * The rules below for the queue, stale tiles and the CLUT cache are the
 * queue policy's (src/raster/policy.h), which every backend shares so that
 * all draw the same primitives against the same VRAM and palettes; this
 * file carries out the events it emits (soft_event) and chooses the mode
 * (set_mode). Pixels, the palette pool and checkpoint copies stay here.
 *
 * Queue. With one thread and no scaled VRAM, the policy releases
 * draws at once. The backend can hold consecutive large layers in
 * the copy buffer until the next flush or access (finish_draws).
 * Otherwise primitives collect in a queue until a sync point: an explicit
 * flush, a transfer, a full queue, a primitive that reads texels or CLUT
 * entries that a queued primitive may have written, or one that may write
 * texels or CLUT entries a queued primitive reads (both tracked in
 * 32x32-pixel tiles of the 1x VRAM). A flush runs the workers
 * (jbi_pool_for, workers.h). Each of K jobs takes bands i, i + K, ...
 * in both passes, rasterising every queued primitive there in order.
 * A free worker can take the next job before another worker wakes.
 * Bands are 16 rows of the 1x VRAM and 16 rows of the scaled one. Each
 * pixel is written by one worker in list order, so the result does not
 * depend on the number of threads. A primitive that may read texels it
 * writes itself (its texture tiles overlap the tiles it draws into) would
 * see other workers' rows half done, so it is rasterised alone on the
 * calling thread, every row in order, as one thread would draw it.
 *
 * Exact 1x above 1x. The displayed pass and depth always run at the
 * flush. Keep the released 1x commands in front of the queue until a
 * read of their pixels or a write to their texels, including live CLUTs.
 * The kept commands have no such dependencies on one another, so a
 * subsequent fill can discard a complete prefix whose writes it covers.
 * Blending and the destination mask read only the pixel being written.
 * The scaled pass never needs that pixel from 1x for either operation.
 * See run_queue and finish_low. There is a separate bounded copy of
 * each kept run's cached palettes. If any space runs out, draw the
 * commands in order as usual.
 *
 * Stale 1x tiles. With exact_1x off (internal jbi_config only)
 * primitives other than fills above 1x are drawn into
 * the scaled VRAM only, and the 1x tiles they cover are marked stale. The
 * 1x VRAM is read above 1x only for 4- and 8-bit texels and CLUT entries,
 * by VRAM-to-VRAM copies and store_1x, for 24-bit display, and by tools
 * (jbi_soft_vram). Before such a read, stale tiles are filled from the
 * scaled VRAM (jbi_soft_hires_average), which gives uploaded, filled and
 * copied pixels exactly and drawn ones smoothed, as a store above 1x always
 * has; a copy instead carries the mark to its destination.
 *
 * The CLUT cache. As psx-spx describes it ("GPU Texture Caching"), the GPU
 * keeps the palette it last loaded and loads one from VRAM only when a 4- or
 * 8-bit primitive names a different CLUT, or after GP0(01h); psx-spx's
 * GP1(01h) resets it too, and so GP1(00h). ps1-tests' clut-cache dump
 * shows that an 8-bit primitive after a 4-bit one with the same CLUT loads
 * it again, a 4-bit one after an 8-bit one does not, changing the draw
 * mode with GP0(E1h) changes nothing until something is drawn, and a
 * palette is loaded before the primitive draws its first pixel (a sprite
 * drawn over its own CLUT keeps its colours). How much a load holds is
 * jitterbug's model, not shown: a 4-bit primitive loads the CLUT's 16
 * entries and an 8-bit one its 256, and a primitive that needs more than
 * the last load held loads again (docs/conformance.md, "Assumptions
 * beyond the evidence"). Here every 4- and 8-bit primitive decoded counts,
 * also one that draws nothing; untextured and 15-bit primitives leave the
 * cache as it is (no dump says otherwise).
 *
 * Queued primitives are drawn later, so the palette in force is fixed when
 * one is submitted: on a load, the entries are copied out of the 1x VRAM
 * (after queued primitives that write to them are drawn, and stale 1x tiles
 * filled in) into the backend's palette pool, and every primitive drawn
 * with that palette points at the copy (jbi_tex_source.clut), at any scale
 * and in both passes. The pool is reused after each flush, keeping the
 * cached palette; a load that does not fit flushes first. In DRAW mode
 * (one thread at 1x), the front of the allocation holds palettes, the
 * rest shaded spans (reuse.c). The policy can reclaim space after
 * finish_draws (src/raster/policy.h, "The pool"). A primitive with
 * a cached palette reads no CLUT from VRAM, so its CLUT counts in no tile
 * hazard. With the cache off (set_clut_cache) primitives read their CLUTs
 * from VRAM as they draw, as the seed did.
 *
 * Everything here belongs to one backend instance; the worker pool is the
 * instance's own, created when a configuration first asks for more than
 * one thread and joined when the backend is destroyed.
 */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/compiler.h"
#include "core/printf.h"
#include "raster/visibility.h"
#include "soft/soft_state.h"

enum {
    BAND_SHIFT = JBI_SOFT_BAND_SHIFT,
    TILE_SHIFT = JBI_SOFT_TILE_SHIFT,
    TILE_COLS = JBI_SOFT_TILE_COLS,
    TILE_ROWS = JBI_SOFT_TILE_ROWS,
};

/* A message through the configured log callback; nothing without one. */
static void log_msg(const jbi_soft *s, const char *fmt, ...) JBI_PRINTF(2, 3);

static void log_msg(const jbi_soft *s, const char *fmt, ...)
{
    char msg[160];
    va_list ap;

    if (s->log == NULL)
        return;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    s->log(s->log_user, msg);
}

/* ------------------------------------------------------------------------ */
/* Checkpoints */

static void zbind(jbi_soft *s);
static void finish_low(jbi_soft *s);

/* Tile buffers share VRAM's layout. Only the marked tiles are copied. */
static void copy_tiles(uint16_t *dst, const uint16_t *src, int scale, int y, uint32_t cols)
{
    int size = (1 << TILE_SHIFT) * scale;
    int stride = JBI_VRAM_W * scale;

    for (int x = 0; cols != 0; ++x, cols >>= 1) {
        size_t start = (size_t)y * size * stride + x * size;

        if (!(cols & 1))
            continue;
        for (int row = 0; row < size; ++row) {
            size_t off = start + (size_t)row * stride;

            memcpy(dst + off, src + off, (size_t)size * sizeof *dst);
        }
    }
}

static void save_tile_row(jbi_saved_vram *saved, const uint16_t *src,
                          int scale, int row, uint32_t cols)
{
    copy_tiles(saved->pixels, src, scale, row, cols & ~saved->tiles[row]);
    saved->tiles[row] |= cols;
}

/* Saves the tiles before something writes them, while a checkpoint is
   active: tiles in both VRAMs, tiles_1x in the 1x VRAM only. */
static void save_tiles(jbi_soft *s, const jbi_tiles *tiles, const jbi_tiles *tiles_1x)
{
    jbi_soft_checkpoint *cp = &s->checkpoint;

    if (!cp->active)
        return;
    for (int row = 0; row < TILE_ROWS; ++row) {
        save_tile_row(&cp->lo, s->vram, 1, row, tiles_1x->row[row]);
        if (s->hvram != NULL)
            save_tile_row(&cp->hi, s->hvram, s->scale, row, tiles->row[row]);
    }
}

static int soft_checkpoint_begin(jbi_backend *b)
{
    jbi_soft *s = (jbi_soft *)b;
    jbi_soft_checkpoint *cp = &s->checkpoint;
    size_t pixels = (size_t)JBI_VRAM_W * JBI_VRAM_H;

    assert(!cp->active);
    if (cp->lo.pixels == NULL)
        cp->lo.pixels = jbi_calloc(&s->alloc, pixels, sizeof(uint16_t));
    if (cp->lo.pixels == NULL)
        return 0;
    if (cp->scale != s->scale) {
        jbi_free(&s->alloc, cp->hi.pixels);
        cp->hi.pixels = NULL;
        cp->scale = 0;
        if (s->hvram != NULL) {
            cp->hi.pixels = jbi_calloc(&s->alloc, pixels * s->scale * s->scale,
                                       sizeof(uint16_t));
            if (cp->hi.pixels == NULL)
                return 0;
        }
        cp->scale = s->scale;
    }
    /* The policy keeps the stale tiles and the cache's key; the palette
       comes here (soft_event, PALETTE_SAVE). */
    jbi_policy_checkpoint_begin(&s->policy);
    finish_low(s);
    cp->active = 1;
    zbind(s);
    return 1;
}

static void soft_checkpoint_rollback(jbi_backend *b)
{
    jbi_soft *s = (jbi_soft *)b;
    jbi_soft_checkpoint *cp = &s->checkpoint;

    assert(cp->active && cp->scale == s->scale);
    /* Draws what is queued (saving its tiles first) and puts the palette
       back, then the tiles go back. */
    jbi_policy_checkpoint_rollback(&s->policy);
    for (int row = 0; row < TILE_ROWS; ++row) {
        copy_tiles(s->vram, cp->lo.pixels, 1, row, cp->lo.tiles[row]);
        if (s->hvram != NULL)
            copy_tiles(s->hvram, cp->hi.pixels, s->scale, row, cp->hi.tiles[row]);
        cp->lo.tiles[row] = cp->hi.tiles[row] = 0;
    }
    cp->active = 0;
    zbind(s);
}

void jbi_soft_checkpoint_touch(jbi_soft *s, int x, int y, int w, int h)
{
    jbi_tiles tiles = {{0}};

    if (!s->checkpoint.active)
        return;
    jbi_tiles_mark(&tiles, x, y, w, h);
    save_tiles(s, &tiles, &tiles);
}

/* ------------------------------------------------------------------------ */
/* Stale 1x tiles */

uint16_t jbi_soft_hires_average(const jbi_soft *s, int x, int y)
{
    int n = s->scale, hw = JBI_VRAM_W * n, nn = n * n, i, j;
    const uint16_t *p = s->hvram + (size_t)y * n * hw + (size_t)x * n;
    int r = 0, g = 0, b = 0;

    for (j = 0; j < n; ++j)
        for (i = 0; i < n; ++i) {
            uint16_t c = p[(size_t)j * hw + i];
            r += c & 31;
            g += (c >> 5) & 31;
            b += (c >> 10) & 31;
        }
    r = (r + nn / 2) / nn;
    g = (g + nn / 2) / nn;
    b = (b + nn / 2) / nn;
    return (uint16_t)(r | g << 5 | b << 10 | (p[0] & 0x8000));
}

/* Fills the tiles, all stale, from the scaled VRAM (the policy's RESOLVE,
   after the queue is drawn). */
static void resolve_tiles(jbi_soft *s, const jbi_tiles *tiles)
{
    int t, c, x, y;

    for (t = 0; t < TILE_ROWS; ++t) {
        uint32_t todo = tiles->row[t];

        if (s->checkpoint.active)
            save_tile_row(&s->checkpoint.lo, s->vram, 1, t, todo);
        for (c = 0; todo != 0 && c < TILE_COLS; ++c) {
            if (!(todo & (1u << c)))
                continue;
            for (y = t << TILE_SHIFT; y < (t + 1) << TILE_SHIFT; ++y)
                for (x = c << TILE_SHIFT; x < (c + 1) << TILE_SHIFT; ++x)
                    s->vram[(size_t)y * JBI_VRAM_W + x] = jbi_soft_hires_average(s, x, y);
        }
    }
}

void jbi_soft_lowres_resolve(jbi_soft *s, int x, int y, int w, int h)
{
    jbi_policy_resolve(&s->policy, x, y, w, h);
}

void jbi_soft_lowres_mark(jbi_soft *s, int x, int y, int w, int h)
{
    jbi_policy_mark_stale(&s->policy, x, y, w, h);
}

static void soft_set_exact_1x(jbi_backend *b, int exact)
{
    jbi_soft *s = (jbi_soft *)b;

    jbi_policy_set_exact_1x(&s->policy, exact);
    finish_low(s);
}

static void resolve_all(jbi_soft *s)
{
    jbi_policy_flush(&s->policy);
    jbi_policy_resolve(&s->policy, 0, 0, JBI_VRAM_W, JBI_VRAM_H);
    finish_low(s);
}

uint16_t *jbi_soft_vram(jbi_soft *s)
{
    resolve_all(s);
    s->raw = 1;
    return s->vram;
}

/* ------------------------------------------------------------------------ */
/* Scaled VRAM helpers */

void jbi_soft_hires_put(jbi_soft *s, int x, int y, uint16_t pix, int check_mask,
                        uint16_t set_mask, int zfar)
{
    int n = s->scale, hw = JBI_VRAM_W * n, i, j;
    uint16_t *d = s->hvram + (size_t)y * n * hw + (size_t)x * n;
    uint32_t *z = NULL;

    if (zfar && s->zplane != NULL && !s->checkpoint.active && x < s->zwin)
        z = s->zplane + (size_t)y * n * (size_t)(s->zwin * n) + (size_t)x * n;
    for (j = 0; j < n; ++j, d += hw) {
        for (i = 0; i < n; ++i) {
            if (check_mask && (d[i] & 0x8000))
                continue;
            d[i] = (uint16_t)(pix | set_mask);
            if (z != NULL)
                z[i] = JBI_DEPTH_FAR;
        }
        if (z != NULL)
            z += (size_t)s->zwin * n;
    }
}

void jbi_soft_zfar_1x(jbi_soft *s, int x, int y)
{
    if (s->zplane != NULL && !s->checkpoint.active && s->hvram == NULL && x < s->zwin)
        s->zplane[(size_t)y * (size_t)s->zwin + (size_t)x] = JBI_DEPTH_FAR;
}

/* Keep the repetition count constant in the inner loop so the
   compiler can expand several source pixels together. */
static JBI_ALWAYS_INLINE void repeat_row(uint16_t *restrict dst, const uint16_t *restrict src,
                                         int w, int n)
{
    for (int i = 0; i < w; ++i) {
        uint16_t v = src[i];

        for (int k = 0; k < n; ++k)
            dst[n * i + k] = v;
    }
}

static void expand_row(uint16_t *dst, const uint16_t *src, int w, int n)
{
    int stride = JBI_VRAM_W * n;

    /* Each expanded row supplies all n rows, at VRAM stride. */
    _Static_assert(JBI_MAX_SCALE == 8, "one case per scale");
    switch (n) {
    case 2:
        repeat_row(dst, src, w, 2);
        break;
    case 3:
        repeat_row(dst, src, w, 3);
        break;
    case 4:
        repeat_row(dst, src, w, 4);
        break;
    case 5:
        repeat_row(dst, src, w, 5);
        break;
    case 6:
        repeat_row(dst, src, w, 6);
        break;
    case 7:
        repeat_row(dst, src, w, 7);
        break;
    case 8:
        repeat_row(dst, src, w, 8);
        break;
    }
    for (int j = 1; j < n; ++j)
        memcpy(dst + j * stride, dst, (size_t)w * n * 2);
}

void jbi_soft_replicate(jbi_soft *s)
{
    int n = s->scale;

    assert(!s->checkpoint.active);
    finish_low(s);
    if (s->hvram == NULL)
        return;
    for (int y = 0; y < JBI_VRAM_H; ++y)
        expand_row(s->hvram + y * n * JBI_VRAM_W * n, s->vram + y * JBI_VRAM_W, JBI_VRAM_W, n);
}

/* ------------------------------------------------------------------------ */
/* Running primitives */

enum { BOTH, LOW, HIGH, FILLS };

_Static_assert((JBI_SOFT_RING & (JBI_SOFT_RING - 1)) == 0, "ring size");
_Static_assert(JBI_SOFT_RUNS * JBI_SOFT_COLOURS <= UINT16_MAX + 1u, "saved palette slots");

typedef struct {
    const jbi_soft *s;
    const jbi_target *target;
    int start, count;
    int mode;
    int bands; /* workers sharing the rows: s->threads, or 1 */
    int repeats;
    const jbi_repeat_job *repeat;
    const unsigned char *visible;
} FlushJob;

/* A direct texture whose whole window is still replicated. Only
   used in a scaled pass with no feedback and no writable 1x view. */
static int replicated(const jbi_soft *s, const jbi_draw_box *box)
{
    const jbi_tiles *different = &s->scaled->different;
    int y0 = box->y0 >> JBI_TILE_SHIFT, y1 = (box->y1 - 1) >> JBI_TILE_SHIFT;
    uint32_t left = UINT32_MAX << (box->x0 >> JBI_TILE_SHIFT);
    uint32_t right = UINT32_MAX >> (31 - ((box->x1 - 1) >> JBI_TILE_SHIFT));

    for (int y = y0; y <= y1; ++y)
        if (different->row[y] & left & right)
            return 0;
    return 1;
}

/* Does any of the rows [y0, y1] belong to rs? */
static int rows_touch(const jbi_rows *rs, int y0, int y1)
{
    if (y0 < 0)
        y0 = 0;
    return y0 <= y1 && jbi_rows_next(rs, y0) <= y1;
}

static void run_worker(void *ctx, int index)
{
    const FlushJob *job = ctx;
    const jbi_soft *s = job->s;
    jbi_rows lo = {BAND_SHIFT, job->bands, index};
    jbi_rows hi = {BAND_SHIFT, job->bands, index};
    jbi_hires target = s->hires;
    int n = s->scale, i, next = 0;

    for (i = 0; i < job->count; ++i) {
        const jbi_prim *p = jbi_soft_entry(s, job->start + i);
        jbi_prim clipped;

        if (next < job->repeats && job->repeat[next].index == i) {
            jbi_soft_repeat(s, &hi, p, job->repeat + next++);
            continue;
        }
        /* Always capture complete repeat images above, even when a
           later draw will hide part of the image in this pass. */
        if (job->visible && p->kind == JBI_PRIM_TRI) {
            jbi_visible_rows r;

            memcpy(&r, job->visible + (size_t)i * sizeof r, sizeof r);
            if (r.bottom < 0)
                continue;
            if (r.top > p->clip_y0 || r.bottom < p->clip_y1) {
                clipped = *p;
                clipped.clip_y0 = r.top;
                clipped.clip_y1 = r.bottom;
                p = &clipped;
            }
        }
        if ((job->mode == LOW || job->mode == BOTH ||
             (job->mode == FILLS && p->kind == JBI_PRIM_FILL)) &&
            rows_touch(&lo, p->row0, p->row1))
            jbi_raster_prim(p, &lo, job->target);
        if (job->mode != LOW && s->hvram != NULL &&
            rows_touch(&hi, p->row0 * n, p->row1 * n + n - 1)) {
            jbi_draw_box tex;

            target.replicated = job->mode == HIGH && p->kind == JBI_PRIM_TRI && p->depth == 15 &&
                                (p->flags & JBI_F_TEXTURED) && jbi_direct_box(&tex, &p->tex) &&
                                replicated(s, &tex);
            jbi_raster_prim_hires(p, &hi, &target);
        }
    }
}

static void dispatch(jbi_soft *s, int start, int count, int bands, int mode)
{
    jbi_target target;
    jbi_repeat_job repeat[JBI_SOFT_REPEATS];
    FlushJob job = {s, &s->target, start, count, mode, bands, 0, repeat, NULL};

    /* The policy releases feedback separately, with one band.
       A 1x pass shared between workers has disjoint reads and writes. */
    if (mode == HIGH || (!s->scaled && bands > 1 && !s->raw && !s->checkpoint.active))
        job.repeats = jbi_soft_repeats(s, start, count, repeat);

    /* Many overlapping triangles can pay for a coverage pass.
       With multiple workers a serial pass delayed the drawing. */
    if (mode == HIGH && bands == 1 && count >= 96)
        job.visible = jbi_soft_visibility(s, start, count);
    if (mode == LOW) {
        target = s->target;
        target.palettes = s->scaled->palette;
        job.target = &target;
    }

    if (bands > 1)
        jbi_pool_for(s->pool, bands, bands, run_worker, &job);
    else
        run_worker(&job, 0);
}

/* Finish the released 1x work alone. The live queue at head is
   still the policy's and remains untouched, even for raw test reads. */
static void finish_low(jbi_soft *s)
{
    if (s->scaled && s->scaled->low.kept) {
        jbi_low_history *h = &s->scaled->low;
        int start = (s->head + JBI_SOFT_RING - h->kept) & (JBI_SOFT_RING - 1);

        /* Only here do the primitives cease to name the live pool.
           All workers finish before the space can be reused. */
        for (int i = 0; i < h->kept; ++i) {
            jbi_prim *p = jbi_soft_entry(s, start + i);

            if (p->tex.clut)
                p->tex.clut =
                    s->scaled->palette + s->scaled->slot[(start + i) & (JBI_SOFT_RING - 1)];
        }
        dispatch(s, start, h->kept, s->threads, LOW);
        h->kept = h->runs = 0;
    }
}

void jbi_soft_low_access(jbi_soft *s, int x, int y, int w, int h, int write)
{
    if (s->scaled && s->scaled->low.kept &&
        jbi_low_touches(&s->scaled->low, x, y, w, h, write))
        finish_low(s);
}

/* Copy only the palettes needed to draw the kept commands.
   Match by value: even two loads at the same address can differ. */
static int keep_low(jbi_soft *s, int *candidates)
{
    jbi_soft_scaled *a = s->scaled;
    int slot = a->low.next;
    jbi_draw_box box = {0};
    uint16_t *colours = a->palette + slot * JBI_SOFT_COLOURS;
    const uint16_t *last[128] = {0};
    int used = 0;

    for (int i = 0; i < s->queued; ++i) {
        const jbi_prim *p = jbi_soft_entry(s, s->head + i);

        if (jbi_box_include(&box, p, i == 0))
            *candidates = i + 1;
        if (p->tex.clut) {
            /* A direct-mapped hint per size, indexed by the VRAM
               address. A collision can only cost an extra copy. */
            unsigned id = ((unsigned)p->tex.clut_x / 16 + 13u * (unsigned)p->tex.clut_y) % 64;
            int n = p->depth == 4 ? 16 : 256;

            id += p->depth == 4 ? 0 : 64;
            if (!last[id] || memcmp(last[id], p->tex.clut, n * sizeof *colours)) {
                if (used + n > JBI_SOFT_COLOURS)
                    return 0;
                memcpy(colours + used, p->tex.clut, n * sizeof *colours);
                last[id] = colours + used;
                used += n;
            }
            a->slot[(s->head + i) & (JBI_SOFT_RING - 1)] = (uint16_t)(last[id] - a->palette);
        }
    }
    /* Commit only now. A failed reservation touched no live
       command, palette or run. */
    if (!jbi_box_inside(&box))
        return 0;
    jbi_low_append(&a->low, &box, &s->policy, s->queued, JBI_SOFT_RUNS);
    return 1;
}

/* A textured primitive can only replace previous pixels if every
   possible texel is opaque. Test the complete palette, or all the
   direct colours its texture window can select. Bit 15 signals
   blending only when the primitive requests it. */
static int opaque_texels(const jbi_soft *s, const jbi_prim *p, int n, int *budget,
                         const jbi_prim *checked)
{
    const jbi_tex_source *t = &p->tex;
    int semi = p->flags & JBI_F_SEMI;
    const uint16_t *pixels;
    unsigned bad = 0;
    jbi_draw_box tex;
    int words;

    if (!(p->flags & JBI_F_TEXTURED))
        return 1;
    if (p->depth == 4 || p->depth == 8) {
        if (!t->clut)
            return 0;
        for (int i = 0; i < (1 << p->depth); ++i)
            bad |= !t->clut[i] || (semi && (t->clut[i] & 0x8000));
        return !bad;
    }
    if (p->depth != 15 || !jbi_direct_box(&tex, t))
        return 0;
    /* Usually both halves of a quad use the same window. */
    if (checked && (checked->flags & JBI_F_TEXTURED) && checked->depth == 15 &&
        (!semi || (checked->flags & JBI_F_SEMI))) {
        jbi_draw_box other;

        if (jbi_direct_box(&other, &checked->tex) && tex.x0 >= other.x0 && tex.y0 >= other.y0 &&
            tex.x1 <= other.x1 && tex.y1 <= other.y1)
            return 1;
    }
    words = (tex.x1 - tex.x0) * (tex.y1 - tex.y0);
    if (words > *budget)
        return 0;
    *budget -= words;
    if (n > 1 && replicated(s, &tex))
        n = 1;
    pixels = n == 1 ? s->vram : s->hvram;
    for (int j = tex.y0 * n; j < tex.y1 * n; ++j) {
        const uint16_t *row = pixels + (size_t)j * JBI_VRAM_W * n;
        for (int i = tex.x0 * n; i < tex.x1 * n; ++i)
            bad |= !row[i] || (semi && (row[i] & 0x8000));
        if (bad)
            return 0;
    }
    return 1;
}

/* Search backwards for an unconditional replacement of this
   pass. The caller has excluded reads of any of the run's writes,
   including feedback within a draw. A primitive's CLUT is already
   saved, so skipping its pixels has no effect on palette state.
   At most two boxfuls of direct colours are inspected.

   An opaque replacement never blends. Drop that work for the
   current pass only. The retained 1x pass can see other texels,
   so give its caller the entries whose blend flags need restoring. */
static int hidden_prefix(jbi_soft *s, const jbi_draw_box *box, int start, int count, int n,
                         int depth, jbi_prim **restore)
{
    jbi_prim *linear = n == 1 ? (s->queue ? s->queue : s->layers) : NULL;
    int budget = 2 * (box->x1 - box->x0) * (box->y1 - box->y0);

    for (int i = count - 1; i > 0; --i) {
        jbi_prim *q = linear ? linear + i : jbi_soft_entry(s, start + i);
        jbi_prim *p = i > 1 ? (linear ? q - 1 : jbi_soft_entry(s, start + i - 1)) : NULL;
        int covered = jbi_cover_count(p, q, box, n, depth);

        if (covered && opaque_texels(s, q, n, &budget, NULL) &&
            (covered == 1 || opaque_texels(s, p, n, &budget, q))) {
            for (int k = 0; k < covered; ++k) {
                jbi_prim *layer = k == 0 ? q : p;

                if (layer->flags & JBI_F_SEMI) {
                    layer->flags &= (uint8_t)~JBI_F_SEMI;
                    if (restore)
                        restore[k] = layer;
                }
            }
            return i + 1 - covered;
        }
    }
    return 0;
}

static void run_queue(jbi_soft *s, const jbi_policy_event *e, int bands)
{
    int skip = 0, candidates = 0;

    assert(s->queued == e->count);
    save_tiles(s, e->tiles, e->tiles_1x);
    if (s->scaled) {
        /* Include both passes before either runs. A deferred 1x
           write must already be accounted for in the scaled pass. */
        for (int r = 0; r < JBI_TILE_ROWS; ++r)
            s->scaled->different.row[r] |= e->tiles->row[r];
    }
    if (s->scaled && s->scaled->low.kept)
        jbi_low_replace(&s->scaled->low, jbi_soft_entry(s, s->head));
    /* Read/write overlap includes self-sampling, even on one thread
       where the policy need not split such a primitive out. Never
       retain it or work done with a checkpoint or raw access. */
    if (s->scaled && !e->fills_only_1x && !s->checkpoint.active && !s->raw &&
        !jbi_tiles_meet(&s->policy.reads, e->tiles)) {
        jbi_low_history *h = &s->scaled->low;

        if (h->runs == JBI_SOFT_RUNS || jbi_low_conflicts(h, &s->policy.reads, e->tiles))
            finish_low(s);
        if (keep_low(s, &candidates)) {
            const jbi_draw_box *box = &h->run[h->runs - 1].box;
            jbi_prim *restore[2] = {NULL, NULL};

            if (candidates > 1)
                skip = hidden_prefix(s, box, s->head, candidates, s->scale, s->hires.zplane != NULL,
                                     restore);
            dispatch(s, s->head + skip, s->queued - skip, bands, HIGH);
            for (int k = 0; k < 2; ++k)
                if (restore[k])
                    restore[k]->flags |= JBI_F_SEMI;
            s->head = (s->head + s->queued) & (JBI_SOFT_RING - 1);
            s->queued = 0;
            return;
        }
    }
    finish_low(s);
    if (!s->scaled && s->queued > 1 && !jbi_tiles_meet(&s->policy.reads, e->tiles)) {
        jbi_draw_box box = {0};

        for (int i = 0; i < s->queued; ++i)
            if (jbi_box_include(&box, s->queue + i, i == 0))
                candidates = i + 1;
        if (candidates > 1 && jbi_box_inside(&box))
            skip = hidden_prefix(s, &box, 0, candidates, 1, s->target.zplane != NULL, NULL);
    }
    dispatch(s, s->head + skip, s->queued - skip, bands, e->fills_only_1x ? FILLS : BOTH);
    s->queued = 0;
}

static void enqueue(jbi_soft *s, const jbi_policy_event *e)
{
    jbi_prim *q;

    /* Room for the current policy queue always remains once the
       preceding 1x work is finished. */
    if (s->scaled && s->queued + s->scaled->low.kept == JBI_SOFT_RING)
        finish_low(s);
    /* Invalidate saved spans before writing a command over them. */
    if (s->scaled) {
        int index = (s->head + s->queued) & (JBI_SOFT_RING - 1);
        if (index / JBI_SOFT_QUEUE_MAX == s->cache.bank)
            s->cache.bank = -1;
    } else if (s->queued == JBI_SOFT_QUEUE_MAX / 2)
        s->cache.bank = -1;
    q = jbi_soft_entry(s, s->head + s->queued++);

    *q = *e->prim;
    q->tex.clut = e->slot >= 0 ? s->palettes + e->slot : NULL;
}

/* A DRAW with its palette already bound. A live palette can change
   during the draw, so only consider snapshots for reuse. */
static void draw_bound(jbi_soft *s, const jbi_rows *rows, const jbi_prim *p)
{
    if (p->kind == JBI_PRIM_TRI && p->row1 - p->row0 >= 63 && p->tex.clut &&
        jbi_soft_repeat_1x(s, rows, p))
        return;
    jbi_raster_prim(p, rows, &s->target);
}

/* No policy queue (one thread at 1x). A short run of large draws
   can have hidden layers too. There is no policy hazard check in
   this mode: require that no texture or live CLUT overlaps even
   the bounding box before inspecting texels. Otherwise draw every
   layer in order, including self-sampling in row order. */
static void finish_draws(void *user)
{
    jbi_soft *s = user;
    jbi_rows all = {BAND_SHIFT, 1, 0};
    int skip = 0;

    if (s->held > 1) {
        jbi_draw_box box = {0};
        jbi_tiles reads = {{0}}, writes = {{0}};

        for (int i = 0; i < s->held; ++i) {
            const jbi_prim *p = s->layers + i;

            jbi_box_include(&box, p, i == 0);
            jbi_policy_read_tiles(p, &reads, p->tex.clut == NULL);
        }
        if (jbi_box_inside(&box)) {
            jbi_tiles_mark(&writes, box.x0, box.y0, box.x1 - box.x0, box.y1 - box.y0);
            if (!jbi_tiles_meet(&reads, &writes))
                skip = hidden_prefix(s, &box, 0, s->held, 1, s->target.zplane != NULL, NULL);
        }
    }
    for (int i = skip; i < s->held; ++i)
        draw_bound(s, &all, s->layers + i);
    s->held = 0;
}

/* Released at once (no queue: one thread at 1x), every row on
   this thread. Keep small draws on the direct path. */
static void draw_now(jbi_soft *s, const jbi_prim *p, int slot)
{
    jbi_rows all = {BAND_SHIFT, 1, 0};
    jbi_prim one;

    if (p->row1 - p->row0 + 1 >= (1 << TILE_SHIFT) && p->kind != JBI_PRIM_LINE &&
        (p->kind == JBI_PRIM_FILL || (p->row0 <= p->clip_y0 && p->row1 >= p->clip_y1)) &&
        !s->raw && !s->checkpoint.active) {
        jbi_prim *layer = s->layers + s->held++;

        *layer = *p;
        layer->tex.clut = slot >= 0 ? s->palettes + slot : NULL;
        if (s->held == JBI_SOFT_LAYERS)
            finish_draws(s);
        return;
    }
    if (s->held)
        finish_draws(s);
    if (s->checkpoint.active) {
        int x, y, w, h;

        jbi_policy_prim_bounds(p, &x, &y, &w, &h);
        jbi_soft_checkpoint_touch(s, x, y, w, h);
    }
    if (slot < 0) {
        jbi_raster_prim(p, &all, &s->target);
        return;
    }
    one = *p;
    one.tex.clut = s->palettes + slot;
    draw_bound(s, &all, &one);
}

/* The CLUT's entries as the 1x VRAM holds them now, wrapping at x = 1024. */
static void snapshot(jbi_soft *s, const jbi_policy_event *e)
{
    const uint16_t *row = s->vram + (size_t)e->y * JBI_VRAM_W;
    uint16_t *dst = s->palettes + e->slot;

    /* A snapshot can read a held draw. In DRAW mode its slots
       are fresh until the pool wraps back to zero (policy.h). */
    for (int i = 0; i < s->held; ++i) {
        const jbi_prim *p = s->layers + i;

        if (e->slot == 0 || (e->y >= p->row0 && e->y <= p->row1)) {
            finish_draws(s);
            break;
        }
    }
    jbi_soft_low_access(s, e->x, e->y, e->n, 1, 0);
    assert(e->slot + e->n <= s->policy.pool_size);
    memcpy(dst, row + e->x, (size_t)e->first * sizeof *dst);
    memcpy(dst + e->first, row, (size_t)(e->n - e->first) * sizeof *dst);
}

/* What the queue policy decided, carried out (src/raster/policy.h). */
static void soft_event(void *user, const jbi_policy_event *e)
{
    jbi_soft *s = user;

    switch (e->kind) {
    case JBI_POLICY_QUEUE:
        enqueue(s, e);
        break;
    case JBI_POLICY_FLUSH:
        run_queue(s, e, s->threads);
        break;
    case JBI_POLICY_ALONE:
        /* Reading its own pixels: drawn alone, in row order. */
        enqueue(s, e);
        run_queue(s, e, 1);
        break;
    case JBI_POLICY_DRAW:
        draw_now(s, e->prim, e->slot);
        break;
    case JBI_POLICY_SNAPSHOT:
        snapshot(s, e);
        break;
    case JBI_POLICY_PALETTE_MOVE:
        memmove(s->palettes + e->slot, s->palettes + e->from, (size_t)e->n * sizeof *s->palettes);
        break;
    case JBI_POLICY_RESOLVE:
        resolve_tiles(s, e->tiles);
        break;
    case JBI_POLICY_PALETTE_SAVE:
        memcpy(s->checkpoint.palette, s->palettes + e->slot, (size_t)e->n * sizeof *s->palettes);
        break;
    case JBI_POLICY_PALETTE_RESTORE:
        memcpy(s->palettes + e->slot, s->checkpoint.palette, (size_t)e->n * sizeof *s->palettes);
        break;
    default: /* JBI_POLICY_STALE: only the policy keeps stale tiles */
        break;
    }
}

void jbi_soft_flush(jbi_soft *s)
{
    jbi_policy_flush(&s->policy);
}

void jbi_soft_submit(jbi_soft *s, const jbi_prim *p)
{
    jbi_policy_submit(&s->policy, p);
}


/* ------------------------------------------------------------------------ */
/* The backend operations */

static void soft_submit(jbi_backend *b, const jbi_prim *p)
{
    jbi_soft_submit((jbi_soft *)b, p);
}

static void soft_flush(jbi_backend *b)
{
    jbi_soft_flush((jbi_soft *)b);
}

static void soft_set_clut_cache(jbi_backend *b, int on)
{
    jbi_policy_set_clut_cache(&((jbi_soft *)b)->policy, on);
}

/* In command order: queued primitives keep the palettes they have. */
static void soft_clear_cache(jbi_backend *b)
{
    jbi_policy_clear_cache(&((jbi_soft *)b)->policy);
}

static void reset_repeats(jbi_soft *s)
{
    memset(&s->cache, 0, sizeof s->cache);
    s->cache.bank = -1;
}

/* The policy's mode for this configuration (src/raster/policy.h): a queue
   unless one thread draws at 1x, and self-sampling primitives drawn alone
   when the queue's rows are shared between threads. */
static void set_mode(jbi_soft *s)
{
    /* A queue has just been flushed, leaving only the current palette
       at slot zero. On returning to a queue, set_mode moves it back
       there from anywhere in the smaller DRAW pool. */
    reset_repeats(s);
    s->policy.pool_size = s->queue ? JBI_SOFT_PALETTE_POOL : JBI_SOFT_DRAW_PALETTES;
    assert(s->policy.pool_used <= s->policy.pool_size);
    jbi_policy_set_mode(&s->policy, s->queue != NULL ? JBI_SOFT_QUEUE_MAX : 0, s->threads > 1,
                        s->hvram != NULL);
}

/* Drops the scaled VRAM and the queue: drawing at 1x on one thread. */
static void drop_scaled(jbi_soft *s)
{
    jbi_free(&s->alloc, s->hvram);
    jbi_free(&s->alloc, s->scaled);
    jbi_free(&s->alloc, s->queue);
    s->hvram = NULL;
    s->scaled = NULL;
    s->queue = NULL;
}

/* Those threads started: the number there now are for the request. */
static int start_threads(jbi_soft *s, int threads)
{
    threads = jbi_threads_wanted(threads);
    if (threads > 1) {
        int want = threads;

        threads = 1;
        if (jbi_pool_can_grow()) { /* else nothing is allocated for them */
            if (s->pool == NULL)
                s->pool = jbi_pool_create(&s->alloc);
            if (s->pool != NULL)
                threads = jbi_pool_grow(s->pool, want);
        }
        if (threads < want)
            log_msg(s, "jitterbug: started only %d of %d rasterising threads", threads, want);
    }
    return threads < 1 ? 1 : threads;
}

/* backend.h's pool: the rasterising workers, idle between the backend's
   calls. */
static jbi_pool *soft_pool(jbi_backend *b, int *workers)
{
    jbi_soft *s = (jbi_soft *)b;

    *workers = s->pool != NULL && s->threads > 1 ? s->threads : 1;
    return *workers > 1 ? s->pool : NULL;
}

static int soft_set_threads(jbi_backend *b, int threads)
{
    jbi_soft *s = (jbi_soft *)b;

    jbi_soft_flush(s);
    threads = jbi_threads_wanted(threads); /* once: "automatic" asks the host */
    if (s->queue == NULL && threads > 1 && jbi_pool_can_grow()) {
        /* 1x on one thread until now, drawing each primitive at once. The
           queue comes before the threads, so that without it none start;
           a build that can start none needs no queue either. */
        s->queue = jbi_calloc(&s->alloc, JBI_SOFT_QUEUE_MAX, sizeof(jbi_prim));
        if (s->queue == NULL) {
            log_msg(s, "jitterbug: no memory for the primitive queue; still drawing on %d "
                       "thread(s)", s->threads);
            return 0;
        }
    }
    threads = start_threads(s, threads);
    if (s->queue != NULL && threads == 1 && s->hvram == NULL) {
        jbi_free(&s->alloc, s->queue);
        s->queue = NULL;
    }
    s->threads = threads;
    set_mode(s);
    return threads;
}

/* A depth plane of zwin columns at scale n, every pixel +INFINITY, or
   NULL without memory. */
static uint32_t *zplane_new(jbi_soft *s, int zwin, int n)
{
    size_t count = (size_t)zwin * n * (size_t)JBI_VRAM_H * n, i;
    uint32_t *z = jbi_calloc(&s->alloc, count, sizeof *z);

    if (z != NULL)
        for (i = 0; i < count; ++i)
            z[i] = JBI_DEPTH_FAR;
    return z;
}

/* The passes' depth targets: the plane in the pass displayed. */
static void zbind(jbi_soft *s)
{
    int n = s->scale;
    /* none while a checkpoint is active (backend.h, depth) */
    uint32_t *z = s->checkpoint.active ? NULL : s->zplane;

    s->target.zplane = s->hvram == NULL ? z : NULL;
    s->target.zw = s->zwin;
    s->hires.zplane = s->hvram != NULL ? z : NULL;
    s->hires.zw = s->zwin * n;
}

static int soft_depth(jbi_backend *b, int width)
{
    jbi_soft *s = (jbi_soft *)b;
    uint32_t *z = NULL;

    jbi_soft_flush(s);
    if (width > 0) {
        z = zplane_new(s, width, s->scale);
        if (z == NULL)
            return JBI_CREATE_NO_MEMORY;
    }
    jbi_free(&s->alloc, s->zplane);
    s->zplane = z;
    reset_repeats(s);
    s->zwin = width > 0 ? width : 0;
    s->zscale = s->scale;
    zbind(s);
    return JBI_CREATE_OK;
}

static int soft_configure(jbi_backend *b, int scale, int dither, int threads)
{
    jbi_soft *s = (jbi_soft *)b;
    int i, fresh = 1; /* fresh: the scaled VRAM is a new one, to be filled */

    jbi_policy_configure(&s->policy);
    finish_low(s);
    if (scale < 1)
        scale = 1;
    if (scale > JBI_MAX_SCALE)
        scale = JBI_MAX_SCALE;
    threads = start_threads(s, threads);

    /* Everything the new scale needs before anything changes: its scaled
       VRAM, with depth export its depth plane, and the primitive queue a
       scaled VRAM is drawn through. Without memory for any of them the old
       scale stays, its picture and depths untouched (jitterbug.h,
       jb_set_scale). */
    {
        uint16_t *hvram = NULL;
        jbi_soft_scaled *scaled = NULL;
        uint32_t *zplane = NULL; /* the depth plane at a new scale */
        jbi_prim *queue = NULL;
        int ok = 1;

        if (scale > 1) {
            hvram = jbi_calloc(&s->alloc, (size_t)JBI_VRAM_W * scale * JBI_VRAM_H * scale,
                               sizeof(uint16_t));
            /* The extra queue bank is independent of the scale. */
            scaled = s->scaled ? s->scaled : jbi_calloc(&s->alloc, 1, sizeof *scaled);
            ok = hvram != NULL && scaled != NULL;
        }
        if (ok && s->zplane != NULL && scale != s->zscale) {
            zplane = zplane_new(s, s->zwin, scale);
            ok = zplane != NULL;
        }
        if (ok && scale > 1 && s->queue == NULL) {
            queue = jbi_calloc(&s->alloc, JBI_SOFT_QUEUE_MAX, sizeof(jbi_prim));
            ok = queue != NULL;
        }
        if (!ok) {
            int old = s->hvram != NULL ? s->scale : 1;

            log_msg(s, "jitterbug: no memory for %dx internal resolution; drawing at %dx", scale,
                    old);
            jbi_free(&s->alloc, hvram);
            if (scaled != s->scaled)
                jbi_free(&s->alloc, scaled);
            jbi_free(&s->alloc, zplane);
            jbi_free(&s->alloc, queue);
            scale = old;
            fresh = 0;
        } else {
            jbi_free(&s->alloc, s->hvram);
            if (scaled != s->scaled)
                jbi_free(&s->alloc, s->scaled);
            s->hvram = hvram;
            s->scaled = scaled;
            s->head = 0;
            if (zplane != NULL) {
                jbi_free(&s->alloc, s->zplane);
                s->zplane = zplane;
                s->zscale = scale;
            }
            if (queue != NULL)
                s->queue = queue;
        }
    }
    /* A scaled VRAM has its queue (above); 1x on more than one thread
       needs one too. Without memory for it, one thread draws each
       primitive at once, at the scale as it is (1x). */
    if (s->queue == NULL && threads > 1) {
        s->queue = jbi_calloc(&s->alloc, JBI_SOFT_QUEUE_MAX, sizeof(jbi_prim));
        if (s->queue == NULL) {
            log_msg(s, "jitterbug: no memory for the primitive queue; drawing on one thread");
            threads = 1;
        }
    }
    if (s->queue != NULL && threads == 1 && s->hvram == NULL) {
        jbi_free(&s->alloc, s->queue);
        s->queue = NULL;
    }
    s->scale = scale;
    s->threads = threads;
    s->dither = dither;
    if (s->hvram != NULL && fresh) {
        for (i = 0; i < JBI_VRAM_W * scale; ++i)
            s->scaled->dither_col[i] = (uint8_t)((i / scale) & 3);
        /* Before the first configuration binds the target, both
           planes are freshly zeroed by jbi_calloc. Later scale
           changes must expand the existing 1x picture. */
        if (s->target.vram != NULL)
            jbi_soft_replicate(s);
    }
    s->target.vram = s->vram;
    s->target.dither_off = scale == 1 && dither == 0;
    s->target.persp = s->hvram == NULL;
    s->hires.pix = s->hvram;
    s->hires.scale = scale;
    s->hires.width = JBI_VRAM_W * scale;
    s->hires.dither = dither > 0;
    s->hires.dither_col = s->scaled ? s->scaled->dither_col : NULL;
    s->hires.vram = s->vram;
    zbind(s);
    set_mode(s);
    return scale;
}

static int soft_threads(const jbi_backend *b)
{
    return ((const jbi_soft *)b)->threads;
}

static void soft_destroy(jbi_backend *b)
{
    jbi_soft *s = (jbi_soft *)b;
    jbi_allocator alloc = s->alloc;

    jbi_soft_flush(s);
    jbi_pool_destroy(s->pool);
    drop_scaled(s);
    jbi_free(&alloc, s->zplane);
    jbi_free(&alloc, s->checkpoint.lo.pixels);
    jbi_free(&alloc, s->checkpoint.hi.pixels);
    jbi_free(&alloc, s->palettes);
    jbi_free(&alloc, s->vram);
    jbi_free(&alloc, s);
}

/* ------------------------------------------------------------------------ */
/* The test-only operations (backend.h): each is what the seed's trace op
   did to this backend, so they are thin over the functions soft.h gives
   tests and tools. */

static uint16_t *plane_pixels(jbi_soft *s, int plane, int *width)
{
    if (s->held)
        finish_draws(s);
    if (plane == JBI_PLANE_1X)
        finish_low(s);
    *width = plane == JBI_PLANE_1X ? JBI_VRAM_W : JBI_VRAM_W * s->scale;
    return plane == JBI_PLANE_1X ? s->vram : s->hvram;
}

static int test_plane_size(const jbi_backend *b, int plane, int *width, int *height)
{
    const jbi_soft *s = (const jbi_soft *)b;
    int n = plane == JBI_PLANE_1X ? 1 : s->hvram != NULL ? s->scale : 0;

    *width = JBI_VRAM_W * n;
    *height = JBI_VRAM_H * n;
    return n != 0;
}

static void test_read_raw(jbi_backend *b, int plane, int x, int y, int w, int h, uint16_t *dst)
{
    int width;
    const uint16_t *src = plane_pixels((jbi_soft *)b, plane, &width);

    assert(src != NULL);
    for (int r = 0; r < h; ++r)
        memcpy(dst + (size_t)r * w, src + (size_t)(y + r) * width + x, (size_t)w * sizeof *dst);
}

static void test_write_raw(jbi_backend *b, int plane, int x, int y, int w, int h,
                           const uint16_t *src)
{
    jbi_soft *s = (jbi_soft *)b;
    int width;
    uint16_t *dst = plane_pixels(s, plane, &width);

    assert(dst != NULL && !s->checkpoint.active);
    if (s->scaled)
        memset(&s->scaled->different, 0xff, sizeof s->scaled->different);
    for (int r = 0; r < h; ++r)
        memcpy(dst + (size_t)(y + r) * width + x, src + (size_t)r * w, (size_t)w * sizeof *dst);
}

static void test_resolve(jbi_backend *b)
{
    resolve_all((jbi_soft *)b);
}

static void test_lowres_resolve(jbi_backend *b, int x, int y, int w, int h)
{
    jbi_soft_lowres_resolve((jbi_soft *)b, x, y, w, h);
}

static void test_lowres_mark(jbi_backend *b, int x, int y, int w, int h)
{
    jbi_soft_lowres_mark((jbi_soft *)b, x, y, w, h);
}

static void test_replicate(jbi_backend *b)
{
    jbi_soft_replicate((jbi_soft *)b);
}

static void test_persp_spans(const jbi_backend *b, int *span, int *span_1x)
{
    jbi_soft_persp_spans((const jbi_soft *)b, span, span_1x);
}

static void test_depth_size(const jbi_backend *b, int *width, int *height)
{
    const jbi_soft *s = (const jbi_soft *)b;

    *width = s->zplane != NULL ? s->zwin * s->scale : 0;
    *height = s->zplane != NULL ? JBI_VRAM_H * s->scale : 0;
}

static void test_read_depth(jbi_backend *b, int x, int y, int w, int h, uint32_t *dst)
{
    jbi_soft *s = (jbi_soft *)b;
    size_t zw = (size_t)s->zwin * s->scale;

    if (s->held)
        finish_draws(s);
    assert(s->zplane != NULL);
    for (int r = 0; r < h; ++r)
        memcpy(dst + (size_t)r * w, s->zplane + (size_t)(y + r) * zw + x, (size_t)w * sizeof *dst);
}

static int span_or(int span, int fallback)
{
    return span >= 1 && span <= JBI_PERSP_SPAN_MAX ? span : fallback;
}

jbi_backend *jbi_soft_create(const jbi_config *cfg, int *scale)
{
    jbi_soft *s = jbi_calloc(&cfg->alloc, 1, sizeof *s);

    if (s == NULL)
        return NULL;
    s->alloc = cfg->alloc;
    s->vram = jbi_calloc(&s->alloc, (size_t)JBI_VRAM_W * JBI_VRAM_H, sizeof(uint16_t));
    s->palettes = jbi_calloc(&s->alloc, JBI_SOFT_PALETTE_POOL, sizeof(uint16_t));
    if (s->vram == NULL || s->palettes == NULL) {
        jbi_free(&cfg->alloc, s->vram);
        jbi_free(&cfg->alloc, s->palettes);
        jbi_free(&cfg->alloc, s);
        return NULL;
    }
    s->base.destroy = soft_destroy;
    s->base.configure = soft_configure;
    s->base.threads = soft_threads;
    s->base.set_threads = soft_set_threads;
    s->base.pool = soft_pool;
    s->base.set_exact_1x = soft_set_exact_1x;
    s->base.set_clut_cache = soft_set_clut_cache;
    s->base.clear_cache = soft_clear_cache;
    s->base.submit = soft_submit;
    s->base.fill = jbi_soft_fill;
    s->base.load = jbi_soft_load;
    s->base.store = jbi_soft_store;
    s->base.store_1x = jbi_soft_store_1x;
    s->base.copy = jbi_soft_copy;
    s->base.flush = soft_flush;
    s->base.checkpoint_begin = soft_checkpoint_begin;
    s->base.checkpoint_rollback = soft_checkpoint_rollback;
    s->base.scanout = jbi_soft_scanout;
    s->base.scanout_rgba = jbi_soft_scanout_rgba;
    s->base.depth = soft_depth;
    s->base.depth_scanout = jbi_soft_depth_scanout;
    s->test.plane_size = test_plane_size;
    s->test.read_raw = test_read_raw;
    s->test.write_raw = test_write_raw;
    s->test.resolve = test_resolve;
    s->test.lowres_resolve = test_lowres_resolve;
    s->test.lowres_mark = test_lowres_mark;
    s->test.replicate = test_replicate;
    s->test.persp_spans = test_persp_spans;
    s->test.depth_size = test_depth_size;
    s->test.read_depth = test_read_depth;
    s->base.test = &s->test;
    s->base.kind = JBI_BACKEND_SOFTWARE;
    s->log = cfg->log;
    s->log_user = cfg->log_user;
    /* Cannot fail: the pool is large enough (soft_state.h). */
    (void)jbi_policy_init(&s->policy, JBI_SOFT_PALETTE_POOL, cfg->exact_1x, soft_event, s);
    s->policy.finish_draws = finish_draws;
    s->target.persp_span = span_or(cfg->persp_span_1x, JBI_PERSP_SPAN_1X);
    s->hires.persp_span = span_or(cfg->persp_span, JBI_PERSP_SPAN);
    /* Records name a primitive's palette by its place in the pool. */
    s->target.palettes = s->palettes;
    s->hires.palettes = s->palettes;
    s->scale = 1;
    s->threads = 1;
    s->dither = -1;
    *scale = soft_configure(&s->base, cfg->scale, cfg->dither, cfg->threads);
    return &s->base;
}

jbi_backend *jbi_soft_factory(const jbi_config *cfg, void *user, int *scale,
                              jbi_create_status *status)
{
    jbi_backend *b = jbi_soft_create(cfg, scale);

    (void)user;
    *status = b != NULL ? JBI_CREATE_OK : JBI_CREATE_NO_MEMORY;
    return b;
}

/* ------------------------------------------------------------------------ */
/* Tests and tools (soft.h) */

jbi_soft *jbi_soft_from(jbi_backend *b)
{
    return b != NULL && b->destroy == soft_destroy ? (jbi_soft *)b : NULL;
}

uint16_t *jbi_soft_vram_raw(jbi_soft *s)
{
    if (s->held)
        finish_draws(s);
    finish_low(s);
    s->raw = 1;
    return s->vram;
}

uint16_t *jbi_soft_scaled_raw(jbi_soft *s)
{
    if (s->scaled)
        memset(&s->scaled->different, 0xff, sizeof s->scaled->different);
    return s->hvram;
}

uint16_t *jbi_soft_hires_vram(jbi_soft *s, int *width, int *height)
{
    jbi_soft_flush(s);
    *width = JBI_VRAM_W * s->scale;
    *height = JBI_VRAM_H * s->scale;
    return s->hvram != NULL ? jbi_soft_scaled_raw(s) : jbi_soft_vram_raw(s);
}

void jbi_soft_vram_changed(jbi_soft *s)
{
    jbi_soft_flush(s);
    jbi_soft_replicate(s);
}

void jbi_soft_persp_spans(const jbi_soft *s, int *span, int *span_1x)
{
    *span = s->hires.persp_span;
    *span_1x = s->target.persp_span;
}
