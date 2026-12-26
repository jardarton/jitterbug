/*
 * Software rasterizer with PlayStation GPU semantics.
 *
 * - Vertices are integers; there is no sub-pixel precision. A pixel (x, y)
 *   is sampled at its integer coordinate. Triangles include their left and
 *   top edges and exclude the right and bottom ones, so a quad from (0, 0)
 *   to (16, 16) fills 16x16 pixels and shared edges are drawn once.
 * - Colours and texture coordinates are interpolated affinely over each
 *   triangle as the console does (fitted to its dumps; see gradient() in
 *   src/raster/setup.c): each attribute's x and y gradients have 12
 *   fractional bits, truncated toward zero; the value at a pixel is the
 *   first vertex's plus half a unit plus the gradients times the pixel's
 *   offset from that vertex, and its integer part is used.
 * - Textures are 4-bit or 8-bit indices into a CLUT, or direct 15-bit
 *   texels, read from the texture page in VRAM through the texture window.
 *   The CLUT's entries come from the palette the CLUT cache fixed for the
 *   primitive (jbi_tex_source.clut, src/soft/soft.c), or with the cache
 *   off from VRAM.
 *   Texel 0x0000 is transparent. A texel's bit 15 selects semi-transparency
 *   (for semi-transparent primitives) and is copied to the mask bit.
 * - Modulated texels are texel * colour / 128 per component, saturating.
 * - Dithering adds the 4x4 matrix offset to 8-bit colours before they are
 *   reduced to 5 bits; it applies to gouraud-shaded and modulated textured
 *   polygons and to every line, flat or gouraud (psx-spx, Line Commands),
 *   never to rectangles.
 * - Semi-transparency: B/2 + F/2, B + F, B - F, B + F/4, on 5-bit
 *   components with saturation.
 * - Mask: with check_mask, pixels whose bit 15 is set are not overwritten;
 *   set_mask forces bit 15 in every pixel drawn.
 *
 * The polygon span loop is specialised per texture depth and mode bits, so
 * the inner loop has no per-pixel dispatch.
 *
 * With perspective-correct texturing and no scaled pass (jbi_target), textured
 * triangles whose vertices have depths (JBI_F_PERSP, prim.h) are drawn
 * perspective-correct instead (persp_span); everything else stays as above.
 *
 * This is the 1x pass. Primitives carry their drawing state (jbi_prim);
 * each is set up as a record (src/raster/setup.c: the decisions, edges,
 * gradients and start values above) and drawn from it, and each function
 * draws only the rows a worker owns (jbi_rows); every row's values are
 * computed from the record alone, so the result is the same however the
 * rows are shared out. raster_hires.c is the scaled pass.
 *
 * Triangles and rectangles are drawn eight pixels at a time where there
 * are vectors to do it with (vspan.h), else, and where those cannot, by
 * the loops here, which define the pixels.
 */

/* A test's hook on every pixel (JBI_RASTER_PIXEL, below) needs the scalar
   loops. */
#if defined(JBI_RASTER_PIXEL) && !defined(JBI_SPAN_SCALAR)
#define JBI_SPAN_SCALAR
#endif

#include "soft/raster.h"

#include "core/compiler.h"
#include "soft/vspan.h"

#include <stddef.h>

typedef int64_t i64;

/* Values in FRAC fixed point (setup.c: the console's 12-bit gradients and
   half-unit starts are multiples of 2^(FRAC - 12), so stepping is exact). */
#define FRAC JBI_REC_FRAC

const signed char jbi_dither_matrix[4][4] = {
    {-4, 0, -3, 1},
    {2, -2, 3, -1},
    {-3, 1, -4, 0},
    {3, -1, 2, -2},
};

static inline int clamp255(int c)
{
    return c < 0 ? 0 : c > 255 ? 255 : c;
}

static inline int min31(int c)
{
    return c > 31 ? 31 : c;
}

#define blend jbi_blend

/* ------------------------------------------------------------------------ */
/* Texture access */

/* Row y of the 1x VRAM. */
#define VROW(vram, y) ((vram) + (size_t)(y) * JBI_VRAM_W)

/* Depth is 4, 8 or 15. u and v are taken modulo 256 before windowing. */
static JBI_ALWAYS_INLINE uint32_t
tex_fetch(const jbi_tex_source *t, const uint16_t *vram, uint32_t u, uint32_t v, const int depth)
{
    const uint16_t *row;

    u = ((u & 0xff) & t->and_x) | t->or_x;
    v = ((v & 0xff) & t->and_y) | t->or_y;
    row = VROW(vram, (t->tpy + (int)v) & (JBI_VRAM_H - 1));
    if (depth == 4) {
        uint32_t word = row[(t->tpx + (int)(u >> 2)) & (JBI_VRAM_W - 1)];
        uint32_t index = (word >> ((u & 3) << 2)) & 0xf;
        return t->clut != NULL ? t->clut[index]
                               : VROW(vram, t->clut_y)[(t->clut_x + (int)index) & (JBI_VRAM_W - 1)];
    }
    if (depth == 8) {
        uint32_t word = row[(t->tpx + (int)(u >> 1)) & (JBI_VRAM_W - 1)];
        uint32_t index = (word >> ((u & 1) << 3)) & 0xff;
        return t->clut != NULL ? t->clut[index]
                               : VROW(vram, t->clut_y)[(t->clut_x + (int)index) & (JBI_VRAM_W - 1)];
    }
    return row[(t->tpx + (int)u) & (JBI_VRAM_W - 1)];
}

/* ------------------------------------------------------------------------ */
/* Polygons */

/* A test hook (tests/raster_records_1x.c, which compiles this file again
   with it): every covered pixel of a triangle and the values it is drawn
   with. */
#ifndef JBI_RASTER_PIXEL
#define JBI_RASTER_PIXEL(x, y, r, g, b, u, v) ((void)0)
#endif

typedef struct {
    /* Attribute values at the span's first pixel, FRAC fixed point. */
    i64 r, g, b, u, v;
    /* Per-pixel steps. */
    i64 drdx, dgdx, dbdx, dudx, dvdx;
    int fr, fg, fb; /* flat colour */
    jbi_tex_source tex;
    int semi_mode;
    int check_mask;
    uint32_t set_mask;
    uint16_t *vram; /* the target's */
    /* Depth (raster.h, JBI_ZMARK): written at zrow[x] for x < zw. With a
       row, the span goes to the depth variant of its texture depth
       (span_z_*), which takes the mode bits from these at run time, so
       that the variants without depth have no trace of it. */
    uint32_t *zrow;
    int zw;
    uint32_t zval;
    int gouraud, raw, semi, dither;
} Span;

/*
 * One span of pixels [x0, x1) on row y. The constant arguments select the
 * variant; every call site passes literals, so each instantiation below is
 * a branch-free loop on them. This is the reference: where there are
 * vector rows (vspan.h), they give the same pixels, and this draws only the
 * triangles they cannot (draw_tri), with the mode bits taken at run time.
 */
static JBI_ALWAYS_INLINE void
span_impl(Span *s, int y, int x0, int x1, const int depth, const int gouraud,
          const int raw, const int semi, const int dither, const int z)
{
    uint16_t *vram = s->vram, *row = VROW(vram, y);
    const signed char *dm = jbi_dither_matrix[y & 3];
    i64 r = s->r, g = s->g, b = s->b, u = s->u, v = s->v;
    uint32_t *zrow = s->zrow;
    int x;

    for (x = x0; x < x1; ++x) {
        uint16_t *dst = &row[x];
        uint32_t out, stp = 0;
        int cr, cg, cb;

        JBI_RASTER_PIXEL(x, y, r, g, b, u, v);
        if (s->check_mask && (*dst & 0x8000))
            goto next;
        if (gouraud) {
            cr = (int)(r >> FRAC);
            cg = (int)(g >> FRAC);
            cb = (int)(b >> FRAC);
        } else {
            cr = s->fr;
            cg = s->fg;
            cb = s->fb;
        }
        if (depth) {
            uint32_t texel = tex_fetch(&s->tex, vram, (uint32_t)(u >> FRAC), (uint32_t)(v >> FRAC),
                                       depth);
            int tr, tg, tb;

            if (texel == 0)
                goto next;
            stp = texel & 0x8000;
            tr = (int)(texel & 31);
            tg = (int)((texel >> 5) & 31);
            tb = (int)((texel >> 10) & 31);
            if (raw) {
                cr = tr;
                cg = tg;
                cb = tb;
            } else if (dither) {
                int d = dm[x & 3];
                cr = clamp255(((tr * cr) >> 4) + d) >> 3;
                cg = clamp255(((tg * cg) >> 4) + d) >> 3;
                cb = clamp255(((tb * cb) >> 4) + d) >> 3;
            } else {
                cr = min31((tr * cr) >> 7);
                cg = min31((tg * cg) >> 7);
                cb = min31((tb * cb) >> 7);
            }
        } else if (dither) {
            int d = dm[x & 3];
            cr = clamp255(cr + d) >> 3;
            cg = clamp255(cg + d) >> 3;
            cb = clamp255(cb + d) >> 3;
        } else {
            cr >>= 3;
            cg >>= 3;
            cb >>= 3;
        }
        if (semi && (!depth || stp)) {
            out = blend(*dst, cr, cg, cb, s->semi_mode);
        } else {
            out = (uint32_t)cr | (uint32_t)cg << 5 | (uint32_t)cb << 10;
            if (z && x < s->zw)
                zrow[x] = s->zval;
        }
        *dst = (uint16_t)(out | stp | s->set_mask);
    next:
        if (gouraud) {
            r += s->drdx;
            g += s->dgdx;
            b += s->dbdx;
        }
        if (depth) {
            u += s->dudx;
            v += s->dvdx;
        }
    }
}

#define SPAN_Z(D)                                                             \
    static JBI_NOINLINE void span_z_##D(Span *s, int y, int x0, int x1)       \
    {                                                                         \
        span_impl(s, y, x0, x1, D, s->gouraud, s->raw, s->semi, s->dither,    \
                  s->zrow != NULL);                                           \
    }
SPAN_Z(0)
SPAN_Z(4)
SPAN_Z(8)
SPAN_Z(15)

#if !JBI_VSPANS
#define SPAN_FN(D, G, R, S, T)                                                \
    static void span_##D##_##G##R##S##T(Span *s, int y, int x0, int x1)       \
    {                                                                         \
        if (s->zrow != NULL) {                                                \
            span_z_##D(s, y, x0, x1);                                         \
            return;                                                           \
        }                                                                     \
        span_impl(s, y, x0, x1, D, G, R, S, T, 0);                            \
    }
#define SPAN_FNS_D(D)                                                         \
    SPAN_FN(D, 0, 0, 0, 0) SPAN_FN(D, 0, 0, 0, 1) SPAN_FN(D, 0, 0, 1, 0)       \
    SPAN_FN(D, 0, 0, 1, 1) SPAN_FN(D, 0, 1, 0, 0) SPAN_FN(D, 0, 1, 0, 1)       \
    SPAN_FN(D, 0, 1, 1, 0) SPAN_FN(D, 0, 1, 1, 1) SPAN_FN(D, 1, 0, 0, 0)       \
    SPAN_FN(D, 1, 0, 0, 1) SPAN_FN(D, 1, 0, 1, 0) SPAN_FN(D, 1, 0, 1, 1)       \
    SPAN_FN(D, 1, 1, 0, 0) SPAN_FN(D, 1, 1, 0, 1) SPAN_FN(D, 1, 1, 1, 0)       \
    SPAN_FN(D, 1, 1, 1, 1)
SPAN_FNS_D(0)
SPAN_FNS_D(4)
SPAN_FNS_D(8)
SPAN_FNS_D(15)
#endif

typedef void (*SpanFn)(Span *s, int y, int x0, int x1);

#if JBI_VSPANS
static SpanFn span_fn(int depth)
{
    return depth == 0 ? span_z_0 : depth == 4 ? span_z_4 : depth == 8 ? span_z_8 : span_z_15;
}
#endif

static inline int floor_div(int n, int d) /* d > 0 */
{
    int q = n / d;
    return (n % d != 0 && n < 0) ? q - 1 : q;
}

static inline int ceil_div(int n, int d) /* d > 0 */
{
    return -floor_div(-n, d);
}

/* First pixel column at or right of the edge a-b at row y (ay < by,
   ay <= y <= by). */
static inline int edge_x(int ax, int ay, int bx, int by, int y)
{
    int dy = by - ay;
    return ceil_div(ax * dy + (y - ay) * (bx - ax), dy);
}

/* A small bias for perspective values, so that values on an integer do
   not truncate below it: 2^-16. */
#define PBIAS ((i64)1 << (FRAC - 16))

/*
 * Pixels [xl, xr) of row y of a perspective-correct triangle: the exact
 * attributes every pp->span pixels from xl, and the affine span function
 * fn in between, stepping linearly to the next exact value (to the last
 * pixel's, for the last piece). The planes are stepped a span at a time
 * along the row, which gives what evaluating them there would, exactly
 * (persp.h). One copy for every variant (tri_rows passes fn).
 */
static JBI_NOINLINE void persp_span(Span *s, SpanFn fn, const jbi_persp *pp, int y,
                                    int xl, int xr)
{
    jbi_i128 row[JBI_PERSP_ATTRS + 1], pt[JBI_PERSP_ATTRS + 1], end[JBI_PERSP_ATTRS + 1];
    long long a[JBI_PERSP_ATTRS], b[JBI_PERSP_ATTRS];
    int x0, x1, e, k, n = pp->count, len = pp->span;

    jbi_persp_row(pp, y, row);
    jbi_persp_point(pp, row, xl, pt);
    jbi_persp_eval(pp, pt, FRAC, PBIAS, a);
    for (x0 = xl; x0 < xr; x0 = x1) {
        i64 step[JBI_PERSP_ATTRS] = {0};

        x1 = xr - x0 > len ? x0 + len : xr;
        e = x1 < xr ? x1 : xr - 1;
        if (e > x0) {
            if (x1 < xr) {
                jbi_persp_step(pp, pt);
                jbi_persp_eval(pp, pt, FRAC, PBIAS, b);
            } else {
                jbi_persp_point(pp, row, e, end);
                jbi_persp_eval(pp, end, FRAC, PBIAS, b);
            }
            for (k = 0; k < n; ++k)
                step[k] = jbi_tdiv_steps(b[k] - a[k], e - x0);
        }
        s->u = a[0];
        s->v = a[1];
        s->dudx = step[0];
        s->dvdx = step[1];
        if (n > 2) {
            s->r = a[2];
            s->g = a[3];
            s->b = a[4];
            s->drdx = step[2];
            s->dgdx = step[3];
            s->dbdx = step[4];
        }
        fn(s, y, x0, x1);
        if (x1 < xr)
            for (k = 0; k < n; ++k)
                a[k] = b[k];
    }
}

/* What a triangle's rows need besides its record. */
typedef struct {
    const jbi_tri_rec *r;
    int gouraud, textured, persp;
    jbi_persp pp;
    /* Depth: the plane (NULL for none), and for an interpolated one its
       record and planes (zinterp). */
    uint32_t *zplane;
    int zw, zinterp;
    jbi_depth_rec zr;
    jbi_persp zp;
#if JBI_VSPANS
    const jbi_vspan *vec; /* drawn with vector rows, or NULL */
#endif
} Tri;

/*
 * The rows of a triangle the worker owns, each drawn by span function fn.
 * Inlined once per variant (draw_tri), so fn is a direct call. The record's
 * bounds clip each row as the clip window does (setup.h).
 */
static JBI_ALWAYS_INLINE void
tri_rows(const Tri *t, Span *s, const jbi_rows *rows, SpanFn fn)
{
    const jbi_tri_rec *r = t->r;
    int y;

    for (y = r->d.y0; y <= r->d.y1; ++y) {
        int xl, xr;
        i64 dx, dy;

        if (!jbi_rows_owns(rows, y)) {
            y = jbi_rows_next(rows, y) - 1;
            continue;
        }
        xl = edge_x(r->tx, r->ty, r->bx, r->by, y);
        xr = y < r->my ? edge_x(r->tx, r->ty, r->mx, r->my, y)
                       : edge_x(r->mx, r->my, r->bx, r->by, y);
        if (r->cross < 0) {
            int tmp = xl;
            xl = xr;
            xr = tmp;
        }
        if (xl < r->d.x0)
            xl = r->d.x0;
        if (xr > r->d.x1 + 1)
            xr = r->d.x1 + 1;
        if (xl >= xr)
            continue;
        if (t->zplane != NULL)
            s->zrow = t->zplane + (size_t)y * (size_t)t->zw;
        if (t->persp) {
#if JBI_VSPANS
            if (t->vec != NULL)
                t->vec->persp(t->vec, &t->pp, y, xl, xr, s->zrow);
            else
#endif
                persp_span(s, fn, &t->pp, y, xl, xr);
            if (t->zinterp)
                JBI_ZROW_RESOLVE(&t->zr, &t->zp, s->zrow, t->zw, y, xl, xr);
            continue;
        }
        /* The row's start: the record's closed form at (xl, y). */
        dx = xl - r->ax;
        dy = y - r->ay;
#if JBI_VSPANS
        if (t->vec != NULL) {
            i64 a[5];
            int k;

            for (k = 0; k < 5; ++k) /* 0 where not interpolated */
                a[k] = r->start[k] + r->dx[k] * dx + r->dy[k] * dy;
            t->vec->affine(t->vec, y, xl, xr, a, s->zrow);
            if (t->zinterp)
                JBI_ZROW_RESOLVE(&t->zr, &t->zp, s->zrow, t->zw, y, xl, xr);
            continue;
        }
#endif
        if (t->gouraud) {
            s->r = r->start[0] + s->drdx * dx + r->dy[0] * dy;
            s->g = r->start[1] + s->dgdx * dx + r->dy[1] * dy;
            s->b = r->start[2] + s->dbdx * dx + r->dy[2] * dy;
        }
        if (t->textured) {
            s->u = r->start[3] + s->dudx * dx + r->dy[3] * dy;
            s->v = r->start[4] + s->dvdx * dx + r->dy[4] * dy;
        }
        fn(s, y, xl, xr);
        if (t->zinterp)
            JBI_ZROW_RESOLVE(&t->zr, &t->zp, s->zrow, t->zw, y, xl, xr);
    }
}

#if !JBI_VSPANS
/*
 * The variant for sel = depth index (0 untextured, 1 4-bit, 2 8-bit, 3
 * 15-bit) * 16 + (gouraud raw semi dither): a switch over tri_rows inlined
 * with each span function, rather than a table of function pointers (which
 * would be relocated data), and with the choice made once per triangle.
 */
#define TRI_CASES(I, D)                                                       \
    case I * 16 + 0: tri_rows(t, s, rows, span_##D##_0000); return;           \
    case I * 16 + 1: tri_rows(t, s, rows, span_##D##_0001); return;           \
    case I * 16 + 2: tri_rows(t, s, rows, span_##D##_0010); return;           \
    case I * 16 + 3: tri_rows(t, s, rows, span_##D##_0011); return;           \
    case I * 16 + 4: tri_rows(t, s, rows, span_##D##_0100); return;           \
    case I * 16 + 5: tri_rows(t, s, rows, span_##D##_0101); return;           \
    case I * 16 + 6: tri_rows(t, s, rows, span_##D##_0110); return;           \
    case I * 16 + 7: tri_rows(t, s, rows, span_##D##_0111); return;           \
    case I * 16 + 8: tri_rows(t, s, rows, span_##D##_1000); return;           \
    case I * 16 + 9: tri_rows(t, s, rows, span_##D##_1001); return;           \
    case I * 16 + 10: tri_rows(t, s, rows, span_##D##_1010); return;          \
    case I * 16 + 11: tri_rows(t, s, rows, span_##D##_1011); return;          \
    case I * 16 + 12: tri_rows(t, s, rows, span_##D##_1100); return;          \
    case I * 16 + 13: tri_rows(t, s, rows, span_##D##_1101); return;          \
    case I * 16 + 14: tri_rows(t, s, rows, span_##D##_1110); return;          \
    case I * 16 + 15: tri_rows(t, s, rows, span_##D##_1111); return;
static void tri_variant(int sel, const Tri *t, Span *s, const jbi_rows *rows)
{
    switch (sel) {
        TRI_CASES(0, 0)
        TRI_CASES(1, 4)
        TRI_CASES(2, 8)
        TRI_CASES(3, 15)
    default:
        return;
    }
}

/* The variant of a record: its depth and mode bits as tri_variant's sel. */
static int variant(const jbi_rec_draw *d)
{
    int depth_index = d->depth == 0 ? 0 : d->depth == 4 ? 1 : d->depth == 8 ? 2 : 3;

    return depth_index * 16 + ((d->mode & JBI_RM_GOURAUD) ? 8 : 0) +
           ((d->mode & JBI_RM_RAW) ? 4 : 0) + ((d->mode & JBI_RM_SEMI) ? 2 : 0) +
           ((d->mode & JBI_RM_DITHER) ? 1 : 0);
}
#endif

static void draw_tri(const jbi_tri_rec *r, const jbi_depth_rec *zr, const jbi_rows *rows,
                     const jbi_target *target)
{
    Tri t;
    Span s;
#if JBI_VSPANS
    jbi_vspan vec;
    int k;
#endif

    t.r = r;
    t.gouraud = (r->d.mode & JBI_RM_GOURAUD) != 0;
    t.textured = r->d.depth != 0;
    t.persp = (r->d.mode & JBI_RM_PERSP) != 0;
    if (t.persp)
        jbi_persp_planes(&t.pp, &r->persp);
    s.fr = r->d.r;
    s.fg = r->d.g;
    s.fb = r->d.b;
    s.drdx = r->dx[0];
    s.dgdx = r->dx[1];
    s.dbdx = r->dx[2];
    s.dudx = r->dx[3];
    s.dvdx = r->dx[4];
    s.r = s.g = s.b = s.u = s.v = 0;
    if (t.textured)
        s.tex = jbi_rec_tex(&r->d, target->palettes);
    s.semi_mode = r->d.semi_mode;
    s.check_mask = (r->d.mode & JBI_RM_CHECK_MASK) != 0;
    s.set_mask = (uint32_t)r->d.set_mask;
    s.vram = target->vram;
    s.gouraud = t.gouraud;
    s.raw = (r->d.mode & JBI_RM_RAW) != 0;
    s.semi = (r->d.mode & JBI_RM_SEMI) != 0;
    s.dither = (r->d.mode & JBI_RM_DITHER) != 0;
    s.zrow = NULL;
    s.zw = target->zw;
    s.zval = r->d.zbits;
    t.zplane = NULL;
    t.zw = target->zw;
    t.zinterp = 0;
    if (target->zplane != NULL &&
        ((r->d.mode & JBI_RM_ZCONST) || ((r->d.mode & JBI_RM_ZINTERP) && zr != NULL))) {
        t.zplane = target->zplane;
        if (r->d.mode & JBI_RM_ZINTERP) {
            t.zinterp = 1;
            t.zr = *zr;
            jbi_persp_planes(&t.zp, &t.zr.w);
            s.zval = JBI_ZMARK;
        }
    }
#if JBI_VSPANS
    t.vec = NULL;
    if ((!t.persp || jbi_vspan_persp_ok(&t.pp)) &&
        jbi_vspan_setup(&vec, &r->d, target->vram, 1, target->vram, target->palettes, NULL,
                        target->zw, s.zval)) {
        for (k = t.gouraud ? 0 : 3; k < (t.textured ? 5 : 3) && !t.persp; ++k)
            jbi_vspan_step(&vec, k, r->dx[k]);
        if (t.persp) {
            vec.persp = jbi_vspan_persp_select(&vec, &t.pp, &r->persp, 512);
            if (t.zinterp && jbi_vspan_share_depth(&vec, &t.zr, &r->persp))
                t.zinterp = 0;
        }
        t.vec = &vec;
    }
    tri_rows(&t, &s, rows, span_fn(r->d.depth));
#else
    tri_variant(variant(&r->d), &t, &s, rows);
#endif
}

/* ------------------------------------------------------------------------ */
/* Rectangles (TILE, SPRT): no shading, no dithering, texture coordinates
   step by one texel per pixel from the top-left corner. */

static void draw_rect(const jbi_rect_rec *rc, const jbi_rows *rows, const jbi_target *target)
{
    uint16_t *vram = target->vram;
    int x = rc->ox, y = rc->oy, u = rc->u, v = rc->v;
    int r = rc->d.r, g = rc->d.g, b = rc->d.b;
    int depth = rc->d.depth, textured = depth != 0;
    int raw = (rc->d.mode & JBI_RM_RAW) != 0;
    int semi = (rc->d.mode & JBI_RM_SEMI) != 0;
    int check_mask = (rc->d.mode & JBI_RM_CHECK_MASK) != 0;
    int x0 = rc->d.x0, y0 = rc->d.y0, x1 = rc->d.x1 + 1, y1 = rc->d.y1 + 1;
    int du = rc->du, dv = rc->dv;
    uint32_t flat = (uint32_t)(r >> 3) | (uint32_t)(g >> 3) << 5 | (uint32_t)(b >> 3) << 10;
    jbi_tex_source tex = jbi_rec_tex(&rc->d, target->palettes);
    int zx1 = target->zplane != NULL && (rc->d.mode & JBI_RM_ZCONST) ? target->zw : 0;
    int px, py;
#if JBI_VSPANS
    jbi_vspan vec;

    if (jbi_vspan_setup(&vec, &rc->d, vram, 1, vram, target->palettes, NULL, target->zw,
                        rc->d.zbits)) {
        uint16_t line[JBI_VRAM_W + 8];
        int line_ty = -1;

        for (py = jbi_rows_next(rows, y0); py < y1; py = jbi_rows_next(rows, py + 1))
            jbi_vspan_rect(&vec, rc, py, line, &line_ty,
                           zx1 > 0 ? target->zplane + (size_t)py * (size_t)target->zw : NULL);
        return;
    }
#endif
    for (py = y0; py < y1; ++py) {
        uint16_t *row;
        uint32_t *zrow = NULL;
        uint32_t tv;

        if (!jbi_rows_owns(rows, py)) {
            py = jbi_rows_next(rows, py) - 1;
            continue;
        }
        row = VROW(vram, py);
        if (zx1 > 0)
            zrow = target->zplane + (size_t)py * (size_t)target->zw;
        tv = (uint32_t)(v + (py - y) * dv);
        for (px = x0; px < x1; ++px) {
            uint16_t *dst = &row[px];
            uint32_t texel = 0, stp = 0, out;
            int cr, cg, cb;

            if (check_mask && (*dst & 0x8000))
                continue;
            if (textured) {
                uint32_t tu = (uint32_t)(u + (px - x) * du);
                texel = depth == 4   ? tex_fetch(&tex, vram, tu, tv, 4)
                        : depth == 8 ? tex_fetch(&tex, vram, tu, tv, 8)
                                     : tex_fetch(&tex, vram, tu, tv, 15);
                if (texel == 0)
                    continue;
                stp = texel & 0x8000;
                cr = (int)(texel & 31);
                cg = (int)((texel >> 5) & 31);
                cb = (int)((texel >> 10) & 31);
                if (!raw) {
                    cr = min31((cr * r) >> 7);
                    cg = min31((cg * g) >> 7);
                    cb = min31((cb * b) >> 7);
                }
            } else {
                cr = (int)(flat & 31);
                cg = (int)((flat >> 5) & 31);
                cb = (int)((flat >> 10) & 31);
            }
            if (semi && (!textured || stp)) {
                out = blend(*dst, cr, cg, cb, rc->d.semi_mode);
            } else {
                out = (uint32_t)cr | (uint32_t)cg << 5 | (uint32_t)cb << 10;
                if (zrow != NULL && px < zx1)
                    zrow[px] = rc->d.zbits;
            }
            *dst = (uint16_t)(out | stp | (uint32_t)rc->d.set_mask);
        }
    }
}

/* ------------------------------------------------------------------------ */
/*
 * Lines: both end points drawn, one pixel per step along the major axis
 * (x when |dx| > |dy|, else y). At step i of n the minor coordinate is the
 * start's plus i * d / n rounded to the nearest integer (d the minor
 * difference), computed exactly. At an exact half, a y coordinate (lines
 * along x) rounds to the larger row and an x coordinate (lines along y) to
 * the smaller column: ps1-tests' lines dump has 34 such pixels in lines
 * going right and down along x, which take the larger y, and 25 in lines
 * going down and right along y, which take the smaller x; its 16-segment
 * circle and the other lines have none. That the rule is the same for
 * lines going left or up (so a line draws the same pixels in either
 * direction) is an assumption (docs/conformance.md, "Assumptions beyond the
 * evidence").
 */

/* The minor offset at step i: round(num / n), n > 0, halves up (y) or
   down (x). */
static inline int line_minor(int num, int n, int half_up)
{
    return floor_div(2 * num + n - (half_up ? 0 : 1), 2 * n);
}

static void draw_line(const jbi_line_rec *ln, const jbi_depth_line *zl, const jbi_rows *rows,
                      const jbi_target *target)
{
    int zmode = target->zplane == NULL                              ? 0
                : ln->d.mode & JBI_RM_ZCONST                        ? JBI_RM_ZCONST
                : (ln->d.mode & JBI_RM_ZINTERP) && zl != NULL ? JBI_RM_ZINTERP
                                                              : 0;
    int dx = ln->dx, dy = ln->dy, steps = ln->steps, x_major = ln->x_major, sgn = ln->sgn;
    int semi = (ln->d.mode & JBI_RM_SEMI) != 0;
    int dither = (ln->d.mode & JBI_RM_DITHER) != 0;
    int check_mask = (ln->d.mode & JBI_RM_CHECK_MASK) != 0;
    i64 r = ln->c[0], g = ln->c[1], bl = ln->c[2];
    int i;

    for (i = 0; i <= steps; ++i, r += ln->cs[0], g += ln->cs[1], bl += ln->cs[2]) {
        int px, py;
        int cr = (int)(r >> FRAC), cg = (int)(g >> FRAC), cb = (int)(bl >> FRAC);
        uint16_t *dst;
        uint32_t out;

        if (x_major) {
            px = ln->ax + sgn * i;
            py = ln->ay + line_minor(i * dy, steps, 1);
        } else if (steps > 0) {
            py = ln->ay + sgn * i;
            px = ln->ax + line_minor(i * dx, steps, 0);
        } else {
            px = ln->ax;
            py = ln->ay;
        }
        if (px < ln->d.x0 || px > ln->d.x1 || py < ln->d.y0 || py > ln->d.y1)
            continue;
        if (!jbi_rows_owns(rows, py))
            continue;
        dst = &VROW(target->vram, py)[px];
        if (check_mask && (*dst & 0x8000))
            continue;
        if (dither) {
            int d = jbi_dither_matrix[py & 3][px & 3];
            cr = clamp255(cr + d);
            cg = clamp255(cg + d);
            cb = clamp255(cb + d);
        }
        cr >>= 3;
        cg >>= 3;
        cb >>= 3;
        if (semi) {
            out = blend(*dst, cr, cg, cb, ln->d.semi_mode);
        } else {
            out = (uint32_t)cr | (uint32_t)cg << 5 | (uint32_t)cb << 10;
            if (zmode != 0 && px < target->zw)
                target->zplane[(size_t)py * (size_t)target->zw + (size_t)px] =
                    zmode == JBI_RM_ZCONST
                        ? ln->d.zbits
                        : jbi_depth_bits((uint64_t)jbi_depth_line_at(zl, i), zl->frac);
        }
        *dst = (uint16_t)(out | (uint32_t)ln->d.set_mask);
    }
}

/* ------------------------------------------------------------------------ */
/* Fill (GP0(02h)): already aligned and wrapped by jbi_fill's rules. */

static void draw_fill(const jbi_fill_rec *f, const jbi_rows *rows, const jbi_target *target)
{
    uint16_t c = (uint16_t)f->color;
    /* The columns up to the right edge, and those wrapped to the left. */
    int end = f->x + f->w > JBI_VRAM_W ? JBI_VRAM_W : f->x + f->w, wrap = f->x + f->w - end;
    int zend = end < target->zw ? end : target->zw, zwrap = wrap < target->zw ? wrap : target->zw;
    int i, j;

    for (j = 0; j < f->h; ++j) {
        int yy = (f->y + j) & (JBI_VRAM_H - 1);
        uint16_t *row;

        if (!jbi_rows_owns(rows, yy))
            continue;
        row = VROW(target->vram, yy);
        for (i = f->x; i < end; ++i)
            row[i] = c;
        for (i = 0; i < wrap; ++i)
            row[i] = c;
        if (target->zplane != NULL) {
            uint32_t *zrow = target->zplane + (size_t)yy * (size_t)target->zw;

            for (i = f->x; i < zend; ++i)
                zrow[i] = JBI_DEPTH_FAR;
            for (i = 0; i < zwrap; ++i)
                zrow[i] = JBI_DEPTH_FAR;
        }
    }
}

void jbi_raster_prim(const jbi_prim *p, const jbi_rows *rows, const jbi_target *t)
{
    jbi_pass ps;

    ps.scale = 1;
    ps.dither = !t->dither_off;
    ps.persp = t->persp;
    ps.persp_span = t->persp_span;
    ps.palettes = t->palettes;
    switch (p->kind) {
    case JBI_PRIM_TRI: {
        jbi_tri_rec r;
        jbi_depth_rec z;
        if (jbi_rec_tri(&r, p, &ps))
            draw_tri(&r, t->zplane != NULL && jbi_rec_tri_z(&z, &r, p, &ps) ? &z : NULL, rows,
                     t);
        break;
    }
    case JBI_PRIM_RECT: {
        jbi_rect_rec r;
        if (jbi_rec_rect(&r, p, &ps))
            draw_rect(&r, rows, t);
        break;
    }
    case JBI_PRIM_LINE: {
        jbi_line_rec r;
        jbi_depth_line z;
        if (jbi_rec_line(&r, p, &ps))
            draw_line(&r, t->zplane != NULL && jbi_rec_line_z(&z, &r, p) ? &z : NULL, rows, t);
        break;
    }
    default: {
        jbi_fill_rec r;
        jbi_rec_fill(&r, p, &ps);
        draw_fill(&r, rows, t);
        break;
    }
    }
}
