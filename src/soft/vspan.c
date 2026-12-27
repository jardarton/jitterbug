/*
 * The vector rows of vspan.h.
 *
 * Drawing takes three steps in blocks of eight pixels (up to 32 for
 * shading on AVX-512):
 *   1. values: the attributes at each pixel. They step in 32 or 64
 *      bits, keeping the integer parts in 16-bit lanes. The values
 *      are exactly the scalar loop's.
 *   2. texels: scalar loads or gathers, through the window;
 *   3. shading: modulation, dithering, blending, masking and the write, in
 *      16-bit lanes (shade_block or wide_put).
 * An affine row, often a few pixels long, takes a block through all three
 * at a time, in one function a variant (jbi_vspan.affine). Perspective-
 * correct rows and rectangles take a chunk of the row through each step in
 * turn (fetch, shade).
 *
 * A row's last block computes the lanes past its end too, but fetches no
 * texel for them and writes none: those pixels and texels may be another
 * worker's.
 *
 * Texels are read before pixels to their left are written, so a primitive
 * that may read what it writes is not drawn here (jbi_vspan_setup).
 */
#include "soft/vspan.h"

#if JBI_SIMD

#include <stddef.h>
#include <string.h>

#include "soft/raster.h"

/* Enable the wider rows function by function. The ordinary ones remain
   available on all CPUs, including for tests with both widths off. */
#if defined(__x86_64__) && !defined(_MSC_VER) && \
    ((defined(__clang__) && __clang_major__ >= 10) || __GNUC__ >= 9)
#include <immintrin.h>
#ifndef JBI_NO_AVX2
#define AVX2_ROWS __attribute__((target("avx2")))
#endif
#ifndef JBI_NO_AVX512
#define WIDE __attribute__((target("avx512f,avx512vl,avx512bw,avx512dq")))

static inline int have_wide(void)
{
    return __builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512vl") &&
           __builtin_cpu_supports("avx512bw") && __builtin_cpu_supports("avx512dq");
}
#endif
#endif

/* ------------------------------------------------------------------------ */
/* Partial blocks */

/* A mask of the first m lanes, m in 0..8, at 8 - m. */
static const uint16_t lane_masks[16] = {0xffff, 0xffff, 0xffff, 0xffff,
                                        0xffff, 0xffff, 0xffff, 0xffff};

#define FIRST_LANES(m) jbi_v16_load(lane_masks + 8 - (m))

/* The pixels at p, of which `room` are in the row. */
static JBI_ALWAYS_INLINE jbi_v16 load_pixels(const uint16_t *p, int room)
{
    uint16_t t[8] = {0};
    int i;

    if (room >= 8)
        return jbi_v16_load(p);
    for (i = 0; i < room; ++i)
        t[i] = p[i];
    return jbi_v16_load(t);
}

/* The first m of 1..7 lanes of a to p. */
static JBI_ALWAYS_INLINE void store_pixels(uint16_t *p, jbi_v16 a, int m)
{
    uint64_t w = jbi_v16_lo64(a);

    if (m & 4) {
        memcpy(p, &w, 8);
        p += 4;
        w = jbi_v16_hi64(a);
    }
    if (m & 2) {
        uint32_t t = (uint32_t)w;

        memcpy(p, &t, 4);
        p += 2;
        w >>= 32;
    }
    if (m & 1)
        *p = (uint16_t)w;
}

/* ------------------------------------------------------------------------ */
/* Texels */

/* The texel whose VRAM word is at off in the page; for 4 and 8 bits, sub is
   its place in the word, in bits, in the low five of sub. */
static JBI_ALWAYS_INLINE uint64_t texel(const jbi_vspan *c, uint32_t off, uint32_t sub,
                                        const int depth)
{
    uint32_t w = c->page[off];

    return depth == 15 ? w : c->clut[(w >> (sub & 31)) & (depth == 4 ? 0xf : 0xff)];
}

/* Four texels, their offsets two to a word and their sub in 16 bits each. */
static JBI_ALWAYS_INLINE uint64_t texels4(const jbi_vspan *c, uint64_t off01, uint64_t off23,
                                          uint64_t sub, const int depth)
{
    return texel(c, (uint32_t)off01, (uint32_t)sub, depth) |
           texel(c, (uint32_t)(off01 >> 32), (uint32_t)(sub >> 16), depth) << 16 |
           texel(c, (uint32_t)off23, (uint32_t)(sub >> 32), depth) << 32 |
           texel(c, (uint32_t)(off23 >> 32), (uint32_t)(sub >> 48), depth) << 48;
}

/* A short block repeats its first texel. Apply the window before
   addressing the page, for both scalar loads and gathers. */
static JBI_ALWAYS_INLINE jbi_v16 window_uv(const jbi_vspan *c, jbi_v16 uv, int n)
{
    if (n < 8)
        uv = jbi_v16_select(FIRST_LANES(n), uv, jbi_v16_dup0(uv));
    return jbi_v16_or(jbi_v16_and(uv, c->and_uv), c->or_uv);
}

#ifdef WIDE
/* Eight paletted texels. Gather pairs of adjacent VRAM words, always
   in the same row and tile. At an even page origin both words are
   inside the page, even when it wraps. The CLUT reads stay inside
   its 16 or 256 entries. */
static WIDE JBI_ALWAYS_INLINE jbi_v16 gather8(const jbi_vspan *c, jbi_v16 uv, int n, int depth)
{
    /* xy has v above u. Each VRAM row holds 512 pairs of words.
       bit is the horizontal bit address, wrapping at 512 * 32. */
    __m256i xy = _mm256_cvtepu16_epi32(window_uv(c, uv, n));
    __m256i u = _mm256_and_si256(xy, _mm256_set1_epi32(255));
    __m256i row = _mm256_slli_epi32(_mm256_and_si256(xy, _mm256_set1_epi32(0xff00)), 1);
    __m256i bit = depth == 4 ? _mm256_slli_epi32(u, 2) : _mm256_slli_epi32(u, 3);
    __m256i p, t, id;

    bit = _mm256_add_epi32(bit, _mm256_set1_epi32((int)(c->tpx << 4)));
    p = _mm256_or_si256(row, _mm256_and_si256(_mm256_srli_epi32(bit, 5), _mm256_set1_epi32(511)));
    t = _mm256_mmask_i32gather_epi32(_mm256_setzero_si256(), 255, p, c->page, 4);
    id = _mm256_srlv_epi32(t, _mm256_and_si256(bit, _mm256_set1_epi32(31)));
    if (depth == 4) {
        /* The permutation uses only the low four bits of each lane. */
        __m256i palette = _mm256_loadu_si256((const __m256i *)(const void *)c->clut);
        __m256i index = _mm256_castsi128_si256(_mm256_cvtepi32_epi16(id));

        return _mm256_castsi256_si128(_mm256_permutexvar_epi16(index, palette));
    }
    p = _mm256_and_si256(_mm256_srli_epi32(id, 1), _mm256_set1_epi32(127));
    t = _mm256_mmask_i32gather_epi32(_mm256_setzero_si256(), 255, p, c->clut, 4);
    id = _mm256_srlv_epi32(t, _mm256_slli_epi32(_mm256_and_si256(id, _mm256_set1_epi32(1)), 4));
    return _mm256_cvtepi32_epi16(id);
}

/* Sixteen texture reads. Row is in 32-bit words, bit is relative to
   the start of the page. The low four or eight bits of each result
   are the palette index, or the low sixteen bits the direct texel. */
static WIDE JBI_ALWAYS_INLINE __m512i gather_bits(const jbi_vspan *c, __m512i row, __m512i bit,
                                                 __mmask16 active)
{
    __m512i index, tex;

    bit = _mm512_add_epi32(bit, _mm512_set1_epi32((int)(c->tpx << 4)));
    index =
        _mm512_or_si512(row, _mm512_and_si512(_mm512_srli_epi32(bit, 5), _mm512_set1_epi32(511)));
    tex = _mm512_mask_i32gather_epi32(_mm512_setzero_si512(), active, index, c->page, 4);
    return _mm512_srlv_epi32(tex, _mm512_and_si512(bit, _mm512_set1_epi32(31)));
}

static WIDE JBI_ALWAYS_INLINE __m512i gather_index(const jbi_vspan *c, __m256i uv,
                                                    __mmask16 active, int depth)
{
    __m256i xy = _mm256_or_si256(_mm256_and_si256(uv, _mm256_broadcastsi128_si256(c->and_uv)),
                                 _mm256_broadcastsi128_si256(c->or_uv));
    __m512i pos = _mm512_cvtepu16_epi32(xy);
    __m512i u = _mm512_and_si512(pos, _mm512_set1_epi32(255));
    __m512i row = _mm512_slli_epi32(_mm512_and_si512(pos, _mm512_set1_epi32(0xff00)), 1);
    __m512i bit = _mm512_slli_epi32(u, depth == 4 ? 2 : depth == 8 ? 3 : 4);

    return gather_bits(c, row, bit, active);
}

/* Take the low word of each lane, in order. */
static WIDE JBI_ALWAYS_INLINE __m512i low_words(__m512i a, __m512i b)
{
    static const uint16_t even[32] = {0,  2,  4,  6,  8,  10, 12, 14, 16, 18, 20,
                                      22, 24, 26, 28, 30, 32, 34, 36, 38, 40, 42,
                                      44, 46, 48, 50, 52, 54, 56, 58, 60, 62};

    return _mm512_permutex2var_epi16(a, _mm512_loadu_si512(even), b);
}

/* Each pair of palette registers holds 64 colours, indexed by
   the low six bits. Bits 6 and 7 select between the four colours. */
static WIDE JBI_ALWAYS_INLINE __m512i reg_palette(const jbi_vspan *c, __m512i id)
{
    const uint16_t *p = c->clut;
    __m512i t[4];

    for (int k = 0; k < 4; ++k)
        t[k] = _mm512_permutex2var_epi16(_mm512_loadu_si512(p + k * 64), id,
                                         _mm512_loadu_si512(p + k * 64 + 32));
    __mmask32 lo = _mm512_test_epi16_mask(id, _mm512_set1_epi16(64));
    __mmask32 hi = _mm512_test_epi16_mask(id, _mm512_set1_epi16(128));

    return _mm512_mask_blend_epi16(hi, _mm512_mask_blend_epi16(lo, t[0], t[1]),
                                   _mm512_mask_blend_epi16(lo, t[2], t[3]));
}
#endif

/* The first n of a block's texels at coordinates uv (v in the high byte),
   before the window; past them, the first one again. */
static JBI_ALWAYS_INLINE jbi_v16 texels8(const jbi_vspan *c, jbi_v16 uv, int n, const int depth)
{
    jbi_v16 u, v, col, sub = jbi_v16_set1(0), lo, hi;

    uv = window_uv(c, uv, n);
    u = jbi_v16_and(uv, jbi_v16_set1(0xff));
    v = jbi_v16_shr(uv, 8);
    if (depth == 4) {
        col = jbi_v16_shr(u, 2);
        sub = jbi_v16_shl(jbi_v16_and(u, jbi_v16_set1(3)), 2);
    } else if (depth == 8) {
        col = jbi_v16_shr(u, 1);
        sub = jbi_v16_shl(jbi_v16_and(u, jbi_v16_set1(1)), 3);
    } else {
        col = u;
    }
    col = jbi_v16_and(jbi_v16_add(col, c->tpx_lanes), jbi_v16_set1(JBI_VRAM_W - 1));
    lo = jbi_v16_offsets_lo(col, v, JBI_VRAM_W);
    hi = jbi_v16_offsets_hi(col, v, JBI_VRAM_W);
    return jbi_v16_from64(texels4(c, jbi_v16_lo64(lo), jbi_v16_hi64(lo), jbi_v16_lo64(sub), depth),
                          texels4(c, jbi_v16_lo64(hi), jbi_v16_hi64(hi), jbi_v16_hi64(sub), depth));
}

#ifdef AVX2_ROWS
/* The two bytes of each 4-bit palette entry in separate tables,
   ready for two parallel byte shuffles. */
typedef struct {
    jbi_v16 lo, hi;
} BytePalette;

static AVX2_ROWS JBI_ALWAYS_INLINE BytePalette byte_palette(const jbi_vspan *c, int depth)
{
    BytePalette pal = {0};

    if (depth == 4) {
        jbi_v16 a = jbi_v16_load(c->clut), b = jbi_v16_load(c->clut + 8);
        jbi_v16 mask = jbi_v16_set1(255);

        pal.lo = _mm_packus_epi16(_mm_and_si128(a, mask), _mm_and_si128(b, mask));
        pal.hi = _mm_packus_epi16(_mm_srli_epi16(a, 8), _mm_srli_epi16(b, 8));
    }
    return pal;
}

/* Shared by affine and perspective rows. The two bytes of a VRAM
   word are in u order on x86. Wrap the byte column within the row
   before indexing it. */
static AVX2_ROWS JBI_ALWAYS_INLINE jbi_v16 byte_texels(const jbi_vspan *c, jbi_v16 uv, int n,
                                                      int depth, BytePalette pal)
{
    const unsigned char *page = (const unsigned char *)c->page;
    const jbi_v16 mask = jbi_v16_set1(255);
    jbi_v16 p = window_uv(c, uv, n);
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
        t = _mm_unpacklo_epi8(_mm_shuffle_epi8(pal.lo, k), _mm_shuffle_epi8(pal.hi, k));
    }
    return t;
}
#endif

static JBI_ALWAYS_INLINE void fetch_all(const jbi_vspan *c, const uint16_t *uv, uint16_t *out,
                                        int n, const int depth)
{
    for (; n > 0; n -= 8, uv += 8, out += 8)
        jbi_v16_store(out, texels8(c, jbi_v16_load(uv), n, depth));
}

/* The n texels at coordinates uv, before the window, from the 1x VRAM. */
static void fetch(const jbi_vspan *c, const uint16_t *uv, uint16_t *out, int n)
{
    if (c->depth == 4)
        fetch_all(c, uv, out, n, 4);
    else if (c->depth == 8)
        fetch_all(c, uv, out, n, 8);
    else
        fetch_all(c, uv, out, n, 15);
}

/*
 * Scaled 15-bit textures: sub-texels of the scaled VRAM (raster_hires.c,
 * fetch_15_hires). At scale n the sub-texel of a coordinate c is
 * floor(n fract(c)), so floor(n c) = n floor(c) + it has both: here u and v
 * are stepped n times over, and their integer parts, under 256 n <= 2048,
 * are such numbers. Taken apart for the texture window: x inv / 2^16 for
 * inv = ceil(2^16 / n) is above x / n by under x / 2^16 < 1 / n, so its
 * floor is that of x / n.
 */

/* One coordinate, n times over, as a row or column of the scaled VRAM:
   and, or its window, base its page's in the 1x VRAM of size + 1. */
static JBI_ALWAYS_INLINE jbi_v16 sub_texel(const jbi_vspan *c, jbi_v16 x, jbi_v16 and, jbi_v16 or,
                                           uint32_t base, int size)
{
    const jbi_v16 n = jbi_v16_set1(c->scale);
    jbi_v16 whole = jbi_v16_mulhi(x, c->inv), sub = jbi_v16_sub(x, jbi_v16_mul(whole, n));

    whole = jbi_v16_add(jbi_v16_or(jbi_v16_and(whole, and), or), jbi_v16_set1(base));
    return jbi_v16_add(jbi_v16_mul(jbi_v16_and(whole, jbi_v16_set1(size)), n), sub);
}

/* The first n of a block's texels; past them, the first one again. */
static JBI_ALWAYS_INLINE jbi_v16 subtexels8(const jbi_vspan *c, jbi_v16 u, jbi_v16 v, int n)
{
    /* On an unchanged page every sub-texel is the same 1x word.
       Recover the whole coordinates before applying the window. */
    if (c->replicated) {
        jbi_v16 col = jbi_v16_mulhi(u, c->inv);
        jbi_v16 row = jbi_v16_mulhi(v, c->inv);

        return texels8(c, jbi_v16_or(col, jbi_v16_shl(row, 8)), n, 15);
    }
    const jbi_v16 low = jbi_v16_set1(0xff);
    jbi_v16 x = sub_texel(c, u, jbi_v16_and(c->and_uv, low), jbi_v16_and(c->or_uv, low), c->tpx,
                          JBI_VRAM_W - 1);
    jbi_v16 y = sub_texel(c, v, jbi_v16_shr(c->and_uv, 8), jbi_v16_shr(c->or_uv, 8), c->tpy,
                          JBI_VRAM_H - 1);
    const uint16_t *p = c->dst;
    jbi_v16 lo, hi;
    uint64_t a, b, d, e;

    if (n < 8) {
        x = jbi_v16_select(FIRST_LANES(n), x, jbi_v16_dup0(x));
        y = jbi_v16_select(FIRST_LANES(n), y, jbi_v16_dup0(y));
    }
    lo = jbi_v16_offsets_lo(x, y, c->width);
    hi = jbi_v16_offsets_hi(x, y, c->width);
    a = jbi_v16_lo64(lo);
    b = jbi_v16_hi64(lo);
    d = jbi_v16_lo64(hi);
    e = jbi_v16_hi64(hi);
    return jbi_v16_from64((uint64_t)p[(uint32_t)a] | (uint64_t)p[a >> 32] << 16 |
                              (uint64_t)p[(uint32_t)b] << 32 | (uint64_t)p[b >> 32] << 48,
                          (uint64_t)p[(uint32_t)d] | (uint64_t)p[d >> 32] << 16 |
                              (uint64_t)p[(uint32_t)e] << 32 | (uint64_t)p[e >> 32] << 48);
}

/* ------------------------------------------------------------------------ */
/* Shading */

#include "soft/colour.h"
#ifdef WIDE
#define COLOUR_512
#include "soft/colour.h"
#undef COLOUR_512
#endif

/*
 * Shades and writes the block's first m pixels at dst (room of them left in
 * the row): texels t, colours cr, cg, cb, and depth zval at zrow (NULL:
 * none, as past the plane's right edge), of which zroom are in its row.
 */
static JBI_ALWAYS_INLINE void
shade_block(const jbi_vspan *c, uint16_t *dst, int m, int room, uint32_t *zrow, int zroom,
            jbi_v16 t, jbi_v16 cr, jbi_v16 cg, jbi_v16 cb, jbi_v16 dither, const int textured,
            const int raw, const int semi, const int dithered)
{
    const jbi_v16 zero = jbi_v16_set1(0), low15 = jbi_v16_set1(0x7fff);
    jbi_v16 back = load_pixels(dst, room), out, keep = zero, blended = zero;

    out = colour(t, cr, cg, cb, dither, textured, raw, dithered);
    if (textured)
        keep = jbi_v16_eq(t, zero);
    if (c->check_mask)
        keep = jbi_v16_or(keep, jbi_v16_sign(back));
    if (semi) {
        jbi_v16 mixed = vblend(jbi_v16_and(back, low15), out, c->semi_mode);

        if (textured) {
            blended = jbi_v16_sign(t);
            out = jbi_v16_select(blended, mixed, out);
        } else {
            blended = jbi_v16_set1(0xffff);
            out = mixed;
        }
    }
    if (textured)
        out = jbi_v16_or(out, jbi_v16_and(t, jbi_v16_set1(0x8000)));
    out = jbi_v16_or(out, c->set_mask);
    if (textured || c->check_mask)
        out = jbi_v16_select(keep, back, out);
    if (m >= 8)
        jbi_v16_store(dst, out);
    else
        store_pixels(dst, out, m);

    if (zrow != NULL && (!semi || textured)) {
        jbi_v16 none = jbi_v16_or(keep, blended);

        if (m >= 8 && zroom >= 8) {
            jbi_v32 z = jbi_v32_set1(c->zval);

            jbi_v32_store(zrow, jbi_v32_select(jbi_v32_masklo(none), jbi_v32_load(zrow), z));
            jbi_v32_store(zrow + 4,
                          jbi_v32_select(jbi_v32_maskhi(none), jbi_v32_load(zrow + 4), z));
        } else {
            uint16_t skip[8];
            int i;

            jbi_v16_store(skip, none);
            for (i = 0; i < m && i < zroom; ++i)
                if (!skip[i])
                    zrow[i] = c->zval;
        }
    }
}

/* A row's dither offsets: at 1x the matrix' row from column x on, scaled
   from the columns' matrix columns (jbi_hires.dither_col) at x. */
typedef struct {
    jbi_v16 k[4];
} Dither;

static JBI_ALWAYS_INLINE void dither_row(Dither *v, int y1x, int x, const int scaled)
{
    const signed char *dm = jbi_dither_matrix[y1x & 3];

    if (scaled) { /* entry i is k0, ^ k1 for bit 0 of i, ^ k2 for bit 1, ^ k3 for both */
        v->k[0] = jbi_v16_set1(dm[0]);
        v->k[1] = jbi_v16_set1(dm[0] ^ dm[1]);
        v->k[2] = jbi_v16_set1(dm[0] ^ dm[2]);
        v->k[3] = jbi_v16_set1(dm[0] ^ dm[1] ^ dm[2] ^ dm[3]);
    } else {
        uint64_t four = 0;
        int i;

        for (i = 3; i >= 0; --i)
            four = four << 16 | (uint16_t)dm[(x + i) & 3];
        v->k[0] = jbi_v16_from64(four, four);
    }
}

static JBI_ALWAYS_INLINE jbi_v16 dither_at(const Dither *v, const uint8_t *cols, int room,
                                           const int scaled)
{
    jbi_v16 c, b0, b1;
    uint8_t t[8] = {0};
    int i;

    if (!scaled)
        return v->k[0];
    if (room < 8) {
        for (i = 0; i < room; ++i)
            t[i] = cols[i];
        cols = t;
    }
    c = jbi_v16_load8(cols);
    b0 = jbi_v16_sign(jbi_v16_shl(c, 15));
    b1 = jbi_v16_sign(jbi_v16_shl(c, 14));
    return jbi_v16_xor(jbi_v16_xor(v->k[0], jbi_v16_and(b0, v->k[1])),
                       jbi_v16_and(b1, jbi_v16_xor(v->k[2], jbi_v16_and(b0, v->k[3]))));
}

static JBI_ALWAYS_INLINE void shade(const jbi_vspan *c, const jbi_vbuf *b, const uint16_t *t,
                                    uint16_t *row, uint32_t *zrow, int y1x, int x, int n,
                                    const int textured, const int gouraud, const int raw,
                                    const int semi, const int dithered)
{
    const int scaled = c->scale > 1;
    Dither dv;
    int i;

    if (dithered)
        dither_row(&dv, y1x, x, scaled);
    for (i = 0; i < n; i += 8, x += 8) {
        int m = n - i < 8 ? n - i : 8, room = c->width - x;
        jbi_v16 none = jbi_v16_set1(0), d = none;

        if (dithered)
            d = dither_at(&dv, scaled ? c->dither_col + x : NULL, room, scaled);
        shade_block(c, row + x, m, room, zrow != NULL && x < c->zw ? zrow + x : NULL, c->zw - x,
                    textured ? jbi_v16_load(t + i) : none,
                    gouraud ? jbi_v16_load(b->c[0] + i) : c->flat[0],
                    gouraud ? jbi_v16_load(b->c[1] + i) : c->flat[1],
                    gouraud ? jbi_v16_load(b->c[2] + i) : c->flat[2], d, textured, raw, semi,
                    dithered);
    }
}

/* Every variant a record can have (setup.c): textured, gouraud, raw, semi,
   dithered. A raw texture has no colour to interpolate or dither. */
#define VARIANTS(X)                                                           \
    X(0, 0, 0, 0, 0) X(0, 0, 0, 0, 1) X(0, 0, 0, 1, 0) X(0, 0, 0, 1, 1)        \
    X(0, 1, 0, 0, 0) X(0, 1, 0, 0, 1) X(0, 1, 0, 1, 0) X(0, 1, 0, 1, 1)        \
    X(1, 0, 0, 0, 0) X(1, 0, 0, 0, 1) X(1, 0, 0, 1, 0) X(1, 0, 0, 1, 1)        \
    X(1, 0, 1, 0, 0) X(1, 0, 1, 1, 0)                                         \
    X(1, 1, 0, 0, 0) X(1, 1, 0, 0, 1) X(1, 1, 0, 1, 0) X(1, 1, 0, 1, 1)
#define SELECTOR(D, G, R, S, T) ((D) * 16 + (G) * 8 + (R) * 4 + (S) * 2 + (T))

#define SHADE_ROW(F, ATTR, D, G, R, S, T)                                               \
    static ATTR void F##_##D##G##R##S##T(                                               \
        const jbi_vspan *c, const jbi_vbuf *b, const uint16_t *t, uint16_t *row,        \
        uint32_t *zrow, int y1x, int x, int n)                                          \
    {                                                                                   \
        F(c, b, t, row, zrow, y1x, x, n, D, G, R, S, T);                                \
    }
#define SHADE_FN(D, G, R, S, T) SHADE_ROW(shade, , D, G, R, S, T)
VARIANTS(SHADE_FN)

#ifdef WIDE
/* Above 1x use each scaled pixel's dither column as an index into the
   four signed offsets. At 1x the same four offsets repeat throughout. */
static WIDE JBI_ALWAYS_INLINE __m512i wide_dither(int y, int x, int scaled)
{
    if (scaled) {
        const signed char *dm = jbi_dither_matrix[y & 3];
        __m128i values = _mm_setr_epi16(dm[0], dm[1], dm[2], dm[3], 0, 0, 0, 0);

        return _mm512_broadcast_i32x4(values);
    }
    Dither v;

    dither_row(&v, y, x, 0);
    return _mm512_broadcast_i32x4(v.k[0]);
}

static WIDE JBI_ALWAYS_INLINE __m512i wide_offsets(__m512i d, const uint8_t *cols, __mmask32 mask)
{
    __m256i col = _mm256_maskz_loadu_epi8(mask, cols);

    return _mm512_permutexvar_epi16(_mm512_cvtepu8_epi16(col), d);
}

/* Mask the loads and stores, including the tail. A transparent texel
   leaves both planes alone, a blended pixel leaves depth alone, and
   the depth plane can end before the VRAM does. */
static WIDE JBI_ALWAYS_INLINE void wide_put(const jbi_vspan *c, uint16_t *dst, __mmask32 active,
                                            uint32_t *zrow, int x, __m512i t, __m512i cr,
                                            __m512i cg, __m512i cb, __m512i dither,
                                            const int textured, const int raw, const int semi,
                                            const int dithered)
{
    const __m512i zero = _mm512_setzero_si512();
    const __m512i low15 = _mm512_set1_epi16(0x7fff);
    __m512i back = zero, out;
    __mmask32 blend = 0;

    if (semi || c->check_mask)
        back = _mm512_maskz_loadu_epi16(active, dst);
    out = wide_colour(t, cr, cg, cb, dither, textured, raw, dithered);
    if (textured)
        active &= _mm512_cmpneq_epi16_mask(t, zero);
    if (c->check_mask)
        active &= ~_mm512_movepi16_mask(back);
    if (semi) {
        __m512i mixed = wide_vblend(_mm512_and_si512(back, low15), out, c->semi_mode);

        blend = textured ? _mm512_movepi16_mask(t) : active;
        out = _mm512_mask_mov_epi16(out, blend, mixed);
    }
    if (textured)
        out = _mm512_or_si512(out, _mm512_andnot_si512(low15, t));
    out = _mm512_or_si512(out, _mm512_broadcast_i32x4(c->set_mask));
    _mm512_mask_storeu_epi16(dst, active, out);
    if (zrow != NULL && x < c->zw && (!semi || textured)) {
        int n = c->zw - x;

        active &= ~blend;
        if (n < 32)
            active &= (1u << n) - 1u;
        _mm512_mask_storeu_epi32(zrow + x, (__mmask16)active, _mm512_set1_epi32((int)c->zval));
        if (n > 16)
            _mm512_mask_storeu_epi32(zrow + x + 16, (__mmask16)(active >> 16),
                                     _mm512_set1_epi32((int)c->zval));
    }
}

static WIDE JBI_ALWAYS_INLINE void wide_shade(const jbi_vspan *c, const jbi_vbuf *b,
                                              const uint16_t *t, uint16_t *row, uint32_t *zrow,
                                              int y1x, int x, int n, const int textured,
                                              const int gouraud, const int raw, const int semi,
                                              const int dithered)
{
    const int scaled = c->scale > 1;
    __m512i none = _mm512_setzero_si512(), d = none;

    if (dithered)
        d = wide_dither(y1x, x, scaled);
    for (int i = 0; i < n; i += 32, x += 32) {
        __mmask32 mask = n - i >= 32 ? UINT32_MAX : (1u << (n - i)) - 1u;
        __m512i di = d;

        if (dithered && scaled)
            di = wide_offsets(d, c->dither_col + x, mask);
        wide_put(c, row + x, mask, zrow, x, textured ? _mm512_maskz_loadu_epi16(mask, t + i) : none,
                 gouraud ? _mm512_maskz_loadu_epi16(mask, b->c[0] + i)
                         : _mm512_broadcast_i32x4(c->flat[0]),
                 gouraud ? _mm512_maskz_loadu_epi16(mask, b->c[1] + i)
                         : _mm512_broadcast_i32x4(c->flat[1]),
                 gouraud ? _mm512_maskz_loadu_epi16(mask, b->c[2] + i)
                         : _mm512_broadcast_i32x4(c->flat[2]),
                 di, textured, raw, semi, dithered);
    }
}

#define WIDE_SHADE_FN(D, G, R, S, T) SHADE_ROW(wide_shade, WIDE, D, G, R, S, T)
VARIANTS(WIDE_SHADE_FN)
#endif

static int selector(const jbi_rec_draw *d, int depth)
{
    return SELECTOR(depth, (d->mode & JBI_RM_GOURAUD) != 0, (d->mode & JBI_RM_RAW) != 0,
                    (d->mode & JBI_RM_SEMI) != 0, (d->mode & JBI_RM_DITHER) != 0);
}

/* A switch rather than a table of functions, which would be relocated
   data. */
static jbi_vshade_fn shade_fn(const jbi_rec_draw *d)
{
#ifdef WIDE
    if (have_wide()) {
        switch (selector(d, d->depth != 0)) {
#define WIDE_SHADE_CASE(D, G, R, S, T) \
    case SELECTOR(D, G, R, S, T): return wide_shade_##D##G##R##S##T;
            VARIANTS(WIDE_SHADE_CASE)
#undef WIDE_SHADE_CASE
        }
    }
#endif
    switch (selector(d, d->depth != 0)) {
#define SHADE_CASE(D, G, R, S, T) \
    case SELECTOR(D, G, R, S, T): return shade_##D##G##R##S##T;
        VARIANTS(SHADE_CASE)
#undef SHADE_CASE
    default:
        return NULL;
    }
}

/* ------------------------------------------------------------------------ */
/* Affine rows */

/* Scaled values outside the compact path. Clamp after taking
   integer parts, since both ends of the range are whole units. */
static JBI_ALWAYS_INLINE jbi_v16 affine_block(const jbi_vspan *c, int k, jbi_v64 p)
{
    const jbi_vstep *s = &c->step[k];
    jbi_v64 q = jbi_v64_add(p, s->s2);

    return jbi_v16_max(jbi_v16_min(jbi_v16_top40(p, q, jbi_v64_add(p, s->s4),
                                                 jbi_v64_add(q, s->s4)),
                                   c->hi[k]),
                       c->lo[k]);
}

/* u and v's integer parts as one lane. */
static JBI_ALWAYS_INLINE jbi_v16 join_uv(jbi_v16 u, jbi_v16 v)
{
    return jbi_v16_or(jbi_v16_and(u, jbi_v16_set1(0xff)), jbi_v16_shl(v, 8));
}

#include "soft/affine.h"

/* As in raster/q16.h, the low 16 bits at 1x and the low 24 bits
   at scales 2, 4 and 8 cannot change along a row. JBI_RM_Q16
   bounds the signed integer part even before the scaled clamp. */
static JBI_ALWAYS_INLINE jbi_v16 compact_block(const jbi_vspan *c, int k, jbi_v32 even, int scaled)
{
    jbi_v32 odd = jbi_v32_add(even, c->step[k].one);
    jbi_v16 x = jbi_v32_high16(even, odd);

    return scaled ? jbi_v16_max(jbi_v16_min(x, c->hi[k]), c->lo[k]) : x;
}

#define AFFINE_COMPACT
#include "soft/affine.h"
#ifdef AVX2_ROWS
#define AFFINE_AVX2
#include "soft/affine.h"
#undef AFFINE_AVX2
#endif
#undef AFFINE_COMPACT

#ifdef WIDE
/* Same steps modulo 2^64, but keep all eight pixels from block
   to block. As for affine_block, saturating to signed 16 bits before
   clamping is exact since both ends of the range fit. */
static WIDE JBI_ALWAYS_INLINE __m512i wide_start(int64_t first, jbi_v64 s01)
{
    __m512i step = _mm512_set1_epi64((int64_t)jbi_v16_hi64(s01));
    __m512i i = _mm512_set_epi64(7, 6, 5, 4, 3, 2, 1, 0);

    return _mm512_add_epi64(_mm512_set1_epi64(first), _mm512_mullo_epi64(step, i));
}

static WIDE JBI_ALWAYS_INLINE jbi_v16 wide_block(const jbi_vspan *c, int k, __m512i p)
{
    return jbi_v16_max(jbi_v16_min(_mm512_cvtsepi64_epi16(_mm512_srai_epi64(p, 40)), c->hi[k]),
                       c->lo[k]);
}

#define AFFINE_512
#include "soft/affine.h"
#undef AFFINE_512
#include "raster/edge.h"
#include "raster/q16.h"
#include "soft/affine_x86.h"
#endif

int jbi_vspan_triangle(jbi_vspan *c, const jbi_tri_rec *r, const jbi_htri_rec *h,
                       const jbi_rows *rows, uint32_t *zplane)
{
#ifdef WIDE
    const jbi_rec_draw *d = h ? &h->d : &r->d;

    if (have_wide() && c->gouraud && !(d->mode & (JBI_RM_RAW | JBI_RM_SEMI)) &&
        (c->depth == 4 || c->depth == 8) && !(c->tpx & 1))
        return q16_triangle(c, r, h, rows, zplane, (d->mode & JBI_RM_DITHER) != 0);
#else
    (void)c;
    (void)r;
    (void)h;
    (void)rows;
    (void)zplane;
#endif
    return 0;
}

#define GOURAUD(X, D, N)                                                        \
    X(D, 1, 0, 0, 0, N) X(D, 1, 0, 0, 1, N) X(D, 1, 0, 1, 0, N) X(D, 1, 0, 1, 1, N)
#define FLAT(X, D, N)                                                           \
    X(D, 0, 0, 0, 0, N) X(D, 0, 0, 0, 1, N) X(D, 0, 0, 1, 0, N) X(D, 0, 0, 1, 1, N)
#define TEXTURED(X, D, N)                                                       \
    FLAT(X, D, N) X(D, 0, 1, 0, 0, N) X(D, 0, 1, 1, 0, N) GOURAUD(X, D, N)
#define AFFINE_VARIANTS(X, N)                                                   \
    FLAT(X, 0, N) GOURAUD(X, 0, N) TEXTURED(X, 4, N) TEXTURED(X, 8, N) TEXTURED(X, 15, N)
#define GOURAUD_VARIANTS(X, N) \
    GOURAUD(X, 0, N) GOURAUD(X, 4, N) GOURAUD(X, 8, N) GOURAUD(X, 15, N)

#define ROW_FN(F, ATTR, D, G, R, S, T, N)                                              \
    static ATTR void F##_##N##_##D##_##G##R##S##T(                                     \
        const jbi_vspan *c, int y, int x, int x1, const int64_t *a, uint32_t *zrow)     \
    {                                                                                  \
        F(c, y, x, x1, a, zrow, D, G, R, S, T, N);                                     \
    }
#define AFFINE_FN(D, G, R, S, T, N) ROW_FN(affine, , D, G, R, S, T, N)
#define COMPACT_FN(D, G, R, S, T, N) ROW_FN(compact, , D, G, R, S, T, N)
AFFINE_VARIANTS(COMPACT_FN, 0)
GOURAUD_VARIANTS(COMPACT_FN, 1)
AFFINE_VARIANTS(AFFINE_FN, 1)
#ifdef AVX2_ROWS
#define AVX2_VARIANTS(X, N) GOURAUD(X, 4, N) GOURAUD(X, 8, N) GOURAUD(X, 15, N)
#define AVX2_FN(D, G, R, S, T, N) ROW_FN(avx2_affine, AVX2_ROWS, D, G, R, S, T, N)
AVX2_VARIANTS(AVX2_FN, 0)
AVX2_VARIANTS(AVX2_FN, 1)
#endif

#ifdef WIDE
/* Keep the full-width fallback for Gouraud rows. For flat colour
   specialise only the common untextured and 4-bit Q16 rows. The
   general affine loop handles the rare borrow on a rescaled row. */
#define Q16_VARIANTS(X, N) \
    FLAT(X, 0, N) GOURAUD(X, 0, N) TEXTURED(X, 4, N) GOURAUD(X, 8, N) GOURAUD(X, 15, N)
#define WIDE_FN(D, G, R, S, T, N) ROW_FN(wide_affine, WIDE, D, G, R, S, T, N)
GOURAUD_VARIANTS(WIDE_FN, 1)
#define Q16_FALLBACK_0(D, M) affine_1_##D##_##M
#define Q16_FALLBACK_1(D, M) wide_affine_1_##D##_##M
#define Q16_FN(D, G, R, S, T, N)                                                       \
    static WIDE void q16_affine_##N##_##D##_##G##R##S##T(                              \
        const jbi_vspan *c, int y, int x, int x1, const int64_t *a, uint32_t *zrow)    \
    {                                                                                  \
        if (!q16_affine(c, y, x, x1, a, zrow, D, G, R, S, T, N))                       \
            Q16_FALLBACK_##G(D, G##R##S##T)(c, y, x, x1, a, zrow);                     \
    }
Q16_VARIANTS(Q16_FN, 0)
Q16_VARIANTS(Q16_FN, 1)
Q16_VARIANTS(Q16_FN, 2)
#endif

static jbi_vaffine_fn affine_fn(jbi_vspan *c, const jbi_rec_draw *d, int n)
{
    int key = 2 * selector(d, d->depth) + (n > 1);

    c->compact = 0;
#ifdef WIDE
    if (!(d->tpx & 1) && have_wide()) {
        if (n == 1 || (d->mode & JBI_RM_Q16)) {
            int pass = n == 1 ? Q16_1X : (n & (n - 1)) == 0 ? Q16_DIRECT : Q16_RESCALED;

            switch (3 * selector(d, d->depth) + pass) {
#define Q16_CASE(D, G, R, S, T, N) \
    case 3 * SELECTOR(D, G, R, S, T) + N: return q16_affine_##N##_##D##_##G##R##S##T;
                Q16_VARIANTS(Q16_CASE, 0)
                Q16_VARIANTS(Q16_CASE, 1)
                Q16_VARIANTS(Q16_CASE, 2)
#undef Q16_CASE
            }
        }
        switch (key) {
#define WIDE_CASE(D, G, R, S, T, N) \
    case 2 * SELECTOR(D, G, R, S, T) + N: return wide_affine_##N##_##D##_##G##R##S##T;
            GOURAUD_VARIANTS(WIDE_CASE, 1)
#undef WIDE_CASE
        }
    }
#endif
    if (n == 1 || ((d->mode & JBI_RM_Q16) && !(n & (n - 1)) && (d->mode & JBI_RM_GOURAUD))) {
        c->compact = 1;
#ifdef AVX2_ROWS
        if (__builtin_cpu_supports("avx2")) {
            switch (key) {
#define AVX2_CASE(D, G, R, S, T, N) \
    case 2 * SELECTOR(D, G, R, S, T) + N: return avx2_affine_##N##_##D##_##G##R##S##T;
                AVX2_VARIANTS(AVX2_CASE, 0)
                AVX2_VARIANTS(AVX2_CASE, 1)
#undef AVX2_CASE
            }
        }
#endif
        switch (key) {
#define COMPACT_CASE(D, G, R, S, T, N) \
    case 2 * SELECTOR(D, G, R, S, T) + N: return compact_##N##_##D##_##G##R##S##T;
            AFFINE_VARIANTS(COMPACT_CASE, 0)
            GOURAUD_VARIANTS(COMPACT_CASE, 1)
#undef COMPACT_CASE
        default:
            return NULL;
        }
    }
    switch (key) {
#define AFFINE_CASE(D, G, R, S, T, N) \
    case 2 * SELECTOR(D, G, R, S, T) + N: return affine_##N##_##D##_##G##R##S##T;
        AFFINE_VARIANTS(AFFINE_CASE, 1)
#undef AFFINE_CASE
    default:
        return NULL;
    }
}

/* ------------------------------------------------------------------------ */
/* Set-up */

/*
 * Whether the primitive of record d, drawing to the VRAM it reads its
 * texels from (n scaled pixels to one of 1x), may read a texel or a CLUT
 * entry it writes: its bounds touch its texture page or, without a cached
 * palette, its CLUT.
 */
static int touches(const jbi_rec_draw *d, int n, int x, int y, int w, int h)
{
    int x0 = d->x0 / n, x1 = d->x1 / n;

    if (d->y1 / n < y || d->y0 / n >= y + h)
        return 0;
    return (x1 >= x && x0 < x + w) || x0 < x + w - JBI_VRAM_W; /* the page may wrap */
}

static int reads_itself(const jbi_rec_draw *d, int n)
{
    int w = d->depth == 4 ? 64 : d->depth == 8 ? 128 : 256;

    if (d->depth == 0)
        return 0;
    return touches(d, n, d->tpx, d->tpy, w, 256) ||
           (d->depth != 15 && d->clut == JBI_REC_NO_CLUT &&
            touches(d, n, d->clut_x, d->clut_y, d->depth == 4 ? 16 : 256, 1));
}

/* Whether vector spans can draw record d: a texture page where the GPU has
   them, and a CLUT that does not wrap past the VRAM's right edge. */
static int vspan_ok(const jbi_rec_draw *d)
{
    return d->depth == 0 ||
           ((d->tpy & 255) == 0 && d->tpy >= 0 && d->tpy < JBI_VRAM_H && d->tpx >= 0 &&
            (d->depth == 15 || d->clut != JBI_REC_NO_CLUT ||
             d->clut_x + (d->depth == 4 ? 16 : 256) <= JBI_VRAM_W));
}

int jbi_vspan_setup(jbi_vspan *c, const jbi_rec_draw *d, uint16_t *dst, int n,
                    const uint16_t *vram, const uint16_t *palettes, const uint8_t *dither_col,
                    int zw, uint32_t zval)
{
    /* Above 1x only 15-bit texels come from the VRAM drawn to. */
    if (!vspan_ok(d) || ((n == 1 || d->depth == 15) && reads_itself(d, n)))
        return 0;
    /* Affine triangles shade inside the row function. Rectangles
       and perspective rows shade their completed chunks separately. */
    if (d->kind == JBI_PRIM_RECT || (d->mode & JBI_RM_PERSP)) {
        c->shade = shade_fn(d);
        if (!c->shade)
            return 0;
    } else {
        c->affine = affine_fn(c, d, n);
        if (!c->affine)
            return 0;
    }
    c->flat[0] = jbi_v16_set1(d->r);
    c->flat[1] = jbi_v16_set1(d->g);
    c->flat[2] = jbi_v16_set1(d->b);
    c->set_mask = jbi_v16_set1(d->set_mask);
    c->dst = dst;
    c->inv = jbi_v16_set1((0xffff + n) / n);
    c->width = JBI_VRAM_W * n;
    c->scale = n;
    c->depth = d->depth;
    c->gouraud = (d->mode & JBI_RM_GOURAUD) != 0;
    c->semi_mode = d->semi_mode;
    c->check_mask = (d->mode & JBI_RM_CHECK_MASK) != 0;
    c->dither_col = dither_col;
    c->zw = zw;
    c->zval = zval;
    c->replicated = 0;
    if (d->depth != 0) {
        c->tpx = (uint32_t)d->tpx;
        c->tpx_lanes = jbi_v16_set1(d->tpx);
        c->tpy = (uint32_t)d->tpy;
        c->and_u = d->and_x & 0xff;
        c->or_u = d->or_x & 0xff;
        c->and_v = d->and_y & 0xff;
        c->or_v = d->or_y & 0xff;
        c->and_uv = jbi_v16_set1(c->and_u | c->and_v << 8);
        c->or_uv = jbi_v16_set1(c->or_u | c->or_v << 8);
        c->page = vram + (size_t)d->tpy * JBI_VRAM_W;
        c->clut = d->clut != JBI_REC_NO_CLUT
                      ? palettes + d->clut
                      : vram + (size_t)d->clut_y * JBI_VRAM_W + d->clut_x;
    }
    return 1;
}

/* How many times over attribute k is stepped: the coordinates of scaled
   15-bit textures the scale (subtexels8). */
static int times(const jbi_vspan *c, int k)
{
    return k >= 3 && c->depth == 15 ? c->scale : 1;
}

void jbi_vspan_step(jbi_vspan *c, int k, int64_t step)
{
    jbi_vstep *v = &c->step[k];
    jbi_v64 s;

    step = jbi_w_mulw64(step, times(c, k));
    if (c->compact) {
        uint32_t dx = (uint32_t)((uint64_t)step >> (c->scale > 1 ? 24 : 16));

        v->even = jbi_v32_set4(0, 2 * dx, 4 * dx, 6 * dx);
        v->one = jbi_v32_set1(dx);
        v->eight = jbi_v32_set1(8 * dx);
        return;
    }
    s = jbi_v64_set1(step);
    v->s01 = jbi_v64_set2(0, step);
    v->s2 = s = jbi_v64_add(s, s);
    v->s4 = s = jbi_v64_add(s, s);
    v->s8 = jbi_v64_add(s, s);
}

void jbi_vspan_range(jbi_vspan *c, int k, int lo, int hi)
{
    int n = times(c, k);

    c->lo[k] = jbi_v16_set1(lo * n);
    c->hi[k] = jbi_v16_set1((hi + 1) * n - 1);
}

/* ------------------------------------------------------------------------ */
/* Perspective-correct rows */

/*
 * The exact values of jbi_persp_eval have 22 fractional bits of the pass's
 * frac: they are Q 2^(frac - 22) with
 *     Q = clamp(q + 64, lo 2^22, hi 2^22),
 * q step 4's quotient (persp.h) and 64 the bias 2^(frac - 16). Here Q is
 * worked with, two attributes to a vector (u v, r g, b and nothing). The
 * difference of two over a segment's length 2^s <= 64 is then exact in
 * either pass's frac: a shift, and no division.
 *
 * All of a point's quotients take one division (exact), where M is 2^30 or
 * more and every N' under 2^40, as at nearly every covered point. With
 * K = 2^62 - 1 and r = floor(K / M'), under 2^32 as M' >= 2^30, and
 * K = r M' + b, 0 <= b < M', r = 2^62 / M' - t with t = (b + 1) / M',
 * 0 < t <= 1. So N' r / 2^40 = (N' << 22) / M' - N' t / 2^40 is less than 1
 * below the quotient (N' < 2^40): its floor is q or q - 1, and the
 * remainder says which. N' r is under 2^72: floor(N' r / 2^40) is
 * (nh r + floor(nl r / 2^32)) >> 8 for N' = 2^32 nh + nl, both products of
 * 32 bits (persp.glsl's persp_quot).
 */
enum { QBITS = 22, PAIRS = 3 };

/* The planes at a point: W, and N_k's words, two attributes to a vector. */
typedef struct {
    jbi_i128 w;
    jbi_v64 lo[PAIRS], hi[PAIRS];
} Planes;

typedef struct {
    jbi_i128 row[JBI_PERSP_ATTRS + 1];
    Planes pt, span; /* at the next exact pixel, and a segment's step */
    jbi_v64 lo[PAIRS], hi[PAIRS]; /* the ranges, as Q */
    /* The segment: its first pixel's Q and the next segment's, and the
       value and step a pixel in the pass's frac. */
    jbi_v64 qa[PAIRS], qb[PAIRS], at[PAIRS], step[PAIRS];
    int left; /* its pixels not yet taken */
    int shift; /* a whole one's length is 2^shift */
} Segments;

static JBI_ALWAYS_INLINE void planes_pair(Planes *p, int k, jbi_i128 v0, jbi_i128 v1)
{
    jbi_w128 a = jbi_w_words(v0), b = jbi_w_words(v1);

    p->lo[k] = jbi_v64_set2(a.lo, b.lo);
    p->hi[k] = jbi_v64_set2(a.hi, b.hi);
}

/* The planes at column x of a row (jbi_persp_point). */
static JBI_ALWAYS_INLINE jbi_i128 plane_at(const jbi_persp *pp, const jbi_i128 *row, int k, int x)
{
    return jbi_w_add(row[k], jbi_w_mul32(pp->gx[k], x - pp->xa));
}

static JBI_ALWAYS_INLINE void planes_at(Planes *p, const jbi_persp *pp, const jbi_i128 *row,
                                        int x, int pairs)
{
    p->w = plane_at(pp, row, 0, x);
    planes_pair(p, 0, plane_at(pp, row, 1, x), plane_at(pp, row, 2, x));
    if (pairs > 1) {
        planes_pair(p, 1, plane_at(pp, row, 3, x), plane_at(pp, row, 4, x));
        planes_pair(p, 2, plane_at(pp, row, 5, x), jbi_w_from64(0));
    }
}

/* p += d (jbi_persp_step): the carry out of a sum is the majority of the
   operands' and the inverted sum's top bits. */
static JBI_ALWAYS_INLINE void planes_add(Planes *p, const Planes *d, int pairs)
{
    int k;

    p->w = jbi_w_add(p->w, d->w);
    for (k = 0; k < pairs; ++k) {
        jbi_v64 a = p->lo[k], b = d->lo[k], sum = jbi_v64_add(a, b);
        jbi_v64 carry = jbi_v64_or(jbi_v64_and(a, b), jbi_v64_andnot(jbi_v64_or(a, b), sum));

        p->lo[k] = sum;
        p->hi[k] = jbi_v64_add(jbi_v64_add(p->hi[k], d->hi[k]), jbi_v64_shr(carry, 63));
    }
}

/* Q at p by jbi_persp_quot, for the points exact does not take. */
static JBI_NOINLINE void slow_quotients(const jbi_persp *pp, const Planes *p, int pairs,
                                        jbi_v64 *q)
{
    jbi_i128 v[2 * PAIRS + 1];
    long long out[2 * PAIRS] = {0};
    int k;

    v[0] = p->w;
    for (k = 0; k < pairs; ++k) {
        int64_t lo[2], hi[2];
        int i;

        jbi_v64_store(lo, p->lo[k]);
        jbi_v64_store(hi, p->hi[k]);
        for (i = 0; i < 2; ++i) {
            jbi_w128 w;

            w.lo = (uint64_t)lo[i];
            w.hi = (uint64_t)hi[i];
            v[2 * k + 1 + i] = jbi_w_value(w);
        }
    }
    jbi_persp_quot(v, pp->count, pp->lo, pp->hi, QBITS + 6, 1 << 12, out);
    for (k = 0; k < pairs; ++k)
        q[k] = jbi_v64_set2(out[2 * k] >> 6, out[2 * k + 1] >> 6);
}

static inline int64_t reciprocal(uint64_t mn)
{
    return (int64_t)jbi_w_udiv64(((uint64_t)1 << 62) - 1, mn);
}

/* floor(n r / 2^40), for both widths of vector (proof above). */
#define QUOTIENT_ESTIMATE(n, r, add, mul32, shr) \
    shr(add(mul32(shr(n, 32), r), shr(mul32(n, r), 32)), 8)

/* Q at p. */
static JBI_ALWAYS_INLINE void exact(const Segments *s, const jbi_persp *pp, const Planes *p,
                                    int pairs, jbi_v64 *q)
{
    uint64_t mn;
    int sh = jbi_w_bitlen(p->w) - 31, k;
    jbi_v64 m, r, nn[PAIRS], high = jbi_v64_set1(0);

    if (sh < 0 || !jbi_w_pos(p->w)) {
        slow_quotients(pp, p, pairs, q);
        return;
    }
    for (k = 0; k < pairs; ++k) {
        jbi_v64 lo = p->lo[k], hi = p->hi[k];

        nn[k] = sh < 64 ? jbi_v64_or(jbi_v64_shrv(lo, sh), jbi_v64_shlv(hi, 64 - sh))
                        : jbi_v64_shrv(hi, sh - 64);
        high = jbi_v64_or(high, jbi_v64_or(jbi_v64_or(jbi_v64_shrv(hi, sh), jbi_v64_shr(hi, 63)),
                                           jbi_v64_shr(nn[k], 40)));
    }
    if (jbi_v64_any(high)) { /* a negative N, or one far over its range */
        slow_quotients(pp, p, pairs, q);
        return;
    }
    mn = jbi_w_shr_lo(p->w, sh);
    m = jbi_v64_set1((int64_t)mn);
    r = jbi_v64_set1(reciprocal(mn));
    for (k = 0; k < pairs; ++k) {
        jbi_v64 n = nn[k], t, over;

        /* floor(n r / 2^40), and its remainder less m: negative where that
           is the quotient, else it is one more */
        t = QUOTIENT_ESTIMATE(n, r, jbi_v64_add, jbi_v64_mul32, jbi_v64_shr);
        over = jbi_v64_sub(jbi_v64_sub(jbi_v64_shlv(n, QBITS), jbi_v64_mul32(t, m)), m);
        t = jbi_v64_sub(jbi_v64_add(t, jbi_v64_set1(64 + 1)), jbi_v64_shr(over, 63));
        /* held to [lo, hi]: plus what it is over or under, if it is */
        over = jbi_v64_sub(s->hi[k], t);
        t = jbi_v64_add(t, jbi_v64_and(over, jbi_v64_sign(over)));
        over = jbi_v64_sub(s->lo[k], t);
        q[k] = jbi_v64_add(t, jbi_v64_andnot(over, jbi_v64_sign(over)));
    }
}

/* a n modulo 2^64, 0 <= n < 2^32. */
static JBI_ALWAYS_INLINE jbi_v64 times64(jbi_v64 a, int n)
{
    jbi_v64 m = jbi_v64_set1(n);

    return jbi_v64_add(jbi_v64_mul32(a, m), jbi_v64_shlv(jbi_v64_mul32(jbi_v64_shr(a, 32), m), 32));
}

/* The segment from x of a row's pixels up to x1, whose qb is set; u and v
   sub times over (subtexels8). */
static JBI_ALWAYS_INLINE void segment(Segments *s, const jbi_persp *pp, int x, int x1, int pairs,
                                      const int frac, int sub)
{
    int k, last = x1 - 1 - x; /* pixels to the row's last */

    for (k = 0; k < pairs; ++k) {
        s->qa[k] = s->qb[k];
        s->at[k] = jbi_v64_shlv(s->qa[k], frac - QBITS);
        s->step[k] = jbi_v64_set1(0);
    }
    s->left = pp->span;
    if (x1 - x > pp->span) {
        planes_add(&s->pt, &s->span, pairs);
        exact(s, pp, &s->pt, pairs, s->qb);
        for (k = 0; k < pairs; ++k)
            s->step[k] = jbi_v64_shlv(jbi_v64_sub(s->qb[k], s->qa[k]), frac - QBITS - s->shift);
    } else if (last > 0) { /* to the last pixel's values */
        Planes p;
        jbi_v64 q[PAIRS];

        planes_at(&p, pp, s->row, x1 - 1, pairs);
        exact(s, pp, &p, pairs, q);
        for (k = 0; k < pairs; ++k) {
            int64_t d[2];

            jbi_v64_store(d, jbi_v64_shlv(jbi_v64_sub(q[k], s->qa[k]), frac - QBITS));
            s->step[k] = jbi_v64_set2(jbi_tdiv_steps(d[0], last), jbi_tdiv_steps(d[1], last));
        }
    }
    if (sub != 1) {
        s->at[0] = times64(s->at[0], sub);
        s->step[0] = times64(s->step[0], sub);
    }
}

/* Pixels 0 and 1 are in p. Make the other pairs in place, two
   being the increment over two pixels. For shorter segments only
   the first four lanes are needed. */
static JBI_ALWAYS_INLINE jbi_v16 values8(jbi_v64 p, jbi_v64 two, int eight, int frac)
{
    jbi_v64 q = jbi_v64_add(p, two), four = jbi_v64_add(two, two);
    jbi_v64 r = eight ? jbi_v64_add(p, four) : p;
    jbi_v64 t = eight ? jbi_v64_add(q, four) : q;

    return frac == JBI_REC_HF ? jbi_v16_top40(p, q, r, t) : jbi_v16_top32(p, q, r, t);
}

/* Multiplication by the scale follows interpolation. On an unchanged
   page floor(floor(n u) / n) is just floor(u), even in the last,
   shortened segment. Use the ordinary 1x fetch there too. */
static JBI_ALWAYS_INLINE int persp_sub(const jbi_vspan *c)
{
    return c->depth == 15 && !c->replicated;
}

/* Write each segment directly into the chunk. For spans of two
   or four, the next store replaces the spare lanes. A final store
   has room in jbi_vbuf. Only fetch texels for the pixels in hand. */
static JBI_ALWAYS_INLINE void persp_values(const jbi_vspan *c, jbi_vbuf *b, Segments *s,
                                           const jbi_persp *pp, int x, int n, int x1,
                                           const int eight, const int frac, const int pairs)
{
    const int hires15 = frac == JBI_REC_HF && persp_sub(c);
    const int len = eight ? 8 : pp->span;
    int i, k;

    for (i = 0; i < n; i += len) {
        jbi_v16 v[2 * PAIRS];

        if (!eight || s->left == 0)
            segment(s, pp, x + i, x1, pairs, frac, hires15 ? c->scale : 1);
        s->left -= len;
        for (k = 0; k < pairs; ++k) {
            jbi_v64 p = s->at[k], q = jbi_v64_add(p, s->step[k]);
            jbi_v64 two = jbi_v64_add(s->step[k], s->step[k]);

            v[2 * k] = values8(jbi_v64_firsts(p, q), jbi_v64_firsts(two, two), eight, frac);
            v[2 * k + 1] = values8(jbi_v64_seconds(p, q), jbi_v64_seconds(two, two), eight, frac);
            if (eight && pp->span > 8)
                s->at[k] = jbi_v64_add(p, jbi_v64_shlv(two, 2));
        }
        if (hires15)
            jbi_v16_store(b->texel + i, subtexels8(c, v[0], v[1], n - i < len ? n - i : len));
        else
            jbi_v16_store(b->uv + i, join_uv(v[0], v[1]));
        if (pairs > 1) {
            jbi_v16_store(b->c[0] + i, v[2]);
            jbi_v16_store(b->c[1] + i, v[3]);
            jbi_v16_store(b->c[2] + i, v[4]);
        }
    }
}

static JBI_ALWAYS_INLINE void persp_row(const jbi_vspan *c, const jbi_persp *pp, int y, int x0,
                                        int x1, uint32_t *zrow, const int frac, const int pairs)
{
    uint16_t *row = c->dst + (size_t)y * (size_t)c->width;
    Segments s;
    jbi_vbuf b;
    int n, k;

    s.left = 0;
    s.shift = jbi_ctz32((uint32_t)pp->span);
    for (k = 0; k < pairs; ++k) {
        int i = 2 * k, j = i + 1 < pp->count ? i + 1 : i;

        s.lo[k] = jbi_v64_shlv(jbi_v64_set2(pp->lo[i], pp->lo[j]), QBITS);
        s.hi[k] = jbi_v64_shlv(jbi_v64_set2(pp->hi[i], pp->hi[j]), QBITS);
    }
    jbi_persp_row(pp, y, s.row);
    planes_at(&s.pt, pp, s.row, x0, pairs);
    s.span.w = pp->gs[0];
    planes_pair(&s.span, 0, pp->gs[1], pp->gs[2]);
    if (pairs > 1) {
        planes_pair(&s.span, 1, pp->gs[3], pp->gs[4]);
        planes_pair(&s.span, 2, pp->gs[5], jbi_w_from64(0));
    }
    exact(&s, pp, &s.pt, pairs, s.qb);
    for (; x0 < x1; x0 += n) {
        n = x1 - x0 < JBI_VCHUNK ? x1 - x0 : JBI_VCHUNK;
        if (pp->span >= 8)
            persp_values(c, &b, &s, pp, x0, n, x1, 1, frac, pairs);
        else
            persp_values(c, &b, &s, pp, x0, n, x1, 0, frac, pairs);
        if (!(frac == JBI_REC_HF && persp_sub(c)))
            fetch(c, b.uv, b.texel, n);
        c->shade(c, &b, b.texel, row, zrow, y / c->scale, x0, n);
    }
}

#if defined(AVX2_ROWS) || defined(WIDE)
/* Keep vectors out of the calling convention: MinGW GCC 16 can use
   an aligned store for a return slot aligned to only 16 bytes. */
static JBI_NOINLINE void wide_slow(const jbi_persp *pp, int x, int y, long long *q)
{
    jbi_i128 row[JBI_PERSP_ATTRS + 1], pt[JBI_PERSP_ATTRS + 1];

    jbi_persp_row(pp, y, row);
    jbi_persp_point(pp, row, x, pt);
    jbi_persp_quot(pt, pp->count, pp->lo, pp->hi, QBITS, 64, q);
}

#ifdef WIDE
#define WIDE_Z __attribute__((target("avx512f,avx512vl,avx512cd")))
/* Positive fixed-point depths below 2^31. Move the leading bit to
   bit 30, drop seven bits with ties to even and add the exponent.
   Rounding may carry into the next exponent. */
static WIDE_Z JBI_ALWAYS_INLINE __m512i wide_zbits(__m512i v, int frac)
{
    __m512i n = _mm512_lzcnt_epi32(v);
    __m512i exponent = _mm512_set1_epi32(31 + 127 - 1 - frac);
    __m512i one = _mm512_set1_epi32(1);
    __m512i odd;

    v = _mm512_sllv_epi32(v, _mm512_sub_epi32(n, one));
    odd = _mm512_and_si512(_mm512_srli_epi32(v, 7), one);
    v = _mm512_add_epi32(_mm512_add_epi32(v, _mm512_set1_epi32(63)), odd);
    return _mm512_add_epi32(_mm512_srli_epi32(v, 7),
                            _mm512_slli_epi32(_mm512_sub_epi32(exponent, n), 23));
}

static WIDE_Z void wide_zpoints(int zw, int frac, const int32_t *points, uint32_t *zrow,
                                int xl, int xr, int n, int span);
#endif
#ifdef AVX2_ROWS
#define FOUR_LANES
#include "soft/persp_x86.h"
#undef FOUR_LANES
#endif
#ifdef WIDE
#include "soft/persp_x86.h"
#endif
#endif
#undef QUOTIENT_ESTIMATE

static void narrow_run(const jbi_vspan *c, const jbi_persp *pp, int y, int x0, int x1,
                       uint32_t *zrow)
{
    if (c->scale > 1) {
        if (pp->count > 2)
            persp_row(c, pp, y, x0, x1, zrow, JBI_REC_HF, 3);
        else
            persp_row(c, pp, y, x0, x1, zrow, JBI_REC_HF, 1);
    } else {
        if (pp->count > 2)
            persp_row(c, pp, y, x0, x1, zrow, JBI_REC_FRAC, 3);
        else
            persp_row(c, pp, y, x0, x1, zrow, JBI_REC_FRAC, 1);
    }
}

#if defined(WIDE) || defined(AVX2_ROWS)
/* The two vector widths use the same representation in the space
   affine rows use for their steps. Synthetic rows in soft_spans can
   include points outside any triangle and pass no record. */
static int prepare64(jbi_vspan *c, jbi_persp *pp, const jbi_persp_rec *rec)
{
    jbi_persp_weights64 w;

    if (rec == NULL)
        return 0;
    if (!jbi_persp_fits64(rec)) {
        jbi_persp_planes(pp, rec);
        return 0;
    }
    jbi_persp_info(pp, rec);
    jbi_persp_weights(&w, rec, 0, 0);
    c->plane.neutral = jbi_persp_neutral(rec);
    for (int k = 0; k <= pp->count; ++k)
        jbi_persp_plane64(&c->plane.a[k], &c->plane.gx[k], &c->plane.gy[k], &w, rec, k);
    return 1;
}
#endif

jbi_vpersp_fn jbi_vspan_persp_select(jbi_vspan *c, jbi_persp *pp,
                                      const jbi_persp_rec *rec, int bits)
{
    int span = rec ? rec->span : pp->span;

    if (span == (c->scale > 1 ? 8 : 4)) {
#ifdef WIDE
        if (bits >= 512 && have_wide())
            return prepare64(c, pp, rec) ? wide_run64 : wide_run;
#endif
#ifdef AVX2_ROWS
        if (bits >= 256 && __builtin_cpu_supports("avx2"))
            return prepare64(c, pp, rec) ? avx2_run64 : avx2_run;
#endif
    }
    (void)bits;
    if (rec)
        jbi_persp_planes(pp, rec);
    return narrow_run;
}

int jbi_vspan_persp_triangle(const jbi_vspan *c, const jbi_persp *pp, const jbi_tri_rec *r,
                             const jbi_htri_rec *h, const jbi_rows *rows, uint32_t *zplane)
{
#ifdef WIDE
    const jbi_rec_draw *d = h ? &h->d : &r->d;

    /* A group stores depth with the colour mask. Keep horizontal
       rows when depth needs clipping or a separate interpolation. */
    if (zplane ? c->persp != wide_run_z || d->x1 >= c->zw : c->persp != wide_run64)
        return 0;
    /* Short rows leave many shading lanes empty. With just one
       lighting plane the groups remain cheaper for wider triangles.
       Keep horizontal endpoint reuse above the crossover. */
    if (pp->count == 5 && !c->check_mask && !(c->tpx & 1) &&
        __builtin_cpu_supports("avx512cd") && __builtin_cpu_supports("avx512ifma")) {
        int segments = c->plane.neutral ? 32 : 16;

        if ((c->shade == wide_shade_11000 || c->shade == wide_shade_11001) &&
            (c->depth == 4 || c->depth == 8) && d->x1 - d->x0 < segments * pp->span) {
            draw_groups(c, pp, r, h, rows, c->shade == wide_shade_11001, zplane);
            return 1;
        }
        /* A blended row also reads its destination. Grouping
           amortises that work over more pixels even on wider
           triangles. Keep depth and larger palettes on the row path. */
        if (!zplane && c->depth == 4 &&
            (c->shade == wide_shade_11010 || c->shade == wide_shade_11011) &&
            d->x1 - d->x0 < 64 * pp->span) {
            blend_groups(c, pp, r, h, rows, c->shade == wide_shade_11011);
            return 1;
        }
    }
#else
    (void)c;
    (void)pp;
    (void)r;
    (void)h;
    (void)rows;
    (void)zplane;
#endif
    return 0;
}

/* With depth W exactly 2^k times perspective W, normalising the
   two gives the same 31-bit denominator. The depth numerator's
   shift is the compact planes' plus k, c and the eight bits those
   planes dropped. Take those extra bits once, leaving the same
   shift per endpoint as for u, v and the colour channels. */
int jbi_vspan_share_depth(jbi_vspan *c, const jbi_depth_rec *z, const jbi_persp_rec *rec)
{
#ifdef WIDE
    if (c->persp == wide_run64 && z->frac >= JBI_DEPTH_FAST_LO && z->frac <= JBI_DEPTH_FAST_HI &&
        __builtin_cpu_supports("avx512cd")) {
        int k = jbi_depth_share_shift(z, rec);
        int shift = k + z->c + 8;
        jbi_i128 num = jbi_w_value(z->n);

        if (k < 0 || jbi_w_bitlen(num) > 64 + shift)
            return 0;
        c->plane.zn = jbi_w_shr_lo(num, shift);
        c->plane.zlo = z->lo;
        c->plane.zhi = z->hi;
        c->plane.zfrac = z->frac;
        c->persp = wide_run_z;
        return 1;
    }
#else
    (void)c;
    (void)z;
    (void)rec;
#endif
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Rectangles */

#ifdef WIDE
/* The four source words repeat in each 64-bit lane. Select both
   the word and the nibble in registers. */
static WIDE void wide_sprite4(const jbi_vspan *c, const jbi_rect_rec *r, const jbi_rows *rows,
                              uint32_t *zplane, uint32_t u, const uint16_t *src)
{
    static const uint16_t lanes[32] = {0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10,
                                       11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21,
                                       22, 23, 24, 25, 26, 27, 28, 29, 30, 31};
    const jbi_rec_draw *d = &r->d;
    int n = r->n, len = d->x1 - d->x0 + 1;
    int raw = (d->mode & JBI_RM_RAW) != 0, semi = (d->mode & JBI_RM_SEMI) != 0;
    __m256i pal = _mm256_loadu_si256((const __m256i *)(const void *)c->clut);
    __m512i table = _mm512_broadcast_i64x4(pal);
    __m512i zero = _mm512_setzero_si512();

    for (int i = 0; i < len; i += 32) {
        int x = d->x0 + i, y = jbi_rows_next(rows, d->y0);
        uint32_t v = (uint32_t)(r->v + (d->y0 - r->oy) / n * r->dv);
        __mmask32 mask = len - i >= 32 ? UINT32_MAX : (1u << (len - i)) - 1u;
        __m512i col = _mm512_add_epi16(_mm512_loadu_si512(lanes), _mm512_set1_epi16((short)i));

        if (n > 1)
            col = _mm512_mulhi_epu16(col, _mm512_broadcast_i32x4(c->inv));
        if (r->du < 0)
            col = _mm512_sub_epi16(zero, col);
        col = _mm512_add_epi16(col, _mm512_set1_epi16((short)(u & 255)));
        col = _mm512_and_si512(col, _mm512_set1_epi16((short)c->and_u));
        col = _mm512_or_si512(col, _mm512_set1_epi16((short)c->or_u));
        __m512i word = _mm512_srli_epi16(col, 2);
        __m512i bit = _mm512_slli_epi16(_mm512_and_si512(col, _mm512_set1_epi16(3)), 2);

        for (int top = d->y0; top <= d->y1; top += n, v += (uint32_t)r->dv) {
            int end = top + n;
            int64_t bits;

            if (y >= end)
                continue;
            /* Both tables repeat. Only the low two bits of word
               and low four of index affect their selections. */
            memcpy(&bits, src + ((v & c->and_v) | c->or_v) * JBI_VRAM_W, sizeof bits);
            __m512i packed = _mm512_permutexvar_epi16(word, _mm512_set1_epi64(bits));
            __m512i index = _mm512_srlv_epi16(packed, bit);
            __m512i t = _mm512_permutexvar_epi16(index, table);

            do {
                uint16_t *dst = c->dst + (size_t)y * (size_t)c->width + x;
                uint32_t *zrow = zplane ? zplane + (size_t)y * (size_t)c->zw : NULL;

                wide_put(c, dst, mask, zrow, x, t, _mm512_broadcast_i32x4(c->flat[0]),
                         _mm512_broadcast_i32x4(c->flat[1]), _mm512_broadcast_i32x4(c->flat[2]),
                         zero, 1, raw, semi, 0);
                y = jbi_rows_next(rows, y + 1);
            } while (y < end);
        }
    }
}
#endif

#ifdef AVX2_ROWS
static AVX2_ROWS JBI_ALWAYS_INLINE void sprite_block(const jbi_vspan *c, uint16_t *dst,
                                                     uint32_t *zrow, int x, int m, jbi_v16 t,
                                                     int raw, int semi)
{
    shade_block(c, dst, m, c->width - x, zrow && x < c->zw ? zrow + x : NULL, c->zw - x, t,
                c->flat[0], c->flat[1], c->flat[2], jbi_v16_set1(0), 1, raw, semi, 0);
}

/* Byte shuffles can address all sixteen entries of a palette
   split into two tables, one for each byte of the colour. */
static AVX2_ROWS void avx2_sprite4(const jbi_vspan *c, const jbi_rect_rec *r, const jbi_rows *rows,
                                   uint32_t *zplane, uint32_t u, const uint16_t *src)
{
    const jbi_rec_draw *d = &r->d;
    int n = r->n, len = d->x1 - d->x0 + 1;
    int raw = (d->mode & JBI_RM_RAW) != 0, semi = (d->mode & JBI_RM_SEMI) != 0;
    BytePalette pal = byte_palette(c, 4);
    __m128i start = _mm_setr_epi16(0, 1, 2, 3, 4, 5, 6, 7);

    for (int i = 0; i < len; i += 16) {
        int x = d->x0 + i, y = jbi_rows_next(rows, d->y0);
        int m = len - i < 16 ? len - i : 16;
        uint32_t v = (uint32_t)(r->v + (d->y0 - r->oy) / n * r->dv);
        __m128i left = start, right = _mm_add_epi16(start, _mm_set1_epi16(8));

        start = _mm_add_epi16(start, _mm_set1_epi16(16));
        if (n > 1) {
            left = _mm_mulhi_epu16(left, c->inv);
            right = _mm_mulhi_epu16(right, c->inv);
        }
        __m128i col = _mm_packus_epi16(left, right);
        if (r->du < 0)
            col = _mm_sub_epi8(_mm_setzero_si128(), col);
        col = _mm_add_epi8(col, _mm_set1_epi8((char)(u & 15)));
        col = _mm_and_si128(col, _mm_set1_epi8((char)(c->and_u & 15)));
        col = _mm_or_si128(col, _mm_set1_epi8((char)(c->or_u & 15)));

        for (int top = d->y0; top <= d->y1; top += n, v += (uint32_t)r->dv) {
            int end = top + n;
            int64_t bits;

            if (y >= end)
                continue;
            memcpy(&bits, src + ((v & c->and_v) | c->or_v) * JBI_VRAM_W, sizeof bits);
            __m128i q = _mm_cvtsi64_si128(bits);
            __m128i ids = _mm_unpacklo_epi8(q, _mm_srli_epi16(q, 4));
            __m128i idx = _mm_shuffle_epi8(_mm_and_si128(ids, _mm_set1_epi8(15)), col);
            __m128i low = _mm_shuffle_epi8(pal.lo, idx), high = _mm_shuffle_epi8(pal.hi, idx);

            do {
                uint16_t *dst = c->dst + (size_t)y * (size_t)c->width + x;
                uint32_t *zrow = zplane ? zplane + (size_t)y * (size_t)c->zw : NULL;

                sprite_block(c, dst, zrow, x, m < 8 ? m : 8, _mm_unpacklo_epi8(low, high), raw,
                             semi);
                if (m > 8)
                    sprite_block(c, dst + 8, zrow, x + 8, m - 8, _mm_unpackhi_epi8(low, high), raw,
                                 semi);
                y = jbi_rows_next(rows, y + 1);
            } while (y < end);
        }
    }
}
#endif

#if defined(AVX2_ROWS) || defined(WIDE)
/* When the clipped u coordinates share their high nibble, the
   texture window keeps it in common. Read that group's four VRAM
   words at once, wholly within the page checked by jbi_vspan_setup. */
static int sprite4(const jbi_vspan *c, const jbi_rect_rec *r, const jbi_rows *rows,
                   uint32_t *zplane, uint32_t u, int texels)
{
    uint32_t last = u + (uint32_t)((texels - 1) * r->du);
    uint32_t group = ((u & c->and_u) | c->or_u) & 0xf0;
    uint32_t first = (c->tpx + group / 4) & (JBI_VRAM_W - 1);

    if ((u ^ last) >= 16 || first > JBI_VRAM_W - 4)
        return 0;
#ifdef WIDE
    if (have_wide()) {
        wide_sprite4(c, r, rows, zplane, u, c->page + first);
        return 1;
    }
#endif
#ifdef AVX2_ROWS
    if (__builtin_cpu_supports("avx2")) {
        avx2_sprite4(c, r, rows, zplane, u, c->page + first);
        return 1;
    }
#endif
    return 0;
}
#endif

/* The coordinates of n >= 1 texels of a row, u stepping by du. */
static void rect_uv(uint16_t *uv, int n, uint32_t u, int du, uint32_t v)
{
    uint16_t lanes[8];
    jbi_v16 a, step = jbi_v16_set1(8 * du), vs = jbi_v16_set1((v & 0xff) << 8);
    int i;

    for (i = 0; i < 8; ++i)
        lanes[i] = (uint16_t)(u + (uint32_t)(i * du));
    a = jbi_v16_load(lanes);
    i = 0;
    do {
        jbi_v16_store(uv + i, jbi_v16_or(jbi_v16_and(a, jbi_v16_set1(0xff)), vs));
        a = jbi_v16_add(a, step);
        i += 8;
    } while (i < n);
}

/*
 * 4- and 8-bit texels, and 15-bit ones at 1x, are fetched once for the
 * scale's rows and columns that show each; scaled 15-bit ones are a row of
 * the scaled VRAM's sub-texels.
 */
void jbi_vspan_rect(const jbi_vspan *c, const jbi_rect_rec *r, const jbi_rows *rows, uint16_t *line,
                    uint32_t *zplane)
{
    const jbi_rec_draw *d = &r->d;
    int n = r->n, len = d->x1 - d->x0 + 1;
    /* jbi_rec_rect scales both clip edges and the origin by n.
       Horizontal clipping therefore keeps whole texels. A worker
       can start on any sub-row, so derive ty and sy from y below. */
    int tx0 = (d->x0 - r->ox) / n, texels = len / n;
    uint32_t u0 = (uint32_t)(r->u + tx0 * r->du);
    int line_ty = -1;

#if defined(AVX2_ROWS) || defined(WIDE)
    if (d->depth == 4 && sprite4(c, r, rows, zplane, u0, texels))
        return;
#endif
    for (int y = jbi_rows_next(rows, d->y0); y <= d->y1; y = jbi_rows_next(rows, y + 1)) {
        uint32_t *zrow = zplane ? zplane + (size_t)y * (size_t)c->zw : NULL;
        int ty = (y - r->oy) / n, sy = y - r->oy - ty * n, i, j;
        uint32_t u = u0, v = (uint32_t)(r->v + ty * r->dv);

        if (n > 1 && d->depth == 15) {
            int row = (int)((c->tpy + ((v & c->and_v) | c->or_v)) & (JBI_VRAM_H - 1)) * n +
                      (r->dv > 0 ? sy : n - 1 - sy);
            const uint16_t *src = c->dst + (size_t)row * (size_t)c->width;

            for (i = 0; i < texels; ++i, u += (uint32_t)r->du) {
                const uint16_t *p =
                    src + ((c->tpx + ((u & c->and_u) | c->or_u)) & (JBI_VRAM_W - 1)) * (uint32_t)n;

                for (j = 0; j < n; ++j)
                    line[i * n + j] = p[r->du > 0 ? j : n - 1 - j];
            }
            jbi_v16_store(line + texels * n,
                          jbi_v16_set1(0)); /* what a last block reads past them */
        } else if (d->depth != 0 && ty != line_ty) {
            uint16_t uv[JBI_VRAM_W + 8], one[JBI_VRAM_W + 8];

            rect_uv(uv, texels, u, r->du, v);
            if (n == 1) {
                fetch(c, uv, line, texels);
            } else {
                fetch(c, uv, one, texels);
                for (i = 0; i < texels; ++i) /* eight at once, n of them kept */
                    jbi_v16_store(line + i * n, jbi_v16_set1(one[i]));
                jbi_v16_store(line + texels * n, jbi_v16_set1(0));
            }
            line_ty = ty;
        }
        c->shade(c, NULL, line, c->dst + (size_t)y * (size_t)c->width, zrow, 0, d->x0, len);
    }
}

/* ------------------------------------------------------------------------ */
/* Interpolated depth */

/* The marked pixels among the four at z given the depths of v, all of
   bit length l: jbi_depth_bits_fast's steps. */
static JBI_ALWAYS_INLINE void depths4(uint32_t *z, jbi_v32 v, int l, int frac)
{
    jbi_v32 old = jbi_v32_load(z), marked = jbi_v32_eq(old, jbi_v32_set1(JBI_ZMARK));
    uint32_t base = ((uint32_t)(l - 1 - frac + 127) << 23) - 0x800000u;

    if (l > 24) {
        int sh = l - 24;
        jbi_v32 odd = jbi_v32_and(jbi_v32_shrv(v, sh), jbi_v32_set1(1));

        v = jbi_v32_add(jbi_v32_add(v, jbi_v32_set1((1u << (sh - 1)) - 1u)), odd);
        v = jbi_v32_shrv(v, sh);
    } else {
        v = jbi_v32_shlv(v, 24 - l);
    }
    jbi_v32_store(z, jbi_v32_select(marked, jbi_v32_add(v, jbi_v32_set1(base)), old));
}

void jbi_vspan_zprepare(jbi_vdepth *v, const jbi_depth_rec *z, const jbi_persp *p)
{
    int drop;

    v->n = 0;
    if (jbi_depth_plane64(z, p, v->plane, &drop)) {
        jbi_i128 n = jbi_w_value(z->n);
        int sh = jbi_w_bitlen(n) - 40;

        v->n = sh >= 0 ? jbi_w_shr_lo(n, sh) : jbi_w_lo(n) << -sh;
        v->shift = z->c - sh + drop;
    }
}

/* W at this row's origin and the start of the segment. b holds
   the last endpoint if the previous segment wrote depth. */
typedef struct {
    jbi_i128 origin, w; /* general plane */
    uint64_t wc, dx;    /* compact plane at x, step per segment */
    uint64_t n;
    int shift;
    int32_t b;
    int have;
} ZSteps;

static JBI_ALWAYS_INLINE void zstart(ZSteps *s, const jbi_depth_rec *zr, const jbi_persp *zp,
                                     const jbi_vdepth *v, int y, int xl)
{
    jbi_i128 n;
    int sh;

    if (v != NULL && v->n) {
        s->wc = v->plane[0] + (unsigned)xl * v->plane[1] + (unsigned)y * v->plane[2];
        s->dx = v->plane[1] * (unsigned)zp->span;
        return;
    }
    n = jbi_w_value(zr->n);
    sh = jbi_w_bitlen(n) - 40;
    s->n = !jbi_w_pos(n) ? 0 : sh >= 0 ? jbi_w_shr_lo(n, sh) : jbi_w_lo(n) << -sh;
    s->shift = zr->c - sh - 31;
    s->origin = jbi_w_add(zp->a[0], jbi_w_mul32(zp->gy[0], y - zp->ya));
    s->w = jbi_w_add(s->origin, jbi_w_mul32(zp->gx[0], xl - zp->xa));
}

/* jbi_depth_quot with the leading 40 bits of Zc taken once per row.
   For positive Zc the remaining right shift is bitlen(M) - 31 + c
   less the shift already made. Below zero N' would have more than
   40 bits, at 40 or more it is zero. Otherwise the bits dropped at
   zstart would all have gone in this shift anyway. */
static JBI_ALWAYS_INLINE int32_t zeval(const ZSteps *s, const jbi_depth_rec *zr, jbi_i128 w)
{
    int bits = jbi_w_bitlen(w);
    int sh = bits + s->shift;
    uint64_t m, q;

    if (!jbi_w_pos(w))
        return zr->hi;
    if (s->n == 0 || sh >= 40)
        return zr->lo;
    if (sh < 0)
        return zr->hi;
    m = bits >= 31 ? jbi_w_shr_lo(w, bits - 31) : jbi_w_lo(w) << (31 - bits);
    q = jbi_w_udiv64((s->n >> sh) << 22, m);
    return q < (uint64_t)zr->lo ? zr->lo : q > (uint64_t)zr->hi ? zr->hi : (int32_t)q;
}

/* As in depth_quot_w (draw.comp), 2^15 <= Zc / 2^(s+c) < 2^40
   before rounding. Its remaining right shift is in [0, 24].
   jbi_depth_plane64 leaves at least 40 bits of W, so its high
   word is nonzero and its top bit gives the normalising shift. */
static JBI_ALWAYS_INLINE int32_t compact_eval(const jbi_vdepth *v, const jbi_depth_rec *zr,
                                              uint64_t w)
{
    int s = 2 + jbi_w_msb32((uint32_t)(w >> 32));
    uint64_t q = jbi_w_udiv64((v->n >> (s + v->shift)) << 22, w >> s);

    return q < (uint64_t)zr->lo ? zr->lo : q > (uint64_t)zr->hi ? zr->hi : (int32_t)q;
}

/* The next segment's start, except at the right edge where the
   endpoint is the last pixel itself. Both values are positive and
   below 2^31 (depth.h), so their difference fits a signed int. */
static JBI_ALWAYS_INLINE void zsegment(ZSteps *s, const jbi_depth_rec *zr, const jbi_persp *zp,
                                      const jbi_vdepth *v, int x0, int x1, int xr, int marks,
                                      int32_t *a, int32_t *step, int short_span)
{
    int compact = v != NULL && v->n;

    if (marks && !s->have)
        s->b = compact ? compact_eval(v, zr, s->wc) : zeval(s, zr, s->w);
    s->have = marks;
    *a = s->b;
    if (x1 < xr) {
        int len = x1 - x0;

        if (compact)
            s->wc += s->dx;
        else
            s->w = jbi_w_add(s->w, zp->gs[0]);
        if (!marks)
            return;
        s->b = compact ? compact_eval(v, zr, s->wc) : zeval(s, zr, s->w);
        if (short_span)
            *step = len == 8 ? (s->b - *a) / 8 : (s->b - *a) / 4;
        else
            *step = (s->b - *a) / len;
    } else if (marks) {
        int len = xr - 1 - x0;

        if (!len) {
            *step = 0;
        } else if (compact) {
            uint64_t w = s->wc + (unsigned)len * v->plane[1];

            *step = (compact_eval(v, zr, w) - *a) / len;
        } else {
            jbi_i128 w = jbi_w_add(s->origin, jbi_w_mul32(zp->gx[0], xr - 1 - zp->xa));

            *step = (zeval(s, zr, w) - *a) / len;
        }
    }
}

#ifdef WIDE
/* One segment of four or eight pixels per vector. AVX-512CD counts
   leading zeros per lane. Shift each positive v until its leading bit
   is bit 30, then drop seven bits, rounding ties to even. The sum fits
   uint32_t even when rounding carries into the next exponent. */
static WIDE_Z JBI_ALWAYS_INLINE void wide_zstore(uint32_t *dst, __mmask8 marks, int32_t a,
                                                 int32_t step, __m256i base)
{
    const __m256i one = _mm256_set1_epi32(1);
    __m256i v, n, odd;

    v = _mm256_mullo_epi32(_mm256_set1_epi32(step), _mm256_set_epi32(7, 6, 5, 4, 3, 2, 1, 0));
    v = _mm256_add_epi32(v, _mm256_set1_epi32(a));
    n = _mm256_lzcnt_epi32(v);
    v = _mm256_sllv_epi32(v, _mm256_sub_epi32(n, one));
    odd = _mm256_and_si256(_mm256_srli_epi32(v, 7), one);
    v = _mm256_add_epi32(_mm256_add_epi32(v, _mm256_set1_epi32(63)), odd);
    v = _mm256_add_epi32(_mm256_srli_epi32(v, 7), _mm256_slli_epi32(_mm256_sub_epi32(base, n), 23));
    _mm256_mask_storeu_epi32(dst, marks, v);
}

static WIDE_Z void wide_zrow(const jbi_depth_rec *zr, const jbi_persp *zp, const jbi_vdepth *vdepth,
                             uint32_t *zrow, int y, int xl, int xr, int end)
{
    const __m256i base = _mm256_set1_epi32(31 + 127 - 1 - zr->frac);
    const int len = zp->span;
    ZSteps s = {0};

    zstart(&s, zr, zp, vdepth, y, xl);
    for (int x = xl; x < end; x += len) {
        int m = end - x < len ? end - x : len;
        __m256i old = _mm256_maskz_loadu_epi32((1u << m) - 1, zrow + x);
        __mmask8 marks = _mm256_cmpeq_epi32_mask(old, _mm256_set1_epi32(JBI_ZMARK));
        int32_t a, step;

        zsegment(&s, zr, zp, vdepth, x, x + len, xr, marks, &a, &step, 1);
        if (!marks)
            continue;
        wide_zstore(zrow + x, marks, a, step, base);
    }
}

/* Endpoints already evaluated in a chunk. Depth can end part
   way through a chunk, but the step uses the uncut segment. */
static WIDE_Z void wide_zpoints(int zw, int frac, const int32_t *points, uint32_t *zrow, int xl,
                                int xr, int npts, int len)
{
    const __m256i base = _mm256_set1_epi32(31 + 127 - 1 - frac);
    int end = zw < xl + npts ? zw : xl + npts;

    const __m512i lane = _mm512_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
    const __m512i segment = _mm512_srli_epi32(lane, len == 8 ? 3 : 2);
    const __m512i i = _mm512_and_si512(lane, _mm512_set1_epi32(len - 1));

    /* Two or four complete segments, each ending at the next
       segment's first pixel. Add len - 1 for negative deltas to
       make the arithmetic shift truncate towards zero. */
    for (; xl + 16 <= end && xl + 16 < xr; xl += 16, points += len == 8 ? 2 : 4) {
        __m512i old = _mm512_loadu_si512(zrow + xl);
        __mmask16 marks = _mm512_cmpeq_epi32_mask(old, _mm512_set1_epi32(JBI_ZMARK));
        __m128i a, b, delta, step;
        __m512i v, first, d;

        if (!marks)
            continue;
        a = len == 8 ? _mm_loadl_epi64((const __m128i *)(const void *)points)
                     : _mm_loadu_si128((const __m128i *)(const void *)points);
        b = len == 8 ? _mm_loadl_epi64((const __m128i *)(const void *)(points + 1))
                     : _mm_loadu_si128((const __m128i *)(const void *)(points + 1));
        delta = _mm_sub_epi32(b, a);
        step = _mm_add_epi32(delta, _mm_srli_epi32(_mm_srai_epi32(delta, 31), len == 8 ? 29 : 30));
        step = _mm_srai_epi32(step, len == 8 ? 3 : 2);
        first = _mm512_permutexvar_epi32(segment, _mm512_castsi128_si512(a));
        d = _mm512_permutexvar_epi32(segment, _mm512_castsi128_si512(step));
        v = _mm512_add_epi32(first, _mm512_mullo_epi32(d, i));
        v = wide_zbits(v, frac);
        _mm512_mask_storeu_epi32(zrow + xl, marks, v);
    }
    for (int x = xl; x < end; x += len, ++points) {
        int m = end - x < len ? end - x : len;
        __m256i old = _mm256_maskz_loadu_epi32((1u << m) - 1, zrow + x);
        __mmask8 marks = _mm256_cmpeq_epi32_mask(old, _mm256_set1_epi32(JBI_ZMARK));
        int32_t a, step;

        if (!marks)
            continue;
        a = points[0];
        if (x + len < xr)
            step = len == 8 ? (points[1] - a) / 8 : (points[1] - a) / 4;
        else
            step = xr - 1 > x ? (points[1] - a) / (xr - 1 - x) : 0;
        wide_zstore(zrow + x, marks, a, step, base);
    }
}

/* Long rows with compact planes use the same sixteen-pixel
   conversion as the shared perspective path. Compute the endpoints
   ahead of the stores. Even a segment cut by the depth window
   takes its second value at the original uncut endpoint. */
static WIDE_Z void compact_zrow(const jbi_depth_rec *zr, const jbi_vdepth *v,
                                uint32_t *zrow, int y, int xl, int xr, int end, int len)
{
    uint64_t w = v->plane[0] + (unsigned)y * v->plane[2] + (unsigned)xl * v->plane[1];
    uint64_t dx = v->plane[1] * (unsigned)len;
    int32_t points[1 + JBI_VCHUNK / 4];
    int32_t b = compact_eval(v, zr, w);

    while (xl < end) {
        int n = end - xl < JBI_VCHUNK ? end - xl : JBI_VCHUNK;
        int j = 1;

        points[0] = b;
        for (int x = xl; x < xl + n; x += len) {
            w += x + len < xr ? dx : v->plane[1] * (unsigned)(xr - x - 1);
            points[j++] = b = compact_eval(v, zr, w);
        }
        wide_zpoints(end, zr->frac, points, zrow, xl, xr, n, len);
        xl += n;
    }
}
#endif

/*
 * jbi_zrow_resolve. AVX-512 converts up to sixteen pixels at a time.
 * The general loop below converts four at once where the endpoints
 * have the same bit length and skips quotients on unmarked segments.
 * It can read and rewrite up to three pixels past the triangle, all
 * unmarked and owned by this worker.
 */
void jbi_vspan_zrow(const jbi_depth_rec *zr, const jbi_persp *zp, const jbi_vdepth *vdepth,
                    uint32_t *zrow, int zw, int y, int xl, int xr)
{
    ZSteps zs = {0};
    int x0, x1, x, len = zp->span, end = xr < zw ? xr : zw;

    if (len % 4 != 0 || zr->frac < JBI_DEPTH_FAST_LO || zr->frac > JBI_DEPTH_FAST_HI) {
        jbi_zrow_resolve(zr, zp, zrow, zw, y, xl, xr);
        return;
    }
    if (xl >= end)
        return;
#ifdef WIDE
    if ((len == 8 || len == 4) && __builtin_cpu_supports("avx512f") &&
        __builtin_cpu_supports("avx512vl") && __builtin_cpu_supports("avx512cd")) {
        if (vdepth != NULL && vdepth->n && end - xl >= 32)
            compact_zrow(zr, vdepth, zrow, y, xl, xr, end, len);
        else
            wide_zrow(zr, zp, vdepth, zrow, y, xl, xr, end);
        return;
    }
#endif
    zstart(&zs, zr, zp, vdepth, y, xl);
    for (x0 = xl; x0 < end; x0 = x1) {
        int stop, marks = 0;
        int32_t a, step, last;

        x1 = xr - x0 > len ? x0 + len : xr;
        stop = x1 < end ? x1 : end;
        /* A mark has its high bit set. Check whole vectors even on
           short spans where there is room. Any extra hits merely cost
           a quotient: depths4 still checks the whole word. */
        if (stop - x0 <= 4 && x0 + 4 <= zw) {
            marks = jbi_v32_negative(jbi_v32_load(zrow + x0));
        } else if (stop - x0 <= 8 && x0 + 8 <= zw) {
            marks = jbi_v32_negative(jbi_v32_load(zrow + x0)) |
                    jbi_v32_negative(jbi_v32_load(zrow + x0 + 4));
        } else {
            for (x = x0; x < stop; ++x)
                marks |= zrow[x] == JBI_ZMARK;
        }
        zsegment(&zs, zr, zp, vdepth, x0, x1, xr, marks, &a, &step, 0);
        if (!marks)
            continue;
        last = a + (x1 - 1 - x0) * step;
        x = x0;
        if (jbi_clz32((uint32_t)a) == jbi_clz32((uint32_t)last)) {
            uint32_t s = (uint32_t)step;
            jbi_v32 v = jbi_v32_add(jbi_v32_set1((uint32_t)a), jbi_v32_set4(0, s, 2 * s, 3 * s));

            for (; x < stop && x + 4 <= zw; x += 4) {
                depths4(zrow + x, v, 32 - jbi_clz32((uint32_t)a), zr->frac);
                v = jbi_v32_add(v, jbi_v32_set1(4 * s));
            }
        }
        for (; x < stop; ++x)
            if (zrow[x] == JBI_ZMARK)
                zrow[x] = jbi_depth_bits_fast((uint32_t)(a + (x - x0) * step), zr->frac);
    }
}

#endif /* JBI_SIMD */
