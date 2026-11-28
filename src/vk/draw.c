/*
 * The Vulkan backend's queue of primitives and how it is drawn (vk.c,
 * "Drawing"): the records of the primitives this version draws (fills and
 * untextured triangles at 1x, src/raster/setup.h), the 32x32-pixel tiles
 * each may write, and the dispatches of draw.comp that draw them, binned
 * into those tiles on the CPU.
 */
#include <stddef.h>
#include <string.h>

#include "vk/vk_state.h"

enum {
    TILES = JBI_TILE_ROWS * JBI_TILE_COLS,
    TRI_WORDS = sizeof(jbi_tri_rec) / 4,
    FILL_WORDS = sizeof(jbi_fill_rec) / 4,
    /* A dispatch's tile headers: the tile, the first of its entries in
       the record lists, and how many. */
    HEAD_WORDS = 3,
};

/* draw.comp reads the records by these word offsets and kinds. */
#define WORD(T, m, w) _Static_assert(offsetof(T, m) == (w) * 4, "draw.comp: " #T "." #m)
WORD(jbi_fill_rec, kind, 0);
WORD(jbi_fill_rec, x, 1);
WORD(jbi_fill_rec, y, 2);
WORD(jbi_fill_rec, w, 3);
WORD(jbi_fill_rec, h, 4);
WORD(jbi_fill_rec, color, 5);
WORD(jbi_tri_rec, d.kind, 0);
WORD(jbi_tri_rec, d.mode, 1);
WORD(jbi_tri_rec, d.x0, 2);
WORD(jbi_tri_rec, d.y0, 3);
WORD(jbi_tri_rec, d.x1, 4);
WORD(jbi_tri_rec, d.y1, 5);
WORD(jbi_tri_rec, d.semi_mode, 7);
WORD(jbi_tri_rec, d.set_mask, 8);
WORD(jbi_tri_rec, d.r, 9);
WORD(jbi_tri_rec, d.g, 10);
WORD(jbi_tri_rec, d.b, 11);
WORD(jbi_tri_rec, start, 22);
WORD(jbi_tri_rec, dx, 32);
WORD(jbi_tri_rec, dy, 42);
WORD(jbi_tri_rec, ax, 52);
WORD(jbi_tri_rec, ay, 53);
WORD(jbi_tri_rec, tx, 54);
WORD(jbi_tri_rec, ty, 55);
WORD(jbi_tri_rec, mx, 56);
WORD(jbi_tri_rec, my, 57);
WORD(jbi_tri_rec, bx, 58);
WORD(jbi_tri_rec, by, 59);
WORD(jbi_tri_rec, cross, 60);
#undef WORD
_Static_assert(JBI_PRIM_TRI == 0 && JBI_PRIM_FILL == 3, "draw.comp: the kinds");
_Static_assert(JBI_RM_GOURAUD == 1 && JBI_RM_SEMI == 4 && JBI_RM_DITHER == 8 &&
                   JBI_RM_CHECK_MASK == 16,
               "draw.comp: the mode bits");
_Static_assert(sizeof(jbi_tri_rec) % 4 == 0 && sizeof(jbi_fill_rec) % 4 == 0, "whole words");
/* One record alone, on every tile, always fits a dispatch. */
_Static_assert(sizeof(jbi_tri_rec) + TILES * (HEAD_WORDS + 1) * 4 <= JBI_VK_CHUNK,
               "a dispatch holds any one record");
_Static_assert(JBI_VK_CHUNK <= JBI_VK_STAGING, "a dispatch fits a batch's staging");

int jbi_vk_queue_alloc(jbi_vk *s)
{
    s->recs = jbi_calloc(&s->alloc, JBI_VK_QUEUE_MAX, sizeof(jbi_tri_rec));
    s->rec_at = jbi_calloc(&s->alloc, JBI_VK_QUEUE_MAX + 1, sizeof *s->rec_at);
    s->rec_tiles = jbi_calloc(&s->alloc, JBI_VK_QUEUE_MAX, sizeof *s->rec_tiles);
    s->nrecs = 0;
    s->released = 0;
    return s->recs != NULL && s->rec_at != NULL && s->rec_tiles != NULL ? JBI_VK_OK
                                                                        : JBI_VK_NO_MEMORY;
}

void jbi_vk_queue_free(jbi_vk *s)
{
    jbi_free(&s->alloc, s->recs);
    jbi_free(&s->alloc, s->rec_at);
    jbi_free(&s->alloc, s->rec_tiles);
    s->recs = NULL;
    s->rec_at = NULL;
    s->rec_tiles = NULL;
}

int jbi_vk_draws(const jbi_prim *p)
{
    return p->kind == JBI_PRIM_FILL || (p->kind == JBI_PRIM_TRI && !(p->flags & JBI_F_TEXTURED));
}

/* ------------------------------------------------------------------------ */
/* The tiles a triangle may write */

static int floor_div(int n, int d) /* d > 0 */
{
    int q = n / d;

    return (n % d != 0 && n < 0) ? q - 1 : q;
}

/* The first column at or right of the edge a-b on row y, as the record's
   rule (setup.h) and the software backend (src/soft/raster.c, edge_x) give
   it: ay < by, ay <= y <= by. */
static int edge_x(int ax, int ay, int bx, int by, int y)
{
    int dy = by - ay;

    return -floor_div(-(ax * dy + (y - ay) * (bx - ax)), dy);
}

/* Row y's span [*l, *r) before the bounds, y in the record's rows. */
static void row_span(const jbi_tri_rec *t, int y, int *l, int *r)
{
    int a = edge_x(t->tx, t->ty, t->bx, t->by, y);
    int b = y < t->my ? edge_x(t->tx, t->ty, t->mx, t->my, y)
                      : edge_x(t->mx, t->my, t->bx, t->by, y);

    *l = t->cross < 0 ? b : a;
    *r = t->cross < 0 ? a : b;
}

/*
 * The tiles of each tile row that the triangle's spans can reach. On the
 * rows ya..yb a tile row has of the record's, the spans' left ends are
 * one edge's columns and their right ends another's (the long edge, or
 * the short edge top-mid on rows above my and mid-bot from my on). An
 * edge's column, ceil of a linear function of y, is monotonic in y, so
 * over rows one edge serves it is least and greatest at their first and
 * last; those are among ya, yb, my - 1 and my. So the least left end and
 * the greatest right end over the four (those in ya..yb) bound every
 * span: no pixel the triangle covers lies outside the tiles marked, which
 * are those of [least left, greatest right) within the bounds
 * (vk_backend checks it against every row of many triangles).
 */
void jbi_vk_tri_tiles(const jbi_tri_rec *t, jbi_tiles *out)
{
    for (int row = t->d.y0 >> JBI_TILE_SHIFT; row <= t->d.y1 >> JBI_TILE_SHIFT; ++row) {
        int ya = row << JBI_TILE_SHIFT, yb = ya + (1 << JBI_TILE_SHIFT) - 1;
        int ys[4], lo = t->d.x1 + 1, hi = t->d.x0;

        ya = ya < t->d.y0 ? t->d.y0 : ya;
        yb = yb > t->d.y1 ? t->d.y1 : yb;
        ys[0] = ya;
        ys[1] = yb;
        ys[2] = t->my - 1;
        ys[3] = t->my;
        for (int i = 0; i < 4; ++i) {
            int l, r;

            if (ys[i] < ya || ys[i] > yb)
                continue;
            row_span(t, ys[i], &l, &r);
            lo = l < lo ? l : lo;
            hi = r > hi ? r : hi;
        }
        lo = lo < t->d.x0 ? t->d.x0 : lo;
        hi = hi > t->d.x1 + 1 ? t->d.x1 + 1 : hi;
        if (lo < hi)
            jbi_tiles_mark(out, lo, ya, hi - lo, 1);
    }
}

/* ------------------------------------------------------------------------ */
/* The queue */

void jbi_vk_queue_add(jbi_vk *s, const jbi_prim *p)
{
    uint32_t *at, words;
    jbi_tiles *t;
    jbi_pass ps;

    if (s->nrecs == JBI_VK_QUEUE_MAX)
        jbi_vk_draw_queue(s); /* never: the policy's queue flushes at that count */
    at = s->recs + s->rec_at[s->nrecs];
    t = &s->rec_tiles[s->nrecs];
    /* The software backend's 1x pass with no scaled one (src/soft/soft.c,
       soft_configure): dithered unless dithering is off, perspective
       where there is any (not for what this version draws). */
    memset(&ps, 0, sizeof ps);
    ps.scale = 1;
    ps.dither = s->dither != 0;
    ps.persp = 1;
    ps.persp_span = s->persp_span_1x;
    ps.palettes = NULL; /* nothing drawn here has a palette */
    memset(t, 0, sizeof *t);
    if (p->kind == JBI_PRIM_FILL) {
        jbi_fill_rec f;

        jbi_rec_fill(&f, p, &ps);
        memcpy(at, &f, sizeof f);
        jbi_tiles_mark(t, f.x, f.y, f.w, f.h);
        words = FILL_WORDS;
    } else if (jbi_vk_draws(p)) {
        jbi_tri_rec r;

        if (!jbi_rec_tri(&r, p, &ps))
            return; /* draws nothing (setup.h) */
        memcpy(at, &r, sizeof r);
        jbi_vk_tri_tiles(&r, t);
        words = TRI_WORDS;
    } else {
        return;
    }
    s->rec_at[s->nrecs + 1] = s->rec_at[s->nrecs] + words;
    ++s->nrecs;
}

/* The tiles of a set, and how many. */
static uint32_t tile_count(const jbi_tiles *t)
{
    uint32_t n = 0;

    for (int r = 0; r < JBI_TILE_ROWS; ++r)
        n += (uint32_t)__builtin_popcount(t->row[r]);
    return n;
}

/*
 * The queue in dispatches of draw.comp, in order (vk.c, "Drawing"). Each
 * takes the next records whose staging fits JBI_VK_CHUNK: the records as
 * they are, one header per tile with records (the tile, column | row <<
 * 5, and its entries' first and count), and the entries, the records'
 * word offsets tile by tile in queue order. A barrier comes between
 * dispatches (batch.c), so a later one draws over an earlier one.
 */
void jbi_vk_draw_queue(jbi_vk *s)
{
    int first = 0;

    s->released = 0;
    while (first < s->nrecs && !s->failed) {
        uint32_t count[TILES] = {0}, at[TILES], bins = 0, ntiles = 0, pos = 0, push[3], off;
        uint32_t base = s->rec_at[first], *recs, *head, *index;
        size_t bytes;
        int end = first;

        /* As many records as fit, with room for every tile's header. */
        while (end < s->nrecs) {
            uint32_t n = tile_count(&s->rec_tiles[end]);
            size_t words = (size_t)(s->rec_at[end + 1] - base) + TILES * HEAD_WORDS + bins + n;

            if (end > first && words * 4 > JBI_VK_CHUNK)
                break;
            bins += n;
            for (int r = 0; r < JBI_TILE_ROWS; ++r)
                for (uint32_t m = s->rec_tiles[end].row[r]; m != 0; m &= m - 1)
                    ++count[r * JBI_TILE_COLS + __builtin_ctz(m)];
            ++end;
        }
        for (int i = 0; i < TILES; ++i)
            ntiles += count[i] != 0;
        bytes = ((size_t)(s->rec_at[end] - base) + ntiles * HEAD_WORDS + bins) * 4;
        if (ntiles == 0) { /* records that draw no pixel: nothing to dispatch */
            first = end;
            continue;
        }
        if (!jbi_vk_reserve(s, bytes, &off))
            break;
        recs = jbi_vk_staged(s, off);
        memcpy(recs, s->recs + base, (size_t)(s->rec_at[end] - base) * 4);
        head = recs + (s->rec_at[end] - base);
        index = head + ntiles * HEAD_WORDS;
        for (int i = 0; i < TILES; ++i) {
            if (count[i] == 0)
                continue;
            *head++ = (uint32_t)i;
            *head++ = pos;
            *head++ = count[i];
            at[i] = pos;
            pos += count[i];
        }
        for (int k = first; k < end; ++k)
            for (int r = 0; r < JBI_TILE_ROWS; ++r)
                for (uint32_t m = s->rec_tiles[k].row[r]; m != 0; m &= m - 1)
                    index[at[r * JBI_TILE_COLS + __builtin_ctz(m)]++] = s->rec_at[k] - base;
        push[0] = off / 4;
        push[1] = push[0] + (s->rec_at[end] - base);
        push[2] = push[1] + ntiles * HEAD_WORDS;
        jbi_vk_dispatch(s, JBI_VK_PIPE_DRAW, push, sizeof push, ntiles, 1);
        first = end;
    }
    /* Drawn, or (the device failed) never to be. */
    s->nrecs = 0;
}
