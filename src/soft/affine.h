/* One affine row for the different widths of attribute arithmetic.
   Included once per width by vspan.c. */
#ifdef AFFINE_512
#define TARGET WIDE
#define ROW wide_affine
#define LANES __m512i
#define ZERO _mm512_setzero_si512()
#define START(a, s) wide_start(a, (s).s01)
#define NEXT(p, s) _mm512_add_epi64(p, _mm512_broadcastq_epi64((s).s8))
#define BLOCK(c, k, p, scaled) wide_block(c, k, p)
#define TEXELS(c, uv, n, d) ((d) == 15 ? texels8(c, uv, n, 15) : gather8(c, uv, n, d))
#elif defined(AFFINE_COMPACT)
#ifdef AFFINE_AVX2
#define TARGET AVX2_ROWS
#define ROW avx2_affine
#define TEXELS(c, uv, n, d) ((d) == 15 ? texels8(c, uv, n, 15) : byte_texels(c, uv, n, d, pal))
#else
#define TARGET
#define ROW compact
#define TEXELS texels8
#endif
#define LANES jbi_v32
#define ZERO jbi_v32_set1(0)
#define START(a, s) \
    jbi_v32_add(jbi_v32_set1((uint32_t)((uint64_t)(a) >> (scaled ? 24 : 16))), (s).even)
#define NEXT(p, s) jbi_v32_add(p, (s).eight)
#define BLOCK compact_block
#else
#define TARGET
#define ROW affine
#define LANES jbi_v64
#define ZERO jbi_v64_set1(0)
#define START(a, s) jbi_v64_add(jbi_v64_set1(a), (s).s01)
#define NEXT(p, s) jbi_v64_add(p, (s).s8)
#define BLOCK(c, k, p, scaled) affine_block(c, k, p)
#define TEXELS texels8
#endif

/*
 * Pixels [x, x1) of row y, the attributes a at the first. depth, gouraud,
 * raw, semi and dithered are the variant, literals as for the scalar loops.
 */
static TARGET JBI_ALWAYS_INLINE void
ROW(const jbi_vspan *c, int y, int x, int x1, const int64_t *a, uint32_t *zrow, const int depth,
    const int gouraud, const int raw, const int semi, const int dithered, const int scaled)
{
    uint16_t *row = c->dst + (size_t)y * (size_t)c->width;
    const jbi_v16 none = jbi_v16_set1(0);
    LANES pr, pg, pb, pu, pv;
    Dither dv;
#ifdef AFFINE_AVX2
    BytePalette pal = byte_palette(c, depth);
#endif

    pr = pg = pb = pu = pv = ZERO;
    if (gouraud) {
        pr = START(a[0], c->step[0]);
        pg = START(a[1], c->step[1]);
        pb = START(a[2], c->step[2]);
    }
    if (depth) {
        const int64_t n = scaled && depth == 15 ? c->scale : 1;

        pu = START(jbi_w_mulw64(a[3], n), c->step[3]);
        pv = START(jbi_w_mulw64(a[4], n), c->step[4]);
    }
    if (dithered)
        dither_row(&dv, scaled ? y / c->scale : y, x, scaled);
    for (;;) {
        int n = x1 - x, room = c->width - x;
        jbi_v16 texel = none, cr = c->flat[0], cg = c->flat[1], cb = c->flat[2], d = none;

        if (gouraud) {
            cr = BLOCK(c, 0, pr, scaled);
            cg = BLOCK(c, 1, pg, scaled);
            cb = BLOCK(c, 2, pb, scaled);
        }
        if (depth) {
            jbi_v16 u = BLOCK(c, 3, pu, scaled), v = BLOCK(c, 4, pv, scaled);

            texel = scaled && depth == 15 ? subtexels8(c, u, v, n)
                                          : TEXELS(c, join_uv(u, v), n, depth);
        }
        if (dithered)
            d = dither_at(&dv, scaled ? c->dither_col + x : NULL, room, scaled);
        shade_block(c, row + x, n < 8 ? n : 8, room,
                    zrow != NULL && x < c->zw ? zrow + x : NULL, c->zw - x, texel, cr, cg,
                    cb, d, depth != 0, raw, semi, dithered);
        if (n <= 8)
            return;
        x += 8;
        if (gouraud) {
            pr = NEXT(pr, c->step[0]);
            pg = NEXT(pg, c->step[1]);
            pb = NEXT(pb, c->step[2]);
        }
        if (depth) {
            pu = NEXT(pu, c->step[3]);
            pv = NEXT(pv, c->step[4]);
        }
    }
}

#undef TEXELS
#undef BLOCK
#undef NEXT
#undef START
#undef ZERO
#undef LANES
#undef ROW
#undef TARGET
