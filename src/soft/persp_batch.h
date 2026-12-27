/*
 * Long runs of complete perspective segments (persp_x86.h).
 * Eight segments cover 32 pixels at 1x and 64 above it.
 * Put eight endpoints of one attribute in a vector. The last lane of
 * the previous group gives the first segment's left endpoint. Keep the
 * general row for the final piece, starting at a segment boundary.
 */
#define BATCH __attribute__((target("avx512f,avx512vl,avx512bw,avx512dq,avx512cd,avx512ifma")))

/* Eight reciprocal estimates for the high product in batch_quot,
   2^30 <= m < 2^31. Return inv with 0 < 2^62 / m - inv / 2^12 < 1.
   Start with the tangent to R = 2^62 / m at the centre t of
   each interval [b 2^26, (b + 1) 2^26), b = 16..31. With
   d = (b + 1) 2^26 - m and S = 2^21 / (2b + 1)^2 the tangent is
       2^62 (2t - m) / t^2 = 4 (2^15 b S + S d / 2^11).
   Its relative shortfall is (1 - m/t)^2 <= 1/33^2. Round b S
   and S down and use floor((d - 1) / 2^11) for the distance.
   As S < 2^11 and d <= 2^26 these lose less than 2^17, 2^17 and
   2^13 respectively. Thus 0 < e = (R - r) / R < 2^-9.

   Newton's step adds r E / 2^62, E = 2^62 - r m. Use the high 52
   bits of r times floor((E - 1) / 2^10). The low 52 bits of
   ~(r m) >> 10 give that factor. This rounds the increment down
   by less than 1 + 2^-20, so 0 < R - r' < R e^2 + 1 + 2^-20.
   After one step e < 2^-17. In the second step keep the twelve
   fractional bits needed by the high product. Only the rounding of
   the increment changes, so the final error in units of R is below
   2^32 (2^-17)^2 + 2^-12 + 2^-20 < 1. */
static BATCH JBI_ALWAYS_INLINE V batch_recip(V m)
{
#define DEN(b) ((2 * (b) + 1) * (2 * (b) + 1))
#define SEED(b) ((1 << 21) / DEN(b)), (-(b) * (1 << 21) / DEN(b))
    static const int16_t seeds[32] = {
        SEED(16), SEED(17), SEED(18), SEED(19), SEED(20), SEED(21), SEED(22), SEED(23),
        SEED(24), SEED(25), SEED(26), SEED(27), SEED(28), SEED(29), SEED(30), SEED(31),
    };
#undef SEED
#undef DEN
    /* The low four bits select b - 16. One signed multiply-add
       per lane pairs S with the distance and -b S with -32768. */
    V ab = _mm512_permutexvar_epi32(OP(srli_epi32)(m, 26), _mm512_loadu_si512(seeds));
    V u = OP(xor_si512)(OP(and_si512)(OP(srli_epi32)(m, 11), SPLAT(32767)), SPLAT(0x80007fff));
    V r = OP(slli_epi64)(OP(madd_epi16)(ab, u), 2);

    for (int i = 0; i < 2; ++i) {
        V t = OP(srli_epi64)(OP(xor_si512)(OP(mul_epu32)(r, m), SPLAT(-1)), 10);

        if (i == 1)
            r = OP(slli_epi64)(r, 12);
        r = _mm512_madd52hi_epu64(r, t, r);
    }
    return r;
}

typedef struct {
    V shift, inv, neg_m;
} BatchDiv;

static BATCH JBI_ALWAYS_INLINE BatchDiv batch_divisor(V w)
{
    BatchDiv d;
    V m;

    d.shift = OP(sub_epi64)(SPLAT(33), _mm512_lzcnt_epi64(w));
    m = OP(srlv_epi64)(w, d.shift);
    d.inv = batch_recip(m);
    d.neg_m = OP(sub_epi64)(ZERO, m);
    return d;
}

/* At a covered endpoint N >= lo W for the least vertex attribute lo.
   The same floor shift preserves this inequality for integer lo.
   Attribute callers can pass zero for the lower clamp. Keep both
   limits for depth.

   With n < 2^40, n inv / 2^52 falls short of n 2^22 / m by less
   than n / 2^40 (and both are zero for n = 0). Adding one to
   the high product gives the exact quotient or one high. The
   remainder is in [-m, m), so its low word's sign says which. */
static BATCH JBI_ALWAYS_INLINE V batch_quot(V a, const BatchDiv *d, int64_t lo, int64_t hi,
                                            int bias)
{
    V n = OP(srlv_epi64)(a, d->shift);
    V q = _mm512_madd52hi_epu64(SPLAT(1), n, d->inv);
    V rem = _mm512_madd52lo_epu64(OP(slli_epi64)(n, QBITS), q, d->neg_m);
    __mmask8 high = _mm512_test_epi64_mask(rem, SPLAT(INT64_C(1) << 31));

    q = OP(add_epi64)(q, _mm512_mask_blend_epi64(high, SPLAT(bias), SPLAT(bias - 1)));
    return _mm512_max_epu64(SPLAT(lo), _mm512_min_epu64(SPLAT(hi), q));
}

typedef struct {
    V lo, hi;
} BatchPixels;

/* Interpolate Q22 endpoints a and b in Q24. Each lane starts
   with pixels 0 and 4, 4a and 2(a + b), in its two halves.
   Add b - a per two pixels and floor((b - a) / 2) for odd pixels.
   This drops only the half bit of Q24, below every bit taken for
   the integer part or a power-of-two scale's sub-texel. */
static BATCH JBI_ALWAYS_INLINE BatchPixels batch_linear(V a, V b, int sh)
{
    static const uint16_t pairs[32] = {
        1, 33, 3,  35, 17, 49, 19, 51, 5,  37, 7,  39, 21, 53, 23, 55,
        9, 41, 11, 43, 25, 57, 27, 59, 13, 45, 15, 47, 29, 61, 31, 63,
    };
    V delta = OP(sub_epi32)(b, a);
    V d = _mm512_shuffle_epi32(delta, _MM_SHUFFLE(2, 2, 0, 0));
    V start = OR(OP(slli_epi32)(a, 2), OP(slli_epi64)(OP(add_epi32)(a, b), 33));
    V one = OP(add_epi32)(start, OP(srai_epi32)(d, 1));
    V two = OP(add_epi32)(start, d);
    V three = OP(add_epi32)(one, d);
    V ix = _mm512_loadu_si512(pairs);
    V ab = OP(srl_epi16)(_mm512_permutex2var_epi16(start, ix, one), _mm_cvtsi32_si128(sh));
    V cd = OP(srl_epi16)(_mm512_permutex2var_epi16(two, ix, three), _mm_cvtsi32_si128(sh));
    BatchPixels p = {_mm512_unpacklo_epi32(ab, cd), _mm512_unpackhi_epi32(ab, cd)};

    return p;
}

static BATCH JBI_ALWAYS_INLINE void batch_store(uint16_t *dst, BatchPixels p, int span)
{
    _mm512_storeu_si512(dst, p.lo);
    if (span == 8)
        _mm512_storeu_si512(dst + 32, p.hi);
}

typedef struct {
    V a[6], dx[6], end[5];
} BatchPlanes;

static BATCH JBI_ALWAYS_INLINE BatchPixels batch_attr(BatchPlanes *p, const jbi_persp *pp,
                                                      const BatchDiv *d, int k, int sh, int span)
{
    const V prev = _mm512_setr_epi64(7, 8, 9, 10, 11, 12, 13, 14);
    V b = batch_quot(p->a[k + 1], d, 0, (int64_t)pp->hi[k] << QBITS, 64);
    V a = _mm512_permutex2var_epi64(p->end[k], prev, b);

    p->a[k + 1] = OP(add_epi64)(p->a[k + 1], p->dx[k + 1]);
    p->end[k] = b;
    if (span == 4) {
        /* At 1x the Q22 endpoints have ten trailing zeroes in
           Q32. The step over four pixels is exact, even downhill. */
        V start = OP(slli_epi64)(a, 32 - QBITS);
        V step = OP(slli_epi64)(OP(sub_epi64)(b, a), 30 - QBITS);
        BatchPixels pixels = {four_pixels(start, step), ZERO};

        return pixels;
    }
    return batch_linear(a, b, sh);
}

static BATCH JBI_ALWAYS_INLINE void batch_values(const jbi_vspan *c, const jbi_persp *pp, int y,
                                                 int x0, int x1, uint32_t *zrow, int share,
                                                 int count, int span)
{
    const int group = 8 * span;
    const V relative = _mm512_setr_epi64(span, 2 * span, 3 * span, 4 * span, 5 * span, 6 * span,
                                         7 * span, 8 * span);
    /* A replicated page needs only floor(u) and floor(v). This
       also permits scales whose sub-texels cannot be extracted
       by a shift. */
    int sub = span == 8 && persp_sub(c);
    int sh = sub ? 8 - __builtin_ctz((unsigned)c->scale) : 8;
    wide_Planes64 base;
    wide_Values lo = wide_limits(pp->lo, count), hi = wide_limits(pp->hi, count);
    BatchPlanes p;
    jbi_vbuf b;
    V first;
    int32_t points[1 + JBI_VCHUNK / 4], zlast = 0;

    wide_start64(&base, c, x0 - pp->xa, y - pp->ya, count);
    if (share)
        wide_share(c, &base, &lo, &hi);
    first = wide_exact64(&base, 0, lo, hi, count, !share).v[0];
    if (share)
        zlast = depth_endpoint(first);
    /* One vector for W, two for texture coordinates and, for Gouraud
       shading, one or three for colour. Advance just those planes. */
    for (int k = 0; k <= count; ++k) {
        uint64_t dx = c->plane.gx[k];
        V a =
            k ? _mm512_permutexvar_epi64(SPLAT(k - 1), base.n.v[0]) : SPLAT(jbi_w_from_u64(base.w));

        p.a[k] = OP(add_epi64)(a, OP(mullo_epi64)(SPLAT(jbi_w_from_u64(dx)), relative));
        p.dx[k] = SPLAT(jbi_w_from_u64(dx * group));
    }
    for (int k = 0; k < count; ++k)
        p.end[k] = _mm512_permutexvar_epi64(SPLAT(k), first);

    for (int n; x0 < x1; x0 += n) {
        n = x1 - x0 < JBI_VCHUNK ? x1 - x0 : JBI_VCHUNK;
        points[0] = zlast;
        for (int i = 0; i < n; i += group) {
            BatchDiv d = batch_divisor(p.a[0]);
            BatchPixels u, v;

            p.a[0] = OP(add_epi64)(p.a[0], p.dx[0]);
            if (share) {
                V z = batch_quot(SPLAT(jbi_w_from_u64(c->plane.zn)), &d, c->plane.zlo, c->plane.zhi,
                                 0);
                _mm256_storeu_si256((__m256i *)(void *)(points + i / span + 1),
                                    _mm512_cvtepi64_epi32(z));
            }
            u = batch_attr(&p, pp, &d, 0, sh, span);
            v = batch_attr(&p, pp, &d, 1, sh, span);
            if (sub) {
                batch_store(b.uv + i, u, span);
                batch_store(b.texel + i, v, span);
            } else {
                u.lo = OR(u.lo, OP(slli_epi16)(v.lo, 8));
                u.hi = OR(u.hi, OP(slli_epi16)(v.hi, 8));
                batch_store(b.uv + i, u, span);
            }
            if (count > 2) {
                BatchPixels r = batch_attr(&p, pp, &d, 2, 8, span);

                batch_store(b.c[0] + i, r, span);
                batch_store(b.c[1] + i, count == 3 ? r : batch_attr(&p, pp, &d, 3, 8, span), span);
                batch_store(b.c[2] + i, count == 3 ? r : batch_attr(&p, pp, &d, 4, 8, span), span);
            }
        }
        if (sub)
            fetch_subtexels(c, &b, n);
        else if (c->depth == 15)
            fetch_direct(c, &b, n);
        else if (c->depth == 4)
            wide_fetch(c, b.uv, b.texel, n, 4);
        else
            fetch_palette(c, b.uv, b.texel, n);
        c->shade(c, &b, b.texel, c->dst + (size_t)y * c->width, zrow, y / c->scale, x0, n);
        if (share) {
            /* x1 is a covered endpoint. The regular row owns that pixel. */
            wide_zpoints(c->zw, c->plane.zfrac, points, zrow, x0, x1 + 1, n, span);
            zlast = points[n / span];
        }
    }
}

/* Specialise the loops so flat shading never reads an unused
   colour plane and Gouraud rows keep the unrolled steps. */
static BATCH JBI_NOINLINE void batch_run(const jbi_vspan *c, const jbi_persp *pp, int y, int x0,
                                         int x1, uint32_t *zrow, int share)
{
    if (pp->span == 4) {
        if (pp->count == 2)
            batch_values(c, pp, y, x0, x1, zrow, share, 2, 4);
        else if (c->plane.neutral)
            batch_values(c, pp, y, x0, x1, zrow, share, 3, 4);
        else
            batch_values(c, pp, y, x0, x1, zrow, share, 5, 4);
    } else if (pp->count == 2)
        batch_values(c, pp, y, x0, x1, zrow, share, 2, 8);
    else if (c->plane.neutral)
        batch_values(c, pp, y, x0, x1, zrow, share, 3, 8);
    else
        batch_values(c, pp, y, x0, x1, zrow, share, 5, 8);
}

/* Amortise the broadcasts across at least two groups. The segment
   on the right always has one or more pixels left for the usual row,
   including the endpoint of the last complete group. */
static WIDE JBI_ALWAYS_INLINE int batch_start(const jbi_vspan *c, const jbi_persp *pp, int y,
                                              int x0, int x1, uint32_t *zrow, int share)
{
    int group = 8 * pp->span;

    if (x1 - x0 > 2 * group && !(c->tpx & 1) &&
        (!persp_sub(c) || !(c->scale & (c->scale - 1))) &&
        __builtin_cpu_supports("avx512cd") && __builtin_cpu_supports("avx512ifma")) {
        int end = x0 + ((x1 - 1 - x0) & -group);

        batch_run(c, pp, y, x0, end, zrow, share);
        return end;
    }
    return x0;
}
#include "soft/persp_groups.h"
#undef BATCH
