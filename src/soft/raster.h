/*
 * The software backend's rasterisers (raster.c at 1x, raster_hires.c
 * scaled) and what they share: the rows a worker owns, the targets they
 * draw into, perspective-correct texturing, blending and dithering.
 *
 * Each rasteriser draws only the rows a worker owns (jbi_rows); every
 * row's values are computed from the primitive alone, so the result is the
 * same however the rows are shared out (soft.c).
 */
#ifndef JBI_SOFT_RASTER_H
#define JBI_SOFT_RASTER_H

#include <stdint.h>

#include "core/prim.h"

/*
 * The rows one rasterising worker owns: those whose band (row >> shift)
 * is `index` modulo `count`. count 1 owns every row.
 */
typedef struct jbi_rows {
    int shift, count, index;
} jbi_rows;

static inline int jbi_rows_owns(const jbi_rows *rs, int y)
{
    return rs->count == 1 || ((y >> rs->shift) % rs->count) == rs->index;
}

/* The first owned row at or after y (y >= 0). */
static inline int jbi_rows_next(const jbi_rows *rs, int y)
{
    int band, k;

    if (rs->count == 1)
        return y;
    band = y >> rs->shift;
    k = (rs->index - band % rs->count + rs->count) % rs->count;
    if (k == 0)
        return y;
    return (band + k) << rs->shift;
}

/* The 1x pass's target and options. */
typedef struct jbi_target {
    uint16_t *vram;   /* 1024 x 512, row-major */
    int dither_off;   /* dithering off at 1x (jbi_config.dither 0 at scale 1) */
    int persp;        /* draw JBI_F_PERSP triangles perspective-correct: this
                         pass is the one displayed (no scaled VRAM) */
    int persp_span;   /* pixels between exact perspective values */
} jbi_target;

/* The scaled pass's target and options. */
typedef struct jbi_hires {
    uint16_t *pix;    /* 1024N x 512N */
    int scale;        /* N */
    int width;        /* 1024N */
    int dither;       /* scaled dithering in this pass */
    const uint8_t *dither_col; /* (x / N) & 3 for every scaled column */
    const uint16_t *vram; /* the 1x VRAM: 4- and 8-bit texels, CLUTs */
    int persp_span;   /* pixels between exact perspective values */
} jbi_hires;

/* 1x pass (raster.c): exactly the console's rasterisation. */
void jbi_raster_prim(const jbi_prim *p, const jbi_rows *rows, const jbi_target *t);
/* Scaled pass (raster_hires.c). */
void jbi_raster_prim_hires(const jbi_prim *p, const jbi_rows *rows, const jbi_hires *h);

/* ------------------------------------------------------------------------ */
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
 * P_k is linear in p, so it is held exactly as a plane anchored at vertex
 * 0's pixel (xa, ya): P_k = A_k + Gx_k (x - xa) + Gy_k (y - ya), set up from
 * the vertices in exact integer arithmetic. At a point:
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
 *   D_i at the anchor, its steps         < 2^42.1, 2^21.002     int64
 *   z_j z_l D_i at the anchor, a_ik times
 *     that, the sum of three             < 2^104.1, 2^112.1, 2^113.7
 *   z_j z_l times a step, times 256 a_ik < 2^83.01, 2^99.01
 *   Gx_k, Gy_k (sums of three)           < 2^99.01, 2^100.01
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
 */

enum { JBI_PERSP_ATTRS = 5 }; /* u, v, r, g, b */

/* __int128 is a GNU extension (GCC and Clang, as raster_hires.c); this
   only quiets -Wpedantic about it. */
__extension__ typedef __int128 jbi_i128;
__extension__ typedef unsigned __int128 jbi_u128;

/*
 * The 128-bit operations of the planes. Every one goes through these, so
 * that a backend without 128-bit integers (two 64-bit words) has exactly
 * these to mirror. Adds and multiplies wrap, which gives the exact result
 * wherever it fits (the bounds above).
 */

/* a * b, exact (set-up only). */
static inline jbi_i128 jbi_w_mul64(int64_t a, int64_t b)
{
    return (jbi_i128)a * b;
}

static inline jbi_i128 jbi_w_add(jbi_i128 a, jbi_i128 b)
{
    return (jbi_i128)((jbi_u128)a + (jbi_u128)b);
}

/* a * m for a signed 32-bit m. */
static inline jbi_i128 jbi_w_mul32(jbi_i128 a, int32_t m)
{
    return (jbi_i128)((jbi_u128)a * (jbi_u128)(jbi_i128)m);
}

/* a > 0. */
static inline int jbi_w_pos(jbi_i128 a)
{
    return a > 0;
}

/* The bits of a > 0. */
static inline int jbi_w_bitlen(jbi_i128 a)
{
    uint64_t hi = (uint64_t)((jbi_u128)a >> 64), lo = (uint64_t)a;

    return hi ? 128 - __builtin_clzll(hi) : 64 - __builtin_clzll(lo);
}

/* a >> s for a >= 0 and s in 0..127. */
static inline jbi_i128 jbi_w_shr(jbi_i128 a, int s)
{
    return (jbi_i128)((jbi_u128)a >> s);
}

/* The low 64 bits of a. */
static inline uint64_t jbi_w_lo(jbi_i128 a)
{
    return (uint64_t)(jbi_u128)a;
}

typedef struct jbi_persp {
    jbi_i128 a[JBI_PERSP_ATTRS + 1];  /* A_k at the anchor; k = 0 is W */
    jbi_i128 gx[JBI_PERSP_ATTRS + 1]; /* Gx_k, per pixel of the pass */
    jbi_i128 gy[JBI_PERSP_ATTRS + 1]; /* Gy_k */
    int xa, ya;                       /* the anchor, pixels of the pass */
    int lo[JBI_PERSP_ATTRS], hi[JBI_PERSP_ATTRS]; /* the vertices' range */
    int count; /* attributes in use: 2 (u, v) or 5 (with colour) */
} jbi_persp;

/* Vertex i's attribute k of jbi_persp's planes: 0 is 1 (for W), then u,
   v, r, g, b, from the triangle's perspective attributes (prim.h,
   u.tri.pattr). */
static inline int jbi_persp_attr(const jbi_prim *p, int i, int k)
{
    return k == 0 ? 1 : p->u.tri.pattr[i][k - 1];
}

/* floor(v / 256), without shifting a negative value. */
static inline int64_t jbi_persp_floor256(int64_t v)
{
    return v >= 0 ? v / 256 : -((255 - v) / 256);
}

/* Sets up the planes for triangle p with vertex positions X, Y (1/256
   pixel of the pass: 256 v.x at 1x, the scale times the precise position
   scaled), count 5 if gouraud, else 2. Returns 0 if the area is zero. */
static inline int jbi_persp_setup(jbi_persp *pp, const jbi_prim *p, const int64_t *X,
                                  const int64_t *Y, int gouraud)
{
    const int *z = p->u.tri.z;
    int64_t D = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]), ax, ay;
    jbi_i128 wa[3], wx[3], wy[3];
    int sigma, i, k;

    if (D == 0)
        return 0;
    sigma = D > 0 ? 1 : -1;
    pp->xa = (int)jbi_persp_floor256(X[0]);
    pp->ya = (int)jbi_persp_floor256(Y[0]);
    ax = (int64_t)pp->xa * 256;
    ay = (int64_t)pp->ya * 256;
    /* sgn(D) z_j z_l times D_i at the anchor and its steps along x and y
       (in 1/256 pixel); each attribute's plane is the sum over the
       vertices of these times a_ik. */
    for (i = 0; i < 3; ++i) {
        int j = (i + 1) % 3, l = (i + 2) % 3;
        int64_t zeta = (int64_t)z[j] * z[l];
        int64_t da = (X[j] - ax) * (Y[l] - ay) - (X[l] - ax) * (Y[j] - ay);

        wa[i] = jbi_w_mul64(zeta, sigma * da);
        wx[i] = jbi_w_mul64(zeta, sigma * (Y[j] - Y[l]));
        wy[i] = jbi_w_mul64(zeta, sigma * (X[l] - X[j]));
    }
    pp->count = gouraud ? 5 : 2;
    for (k = 0; k <= pp->count; ++k) {
        jbi_i128 a = 0, gx = 0, gy = 0;

        for (i = 0; i < 3; ++i) {
            int32_t c = jbi_persp_attr(p, i, k);
            a = jbi_w_add(a, jbi_w_mul32(wa[i], c));
            gx = jbi_w_add(gx, jbi_w_mul32(wx[i], 256 * c));
            gy = jbi_w_add(gy, jbi_w_mul32(wy[i], 256 * c));
        }
        pp->a[k] = a;
        pp->gx[k] = gx;
        pp->gy[k] = gy;
        if (k > 0) {
            int lo = jbi_persp_attr(p, 0, k), hi = lo;
            for (i = 1; i < 3; ++i) {
                int v = jbi_persp_attr(p, i, k);
                lo = v < lo ? v : lo;
                hi = v > hi ? v : hi;
            }
            pp->lo[k - 1] = lo;
            pp->hi[k - 1] = hi;
        }
    }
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

/*
 * The attributes at x on a row, in fixed point with frac (22 or more)
 * fractional bits, each clamped to its range: steps 1 to 5 above. bias,
 * in units of 2^-frac, is added before clamping, as the affine paths add
 * theirs, so that values on an integer do not truncate below it.
 * out[0..1] are u and v, out[2..4] r, g and b when in use.
 */
static inline void jbi_persp_at(const jbi_persp *pp, const jbi_i128 *row, int x, int frac,
                                int64_t bias, long long *out)
{
    jbi_i128 m = jbi_w_add(row[0], jbi_w_mul32(pp->gx[0], x - pp->xa));
    uint64_t mn = 0;
    int s = 0, mpos = jbi_w_pos(m), k;

    if (mpos) {
        s = jbi_w_bitlen(m) - 31;
        mn = s >= 0 ? jbi_w_lo(jbi_w_shr(m, s)) : jbi_w_lo(m) << -s;
    }
    for (k = 0; k < pp->count; ++k) {
        jbi_i128 n = jbi_w_add(row[k + 1], jbi_w_mul32(pp->gx[k + 1], x - pp->xa));
        int64_t lo = (int64_t)pp->lo[k] << frac, hi = (int64_t)pp->hi[k] << frac, v;
        uint64_t q = 0;

        if (mpos && jbi_w_pos(n)) {
            uint64_t nn;

            /* N' >= 2^40 exactly when N_k >= 2^(40 + s), tested before any
               shift. */
            if (jbi_w_bitlen(n) > 40 + s) {
                out[k] = hi;
                continue;
            }
            nn = s >= 0 ? jbi_w_lo(jbi_w_shr(n, s)) : jbi_w_lo(n) << -s;
            q = (nn << 22) / mn;
        }
        v = (int64_t)(q << (frac - 22)) + bias;
        out[k] = v < lo ? lo : v > hi ? hi : v;
    }
}

/* Shared pixel helpers. */
static inline uint32_t jbi_blend(uint32_t back, int r, int g, int b, int mode)
{
    int br = back & 31, bg = (back >> 5) & 31, bb = (back >> 10) & 31;

    switch (mode) {
    case 0:
        r = (br + r) >> 1;
        g = (bg + g) >> 1;
        b = (bb + b) >> 1;
        break;
    case 1:
        r = br + r > 31 ? 31 : br + r;
        g = bg + g > 31 ? 31 : bg + g;
        b = bb + b > 31 ? 31 : bb + b;
        break;
    case 2:
        r = br - r < 0 ? 0 : br - r;
        g = bg - g < 0 ? 0 : bg - g;
        b = bb - b < 0 ? 0 : bb - b;
        break;
    default:
        r = br + (r >> 2) > 31 ? 31 : br + (r >> 2);
        g = bg + (g >> 2) > 31 ? 31 : bg + (g >> 2);
        b = bb + (b >> 2) > 31 ? 31 : bb + (b >> 2);
        break;
    }
    return (uint32_t)r | (uint32_t)g << 5 | (uint32_t)b << 10;
}

extern const signed char jbi_dither_matrix[4][4];

#endif
