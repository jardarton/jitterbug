/*
 * The software backend's rasterisers (raster.c at 1x, raster_hires.c
 * scaled) and what they share: the rows a worker owns, the targets they
 * draw into, blending and dithering. Each builds a primitive's record
 * (src/raster/setup.h) and draws from it; perspective-correct texturing is
 * src/raster/persp.h.
 *
 * Each rasteriser draws only the rows a worker owns (jbi_rows); every
 * row's values are computed from the primitive alone, so the result is the
 * same however the rows are shared out (soft.c).
 */
#ifndef JBI_SOFT_RASTER_H
#define JBI_SOFT_RASTER_H

#include <stdint.h>

#include "core/compiler.h"
#include "core/prim.h"
#include "raster/persp.h"
#include "raster/setup.h"

/*
 * The rows one rasterising worker owns: those whose band (row >> shift)
 * is `index` modulo `count`. count 1 owns every row.
 */
typedef struct jbi_rows {
    int shift, count, index;
} jbi_rows;

static inline int jbi_rows_owns(const jbi_rows *rs, int y)
{
    return rs->count == 1 || ((y >> rs->shift) % rs->count) == rs->index;
}

/* The first owned row at or after y (y >= 0). */
static inline int jbi_rows_next(const jbi_rows *rs, int y)
{
    int band, k;

    if (rs->count == 1)
        return y;
    band = y >> rs->shift;
    k = (rs->index - band % rs->count + rs->count) % rs->count;
    if (k == 0)
        return y;
    return (band + k) << rs->shift;
}

/* Does any of the rows [y0, y1] belong to rs? */
static inline int jbi_rows_touch(const jbi_rows *rs, int y0, int y1)
{
    if (y0 < 0)
        y0 = 0;
    if (y0 > y1 || rs->count == 1)
        return y0 <= y1;
    /* Count bands back from the last to the nearest one we own.
       This needs just one remainder and no conversion back to rows. */
    unsigned last = (unsigned)y1 >> rs->shift;
    unsigned back = (last + (unsigned)rs->count - (unsigned)rs->index) % (unsigned)rs->count;

    return back <= last - ((unsigned)y0 >> rs->shift);
}

/* The 1x pass's target and options. */
typedef struct jbi_target {
    uint16_t *vram;   /* 1024 x 512, row-major */
    int dither_off;   /* dithering off at 1x (jbi_config.dither 0 at scale 1) */
    int persp;        /* draw JBI_F_PERSP triangles perspective-correct: this
                         pass is the one displayed (no scaled VRAM) */
    int persp_span;   /* pixels between exact perspective values */
    const uint16_t *palettes; /* the palette pool (jbi_tex_source.clut) */
    /* Depth export (src/raster/depth.h): the depth plane when this pass is
       the one displayed and export is on, else NULL; zw pixels a row (the
       window's columns), 512 rows. */
    uint32_t *zplane;
    int zw;
} jbi_target;

/* The scaled pass's target and options. */
typedef struct jbi_hires {
    uint16_t *pix;    /* 1024N x 512N */
    int scale;        /* N */
    int width;        /* 1024N */
    int dither;       /* scaled dithering in this pass */
    const uint8_t *dither_col; /* (x / N) & 3 for every scaled column */
    const uint16_t *vram; /* the 1x VRAM: 4- and 8-bit texels, CLUTs */
    int persp_span;   /* pixels between exact perspective values */
    const uint16_t *palettes; /* the palette pool (jbi_tex_source.clut) */
    /* As jbi_target's: zw scaled pixels a row, 512N rows. */
    uint32_t *zplane;
    int zw;
    /* This triangle's direct texture is replicated in the scaled
       plane. Its 1x pixels are available and identical. */
    int replicated;
    /* This job's visible triangle rows [top, end) in scaled pixels.
       Zero end keeps the original clip. */
    int top, end;
} jbi_hires;

/* 1x pass (raster.c): exactly the console's rasterisation. */
void jbi_raster_prim(const jbi_prim *p, const jbi_rows *rows, const jbi_target *t);
/* Scaled pass (raster_hires.c). */
void jbi_raster_prim_hires(const jbi_prim *p, const jbi_rows *rows, const jbi_hires *h);

/* Shared pixel helpers. */
static inline uint32_t jbi_blend(uint32_t back, int r, int g, int b, int mode)
{
    int br = back & 31, bg = (back >> 5) & 31, bb = (back >> 10) & 31;

    switch (mode) {
    case 0:
        r = (br + r) >> 1;
        g = (bg + g) >> 1;
        b = (bb + b) >> 1;
        break;
    case 1:
        r = br + r > 31 ? 31 : br + r;
        g = bg + g > 31 ? 31 : bg + g;
        b = bb + b > 31 ? 31 : bb + b;
        break;
    case 2:
        r = br - r < 0 ? 0 : br - r;
        g = bg - g < 0 ? 0 : bg - g;
        b = bb - b < 0 ? 0 : bb - b;
        break;
    default:
        r = br + (r >> 2) > 31 ? 31 : br + (r >> 2);
        g = bg + (g >> 2) > 31 ? 31 : bg + (g >> 2);
        b = bb + (b >> 2) > 31 ? 31 : bb + (b >> 2);
        break;
    }
    return (uint32_t)r | (uint32_t)g << 5 | (uint32_t)b << 10;
}

extern const signed char jbi_dither_matrix[4][4];

/*
 * Depth written by a span (raster.c, raster_hires.c): a span function
 * writes zval at each pixel it writes without blending, in [0, zw) of the
 * row zrow (NULL: none). A triangle whose depth is interpolated writes
 * JBI_ZMARK, which no depth is (it is a NaN), and its row is finished by
 * jbi_zrow_resolve: every marked pixel given its depth.
 */
#define JBI_ZMARK 0xffffffffu

/*
 * n / d truncated toward zero, as C divides, for d > 0: by a shift where d
 * is a power of two, as a perspective-correct row's pieces are but its
 * last (persp_span, hpersp_span), since a 64-bit division costs tens of
 * cycles. A negative n is negated first, so no negative value is shifted.
 */
static inline int64_t jbi_tdiv_steps(int64_t n, int d)
{
    if ((d & (d - 1)) == 0) {
        int s = jbi_ctz32((uint32_t)d);

        return n >= 0 ? (int64_t)((uint64_t)n >> s) : -(int64_t)(((uint64_t)0 - (uint64_t)n) >> s);
    }
    return n / d;
}

/*
 * Row y's pixels [xl, xr) of a triangle's depth: its planes zp (the depth
 * record's W, jbi_depth_plane), and every marked pixel of zrow below zw
 * given v 2^-frac, the exact v every zp->span pixels from xl and steps
 * between (depth.h). The row is cut so whatever zw is: only the writes
 * stop at zw. Not inlined into each span variant (a copy a file).
 */

static inline void jbi_zrow_resolve(const jbi_depth_rec *zr, const jbi_persp *zp,
                                    uint32_t *zrow, int zw, int y, int xl, int xr)
{
    /* Full-sized, though only W (k = 0) is used: the plane helpers loop
       to the record's count, which compilers cannot see is 0. */
    jbi_i128 row[JBI_PERSP_ATTRS + 1], pt[JBI_PERSP_ATTRS + 1], end[JBI_PERSP_ATTRS + 1];
    int64_t a, b;
    int x0, x1, e, x, len = zp->span;

    if (xl >= zw)
        return;
    jbi_persp_row(zp, y, row);
    jbi_persp_point(zp, row, xl, pt);
    a = jbi_depth_eval(zr, pt[0]);
    for (x0 = xl; x0 < xr && x0 < zw; x0 = x1) {
        int64_t step = 0;

        x1 = xr - x0 > len ? x0 + len : xr;
        e = x1 < xr ? x1 : xr - 1;
        if (e > x0) {
            if (x1 < xr) {
                jbi_persp_step(zp, pt);
                b = jbi_depth_eval(zr, pt[0]);
            } else {
                jbi_persp_point(zp, row, e, end);
                b = jbi_depth_eval(zr, end[0]);
            }
            step = jbi_tdiv_steps(b - a, e - x0);
        } else {
            b = a;
        }
        if (zr->frac >= JBI_DEPTH_FAST_LO && zr->frac <= JBI_DEPTH_FAST_HI) {
            for (x = x0; x < x1 && x < zw; ++x)
                if (zrow[x] == JBI_ZMARK)
                    zrow[x] = jbi_depth_bits_fast((uint32_t)(a + (x - x0) * step), zr->frac);
        } else {
            for (x = x0; x < x1 && x < zw; ++x)
                if (zrow[x] == JBI_ZMARK)
                    zrow[x] = jbi_depth_bits((uint64_t)(a + (x - x0) * step), zr->frac);
        }
        a = b;
    }
}

#endif
