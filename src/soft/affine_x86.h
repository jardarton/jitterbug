/* AVX-512 Gouraud rows with 16.16 steps. At 1x, the Q12
   gradients leave the low 16 bits of a Q32 value unchanged.
   Above 1x, JBI_RM_Q16 bounds the values before the signed clamp.
   All additions wrap, just as in the 64-bit rows. Included by vspan.c. */
enum { Q16_1X, Q16_DIRECT, Q16_RESCALED };

typedef struct {
    __m512i p, step;
} Q16;

static WIDE JBI_ALWAYS_INLINE Q16 q16_ramp(uint32_t first, uint32_t dx)
{
    __m512i step = _mm512_set1_epi32((int)dx);
    __m512i i = _mm512_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
    Q16 q;

    q.p = _mm512_add_epi32(_mm512_set1_epi32((int)first), _mm512_mullo_epi32(step, i));
    q.step = _mm512_slli_epi32(step, 4);
    return q;
}

/* Each integer part occupies a 16-bit lane. Undo the factor of n
   for everything but sub-texels. The reciprocal is exact up to
   255 n (subtexels8). Above that, even an overestimate clamps to
   the same high endpoint. */
static WIDE JBI_ALWAYS_INLINE __m512i q16_limit(const jbi_vspan *c, __m512i x, int k, int pass,
                                                int sub)
{
    if (!pass)
        return x;
    if (pass == Q16_RESCALED && !sub)
        x = _mm512_mulhi_epu16(_mm512_max_epi16(x, _mm512_setzero_si512()),
                               _mm512_broadcast_i32x4(c->inv));
    return _mm512_max_epi16(_mm512_min_epi16(x, _mm512_broadcast_i32x4(c->hi[k])),
                            _mm512_broadcast_i32x4(c->lo[k]));
}

static WIDE JBI_ALWAYS_INLINE __m512i high_words(__m512i a, __m512i b)
{
    static const uint16_t high[32] = {1,  3,  5,  7,  9,  11, 13, 15, 17, 19, 21,
                                      23, 25, 27, 29, 31, 33, 35, 37, 39, 41, 43,
                                      45, 47, 49, 51, 53, 55, 57, 59, 61, 63};

    return _mm512_permutex2var_epi16(a, _mm512_loadu_si512(high), b);
}

static WIDE JBI_ALWAYS_INLINE __m512i q16_block(Q16 *q, const jbi_vspan *c, int k, int pass,
                                                int half)
{
    __m512i next = _mm512_add_epi32(q->p, q->step);
    __m512i x;

    if (half)
        x = _mm512_zextsi256_si512(_mm512_cvtepi32_epi16(_mm512_srli_epi32(q->p, 16)));
    else
        x = high_words(q->p, next);

    q->p = _mm512_add_epi32(next, q->step);
    return q16_limit(c, x, k, pass, k >= 3 && c->depth == 15);
}

/* A power-of-two scale puts the sub-texel in the low bits.
   Leave them unchanged when applying the window, add the scaled
   page origin and wrap at the scaled VRAM edge. At other scales
   split and reassemble the coordinate as in sub_texel. */
static WIDE JBI_ALWAYS_INLINE __m512i q16_coord(__m512i v, unsigned n, unsigned keep, unsigned set,
                                                unsigned origin, unsigned size, int pass,
                                                jbi_v16 inv)
{
    if (pass == Q16_RESCALED) {
        __m512i m = _mm512_set1_epi16((short)n);
        __m512i whole = _mm512_mulhi_epu16(v, _mm512_broadcast_i32x4(inv));
        __m512i sub = _mm512_sub_epi16(v, _mm512_mullo_epi16(whole, m));

        whole = _mm512_and_si512(whole, _mm512_set1_epi16((short)keep));
        whole = _mm512_or_si512(whole, _mm512_set1_epi16((short)set));
        whole = _mm512_add_epi16(whole, _mm512_set1_epi16((short)origin));
        whole = _mm512_and_si512(whole, _mm512_set1_epi16((short)(size - 1)));
        return _mm512_add_epi16(_mm512_mullo_epi16(whole, m), sub);
    }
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

/* Each contiguous group of 32 direct texels on an aligned
   page lies in a single 32x32 tile. Loading that group cannot
   touch a tile outside the reads of a covered pixel. */
static WIDE JBI_ALWAYS_INLINE __m512i texture_line(const jbi_vspan *c, __m512i line)
{
    unsigned uv = (uint16_t)_mm_cvtsi128_si32(_mm512_castsi512_si128(line));
    unsigned x = (c->tpx + (uv & 255u)) & (JBI_VRAM_W - 1);
    unsigned y = uv >> 8;

    return _mm512_loadu_si512(c->page + y * JBI_VRAM_W + x);
}

/* Direct 15-bit rows start in lane zero. Try its line and, if
   needed, the first other line. For more scattered reads, or
   paletted textures, gather one pair of words per active lane. */
static WIDE JBI_ALWAYS_INLINE __m512i texel_words(const jbi_vspan *c, __m512i uv, __mmask32 active,
                                                  int depth, int half)
{
    if (depth == 15 && !(c->tpx & 31u)) {
        __m512i xy = _mm512_or_si512(_mm512_and_si512(uv, _mm512_broadcast_i32x4(c->and_uv)),
                                     _mm512_broadcast_i32x4(c->or_uv));
        __m512i lines = _mm512_and_si512(xy, _mm512_set1_epi16(-32));
        __m512i a = _mm512_broadcastw_epi16(_mm512_castsi512_si128(lines));
        __mmask32 other = _mm512_mask_cmpneq_epi16_mask(active, lines, a);

        if (!other)
            return _mm512_permutexvar_epi16(xy, texture_line(c, a));
        __m512i at = _mm512_set1_epi16((short)__builtin_ctz(other));
        __m512i b = _mm512_permutexvar_epi16(at, lines);

        if (!_mm512_mask_cmpneq_epi16_mask(other, lines, b)) {
            __m512i index = _mm512_and_si512(xy, _mm512_set1_epi16(31));

            index = _mm512_mask_add_epi16(index, other, index, _mm512_set1_epi16(32));
            return _mm512_permutex2var_epi16(texture_line(c, a), index, texture_line(c, b));
        }
    }
    __m512i a = gather_index(c, _mm512_castsi512_si256(uv), (__mmask16)active, depth);

    if (half)
        return _mm512_zextsi256_si512(_mm512_cvtepi32_epi16(a));
    __m512i b = gather_index(c, _mm512_extracti64x4_epi64(uv, 1), (__mmask16)(active >> 16), depth);

    return low_words(a, b);
}

static WIDE JBI_ALWAYS_INLINE __m512i palette_texels(const jbi_vspan *c, __m512i id, int depth)
{
    if (depth == 4) {
        __m256i palette = _mm256_loadu_si256((const __m256i *)(const void *)c->clut);

        return _mm512_permutexvar_epi16(id, _mm512_broadcast_i64x4(palette));
    }
    return reg_palette(c, id);
}

static WIDE JBI_ALWAYS_INLINE __m512i q16_texels(const jbi_vspan *c, __m512i u, __m512i v,
                                                 __mmask32 active, int depth, int half)
{
    __m512i uv =
        _mm512_or_si512(_mm512_and_si512(u, _mm512_set1_epi16(255)), _mm512_slli_epi16(v, 8));
    __m512i id = texel_words(c, uv, active, depth, half);

    return depth == 15 ? id : palette_texels(c, id, depth);
}

/* Affine palette indices already have one 32-bit lane per coordinate,
   as the gather needs. Clamp the high half in place, then apply the
   window there, discarding the unused low half. The row stride is
   2^9 words. Texels are 2^2 or 2^3 bits each. */
static WIDE JBI_ALWAYS_INLINE __m512i q16_index_at(const jbi_vspan *c, __m512i u, __m512i v,
                                                  __mmask16 active, int depth, int pass)
{
    __m512i x = q16_limit(c, u, 3, pass, 0);
    __m512i y = q16_limit(c, v, 4, pass, 0);

    x = _mm512_or_si512(_mm512_and_si512(x, _mm512_set1_epi32((int)(c->and_u << 16))),
                         _mm512_set1_epi32((int)(c->or_u << 16)));
    y = _mm512_or_si512(_mm512_and_si512(y, _mm512_set1_epi32((int)(c->and_v << 16))),
                         _mm512_set1_epi32((int)(c->or_v << 16)));
    return gather_bits(c, _mm512_srli_epi32(y, 16 - 9),
                       _mm512_srli_epi32(x, depth == 4 ? 16 - 2 : 16 - 3), active);
}

static WIDE JBI_ALWAYS_INLINE __m512i q16_indices(const jbi_vspan *c, Q16 *u, Q16 *v,
                                                  __mmask16 active, int depth, int pass)
{
    __m512i indices = q16_index_at(c, u->p, v->p, active, depth, pass);

    u->p = _mm512_add_epi32(u->p, u->step);
    v->p = _mm512_add_epi32(v->p, v->step);
    return indices;
}

static WIDE JBI_ALWAYS_INLINE __m512i q16_subtexels(const jbi_vspan *c, __m512i u, __m512i v,
                                                    __mmask32 mask, int pass)
{
    static const uint16_t pairs[32] = {0,  32, 1,  33, 2,  34, 3,  35, 4,  36, 5,
                                       37, 6,  38, 7,  39, 8,  40, 9,  41, 10, 42,
                                       11, 43, 12, 44, 13, 45, 14, 46, 15, 47};
    /* The coordinates are already in sub-texels. For an unchanged
       page, discard the fractional part with the exact reciprocal
       (subtexels8) before applying the ordinary texture window. */
    if (c->replicated) {
        __m512i inv = _mm512_broadcast_i32x4(c->inv);

        return q16_texels(c, _mm512_mulhi_epu16(u, inv), _mm512_mulhi_epu16(v, inv), mask, 15, 0);
    }
    unsigned n = (unsigned)c->scale;
    __m512i x = q16_coord(u, n, c->and_u, c->or_u, c->tpx, JBI_VRAM_W, pass, c->inv);
    __m512i y = q16_coord(v, n, c->and_v, c->or_v, c->tpy, JBI_VRAM_H, pass, c->inv);
    __m512i pos = _mm512_loadu_si512(pairs);
    __m512i lo = _mm512_permutex2var_epi16(x, pos, y);
    __m512i hi = _mm512_permutex2var_epi16(x, _mm512_add_epi16(pos, _mm512_set1_epi16(16)), y);

    return low_words(q16_gather(c, lo, (__mmask16)mask),
                     q16_gather(c, hi, (__mmask16)(mask >> 16)));
}

/* At most sixteen pixels in a short row. Only one set of
   attributes and one gather are needed, and the lower sixteen lanes
   alone take part in the masked shading and stores. Colours use
   zero, one or three ramps for flat, neutral or full lighting. */
static WIDE JBI_ALWAYS_INLINE void q16_put(const jbi_vspan *c, uint16_t *row, int x, Q16 q[5],
                                           uint32_t *zrow, __m512i d, __mmask32 mask, int half,
                                           int depth, int ramps, int raw, int semi, int dithered,
                                           int pass)
{
    int sub = depth == 15 && pass;
    __m512i t = _mm512_setzero_si512(), di = d, r, g, b;

    if (depth == 4 || depth == 8) {
        __m512i a = q16_indices(c, q + 3, q + 4, (__mmask16)mask, depth, pass);
        __m512i id = half ? _mm512_zextsi256_si512(_mm512_cvtepi32_epi16(a))
                          : low_words(a, q16_indices(c, q + 3, q + 4, (__mmask16)(mask >> 16),
                                                     depth, pass));

        t = palette_texels(c, id, depth);
    } else if (depth) {
        __m512i u = q16_block(q + 3, c, 3, pass, half);
        __m512i v = q16_block(q + 4, c, 4, pass, half);

        t = sub ? q16_subtexels(c, u, v, mask, pass) : q16_texels(c, u, v, mask, depth, half);
    }
    if (dithered && pass)
        di = wide_offsets(d, c->dither_col + x, mask);
    if (ramps) {
        r = q16_block(q, c, 0, pass, half);
        g = ramps == 1 ? r : q16_block(q + 1, c, 1, pass, half);
        b = ramps == 1 ? r : q16_block(q + 2, c, 2, pass, half);
    } else {
        r = _mm512_broadcast_i32x4(c->flat[0]);
        g = _mm512_broadcast_i32x4(c->flat[1]);
        b = _mm512_broadcast_i32x4(c->flat[2]);
    }
    wide_put(c, row + x, mask, zrow, x, t, r, g, b, di, depth != 0, raw, semi, dithered);
}

/* For a scale n that does not divide 2^28, step every attribute
   multiplied by n, as for sub-texels. The Q40 step s is floor(g
   2^28 / n), so n s = g 2^28 - r with 0 <= r < n, for either sign.
   Ignore -r only if all the subtractions up to the last pixel fit
   in the low 28 bits of n times the starting value. The high bits
   then step by g exactly, so the high word of the Q16 accumulator
   gives the exact floor throughout. Otherwise return before writing
   any pixels and let the general row draw it. */
static WIDE JBI_ALWAYS_INLINE int q16_affine(const jbi_vspan *c, int y, int x, int x1,
                                             const int64_t *a, uint32_t *zrow, int depth,
                                             int gouraud, int raw, int semi, int dithered, int pass)
{
    uint16_t *row = c->dst + (size_t)y * (size_t)c->width;
    __m512i d = _mm512_setzero_si512();
    Q16 q[5];
    int count = depth ? 5 : 3;
    int sub = depth == 15 && pass;
    int ramps = gouraud ? 3 : 0;

    for (int k = gouraud ? 0 : 3; k < count; ++k) {
        uint64_t first = (uint64_t)a[k], dx = jbi_v16_hi64(c->step[k].s01);
        uint64_t n = (unsigned)c->scale;

        if (pass == Q16_RESCALED || (sub && k >= 3))
            first *= n;
        if (pass == Q16_RESCALED) {
            uint64_t low = (1u << 28) - 1u, r;

            if (!sub || k < 3) /* sub-texel steps already include n */
                dx *= n;
            r = -dx & low;
            if ((first & low) < r * (unsigned)(x1 - x - 1))
                return 0;
            dx += r;
        }
        int shift = pass ? 24 : 16;
        q[k] = q16_ramp((uint32_t)(first >> shift), (uint32_t)(dx >> shift));
    }
    if (dithered)
        d = wide_dither(pass ? y / c->scale : y, x, pass);
    if (depth && !sub && x1 - x <= 16) {
        q16_put(c, row, x, q, zrow, d, (1u << (x1 - x)) - 1u, 1, depth, ramps,
                raw, semi, dithered, pass);
        return 1;
    }
    for (; x < x1; x += 32) {
        __mmask32 mask = x1 - x >= 32 ? UINT32_MAX : (1u << (x1 - x)) - 1u;

        q16_put(c, row, x, q, zrow, d, mask, 0, depth, ramps, raw, semi, dithered, pass);
    }
    return 1;
}

/* Four independent runs of up to eight pixels at 1x. Each packed
   position is x | y << 16. Broadcast each into eight lanes and use
   the first five of those lanes to find the starts of r, g, b, u, v.
   The same eight steps from each start apply to all four runs. */
static WIDE JBI_ALWAYS_INLINE void q16_group(const jbi_vspan *c, const uint32_t a[15],
                                            __m128i positions, __mmask32 mask, int depth)
{
    __m512i lane = _mm512_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7, 0, 1, 2, 3, 4, 5, 6, 7);
    __m512i pair = _mm512_setr_epi32(0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1);
    __m512i dx = _mm512_broadcast_i64x4(_mm256_maskz_loadu_epi32(31, a + 5));
    __m512i dy = _mm512_broadcast_i64x4(_mm256_maskz_loadu_epi32(31, a + 10));
    __m512i start[2], values[5][2], indices[2], phase[2];

    for (int i = 0; i < 2; ++i) {
        __m512i index = _mm512_add_epi32(pair, _mm512_set1_epi32(2 * i));
        __m512i xy = _mm512_permutexvar_epi32(index, _mm512_castsi128_si512(positions));
        __m512i x = _mm512_and_si512(xy, _mm512_set1_epi32(65535));
        __m512i y = _mm512_srli_epi32(xy, 16);

        start[i] = _mm512_add_epi32(_mm512_mullo_epi32(dx, x), _mm512_mullo_epi32(dy, y));
        /* The low four bits select the dither entry. x is below
           1024, so shifting xy by 14 gives exactly 4*y. */
        phase[i] = _mm512_or_si512(_mm512_srli_epi32(xy, 14),
                                  _mm512_and_si512(_mm512_add_epi32(xy, lane),
                                                   _mm512_set1_epi32(3)));
    }
    for (int k = 0; k < 5; ++k) {
        __m512i steps = _mm512_mullo_epi32(lane, _mm512_set1_epi32((int)a[k + 5]));
        __m512i ramp = _mm512_add_epi32(steps, _mm512_set1_epi32((int)a[k]));
        __m512i select = _mm512_add_epi32(_mm512_slli_epi32(pair, 3), _mm512_set1_epi32(k));

        for (int i = 0; i < 2; ++i)
            values[k][i] = _mm512_add_epi32(ramp, _mm512_permutexvar_epi32(select, start[i]));
    }
    for (int i = 0; i < 2; ++i)
        indices[i] = q16_index_at(c, values[3][i], values[4][i], (__mmask16)(mask >> (16 * i)),
                                  depth, Q16_1X);
    __m512i texels = palette_texels(c, low_words(indices[0], indices[1]), depth);
    __m128i dm = _mm_loadu_si128((const __m128i *)(const void *)jbi_dither_matrix);
    __m512i matrix = _mm512_broadcast_i64x4(_mm256_cvtepi8_epi16(dm));
    __m512i d = _mm512_permutexvar_epi16(low_words(phase[0], phase[1]), matrix);
    __m512i out = wide_colour(texels, high_words(values[0][0], values[0][1]),
                              high_words(values[1][0], values[1][1]),
                              high_words(values[2][0], values[2][1]), d, 1, 0, 1);
    __m128i dst = _mm_madd_epi16(positions, _mm_set1_epi32((JBI_VRAM_W << 16) + 1));

    mask &= _mm512_cmpneq_epi16_mask(texels, _mm512_setzero_si512());
    out = _mm512_or_si512(out, _mm512_and_si512(texels, _mm512_set1_epi16(-32768)));
    out = _mm512_or_si512(out, _mm512_broadcast_i32x4(c->set_mask));
#define STORE_RUN(I)                                                                       \
    _mm_mask_storeu_epi16(c->dst + _mm_extract_epi32(dst, I), (__mmask8)(mask >> (8 * I)), \
                          _mm512_extracti32x4_epi32(out, I))
    STORE_RUN(0);
    STORE_RUN(1);
    STORE_RUN(2);
    STORE_RUN(3);
#undef STORE_RUN
}

/* No self-sampling, mask checks, blending or depth. All the runs
   own disjoint pixels. Unused positions are zero or an earlier
   valid address and have no active lanes in the gathers or stores. */
static WIDE JBI_ALWAYS_INLINE void q16_short_rows(const jbi_vspan *c, const jbi_tri_rec *r,
                                                 const jbi_rows *rows, const uint32_t a[15],
                                                 int depth)
{
    jbi_edges edges = jbi_tri_edges(r);
    __m128i positions = _mm_setzero_si128();
    uint32_t mask = 0;

    for (int y = r->d.y0; y <= r->d.y1; ++y) {
        int xl, xr;

        if (!jbi_rows_owns(rows, y)) {
            y = jbi_rows_next(rows, y) - 1;
            continue;
        }
        jbi_tri_span(r, &edges, y, &xl, &xr);
        for (int x = xl; x < xr; x += 8) {
            int n = xr - x < 8 ? xr - x : 8;

            positions = _mm_alignr_epi32(positions, _mm_set1_epi32(x | (y << 16)), 3);
            mask = (mask << 8) | ((1u << n) - 1);
            /* Each run contributes at least its first pixel. */
            if (mask & 0x01000000u) {
                q16_group(c, a, positions, mask, depth);
                mask = 0;
            }
        }
    }
    if (mask)
        q16_group(c, a, positions, mask, depth);
}

/* For opaque Gouraud shading of paletted textures reuse the first
   sixteen steps and the stride of every attribute across rows. Two
   multiplies give the offsets of all five planes at the row's start.
   The ordinary span path does this work afresh for every row. */
static WIDE JBI_ALWAYS_INLINE void q16_rows(const jbi_vspan *c, const jbi_tri_rec *r,
                                           const jbi_htri_rec *h, const jbi_rows *rows,
                                           const uint32_t a[15], uint32_t *zplane, int depth,
                                           int dither, int pass, int ramps)
{
    const jbi_rec_draw *draw = pass ? &h->d : &r->d;
    jbi_edges edges;
    jbi_hedges hedges;
    Q16 base[5];
    __m256i dx = _mm256_maskz_loadu_epi32(31, a + 5);
    __m256i dy = _mm256_maskz_loadu_epi32(31, a + 10);

    if (pass)
        hedges = jbi_htri_edges(h);
    else
        edges = jbi_tri_edges(r);
    for (int k = 0; k < 5; ++k)
        base[k] = q16_ramp(a[k], a[k + 5]);
    for (int y = draw->y0; y <= draw->y1; ++y) {
        int xl, xr;
        Q16 q[5];
        __m256i pos;
        __m512i d = _mm512_setzero_si512();
        uint16_t *row;
        uint32_t *zrow = NULL;

        if (!jbi_rows_owns(rows, y)) {
            y = jbi_rows_next(rows, y) - 1;
            continue;
        }
        if (pass)
            jbi_htri_span(h, &hedges, (int64_t)y * 256, &xl, &xr);
        else
            jbi_tri_span(r, &edges, y, &xl, &xr);
        if (xl >= xr)
            continue;
        row = c->dst + (size_t)y * (size_t)c->width;
        if (zplane)
            zrow = zplane + (size_t)y * (size_t)c->zw;
        if (dither)
            d = wide_dither(pass ? y / c->scale : y, xl, pass);
        pos = _mm256_add_epi32(_mm256_mullo_epi32(dx, _mm256_set1_epi32(xl)),
                               _mm256_mullo_epi32(dy, _mm256_set1_epi32(y)));
        for (int k = 0; k < 5; ++k) {
            __m512i offset =
                _mm512_permutexvar_epi32(_mm512_set1_epi32(k), _mm512_castsi256_si512(pos));

            q[k].p = _mm512_add_epi32(base[k].p, offset);
            q[k].step = base[k].step;
        }
        if (xr - xl <= 16) {
            q16_put(c, row, xl, q, zrow, d, (1u << (xr - xl)) - 1u, 1, depth, ramps, 0, 0,
                    dither, pass);
            continue;
        }
        for (int x = xl; x < xr; x += 32) {
            __mmask32 mask = xr - x >= 32 ? UINT32_MAX : (1u << (xr - x)) - 1u;

            q16_put(c, row, x, q, zrow, d, mask, 0, depth, ramps, 0, 0, dither, pass);
        }
    }
}

/* A scaled colour plane is its origin, two steps and two limits.
   Equal steps alone would miss a constant tint or a different clamp. */
static inline int q16_neutral(const uint32_t a[15], const jbi_htri_rec *h)
{
    for (int i = 0; i < 15; i += 5)
        if (a[i] != a[i + 1] || a[i] != a[i + 2])
            return 0;
    return h->lo[0] == h->lo[1] && h->lo[0] == h->lo[2] &&
           h->hi[0] == h->hi[1] && h->hi[0] == h->hi[2];
}

static WIDE JBI_ALWAYS_INLINE void q16_paletted(const jbi_vspan *c, const jbi_tri_rec *r,
                                               const jbi_htri_rec *h, const jbi_rows *rows,
                                               const uint32_t a[15], uint32_t *zplane, int depth,
                                               int dither)
{
    if (!h) {
        q16_rows(c, r, NULL, rows, a, NULL, depth, dither, Q16_1X, 3);
    } else if (q16_neutral(a, h)) {
        if ((h->n & (h->n - 1)) == 0)
            q16_rows(c, NULL, h, rows, a, zplane, depth, dither, Q16_DIRECT, 1);
        else
            q16_rows(c, NULL, h, rows, a, zplane, depth, dither, Q16_RESCALED, 1);
    } else if ((h->n & (h->n - 1)) == 0) {
        q16_rows(c, NULL, h, rows, a, zplane, depth, dither, Q16_DIRECT, 3);
    } else {
        q16_rows(c, NULL, h, rows, a, zplane, depth, dither, Q16_RESCALED, 3);
    }
}

static WIDE int q16_triangle(jbi_vspan *c, const jbi_tri_rec *r, const jbi_htri_rec *h,
                             const jbi_rows *rows, uint32_t *zplane, int dither)
{
    uint32_t a[15];

    if (h) {
        int rescale = (h->n & (h->n - 1)) != 0;

        for (int k = 0; k < 5; ++k) {
            if (!jbi_htri_q16(a, h, k, rescale))
                return 0;
            jbi_vspan_range(c, k, (int)(h->lo[k] >> 40), (int)(h->hi[k] >> 40));
        }
    } else {
        jbi_tri_q16(a, r);
        if (dither && !c->check_mask && r->d.x1 - r->d.x0 < 48) {
            if (c->depth == 4)
                q16_short_rows(c, r, rows, a, 4);
            else
                q16_short_rows(c, r, rows, a, 8);
            return 1;
        }
    }
    if (c->depth == 4) {
        if (dither)
            q16_paletted(c, r, h, rows, a, zplane, 4, 1);
        else
            q16_paletted(c, r, h, rows, a, zplane, 4, 0);
    } else if (dither) {
        q16_paletted(c, r, h, rows, a, zplane, 8, 1);
    } else {
        q16_paletted(c, r, h, rows, a, zplane, 8, 0);
    }
    return 1;
}
