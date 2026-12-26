/*
 * depth_exact: depth export's integer arithmetic (src/raster/depth.h)
 * against exact references, over a seeded fuzz of the inputs the
 * rasterisers give it.
 *
 *   bits      jbi_depth_bits(v, frac) against the host's correctly rounded
 *             (float)v scaled by 2^-frac (exact in double), held to
 *             FLT_MIN..FLT_MAX: every v below 2^12 and random ones to
 *             2^63 (ties to even included), frac -160..160; and the fast
 *             form (jbi_depth_bits_fast) in its range, the same
 *   triangle  random triangles (general, slivers, the largest extents, at
 *             scales 1 to 8) with depths log-uniform in 1..2^24 - 1 and
 *             (near, near, far) and (far, far, near): at covered points
 *             the record form (jbi_depth_rec_m, a shader's) and the planes
 *             (jbi_persp_planes, soft's) give the same M, its compact
 *             form (jbi_depth_plane64) keeps the normalised value
 *             and shift, and v 2^-(22 - c)
 *             is within depth.h's bound of the exact Zc / M (evaluated in
 *             double, whose error is far smaller); equal depths whose
 *             depth / 2^c is whole give it exactly
 *   line      jbi_depth_line_at against the exact den za zb /
 *             ((den - f) zb + f za) at fractions of random lines, exactly
 *             at an end whose depth / 2^c is whole
 *
 *   test_depth_exact [POINTS [SEED]]
 */
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "raster/depth.h"

typedef int64_t i64;
typedef uint64_t u64;

static long long failures, checks;

static void fail(const char *what, const char *detail)
{
    if (++failures <= 20)
        printf("FAIL %s: %s\n", what, detail);
}

static u64 seed = 0x9e3779b97f4a7c15ull;

static u64 next(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
}

static i64 below(i64 n)
{
    return (i64)(next() % (u64)n);
}

/* Log-uniform in 1..max. */
static int32_t zq_random(int32_t max)
{
    int bits = 1 + (int)below(24);
    i64 v = (i64)(next() & ((1ull << bits) - 1)) + 1;

    return (int32_t)(v > max ? max : v);
}

static uint32_t ref_bits(u64 v, int frac)
{
    double d = (double)(float)v;
    float f;
    uint32_t b;
    int i;

    for (i = 0; i < frac; ++i)
        d *= 0.5;
    for (i = 0; i > frac; --i)
        d *= 2.0;
    if (d > (double)FLT_MAX)
        return 0x7f7fffffu;
    if (d < (double)FLT_MIN)
        return 0x00800000u;
    f = (float)d; /* exact: d is a float times a power of two, in range */
    memcpy(&b, &f, sizeof b);
    return b;
}

static void bits_test(void)
{
    char detail[160];
    int frac, k;
    u64 v;

    for (frac = -160; frac <= 160; ++frac) {
        for (v = 1; v < 4096; ++v) {
            uint32_t got = jbi_depth_bits(v, frac), want = ref_bits(v, frac);

            ++checks;
            if (got != want) {
                snprintf(detail, sizeof detail, "v %llu frac %d: 0x%08x, want 0x%08x",
                         (unsigned long long)v, frac, (unsigned)got, (unsigned)want);
                fail("bits", detail);
            }
            if (frac >= JBI_DEPTH_FAST_LO && frac <= JBI_DEPTH_FAST_HI) {
                ++checks;
                if (jbi_depth_bits_fast((uint32_t)v, frac) != want)
                    fail("bits", "fast: a small v");
            }
        }
        for (k = 0; k < 4000; ++k) {
            uint32_t got, want;

            v = next() >> (1 + below(63));
            if (k & 1) /* a tie or near one at the 24th bit */
                v = (v | 1) << below(8);
            if (v == 0)
                v = 1;
            got = jbi_depth_bits(v, frac);
            want = ref_bits(v, frac);
            ++checks;
            if (got != want) {
                snprintf(detail, sizeof detail, "v %llu frac %d: 0x%08x, want 0x%08x",
                         (unsigned long long)v, frac, (unsigned)got, (unsigned)want);
                fail("bits", detail);
            }
            /* the fast form, where it applies, the same */
            if (v < (1ull << 31) && frac >= JBI_DEPTH_FAST_LO && frac <= JBI_DEPTH_FAST_HI) {
                ++checks;
                if (jbi_depth_bits_fast((uint32_t)v, frac) != want) {
                    snprintf(detail, sizeof detail, "fast: v %llu frac %d", (unsigned long long)v,
                             frac);
                    fail("bits", detail);
                }
            }
        }
        if (frac >= JBI_DEPTH_FAST_LO && frac <= JBI_DEPTH_FAST_HI)
            for (v = 1; v < (1u << 31); v = v * 3 + 1 + (v >> 3)) {
                /* every bit length, at and around its powers of two */
                uint32_t b = (uint32_t)v, j;

                for (j = 0; j < 3; ++j) {
                    uint32_t t = b + j - 1;

                    if (t == 0 || t >= (1u << 31))
                        continue;
                    ++checks;
                    if (jbi_depth_bits_fast(t, frac) != ref_bits(t, frac)) {
                        snprintf(detail, sizeof detail, "fast: v %u frac %d", t, frac);
                        fail("bits", detail);
                    }
                }
            }
    }
}

/* ------------------------------------------------------------------------ */

static int covered(const i64 *X, const i64 *Y, i64 px, i64 py)
{
    i64 D = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]);
    int i;

    for (i = 0; i < 3; ++i) {
        int j = (i + 1) % 3, l = (i + 2) % 3;
        /* D_i(p): vertex i replaced by p */
        i64 di = (X[j] - px) * (Y[l] - py) - (X[l] - px) * (Y[j] - py);

        if ((D > 0 && di < 0) || (D < 0 && di > 0))
            return 0;
    }
    return 1;
}

static void triangle_test(long long points)
{
    char detail[200];
    long long done = 0, tries = 0;

    while (done < points && tries < points * 50) {
        int n = 1 + (int)below(8), kind = (int)below(4), i, k, c, zmin, zmax;
        i64 X[3], Y[3];
        int32_t zq[3];
        jbi_depth_rec r;
        jbi_persp pp;
        double D, zc;
        u64 plane[3];
        int compact, drop;

        ++tries;
        for (i = 0; i < 3; ++i) {
            i64 span = kind == 0 ? 64 : kind == 1 ? 1023 : 300;

            X[i] = (below(span * 256) - span * 128) * n;
            Y[i] = (below((span / 2 + 1) * 256) - span * 64) * n;
        }
        if (kind == 3) { /* a sliver: nearly collinear */
            X[2] = (X[0] + X[1]) / 2 + below(3) - 1;
            Y[2] = (Y[0] + Y[1]) / 2 + below(3) - 1;
        }
        for (i = 0; i < 3; ++i)
            zq[i] = zq_random(JBI_ZQ_MAX);
        if (below(4) == 0) {
            zq[0] = zq[1] = (int32_t)(1 + below(300));
            zq[2] = JBI_ZQ_MAX - (int32_t)below(1000);
        }
        if (below(8) == 0)
            zq[1] = zq[2] = zq[0];
        if (!jbi_depth_rec_setup(&r, X, Y, zq, 8, 8))
            continue;
        jbi_persp_planes(&pp, &r.w);
        compact = jbi_depth_plane64(&r, &pp, plane, &drop);
        zmin = zmax = zq[0];
        for (i = 1; i < 3; ++i) {
            zmin = zq[i] < zmin ? zq[i] : zmin;
            zmax = zq[i] > zmax ? zq[i] : zmax;
        }
        c = jbi_depth_shift(zmax);
        D = (double)((X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]));
        zc = fabs(D) * (double)zq[0] * (double)zq[1] * (double)zq[2];
        for (k = 0; k < 64; ++k) {
            /* a pixel of the triangle's box */
            i64 x0 = X[0] < X[1] ? X[0] : X[1], x1 = X[0] > X[1] ? X[0] : X[1];
            i64 y0 = Y[0] < Y[1] ? Y[0] : Y[1], y1 = Y[0] > Y[1] ? Y[0] : Y[1];
            jbi_i128 row[JBI_PERSP_ATTRS + 1], pt[JBI_PERSP_ATTRS + 1], m;
            i64 px, py, v;
            double t, err;

            x0 = X[2] < x0 ? X[2] : x0, x1 = X[2] > x1 ? X[2] : x1;
            y0 = Y[2] < y0 ? Y[2] : y0, y1 = Y[2] > y1 ? Y[2] : y1;
            px = jbi_w_floordiv64(x0, 256) + below((x1 - x0) / 256 + 2);
            py = jbi_w_floordiv64(y0, 256) + below((y1 - y0) / 256 + 2);
            if (!covered(X, Y, px * 256, py * 256))
                continue;
            m = jbi_depth_rec_m(&r, (int)px, (int)py);
            jbi_persp_row(&pp, (int)py, row);
            jbi_persp_point(&pp, row, (int)px, pt);
            ++checks;
            if (!jbi_w_eq(m, pt[0])) {
                snprintf(detail, sizeof detail, "record and planes differ at (%lld, %lld)",
                         (long long)px, (long long)py);
                fail("triangle", detail);
                continue;
            }
            if (compact) {
                u64 w = plane[0] + plane[1] * (u64)px + plane[2] * (u64)py;
                int bits = jbi_depth_bitlen64(w);
                int s = jbi_w_bitlen(m) - 31;
                u64 mn = s >= 0 ? jbi_w_shr_lo(m, s) : jbi_w_lo(m) << -s;

                ++checks;
                if (bits < 40 || bits - 31 + drop != s || w >> (bits - 31) != mn)
                    fail("triangle", "compact depth plane changed the normalisation");
            }
            v = jbi_depth_eval(&r, m);
            {
                jbi_w128 w = jbi_w_words(m);
                double md = (double)(int64_t)w.hi * 18446744073709551616.0 + (double)w.lo;

                t = zc / md;
            }
            /* v 2^-(22 - c) within 2^(c - 21.99) of t, plus double's own
               error (relative 2^-50 or so) */
            err = fabs(ldexp((double)v, c - 22) - t);
            ++checks;
            if (err > ldexp(1.0, c - 21) + t * 1e-12 || t < zmin - 1e-6 || t > zmax + 1e-6) {
                snprintf(detail, sizeof detail,
                         "z %d %d %d at (%lld, %lld): v %lld (%.9g), exact %.9g", zq[0], zq[1],
                         zq[2], (long long)px, (long long)py, (long long)v,
                         ldexp((double)v, c - 22), t);
                fail("triangle", detail);
            }
            if (zq[0] == zq[1] && zq[1] == zq[2] && zq[0] % (1 << c) == 0) {
                ++checks;
                if (v != (i64)zq[0] << (22 - c))
                    fail("triangle", "equal depths not exact");
            }
            ++done;
        }
    }
    if (done < points)
        fail("triangle", "too few covered points");
}

/* Test both windings at every possible common W shift. A similar
   magnitude is insufficient, as is matching only two of the weights. */
static void share_test(void)
{
    for (int k = 0; k < 48; ++k) {
        for (int sign = -1; sign <= 1; sign += 2) {
            jbi_persp_rec p = {0};
            jbi_depth_rec z = {0};

            for (int i = 0; i < 3; ++i) {
                p.zeta[i] = sign;
                z.w.zeta[i] = sign * ((i64)1 << k);
            }
            ++checks;
            if (jbi_depth_share_shift(&z, &p) != k)
                fail("depth share", "missed an exact factor");
            for (int i = 0; i < 3; ++i) {
                ++checks;
                z.w.zeta[i] += sign;
                if (jbi_depth_share_shift(&z, &p) >= 0)
                    fail("depth share", "accepted a different weight");
                z.w.zeta[i] -= sign;
            }
            ++checks;
            ++z.w.ddy[1];
            if (jbi_depth_share_shift(&z, &p) >= 0)
                fail("depth share", "accepted a different plane");
        }
    }
}

static void line_test(void)
{
    char detail[160];
    int k;

    for (k = 0; k < 20000; ++k) {
        int32_t za = zq_random(JBI_ZQ_MAX), zb = zq_random(JBI_ZQ_MAX);
        int32_t den = 1 + (int32_t)below(k & 1 ? 1023 : 16368), f;
        int c = jbi_depth_shift(za > zb ? za : zb);
        jbi_depth_line r;

        jbi_depth_line_setup(&r, za, zb, den, 8);
        for (f = 0; f <= den; f += 1 + (int32_t)below(den / 16 + 1)) {
            i64 v = jbi_depth_line_at(&r, f);
            double t = (double)den * za * zb / ((double)(den - f) * zb + (double)f * za);
            double err = fabs(ldexp((double)v, c - 22) - t);

            ++checks;
            if (err > ldexp(1.0, c - 21) + t * 1e-12) {
                snprintf(detail, sizeof detail, "za %d zb %d den %d f %d: %.9g, exact %.9g", za,
                         zb, den, f, ldexp((double)v, c - 22), t);
                fail("line", detail);
            }
        }
        /* exact where t / 2^c is an integer there (persp.h's argument) */
        ++checks;
        if ((za % (1 << c) == 0 && jbi_depth_line_at(&r, 0) != (i64)za << (22 - c)) ||
            (zb % (1 << c) == 0 && jbi_depth_line_at(&r, den) != (i64)zb << (22 - c)))
            fail("line", "the ends are not exact");
    }
}

int main(int argc, char **argv)
{
    long long points = argc > 1 ? atoll(argv[1]) : 200000;

    if (argc > 2)
        seed = strtoull(argv[2], NULL, 0) | 1;
    bits_test();
    triangle_test(points);
    share_test();
    line_test();
    printf("depth_exact: %lld checks, %lld failures\n", checks, failures);
    return failures != 0;
}
