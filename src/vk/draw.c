/*
 * The Vulkan backend's queue of primitives and how it is drawn (vk.c,
 * "Drawing"): the records of the primitives this version draws (fills,
 * triangles, untextured and textured, lines and rectangles in the 1x
 * pass, src/raster/setup.h, and fills in the scaled pass too), the
 * 32x32-pixel tiles each may write and those it reads, the passes each is
 * drawn in, and the dispatches of draw.comp that draw them, binned into
 * those tiles on the CPU, a pass at a time, or one record alone, drawn
 * serially.
 */
#include <stddef.h>
#include <string.h>

#include "vk/vk_state.h"

enum {
    TILES = JBI_TILE_ROWS * JBI_TILE_COLS,
    TRI_WORDS = sizeof(jbi_tri_rec) / 4,
    FILL_WORDS = sizeof(jbi_fill_rec) / 4,
    LINE_WORDS = sizeof(jbi_line_rec) / 4,
    RECT_WORDS = sizeof(jbi_rect_rec) / 4,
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
WORD(jbi_tri_rec, d.depth, 6);
WORD(jbi_tri_rec, d.semi_mode, 7);
WORD(jbi_tri_rec, d.set_mask, 8);
WORD(jbi_tri_rec, d.r, 9);
WORD(jbi_tri_rec, d.g, 10);
WORD(jbi_tri_rec, d.b, 11);
/* texture.glsl's REC_* */
WORD(jbi_tri_rec, d.tpx, 12);
WORD(jbi_tri_rec, d.tpy, 13);
WORD(jbi_tri_rec, d.clut_x, 14);
WORD(jbi_tri_rec, d.clut_y, 15);
WORD(jbi_tri_rec, d.and_x, 16);
WORD(jbi_tri_rec, d.or_x, 17);
WORD(jbi_tri_rec, d.and_y, 18);
WORD(jbi_tri_rec, d.or_y, 19);
WORD(jbi_tri_rec, d.clut, 20);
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
WORD(jbi_line_rec, c, 22);
WORD(jbi_line_rec, cs, 28);
WORD(jbi_line_rec, ax, 34);
WORD(jbi_line_rec, ay, 35);
WORD(jbi_line_rec, dx, 36);
WORD(jbi_line_rec, dy, 37);
WORD(jbi_line_rec, steps, 38);
WORD(jbi_line_rec, x_major, 39);
WORD(jbi_line_rec, sgn, 40);
/* rect_line.glsl's (its draw state as the triangle's) */
WORD(jbi_rect_rec, d.depth, 6);
WORD(jbi_rect_rec, d.clut, 20);
WORD(jbi_rect_rec, ox, 22);
WORD(jbi_rect_rec, oy, 23);
WORD(jbi_rect_rec, u, 24);
WORD(jbi_rect_rec, v, 25);
WORD(jbi_rect_rec, du, 26);
WORD(jbi_rect_rec, dv, 27);
/* draw.comp's TRI_PERSP, and texture.glsl's PERSP_* from there */
WORD(jbi_tri_rec, persp, 62);
WORD(jbi_persp_rec, zeta, 0);
WORD(jbi_persp_rec, d0, 6);
WORD(jbi_persp_rec, ddx, 12);
WORD(jbi_persp_rec, ddy, 18);
WORD(jbi_persp_rec, xa, 24);
WORD(jbi_persp_rec, ya, 25);
WORD(jbi_persp_rec, count, 26);
WORD(jbi_persp_rec, span, 27);
WORD(jbi_persp_rec, attr, 28);
#undef WORD
_Static_assert(JBI_PRIM_TRI == 0 && JBI_PRIM_RECT == 1 && JBI_PRIM_LINE == 2 &&
                   JBI_PRIM_FILL == 3,
               "draw.comp: the kinds");
_Static_assert(JBI_RM_GOURAUD == 1 && JBI_RM_RAW == 2 && JBI_RM_SEMI == 4 && JBI_RM_DITHER == 8 &&
                   JBI_RM_CHECK_MASK == 16 && JBI_RM_PERSP == 32,
               "draw.comp: the mode bits");
_Static_assert(JBI_REC_NO_CLUT < 0, "texture.glsl: no palette is a negative slot");
_Static_assert(JBI_PERSP_ATTRS == 5, "texture.glsl: u, v, r, g, b");
_Static_assert(sizeof(jbi_tri_rec) % 4 == 0 && sizeof(jbi_fill_rec) % 4 == 0 &&
                   sizeof(jbi_line_rec) % 4 == 0 && sizeof(jbi_rect_rec) % 4 == 0,
               "whole words");
/* The queue holds JBI_VK_QUEUE_MAX of the largest record. */
_Static_assert(sizeof(jbi_line_rec) <= sizeof(jbi_tri_rec) &&
                   sizeof(jbi_rect_rec) <= sizeof(jbi_tri_rec) &&
                   sizeof(jbi_fill_rec) <= sizeof(jbi_tri_rec),
               "a triangle's record is the largest");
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
    /* Every kind, at 1x. */
    return p->kind == JBI_PRIM_FILL || p->kind == JBI_PRIM_LINE || p->kind == JBI_PRIM_TRI ||
           p->kind == JBI_PRIM_RECT;
}

int jbi_vk_scaled_draws(const jbi_prim *p)
{
    /* Fills; and a primitive with no scaled pass to draw: one drawn in
       the 1x pass alone (JBI_F_NO_SCALED) or with no rows. The other
       kinds' scaled passes are not drawn yet (draw.comp, "Scaled"). */
    return p->kind == JBI_PRIM_FILL || (p->flags & JBI_F_NO_SCALED) || p->row0 > p->row1;
}

/* The passes p's records are drawn in (JBI_VK_PASS_*), as the software
   backend's flush draws them (src/soft/soft.c, run_worker): the 1x pass
   unless the 1x plane skips everything but fills (the policy's stale
   tiles), and above 1x the scaled pass, which this version draws for
   fills only. */
static int passes(const jbi_vk *s, const jbi_prim *p)
{
    int fill = p->kind == JBI_PRIM_FILL;
    int pass = fill || !jbi_policy_skips_1x(&s->policy) ? JBI_VK_PASS_1X : 0;

    if (s->scale > 1 && fill)
        pass |= JBI_VK_PASS_SCALED;
    return pass;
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
/* The tiles a line may write */

/* The minor offset at step i (num = i d), as setup.h and the software
   backend (src/soft/raster.c, line_minor) round it: steps > 0. */
static int line_minor(int num, int steps, int half_up)
{
    return floor_div(2 * num + steps - (half_up ? 0 : 1), 2 * steps);
}

/* The minor coordinate of the line's pixel at major coordinate m (in the
   record's bounds along the major axis, so its step is in [0, steps]). */
static int line_at(const jbi_line_rec *l, int m)
{
    if (l->steps == 0)
        return l->x_major ? l->ay : l->ax;
    if (l->x_major)
        return l->ay + line_minor(l->sgn * (m - l->ax) * l->dy, l->steps, 1);
    return l->ax + line_minor(l->sgn * (m - l->ay) * l->dx, l->steps, 0);
}

/*
 * Exactly the tiles holding a pixel the line draws. A line has one pixel
 * per major coordinate (x along x, y along y) in [ax, ax + sgn steps],
 * and its minor coordinate moves monotonically and by at most one a step
 * (|minor difference| <= steps). So for each tile column (tile row along
 * y) the line crosses within the record's bounds, its pixels there take
 * every minor coordinate between those at the first and the last major
 * coordinate in it; the pixels drawn, those of them inside the bounds'
 * minor range, take every coordinate of that range's overlap, and the
 * tiles marked are those of the overlap, no more and no fewer
 * (vk_backend checks both against every pixel of many lines).
 */
void jbi_vk_line_tiles(const jbi_line_rec *l, jbi_tiles *out)
{
    int lo0 = l->x_major ? l->d.x0 : l->d.y0, hi0 = l->x_major ? l->d.x1 : l->d.y1;
    int mlo = l->x_major ? l->d.y0 : l->d.x0, mhi = l->x_major ? l->d.y1 : l->d.x1;

    for (int t = lo0 >> JBI_TILE_SHIFT; t <= hi0 >> JBI_TILE_SHIFT; ++t) {
        int a = t << JBI_TILE_SHIFT, b = a + (1 << JBI_TILE_SHIFT) - 1, ma, mb, lo, hi;

        a = a < lo0 ? lo0 : a;
        b = b > hi0 ? hi0 : b;
        ma = line_at(l, a);
        mb = line_at(l, b);
        lo = ma < mb ? ma : mb;
        hi = ma > mb ? ma : mb;
        lo = lo < mlo ? mlo : lo;
        hi = hi > mhi ? mhi : hi;
        if (lo > hi)
            continue;
        if (l->x_major)
            jbi_tiles_mark(out, a, lo, b - a + 1, hi - lo + 1);
        else
            jbi_tiles_mark(out, lo, a, hi - lo + 1, b - a + 1);
    }
}

/* ------------------------------------------------------------------------ */
/* The queue */

/* A line's record at `at` and its tiles; its words, 0 if it draws
   nothing. */
static uint32_t add_line(uint32_t *at, jbi_tiles *t, const jbi_prim *p, const jbi_pass *ps)
{
    jbi_line_rec r;

    if (!jbi_rec_line(&r, p, ps))
        return 0;
    memcpy(at, &r, sizeof r);
    jbi_vk_line_tiles(&r, t);
    return LINE_WORDS;
}

/* A rectangle's: its bounds, every pixel of which it may write (a
   textured one keeps texel 0's pixels, but the bounds still hold
   them). A textured one's palette is the pool slot `slot`, as a
   triangle's (record). */
static uint32_t add_rect(uint32_t *at, jbi_tiles *t, const jbi_prim *p, const jbi_pass *ps,
                         int slot)
{
    jbi_rect_rec r;
    jbi_prim q = *p;

    q.tex.clut = NULL; /* no pointer into a pool on the CPU */
    if (!jbi_rec_rect(&r, &q, ps))
        return 0;
    if (r.d.depth != 0)
        r.d.clut = slot >= 0 ? slot : JBI_REC_NO_CLUT;
    memcpy(at, &r, sizeof r);
    jbi_tiles_mark(t, r.d.x0, r.d.y0, r.d.x1 - r.d.x0 + 1, r.d.y1 - r.d.y0 + 1);
    return RECT_WORDS;
}

static int tiles_meet(const jbi_tiles *a, const jbi_tiles *b)
{
    for (int r = 0; r < JBI_TILE_ROWS; ++r)
        if (a->row[r] & b->row[r])
            return 1;
    return 0;
}

static void tiles_add(jbi_tiles *to, const jbi_tiles *t)
{
    for (int r = 0; r < JBI_TILE_ROWS; ++r)
        to->row[r] |= t->row[r];
}

/*
 * p's record into rec (TRI_WORDS words at most), with the tiles it may
 * write (*writes) and those it reads (*reads: its texels, and a CLUT it
 * reads from VRAM, as the policy counts them). slot is the pool slot of
 * its palette, the policy's (QUEUE, ALONE, DRAW), or -1 for none: the
 * record names it (jbi_rec_draw.clut) where the software backend's names
 * its place in its own pool. Returns the record's words, 0 if this
 * version does not draw p or it draws nothing (setup.h).
 */
static uint32_t record(const jbi_vk *s, const jbi_prim *p, int slot, uint32_t *rec,
                       jbi_tiles *writes, jbi_tiles *reads)
{
    jbi_pass ps;
    jbi_prim q;

    /* The software backend's 1x pass (src/soft/soft.c, soft_configure):
       at 1x dithered unless dithering is off, perspective where there is
       any; above 1x always dithered (dithering then decides the scaled
       pass's) and affine (perspective is the scaled pass's). */
    memset(&ps, 0, sizeof ps);
    ps.scale = 1;
    ps.dither = !(s->scale == 1 && s->dither == 0);
    ps.persp = s->scale == 1;
    ps.persp_span = s->persp_span_1x;
    ps.palettes = NULL; /* the palette is the slot, set below */
    memset(writes, 0, sizeof *writes);
    memset(reads, 0, sizeof *reads);
    if (p->kind == JBI_PRIM_FILL) {
        jbi_fill_rec f;

        jbi_rec_fill(&f, p, &ps);
        memcpy(rec, &f, sizeof f);
        jbi_tiles_mark(writes, f.x, f.y, f.w, f.h);
        return FILL_WORDS;
    }
    if (p->kind == JBI_PRIM_LINE) /* never textured: it reads nothing */
        return add_line(rec, writes, p, &ps);
    if (p->kind == JBI_PRIM_RECT) {
        uint32_t words = add_rect(rec, writes, p, &ps, slot);

        /* Textured, its texels, and a 4- or 8-bit one without a slot its
           CLUT in VRAM, as the policy counts them. */
        if (words != 0)
            jbi_policy_read_tiles(p, reads, slot < 0 && (p->depth == 4 || p->depth == 8));
        return words;
    }
    if (jbi_vk_draws(p)) {
        jbi_tri_rec r;

        q = *p;
        q.tex.clut = NULL; /* no pointer into a pool on the CPU */
        if (!jbi_rec_tri(&r, &q, &ps))
            return 0;
        if (r.d.depth != 0)
            r.d.clut = slot >= 0 ? slot : JBI_REC_NO_CLUT;
        memcpy(rec, &r, sizeof r);
        jbi_vk_tri_tiles(&r, writes);
        /* A 4- or 8-bit one without a slot reads its CLUT from VRAM. */
        jbi_policy_read_tiles(p, reads, slot < 0 && (r.d.depth == 4 || r.d.depth == 8));
        return TRI_WORDS;
    }
    return 0;
}

/* One record drawn by itself, serially (draw.comp, pc.serial), after
   everything recorded before it. */
static void draw_serial(jbi_vk *s, const uint32_t *rec, uint32_t words)
{
    uint32_t push[5], off;

    if (!jbi_vk_reserve(s, (size_t)words * 4, &off))
        return;
    memcpy(jbi_vk_staged(s, off), rec, (size_t)words * 4);
    push[0] = off / 4;
    push[1] = 0;
    push[2] = 0;
    push[3] = 1;
    push[4] = 1; /* the 1x pass */
    jbi_vk_dispatch(s, JBI_VK_PIPE_DRAW, push, sizeof push, 1, 1);
}

/*
 * The queue's records are drawn together, each tile's invocations reading
 * texels and CLUTs while other tiles' write theirs, so no record may read
 * a tile another of the queue writes, or write one another reads; the
 * policy's hazards see to that for its queue (QUEUE), and these for the
 * released draws (DRAW), which the software backend draws one by one: a
 * record that would meet the queue so has the queue drawn first. One that
 * reads tiles it writes itself stays in the queue, marked serial, and is
 * drawn by itself, serially, where it stands when the queue is drawn
 * (jbi_vk_draw_queue): a queued one (above 1x on one thread, where the
 * policy does not split its queue and so has no ALONE) only when the
 * policy releases the queue, as soft draws it, not before.
 */
void jbi_vk_queue_add(jbi_vk *s, const jbi_prim *p, int slot)
{
    uint32_t rec[TRI_WORDS], words;
    jbi_tiles writes, reads;
    int pass = passes(s, p);

    if (pass == 0) /* nothing this version draws (vk_submit counts it) */
        return;
    words = record(s, p, slot, rec, &writes, &reads);
    if (words == 0)
        return;
    if (s->nrecs == JBI_VK_QUEUE_MAX || tiles_meet(&reads, &s->queue_writes) ||
        tiles_meet(&writes, &s->queue_reads))
        jbi_vk_draw_queue(s); /* never a full queue: the policy's flushes at that count */
    if (tiles_meet(&reads, &writes))
        pass |= JBI_VK_SERIAL;
    memcpy(s->recs + s->rec_at[s->nrecs], rec, (size_t)words * 4);
    s->rec_tiles[s->nrecs] = writes;
    s->rec_pass[s->nrecs] = (uint8_t)pass;
    tiles_add(&s->queue_writes, &writes);
    tiles_add(&s->queue_reads, &reads);
    s->rec_at[s->nrecs + 1] = s->rec_at[s->nrecs] + words;
    ++s->nrecs;
}

void jbi_vk_draw_alone(jbi_vk *s, const jbi_prim *p, int slot)
{
    uint32_t rec[TRI_WORDS], words;
    jbi_tiles writes, reads;

    jbi_vk_draw_queue(s); /* released draws before a change of mode */
    /* Its 1x pass, where it has one; its scaled pass (after the whole 1x
       pass, policy.h) is not drawn yet (a fill is never ALONE). */
    if (!(passes(s, p) & JBI_VK_PASS_1X))
        return;
    words = record(s, p, slot, rec, &writes, &reads);
    if (words != 0)
        draw_serial(s, rec, words);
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
 * One pass of the queue (JBI_VK_PASS_*) in dispatches of draw.comp, in
 * order (vk.c, "Drawing"): the records drawn in it. Each dispatch takes
 * the next records whose staging fits JBI_VK_CHUNK: the records as they
 * are (those of other passes among them too, unlisted), one header per
 * tile with records of the pass (the tile, column | row << 5, and its
 * entries' first and count), and the entries, the pass's records' word
 * offsets tile by tile in queue order. The scaled pass has N^2
 * workgroups a tile (draw.comp, "Scaled"). A barrier comes between
 * dispatches (batch.c), so a later one draws over an earlier one.
 */
static void draw_pass(jbi_vk *s, int pass, int from, int to)
{
    uint32_t n = pass == JBI_VK_PASS_1X ? 1u : (uint32_t)s->scale;
    int first = from;

    while (first < to && !s->failed) {
        uint32_t count[TILES] = {0}, at[TILES], bins = 0, ntiles = 0, pos = 0, push[5], off;
        uint32_t base = s->rec_at[first], *recs, *head, *index;
        size_t bytes;
        int end = first;

        /* As many records as fit, with room for every tile's header. */
        while (end < to) {
            uint32_t k = s->rec_pass[end] & pass ? tile_count(&s->rec_tiles[end]) : 0;
            size_t words = (size_t)(s->rec_at[end + 1] - base) + TILES * HEAD_WORDS + bins + k;

            if (end > first && words * 4 > JBI_VK_CHUNK)
                break;
            bins += k;
            if (k != 0)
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
        for (int k = first; k < end; ++k) {
            if (!(s->rec_pass[k] & pass))
                continue;
            for (int r = 0; r < JBI_TILE_ROWS; ++r)
                for (uint32_t m = s->rec_tiles[k].row[r]; m != 0; m &= m - 1)
                    index[at[r * JBI_TILE_COLS + __builtin_ctz(m)]++] = s->rec_at[k] - base;
        }
        push[0] = off / 4;
        push[1] = push[0] + (s->rec_at[end] - base);
        push[2] = push[1] + ntiles * HEAD_WORDS;
        push[3] = 0; /* tiled */
        push[4] = n;
        jbi_vk_dispatch(s, JBI_VK_PIPE_DRAW, push, sizeof push, ntiles * n * n, 1);
        first = end;
    }
}

/*
 * The queue drawn in order, in runs between its serial records, each run
 * the 1x pass and then, above 1x, the scaled pass, and each serial record
 * by itself after the run before it (its 1x pass; its scaled pass, after
 * the whole 1x pass, is not drawn yet: policy.h, ALONE). The software
 * backend draws each record's passes in turn, but no record of a queue
 * reads what another writes in either plane (the policy's hazards, and
 * draw.c's for released draws, by 1x tiles that stand for both planes),
 * so drawing a run's 1x pass first leaves the same planes.
 */
void jbi_vk_draw_queue(jbi_vk *s)
{
    int from = 0;

    s->released = 0;
    for (int k = 0; k <= s->nrecs && !s->failed; ++k) {
        if (k < s->nrecs && !(s->rec_pass[k] & JBI_VK_SERIAL))
            continue;
        draw_pass(s, JBI_VK_PASS_1X, from, k);
        if (s->scale > 1)
            draw_pass(s, JBI_VK_PASS_SCALED, from, k);
        if (k < s->nrecs && (s->rec_pass[k] & JBI_VK_PASS_1X))
            draw_serial(s, s->recs + s->rec_at[k], s->rec_at[k + 1] - s->rec_at[k]);
        from = k + 1;
    }
    /* Drawn, or (the device failed) never to be. */
    jbi_vk_queue_drop(s);
}

void jbi_vk_queue_drop(jbi_vk *s)
{
    s->released = 0;
    s->nrecs = 0;
    memset(&s->queue_writes, 0, sizeof s->queue_writes);
    memset(&s->queue_reads, 0, sizeof s->queue_reads);
}
