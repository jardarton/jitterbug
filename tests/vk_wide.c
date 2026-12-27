/*
 * vk_wide: src/vk/shaders/wide.glsl on the device against the C helpers
 * of src/raster/wide.h it mirrors. Every boundary vector of
 * tests/wide_vectors.h (each also checked against its expected column)
 * and random inputs of the shapes tests/raster_wide.c draws (uniform
 * words, small values, powers of two and their neighbours, sign-extended
 * and negated values) go through each operation in one compute shader
 * (vk_wide.comp), run by the Vulkan backend's device
 * (jbi_vk_run_compute), and every result must equal both the two-word C
 * helper's (jbi_w2_*) and the __int128 one's (jbi_w_*).
 *
 *   test_vk_wide [--validation]
 *
 * --validation runs with Khronos' validation layer and fails on any
 * error it reports. Exit status 0 when every case matches.
 */
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/prim.h"
#include "raster/persp.h"
#include "raster/wide.h"
#include "vk/vk.h"
#include "wide_vectors.h"

static const uint32_t spirv[] = {
#include "vk_wide.spv.inc"
};

static const uint32_t spirv_persp[] = {
#include "vk_persp.spv.inc"
};

typedef uint64_t u64;
typedef int64_t i64;

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* The shader's operations (vk_wide.comp). */
enum {
    OP_ADD,
    OP_MUL32,
    OP_MUL64,
    OP_SHIFT,
    OP_BITS,
    OP_LT,
    OP_CLAMP,
    OP_CLZ,
    OP_WRAP,
    OP_DIV,
    OP_TDIV,
    OP_WORDS64,
    OP_SHL,
    OP_FROM,
    OP_SAR64,
    OP_JOIN,
    OPS,
};

static const char *const op_names[OPS] = {"add",   "mul32", "mul64", "shift", "bits", "lt",
                                          "clamp", "clz64", "wrap64", "div64", "tdiv64", "words64",
                                          "shl64", "from64", "sar64", "join"};

enum { RANDOM = 20000, MAX_CASES = 32768 };

typedef struct {
    u64 w[8];
} kase;

static kase cases[MAX_CASES];
static int ncases;
static long long checks, failures, validation_errors;

static void on_log(void *user, const char *message)
{
    (void)user;
    if (strstr(message, "Vulkan validation error") != NULL)
        ++validation_errors;
    printf("%s\n", message);
}

static kase *add_case(u64 a, u64 b, u64 c, u64 d)
{
    kase *k = &cases[ncases++];

    memset(k, 0, sizeof *k);
    k->w[0] = a;
    k->w[1] = b;
    k->w[2] = c;
    k->w[3] = d;
    return k;
}

static i64 s64(u64 u)
{
    return jbi_w_from_u64(u);
}

static int eqw(jbi_w128 a, u64 lo, u64 hi)
{
    return a.lo == lo && a.hi == hi;
}

static void check(int ok, int op, int i, const char *what)
{
    ++checks;
    if (!ok && ++failures <= 30) {
        const kase *k = &cases[i];

        printf("FAIL %s case %d (%s): in %016llx %016llx %016llx %016llx, device %016llx "
               "%016llx %016llx %016llx\n",
               op_names[op], i, what, (unsigned long long)k->w[0], (unsigned long long)k->w[1],
               (unsigned long long)k->w[2], (unsigned long long)k->w[3],
               (unsigned long long)k->w[4], (unsigned long long)k->w[5],
               (unsigned long long)k->w[6], (unsigned long long)k->w[7]);
    }
}

/* ------------------------------------------------------------------------ */
/* Random inputs, as tests/raster_wide.c draws them */

static u64 rng = 0x2545f4914f6cdd1du;

static u64 next(void)
{
    u64 z = (rng += 0x9e3779b97f4a7c15u);

    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9u;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebu;
    return z ^ (z >> 31);
}

static u64 word(void)
{
    u64 k = next() % 6, r = next();
    int b = (int)(next() % 64);

    switch (k) {
    case 0: return r;
    case 1: return r & 0xff;
    case 2: return (u64)1 << b;
    case 3: return ((u64)1 << b) - 1;
    case 4: return ~(((u64)1 << b) - 1);
    default: return r >> b;
    }
}

/* A 128-bit value: sign-extended 64 bits, negated, or two words. */
static jbi_w128 wide(void)
{
    u64 k = next() % 4, lo = word();

    if (k == 0)
        return jbi_w2_from64(s64(lo));
    if (k == 1) {
        jbi_w128 v = jbi_w2_make(lo, word() >> 1);

        /* -v = ~v + 1 */
        return jbi_w2_add(jbi_w2_make(~v.lo, ~v.hi), jbi_w2_make(1, 0));
    }
    return jbi_w2_make(lo, word());
}

/* ------------------------------------------------------------------------ */
/* The cases of each operation */

/* The cases of op, the vectors first; returns how many are vectors. */
static int build(int op)
{
    size_t i;
    int n, rows;

    ncases = 0;
    switch (op) {
    case OP_ADD:
        for (i = 0; i < COUNT(jbt_wide_add); ++i)
            add_case(jbt_wide_add[i][0], jbt_wide_add[i][1], jbt_wide_add[i][2],
                     jbt_wide_add[i][3]);
        break;
    case OP_MUL32:
        for (i = 0; i < COUNT(jbt_wide_mul32); ++i)
            add_case(jbt_wide_mul32[i][0], jbt_wide_mul32[i][1], jbt_wide_mul32[i][2], 0);
        break;
    case OP_MUL64:
        for (i = 0; i < COUNT(jbt_wide_mul64); ++i)
            add_case(jbt_wide_mul64[i][0], jbt_wide_mul64[i][1], 0, 0);
        break;
    case OP_SHIFT:
        for (i = 0; i < COUNT(jbt_wide_shift); ++i)
            add_case(jbt_wide_shift[i][0], jbt_wide_shift[i][1], jbt_wide_shift[i][2], 0);
        break;
    case OP_BITS:
        for (i = 0; i < COUNT(jbt_wide_bits); ++i)
            add_case(jbt_wide_bits[i][0], jbt_wide_bits[i][1], 0, 0);
        break;
    case OP_LT:
        for (i = 0; i < COUNT(jbt_wide_lt); ++i)
            add_case(jbt_wide_lt[i][0], jbt_wide_lt[i][1], jbt_wide_lt[i][2], jbt_wide_lt[i][3]);
        break;
    case OP_CLAMP:
        for (i = 0; i < COUNT(jbt_wide_clamp); ++i)
            add_case(jbt_wide_clamp[i][0], jbt_wide_clamp[i][1], jbt_wide_clamp[i][2],
                     jbt_wide_clamp[i][3]);
        break;
    case OP_CLZ:
        for (i = 0; i < COUNT(jbt_wide_clz64); ++i)
            add_case(jbt_wide_clz64[i][0], 0, 0, 0);
        break;
    case OP_WRAP:
        for (i = 0; i < COUNT(jbt_wide_wrap64); ++i)
            add_case(jbt_wide_wrap64[i][0], jbt_wide_wrap64[i][1], 0, 0);
        break;
    case OP_DIV:
        for (i = 0; i < COUNT(jbt_wide_div64); ++i)
            add_case(jbt_wide_div64[i][0], jbt_wide_div64[i][1], 0, 0);
        break;
    case OP_TDIV:
        for (i = 0; i < COUNT(jbt_wide_tdiv64); ++i)
            add_case(jbt_wide_tdiv64[i][0], jbt_wide_tdiv64[i][1], 0, 0);
        break;
    case OP_SHL:
        for (i = 0; i < COUNT(jbt_wide_shl64); ++i)
            add_case(jbt_wide_shl64[i][0], jbt_wide_shl64[i][1], 0, 0);
        break;
    case OP_SAR64:
        for (i = 0; i < COUNT(jbt_wide_sar64); ++i)
            add_case(jbt_wide_sar64[i][0], jbt_wide_sar64[i][1], 0, 0);
        break;
    case OP_JOIN: /* the add vectors' first inputs */
        for (i = 0; i < COUNT(jbt_wide_add); ++i)
            add_case(jbt_wide_add[i][0], jbt_wide_add[i][1], 0, 0);
        break;
    case OP_WORDS64: /* both columns of the wrapping vectors' inputs */
        for (i = 0; i < COUNT(jbt_wide_wrap64); ++i) {
            add_case(jbt_wide_wrap64[i][0], 0, 0, 0);
            add_case(jbt_wide_wrap64[i][1], 0, 0, 0);
        }
        break;
    default:
        break;
    }
    rows = ncases;
    for (n = 0; n < RANDOM && ncases < MAX_CASES; ++n) {
        jbi_w128 a = wide(), b = wide();
        u64 x = word(), y = word();

        switch (op) {
        case OP_ADD:
        case OP_LT:
        case OP_JOIN:
            add_case(a.lo, a.hi, b.lo, b.hi);
            break;
        case OP_MUL32:
            add_case(a.lo, a.hi, (u64)(i64)(int32_t)(uint32_t)next(), 0);
            break;
        case OP_SHIFT:
            add_case(a.lo, a.hi, next() % 128, 0);
            break;
        case OP_SHL:
        case OP_SAR64:
            add_case(x, next() % 64, 0, 0);
            break;
        case OP_CLAMP: {
            i64 lo = s64(x), hi = s64(y);

            if (lo > hi) {
                i64 t = lo;
                lo = hi;
                hi = t;
            }
            add_case(a.lo, a.hi, (u64)lo, (u64)hi);
            break;
        }
        case OP_DIV: {
            /* d > 0, and n not INT64_MIN (the ceiling negates it). */
            i64 d = s64(y) & INT64_MAX;

            if (d == 0)
                d = 1;
            if (x == (u64)1 << 63)
                ++x;
            add_case(x, (u64)d, 0, 0);
            break;
        }
        case OP_TDIV:
            if (y == 0)
                y = 1;
            if (x == (u64)1 << 63 && y == UINT64_MAX)
                ++x;
            add_case(x, y, 0, 0);
            break;
        default: /* mul64, bits, clz, wrap, from */
            add_case(next() % 2 ? a.lo : x, next() % 2 ? b.lo : y, 0, 0);
            if (op == OP_BITS) {
                cases[ncases - 1].w[0] = a.lo;
                cases[ncases - 1].w[1] = a.hi;
            }
            break;
        }
    }
    return rows;
}

/* Every case of op as the device computed it, against the C helpers and,
   for vector rows (i < rows), the vector's expected columns. */
static void verify(int op, int rows)
{
    for (int i = 0; i < ncases; ++i) {
        const u64 *w = cases[i].w;
        jbi_w128 a = jbi_w2_make(w[0], w[1]);
        int row = i < rows;

        switch (op) {
        case OP_ADD: {
            jbi_w128 e = jbi_w2_add(a, jbi_w2_make(w[2], w[3]));
            jbi_i128 n = jbi_w_add(jbi_w_value(a), jbi_w_value(jbi_w2_make(w[2], w[3])));

            check(eqw(e, w[4], w[5]) && jbi_w_eq(jbi_w_value(jbi_w2_make(w[4], w[5])), n), op, i,
                  "C helpers");
            if (row)
                check(w[4] == jbt_wide_add[i][4] && w[5] == jbt_wide_add[i][5], op, i, "vector");
            break;
        }
        case OP_MUL32: {
            int32_t m = (int32_t)(uint32_t)w[2];
            jbi_w128 e = jbi_w2_mul32(a, m);

            check(eqw(e, w[4], w[5]) &&
                      jbi_w_eq(jbi_w_value(jbi_w2_make(w[4], w[5])),
                               jbi_w_mul32(jbi_w_value(a), m)),
                  op, i, "C helpers");
            if (row)
                check(w[4] == jbt_wide_mul32[i][3] && w[5] == jbt_wide_mul32[i][4], op, i,
                      "vector");
            break;
        }
        case OP_MUL64: {
            jbi_w128 e = jbi_w2_mul64(s64(w[0]), s64(w[1]));

            check(eqw(e, w[4], w[5]) &&
                      jbi_w_eq(jbi_w_value(jbi_w2_make(w[4], w[5])),
                               jbi_w_mul64(s64(w[0]), s64(w[1]))),
                  op, i, "C helpers");
            if (row)
                check(w[4] == jbt_wide_mul64[i][2] && w[5] == jbt_wide_mul64[i][3], op, i,
                      "vector");
            break;
        }
        case OP_SHIFT: {
            int s = (int)w[2];

            check(eqw(jbi_w2_shr(a, s), w[4], w[5]) && eqw(jbi_w2_sar(a, s), w[6], w[7]) &&
                      jbi_w_eq(jbi_w_value(jbi_w2_make(w[6], w[7])),
                               jbi_w_sar(jbi_w_value(a), s)),
                  op, i, "C helpers");
            if (row)
                check(w[4] == jbt_wide_shift[i][3] && w[5] == jbt_wide_shift[i][4] &&
                          w[6] == jbt_wide_shift[i][5] && w[7] == jbt_wide_shift[i][6],
                      op, i, "vector");
            break;
        }
        case OP_BITS: {
            /* bitlen is defined for a >= 0 only. */
            int nonneg = !jbi_w2_neg(a);

            check((!nonneg || (int)w[4] == jbi_w2_bitlen(a)) &&
                      (!nonneg || (int)w[4] == jbi_w_bitlen(jbi_w_value(a))) &&
                      (int)w[5] == jbi_w2_pos(a) && (int)w[6] == jbi_w2_neg(a) &&
                      (int)w[5] == jbi_w_pos(jbi_w_value(a)),
                  op, i, "C helpers");
            if (row)
                check((!nonneg || w[4] == jbt_wide_bits[i][2]) && w[5] == jbt_wide_bits[i][3] &&
                          w[6] == jbt_wide_bits[i][4],
                      op, i, "vector");
            break;
        }
        case OP_LT: {
            jbi_w128 b = jbi_w2_make(w[2], w[3]);

            check((int)w[4] == jbi_w2_lt(a, b) &&
                      (int)w[4] == jbi_w_lt(jbi_w_value(a), jbi_w_value(b)),
                  op, i, "C helpers");
            if (row)
                check(w[4] == jbt_wide_lt[i][4], op, i, "vector");
            break;
        }
        case OP_CLAMP: {
            i64 lo = s64(w[2]), hi = s64(w[3]);

            check(s64(w[4]) == jbi_w2_clamp64(a, lo, hi) &&
                      s64(w[4]) == jbi_w_clamp64(jbi_w_value(a), lo, hi),
                  op, i, "C helpers");
            if (row)
                check(w[4] == jbt_wide_clamp[i][4], op, i, "vector");
            break;
        }
        case OP_CLZ: {
            uint32_t low = (uint32_t)w[0];

            check((int)w[4] == jbi_w_clz64(w[0]) &&
                      (low == 0 ? w[5] == 0 : (int)w[5] == jbi_w_msb32(low)),
                  op, i, "C helpers");
            if (row)
                check(w[4] == jbt_wide_clz64[i][1], op, i, "vector");
            break;
        }
        case OP_WRAP:
            check(s64(w[4]) == jbi_w_addw64(s64(w[0]), s64(w[1])) &&
                      s64(w[5]) == jbi_w_mulw64(s64(w[0]), s64(w[1])) &&
                      s64(w[6]) == jbi_w_subw64(s64(w[0]), s64(w[1])),
                  op, i, "C helpers");
            if (row)
                check(w[4] == jbt_wide_wrap64[i][2] && w[5] == jbt_wide_wrap64[i][3] &&
                          w[6] == jbt_wide_wrap64[i][4],
                      op, i, "vector");
            break;
        case OP_SHL:
            check(w[4] == jbi_w_shl64(w[0], (int)w[1]), op, i, "C helpers");
            if (row)
                check(w[4] == jbt_wide_shl64[i][2], op, i, "vector");
            break;
        case OP_JOIN: {
            jbi_w128 e = jbi_w2_join((uint32_t)w[0], (uint32_t)(w[0] >> 32), (uint32_t)w[1],
                                     (uint32_t)(w[1] >> 32));

            check(eqw(e, w[4], w[5]) && e.lo == w[0] && e.hi == w[1], op, i, "C helpers");
            break;
        }
        case OP_SAR64:
            check(s64(w[4]) == jbi_w_sar64(s64(w[0]), (int)w[1]), op, i, "C helpers");
            if (row)
                check(w[4] == jbt_wide_sar64[i][2], op, i, "vector");
            break;
        case OP_DIV: {
            i64 n = s64(w[0]), d = s64(w[1]);

            check(s64(w[4]) == jbi_w_floordiv64(n, d) && s64(w[5]) == jbi_w_ceildiv64(n, d) &&
                      s64(w[6]) == jbi_w_tdiv64(n, d) && w[7] == jbi_w_udiv64(w[0], w[1]),
                  op, i, "C helpers");
            if (row)
                check(w[4] == jbt_wide_div64[i][2] && w[5] == jbt_wide_div64[i][3] &&
                          w[6] == jbt_wide_div64[i][4] && w[7] == jbt_wide_div64[i][5],
                      op, i, "vector");
            break;
        }
        case OP_TDIV:
            check(s64(w[4]) == jbi_w_tdiv64(s64(w[0]), s64(w[1])), op, i, "C helpers");
            if (row)
                check(w[4] == jbt_wide_tdiv64[i][2], op, i, "vector");
            break;
        case OP_WORDS64: {
            i64 v = s64(w[0]);
            int32_t lo = (int32_t)(uint32_t)w[0];

            /* and against what each means: the value itself, its floor
               over 2^32, the low half sign-extended */
            check(s64(w[4]) == jbi_w_join64((uint32_t)w[0], (uint32_t)(w[0] >> 32)) &&
                      s64(w[4]) == v && s64(w[5]) == jbi_w_hi32(v) &&
                      s64(w[5]) == jbi_w_floordiv64(v, (i64)1 << 32) &&
                      s64(w[6]) == jbi_w_from32(lo) && s64(w[6]) == lo,
                  op, i, "C helpers");
            break;
        }
        default:
            check(eqw(jbi_w2_from64(s64(w[0])), w[4], w[5]) && s64(w[6]) == jbi_w_from_u64(w[1]),
                  op, i, "C helpers");
            break;
        }
    }
}

/* ------------------------------------------------------------------------ */
/*
 * The perspective-correct values and their divisions (src/vk/shaders/
 * persp.glsl, through vk_persp.comp) against src/raster/persp.h and exact
 * C division:
 *   - persp_recip, floor((2^62 - 1) / m), at m = 2^30 (the quotient one
 *     below 2^32, and 2^62 / m an integer), 2^31 - 1 (a prime that divides
 *     2^62 - 1: the quotient exactly an integer), their neighbours and at
 *     random, then at every m in [2^30, 2^31), each checked by its exact
 *     remainder on the device (seconds on lavapipe);
 *   - persp_quot and, for n < 2^39, persp_attr_quot, floor(n 2^22 / m),
 *     at the largest n and the least and greatest m, with exact integer
 *     quotients (each needs the correction), one below and one above,
 *     at random m;
 *   - persp_step for each length d from 1 to 64, both signs and both
 *     precisions, at every residue modulo d near zero and the largest
 *     magnitude, and at random. Check the depth reciprocal too.
 *   - divide.glsl's floor_div_est (the scaled line correction)
 *     given estimates at the edges of what it takes, within
 *     1 of the quotient: num / d exactly an integer j, with f j, the float
 *     just below j (the remainder then exactly d: its >=), and those
 *     nearest j - 1 and j + 1; num / d just below j (num = j d - 1) with f
 *     j (the remainder -1) and above; d from 1 to 2^31 - 1, num of either
 *     sign;
 *   - persp_at, all five values at once, against jbi_persp_rec_at: persp.h's
 *     two failures of 0.1's double evaluator (tests/persp_exact.c's
 *     counterexamples: the exact value 121 at 1x, and the scaled sliver
 *     whose W came out 0, at 2x to 8x), the strip witness outside a
 *     triangle where M = 2^20 (s < 0) and N has 121 bits, triangles whose
 *     N' persp_at_w's 64-bit sums alone would get wrong, and random
 *     triangles (general, slivers, small, maximal) at 1x to 8x with depths
 *     at their extremes, at their vertices (exact integers, which need
 *     persp_quot's correction), inside and around them and far outside.
 * Every value is the exact one, so a quotient one off anywhere fails.
 */

enum { PERSP_AT, PERSP_RECIP, PERSP_QUOT, PERSP_STEP, PERSP_SWEEP, PERSP_EST };
enum { PERSP_WORDS = 48, PERSP_MAX = 16384 };

static uint32_t pcases[PERSP_MAX][PERSP_WORDS];
static int npcases;

static const char *const persp_names[] = {"persp_at",   "persp_recip", "persp_quot",
                                          "persp_step", "sweep",       "floor_div_est"};

static uint32_t *add_pcase(void)
{
    uint32_t *c = pcases[npcases++];

    memset(c, 0, sizeof pcases[0]);
    return c;
}

static void put_u64(uint32_t *w, u64 v)
{
    w[0] = (uint32_t)v;
    w[1] = (uint32_t)(v >> 32);
}

static u64 get_u64(const uint32_t *w)
{
    return (u64)w[1] << 32 | w[0];
}

static void pcheck(int ok, int op, int i, const char *what)
{
    ++checks;
    if (!ok && ++failures <= 30) {
        const uint32_t *c = pcases[i];

        printf("FAIL %s case %d (%s): in %08x %08x %08x %08x, device %08x %08x %08x %08x\n",
               persp_names[op], i, what, c[0], c[1], c[2], c[3], c[38], c[39], c[40], c[41]);
    }
}

static u64 below_u(u64 n)
{
    return next() % n;
}

/* The inverse of a modulo odd m. */
static u64 inverse_mod(u64 a, u64 m)
{
    i64 t = 0, nt = 1, r = (i64)m, nr = (i64)(a % m);

    while (nr != 0) {
        i64 q = r / nr, x;

        x = t - q * nt, t = nt, nt = x;
        x = r - q * nr, r = nr, nr = x;
    }
    return (u64)(t < 0 ? t + (i64)m : t);
}

static void quot_case(u64 n, uint32_t m)
{
    uint32_t *c = add_pcase();

    put_u64(c, n);
    c[2] = m;
}

static void step_case(int delta, int d)
{
    for (int sign = -1; sign <= 1; sign += 2) {
        uint32_t *c = add_pcase();

        c[0] = (uint32_t)(sign * delta);
        c[1] = (uint32_t)d;
        c[2] = sign < 0 ? (uint32_t)delta : 0;
    }
}

static void build_persp_divisions(int op)
{
    static const uint32_t ms[] = {1u << 30, (1u << 30) + 1, (1u << 30) + 2, 0x7fffffffu,
                                  0x7ffffffeu, 0x7ffffffdu, 0x55555555u, 0x60000000u};
    const u64 nmax = ((u64)1 << 40) - 1;

    npcases = 0;
    if (op == PERSP_RECIP) {
        for (size_t i = 0; i < COUNT(ms); ++i)
            add_pcase()[0] = ms[i];
        while (npcases < 4096)
            add_pcase()[0] = (1u << 30) + (uint32_t)below_u(1u << 30);
        return;
    }
    if (op == PERSP_QUOT) {
        for (size_t i = 0; i < COUNT(ms); ++i) {
            quot_case(0, ms[i]);
            quot_case(1, ms[i]);
            quot_case(nmax, ms[i]);
            quot_case(nmax - 1, ms[i]);
            quot_case(((u64)1 << 39) - 1, ms[i]);
            quot_case(((u64)1 << 39) - 128, ms[i]);
            quot_case(((u64)1 << 39), ms[i]);
            quot_case((u64)ms[i] * 256 - 1, ms[i]);
            quot_case((u64)ms[i] * 256 - 128, ms[i]);
        }
        /* m = 2^30: n 2^22 / m = n / 256, an integer at multiples of 256
           and one below at 255 past them */
        for (int i = 0; i < 64; ++i) {
            u64 n = (below_u(nmax >> 8) << 8);

            quot_case(n, 1u << 30);
            quot_case(n + 255, 1u << 30);
            quot_case(n + 256, 1u << 30);
        }
        /* odd m: n 2^22 = q m exactly (n = j m), q m - 1 and q m + 1 */
        while (npcases < 6000) {
            uint32_t m = ((1u << 30) + (uint32_t)below_u(1u << 30)) | 1u;
            u64 inv = inverse_mod((u64)1 << 22, m), top = nmax / m;
            u64 j = below_u(top) + 1, lo = m - inv, hi = inv;

            quot_case(j * m, m);
            quot_case(lo + below_u(top) * m, m); /* n 2^22 = -1 modulo m */
            quot_case(hi + below_u(top) * m, m); /* +1 */
            quot_case(1 + below_u(nmax), m);
        }
        return;
    }
    /* Every entry of persp_colour_round. Vary the quotient's low
       two bits and every signed remainder, and try all four starting
       residues. Keep both endpoints positive. */
    for (int d = 1; d <= 8; ++d)
        for (int delta = 1 - 4 * d; delta < 4 * d; ++delta)
            for (int a = 32; a < 36; ++a) {
                uint32_t *c = add_pcase();

                c[0] = (uint32_t)delta;
                c[1] = (uint32_t)d;
                c[2] = (uint32_t)a;
            }
    for (int d = 1; d <= 64; ++d) {
        /* The largest rounding errors from the table are at the
           largest differences. Include every possible fractional
           quotient there, including the one nearest the next integer. */
        for (int i = 0; i < d; ++i) {
            step_case(i, d);
            step_case((1 << 30) - 1 - i, d);
        }
        step_case(255 << 22, d);
        step_case(d, d);
        step_case(d + 1, d);
        for (int i = 0; i < 48; ++i)
            step_case((int)below_u(1u << 30), d);
    }
}

static uint32_t float_bits(float f)
{
    uint32_t u;

    memcpy(&u, &f, sizeof u);
    return u;
}

static void est_case(i64 num, int32_t d, float f)
{
    uint32_t *c = add_pcase();

    put_u64(c, (u64)num);
    c[2] = (uint32_t)d;
    c[3] = float_bits(f);
}

static void build_est(void)
{
    npcases = 0;
    while (npcases < 8000) {
        int32_t d = (int32_t)(next() % 4 == 0 ? 0x7fffffffu - (uint32_t)below_u(3)
                              : next() % 3 == 0 ? 1 + below_u(64)
                                                : 1 + below_u(0x7fffffffu));
        /* the quotient, an integer exact as a float, of either sign */
        i64 j = (i64)below_u((u64)1 << (1 + next() % 20)) * (next() & 1 ? 1 : -1);
        float fj = (float)j;

        est_case(j * d, d, fj);
        est_case(j * d, d, nextafterf(fj, -INFINITY));         /* remainder d */
        est_case(j * d, d, nextafterf(fj - 1.0f, INFINITY));   /* near j - 1 */
        est_case(j * d, d, nextafterf(fj + 1.0f, -INFINITY));  /* near j + 1 */
        est_case(j * d - 1, d, fj);                            /* remainder -1 */
        est_case(j * d - 1, d, nextafterf(fj - 1.0f, INFINITY));
        est_case(j * d + d - 1, d, fj + 0.5f);
        est_case(j * d + d - 1, d, nextafterf(fj + 1.0f, -INFINITY));
    }
}

static void verify_persp_divisions(int op)
{
    for (int i = 0; i < npcases; ++i) {
        const uint32_t *c = pcases[i];

        if (op == PERSP_EST) {
            i64 num = s64(get_u64(c)), d = (int32_t)c[2], q = jbi_w_floordiv64(num, d);

            pcheck((i64)(int32_t)c[38] == q && s64(get_u64(c + 39)) == num - q * d, op, i,
                   "exact");
        } else if (op == PERSP_RECIP) {
            pcheck(c[38] == (uint32_t)((((u64)1 << 62) - 1) / c[0]), op, i, "exact");
        } else if (op == PERSP_QUOT) {
            u64 n = get_u64(c);

            pcheck(c[38] == (uint32_t)((((u64)1 << 62) - 1) / c[2]) &&
                       c[39] == (uint32_t)((n << 22) / c[2]),
                   op, i, "exact");
            if (n < ((u64)1 << 39))
                pcheck(c[40] == (uint32_t)((n << 22) / c[2]), op, i, "attribute");
            if ((n >> 8) < c[2])
                pcheck(c[41] == (uint32_t)((n << 22) / c[2]), op, i, "covered attribute");
        } else {
            i64 delta = (int32_t)c[0], d = c[1];

            pcheck(s64(get_u64(c + 38)) == delta * (1 << 10) / d, op, i, "1x");
            pcheck(s64(get_u64(c + 40)) == delta * (1 << 18) / d, op, i, "scaled");
            pcheck(c[42] == UINT32_MAX / c[1], op, i, "depth reciprocal");
            if (d <= 8) {
                /* At length eight the next segment owns k = 8. */
                for (int k = 0; k <= d && k < 8; ++k) {
                    uint32_t q = (c[2] << 2) + c[45] + (uint32_t)k * c[46];
                    i64 want = (i64)c[2] * (1 << 18) + k * (delta * (1 << 18) / d);

                    pcheck((q >> 4) == (uint32_t)(want >> 20), op, i, "Q24 scaled colour");
                }
            }
            if (d <= 4) {
                /* Compare even the low Q22 units, starting at the
                   higher endpoint for a negative difference. */
                i64 a = delta < 0 ? -delta : 0;

                for (int k = 0; k <= d; ++k) {
                    uint32_t q = ((uint32_t)a << 2) + c[43] + (uint32_t)k * c[44];
                    i64 want = a * 1024 + k * (delta * 1024 / d);

                    pcheck((q >> 2) == (uint32_t)(want >> 10), op, i, "Q24 segment");
                }
            }
        }
    }
}

/* A perspective case: the record of triangle (X, Y) (1/256 pixel of the
   pass) with depths z and attributes pa (u, v, r, g, b of each vertex),
   at point (x, y) of a pass with frac fractional bits; 0 if its area is
   zero. */
static int at_case(const i64 *X, const i64 *Y, const int *z, uint8_t pa[3][5], int gouraud,
                   int x, int y, int frac)
{
    jbi_prim p;
    jbi_persp_rec r;
    uint32_t *c;

    memset(&p, 0, sizeof p);
    for (int i = 0; i < 3; ++i) {
        p.u.tri.z[i] = z[i];
        memcpy(p.u.tri.pattr[i], pa[i], 5);
    }
    if (!jbi_persp_rec_setup(&r, &p, X, Y, gouraud, 4))
        return 0;
    c = add_pcase();
    memcpy(c, &r, sizeof r);
    c[34] = (uint32_t)x;
    c[35] = (uint32_t)y;
    c[36] = (uint32_t)frac;
    return 1;
}

static int pick_depth(void)
{
    static const int ext[] = {1, 2, 3, 255, 65535, 65536, 1 << 30, INT_MAX - 1, INT_MAX};

    switch (next() % 4) {
    case 0: return ext[next() % COUNT(ext)];
    case 1: return 1 + (int)below_u(65535);
    case 2: return 1 + (int)(next() >> (33 + next() % 31));
    default: return 1 + (int)below_u(INT_MAX);
    }
}

static long at_specials, at_carries;

static void build_persp_at(void)
{
    npcases = 0;
    /* At 1x, pixel (132, 126) has the exact value 121 (u), which 0.1's
       double code gave as 121 - 2^-16 */
    {
        static const i64 X[3] = {0, 242 * 256, 583 * 256}, Y[3] = {0, 231 * 256, 0};
        static const int z[3] = {INT_MAX, INT_MAX, 1};
        uint8_t pa[3][5] = {{1}, {221}, {204}};

        at_case(X, Y, z, pa, 0, 132, 126, 32);
    }
    /* Scaled, the middle vertex covered with the exact value 255, where
       0.1's double code had W = 0 */
    for (int n = 2; n <= 8; ++n) {
        i64 X[3] = {6001ll * n, 256000ll * n, 256002ll * n};
        i64 Y[3] = {696ll * n, 125696ll * n, 125697ll * n};
        static const int z[3] = {1, INT_MAX, 1};
        uint8_t pa[3][5] = {{0}, {255}, {0}};

        at_case(X, Y, z, pa, 0, 1000 * n, 491 * n, 40);
    }
    /* The strip witness: M = 2^20 (s = -10) outside the triangle, N_u of
       121 bits, so u saturates */
    {
        static const i64 X[3] = {0, 262144 * 2, 0}, Y[3] = {0, 0, 2};
        static const int z[3] = {2147483520, 2147483522, 2147483521};
        uint8_t pa[3][5] = {{0}, {0}, {255}};

        at_case(X, Y, z, pa, 0, 1024, 16777215, 40);
    }
    at_specials = npcases;
    /* u's N_k at most a few hundred units of 2^(s - 32) above a multiple of 2^s, with
       bits below that unit in the products it sums: persp_at_w's 32
       fractional bits fall short of the multiple, and N', and here u too,
       are one too small unless it takes them from N_k (found by solving
       for the third depth) */
    {
        static const struct {
            int n;
            i64 X[3], Y[3];
            int z[3], u[3], x, y;
        } t[] = {
            {5, {37670, 48620, 44280}, {31730, 42500, 3150}, {568, 53533, 252018931},
             {59, 190, 118}, 155, 115},
            {3, {29511, 1326, 3312}, {13518, 27795, 20433}, {1651, 273, 741911997},
             {174, 114, 106}, 24, 81},
            {7, {10626, 51163, 50435}, {4977, 52122, 54019}, {49, 91614, 500002448},
             {123, 86, 97}, 126, 119},
            {2, {18934, 12804, 3216}, {1276, 16950, 7114}, {29562, 278, 701134365},
             {223, 99, 174}, 66, 18},
            {3, {29529, 4521, 27762}, {19929, 9768, 12747}, {226562, 90616, 49789431},
             {171, 244, 208}, 87, 54},
            {7, {39781, 35574, 59710}, {21021, 71428, 46403}, {121, 15729, 52465505},
             {252, 10, 211}, 168, 217},
        };

        for (size_t i = 0; i < COUNT(t); ++i) {
            uint8_t pa[3][5] = {{0}};

            for (int v = 0; v < 3; ++v)
                pa[v][0] = (uint8_t)t[i].u[v];
            at_case(t[i].X, t[i].Y, t[i].z, pa, 1, t[i].x, t[i].y, 40);
        }
    }
    at_carries = npcases;
    while (npcases < PERSP_MAX - 16) {
        int n = 1 + (int)(next() % 8), kind = (int)(next() % 4), vx[3], vy[3], z[3];
        int frac = n == 1 ? 32 : 40, gouraud = (int)(next() & 1);
        uint8_t pa[3][5];
        i64 X[3], Y[3];

        /* integer vertices in -2048..2046, at most 1023 by 511 apart */
        vx[0] = (int)below_u(4095) - 2048;
        vy[0] = (int)below_u(4095) - 2048;
        for (int i = 1; i < 3; ++i) {
            int rx = kind == 2 ? 3 : 1023, ry = kind == 2 ? 3 : 511;

            vx[i] = vx[0] + (int)below_u(2 * rx + 1) - rx;
            vy[i] = vy[0] + (int)below_u(2 * ry + 1) - ry;
            if (kind == 3) { /* the greatest extents */
                vx[i] = vx[0] + (i == 1 ? 1023 : (int)below_u(1024));
                vy[i] = vy[0] + (i == 2 ? 511 : (int)below_u(512));
            }
        }
        if (kind == 1) { /* a sliver: the third vertex near the first two's line */
            vx[2] = vx[0] + (vx[1] - vx[0]) / 2 + (int)below_u(3) - 1;
            vy[2] = vy[0] + (vy[1] - vy[0]) / 2 + (int)below_u(3) - 1;
        }
        for (int i = 0; i < 3; ++i) {
            /* scaled: a precise position within 288 of the pixel */
            int sx = n == 1 ? 0 : (int)below_u(577) - 288, sy = n == 1 ? 0 : (int)below_u(577) - 288;

            if (vx[i] < -2048 || vx[i] > 2046 || vy[i] < -2048 || vy[i] > 2046)
                vx[i] = vx[0], vy[i] = vy[0];
            X[i] = ((i64)vx[i] * 256 + sx) * n;
            Y[i] = ((i64)vy[i] * 256 + sy) * n;
            z[i] = pick_depth();
            for (int k = 0; k < 5; ++k)
                pa[i][k] = (uint8_t)(next() & 1 ? 255 * (next() & 1) : next() & 255);
        }
        for (int j = 0; j < 8; ++j) {
            int x, y, v = (int)(next() % 3);

            switch (j) {
            case 0: /* a vertex, at 1x its exact value */
                x = (int)jbi_persp_floor256(X[v]);
                y = (int)jbi_persp_floor256(Y[v]);
                break;
            case 1: /* far outside, within 2^24 pixels */
                x = (int)jbi_persp_floor256(X[0]) + (int)below_u(1 << 25) - (1 << 24);
                y = (int)jbi_persp_floor256(Y[0]) + (int)below_u(1 << 25) - (1 << 24);
                break;
            default: { /* in and about the triangle */
                i64 x0 = X[0], x1 = X[0], y0 = Y[0], y1 = Y[0];

                for (int i = 1; i < 3; ++i) {
                    x0 = X[i] < x0 ? X[i] : x0, x1 = X[i] > x1 ? X[i] : x1;
                    y0 = Y[i] < y0 ? Y[i] : y0, y1 = Y[i] > y1 ? Y[i] : y1;
                }
                x = (int)jbi_persp_floor256(x0) - 2 +
                    (int)below_u((u64)(jbi_persp_floor256(x1) - jbi_persp_floor256(x0)) + 5);
                y = (int)jbi_persp_floor256(y0) - 2 +
                    (int)below_u((u64)(jbi_persp_floor256(y1) - jbi_persp_floor256(y0)) + 5);
                break;
            }
            }
            if (!at_case(X, Y, z, pa, gouraud, x, y, frac))
                break;
        }
    }
}

static void verify_persp_at(void)
{
    for (int i = 0; i < npcases; ++i) {
        const uint32_t *c = pcases[i];
        jbi_persp_rec r;
        long long out[JBI_PERSP_ATTRS] = {0, 0, 0, 0, 0};
        int frac = (int)c[36], ok = 1;

        memcpy(&r, c, sizeof r);
        jbi_persp_rec_at(&r, (int)c[34], (int)c[35], frac, (i64)1 << (frac - 16), out);
        for (int k = 0; k < JBI_PERSP_ATTRS; ++k)
            ok &= (long long)s64(get_u64(c + 38 + 2 * k)) == (k < r.count ? out[k] : 0);
        if (i == 0) /* 121 + 2^-16 */
            ok &= out[0] == (121ll << 32) + 65536;
        else if (i < at_specials - 1) /* 255 */
            ok &= out[0] == 255ll << 40;
        else if (i == at_specials - 1) /* u saturates, v is 0 */
            ok &= out[0] == 255ll << 40 && out[1] == 0;
        pcheck(ok, PERSP_AT, i,
               i < at_specials  ? "special"
               : i < at_carries ? "carry"
                                : "random");
    }
}

/* persp_recip at every m in [2^30, 2^31), checked on the device. */
static void persp_sweep(jbi_vk *v)
{
    enum { PER = 256, GROUPS = 4096, SPAN = 64 * PER * GROUPS }; /* 2^26 m a run */
    uint32_t wrong = 0, least = UINT32_MAX;
    long runs = 0;

    for (u64 from = (u64)1 << 30; from < (u64)1 << 31; from += SPAN) {
        uint32_t push[4] = {PERSP_SWEEP, 0, (uint32_t)from, PER}, out[2] = {0, UINT32_MAX};

        if (!jbi_vk_run_compute(v, spirv_persp, sizeof spirv_persp, out, sizeof out, push,
                                sizeof push, GROUPS)) {
            printf("FAIL: the shader did not run for persp_recip's sweep\n");
            ++failures;
            return;
        }
        wrong += out[0];
        least = out[1] < least ? out[1] : least;
        ++runs;
    }
    ++checks;
    if (wrong != 0) {
        ++failures;
        printf("FAIL persp_recip: %u of every m wrong, the least %08x\n", wrong, least);
    }
    printf("%-13s %ld m, every one in [2^30, 2^31), %u wrong\n", "recip sweep", runs * SPAN,
           wrong);
}

static void run_persp(jbi_vk *v)
{
    for (int op = PERSP_AT; op <= PERSP_EST; ++op) {
        uint32_t push[4];

        if (op == PERSP_SWEEP)
            continue;
        if (op == PERSP_AT)
            build_persp_at();
        else if (op == PERSP_EST)
            build_est();
        else
            build_persp_divisions(op);
        push[0] = (uint32_t)op;
        push[1] = (uint32_t)npcases;
        push[2] = push[3] = 0;
        if (!jbi_vk_run_compute(v, spirv_persp, sizeof spirv_persp, pcases,
                                (size_t)npcases * sizeof pcases[0], push, sizeof push,
                                (uint32_t)(npcases + 63) / 64)) {
            printf("FAIL: the shader did not run for %s\n", persp_names[op]);
            ++failures;
            continue;
        }
        if (op == PERSP_AT)
            verify_persp_at();
        else
            verify_persp_divisions(op);
        printf("%-13s %5d cases\n", persp_names[op], npcases);
    }
}

static void run_div_n(jbi_vk *v)
{
    /* Exhaustive check of scaled.glsl's div_n(x) = (x * ceil(2^18 / n)) >> 18
       for every scale n = 1..8 and every coordinate x = 0..8191. */
    uint64_t total = 0;

    for (int half = 0; half < 2; ++half) {
        uint32_t push[2];
        int n0 = half == 0 ? 1 : 5;
        int n1 = half == 0 ? 4 : 8;

        ncases = 0;
        for (int n = n0; n <= n1; ++n) {
            uint32_t rcp = ((1u << 18) + (uint32_t)n - 1u) / (uint32_t)n;

            for (int x = 0; x < 8192; ++x)
                add_case((u64)x, (u64)rcp, (u64)n, 0);
        }
        push[0] = 16u;
        push[1] = (uint32_t)ncases;
        if (!jbi_vk_run_compute(v, spirv, sizeof spirv, cases, (size_t)ncases * sizeof *cases,
                                push, sizeof push, (uint32_t)(ncases + 63) / 64)) {
            printf("FAIL: the shader did not run for div_n (%dx..%dx)\n", n0, n1);
            ++failures;
            return;
        }
        for (int i = 0; i < ncases; ++i) {
            uint64_t want = cases[i].w[0] / cases[i].w[2];

            ++checks;
            ++total;
            if (cases[i].w[4] != want && ++failures <= 30)
                printf("FAIL div_n(%llu, %llu): got %llu, want %llu\n",
                       (unsigned long long)cases[i].w[0], (unsigned long long)cases[i].w[2],
                       (unsigned long long)cases[i].w[4], (unsigned long long)want);
        }
    }
    printf("div_n   %5llu exhaustive (1x..8x, 0..8191)\n", (unsigned long long)total);
}

int main(int argc, char **argv)
{
    jbi_config cfg;
    jbi_vk_options opt;
    jbi_backend *b;
    jbi_vk *v;
    int scale, result, op;

    /* Unbuffered, so that a run stopped from outside leaves its output
       (Windows' runtime has no line buffering). */
    setvbuf(stdout, NULL, _IONBF, 0);

    memset(&opt, 0, sizeof opt);
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--validation") == 0) {
            opt.validation = 1;
        } else {
            fprintf(stderr, "usage: test_vk_wide [--validation]\n");
            return 2;
        }
    }
    jbi_config_default(&cfg);
    cfg.log = on_log;
    b = jbi_vk_create(&cfg, &opt, &scale, &result);
    if (b == NULL) {
        printf("FAIL: no Vulkan backend (%s)\n",
               result == JBI_VK_NO_MEMORY ? "out of memory" : "unsupported");
        return 1;
    }
    v = jbi_vk_from(b);
    printf("device: %s\n", jbi_vk_device_name(v));
    for (op = 0; op < OPS; ++op) {
        uint32_t push[2];
        int rows;

        rows = build(op);
        push[0] = (uint32_t)op;
        push[1] = (uint32_t)ncases;
        if (!jbi_vk_run_compute(v, spirv, sizeof spirv, cases, (size_t)ncases * sizeof *cases,
                                push, sizeof push, (uint32_t)(ncases + 63) / 64)) {
            printf("FAIL: the shader did not run for %s\n", op_names[op]);
            ++failures;
            continue;
        }
        verify(op, rows);
        printf("%-7s %5d vectors, %5d random\n", op_names[op], rows, ncases - rows);
    }
    run_div_n(v);
    run_persp(v);
    persp_sweep(v);
    b->destroy(b);
    if (validation_errors > 0) {
        printf("FAIL: %ld validation errors\n", (long)validation_errors);
        return 1;
    }
    if (failures > 0) {
        printf("FAIL: %lld of %lld checks\n", failures, checks);
        return 1;
    }
    printf("ok: %lld checks\n", checks);
    return 0;
}
