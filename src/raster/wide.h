/*
 * The wide-integer operations of the rasterisers' per-pixel and per-row
 * work: exactly those a backend with 64-bit integers and nothing wider
 * (a compute shader with shaderInt64) has to carry to reproduce the
 * software backend bit for bit.
 *
 * Every 128-bit value of that work goes through these: the perspective
 * planes and quotients (src/raster/persp.h) and the scaled pass's values
 * for thin triangles, and for narrow ones in 64 bits
 * (src/soft/raster_hires.c); and the 1x pass's 64-bit values (32
 * fractional bits) as a shader computes them, through jbi_w_join64,
 * jbi_w_from32, jbi_w_mulw64, jbi_w_addw64 and jbi_w_hi32 (the software
 * backend steps them in int64 directly, with the same results where they
 * fit, which they do: setup.h), and the 64-bit steps of a perspective
 * quotient (persp.h) with jbi_w_subw64 and jbi_w_shl64 besides, which
 * soft writes as plain C, and the integer parts and sub-texels of the
 * scaled pass's 40-bit values with jbi_w_sar64 (soft shifts them). Set-up that only the CPU runs (the steps of
 * a scaled triangle, hstep, and the clamp runs a span is cut into,
 * hrun_wide) uses __int128 directly and is not here.
 *
 * Each 128-bit operation exists twice, with the same results for every
 * input (tests/raster_wide.c checks them against each other, against
 * __int128 and against tests/wide_vectors.h):
 *
 *   jbi_w_*   on __int128 (a GNU extension of GCC and Clang), which soft
 *             runs: the compiler's own carries and multiplies are the
 *             fastest there are;
 *   jbi_w2_*  on two 64-bit words (jbi_w128), built only from what a
 *             shader has: 64-bit adds, shifts, compares, and multiplies of
 *             32-bit halves. A shader's copy mirrors these line by line.
 *
 * Built with JBI_WIDE_WORDS defined, every jbi_w_* runs its jbi_w2_* twin,
 * so the whole suite can be run on the words' arithmetic.
 *
 * Values are two's complement modulo 2^128. Adds and multiplies wrap,
 * which gives the exact result wherever that fits (each user states its
 * bounds). Inputs outside what an operation says are not defined and not
 * used.
 */
#ifndef JBI_RASTER_WIDE_H
#define JBI_RASTER_WIDE_H

#include <stdint.h>

/* __int128 is a GNU extension; this only quiets -Wpedantic about it. */
__extension__ typedef __int128 jbi_i128;
__extension__ typedef unsigned __int128 jbi_u128;

/* A 128-bit value as two words, as a record stores it and a shader holds
   it (std430: 16 bytes, 8-byte aligned). */
typedef struct jbi_w128 {
    uint64_t lo, hi;
} jbi_w128;

/* ------------------------------------------------------------------------ */
/* 64 bits */

/* The int64 congruent to u modulo 2^64 (a cast of an unsigned value that
   does not fit is implementation-defined in C). */
static inline int64_t jbi_w_from_u64(uint64_t u)
{
    return u <= (uint64_t)INT64_MAX ? (int64_t)u : -(int64_t)(UINT64_MAX - u) - 1;
}

/* a + b, a - b and a * b modulo 2^64. */
static inline int64_t jbi_w_addw64(int64_t a, int64_t b)
{
    return jbi_w_from_u64((uint64_t)a + (uint64_t)b);
}

static inline int64_t jbi_w_subw64(int64_t a, int64_t b)
{
    return jbi_w_from_u64((uint64_t)a - (uint64_t)b);
}

static inline int64_t jbi_w_mulw64(int64_t a, int64_t b)
{
    return jbi_w_from_u64((uint64_t)a * (uint64_t)b);
}

/*
 * A value with 32 fractional bits, as a 1x record holds it (setup.h,
 * jbi_tri_rec): made from the two 32-bit words a shader reads it as (low
 * first, as std430 and a little-endian CPU store it), from a 32-bit
 * integer, and its integer part floor(a / 2^32), which always fits 32 bits.
 * floor of a negative a is ~(~a >> 32), as jbi_w_sar does it, so that no
 * negative value is shifted (C99 leaves that to the implementation).
 */
static inline int64_t jbi_w_join64(uint32_t lo, uint32_t hi)
{
    return jbi_w_from_u64((uint64_t)hi << 32 | lo);
}

static inline int64_t jbi_w_from32(int32_t v)
{
    return v;
}

static inline int32_t jbi_w_hi32(int64_t a)
{
    return a >= 0 ? (int32_t)(a >> 32) : ~(int32_t)(~a >> 32);
}

/* a << s modulo 2^64, unsigned, s in 0..63. */
static inline uint64_t jbi_w_shl64(uint64_t a, int s)
{
    return a << s;
}

/* floor(a / 2^s), s in 0..63: the integer part of a value with s
   fractional bits (a scaled record's 40, setup.h). A negative a is ~b for
   b = ~a >= 0, and floor(~b / 2^s) = ~(b >> s), so no negative value is
   shifted (an arithmetic shift of int64 in GLSL). */
static inline int64_t jbi_w_sar64(int64_t a, int s)
{
    return a >= 0 ? a >> s : ~(~a >> s);
}

/* The most significant set bit of a 32-bit x > 0 (GLSL findMSB). */
static inline int jbi_w_msb32(uint32_t x)
{
    return 31 - __builtin_clz(x);
}

/* Leading zeros of x, 64 for 0, from 32-bit halves (findMSB takes 32
   bits). */
static inline int jbi_w_clz64(uint64_t x)
{
    uint32_t hi = (uint32_t)(x >> 32), lo = (uint32_t)x;

    return hi != 0 ? 31 - jbi_w_msb32(hi) : lo != 0 ? 63 - jbi_w_msb32(lo) : 64;
}

/* n / d truncated toward zero, d != 0 and not INT64_MIN / -1 (C's and
   GLSL's integer division). */
static inline int64_t jbi_w_tdiv64(int64_t n, int64_t d)
{
    return n / d;
}

/* floor(n / d) and ceil(n / d) for d > 0, from the truncating division
   alone (GLSL leaves % of negative values undefined). n is not INT64_MIN
   for the ceiling. */
static inline int64_t jbi_w_floordiv64(int64_t n, int64_t d)
{
    int64_t q = n / d;

    return q * d > n ? q - 1 : q;
}

static inline int64_t jbi_w_ceildiv64(int64_t n, int64_t d)
{
    return -jbi_w_floordiv64(-n, d);
}

/* n / d for d > 0, unsigned. */
static inline uint64_t jbi_w_udiv64(uint64_t n, uint64_t d)
{
    return n / d;
}

/* ------------------------------------------------------------------------ */
/* 128 bits as two words: the shaders' form */

static inline jbi_w128 jbi_w2_make(uint64_t lo, uint64_t hi)
{
    jbi_w128 r;

    r.lo = lo;
    r.hi = hi;
    return r;
}

/* A record's jbi_w128 from the four 32-bit words a shader reads it as,
   low first (std430 and a little-endian CPU store it so). */
static inline jbi_w128 jbi_w2_join(uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3)
{
    return jbi_w2_make((uint64_t)w1 << 32 | w0, (uint64_t)w3 << 32 | w2);
}

/* v sign-extended. */
static inline jbi_w128 jbi_w2_from64(int64_t v)
{
    return jbi_w2_make((uint64_t)v, v < 0 ? UINT64_MAX : 0);
}

static inline jbi_w128 jbi_w2_add(jbi_w128 a, jbi_w128 b)
{
    uint64_t lo = a.lo + b.lo;

    return jbi_w2_make(lo, a.hi + b.hi + (lo < a.lo));
}

/* a * b for 32-bit b, unsigned, modulo 2^128: four 32x32-to-64 partial
   products and their carries. */
static inline jbi_w128 jbi_w2_mulu32(jbi_w128 a, uint32_t b)
{
    const uint64_t m = 0xffffffffu;
    uint64_t p0 = (a.lo & m) * b, p1 = (a.lo >> 32) * b;
    uint64_t p2 = (a.hi & m) * b, p3 = (a.hi >> 32) * b;
    uint64_t t1 = (p0 >> 32) + (p1 & m);
    uint64_t t2 = (p1 >> 32) + (p2 & m) + (t1 >> 32);
    uint64_t t3 = (p2 >> 32) + (p3 & m) + (t2 >> 32);

    return jbi_w2_make((p0 & m) | t1 << 32, (t2 & m) | t3 << 32);
}

/* a * b for signed 32-bit b, modulo 2^128. A negative b is b + 2^32
   unsigned, so a * 2^32 comes off again. */
static inline jbi_w128 jbi_w2_mul32(jbi_w128 a, int32_t b)
{
    jbi_w128 r = jbi_w2_mulu32(a, (uint32_t)b);

    if (b < 0) {
        uint64_t lo = r.lo - (a.lo << 32);

        r.hi = r.hi - (a.hi << 32 | a.lo >> 32) - (lo > r.lo);
        r.lo = lo;
    }
    return r;
}

/* a * b, signed 64 by 64 bits, exactly: the unsigned product from 32-bit
   halves, less 2^64 b for a negative a and 2^64 a for a negative b. */
static inline jbi_w128 jbi_w2_mul64(int64_t a, int64_t b)
{
    const uint64_t m = 0xffffffffu;
    uint64_t ua = (uint64_t)a, ub = (uint64_t)b;
    uint64_t ll = (ua & m) * (ub & m), lh = (ua & m) * (ub >> 32);
    uint64_t hl = (ua >> 32) * (ub & m), hh = (ua >> 32) * (ub >> 32);
    uint64_t mid = (ll >> 32) + (lh & m) + (hl & m);
    uint64_t hi = hh + (lh >> 32) + (hl >> 32) + (mid >> 32);

    if (a < 0)
        hi -= ub;
    if (b < 0)
        hi -= ua;
    return jbi_w2_make((ll & m) | mid << 32, hi);
}

/* a >> s, logical, s in 0..127. */
static inline jbi_w128 jbi_w2_shr(jbi_w128 a, int s)
{
    if (s == 0)
        return a;
    if (s < 64)
        return jbi_w2_make(a.lo >> s | a.hi << (64 - s), a.hi >> s);
    return jbi_w2_make(a.hi >> (s - 64), 0);
}

/* floor(a / 2^s), s in 0..127: an arithmetic shift, written on unsigned
   words (C99 leaves the right shift of a negative value to the
   implementation). */
static inline jbi_w128 jbi_w2_sar(jbi_w128 a, int s)
{
    uint64_t fill = a.hi >> 63 ? UINT64_MAX : 0;

    if (s == 0)
        return a;
    if (s < 64)
        return jbi_w2_make(a.lo >> s | a.hi << (64 - s), a.hi >> s | fill << (64 - s));
    if (s == 64)
        return jbi_w2_make(a.hi, fill);
    return jbi_w2_make(a.hi >> (s - 64) | fill << (128 - s), fill);
}

/* a > 0, a < 0. */
static inline int jbi_w2_pos(jbi_w128 a)
{
    return !(a.hi >> 63) && (a.hi | a.lo) != 0;
}

static inline int jbi_w2_neg(jbi_w128 a)
{
    return (int)(a.hi >> 63);
}

/* a < b, signed. */
static inline int jbi_w2_lt(jbi_w128 a, jbi_w128 b)
{
    uint64_t sign = (uint64_t)1 << 63;

    return (a.hi ^ sign) != (b.hi ^ sign) ? (a.hi ^ sign) < (b.hi ^ sign) : a.lo < b.lo;
}

/* The significant bits of a >= 0: 0 for 0, else 128 less its leading
   zeros. */
static inline int jbi_w2_bitlen(jbi_w128 a)
{
    return a.hi != 0 ? 128 - jbi_w_clz64(a.hi) : 64 - jbi_w_clz64(a.lo);
}

/* a held to [lo, hi] (lo <= hi), as an int64. */
static inline int64_t jbi_w2_clamp64(jbi_w128 a, int64_t lo, int64_t hi)
{
    if (jbi_w2_lt(a, jbi_w2_from64(lo)))
        return lo;
    if (jbi_w2_lt(jbi_w2_from64(hi), a))
        return hi;
    return jbi_w_from_u64(a.lo);
}

/* ------------------------------------------------------------------------ */
/* 128 bits on __int128: what soft runs */

static inline jbi_w128 jbi_w_words(jbi_i128 a)
{
    return jbi_w2_make((uint64_t)(jbi_u128)a, (uint64_t)((jbi_u128)a >> 64));
}

/* The int128 congruent to u modulo 2^128 (a cast of an unsigned value that
   does not fit is implementation-defined in C; compilers turn this into
   no instruction at all). */
static inline jbi_i128 jbi_w_from_u128(jbi_u128 u)
{
    return u >> 127 ? -(jbi_i128)(~u) - 1 : (jbi_i128)u;
}

/* The value of words w. */
static inline jbi_i128 jbi_w_value(jbi_w128 w)
{
    return jbi_w_from_u128((jbi_u128)w.hi << 64 | w.lo);
}

#ifdef JBI_WIDE_WORDS
#define JBI_W_(words, native) words
#else
#define JBI_W_(words, native) native
#endif

static inline jbi_i128 jbi_w_add(jbi_i128 a, jbi_i128 b)
{
    return JBI_W_(jbi_w_value(jbi_w2_add(jbi_w_words(a), jbi_w_words(b))),
                  jbi_w_from_u128((jbi_u128)a + (jbi_u128)b));
}

static inline jbi_i128 jbi_w_mul32(jbi_i128 a, int32_t m)
{
    return JBI_W_(jbi_w_value(jbi_w2_mul32(jbi_w_words(a), m)),
                  jbi_w_from_u128((jbi_u128)a * (jbi_u128)(jbi_i128)m));
}

static inline jbi_i128 jbi_w_mul64(int64_t a, int64_t b)
{
    return JBI_W_(jbi_w_value(jbi_w2_mul64(a, b)), (jbi_i128)a * b);
}

/* a >> s for a >= 0, s in 0..127. */
static inline jbi_i128 jbi_w_shr(jbi_i128 a, int s)
{
    return JBI_W_(jbi_w_value(jbi_w2_shr(jbi_w_words(a), s)), jbi_w_from_u128((jbi_u128)a >> s));
}

/* floor(a / 2^s), s in 0..127. A negative a is ~b for b = -a - 1 >= 0,
   and floor(~b / 2^s) = ~(b >> s), so no negative value is shifted. */
static inline jbi_i128 jbi_w_sar(jbi_i128 a, int s)
{
    return JBI_W_(jbi_w_value(jbi_w2_sar(jbi_w_words(a), s)), a >= 0 ? a >> s : ~(~a >> s));
}

static inline int jbi_w_pos(jbi_i128 a)
{
    return JBI_W_(jbi_w2_pos(jbi_w_words(a)), a > 0);
}

static inline int jbi_w_lt(jbi_i128 a, jbi_i128 b)
{
    return JBI_W_(jbi_w2_lt(jbi_w_words(a), jbi_w_words(b)), a < b);
}

static inline int jbi_w_bitlen(jbi_i128 a)
{
#ifdef JBI_WIDE_WORDS
    return jbi_w2_bitlen(jbi_w_words(a));
#else
    uint64_t hi = (uint64_t)((jbi_u128)a >> 64), lo = (uint64_t)a;

    return hi ? 128 - __builtin_clzll(hi) : lo ? 64 - __builtin_clzll(lo) : 0;
#endif
}

static inline int64_t jbi_w_clamp64(jbi_i128 a, int64_t lo, int64_t hi)
{
    return JBI_W_(jbi_w2_clamp64(jbi_w_words(a), lo, hi),
                  a < lo ? lo : a > hi ? hi : (int64_t)a);
}

/* The low 64 bits of a. */
static inline uint64_t jbi_w_lo(jbi_i128 a)
{
    return (uint64_t)(jbi_u128)a;
}

#undef JBI_W_

#endif
