/*
 * vspan.c's default perspective segments on AVX-512. Keep all the N
 * planes in a pair of registers (one lane each of u, v, r, g, b) until
 * the step is known. Then turn the lanes around: one pixel per lane.
 * Gather paletted texels as for wide affine rows. The planes, quotient
 * rule, shading and writes are the same as for the two-lane path.
 */
#ifndef JBI_SOFT_PERSP512_H
#define JBI_SOFT_PERSP512_H

typedef struct {
    __m512i lo, hi;
} WidePlanes;

/* The low and high words of v[1..count] (both forms of jbi_i128 on
   little-endian x86). Leave every unused lane zero, including when only
   u and v have been set up. */
static WIDE JBI_ALWAYS_INLINE WidePlanes wide_planes(const jbi_i128 *v, int count)
{
    __m512i a = _mm512_maskz_loadu_epi64(count == 2 ? 15 : 255, v + 1);
    __m512i b = _mm512_maskz_loadu_epi64(count == 2 ? 0 : 3, v + 5);
    WidePlanes p;

    p.lo = _mm512_permutex2var_epi64(a, _mm512_set_epi64(10, 10, 10, 8, 6, 4, 2, 0), b);
    p.hi = _mm512_permutex2var_epi64(a, _mm512_set_epi64(10, 10, 10, 9, 7, 5, 3, 1), b);
    return p;
}

/* As in planes_add, modulo 2^128. The low word wrapped iff it is now
   smaller than the addend. */
static WIDE JBI_ALWAYS_INLINE WidePlanes wide_add(WidePlanes p, WidePlanes d)
{
    p.lo = _mm512_add_epi64(p.lo, d.lo);
    p.hi = _mm512_mask_add_epi64(p.hi, _mm512_cmplt_epu64_mask(p.lo, d.lo), p.hi,
                                _mm512_set1_epi64(1));
    p.hi = _mm512_add_epi64(p.hi, d.hi);
    return p;
}

/* Keep vectors out of the calling convention: MinGW GCC 16 can use
   an aligned store for a return slot aligned to only 16 bytes. */
static JBI_NOINLINE void wide_slow(const jbi_persp *pp, int x, int y, long long *q)
{
    jbi_i128 row[JBI_PERSP_ATTRS + 1], pt[JBI_PERSP_ATTRS + 1];

    jbi_persp_row(pp, y, row);
    jbi_persp_point(pp, row, x, pt);
    jbi_persp_quot(pt, pp->count, pp->lo, pp->hi, QBITS, 64, q);
}

/* exact, with a mask for the remainder correction and native 64-bit
   min and max. A negative W has bit length 128. A negative N sets at
   least one bit of high for every shift taken here (0..63). */
static WIDE JBI_ALWAYS_INLINE __m512i wide_exact(const jbi_persp *pp, __m512i lo, __m512i hi,
                                                WidePlanes p, jbi_i128 w, int x, int y)
{
    int sh = jbi_w_bitlen(w) - 31;
    __m128i s = _mm_cvtsi32_si128(sh);
    __m512i n, high, m, r, q, rem;
    uint64_t mn;

    if ((unsigned)sh >= 64)
        goto slow;
    n = _mm512_or_si512(_mm512_srl_epi64(p.lo, s),
                        _mm512_sll_epi64(p.hi, _mm_cvtsi32_si128(64 - sh)));
    high = _mm512_or_si512(_mm512_srl_epi64(p.hi, s), _mm512_srli_epi64(n, 40));
    if (_mm512_test_epi64_mask(high, high))
        goto slow;
    mn = jbi_w_shr_lo(w, sh);
    m = _mm512_set1_epi64((int64_t)mn);
    r = _mm512_set1_epi64(reciprocal(mn));
    q = QUOTIENT_ESTIMATE(n, r, _mm512_add_epi64, _mm512_mul_epu32, _mm512_srli_epi64);
    rem = _mm512_sub_epi64(_mm512_slli_epi64(n, QBITS), _mm512_mul_epu32(q, m));
    q = _mm512_mask_add_epi64(q, _mm512_cmpge_epu64_mask(rem, m), q, _mm512_set1_epi64(1));
    return _mm512_max_epu64(lo, _mm512_min_epu64(hi, _mm512_add_epi64(q, _mm512_set1_epi64(64))));

slow:
    {
        long long out[8] = {0};

        wide_slow(pp, x, y, out);
        return _mm512_loadu_si512(out);
    }
}

/* The last step: trunc(delta 2^(frac - QBITS) / len), len 1..7.
   For v = |delta| < 2^30, replacing 1/len by ceil(2^51/len) / 2^51
   raises the magnitude by less than 2^(30+18-51) = 1/8, less than
   1/len. So its floor is unchanged. Split that reciprocal at bit 32
   as for QUOTIENT_ESTIMATE, then restore the sign. */
static WIDE JBI_ALWAYS_INLINE __m512i wide_last(__m512i delta, int len, int frac)
{
    uint64_t r = (((uint64_t)1 << 51) - 1) / (unsigned)len + 1;
    __m512i v = _mm512_abs_epi64(delta);
    __m512i low = _mm512_mul_epu32(v, _mm512_set1_epi64((int64_t)r));
    __m512i high = _mm512_mul_epu32(v, _mm512_set1_epi64((int64_t)(r >> 32)));
    __m512i t = _mm512_add_epi64(high, _mm512_srli_epi64(low, 32));

    t = _mm512_srli_epi64(t, 51 - (frac - QBITS) - 32);
    return _mm512_mask_sub_epi64(t, _mm512_movepi64_mask(delta), _mm512_setzero_si512(), t);
}

/* The integer parts of attribute k at the segment's pixels. */
static WIDE JBI_ALWAYS_INLINE jbi_v16 wide_values(__m512i a, __m512i step, int k, int frac)
{
    __m512i index = _mm512_set1_epi64(k);
    __m512i start = _mm512_permutexvar_epi64(index, a);
    __m512i d = _mm512_permutexvar_epi64(index, step);
    __m512i i = _mm512_set_epi64(7, 6, 5, 4, 3, 2, 1, 0);

    return _mm512_cvtepi64_epi16(_mm512_srli_epi64(_mm512_add_epi64(start, _mm512_mullo_epi64(d, i)),
                                                   frac));
}

static WIDE JBI_ALWAYS_INLINE void wide_fetch(const jbi_vspan *c, const uint16_t *uv,
                                              uint16_t *out, int n, int depth)
{
    for (; n > 0; n -= 8, uv += 8, out += 8)
        jbi_v16_store(out, gather8(c, jbi_v16_load(uv), n, depth));
}

/* The usual segments of four pixels at 1x, eight scaled. For four the
   next store replaces the spare four lanes, or the last block ignores
   them as for any short row. Either span divides JBI_VCHUNK. */
static WIDE JBI_ALWAYS_INLINE void wide_row(const jbi_vspan *c, const jbi_persp *pp, int y, int x0,
                                           int x1, uint32_t *zrow, int frac, int span)
{
    jbi_i128 row[JBI_PERSP_ATTRS + 1], pt[JBI_PERSP_ATTRS + 1], w;
    jbi_vbuf b;
    int n, count = pp->count, sub = frac == JBI_REC_HF && c->depth == 15;
    __mmask8 used = count == 2 ? 3 : 31;
    __m512i lo = _mm512_cvtepu32_epi64(_mm256_maskz_loadu_epi32(used, pp->lo));
    __m512i hi = _mm512_cvtepu32_epi64(_mm256_maskz_loadu_epi32(used, pp->hi));
    WidePlanes p, d;
    __m512i q;

    lo = _mm512_slli_epi64(lo, QBITS);
    hi = _mm512_slli_epi64(hi, QBITS);
    jbi_persp_row(pp, y, row);
    jbi_persp_point(pp, row, x0, pt);
    p = wide_planes(pt, count);
    d = wide_planes(pp->gs, count);
    w = pt[0];
    q = wide_exact(pp, lo, hi, p, w, x0, y);
    for (; x0 < x1; x0 += n) {
        n = x1 - x0 < JBI_VCHUNK ? x1 - x0 : JBI_VCHUNK;
        for (int i = 0; i < n; i += span) {
            int x = x0 + i, last = x1 - 1 - x;
            __m512i a = _mm512_slli_epi64(q, frac - QBITS), step = _mm512_setzero_si512(), t;

            if (last >= span) {
                w = jbi_w_add(w, pp->gs[0]);
                p = wide_add(p, d);
                t = wide_exact(pp, lo, hi, p, w, x + span, y);
                step = _mm512_slli_epi64(_mm512_sub_epi64(t, q), frac - QBITS - (span == 8 ? 3 : 2));
                q = t;
            } else if (last > 0) {
                jbi_persp_point(pp, row, x1 - 1, pt);
                t = wide_exact(pp, lo, hi, wide_planes(pt, count), pt[0], x1 - 1, y);
                step = wide_last(_mm512_sub_epi64(t, q), last, frac);
            }
#define VALUES(k) wide_values(a, step, k, frac)
            if (sub) {
                __m512i scale = _mm512_set1_epi64(c->scale);

                a = _mm512_mask_mullo_epi64(a, 3, a, scale);
                step = _mm512_mask_mullo_epi64(step, 3, step, scale);
                jbi_v16_store(b.texel + i, subtexels8(c, VALUES(0), VALUES(1), n - i));
            } else {
                jbi_v16_store(b.uv + i, join_uv(VALUES(0), VALUES(1)));
            }
            if (count > 2) {
                jbi_v16_store(b.c[0] + i, VALUES(2));
                jbi_v16_store(b.c[1] + i, VALUES(3));
                jbi_v16_store(b.c[2] + i, VALUES(4));
            }
#undef VALUES
        }
        if (!sub) {
            if ((c->tpx & 1) || c->depth == 15)
                fetch(c, b.uv, b.texel, n);
            else if (c->depth == 4)
                wide_fetch(c, b.uv, b.texel, n, 4);
            else
                wide_fetch(c, b.uv, b.texel, n, 8);
        }
        c->shade(c, &b, b.texel, c->dst + (size_t)y * c->width, zrow, y / c->scale, x0, n);
    }
}

static WIDE void wide_run(const jbi_vspan *c, const jbi_persp *pp, int y, int x0, int x1,
                          uint32_t *zrow)
{
    if (pp->span == 8)
        wide_row(c, pp, y, x0, x1, zrow, JBI_REC_HF, 8);
    else
        wide_row(c, pp, y, x0, x1, zrow, JBI_REC_FRAC, 4);
}

#endif
