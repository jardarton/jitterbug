/*
 * Depth export (include/jitterbug.h, jb_set_depth_export): the depth each
 * pixel the displayed pass draws is given, for jb_frame_depth. Nothing
 * reads it while drawing; it changes no pixel of VRAM.
 *
 * A primitive's depth (prim.h, zmode) is one of: none (it writes no
 * depth), front (0.0f: a depthless drawing primitive, a 2D draw), far
 * (+INFINITY: the friendly level's background layer and clear; fills and
 * transfers write it too, without a primitive), or its vertices' depths
 * zq_i, 1..JBI_ZQ_MAX, with the exponent zexp: vertex i is at depth
 * zq_i 2^-zexp in the units exported (SZ << 8 and zexp 8 at the console
 * level; the friendly level's view depth in GTE units times 256 and zexp
 * 8 plus the log2 of the draw's power-of-two GTE scale, so that the value
 * is in world units).
 *
 * Interpolation. The depth at a point of a triangle is the
 * perspective-correct one, 1/z interpolated in screen space:
 *
 *     t(p) = Zc / M(p),  Zc = |D| zq_0 zq_1 zq_2,
 *     M(p) = sgn(D) sum_i zq_j zq_l D_i(p)
 *
 * with D and D_i(p) as in persp.h ({i, j, l} cyclic): M is persp.h's W
 * plane P_0 with zeta_i = sgn(D) zq_j zq_l (and so is evaluated exactly as
 * that one is, from the same record form: jbi_persp_rec with count 0), and
 * Zc is persp.h's N for the attribute a_i = zq_i, which is the same at
 * every point because sum_i D_i(p) = D. Divided through by
 * zq_0 zq_1 zq_2 |D| it is 1 / sum lambda_i / zq_i.
 *
 * The quotient is persp.h's steps 1 to 4 for t / 2^c, with
 * c = max(0, bitlen(max zq_i) - 9), so that t / 2^c < 512 at every point
 * of the closed triangle (where t is between the least and the greatest
 * zq_i) and N' stays under 2^40: with s = bitlen(M) - 31 as there, M' =
 * M >> s and N' = Zc >> (s + c) (shifted left for a negative count),
 *
 *   v = floor((N' << 22) / M'), held to [lo, hi] = [min zq_i, max zq_i]
 *       2^(22 - c),
 *
 * no bias, so v < 2^31; the depth there is v 2^-(22 - c + zexp) (frac,
 * below). v has about 31 - log2(max zq / min zq) significant bits at the
 * nearest point, so a triangle whose depths span a factor of 2^8 or less
 * keeps 23 or more (the binary32 mantissa has 24). Bounds: zq_j zq_l < 2^48 (zeta), so with persp.h's bounds on D_i
 * (|D_i| < 2^53.6 at a point) every w_i is under 2^101.6 and M under
 * 2^103.2; |D| < 2^42.1 so Zc < 2^114.1: all within persp.h's int128
 * bounds, and its error analysis gives v within 2^-21.99 2^(22 - c) of
 * t 2^(22 - c) at every covered point, exactly t 2^(22 - c) wherever t / 2^c
 * is an integer.
 *
 * Along a row the exact values are taken every pass span pixels (the
 * perspective-correct texturing's: persp_span scaled, persp_span_1x at
 * 1x), cut as that cuts a row (setup.h), and stepped linearly between, as
 * A + (x - x0) trunc((B - A) / (e - x0)) (|B - A| < 2^31). Lines take the
 * exact value at every pixel, from the fraction f / den of the way along
 * them that their colour uses: M = (den - f) zq_b + f zq_a and
 * Zc = den zq_a zq_b, the same quotient.
 *
 * The value written is v 2^-frac as an IEEE 754 binary32, rounded to the
 * nearest (ties to even) and held to [FLT_MIN, FLT_MAX], built from v with
 * integer operations alone (jbi_depth_bits): so no backend uses floating
 * point for it, and every one writes the same bits.
 */
#ifndef JBI_RASTER_DEPTH_H
#define JBI_RASTER_DEPTH_H

#include <stdint.h>

#include "raster/persp.h"
#include "raster/wide.h"

/* jbi_prim.zmode */
enum { JBI_Z_NONE = 0, JBI_Z_FRONT = 1, JBI_Z_FAR = 2, JBI_Z_VERTS = 3 };

/* The bits written: 0.0f in front, +INFINITY far; and the largest zq. */
#define JBI_DEPTH_FRONT 0x00000000u
#define JBI_DEPTH_FAR 0x7f800000u
#define JBI_ZQ_MAX ((1 << 24) - 1)

/*
 * A triangle's depth: its W plane (persp.h's record form, count 0, with
 * zeta from the vertices' zq), N, the range and the exponent. 168 bytes,
 * std430 (setup.c checks it), after the triangle's record wherever a
 * record has JBI_RM_ZINTERP (setup.h).
 */
typedef struct jbi_depth_rec {
    jbi_persp_rec w;
    jbi_w128 n;     /* Zc = |D| zq_0 zq_1 zq_2 */
    int32_t lo, hi; /* min, max zq_i << (22 - c) */
    int32_t frac;   /* the depth is v 2^-frac */
    int32_t c;      /* t / 2^c < 512 */
} jbi_depth_rec;

/* A line's depth, 40 bytes, std430, after a line's record with
   JBI_RM_ZINTERP. */
typedef struct jbi_depth_line {
    int64_t n;      /* Zc = den zq_a zq_b */
    int32_t za, zb; /* zq at fraction 0 (the line's first vertex) and 1 */
    int32_t den;    /* the fraction's denominator, > 0 */
    int32_t lo, hi; /* as jbi_depth_rec's */
    int32_t frac;
    int32_t c;
    int32_t pad;
} jbi_depth_line;

static inline int jbi_depth_bitlen64(uint64_t v)
{
    return v == 0 ? 0 : 64 - jbi_w_clz64(v);
}

/* The one plane needed for depth. This is jbi_persp_planes with
   count zero: each vertex contributes just its weight. */
static inline void jbi_depth_plane(jbi_persp *p, const jbi_depth_rec *z)
{
    const jbi_persp_rec *w = &z->w;
    jbi_i128 a = jbi_w_from64(0), x = a, y = a;

    for (int i = 0; i < 3; ++i) {
        a = jbi_w_add(a, jbi_w_mul64(w->zeta[i], w->d0[i]));
        x = jbi_w_add(x, jbi_w_mul64(w->zeta[i], w->ddx[i]));
        y = jbi_w_add(y, jbi_w_mul64(w->zeta[i], w->ddy[i]));
    }
    p->a[0] = a;
    p->gx[0] = x;
    p->gy[0] = y;
    p->gs[0] = jbi_w_mul32(x, w->span);
    p->xa = w->xa;
    p->ya = w->ya;
    p->span = w->span;
    p->count = 0;
}

/*
 * Pack the depth denominator M as an intercept at (0, 0) and two
 * steps, for evaluation modulo 2^64 at covered pixels. Let B be
 * bitlen(Zc) and L = floor(log2(min zq)). Since 2^L <= Zc/M < 2^24,
 *
 *     2^(B-25) < M < 2^(B-L).
 *
 * With drop = B - L - 64, floor(M / 2^drop) is in [2^39, 2^64).
 * Its leading 31 bits are M' and its normalising shift plus drop
 * gives the original s, including when drop is negative. B <= 115
 * and B > L, so -63 <= drop <= 51. For a right shift, require the
 * steps to be exact multiples of 2^drop. Rounding down just the
 * intercept then gives the exact floor for every integer (x, y).
 */
static inline int jbi_depth_plane64(const jbi_depth_rec *z, const jbi_persp *p,
                                    uint64_t out[3], int *drop)
{
    int l = jbi_depth_bitlen64((uint64_t)z->lo) - 1 - (22 - z->c);
    int d = jbi_w_bitlen(jbi_w_value(z->n)) - l - 64;
    jbi_i128 x = p->gx[0], y = p->gy[0], a;

    if (d > 0 && ((jbi_w_lo(x) | jbi_w_lo(y)) & ((UINT64_C(1) << d) - 1)))
        return 0;
    a = jbi_w_sub(jbi_w_sub(p->a[0], jbi_w_mul32(x, p->xa)), jbi_w_mul32(y, p->ya));
    if (d > 0) {
        out[0] = jbi_w2_shr(jbi_w_words(a), d).lo;
        out[1] = jbi_w2_shr(jbi_w_words(x), d).lo;
        out[2] = jbi_w2_shr(jbi_w_words(y), d).lo;
    } else {
        out[0] = jbi_w_lo(a) << -d;
        out[1] = jbi_w_lo(x) << -d;
        out[2] = jbi_w_lo(y) << -d;
    }
    *drop = d;
    return 1;
}

/* k where the depth plane is 2^k times the texture's W, or -1.
   The only possible k is the difference in bit lengths. The depth
   products are nonzero and below 2^48 in magnitude, the texture's
   products below 2^62. Check the range before scaling each one. */
static inline int jbi_depth_share_shift(const jbi_depth_rec *z, const jbi_persp_rec *p)
{
    const jbi_persp_rec *w = &z->w;
    int64_t a = p->zeta[0], b = w->zeta[0];
    int k;

    if (w->xa != p->xa || w->ya != p->ya || w->span != p->span || !a || !b)
        return -1;
    k = jbi_depth_bitlen64((uint64_t)(b < 0 ? -b : b)) -
        jbi_depth_bitlen64((uint64_t)(a < 0 ? -a : a));
    if (k < 0 || k >= 48)
        return -1;
    for (int i = 0; i < 3; ++i)
        if (w->d0[i] != p->d0[i] || w->ddx[i] != p->ddx[i] || w->ddy[i] != p->ddy[i] ||
            !p->zeta[i] || p->zeta[i] > (INT64_MAX >> k) || p->zeta[i] < -(INT64_MAX >> k) ||
            p->zeta[i] * ((int64_t)1 << k) != w->zeta[i])
            return -1;
    return k;
}

/*
 * v 2^-frac (v > 0) as binary32 bits, rounded to the nearest, ties to
 * even, and held to FLT_MIN..FLT_MAX: never 0 or infinite, which mean
 * front and far.
 */
static inline uint32_t jbi_depth_bits(uint64_t v, int frac)
{
    int l = jbi_depth_bitlen64(v), e;
    uint64_t m;

    if (l == 0)
        return 0x00800000u;
    if (l <= 24) {
        m = v << (24 - l);
    } else {
        int sh = l - 24;
        uint64_t rem = v & (((uint64_t)1 << sh) - 1), half = (uint64_t)1 << (sh - 1);

        m = v >> sh;
        if (rem > half || (rem == half && (m & 1)))
            ++m;
        if (m == (uint64_t)1 << 24) {
            m >>= 1;
            ++l;
        }
    }
    e = l - 1 - frac + 127;
    if (e >= 255)
        return 0x7f7fffffu;
    if (e <= 0)
        return 0x00800000u;
    return (uint32_t)e << 23 | (uint32_t)(m & 0x7fffff);
}

/*
 * jbi_depth_bits for 1 <= v < 2^31 and frac in JBI_DEPTH_FAST_LO..HI,
 * where every such value is a normal binary32 and none rounds to 2^128:
 * the same bits, without branches but one (the per-pixel conversion of a
 * span). With l = bitlen(v), the mantissa m (2^23..2^24) is v rounded to
 * 24 bits, ties to even by adding half less one plus the kept part's low
 * bit; adding m - 2^23 to the exponent's field lets m = 2^24 carry into
 * it, as the round up to the next power of two must.
 */
enum { JBI_DEPTH_FAST_LO = -96, JBI_DEPTH_FAST_HI = 126 };

static inline uint32_t jbi_depth_bits_fast(uint32_t v, int frac)
{
    int l = 32 - jbi_clz32(v);
    uint32_t m;

    if (l > 24) {
        int sh = l - 24;

        m = (v + ((1u << (sh - 1)) - 1u) + ((v >> sh) & 1u)) >> sh;
    } else {
        m = v << (24 - l);
    }
    return ((uint32_t)(l - 1 - frac + 127) << 23) + m - 0x800000u;
}

/* c of the file's top for the greatest zq. */
static inline int jbi_depth_shift(int zmax)
{
    int c = jbi_depth_bitlen64((uint64_t)zmax) - 9;

    return c > 0 ? c : 0;
}

/*
 * The file's quotient for M = m and Zc = n (> 0) with shift c, held to
 * [lo, hi]: M <= 0, or N' of 2^40 or more, gives hi; Zc <= 0 lo. As
 * persp.h's steps 2 to 4 (persp_quot on a GPU), but N' = Zc >> (s + c).
 */
static inline int64_t jbi_depth_quot(jbi_i128 m, jbi_i128 n, int c, int64_t lo, int64_t hi)
{
    uint64_t mn, nn, q;
    int s, sh;

    if (!jbi_w_pos(m))
        return hi;
    s = jbi_w_bitlen(m) - 31;
    mn = s >= 0 ? jbi_w_shr_lo(m, s) : jbi_w_lo(m) << -s;
    if (!jbi_w_pos(n))
        return lo;
    sh = s + c;
    /* N' >= 2^40 exactly when Zc >= 2^(40 + sh), tested before a shift */
    if (jbi_w_bitlen(n) > 40 + sh)
        return hi;
    nn = sh >= 0 ? jbi_w_shr_lo(n, sh) : jbi_w_lo(n) << -sh;
    q = jbi_w_udiv64(nn << 22, mn);
    return (int64_t)q < lo ? lo : (int64_t)q > hi ? hi : (int64_t)q;
}

/*
 * The depth record of a triangle with vertex positions X, Y (1/256 pixel
 * of the pass, as its coverage takes them), depths zq (1..JBI_ZQ_MAX) and
 * exponent zexp, exact values every span pixels. Returns 0 if the area is
 * zero (the triangle draws nothing). int64 and one 128-bit product.
 */
static inline int jbi_depth_rec_setup(jbi_depth_rec *r, const int64_t *X, const int64_t *Y,
                                      const int32_t *zq, int zexp, int span)
{
    int64_t D = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]), ax, ay, sigma;
    int zmin = zq[0], zmax = zq[0], c, i;

    if (D == 0)
        return 0;
    sigma = D > 0 ? 1 : -1;
    r->w.xa = (int32_t)jbi_persp_floor256(X[0]);
    r->w.ya = (int32_t)jbi_persp_floor256(Y[0]);
    ax = (int64_t)r->w.xa * 256;
    ay = (int64_t)r->w.ya * 256;
    for (i = 0; i < 3; ++i) {
        int j = (i + 1) % 3, l = (i + 2) % 3;

        r->w.zeta[i] = sigma * ((int64_t)zq[j] * zq[l]);
        r->w.d0[i] = (X[j] - ax) * (Y[l] - ay) - (X[l] - ax) * (Y[j] - ay);
        r->w.ddx[i] = 256 * (Y[j] - Y[l]);
        r->w.ddy[i] = 256 * (X[l] - X[j]);
        zmin = zq[i] < zmin ? zq[i] : zmin;
        zmax = zq[i] > zmax ? zq[i] : zmax;
    }
    r->w.count = 0;
    r->w.span = span;
    for (i = 0; i < JBI_PERSP_ATTRS; ++i)
        r->w.attr[i] = 0;
    r->w.pad = 0;
    c = jbi_depth_shift(zmax);
    r->n = jbi_w_words(jbi_w_mul32(jbi_w_mul64(D * sigma, (int64_t)zq[0] * zq[1]), zq[2]));
    r->lo = zmin << (22 - c);
    r->hi = (int32_t)((int64_t)zmax << (22 - c));
    r->frac = 22 - c + zexp;
    r->c = c;
    return 1;
}

/* The depth's v at plane value m (W, jbi_persp_point or jbi_persp_step on
   the record's planes, or straight from the record: jbi_depth_rec_m). */
static inline int64_t jbi_depth_eval(const jbi_depth_rec *r, jbi_i128 m)
{
    return jbi_depth_quot(m, jbi_w_value(r->n), r->c, r->lo, r->hi);
}

/* M at pixel (x, y) of the pass straight from the record, as a shader
   computes it (persp.h, jbi_persp_rec_at): the same as the planes'. */
static inline jbi_i128 jbi_depth_rec_m(const jbi_depth_rec *r, int x, int y)
{
    jbi_i128 m = jbi_w_from64(0);
    int i;

    for (i = 0; i < 3; ++i) {
        int64_t d = r->w.d0[i] + r->w.ddx[i] * (x - r->w.xa) + r->w.ddy[i] * (y - r->w.ya);
        m = jbi_w_add(m, jbi_w_mul64(r->w.zeta[i], d));
    }
    return m;
}

/* A line's depth from vertex depths za (its first vertex) and zb over
   fractions of den (> 0). */
static inline void jbi_depth_line_setup(jbi_depth_line *r, int32_t za, int32_t zb, int32_t den,
                                        int zexp)
{
    int zmin = za < zb ? za : zb, zmax = za > zb ? za : zb, c = jbi_depth_shift(zmax);

    r->n = (int64_t)((uint64_t)den * (uint64_t)za * (uint64_t)zb);
    r->za = za;
    r->zb = zb;
    r->den = den;
    r->lo = zmin << (22 - c);
    r->hi = (int32_t)((int64_t)zmax << (22 - c));
    r->frac = 22 - c + zexp;
    r->c = c;
    r->pad = 0;
}

/* Its v at fraction f / den (f held to [0, den]). */
static inline int64_t jbi_depth_line_at(const jbi_depth_line *r, int64_t f)
{
    int64_t m;

    f = f < 0 ? 0 : f > r->den ? r->den : f;
    m = (int64_t)(r->den - f) * r->zb + f * (int64_t)r->za;
    return jbi_depth_quot(jbi_w_from64(m), jbi_w_from64(r->n), r->c, r->lo, r->hi);
}

#endif
