/*
 * Per-primitive set-up shared by the passes: the record a pass draws a
 * primitive from, built from its jbi_prim (src/core/prim.h).
 *
 * A record holds every decision and start value the per-row and per-pixel
 * work needs, and nothing else: coverage (edges, the clip window), the
 * colour, dither, semi-transparency and mask choices, the texture source
 * and window, and the values with their steps (the console's 12-bit
 * gradients, the half-unit start, the ranges values are held to, and the
 * perspective form). The software backend draws from records
 * (src/soft/raster.c at 1x, raster_hires.c scaled); a GPU backend uploads
 * the same records and evaluates them per pixel, so both run one
 * specification. Records are flat, pointer-free, fixed-width integers
 * with an std430 layout (int64 fields 8-byte aligned, no padding the
 * compiler adds, sizes multiples of 8: setup.c checks every offset). The
 * palette in force is an index into the backend's palette pool, not a
 * pointer.
 *
 * The 1x pass and the scaled pass have their own records and builders: a
 * JBI_F_PERSP triangle is affine at 1x beside a scaled pass and
 * perspective-correct scaled, a flat or Gouraud decision depends on the
 * colours that pass draws with, and each pass's dithering has its own
 * switch. A builder returns 0, and its record is not used, when the pass
 * draws nothing of the primitive: drawn in the other pass only
 * (JBI_F_NO_1X, JBI_F_NO_SCALED), vertices too far apart (the console's
 * 1023 by 511 limits), zero area, or nothing inside the clip window.
 *
 * Every record but a fill's starts with jbi_rec_draw, whose bounds are the
 * pixels of the pass the primitive can write (inclusive, the clip window
 * included, so they also serve as its clip): a tiled backend bins by them.
 *
 * How a pixel is computed from a record
 * -------------------------------------
 *
 * Soft steps values along a row for speed; the closed forms below give
 * every pixel the same values exactly, so an invocation that owns a pixel
 * can compute it alone.
 *
 * Triangles at 1x (jbi_tri_rec). Row y in [y0, y1]: the edges are those
 * of the sorted vertices top, mid, bot, the long one top-bot and the short
 * one top-mid above mid's row, mid-bot from it; each gives the first
 * column at or right of it, ceil((a.x dy + (y - a.y)(b.x - a.x)) / dy)
 * with dy = b.y - a.y. With cross < 0 the long edge is the right one. The
 * row covers [max(xl, x0), min(xr, x1 + 1)). At covered pixel (x, y) each
 * interpolated attribute k (r, g, b where JBI_RM_GOURAUD, u, v where
 * textured and not JBI_RM_PERSP) is, in 32-bit fixed point,
 *
 *     start[k] + dx[k] (x - ax) + dy[k] (y - ay)
 *
 * exactly (int64), its integer part the value used; colours not
 * interpolated are the record's flat r, g, b.
 *
 * Triangles scaled (jbi_htri_rec). Rows and columns as at 1x on the 1/256
 * scaled-pixel grid: row y is taken at Y = 256 y, an edge's first column is
 * ceil((a.X dY + (256 y - a.Y)(b.X - a.X)) / (256 dY)), and the row covers
 * [max(xl, x0), min(xr, x1 + 1)). Attribute k at covered pixel (x, y) is
 * taken at the centre of the scaled pixel relative to its 1x pixel, the
 * offsets from vertex 0
 *
 *     dxq = 256 x + 128 - 128 n - ax,  dyq = 256 y + 128 - 128 n - ay
 *
 * (|dxq|, |dyq| < 2^23, so int32), and is
 *
 *     clamp(a0[k] 2^40 + 2^39 + 2^20 + floor((sx[k] dxq + sy[k] dyq) / 256),
 *           lo[k], hi[k])
 *
 * in 40-bit fixed point: 128-bit sx, sy and sums, through wide.h (mul32,
 * add, sar by 8, clamp64). Without JBI_RM_WIDE the value before the clamp
 * also fits 64 bits at every covered pixel, where it can be computed
 * modulo 2^64 instead (raster_hires.c, hvalue64).
 *
 * Perspective-correct triangles (JBI_RM_PERSP, either pass). Coverage as
 * above. A row's covered span [xl, xr) is cut every persp.span pixels from
 * xl; for the pixel x, its segment starts at x0 = xl + span floor((x - xl)
 * / span) and its end is e = x0 + span, or xr - 1 for the last segment
 * (x0 + span >= xr). With A and B the exact values at x0 and e (persp.h,
 * jbi_persp_rec_at; frac 32 at 1x, 40 scaled, bias 2^(frac - 16)), each
 * attribute is A + (x - x0) trunc((B - A) / (e - x0)), or A when e = x0;
 * u, v, and r, g, b when persp.count is 5 (else the flat colour).
 *
 * Every triangle then: texel (u, v) from the integer parts through the
 * texture window ((c & 0xff & and) | or), 4- and 8-bit indices into the
 * palette (the pool at clut, else VRAM at clut_x, clut_y), texel 0
 * transparent, modulation, dithering by the 1x pixel's (x & 3, y & 3) (at
 * scale n: x / n, y / n), semi-transparency, the mask check and set.
 *
 * Rectangles (jbi_rect_rec, both passes, n 1 at 1x). Pixel (x, y) in the
 * bounds is texel (u + du floor((x - ox) / n), v + dv floor((y - oy) / n)),
 * with sub-texel (x - ox) mod n (n - 1 less that for du < 0) and likewise
 * in y for 15-bit texels scaled.
 *
 * Lines at 1x (jbi_line_rec). Step i in [0, steps] draws (ax + sgn i,
 * ay + round(i dy / steps)) along x (x_major), else (ax + round(i dx /
 * steps), ay + sgn i), halves to the larger row along x and the smaller
 * column along y (raster.c, line_minor), with colour c[k] + i cs[k]. The
 * step of a pixel along the major axis is fixed by its major coordinate.
 *
 * Lines scaled (jbi_hline_rec). Major-axis pixel m in [ms, me] draws n
 * minor pixels from the nearest to the minor coordinate at fraction
 * (2 (m - ms) - (n - 1)) / (2 len) of the way (raster_hires.c, nearest),
 * with the 1x line's colour at that fraction (line_colour).
 *
 * Fills (jbi_fill_rec): every pixel of the rectangle, wrapping at the
 * VRAM's edges, is color.
 */
#ifndef JBI_RASTER_SETUP_H
#define JBI_RASTER_SETUP_H

#include <stdint.h>

#include "core/prim.h"
#include "raster/persp.h"
#include "raster/wide.h"

/* The passes' fixed point: 1x values have FRAC fractional bits, scaled
   ones HF; the console's gradients GFRAC. */
enum {
    JBI_REC_FRAC = 32,
    JBI_REC_HF = 40,
    JBI_REC_GFRAC = 12,
    JBI_REC_NO_CLUT = -1, /* jbi_rec_draw.clut: no cached palette, read VRAM */
};

/* jbi_rec_draw.mode */
enum {
    JBI_RM_GOURAUD = 1 << 0,    /* colours interpolated, else flat */
    JBI_RM_RAW = 1 << 1,        /* textured, texel colours unmodulated */
    JBI_RM_SEMI = 1 << 2,       /* semi-transparent */
    JBI_RM_DITHER = 1 << 3,     /* dithered */
    JBI_RM_CHECK_MASK = 1 << 4, /* pixels with bit 15 set are kept */
    JBI_RM_PERSP = 1 << 5,      /* perspective-correct (persp) */
    JBI_RM_WIDE = 1 << 6,       /* scaled triangle: values need 128 bits */
};

/* What every record but a fill's starts with. 88 bytes. */
typedef struct jbi_rec_draw {
    int32_t kind;           /* JBI_PRIM_* */
    int32_t mode;           /* JBI_RM_* */
    int32_t x0, y0, x1, y1; /* the pixels it can write, inclusive */
    int32_t depth;          /* texture depth: 0 untextured, 4, 8 or 15 */
    int32_t semi_mode;      /* 0..3 */
    int32_t set_mask;       /* 0 or 0x8000, or'ed into every pixel */
    int32_t r, g, b;        /* flat colour (rectangles: modulation) */
    int32_t tpx, tpy;       /* texture page */
    int32_t clut_x, clut_y; /* the CLUT in VRAM */
    uint32_t and_x, or_x, and_y, or_y; /* texture window */
    int32_t clut;           /* palette pool index, or JBI_REC_NO_CLUT */
    int32_t pad;
} jbi_rec_draw;

/* A triangle at 1x. 384 bytes. */
typedef struct jbi_tri_rec {
    jbi_rec_draw d;
    int64_t start[5]; /* r, g, b, u, v at vertex 0 plus half, FRAC bits */
    int64_t dx[5];    /* their gradients per pixel along x, FRAC bits */
    int64_t dy[5];    /* along y */
    int32_t ax, ay;   /* vertex 0 */
    int32_t tx, ty, mx, my, bx, by; /* vertices sorted by y: top, mid, bot */
    int32_t cross;    /* -1: mid is left of the long edge top-bot */
    int32_t pad;
    jbi_persp_rec persp; /* with JBI_RM_PERSP */
} jbi_tri_rec;

/* A triangle in the scaled pass. 528 bytes. Positions in 1/256 scaled
   pixels. */
typedef struct jbi_htri_rec {
    jbi_rec_draw d;
    jbi_w128 sx[5], sy[5]; /* steps of r, g, b, u, v per scaled pixel, HF */
    int64_t lo[5], hi[5];  /* the ranges values are held to, HF */
    int32_t ax, ay;
    int32_t tx, ty, mx, my, bx, by;
    int32_t cross;
    int32_t n;     /* the scale */
    int32_t a0[5]; /* vertex 0's r, g, b, u, v */
    int32_t pad;
    jbi_persp_rec persp;
} jbi_htri_rec;

/* A rectangle in either pass. 120 bytes. */
typedef struct jbi_rect_rec {
    jbi_rec_draw d;
    int32_t ox, oy;   /* its top-left pixel in the pass */
    int32_t u, v;     /* the texel there */
    int32_t du, dv;   /* +1 or (flipped) -1 a 1x pixel */
    int32_t n;        /* the scale, 1 at 1x */
    int32_t pad;
} jbi_rect_rec;

/* A line at 1x. 168 bytes. */
typedef struct jbi_line_rec {
    jbi_rec_draw d;
    int64_t c[3];  /* r, g, b at the first vertex plus half, FRAC bits */
    int64_t cs[3]; /* their steps per pixel step */
    int32_t ax, ay, dx, dy;
    int32_t steps;   /* pixels drawn less one */
    int32_t x_major; /* steps along x */
    int32_t sgn;     /* +1 or -1 along the major axis */
    int32_t pad;
} jbi_line_rec;

/* A line in the scaled pass. 168 bytes. Positions in 1/256 scaled
   pixels, the end points ordered along the major axis. */
typedef struct jbi_hline_rec {
    jbi_rec_draw d;
    int64_t g12[3];   /* colour steps per 1x step, GFRAC bits */
    int32_t p0[2], p1[2];
    int32_t major;    /* 0: along x */
    int32_t swapped;  /* p0 is the line's second vertex */
    int32_t ms, me;   /* major-axis pixels drawn */
    int32_t len;      /* me - ms - (n - 1) */
    int32_t n;
    int32_t steps;    /* the 1x line's */
    int32_t c0[3];    /* the first vertex's r, g, b */
} jbi_hline_rec;

/* A fill in either pass, in 1x pixels. 32 bytes. */
typedef struct jbi_fill_rec {
    int32_t kind;
    int32_t x, y, w, h; /* x + w and y + h may pass the edges: wrapped */
    int32_t color;
    int32_t n;
    int32_t pad;
} jbi_fill_rec;

/* A pass's options. */
typedef struct jbi_pass {
    int scale;      /* 1 for the 1x pass */
    int dither;     /* dithering on in this pass */
    int persp;      /* JBI_F_PERSP drawn perspective-correct (always scaled) */
    int persp_span; /* pixels between exact perspective values */
    const uint16_t *palettes; /* the palette pool jbi_tex_source.clut is in */
} jbi_pass;

int jbi_rec_tri(jbi_tri_rec *r, const jbi_prim *p, const jbi_pass *ps);
int jbi_rec_htri(jbi_htri_rec *r, const jbi_prim *p, const jbi_pass *ps);
int jbi_rec_rect(jbi_rect_rec *r, const jbi_prim *p, const jbi_pass *ps);
int jbi_rec_line(jbi_line_rec *r, const jbi_prim *p, const jbi_pass *ps);
int jbi_rec_hline(jbi_hline_rec *r, const jbi_prim *p, const jbi_pass *ps);
void jbi_rec_fill(jbi_fill_rec *r, const jbi_prim *p, const jbi_pass *ps);

/*
 * A scaled line's minor pixel (jbi_hline_rec): the one nearest to
 * c = a + (b - a) * num / den (1/256 scaled pixels, num clamped to
 * [0, den]), from the exact quotient: an exact half goes to the larger
 * pixel if half_up, else the smaller. |a|, |b| < 2^22 and den < 2^15, so
 * the products fit.
 */
static inline int jbi_line_nearest(int64_t a, int64_t b, int64_t num, int64_t den, int half_up)
{
    int64_t c; /* c * den */

    if (den <= 0 || num <= 0)
        num = 0, den = 1;
    else if (num > den)
        num = den;
    c = a * den + (b - a) * num;
    return half_up ? (int)jbi_w_floordiv64(c + 128 * den, 256 * den)
                   : (int)jbi_w_ceildiv64(c - 128 * den, 256 * den);
}

/* The texture source of a record, with the palette back as a pointer into
   the pool. */
static inline jbi_tex_source jbi_rec_tex(const jbi_rec_draw *d, const uint16_t *palettes)
{
    jbi_tex_source t;

    t.tpx = d->tpx;
    t.tpy = d->tpy;
    t.clut_x = d->clut_x;
    t.clut_y = d->clut_y;
    t.and_x = d->and_x;
    t.or_x = d->or_x;
    t.and_y = d->and_y;
    t.or_y = d->or_y;
    t.clut = d->clut != JBI_REC_NO_CLUT ? palettes + d->clut : (const uint16_t *)0;
    return t;
}

#endif
