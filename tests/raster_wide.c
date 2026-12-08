/*
 * raster_wide: the wide-integer helpers of src/raster/wide.h. Every
 * operation, on __int128 (jbi_w_*) and on two 64-bit words (jbi_w2_*, the
 * form a shader mirrors), against the boundary vectors of wide_vectors.h
 * (each row also checked against __int128 here), then against __int128 on
 * random inputs: uniform words, small values, powers of two and their
 * neighbours, and sign-extended 64-bit values, which between them reach
 * every carry and borrow. __int128, so GCC and Clang only.
 */
#include <stdio.h>
#include <stdlib.h>

#include "raster/wide.h"
#include "wide_vectors.h"

__extension__ typedef __int128 i128;
__extension__ typedef unsigned __int128 u128;
typedef int64_t i64;
typedef uint64_t u64;

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static long long checks, failures;

static void check(int ok, const char *what, long long row)
{
    ++checks;
    if (!ok && ++failures <= 30)
        printf("FAIL %s (row/case %lld)\n", what, row);
}

static i128 val(u64 lo, u64 hi)
{
    u128 u = (u128)hi << 64 | lo;

    return u >> 127 ? -(i128)(~u) - 1 : (i128)u;
}

static jbi_w128 words(i128 a)
{
    return jbi_w2_make((u64)(u128)a, (u64)((u128)a >> 64));
}

static jbi_i128 jval(i128 a)
{
    return jbi_w_value(words(a));
}

static int eqw(jbi_w128 a, i128 b)
{
    jbi_w128 w = words(b);
    return a.lo == w.lo && a.hi == w.hi;
}

static int eqj(jbi_i128 a, i128 b)
{
    return eqw(jbi_w_words(a), b);
}

static i64 s64(u64 u)
{
    return jbi_w_from_u64(u);
}

/* The references, straight from __int128. */
static i128 ref_add(i128 a, i128 b)
{
    return (i128)((u128)a + (u128)b);
}

static i128 ref_mul32(i128 a, int32_t m)
{
    return (i128)((u128)a * (u128)(i128)m);
}

static i128 ref_sar(i128 a, int s)
{
    /* floor(a / 2^s) by division, for s < 127; 2^127 does not fit. */
    i128 d, q;

    if (s == 127)
        return a < 0 ? -1 : 0;
    d = (i128)1 << s;
    q = a / d;
    return (a % d != 0 && a < 0) ? q - 1 : q;
}

static int ref_bitlen(i128 a)
{
    u128 v = (u128)a;
    int n = 0;

    while (v) {
        ++n;
        v >>= 1;
    }
    return n;
}

static i64 ref_floor(i64 n, i64 d)
{
    i64 q = n / d;
    return (n % d != 0 && n < 0) ? q - 1 : q;
}

static i64 ref_ceil(i64 n, i64 d)
{
    i64 q = n / d;
    return (n % d != 0 && n > 0) ? q + 1 : q;
}

/* ------------------------------------------------------------------------ */

/* jbi_w_join64 of u's halves is u, jbi_w_hi32 of it its floor over 2^32,
   and jbi_w_from32 of its low half that half sign-extended. */
static int words64(u64 u)
{
    i64 a = s64(u);
    int32_t lo = (int32_t)(uint32_t)u;

    return jbi_w_join64((uint32_t)u, (uint32_t)(u >> 32)) == a &&
           jbi_w_hi32(a) == ref_floor(a, (i64)1 << 32) && jbi_w_from32(lo) == (i64)lo;
}

static void vectors(void)
{
    size_t i;

    for (i = 0; i < COUNT(jbt_wide_add); ++i) {
        const u64 *r = jbt_wide_add[i];
        i128 a = val(r[0], r[1]), b = val(r[2], r[3]), e = val(r[4], r[5]);

        check(ref_add(a, b) == e, "add vector against __int128", (long long)i);
        check(eqj(jbi_w_add(jval(a), jval(b)), e), "jbi_w_add vector", (long long)i);
        check(eqw(jbi_w2_join((uint32_t)r[0], (uint32_t)(r[0] >> 32), (uint32_t)r[1],
                              (uint32_t)(r[1] >> 32)),
                  a),
              "jbi_w2_join vector", (long long)i);
        check(eqw(jbi_w2_add(words(a), words(b)), e), "jbi_w2_add vector", (long long)i);
    }
    for (i = 0; i < COUNT(jbt_wide_mul32); ++i) {
        const u64 *r = jbt_wide_mul32[i];
        i128 a = val(r[0], r[1]), e = val(r[3], r[4]);
        int32_t m = (int32_t)s64(r[2]);

        check(ref_mul32(a, m) == e, "mul32 vector against __int128", (long long)i);
        check(eqj(jbi_w_mul32(jval(a), m), e), "jbi_w_mul32 vector", (long long)i);
        check(eqw(jbi_w2_mul32(words(a), m), e), "jbi_w2_mul32 vector", (long long)i);
    }
    for (i = 0; i < COUNT(jbt_wide_mul64); ++i) {
        const u64 *r = jbt_wide_mul64[i];
        i64 a = s64(r[0]), b = s64(r[1]);
        i128 e = val(r[2], r[3]);

        check((i128)a * b == e, "mul64 vector against __int128", (long long)i);
        check(eqj(jbi_w_mul64(a, b), e), "jbi_w_mul64 vector", (long long)i);
        check(eqw(jbi_w2_mul64(a, b), e), "jbi_w2_mul64 vector", (long long)i);
    }
    for (i = 0; i < COUNT(jbt_wide_shift); ++i) {
        const u64 *r = jbt_wide_shift[i];
        i128 a = val(r[0], r[1]), l = val(r[3], r[4]), f = val(r[5], r[6]);
        int s = (int)r[2];

        check((i128)((u128)a >> s) == l, "shr vector against __int128", (long long)i);
        check(ref_sar(a, s) == f, "sar vector against __int128", (long long)i);
        check(eqw(jbi_w2_shr(words(a), s), l), "jbi_w2_shr vector", (long long)i);
        check(eqw(jbi_w2_sar(words(a), s), f), "jbi_w2_sar vector", (long long)i);
        check(eqj(jbi_w_sar(jval(a), s), f), "jbi_w_sar vector", (long long)i);
        if (a >= 0) {
            check(eqj(jbi_w_shr(jval(a), s), l), "jbi_w_shr vector", (long long)i);
            check(jbi_w_shr_lo(jval(a), s) == (u64)l, "jbi_w_shr_lo vector", (long long)i);
        }
    }
    for (i = 0; i < COUNT(jbt_wide_bits); ++i) {
        const u64 *r = jbt_wide_bits[i];
        i128 a = val(r[0], r[1]);
        jbi_w128 w = words(a);

        if (a >= 0) {
            check(ref_bitlen(a) == (int)r[2], "bitlen vector against __int128", (long long)i);
            check(jbi_w_bitlen(jval(a)) == (int)r[2], "jbi_w_bitlen vector", (long long)i);
            check(jbi_w2_bitlen(w) == (int)r[2], "jbi_w2_bitlen vector", (long long)i);
        }
        check((a > 0) == (int)r[3] && (a < 0) == (int)r[4], "sign vector against __int128",
              (long long)i);
        check(jbi_w_pos(jval(a)) == (int)r[3], "jbi_w_pos vector", (long long)i);
        check(jbi_w2_pos(w) == (int)r[3] && jbi_w2_neg(w) == (int)r[4], "jbi_w2_pos, _neg vector",
              (long long)i);
    }
    for (i = 0; i < COUNT(jbt_wide_lt); ++i) {
        const u64 *r = jbt_wide_lt[i];
        i128 a = val(r[0], r[1]), b = val(r[2], r[3]);

        check((a < b) == (int)r[4], "lt vector against __int128", (long long)i);
        check(jbi_w_lt(jval(a), jval(b)) == (int)r[4], "jbi_w_lt vector", (long long)i);
        check(jbi_w2_lt(words(a), words(b)) == (int)r[4], "jbi_w2_lt vector", (long long)i);
    }
    for (i = 0; i < COUNT(jbt_wide_clamp); ++i) {
        const u64 *r = jbt_wide_clamp[i];
        i128 a = val(r[0], r[1]);
        i64 lo = s64(r[2]), hi = s64(r[3]), e = s64(r[4]);

        check((a < lo ? lo : a > hi ? hi : (i64)a) == e, "clamp vector against __int128",
              (long long)i);
        check(jbi_w_clamp64(jval(a), lo, hi) == e, "jbi_w_clamp64 vector", (long long)i);
        check(jbi_w2_clamp64(words(a), lo, hi) == e, "jbi_w2_clamp64 vector", (long long)i);
    }
    for (i = 0; i < COUNT(jbt_wide_clz64); ++i) {
        const u64 *r = jbt_wide_clz64[i];

        check((r[0] ? __builtin_clzll(r[0]) : 64) == (int)r[1], "clz64 vector against builtin",
              (long long)i);
        check(jbi_w_clz64(r[0]) == (int)r[1], "jbi_w_clz64 vector", (long long)i);
    }
    for (i = 0; i < COUNT(jbt_wide_wrap64); ++i) {
        const u64 *r = jbt_wide_wrap64[i];
        i64 a = s64(r[0]), b = s64(r[1]);

        check(r[0] + r[1] == r[2] && r[0] * r[1] == r[3] && r[0] - r[1] == r[4],
              "wrap64 vector against uint64", (long long)i);
        check(jbi_w_addw64(a, b) == s64(r[2]), "jbi_w_addw64 vector", (long long)i);
        check(jbi_w_mulw64(a, b) == s64(r[3]), "jbi_w_mulw64 vector", (long long)i);
        check(jbi_w_subw64(a, b) == s64(r[4]), "jbi_w_subw64 vector", (long long)i);
        check(words64(r[0]) && words64(r[1]), "join64, from32, hi32 vector", (long long)i);
    }
    for (i = 0; i < COUNT(jbt_wide_shl64); ++i) {
        const u64 *r = jbt_wide_shl64[i];

        check(r[0] << r[1] == r[2], "shl64 vector against uint64", (long long)i);
        check(jbi_w_shl64(r[0], (int)r[1]) == r[2], "jbi_w_shl64 vector", (long long)i);
    }
    for (i = 0; i < COUNT(jbt_wide_sar64); ++i) {
        const u64 *r = jbt_wide_sar64[i];

        check(r[1] == 63 ? s64(r[2]) == (s64(r[0]) < 0 ? -1 : 0)
                         : s64(r[2]) == ref_floor(s64(r[0]), (i64)1 << r[1]),
              "sar64 vector against C", (long long)i);
        check(jbi_w_sar64(s64(r[0]), (int)r[1]) == s64(r[2]), "jbi_w_sar64 vector",
              (long long)i);
    }
    for (i = 0; i < COUNT(jbt_wide_div64); ++i) {
        const u64 *r = jbt_wide_div64[i];
        i64 n = s64(r[0]), d = s64(r[1]);

        check(ref_floor(n, d) == s64(r[2]) && ref_ceil(n, d) == s64(r[3]) && n / d == s64(r[4]) &&
                  r[0] / r[1] == r[5],
              "div64 vector against C", (long long)i);
        check(jbi_w_floordiv64(n, d) == s64(r[2]), "jbi_w_floordiv64 vector", (long long)i);
        check(jbi_w_ceildiv64(n, d) == s64(r[3]), "jbi_w_ceildiv64 vector", (long long)i);
        check(jbi_w_tdiv64(n, d) == s64(r[4]), "jbi_w_tdiv64 vector", (long long)i);
        check(jbi_w_udiv64(r[0], r[1]) == r[5], "jbi_w_udiv64 vector", (long long)i);
    }
    for (i = 0; i < COUNT(jbt_wide_tdiv64); ++i) {
        const u64 *r = jbt_wide_tdiv64[i];

        check(s64(r[0]) / s64(r[1]) == s64(r[2]), "tdiv64 vector against C", (long long)i);
        check(jbi_w_tdiv64(s64(r[0]), s64(r[1])) == s64(r[2]), "jbi_w_tdiv64 negative vector",
              (long long)i);
    }
}

/* ------------------------------------------------------------------------ */

static u64 rng = 0x2545f4914f6cdd1du;

static u64 next(void)
{
    u64 z = (rng += 0x9e3779b97f4a7c15u);

    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9u;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebu;
    return z ^ (z >> 31);
}

/* A 64-bit value of one of several shapes. */
static u64 word(void)
{
    u64 k = next() % 6, r = next();
    int b = (int)(next() % 64);

    switch (k) {
    case 0:
        return r;
    case 1:
        return r & 0xff;
    case 2:
        return (u64)1 << b;
    case 3:
        return ((u64)1 << b) - 1;
    case 4:
        return ~(((u64)1 << b) - 1);
    default:
        return r >> b;
    }
}

static i128 wide(void)
{
    u64 k = next() % 4, lo = word();

    if (k == 0) /* sign-extended 64 bits */
        return (i128)s64(lo);
    if (k == 1) /* negated */
        return -val(lo, word() >> 1);
    return val(lo, word());
}

static void random_inputs(long long n)
{
    long long t;

    for (t = 0; t < n; ++t) {
        i128 a = wide(), b = wide();
        i64 x = s64(word()), y = s64(word()), lo, hi, d;
        int32_t m = (int32_t)(uint32_t)word();
        int s = (int)(next() % 128);
        jbi_w128 wa = words(a), wb = words(b);
        jbi_i128 ja = jval(a), jb = jval(b);
        i128 ra = a < 0 ? -(a + 1) : a; /* >= 0 */
        i128 rb = b < 0 ? -(b + 1) : b; /* >= 0 */

        check(eqj(jbi_w_value(wa), a), "words round trip", t);
        check(eqw(jbi_w2_join((uint32_t)wa.lo, (uint32_t)(wa.lo >> 32), (uint32_t)wa.hi,
                              (uint32_t)(wa.hi >> 32)),
                  a),
              "jbi_w2_join", t);
        check(eqj(jbi_w_add(ja, jb), ref_add(a, b)), "jbi_w_add", t);
        check(eqw(jbi_w2_add(wa, wb), ref_add(a, b)), "jbi_w2_add", t);
        check(eqj(jbi_w_sub(ja, jb), (i128)((u128)a - (u128)b)), "jbi_w_sub", t);
        check(eqw(jbi_w2_sub(wa, wb), (i128)((u128)a - (u128)b)), "jbi_w2_sub", t);
        check(eqj(jbi_w_minus(ja), (i128)((u128)0 - (u128)a)), "jbi_w_minus", t);
        check(eqw(jbi_w2_minus(wa), (i128)((u128)0 - (u128)a)), "jbi_w2_minus", t);
        check(eqj(jbi_w_mul32(ja, m), ref_mul32(a, m)), "jbi_w_mul32", t);
        check(eqw(jbi_w2_mul32(wa, m), ref_mul32(a, m)), "jbi_w2_mul32", t);
        check(eqj(jbi_w_mul64(x, y), (i128)x * y), "jbi_w_mul64", t);
        check(eqw(jbi_w2_mul64(x, y), (i128)x * y), "jbi_w2_mul64", t);
        check(eqj(jbi_w_mul(ja, jb), (i128)((u128)a * (u128)b)), "jbi_w_mul", t);
        check(eqw(jbi_w2_mul(wa, wb), (i128)((u128)a * (u128)b)), "jbi_w2_mul", t);
        check(eqj(jbi_w_shl(ja, s), (i128)((u128)a << s)), "jbi_w_shl", t);
        check(eqw(jbi_w2_shl(wa, s), (i128)((u128)a << s)), "jbi_w2_shl", t);
        check(eqj(jbi_w_shr(jval(ra), s), (i128)((u128)ra >> s)), "jbi_w_shr", t);
        check(jbi_w_shr_lo(jval(ra), s) == (u64)((u128)ra >> s), "jbi_w_shr_lo", t);
        check(eqw(jbi_w2_shr(wa, s), (i128)((u128)a >> s)), "jbi_w2_shr", t);
        check(eqj(jbi_w_sar(ja, s), ref_sar(a, s)), "jbi_w_sar", t);
        check(eqw(jbi_w2_sar(wa, s), ref_sar(a, s)), "jbi_w2_sar", t);
        check(jbi_w_bitlen(jval(ra)) == ref_bitlen(ra), "jbi_w_bitlen", t);
        check(jbi_w2_bitlen(words(ra)) == ref_bitlen(ra), "jbi_w2_bitlen", t);
        check(jbi_w_pos(ja) == (a > 0) && jbi_w_neg(ja) == (a < 0) &&
                  jbi_w2_pos(wa) == (a > 0) && jbi_w2_neg(wa) == (a < 0),
              "signs", t);
        check(jbi_w_lt(ja, jb) == (a < b) && jbi_w2_lt(wa, wb) == (a < b), "lt", t);
        i128 imin = val(0, (u64)1 << 63);
        if (b != 0 && !(a == imin && b == -1)) {
            check(eqj(jbi_w_tdiv(ja, jb), a / b), "jbi_w_tdiv", t);
            check(eqw(jbi_w2_tdiv(wa, wb), a / b), "jbi_w2_tdiv", t);
        }
        if (rb > 0) {
            i128 q = a / rb;
            i128 fl = (a % rb != 0 && a < 0) ? q - 1 : q;

            check(eqj(jbi_w_floordiv(ja, jval(rb)), fl), "jbi_w_floordiv", t);
            check(eqw(jbi_w2_floordiv(wa, words(rb)), fl), "jbi_w2_floordiv", t);
            if (a != imin) {
                i128 cl = (a % rb != 0 && a > 0) ? q + 1 : q;

                check(eqj(jbi_w_ceildiv(ja, jval(rb)), cl), "jbi_w_ceildiv", t);
                check(eqw(jbi_w2_ceildiv(wa, words(rb)), cl), "jbi_w2_ceildiv", t);
            }
        }
        lo = x < y ? x : y;
        hi = x < y ? y : x;
        /* values near the range as often as far from it */
        if (t & 1)
            a = (i128)lo + (i128)(i64)(next() % 5) - 2;
        wa = words(a);
        check(jbi_w_clamp64(jval(a), lo, hi) == (a < lo ? lo : a > hi ? hi : (i64)a),
              "jbi_w_clamp64", t);
        check(jbi_w2_clamp64(wa, lo, hi) == (a < lo ? lo : a > hi ? hi : (i64)a),
              "jbi_w2_clamp64", t);
        check(jbi_w_clz64((u64)x) == (x ? __builtin_clzll((u64)x) : 64), "jbi_w_clz64", t);
        check(jbi_w_addw64(x, y) == s64((u64)x + (u64)y), "jbi_w_addw64", t);
        check(jbi_w_mulw64(x, y) == s64((u64)x * (u64)y), "jbi_w_mulw64", t);
        check(jbi_w_subw64(x, y) == s64((u64)x - (u64)y), "jbi_w_subw64", t);
        check(jbi_w_shl64((u64)x, s & 63) == (u64)x << (s & 63), "jbi_w_shl64", t);
        check(jbi_w_sar64(x, s & 63) == ((s & 63) == 63 ? (x < 0 ? -1 : 0)
                                                         : ref_floor(x, (i64)1 << (s & 63))),
              "jbi_w_sar64", t);
        check(words64((u64)x), "join64, from32, hi32", t);
        d = (i64)(word() >> 1);
        if (d == 0)
            d = 1;
        if (x != INT64_MIN) {
            check(jbi_w_floordiv64(x, d) == ref_floor(x, d), "jbi_w_floordiv64", t);
            check(jbi_w_ceildiv64(x, d) == ref_ceil(x, d), "jbi_w_ceildiv64", t);
            check(jbi_w_tdiv64(x, d) == x / d && jbi_w_tdiv64(x, -d) == x / -d, "jbi_w_tdiv64",
                  t);
        }
        check(jbi_w_udiv64((u64)x, (u64)d) == (u64)x / (u64)d, "jbi_w_udiv64", t);
    }
}

int main(void)
{
    vectors();
    random_inputs(2000000);
    printf("raster_wide: %lld checks, %lld failures\n", checks, failures);
    return failures != 0;
}
