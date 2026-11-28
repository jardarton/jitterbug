// The wide-integer helpers of src/raster/wide.h for shaders: its 64-bit
// operations and its two-word 128-bit ones (jbi_w2_*), line by line, with
// the same names and the same results for every input. Built from 64-bit
// integers alone (shaderInt64): adds, shifts, compares and multiplies of
// 32-bit halves, as the C words are. tests/vk_wide.c runs every boundary
// vector of tests/wide_vectors.h and random inputs through these on the
// device against the C helpers. A change here goes with the same change in
// wide.h.
//
// GLSL differs from C in what is undefined, not in what is computed: a
// shift by the operand's width or more is undefined in both, and so is
// avoided in both by the same cases; int64 and uint64 conversions are
// bit casts (C's jbi_w_from_u64); integer division truncates toward zero
// (OpSDiv), and % of negative values, which GLSL leaves undefined, is
// never used.

#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require

// ---------------------------------------------------------------------------
// 64 bits

int64_t jbi_w_from_u64(uint64_t u)
{
    return int64_t(u);
}

int64_t jbi_w_addw64(int64_t a, int64_t b)
{
    return jbi_w_from_u64(uint64_t(a) + uint64_t(b));
}

int64_t jbi_w_subw64(int64_t a, int64_t b)
{
    return jbi_w_from_u64(uint64_t(a) - uint64_t(b));
}

int64_t jbi_w_mulw64(int64_t a, int64_t b)
{
    return jbi_w_from_u64(uint64_t(a) * uint64_t(b));
}

// a << s modulo 2^64, unsigned, s in 0..63.
uint64_t jbi_w_shl64(uint64_t a, int s)
{
    return a << s;
}

// floor(a / 2^s), s in 0..63: GLSL's >> of a signed value sign-extends.
int64_t jbi_w_sar64(int64_t a, int s)
{
    return a >> s;
}

// A value with 32 fractional bits (a 1x record's): from the two words a
// shader reads it as, low first; from a 32-bit integer; and its integer
// part floor(a / 2^32) (an arithmetic shift of int64 in GLSL).
int64_t jbi_w_join64(uint lo, uint hi)
{
    return jbi_w_from_u64(uint64_t(hi) << 32 | uint64_t(lo));
}

int64_t jbi_w_from32(int v)
{
    return int64_t(v);
}

int jbi_w_hi32(int64_t a)
{
    return int(a >> 32);
}

// The most significant set bit of a 32-bit x > 0.
int jbi_w_msb32(uint x)
{
    return findMSB(x);
}

// Leading zeros of x, 64 for 0, from 32-bit halves.
int jbi_w_clz64(uint64_t x)
{
    uint hi = uint(x >> 32), lo = uint(x);

    return hi != 0u ? 31 - jbi_w_msb32(hi) : lo != 0u ? 63 - jbi_w_msb32(lo) : 64;
}

// n / d truncated toward zero, d != 0 and not INT64_MIN / -1.
int64_t jbi_w_tdiv64(int64_t n, int64_t d)
{
    return n / d;
}

// floor(n / d) and ceil(n / d) for d > 0, from the truncating division
// alone. n is not INT64_MIN for the ceiling.
int64_t jbi_w_floordiv64(int64_t n, int64_t d)
{
    int64_t q = n / d;

    return q * d > n ? q - 1 : q;
}

int64_t jbi_w_ceildiv64(int64_t n, int64_t d)
{
    return -jbi_w_floordiv64(-n, d);
}

// n / d for d > 0, unsigned.
uint64_t jbi_w_udiv64(uint64_t n, uint64_t d)
{
    return n / d;
}

// ---------------------------------------------------------------------------
// 128 bits as two words (std430: 16 bytes, 8-byte aligned, as jbi_w128)

struct jbi_w128 {
    uint64_t lo, hi;
};

jbi_w128 jbi_w2_make(uint64_t lo, uint64_t hi)
{
    jbi_w128 r;

    r.lo = lo;
    r.hi = hi;
    return r;
}

// A record's jbi_w128 from the four 32-bit words it is read as, low first.
jbi_w128 jbi_w2_join(uint w0, uint w1, uint w2, uint w3)
{
    return jbi_w2_make(uint64_t(w1) << 32 | uint64_t(w0), uint64_t(w3) << 32 | uint64_t(w2));
}

// v sign-extended.
jbi_w128 jbi_w2_from64(int64_t v)
{
    return jbi_w2_make(uint64_t(v), v < 0 ? ~0ul : 0ul);
}

jbi_w128 jbi_w2_add(jbi_w128 a, jbi_w128 b)
{
    uint64_t lo = a.lo + b.lo;

    return jbi_w2_make(lo, a.hi + b.hi + (lo < a.lo ? 1ul : 0ul));
}

// a * b for 32-bit b, unsigned, modulo 2^128: four 32x32-to-64 partial
// products and their carries.
jbi_w128 jbi_w2_mulu32(jbi_w128 a, uint b)
{
    const uint64_t m = 0xfffffffful;
    uint64_t p0 = (a.lo & m) * b, p1 = (a.lo >> 32) * b;
    uint64_t p2 = (a.hi & m) * b, p3 = (a.hi >> 32) * b;
    uint64_t t1 = (p0 >> 32) + (p1 & m);
    uint64_t t2 = (p1 >> 32) + (p2 & m) + (t1 >> 32);
    uint64_t t3 = (p2 >> 32) + (p3 & m) + (t2 >> 32);

    return jbi_w2_make((p0 & m) | t1 << 32, (t2 & m) | t3 << 32);
}

// a * b for signed 32-bit b, modulo 2^128. A negative b is b + 2^32
// unsigned, so a * 2^32 comes off again.
jbi_w128 jbi_w2_mul32(jbi_w128 a, int b)
{
    jbi_w128 r = jbi_w2_mulu32(a, uint(b));

    if (b < 0) {
        uint64_t lo = r.lo - (a.lo << 32);

        r.hi = r.hi - (a.hi << 32 | a.lo >> 32) - (lo > r.lo ? 1ul : 0ul);
        r.lo = lo;
    }
    return r;
}

// a * b, signed 64 by 64 bits, exactly: the unsigned product from 32-bit
// halves, less 2^64 b for a negative a and 2^64 a for a negative b.
jbi_w128 jbi_w2_mul64(int64_t a, int64_t b)
{
    const uint64_t m = 0xfffffffful;
    uint64_t ua = uint64_t(a), ub = uint64_t(b);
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

// a >> s, logical, s in 0..127.
jbi_w128 jbi_w2_shr(jbi_w128 a, int s)
{
    if (s == 0)
        return a;
    if (s < 64)
        return jbi_w2_make(a.lo >> s | a.hi << (64 - s), a.hi >> s);
    return jbi_w2_make(a.hi >> (s - 64), 0ul);
}

// floor(a / 2^s), s in 0..127: an arithmetic shift on unsigned words.
jbi_w128 jbi_w2_sar(jbi_w128 a, int s)
{
    uint64_t fill = (a.hi >> 63) != 0ul ? ~0ul : 0ul;

    if (s == 0)
        return a;
    if (s < 64)
        return jbi_w2_make(a.lo >> s | a.hi << (64 - s), a.hi >> s | fill << (64 - s));
    if (s == 64)
        return jbi_w2_make(a.hi, fill);
    return jbi_w2_make(a.hi >> (s - 64) | fill << (128 - s), fill);
}

// a > 0, a < 0.
bool jbi_w2_pos(jbi_w128 a)
{
    return (a.hi >> 63) == 0ul && (a.hi | a.lo) != 0ul;
}

bool jbi_w2_neg(jbi_w128 a)
{
    return (a.hi >> 63) != 0ul;
}

// a < b, signed.
bool jbi_w2_lt(jbi_w128 a, jbi_w128 b)
{
    uint64_t sign = 1ul << 63;

    return (a.hi ^ sign) != (b.hi ^ sign) ? (a.hi ^ sign) < (b.hi ^ sign) : a.lo < b.lo;
}

// The significant bits of a >= 0: 0 for 0, else 128 less its leading
// zeros.
int jbi_w2_bitlen(jbi_w128 a)
{
    return a.hi != 0ul ? 128 - jbi_w_clz64(a.hi) : 64 - jbi_w_clz64(a.lo);
}

// a held to [lo, hi] (lo <= hi), as an int64.
int64_t jbi_w2_clamp64(jbi_w128 a, int64_t lo, int64_t hi)
{
    if (jbi_w2_lt(a, jbi_w2_from64(lo)))
        return lo;
    if (jbi_w2_lt(jbi_w2_from64(hi), a))
        return hi;
    return jbi_w_from_u64(a.lo);
}
