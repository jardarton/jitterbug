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
 * Soft steps values along a row for speed; the rules below give every
 * pixel the same result exactly, so an invocation that owns a pixel can
 * compute it alone. floor() and ceil() are of exact quotients (wide.h's
 * floordiv64 and ceildiv64), trunc() is C's division, ">> k" of a value
 * that can be negative means floor(value / 2^k), and every value written
 * is a 16-bit VRAM word. dither(x, y) is jbi_dither_matrix[y & 3][x & 3]
 * of the 1x pixel (at scale n, of (x / n, y / n)).
 *
 * Triangles at 1x (jbi_tri_rec). Row y in [y0, y1]: the edges are those
 * of the sorted vertices top (tx, ty), mid and bot, the long one top-bot
 * and the short one top-mid on rows y < my, mid-bot on the rest; each
 * gives the first column at or right of it, ceil((a.x dy + (y - a.y)
 * (b.x - a.x)) / dy) with dy = b.y - a.y (> 0 wherever an edge is used).
 * xl is the long edge's and xr the short one's, swapped when cross < 0.
 * The row covers [max(xl, x0), min(xr, x1 + 1)). At covered pixel (x, y)
 * each interpolated attribute k (r, g, b where JBI_RM_GOURAUD, u, v where
 * textured and not JBI_RM_PERSP) is, in 32-bit fixed point,
 *
 *     start[k] + dx[k] (x - ax) + dy[k] (y - ay)
 *
 * exactly (int64), and the value used is that >> 32; colours not
 * interpolated are the record's flat r, g, b.
 *
 * Triangles scaled (jbi_htri_rec). Rows and columns as at 1x on the 1/256
 * scaled-pixel grid: row y is taken at Y = 256 y, the short edge top-mid
 * serves rows with 256 y < my, an edge's first column is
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
 * modulo 2^64 instead (raster_hires.c, hvalue64). The value used is
 * that >> 40; 15-bit texels also use the fraction (below).
 *
 * Perspective-correct triangles (JBI_RM_PERSP, either pass). Coverage as
 * above. A row's covered span [xl, xr), after the bounds, is cut every
 * persp.span pixels from that xl (so a row clipped on the left starts its
 * segments at the clip); for the pixel x, its segment starts at
 * x0 = xl + span floor((x - xl) / span) and its end is e = x0 + span, or
 * xr - 1 for the last segment (x0 + span >= xr). With A and B the exact
 * values at (x0, y) and (e, y) (persp.h, jbi_persp_rec_at; frac 32 at 1x,
 * 40 scaled, bias 2^(frac - 16)), each attribute is
 * A + (x - x0) trunc((B - A) / (e - x0)), or A when e = x0, and is not
 * clamped again; u, v, and r, g, b when persp.count is 5 (else the flat
 * colour). The value used is that >> frac, and scaled 15-bit texels use
 * the fraction as below.
 *
 * Every triangle's pixel then, in this order:
 *   - mask: with JBI_RM_CHECK_MASK, a pixel whose bit 15 is set is kept;
 *   - texel (textured): u and v, the integer parts above, each taken as
 *     (c & 0xff & and) | or through the window. 4-bit: word w of row
 *     (tpy + v) & 511, column (tpx + (u >> 2)) & 1023, index
 *     (w >> 4 (u & 3)) & 15; 8-bit: column (tpx + (u >> 1)) & 1023, index
 *     (w >> 8 (u & 1)) & 255; the colour is entry index of the pool at clut,
 *     or with JBI_REC_NO_CLUT the 1x VRAM's word at row clut_y, column
 *     (clut_x + index) & 1023. Both from the 1x VRAM in either pass.
 *     15-bit at 1x: row (tpy + v) & 511, column (tpx + u) & 1023. 15-bit
 *     scaled: from the scaled VRAM, row ((tpy + v) & 511) n + sv, column
 *     ((tpx + u) & 1023) n + su, with the sub-texel su = floor(fract(U) n)
 *     = ((U & (2^40 - 1)) n) >> 40 of the unwindowed 40-bit value U, and
 *     sv likewise from V. Texel 0 is transparent: the pixel is kept;
 *   - colour, c the 8-bit colour (interpolated or flat) and t the texel's
 *     5-bit channel: raw (JBI_RM_RAW) t; with JBI_RM_DITHER
 *     clamp(((t c) >> 4) + dither(x, y), 0, 255) >> 3; else
 *     min((t c) >> 7, 31). Untextured: with JBI_RM_DITHER
 *     clamp(c + dither(x, y), 0, 255) >> 3, else c >> 3;
 *   - write: with JBI_RM_SEMI, and untextured or the texel's bit 15 set,
 *     the channels blend with the pixel's by semi_mode (soft/raster.h,
 *     jbi_blend); the word is the channels, the texel's bit 15 and
 *     set_mask.
 *
 * Rectangles (jbi_rect_rec, both passes, n 1 at 1x). Every pixel (x, y)
 * in the bounds, with tx = floor((x - ox) / n), sx = (x - ox) - n tx and
 * ty, sy likewise from y and oy (x - ox, y - oy >= 0 in the bounds), has
 * texel (u + du tx, v + dv ty) through the window as for triangles, and
 * at scale n a 15-bit texel's sub-texel (du > 0 ? sx : n - 1 - sx,
 * dv > 0 ? sy : n - 1 - sy); 4- and 8-bit ones from the 1x VRAM. Colour:
 * raw the texel; else min((t c) >> 7, 31) with c the record's r, g, b;
 * untextured c >> 3. Never dithered. Mask, transparency, semi-
 * transparency and the write as for triangles.
 *
 * Lines at 1x (jbi_line_rec). Step i in [0, steps]: along x (x_major,
 * where steps > 0) the pixel (ax + sgn i, ay + floor((2 i dy + steps) /
 * (2 steps))); along y with steps > 0 (ax + floor((2 i dx + steps - 1) /
 * (2 steps)), ay + sgn i); with steps 0, a one-pixel line, (ax, ay) alone.
 * So an exact half goes to the larger row along x and to the smaller
 * column along y. A pixel's step is fixed by its major coordinate,
 * i = sgn (x - ax) (or sgn (y - ay)), and it is drawn if i is in
 * [0, steps], its minor coordinate is the step's, and it is in the
 * bounds. Channel k is (c[k] + i cs[k]) >> 32; with JBI_RM_DITHER
 * clamp(that + dither(x, y), 0, 255) >> 3, else that >> 3. No texture;
 * mask, semi-transparency (whenever JBI_RM_SEMI) and the write as for
 * triangles.
 *
 * Lines scaled (jbi_hline_rec; minor = 1 - major). Major-axis pixel m in
 * [ms, me], with num = 2 (m - ms) - (n - 1) and den = 2 len: num' is num
 * clamped to [0, den] (0 if den is 0), and with c = p0[minor] den' +
 * (p1[minor] - p0[minor]) num' (den' = den, or 1 if den or num is 0 or
 * less), the first minor pixel is lo = floor((c + 128 den') / (256 den'))
 * along x (major 0: an exact half to the larger row) and
 * ceil((c - 128 den') / (256 den')) along y (the smaller column)
 * (jbi_line_nearest). The pixels (m, k) along x, (k, m) along y, for k in
 * [lo, lo + n) and in the bounds. The colour fraction is f = num, or
 * den - num' when swapped (the scaled line runs from the 1x line's last
 * vertex); channel k is (c0[k] 2^12 + 2^11 + (den > 0 && f > 0 ?
 * floor(g12[k] steps min(f, den) / den) : 0)) >> 12, then dithered by
 * dither(x, y) as at 1x. Mask, semi-transparency and the write as at 1x.
 *
 * Fills (jbi_fill_rec), in 1x pixels: rows (y + j) & 511 for j in [0, h)
 * and columns (x + i) & 1023 for i in [0, w); at scale n each such 1x
 * pixel's n by n block. Every pixel becomes color, with no mask check,
 * set or blend.
 *
 * Depth (depth.h), in the pass displayed only (1x at scale 1, else the
 * scaled one) and only into a backend's depth plane where there is one:
 * every pixel a record writes without blending (its word is written and
 * neither JBI_RM_SEMI blends it, for a textured one the texel's bit 15
 * set) gets, where its column is inside the plane's window, zbits with
 * JBI_RM_ZCONST, or with JBI_RM_ZINTERP the depth of its depth part
 * (jbi_rec_*_z): a triangle's from its row's exact values every
 * persp.span pixels from the row's covered xl, cut as perspective
 * attributes are above (whatever the window or the pixels kept), stepped
 * linearly between, a line's at its pixel's colour fraction (1x: step i
 * of steps; scaled: `from` of 2 len), each v as jbi_depth_bits(v, frac).
 * Pixels kept (mask, texel 0) and blended ones write none. A fill's
 * pixels get +INFINITY (JBI_DEPTH_FAR) whenever the backend has a plane.
 */
#ifndef JBI_RASTER_SETUP_H
#define JBI_RASTER_SETUP_H

#include <stdint.h>

#include "core/prim.h"
#include "raster/depth.h"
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
    JBI_RM_ZCONST = 1 << 7,     /* writes depth zbits (depth.h) */
    JBI_RM_ZINTERP = 1 << 8,    /* writes its depth record's (depth.h) */
    JBI_RM_Q16 = 1 << 9,        /* scaled affine gradients under 2^11 */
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
    uint32_t zbits;         /* with JBI_RM_ZCONST, the depth written */
} jbi_rec_draw;

/* A triangle at 1x. 384 bytes. Both passes keep the bounds and
   edges first: Vulkan packs affine planes directly after them. */
typedef struct jbi_tri_rec {
    jbi_rec_draw d;
    int32_t tx, ty, mx, my, bx, by; /* vertices sorted by y: top, mid, bot */
    int32_t cross;    /* -1: mid is left of the long edge top-bot */
    int32_t pad;
    int64_t start[5]; /* r, g, b, u, v at vertex 0 plus half, FRAC bits */
    int64_t dx[5];    /* their gradients per pixel along x, FRAC bits */
    int64_t dy[5];    /* along y */
    int32_t ax, ay;   /* vertex 0 */
    jbi_persp_rec persp; /* with JBI_RM_PERSP */
} jbi_tri_rec;

/* A triangle in the scaled pass. 528 bytes. Positions in 1/256 scaled
   pixels. */
typedef struct jbi_htri_rec {
    jbi_rec_draw d;
    int32_t tx, ty, mx, my, bx, by;
    int32_t cross;
    int32_t n;     /* the scale */
    jbi_w128 sx[5], sy[5]; /* steps of r, g, b, u, v per scaled pixel, HF */
    int64_t lo[5], hi[5];  /* the ranges values are held to, HF */
    int32_t ax, ay;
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
    const uint16_t *palettes; /* pool containing clut, or NULL to ignore the pointer */
} jbi_pass;

static inline int jbi_too_far(const jbi_vertex *a, const jbi_vertex *b)
{
    int dx = a->x - b->x, dy = a->y - b->y;
    return dx > 1023 || dx < -1023 || dy > 511 || dy < -511;
}

int jbi_rec_tri(jbi_tri_rec *r, const jbi_prim *p, const jbi_pass *ps);
/* Only the scaled bounds and edges, for jbi_htri_span in edge.h.
   Return the signed double area or zero if rejected. */
int64_t jbi_htri_shape(jbi_htri_rec *r, const jbi_prim *p, int n);
int jbi_rec_htri(jbi_htri_rec *r, const jbi_prim *p, const jbi_pass *ps);
/* As jbi_rec_htri for immediate drawing. Only the selected
   interpolation fields are defined. Use jbi_rec_htri when storing
   or comparing a complete record (soft/reuse.c). Pass zero for
   area to build from scratch. A nonzero area from jbi_htri_shape
   reuses its bounds and fields tx through n in r. */
int jbi_rec_htri_draw(jbi_htri_rec *r, const jbi_prim *p, const jbi_pass *ps, int64_t area);
int jbi_rec_rect(jbi_rect_rec *r, const jbi_prim *p, const jbi_pass *ps);
int jbi_rec_line(jbi_line_rec *r, const jbi_prim *p, const jbi_pass *ps);
int jbi_rec_hline(jbi_hline_rec *r, const jbi_prim *p, const jbi_pass *ps);
void jbi_rec_fill(jbi_fill_rec *r, const jbi_prim *p, const jbi_pass *ps);

/*
 * The depth a record with JBI_RM_ZINTERP writes (depth.h), built from the
 * same primitive and pass as the record: a triangle's (1x, scaled, the
 * positions its coverage takes) and a line's (1x: over its steps; scaled:
 * over its colour's fraction, 2 len). Each returns 0 where the record has
 * no JBI_RM_ZINTERP.
 */
int jbi_rec_tri_z(jbi_depth_rec *z, const jbi_tri_rec *r, const jbi_prim *p, const jbi_pass *ps);
int jbi_rec_htri_z(jbi_depth_rec *z, const jbi_htri_rec *r, const jbi_prim *p,
                   const jbi_pass *ps);
int jbi_rec_line_z(jbi_depth_line *z, const jbi_line_rec *r, const jbi_prim *p);
int jbi_rec_hline_z(jbi_depth_line *z, const jbi_hline_rec *r, const jbi_prim *p);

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
