/*
 * The usual perspective segments on x86, four pixels at 1x, eight
 * scaled. Included once per width. Step all N planes together, then
 * turn the lanes around, from one per attribute to one per pixel.
 *
 * On AVX-512 there is room for all five attributes in one vector of
 * each word. On AVX2 use two groups, u - v - and r b g -, so u, v
 * and r, g line up with the two halves of their registers and only
 * the first group needs scaling for 15-bit sub-texels.
 */
#ifdef FOUR_LANES
#define TARGET AVX2_ROWS
#define NAME(f) avx2_##f
#define V __m256i
#define OP(f) _mm256_##f
#define ZERO _mm256_setzero_si256()
#define OR _mm256_or_si256
#define SPLAT _mm256_set1_epi64x
#define GROUPS(count) ((count) == 2 ? 1 : 2)
#define MAX_GROUPS 2
#else
#define TARGET WIDE
#define NAME(f) wide_##f
#define V __m512i
#define OP(f) _mm512_##f
#define ZERO _mm512_setzero_si512()
#define OR _mm512_or_si512
#define SPLAT _mm512_set1_epi64
#define GROUPS(count) 1
#define MAX_GROUPS 1
#endif

typedef struct {
    V lo[MAX_GROUPS], hi[MAX_GROUPS];
} NAME(Planes);

typedef struct {
    V v[MAX_GROUPS];
} NAME(Values);

/* Both representations of jbi_i128 on little-endian x86. Leave all
   unused lanes zero and read only the planes that have been set up. */
static TARGET JBI_ALWAYS_INLINE NAME(Planes) NAME(planes)(const jbi_i128 *v, int count)
{
    NAME(Planes) p;
#ifdef FOUR_LANES
    V a = _mm256_loadu_si256((const V *)(v + 1));

    p.lo[0] = _mm256_unpacklo_epi64(a, ZERO);
    p.hi[0] = _mm256_unpackhi_epi64(a, ZERO);
    if (count > 2) {
        /* not _mm256_zextsi128_si256, which GCC has from 10 on */
        V b = _mm256_inserti128_si256(ZERO, _mm_loadu_si128((const __m128i *)(v + 5)), 0);

        a = _mm256_loadu_si256((const V *)(v + 3));
        p.lo[1] = _mm256_unpacklo_epi64(a, b);
        p.hi[1] = _mm256_unpackhi_epi64(a, b);
    } else {
        p.lo[1] = p.hi[1] = ZERO;
    }
#else
    V a = _mm512_maskz_loadu_epi64(count == 2 ? 15 : 255, v + 1);
    V b = _mm512_maskz_loadu_epi64(count == 2 ? 0 : 3, v + 5);

    p.lo[0] = _mm512_permutex2var_epi64(a, _mm512_set_epi64(10, 10, 10, 8, 6, 4, 2, 0), b);
    p.hi[0] = _mm512_permutex2var_epi64(a, _mm512_set_epi64(10, 10, 10, 9, 7, 5, 3, 1), b);
#endif
    return p;
}

static TARGET JBI_ALWAYS_INLINE NAME(Values) NAME(limits)(const int *p, int count)
{
    NAME(Values) q;
#ifdef FOUR_LANES
    q.v[0] = _mm256_set_epi64x(0, p[1], 0, p[0]);
    q.v[1] = count > 2 ? _mm256_set_epi64x(0, p[3], p[4], p[2]) : ZERO;
#else
    q.v[0] = _mm512_cvtepu32_epi64(_mm256_maskz_loadu_epi32(count == 2 ? 3 : 31, p));
#endif
    for (int k = 0; k < GROUPS(count); ++k)
        q.v[k] = OP(slli_epi64)(q.v[k], QBITS);
    return q;
}

/* As in planes_add. With an unsigned comparison, the low word wrapped
   iff the sum is smaller than an addend. */
static TARGET JBI_ALWAYS_INLINE void NAME(advance)(NAME(Planes) *p, NAME(Planes) d, int count)
{
    (void)count;
    for (int k = 0; k < GROUPS(count); ++k) {
        V a = p->lo[k], b = d.lo[k], sum = OP(add_epi64)(a, b);
        V hi = OP(add_epi64)(p->hi[k], d.hi[k]);
#ifdef FOUR_LANES
        V carry = OR(_mm256_and_si256(a, b), _mm256_andnot_si256(sum, OR(a, b)));

        p->hi[k] = OP(add_epi64)(hi, OP(srli_epi64)(carry, 63));
#else
        p->hi[k] = _mm512_mask_add_epi64(hi, _mm512_cmplt_epu64_mask(sum, b), hi, SPLAT(1));
#endif
        p->lo[k] = sum;
    }
}

/* For the compact attribute planes (short_n), n < 2^39 since at a
   covered endpoint N <= 255 W and the common shift takes W below
   2^31. Keeping the top 32 bits of n suffices for the estimate.
   As in vspan.c, r = 2^62 / m - t, 0 < t <= 1. The short product
       floor(n / 128) r / 2^33
   falls short of n 2^22 / m by n t / 2^40 + (n % 128) r / 2^40.
   Each term is below 1/2 since r < 2^32. The original n is still
   used for the correction. Depth and the full planes can have a
   40th bit, so use the two products there.

   Either estimate is at most one low. On AVX2 use unsigned 32-bit
   min/max: cap the estimate (below 2^32) at hi before adding the
   nonnegative correction and bias so even that sum fits 32 bits. */
static TARGET JBI_ALWAYS_INLINE V NAME(quotient)(V n, V m, V r, V lo, V hi, int short_n)
{
    V q = short_n ? OP(srli_epi64)(OP(mul_epu32)(OP(srli_epi64)(n, 7), r), 33)
                  : QUOTIENT_ESTIMATE(n, r, OP(add_epi64), OP(mul_epu32), OP(srli_epi64));
    V rem = OP(sub_epi64)(OP(slli_epi64)(n, QBITS), OP(mul_epu32)(q, m));

#ifdef FOUR_LANES
    q = _mm256_min_epu32(q, hi);
    q = OP(add_epi64)(OP(add_epi64)(q, SPLAT(65)), _mm256_cmpgt_epi64(m, rem));
    return _mm256_max_epu32(lo, _mm256_min_epu32(hi, q));
#else
    q = _mm512_mask_add_epi64(q, _mm512_cmpge_epu64_mask(rem, m), q, SPLAT(1));
    return _mm512_max_epu64(lo, _mm512_min_epu64(hi, OP(add_epi64)(q, SPLAT(64))));
#endif
}

/* A negative W has bit length 128. A negative N sets at least one
   bit of high for every shift taken here (0..63). */
static TARGET JBI_ALWAYS_INLINE NAME(Values)
NAME(exact)(const jbi_persp *pp, NAME(Values) lo, NAME(Values) hi, NAME(Planes) p, jbi_i128 w,
            int x, int y, int count)
{
    int sh = jbi_w_bitlen(w) - 31;
    __m128i s = _mm_cvtsi32_si128(sh);
    V n[MAX_GROUPS], high = ZERO, m, r;
    NAME(Values) q = {0};
    uint64_t mn;

    (void)count;
    if ((unsigned)sh >= 64)
        goto slow;
    for (int k = 0; k < GROUPS(count); ++k) {
        n[k] = OR(OP(srl_epi64)(p.lo[k], s), OP(sll_epi64)(p.hi[k], _mm_cvtsi32_si128(64 - sh)));
        high = OR(high, OR(OP(srl_epi64)(p.hi[k], s), OP(srli_epi64)(n[k], 40)));
    }
#ifdef FOUR_LANES
    if (!_mm256_testz_si256(high, high))
#else
    if (_mm512_test_epi64_mask(high, high))
#endif
        goto slow;
    mn = jbi_w_shr_lo(w, sh);
    m = SPLAT((int64_t)mn);
    r = SPLAT(reciprocal(mn));
    for (int k = 0; k < GROUPS(count); ++k)
        q.v[k] = NAME(quotient)(n[k], m, r, lo.v[k], hi.v[k], 0);
    return q;

slow:
    {
        long long out[8] = {0};

        wide_slow(pp, x, y, out);
#ifdef FOUR_LANES
        q.v[0] = _mm256_set_epi64x(0, out[1], 0, out[0]);
        q.v[1] = _mm256_set_epi64x(0, out[3], out[4], out[2]);
#else
        q.v[0] = _mm512_loadu_si512(out);
#endif
        return q;
    }
}

/* Use 32 fractional bits in both passes, so every integer part
   starts on a word boundary. Full segments divide by four or eight
   exactly, from Q22 endpoints. For a last segment of length d <= 7
   the unrounded value at a pixel, even multiplied by the scale for
   sub-texels, is a multiple of 1 / (d 2^22). Truncating the step
   towards zero moves it by less than 7 * 8 / 2^32, smaller than
   that spacing, at both Q32 and Q40. Only an exact integer can
   therefore change its floor. Both steps are exact or both inexact
   (all factors of two in d divide 2^10), and in the latter case
   both move it in the same direction. So the floors always agree.

   The last step: trunc(delta 2^(32 - QBITS) / len), len 1..7.
   For v = |delta| < 2^30, replacing 1/len by ceil(2^51/len) / 2^51
   raises the magnitude by less than 2^(30+10-51) = 1/2048, less than
   1/len. So its floor is unchanged. Split that reciprocal at bit 32
   as for QUOTIENT_ESTIMATE, then restore the sign. */
static TARGET JBI_ALWAYS_INLINE V NAME(last)(V delta, uint64_t r)
{
#ifdef FOUR_LANES
    V sign = _mm256_cmpgt_epi64(ZERO, delta);
    V v = OP(sub_epi64)(_mm256_xor_si256(delta, sign), sign);
#else
    V v = _mm512_abs_epi64(delta);
#endif
    V low = OP(mul_epu32)(v, SPLAT((int64_t)r));
    V high = OP(mul_epu32)(v, SPLAT((int64_t)(r >> 32)));
    V t = OP(add_epi64)(high, OP(srli_epi64)(low, 32));

    t = OP(srli_epi64)(t, 51 - (32 - QBITS) - 32);
#ifdef FOUR_LANES
    return OP(sub_epi64)(_mm256_xor_si256(t, sign), sign);
#else
    return _mm512_mask_sub_epi64(t, _mm512_movepi64_mask(delta), ZERO, t);
#endif
}

#ifdef FOUR_LANES
/* Scalar byte loads, with the 16-entry CLUT in two byte shuffles
   for 4-bit textures. The two bytes of a VRAM word are in u order
   on x86. Wrap the byte column within the row before indexing it. */
static TARGET JBI_ALWAYS_INLINE void avx2_paletted(const jbi_vspan *c, const uint16_t *uv,
                                                  uint16_t *out, int n, int depth)
{
    const unsigned char *page = (const unsigned char *)c->page;
    const jbi_v16 mask = jbi_v16_set1(255);
    jbi_v16 lo, hi;

    if (depth == 4) {
        jbi_v16 a = jbi_v16_load(c->clut), b = jbi_v16_load(c->clut + 8);

        lo = _mm_packus_epi16(_mm_and_si128(a, mask), _mm_and_si128(b, mask));
        hi = _mm_packus_epi16(_mm_srli_epi16(a, 8), _mm_srli_epi16(b, 8));
    }
    for (; n > 0; n -= 8, uv += 8, out += 8) {
        jbi_v16 p = window_uv(c, jbi_v16_load(uv), n);
        jbi_v16 u = jbi_v16_and(p, mask), v = jbi_v16_shr(p, 8);
        jbi_v16 col, a, b, t;

        if (depth == 4)
            u = jbi_v16_shr(u, 1);
        col = jbi_v16_and(jbi_v16_add(u, jbi_v16_shl(c->tpx_lanes, 1)),
                          jbi_v16_set1(2 * JBI_VRAM_W - 1));
        a = jbi_v16_offsets_lo(col, v, 2 * JBI_VRAM_W);
        b = jbi_v16_offsets_hi(col, v, 2 * JBI_VRAM_W);
#define BYTE_AT(i) page[_mm_extract_epi32((i) < 4 ? a : b, (i) & 3)]
#define SAMPLE(i) (depth == 4 ? BYTE_AT(i) : c->clut[BYTE_AT(i)])
        t = _mm_setr_epi16(SAMPLE(0), SAMPLE(1), SAMPLE(2), SAMPLE(3),
                           SAMPLE(4), SAMPLE(5), SAMPLE(6), SAMPLE(7));
#undef SAMPLE
#undef BYTE_AT
        if (depth == 4) {
            /* Bit zero of u selects the high nibble for odd texels.
               Only the low eight bytes of each shuffle are used. */
            jbi_v16 k = _mm_blendv_epi8(t, jbi_v16_shr(t, 4), jbi_v16_shl(p, 7));

            k = _mm_packus_epi16(jbi_v16_and(k, jbi_v16_set1(15)), k);
            t = _mm_unpacklo_epi8(_mm_shuffle_epi8(lo, k), _mm_shuffle_epi8(hi, k));
        }
        jbi_v16_store(out, t);
    }
}

static TARGET void avx2_fetch(const jbi_vspan *c, const uint16_t *uv, uint16_t *out, int n)
{
    if (c->depth == 4)
        avx2_paletted(c, uv, out, n, 4);
    else if (c->depth == 8)
        avx2_paletted(c, uv, out, n, 8);
    else
        fetch(c, uv, out, n);
}

/* The same high-word shuffle as jbi_v64_highs in each half. */
static TARGET JBI_ALWAYS_INLINE V avx2_pair(V a, V d)
{
    V b = _mm256_add_epi64(a, d);
    V p = _mm256_castps_si256(_mm256_shuffle_ps(_mm256_castsi256_ps(a), _mm256_castsi256_ps(b),
                                                _MM_SHUFFLE(3, 1, 3, 1)));

    return p;
}

/* Narrow four pixels at a time. The low half of p has r0 b0 r1 b1
   r2 b2 r3 b3 and the high half g0 - g1 - g2 - g3 -. A second pack
   takes the even lanes into the two halves of the result, the odd
   lanes into blue. The u and v group has no odd lanes in use. */
static TARGET JBI_ALWAYS_INLINE V avx2_parts(V a, V d, int span, jbi_v16 *blue)
{
    V two = _mm256_add_epi64(d, d);
    V p = _mm256_packs_epi32(avx2_pair(a, d), avx2_pair(_mm256_add_epi64(a, two), d));
    V q = p;

    if (span == 8) {
        a = _mm256_add_epi64(a, _mm256_add_epi64(two, two));
        q = _mm256_packs_epi32(avx2_pair(a, d), avx2_pair(_mm256_add_epi64(a, two), d));
    }
    if (blue != NULL)
        *blue = _mm256_castsi256_si128(_mm256_packs_epi32(_mm256_srai_epi32(p, 16),
                                                         _mm256_srai_epi32(q, 16)));
    return _mm256_packs_epi32(_mm256_srai_epi32(_mm256_slli_epi32(p, 16), 16),
                              _mm256_srai_epi32(_mm256_slli_epi32(q, 16), 16));
}

static TARGET JBI_ALWAYS_INLINE V avx2_scale(V a, int scale)
{
    V m = SPLAT(scale);
    V hi = _mm256_mul_epu32(_mm256_srli_epi64(a, 32), m);

    return _mm256_add_epi64(_mm256_mul_epu32(a, m), _mm256_slli_epi64(hi, 32));
}
#else
/* Step all five attributes at once. The integer part is word 2
   of each four-word lane. Take pairs of pixels, then interleave
   the pairs into one 64-bit lane per attribute in pixel order. */
static WIDE JBI_ALWAYS_INLINE V four_pixels(V a, V d)
{
    static const uint16_t pairs[32] = {
        2, 34, 6, 38, 10, 42, 14, 46, 18, 50, 22, 54, 26, 58, 30, 62,
    };
    static const uint32_t groups[16] = {
        0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23,
    };
    V two = OP(add_epi64)(d, d), b = OP(add_epi64)(a, d);
    V c = OP(add_epi64)(a, two), e = OP(add_epi64)(b, two);
    V ix = _mm512_loadu_si512(pairs);
    V ab = _mm512_permutex2var_epi16(a, ix, b);
    V ce = _mm512_permutex2var_epi16(c, ix, e);

    return _mm512_permutex2var_epi32(ab, _mm512_loadu_si512(groups), ce);
}

/* Scaled 15-bit rows keep u and v separately. Read both for each
   block before replacing v by the fetched texels. At odd origins
   an aligned pair could straddle the page edge, so read single
   words as in the baseline rows. */
static WIDE JBI_NOINLINE void fetch_subtexels(const jbi_vspan *c, jbi_vbuf *b, int n)
{
    for (int i = 0; i < n; i += 32) {
        __mmask32 mask = n - i >= 32 ? UINT32_MAX : (1u << (n - i)) - 1u;
        V u = _mm512_maskz_loadu_epi16(mask, b->uv + i);
        V v = _mm512_maskz_loadu_epi16(mask, b->texel + i);
        V tex = (c->scale & (c->scale - 1)) ? q16_subtexels(c, u, v, mask, Q16_RESCALED)
                                            : q16_subtexels(c, u, v, mask, Q16_DIRECT);

        _mm512_storeu_si512(b->texel + i, tex);
    }
}

/* The last group, including a partial one, fits in the
   32-aligned capacity of the texel buffer. */
static WIDE JBI_NOINLINE void fetch_direct(const jbi_vspan *c, jbi_vbuf *b, int n)
{
    for (int i = 0; i < n; i += 32) {
        __mmask32 mask = n - i >= 32 ? UINT32_MAX : (1u << (n - i)) - 1u;
        __m512i uv = _mm512_maskz_loadu_epi16(mask, b->uv + i);

        _mm512_storeu_si512(b->texel + i, texel_words(c, uv, mask, 15, n - i <= 16));
    }
}

/* A long 8-bit row can reuse its entire palette. Leave the
   last partial block to the eight-pixel gather. */
static WIDE JBI_NOINLINE void fetch_palette(const jbi_vspan *c, const uint16_t *uv,
                                            uint16_t *restrict out, int n)
{
    for (int i = 0; i < n; i += 32) {
        const void *u = uv + i;
        const void *v = uv + i + 16;
        __m512i a = gather_index(c, _mm256_loadu_si256((const __m256i *)u), 0xffff, 8);
        __m512i b = gather_index(c, _mm256_loadu_si256((const __m256i *)v), 0xffff, 8);

        _mm512_storeu_si512(out + i, reg_palette(c, low_words(a, b)));
    }
}

static WIDE JBI_ALWAYS_INLINE void wide_fetch(const jbi_vspan *c, const uint16_t *uv,
                                              uint16_t *out, int n, int depth)
{
    if (depth == 8 && n >= 64) {
        int m = n & ~31;

        fetch_palette(c, uv, out, m);
        uv += m;
        out += m;
        n -= m;
    }
    for (; n > 0; n -= 8, uv += 8, out += 8)
        jbi_v16_store(out, gather8(c, jbi_v16_load(uv), n, depth));
}

#endif

/* On a jbi_persp_fits64 triangle all planes fit a word at covered
   endpoints after removing eight low bits. W is in [2^30, 2^56),
   so normalisation just shifts to the right and N' is below 2^39.
   The start and steps, like the full planes, wrap until evaluated. */
typedef struct {
    NAME(Values) n, gx;
    uint64_t w, wx;
} NAME(Planes64);

static TARGET JBI_ALWAYS_INLINE NAME(Values) NAME(load64)(const uint64_t *p, int count)
{
    NAME(Values) v;
#ifdef FOUR_LANES
    v.v[0] = _mm256_set_epi64x(0, jbi_w_from_u64(p[2]), 0, jbi_w_from_u64(p[1]));
    v.v[1] = count > 2 ? _mm256_set_epi64x(0, jbi_w_from_u64(p[4]), jbi_w_from_u64(p[5]),
                                           jbi_w_from_u64(p[3])) : ZERO;
#else
    v.v[0] = _mm512_maskz_loadu_epi64(count == 2 ? 3 : 31, p + 1);
#endif
    return v;
}

static TARGET JBI_ALWAYS_INLINE V NAME(times)(V v, int d)
{
#ifdef FOUR_LANES
    return d < 0 ? OP(sub_epi64)(ZERO, avx2_scale(v, -d)) : avx2_scale(v, d);
#else
    return OP(mullo_epi64)(v, SPLAT(d));
#endif
}

static TARGET JBI_ALWAYS_INLINE void NAME(start64)(NAME(Planes64) *p, const jbi_vspan *c,
                                                  int dx, int dy, int count)
{
    NAME(Values) gy = NAME(load64)(c->plane.gy, count);

    p->gx = NAME(load64)(c->plane.gx, count);
    p->n = NAME(load64)(c->plane.a, count);
    p->wx = c->plane.gx[0];
    p->w = c->plane.a[0] + p->wx * (uint64_t)dx + c->plane.gy[0] * (uint64_t)dy;
    for (int k = 0; k < GROUPS(count); ++k) {
        V move = OP(add_epi64)(NAME(times)(p->gx.v[k], dx), NAME(times)(gy.v[k], dy));

        p->n.v[k] = OP(add_epi64)(p->n.v[k], move);
    }
}

/* d is zero for the first endpoint, a constant 4 or 8 in the loop
   (an add of a fixed step), and the remaining distance at the tail. */
static TARGET JBI_ALWAYS_INLINE NAME(Values)
NAME(exact64)(NAME(Planes64) *p, int d, NAME(Values) lo, NAME(Values) hi, int count,
              int short_n)
{
    NAME(Values) q = {0};
    uint64_t mn;
    int sh;
    V m, r;

    (void)count;
    p->w += p->wx * (unsigned)d;
    sh = 64 - __builtin_clzll(p->w) - 31;
    mn = p->w >> sh;
    m = SPLAT((int64_t)mn);
    r = SPLAT(reciprocal(mn));
    for (int k = 0; k < GROUPS(count); ++k) {
        V n = OP(add_epi64)(p->n.v[k], NAME(times)(p->gx.v[k], d));

        p->n.v[k] = n;
        n = OP(srl_epi64)(n, _mm_cvtsi32_si128(sh));
        q.v[k] = NAME(quotient)(n, m, r, lo.v[k], hi.v[k], short_n);
    }
    return q;
}

#ifndef FOUR_LANES
/* Lane five in wide_run_z carries depth. Apply the same +64 bias
   to both limits and remove it here, leaving the depth quotient
   unbiased. The largest upper bound is (2^24 - 1) << 7. */
static WIDE JBI_ALWAYS_INLINE void wide_share(const jbi_vspan *c, wide_Planes64 *p,
                                               wide_Values *lo, wide_Values *hi)
{
    p->n.v[0] = _mm512_mask_set1_epi64(p->n.v[0], 32, jbi_w_from_u64(c->plane.zn));
    lo->v[0] = _mm512_mask_set1_epi64(lo->v[0], 32, (int64_t)c->plane.zlo + 64);
    hi->v[0] = _mm512_mask_set1_epi64(hi->v[0], 32, (int64_t)c->plane.zhi + 64);
}

static WIDE JBI_ALWAYS_INLINE int32_t depth_endpoint(V q)
{
    return _mm256_extract_epi32(_mm512_cvtepi64_epi32(q), 5) - 64;
}

/* Four groups of four pixels, each in u,v,r,g,b order, become
   sixteen u and sixteen r together, sixteen v and sixteen g, and
   sixteen b. Only the low half of b is used. */
typedef struct {
    V ur, vg, b;
} ShortPixels;

static WIDE JBI_ALWAYS_INLINE ShortPixels short_pixels(const V *p)
{
    V ur0 = OP(unpacklo_epi64)(p[0], p[1]), vg0 = OP(unpackhi_epi64)(p[0], p[1]);
    V ur1 = OP(unpacklo_epi64)(p[2], p[3]), vg1 = OP(unpackhi_epi64)(p[2], p[3]);
    V ix = _mm512_setr_epi64(0, 1, 8, 9, 2, 3, 10, 11);
    V blue = _mm512_setr_epi64(4, 5, 12, 13, 0, 0, 0, 0);
    ShortPixels r = {OP(permutex2var_epi64)(ur0, ix, ur1), OP(permutex2var_epi64)(vg0, ix, vg1),
                     OP(permutex2var_epi64)(ur0, blue, ur1)};

    return r;
}

/* One exact endpoint per segment after the first. A final
   one-pixel segment keeps its start and steps by zero. As in last,
   inv[d] = ceil(2^51 / d) for a short final step. */
static WIDE JBI_ALWAYS_INLINE void short_segment(wide_Planes64 *p, wide_Values lo, wide_Values hi,
                                                 V *value, V *pixels, int32_t *point, int span,
                                                 int last, int share)
{
#define SHORT_INV(d) (((UINT64_C(1) << 51) - 1) / (d) + 1)
    static const uint64_t inv[] = {
        0, SHORT_INV(1), SHORT_INV(2), SHORT_INV(3),
        SHORT_INV(4), SHORT_INV(5), SHORT_INV(6), SHORT_INV(7),
    };
#undef SHORT_INV
    int len = last >= span ? span : last;
    V a = OP(slli_epi64)(*value, 32 - QBITS);
    V t = len > 0 ? wide_exact64(p, len, lo, hi, 5, !share).v[0] : *value;
    V delta = OP(sub_epi64)(t, *value);
    V step = last >= span ? OP(slli_epi64)(delta, 32 - QBITS - (span == 8 ? 3 : 2))
                          : wide_last(delta, inv[len]);

    *value = t;
    if (share)
        *point = depth_endpoint(t);
    pixels[0] = four_pixels(a, step);
    if (span == 8)
        pixels[1] = four_pixels(OP(add_epi64)(a, OP(slli_epi64)(step, 2)), step);
}

/* For one to four segments, shade directly from the transposed
   attributes. No temporary pixel rows or partial loads. */
static WIDE JBI_ALWAYS_INLINE void short_draw(const jbi_vspan *c, const jbi_persp *pp, int y,
                                              int x0, int x1, uint32_t *zrow, int span, int share)
{
    wide_Values lo = wide_limits(pp->lo, 5), hi = wide_limits(pp->hi, 5);
    wide_Planes64 p;
    int dithered = c->shade == wide_shade_11001;
    int n = x1 - x0, half = n <= 16;
    int32_t points[5];
    __mmask32 active = UINT32_MAX >> (32 - n);
    V pixels[8] = {ZERO}, tex, di = ZERO, cr, cg, q;
    ShortPixels a;

    wide_start64(&p, c, x0 - pp->xa, y - pp->ya, 5);
    if (share)
        wide_share(c, &p, &lo, &hi);
    q = wide_exact64(&p, 0, lo, hi, 5, !share).v[0];
    if (share)
        points[0] = depth_endpoint(q);

    /* Fixed destinations let the compiler keep the groups in
       registers. Each span of eight supplies two adjacent groups. */
    short_segment(&p, lo, hi, &q, pixels, points + 1, span, n - 1, share);
    if (n > span)
        short_segment(&p, lo, hi, &q, pixels + span / 4, points + 2, span, n - 1 - span, share);
    if (n > 2 * span)
        short_segment(&p, lo, hi, &q, pixels + span / 2, points + 3, span, n - 1 - 2 * span, share);
    if (n > 3 * span)
        short_segment(&p, lo, hi, &q, pixels + 3 * span / 4, points + 4, span, n - 1 - 3 * span,
                      share);

    a = short_pixels(pixels);
    if (half) {
        cr = OP(shuffle_i64x2)(a.ur, a.ur, _MM_SHUFFLE(3, 2, 3, 2));
        cg = OP(shuffle_i64x2)(a.vg, a.vg, _MM_SHUFFLE(3, 2, 3, 2));
    } else {
        ShortPixels b = short_pixels(pixels + 4);

        cr = OP(shuffle_i64x2)(a.ur, b.ur, _MM_SHUFFLE(3, 2, 3, 2));
        cg = OP(shuffle_i64x2)(a.vg, b.vg, _MM_SHUFFLE(3, 2, 3, 2));
        a.ur = OP(shuffle_i64x2)(a.ur, b.ur, _MM_SHUFFLE(1, 0, 1, 0));
        a.vg = OP(shuffle_i64x2)(a.vg, b.vg, _MM_SHUFFLE(1, 0, 1, 0));
        a.b = OP(shuffle_i64x2)(a.b, b.b, _MM_SHUFFLE(1, 0, 1, 0));
    }
    tex = c->depth == 4 ? q16_texels(c, a.ur, a.vg, active, 4, half)
                        : q16_texels(c, a.ur, a.vg, active, 8, half);
    if (dithered) {
        di = wide_dither(y / c->scale, x0, span == 8);
        if (span == 8)
            di = wide_offsets(di, c->dither_col + x0, active);
    }
    wide_put(c, c->dst + (size_t)y * c->width + x0, active, zrow, x0, tex, cr, cg, a.b, di, 1, 0, 0,
             dithered);
    if (share)
        wide_zpoints(c->zw, c->plane.zfrac, points, zrow, x0, x1, n, span);
}

static WIDE JBI_ALWAYS_INLINE int short_row(const jbi_vspan *c, const jbi_persp *pp, int y, int x0,
                                            int x1, uint32_t *zrow, int share)
{
    /* Only ordinary opaque, paletted Gouraud rows. A custom shade
       function (including the attribute checks) still gets the buffer. */
    if ((unsigned)(x1 - x0 - 1) >= (unsigned)pp->span * 4 || (c->tpx & 1) || c->depth == 15 ||
        (c->shade != wide_shade_11000 && c->shade != wide_shade_11001))
        return 0;
    if (pp->span == 4)
        short_draw(c, pp, y, x0, x1, zrow, 4, share);
    else
        short_draw(c, pp, y, x0, x1, zrow, 8, share);
    return 1;
}
#endif

/* For four pixels the next store replaces the spare four lanes, or
   the last block ignores them. Either span divides JBI_VCHUNK.
   compact 0 uses the full planes, 1 the short ones and 2 the short
   ones with shared depth. These are constants in the callers. */
static TARGET JBI_ALWAYS_INLINE void NAME(row)(const jbi_vspan *c, const jbi_persp *pp, int y,
                                              int x0, int x1, uint32_t *zrow, int span,
                                              int count, int compact)
{
    jbi_i128 row[JBI_PERSP_ATTRS + 1], pt[JBI_PERSP_ATTRS + 1], w;
    jbi_vbuf b;
    int n, sub = span == 8 && c->depth == 15;
    NAME(Values) lo = NAME(limits)(pp->lo, count), hi = NAME(limits)(pp->hi, count), q;
    NAME(Planes) p, d;
    NAME(Planes64) small;
    NAME(Values) ahead = {0};
#ifdef FOUR_LANES
    const int pipeline = 0;
#else
    const int pipeline = compact;
    int32_t points[JBI_VCHUNK / 4 + 1];
#endif

    if (compact) {
        NAME(start64)(&small, c, x0 - pp->xa, y - pp->ya, count);
#ifndef FOUR_LANES
        if (compact == 2)
            wide_share(c, &small, &lo, &hi);
#endif
        q = NAME(exact64)(&small, 0, lo, hi, count, compact == 1);
    } else {
        jbi_persp_row(pp, y, row);
        jbi_persp_point(pp, row, x0, pt);
        p = NAME(planes)(pt, count);
        d = NAME(planes)(pp->gs, count);
        w = pt[0];
        q = NAME(exact)(pp, lo, hi, p, w, x0, y, count);
    }
    /* On AVX-512 keep two exact endpoints in registers, across
       chunk boundaries too. The next quotient can then run alongside
       interpolation of this segment. Stop at the last covered pixel,
       including for the first segment of a short row. */
    if (pipeline && x1 - 1 - x0 >= span)
        ahead = NAME(exact64)(&small, span, lo, hi, count, compact == 1);
    else if (pipeline && x1 - 1 > x0)
        ahead = NAME(exact64)(&small, x1 - 1 - x0, lo, hi, count, compact == 1);
    for (; x0 < x1; x0 += n) {
        n = x1 - x0 < JBI_VCHUNK ? x1 - x0 : JBI_VCHUNK;
#ifndef FOUR_LANES
        /* Keep very short pieces on the eight-pixel path. */
        int gather = sub && !(c->tpx & 1) && n >= 16;

        if (compact == 2)
            points[0] = depth_endpoint(q.v[0]);
#endif
        for (int i = 0; i < n; i += span) {
            int x = x0 + i, last = x1 - 1 - x;
            NAME(Values) a, step = {0}, t;
            jbi_v16 u, v;

            for (int k = 0; k < GROUPS(count); ++k)
                a.v[k] = OP(slli_epi64)(q.v[k], 32 - QBITS);
            if (last >= span) {
                int shift = 32 - QBITS - (span == 8 ? 3 : 2);

                if (pipeline) {
                    t = ahead;
                    if (last - span >= span)
                        ahead = NAME(exact64)(&small, span, lo, hi, count, compact == 1);
                    else if (last > span)
                        ahead = NAME(exact64)(&small, last - span, lo, hi, count, compact == 1);
                } else if (compact) {
                    t = NAME(exact64)(&small, span, lo, hi, count, compact == 1);
                } else {
                    w = jbi_w_add(w, pp->gs[0]);
                    NAME(advance)(&p, d, count);
                    t = NAME(exact)(pp, lo, hi, p, w, x + span, y, count);
                }
                for (int k = 0; k < GROUPS(count); ++k)
                    step.v[k] = OP(slli_epi64)(OP(sub_epi64)(t.v[k], q.v[k]), shift);
                q = t;
            } else if (last > 0) {
                uint64_t r = (((uint64_t)1 << 51) - 1) / (unsigned)last + 1;

                if (pipeline) {
                    t = ahead;
                } else if (compact) {
                    t = NAME(exact64)(&small, last, lo, hi, count, compact == 1);
                } else {
                    jbi_persp_point(pp, row, x1 - 1, pt);
                    t = NAME(exact)(pp, lo, hi, NAME(planes)(pt, count), pt[0], x1 - 1, y, count);
                }
                for (int k = 0; k < GROUPS(count); ++k)
                    step.v[k] = NAME(last)(OP(sub_epi64)(t.v[k], q.v[k]), r);
            }
#ifdef FOUR_LANES
            if (sub) {
                a.v[0] = avx2_scale(a.v[0], c->scale);
                step.v[0] = avx2_scale(step.v[0], c->scale);
            }
            V uv = avx2_parts(a.v[0], step.v[0], span, NULL);
            u = _mm256_castsi256_si128(uv);
            v = _mm256_extracti128_si256(uv, 1);
            if (count > 2) {
                jbi_v16 blue;
                V rg = avx2_parts(a.v[1], step.v[1], span, &blue);

                jbi_v16_store(b.c[0] + i, _mm256_castsi256_si128(rg));
                jbi_v16_store(b.c[1] + i, _mm256_extracti128_si256(rg, 1));
                jbi_v16_store(b.c[2] + i, blue);
            }
#else
            if (compact == 2 && last > 0)
                points[i / span + 1] = depth_endpoint(t.v[0]);
            if (sub) {
                V scale = SPLAT(c->scale);

                a.v[0] = _mm512_mask_mullo_epi64(a.v[0], 3, a.v[0], scale);
                step.v[0] = _mm512_mask_mullo_epi64(step.v[0], 3, step.v[0], scale);
            }
            V low = four_pixels(a.v[0], step.v[0]);

            if (span == 4) {
                u = _mm512_castsi512_si128(low);
                v = _mm_srli_si128(u, 8);
                if (count > 2) {
                    __m128i rg = _mm512_extracti32x4_epi32(low, 1);

                    jbi_v16_store(b.c[0] + i, rg);
                    jbi_v16_store(b.c[1] + i, _mm_srli_si128(rg, 8));
                    jbi_v16_store(b.c[2] + i, _mm512_extracti32x4_epi32(low, 2));
                }
            } else {
                V next = OP(add_epi64)(a.v[0], OP(slli_epi64)(step.v[0], 2));
                V high = four_pixels(next, step.v[0]);
                /* Four pixels per attribute in each half. Join the
                   halves within 128-bit lanes, u/r/b and v/g. */
                V ur = _mm512_unpacklo_epi64(low, high);
                V vg = _mm512_unpackhi_epi64(low, high);

                u = _mm512_castsi512_si128(ur);
                v = _mm512_castsi512_si128(vg);
                if (count > 2) {
                    jbi_v16_store(b.c[0] + i, _mm512_extracti32x4_epi32(ur, 1));
                    jbi_v16_store(b.c[1] + i, _mm512_extracti32x4_epi32(vg, 1));
                    jbi_v16_store(b.c[2] + i, _mm512_extracti32x4_epi32(ur, 2));
                }
            }
#endif
            if (!sub) {
                jbi_v16_store(b.uv + i, join_uv(u, v));
#ifndef FOUR_LANES
            } else if (gather) {
                jbi_v16_store(b.uv + i, u);
                jbi_v16_store(b.texel + i, v);
#endif
            } else {
                jbi_v16_store(b.texel + i, subtexels8(c, u, v, n - i));
            }
        }
#ifdef FOUR_LANES
        if (!sub)
            avx2_fetch(c, b.uv, b.texel, n);
#else
        if (gather) {
            fetch_subtexels(c, &b, n);
        } else if (!sub) {
            if (c->tpx & 1)
                fetch(c, b.uv, b.texel, n);
            else if (c->depth == 15)
                fetch_direct(c, &b, n);
            else if (c->depth == 4)
                wide_fetch(c, b.uv, b.texel, n, 4);
            else
                wide_fetch(c, b.uv, b.texel, n, 8);
        }
#endif
        c->shade(c, &b, b.texel, c->dst + (size_t)y * c->width, zrow, y / c->scale, x0, n);
#ifndef FOUR_LANES
        if (compact == 2)
            wide_zpoints(c->zw, c->plane.zfrac, points, zrow, x0, x1, n, span);
#endif
    }
}

static TARGET JBI_ALWAYS_INLINE void NAME(draw)(const jbi_vspan *c, const jbi_persp *pp, int y,
                                               int x0, int x1, uint32_t *zrow, int compact)
{
#ifdef FOUR_LANES
    if (pp->count == 2) {
        if (pp->span == 8)
            avx2_row(c, pp, y, x0, x1, zrow, 8, 2, compact);
        else
            avx2_row(c, pp, y, x0, x1, zrow, 4, 2, compact);
        return;
    }
    const int count = 5;
#else
    const int count = pp->count;
#endif
    if (pp->span == 8)
        NAME(row)(c, pp, y, x0, x1, zrow, 8, count, compact);
    else
        NAME(row)(c, pp, y, x0, x1, zrow, 4, count, compact);
}

static TARGET void NAME(run)(const jbi_vspan *c, const jbi_persp *pp, int y, int x0, int x1,
                             uint32_t *zrow)
{
    NAME(draw)(c, pp, y, x0, x1, zrow, 0);
}

#ifndef FOUR_LANES
#include "soft/persp_batch.h"
#endif

static TARGET void NAME(run64)(const jbi_vspan *c, const jbi_persp *pp, int y, int x0, int x1,
                               uint32_t *zrow)
{
#ifndef FOUR_LANES
    if (short_row(c, pp, y, x0, x1, zrow, 0))
        return;
    x0 = batch_start(c, pp, y, x0, x1, zrow, 0);
#endif
    NAME(draw)(c, pp, y, x0, x1, zrow, 1);
}

#ifndef FOUR_LANES
static TARGET void wide_run_z(const jbi_vspan *c, const jbi_persp *pp, int y, int x0, int x1,
                              uint32_t *zrow)
{
    if (short_row(c, pp, y, x0, x1, zrow, 1))
        return;
    x0 = batch_start(c, pp, y, x0, x1, zrow, 1);
    NAME(draw)(c, pp, y, x0, x1, zrow, 2);
}
#endif

#undef MAX_GROUPS
#undef GROUPS
#undef SPLAT
#undef OR
#undef ZERO
#undef OP
#undef V
#undef NAME
#undef TARGET
