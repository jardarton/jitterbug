/*
 * raster_records: the per-primitive records of src/raster/setup.h against
 * the software backend that draws from them.
 *
 * 1. Closed forms. setup.h says how a GPU invocation computes its own
 *    pixel from a record. For random triangles, at 1x (affine and
 *    perspective-correct) and at 2x, 3x and 8x (narrow, wide and
 *    perspective-correct, integer and precise vertices, slivers), this
 *    computes every pixel of the clip window that way, alone, and
 *    compares coverage and every interpolated value with what soft's span
 *    loops draw it with (their per-pixel hooks, raster_records.h). The
 *    scaled values and the perspective quotients are computed on two
 *    64-bit words (wide.h's jbi_w2_*), as a shader would; the perspective
 *    form is the record's, not soft's planes.
 * 2. Coverage from the primitive. The pixels compared in 1 are those a
 *    reference finds from the primitive and its clip window alone (as
 *    0.2.0 did, no record involved), and the record's row rule must give
 *    the same spans, so a builder that loses or adds pixels, or moves a
 *    clipped perspective row's segment origin, fails. Flat copies of
 *    random rectangles and lines likewise write exactly their reference
 *    footprints. And every pixel soft changes for random triangles,
 *    rectangles and lines lies within the record's bounds, which lie
 *    within the clip window.
 * 3. The perspective record evaluated directly (jbi_persp_rec_at, and the
 *    two-word model) equals soft's planes (jbi_persp_at) at random points
 *    up to 2^24 pixels away.
 *
 * __int128 (wide.h), so GCC and Clang only.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "raster_records.h"
#include "raster/edge.h"

typedef int64_t i64;
typedef uint64_t u64;

enum { WIN = 24, MAXN = 8, GRID = WIN * MAXN };

static long long checks, failures;
/* What was covered: pixels compared by kind of triangle. */
static long long px_affine, px_persp, px_narrow, px_wide, tris_drawn, tris_skipped, tris_wide;

static void fail(const char *what, const char *ctx, int x, int y)
{
    if (++failures <= 30)
        printf("FAIL %s (%s) at (%d, %d)\n", what, ctx, x, y);
}

static void check(int ok, const char *what, const char *ctx, int x, int y)
{
    ++checks;
    if (!ok)
        fail(what, ctx, x, y);
}

/* ------------------------------------------------------------------------ */
/* The hooks' pixels, in the clip window of the pass */

static struct {
    int x0, y0, size; /* the window in pixels of the pass */
    int stray;        /* pixels reported outside it */
    unsigned char hit[GRID][GRID];
    i64 v[GRID][GRID][5];
} seen;

void records_pixel(int x, int y, int64_t r, int64_t g, int64_t b, int64_t u, int64_t v)
{
    int cx = x - seen.x0, cy = y - seen.y0;

    if (cx < 0 || cy < 0 || cx >= seen.size || cy >= seen.size) {
        ++seen.stray;
        return;
    }
    seen.hit[cy][cx]++;
    seen.v[cy][cx][0] = r;
    seen.v[cy][cx][1] = g;
    seen.v[cy][cx][2] = b;
    seen.v[cy][cx][3] = u;
    seen.v[cy][cx][4] = v;
}

/* ------------------------------------------------------------------------ */
/* The two-word model of the perspective record (persp.h, steps 1 to 5) */

static int attr_of(const jbi_persp_rec *r, int i, int k)
{
    return k == 0 ? 1 : (int)((r->attr[k - 1] >> (8 * i)) & 0xff);
}

static void words_rec_at(const jbi_persp_rec *r, int x, int y, int frac, i64 bias, i64 *out)
{
    jbi_w128 w[3], v[6];
    u64 mn = 0;
    int i, k, s = 0, mpos;

    for (i = 0; i < 3; ++i) {
        i64 d = r->d0[i] + r->ddx[i] * (x - r->xa) + r->ddy[i] * (y - r->ya);
        w[i] = jbi_w2_mul64(r->zeta[i], d);
    }
    for (k = 0; k <= r->count; ++k) {
        v[k] = jbi_w2_make(0, 0);
        for (i = 0; i < 3; ++i)
            v[k] = jbi_w2_add(v[k], jbi_w2_mul32(w[i], attr_of(r, i, k)));
    }
    mpos = jbi_w2_pos(v[0]);
    if (mpos) {
        s = jbi_w2_bitlen(v[0]) - 31;
        mn = s >= 0 ? jbi_w2_shr(v[0], s).lo : v[0].lo << -s;
    }
    for (k = 0; k < r->count; ++k) {
        int lo = attr_of(r, 0, k + 1), hi = lo;
        i64 l, h, res;
        u64 q = 0;

        for (i = 1; i < 3; ++i) {
            int a = attr_of(r, i, k + 1);
            lo = a < lo ? a : lo;
            hi = a > hi ? a : hi;
        }
        l = (i64)lo << frac;
        h = (i64)hi << frac;
        if (mpos && jbi_w2_pos(v[k + 1])) {
            u64 nn;

            if (jbi_w2_bitlen(v[k + 1]) > 40 + s) {
                out[k] = h;
                continue;
            }
            nn = s >= 0 ? jbi_w2_shr(v[k + 1], s).lo : v[k + 1].lo << -s;
            q = jbi_w_udiv64(nn << 22, mn);
        }
        res = (i64)(q << (frac - 22)) + bias;
        out[k] = res < l ? l : res > h ? h : res;
    }
}

/* ------------------------------------------------------------------------ */
/* Closed forms (setup.h, "How a pixel is computed from a record") */

static int edge1x(int ax, int ay, int bx, int by, int y)
{
    int dy = by - ay;
    return (int)jbi_w_ceildiv64((i64)ax * dy + (i64)(y - ay) * (bx - ax), dy);
}

static int edgehi(i64 ax, i64 ay, i64 bx, i64 by, int y)
{
    i64 dy = by - ay;
    return (int)jbi_w_ceildiv64(ax * dy + ((i64)y * 256 - ay) * (bx - ax), 256 * dy);
}

/* Compare the slopes with division on every 1x rise, and at
   extreme scaled deltas, including rows exactly on the endpoints. */
static void edge_steps(void)
{
    static const int dx[] = {-1023, -511, -1, 0, 1, 511, 1023};
    static const int dxq[] = {-262464, -262463, -65537, -1, 0, 1, 65537, 262463, 262464};
    static const int dyq[] = {1, 255, 256, 257, 65537, 131071, 131391, 131392};

    for (int dy = 1; dy <= 511; ++dy)
        for (size_t i = 0; i < sizeof dx / sizeof dx[0]; ++i) {
            int ax = dx[i] < 0 ? 2046 : -2048;
            int step = jbi_edge_step(dx[i], dy);

            for (int y = 0; y <= dy; ++y)
                check(jbi_edge_column(ax, 0, step, y) == edge1x(ax, 0, ax + dx[i], dy, y),
                      "edge slope", "1x", dx[i], y);
        }
    for (int n = 2; n <= MAXN; ++n)
        for (size_t i = 0; i < sizeof dxq / sizeof dxq[0]; ++i)
            for (size_t j = 0; j < sizeof dyq / sizeof dyq[0]; ++j) {
                int ax = (dxq[i] < 0 ? 2046 * 256 + 288 : -2048 * 256 - 288) * n;
                int bx = ax + dxq[i] * n;
                i64 step = jbi_hedge_step(bx - ax, dyq[j] * n);

                for (int ay = 0; ay >= -n; ay -= n) {
                    int by = ay + dyq[j] * n;

                    for (int y = 0; 256 * y <= by; ++y)
                        check(jbi_hedge_column(ax, ay, step, 256 * y) == edgehi(ax, ay, bx, by, y),
                              "edge slope", "scaled", n, y);
                }
            }
}

/* The row's covered columns [xl, xr), from a record's sorted vertices. */
static void row_span(const jbi_rec_draw *d, int scaled, int tx, int ty, int mx, int my, int bx,
                     int by, int cross, int y, int *xl, int *xr)
{
    int l, r;

    if (scaled) {
        l = edgehi(tx, ty, bx, by, y);
        r = (i64)y * 256 < my ? edgehi(tx, ty, mx, my, y) : edgehi(mx, my, bx, by, y);
    } else {
        l = edge1x(tx, ty, bx, by, y);
        r = y < my ? edge1x(tx, ty, mx, my, y) : edge1x(mx, my, bx, by, y);
    }
    if (cross < 0) {
        int t = l;
        l = r;
        r = t;
    }
    *xl = l < d->x0 ? d->x0 : l;
    *xr = r > d->x1 + 1 ? d->x1 + 1 : r;
}

/*
 * The reference: the covered columns [xl, xr) of row y in the pass at
 * scale n (1: the 1x pass) straight from the primitive and its clip
 * window, as 0.2.0's rasterisers found them, with no record involved.
 * Returns 0 if the row has none. *open_left is the row's left end before
 * the clip (for counting clipped rows).
 */
static int too_far_v(const jbi_vertex *a, const jbi_vertex *b)
{
    int dx = a->x - b->x, dy = a->y - b->y;
    return dx > 1023 || dx < -1023 || dy > 511 || dy < -511;
}

static int ref_row(const jbi_prim *p, int n, int y, int *xl, int *xr, int *open_left)
{
    const jbi_vertex *v = p->u.tri.v;
    i64 X[3], Y[3], area, cross, yq = (i64)y * 256;
    int top = 0, mid = 1, bot = 2, i, l, r;

    if ((p->flags & (n == 1 ? JBI_F_NO_1X : JBI_F_NO_SCALED)) || too_far_v(&v[0], &v[1]) ||
        too_far_v(&v[1], &v[2]) || too_far_v(&v[2], &v[0]))
        return 0;
    for (i = 0; i < 3; ++i) {
        X[i] = n == 1 ? (i64)v[i].x * 256 : (i64)p->u.tri.qx[i] * n;
        Y[i] = n == 1 ? (i64)v[i].y * 256 : (i64)p->u.tri.qy[i] * n;
    }
    area = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]);
    if (area == 0)
        return 0;
    if (Y[mid] < Y[top]) {
        i = top; top = mid; mid = i;
    }
    if (Y[bot] < Y[top]) {
        i = top; top = bot; bot = i;
    }
    if (Y[bot] < Y[mid]) {
        i = mid; mid = bot; bot = i;
    }
    if (Y[top] == Y[bot] || y < jbi_w_ceildiv64(Y[top], 256) || y >= jbi_w_ceildiv64(Y[bot], 256) ||
        y < p->clip_y0 * n || y >= (p->clip_y1 + 1) * n)
        return 0;
    cross = (X[mid] - X[top]) * (Y[bot] - Y[top]) - (X[bot] - X[top]) * (Y[mid] - Y[top]);
    l = edgehi(X[top], Y[top], X[bot], Y[bot], y);
    r = yq < Y[mid] ? edgehi(X[top], Y[top], X[mid], Y[mid], y)
                    : edgehi(X[mid], Y[mid], X[bot], Y[bot], y);
    if (cross < 0) {
        i = l;
        l = r;
        r = i;
    }
    *open_left = l;
    *xl = l < p->clip_x0 * n ? p->clip_x0 * n : l;
    *xr = r > (p->clip_x1 + 1) * n ? (p->clip_x1 + 1) * n : r;
    return *xl < *xr;
}

/* Rows of perspective triangles compared whose left end the clip cut. */
static long long persp_rows_clipped;

/* A perspective pixel: its segment's exact ends and the step between.
   The ends are kept for the next pixel of the segment (memo, reset for
   each triangle), which only saves time. */
static struct {
    int valid, y, x0, xr;
    i64 a[5], b[5];
} memo;

static void persp_pixel(const jbi_persp_rec *pr, int x, int y, int xl, int xr, int frac,
                        i64 *out)
{
    int span = pr->span, x0 = xl + span * ((x - xl) / span), e, k;
    const i64 *a = memo.a, *b = memo.b;

    e = x0 + span < xr ? x0 + span : xr - 1;
    if (!memo.valid || y != memo.y || x0 != memo.x0 || xr != memo.xr) {
        words_rec_at(pr, x0, y, frac, (i64)1 << (frac - 16), memo.a);
        if (e > x0)
            words_rec_at(pr, e, y, frac, (i64)1 << (frac - 16), memo.b);
        memo.valid = 1;
        memo.y = y;
        memo.x0 = x0;
        memo.xr = xr;
    }
    for (k = 0; k < pr->count; ++k)
        out[k] = e > x0 ? a[k] + (x - x0) * jbi_w_tdiv64(b[k] - a[k], e - x0) : a[k];
}

/* Which of r, g, b, u, v soft interpolates (the others it does not read). */
static void used_attrs(const jbi_rec_draw *d, const jbi_persp_rec *pr, int *used)
{
    int k, persp = (d->mode & JBI_RM_PERSP) != 0;

    for (k = 0; k < 5; ++k)
        used[k] = k < 3 ? (d->mode & JBI_RM_GOURAUD) != 0 && (!persp || pr->count == 5)
                        : d->depth != 0;
}

/* Every pixel of the window by the closed form against the hooks'. */
static void compare_1x(const jbi_tri_rec *r, int drawn, const jbi_prim *p, int n,
                       const char *ctx)
{
    int used[5], x, y, k;

    used_attrs(&r->d, &r->persp, used);
    memo.valid = 0;
    for (y = seen.y0; y < seen.y0 + seen.size; ++y) {
        int xl = 0, xr = 0, rl = 0, rr = 0, open = 0;

        /* The record's rule (setup.h) must give the reference's span, and
           the hooks the same pixels. */
        if (drawn && y >= r->d.y0 && y <= r->d.y1)
            row_span(&r->d, 0, r->tx, r->ty, r->mx, r->my, r->bx, r->by, r->cross, y, &rl, &rr);
        if (!ref_row(p, n, y, &xl, &xr, &open))
            xl = xr = 0;
        check((rl < rr ? rl : 0) == xl && (rl < rr ? rr : 0) == xr,
              "the record's row span equals the primitive's", ctx, xl, y);
        if ((r->d.mode & JBI_RM_PERSP) && xl < xr && open < xl)
            ++persp_rows_clipped;
        for (x = seen.x0; x < seen.x0 + seen.size; ++x) {
            int in = x >= xl && x < xr, hit = seen.hit[y - seen.y0][x - seen.x0];
            const i64 *got = seen.v[y - seen.y0][x - seen.x0];
            i64 want[5];

            check(hit == in, "1x coverage against the primitive", ctx, x, y);
            if (!in || hit != 1)
                continue;
            if (r->d.mode & JBI_RM_PERSP) {
                i64 o[5];
                persp_pixel(&r->persp, x, y, xl, xr, JBI_REC_FRAC, o);
                want[3] = o[0];
                want[4] = o[1];
                want[0] = o[2];
                want[1] = o[3];
                want[2] = o[4];
            } else {
                for (k = 0; k < 5; ++k)
                    want[k] = r->start[k] + r->dx[k] * (x - r->ax) + r->dy[k] * (y - r->ay);
            }
            for (k = 0; k < 5; ++k)
                if (used[k] && got[k] != want[k]) {
                    fail("1x value", ctx, x, y);
                    break;
                }
            if (r->d.mode & JBI_RM_PERSP)
                ++px_persp;
            else
                ++px_affine;
            ++checks;
        }
    }
}

static void compare_hi(const jbi_htri_rec *r, int drawn, const jbi_prim *p, int n,
                       const char *ctx)
{
    int used[5], x, y, k;

    used_attrs(&r->d, &r->persp, used);
    memo.valid = 0;
    for (y = seen.y0; y < seen.y0 + seen.size; ++y) {
        int xl = 0, xr = 0, rl = 0, rr = 0, open = 0;

        /* The record's rule (setup.h) must give the reference's span, and
           the hooks the same pixels. */
        if (drawn && y >= r->d.y0 && y <= r->d.y1)
            row_span(&r->d, 1, r->tx, r->ty, r->mx, r->my, r->bx, r->by, r->cross, y, &rl, &rr);
        if (!ref_row(p, n, y, &xl, &xr, &open))
            xl = xr = 0;
        check((rl < rr ? rl : 0) == xl && (rl < rr ? rr : 0) == xr,
              "the record's row span equals the primitive's", ctx, xl, y);
        if ((r->d.mode & JBI_RM_PERSP) && xl < xr && open < xl)
            ++persp_rows_clipped;
        for (x = seen.x0; x < seen.x0 + seen.size; ++x) {
            int in = x >= xl && x < xr, hit = seen.hit[y - seen.y0][x - seen.x0];
            const i64 *got = seen.v[y - seen.y0][x - seen.x0];
            i64 want[5];

            check(hit == in, "scaled coverage against the primitive", ctx, x, y);
            if (!in || hit != 1)
                continue;
            if (r->d.mode & JBI_RM_PERSP) {
                i64 o[5];
                persp_pixel(&r->persp, x, y, xl, xr, JBI_REC_HF, o);
                want[3] = o[0];
                want[4] = o[1];
                want[0] = o[2];
                want[1] = o[3];
                want[2] = o[4];
            } else {
                int32_t dxq = (int32_t)((i64)x * 256 + 128 - 128 * n - r->ax);
                int32_t dyq = (int32_t)((i64)y * 256 + 128 - 128 * n - r->ay);

                for (k = 0; k < 5; ++k) {
                    jbi_w128 d = jbi_w2_add(jbi_w2_mul32(r->sx[k], dxq),
                                            jbi_w2_mul32(r->sy[k], dyq));
                    i64 base = ((i64)r->a0[k] << 40) + ((i64)1 << 39) + ((i64)1 << 20);

                    d = jbi_w2_add(jbi_w2_sar(d, 8), jbi_w2_from64(base));
                    want[k] = jbi_w2_clamp64(d, r->lo[k], r->hi[k]);
                }
            }
            for (k = 0; k < 5; ++k)
                if (used[k] && got[k] != want[k]) {
                    fail("scaled value", ctx, x, y);
                    break;
                }
            if (r->d.mode & JBI_RM_PERSP)
                ++px_persp;
            else if (r->d.mode & JBI_RM_WIDE)
                ++px_wide;
            else
                ++px_narrow;
            ++checks;
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Random primitives */

static u64 rng = 0x51ed27e1c0ffee11u;

static uint32_t next(void)
{
    u64 z = (rng += 0x9e3779b97f4a7c15u);

    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9u;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebu;
    return (uint32_t)((z ^ (z >> 31)) >> 32);
}

static int range(int lo, int hi)
{
    return lo + (int)(next() % (uint32_t)(hi - lo + 1));
}

static int attr(void)
{
    uint32_t k = next() % 4;

    return k == 0 ? 0 : k == 1 ? 255 : range(0, 255);
}

/* A depth, log-uniform over 1..2^31 - 1, often an extreme. */
static int depth(void)
{
    static const int ext[] = {1, 2, 255, 65535, 65536, 1 << 30, 2147483646, 2147483647};
    uint32_t b = next() % 31;

    if (next() % 4 == 0)
        return ext[next() % 8];
    return 1 + (int)(next() % (1u << b));
}

static uint16_t *vram1;          /* 1x VRAM */
static uint16_t palettes[4096];  /* the pool */

/* The state every kind shares: window, modes, texture. */
static void common(jbi_prim *p, int wx, int wy, int kind)
{
    uint32_t f = next();

    memset(p, 0, sizeof *p);
    p->kind = (uint8_t)kind;
    p->clip_x0 = (int16_t)wx;
    p->clip_y0 = (int16_t)wy;
    p->clip_x1 = (int16_t)(wx + WIN - 1);
    p->clip_y1 = (int16_t)(wy + WIN - 1);
    p->row0 = 0;
    p->row1 = JBI_VRAM_H - 1;
    p->flags = (uint8_t)((f & 1 ? JBI_F_GOURAUD : 0) | (f & 2 ? JBI_F_TEXTURED : 0) |
                         ((f & 12) == 12 ? JBI_F_RAW : 0) | (f & 16 ? JBI_F_SEMI : 0));
    if (kind == JBI_PRIM_LINE)
        p->flags &= (uint8_t)~(JBI_F_TEXTURED | JBI_F_RAW);
    p->dither = (uint8_t)((f >> 5) & 1);
    p->semi_mode = (uint8_t)((f >> 6) & 3);
    p->check_mask = (uint8_t)((f >> 8) & 1);
    p->set_mask = (uint16_t)((f >> 9) & 1 ? 0x8000 : 0);
    p->flip_x = (uint8_t)((f >> 14) & 1);
    p->flip_y = (uint8_t)((f >> 15) & 1);
    if (p->flags & JBI_F_TEXTURED) {
        uint32_t m = (f >> 10) & 3;

        p->depth = (uint8_t)(m == 0 ? 4 : m == 1 ? 8 : 15);
        p->tex.tpx = range(0, 15) * 64;
        p->tex.tpy = range(0, 1) * 256;
        p->tex.clut_x = range(0, 63) * 16;
        p->tex.clut_y = range(0, 511);
        p->tex.clut = (f >> 12) & 1 ? palettes + 256 * range(0, 15) : NULL;
        if ((f >> 13) & 1) {
            uint32_t mx = (uint32_t)range(0, 31), my = (uint32_t)range(0, 31);
            uint32_t ox = (uint32_t)range(0, 31), oy = (uint32_t)range(0, 31);

            p->tex.and_x = ~(mx * 8) & 0xff;
            p->tex.and_y = ~(my * 8) & 0xff;
            p->tex.or_x = (ox & mx) * 8;
            p->tex.or_y = (oy & my) * 8;
        } else {
            p->tex.and_x = p->tex.and_y = 0xff;
            p->tex.or_x = p->tex.or_y = 0;
        }
    }
}

static void random_tri(jbi_prim *p, int wx, int wy, int precise, int persp)
{
    int i, kind = precise && next() % 4 == 0 ? 6 : range(0, 7), reach = kind < 4 ? 12 : 600;

    common(p, wx, wy, JBI_PRIM_TRI);
    for (i = 0; i < 3; ++i) {
        jbi_vertex *v = &p->u.tri.v[i];

        v->x = wx + WIN / 2 + range(-reach, reach);
        v->y = wy + WIN / 2 + range(-reach / 2, reach / 2);
        v->r = attr();
        v->g = attr();
        v->b = attr();
        v->u = attr();
        v->v = attr();
        p->u.tri.qx[i] = v->x * 256 + (precise ? range(-288, 288) : 0);
        p->u.tri.qy[i] = v->y * 256 + (precise ? range(-288, 288) : 0);
    }
    if (kind == 7) {
        /* a sliver: a long first edge through the window's middle, and the
           third vertex just off its middle (with precise vertices, a few
           1/256 pixels: the wide set-up's steep gradients) */
        int dx = range(-300, 300), dy = range(-150, 150);

        for (i = 0; i < 2; ++i) {
            jbi_vertex *v = &p->u.tri.v[i];

            v->x = wx + WIN / 2 + (i ? -dx : dx);
            v->y = wy + WIN / 2 + (i ? -dy : dy);
            p->u.tri.qx[i] = v->x * 256 + (precise ? range(-288, 288) : 0);
            p->u.tri.qy[i] = v->y * 256 + (precise ? range(-288, 288) : 0);
        }
        p->u.tri.qx[2] = (p->u.tri.qx[0] + p->u.tri.qx[1]) / 2 + (precise ? range(1, 8) : 256);
        p->u.tri.qy[2] = (p->u.tri.qy[0] + p->u.tri.qy[1]) / 2 + (precise ? range(-8, 8) : 0);
        p->u.tri.v[2].x = (p->u.tri.qx[2] + 128) >> 8;
        p->u.tri.v[2].y = (p->u.tri.qy[2] + 128) >> 8;
        if (!precise) {
            p->u.tri.qx[2] = p->u.tri.v[2].x * 256;
            p->u.tri.qy[2] = p->u.tri.v[2].y * 256;
        }
    }
    if (kind == 6 && precise) {
        /* a sliver through pixels: a long, nearly horizontal edge between
           pixels' sample points, through more of them every (a, b) (every
           (a, b) / n scaled), and the third vertex 1/256 pixel off its
           middle: 1/(256 a) pixel thick across the rows, so its gradients
           need the wide set-up, and it still covers the samples on the
           edge (where the edge rule includes them). */
        int a = range(64, 250), b = next() & 1 ? 1 : -1, k = range(1, 2);
        int cx = wx + range(0, WIN - 1), cy = wy + range(0, WIN - 1);

        p->u.tri.v[0].x = cx - a * k;
        p->u.tri.v[0].y = cy - b * k;
        p->u.tri.v[1].x = cx + a * k;
        p->u.tri.v[1].y = cy + b * k;
        p->u.tri.v[2].x = cx;
        p->u.tri.v[2].y = cy;
        for (i = 0; i < 3; ++i) {
            p->u.tri.qx[i] = p->u.tri.v[i].x * 256;
            p->u.tri.qy[i] = p->u.tri.v[i].y * 256;
        }
        p->u.tri.qx[2] += next() & 1 ? 1 : -1;
        p->u.tri.v[2].x += 1; /* the 1x triangle has some area */
    }
    if (next() % 4 == 0) { /* equal colours: flat, still dithered */
        for (i = 1; i < 3; ++i) {
            p->u.tri.v[i].r = p->u.tri.v[0].r;
            p->u.tri.v[i].g = p->u.tri.v[0].g;
            p->u.tri.v[i].b = p->u.tri.v[0].b;
        }
    }
    if (persp) {
        p->flags |= JBI_F_TEXTURED | JBI_F_PERSP;
        if (p->depth == 0) {
            p->depth = 15;
            p->tex.and_x = p->tex.and_y = 0xff;
        }
        for (i = 0; i < 3; ++i) {
            const jbi_vertex *v = &p->u.tri.v[i];
            int k;

            p->u.tri.z[i] = depth();
            p->u.tri.pattr[i][0] = (uint8_t)v->u;
            p->u.tri.pattr[i][1] = (uint8_t)v->v;
            p->u.tri.pattr[i][2] = (uint8_t)v->r;
            p->u.tri.pattr[i][3] = (uint8_t)v->g;
            p->u.tri.pattr[i][4] = (uint8_t)v->b;
            if (next() % 3 == 0) /* attributes of their own (a clipped piece) */
                for (k = 0; k < 5; ++k)
                    p->u.tri.pattr[i][k] = (uint8_t)attr();
        }
    }
    if (next() % 16 == 0)
        p->flags |= next() & 1 ? JBI_F_NO_1X : JBI_F_NO_SCALED;
}

static void random_rect(jbi_prim *p, int wx, int wy)
{
    common(p, wx, wy, JBI_PRIM_RECT);
    p->u.rect.x = wx + range(-20, WIN);
    p->u.rect.y = wy + range(-20, WIN);
    p->u.rect.w = range(0, 40);
    p->u.rect.h = range(0, 40);
    p->u.rect.r = attr();
    p->u.rect.g = attr();
    p->u.rect.b = attr();
    p->u.rect.u = range(0, 256);
    p->u.rect.v = attr();
}

static void random_line(jbi_prim *p, int wx, int wy, int precise)
{
    int i, reach = next() & 1 ? 20 : 900;

    common(p, wx, wy, JBI_PRIM_LINE);
    for (i = 0; i < 2; ++i) {
        jbi_vertex *v = &p->u.line.v[i];

        v->x = wx + WIN / 2 + range(-reach, reach);
        v->y = wy + WIN / 2 + range(-reach / 2, reach / 2);
        v->r = attr();
        v->g = attr();
        v->b = attr();
        p->u.line.qx[i] = v->x * 256 + (precise ? range(-128, 127) : 0);
        p->u.line.qy[i] = v->y * 256 + (precise ? range(-128, 127) : 0);
    }
}

/* ------------------------------------------------------------------------ */

typedef struct {
    int scale;          /* 1: the 1x pass */
    int persp_1x;       /* 1x pass displayed (perspective-correct) */
    int precise;
    int span;
} Pass;

static void set_targets(const Pass *ps, jbi_target *t, jbi_hires *h, uint16_t *hvram,
                        uint8_t *cols)
{
    int n = ps->scale, i;

    t->vram = vram1;
    t->dither_off = 0;
    t->persp = ps->persp_1x;
    t->persp_span = ps->span;
    t->palettes = palettes;
    h->pix = hvram;
    h->scale = n;
    h->width = JBI_VRAM_W * n;
    h->dither = 1;
    for (i = 0; i < JBI_VRAM_W * n; ++i)
        cols[i] = (uint8_t)((i / n) & 3);
    h->dither_col = cols;
    h->vram = vram1;
    h->persp_span = ps->span;
    h->palettes = palettes;
    t->zplane = NULL;
    t->zw = 0;
    h->zplane = NULL;
    h->zw = 0;
    h->replicated = 0;
    h->top = h->end = 0;
}

static jbi_pass pass_of(const Pass *ps, const jbi_target *t, const jbi_hires *h)
{
    jbi_pass p;

    p.scale = ps->scale;
    p.dither = ps->scale == 1 ? !t->dither_off : h->dither;
    p.persp = ps->scale == 1 ? t->persp : 1;
    p.persp_span = ps->span;
    p.palettes = palettes;
    return p;
}

static void closed_forms(const Pass *ps, int count, uint16_t *hvram, uint8_t *cols)
{
    jbi_rows rows = {4, 1, 0};
    jbi_target t;
    jbi_hires h;
    jbi_pass pass;
    char ctx[96];
    int i;

    set_targets(ps, &t, &h, hvram, cols);
    pass = pass_of(ps, &t, &h);
    for (i = 0; i < count; ++i) {
        int wx = range(0, JBI_VRAM_W - WIN), wy = range(0, JBI_VRAM_H - WIN);
        int persp = next() & 1; /* affine at 1x beside a scaled pass */
        jbi_prim p;

        random_tri(&p, wx, wy, ps->precise, persp);
        memset(&seen, 0, sizeof seen);
        seen.x0 = wx * ps->scale;
        seen.y0 = wy * ps->scale;
        seen.size = WIN * ps->scale;
        snprintf(ctx, sizeof ctx, "%dx persp %d precise %d span %d, triangle %d, flags %d",
                 ps->scale, persp, ps->precise, ps->span, i, p.flags);
        if (ps->scale == 1) {
            jbi_tri_rec r;
            int drawn = jbi_rec_tri(&r, &p, &pass);

            jbi_raster_prim_hooked(&p, &rows, &t);
            compare_1x(&r, drawn, &p, 1, ctx);
            tris_drawn += drawn;
            tris_skipped += !drawn;
        } else {
            jbi_htri_rec r;
            int drawn = jbi_rec_htri(&r, &p, &pass);

            jbi_raster_prim_hires_hooked(&p, &rows, &h);
            compare_hi(&r, drawn, &p, ps->scale, ctx);
            tris_wide += drawn && (r.d.mode & JBI_RM_WIDE);
            tris_drawn += drawn;
            tris_skipped += !drawn;
        }
        check(seen.stray == 0, "no pixel outside the clip window", ctx, 0, 0);
    }
}

/* The bounds of a record (1 if it draws), or 0. */
static int bounds_of(const jbi_prim *p, const jbi_pass *pass, int *b)
{
    const jbi_rec_draw *d;
    union {
        jbi_tri_rec t;
        jbi_htri_rec ht;
        jbi_rect_rec r;
        jbi_line_rec l;
        jbi_hline_rec hl;
    } u;
    int drawn;

    switch (p->kind) {
    case JBI_PRIM_TRI:
        drawn = pass->scale == 1 ? jbi_rec_tri(&u.t, p, pass) : jbi_rec_htri(&u.ht, p, pass);
        d = pass->scale == 1 ? &u.t.d : &u.ht.d;
        break;
    case JBI_PRIM_RECT:
        drawn = jbi_rec_rect(&u.r, p, pass);
        d = &u.r.d;
        break;
    default:
        drawn = pass->scale == 1 ? jbi_rec_line(&u.l, p, pass) : jbi_rec_hline(&u.hl, p, pass);
        d = pass->scale == 1 ? &u.l.d : &u.hl.d;
        break;
    }
    if (!drawn)
        return 0;
    b[0] = d->x0;
    b[1] = d->y0;
    b[2] = d->x1;
    b[3] = d->y1;
    return 1;
}

static void bounds(const Pass *ps, int count, uint16_t *hvram, uint8_t *cols)
{
    enum { MARGIN = 6 };
    jbi_rows rows = {4, 1, 0};
    jbi_target t;
    jbi_hires h;
    jbi_pass pass;
    int n = ps->scale, i, side = (WIN + 2 * MARGIN) * n;
    uint16_t *before = malloc((size_t)side * side * 2);
    uint16_t *pix = n == 1 ? vram1 : hvram;
    int width = JBI_VRAM_W * n;
    char ctx[96];

    if (before == NULL)
        exit(2);
    set_targets(ps, &t, &h, hvram, cols);
    pass = pass_of(ps, &t, &h);
    for (i = 0; i < count; ++i) {
        int wx = range(MARGIN, JBI_VRAM_W - WIN - MARGIN);
        int wy = range(MARGIN, JBI_VRAM_H - WIN - MARGIN);
        int ox = (wx - MARGIN) * n, oy = (wy - MARGIN) * n, b[4], drawn, x, y, k = range(0, 2);
        jbi_prim p;

        if (k == 0)
            random_tri(&p, wx, wy, ps->precise, next() & 1);
        else if (k == 1)
            random_rect(&p, wx, wy);
        else
            random_line(&p, wx, wy, ps->precise);
        drawn = bounds_of(&p, &pass, b);
        snprintf(ctx, sizeof ctx, "%dx precise %d, kind %d, primitive %d", n, ps->precise,
                 p.kind, i);
        if (drawn)
            check(b[0] >= wx * n && b[1] >= wy * n && b[2] < (wx + WIN) * n &&
                      b[3] < (wy + WIN) * n && b[0] <= b[2] && b[1] <= b[3],
                  "bounds within the clip window", ctx, b[0], b[1]);
        for (y = 0; y < side; ++y)
            memcpy(&before[(size_t)y * side], &pix[(size_t)(oy + y) * width + ox],
                   (size_t)side * 2);
        if (n == 1)
            jbi_raster_prim(&p, &rows, &t);
        else
            jbi_raster_prim_hires(&p, &rows, &h);
        for (y = 0; y < side; ++y)
            for (x = 0; x < side; ++x) {
                int px = ox + x, py = oy + y;

                if (pix[(size_t)py * width + px] == before[(size_t)y * side + x])
                    continue;
                ++checks;
                if (!drawn || px < b[0] || px > b[2] || py < b[1] || py > b[3])
                    fail("pixel written within the bounds", ctx, px, py);
            }
    }
    free(before);
}

/*
 * Footprints from the primitive alone. Rectangles and lines, flat,
 * untextured, opaque and undithered with no mask check (copies of random
 * ones), must write exactly the pixels 0.2.0's loops found from the
 * primitive and its clip window, each its colour, and nothing else: a
 * builder that loses pixels (its bounds, its steps) shows here, which the
 * bounds check above, drawing within the record's own bounds, cannot see.
 */
static int ref_floor(i64 n, i64 d)
{
    i64 q = n / d;
    return (int)((n % d != 0 && n < 0) ? q - 1 : q);
}

static int ref_ceil(i64 n, i64 d)
{
    return -ref_floor(-n, d);
}

/* The pixel nearest to a + (b - a) num / den, num held to [0, den]. */
static int ref_nearest(i64 a, i64 b, i64 num, i64 den, int half_up)
{
    i64 c;

    if (den <= 0 || num <= 0)
        num = 0, den = 1;
    else if (num > den)
        num = den;
    c = a * den + (b - a) * num;
    return half_up ? ref_floor(c + 128 * den, 256 * den) : ref_ceil(c - 128 * den, 256 * den);
}

static unsigned char want_px[(WIN + 12) * MAXN][(WIN + 12) * MAXN];

static void mark(int x, int y, int ox, int oy, int side, int cx0, int cy0, int cx1, int cy1)
{
    if (x < cx0 || x > cx1 || y < cy0 || y > cy1)
        return;
    if (x - ox >= 0 && y - oy >= 0 && x - ox < side && y - oy < side)
        want_px[y - oy][x - ox] = 1;
}

static void ref_footprint(const jbi_prim *p, int n, int ox, int oy, int side)
{
    int cx0 = p->clip_x0 * n, cy0 = p->clip_y0 * n;
    int cx1 = (p->clip_x1 + 1) * n - 1, cy1 = (p->clip_y1 + 1) * n - 1;
    int x, y, i;

    memset(want_px, 0, sizeof want_px);
    if (p->kind == JBI_PRIM_RECT) {
        for (y = p->u.rect.y * n; y < (p->u.rect.y + p->u.rect.h) * n; ++y)
            for (x = p->u.rect.x * n; x < (p->u.rect.x + p->u.rect.w) * n; ++x)
                mark(x, y, ox, oy, side, cx0, cy0, cx1, cy1);
        return;
    }
    {
        const jbi_vertex *a = &p->u.line.v[0], *b = &p->u.line.v[1];
        int dx = b->x - a->x, dy = b->y - a->y;
        int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy, steps = adx > ady ? adx : ady;

        if (adx > 1023 || ady > 511)
            return;
        if (n == 1) {
            for (i = 0; i <= steps; ++i) {
                if (adx > ady) {
                    x = a->x + (dx < 0 ? -i : i);
                    y = a->y + ref_floor(2 * (i64)i * dy + steps, 2 * (i64)steps);
                } else if (steps > 0) {
                    y = a->y + (dy < 0 ? -i : i);
                    x = a->x + ref_floor(2 * (i64)i * dx + steps - 1, 2 * (i64)steps);
                } else {
                    x = a->x;
                    y = a->y;
                }
                mark(x, y, ox, oy, side, cx0, cy0, cx1, cy1);
            }
        } else {
            i64 P0[2] = {(i64)p->u.line.qx[0] * n, (i64)p->u.line.qy[0] * n};
            i64 P1[2] = {(i64)p->u.line.qx[1] * n, (i64)p->u.line.qy[1] * n};
            i64 dmaj = P1[0] - P0[0], dmin = P1[1] - P0[1];
            int major = (dmaj < 0 ? -dmaj : dmaj) > (dmin < 0 ? -dmin : dmin) ? 0 : 1;
            int ms, me, len, m, k;

            if (P1[major] < P0[major])
                for (k = 0; k < 2; ++k) {
                    i64 t = P0[k];
                    P0[k] = P1[k];
                    P1[k] = t;
                }
            ms = ref_floor(P0[major] + 128, 256);
            me = ref_floor(P1[major] + 128, 256) + n - 1;
            len = me - ms - (n - 1);
            for (m = ms; m <= me; ++m) {
                int lo = ref_nearest(P0[major ^ 1], P1[major ^ 1], 2 * (i64)(m - ms) - (n - 1),
                                     2 * (i64)len, major == 0);

                for (k = lo; k < lo + n; ++k) {
                    if (major == 0)
                        mark(m, k, ox, oy, side, cx0, cy0, cx1, cy1);
                    else
                        mark(k, m, ox, oy, side, cx0, cy0, cx1, cy1);
                }
            }
        }
    }
}

static void footprints(const Pass *ps, int count, uint16_t *hvram, uint8_t *cols)
{
    enum { MARGIN = 6 };
    jbi_rows rows = {4, 1, 0};
    jbi_target t;
    jbi_hires h;
    int n = ps->scale, i, side = (WIN + 2 * MARGIN) * n;
    uint16_t *before = malloc((size_t)side * side * 2);
    uint16_t *pix = n == 1 ? vram1 : hvram;
    int width = JBI_VRAM_W * n;
    char ctx[96];

    if (before == NULL)
        exit(2);
    set_targets(ps, &t, &h, hvram, cols);
    for (i = 0; i < count; ++i) {
        int wx = range(MARGIN, JBI_VRAM_W - WIN - MARGIN);
        int wy = range(MARGIN, JBI_VRAM_H - WIN - MARGIN);
        int ox = (wx - MARGIN) * n, oy = (wy - MARGIN) * n, x, y, cr, cg, cb;
        uint16_t colour;
        jbi_prim p;

        if (next() & 1) {
            random_rect(&p, wx, wy);
            cr = p.u.rect.r, cg = p.u.rect.g, cb = p.u.rect.b;
        } else {
            random_line(&p, wx, wy, ps->precise);
            cr = p.u.line.v[0].r, cg = p.u.line.v[0].g, cb = p.u.line.v[0].b;
        }
        p.flags = 0;
        p.depth = 0;
        p.dither = 0;
        p.check_mask = 0;
        colour = (uint16_t)((cr >> 3) | (cg >> 3) << 5 | (cb >> 3) << 10 | p.set_mask);
        snprintf(ctx, sizeof ctx, "%dx precise %d, kind %d, primitive %d", n, ps->precise,
                 p.kind, i);
        for (y = 0; y < side; ++y)
            memcpy(&before[(size_t)y * side], &pix[(size_t)(oy + y) * width + ox],
                   (size_t)side * 2);
        if (n == 1)
            jbi_raster_prim(&p, &rows, &t);
        else
            jbi_raster_prim_hires(&p, &rows, &h);
        ref_footprint(&p, n, ox, oy, side);
        for (y = 0; y < side; ++y)
            for (x = 0; x < side; ++x) {
                uint16_t got = pix[(size_t)(oy + y) * width + ox + x];

                check(want_px[y][x] ? got == colour : got == before[(size_t)y * side + x],
                      "footprint from the primitive", ctx, ox + x, oy + y);
            }
    }
    free(before);
}

/* Check both origins, even for triangles whose full range does not
   fit. The low 64 bits of each coefficient must still agree. */
static void compact_planes(const jbi_persp_rec *r, const jbi_persp *pp, int x, int y)
{
    jbi_persp_weights64 w;
    jbi_i128 row[6], pt[6];

    jbi_persp_weights(&w, r, x - r->xa, y - r->ya);
    jbi_persp_row(pp, y, row);
    jbi_persp_point(pp, row, x, pt);
    for (int k = 0; k <= r->count; ++k) {
        uint64_t a, gx, gy;

        jbi_persp_plane64(&a, &gx, &gy, &w, r, k);
        check(a == jbi_w2_shr(jbi_w_words(pt[k]), 8).lo &&
                  gx == jbi_w2_shr(jbi_w_words(pp->gx[k]), 8).lo &&
                  gy == jbi_w2_shr(jbi_w_words(pp->gy[k]), 8).lo,
              "compact plane agrees with shifted full plane", "persp", x, y);
    }
}

static void compact_bounds(void)
{
    jbi_persp_rec r = {0};

    r.d0[1] = 1 << 20;
    r.zeta[0] = r.zeta[1] = INT64_C(1) << 18;
    r.zeta[2] = (INT64_C(1) << 44) - 1;
    check(jbi_persp_fits64(&r), "both compact bounds met", "persp", 0, 0);
    --r.zeta[1];
    check(!jbi_persp_fits64(&r), "too few bits in W", "persp", 0, 0);
    ++r.zeta[1];
    ++r.zeta[2];
    check(!jbi_persp_fits64(&r), "too many bits in W", "persp", 0, 0);
}

/* The record's direct evaluation against soft's planes, far and near. */
static void persp_forms(int count)
{
    int i;

    for (i = 0; i < count; ++i) {
        jbi_prim p;
        jbi_persp_rec r;
        jbi_persp pp;
        int64_t X[3], Y[3];
        int n = range(1, 8), j, k;

        random_tri(&p, range(0, 1000), range(0, 480), 1, 1);
        for (j = 0; j < 3; ++j) {
            X[j] = (int64_t)p.u.tri.qx[j] * n;
            Y[j] = (int64_t)p.u.tri.qy[j] * n;
        }
        if (!jbi_persp_rec_setup(&r, &p, X, Y, (int)(next() & 1), 8))
            continue;
        jbi_persp_planes(&pp, &r);
        compact_planes(&r, &pp, r.xa, r.ya);
        compact_planes(&r, &pp, 0, 0);
        for (j = 0; j < 40; ++j) {
            int reach = j < 20 ? 64 : j < 36 ? 1 << 16 : (1 << 24) - 1;
            int x = r.xa + range(-reach, reach), y = r.ya + range(-reach, reach);
            int frac = n == 1 ? 32 : 40;
            jbi_i128 row[6];
            long long a[5], b[5];
            i64 w[5];

            jbi_persp_row(&pp, y, row);
            jbi_persp_at(&pp, row, x, frac, (i64)1 << (frac - 16), a);
            jbi_persp_rec_at(&r, x, y, frac, (i64)1 << (frac - 16), b);
            words_rec_at(&r, x, y, frac, (i64)1 << (frac - 16), w);
            for (k = 0; k < r.count; ++k) {
                check(a[k] == b[k], "record evaluated directly equals the planes", "persp", x, y);
                check(a[k] == w[k], "two-word record model equals the planes", "persp", x, y);
            }
        }
    }
}

/* The precise vertices (0,0), (a,y), (a,y+1) in 1/256 pixels give
   a doubled area a before scaling. With the third red value different
   by d, the x gradient in GFRAC is trunc(-d y 2^20 / a). Vary both
   signs across hstep's 2^31 boundary and through non-integral steps. */
static void scaled_steps(void)
{
    static const int ys[] = {1, 31, 2047, 2048, 2049, 6143, 6144, 6145, 130816};
    jbi_prim p = {0};
    jbi_pass ps = {0};

    p.kind = JBI_PRIM_TRI;
    p.flags = JBI_F_GOURAUD;
    p.clip_x1 = p.clip_y1 = 63;
    for (int n = 2; n <= MAXN; ++n) {
        ps.scale = n;
        for (int a = 1; a <= 9; ++a) {
            p.u.tri.qx[1] = p.u.tri.qx[2] = a;
            for (size_t k = 0; k < sizeof ys / sizeof ys[0]; ++k) {
                int y = ys[k];

                p.u.tri.qy[1] = y;
                p.u.tri.qy[2] = y + 1;
                p.u.tri.v[1].y = p.u.tri.v[2].y = (y + 128) / 256;
                for (int sign = -1; sign <= 1; sign += 2) {
                    int d = sign * (y == 130816 ? 255 : 1);
                    i64 g = -(i64)d * y * ((i64)1 << 20) / a;
                    jbi_i128 num = jbi_w_shl(jbi_w_from64(g), 28);
                    jbi_w128 want = jbi_w_words(jbi_w_floordiv(num, jbi_w_from64(n)));
                    jbi_htri_rec r;

                    p.u.tri.v[0].r = p.u.tri.v[1].r = d < 0 ? -d : 0;
                    p.u.tri.v[2].r = d > 0 ? d : 0;
                    check(jbi_rec_htri(&r, &p, &ps) &&
                              r.sx[0].lo == want.lo && r.sx[0].hi == want.hi,
                          "scaled x step equals floor division", "hstep", a, sign * y);
                }
            }
        }
    }
}

int main(void)
{
    static const Pass passes[] = {
        {1, 0, 0, 4}, {1, 1, 0, 4}, {1, 1, 0, 1}, {1, 1, 0, 64},
        {2, 0, 0, 8}, {2, 0, 1, 8}, {3, 0, 1, 8}, {3, 0, 1, 1},
        {8, 0, 0, 8}, {8, 0, 1, 8}, {8, 0, 1, 64},
    };
    uint16_t *hvram = malloc((size_t)JBI_VRAM_W * MAXN * JBI_VRAM_H * MAXN * 2);
    uint8_t *cols = malloc((size_t)JBI_VRAM_W * MAXN);
    size_t i;

    edge_steps();
    scaled_steps();
    vram1 = malloc((size_t)JBI_VRAM_W * JBI_VRAM_H * 2);
    if (vram1 == NULL || hvram == NULL || cols == NULL)
        return 2;
    for (i = 0; i < (size_t)JBI_VRAM_W * JBI_VRAM_H; ++i)
        vram1[i] = (uint16_t)next();
    for (i = 0; i < (size_t)JBI_VRAM_W * MAXN * JBI_VRAM_H * MAXN; ++i)
        hvram[i] = (uint16_t)next();
    for (i = 0; i < 4096; ++i)
        palettes[i] = (uint16_t)next();
    for (i = 0; i < sizeof passes / sizeof passes[0]; ++i) {
        closed_forms(&passes[i], passes[i].scale == 8 ? 250 : 800, hvram, cols);
        bounds(&passes[i], 1500, hvram, cols);
        footprints(&passes[i], 600, hvram, cols);
    }
    compact_bounds();
    persp_forms(3000);
    printf("closed forms: %lld triangles drawn (%lld wide), %lld drawing nothing; pixels "
           "compared: %lld affine 1x, %lld narrow, %lld wide, %lld perspective\n",
           tris_drawn, tris_wide, tris_skipped, px_affine, px_narrow, px_wide, px_persp);
    printf("perspective rows clipped on the left: %lld\n", persp_rows_clipped);
    printf("raster_records: %lld checks, %lld failures\n", checks, failures);
    free(cols);
    free(hvram);
    free(vram1);
    return failures != 0;
}
