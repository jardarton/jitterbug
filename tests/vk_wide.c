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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "raster/wide.h"
#include "vk/vk.h"
#include "wide_vectors.h"

static const uint32_t spirv[] = {
#include "vk_wide.spv.inc"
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
