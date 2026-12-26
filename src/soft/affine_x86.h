/* AVX-512 Gouraud rows with 16.16 steps. At 1x, the Q12
   gradients leave the low 16 bits of a Q32 value unchanged.
   Above 1x, JBI_RM_Q16 gives the corresponding guarantees about
   stepping and the signed clamp. All additions wrap, just as in
   the 64-bit rows. Included by vspan.c. */
typedef struct {
    __m512i p, step;
} Q16;

static WIDE JBI_ALWAYS_INLINE Q16 q16_start(int64_t first, jbi_v64 s01, int scaled)
{
    int shift = scaled ? 24 : 16;
    __m512i step = _mm512_set1_epi32((int)(jbi_v16_hi64(s01) >> shift));
    __m512i i = _mm512_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
    Q16 q;

    q.p = _mm512_add_epi32(_mm512_set1_epi32((int)((uint64_t)first >> shift)),
                           _mm512_mullo_epi32(step, i));
    q.step = _mm512_slli_epi32(step, 4);
    return q;
}

static WIDE JBI_ALWAYS_INLINE __m512i q16_block(Q16 *q, const jbi_vspan *c, int k, int scaled)
{
    static const uint16_t high[32] = {1,  3,  5,  7,  9,  11, 13, 15, 17, 19, 21,
                                      23, 25, 27, 29, 31, 33, 35, 37, 39, 41, 43,
                                      45, 47, 49, 51, 53, 55, 57, 59, 61, 63};
    __m512i next = _mm512_add_epi32(q->p, q->step);
    __m512i x = _mm512_permutex2var_epi16(q->p, _mm512_loadu_si512(high), next);

    q->p = _mm512_add_epi32(next, q->step);
    if (!scaled)
        return x;
    return _mm512_max_epi16(_mm512_min_epi16(x, _mm512_broadcast_i32x4(c->hi[k])),
                            _mm512_broadcast_i32x4(c->lo[k]));
}

/* A power-of-two scale puts the sub-texel in the low bits.
   Leave them unchanged when applying the window, add the scaled
   page origin and wrap at the scaled VRAM edge. */
static WIDE JBI_ALWAYS_INLINE __m512i q16_coord(__m512i v, unsigned n, unsigned keep, unsigned set,
                                                unsigned origin, unsigned size)
{
    __m512i x = _mm512_and_si512(v, _mm512_set1_epi16((short)((keep + 1) * n - 1)));

    x = _mm512_or_si512(x, _mm512_set1_epi16((short)(set * n)));
    x = _mm512_add_epi16(x, _mm512_set1_epi16((short)(origin * n)));
    return _mm512_and_si512(x, _mm512_set1_epi16((short)(size * n - 1)));
}

/* One pair of signed 16-bit lanes per pixel gives x + width y.
   At an even page origin both words read stay in the page. */
static WIDE JBI_ALWAYS_INLINE __m512i q16_gather(const jbi_vspan *c, __m512i xy, __mmask16 mask)
{
    __m512i off = _mm512_madd_epi16(xy, _mm512_set1_epi32((c->width << 16) + 1));
    __m512i tex = _mm512_mask_i32gather_epi32(_mm512_setzero_si512(), mask,
                                              _mm512_srli_epi32(off, 1), c->dst, 4);
    __mmask16 odd = _mm512_test_epi32_mask(off, _mm512_set1_epi32(1));

    return _mm512_mask_srli_epi32(tex, odd, tex, 16);
}

static WIDE JBI_ALWAYS_INLINE __m512i q16_subtexels(const jbi_vspan *c, __m512i u, __m512i v,
                                                    __mmask32 mask)
{
    static const uint16_t pairs[32] = {0,  32, 1,  33, 2,  34, 3,  35, 4,  36, 5,
                                       37, 6,  38, 7,  39, 8,  40, 9,  41, 10, 42,
                                       11, 43, 12, 44, 13, 45, 14, 46, 15, 47};
    unsigned n = (unsigned)c->scale;
    __m512i x = q16_coord(u, n, c->and_u, c->or_u, c->tpx, JBI_VRAM_W);
    __m512i y = q16_coord(v, n, c->and_v, c->or_v, c->tpy, JBI_VRAM_H);
    __m512i pos = _mm512_loadu_si512(pairs);
    __m512i lo = _mm512_permutex2var_epi16(x, pos, y);
    __m512i hi = _mm512_permutex2var_epi16(x, _mm512_add_epi16(pos, _mm512_set1_epi16(16)), y);

    return low_words(q16_gather(c, lo, (__mmask16)mask),
                     q16_gather(c, hi, (__mmask16)(mask >> 16)));
}

static WIDE JBI_ALWAYS_INLINE __m512i q16_texels(const jbi_vspan *c, __m512i u, __m512i v,
                                                 __mmask32 active, int depth)
{
    __m512i uv =
        _mm512_or_si512(_mm512_and_si512(u, _mm512_set1_epi16(255)), _mm512_slli_epi16(v, 8));
    __m512i a = gather_index(c, _mm512_castsi512_si256(uv), (__mmask16)active, depth);
    __m512i b = gather_index(c, _mm512_extracti64x4_epi64(uv, 1), (__mmask16)(active >> 16), depth);
    __m512i id = low_words(a, b);

    if (depth == 15)
        return id;
    if (depth == 4) {
        __m256i palette = _mm256_loadu_si256((const __m256i *)(const void *)c->clut);

        return _mm512_permutexvar_epi16(id, _mm512_broadcast_i64x4(palette));
    }
    return reg_palette(c, id);
}

static WIDE JBI_ALWAYS_INLINE void q16_affine(const jbi_vspan *c, int y, int x, int x1,
                                              const int64_t *a, uint32_t *zrow, int depth,
                                              int gouraud, int raw, int semi, int dithered,
                                              int scaled)
{
    uint16_t *row = c->dst + (size_t)y * (size_t)c->width;
    __m512i d = _mm512_setzero_si512();
    Q16 q[5];
    int count = depth ? 5 : 3;
    int sub = depth == 15 && scaled;

    (void)gouraud;
    for (int k = 0; k < count; ++k) {
        int64_t first = sub && k >= 3 ? jbi_w_mulw64(a[k], c->scale) : a[k];

        q[k] = q16_start(first, c->step[k].s01, scaled);
    }
    if (dithered)
        d = wide_dither(scaled ? y / c->scale : y, x, scaled);
    for (; x < x1; x += 32) {
        __mmask32 mask = x1 - x >= 32 ? UINT32_MAX : (1u << (x1 - x)) - 1u;
        __m512i t = _mm512_setzero_si512(), di = d;

        if (depth) {
            __m512i u = q16_block(q + 3, c, 3, scaled);
            __m512i v = q16_block(q + 4, c, 4, scaled);

            t = sub ? q16_subtexels(c, u, v, mask) : q16_texels(c, u, v, mask, depth);
        }
        if (dithered && scaled)
            di = wide_offsets(d, c->dither_col + x, mask);
        wide_put(c, row + x, mask, zrow, x, t, q16_block(q, c, 0, scaled),
                 q16_block(q + 1, c, 1, scaled), q16_block(q + 2, c, 2, scaled), di, depth != 0,
                 raw, semi, dithered);
    }
}
