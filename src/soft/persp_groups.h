/*
 * Eight independent perspective segments per vector. Short rows can
 * share a vector across row boundaries. Each lane has two exact
 * endpoints, with the last one in each row at xr - 1, and contributes
 * four or eight pixels to shading. The masks exclude partial segments,
 * transparent texels and unused lanes in the final group.
 *
 * Included by persp_batch.h for the same AVX-512 feature set. The
 * caller has ruled out self-sampling, mask tests and depth clipping.
 * The semi-transparent variant writes colour only.
 * Interpolated depths share W with the other planes.
 * The segments cover disjoint pixels and all belong to this worker.
 */
/* Carry one packed word per segment in a vector. The scaled
   surface is at most 8192 by 4096. That leaves seven bits for the
   endpoint distance, 0..8. */
_Static_assert(JBI_VRAM_W * JBI_MAX_SCALE <= 8192 && JBI_VRAM_H * JBI_MAX_SCALE <= 4096,
               "packed segment positions");

static BATCH JBI_ALWAYS_INLINE V group_plane(const jbi_vspan *c, int k, V x, V y)
{
    V a = SPLAT(jbi_w_from_u64(c->plane.a[k]));
    V gx = SPLAT(jbi_w_from_u64(c->plane.gx[k]));
    V gy = SPLAT(jbi_w_from_u64(c->plane.gy[k]));

    return OP(add_epi64)(a, OP(add_epi64)(OP(mullo_epi64)(gx, x), OP(mullo_epi64)(gy, y)));
}

/* A segment's first pixel is at (x, y). Make a dither index for
   each pixel in this block of 32. For 0 <= x,y < 8192 the reciprocal
   rounded up to 16 bits is exact after flooring: its error is below
   1/8, and the fractional part of the quotient is at most 7/8. */
static BATCH JBI_ALWAYS_INLINE V group_dither(const jbi_vspan *c, __m128i x, __m128i y, int span,
                                              int block)
{
    static const uint16_t pixels[32] = {
        0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15,
        16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
    };
    V i = _mm512_loadu_si512(pixels);
    V lane = OP(add_epi16)(OP(srli_epi16)(i, span == 4 ? 2 : 3), _mm512_set1_epi16(4 * block));
    V col = _mm512_permutexvar_epi16(lane, _mm512_castsi128_si512(x));
    V row, ix;
    __m128i dm = _mm_loadu_si128((const __m128i *)(const void *)jbi_dither_matrix);

    col = OP(add_epi16)(col, OP(and_si512)(i, _mm512_set1_epi16(span - 1)));
    if (span == 8) {
        col = OP(mulhi_epu16)(col, _mm512_broadcast_i32x4(c->inv));
        y = _mm_mulhi_epu16(y, c->inv);
    }
    row = _mm512_permutexvar_epi16(lane, _mm512_castsi128_si512(y));
    ix = OR(OP(and_si512)(col, _mm512_set1_epi16(3)), OP(slli_epi16)(row, 2));
    return _mm512_permutexvar_epi16(ix, _mm512_broadcast_i64x4(_mm256_cvtepi8_epi16(dm)));
}

/* Read just the pixels whose texels request blending. Each half
   of a 1x load can lie on a different row, right up to the last
   word in VRAM. The stores use the same positions but also write opaque pixels. */
static BATCH JBI_ALWAYS_INLINE __m128i group_load(const uint16_t *base, const uint32_t *dst,
                                                 unsigned mask, int span)
{
    if (span == 4) {
        __m128i a = _mm_maskz_loadu_epi16(mask & 15, base + dst[0]);
        __m128i b = _mm_maskz_loadu_epi16((mask >> 4) & 15, base + dst[1]);

        return _mm_unpacklo_epi64(a, b);
    }
    return _mm_maskz_loadu_epi16((__mmask8)mask, base + dst[0]);
}

static BATCH JBI_ALWAYS_INLINE V group_blend(const jbi_vspan *c, const uint32_t *dst, int span,
                                             __mmask32 blend, V out)
{
    int step = 8 / span;
    V back = _mm512_castsi128_si512(group_load(c->dst, dst, blend, span));

    back = _mm512_inserti32x4(back, group_load(c->dst, dst + step, blend >> 8, span), 1);
    back = _mm512_inserti32x4(back, group_load(c->dst, dst + 2 * step, blend >> 16, span), 2);
    back = _mm512_inserti32x4(back, group_load(c->dst, dst + 3 * step, blend >> 24, span), 3);
    back = OP(and_si512)(back, _mm512_set1_epi16(0x7fff));
    return _mm512_mask_mov_epi16(out, blend, wide_vblend(back, out, c->semi_mode));
}

/* Store only the active lanes, even when the row ends at the last
   word in VRAM. Each 128-bit piece is one or two independent spans. */
static BATCH JBI_ALWAYS_INLINE void group_store(uint16_t *base, const uint32_t *dst, unsigned mask,
                                                __m128i v, int span)
{
    if (span == 4) {
        _mm_mask_storeu_epi16(base + dst[0], mask & 15, v);
        _mm_mask_storeu_epi16(base + dst[1], (mask >> 4) & 15, _mm_srli_si128(v, 8));
    } else {
        _mm_mask_storeu_epi16(base + dst[0], (__mmask8)mask, v);
    }
}

/* Replicate the left endpoint and step of each segment. The conversion
   to binary32 matches the horizontal batches, and only the pixels that
   wrote colour may write depth. */
static BATCH JBI_ALWAYS_INLINE void group_depth(uint32_t *base, const uint32_t *dst, unsigned mask,
                                                int span, int first, V a, V d, int frac)
{
    V index = _mm512_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
    V k = OP(and_si512)(index, _mm512_set1_epi32(span - 1));
    V l = OP(add_epi32)(OP(srli_epi32)(index, span == 8 ? 3 : 2), _mm512_set1_epi32(first));
    V start = _mm512_permutexvar_epi32(l, a);
    V step = _mm512_permutexvar_epi32(l, d);
    V v = OP(add_epi32)(start, OP(mullo_epi32)(k, step));

    v = wide_zbits(v, frac);
    if (span == 8) {
        _mm256_mask_storeu_epi32(base + dst[0], (__mmask8)mask, _mm512_castsi512_si256(v));
        _mm256_mask_storeu_epi32(base + dst[1], (__mmask8)(mask >> 8),
                                 _mm512_extracti64x4_epi64(v, 1));
    } else {
        _mm_mask_storeu_epi32(base + dst[0], (__mmask8)mask, _mm512_castsi512_si128(v));
        _mm_mask_storeu_epi32(base + dst[1], (__mmask8)(mask >> 4),
                              _mm512_extracti32x4_epi32(v, 1));
        _mm_mask_storeu_epi32(base + dst[2], (__mmask8)(mask >> 8),
                              _mm512_extracti32x4_epi32(v, 2));
        _mm_mask_storeu_epi32(base + dst[3], (__mmask8)(mask >> 12),
                              _mm512_extracti32x4_epi32(v, 3));
    }
}

static BATCH JBI_ALWAYS_INLINE void group_draw(const jbi_vspan *c, const jbi_persp *pp,
                                               __m256i group, uint64_t mask, int span, int depth,
                                               int dither, int semi, uint32_t *zplane, int neutral)
{
    /* Q32 gives the same floors as Q40 here, by the argument in
       persp_x86.h. No sub-texel bits are needed for paletted textures.
       For length d, floor(|delta| 2^10 / d) is the high 52 bits of
       (|delta| << 11) ceil(2^51 / d). The upward error is below
       2^-11, less than 1/d. Both operands fit 52 bits. Slot zero
       serves eight and also zero, where delta is zero. */
#define GROUP_INV(d) (((UINT64_C(1) << 51) - 1) / (d) + 1)
    static const uint64_t inv[8] = {
        GROUP_INV(8), GROUP_INV(1), GROUP_INV(2), GROUP_INV(3),
        GROUP_INV(4), GROUP_INV(5), GROUP_INV(6), GROUP_INV(7),
    };
#undef GROUP_INV
    V packed = _mm512_cvtepu32_epi64(group);
    V xx = OP(and_si512)(packed, SPLAT(8191));
    V yy = OP(and_si512)(OP(srli_epi64)(packed, 13), SPLAT(4095));
    __m128i x = _mm512_cvtepi64_epi16(xx);
    __m128i y = _mm512_cvtepi64_epi16(yy);
    V left = OP(sub_epi64)(xx, SPLAT(pp->xa));
    V row = OP(sub_epi64)(yy, SPLAT(pp->ya));
    V distance = OP(srli_epi64)(packed, 25);
    V right = OP(add_epi64)(left, distance);
    BatchDiv l = batch_divisor(group_plane(c, 0, left, row));
    BatchDiv r = batch_divisor(group_plane(c, 0, right, row));
    V recip = _mm512_permutexvar_epi64(distance, _mm512_loadu_si512(inv));
    V q[2][5];
    V za = ZERO, zd = ZERO;

    /* Compute pixel offsets for the eight masked stores together.
       A segment never crosses a row or the depth window. */
    uint32_t colour[8], depths[8];
    V at = OP(add_epi64)(xx, OP(mul_epu32)(yy, SPLAT(c->width)));

    _mm256_storeu_si256((__m256i *)(void *)colour, _mm512_cvtepi64_epi32(at));
    if (zplane) {
        at = OP(add_epi64)(xx, OP(mul_epu32)(yy, SPLAT(c->zw)));
        _mm256_storeu_si256((__m256i *)(void *)depths, _mm512_cvtepi64_epi32(at));

        /* Depth has no fractional step bits. For a delta below 2^31
           the same reciprocal, multiplied by twice the magnitude, raises
           the quotient by less than 2^-20. Truncate towards zero. */
        V n = SPLAT(jbi_w_from_u64(c->plane.zn));
        V a = batch_quot(n, &l, c->plane.zlo, c->plane.zhi, 0);
        V b = batch_quot(n, &r, c->plane.zlo, c->plane.zhi, 0);
        V delta = OP(sub_epi64)(b, a);
        V d = _mm512_madd52hi_epu64(ZERO, OP(slli_epi64)(_mm512_abs_epi64(delta), 1), recip);

        d = _mm512_mask_sub_epi64(d, _mm512_movepi64_mask(delta), ZERO, d);
        za = _mm512_castsi256_si512(_mm512_cvtepi64_epi32(a));
        zd = _mm512_castsi256_si512(_mm512_cvtepi64_epi32(d));
    }

    /* Interpolate one or three lighting values alongside u and v.
       Unroll to keep q in registers through shading. The texel
       contributes its own colour in either case. */
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (int k = 0; k < (neutral ? 3 : 5); ++k) {
        int hi = pp->hi[k] << QBITS;
        V a = batch_quot(group_plane(c, k + 1, left, row), &l, 0, hi, 64);
        V b = batch_quot(group_plane(c, k + 1, right, row), &r, 0, hi, 64);
        V delta = OP(sub_epi64)(b, a);
        V d = _mm512_madd52hi_epu64(ZERO, OP(slli_epi64)(_mm512_abs_epi64(delta), 11), recip);
        V first;

        d = _mm512_mask_sub_epi64(d, _mm512_movepi64_mask(delta), ZERO, d);
        a = OP(slli_epi64)(a, 32 - QBITS);
        first = four_ordered(a, d, span == 8);
        if (span == 8) {
            V last = four_ordered(OP(add_epi64)(a, OP(slli_epi64)(d, 2)), d, 1);

            q[0][k] = _mm512_unpacklo_epi64(first, last);
            q[1][k] = _mm512_unpackhi_epi64(first, last);
        } else {
            q[0][k] = first;
        }
    }
    for (int j = 0; j < span / 4; ++j) {
        unsigned active = (uint32_t)(mask >> (32 * j));
        V t = q16_texels(c, q[j][0], q[j][1], active, depth, 0);
        V di = dither ? group_dither(c, x, y, span, j) : ZERO;
        V out = wide_colour(t, q[j][2], q[j][neutral ? 2 : 3], q[j][neutral ? 2 : 4], di, 1, 0,
                            dither);
        const uint32_t *dst = colour + 4 * j;
        int step = 8 / span;

        if (semi) {
            __mmask32 blend = active & _mm512_movepi16_mask(t);

            if (blend)
                out = group_blend(c, dst, span, blend, out);
        }
        out = OR(out, OR(OP(and_si512)(t, _mm512_set1_epi16(-32768)),
                         _mm512_broadcast_i32x4(c->set_mask)));
        active &= _mm512_cmpneq_epi16_mask(t, ZERO);
        group_store(c->dst, dst, active, _mm512_extracti32x4_epi32(out, 0), span);
        group_store(c->dst, dst + step, active >> 8, _mm512_extracti32x4_epi32(out, 1), span);
        group_store(c->dst, dst + 2 * step, active >> 16, _mm512_extracti32x4_epi32(out, 2), span);
        group_store(c->dst, dst + 3 * step, active >> 24, _mm512_extracti32x4_epi32(out, 3), span);
        if (zplane) {
            const uint32_t *p = depths + 4 * j;

            group_depth(zplane, p, active, span, 4 * j, za, zd, c->plane.zfrac);
            group_depth(zplane, p + 16 / span, active >> 16, span, 4 * j + 16 / span, za, zd,
                        c->plane.zfrac);
        }
    }
}

static BATCH JBI_ALWAYS_INLINE void group_rows(const jbi_vspan *c, const jbi_persp *pp,
                                               const jbi_tri_rec *r, const jbi_htri_rec *h,
                                               const jbi_rows *rows, int span, int depth,
                                               int dither, int semi, uint32_t *zplane)
{
    const jbi_rec_draw *draw = h ? &h->d : &r->d;
    jbi_edges edges;
    jbi_hedges hedges;
    __m256i group = _mm256_setzero_si256();
    uint64_t mask = 0;
    int m = 0, y = draw->y0 - 1, x = 0, xr = 0;

    if (h)
        hedges = jbi_htri_edges(h);
    else
        edges = jbi_tri_edges(r);
    /* Keep the next segment across groups so the final partial group
       goes through the same inlined shader as the full groups. */
    for (;;) {
        while (x >= xr) {
            ++y;
            if (!jbi_rows_owns(rows, y))
                y = jbi_rows_next(rows, y);
            if (y > draw->y1)
                break;
            if (h)
                jbi_htri_span(h, &hedges, (int64_t)y * 256, &x, &xr);
            else
                jbi_tri_span(r, &edges, y, &x, &xr);
        }
        if (x < xr) {
            int last = xr - x - 1;
            int n = last >= span ? span : last + 1;
            int packed = x | (y << 13) | ((last >= span ? span : last) << 25);

            /* Shift the oldest segment towards lane zero. */
            group = _mm256_alignr_epi32(_mm256_set1_epi32(packed), group, 1);
            mask |= ((UINT64_C(1) << n) - 1) << (span * m);
            x += span;
            if (++m < 8)
                continue;
        } else {
            if (!m)
                break;
            /* Move the final m segments to the low lanes, repeating
               the last one for valid W and N in all inactive lanes. */
            __m256i lane = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
            __m256i last = _mm256_set1_epi32(m - 1);
            __m256i start = _mm256_set1_epi32(8 - m);

            lane = _mm256_add_epi32(start, _mm256_min_epi32(lane, last));
            group = _mm256_permutexvar_epi32(lane, group);
        }
        if (c->plane.neutral)
            group_draw(c, pp, group, mask, span, depth, dither, semi, zplane, 1);
        else
            group_draw(c, pp, group, mask, span, depth, dither, semi, zplane, 0);
        if (m < 8)
            break;
        mask = 0;
        m = 0;
    }
}

static BATCH JBI_ALWAYS_INLINE void group_triangle(const jbi_vspan *c, const jbi_persp *pp,
                                                   const jbi_tri_rec *r, const jbi_htri_rec *h,
                                                   const jbi_rows *rows, int dither,
                                                   uint32_t *zplane)
{
    if (h) {
        if (c->depth == 4)
            group_rows(c, pp, NULL, h, rows, 8, 4, dither, 0, zplane);
        else
            group_rows(c, pp, NULL, h, rows, 8, 8, dither, 0, zplane);
    } else if (c->depth == 4) {
        group_rows(c, pp, r, NULL, rows, 4, 4, dither, 0, zplane);
    } else {
        group_rows(c, pp, r, NULL, rows, 4, 8, dither, 0, zplane);
    }
}

/* Specialise once per triangle so the common colour-only loop
   needs no depth pointers, mask checks or interpolation. */
static BATCH void blend_groups(const jbi_vspan *c, const jbi_persp *pp, const jbi_tri_rec *r,
                               const jbi_htri_rec *h, const jbi_rows *rows, int dither)
{
    if (h)
        group_rows(c, pp, NULL, h, rows, 8, 4, dither, 1, NULL);
    else
        group_rows(c, pp, r, NULL, rows, 4, 4, dither, 1, NULL);
}

static BATCH void draw_groups(const jbi_vspan *c, const jbi_persp *pp, const jbi_tri_rec *r,
                              const jbi_htri_rec *h, const jbi_rows *rows, int dither,
                              uint32_t *zplane)
{
    if (zplane)
        group_triangle(c, pp, r, h, rows, dither, zplane);
    else
        group_triangle(c, pp, r, h, rows, dither, NULL);
}
