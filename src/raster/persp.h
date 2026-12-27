/*
 * Perspective-correct texturing (jbi_set_texture_mapping,
 * src/core/context.h).
 *
 * The pass that is displayed draws a JBI_F_PERSP triangle (prim.h) with
 * u / z, v / z, 1 / z, and r, g, b over z, interpolated as planes in screen
 * space and divided per pixel, so texture and colour both follow the
 * surface; the 1x pass beside a scaled one stays affine, as the console's.
 * Values are clamped to the vertices' range, the texture coordinates to
 * their bounding box, so rounding cannot sample a neighbouring texture.
 * Coverage, texel fetches, the texture window, CLUTs, modulation, dithering
 * and semi-transparency are those of the affine path.
 *
 * Exact values are computed every persp_span pixels along a row (8 by
 * default in the scaled pass, 4 at 1x; jbi_config), from the first pixel of
 * the span, and interpolated linearly in between (1: every pixel). That
 * changes few pixels against dividing at every pixel, which costs about
 * twice the affine rasterisation. Each row depends only on the primitive,
 * so the result does not depend on the number of threads.
 *
 * The arithmetic is integer only, with no rounding but one division per
 * attribute, so that a GPU backend with 64-bit integers can reproduce it
 * bit for bit, and so that it is right where planes held in double were
 * not: on slivers and at extreme depth ratios those could be off by the
 * whole range of an attribute.
 *
 * What is computed. With vertices (X_i, Y_i) in 1/256 pixel of the pass
 * (256 x at 1x, the scale times the precise position above it), depths
 * z_i, attribute k of vertex i a_ik (k = 0 is W, with a_i0 = 1), {i, j, l}
 * cyclic in {0, 1, 2}, D the doubled signed area and D_i(p) the same with
 * vertex i replaced by p:
 *
 *     P_k(p) = sgn(D) * sum_i z_j z_l a_ik D_i(p)
 *
 * and the value at pixel (x, y), taken at (256 x, 256 y), is t = N_k / M
 * with M = P_0, N_k = P_k. Divided through by z_0 z_1 z_2 |D| that is
 * sum lambda_i a_ik / z_i over sum lambda_i / z_i (lambda_i = D_i / D),
 * the perspective-correct value. In the closed triangle sgn(D) D_i(p) >= 0,
 * so 0 <= N_k <= 255 M and M >= 1.
 *
 * Two forms give the same M and N_k, exactly:
 *
 *   - the record's (jbi_persp_rec), what a triangle's set-up hands a pass:
 *     zeta_i = sgn(D) z_j z_l and D_i at the anchor, vertex 0's pixel
 *     (xa, ya), with its steps a pixel along x and y, 256 (Y_j - Y_l) and
 *     256 (X_l - X_j), all int64. At a point D_i(p) is int64 too, three
 *     64x64-bit products give w_i = zeta_i D_i(p), and M = sum w_i,
 *     N_k = sum a_ik w_i. This is a third the size of the planes, and
 *     needs only int64 to set up;
 *   - the planes (jbi_persp), which soft expands the record into once per
 *     triangle: P_k = A_k + Gx_k (x - xa) + Gy_k (y - ya), three 128-bit
 *     numbers per attribute. A point then costs a 128-by-32-bit multiply
 *     an attribute, or, a span's length further along a row, an add.
 *
 * Both are exact integers wherever they are evaluated (the bounds below),
 * so stepping a plane by Gx_k len is the same as evaluating it there; the
 * step wraps modulo 2^128 exactly as the evaluation does. At a point:
 *
 *   1. M <= 0 (only outside the triangle): every result is clamp(bias).
 *   2. s = bitlen(M) - 31 and M' = M >> s (M << -s if s < 0), so
 *      2^30 <= M' < 2^31. The same s applies to every N_k, where it
 *      cancels; choosing it per point needs no analysis of the extremes.
 *   3. N_k <= 0 gives q = 0. Otherwise N' = N_k >> s (N_k << -s if s < 0),
 *      and if N' would be 2^40 or more the result is hi_k: the value is
 *      then over 2^40 / 2^31 = 512. For s < 0 that is tested on N_k before
 *      it is shifted, since outside the triangle M can be under 2^30 while
 *      N_k is near 2^124, and shifting first would lose N_k's top bits.
 *   4. q = floor((N' << 22) / M'): 22 fraction bits, from a numerator under
 *      2^62. That floor is the definition. A GPU may compute it as
 *      r = floor(2^62 / M'), q0 = floor(N' r / 2^40), plus one where
 *      (N' << 22) - q0 M' >= M', which is the same floor exactly.
 *   5. out_k = clamp((q << (frac - 22)) + bias, lo_k << frac, hi_k << frac),
 *      lo_k and hi_k the vertices' least and greatest a_ik.
 *
 * frac is 32 at 1x and 40 scaled, and the passes' bias 2^(frac - 16).
 *
 * The inputs. Vertices -2048..2046 at 1x, scaled ones within 288/256 pixel
 * of those (PRECISE_SLACK, gp0.c) times a scale of at most 8, and at most
 * 1023 by 511 pixels apart (too_far), so |dX| < 2^21.002 and
 * |dY| < 2^20.004 between vertices; depths 1..2^31 - 1 (a triangle with a
 * depth <= 0 stays affine, gp0.c); attributes 0..255, 2 of them (u, v) or
 * 5 (and r, g, b); frac 32 at 1x, 40 scaled. Every point a span evaluates
 * is covered, so in the closed triangle; the bounds below hold for any
 * point within 2^24 pixels of the anchor (tests call it far outside).
 *
 *   z_j z_l                              < 2^62                 int64
 *   D_i at the anchor, its steps         < 2^42.1, 2^29.002     int64
 *   D_i at a point                       < 2^53.6               int64
 *   z_j z_l D_i at the anchor, a_ik times
 *     that, the sum of three             < 2^104.1, 2^112.1, 2^113.7
 *   z_j z_l times a step, times a_ik     < 2^91.01, 2^99.01
 *   w_i at a point, a_ik times it, sums  < 2^115.6, 2^123.6, 2^125.2
 *   Gx_k, Gy_k (sums of three)           < 2^99.01, 2^100.01
 *   Gx_k times a span (<= 64)            < 2^105.01
 *   A_k                                  < 2^111.02
 *   row and plane values, 2^24 pixels
 *     from the anchor (wrapping)         < 2^124.6, so exact
 *   s                                    -30..94
 *   M', N', N' << 22, q                  < 2^31, 2^40, 2^62, 2^32  uint64
 *   (q << (frac - 22)) + bias, clamps    < 2^51, <= 255 * 2^40     int64
 *
 * The error. With m = M / 2^s, n = N_k / 2^s, m - 1 < M' <= m and
 * n - 1 < N' <= n, so q 2^-22 <= n / M' <= t (1 + 1 / M') < t + 2^-22, and
 * q 2^-22 > N' / M' - 2^-22 > (n - 1) / m - 2^-22 >= t - 2^-30 - 2^-22: at
 * every covered point the value before the bias is within 2^-21.99 of the
 * exact one, well inside the bias of 2^-16 that keeps integers from
 * truncating below. Where t is an integer (the vertices, flat attributes)
 * N_k = t M gives N' >= t M' and N' / M' < t (1 + 2^-30), so q is exactly
 * t 2^22. The bound is for the exact end points; the steps between them
 * are linear. Outside the triangle every result is defined and within
 * [lo_k, hi_k]. tests/persp_exact.c checks all of this against a direct
 * exact evaluation.
 *
 * Every 128-bit operation goes through src/raster/wide.h.
 */
#ifndef JBI_RASTER_PERSP_H
#define JBI_RASTER_PERSP_H

#include <stdint.h>

#include "core/prim.h"
#include "raster/wide.h"

enum { JBI_PERSP_ATTRS = 5 }; /* u, v, r, g, b */

/*
 * A perspective-correct triangle as its set-up leaves it: 136 bytes,
 * pointer-free, with an std430 layout (src/raster/setup.c checks it).
 * attr[k] packs the vertices' values of attribute k (u, v, r, g, b):
 * vertex i's in bits 8 i to 8 i + 7.
 */
typedef struct jbi_persp_rec {
    int64_t zeta[3]; /* sgn(D) z_j z_l */
    int64_t d0[3];   /* D_i at the anchor (256 xa, 256 ya) */
    int64_t ddx[3];  /* D_i's step a pixel along x: 256 (Y_j - Y_l) */
    int64_t ddy[3];  /* along y: 256 (X_l - X_j) */
    int32_t xa, ya;  /* the anchor, pixels of the pass */
    int32_t count;   /* attributes in use: 2 (u, v) or 5 (with colour) */
    int32_t span;    /* pixels between exact values (persp_span) */
    uint32_t attr[JBI_PERSP_ATTRS];
    int32_t pad;
} jbi_persp_rec;

/* Equal packed triples give identical colour planes and limits. Use
   the perspective attributes here. After clipping they can differ
   from the colours used for affine interpolation. */
static inline int jbi_persp_neutral(const jbi_persp_rec *r)
{
    return r->count == 5 && r->attr[2] == r->attr[3] && r->attr[2] == r->attr[4];
}

/* The planes soft evaluates (the file's top). */
typedef struct jbi_persp {
    jbi_i128 a[JBI_PERSP_ATTRS + 1];  /* A_k at the anchor; k = 0 is W */
    jbi_i128 gx[JBI_PERSP_ATTRS + 1]; /* Gx_k, per pixel of the pass */
    jbi_i128 gy[JBI_PERSP_ATTRS + 1]; /* Gy_k */
    jbi_i128 gs[JBI_PERSP_ATTRS + 1]; /* Gx_k span: one span along a row */
    int xa, ya;                       /* the anchor, pixels of the pass */
    int lo[JBI_PERSP_ATTRS], hi[JBI_PERSP_ATTRS]; /* the vertices' range */
    int count; /* attributes in use: 2 (u, v) or 5 (with colour) */
    int span;
} jbi_persp;

/* Vertex i's attribute k of the planes: 0 is 1 (for W), then u, v, r, g,
   b from the record. */
static inline int jbi_persp_rec_attr(const jbi_persp_rec *r, int i, int k)
{
    return k == 0 ? 1 : (int)((r->attr[k - 1] >> (8 * i)) & 0xff);
}

/* floor(v / 256), without shifting a negative value. */
static inline int64_t jbi_persp_floor256(int64_t v)
{
    return v >= 0 ? v / 256 : -((255 - v) / 256);
}

/* The record for triangle p with vertex positions X, Y (1/256 pixel of the
   pass: 256 v.x at 1x, the scale times the precise position scaled), its
   perspective attributes (prim.h, u.tri.pattr), count 5 if gouraud, else
   2. Returns 0 if the area is zero. int64 only. */
static inline int jbi_persp_rec_setup(jbi_persp_rec *r, const jbi_prim *p, const int64_t *X,
                                      const int64_t *Y, int gouraud, int span)
{
    const int *z = p->u.tri.z;
    int64_t D = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]), ax, ay;
    int64_t sigma;
    int i, k;

    if (D == 0)
        return 0;
    sigma = D > 0 ? 1 : -1;
    r->xa = (int32_t)jbi_persp_floor256(X[0]);
    r->ya = (int32_t)jbi_persp_floor256(Y[0]);
    ax = (int64_t)r->xa * 256;
    ay = (int64_t)r->ya * 256;
    for (i = 0; i < 3; ++i) {
        int j = (i + 1) % 3, l = (i + 2) % 3;

        r->zeta[i] = sigma * ((int64_t)z[j] * z[l]);
        r->d0[i] = (X[j] - ax) * (Y[l] - ay) - (X[l] - ax) * (Y[j] - ay);
        r->ddx[i] = 256 * (Y[j] - Y[l]);
        r->ddy[i] = 256 * (X[l] - X[j]);
    }
    r->count = gouraud ? 5 : 2;
    r->span = span;
    for (k = 0; k < JBI_PERSP_ATTRS; ++k)
        r->attr[k] = (uint32_t)p->u.tri.pattr[0][k] | (uint32_t)p->u.tri.pattr[1][k] << 8 |
                     (uint32_t)p->u.tri.pattr[2][k] << 16;
    r->pad = 0;
    return 1;
}

/* Within a triangle the three weights |D_i| sum to |D|. Therefore W
   is in [lo, hi] |D| where lo and hi bound |zeta_i|. Use 64 bits if
   2^38 <= W < 2^64. Every gradient contains a factor 256. Dropping
   the low eight bits of the constant and dividing the gradients by
   256 then gives floor(P / 256) exactly, even for negative coefficients.
   For each covered endpoint, 0 <= N <= 255 W, so all these values
   fit, and the normalising right shift (bitlen(W) - 31) would have
   discarded at least these bits anyway. */
static inline int jbi_persp_fits64(const jbi_persp_rec *pr)
{
    int64_t area = pr->d0[0] + pr->d0[1] + pr->d0[2];
    int64_t lo = INT64_MAX, hi = 0;

    if (area < 0)
        area = -area;
    for (int i = 0; i < 3; ++i) {
        int64_t z = pr->zeta[i] < 0 ? -pr->zeta[i] : pr->zeta[i];

        lo = z < lo ? z : lo;
        hi = z > hi ? z : hi;
    }
    return jbi_w_words(jbi_w_mul64(hi, area)).hi == 0 &&
           jbi_w_lo(jbi_w_mul64(lo, area)) >= (UINT64_C(1) << 38);
}

/* Form the compact planes directly. A step contains a factor 256,
   so divide it before multiplying. A weight at the origin can have
   any low byte. Split it as 256 h + l, 0 <= l < 256, and account for
   the carry out of the low bytes once per attribute. All the other
   sums and products need only the low 64 bits, including when a
   weight is negative. */
typedef struct jbi_persp_weights64 {
    uint64_t h[3], gx[3], gy[3];
    uint32_t l[3];
} jbi_persp_weights64;

/* dx and dy from the anchor to the origin of the planes. */
static inline void jbi_persp_weights(jbi_persp_weights64 *w, const jbi_persp_rec *r,
                                     int dx, int dy)
{
    for (int i = 0; i < 3; ++i) {
        int64_t d = r->d0[i] + r->ddx[i] * dx + r->ddy[i] * dy;
        jbi_w128 v = jbi_w_words(jbi_w_mul64(r->zeta[i], d));

        w->h[i] = jbi_w2_shr(v, 8).lo;
        w->l[i] = (uint32_t)(v.lo & 255);
        w->gx[i] = (uint64_t)r->zeta[i] * (uint64_t)jbi_w_sar64(r->ddx[i], 8);
        w->gy[i] = (uint64_t)r->zeta[i] * (uint64_t)jbi_w_sar64(r->ddy[i], 8);
    }
}

static inline void jbi_persp_plane64(uint64_t *a, uint64_t *gx, uint64_t *gy,
                                     const jbi_persp_weights64 *w, const jbi_persp_rec *r, int k)
{
    uint64_t high = 0, x = 0, y = 0;
    uint32_t low = 0;

    for (int i = 0; i < 3; ++i) {
        uint32_t c = (uint32_t)jbi_persp_rec_attr(r, i, k);

        high += c * w->h[i];
        low += c * w->l[i];
        x += c * w->gx[i];
        y += c * w->gy[i];
    }
    *a = high + (low >> 8);
    *gx = x;
    *gy = y;
}

/* Both widths use the same segment origins and clamping limits. */
static inline void jbi_persp_info(jbi_persp *pp, const jbi_persp_rec *r)
{
    pp->xa = r->xa;
    pp->ya = r->ya;
    pp->count = r->count;
    pp->span = r->span;
    for (int k = 1; k <= pp->count; ++k) {
        int lo = jbi_persp_rec_attr(r, 0, k), hi = lo;

        for (int i = 1; i < 3; ++i) {
            int v = jbi_persp_rec_attr(r, i, k);
            lo = v < lo ? v : lo;
            hi = v > hi ? v : hi;
        }
        pp->lo[k - 1] = lo;
        pp->hi[k - 1] = hi;
    }
}

/* The record expanded into planes: w_i's at the anchor and per pixel,
   z_j z_l times D_i and its steps, then each attribute's sum over the
   vertices. */
static inline void jbi_persp_planes(jbi_persp *pp, const jbi_persp_rec *r)
{
    jbi_i128 wa[3], wx[3], wy[3];
    int i, k;

    for (i = 0; i < 3; ++i) {
        wa[i] = jbi_w_mul64(r->zeta[i], r->d0[i]);
        wx[i] = jbi_w_mul64(r->zeta[i], r->ddx[i]);
        wy[i] = jbi_w_mul64(r->zeta[i], r->ddy[i]);
    }
    jbi_persp_info(pp, r);
    for (k = 0; k <= pp->count; ++k) {
        jbi_i128 a = jbi_w_from64(0), gx = jbi_w_from64(0), gy = jbi_w_from64(0);

        for (i = 0; i < 3; ++i) {
            int32_t c = jbi_persp_rec_attr(r, i, k);
            a = jbi_w_add(a, jbi_w_mul32(wa[i], c));
            gx = jbi_w_add(gx, jbi_w_mul32(wx[i], c));
            gy = jbi_w_add(gy, jbi_w_mul32(wy[i], c));
        }
        pp->a[k] = a;
        pp->gx[k] = gx;
        pp->gy[k] = gy;
        pp->gs[k] = jbi_w_mul32(gx, r->span);
    }
}

/* The planes for triangle p (jbi_persp_rec_setup, then expanded; the span
   is 1). Returns 0 if the area is zero. */
static inline int jbi_persp_setup(jbi_persp *pp, const jbi_prim *p, const int64_t *X,
                                  const int64_t *Y, int gouraud)
{
    jbi_persp_rec r;

    if (!jbi_persp_rec_setup(&r, p, X, Y, gouraud, 1))
        return 0;
    jbi_persp_planes(pp, &r);
    return 1;
}

/* The planes at the anchor's column of row y: row[k] + gx[k] * (x - xa)
   is the value at x. (W, row[0], is written outside the loop only so
   that compilers see it is always written.) */
static inline void jbi_persp_row(const jbi_persp *pp, int y, jbi_i128 *row)
{
    int k;

    row[0] = jbi_w_add(pp->a[0], jbi_w_mul32(pp->gy[0], y - pp->ya));
    for (k = 1; k <= pp->count; ++k)
        row[k] = jbi_w_add(pp->a[k], jbi_w_mul32(pp->gy[k], y - pp->ya));
}

/* The planes at column x of a row (jbi_persp_row). */
static inline void jbi_persp_point(const jbi_persp *pp, const jbi_i128 *row, int x,
                                   jbi_i128 *pt)
{
    int k;

    pt[0] = jbi_w_add(row[0], jbi_w_mul32(pp->gx[0], x - pp->xa));
    for (k = 1; k <= pp->count; ++k)
        pt[k] = jbi_w_add(row[k], jbi_w_mul32(pp->gx[k], x - pp->xa));
}

/* The planes one span further along the row. */
static inline void jbi_persp_step(const jbi_persp *pp, jbi_i128 *pt)
{
    int k;

    for (k = 0; k <= pp->count; ++k)
        pt[k] = jbi_w_add(pt[k], pp->gs[k]);
}

/*
 * Steps 1 to 5 of the file's top for M = v[0] and N_k = v[k + 1], k below
 * count: the attributes in fixed point with frac (22 or more) fractional
 * bits, each clamped to [lo_k, hi_k]. bias, in units of 2^-frac, is added
 * before clamping, as the affine paths add theirs, so that values on an
 * integer do not truncate below it. out[0..1] are u and v, out[2..4] r, g
 * and b when in use.
 */
static inline void jbi_persp_quot(const jbi_i128 *v, int count, const int *lo_k,
                                  const int *hi_k, int frac, int64_t bias, long long *out)
{
    jbi_i128 m = v[0];
    uint64_t mn = 0;
    int s = 0, mpos = jbi_w_pos(m), k;

    if (mpos) {
        s = jbi_w_bitlen(m) - 31;
        mn = s >= 0 ? jbi_w_shr_lo(m, s) : jbi_w_lo(m) << -s;
    }
    for (k = 0; k < count; ++k) {
        jbi_i128 n = v[k + 1];
        int64_t lo = (int64_t)lo_k[k] << frac, hi = (int64_t)hi_k[k] << frac, r;
        uint64_t q = 0;

        if (mpos && jbi_w_pos(n)) {
            uint64_t nn;

            /* N' >= 2^40 exactly when N_k >= 2^(40 + s), tested before any
               shift. */
            if (jbi_w_bitlen(n) > 40 + s) {
                out[k] = hi;
                continue;
            }
            nn = s >= 0 ? jbi_w_shr_lo(n, s) : jbi_w_lo(n) << -s;
            q = jbi_w_udiv64(nn << 22, mn);
        }
        r = (int64_t)(q << (frac - 22)) + bias;
        out[k] = r < lo ? lo : r > hi ? hi : r;
    }
}

/* The attributes at plane values pt (jbi_persp_point, jbi_persp_step). */
static inline void jbi_persp_eval(const jbi_persp *pp, const jbi_i128 *pt, int frac,
                                  int64_t bias, long long *out)
{
    jbi_persp_quot(pt, pp->count, pp->lo, pp->hi, frac, bias, out);
}

/* The attributes at x on a row (jbi_persp_row). */
static inline void jbi_persp_at(const jbi_persp *pp, const jbi_i128 *row, int x, int frac,
                                int64_t bias, long long *out)
{
    jbi_i128 pt[JBI_PERSP_ATTRS + 1];

    jbi_persp_point(pp, row, x, pt);
    jbi_persp_eval(pp, pt, frac, bias, out);
}

/*
 * The attributes at pixel (x, y) straight from the record, as a shader
 * evaluates them: D_i(p) in int64, w_i = zeta_i D_i(p) by three 64x64-bit
 * products, then M and N_k as sums and steps 2 to 5. The same as the
 * planes' (jbi_persp_at) at every point within 2^24 pixels of the anchor
 * (tests/raster_records.c checks it); soft does not run it.
 */
static inline void jbi_persp_rec_at(const jbi_persp_rec *r, int x, int y, int frac, int64_t bias,
                                    long long *out)
{
    jbi_i128 w[3], v[JBI_PERSP_ATTRS + 1];
    int lo[JBI_PERSP_ATTRS], hi[JBI_PERSP_ATTRS];
    int i, k;

    for (i = 0; i < 3; ++i) {
        int64_t d = r->d0[i] + r->ddx[i] * (x - r->xa) + r->ddy[i] * (y - r->ya);
        w[i] = jbi_w_mul64(r->zeta[i], d);
    }
    /* All of v zeroed, not only the count + 1 used: GCC cannot see that
       count is not negative and warns that jbi_persp_quot reads v[0]. */
    for (k = 0; k <= JBI_PERSP_ATTRS; ++k)
        v[k] = jbi_w_from64(0);
    for (k = 0; k <= r->count; ++k) {
        for (i = 0; i < 3; ++i)
            v[k] = jbi_w_add(v[k], jbi_w_mul32(w[i], jbi_persp_rec_attr(r, i, k)));
    }
    for (k = 0; k < r->count; ++k) {
        lo[k] = hi[k] = jbi_persp_rec_attr(r, 0, k + 1);
        for (i = 1; i < 3; ++i) {
            int a = jbi_persp_rec_attr(r, i, k + 1);
            lo[k] = a < lo[k] ? a : lo[k];
            hi[k] = a > hi[k] ? a : hi[k];
        }
    }
    jbi_persp_quot(v, r->count, lo, hi, frac, bias, out);
}

#endif
