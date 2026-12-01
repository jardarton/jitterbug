/*
 * persp_exact: the integer perspective evaluator of src/raster/persp.h
 * (jbi_persp_setup, jbi_persp_row, jbi_persp_at) against an exact
 * evaluation, over the inputs the rasterisers can give it and beyond.
 *
 * The reference takes N_k and M straight from the vertices at each point
 * (no planes) in __int128, and divides them exactly to 48 fraction bits by
 * long division. persp.h states what it checks: the planes are exact; at
 * every covered end point the value before the bias is within the proved
 * bound of the exact one (q 2^-22 - t in (-(2^-22 + 2^-30), 255 * 2^-30)),
 * so no texel truncates below the exact one, and integer values come out
 * exactly; outside the triangle every result is in the vertices' range.
 * Two other forms must agree with it bit for bit: the evaluator written
 * with 64-bit words only (what a shader without 128-bit integers does;
 * also with one corrected reciprocal a point instead of a division an
 * attribute), and the barycentric form of the planes. The inputs, drawn
 * from a fixed seed: general triangles, determinant-one slivers over the
 * full spread and small multiples of them, maximal extents; depths
 * log-uniform, extreme, 16-bit, (far, far, near) and (near, near, far);
 * count 2 and 5; spans in both directions with random clip windows and
 * lengths 1, 4 and 64 at 1x, 1, 8 and 64 scaled; scales 1, 2, 3 and 8;
 * points up to 2^24 pixels away; and the thin strip outside the triangle
 * where 0 < M < 2^30, where N_k can be near 2^124 and must saturate before
 * it is shifted (the reviewers' witness first). Then the two known
 * failures of the double evaluator of 0.1, which it gets right.
 *
 *   test_persp_exact [EVALUATIONS [SEED]]
 *
 * (default 2000000 covered end points, a fixed seed; more by hand.)
 * Ported from the prototype of the design, which ran 10^7-point fuzzes of
 * the same kind. __int128, so GCC and Clang only, as raster_hires.c.
 */
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "raster/persp.h"

typedef int64_t i64;
typedef uint64_t u64;
__extension__ typedef __int128 i128;
__extension__ typedef unsigned __int128 u128;

static i128 from_jbi(jbi_i128 v)
{
    jbi_w128 w = jbi_w_words(v);
    u128 u = (u128)w.hi << 64 | w.lo;

    return u >> 127 ? -(i128)(~u) - 1 : (i128)u;
}

enum { NATTR = JBI_PERSP_ATTRS };

static long long failures, checks;

static void fail(const char *what, const char *detail)
{
    if (++failures <= 20)
        printf("FAIL %s%s%s\n", what, detail ? ": " : "", detail ? detail : "");
}

static void check(int ok, const char *what)
{
    ++checks;
    if (!ok)
        fail(what, NULL);
}

static int bitlen_u128(u128 v)
{
    int n = 0;

    while (v) {
        ++n;
        v >>= 1;
    }
    return n;
}

static int bits_abs(i128 v)
{
    return bitlen_u128(v < 0 ? (u128)0 - (u128)v : (u128)v);
}

static i64 floor_div64(i64 n, i64 d)
{
    i64 q = n / d;
    return (n % d != 0 && n < 0) ? q - 1 : q;
}

static i64 ceil_div64(i64 n, i64 d)
{
    return -floor_div64(-n, d);
}

/* ======================================================================== */
/* A triangle and its perspective attributes. */

typedef struct {
    i64 X[3], Y[3]; /* 1/256 pixel of the pass */
    int z[3];
    uint8_t pa[3][5];
    int scale;   /* 1: the 1x pass (frac 32); else scaled (frac 40) */
    int gouraud; /* count 5, else 2 */
} Tri;

static int attr(const uint8_t pa[3][5], int i, int k)
{
    return k == 0 ? 1 : pa[i][k - 1];
}

static int setup(jbi_persp *pp, const Tri *t)
{
    jbi_prim p;
    int i;

    memset(&p, 0, sizeof p);
    for (i = 0; i < 3; ++i) {
        p.u.tri.z[i] = t->z[i];
        memcpy(p.u.tri.pattr[i], t->pa[i], 5);
    }
    return jbi_persp_setup(pp, &p, t->X, t->Y, t->gouraud);
}

/* ======================================================================== */
/* The reference: N_k and M straight from the vertices, exact. */

/* Fits __int128 within 2^24 pixels of the triangle: |D_i(p)| < 2^53.6, the
   partial products under 2^70 * 2^53.6 = 2^123.6, their sum under 2^125.2. */
static i128 oracle_plane(const Tri *t, int k, i64 x, i64 y)
{
    i128 px = (i128)x * 256, py = (i128)y * 256, sum = 0;
    i128 D = (i128)(t->X[1] - t->X[0]) * (t->Y[2] - t->Y[0]) -
             (i128)(t->X[2] - t->X[0]) * (t->Y[1] - t->Y[0]);
    int i;

    for (i = 0; i < 3; ++i) {
        int j = (i + 1) % 3, l = (i + 2) % 3;
        i128 Di = (t->X[j] - px) * (t->Y[l] - py) - (t->X[l] - px) * (t->Y[j] - py);
        i128 zeta = (i128)t->z[j] * t->z[l];
        sum += zeta * attr(t->pa, i, k) * Di;
    }
    return D < 0 ? -sum : sum;
}

/* floor(N * 2^48 / M) for 0 <= N, 0 < M < 2^112, N / M < 2^14, by long
   division (the remainder times 2^12 stays under 2^124). Used at covered
   points (M < 2^111.01) and on the thin strip (M < 2^30) only. */
static i128 exact_q48(i128 N, i128 M, int *inexact)
{
    i128 q, r;
    int c;

    if (M <= 0 || N < 0 || M >= (i128)1 << 112 || N / M >= 1 << 14) {
        fail("exact_q48 outside its domain", NULL);
        *inexact = 0;
        return 0;
    }
    q = N / M;
    r = N % M;
    for (c = 0; c < 4; ++c) {
        r <<= 12;
        q = (q << 12) + r / M;
        r %= M;
    }
    *inexact = r != 0;
    return q;
}

/* The barycentric form of the planes (phase 1's smaller record):
   w_i = z_j z_l sgn(D) D_i(p) with D_i(p) in int64, M = sum w_i,
   N_k = sum a_ik w_i. */
static void bary(const Tri *t, int count, int xa, int ya, int x, int y, i128 *v)
{
    i64 D = (t->X[1] - t->X[0]) * (t->Y[2] - t->Y[0]) - (t->X[2] - t->X[0]) * (t->Y[1] - t->Y[0]);
    i64 ax = (i64)xa * 256, ay = (i64)ya * 256;
    i128 w[3];
    int i, k, sigma = D > 0 ? 1 : -1;

    for (i = 0; i < 3; ++i) {
        int j = (i + 1) % 3, l = (i + 2) % 3;
        i64 Da = (t->X[j] - ax) * (t->Y[l] - ay) - (t->X[l] - ax) * (t->Y[j] - ay);
        i64 Di = Da + 256 * ((t->Y[j] - t->Y[l]) * (i64)(x - xa) + (t->X[l] - t->X[j]) * (i64)(y - ya));
        w[i] = (i128)((i64)t->z[j] * t->z[l]) * (sigma * Di);
    }
    for (k = 0; k <= count; ++k)
        v[k] = w[0] * attr(t->pa, 0, k) + w[1] * attr(t->pa, 1, k) + w[2] * attr(t->pa, 2, k);
}

/* ======================================================================== */
/*
 * The same evaluator in 64-bit words only, as a shader without 128-bit
 * integers would have it: a 128-bit value is two uint64 words in two's
 * complement. Unsigned arithmetic wraps, so every operation is defined.
 * With Q_RFIX the quotient is one reciprocal a point and a correction.
 */
typedef struct {
    u64 lo, hi;
} w128;

static w128 w_from(jbi_i128 v)
{
    jbi_w128 w = jbi_w_words(v);
    w128 r = {w.lo, w.hi};
    return r;
}

static w128 w_add(w128 a, w128 b)
{
    w128 r;
    r.lo = a.lo + b.lo;
    r.hi = a.hi + b.hi + (r.lo < a.lo ? 1u : 0u);
    return r;
}

/* Full 64x64 -> 128 unsigned product from 32-bit halves. */
static void w_umul64(u64 a, u64 b, u64 *hi, u64 *lo)
{
    u64 a0 = a & 0xffffffffu, a1 = a >> 32, b0 = b & 0xffffffffu, b1 = b >> 32;
    u64 p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    u64 mid = (p00 >> 32) + (p01 & 0xffffffffu) + (p10 & 0xffffffffu);

    *lo = (mid << 32) | (p00 & 0xffffffffu);
    *hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
}

/* a * m for a signed 32-bit m, modulo 2^128. */
static w128 w_mul32(w128 a, int32_t m)
{
    u64 mu = (u64)(i64)m, ph, pl;
    w128 r;

    w_umul64(a.lo, mu, &ph, &pl);
    r.lo = pl;
    r.hi = ph + a.hi * mu + (m < 0 ? (u64)0 - a.lo : 0u);
    return r;
}

static int w_neg(w128 a)
{
    return (int)(a.hi >> 63);
}

static int w_zero(w128 a)
{
    return a.hi == 0 && a.lo == 0;
}

static int bitlen32(uint32_t x) /* findMSB(x) + 1 */
{
    return x ? 32 - __builtin_clz(x) : 0;
}

static int bitlen64(u64 x)
{
    uint32_t h = (uint32_t)(x >> 32);
    return h ? 32 + bitlen32(h) : bitlen32((uint32_t)x);
}

static int w_bitlen(w128 a) /* a >= 0 */
{
    return a.hi ? 64 + bitlen64(a.hi) : bitlen64(a.lo);
}

static w128 w_shr(w128 a, int s) /* a >= 0, 0 <= s <= 127 */
{
    w128 r;

    if (s == 0)
        return a;
    if (s < 64) {
        r.lo = (a.lo >> s) | (a.hi << (64 - s));
        r.hi = a.hi >> s;
    } else {
        r.lo = a.hi >> (s - 64);
        r.hi = 0;
    }
    return r;
}

enum { Q_DIV, Q_RFIX };

/* floor(n * r / 2^40) for n < 2^40, r <= 2^32, in 64-bit products:
   n = nh 2^20 + nl, so n r / 2^40 = (nh r + nl r / 2^20) / 2^20, and the
   inner floor does not change the outer one. Both products < 2^52. */
static u64 mulshr40(u64 n, u64 r)
{
    u64 nh = n >> 20, nl = n & 0xfffffu;
    return (nh * r + ((nl * r) >> 20)) >> 20;
}

/* The attributes at (x, y), as jbi_persp_at, from pp's planes in words. */
static void words_at(const jbi_persp *pp, int y, int x, int frac, i64 bias, long long *out,
                     int mode)
{
    w128 v[NATTR + 1], M;
    u64 Mp = 0, r = 0;
    int k, s = 0, mpos;

    /* (M is computed outside the loop only so that compilers see it is
       always set.) */
    M = w_add(w_add(w_from(pp->a[0]), w_mul32(w_from(pp->gy[0]), y - pp->ya)),
              w_mul32(w_from(pp->gx[0]), x - pp->xa));
    for (k = 1; k <= pp->count; ++k) {
        w128 row = w_add(w_from(pp->a[k]), w_mul32(w_from(pp->gy[k]), y - pp->ya));
        v[k] = w_add(row, w_mul32(w_from(pp->gx[k]), x - pp->xa));
    }
    mpos = !w_neg(M) && !w_zero(M);
    if (mpos) {
        s = w_bitlen(M) - 31;
        Mp = s >= 0 ? w_shr(M, s).lo : M.lo << -s; /* [2^30, 2^31) */
        r = ((u64)1 << 62) / Mp;                   /* (2^31, 2^32] */
    }
    for (k = 0; k < pp->count; ++k) {
        w128 N = v[k + 1];
        i64 val, lo = (i64)pp->lo[k] << frac, hi = (i64)pp->hi[k] << frac;
        u64 q = 0;
        int sat = 0;

        if (mpos && !w_neg(N) && !w_zero(N)) {
            u64 Np;
            if (s >= 0) {
                w128 t = w_shr(N, s);
                sat = t.hi != 0 || t.lo >= (u64)1 << 40;
                Np = t.lo;
            } else {
                sat = N.hi != 0 || N.lo >= (u64)1 << (40 + s);
                Np = sat ? 0 : N.lo << -s;
            }
            if (!sat) {
                if (mode == Q_DIV) {
                    q = (Np << 22) / Mp;
                } else {
                    q = mulshr40(Np, r);
                    if ((Np << 22) - q * Mp >= Mp)
                        ++q;
                }
            }
        }
        val = sat ? hi : (i64)(q << (frac - 22)) + bias;
        out[k] = val < lo ? lo : val > hi ? hi : val;
    }
}

/* ======================================================================== */
/* The checks at one point. */

static struct {
    long long tris, slivers, count2, evals, aevals, out_evals, out_nonpos;
    long long int_exact, strip_tris, strip_pts, strip_wrap;
    i128 err_lo, err_hi; /* q 2^-22 - exact, in 2^-48, at covered points */
    int strip_smin, strip_nbits;
} st;

/* The planes at (x, y) against the reference and the barycentric form,
   and the words' evaluator against jbi_persp_at. */
static void check_point(const jbi_persp *pp, const Tri *t, const jbi_i128 *row, int x, int y,
                        int frac, const long long *out)
{
    i128 bv[NATTR + 1];
    long long o[NATTR];
    size_t n = (size_t)pp->count * sizeof o[0];
    int k, plane_ok = 1, bary_ok = 1;
    i64 bias = (i64)1 << (frac - 16);

    bary(t, pp->count, pp->xa, pp->ya, x, y, bv);
    for (k = 0; k <= pp->count; ++k) {
        i128 v = from_jbi(row[k]) + from_jbi(pp->gx[k]) * (x - pp->xa);
        plane_ok &= v == oracle_plane(t, k, x, y);
        bary_ok &= v == bv[k];
    }
    check(plane_ok, "plane values equal the reference's");
    check(bary_ok, "plane values equal the barycentric form's");
    words_at(pp, y, x, frac, bias, o, Q_DIV);
    check(memcmp(o, out, n) == 0, "64-bit words evaluator equals jbi_persp_at");
    words_at(pp, y, x, frac, bias, o, Q_RFIX);
    check(memcmp(o, out, n) == 0, "corrected reciprocal equals jbi_persp_at");
}

/* A covered end point: everything of check_point, then the value against
   the exact one. */
static void eval_point(const jbi_persp *pp, const Tri *t, const jbi_i128 *row, int x, int y,
                       long long *out)
{
    int frac = t->scale == 1 ? 32 : 40, k;
    i64 bias = (i64)1 << (frac - 16);
    i128 M = oracle_plane(t, 0, x, y);
    jbi_persp wide = *pp;
    long long qw[NATTR];
    char buf[160];

    jbi_persp_at(pp, row, x, frac, bias, out);
    check_point(pp, t, row, x, y, frac, out);
    /* The quotient before the bias: with no bias and the range widened to
       [0, 511], the output is q << (frac - 22) itself (t <= 255 here). */
    for (k = 0; k < pp->count; ++k) {
        wide.lo[k] = 0;
        wide.hi[k] = 511;
    }
    jbi_persp_at(&wide, row, x, frac, 0, qw);
    st.evals++;
    check(M > 0, "M > 0 at a covered point");
    for (k = 0; k < pp->count && M > 0; ++k) {
        i128 N = oracle_plane(t, k + 1, x, y), q48, err;
        long long q = qw[k] >> (frac - 22);
        int inexact;

        st.aevals++;
        check(N >= 0, "N >= 0 at a covered point");
        check(qw[k] < 511ll << frac, "no saturation at a covered point");
        q48 = exact_q48(N, M, &inexact); /* the exact value is in [q48, q48 + 1) 2^-48 */
        err = ((i128)q << 26) - q48;      /* the true error is in (err - 1, err] */
        if (err < st.err_lo)
            st.err_lo = err;
        if (err > st.err_hi)
            st.err_hi = err;
        ++checks;
        if (!(err <= (i128)255 << 18 && err > -(((i128)1 << 26) + ((i128)1 << 18)))) {
            snprintf(buf, sizeof buf, "error %.3g at (%d, %d), attribute %d",
                     (double)err / 281474976710656.0, x, y, k);
            fail("within the bound", buf);
        }
        check((out[k] >> frac) >= (long long)(q48 >> 48), "no texel below the exact one");
        if (!inexact && (q48 & (((i128)1 << 48) - 1)) == 0) {
            st.int_exact++;
            check((i128)q == (q48 >> 48) << 22, "integer values exact");
        }
    }
}

/* persp_span's segments on row y, [xl, xr). */
static void run_span(const jbi_persp *pp, const Tri *t, const jbi_i128 *row, int y, int xl, int xr,
                     int len)
{
    long long a[NATTR];
    int x0, x1, e;

    eval_point(pp, t, row, xl, y, a);
    for (x0 = xl; x0 < xr; x0 = x1) {
        x1 = xr - x0 > len ? x0 + len : xr;
        e = x1 < xr ? x1 : xr - 1;
        if (e > x0)
            eval_point(pp, t, row, e, y, a);
    }
}

/* First column at or right of edge a-b on row y (raster_hires.c hedge;
   raster.c edge_x is the same with X = 256 x). */
static i64 hedge(i64 xa, i64 ya, i64 xb, i64 yb, i64 yq)
{
    i64 dy = yb - ya;
    return ceil_div64(xa * dy + (yq - ya) * (xb - xa), dy * 256);
}

/* ======================================================================== */
/* Random inputs. */

static u64 rng_s = 0x1234567ull;

static u64 rnd(void)
{
    rng_s ^= rng_s << 13;
    rng_s ^= rng_s >> 7;
    rng_s ^= rng_s << 17;
    return rng_s;
}

static i64 rr(i64 lo, i64 hi) /* [lo, hi] */
{
    return lo + (i64)(rnd() % (u64)(hi - lo + 1));
}

static int too_far(const int *vx, const int *vy, int a, int b)
{
    int dx = vx[a] - vx[b], dy = vy[a] - vy[b];
    return dx > 1023 || dx < -1023 || dy > 511 || dy < -511;
}

static i64 egcd(i64 a, i64 b, i64 *x, i64 *y)
{
    if (b == 0) {
        *x = a >= 0 ? 1 : -1;
        *y = 0;
        return a >= 0 ? a : -a;
    } else {
        i64 x1, y1, g = egcd(b, a % b, &x1, &y1);
        *x = y1;
        *y = x1 - (a / b) * y1;
        return g;
    }
}

static int pick_depth(int mode)
{
    static const int ext[] = {1, 2, 3, 255, 65535, 65536, 1 << 30, INT_MAX - 1, INT_MAX};

    switch (mode) {
    case 0: /* log-uniform over 1..2^31-1 */
    {
        double e = (double)(rnd() % 1000000) / 1000000.0 * 31.0;
        double z = floor(pow(2.0, e));
        return z < 1 ? 1 : z > INT_MAX ? INT_MAX : (int)z;
    }
    case 1:
        return ext[rnd() % (sizeof ext / sizeof ext[0])];
    case 2: /* GTE 16-bit */
        return (int)rr(1, 65535);
    default:
        return (int)rr(1, INT_MAX);
    }
}

/* The 1x position of a precise coordinate q (1/256): an integer within
   288/256 of it in -2048..2046, the one nearest `near` or (half the time)
   any; 0 if none. */
static int pick_v(i64 q, i64 near, int *v)
{
    i64 lo = ceil_div64(q - 288, 256), hi = floor_div64(q + 288, 256);

    if (lo < -2048)
        lo = -2048;
    if (hi > 2046)
        hi = 2046;
    if (lo > hi)
        return 0;
    *v = (int)((rnd() & 1) ? rr(lo, hi) : near < lo ? lo : near > hi ? hi : near);
    return 1;
}

#define QMIN (-2048 * 256 - 288)
#define QMAX (2046 * 256 + 288)

/* Precise coordinates qx, qy to a triangle at scale n (positions, 1x
   positions within the slack, too_far). */
static int finish_tri(Tri *t, int scale, const i64 *qx, const i64 *qy)
{
    int vx[3], vy[3], i;

    for (i = 0; i < 3; ++i)
        if (!pick_v(qx[i], i ? vx[0] : rr(-2048, 2046), &vx[i]) ||
            !pick_v(qy[i], i ? vy[0] : rr(-2048, 2046), &vy[i]))
            return 0;
    if (too_far(vx, vy, 0, 1) || too_far(vx, vy, 1, 2) || too_far(vx, vy, 2, 0))
        return 0;
    for (i = 0; i < 3; ++i) {
        t->X[i] = qx[i] * scale;
        t->Y[i] = qy[i] * scale;
    }
    t->scale = scale;
    return (t->X[1] - t->X[0]) * (t->Y[2] - t->Y[0]) - (t->X[2] - t->X[0]) * (t->Y[1] - t->Y[0]) != 0;
}

/*
 * A triangle the rasteriser accepts: integer vertices in -2048..2046, at
 * most 1023 apart in x and 511 in y; scaled: precise positions within 288
 * (1/256) of them, times the scale. kind 0 general, 1 determinant-one
 * sliver, 2 small area, 3 maximal extent.
 */
static int make_tri(Tri *t, int scale, int kind)
{
    int vx[3], vy[3], i, tries;
    i64 qx[3], qy[3];

    for (tries = 0; tries < 1000; ++tries) {
        int ok = 1;
        if (kind == 1 || kind == 2) {
            /* q1 - q0 = (a, b) primitive; q2 - q0 = (c, d) + m (a, b) with
               a d - b c = +-1 (or a small multiple for kind 2), in pixels
               at 1x and in 1/256 pixels scaled, over the full spread
               (1023 * 256 + 576, 511 * 256 + 576) */
            i64 ax = scale == 1 ? 1023 : 262464, ay = scale == 1 ? 511 : 131392;
            i64 a = rr(-ax, ax), b = rr(-ay, ay), cx, cy, g, m, f, ox, oy;
            i64 x0 = scale == 1 ? rr(-2048, 2046) : rr(QMIN, QMAX);
            i64 y0 = scale == 1 ? rr(-2048, 2046) : rr(QMIN, QMAX);

            g = egcd(a, b, &cy, &cx); /* a cy + b cx = g, so a cy - b (-cx) = g */
            if (g != 1)
                continue;
            cx = -cx;
            f = kind == 2 ? rr(1, 64) : 1;
            if (rnd() & 1)
                f = -f;
            m = rr(-2, 2) == 0 ? 0 : rr(-(1 << 20), 1 << 20);
            ox = cx * f + m * a;
            oy = cy * f + m * b;
            /* slide the third vertex along the edge, towards the segment */
            if (a != 0 || b != 0) {
                double tt = -((double)ox * a + (double)oy * b) / ((double)a * a + (double)b * b);
                i64 n2 = (i64)floor(tt * (double)rr(0, 1000) / 1000.0);
                ox += n2 * a;
                oy += n2 * b;
            }
            qx[0] = x0;
            qy[0] = y0;
            qx[1] = x0 + a;
            qy[1] = y0 + b;
            qx[2] = x0 + ox;
            qy[2] = y0 + oy;
            if (scale == 1) {
                for (i = 0; i < 3; ++i) {
                    if (qx[i] < -2048 || qx[i] > 2046 || qy[i] < -2048 || qy[i] > 2046)
                        ok = 0;
                    vx[i] = (int)qx[i];
                    vy[i] = (int)qy[i];
                }
            } else {
                for (i = 0; i < 3; ++i)
                    if (qx[i] < QMIN || qx[i] > QMAX || qy[i] < QMIN || qy[i] > QMAX)
                        ok = 0;
                if (ok && finish_tri(t, scale, qx, qy))
                    return 1;
                continue;
            }
        } else {
            int w = kind == 3 ? 1023 : (int)rr(1, 1023), h = kind == 3 ? 511 : (int)rr(1, 511);
            vx[0] = (int)rr(-2048, 2046);
            vy[0] = (int)rr(-2048, 2046);
            for (i = 1; i < 3; ++i) {
                vx[i] = vx[0] + (int)rr(-w, w);
                vy[i] = vy[0] + (int)rr(-h, h);
            }
            if (kind == 3) { /* corners of the largest box */
                vx[1] = vx[0] + ((rnd() & 1) ? 1023 : -1023);
                vy[1] = vy[0];
                vx[2] = vx[0] + (int)rr(-1023, 1023);
                vy[2] = vy[0] + ((rnd() & 1) ? 511 : -511);
                if (too_far(vx, vy, 1, 2))
                    vx[2] = (vx[0] + vx[1]) / 2;
            }
            for (i = 0; i < 3; ++i) {
                if (vx[i] < -2048 || vx[i] > 2046 || vy[i] < -2048 || vy[i] > 2046)
                    ok = 0;
                if (scale == 1) {
                    qx[i] = vx[i];
                    qy[i] = vy[i];
                } else {
                    int sl = kind == 3 ? 288 : (int)rr(0, 288);
                    qx[i] = (i64)vx[i] * 256 + ((rnd() & 1) ? sl : -sl);
                    qy[i] = (i64)vy[i] * 256 + ((rnd() & 1) ? sl : -sl);
                    if (rnd() % 4 == 0) { /* any slack */
                        qx[i] = (i64)vx[i] * 256 + rr(-288, 288);
                        qy[i] = (i64)vy[i] * 256 + rr(-288, 288);
                    }
                }
            }
        }
        if (!ok || too_far(vx, vy, 0, 1) || too_far(vx, vy, 1, 2) || too_far(vx, vy, 2, 0))
            continue;
        for (i = 0; i < 3; ++i) {
            t->X[i] = scale == 1 ? qx[i] * 256 : qx[i] * scale;
            t->Y[i] = scale == 1 ? qy[i] * 256 : qy[i] * scale;
        }
        t->scale = scale;
        if ((t->X[1] - t->X[0]) * (t->Y[2] - t->Y[0]) - (t->X[2] - t->X[0]) * (t->Y[1] - t->Y[0]) == 0)
            continue;
        return 1;
    }
    return 0;
}

static void fill_attrs_depths(Tri *t)
{
    int i, k, amode = (int)(rnd() % 4), zmode = (int)(rnd() % 8);

    for (i = 0; i < 3; ++i)
        for (k = 0; k < 5; ++k)
            t->pa[i][k] = amode == 0 ? (uint8_t)((rnd() & 1) ? 255 : 0)
                        : amode == 1 && i > 0 ? t->pa[0][k] /* all equal */
                                              : (uint8_t)rr(0, 255);
    t->gouraud = (int)(rnd() & 1); /* count 5 or 2 */
    for (i = 0; i < 3; ++i)
        t->z[i] = pick_depth(zmode < 4 ? zmode : 1);
    if (zmode == 4) { /* (far, far, near): two far, one at 1 */
        int far = rnd() & 1 ? INT_MAX : (int)rr(1, INT_MAX);
        int j = (int)(rnd() % 3);
        for (i = 0; i < 3; ++i)
            t->z[i] = i == j ? 1 : far;
    } else if (zmode == 5 && (rnd() & 1)) {
        t->z[1] = t->z[2] = t->z[0];
    } else if (zmode == 6) { /* (near, near, far) */
        int far = rnd() & 1 ? INT_MAX : (int)rr(1 << 20, INT_MAX);
        int near = rnd() & 1 ? 1 : (int)rr(1, 255);
        int j = (int)(rnd() % 3);
        for (i = 0; i < 3; ++i)
            t->z[i] = i == j ? far : (rnd() % 4 == 0 ? (int)rr(1, 255) : near);
    } else if (zmode == 7) { /* an ordinary scene: 16-bit, ratio <= 8 */
        int z0 = (int)rr(64, 8000);
        for (i = 0; i < 3; ++i)
            t->z[i] = (int)rr(z0, 8 * z0);
    }
}

/* kappa = (zmax / zmin) L^2 / |D|: slivers, where planes rounded from
   double broke down, have kappa >= 2^20 (counted, for the summary). */
static int sliver(const Tri *t)
{
    double L2 = 0, D, zmin = t->z[0], zmax = t->z[0];
    int i;

    for (i = 0; i < 3; ++i) {
        int j = (i + 1) % 3;
        double dx = (double)(t->X[j] - t->X[i]), dy = (double)(t->Y[j] - t->Y[i]);
        if (dx * dx + dy * dy > L2)
            L2 = dx * dx + dy * dy;
        if (t->z[i] < zmin)
            zmin = t->z[i];
        if (t->z[i] > zmax)
            zmax = t->z[i];
    }
    D = fabs((double)((t->X[1] - t->X[0]) * (t->Y[2] - t->Y[0]) -
                      (t->X[2] - t->X[0]) * (t->Y[1] - t->Y[0])));
    return zmax / zmin * L2 / D >= 1048576.0;
}

/* Draw the triangle's rows (a sample of them) at the given span lengths,
   then evaluate it outside. */
static void draw(const Tri *t, const int *lens, int nlens, int maxrows)
{
    jbi_persp pp;
    jbi_i128 row[NATTR + 1];
    int top = 0, mid = 1, bot = 2, tmp, y, y0, y1, nrows, r, li, frac = t->scale == 1 ? 32 : 40;
    i64 cross;

    check(setup(&pp, t), "setup of a non-degenerate triangle");
    st.tris++;
    st.slivers += sliver(t);
    st.count2 += !t->gouraud;
    if (t->Y[mid] < t->Y[top]) {
        tmp = top;
        top = mid;
        mid = tmp;
    }
    if (t->Y[bot] < t->Y[top]) {
        tmp = top;
        top = bot;
        bot = tmp;
    }
    if (t->Y[bot] < t->Y[mid]) {
        tmp = mid;
        mid = bot;
        bot = tmp;
    }
    if (t->Y[top] == t->Y[bot])
        return;
    cross = (t->X[mid] - t->X[top]) * (t->Y[bot] - t->Y[top]) -
            (t->X[bot] - t->X[top]) * (t->Y[mid] - t->Y[top]);
    y0 = (int)ceil_div64(t->Y[top], 256);
    y1 = (int)ceil_div64(t->Y[bot], 256);
    nrows = y1 - y0;
    for (r = 0; r < maxrows && r < nrows; ++r) {
        i64 yq, xl, xr;

        y = r == 0 ? y0 : r == 1 ? y1 - 1 : (int)rr(y0, y1 - 1);
        if (nrows <= maxrows)
            y = y0 + r;
        yq = (i64)y * 256;
        xl = hedge(t->X[top], t->Y[top], t->X[bot], t->Y[bot], yq);
        xr = yq < t->Y[mid] ? hedge(t->X[top], t->Y[top], t->X[mid], t->Y[mid], yq)
                            : hedge(t->X[mid], t->Y[mid], t->X[bot], t->Y[bot], yq);
        if (cross < 0) {
            i64 s = xl;
            xl = xr;
            xr = s;
        }
        /* a clip window on some rows: clipped starts and ends */
        if (rnd() % 4 == 1 && xr - xl > 2) {
            i64 cx0 = rr(xl, xr - 1), cx1 = rr(cx0 + 1, xr);
            xl = cx0;
            xr = cx1;
        }
        if (xl >= xr)
            continue;
        jbi_persp_row(&pp, y, row);
        for (li = 0; li < nlens; ++li) {
            /* every-pixel spans on a window of the row (as a clip would) */
            i64 l = xl, rgt = xr;
            if (lens[li] == 1 && rgt - l > 256) {
                l = rr(xl, xr - 256);
                rgt = l + 256;
            }
            run_span(&pp, t, row, y, (int)l, (int)rgt, lens[li]);
        }
    }
    /* out of the triangle: anywhere within 2^16 pixels of the anchor, and
       some within 2^24, and the corner at 2^24 */
    for (r = 0; r < 16; ++r) {
        int lim = r < 12 ? (1 << 16) : (1 << 24), k, ok = 1;
        int x = pp.xa + (int)rr(-lim, lim), yy = pp.ya + (int)rr(-lim, lim);
        long long out[NATTR];
        i64 bias = (i64)1 << (frac - 16);

        if (r == 12) {
            x = pp.xa + lim;
            yy = pp.ya - lim;
        }
        jbi_persp_row(&pp, yy, row);
        jbi_persp_at(&pp, row, x, frac, bias, out);
        check_point(&pp, t, row, x, yy, frac, out);
        st.out_evals++;
        st.out_nonpos += oracle_plane(t, 0, x, yy) <= 0;
        for (k = 0; k < pp.count; ++k)
            ok &= out[k] >= (long long)pp.lo[k] << frac && out[k] <= (long long)pp.hi[k] << frac;
        check(ok, "out of the triangle, within the vertices' range");
    }
}

/* ======================================================================== */
/* The thin strip 0 < M < 2^30 outside the triangle, where s < 0 and N can
   be near 2^124: the saturation test must come before the left shift. */

static void strip_point(const jbi_persp *pp, const Tri *t, int x, int y, long long *on)
{
    int frac = t->scale == 1 ? 32 : 40, k, s;
    i64 bias = (i64)1 << (frac - 16);
    jbi_i128 row[NATTR + 1];
    i128 M;
    char buf[160];

    jbi_persp_row(pp, y, row);
    jbi_persp_at(pp, row, x, frac, bias, on);
    check_point(pp, t, row, x, y, frac, on);
    M = oracle_plane(t, 0, x, y);
    if (M <= 0 || M >= (i128)1 << 30) {
        fail("strip point not on the strip", NULL);
        return;
    }
    s = bitlen_u128((u128)M) - 31;
    if (s < st.strip_smin)
        st.strip_smin = s;
    st.strip_pts++;
    for (k = 0; k < pp->count; ++k) {
        i128 N = oracle_plane(t, k + 1, x, y), lo = (i128)pp->lo[k] << frac;
        i128 hi = (i128)pp->hi[k] << frac, ideal;
        int nb = bits_abs(N);

        if (N > 0 && nb > st.strip_nbits)
            st.strip_nbits = nb;
        if (N > 0 && nb - s > 64)
            st.strip_wrap++; /* shifting N's low word first would lose bits */
        if (N <= 0) {
            ideal = bias;
        } else if (N >= (i128)256 * M) { /* t >= 256 > hi */
            ideal = hi;
        } else {
            int inexact;
            ideal = (exact_q48(N, M, &inexact) >> (48 - frac)) + bias;
        }
        ideal = ideal < lo ? lo : ideal > hi ? hi : ideal;
        ++checks;
        if (on[k] - ideal >= (i128)1 << (frac - 21) || ideal - on[k] >= (i128)1 << (frac - 21)) {
            snprintf(buf, sizeof buf, "(%d, %d) attribute %d: %lld, exact %.10f", x, y, k, on[k],
                     (double)ideal / (double)(1ll << frac));
            fail("strip value within the bound", buf);
        }
    }
}

/* Rows of the overflow domain where M has a point in (0, 2^30): with G the
   step in x, the first x past M's zero has M in [1, |G|]. */
static void strip_search(const Tri *t, int rows)
{
    jbi_persp pp;
    int r, ylo, yhi;
    i128 G, A, Gy, aG, lo, hi, a, b;
    long long on[NATTR];

    if (!setup(&pp, t))
        return;
    st.strip_tris++;
    G = from_jbi(pp.gx[0]);
    /* rows where x's solution is inside the domain: |1 - A - Gy dy| <= |G| 2^24 */
    A = from_jbi(pp.a[0]);
    Gy = from_jbi(pp.gy[0]);
    aG = G < 0 ? -G : G;
    if (Gy == 0)
        return;
    a = 1 - A - aG * (1 << 24);
    b = 1 - A + aG * (1 << 24);
    if (Gy < 0) {
        i128 tmp = -a;
        a = -b;
        b = tmp;
        Gy = -Gy;
    }
    lo = a / Gy + (a % Gy > 0); /* ceil(a / Gy) */
    hi = b / Gy - (b % Gy < 0); /* floor(b / Gy) */
    if (lo < -(1 << 24))
        lo = -(1 << 24);
    if (hi > (1 << 24))
        hi = 1 << 24;
    if (lo > hi)
        return;
    ylo = (int)lo;
    yhi = (int)hi;
    for (r = 0; r < rows; ++r) {
        int y = pp.ya + (int)rr(ylo, yhi);
        jbi_i128 row[NATTR + 1];
        i128 R0, off, M;

        jbi_persp_row(&pp, y, row);
        R0 = from_jbi(row[0]);
        if (G == 0) {
            if (R0 <= 0 || R0 >= (i128)1 << 30)
                continue;
            off = rr(-(1 << 24), 1 << 24);
        } else if (G > 0) {
            i128 n = 1 - R0; /* off = ceil(n / G) */
            off = n / G + (n % G > 0);
        } else {
            i128 n = R0 - 1, d = -G; /* off = floor(n / d) */
            off = n / d - (n % d < 0);
        }
        if (off < -(1 << 24) || off > (1 << 24))
            continue;
        M = R0 + G * off;
        if (M <= 0 || M >= (i128)1 << 30)
            continue;
        strip_point(&pp, t, pp.xa + (int)off, y, on);
    }
}

/* Thin triangles nearly flat in y (small W step in x) with large, nearly
   equal depths: M's lattice then has points in (0, 2^30) far out. */
static int make_strip_tri(Tri *t)
{
    static const int scales[] = {1, 2, 3, 8};
    int tries, i, k;

    for (tries = 0; tries < 1000; ++tries) {
        int scale = scales[rnd() % 4];
        i64 qx[3], qy[3];
        i64 Z = rnd() & 1 ? INT_MAX - 8 : rr(1 << 16, INT_MAX - 8);

        qx[0] = rr(QMIN, QMAX);
        qy[0] = rr(QMIN, QMAX);
        for (i = 1; i < 3; ++i) {
            qx[i] = qx[0] + rr(-262464, 262464);
            qy[i] = qy[0] + (scale == 1 ? 256 * rr(-1, 1) : rr(-2, 2));
            if (qx[i] < QMIN || qx[i] > QMAX || qy[i] < QMIN || qy[i] > QMAX)
                qx[i] = qx[0];
        }
        if (scale == 1) {
            int vx[3], vy[3];
            for (i = 0; i < 3; ++i) {
                vx[i] = (int)floor_div64(qx[i], 256);
                vy[i] = (int)floor_div64(qy[i], 256);
                t->X[i] = (i64)vx[i] * 256;
                t->Y[i] = (i64)vy[i] * 256;
            }
            if (too_far(vx, vy, 0, 1) || too_far(vx, vy, 1, 2) || too_far(vx, vy, 2, 0))
                continue;
            t->scale = 1;
            if ((t->X[1] - t->X[0]) * (t->Y[2] - t->Y[0]) - (t->X[2] - t->X[0]) * (t->Y[1] - t->Y[0]) == 0)
                continue;
        } else if (!finish_tri(t, scale, qx, qy)) {
            continue;
        }
        for (i = 0; i < 3; ++i) {
            t->z[i] = (int)(Z + rr(-2, 2));
            for (k = 0; k < 5; ++k)
                t->pa[i][k] = (uint8_t)rr(0, 255);
        }
        t->gouraud = (int)(rnd() & 1);
        return 1;
    }
    return 0;
}

static void strip_tests(int ntris, int rows)
{
    Tri t;
    jbi_persp pp;
    long long on[NATTR];
    int i;

    /* The reviewers' witness: scale 2, q (0,0) (262144,0) (0,1), z
       (2147483520, 2147483522, 2147483521), u (0, 0, 255), point (1024,
       16777215), out of the triangle (one pixel past too_far, which does not
       matter there), where M = 2^20 and N_u has 121 bits: u saturates. */
    memset(&t, 0, sizeof t);
    t.scale = 2;
    t.X[0] = 0, t.Y[0] = 0, t.X[1] = 262144 * 2, t.Y[1] = 0, t.X[2] = 0, t.Y[2] = 2;
    t.z[0] = 2147483520, t.z[1] = 2147483522, t.z[2] = 2147483521;
    t.pa[2][0] = 255;
    setup(&pp, &t);
    check(oracle_plane(&t, 0, 1024, 16777215) == (i128)1 << 20, "witness: M = 2^20");
    check(bits_abs(oracle_plane(&t, 1, 1024, 16777215)) == 121, "witness: N has 121 bits");
    strip_point(&pp, &t, 1024, 16777215, on);
    check(on[0] == 255ll << 40, "witness: u saturates to 255");
    check(on[1] == 0, "witness: v is 0");

    /* The witness saturates even if the low word is shifted before the
       test (what is left of it is still over 2^40), so a plane set by hand
       that does not: M = 2^20 (s = -10) and N_u = 2^80, whose low word is
       0. The value is 2^60, so u is 255; shifting first would give the
       bias alone. */
    memset(&pp, 0, sizeof pp);
    pp.a[0] = jbi_w_shl(jbi_w_from64(1), 20);
    pp.a[1] = jbi_w_shl(jbi_w_from64(1), 80);
    pp.count = 2;
    pp.hi[0] = 255;
    for (i = 0; i < 2; ++i) {
        int frac = i ? 40 : 32;
        long long o[NATTR];
        jbi_i128 row[NATTR + 1];

        jbi_persp_row(&pp, 0, row);
        jbi_persp_at(&pp, row, 0, frac, (i64)1 << (frac - 16), on);
        check(on[0] == 255ll << frac, "N_k = 2^80 over M = 2^20 saturates to 255");
        check(on[1] == 0, "N_k = 0 over M = 2^20 is 0");
        words_at(&pp, 0, 0, frac, (i64)1 << (frac - 16), o, Q_DIV);
        check(memcmp(o, on, 2 * sizeof o[0]) == 0, "64-bit words agree at N_k = 2^80");
    }
    for (i = 0; i < ntris; ++i)
        if (make_strip_tri(&t))
            strip_search(&t, rows);
}

/* ======================================================================== */
/* The two known failures of the double evaluator of 0.1. */

static void counterexamples(void)
{
    static const int scales[] = {2, 3, 4, 8};
    jbi_persp pp;
    jbi_i128 row[NATTR + 1];
    long long out[NATTR];
    Tri t;
    int i, n;

    /* At 1x, pixel (132, 126) has the exact value 121, which the double
       code gave as 121 - 2^-16, using up the whole bias. */
    memset(&t, 0, sizeof t);
    t.scale = 1;
    t.X[0] = 0, t.Y[0] = 0, t.X[1] = 242 * 256, t.Y[1] = 231 * 256, t.X[2] = 583 * 256, t.Y[2] = 0;
    t.z[0] = INT_MAX, t.z[1] = INT_MAX, t.z[2] = 1;
    t.pa[0][0] = 1, t.pa[1][0] = 221, t.pa[2][0] = 204;
    check(oracle_plane(&t, 1, 132, 126) == 121 * oracle_plane(&t, 0, 132, 126),
          "counterexample 1: the exact value is 121");
    setup(&pp, &t);
    jbi_persp_row(&pp, 126, row);
    jbi_persp_at(&pp, row, 132, 32, (i64)1 << 16, out);
    check(out[0] == (121ll << 32) + 65536, "counterexample 1: 121 + 2^-16");
    eval_point(&pp, &t, row, 132, 126, out);

    /* Scaled, the middle vertex is covered and its exact value is 255; the
       double code got W = 0 there and gave texel 0. */
    for (i = 0; i < 4; ++i) {
        int xs, ys, top = 0, mid = 1, bot = 2;
        i64 yq, xl, xr;

        n = scales[i];
        xs = 1000 * n;
        ys = 491 * n;
        memset(&t, 0, sizeof t);
        t.scale = n;
        t.X[0] = 6001ll * n, t.Y[0] = 696ll * n;
        t.X[1] = 256000ll * n, t.Y[1] = 125696ll * n;
        t.X[2] = 256002ll * n, t.Y[2] = 125697ll * n;
        t.z[0] = 1, t.z[1] = INT_MAX, t.z[2] = 1;
        t.pa[1][0] = 255;
        yq = (i64)ys * 256;
        xl = hedge(t.X[top], t.Y[top], t.X[bot], t.Y[bot], yq);
        xr = yq < t.Y[mid] ? hedge(t.X[top], t.Y[top], t.X[mid], t.Y[mid], yq)
                           : hedge(t.X[mid], t.Y[mid], t.X[bot], t.Y[bot], yq);
        if (xl > xr) {
            i64 s = xl;
            xl = xr;
            xr = s;
        }
        check(xs >= xl && xs < xr, "counterexample 2: the vertex is covered");
        setup(&pp, &t);
        jbi_persp_row(&pp, ys, row);
        jbi_persp_at(&pp, row, xs, 40, (i64)1 << 24, out);
        check(out[0] == 255ll << 40, "counterexample 2: 255");
        eval_point(&pp, &t, row, xs, ys, out);
    }
}

static double l2(i128 v) /* log2 |v| of an error in 2^-48 */
{
    double d = (double)(v < 0 ? -v : v);
    return d == 0 ? -INFINITY : log2(d) - 48;
}

int main(int argc, char **argv)
{
    static const int scales[] = {1, 2, 3, 8};
    static const int lens1x[] = {1, 4, 64}, lensh[] = {1, 8, 64};
    long long target = argc > 1 ? atoll(argv[1]) : 2000000;

    if (argc > 2)
        rng_s = strtoull(argv[2], NULL, 0);
    st.err_lo = (i128)1 << 100;
    st.err_hi = -((i128)1 << 100);
    st.strip_smin = 1000;

    counterexamples();
    strip_tests((int)(target / 2000), 8192);
    while (st.evals < target) {
        Tri t;
        int scale = scales[rnd() % 4], kind = (int)(rnd() % 8);

        kind = kind < 3 ? 0 : kind < 6 ? 1 : kind == 6 ? 2 : 3;
        if (!make_tri(&t, scale, kind))
            continue;
        fill_attrs_depths(&t);
        draw(&t, scale == 1 ? lens1x : lensh, 3, kind == 1 ? 8 : 3);
    }

    /* The inputs must have reached what they are for. */
    check(st.slivers > 0 && st.count2 > 0 && st.count2 < st.tris, "slivers, count 2 and 5 drawn");
    check(st.int_exact > 0, "integer values met");
    check(st.out_nonpos > 0, "points with M <= 0 met");
    check(st.strip_wrap > 0, "strip values that need saturating before the shift met");

    printf("persp_exact: %lld triangles (%lld slivers, %lld with count 2), %lld covered end "
           "points, %lld values (%lld integers); error %c2^%.3f..%c2^%.3f\n",
           st.tris, st.slivers, st.count2, st.evals, st.aevals, st.int_exact,
           st.err_lo < 0 ? '-' : '+', l2(st.err_lo), st.err_hi < 0 ? '-' : '+', l2(st.err_hi));
    printf("  %lld points out of the triangle (%lld with M <= 0); strip: %lld triangles, %lld "
           "points, s down to %d, N up to %d bits, %lld values that need saturating first\n",
           st.out_evals, st.out_nonpos, st.strip_tris, st.strip_pts, st.strip_smin, st.strip_nbits,
           st.strip_wrap);
    printf("persp_exact: %lld checks, %lld failures\n", checks, failures);
    return failures != 0;
}
