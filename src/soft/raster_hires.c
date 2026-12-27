/*
 * The scaled pass: primitives rasterised into the scaled VRAM
 * (src/core/context.h) at N times the resolution, with the 1x pass's
 * conventions scaled up.
 *
 * - Scaled pixel (X, Y) is sampled at (X / N, Y / N) in 1x coordinates,
 *   just as 1x pixel (x, y) is sampled at (x, y). Triangle vertices are
 *   positioned in 1/256 pixels (the GTE's unrounded projection where the
 *   precise source had one, src/core/precise_source.h), so coverage
 *   follows the exact edges: left and top edges included, right and
 *   bottom excluded. A triangle
 *   with integer vertices covers N x N scaled pixels for every 1x pixel it
 *   covers.
 * - Colours and texture coordinates follow the 1x pass's rule (raster.c,
 *   gradient()): the gradients per 1x pixel have the console's 12
 *   fractional bits, truncated toward zero, and the values start half a
 *   unit above the first vertex's. They are evaluated at the centre of
 *   each scaled pixel relative to its 1x pixel: scaled pixel X takes its
 *   values at X / N + 1/(2N) - 1/2 in 1x coordinates, so the N samples of a
 *   1x pixel lie evenly around the point the 1x pass uses. (At the corner,
 *   X / N, the half unit would shift every texture by half a texel; at the
 *   centre a texture mapped one texel to a pixel gives each 1x pixel's
 *   block its 1x texel, its sub-texels in order, as before.) Values taken
 *   just outside a triangle's edge are held to the vertices' range (or a
 *   texel beside the texture, or a colour beyond 0..255, would show).
 *   15-bit texels come from the scaled VRAM at sub-texel precision, 4- and
 *   8-bit texels from the 1x VRAM, and their colours from the palette the
 *   CLUT cache fixed for the primitive, as at 1x (or with the cache off
 *   from the 1x VRAM).
 * - Rectangles stay on the 1x grid: each texel or pixel becomes an N x N
 *   block (15-bit texels again from the scaled VRAM).
 * - Lines are N scaled pixels thick, so they look as they do at 1x, and
 *   run between the scaled end points, the end pixels included. An exact
 *   half in the minor coordinate rounds as at 1x. Flat lines are dithered
 *   as Gouraud ones are.
 * - Dithering, if enabled, uses the 4x4 matrix over 1x pixels.
 * - Semi-transparency and the mask bit work per scaled pixel.
 * - With perspective-correct texturing, textured triangles whose vertices
 *   have depths (JBI_F_PERSP, src/core/prim.h) are drawn perspective-correct,
 *   at the same (precise) vertex positions: hpersp_span.
 *
 * Each primitive is set up as a record (src/raster/setup.c: the decisions,
 * edges, gradients, steps and ranges) and drawn from it. The per-row and
 * per-pixel arithmetic wider than 64 bits, and the wrapping and dividing in
 * 64 bits a GPU must reproduce, goes through src/raster/wide.h. As in
 * raster.c, vector rows (vspan.h) draw what they can, and give what the
 * loops here do.
 */

/* A test's hook on every pixel (JBI_HIRES_PIXEL, below) needs the scalar
   loops. */
#if defined(JBI_HIRES_PIXEL) && !defined(JBI_SPAN_SCALAR)
#define JBI_SPAN_SCALAR
#endif

#include "soft/raster.h"

#include "core/compiler.h"
#include "raster/edge.h"
#include "soft/vspan.h"

#include <stddef.h>

typedef int64_t i64;
typedef jbi_i128 i128;

/* Values in HF fixed point. The gradients' 12 fractional bits (GFRAC) are
   divided by the scale, so HF has many more; the steps per scaled pixel are
   rounded down, which loses under 2^-40 a pixel, so under 2^-26 over any
   distance in VRAM; HBIAS (2^-20) covers that and stays below the
   gradients' unit (2^-12), so a value the 1x pass takes exactly is taken
   the same here. */
#define HF JBI_REC_HF
#define HONE ((i64)1 << HF)
#define HHALF (HONE >> 1)
#define GFRAC JBI_REC_GFRAC
#define HBIAS ((i64)1 << 20)

/* Right shifts. C99 leaves the right shift of a negative value to the
   implementation, so a value that can be negative is divided instead
   (jbi_w_floordiv64, floor_div128, jbi_w_sar); every value shifted right in
   this file is non-negative: the values a span function steps through are
   in their ranges, 0..255 in HF (hclamp_span; jbi_persp_at clamps), and
   colours are 0..255 before >> 3. Conversions to a narrower signed type are
   of values that fit (said where it is not plain). */

static inline int clamp255(int c)
{
    return c < 0 ? 0 : c > 255 ? 255 : c;
}

static inline int min31(int c)
{
    return c > 31 ? 31 : c;
}

/* For the clamp runs (hrun_wide), which only the CPU runs. */
static inline i128 floor_div128(i128 n, i128 d) /* d > 0 */
{
    return jbi_w_floordiv(n, d);
}

static inline i128 ceil_div128(i128 n, i128 d) /* d > 0 */
{
    return jbi_w_ceildiv(n, d);
}

/* ------------------------------------------------------------------------ */
/* Texels */

/* Row y of the 1x VRAM. */
#define VROW(vram, y) ((vram) + (size_t)(y) * JBI_VRAM_W)

static JBI_ALWAYS_INLINE uint32_t
fetch_1x(const jbi_tex_source *t, const uint16_t *vram, uint32_t u, uint32_t v, const int depth)
{
    const uint16_t *row = VROW(vram, (t->tpy + (int)v) & (JBI_VRAM_H - 1));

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

/* A 15-bit texel's sub-texel (su, sv) in the scaled VRAM. u and v are
   already windowed. */
static inline uint32_t fetch_15_hires(const jbi_tex_source *t, const jbi_hires *h, uint32_t u,
                                      uint32_t v, int su, int sv)
{
    int n = h->scale;
    int col = ((t->tpx + (int)u) & (JBI_VRAM_W - 1)) * n + su;
    int row = ((t->tpy + (int)v) & (JBI_VRAM_H - 1)) * n + sv;

    return h->pix[(size_t)row * (size_t)h->width + (size_t)col];
}

/* u and v in HF fixed point; vram is h->vram. */
static JBI_ALWAYS_INLINE uint32_t
tex_fetch(const jbi_tex_source *t, const jbi_hires *h, const uint16_t *vram, i64 u, i64 v,
          const int depth)
{
    uint32_t ui = (uint32_t)(u >> HF), vi = (uint32_t)(v >> HF);

    ui = ((ui & 0xff) & t->and_x) | t->or_x;
    vi = ((vi & 0xff) & t->and_y) | t->or_y;
    if (depth != 15)
        return fetch_1x(t, vram, ui, vi, depth);
    return fetch_15_hires(t, h, ui, vi, (int)(((u & (HONE - 1)) * h->scale) >> HF),
                          (int)(((v & (HONE - 1)) * h->scale) >> HF));
}

/* ------------------------------------------------------------------------ */
/* Triangles */

/* A test hook (tests/raster_records_hi.c, which compiles this file again
   with it): every covered pixel of a triangle and the values, held to
   their ranges, it is drawn with. */
#ifndef JBI_HIRES_PIXEL
#define JBI_HIRES_PIXEL(x, y, r, g, b, u, v) ((void)0)
#endif

typedef struct {
    i64 r, g, b, u, v;
    i64 drdx, dgdx, dbdx, dudx, dvdx;
    int fr, fg, fb;
    jbi_tex_source tex;
    int semi_mode;
    int check_mask;
    uint32_t set_mask;
    /* The ranges values are held to (r, g, b, u, v). clamp: this span's
       values leave them somewhere and are held to them pixel by pixel
       (only for a narrow triangle, whose values a span steps through fit
       64 bits: hvalue64); otherwise every value the span steps through is
       inside them (hi_rows, hclamp_span). */
    int clamp;
    i64 lo[5], hi[5];
    /* Depth (raster.h, JBI_ZMARK): written at zrow[x] for x < zw, by the
       depth variants alone (hspan_z_*), as raster.c's Span. */
    uint32_t *zrow;
    int zw;
    uint32_t zval;
    int gouraud, raw, semi, dither;
#if JBI_VSPANS
    jbi_vspan *vec; /* drawn with vector rows (vspan.h), or NULL */
#endif
} HSpan;

static inline i64 clamp64(i64 a, i64 lo, i64 hi)
{
    return a < lo ? lo : a > hi ? hi : a;
}

/* One span, as raster.c's span_impl, and like it the reference for the
   vector rows (vspan.h). */
static JBI_ALWAYS_INLINE void
hspan_impl(HSpan *s, const jbi_hires *h, int y, int x0, int x1, const int depth,
           const int gouraud, const int raw, const int semi, const int dither, const int clamp,
           const int z)
{
    uint16_t *row = h->pix + (size_t)y * (size_t)h->width;
    const uint16_t *vram = h->vram;
    const signed char *dm = jbi_dither_matrix[(y / h->scale) & 3];
    i64 r = s->r, g = s->g, b = s->b, u = s->u, v = s->v;
    /* 4- and 8-bit texels: neighbouring scaled pixels mostly share one, so
       the last is kept, keyed by its unwindowed coordinates. */
    uint32_t last_key = ~0u, last_texel = 0;
    uint32_t *zrow = s->zrow;
    int x;

    for (x = x0; x < x1; ++x) {
        uint16_t *dst = &row[x];
        uint32_t out, stp = 0;
        int cr, cg, cb;
        i64 er = r, eg = g, eb = b, eu = u, ev = v; /* the values used */

        if (clamp) {
            er = clamp64(r, s->lo[0], s->hi[0]);
            eg = clamp64(g, s->lo[1], s->hi[1]);
            eb = clamp64(b, s->lo[2], s->hi[2]);
            eu = clamp64(u, s->lo[3], s->hi[3]);
            ev = clamp64(v, s->lo[4], s->hi[4]);
        }
        JBI_HIRES_PIXEL(x, y, er, eg, eb, eu, ev);
        if (s->check_mask && (*dst & 0x8000))
            goto next;
        if (gouraud) {
            cr = (int)(er >> HF);
            cg = (int)(eg >> HF);
            cb = (int)(eb >> HF);
        } else {
            cr = s->fr;
            cg = s->fg;
            cb = s->fb;
        }
        if (depth) {
            uint32_t texel;
            int tr, tg, tb;

            if (depth == 15) {
                texel = tex_fetch(&s->tex, h, vram, eu, ev, depth);
            } else {
                uint32_t key = ((uint32_t)(eu >> HF) & 0xff) | ((uint32_t)(ev >> HF) & 0xff) << 8;
                if (key != last_key) {
                    last_key = key;
                    last_texel = tex_fetch(&s->tex, h, vram, eu, ev, depth);
                }
                texel = last_texel;
            }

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
                int d = dm[h->dither_col[x]];
                cr = clamp255(((tr * cr) >> 4) + d) >> 3;
                cg = clamp255(((tg * cg) >> 4) + d) >> 3;
                cb = clamp255(((tb * cb) >> 4) + d) >> 3;
            } else {
                cr = min31((tr * cr) >> 7);
                cg = min31((tg * cg) >> 7);
                cb = min31((tb * cb) >> 7);
            }
        } else if (dither) {
            int d = dm[h->dither_col[x]];
            cr = clamp255(cr + d) >> 3;
            cg = clamp255(cg + d) >> 3;
            cb = clamp255(cb + d) >> 3;
        } else {
            cr >>= 3;
            cg >>= 3;
            cb >>= 3;
        }
        if (semi && (!depth || stp)) {
            out = jbi_blend(*dst, cr, cg, cb, s->semi_mode);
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

/* Each variant has a loop that holds values to their ranges and one that
   need not, chosen once a span (HSpan's clamp). */
#define HSPAN_Z(D)                                                                   \
    static JBI_NOINLINE void hspan_z_##D(HSpan *s, const jbi_hires *h, int y, int x0, \
                                         int x1)                                      \
    {                                                                                \
        hspan_impl(s, h, y, x0, x1, D, s->gouraud, s->raw, s->semi, s->dither, s->clamp, \
                   s->zrow != NULL);                                                 \
    }
HSPAN_Z(0)
HSPAN_Z(4)
HSPAN_Z(8)
HSPAN_Z(15)

#if !JBI_VSPANS
#define HSPAN_FN(D, G, R, S, T)                                                      \
    static void hspan_##D##_##G##R##S##T(HSpan *s, const jbi_hires *h, int y, int x0, \
                                         int x1)                                      \
    {                                                                                \
        if (s->zrow != NULL)                                                         \
            hspan_z_##D(s, h, y, x0, x1);                                            \
        else if (s->clamp)                                                           \
            hspan_impl(s, h, y, x0, x1, D, G, R, S, T, 1, 0);                         \
        else                                                                         \
            hspan_impl(s, h, y, x0, x1, D, G, R, S, T, 0, 0);                         \
    }
#define HSPAN_FNS_D(D)                                                        \
    HSPAN_FN(D, 0, 0, 0, 0) HSPAN_FN(D, 0, 0, 0, 1) HSPAN_FN(D, 0, 0, 1, 0)    \
    HSPAN_FN(D, 0, 0, 1, 1) HSPAN_FN(D, 0, 1, 0, 0) HSPAN_FN(D, 0, 1, 0, 1)    \
    HSPAN_FN(D, 0, 1, 1, 0) HSPAN_FN(D, 0, 1, 1, 1) HSPAN_FN(D, 1, 0, 0, 0)    \
    HSPAN_FN(D, 1, 0, 0, 1) HSPAN_FN(D, 1, 0, 1, 0) HSPAN_FN(D, 1, 0, 1, 1)    \
    HSPAN_FN(D, 1, 1, 0, 0) HSPAN_FN(D, 1, 1, 0, 1) HSPAN_FN(D, 1, 1, 1, 0)    \
    HSPAN_FN(D, 1, 1, 1, 1)
HSPAN_FNS_D(0)
HSPAN_FNS_D(4)
HSPAN_FNS_D(8)
HSPAN_FNS_D(15)
#endif

typedef void (*HSpanFn)(HSpan *s, const jbi_hires *h, int y, int x0, int x1);

#if JBI_VSPANS
static HSpanFn hspan_fn(int depth)
{
    return depth == 0 ? hspan_z_0 : depth == 4 ? hspan_z_4 : depth == 8 ? hspan_z_8 : hspan_z_15;
}

/* A span of a triangle drawn with vector rows whose steps are the span's
   own (hwide_row): an HSpanFn. */
static void hspan_vec(HSpan *s, const jbi_hires *h, int y, int x0, int x1)
{
    const i64 a[5] = {s->r, s->g, s->b, s->u, s->v};

    (void)h;
    jbi_vspan_step(s->vec, 0, s->drdx);
    jbi_vspan_step(s->vec, 1, s->dgdx);
    jbi_vspan_step(s->vec, 2, s->dbdx);
    jbi_vspan_step(s->vec, 3, s->dudx);
    jbi_vspan_step(s->vec, 4, s->dvdx);
    s->vec->affine(s->vec, y, x0, x1, a, s->zrow);
}
#endif

/* A small bias for perspective values, so that values on an integer do
   not truncate below it: 2^-16. */
#define HPBIAS ((i64)1 << (HF - 16))

/*
 * Scaled pixels [xl, xr) of row y of a perspective-correct triangle: the
 * exact attributes every pp->span pixels from xl, and the affine span
 * function fn in between, stepping linearly to the next exact value (to the
 * last pixel's, for the last piece). The planes step a span at a time along
 * the row, exactly as evaluating them there (persp.h). One copy for every
 * variant (hi_rows passes fn).
 */
static JBI_NOINLINE void hpersp_span(HSpan *s, HSpanFn fn, const jbi_hires *h,
                                                  const jbi_persp *pp, int y, int xl, int xr)
{
    jbi_i128 row[JBI_PERSP_ATTRS + 1], pt[JBI_PERSP_ATTRS + 1], end[JBI_PERSP_ATTRS + 1];
    long long a[JBI_PERSP_ATTRS], b[JBI_PERSP_ATTRS];
    int x0, x1, e, k, n = pp->count, len = pp->span;

    s->clamp = 0; /* jbi_persp_eval clamps */
    jbi_persp_row(pp, y, row);
    jbi_persp_point(pp, row, xl, pt);
    jbi_persp_eval(pp, pt, HF, HPBIAS, a);
    for (x0 = xl; x0 < xr; x0 = x1) {
        i64 step[JBI_PERSP_ATTRS] = {0};

        x1 = xr - x0 > len ? x0 + len : xr;
        e = x1 < xr ? x1 : xr - 1;
        if (e > x0) {
            if (x1 < xr) {
                jbi_persp_step(pp, pt);
                jbi_persp_eval(pp, pt, HF, HPBIAS, b);
            } else {
                jbi_persp_point(pp, row, e, end);
                jbi_persp_eval(pp, end, HF, HPBIAS, b);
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
        fn(s, h, y, x0, x1);
        if (x1 < xr)
            for (k = 0; k < n; ++k)
                a[k] = b[k];
    }
}

/*
 * Two ways to draw a triangle's rows, which give the same values wherever
 * both apply (tests/hires_wide.c compares them pixel by pixel).
 *
 * The narrow one, in 64 bits, for a triangle whose record is not
 * JBI_RM_WIDE (setup.c: every gradient under 2^18 a 1x pixel), which is
 * every integer-vertex triangle the GPU draws and every precise one but
 * slivers. The wide one, in 128 bits, for the rest (hwide_row).
 */

/* Test hooks (tests/hires_wide.c, which compiles this file again with
   them): the route each triangle takes, and every triangle drawn wide. */
#ifndef JBI_HIRES_ROUTED
#define JBI_HIRES_ROUTED(wide) ((void)0)
#endif
#ifndef JBI_HIRES_FORCE_WIDE
#define JBI_HIRES_FORCE_WIDE 0
#endif

/* The attribute at offset (dxq, dyq) from vertex 0, in 1/256 scaled
   pixels: a0 + 1/2 plus the steps per scaled pixel (the record's sx, sy)
   times the offset, rounded down, plus HBIAS. The steps are rounded down
   from the gradients, by under 2^-40 a scaled pixel, so over any offset in
   VRAM the value is at most 2^-26 low, which HBIAS covers. |dxq|, |dyq| <
   2^23 (a span starts inside the drawing area, xl * 256 < 2^21; vertex 0
   is at most 8 * (2^19 + 288) < 2^22 + 2^12 from the origin; the centre
   offset is under 2^10), so int32, |d| < 2 * 2^74 * 2^23 = 2^98 and the
   value is under 2^91: 128 bits again. The floor is an arithmetic shift
   (jbi_w_sar). */
static inline i128 hvalue(int a0, i128 sx, i128 sy, i64 dxq, i64 dyq)
{
    i128 d = jbi_w_add(jbi_w_mul32(sx, (int32_t)dxq), jbi_w_mul32(sy, (int32_t)dyq));

    return jbi_w_add(jbi_w_sar(d, 8), jbi_w_from64(((i64)a0 << HF) + HHALF + HBIAS));
}

/*
 * hvalue for a narrow triangle, in 64 bits, exactly: the steps split as
 * s = 256 sh + sl (0 <= sl < 256, the split draw_htri makes), so
 *   floor(d / 256) = (shx dxq + shy dyq) + floor((slx dxq + sly dyq) / 256).
 * The second term is under 2 * 2^8 * 2^23 = 2^32. The first may pass
 * through products of 2^72 (|sh| < 2^50, |dxq| < 2^23) on its way, so it
 * is summed modulo 2^64 (jbi_w_mulw64, jbi_w_addw64), and that is its value
 * because the value itself fits: every span hi_rows sets up starts and
 * ends at a pixel (xl, y), (xr - 1, y) inside the triangle (on or right of
 * its left edge, left of its right edge, on or below its top and above its
 * bottom), and its values are taken at that pixel's centre relative to its
 * 1x pixel, under half a 1x pixel from it on either axis. Inside the
 * triangle, the plane through the vertices' values is within their range
 * (0..255); the gradients used are truncated from the plane's by under
 * 2^-12 a 1x pixel, over at most 1026 1x pixels across and 514 down from
 * vertex 0 (under 1 in all); and the half pixel to the centre adds under
 * (|gx| + |gy|) / 2 < 2^18. So the value is within 2^18 + 2 of 0..255,
 * under 2^59 in HF, and the first term (the value less a0, the halves and
 * the second term) under 2^60. The value at the span's end, the start plus
 * sx (len - 1), is under 2^59 the same way, so that product fits too.
 * Elsewhere (a corner of the triangle's bounds, draw_htri) this is the
 * value modulo 2^64.
 */
static inline i64 hvalue64(int a0, i64 shx, i64 slx, i64 shy, i64 sly, i64 dxq, i64 dyq)
{
    i64 hi = jbi_w_addw64(jbi_w_mulw64(shx, dxq), jbi_w_mulw64(shy, dyq));

    return jbi_w_addw64(hi, ((i64)a0 << HF) + HHALF + HBIAS +
                                jbi_w_floordiv64(slx * dxq + sly * dyq, 256));
}

/* What a triangle's rows need besides its record (draw_htri). */
typedef struct {
    const jbi_htri_rec *r;
    int persp, n;
    int first, count; /* the attributes interpolated: r, g, b, u, v */
    int wide;         /* drawn in 128 bits */
    /* Narrow: the steps per scaled pixel sx64 and their splits (hvalue64),
       and for vector rows the steps along y and the values at (x0, y0).
       Wide: sx, sy. */
    i64 sx64[5], shx[5], slx[5], shy[5], sly[5];
    i64 sy64[5], at0[5];
    i128 sx[5], sy[5];
    i64 step[5]; /* sx held to the range, for spans in range */
    jbi_persp pp;
    /* Depth, as raster.c's Tri. */
    uint32_t *zplane;
    int zw;
    const jbi_depth_rec *zr;
    jbi_persp zp;
#if JBI_VSPANS
    jbi_vdepth vz;
#endif
} HTri;

/*
 * Where attribute k of a wide triangle's span of len pixels, starting at
 * value a and stepping by st (128 bits), is inside its range [lo, hi]:
 * pixels [in0, in1] (in0 within [0, len], in1 within [-1, len - 1]; past
 * the span it makes no difference), with the value base at in0 and st as
 * the step there (0 if in1 is in0, so it fits: |st| <= hi - lo where two
 * pixels are in range); outside them it is `before` on the left and
 * `after` on the right. The range is at least a unit wide, so past the
 * interval a value is below it on one side and above it on the other.
 */
typedef struct {
    int in0, in1;
    i64 before, after, base, st;
} HRun;

static void hrun_wide(HRun *r, i64 lo, i64 hi, int len, i128 a, i128 st)
{
    i128 lo128 = jbi_w_from64(lo), hi128 = jbi_w_from64(hi), e0, e1;

    if (jbi_w_pos(st)) {
        e0 = ceil_div128(jbi_w_sub(lo128, a), st);
        e1 = floor_div128(jbi_w_sub(hi128, a), st);
        r->before = lo;
        r->after = hi;
    } else if (jbi_w_neg(st)) {
        i128 nst = jbi_w_minus(st);

        e0 = ceil_div128(jbi_w_sub(a, hi128), nst);
        e1 = floor_div128(jbi_w_sub(a, lo128), nst);
        r->before = hi;
        r->after = lo;
    } else {
        e0 = jbi_w_from64(jbi_w_ge(a, lo128) && jbi_w_le(a, hi128) ? 0 : len);
        e1 = jbi_w_from64(len - 1);
        r->before = r->after = jbi_w_lt(a, lo128) ? lo : hi;
    }
    r->in0 = (int)jbi_w_clamp64(e0, 0, len);
    r->in1 = (int)jbi_w_clamp64(e1, -1, len - 1);
    r->base = r->in0 <= r->in1 ? jbi_w_to64(jbi_w_add(a, jbi_w_mul32(st, r->in0))) : 0;
    r->st = r->in1 > r->in0 ? jbi_w_to64(st) : 0;
}

/*
 * Pixels [xl, xl + len) of row y, attributes `first` to first + count - 1
 * as their runs say: each value held to its range, exactly as if every
 * pixel's a + i * st were clamped, but with no value outside the range
 * ever stepped through. The span is cut at every run's ends and each piece
 * drawn by fn with in-range starts and steps.
 */
static void hclamp_span(HSpan *s, HSpanFn fn, const jbi_hires *h, int y, int xl, int len,
                        int first, int count, const HRun *run)
{
    i64 *val[5] = {&s->r, &s->g, &s->b, &s->u, &s->v};
    i64 *step[5] = {&s->drdx, &s->dgdx, &s->dbdx, &s->dudx, &s->dvdx};
    int cut[12], ncut = 0, k, c, i, j;

    s->clamp = 0;
    cut[ncut++] = 0;
    cut[ncut++] = len;
    for (k = first; k < first + count; ++k) {
        cut[ncut++] = run[k].in0;
        cut[ncut++] = run[k].in1 + 1;
    }
    for (i = 1; i < ncut; ++i) /* sort; at most 12 */
        for (j = i; j > 0 && cut[j - 1] > cut[j]; --j) {
            c = cut[j];
            cut[j] = cut[j - 1];
            cut[j - 1] = c;
        }
    for (i = 0; i + 1 < ncut; ++i) {
        int p = cut[i], q = cut[i + 1];

        if (p >= q)
            continue;
        for (k = first; k < first + count; ++k) {
            const HRun *r = &run[k];

            if (q - 1 < r->in0) {
                *val[k] = r->before;
                *step[k] = 0;
            } else if (p > r->in1) {
                *val[k] = r->after;
                *step[k] = 0;
            } else {
                /* [p, q) inside [in0, in1] (the cuts): in-range values */
                *val[k] = r->base + r->st * (p - r->in0);
                *step[k] = q - p > 1 ? r->st : 0;
            }
        }
        fn(s, h, y, xl + p, xl + q);
    }
}

/* Scaled pixels [xl, xr) of row y of a wide triangle, the values taken at
   (dxq, dyq) from vertex 0 (hi_rows). */
static JBI_NOINLINE void hwide_row(const HTri *t, HSpan *s, HSpanFn fn,
                                                const jbi_hires *h, int y, int xl, int xr,
                                                i64 dxq, i64 dyq)
{
    i128 a[5];
    HRun run[5];
    int k, clamp = 0;

    for (k = 0; k < 5; ++k)
        a[k] = jbi_w_from64(0);
    for (k = t->first; k < t->first + t->count; ++k) {
        i128 e, lo = jbi_w_from64(s->lo[k]), hi = jbi_w_from64(s->hi[k]);

        a[k] = hvalue(t->r->a0[k], t->sx[k], t->sy[k], dxq, dyq);
        e = jbi_w_add(a[k], jbi_w_mul32(t->sx[k], xr - xl - 1));
        clamp |= jbi_w_lt(a[k], lo) || jbi_w_lt(hi, a[k]) || jbi_w_lt(e, lo) || jbi_w_lt(hi, e);
    }
    if (clamp) {
        for (k = t->first; k < t->first + t->count; ++k)
            hrun_wide(&run[k], s->lo[k], s->hi[k], xr - xl, a[k], t->sx[k]);
        hclamp_span(s, fn, h, y, xl, xr - xl, t->first, t->count, run);
        return;
    }
    /* In range at both ends, so at every pixel: 64 bits hold them. */
    s->clamp = 0;
    s->r = jbi_w_to64(a[0]);
    s->g = jbi_w_to64(a[1]);
    s->b = jbi_w_to64(a[2]);
    s->u = jbi_w_to64(a[3]);
    s->v = jbi_w_to64(a[4]);
    s->drdx = t->step[0];
    s->dgdx = t->step[1];
    s->dbdx = t->step[2];
    s->dudx = t->step[3];
    s->dvdx = t->step[4];
    fn(s, h, y, xl, xr);
}

/* Attribute k of a narrow triangle at (dxq, dyq) from vertex 0, and
   whether it or its value `last` pixels on is out of range (clamp). */
static JBI_ALWAYS_INLINE i64 hnarrow(const HTri *t, const HSpan *s, int k,
                                                         i64 dxq, i64 dyq, int last, int *clamp)
{
    i64 a = hvalue64(t->r->a0[k], t->shx[k], t->slx[k], t->shy[k], t->sly[k], dxq, dyq);
    i64 e = a + t->sx64[k] * last;

    *clamp |= a < s->lo[k] || a > s->hi[k] || e < s->lo[k] || e > s->hi[k];
    return a;
}

/*
 * The scaled rows of a triangle the worker owns, each drawn by span
 * function fn. Inlined once per variant (draw_htri), so fn is a direct
 * call.
 */
static JBI_ALWAYS_INLINE void
hi_rows(const HTri *t, HSpan *s, const jbi_rows *rows, const jbi_hires *h, HSpanFn fn)
{
    const jbi_htri_rec *r = t->r;
    jbi_hedges edges = jbi_htri_edges(r);
    int y;

    for (y = r->d.y0; y <= r->d.y1; ++y) {
        i64 yq = (i64)y * 256, dxq, dyq;
        int xl, xr, clamp;

        if (!jbi_rows_owns(rows, y)) {
            y = jbi_rows_next(rows, y) - 1;
            continue;
        }
        jbi_htri_span(r, &edges, yq, &xl, &xr);
        if (xl >= xr)
            continue;
        if (t->zplane != NULL)
            s->zrow = t->zplane + (size_t)y * (size_t)t->zw;
        if (t->persp) {
#if JBI_VSPANS
            if (s->vec != NULL)
                s->vec->persp(s->vec, &t->pp, y, xl, xr, s->zrow);
            else
#endif
                hpersp_span(s, fn, h, &t->pp, y, xl, xr);
            if (t->zr)
                JBI_ZROW_RESOLVE(t, s->zrow, t->zw, y, xl, xr);
            continue;
        }
        /* The values at the centre of scaled pixel (xl, y) relative to its
           1x pixel (the file's top): (xl, y) + 1/2 - N/2 scaled pixels. */
        dxq = (i64)xl * 256 + 128 - 128 * (i64)t->n - r->ax;
        dyq = yq + 128 - 128 * (i64)t->n - r->ay;
        if (t->wide) {
            hwide_row(t, s, fn, h, y, xl, xr, dxq, dyq);
            if (t->zr)
                JBI_ZROW_RESOLVE(t, s->zrow, t->zw, y, xl, xr);
            continue;
        }
#if JBI_VSPANS
        if (s->vec != NULL) { /* the values held to their ranges there */
            i64 a[5] = {0, 0, 0, 0, 0};
            int k;

            /* hvalue64 there, from its value at (x0, y0) modulo 2^64: a
               pixel along either axis is 256 in dxq or dyq, a whole step. */
            for (k = t->first; k < t->first + t->count; ++k) {
                i64 along = jbi_w_addw64(jbi_w_mulw64(t->sx64[k], xl - r->d.x0),
                                         jbi_w_mulw64(t->sy64[k], y - r->d.y0));

                a[k] = jbi_w_addw64(t->at0[k], along);
            }
            s->vec->affine(s->vec, y, xl, xr, a, s->zrow);
            if (t->zr)
                JBI_ZROW_RESOLVE(t, s->zrow, t->zw, y, xl, xr);
            continue;
        }
#endif
        /* Out of range somewhere: held to it pixel by pixel, which gives
           what hclamp_span would (the values and the one step past the
           span's end, under 2^60 + 2^57, fit). Else in range at every
           pixel. Attributes not interpolated are not used. */
        clamp = 0;
        if (t->first == 0) {
            s->r = hnarrow(t, s, 0, dxq, dyq, xr - xl - 1, &clamp);
            s->g = hnarrow(t, s, 1, dxq, dyq, xr - xl - 1, &clamp);
            s->b = hnarrow(t, s, 2, dxq, dyq, xr - xl - 1, &clamp);
        }
        if (t->first + t->count == 5) {
            s->u = hnarrow(t, s, 3, dxq, dyq, xr - xl - 1, &clamp);
            s->v = hnarrow(t, s, 4, dxq, dyq, xr - xl - 1, &clamp);
        }
        s->clamp = clamp;
        if (t->first == 0) {
            s->drdx = clamp ? t->sx64[0] : t->step[0];
            s->dgdx = clamp ? t->sx64[1] : t->step[1];
            s->dbdx = clamp ? t->sx64[2] : t->step[2];
        }
        if (t->first + t->count == 5) {
            s->dudx = clamp ? t->sx64[3] : t->step[3];
            s->dvdx = clamp ? t->sx64[4] : t->step[4];
        }
        fn(s, h, y, xl, xr);
        if (t->zr)
            JBI_ZROW_RESOLVE(t, s->zrow, t->zw, y, xl, xr);
    }
}

#if !JBI_VSPANS
/* The variant for sel, as tri_variant in raster.c: a switch over hi_rows
   inlined with each span function, rather than a table of function
   pointers (which would be relocated data). */
#define HTRI_CASES(I, D)                                                      \
    case I * 16 + 0: hi_rows(t, s, rows, h, hspan_##D##_0000); return;        \
    case I * 16 + 1: hi_rows(t, s, rows, h, hspan_##D##_0001); return;        \
    case I * 16 + 2: hi_rows(t, s, rows, h, hspan_##D##_0010); return;        \
    case I * 16 + 3: hi_rows(t, s, rows, h, hspan_##D##_0011); return;        \
    case I * 16 + 4: hi_rows(t, s, rows, h, hspan_##D##_0100); return;        \
    case I * 16 + 5: hi_rows(t, s, rows, h, hspan_##D##_0101); return;        \
    case I * 16 + 6: hi_rows(t, s, rows, h, hspan_##D##_0110); return;        \
    case I * 16 + 7: hi_rows(t, s, rows, h, hspan_##D##_0111); return;        \
    case I * 16 + 8: hi_rows(t, s, rows, h, hspan_##D##_1000); return;        \
    case I * 16 + 9: hi_rows(t, s, rows, h, hspan_##D##_1001); return;        \
    case I * 16 + 10: hi_rows(t, s, rows, h, hspan_##D##_1010); return;       \
    case I * 16 + 11: hi_rows(t, s, rows, h, hspan_##D##_1011); return;       \
    case I * 16 + 12: hi_rows(t, s, rows, h, hspan_##D##_1100); return;       \
    case I * 16 + 13: hi_rows(t, s, rows, h, hspan_##D##_1101); return;       \
    case I * 16 + 14: hi_rows(t, s, rows, h, hspan_##D##_1110); return;       \
    case I * 16 + 15: hi_rows(t, s, rows, h, hspan_##D##_1111); return;
static void hi_variant(int sel, const HTri *t, HSpan *s, const jbi_rows *rows,
                       const jbi_hires *h)
{
    switch (sel) {
        HTRI_CASES(0, 0)
        HTRI_CASES(1, 4)
        HTRI_CASES(2, 8)
        HTRI_CASES(3, 15)
    default:
        return;
    }
}
#endif

#if JBI_VSPANS
/* The whole triangle colour loop marks the samples it wrote. Resolve
   them together afterwards so the colour ramps can stay in registers
   across rows. Use the same clipped endpoints, even when the depth
   window ends in the middle of a span. */
static void resolve_htri(HTri *t, const jbi_rows *rows)
{
    const jbi_htri_rec *r = t->r;
    jbi_hedges edges = jbi_htri_edges(r);

    jbi_depth_plane(&t->zp, t->zr);
    jbi_vspan_zprepare(&t->vz, t->zr, &t->zp);
    for (int y = r->d.y0; y <= r->d.y1; ++y) {
        int xl, xr;

        if (!jbi_rows_owns(rows, y)) {
            y = jbi_rows_next(rows, y) - 1;
            continue;
        }
        jbi_htri_span(r, &edges, (i64)y * 256, &xl, &xr);
        if (xl < xr)
            JBI_ZROW_RESOLVE(t, t->zplane + (size_t)y * (size_t)t->zw, t->zw, y, xl, xr);
    }
}
#endif

static void draw_htri(const jbi_htri_rec *r, const jbi_depth_rec *zr, const jbi_rows *rows,
                      const jbi_hires *h)
{
    int mode = r->d.mode, textured = r->d.depth != 0, gouraud = (mode & JBI_RM_GOURAUD) != 0;
    int i;
#if JBI_VSPANS
    jbi_vspan vec;
#else
    int depth_index, sel;
#endif
    HTri t;
    HSpan s;

    t.r = r;
    t.n = r->n;
    t.persp = (mode & JBI_RM_PERSP) != 0;
    t.first = gouraud ? 0 : 3;
    t.count = (gouraud ? 3 : 0) + (textured ? 2 : 0);
    t.wide = (mode & JBI_RM_WIDE) != 0;
    JBI_HIRES_ROUTED(t.wide);
    if (JBI_HIRES_FORCE_WIDE)
        t.wide = 1;
    s.zrow = NULL;
    s.zw = h->zw;
    s.zval = r->d.zbits;
    t.zplane = NULL;
    t.zw = h->zw;
    t.zr = NULL;
    if (h->zplane != NULL && ((mode & JBI_RM_ZCONST) || ((mode & JBI_RM_ZINTERP) && zr != NULL))) {
        t.zplane = h->zplane;
        if (mode & JBI_RM_ZINTERP) {
            t.zr = zr;
            s.zval = JBI_ZMARK;
        }
    }

#if JBI_VSPANS
    s.vec = NULL;
    if ((!t.persp || jbi_vspan_persp_ok(r->persp.span)) &&
        jbi_vspan_setup(&vec, &r->d, h->pix, h->scale, h->vram, h->palettes, h->dither_col, h->zw,
                        s.zval)) {
        vec.replicated = h->replicated;
        if (!t.persp && !t.wide && (mode & JBI_RM_Q16) &&
            jbi_vspan_triangle(&vec, NULL, r, rows, t.zplane)) {
            if (t.zr)
                resolve_htri(&t, rows);
            return;
        }
        if (t.persp) {
            vec.persp = jbi_vspan_persp_select(&vec, &t.pp, &r->persp, 512);
            if (t.zr && jbi_vspan_share_depth(&vec, t.zr, &r->persp))
                t.zr = NULL;
            if (jbi_vspan_persp_triangle(&vec, &t.pp, NULL, r, rows, t.zplane))
                return;
        }
        s.vec = &vec;
    }
    /* The vector rows use only the ranges, steps and values at the
       bounds. Wide affine rows still pass through hwide_row, which
       uses the scalar spans' clipped steps. */
    if (s.vec && !t.persp) {
        for (i = t.first; i < t.first + t.count; ++i) {
            jbi_vspan_range(&vec, i, (int)(r->lo[i] >> HF), (int)(r->hi[i] >> HF));
            if (!t.wide) {
                i64 sx = jbi_w_to64(jbi_w_value(r->sx[i]));
                i64 sy = jbi_w_to64(jbi_w_value(r->sy[i]));
                i64 shx = jbi_w_floordiv64(sx, 256), shy = jbi_w_floordiv64(sy, 256);

                jbi_vspan_step(&vec, i, sx);
                t.sx64[i] = sx;
                t.sy64[i] = sy;
                t.at0[i] = hvalue64(r->a0[i], shx, sx - 256 * shx, shy, sy - 256 * shy,
                                    (i64)r->d.x0 * 256 + 128 - 128 * (i64)t.n - r->ax,
                                    (i64)r->d.y0 * 256 + 128 - 128 * (i64)t.n - r->ay);
            }
        }
    }
    if (!s.vec || (!t.persp && t.wide))
#endif
    {
        s.fr = r->d.r;
        s.fg = r->d.g;
        s.fb = r->d.b;
        s.drdx = s.dgdx = s.dbdx = s.dudx = s.dvdx = 0;
        s.r = s.g = s.b = s.u = s.v = 0;
        s.clamp = 0;
        if (textured)
            s.tex = jbi_rec_tex(&r->d, h->palettes);
        s.semi_mode = r->d.semi_mode;
        s.check_mask = (mode & JBI_RM_CHECK_MASK) != 0;
        s.set_mask = (uint32_t)r->d.set_mask;
        s.gouraud = gouraud;
        s.raw = (mode & JBI_RM_RAW) != 0;
        s.semi = (mode & JBI_RM_SEMI) != 0;
        s.dither = (mode & JBI_RM_DITHER) != 0;
        if (t.persp) {
            jbi_persp_planes(&t.pp, &r->persp);
        } else {
            for (i = 0; i < 5; ++i) {
                i64 most = r->hi[i] - r->lo[i];

                s.lo[i] = r->lo[i];
                s.hi[i] = r->hi[i];
                if (i < t.first || i >= t.first + t.count) {
                    t.step[i] = 0; /* the rest is not read */
                } else if (t.wide) {
                    t.sx[i] = jbi_w_value(r->sx[i]);
                    t.sy[i] = jbi_w_value(r->sy[i]);
                    /* The steps of a span whose values stay in range (hwide_row):
                       there |sx| <= hi - lo, unless the span is one pixel and never
                       steps. */
                    t.step[i] = jbi_w_clamp64(t.sx[i], -most, most);
                } else {
                    /* Narrow, so the steps fit 64 bits: |g| < 2^30, g 2^28 < 2^58. */
                    i64 sy = jbi_w_to64(jbi_w_value(r->sy[i]));

                    t.sx64[i] = jbi_w_to64(jbi_w_value(r->sx[i]));
                    /* the splits hvalue64 takes: s = 256 sh + sl, 0 <= sl < 256 */
                    t.shx[i] = jbi_w_floordiv64(t.sx64[i], 256);
                    t.slx[i] = t.sx64[i] - 256 * t.shx[i];
                    t.shy[i] = jbi_w_floordiv64(sy, 256);
                    t.sly[i] = sy - 256 * t.shy[i];
                    /* as for a wide triangle */
                    t.step[i] = t.sx64[i] > most ? most : t.sx64[i] < -most ? -most : t.sx64[i];
                }
            }
        }
    }
    if (t.zr) {
        jbi_depth_plane(&t.zp, t.zr);
#if JBI_VSPANS
        jbi_vspan_zprepare(&t.vz, t.zr, &t.zp);
#endif
    }
#if JBI_VSPANS
    hi_rows(&t, &s, rows, h, s.vec != NULL ? hspan_vec : hspan_fn(r->d.depth));
#else
    depth_index = !textured ? 0 : r->d.depth == 4 ? 1 : r->d.depth == 8 ? 2 : 3;
    sel = depth_index * 16 + ((gouraud << 3) | ((mode & JBI_RM_RAW) ? 4 : 0) |
                              ((mode & JBI_RM_SEMI) ? 2 : 0) | ((mode & JBI_RM_DITHER) ? 1 : 0));
    hi_variant(sel, &t, &s, rows, h);
#endif
}

/* ------------------------------------------------------------------------ */
/* Rectangles */

static void draw_hrect(const jbi_rect_rec *rc, const jbi_rows *rows, const jbi_hires *h)
{
    const uint16_t *vram = h->vram;
    int n = rc->n;
    int u = rc->u, v = rc->v;
    int r = rc->d.r, g = rc->d.g, b = rc->d.b;
    int depth = rc->d.depth, textured = depth != 0;
    int raw = (rc->d.mode & JBI_RM_RAW) != 0;
    int semi = (rc->d.mode & JBI_RM_SEMI) != 0;
    int check_mask = (rc->d.mode & JBI_RM_CHECK_MASK) != 0;
    int du = rc->du, dv = rc->dv;
    int x0 = rc->d.x0, y0 = rc->d.y0, x1 = rc->d.x1 + 1, y1 = rc->d.y1 + 1;
    uint32_t flat = (uint32_t)(r >> 3) | (uint32_t)(g >> 3) << 5 | (uint32_t)(b >> 3) << 10;
    jbi_tex_source texs = jbi_rec_tex(&rc->d, h->palettes);
    const jbi_tex_source *tex = &texs;
    int zx1 = h->zplane != NULL && (rc->d.mode & JBI_RM_ZCONST) ? h->zw : 0;
    int px, py;
#if JBI_VSPANS
    jbi_vspan vec;

    if (jbi_vspan_setup(&vec, &rc->d, h->pix, n, vram, h->palettes, h->dither_col, h->zw,
                        rc->d.zbits)) {
        uint16_t line[JBI_VLINE];
        int line_ty = -1;

        for (py = jbi_rows_next(rows, y0); py < y1; py = jbi_rows_next(rows, py + 1))
            jbi_vspan_rect(&vec, rc, py, line, &line_ty,
                           zx1 > 0 ? h->zplane + (size_t)py * (size_t)h->zw : NULL);
        return;
    }
#endif
    for (py = y0; py < y1; ++py) {
        uint16_t *row;
        uint32_t *zrow = NULL;
        int ry, ty, sv, tx, sx, cached = 0x7fffffff;
        uint32_t tv = 0, texel = 0;

        if (!jbi_rows_owns(rows, py)) {
            py = jbi_rows_next(rows, py) - 1;
            continue;
        }
        row = h->pix + (size_t)py * (size_t)h->width;
        if (zx1 > 0)
            zrow = h->zplane + (size_t)py * (size_t)h->zw;
        ry = py - rc->oy;
        ty = ry / n;
        sv = ry - ty * n;
        if (dv < 0)
            sv = n - 1 - sv;
        if (textured) {
            tv = (uint32_t)(v + ty * dv);
            tv = ((tv & 0xff) & tex->and_y) | tex->or_y;
        }
        tx = (x0 - rc->ox) / n;
        sx = (x0 - rc->ox) - tx * n;
        for (px = x0; px < x1; ++px) {
            uint16_t *dst = &row[px];
            uint32_t stp = 0, out;
            int cr, cg, cb;

            if (check_mask && (*dst & 0x8000))
                goto next;
            if (textured) {
                uint32_t tu = (uint32_t)(u + tx * du);

                tu = ((tu & 0xff) & tex->and_x) | tex->or_x;
                if (depth == 15)
                    texel = fetch_15_hires(tex, h, tu, tv, du > 0 ? sx : n - 1 - sx, sv);
                else if (tx != cached)
                    texel = depth == 4 ? fetch_1x(tex, vram, tu, tv, 4)
                                       : fetch_1x(tex, vram, tu, tv, 8);
                cached = tx;
                if (texel == 0)
                    goto next;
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
                out = jbi_blend(*dst, cr, cg, cb, rc->d.semi_mode);
            } else {
                out = (uint32_t)cr | (uint32_t)cg << 5 | (uint32_t)cb << 10;
                if (zrow != NULL && px < zx1)
                    zrow[px] = rc->d.zbits;
            }
            *dst = (uint16_t)(out | stp | (uint32_t)rc->d.set_mask);
        next:
            if (++sx == n) {
                sx = 0;
                ++tx;
            }
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Lines */

static void hi_plot(const jbi_hline_rec *ln, const jbi_hires *h, int x, int y, int cr, int cg,
                    int cb, int dither, uint32_t zv)
{
    uint16_t *dst = &h->pix[(size_t)y * (size_t)h->width + (size_t)x];
    uint32_t out;

    if ((ln->d.mode & JBI_RM_CHECK_MASK) && (*dst & 0x8000))
        return;
    if (dither) {
        int d = jbi_dither_matrix[(y / h->scale) & 3][h->dither_col[x]];
        cr = clamp255(cr + d);
        cg = clamp255(cg + d);
        cb = clamp255(cb + d);
    }
    cr >>= 3;
    cg >>= 3;
    cb >>= 3;
    if (ln->d.mode & JBI_RM_SEMI) {
        out = jbi_blend(*dst, cr, cg, cb, ln->d.semi_mode);
    } else {
        out = (uint32_t)cr | (uint32_t)cg << 5 | (uint32_t)cb << 10;
        if (zv != JBI_ZMARK && x < h->zw)
            h->zplane[(size_t)y * (size_t)h->zw + (size_t)x] = zv;
    }
    *dst = (uint16_t)(out | (uint32_t)ln->d.set_mask);
}

/*
 * A line's colour channel at fraction num / den (clamped to [0, 1]) of its
 * way: as at 1x (raster.c, draw_line), c0 + 1/2 plus g12 (the step per 1x
 * step, 12 fractional bits) times the 1x steps that fraction is, rounded
 * down. At each 1x step's block centre that is the 1x colour.
 */
static inline int line_colour(int c0, i64 g12, int steps, i64 num, i64 den)
{
    i64 v = ((i64)c0 << GFRAC) + ((i64)1 << (GFRAC - 1));

    if (den > 0 && num > 0)
        v += jbi_w_floordiv64(g12 * steps * (num < den ? num : den), den);
    /* v >= 2^(GFRAC - 1): g12 * steps is truncated toward zero from
       (c1 - c0) 2^GFRAC, so v is at least min(c0, c1) 2^GFRAC plus the
       half. */
    return (int)(v >> GFRAC);
}

static void draw_hline(const jbi_hline_rec *ln, const jbi_depth_line *zl, const jbi_rows *rows,
                       const jbi_hires *h)
{
    int zmode = h->zplane == NULL                                    ? 0
                : ln->d.mode & JBI_RM_ZCONST                         ? JBI_RM_ZCONST
                : (ln->d.mode & JBI_RM_ZINTERP) && zl != NULL ? JBI_RM_ZINTERP
                                                              : 0;
    int n = ln->n, major = ln->major, swapped = ln->swapped;
    int dither = (ln->d.mode & JBI_RM_DITHER) != 0;
    int ms = ln->ms, me = ln->me, len = ln->len, steps = ln->steps, m, k;
    int cx0 = ln->d.x0, cx1 = ln->d.x1 + 1, cy0 = ln->d.y0, cy1 = ln->d.y1 + 1;

    for (m = ms; m <= me; ++m) {
        i64 num = 2 * (i64)(m - ms) - (n - 1), den = 2 * (i64)len;
        /* The band's first minor pixel, the nearest to the minor
           coordinate there. An exact half goes as at 1x (raster.c): to the
           larger row along x, the smaller column along y. */
        int lo = jbi_line_nearest(ln->p0[major ^ 1], ln->p1[major ^ 1], num, den, major == 0);
        /* The colour from the line's first vertex, which is the scaled
           line's last when it runs the other way. */
        i64 from = swapped ? den - (num < 0 ? 0 : num > den ? den : num) : num;
        int cr = line_colour(ln->c0[0], ln->g12[0], steps, from, den);
        int cg = line_colour(ln->c0[1], ln->g12[1], steps, from, den);
        int cb = line_colour(ln->c0[2], ln->g12[2], steps, from, den);
        /* The depth at the same fraction (raster.h: JBI_ZMARK for none). */
        uint32_t zv = zmode == 0               ? JBI_ZMARK
                      : zmode == JBI_RM_ZCONST ? ln->d.zbits
                                               : jbi_depth_bits((uint64_t)jbi_depth_line_at(zl, from),
                                                                zl->frac);

        if (major == 0) {
            if (m < cx0 || m >= cx1)
                continue;
            for (k = lo; k < lo + n; ++k) {
                if (k < cy0 || k >= cy1 || !jbi_rows_owns(rows, k))
                    continue;
                hi_plot(ln, h, m, k, cr, cg, cb, dither, zv);
            }
        } else {
            if (m < cy0 || m >= cy1 || !jbi_rows_owns(rows, m))
                continue;
            for (k = lo; k < lo + n; ++k) {
                if (k < cx0 || k >= cx1)
                    continue;
                hi_plot(ln, h, k, m, cr, cg, cb, dither, zv);
            }
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Fills */

static void draw_hfill(const jbi_fill_rec *f, const jbi_rows *rows, const jbi_hires *h)
{
    int n = f->n;
    int x = f->x, y = f->y, w = f->w, hh = f->h;
    int w0 = x + w > JBI_VRAM_W ? JBI_VRAM_W - x : w;
    uint16_t c = (uint16_t)f->color;
    int zend = (x + w0) * n < h->zw ? (x + w0) * n : h->zw;
    int zwrap = (w - w0) * n < h->zw ? (w - w0) * n : h->zw;
    int j, s, i;

    for (j = 0; j < hh; ++j) {
        int yy = (y + j) & (JBI_VRAM_H - 1);
        for (s = 0; s < n; ++s) {
            int row = yy * n + s;
            uint16_t *d;

            if (!jbi_rows_owns(rows, row))
                continue;
            d = h->pix + (size_t)row * (size_t)h->width;
            for (i = x * n; i < (x + w0) * n; ++i)
                d[i] = c;
            for (i = 0; i < (w - w0) * n; ++i)
                d[i] = c;
            if (h->zplane != NULL) {
                uint32_t *z = h->zplane + (size_t)row * (size_t)h->zw;

                for (i = x * n; i < zend; ++i)
                    z[i] = JBI_DEPTH_FAR;
                for (i = 0; i < zwrap; ++i)
                    z[i] = JBI_DEPTH_FAR;
            }
        }
    }
}

void jbi_raster_prim_hires(const jbi_prim *p, const jbi_rows *rows, const jbi_hires *h)
{
    jbi_pass ps;

    ps.scale = h->scale;
    ps.dither = h->dither;
    ps.persp = 1;
    ps.persp_span = h->persp_span;
    ps.palettes = h->palettes;
    switch (p->kind) {
    case JBI_PRIM_TRI: {
        jbi_htri_rec r;
        jbi_depth_rec z;
        if (jbi_rec_htri_draw(&r, p, &ps, 0))
            draw_htri(&r, h->zplane != NULL && jbi_rec_htri_z(&z, &r, p, &ps) ? &z : NULL, rows,
                      h);
        break;
    }
    case JBI_PRIM_RECT: {
        jbi_rect_rec r;
        if (jbi_rec_rect(&r, p, &ps))
            draw_hrect(&r, rows, h);
        break;
    }
    case JBI_PRIM_LINE: {
        jbi_hline_rec r;
        jbi_depth_line z;
        if (jbi_rec_hline(&r, p, &ps))
            draw_hline(&r, h->zplane != NULL && jbi_rec_hline_z(&z, &r, p) ? &z : NULL, rows, h);
        break;
    }
    default: {
        jbi_fill_rec r;
        jbi_rec_fill(&r, p, &ps);
        draw_hfill(&r, rows, h);
        break;
    }
    }
}
