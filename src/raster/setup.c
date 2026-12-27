/*
 * The record builders (setup.h): every per-primitive decision and start
 * value of the 1x pass (src/soft/raster.c) and the scaled pass
 * (raster_hires.c), and the checks that the records' layout is std430's.
 */
#include "raster/setup.h"

#include "core/compiler.h"

#include <stddef.h>
#include <string.h>

typedef int64_t i64;

#define FRAC JBI_REC_FRAC
#define HF JBI_REC_HF
#define GFRAC JBI_REC_GFRAC
/* The console's interpolators: gradients with GFRAC fractional bits, and
   half a unit added to the start value (gradient(), jbi_rec_line). In
   FRAC fixed point every value is then a multiple of 2^(FRAC - GFRAC), so
   stepping is exact. */
#define GSCALE ((i64)1 << (FRAC - GFRAC))
#define HALF ((i64)1 << (FRAC - 1))
/* The scaled pass's start: half a unit, and HBIAS (raster_hires.c). */
#define HHALF ((i64)1 << (HF - 1))
#define HBIAS ((i64)1 << 20)

/* ------------------------------------------------------------------------ */
/* The layout: std430 places a struct's members at multiples of their
   alignment (8 for int64, 4 for int32, 8 for a struct holding an int64)
   and rounds its size to its alignment, as C does here. Every member's
   offset is asserted, each the last one's end, so C adds no padding of
   its own, and a member moved or swapped (a shader declares them in this
   order) does not compile. */

#define AT(T, m, off) _Static_assert(offsetof(T, m) == (off), #T "." #m " at " #off)
#define SIZE(T, n) _Static_assert(sizeof(T) == (n) && (n) % 8 == 0, #T " is " #n " bytes")

AT(jbi_w128, lo, 0);
AT(jbi_w128, hi, 8);
SIZE(jbi_w128, 16);

AT(jbi_rec_draw, kind, 0);
AT(jbi_rec_draw, mode, 4);
AT(jbi_rec_draw, x0, 8);
AT(jbi_rec_draw, y0, 12);
AT(jbi_rec_draw, x1, 16);
AT(jbi_rec_draw, y1, 20);
AT(jbi_rec_draw, depth, 24);
AT(jbi_rec_draw, semi_mode, 28);
AT(jbi_rec_draw, set_mask, 32);
AT(jbi_rec_draw, r, 36);
AT(jbi_rec_draw, g, 40);
AT(jbi_rec_draw, b, 44);
AT(jbi_rec_draw, tpx, 48);
AT(jbi_rec_draw, tpy, 52);
AT(jbi_rec_draw, clut_x, 56);
AT(jbi_rec_draw, clut_y, 60);
AT(jbi_rec_draw, and_x, 64);
AT(jbi_rec_draw, or_x, 68);
AT(jbi_rec_draw, and_y, 72);
AT(jbi_rec_draw, or_y, 76);
AT(jbi_rec_draw, clut, 80);
AT(jbi_rec_draw, zbits, 84);
SIZE(jbi_rec_draw, 88);

AT(jbi_persp_rec, zeta, 0);
AT(jbi_persp_rec, d0, 24);
AT(jbi_persp_rec, ddx, 48);
AT(jbi_persp_rec, ddy, 72);
AT(jbi_persp_rec, xa, 96);
AT(jbi_persp_rec, ya, 100);
AT(jbi_persp_rec, count, 104);
AT(jbi_persp_rec, span, 108);
AT(jbi_persp_rec, attr, 112);
AT(jbi_persp_rec, pad, 132);
SIZE(jbi_persp_rec, 136);

AT(jbi_depth_rec, w, 0);
AT(jbi_depth_rec, n, 136);
AT(jbi_depth_rec, lo, 152);
AT(jbi_depth_rec, hi, 156);
AT(jbi_depth_rec, frac, 160);
AT(jbi_depth_rec, c, 164);
SIZE(jbi_depth_rec, 168);

AT(jbi_depth_line, n, 0);
AT(jbi_depth_line, za, 8);
AT(jbi_depth_line, zb, 12);
AT(jbi_depth_line, den, 16);
AT(jbi_depth_line, lo, 20);
AT(jbi_depth_line, hi, 24);
AT(jbi_depth_line, frac, 28);
AT(jbi_depth_line, c, 32);
AT(jbi_depth_line, pad, 36);
SIZE(jbi_depth_line, 40);

AT(jbi_tri_rec, d, 0);
AT(jbi_tri_rec, tx, 88);
AT(jbi_tri_rec, ty, 92);
AT(jbi_tri_rec, mx, 96);
AT(jbi_tri_rec, my, 100);
AT(jbi_tri_rec, bx, 104);
AT(jbi_tri_rec, by, 108);
AT(jbi_tri_rec, cross, 112);
AT(jbi_tri_rec, pad, 116);
AT(jbi_tri_rec, start, 120);
AT(jbi_tri_rec, dx, 160);
AT(jbi_tri_rec, dy, 200);
AT(jbi_tri_rec, ax, 240);
AT(jbi_tri_rec, ay, 244);
AT(jbi_tri_rec, persp, 248);
SIZE(jbi_tri_rec, 384);

AT(jbi_htri_rec, d, 0);
AT(jbi_htri_rec, tx, 88);
AT(jbi_htri_rec, ty, 92);
AT(jbi_htri_rec, mx, 96);
AT(jbi_htri_rec, my, 100);
AT(jbi_htri_rec, bx, 104);
AT(jbi_htri_rec, by, 108);
AT(jbi_htri_rec, cross, 112);
AT(jbi_htri_rec, n, 116);
AT(jbi_htri_rec, sx, 120);
AT(jbi_htri_rec, sy, 200);
AT(jbi_htri_rec, lo, 280);
AT(jbi_htri_rec, hi, 320);
AT(jbi_htri_rec, ax, 360);
AT(jbi_htri_rec, ay, 364);
AT(jbi_htri_rec, a0, 368);
AT(jbi_htri_rec, pad, 388);
AT(jbi_htri_rec, persp, 392);
SIZE(jbi_htri_rec, 528);

AT(jbi_rect_rec, d, 0);
AT(jbi_rect_rec, ox, 88);
AT(jbi_rect_rec, oy, 92);
AT(jbi_rect_rec, u, 96);
AT(jbi_rect_rec, v, 100);
AT(jbi_rect_rec, du, 104);
AT(jbi_rect_rec, dv, 108);
AT(jbi_rect_rec, n, 112);
AT(jbi_rect_rec, pad, 116);
SIZE(jbi_rect_rec, 120);

AT(jbi_line_rec, d, 0);
AT(jbi_line_rec, c, 88);
AT(jbi_line_rec, cs, 112);
AT(jbi_line_rec, ax, 136);
AT(jbi_line_rec, ay, 140);
AT(jbi_line_rec, dx, 144);
AT(jbi_line_rec, dy, 148);
AT(jbi_line_rec, steps, 152);
AT(jbi_line_rec, x_major, 156);
AT(jbi_line_rec, sgn, 160);
AT(jbi_line_rec, pad, 164);
SIZE(jbi_line_rec, 168);

AT(jbi_hline_rec, d, 0);
AT(jbi_hline_rec, g12, 88);
AT(jbi_hline_rec, p0, 112);
AT(jbi_hline_rec, p1, 120);
AT(jbi_hline_rec, major, 128);
AT(jbi_hline_rec, swapped, 132);
AT(jbi_hline_rec, ms, 136);
AT(jbi_hline_rec, me, 140);
AT(jbi_hline_rec, len, 144);
AT(jbi_hline_rec, n, 148);
AT(jbi_hline_rec, steps, 152);
AT(jbi_hline_rec, c0, 156);
SIZE(jbi_hline_rec, 168);

AT(jbi_fill_rec, kind, 0);
AT(jbi_fill_rec, x, 4);
AT(jbi_fill_rec, y, 8);
AT(jbi_fill_rec, w, 12);
AT(jbi_fill_rec, h, 16);
AT(jbi_fill_rec, color, 20);
AT(jbi_fill_rec, n, 24);
AT(jbi_fill_rec, pad, 28);
SIZE(jbi_fill_rec, 32);

#undef AT
#undef SIZE

/* ------------------------------------------------------------------------ */
/* Shared */

static inline i64 floor_div64(i64 n, i64 d) /* d > 0 */
{
    i64 q = n / d;
    return (n % d != 0 && n < 0) ? q - 1 : q;
}

/* The draw state every record starts with. textured: the texture source
   and depth are the primitive's (else none). The bounds and mode are the
   builder's. */
static void draw_state(jbi_rec_draw *d, const jbi_prim *p, const jbi_pass *ps, int textured)
{
    d->kind = p->kind;
    d->mode = p->check_mask ? JBI_RM_CHECK_MASK : 0;
    d->depth = !textured ? 0 : p->depth == 4 ? 4 : p->depth == 8 ? 8 : 15;
    d->semi_mode = p->semi_mode;
    d->set_mask = p->set_mask;
    d->r = d->g = d->b = 0;
    d->zbits = 0;
    if (textured) {
        d->tpx = p->tex.tpx;
        d->tpy = p->tex.tpy;
        d->clut_x = p->tex.clut_x;
        d->clut_y = p->tex.clut_y;
        d->and_x = p->tex.and_x;
        d->or_x = p->tex.or_x;
        d->and_y = p->tex.and_y;
        d->or_y = p->tex.or_y;
        /* Vulkan supplies its own slot after setup, with no CPU pool. */
        d->clut =
            ps->palettes && p->tex.clut ? (int32_t)(p->tex.clut - ps->palettes) : JBI_REC_NO_CLUT;
    } else {
        d->tpx = d->tpy = d->clut_x = d->clut_y = 0;
        d->and_x = d->or_x = d->and_y = d->or_y = 0;
        d->clut = JBI_REC_NO_CLUT;
    }
}

/* zq usable as a depth (depth.h). */
static int zq_ok(int32_t zq)
{
    return zq >= 1 && zq <= JBI_ZQ_MAX;
}

/*
 * The depth a record of p writes, in a pass that writes depth (the one
 * displayed): with JBI_F_DEPTH, front or far as a constant; vertices' depths
 * (verts of them) as a constant where they are all the same, else
 * JBI_RM_ZINTERP (the record's depth part, jbi_rec_*_z); front where a
 * depth is out of range. Nothing without JBI_F_DEPTH.
 */
static void depth_state(jbi_rec_draw *d, const jbi_prim *p, int verts)
{
    int i, same = 1, ok = 1;

    if (!(p->flags & JBI_F_DEPTH))
        return;
    switch (p->zmode) {
    case JBI_Z_FRONT:
        d->mode |= JBI_RM_ZCONST;
        d->zbits = JBI_DEPTH_FRONT;
        return;
    case JBI_Z_FAR:
        d->mode |= JBI_RM_ZCONST;
        d->zbits = JBI_DEPTH_FAR;
        return;
    case JBI_Z_VERTS:
        for (i = 0; i < verts; ++i) {
            ok &= zq_ok(p->zq[i]);
            same &= p->zq[i] == p->zq[0];
        }
        if (!ok) {
            d->mode |= JBI_RM_ZCONST;
            d->zbits = JBI_DEPTH_FRONT;
        } else if (same) {
            d->mode |= JBI_RM_ZCONST;
            d->zbits = jbi_depth_bits((uint64_t)p->zq[0], p->zexp);
        } else {
            d->mode |= JBI_RM_ZINTERP;
        }
        return;
    default:
        return;
    }
}

/* A record whose depth part would have nothing to interpolate (a line of
   one pixel): its first vertex's depth as a constant. */
static void depth_const(jbi_rec_draw *d, const jbi_prim *p)
{
    if (!(d->mode & JBI_RM_ZINTERP))
        return;
    d->mode = (d->mode & ~JBI_RM_ZINTERP) | JBI_RM_ZCONST;
    d->zbits = jbi_depth_bits((uint64_t)p->zq[0], p->zexp);
}

/* Whether a perspective triangle's colours (prim.h, u.tri.pattr) differ. */
static int persp_gouraud(const jbi_prim *p)
{
    const uint8_t(*pa)[5] = p->u.tri.pattr;

    return !(pa[0][2] == pa[1][2] && pa[0][2] == pa[2][2] && pa[0][3] == pa[1][3] &&
             pa[0][3] == pa[2][3] && pa[0][4] == pa[1][4] && pa[0][4] == pa[2][4]);
}

static int same_colour(const jbi_vertex *v)
{
    return v[0].r == v[1].r && v[0].r == v[2].r && v[0].g == v[1].g && v[0].g == v[2].g &&
           v[0].b == v[1].b && v[0].b == v[2].b;
}

/* Vertex v's attribute k: r, g, b, u, v. */
static int vattr(const jbi_vertex *v, int k)
{
    return k == 0 ? v->r : k == 1 ? v->g : k == 2 ? v->b : k == 3 ? v->u : v->v;
}

/* ------------------------------------------------------------------------ */
/* Triangles at 1x */

/*
 * Gradient of attribute values a0..a2 in FRAC fixed point: the console's,
 * with GFRAC (12) fractional bits, the quotient truncated toward zero (C's
 * division), then scaled to FRAC. Fitted to ps1-tests' dumps, not taken
 * from psx-spx, which does not give the precision: with the start value
 * a0 + 1/2 (jbi_rec_tri), it reproduces every pixel of triangle's three
 * Gouraud triangles (157440 pixels, with and without dithering) and of
 * uv-interpolation's 512 Gouraud quads (65280) and 256 textured quads (u,
 * 32640), and no other choice tried does (11 or 13 bits, rounding or
 * flooring the quotient, other start biases, another reference vertex:
 * docs/conformance.md, "`triangle` and `uv-interpolation`: polygon
 * attribute interpolation"). The numerators can be negative, so they are
 * scaled by multiplying (a left shift of a negative value is undefined).
 * too_far limits both coordinate differences to at most 1023. Thus
 * |ax|, |ay| <= 2 * 255 * 1023 < 2^19 and even the scaled numerators
 * fit in a signed 32-bit int. Widen only after the division.
 */
static inline void gradient(int a0, int a1, int a2, const jbi_vertex *v0,
                            const jbi_vertex *v1, const jbi_vertex *v2, int area,
                            i64 *ddx, i64 *ddy)
{
    int ax = (a1 - a0) * (v2->y - v0->y) - (a2 - a0) * (v1->y - v0->y);
    int ay = (a2 - a0) * (v1->x - v0->x) - (a1 - a0) * (v2->x - v0->x);
    _Static_assert(GFRAC == 12, "32-bit gradient numerator");
    *ddx = (ax * (1 << GFRAC) / area) * GSCALE;
    *ddy = (ay * (1 << GFRAC) / area) * GSCALE;
}

/* Sort just the coordinates, keeping vertex attributes in input
   order for interpolation. Equal heights need no swap. */
typedef struct {
    int x, y;
} point;

static inline void order_y(point *a, point *b)
{
    point lo = *a, hi = *b;
    int swap = lo.y > hi.y;

    a->x = swap ? hi.x : lo.x;
    a->y = swap ? hi.y : lo.y;
    b->x = swap ? lo.x : hi.x;
    b->y = swap ? lo.y : hi.y;
}

int jbi_rec_tri(jbi_tri_rec *r, const jbi_prim *p, const jbi_pass *ps)
{
    const jbi_vertex *v = p->u.tri.v;
    int flags = p->flags;
    int gouraud = (flags & JBI_F_GOURAUD) != 0;
    int textured = (flags & JBI_F_TEXTURED) != 0;
    int raw = textured && (flags & JBI_F_RAW);
    int persp = 0, dither, area, k, minx, maxx, x0, x1, y0, y1;

    if (flags & JBI_F_NO_1X)
        return 0; /* drawn in the scaled pass only (prim.h) */

    point top = {v[0].x, v[0].y}, mid = {v[1].x, v[1].y}, bot = {v[2].x, v[2].y};

    order_y(&top, &mid);
    order_y(&top, &bot);
    order_y(&mid, &bot);
    minx = v[0].x < v[1].x ? v[0].x : v[1].x;
    minx = v[2].x < minx ? v[2].x : minx;
    maxx = v[0].x > v[1].x ? v[0].x : v[1].x;
    maxx = v[2].x > maxx ? v[2].x : maxx;
    /* The largest distance between any pair on either axis is
       already known from the bounds. */
    if (maxx - minx > 1023 || bot.y - top.y > 511)
        return 0;
    area = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y);
    if (area == 0)
        return 0;

    /* Exclude the bottom and right edges, then clip. Each column
       of an edge lies between its endpoints. */
    y0 = top.y < p->clip_y0 ? p->clip_y0 : top.y;
    y1 = bot.y > p->clip_y1 + 1 ? p->clip_y1 : bot.y - 1;
    x0 = minx < p->clip_x0 ? p->clip_x0 : minx;
    x1 = maxx > p->clip_x1 + 1 ? p->clip_x1 : maxx - 1;
    if (y0 > y1 || x0 > x1)
        return 0;

    /* Gouraud with equal vertex colours renders as flat (still dithered);
       raw textures ignore colour. */
    if (raw)
        gouraud = 0;
    dither = p->dither && ps->dither && (gouraud || (textured && !raw));

    /* Perspective-correct only where this pass is the one displayed. Its
       colours are the perspective attributes (prim.h), so whether it is
       flat, and its colour if so, come from those; the affine pass, and a
       perspective set-up that fails, use the vertices'. */
    draw_state(&r->d, p, ps, textured);
    r->d.x0 = x0;
    r->d.y0 = y0;
    r->d.x1 = x1;
    r->d.y1 = y1;
    r->d.r = v[0].r;
    r->d.g = v[0].g;
    r->d.b = v[0].b;
    if (textured && (flags & JBI_F_PERSP) && ps->persp) {
        int64_t X[3] = {(int64_t)v[0].x * 256, (int64_t)v[1].x * 256, (int64_t)v[2].x * 256};
        int64_t Y[3] = {(int64_t)v[0].y * 256, (int64_t)v[1].y * 256, (int64_t)v[2].y * 256};
        int pg = gouraud && persp_gouraud(p);

        persp = jbi_persp_rec_setup(&r->persp, p, X, Y, pg, ps->persp_span);
        if (persp) {
            gouraud = pg;
            r->d.r = p->u.tri.pattr[0][2];
            r->d.g = p->u.tri.pattr[0][3];
            r->d.b = p->u.tri.pattr[0][4];
        }
    }
    if (!persp && gouraud && same_colour(v))
        gouraud = 0;
    if (!persp) /* not read; zero so that a record's bytes are its inputs' */
        memset(&r->persp, 0, sizeof r->persp);

    /* The affine values: interpolated colours, and texture coordinates
       unless they are perspective-correct. The values at vertex 0 are its
       own plus half a unit (gradient()). */
    for (k = 0; k < 5; ++k) {
        int used = k < 3 ? gouraud && !persp : textured && !persp;

        r->start[k] = r->dx[k] = r->dy[k] = 0;
        if (used) {
            gradient(vattr(&v[0], k), vattr(&v[1], k), vattr(&v[2], k), &v[0], &v[1], &v[2],
                     area, &r->dx[k], &r->dy[k]);
            r->start[k] = ((i64)vattr(&v[0], k) << FRAC) + HALF;
        }
    }
    r->d.mode |= (gouraud ? JBI_RM_GOURAUD : 0) | (raw ? JBI_RM_RAW : 0) |
                 ((flags & JBI_F_SEMI) ? JBI_RM_SEMI : 0) | (dither ? JBI_RM_DITHER : 0) |
                 (persp ? JBI_RM_PERSP : 0);
    if (ps->persp) /* the pass displayed writes depth */
        depth_state(&r->d, p, 3);
    r->ax = v[0].x;
    r->ay = v[0].y;
    r->tx = top.x;
    r->ty = top.y;
    r->mx = mid.x;
    r->my = mid.y;
    r->bx = bot.x;
    r->by = bot.y;
    /* < 0: the middle vertex is left of the long edge top-bottom. */
    k = (mid.x - top.x) * (bot.y - top.y) - (bot.x - top.x) * (mid.y - top.y);
    r->cross = k < 0 ? -1 : k > 0;
    r->pad = 0;
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Triangles scaled */

/*
 * The bounds. A vertex's 1x position is a drawing offset (-1024..1023)
 * plus an 11-bit coordinate (-1024..1023), so -2048..2046, and a precise
 * one lies within 1 1/8 pixels (288/256) of it (gp0.c, PRECISE_SLACK):
 * |qx|, |qy| <= 2048 * 256 + 288 = 2^19 + 288 in 1/256 pixels. Two
 * vertices of a triangle drawn are at most 1023 pixels apart in x and 511
 * in y (too_far), so their qx differ by at most 1023 * 256 + 576 = 262464
 * (just over 2^18) and their qy by at most 511 * 256 + 576 = 131392 (just
 * over 2^17); X and Y (1/256 scaled pixels) are those times the scale
 * n <= 8, under 2^22.01, so int32 in a record. The doubled area in 1/256
 * pixels is a non-zero integer: at least 1 for precise vertices, 65536 for
 * integer ones, and n^2 times that in X, Y.
 *
 * The gradients per 1x pixel of attribute values a0..a2 (0..255) at
 * vertices X, Y, with the console's GFRAC fractional bits truncated toward
 * zero (gradient()): the 1x pass's for integer vertices. area is
 * the doubled signed area. nx = a0 (Y1 - Y2) + a1 (Y2 - Y0) + a2 (Y0 - Y1),
 * whose three coefficients sum to zero, so |nx| <= 255 times the largest
 * of them: |nx| <= 255 * 131392 * n and |ny| <= 255 * 262464 * n, both
 * under 2^26 * n <= 2^29. The products are under 2^29 * 2^20 * 2^3 =
 * 2^52, and the quotient is under 2^26 * n * 2^20 * n / n^2 = 2^46 (2^34 a
 * pixel: a sliver from precise vertices, area 1). For integer vertices it
 * is at most 255 * 1023 * 2^12 < 2^30 (the largest coefficient is a
 * difference of two vertices' positions, at most 1023 pixels, and the area
 * at least 65536 n^2). Nothing is capped: the gradient keeps the
 * triangle's direction however steep, and the values are held to the
 * vertices' range only where they are used (raster_hires.c, hi_rows).
 */
static void hgradient(int a0, int a1, int a2, const i64 *X, const i64 *Y, i64 area, int n,
                      i64 *gx, i64 *gy)
{
    i64 nx = (i64)(a1 - a0) * (Y[2] - Y[0]) - (i64)(a2 - a0) * (Y[1] - Y[0]);
    i64 ny = (i64)(a2 - a0) * (X[1] - X[0]) - (i64)(a1 - a0) * (X[2] - X[0]);

    *gx = nx * ((i64)1 << (GFRAC + 8)) * n / area;
    *gy = ny * ((i64)1 << (GFRAC + 8)) * n / area;
}

/* Step per scaled pixel in HF, floor(g 2^28 / n), with |g| < 2^46.
   For |g| < 2^31 use a reciprocal r = 2^62 / n rounded down for a
   negative g, up (strictly) otherwise. Then g r / 2^34 differs from
   g 2^28 / n by at least zero and less than 2^31 / 2^34 = 1/8.
   Its floor is the same, since the original fractional part is at
   most (n - 1) / n and n <= 8. */
static jbi_w128 hstep(i64 g, int n)
{
    static const i64 recip[] = {
        0, (i64)1 << 62, ((i64)1 << 62) / 2, ((i64)1 << 62) / 3, ((i64)1 << 62) / 4,
        ((i64)1 << 62) / 5, ((i64)1 << 62) / 6, ((i64)1 << 62) / 7, ((i64)1 << 62) / 8};
    i64 q, m;

    _Static_assert(JBI_MAX_SCALE == 8 && HF - GFRAC == 28, "hstep reciprocal");
    if (g == 0) /* as every attribute not interpolated */
        return jbi_w_words(jbi_w_from64(0));
    if (g > -((i64)1 << 31) && g < ((i64)1 << 31)) {
        i64 r = recip[n] + (g >= 0);

        return jbi_w_words(jbi_w_sar(jbi_w_mul64(g, r), 34));
    }
    /* Steep precise triangles. Split g = q n + m, 0 <= m < n, to
       avoid a 128-bit division. The step is under 2^74 / n. */
    q = jbi_w_floordiv64(g, n);
    m = g - q * n;
    return jbi_w_words(jbi_w_add(jbi_w_shl(jbi_w_from64(q), HF - GFRAC),
                                 jbi_w_from64((m << (HF - GFRAC)) / n)));
}

/*
 * The triangles whose gradients are all under JBI_NARROW_G in magnitude
 * (2^18 a 1x pixel) have values that fit 64 bits at every pixel drawn
 * (raster_hires.c, hvalue64): every integer-vertex triangle the GPU draws
 * (the bound above), and every precise one but slivers. The rest are
 * JBI_RM_WIDE.
 */
#define NARROW_G ((i64)1 << 30)

/* For scales 2, 4 and 8 the steps are multiples of 2^25 in Q40.
   The low 24 bits of a starting value can never carry, so dropping
   them gives exact integer parts throughout the row. Other scales
   can use 16.16 with a row test (affine_x86.h). For both, require
   gradients under 2^11 per 1x pixel. At covered points the unrounded
   plane is in [0,255], truncation of both gradients costs under one
   unit (1026 + 514 pixels at < 2^-12 each), and moving to the sample
   centre adds under 2^11. Even with the half, bias and a factor of
   eight for sub-texels the integer part fits a signed 16-bit lane
   before clamping. See hvalue64 in raster_hires.c. */
#define Q16_G ((i64)1 << (11 + GFRAC))

static inline void scaled_vertices(const jbi_prim *p, int n, i64 X[3], i64 Y[3])
{
    for (int i = 0; i < 3; ++i) {
        X[i] = (i64)p->u.tri.qx[i] * n;
        Y[i] = (i64)p->u.tri.qy[i] * n;
    }
}

/* Set up just the coverage, shared with the scaled visibility
   pass. Return the signed area, or zero for a rejected triangle. */
static inline i64 htri_shape(jbi_htri_rec *r, const jbi_prim *p, int n, i64 X[3], i64 Y[3])
{
    const jbi_vertex *v = p->u.tri.v;
    int minx, maxx, x0, x1, y0, y1;
    i64 area, cross;

    if (p->flags & JBI_F_NO_SCALED)
        return 0; /* drawn in the 1x pass only (prim.h) */
    if (jbi_too_far(&v[0], &v[1]) || jbi_too_far(&v[1], &v[2]) || jbi_too_far(&v[2], &v[0]))
        return 0;
    scaled_vertices(p, n, X, Y);
    area = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]);
    if (area == 0)
        return 0;

    /* Even at 8x the coordinates have magnitude below 2^23
       (the bounds above). Their products still need 64 bits. */
    point top = {(int)X[0], (int)Y[0]}, mid = {(int)X[1], (int)Y[1]};
    point bot = {(int)X[2], (int)Y[2]};

    minx = top.x < mid.x ? top.x : mid.x;
    minx = bot.x < minx ? bot.x : minx;
    maxx = top.x > mid.x ? top.x : mid.x;
    maxx = bot.x > maxx ? bot.x : maxx;
    order_y(&top, &mid);
    order_y(&top, &bot);
    order_y(&mid, &bot);
    /* ceil(q / 256) = floor((q + 255) / 256) for both signs.
       Exclude the bottom and right edges, then clip as at 1x. */
    y0 = (int)jbi_w_sar64(top.y + 255, 8);
    y1 = (int)jbi_w_sar64(bot.y + 255, 8) - 1;
    x0 = (int)jbi_w_sar64(minx + 255, 8);
    x1 = (int)jbi_w_sar64(maxx + 255, 8) - 1;
    if (y0 < p->clip_y0 * n)
        y0 = p->clip_y0 * n;
    if (y1 > (p->clip_y1 + 1) * n - 1)
        y1 = (p->clip_y1 + 1) * n - 1;
    if (x0 < p->clip_x0 * n)
        x0 = p->clip_x0 * n;
    if (x1 > (p->clip_x1 + 1) * n - 1)
        x1 = (p->clip_x1 + 1) * n - 1;
    if (y0 > y1 || x0 > x1)
        return 0;

    r->d.x0 = x0;
    r->d.y0 = y0;
    r->d.x1 = x1;
    r->d.y1 = y1;

    r->ax = (int32_t)X[0];
    r->ay = (int32_t)Y[0];
    r->tx = top.x;
    r->ty = top.y;
    r->mx = mid.x;
    r->my = mid.y;
    r->bx = bot.x;
    r->by = bot.y;
    cross = (i64)(mid.x - top.x) * (bot.y - top.y) - (i64)(bot.x - top.x) * (mid.y - top.y);
    r->cross = cross < 0 ? -1 : cross > 0;
    r->n = n;
    r->pad = 0;
    return area;
}

int64_t jbi_htri_shape(jbi_htri_rec *r, const jbi_prim *p, int n)
{
    i64 X[3], Y[3];

    return htri_shape(r, p, n, X, Y);
}

/* Only retained records need both sets of fields initialised. The
   immediate consumers branch on JBI_RM_PERSP before reading either. */
static JBI_ALWAYS_INLINE int build_htri(jbi_htri_rec *r, const jbi_prim *p, const jbi_pass *ps,
                                        int full, i64 area)
{
    const jbi_vertex *v = p->u.tri.v;
    int n = ps->scale, flags = p->flags;
    int gouraud = (flags & JBI_F_GOURAUD) != 0;
    int textured = (flags & JBI_F_TEXTURED) != 0;
    int raw = textured && (flags & JBI_F_RAW);
    int persp = 0, wide = 0, dither, i;
    int compact = 1;
    i64 X[3], Y[3];

    if (area) {
        /* Visibility kept the sorted vertices. The planes need
           the input order and the original anchor. */
        scaled_vertices(p, n, X, Y);
        r->ax = (int32_t)X[0];
        r->ay = (int32_t)Y[0];
        r->pad = 0;
    } else {
        area = htri_shape(r, p, n, X, Y);
        if (!area)
            return 0;
    }
    if (raw)
        gouraud = 0;
    dither = ps->dither && p->dither && (gouraud || (textured && !raw));
    draw_state(&r->d, p, ps, textured);

    /* Perspective-correct: flat or not, and the flat colour, from the
       perspective attributes this pass draws with (prim.h), as at 1x; a
       failed set-up falls back to the vertices'. */
    r->d.r = v[0].r;
    r->d.g = v[0].g;
    r->d.b = v[0].b;
    if (textured && (flags & JBI_F_PERSP)) {
        int pg = gouraud && persp_gouraud(p);

        persp = jbi_persp_rec_setup(&r->persp, p, X, Y, pg, ps->persp_span);
        if (persp) {
            gouraud = pg;
            r->d.r = p->u.tri.pattr[0][2];
            r->d.g = p->u.tri.pattr[0][3];
            r->d.b = p->u.tri.pattr[0][4];
        }
    }
    if (!persp && gouraud && same_colour(v))
        gouraud = 0;
    if (!persp && full)
        memset(&r->persp, 0, sizeof r->persp);

    if (!persp || full) {
        for (i = 0; i < 5; ++i) {
            /* The range each value is held to: integer parts from the
               vertices' least to their greatest. */
            int a0 = vattr(&v[0], i), a1 = vattr(&v[1], i), a2 = vattr(&v[2], i);
            int lo = a0 < a1 ? a0 : a1, hi = a0 > a1 ? a0 : a1;
            int used = i < 3 ? gouraud && !persp : textured && !persp;
            i64 gx = 0, gy = 0;

            lo = a2 < lo ? a2 : lo;
            hi = a2 > hi ? a2 : hi;
            r->lo[i] = (i64)lo << HF;
            r->hi[i] = ((i64)(hi + 1) << HF) - 1;
            r->a0[i] = a0;
            if (used) {
                hgradient(a0, a1, a2, X, Y, area, n, &gx, &gy);
                if (gx >= Q16_G || gx <= -Q16_G || gy >= Q16_G || gy <= -Q16_G)
                    compact = 0;
                if (gx >= NARROW_G || gx <= -NARROW_G || gy >= NARROW_G || gy <= -NARROW_G)
                    wide = 1;
            }
            r->sx[i] = hstep(gx, n);
            r->sy[i] = hstep(gy, n);
        }
    }
    r->d.mode |= (gouraud ? JBI_RM_GOURAUD : 0) | (raw ? JBI_RM_RAW : 0) |
                 ((flags & JBI_F_SEMI) ? JBI_RM_SEMI : 0) | (dither ? JBI_RM_DITHER : 0) |
                 (persp ? JBI_RM_PERSP : 0) | (wide ? JBI_RM_WIDE : 0);
    if (compact && !persp)
        r->d.mode |= JBI_RM_Q16;
    depth_state(&r->d, p, 3);
    return 1;
}

int jbi_rec_htri(jbi_htri_rec *r, const jbi_prim *p, const jbi_pass *ps)
{
    return build_htri(r, p, ps, 1, 0);
}

int jbi_rec_htri_draw(jbi_htri_rec *r, const jbi_prim *p, const jbi_pass *ps, int64_t area)
{
    return build_htri(r, p, ps, 0, area);
}

/* ------------------------------------------------------------------------ */
/* Rectangles (TILE, SPRT): no shading, no dithering, texture coordinates
   step by one texel per 1x pixel from the top-left corner. Above 1x each
   texel or pixel is an N x N block. */

int jbi_rec_rect(jbi_rect_rec *r, const jbi_prim *p, const jbi_pass *ps)
{
    int n = ps->scale, textured = (p->flags & JBI_F_TEXTURED) != 0;
    int x0 = p->u.rect.x * n, y0 = p->u.rect.y * n;
    int x1 = (p->u.rect.x + p->u.rect.w) * n, y1 = (p->u.rect.y + p->u.rect.h) * n;

    if (x0 < p->clip_x0 * n)
        x0 = p->clip_x0 * n;
    if (y0 < p->clip_y0 * n)
        y0 = p->clip_y0 * n;
    if (x1 > (p->clip_x1 + 1) * n)
        x1 = (p->clip_x1 + 1) * n;
    if (y1 > (p->clip_y1 + 1) * n)
        y1 = (p->clip_y1 + 1) * n;
    if (x0 >= x1 || y0 >= y1)
        return 0;
    draw_state(&r->d, p, ps, textured);
    r->d.x0 = x0;
    r->d.y0 = y0;
    r->d.x1 = x1 - 1;
    r->d.y1 = y1 - 1;
    r->d.r = p->u.rect.r;
    r->d.g = p->u.rect.g;
    r->d.b = p->u.rect.b;
    r->d.mode |= (textured && (p->flags & JBI_F_RAW) ? JBI_RM_RAW : 0) |
                 ((p->flags & JBI_F_SEMI) ? JBI_RM_SEMI : 0);
    if (n > 1 || ps->persp)
        depth_state(&r->d, p, 1);
    r->ox = p->u.rect.x * n;
    r->oy = p->u.rect.y * n;
    r->u = p->u.rect.u;
    r->v = p->u.rect.v;
    r->du = p->flip_x ? -1 : 1;
    r->dv = p->flip_y ? -1 : 1;
    r->n = n;
    r->pad = 0;
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Lines */

int jbi_rec_line(jbi_line_rec *r, const jbi_prim *p, const jbi_pass *ps)
{
    const jbi_vertex *a = &p->u.line.v[0], *b = &p->u.line.v[1];
    int dx = b->x - a->x, dy = b->y - a->y;
    int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
    int steps = adx > ady ? adx : ady;
    int gouraud = (p->flags & JBI_F_GOURAUD) != 0;
    int x_major = adx > ady, k, x0, x1, y0, y1;

    if (adx > 1023 || ady > 511)
        return 0;
    /* Every pixel lies between the ends on both axes (a rounded fraction
       of the way). */
    x0 = a->x < b->x ? a->x : b->x;
    x1 = a->x > b->x ? a->x : b->x;
    y0 = a->y < b->y ? a->y : b->y;
    y1 = a->y > b->y ? a->y : b->y;
    x0 = x0 < p->clip_x0 ? p->clip_x0 : x0;
    y0 = y0 < p->clip_y0 ? p->clip_y0 : y0;
    x1 = x1 > p->clip_x1 ? p->clip_x1 : x1;
    y1 = y1 > p->clip_y1 ? p->clip_y1 : y1;
    if (x0 > x1 || y0 > y1)
        return 0;
    draw_state(&r->d, p, ps, 0);
    r->d.x0 = x0;
    r->d.y0 = y0;
    r->d.x1 = x1;
    r->d.y1 = y1;
    r->d.r = a->r;
    r->d.g = a->g;
    r->d.b = a->b;
    /* Every line is dithered, flat or Gouraud (psx-spx, Line Commands). */
    r->d.mode |= (gouraud ? JBI_RM_GOURAUD : 0) | ((p->flags & JBI_F_SEMI) ? JBI_RM_SEMI : 0) |
                 (p->dither && ps->dither ? JBI_RM_DITHER : 0);
    if (ps->persp) {
        depth_state(&r->d, p, 2);
        if (steps == 0)
            depth_const(&r->d, p);
    }
    /* Colours as the console steps them: the first vertex's plus half a
       unit, and per step the difference over the steps with GFRAC
       fractional bits, truncated toward zero, as for polygons
       (gradient()). That reproduces every Gouraud pixel of ps1-tests'
       lines (with and without dithering, the polylines) but the 64 its
       program leaves undefined (tests/conformance/lines.exclude); 12 or
       more fractional bits all do, 11 or fewer do not, and the dump does not
       tell truncating from flooring a negative step. The differences can be
       negative, so they are scaled by multiplying. */
    for (k = 0; k < 3; ++k) {
        int c0 = k == 0 ? a->r : k == 1 ? a->g : a->b, c1 = k == 0 ? b->r : k == 1 ? b->g : b->b;

        r->c[k] = ((i64)c0 << FRAC) + HALF;
        r->cs[k] = steps > 0 && gouraud ? (i64)(c1 - c0) * ((i64)1 << GFRAC) / steps * GSCALE : 0;
    }
    r->ax = a->x;
    r->ay = a->y;
    r->dx = dx;
    r->dy = dy;
    r->steps = steps;
    r->x_major = x_major;
    r->sgn = (x_major ? dx : dy) < 0 ? -1 : 1;
    r->pad = 0;
    return 1;
}

int jbi_rec_hline(jbi_hline_rec *r, const jbi_prim *p, const jbi_pass *ps)
{
    const jbi_vertex *a = &p->u.line.v[0], *b = &p->u.line.v[1];
    int n = ps->scale;
    int adx = a->x > b->x ? a->x - b->x : b->x - a->x;
    int ady = a->y > b->y ? a->y - b->y : b->y - a->y;
    int gouraud = (p->flags & JBI_F_GOURAUD) != 0;
    i64 P0[2], P1[2], dmaj, dmin;
    int c1[3], major, steps, k, lo0, lo1, mlo[2], mhi[2], clo[2], chi[2];

    if (adx > 1023 || ady > 511)
        return 0;
    P0[0] = (i64)p->u.line.qx[0] * n;
    P0[1] = (i64)p->u.line.qy[0] * n;
    P1[0] = (i64)p->u.line.qx[1] * n;
    P1[1] = (i64)p->u.line.qy[1] * n;
    r->c0[0] = a->r, r->c0[1] = a->g, r->c0[2] = a->b;
    c1[0] = gouraud ? b->r : a->r;
    c1[1] = gouraud ? b->g : a->g;
    c1[2] = gouraud ? b->b : a->b;
    dmaj = P1[0] - P0[0];
    dmin = P1[1] - P0[1];
    major = (dmaj < 0 ? -dmaj : dmaj) > (dmin < 0 ? -dmin : dmin) ? 0 : 1;
    /* The colour steps of the 1x line (jbi_rec_line), from its first
       vertex. */
    steps = adx > ady ? adx : ady;
    for (k = 0; k < 3; ++k)
        r->g12[k] = steps > 0 ? (i64)(c1[k] - r->c0[k]) * ((i64)1 << GFRAC) / steps : 0;
    r->swapped = P1[major] < P0[major];
    if (r->swapped) {
        for (k = 0; k < 2; ++k) {
            i64 tq = P0[k];
            P0[k] = P1[k];
            P1[k] = tq;
        }
    }
    /* Major-axis pixels [ms, me]: the end points' N-pixel blocks and those
       between. The minor coordinate and colour run from the first block's
       centre to the last's. */
    r->ms = (int32_t)floor_div64(P0[major] + 128, 256);
    r->me = (int32_t)floor_div64(P1[major] + 128, 256) + n - 1;
    r->len = r->me - r->ms - (n - 1);
    /* The minor pixels run monotonically from the first block's to the
       last's, n of them each. */
    lo0 = jbi_line_nearest(P0[major ^ 1], P1[major ^ 1], -(i64)(n - 1), 2 * (i64)r->len,
                           major == 0);
    lo1 = jbi_line_nearest(P0[major ^ 1], P1[major ^ 1], 2 * (i64)(r->me - r->ms) - (n - 1),
                           2 * (i64)r->len, major == 0);
    mlo[major] = r->ms;
    mhi[major] = r->me;
    mlo[major ^ 1] = lo0 < lo1 ? lo0 : lo1;
    mhi[major ^ 1] = (lo0 > lo1 ? lo0 : lo1) + n - 1;
    clo[0] = p->clip_x0 * n;
    clo[1] = p->clip_y0 * n;
    chi[0] = (p->clip_x1 + 1) * n - 1;
    chi[1] = (p->clip_y1 + 1) * n - 1;
    for (k = 0; k < 2; ++k) {
        mlo[k] = mlo[k] < clo[k] ? clo[k] : mlo[k];
        mhi[k] = mhi[k] > chi[k] ? chi[k] : mhi[k];
        if (mlo[k] > mhi[k])
            return 0;
    }
    draw_state(&r->d, p, ps, 0);
    r->d.x0 = mlo[0];
    r->d.y0 = mlo[1];
    r->d.x1 = mhi[0];
    r->d.y1 = mhi[1];
    r->d.r = a->r;
    r->d.g = a->g;
    r->d.b = a->b;
    /* flat lines too, as at 1x */
    r->d.mode |= (gouraud ? JBI_RM_GOURAUD : 0) | ((p->flags & JBI_F_SEMI) ? JBI_RM_SEMI : 0) |
                 (ps->dither && p->dither ? JBI_RM_DITHER : 0);
    for (k = 0; k < 2; ++k) {
        r->p0[k] = (int32_t)P0[k];
        r->p1[k] = (int32_t)P1[k];
    }
    r->major = major;
    r->n = n;
    r->steps = steps;
    depth_state(&r->d, p, 2);
    if (r->len == 0)
        depth_const(&r->d, p);
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Fills (GP0(02h)): already aligned and wrapped by jbi_fill's rules. */

void jbi_rec_fill(jbi_fill_rec *r, const jbi_prim *p, const jbi_pass *ps)
{
    r->kind = JBI_PRIM_FILL;
    r->x = p->u.fill.x;
    r->y = p->u.fill.y;
    r->w = p->u.fill.w;
    r->h = p->u.fill.h;
    r->color = p->u.fill.color;
    r->n = ps->scale;
    r->pad = 0;
}

/* ------------------------------------------------------------------------ */
/* Depth (depth.h) */

int jbi_rec_tri_z(jbi_depth_rec *z, const jbi_tri_rec *r, const jbi_prim *p, const jbi_pass *ps)
{
    const jbi_vertex *v = p->u.tri.v;
    int64_t X[3], Y[3];
    int i;

    if (!(r->d.mode & JBI_RM_ZINTERP))
        return 0;
    for (i = 0; i < 3; ++i) {
        X[i] = (int64_t)v[i].x * 256;
        Y[i] = (int64_t)v[i].y * 256;
    }
    return jbi_depth_rec_setup(z, X, Y, p->zq, p->zexp, ps->persp_span);
}

int jbi_rec_htri_z(jbi_depth_rec *z, const jbi_htri_rec *r, const jbi_prim *p,
                   const jbi_pass *ps)
{
    int64_t X[3], Y[3];

    if (!(r->d.mode & JBI_RM_ZINTERP))
        return 0;
    scaled_vertices(p, ps->scale, X, Y);
    return jbi_depth_rec_setup(z, X, Y, p->zq, p->zexp, ps->persp_span);
}

int jbi_rec_line_z(jbi_depth_line *z, const jbi_line_rec *r, const jbi_prim *p)
{
    if (!(r->d.mode & JBI_RM_ZINTERP))
        return 0;
    jbi_depth_line_setup(z, p->zq[0], p->zq[1], r->steps, p->zexp);
    return 1;
}

int jbi_rec_hline_z(jbi_depth_line *z, const jbi_hline_rec *r, const jbi_prim *p)
{
    if (!(r->d.mode & JBI_RM_ZINTERP))
        return 0;
    jbi_depth_line_setup(z, p->zq[0], p->zq[1], 2 * r->len, p->zexp);
    return 1;
}
