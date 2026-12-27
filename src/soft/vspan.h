/*
 * Vector rows of triangles and rectangles for both
 * rasterisers (raster.c at 1x, raster_hires.c scaled), giving exactly what
 * their scalar loops do: those are the reference, and tests/soft_spans.c
 * compares the two. vspan.c has the how.
 */
#ifndef JBI_SOFT_VSPAN_H
#define JBI_SOFT_VSPAN_H

#include "raster/persp.h"
#include "raster/setup.h"
#include "soft/simd.h"

/* The scalar loops alone, for the tests that compile a rasteriser again
   (as the reference, or with a hook a pixel). */
#ifdef JBI_SPAN_SCALAR
#define JBI_VSPANS 0
#else
#define JBI_VSPANS JBI_SIMD
#endif

#if JBI_VSPANS
#define JBI_ZROW_RESOLVE(t, ...) jbi_vspan_zrow((t)->zr, &(t)->zp, &(t)->vz, __VA_ARGS__)
#else
#define JBI_ZROW_RESOLVE(t, ...) jbi_zrow_resolve((t)->zr, &(t)->zp, __VA_ARGS__)
#endif

#if JBI_SIMD

enum { JBI_VCHUNK = 256 }; /* pixels of a row worked on at once */

/* A row's pixels between the steps that make them, with room for a whole
   last block. */
typedef struct jbi_vbuf {
    uint16_t c[3][JBI_VCHUNK + 8];   /* r, g, b, 0..255 */
    uint16_t uv[JBI_VCHUNK + 8];     /* u, and v in the high byte */
    uint16_t texel[JBI_VCHUNK + 8];
} jbi_vbuf;

typedef struct jbi_vspan jbi_vspan;

/* Shades pixels [x, x + n) of a row (1x row y1x) from the texels t and the
   colours of b, and writes them and their depth zval at zrow (NULL: none). */
typedef void (*jbi_vshade_fn)(const jbi_vspan *c, const jbi_vbuf *b, const uint16_t *t,
                              uint16_t *row, uint32_t *zrow, int y1x, int x, int n);

/* Draws pixels [x, x1) of row y of an affine triangle with the attributes a
   at the first; zrow: the depth plane's row y, or NULL. */
typedef void (*jbi_vaffine_fn)(const jbi_vspan *c, int y, int x, int x1, const int64_t *a,
                               uint32_t *zrow);

/* Pixels [x0, x1) of row y of a perspective-correct triangle from its
   planes, pp->span a power of two from 2 (jbi_vspan_persp_ok). */
typedef void (*jbi_vpersp_fn)(const jbi_vspan *, const jbi_persp *, int, int, int, uint32_t *);

/* Steps from the first pixel of a block. The 16.16 rows hold four
   even offsets and the increments to the odd pixels and next block. */
typedef union jbi_vstep {
    struct {
        jbi_v64 s01, s2, s4, s8;
    };
    struct {
        jbi_v32 even, one, eight;
    };
} jbi_vstep;

/* What a primitive's rows share. */
struct jbi_vspan {
    union {
        jbi_vstep step[5]; /* affine: r, g, b, u, v */
        struct {
            uint64_t a[JBI_PERSP_ATTRS + 1], gx[JBI_PERSP_ATTRS + 1], gy[JBI_PERSP_ATTRS + 1];
            uint64_t zn; /* constant depth numerator, if shared */
            int32_t zlo, zhi, zfrac;
            int neutral; /* one lighting value per pixel for all three channels */
        } plane;           /* perspective: W, u, v, r, g, b */
    };
    jbi_v16 lo[5], hi[5];  /* affine, scaled: the ranges their integer parts are held to */
    jbi_v16 flat[3];       /* the colour when it is not interpolated */
    jbi_v16 and_uv, or_uv; /* the texture window, v in the high byte */
    jbi_v16 set_mask;
    jbi_v16 tpx_lanes;     /* tpx */
    jbi_v16 inv;           /* scaled: 2^16 over the scale, rounded up */
    jbi_vshade_fn shade;   /* rectangles and perspective triangles */
    jbi_vaffine_fn affine; /* affine triangles */
    jbi_vpersp_fn persp;
    uint16_t *dst;         /* the VRAM drawn to, */
    int width, scale;      /* its width, and scaled pixels to one of 1x */
    int depth, gouraud, semi_mode, check_mask;
    const uint16_t *page;  /* the texture page's row 0 in the 1x VRAM */
    const uint16_t *clut;
    uint32_t tpx, tpy, and_u, or_u, and_v, or_v;
    const uint8_t *dither_col; /* scaled: jbi_hires's */
    int zw;                    /* the depth plane's width */
    uint32_t zval;
    int replicated; /* 15-bit texture can be read from page at 1x */
    int compact;    /* prepare 16.16 steps for eight-pixel affine rows */
};

/*
 * Sets c up for record d, drawn to dst (scale n, 1024 n pixels wide). vram
 * is the 1x VRAM. Returns 0 where the scalar loops must draw it: a
 * primitive that may read texels or CLUT entries it writes itself, which
 * must see each pixel written before it reads the next, and a texture page
 * or CLUT the GPU's registers cannot name.
 */
int jbi_vspan_setup(jbi_vspan *c, const jbi_rec_draw *d, uint16_t *dst, int n,
                    const uint16_t *vram, const uint16_t *palettes, const uint8_t *dither_col,
                    int zw, uint32_t zval);

/* After vector setup, try drawing an entire affine triangle.
   Pass exactly one record, scaled only for JBI_RM_Q16. Pass a depth
   plane only when scaled. The caller resolves interpolated depths.
   On zero the ordinary row path must still draw the whole triangle. */
struct jbi_rows;
int jbi_vspan_triangle(jbi_vspan *c, const jbi_tri_rec *r, const jbi_htri_rec *h,
                       const struct jbi_rows *rows, uint32_t *zplane);

/* Attribute k's (r, g, b, u, v) step a pixel. */
void jbi_vspan_step(jbi_vspan *c, int k, int64_t step);

/* The integer parts attribute k is held to, scaled. */
void jbi_vspan_range(jbi_vspan *c, int k, int lo, int hi);

/* Expand rec for the best available row up to bits. Compact rows
   take their coefficients from c and just the limits, anchor, count
   and span from pp. A NULL rec selects full planes already in pp
   (synthetic rows in soft_spans). */
jbi_vpersp_fn jbi_vspan_persp_select(jbi_vspan *c, jbi_persp *pp,
                                      const jbi_persp_rec *rec, int bits);

/* Try a whole perspective triangle after selecting the vector row
   and setting up shared depth where possible. Pass exactly one record,
   as for jbi_vspan_triangle. */
int jbi_vspan_persp_triangle(const jbi_vspan *c, const jbi_persp *pp, const jbi_tri_rec *r,
                             const jbi_htri_rec *h, const struct jbi_rows *rows, uint32_t *zplane);

/* If the perspective row can also resolve depth, set it up to
   do so and return 1. Otherwise keep the separate depth pass. */
int jbi_vspan_share_depth(jbi_vspan *c, const jbi_depth_rec *z, const jbi_persp_rec *rec);

static inline int jbi_vspan_persp_ok(int span)
{
    return span >= 2 && (span & (span - 1)) == 0;
}

/* Draw the owned rows of rectangle r. line holds JBI_VLINE
   pixels when scaled, JBI_VRAM_W + 8 at 1x. */
enum { JBI_VLINE = JBI_VRAM_W * JBI_MAX_SCALE + 4 * JBI_MAX_SCALE };
void jbi_vspan_rect(const jbi_vspan *c, const jbi_rect_rec *r, const struct jbi_rows *rows,
                    uint16_t *line, uint32_t *zplane);

/* Denominator at (0, 0), its x/y steps and the leading 40 bits
   of the depth numerator. A zero numerator selects the wide plane. */
typedef struct jbi_vdepth {
    uint64_t plane[3], n;
    int shift;
} jbi_vdepth;

void jbi_vspan_zprepare(jbi_vdepth *v, const jbi_depth_rec *z, const jbi_persp *p);

/* jbi_zrow_resolve (raster.h). Pass NULL for synthetic planes
   without the bounds of a covered triangle (soft_spans). */
void jbi_vspan_zrow(const jbi_depth_rec *zr, const jbi_persp *zp, const jbi_vdepth *vdepth,
                    uint32_t *zrow, int zw, int y, int xl, int xr);

#endif /* JBI_SIMD */

#endif
