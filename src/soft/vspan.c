/*
 * The vector rows of vspan.h.
 *
 * Drawing takes three steps, each in blocks of eight pixels:
 *   1. values: the attributes at each pixel. They step in 64 bits, two
 *      pixels to a vector, so every one is the scalar loop's; what is kept
 *      is their integer parts, 0..255, in 16-bit lanes;
 *   2. texels: fetched one by one, through the window;
 *   3. shading: modulation, dithering, blending, masking and the write, in
 *      16-bit lanes (shade_block).
 * An affine row, often a few pixels long, takes a block through all three
 * at a time, in one function a variant (jbi_vspan.affine). Rectangles take
 * a row through the last two in turn (fetch, shade).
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

/* The first n of a block's texels at coordinates uv (v in the high byte),
   before the window; past them, the first one again. */
static JBI_ALWAYS_INLINE jbi_v16 texels8(const jbi_vspan *c, jbi_v16 uv, int n, const int depth)
{
    jbi_v16 u, v, col, sub = jbi_v16_set1(0), lo, hi;

    if (n < 8)
        uv = jbi_v16_select(FIRST_LANES(n), uv, jbi_v16_dup0(uv));
    uv = jbi_v16_or(jbi_v16_and(uv, c->and_uv), c->or_uv);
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

/* jbi_blend on eight pixels at once, the channels left in their places:
   back and fore have bit 15 clear. */
static JBI_ALWAYS_INLINE jbi_v16 vblend(jbi_v16 back, jbi_v16 fore, int mode)
{
    jbi_v16 x, sum, carry;

    if (mode == 0) { /* (b + f) >> 1 = (b & f) + ((b ^ f) >> 1) in each */
        x = jbi_v16_and(jbi_v16_xor(back, fore), jbi_v16_set1(0x7bde));
        return jbi_v16_add(jbi_v16_and(back, fore), jbi_v16_shr(x, 1));
    }
    if (mode == 2) {
        const jbi_v16 r = jbi_v16_set1(0x001f), g = jbi_v16_set1(0x03e0),
                      b = jbi_v16_set1(0x7c00);

        return jbi_v16_or(
            jbi_v16_or(jbi_v16_subsat(jbi_v16_and(back, r), jbi_v16_and(fore, r)),
                       jbi_v16_subsat(jbi_v16_and(back, g), jbi_v16_and(fore, g))),
            jbi_v16_subsat(jbi_v16_and(back, b), jbi_v16_and(fore, b)));
    }
    if (mode != 1)
        fore = jbi_v16_and(jbi_v16_shr(fore, 2), jbi_v16_set1(0x1ce7));
    /* The bits carried out of each channel (5, 10 and 15) come off the sum
       and fill the channel below them. */
    sum = jbi_v16_add(back, fore);
    x = jbi_v16_and(jbi_v16_xor(back, fore), jbi_v16_set1(0x0421));
    carry = jbi_v16_and(jbi_v16_sub(sum, x), jbi_v16_set1(0x8420));
    return jbi_v16_or(jbi_v16_sub(sum, carry), jbi_v16_sub(carry, jbi_v16_shr(carry, 5)));
}

/* One channel, 0..31: texel channel t (untextured: unused) and colour c
   (0..255) modulated and dithered as the scalar loops do. */
static JBI_ALWAYS_INLINE jbi_v16 channel(jbi_v16 t, jbi_v16 c, jbi_v16 dither,
                                         const int textured, const int dithered)
{
    if (textured)
        c = jbi_v16_mul(t, c);
    if (dithered) {
        if (textured)
            c = jbi_v16_shr(c, 4);
        c = jbi_v16_add(c, dither);
        c = jbi_v16_max(jbi_v16_min(c, jbi_v16_set1(255)), jbi_v16_set1(0));
        return jbi_v16_shr(c, 3);
    }
    return textured ? jbi_v16_min(jbi_v16_shr(c, 7), jbi_v16_set1(31)) : jbi_v16_shr(c, 3);
}

/*
 * Shades and writes the block's first m pixels at dst (room of them left in
 * the row): texels t, colours cr, cg, cb, and depth zval at zrow (NULL:
 * none), of which zroom are in the plane's row.
 */
static JBI_ALWAYS_INLINE void
shade_block(const jbi_vspan *c, uint16_t *dst, int m, int room, uint32_t *zrow, int zroom,
            jbi_v16 t, jbi_v16 cr, jbi_v16 cg, jbi_v16 cb, jbi_v16 dither, const int textured,
            const int raw, const int semi, const int dithered)
{
    const jbi_v16 zero = jbi_v16_set1(0), m31 = jbi_v16_set1(31), low15 = jbi_v16_set1(0x7fff);
    jbi_v16 back = load_pixels(dst, room), out, keep = zero, blended = zero;

    if (raw) {
        out = jbi_v16_and(t, low15);
    } else {
        cr = channel(jbi_v16_and(t, m31), cr, dither, textured, dithered);
        cg = channel(jbi_v16_and(jbi_v16_shr(t, 5), m31), cg, dither, textured, dithered);
        cb = channel(jbi_v16_and(jbi_v16_shr(t, 10), m31), cb, dither, textured, dithered);
        out = jbi_v16_or(cr, jbi_v16_or(jbi_v16_shl(cg, 5), jbi_v16_shl(cb, 10)));
    }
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

    if (zrow != NULL && (!semi || textured) && zroom > 0) {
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
        shade_block(c, row + x, m, room, zrow != NULL ? zrow + x : NULL, c->zw - x,
                    textured ? jbi_v16_load(t + i) : none,
                    gouraud ? jbi_v16_load(b->c[0] + i) : c->flat[0],
                    gouraud ? jbi_v16_load(b->c[1] + i) : c->flat[1],
                    gouraud ? jbi_v16_load(b->c[2] + i) : c->flat[2], d, textured, raw, semi,
                    dithered);
    }
}

/* Every variant a record can have (setup.c): textured, gouraud, raw, semi,
   dithered. A raw texture has no colour to interpolate or dither, and a
   flat untextured primitive is not dithered. */
#define VARIANTS(X)                                                           \
    X(0, 0, 0, 0, 0) X(0, 0, 0, 1, 0)                                         \
    X(0, 1, 0, 0, 0) X(0, 1, 0, 0, 1) X(0, 1, 0, 1, 0) X(0, 1, 0, 1, 1)        \
    X(1, 0, 0, 0, 0) X(1, 0, 0, 0, 1) X(1, 0, 0, 1, 0) X(1, 0, 0, 1, 1)        \
    X(1, 0, 1, 0, 0) X(1, 0, 1, 1, 0)                                         \
    X(1, 1, 0, 0, 0) X(1, 1, 0, 0, 1) X(1, 1, 0, 1, 0) X(1, 1, 0, 1, 1)
#define SELECTOR(D, G, R, S, T) ((D) * 16 + (G) * 8 + (R) * 4 + (S) * 2 + (T))

#define SHADE_FN(D, G, R, S, T)                                                         \
    static void shade_##D##G##R##S##T(const jbi_vspan *c, const jbi_vbuf *b,             \
                                      const uint16_t *t, uint16_t *row, uint32_t *zrow,  \
                                      int y1x, int x, int n)                             \
    {                                                                                   \
        shade(c, b, t, row, zrow, y1x, x, n, D, G, R, S, T);                            \
    }
VARIANTS(SHADE_FN)

static int selector(const jbi_rec_draw *d, int depth)
{
    return SELECTOR(depth, (d->mode & JBI_RM_GOURAUD) != 0, (d->mode & JBI_RM_RAW) != 0,
                    (d->mode & JBI_RM_SEMI) != 0, (d->mode & JBI_RM_DITHER) != 0);
}

/* A switch rather than a table of functions, which would be relocated
   data. */
static jbi_vshade_fn shade_fn(const jbi_rec_draw *d)
{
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

/* The integer parts of attribute k at a block's pixels, from its values p
   at the first two. Scaled, they are held to its range, which holds the
   integer part of the value held to it, as the range is of whole units;
   at 1x they are in 0..255 as they are: the gradients' truncation moves
   them by under 3/8 from the vertices' range and the half added. */
static JBI_ALWAYS_INLINE jbi_v16 affine_block(const jbi_vspan *c, int k, jbi_v64 p,
                                              const int scaled)
{
    const jbi_vstep *s = &c->step[k];
    jbi_v64 q = jbi_v64_add(p, s->s2);

    if (!scaled)
        return jbi_v16_top32(p, q, jbi_v64_add(p, s->s4), jbi_v64_add(q, s->s4));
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

/*
 * Pixels [x, x1) of row y, the attributes a at the first. depth, gouraud,
 * raw, semi and dithered are the variant, literals as for the scalar loops.
 */
static JBI_ALWAYS_INLINE void affine(const jbi_vspan *c, int y, int x, int x1, const int64_t *a,
                                     uint32_t *zrow, const int depth, const int gouraud,
                                     const int raw, const int semi, const int dithered,
                                     const int scaled)
{
    uint16_t *row = c->dst + (size_t)y * (size_t)c->width;
    const jbi_v16 none = jbi_v16_set1(0);
    jbi_v64 pr, pg, pb, pu, pv;
    Dither dv;

    pr = pg = pb = pu = pv = jbi_v64_set1(0);
    if (gouraud) {
        pr = jbi_v64_add(jbi_v64_set1(a[0]), c->step[0].s01);
        pg = jbi_v64_add(jbi_v64_set1(a[1]), c->step[1].s01);
        pb = jbi_v64_add(jbi_v64_set1(a[2]), c->step[2].s01);
    }
    if (depth) {
        const int64_t n = scaled && depth == 15 ? c->scale : 1;

        pu = jbi_v64_add(jbi_v64_set1(jbi_w_mulw64(a[3], n)), c->step[3].s01);
        pv = jbi_v64_add(jbi_v64_set1(jbi_w_mulw64(a[4], n)), c->step[4].s01);
    }
    if (dithered)
        dither_row(&dv, scaled ? y / c->scale : y, x, scaled);
    for (;;) {
        int n = x1 - x, room = c->width - x;
        jbi_v16 texel = none, cr = c->flat[0], cg = c->flat[1], cb = c->flat[2], d = none;

        if (gouraud) {
            cr = affine_block(c, 0, pr, scaled);
            cg = affine_block(c, 1, pg, scaled);
            cb = affine_block(c, 2, pb, scaled);
        }
        if (depth) {
            jbi_v16 u = affine_block(c, 3, pu, scaled), v = affine_block(c, 4, pv, scaled);

            texel = scaled && depth == 15 ? subtexels8(c, u, v, n)
                                          : texels8(c, join_uv(u, v), n, depth);
        }
        if (dithered)
            d = dither_at(&dv, scaled ? c->dither_col + x : NULL, room, scaled);
        shade_block(c, row + x, n < 8 ? n : 8, room, zrow != NULL ? zrow + x : NULL, c->zw - x,
                    texel, cr, cg, cb, d, depth != 0, raw, semi, dithered);
        if (n <= 8)
            return;
        x += 8;
        if (gouraud) {
            pr = jbi_v64_add(pr, c->step[0].s8);
            pg = jbi_v64_add(pg, c->step[1].s8);
            pb = jbi_v64_add(pb, c->step[2].s8);
        }
        if (depth) {
            pu = jbi_v64_add(pu, c->step[3].s8);
            pv = jbi_v64_add(pv, c->step[4].s8);
        }
    }
}

#define TEXTURED(X, D, N)                                                     \
    X(D, 0, 0, 0, 0, N) X(D, 0, 0, 0, 1, N) X(D, 0, 0, 1, 0, N) X(D, 0, 0, 1, 1, N) \
    X(D, 0, 1, 0, 0, N) X(D, 0, 1, 1, 0, N)                                   \
    X(D, 1, 0, 0, 0, N) X(D, 1, 0, 0, 1, N) X(D, 1, 0, 1, 0, N) X(D, 1, 0, 1, 1, N)
#define AFFINE_VARIANTS(X, N)                                                 \
    X(0, 0, 0, 0, 0, N) X(0, 0, 0, 1, 0, N)                                   \
    X(0, 1, 0, 0, 0, N) X(0, 1, 0, 0, 1, N) X(0, 1, 0, 1, 0, N) X(0, 1, 0, 1, 1, N) \
    TEXTURED(X, 4, N) TEXTURED(X, 8, N) TEXTURED(X, 15, N)

#define AFFINE_FN(D, G, R, S, T, N)                                                     \
    static void affine_##N##_##D##_##G##R##S##T(const jbi_vspan *c, int y, int x, int x1, \
                                                const int64_t *a, uint32_t *zrow)        \
    {                                                                                   \
        affine(c, y, x, x1, a, zrow, D, G, R, S, T, N);                                 \
    }
AFFINE_VARIANTS(AFFINE_FN, 0)
AFFINE_VARIANTS(AFFINE_FN, 1)

static jbi_vaffine_fn affine_fn(const jbi_rec_draw *d, int n)
{
    switch (2 * selector(d, d->depth) + (n > 1)) {
#define AFFINE_CASE(D, G, R, S, T, N) \
    case 2 * SELECTOR(D, G, R, S, T) + N: return affine_##N##_##D##_##G##R##S##T;
        AFFINE_VARIANTS(AFFINE_CASE, 0)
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
    c->shade = shade_fn(d);
    c->affine = affine_fn(d, n);
    if (c->shade == NULL || c->affine == NULL)
        return 0;
    c->flat[0] = jbi_v16_set1(d->r);
    c->flat[1] = jbi_v16_set1(d->g);
    c->flat[2] = jbi_v16_set1(d->b);
    c->set_mask = jbi_v16_set1(d->set_mask);
    c->dst = dst;
    c->width = JBI_VRAM_W * n;
    c->scale = n;
    c->depth = d->depth;
    c->gouraud = (d->mode & JBI_RM_GOURAUD) != 0;
    c->semi_mode = d->semi_mode;
    c->check_mask = (d->mode & JBI_RM_CHECK_MASK) != 0;
    c->dither_col = dither_col;
    c->zw = zw;
    c->zval = zval;
    if (d->depth != 0) {
        c->tpx = (uint32_t)d->tpx;
        c->tpx_lanes = jbi_v16_set1(d->tpx);
        c->tpy = (uint32_t)d->tpy;
        c->and_u = d->and_x & 0xff;
        c->or_u = d->or_x & 0xff;
        c->and_v = d->and_y & 0xff;
        c->or_v = d->or_y & 0xff;
        c->inv = jbi_v16_set1((0xffff + n) / n);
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
/* Rectangles */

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
void jbi_vspan_rect(const jbi_vspan *c, const jbi_rect_rec *r, int y, uint16_t *line,
                    int *line_ty, uint32_t *zrow)
{
    const jbi_rec_draw *d = &r->d;
    int n = r->n, tx0 = (d->x0 - r->ox) / n, sx0 = d->x0 - r->ox - tx0 * n;
    int len = d->x1 - d->x0 + 1, texels = (sx0 + len + n - 1) / n;
    int ty = (y - r->oy) / n, sy = y - r->oy - ty * n, i, j;
    uint32_t u = (uint32_t)(r->u + tx0 * r->du), v = (uint32_t)(r->v + ty * r->dv);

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
    } else if (d->depth != 0 && ty != *line_ty) {
        uint16_t uv[JBI_VRAM_W + 8], one[JBI_VRAM_W + 8];

        rect_uv(uv, texels, u, r->du, v);
        if (n == 1) {
            fetch(c, uv, line, texels);
        } else {
            fetch(c, uv, one, texels);
            for (i = 0; i < texels; ++i) /* eight at once, n of them kept */
                jbi_v16_store(line + i * n, jbi_v16_set1(one[i]));
        }
        *line_ty = ty;
    }
    c->shade(c, NULL, line + sx0, c->dst + (size_t)y * (size_t)c->width, zrow, 0, d->x0, len);
}

#endif /* JBI_SIMD */
