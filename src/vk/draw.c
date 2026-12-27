/*
 * The Vulkan backend's queue of primitives and how it is drawn (vk.c,
 * "Drawing"): the records of the primitives it draws (fills, triangles,
 * lines and rectangles, untextured and textured, src/raster/setup.h), one
 * for each pass a primitive is drawn in (the 1x pass, and above 1x the
 * scaled pass, "The scaled pass" below), the 32x32-pixel 1x tiles each
 * may write and those its primitive reads (the hazards), and the
 * dispatches of draw.comp that draw them, binned on the CPU into the
 * finer squares of their planes they may write ("Bins"), or one
 * primitive alone, drawn serially.
 */
#include <assert.h>
#include <stddef.h>
#include <string.h>

#include "core/compiler.h"
#include "raster/q16.h"
#include "raster/visibility.h"
#include "vk/vk_state.h"

enum {
    TRI_WORDS = sizeof(jbi_tri_rec) / 4,
    /* Up to the affine planes, then five origins, x and y steps
       and, scaled, five pairs of limits. */
    TRI_HEAD = offsetof(jbi_tri_rec, start) / 4,
    AFFINE_WORDS = TRI_HEAD + 3 * 5,
    REPLICATED_15 = 16, /* REC_DEPTH for a 15-bit upload sampled at 1x */
    HTRI_HEAD = 36, /* draw state, three 64-bit edge pairs, my and cross */
    HAFFINE_WORDS = HTRI_HEAD + 5 * 5,
    HWIDE_WORDS = HTRI_HEAD + (offsetof(jbi_htri_rec, persp) - offsetof(jbi_htri_rec, sx)) / 4,
    /* count, span, five attributes and the narrow flag. */
    PERSP_NARROW = 7,
    PERSP_HEAD = 8,
    FILL_WORDS = sizeof(jbi_fill_rec) / 4,
    LINE_WORDS = sizeof(jbi_line_rec) / 4,
    RECT_WORDS = sizeof(jbi_rect_rec) / 4,
    HTRI_WORDS = sizeof(jbi_htri_rec) / 4,
    HLINE_WORDS = sizeof(jbi_hline_rec) / 4,
    /* Depth export's parts after a record with JBI_RM_ZINTERP (setup.h):
       a triangle's, a line's. */
    ZD_SHIFT = 16, /* triangle depth offset in the high half of mode */
    ZD_N = 0,
    ZD_LO = 2,
    ZD_HI = 3,
    ZD_FRAC = 4,
    ZD_C = 5,
    ZD_SHARE = 6,
    ZD_W = 7,
    ZTRI_WORDS = ZD_W + 12, /* at most one wide plane */
    ZLINE_WORDS = sizeof(jbi_depth_line) / 4,
    /* A dispatch's bin headers: the bin, the first of its entries in
       the record lists, and how many. */
    HEAD_WORDS = 3,
    /* The most one primitive's records take: a triangle's in both passes,
       and with depth export on their depth parts too (the queue's room is
       made for those only while it is on: jbi_vk_queue_depth). */
    PASS_WORDS = HTRI_HEAD + PERSP_HEAD + 6 * 12,
    PRIM_WORDS = TRI_WORDS + HTRI_WORDS,
    PRIM_WORDS_Z = PRIM_WORDS + 2 * ZTRI_WORDS,
    /* rec_flags: the record is the scaled pass's; it is drawn serially. */
    REC_SCALED = 1,
    REC_SERIAL = 2,
    REC_COVER = 4, /* 1x record with a possible replacement in pending() */
};

/* draw.comp reads the records by these word offsets and kinds; and its
   depth parts (depth.glsl, draw.comp's "Depth") after them. */
_Static_assert(LINE_WORDS == 42 && HLINE_WORDS == 42, "draw.comp: LINE_Z");
_Static_assert(offsetof(jbi_rec_draw, zbits) == 21 * 4, "draw.comp: REC_ZBITS");
_Static_assert(offsetof(jbi_depth_line, n) == 0 && offsetof(jbi_depth_line, za) == 2 * 4 &&
                   offsetof(jbi_depth_line, zb) == 3 * 4 && offsetof(jbi_depth_line, den) == 4 * 4 &&
                   offsetof(jbi_depth_line, lo) == 5 * 4 && offsetof(jbi_depth_line, hi) == 6 * 4 &&
                   offsetof(jbi_depth_line, frac) == 7 * 4 && offsetof(jbi_depth_line, c) == 8 * 4,
               "draw.comp: ZL_*");
_Static_assert(JBI_RM_ZCONST == 128 && JBI_RM_ZINTERP == 256, "draw.comp: RM_ZCONST, RM_ZINTERP");
#define WORD(T, m, w) _Static_assert(offsetof(T, m) == (w) * 4, "draw.comp: " #T "." #m)
WORD(jbi_fill_rec, kind, 0);
WORD(jbi_fill_rec, x, 1);
WORD(jbi_fill_rec, y, 2);
WORD(jbi_fill_rec, w, 3);
WORD(jbi_fill_rec, h, 4);
WORD(jbi_fill_rec, color, 5);
WORD(jbi_tri_rec, d.kind, 0);
WORD(jbi_tri_rec, d.mode, 1);
WORD(jbi_tri_rec, d.x0, 2);
WORD(jbi_tri_rec, d.y0, 3);
WORD(jbi_tri_rec, d.x1, 4);
WORD(jbi_tri_rec, d.y1, 5);
WORD(jbi_tri_rec, d.depth, 6);
WORD(jbi_tri_rec, d.semi_mode, 7);
WORD(jbi_tri_rec, d.set_mask, 8);
WORD(jbi_tri_rec, d.r, 9);
WORD(jbi_tri_rec, d.g, 10);
WORD(jbi_tri_rec, d.b, 11);
/* texture.glsl's REC_* */
WORD(jbi_tri_rec, d.tpx, 12);
WORD(jbi_tri_rec, d.tpy, 13);
WORD(jbi_tri_rec, d.clut_x, 14);
WORD(jbi_tri_rec, d.clut_y, 15);
WORD(jbi_tri_rec, d.and_x, 16);
WORD(jbi_tri_rec, d.or_x, 17);
WORD(jbi_tri_rec, d.and_y, 18);
WORD(jbi_tri_rec, d.or_y, 19);
WORD(jbi_tri_rec, d.clut, 20);
WORD(jbi_tri_rec, tx, 22);
WORD(jbi_tri_rec, ty, 23);
WORD(jbi_tri_rec, mx, 24);
WORD(jbi_tri_rec, my, 25);
WORD(jbi_tri_rec, bx, 26);
WORD(jbi_tri_rec, by, 27);
WORD(jbi_tri_rec, cross, 28);
WORD(jbi_tri_rec, start, 30);
WORD(jbi_tri_rec, dx, 40);
WORD(jbi_tri_rec, dy, 50);
WORD(jbi_tri_rec, ax, 60);
WORD(jbi_tri_rec, ay, 61);
WORD(jbi_line_rec, c, 22);
WORD(jbi_line_rec, cs, 28);
WORD(jbi_line_rec, ax, 34);
WORD(jbi_line_rec, ay, 35);
WORD(jbi_line_rec, dx, 36);
WORD(jbi_line_rec, dy, 37);
WORD(jbi_line_rec, steps, 38);
WORD(jbi_line_rec, x_major, 39);
WORD(jbi_line_rec, sgn, 40);
/* rect_line.glsl's (its draw state as the triangle's) */
WORD(jbi_rect_rec, d.depth, 6);
WORD(jbi_rect_rec, d.clut, 20);
WORD(jbi_rect_rec, ox, 22);
WORD(jbi_rect_rec, oy, 23);
WORD(jbi_rect_rec, u, 24);
WORD(jbi_rect_rec, v, 25);
WORD(jbi_rect_rec, du, 26);
WORD(jbi_rect_rec, dv, 27);
/* The perspective fields packed by store_planes and read by
   draw.comp. The original field offsets also serve tests/vk_persp.comp. */
_Static_assert(TRI_HEAD + PERSP_HEAD + 6 * 9 <= TRI_WORDS &&
                   HTRI_HEAD + PERSP_HEAD + 6 * 12 <= HTRI_WORDS && HWIDE_WORDS <= HTRI_WORDS,
               "packed planes fit the original records");
WORD(jbi_tri_rec, persp, 62);
WORD(jbi_persp_rec, zeta, 0);
WORD(jbi_persp_rec, d0, 6);
WORD(jbi_persp_rec, ddx, 12);
WORD(jbi_persp_rec, ddy, 18);
WORD(jbi_persp_rec, xa, 24);
WORD(jbi_persp_rec, ya, 25);
WORD(jbi_persp_rec, count, 26);
WORD(jbi_persp_rec, span, 27);
WORD(jbi_persp_rec, attr, 28);
WORD(jbi_persp_rec, pad, 33);
_Static_assert(JBI_PRIM_TRI == 0 && JBI_PRIM_RECT == 1 && JBI_PRIM_LINE == 2 &&
                   JBI_PRIM_FILL == 3,
               "draw.comp: the kinds");
_Static_assert(JBI_RM_GOURAUD == 1 && JBI_RM_RAW == 2 && JBI_RM_SEMI == 4 && JBI_RM_DITHER == 8 &&
                   JBI_RM_CHECK_MASK == 16 && JBI_RM_PERSP == 32 && JBI_RM_Q16 == 512,
               "draw.comp: the mode bits");
_Static_assert(JBI_REC_NO_CLUT < 0, "texture.glsl: no palette is a negative slot");
_Static_assert(JBI_PERSP_ATTRS == 5, "persp.glsl: u, v, r, g, b");
_Static_assert(sizeof(jbi_tri_rec) % 4 == 0 && sizeof(jbi_fill_rec) % 4 == 0 &&
                   sizeof(jbi_line_rec) % 4 == 0 && sizeof(jbi_rect_rec) % 4 == 0,
               "whole words");
/* scaled.glsl's (its draw state as the triangle's) */
WORD(jbi_htri_rec, tx, 22);
WORD(jbi_htri_rec, ty, 23);
WORD(jbi_htri_rec, mx, 24);
WORD(jbi_htri_rec, my, 25);
WORD(jbi_htri_rec, bx, 26);
WORD(jbi_htri_rec, by, 27);
WORD(jbi_htri_rec, cross, 28);
WORD(jbi_htri_rec, n, 29);
/* The wide affine fields move together after the packed edges. */
#define HWORD(m, w) WORD(jbi_htri_rec, m, (w) + TRI_HEAD - HTRI_HEAD)
HWORD(sx, 36);
HWORD(sy, 56);
HWORD(lo, 76);
HWORD(hi, 86);
HWORD(ax, 96);
HWORD(ay, 97);
HWORD(a0, 98);
#undef HWORD
WORD(jbi_htri_rec, persp, 98);
WORD(jbi_rect_rec, n, 28);
WORD(jbi_hline_rec, g12, 22);
WORD(jbi_hline_rec, p0, 28);
WORD(jbi_hline_rec, p1, 30);
WORD(jbi_hline_rec, major, 32);
WORD(jbi_hline_rec, swapped, 33);
WORD(jbi_hline_rec, ms, 34);
WORD(jbi_hline_rec, me, 35);
WORD(jbi_hline_rec, len, 36);
WORD(jbi_hline_rec, n, 37);
WORD(jbi_hline_rec, steps, 38);
WORD(jbi_hline_rec, c0, 39);
#undef WORD
_Static_assert(sizeof(jbi_w128) == 16 && offsetof(jbi_w128, lo) == 0, "scaled.glsl: jbi_w128");
_Static_assert(sizeof(jbi_htri_rec) % 4 == 0 && sizeof(jbi_hline_rec) % 4 == 0, "whole words");
/* The queue holds JBI_VK_QUEUE_MAX primitives' records, each pass's at
   most the largest of that pass. */
_Static_assert(sizeof(jbi_line_rec) <= sizeof(jbi_tri_rec) &&
                   sizeof(jbi_rect_rec) <= sizeof(jbi_tri_rec) &&
                   sizeof(jbi_fill_rec) <= sizeof(jbi_tri_rec),
               "a triangle's record is the largest at 1x");
_Static_assert(sizeof(jbi_hline_rec) <= sizeof(jbi_htri_rec) &&
                   sizeof(jbi_rect_rec) <= sizeof(jbi_htri_rec) &&
                   sizeof(jbi_fill_rec) <= sizeof(jbi_htri_rec),
               "a triangle's record is the largest scaled");
_Static_assert(TRI_WORDS < 32768 && HTRI_WORDS < 32768, "the depth offset fits above mode");
_Static_assert(ZLINE_WORDS <= ZTRI_WORDS, "a line's depth part fits the same bound");
_Static_assert(JBI_VK_RECS == 2 * JBI_VK_QUEUE_MAX, "a record a pass");

/* ------------------------------------------------------------------------ */
/* Bins */

/*
 * The tiled dispatches draw bins, squares of the pass's plane 1 << shift
 * pixels a side, not the 1x tiles: at 8x a tile is 256 x 256 scaled
 * pixels, and a record listed for it is evaluated by every one of them
 * though it may cover few (in heavy at 8x records were visited per pixel
 * about 38 times as often as pixels were covered). Each bin's
 * invocations evaluate only the records whose blocks hold it
 * (rec_blocks); everything hazard-related still counts tiles. A bin is a
 * few workgroups of 256 or 512 pixels (draw.comp, 32 invocations of
 * eight or sixteen pixels each). Its shift is 5 to 7.
 *
 * Both passes have bins of 32 pixels of their plane at every scale: the
 * 1x pass the 1x tiles themselves, the scaled pass 32 x 32 scaled pixels
 * (4 x 4 1x pixels at 8x, 16 x 16 at 2x), which its invocations find by
 * shifts whatever the scale. On the integrated Radeon (jb-bench at 2x,
 * 3x, 4x and 8x, heavy, fill and first-light, options off and on) 32 x
 * 32 was the fastest of the shapes measured (16 x 64 to 128 x 32), or
 * within 3% of it, on every row but first-light at 8x with options off
 * (64 x 32 a tenth faster there); 64 x 32 cost heavy at 8x a tenth with
 * options off and a seventh on, 128 x 16 a half. 16 x 16 at up to 4x is
 * a little faster still than 32 x 32 at 2x with options on, and up to a
 * tenth slower with them off.
 */
enum {
    GROUP_PIXELS_SHIFT = 8, /* 32 invocations of eight pixels */
    BIN_SHIFT_1X = 5,
    BIN_SHIFT_SCALED = 5,
    /* The most bins of each pass's plane. */
    BINS_1X = (JBI_VRAM_W >> BIN_SHIFT_1X) * (JBI_VRAM_H >> BIN_SHIFT_1X),
    BINS_SCALED = (JBI_VRAM_W * JBI_MAX_SCALE >> BIN_SHIFT_SCALED) *
                  (JBI_VRAM_H * JBI_MAX_SCALE >> BIN_SHIFT_SCALED),
    /* The entries a chunk's records have, all staged, and those of one
       record more, at most a plane's bins: bin_ents (draw_run). */
    BIN_ENTS = JBI_VK_CHUNK / 4 + JBI_VK_BINS,
};
_Static_assert(BIN_SHIFT_1X >= 5 && BIN_SHIFT_1X <= 7 && BIN_SHIFT_SCALED >= 5 &&
                   BIN_SHIFT_SCALED <= 7,
               "draw.comp: a bin holds whole workgroups");
_Static_assert((JBI_VRAM_W >> BIN_SHIFT_1X) <= JBI_VK_BIN_COLS &&
                   (JBI_VRAM_W * JBI_MAX_SCALE >> BIN_SHIFT_SCALED) <= JBI_VK_BIN_COLS &&
                   (JBI_VRAM_H * JBI_MAX_SCALE >> BIN_SHIFT_SCALED) <= JBI_VK_BIN_ROWS,
               "a plane's bins fit jbi_vk_bins");
_Static_assert(JBI_VK_BINS <= 32768,
               "a bin's id fits bin_used and bin_ents, and a pass's bins are a dispatch's "
               "workgroups: loader.c checks maxComputeWorkGroupCount[0]");
/* One primitive's records alone, on every bin of both passes, always fit
   a dispatch. */
_Static_assert((PRIM_WORDS_Z + (BINS_1X + BINS_SCALED) * (HEAD_WORDS + 1)) * 4 <= JBI_VK_CHUNK,
               "a dispatch holds any one primitive");
_Static_assert(JBI_VK_CHUNK <= JBI_VK_STAGING, "a dispatch fits a batch's staging");
_Static_assert(JBI_VK_CHUNK <= 4u << 18, "draw.comp: a record offset fits 18 bits");

void jbi_vk_bins_init(jbi_vk_bins *b, int n, int shift)
{
    memset(b, 0, sizeof *b);
    b->n = n;
    b->shift = shift;
    b->y0 = JBI_VK_BIN_ROWS;
    b->y1 = -1;
}

int jbi_vk_bin_shift(int n)
{
    return n == 1 ? BIN_SHIFT_1X : BIN_SHIFT_SCALED;
}

int jbi_vk_queue_alloc(jbi_vk *s)
{
    s->recs = jbi_calloc(&s->alloc, JBI_VK_QUEUE_MAX, (size_t)PRIM_WORDS * 4);
    s->recs_z = 0;
    s->rec_at = jbi_calloc(&s->alloc, JBI_VK_RECS + 1, sizeof *s->rec_at);
    s->rec_tiles = jbi_calloc(&s->alloc, JBI_VK_RECS, sizeof *s->rec_tiles);
    s->rec_flags = jbi_calloc(&s->alloc, JBI_VK_RECS, sizeof *s->rec_flags);
    s->bin_count = jbi_calloc(&s->alloc, 2 * JBI_VK_BINS, sizeof *s->bin_count);
    s->bin_used = jbi_calloc(&s->alloc, 2 * JBI_VK_BINS, sizeof *s->bin_used);
    s->bin_ents = jbi_calloc(&s->alloc, BIN_ENTS, sizeof *s->bin_ents);
    s->bin_ent_at = jbi_calloc(&s->alloc, JBI_VK_RECS + 1, sizeof *s->bin_ent_at);
    s->bins = jbi_calloc(&s->alloc, 1, sizeof *s->bins);
    s->nrecs = 0;
    s->released = 0;
    s->bin_nused[0] = s->bin_nused[1] = 0;
    if (s->bins != NULL)
        jbi_vk_bins_init(s->bins, 1, BIN_SHIFT_1X);
    return s->recs != NULL && s->rec_at != NULL && s->rec_tiles != NULL &&
                   s->rec_flags != NULL && s->bin_count != NULL && s->bin_used != NULL &&
                   s->bin_ents != NULL && s->bin_ent_at != NULL && s->bins != NULL
               ? JBI_VK_OK
               : JBI_VK_NO_MEMORY;
}

int jbi_vk_queue_depth(jbi_vk *s, int on)
{
    uint32_t *recs;

    if (s->recs_z == (on != 0))
        return JBI_VK_OK;
    recs = jbi_calloc(&s->alloc, JBI_VK_QUEUE_MAX, (size_t)(on ? PRIM_WORDS_Z : PRIM_WORDS) * 4);
    if (recs == NULL)
        return on ? JBI_VK_NO_MEMORY : JBI_VK_OK;
    jbi_free(&s->alloc, s->recs);
    s->recs = recs;
    s->recs_z = on != 0;
    return JBI_VK_OK;
}

void jbi_vk_queue_free(jbi_vk *s)
{
    jbi_free(&s->alloc, s->recs);
    jbi_free(&s->alloc, s->rec_at);
    jbi_free(&s->alloc, s->rec_tiles);
    jbi_free(&s->alloc, s->rec_flags);
    jbi_free(&s->alloc, s->bin_count);
    jbi_free(&s->alloc, s->bin_used);
    jbi_free(&s->alloc, s->bin_ents);
    jbi_free(&s->alloc, s->bin_ent_at);
    jbi_free(&s->alloc, s->bins);
    s->recs = NULL;
    s->rec_at = NULL;
    s->rec_tiles = NULL;
    s->rec_flags = NULL;
    s->bin_count = NULL;
    s->bin_used = NULL;
    s->bin_ents = NULL;
    s->bin_ent_at = NULL;
    s->bins = NULL;
}

int jbi_vk_draws(const jbi_prim *p)
{
    /* Every kind, in both passes. */
    return p->kind == JBI_PRIM_FILL || p->kind == JBI_PRIM_LINE || p->kind == JBI_PRIM_TRI ||
           p->kind == JBI_PRIM_RECT;
}

/* ------------------------------------------------------------------------ */
/* Blocks: the tiles and the bins a record may write */

/*
 * A record is counted in two grids of square blocks of its pass's plane
 * (the 1x plane, or the scaled plane at scale n, whose pixel (x, y) lies
 * in 1x pixel (x / n, y / n)): the 1x tiles (src/raster/policy.h), 32 n
 * of its pixels a side, which every hazard counts (the policy's, and
 * jbi_vk_queue_add's), and the bins its tiled dispatches draw ("Bins"
 * above), 1 << shift a side, which only say which pixels' invocations
 * evaluate it. Both must hold every pixel it can write. The functions
 * below find a record's blocks of any side, from the extremes of what it
 * writes over each block row or column, so each argument holds whatever
 * the side. A block missing is a pixel bug; an extra block only costs
 * time.
 */
typedef struct blocks {
    int side;          /* a block's side, in the pass's pixels */
    jbi_tiles *tiles;  /* the 1x tiles (side 32 n), or */
    jbi_vk_bins *bins; /* bins (side 1 << bins->shift) */
} blocks;

/* Bins bx0..bx1 of rows by0..by1 marked. */
static void bins_set(jbi_vk_bins *b, int bx0, int by0, int bx1, int by1)
{
    for (int r = by0; r <= by1; ++r)
        for (int w = bx0 >> 5; w <= bx1 >> 5; ++w) {
            int lo = w == bx0 >> 5 ? bx0 & 31 : 0, hi = w == bx1 >> 5 ? bx1 & 31 : 31;

            b->row[r][w] |= (~0u << lo) & (~0u >> (31 - hi));
        }
    b->y0 = by0 < b->y0 ? by0 : b->y0;
    b->y1 = by1 > b->y1 ? by1 : b->y1;
}

/* Marks the blocks holding pixels x0..x1 of rows y0..y1 of the pass's
   plane (x0 <= x1, y0 <= y1, all in the plane). */
static void blocks_mark(const blocks *o, int x0, int y0, int x1, int y1)
{
    int bx0 = x0 / o->side, by0 = y0 / o->side, bx1 = x1 / o->side, by1 = y1 / o->side;

    if (o->tiles != NULL)
        jbi_tiles_mark(o->tiles, bx0 << JBI_TILE_SHIFT, by0 << JBI_TILE_SHIFT,
                       (bx1 - bx0 + 1) << JBI_TILE_SHIFT, (by1 - by0 + 1) << JBI_TILE_SHIFT);
    else
        bins_set(o->bins, bx0, by0, bx1, by1);
}

/* A fill's, in 1x pixels that may wrap at the VRAM edges (as
   jbi_tiles_mark takes them), in the pass at scale n: each 1x pixel's
   n x n pixels of the pass. Nothing for an empty one. */
static void blocks_fill(const blocks *o, int n, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0)
        return;
    if (w >= JBI_VRAM_W)
        x = 0, w = JBI_VRAM_W;
    if (h >= JBI_VRAM_H)
        y = 0, h = JBI_VRAM_H;
    x &= JBI_VRAM_W - 1;
    y &= JBI_VRAM_H - 1;
    if (x + w > JBI_VRAM_W) {
        blocks_fill(o, n, 0, y, x + w - JBI_VRAM_W, h);
        w = JBI_VRAM_W - x;
    }
    if (y + h > JBI_VRAM_H) {
        blocks_fill(o, n, x, 0, w, y + h - JBI_VRAM_H);
        h = JBI_VRAM_H - y;
    }
    blocks_mark(o, x * n, y * n, (x + w) * n - 1, (y + h) * n - 1);
}

static int floor_div(int n, int d) /* d > 0 */
{
    int q = n / d;

    return (n % d != 0 && n < 0) ? q - 1 : q;
}

/* The biased intercept at y = 0 and the slope in the pass's units
   (raster/edge.h). At a row on this edge, start + step y gives
   the same value as ax times the unit plus (y - ay) times the
   step and the ceiling bias. Only that sum needs to fit. The
   intercept and intermediate products wrap modulo 2^64. */
typedef struct {
    uint64_t start;
    int64_t step;
} edge;

static inline edge make_edge(int ax, int ay, int64_t step, int scaled)
{
    edge e;
    int bits = scaled ? JBI_HEDGE_BITS : JBI_EDGE_BITS;

    e.step = step;
    e.start = ((uint64_t)ax << bits) + ((uint64_t)1 << (bits + (scaled ? 8 : 0))) - 1 -
              (uint64_t)e.step * (uint64_t)ay;
    return e;
}

/* A triangle's clipped span of blocks on one known row. Its tile
   columns are in 0..31 and never wrap. Bins are powers of two. */
static void mark_span(const blocks *o, int row, int lo, int hi, int scaled)
{
    if (o->tiles != NULL) {
        int first = scaled ? lo / o->side : lo >> JBI_TILE_SHIFT;
        int last = scaled ? hi / o->side : hi >> JBI_TILE_SHIFT;

        o->tiles->row[row] |= (~0u << first) & (~0u >> (31 - last));
    } else {
        int shift = o->bins->shift;

        bins_set(o->bins, lo >> shift, row, hi >> shift, row);
    }
}

/* The least (greatest for right) column of this edge on rows
   first..last. Its column is the ceiling of a linear function of y,
   so the sign of its slope tells which end to evaluate. */
static JBI_ALWAYS_INLINE int extreme_x(edge e, int first, int last, int right, int scaled)
{
    int y = ((e.step >= 0) == right) ? last : first;
    uint64_t v = e.start + (uint64_t)e.step * ((uint32_t)y << (scaled ? 8 : 0));

    return (int)jbi_w_sar64(jbi_w_from_u64(v), scaled ? JBI_HEDGE_BITS + 8 : JBI_EDGE_BITS);
}

/*
 * The blocks each block row of a triangle can reach, in either pass.
 * Over rows ya..yb the least left end and greatest right end bound all
 * the spans. The long edge serves the whole interval. The short edge
 * top-mid serves rows strictly before ym (ceil(my / 256) in the scaled
 * pass), mid-bot the rest. Only the block row straddling ym can need
 * both short edges. vk_backend checks this against every row, both for
 * tiles and for bins of every side. With out, list the scaled dispatch's
 * bins instead of marking blocks. As each is listed at most once,
 * JBI_VK_BINS entries suffice (draw_run).
 */
static JBI_ALWAYS_INLINE uint32_t tri_blocks(const jbi_rec_draw *d, edge tb, edge tm, edge mb,
                                              int my, int cross, int scaled, const blocks *o,
                                              uint16_t *out)
{
    int side = o->side, right = cross < 0;
    int ym = scaled ? (int)jbi_w_ceildiv64(my, 256) : my;
    int end = d->y1 / side;
    uint32_t count = 0;

    for (int row = d->y0 / side; row <= end; ++row) {
        int ya = row * side, yb = ya + side - 1;
        int a, b, lo, hi;

        ya = ya < d->y0 ? d->y0 : ya;
        yb = yb > d->y1 ? d->y1 : yb;
        a = extreme_x(tb, ya, yb, right, scaled);
        if (ya >= ym) {
            b = extreme_x(mb, ya, yb, !right, scaled);
        } else {
            b = extreme_x(tm, ya, yb < ym ? yb : ym - 1, !right, scaled);
            if (yb >= ym) {
                int c = extreme_x(mb, ym, yb, !right, scaled);

                if (right ? c < b : c > b)
                    b = c;
            }
        }
        lo = right ? b : a;
        hi = right ? a : b;
        lo = lo < d->x0 ? d->x0 : lo;
        hi = hi > d->x1 + 1 ? d->x1 + 1 : hi;
        if (lo >= hi)
            continue;
        if (out != NULL) {
            /* One uninterrupted range of bins per row. Emit their ids
               directly, in the same order as scanning the bitmap. */
            int last = (hi - 1) >> BIN_SHIFT_SCALED;

            for (int x = lo >> BIN_SHIFT_SCALED; x <= last; ++x)
                out[count++] = (uint16_t)(row << 8 | x);
        } else {
            mark_span(o, row, lo, hi - 1, scaled);
        }
    }
    return count;
}

/* A 1x triangle's bins are the tiles found here. When queueing,
   replace the vertices in place with the same edges used to find
   those tiles. Only the sum start + y step at a covered row must
   fit in signed 32 bits. Its high bits include the ceiling bias. */
static void store_edge(uint32_t *out, edge e)
{
    out[0] = (uint32_t)e.start;
    out[1] = (uint32_t)e.step;
}

static JBI_ALWAYS_INLINE void tri1_blocks(const uint32_t *rec, const blocks *o, uint32_t *packed)
{
    jbi_tri_rec t;
    edge tb, tm, mb;

    _Static_assert((int)BIN_SHIFT_1X == (int)JBI_TILE_SHIFT, "1x bins use the saved tiles");
    _Static_assert(JBI_EDGE_BITS == 18, "draw.comp edge precision");
    memcpy(&t, rec, TRI_HEAD * 4);
    tb = make_edge(t.tx, t.ty, jbi_edge_step(t.bx - t.tx, t.by - t.ty), 0);
    tm = make_edge(t.tx, t.ty, jbi_edge_step(t.mx - t.tx, t.my - t.ty), 0);
    mb = make_edge(t.mx, t.my, jbi_edge_step(t.bx - t.mx, t.by - t.my), 0);
    if (packed != NULL) {
        store_edge(packed + 22, tb);
        store_edge(packed + 24, tm);
        store_edge(packed + 26, mb);
        packed[29] = (uint32_t)t.my;
    }
    tri_blocks(&t.d, tb, tm, mb, t.my, t.cross, 0, o, NULL);
}

/* When marking tiles, calculate the edges once and save them for
   the dispatch bin list (out) and the shader. The coverage tests
   also mark tiles and bins directly from unpacked records. */
static JBI_ALWAYS_INLINE uint32_t htri_blocks(const uint32_t *rec, const blocks *o,
                                              uint16_t *out, uint32_t *packed,
                                              const jbi_hedges *saved)
{
    jbi_htri_rec t;
    edge edges[3];

    _Static_assert(sizeof(edge) == 16 && HTRI_HEAD == 36, "scaled.glsl packed edges");
    _Static_assert(JBI_HEDGE_BITS == 38, "scaled.glsl edge precision");
    if (out != NULL) {
        memcpy(&t.d, rec, sizeof t.d);
        memcpy(edges, rec + 22, sizeof edges);
        memcpy(&t.my, rec + 34, 4);
        memcpy(&t.cross, rec + 35, 4);
    } else {
        memcpy(&t, rec, TRI_HEAD * 4);
        jbi_hedges steps = saved ? *saved : jbi_htri_edges(&t);

        edges[0] = make_edge(t.tx, t.ty, steps.tb, 1);
        edges[1] = make_edge(t.tx, t.ty, steps.tm, 1);
        edges[2] = make_edge(t.mx, t.my, steps.mb, 1);
        if (packed != NULL) {
            memcpy(packed + 22, edges, sizeof edges);
            packed[34] = (uint32_t)t.my;
            packed[35] = (uint32_t)t.cross;
        }
    }
    if (o == NULL) /* only packing edges */
        return 0;
    return tri_blocks(&t.d, edges[0], edges[1], edges[2], t.my, t.cross, 1, o, out);
}

/* The minor offset at step i (num = i d), as setup.h and the software
   backend (src/soft/raster.c, line_minor) round it: steps > 0. */
static int line_minor(int num, int steps, int half_up)
{
    return floor_div(2 * num + steps - (half_up ? 0 : 1), 2 * steps);
}

/* The minor coordinate of the line's pixel at major coordinate m (in the
   record's bounds along the major axis, so its step is in [0, steps]). */
static int line_at(const jbi_line_rec *l, int m)
{
    if (l->steps == 0)
        return l->x_major ? l->ay : l->ax;
    if (l->x_major)
        return l->ay + line_minor(l->sgn * (m - l->ax) * l->dy, l->steps, 1);
    return l->ax + line_minor(l->sgn * (m - l->ay) * l->dx, l->steps, 0);
}

/*
 * Exactly the blocks holding a pixel the line draws. A line has one pixel
 * per major coordinate (x along x, y along y) in [ax, ax + sgn steps],
 * and its minor coordinate moves monotonically and by at most one a step
 * (|minor difference| <= steps). So for each block column (block row
 * along y) the line crosses within the record's bounds, its pixels there
 * take every minor coordinate between those at the first and the last
 * major coordinate in it; the pixels drawn, those of them inside the
 * bounds' minor range, take every coordinate of that range's overlap,
 * and the blocks marked are those of the overlap, no more and no fewer,
 * whatever the side (vk_backend checks both against every pixel of many
 * lines).
 */
static void line_blocks(const jbi_line_rec *l, const blocks *o)
{
    int side = o->side;
    int lo0 = l->x_major ? l->d.x0 : l->d.y0, hi0 = l->x_major ? l->d.x1 : l->d.y1;
    int mlo = l->x_major ? l->d.y0 : l->d.x0, mhi = l->x_major ? l->d.y1 : l->d.x1;

    for (int t = lo0 / side; t <= hi0 / side; ++t) {
        int a = t * side, b = a + side - 1, ma, mb, lo, hi;

        a = a < lo0 ? lo0 : a;
        b = b > hi0 ? hi0 : b;
        ma = line_at(l, a);
        mb = line_at(l, b);
        lo = ma < mb ? ma : mb;
        hi = ma > mb ? ma : mb;
        lo = lo < mlo ? mlo : lo;
        hi = hi > mhi ? mhi : hi;
        if (lo > hi)
            continue;
        if (l->x_major)
            blocks_mark(o, a, lo, b, hi);
        else
            blocks_mark(o, lo, a, hi, b);
    }
}

/*
 * The scaled pass (setup.h: jbi_htri_rec, jbi_rect_rec at scale n,
 * jbi_hline_rec) draws into the scaled plane: its records' blocks are
 * those of the scaled pixels they may write, a 1x tile of it the 32 n by
 * 32 n scaled pixels of 32 x 32 1x ones.
 */

/* A scaled line's first minor pixel at major pixel m (setup.h,
   jbi_hline_rec; raster_hires.c, draw_hline). */
static int hline_lo(const jbi_hline_rec *l, int m)
{
    int64_t num = 2 * (int64_t)(m - l->ms) - (l->n - 1), den = 2 * (int64_t)l->len;
    int minor = l->major ^ 1;

    return jbi_line_nearest(l->p0[minor], l->p1[minor], num, den, l->major == 0);
}

/*
 * A scaled line draws, at each major pixel m in [ms, me], the n minor
 * pixels from hline_lo(m), which is monotonic in m (the nearest pixel to
 * a point moving along the line). So over the major pixels a block
 * column (block row along y) holds within the bounds, its minor pixels
 * lie between the least and the greatest of hline_lo at the first and
 * the last of them, plus n - 1: the blocks marked are those of that
 * range within the bounds' minor range (vk_backend checks every pixel of
 * many lines at every scale against them, tiles and bins).
 */
static void hline_blocks(const jbi_hline_rec *l, const blocks *o)
{
    int n = l->n, side = o->side;
    int lo0 = l->major == 0 ? l->d.x0 : l->d.y0, hi0 = l->major == 0 ? l->d.x1 : l->d.y1;
    int mlo = l->major == 0 ? l->d.y0 : l->d.x0, mhi = l->major == 0 ? l->d.y1 : l->d.x1;

    for (int t = lo0 / side; t <= hi0 / side; ++t) {
        int a = t * side, b = a + side - 1, ma, mb, lo, hi;

        a = a < lo0 ? lo0 : a;
        b = b > hi0 ? hi0 : b;
        ma = hline_lo(l, a);
        mb = hline_lo(l, b);
        lo = ma < mb ? ma : mb;
        hi = (ma > mb ? ma : mb) + n - 1;
        lo = lo < mlo ? mlo : lo;
        hi = hi > mhi ? mhi : hi;
        if (lo > hi)
            continue;
        if (l->major == 0)
            blocks_mark(o, a, lo, b, hi);
        else
            blocks_mark(o, lo, a, hi, b);
    }
}

/*
 * The blocks of the record at rec, of the pass at scale n (1: the 1x
 * pass's kinds, else the scaled pass's): a fill's rectangle, wrapping
 * (in either pass, its 1x pixels' pixels of the pass); a rectangle's
 * bounds, every pixel of which it may write (a textured one keeps texel
 * 0's pixels, but the bounds still hold them); triangles and lines above.
 */
static void rec_blocks(const uint32_t *rec, int n, const blocks *o)
{
    if (rec[0] == JBI_PRIM_FILL) {
        jbi_fill_rec f;

        memcpy(&f, rec, sizeof f);
        blocks_fill(o, n, f.x, f.y, f.w, f.h);
    } else if (rec[0] == JBI_PRIM_RECT) {
        jbi_rect_rec r;

        memcpy(&r, rec, sizeof r);
        blocks_mark(o, r.d.x0, r.d.y0, r.d.x1, r.d.y1);
    } else if (rec[0] == JBI_PRIM_LINE && n == 1) {
        jbi_line_rec l;

        memcpy(&l, rec, sizeof l);
        line_blocks(&l, o);
    } else if (rec[0] == JBI_PRIM_LINE) {
        jbi_hline_rec l;

        memcpy(&l, rec, sizeof l);
        hline_blocks(&l, o);
    } else if (n == 1) {
        tri1_blocks(rec, o, NULL);
    } else {
        htri_blocks(rec, o, NULL, NULL, NULL);
    }
}

void jbi_vk_rec_tiles(const void *rec, int n, jbi_tiles *out)
{
    blocks o = {n << JBI_TILE_SHIFT, out, NULL};

    rec_blocks(rec, n, &o);
}

void jbi_vk_rec_bins(const void *rec, jbi_vk_bins *out)
{
    blocks o = {1 << out->shift, NULL, out};

    rec_blocks(rec, out->n, &o);
}

/* ------------------------------------------------------------------------ */
/* The queue */

/* A line's record at `at`; its words, 0 if it draws nothing. */
static uint32_t add_line(uint32_t *at, const jbi_prim *p, const jbi_pass *ps)
{
    jbi_line_rec r;
    jbi_depth_line z;

    if (!jbi_rec_line(&r, p, ps))
        return 0;
    memcpy(at, &r, sizeof r);
    if (!jbi_rec_line_z(&z, &r, p))
        return LINE_WORDS;
    memcpy(at + LINE_WORDS, &z, sizeof z);
    return LINE_WORDS + ZLINE_WORDS;
}

/* A rectangle's, at either scale. A textured one's palette is the pool
   slot `slot`, as a triangle's (record_1x). */
static uint32_t add_rect(uint32_t *at, const jbi_prim *p, const jbi_pass *ps, int slot)
{
    jbi_rect_rec r;

    if (!jbi_rec_rect(&r, p, ps))
        return 0;
    if (r.d.depth != 0)
        r.d.clut = slot >= 0 ? slot : JBI_REC_NO_CLUT;
    memcpy(at, &r, sizeof r);
    return RECT_WORDS;
}

static void tiles_add(jbi_tiles *to, const jbi_tiles *t)
{
    for (int r = 0; r < JBI_TILE_ROWS; ++r)
        to->row[r] |= t->row[r];
}

/*
 * The passes' options, the software backend's for the same configuration
 * (src/soft/soft.c, soft_configure). The 1x pass: at 1x dithered unless
 * dithering is off and perspective where there is any; beside a scaled
 * pass always dithered (where the primitive is) and affine. The scaled
 * pass: dithered only where dithering is on, perspective where there is
 * any, with the configuration's spans.
 */
static void pass_1x(const jbi_vk *s, jbi_pass *ps)
{
    memset(ps, 0, sizeof *ps);
    ps->scale = 1;
    ps->dither = s->scale > 1 || s->dither != 0;
    ps->persp = s->scale == 1;
    ps->persp_span = s->persp_span_1x;
    ps->palettes = NULL; /* the palette is the slot, set in the record */
}

static void pass_scaled(const jbi_vk *s, jbi_pass *ps)
{
    memset(ps, 0, sizeof *ps);
    ps->scale = s->scale;
    ps->dither = s->dither > 0;
    ps->persp = 1;
    ps->persp_span = s->persp_span;
    ps->palettes = NULL;
}

/* Anchor at (0, 0) so both multipliers on the device are unsigned
   coordinates. All terms fit (persp.h). At 1x the coordinates are
   whole pixels. Every D_i and its steps contain a factor 256^2.
   With it removed, at a covered pixel W < 2^20 * 2^62 (the doubled
   area times the largest depth product), N <= 255 W. The low 96 bits
   suffice. Depth export's W, with smaller products, fits too. */
static JBI_ALWAYS_INLINE void store_plane(uint32_t *dst, const jbi_persp *pp, int k, int scaled)
{
    jbi_i128 a = jbi_w_sub(pp->a[k], jbi_w_mul32(pp->gx[k], pp->xa));
    jbi_i128 c = jbi_w_sub(a, jbi_w_mul32(pp->gy[k], pp->ya));
    jbi_w128 plane[3] = {jbi_w_words(c), jbi_w_words(pp->gx[k]), jbi_w_words(pp->gy[k])};

    if (scaled) {
        memcpy(dst, plane, sizeof plane);
    } else {
        for (int i = 0; i < 3; ++i) {
            jbi_w128 v = jbi_w2_shr(plane[i], 16);
            memcpy(dst + 3 * i, &v, 12);
        }
    }
}

/* After the edges, keep the count, span and attributes of the
   perspective record, then a word for PERSP_NARROW. Pack just the
   planes used, W first. A narrow plane always takes six words. */
static uint32_t store_planes(uint32_t *rec, const jbi_persp_rec *pr, int scaled)
{
    jbi_persp pp;
    int narrow = jbi_persp_fits64(pr);
    uint32_t head = scaled ? HTRI_HEAD : TRI_HEAD;
    uint32_t words = head + PERSP_HEAD;

    rec[head] = (uint32_t)pr->count;
    rec[head + 1] = (uint32_t)pr->span;
    memcpy(rec + head + 2, pr->attr, sizeof pr->attr);
    rec[head + PERSP_NARROW] = (uint32_t)narrow;
    if (narrow) {
        jbi_persp_weights64 w;

        jbi_persp_weights(&w, pr, -pr->xa, -pr->ya);
        for (int k = 0; k <= pr->count; ++k) {
            uint64_t v[3];

            jbi_persp_plane64(v, v + 1, v + 2, &w, pr, k);
            memcpy(rec + words, v, sizeof v);
            words += 6;
        }
        return words;
    }
    jbi_persp_planes(&pp, pr);
    for (int k = 0; k <= pp.count; ++k) {
        store_plane(rec + words, &pp, k, scaled);
        words += scaled ? 12 : 9;
    }
    return words;
}

/* At a covered pixel depth needs the leading 40 bits of its
   constant numerator (depth.h), with its shift adjusted. When a
   perspective record has the same edges and its W times 2^k is
   depth's W, the shader can take both from one normalisation.
   Store k + 1 then. Otherwise append depth's own plane, including
   where the pipeline disables sharing. Tag it -1 for two words
   per coefficient or zero for the general form. */
static uint32_t store_depth(const jbi_vk *s, uint32_t *rec, uint32_t words,
                            const jbi_depth_rec *z, const jbi_persp_rec *persp, int scaled)
{
    jbi_i128 n = jbi_w_value(z->n);
    int shift = jbi_w_bitlen(n) - 40;
    uint64_t top = shift >= 0 ? jbi_w_shr_lo(n, shift) : jbi_w_lo(n) << -shift;
    uint32_t *dst = rec + words;
    int share = 0, drop;
    jbi_persp pp;
    uint64_t plane[3];

    rec[1] |= words << ZD_SHIFT;
    if (persp != NULL && !s->no_depth_share && jbi_vk_can_share_depth(&s->dev, scaled))
        share = 1 + jbi_depth_share_shift(z, persp);
    memcpy(dst + ZD_N, &top, sizeof top);
    dst[ZD_LO] = (uint32_t)z->lo;
    dst[ZD_HI] = (uint32_t)z->hi;
    dst[ZD_FRAC] = (uint32_t)z->frac;
    dst[ZD_C] = (uint32_t)(z->c - shift);
    dst[ZD_SHARE] = (uint32_t)share;
    if (share)
        return words + ZD_W;
    jbi_depth_plane(&pp, z);
    if (jbi_depth_plane64(z, &pp, plane, &drop)) {
        memcpy(dst + ZD_W, plane, sizeof plane);
        dst[ZD_SHARE] = UINT32_MAX;
        dst[ZD_C] = (uint32_t)(z->c - shift + drop);
        return words + ZD_W + 6;
    }
    store_plane(dst + ZD_W, &pp, 0, scaled);
    return words + ZD_W + (scaled ? 12 : 9);
}

/* Append any depth part immediately after the packed planes. */
static uint32_t store_tri(uint32_t *rec, const jbi_tri_rec *r)
{
    if (r->d.mode & JBI_RM_PERSP) {
        memcpy(rec, r, TRI_HEAD * 4);
        return store_planes(rec, &r->persp, 0);
    } else {
        memcpy(rec, r, TRI_HEAD * 4);
        jbi_tri_q16(rec + TRI_HEAD, r);
        return AFFINE_WORDS;
    }
}

/*
 * p's 1x record into rec (TRI_WORDS words at most, and ZTRI_WORDS more for
 * its depth part where it has one: setup.h, JBI_RM_ZINTERP). slot is the pool slot
 * of its palette, the policy's (QUEUE, ALONE, DRAW), or -1 for none: the
 * record names it (jbi_rec_draw.clut) where the software backend's names
 * its place in its own pool. Returns the record's words, 0 if it draws
 * nothing at 1x (setup.h).
 */
static uint32_t record_1x(const jbi_vk *s, const jbi_prim *p, int slot, uint32_t *rec)
{
    jbi_pass ps;

    pass_1x(s, &ps);
    if (p->kind == JBI_PRIM_FILL) {
        jbi_fill_rec f;

        jbi_rec_fill(&f, p, &ps);
        memcpy(rec, &f, sizeof f);
        return FILL_WORDS;
    }
    if (p->kind == JBI_PRIM_LINE) /* never textured: it reads nothing */
        return add_line(rec, p, &ps);
    if (p->kind == JBI_PRIM_RECT)
        return add_rect(rec, p, &ps, slot);
    if (jbi_vk_draws(p)) {
        jbi_tri_rec r;
        jbi_depth_rec z;

        if (!jbi_rec_tri(&r, p, &ps))
            return 0;
        if (r.d.depth != 0)
            r.d.clut = slot >= 0 ? slot : JBI_REC_NO_CLUT;
        /* no depth part, so no depths: the shader would read one past
         * the record (a set-up that failed above fails here first) */
        if (!jbi_rec_tri_z(&z, &r, p, &ps)) {
            r.d.mode &= ~JBI_RM_ZINTERP;
            return store_tri(rec, &r);
        }
        return store_depth(s, rec, store_tri(rec, &r), &z,
                           r.d.mode & JBI_RM_PERSP ? &r.persp : NULL, 0);
    }
    return 0;
}

/* Scaled units throughout. Clamping the high half-word to the
   scaled integer limits gives floor(n times the clamped value),
   including a 15-bit texture's sub-texel (scaled.glsl). */
static int store_affine(uint32_t *out, const jbi_htri_rec *r)
{
    uint32_t n = (uint32_t)r->n;
    int first = r->d.mode & JBI_RM_GOURAUD ? 0 : 3;
    int end = r->d.depth ? 5 : 3;

    /* The shader evaluates all five lanes before selecting flat
       colours or discarding untextured coordinates. */
    if (first != 0 || end != 5)
        memset(out, 0, (HAFFINE_WORDS - HTRI_HEAD) * sizeof *out);
    for (int k = first; k < end; ++k) {
        if (!jbi_htri_q16(out, r, k, 1))
            return 0;
        out[k + 15] = (uint32_t)((uint64_t)r->lo[k] * n >> 40);
        out[k + 20] = (uint32_t)((uint64_t)r->hi[k] * n >> 40);
    }
    return 1;
}

static uint32_t store_htri(uint32_t *rec, const jbi_htri_rec *r, int force_wide)
{
    memcpy(rec, r, TRI_HEAD * 4);
    if (r->d.mode & JBI_RM_PERSP)
        return store_planes(rec, &r->persp, 1);
    if ((r->d.mode & JBI_RM_Q16) && !force_wide && store_affine(rec + HTRI_HEAD, r))
        return HAFFINE_WORDS;
    /* The steps through a0 and its pad, without the unused perspective record. */
    memcpy(rec + HTRI_HEAD, (const uint8_t *)r + offsetof(jbi_htri_rec, sx),
           (HWIDE_WORDS - HTRI_HEAD) * 4);
    rec[1] &= ~(uint32_t)JBI_RM_Q16;
    return HWIDE_WORDS;
}

/* In a scaled-only queue the two tile maps reserved per primitive
   are unused. Borrow them as bytes between the backwards visibility
   walk and forward packing. The checked record offsets above give
   the four bounds at word 2 and the sorted vertices through n at 22. */
enum {
    SHAPE_BOUNDS = offsetof(jbi_rec_draw, x0),
    SHAPE_VERTICES = offsetof(jbi_htri_rec, tx)
};

typedef struct {
    jbi_hedges steps;
    int64_t area;
    int32_t bounds[4], vertices[8];
} saved_shape;

_Static_assert(JBI_VK_QUEUE_MAX * sizeof(saved_shape) <= JBI_VK_RECS * sizeof(jbi_tiles),
               "the tile maps hold the scaled shapes");

static inline unsigned char *shape_at(jbi_vk *s, int i)
{
    return (unsigned char *)s->rec_tiles + (size_t)i * sizeof(saved_shape);
}

/* The same in the scaled pass, above 1x. */
static JBI_ALWAYS_INLINE uint32_t record_scaled(const jbi_vk *s, const jbi_prim *p, int slot,
                                                uint32_t *rec, const saved_shape *shape)
{
    jbi_pass ps;

    pass_scaled(s, &ps);
    if (p->kind == JBI_PRIM_FILL) {
        jbi_fill_rec f;

        jbi_rec_fill(&f, p, &ps);
        memcpy(rec, &f, sizeof f);
        return FILL_WORDS;
    }
    if (p->kind == JBI_PRIM_LINE) {
        jbi_hline_rec r;
        jbi_depth_line z;

        if (!jbi_rec_hline(&r, p, &ps))
            return 0;
        memcpy(rec, &r, sizeof r);
        if (!jbi_rec_hline_z(&z, &r, p))
            return HLINE_WORDS;
        memcpy(rec + HLINE_WORDS, &z, sizeof z);
        return HLINE_WORDS + ZLINE_WORDS;
    }
    if (p->kind == JBI_PRIM_RECT)
        return add_rect(rec, p, &ps, slot);
    if (p->kind == JBI_PRIM_TRI) {
        jbi_htri_rec r;
        jbi_depth_rec z;

        if (shape) {
            memcpy((unsigned char *)&r + SHAPE_BOUNDS, shape->bounds, sizeof shape->bounds);
            memcpy((unsigned char *)&r + SHAPE_VERTICES, shape->vertices, sizeof shape->vertices);
        }
        if (!jbi_rec_htri_draw(&r, p, &ps, shape ? shape->area : 0))
            return 0;
        if (r.d.depth != 0)
            r.d.clut = slot >= 0 ? slot : JBI_REC_NO_CLUT;
        /* no depth part, so no depths: the shader would read one past
         * the record (a set-up that failed above fails here first) */
        if (!jbi_rec_htri_z(&z, &r, p, &ps)) {
            r.d.mode &= ~JBI_RM_ZINTERP;
            return store_htri(rec, &r, s->force_wide);
        }
        return store_depth(s, rec, store_htri(rec, &r, s->force_wide), &z,
                           r.d.mode & JBI_RM_PERSP ? &r.persp : NULL, 1);
    }
    return 0;
}

/*
 * p's records, those of the passes it is drawn in: at 1x its 1x one;
 * above 1x its 1x one (unless the 1x plane takes only fills: the policy's
 * stale tiles, policy.h) and its scaled one. Both packed at rec, words[i]
 * words each (0: none) and the 1x tiles it may write, writes[i] (its blocks:
 * a scaled one's by the 1x pixels holding its scaled ones, a fill's in
 * either pass those of its 1x rectangle); the 1x one first. *reads: the
 * tiles p reads (its texels, and a CLUT it reads from VRAM, as the
 * policy counts them; the same tiles of the 1x VRAM hold both planes'
 * texels). Only writes[0] is needed at scale 1 (passes == 1).
 * Returns the number of records actually drawn.
 */
static JBI_ALWAYS_INLINE int records(const jbi_vk *s, const jbi_prim *p, int slot, uint32_t *rec,
                                     uint32_t *words, jbi_tiles *writes, jbi_tiles *reads,
                                     int passes)
{
    int n = 0, paletted = (p->flags & JBI_F_TEXTURED) && (p->depth == 4 || p->depth == 8);

    memset(writes, 0, (size_t)passes * sizeof *writes);
    memset(reads, 0, sizeof *reads);
    words[0] = words[1] = 0;
    if (passes == 1 || p->kind == JBI_PRIM_FILL || !jbi_policy_skips_1x(&s->policy))
        words[0] = record_1x(s, p, slot, rec);
    if (passes == 2)
        words[1] = record_scaled(s, p, slot, rec + words[0], NULL);
    if (words[0] != 0) {
        if (p->kind == JBI_PRIM_TRI) {
            blocks o = {1 << JBI_TILE_SHIFT, &writes[0], NULL};

            tri1_blocks(rec, &o, rec);
        } else {
            jbi_vk_rec_tiles(rec, 1, &writes[0]);
        }
    }
    if (words[1] != 0) {
        uint32_t *scaled = rec + words[0];

        if (p->kind == JBI_PRIM_TRI) {
            blocks o = {s->scale << JBI_TILE_SHIFT, &writes[1], NULL};

            htri_blocks(scaled, &o, NULL, scaled, NULL);
        } else {
            jbi_vk_rec_tiles(scaled, s->scale, &writes[1]);
        }
    }
    n = (words[0] != 0) + (words[1] != 0);
    /* Textured, its texels, and a 4- or 8-bit one without a slot its CLUT
       in VRAM. Lines and fills read nothing. */
    if (n > 0 && (p->kind == JBI_PRIM_TRI || p->kind == JBI_PRIM_RECT))
        jbi_policy_read_tiles(p, reads, slot < 0 && paletted);
    return n;
}

/* ceil(2^18 / n), draw.comp's pc.rcp (scaled.glsl, div_n). */
static uint32_t rcp(uint32_t n)
{
    return ((1u << 18) + n - 1) / n;
}

/* The scale of record k's pass (1: the 1x pass). */
static int rec_scale(const jbi_vk *s, int k)
{
    return (s->rec_flags[k] & REC_SCALED) ? s->scale : 1;
}

/*
 * Work (vk_state.h, JBI_VK_BATCH_WORK): what the device does for a record,
 * in units of about one pixel's work in a tiled dispatch, so that a
 * submission holds a bounded amount of drawing whatever it draws. Tiled,
 * each bin listed has its every pixel's invocation evaluate the record,
 * 2^(2 shift) pixels of its pass; serially, one invocation takes each
 * pixel of the rows in turn (eight at a time from the record's left
 * edge), which on a GPU costs a few hundred times a tiled pixel. A
 * perspective-correct record divides at every pixel at a span of 1. On an
 * integrated Radeon 610M (radv, two compute units): tiled, about 5 ns a
 * tile pixel untextured at 8x, eight times that perspective-correct at a
 * span of 1 (twice at 8); drawn serially, 0.4 us a pixel at 1x untextured
 * or textured, 1.3 us in the scaled pass, and perspective-correct 4 to
 * 13.5 us at 1x (spans 8 and 1) and 4.5 us scaled. The weights below
 * follow those, rounded up: a full submission (JBI_VK_BATCH_WORK, 2^24)
 * is then about 30 ms of serial drawing there and 90 ms of tiled drawing.
 * Tiled, a perspective-correct record weighs by its span (tiled_weight),
 * in either pass, never by the serial 1x factor: through 0.9.3 a 1x one
 * weighed 32 (64 with depth), four times what it costs, which cut one
 * 1x dispatch into several, each a strip of the screen, and on the Apple
 * M4's ten cores made heavy perspective-correct scenes slower at 1x than
 * at 2x (docs/performance.md). A depth sharing the triangle's W plane
 * (store_depth) adds a quarter; one evaluated on its own, its span's
 * weight again.
 * Transfers count too, a unit a pixel moved (JBI_VK_WORK_MOVE: a copy of
 * all of an 8x plane, 33.5 million pixels, took 6 ms there, a quarter of
 * that), four a pixel of a serial copy (transfer.c, copy_plane), and are
 * cut by rows, tiles or bands as drawing is. The largest pieces never cut
 * are a serial draw's group of eight pixels (8 x 256 x 4 x 8 units for a
 * perspective-correct one at 8x: 65,536), a bin drawn tiled (one of the
 * largest, 128 x 128 pixels, perspective-correct: 131,072; 8,192 for the
 * bins draw.c chooses) and a row of a transfer (a 1x row of 1024 pixels
 * loaded at 8x, 65 writes each: 66,560; a scaled row copied serially,
 * 8192 pixels of four units: 32,768), all well under a submission's
 * 2^24: the largest, a bin of 128, is a hundred-and-twenty-eighth of it.
 */
enum {
    WORK_SERIAL = 256,  /* a pixel drawn serially, against one tiled */
    WORK_SCALED = 4,    /* in the scaled pass, drawn serially */
    WORK_PERSP_1X = 32, /* perspective-correct, drawn serially at 1x */
    WORK_PERSP = 8,     /* perspective-correct, scaled serially or tiled at span 1 */
};

/* Weight for a serially drawn record (draw_serial): WORK_SCALED applies
   separately in draw_serial, so 1x (32) and scaled (4 x 8) weigh alike. */
static uint64_t persp_weight(const jbi_rec_draw *d, int scaled)
{
    /* a triangle's interpolated depth (depth export) costs as a
       perspective-correct one's exact values, once more */
    uint64_t z = d->kind == JBI_PRIM_TRI && (d->mode & JBI_RM_ZINTERP) ? 2 : 1;

    if (d->kind != JBI_PRIM_TRI || !(d->mode & JBI_RM_PERSP))
        return z == 1 ? 1 : scaled ? WORK_PERSP : WORK_PERSP_1X;
    return z * (scaled ? WORK_PERSP : WORK_PERSP_1X);
}

/* Tiled perspective-correct weight per bin pixel from a record's span:
   8 at span 1 (measured tiled: eight times affine at span 1, twice at 8),
   scaling down for larger spans instead of charging the serial 1x factor
   (WORK_PERSP_1X = 32) on tiled 1x dispatches. */
static uint64_t tiled_span_weight(int span)
{
    if (span <= 1)
        return WORK_PERSP;
    if (span <= 2)
        return 5;
    if (span <= 4)
        return 3;
    return 2;
}

/* Weight for a queued record drawn tiled (tiled_work), in either pass. */
static uint64_t tiled_weight(const jbi_vk *s, const uint32_t *rec, int scaled)
{
    jbi_rec_draw d;
    uint64_t w = 0;
    int persp, zinterp;

    if (rec[0] == JBI_PRIM_FILL)
        return 1;
    memcpy(&d, rec, sizeof d);
    if (d.kind != JBI_PRIM_TRI)
        return 1;
    persp = (d.mode & JBI_RM_PERSP) != 0;
    zinterp = (d.mode & JBI_RM_ZINTERP) != 0;
    if (!persp && !zinterp)
        return 1;
    if (persp)
        w = tiled_span_weight((int)rec[(scaled ? HTRI_HEAD : TRI_HEAD) + 1]);
    if (zinterp) {
        const uint32_t *z = rec + (rec[1] >> ZD_SHIFT);

        if (persp && z[ZD_SHARE] && z[ZD_SHARE] != UINT32_MAX)
            w += (w + 3) / 4;
        else
            w += tiled_span_weight(scaled ? s->persp_span : s->persp_span_1x);
    }
    return w;
}

/* A queued record's work, drawn tiled: its bins' pixels. */
static uint64_t tiled_work(const jbi_vk *s, int k, uint32_t bins)
{
    const uint32_t *rec = s->recs + s->rec_at[k];
    int scaled = (s->rec_flags[k] & REC_SCALED) != 0;
    int shift = jbi_vk_bin_shift(rec_scale(s, k));

    return ((uint64_t)bins << (2 * shift)) * tiled_weight(s, rec, scaled);
}

/*
 * Pipelines (draw.comp, PERSP and SCALED; shaders.c). Each pass has two:
 * one with the perspective-correct code and one without, which is a
 * fifth of the size or less and runs four to six times the waves at once
 * (radv's statistics on the integrated Radeon: 40 or 64 registers a lane
 * against 256), but draws a JBI_RM_PERSP triangle wrongly (as an affine
 * one). So every tiled dispatch
 * of draw.comp takes its pipeline from the records it is given, by
 * rec_persp: the one without only when none of them is a perspective-
 * correct triangle; and a serial one the one with, whatever its record,
 * as the serial path is compiled into those alone (draw.comp's main), for
 * the others' size and registers. Both kinds of dispatch come through
 * draw_pipe, a serial one (serial_dispatch: its one record) and a tiled
 * one (tiled_dispatch,
 * from dispatch_pass: every record of its pass among those staged,
 * whichever bins it draws, or draw_bins_apart: its one record), so every
 * route to the device does: a queued chunk at a FLUSH (and so at a
 * checkpoint's begin, configure and every hazard), a released run, a
 * record whose bins are drawn apart (draw_bins_apart), and a primitive
 * drawn alone or serially in its place, in either pass, with FORCE_WIDE
 * or without (it is the same in all four, shaders.c). vk_backend draws
 * mixes of both kinds in each of those against soft.
 */

/* Whether a record is a perspective-correct triangle: its kind first, as
   the words after it differ by kind (a fill's word 1 is its x). */
static int rec_persp(const uint32_t *rec)
{
    return rec[0] == JBI_PRIM_TRI && (rec[1] & JBI_RM_PERSP) != 0;
}

/* draw.comp's pc.zw: the depth plane's pixels a row in the pass, where it
   is the pass displayed and depth export is on; else 0. */
static uint32_t depth_zw(const jbi_vk *s, int scaled)
{
    return jbi_vk_zwin(s) > 0 && (scaled != 0) == (s->scale > 1)
               ? (uint32_t)jbi_vk_zwin(s) * (uint32_t)(scaled ? s->scale : 1)
               : 0;
}

/* All triangles in a pass use that pass's configured perspective
   span for attributes and depth. The reciprocal ceil(2^19 / span)
   finds the segment in draw.comp. */
enum { DRAW_WORDS = 14 };
_Static_assert(DRAW_WORDS * 4 <= JBI_VK_PUSH_BYTES, "draw.comp push constants");

static void draw_params(const jbi_vk *s, int scaled, uint32_t *push)
{
    uint32_t span = (uint32_t)(scaled ? s->persp_span : s->persp_span_1x);

    push[11] = depth_zw(s, scaled);
    push[12] = span;
    push[13] = ((1u << 19) - 1) / span + 1;
}

/* A dispatch that writes depths (depth_zw: the pass displayed, with depth
   export on and not paused) takes a DEPTH pipeline (draw.comp), so that
   fills too write their +INFINITY; every other takes one without, which a
   DEPTH one with pc.zw 0 would match pixel for pixel (its depth_store
   writes nothing then) at a larger shader's cost: the 1x pass above 1x
   among them. A serial dispatch takes the pass's PERSP pipeline whatever
   its record, as only those hold draw.comp's serial path; persp counts
   the dispatches given a perspective-correct record (jbi_vk_stats). */
static int draw_pipe(jbi_vk *s, int scaled, int persp, int serial)
{
    s->persp_dispatches += persp != 0;
    return JBI_VK_PIPE_DRAW_1X + 2 * (scaled != 0) + (persp != 0 || serial != 0) +
           (depth_zw(s, scaled) > 0 ? 4 : 0);
}

/* One serial dispatch of a record staged in its batch: rows y0..y1, and
   of each the groups of eight pixels from column c0 to before c1. */
static void serial_dispatch(jbi_vk *s, const uint32_t *rec, uint32_t words, int scaled,
                            uint64_t work, int y0, int y1, int c0, int c1)
{
    uint32_t push[DRAW_WORDS], off;

    if (!jbi_vk_reserve_work(s, (size_t)words * 4, work, &off))
        return;
    memcpy(jbi_vk_staged(s, off), rec, (size_t)words * 4);
    push[0] = off / 4;
    push[1] = 0;
    push[2] = 0;
    push[3] = 1;
    push[4] = scaled ? (uint32_t)s->scale : 1;
    push[5] = rcp(push[4]);
    push[6] = (uint32_t)y0;
    push[7] = (uint32_t)y1;
    push[8] = (uint32_t)c0;
    push[9] = (uint32_t)c1;
    push[10] = 0;
    draw_params(s, scaled, push);
    jbi_vk_dispatch(s, draw_pipe(s, scaled, rec_persp(rec), 1), push, sizeof push, 1, 1);
    ++s->serial_dispatches;
}

/*
 * One record drawn by itself, serially (draw.comp, pc.serial), after
 * everything recorded before it, in the scaled plane if scaled: in
 * dispatches of consecutive rows, top to bottom, as many rows each as fit
 * the open batch's work, a batch being submitted whenever the next row
 * does not fit. A row that alone is more than a submission holds (a wide
 * perspective-correct triangle at 8x: 8192 pixels of 256 x 4 x 8 units)
 * is cut into dispatches of its groups of eight pixels, left to right, as
 * many as fit, one at least: the shader draws a row in those groups from
 * its left edge rounded down to eight, whose positions do not depend on
 * the cut, nor do the perspective spans, which start from the row's left
 * edge whatever group is drawn (groups left of the record's x0 or right
 * of its x1 write nothing, and are not dispatched). Each dispatch is recorded after the one
 * before, the barrier between them (batch.c), so every pixel is drawn
 * after those before it, as in one dispatch; but no submission runs long
 * enough for a driver to stop it (vk_state.h, JBI_VK_BATCH_WORK). The
 * least drawn alone is one group of eight pixels.
 */
static void draw_serial(jbi_vk *s, const uint32_t *rec, uint32_t words, int scaled)
{
    jbi_rec_draw d;
    uint64_t group, row;
    uint32_t groups;
    int y, left;

    memcpy(&d, rec, sizeof d);
    /* the most a row costs: its groups of eight from the left edge */
    left = d.x0 & ~7;
    groups = (uint32_t)((d.x1 - left) / 8 + 1);
    group = (uint64_t)8 * WORK_SERIAL * (scaled ? WORK_SCALED : 1) * persp_weight(&d, scaled);
    row = groups * group;
    for (y = d.y0; y <= d.y1 && !s->failed;) {
        uint32_t rows;

        if (row <= s->batch_work) {
            rows = jbi_vk_pieces(s, row, (uint32_t)(d.y1 - y + 1));
            if (rows == 0)
                return;
            serial_dispatch(s, rec, words, scaled, rows * row, y, y + (int)rows - 1, 0,
                            INT32_MAX);
            y += (int)rows;
            continue;
        }
        for (uint32_t g = 0; g < groups && !s->failed;) {
            uint32_t n = jbi_vk_pieces(s, group, groups - g);

            if (n == 0)
                return;
            serial_dispatch(s, rec, words, scaled, n * group, y, y, left + 8 * (int)g,
                            left + 8 * (int)(g + n));
            g += n;
        }
        ++y;
    }
}

/* A primitive's records, each drawn serially: the whole of its 1x pass
   before its scaled pass, as one thread of the software backend draws
   them (soft.c, run_worker), whose 4- and 8-bit texels then come from
   the 1x plane as the 1x pass left it. */
static void draw_serials(jbi_vk *s, const uint32_t *rec, const uint32_t *words)
{
    if (words[0] != 0)
        draw_serial(s, rec, words[0], 0);
    if (words[1] != 0)
        draw_serial(s, rec + words[0], words[1], 1);
}

static void candidate_1x(jbi_vk *s, const jbi_prim *p);

/*
 * The queue's records are drawn together, each bin's invocations reading
 * texels and CLUTs while other bins' write theirs, so no record may read
 * a tile another of the queue writes, or write one another reads; the
 * policy's hazards see to that for its queue (QUEUE), and these for the
 * released draws (DRAW), which the software backend draws one by one: a
 * record that would meet the queue so has the queue drawn first, and one
 * that reads tiles it writes itself is drawn alone, serially, as the
 * policy's ALONE. Tiles, not bins: a record writes only pixels it
 * covers, which its tiles hold whatever bins it is drawn in.
 *
 * A queued primitive that reads tiles it writes itself (above 1x on one
 * thread, where the policy's queue is not split between threads and has
 * no ALONE: soft's one thread draws its queue in order, each primitive's
 * 1x pass and then its scaled pass) stays queued, its records marked to
 * be drawn serially in their place (jbi_vk_draw_queue): drawing the
 * queue before the policy's FLUSH would show in the raw planes, which
 * hold only released work (backend.h).
 */
static JBI_ALWAYS_INLINE void queue_add(jbi_vk *s, const jbi_prim *p, int slot, int released,
                                        int passes)
{
    uint32_t words[2], *rec;
    jbi_tiles writes[2], reads, all;
    int self;

    /* The policy flushes at JBI_VK_QUEUE_MAX primitives and
       vk.c draws a released run at the same number of records
       (only at 1x). There is always room for this primitive. Build
       directly after the last record, still outside the live queue. */
    assert(s->nrecs + 2 <= JBI_VK_RECS);
    assert(s->rec_at[s->nrecs] <=
           (JBI_VK_QUEUE_MAX - 1) * (s->recs_z ? PRIM_WORDS_Z : PRIM_WORDS));
    rec = s->recs + s->rec_at[s->nrecs];
    if (records(s, p, slot, rec, words, writes, &reads, passes) == 0)
        return;
    all = writes[0];
    if (passes == 2)
        tiles_add(&all, &writes[1]);
    self = jbi_tiles_meet(&reads, &all);
    if (released &&
        (self || jbi_tiles_meet(&reads, &s->queue_writes) || jbi_tiles_meet(&all, &s->queue_reads))) {
        /* Drawing the queue leaves the new records in place. They
           overlap their destination if the old queue was shorter. */
        jbi_vk_draw_queue(s);
        if (self) {
            draw_serials(s, rec, words);
            jbi_vk_forget(s, &all);
            return;
        }
        memmove(s->recs, rec, (size_t)(words[0] + words[1]) * 4);
    }
    for (int i = 0; i < passes; ++i) {
        if (words[i] == 0)
            continue;
        s->rec_tiles[s->nrecs] = writes[i];
        s->rec_flags[s->nrecs] = (uint8_t)((i ? REC_SCALED : 0) | (self ? REC_SERIAL : 0));
        s->rec_at[s->nrecs + 1] = s->rec_at[s->nrecs] + words[i];
        ++s->nrecs;
    }
    if (passes == 1)
        candidate_1x(s, p);
    tiles_add(&s->queue_writes, &all);
    tiles_add(&s->queue_reads, &reads);
    if (slot >= 0 && (p->flags & JBI_F_TEXTURED) && (p->depth == 4 || p->depth == 8)) {
        /* The entries its texels index: 16 or 256 from the slot. */
        int end = slot + (p->depth == 8 ? 256 : 16);

        if (s->pool_lo == s->pool_hi) {
            s->pool_lo = slot;
            s->pool_hi = end;
        } else {
            s->pool_lo = slot < s->pool_lo ? slot : s->pool_lo;
            s->pool_hi = end > s->pool_hi ? end : s->pool_hi;
        }
    }
}

void jbi_vk_queue_add(jbi_vk *s, const jbi_prim *p, int slot, int released)
{
    /* Specialise setup and tile tracking together. At scale 1 there
       is just one record. Above it the policy always queues draws. */
    if (s->scale == 1)
        queue_add(s, p, slot, released, 1);
    else {
        assert(!released);
        queue_add(s, p, slot, 0, 2);
    }
}

/*
 * Whether the records held must be drawn before a SNAPSHOT of the n
 * entries of the CLUT at (x, y), wrapping at x = 1024, into pool slots
 * slot..slot + n - 1 (vk.c, "Palettes ahead"): one of them may write a
 * tile of the CLUT, which the copy must see drawn, or reads one of those
 * entries, which the copy would overwrite first.
 */
int jbi_vk_queue_meets_snapshot(const jbi_vk *s, int x, int y, int n, int slot)
{
    jbi_tiles clut = {{0}};

    if (slot < s->pool_hi && slot + n > s->pool_lo)
        return 1;
    jbi_tiles_mark(&clut, x, y, n, 1);
    return jbi_tiles_meet(&clut, &s->queue_writes);
}

void jbi_vk_draw_alone(jbi_vk *s, const jbi_prim *p, int slot)
{
    uint32_t words[2];
    jbi_tiles writes[2], reads;

    jbi_vk_draw_queue(s); /* released draws before a change of mode */
    if (records(s, p, slot, s->recs, words, writes, &reads, s->scale == 1 ? 1 : 2) > 0)
        draw_serials(s, s->recs, words);
}

/* ------------------------------------------------------------------------ */
/*
 * Exact 1x work above 1x (raster/defer.h)
 *
 * Keep the raw primitive and its palette slot at QUEUE. At FLUSH
 * the policy's tiles tell us whether the whole queue can be drawn as
 * independent passes. Build just the scaled records then. Often a
 * fill covers the older frame before anything needs the 1x drawing,
 * saving its setup, binning, staging and dispatch. An isolated fill
 * can wait at the displayed scale too (jbi_vk_finish_clear).
 *
 * The queue allocation already has room for two maximal records per
 * primitive. The largest packed single pass fits PASS_WORDS, plus a
 * depth part if enabled. That leaves room at the end for twice the
 * primitive count, one whole policy queue beside the kept commands.
 * For a mixed queue that needs the ordinary serial and tiled paths,
 * draw at most half a queue at once in the same record space.
 */
typedef struct {
    jbi_prim p;
    int slot;
} Pending;

enum { PENDING_MAX = 2 * JBI_VK_QUEUE_MAX, REUSE_MAX = 256 };

_Static_assert((int)JBI_VK_LOW_RUNS <= (int)JBI_LOW_RUNS, "palette banks");
_Static_assert(2 * sizeof(Pending) + PASS_WORDS * 4 <= PRIM_WORDS * 4, "raw queue");
_Static_assert((JBI_VK_QUEUE_MAX * 4) % _Alignof(Pending) == 0, "raw queue alignment");
_Static_assert((PENDING_MAX & (PENDING_MAX - 1)) == 0, "power of two");
_Static_assert(PASS_WORDS >= HWIDE_WORDS && PASS_WORDS >= HAFFINE_WORDS &&
               PASS_WORDS >= TRI_WORDS && PASS_WORDS >= LINE_WORDS && PASS_WORDS >= HLINE_WORDS &&
               PASS_WORDS >= RECT_WORDS && PASS_WORDS >= FILL_WORDS,
               "packed pass");
_Static_assert(2 * PASS_WORDS >= PRIM_WORDS, "half a mixed queue");
_Static_assert((JBI_VK_LOW_RUNS + 1) * JBI_VK_POOL * 2 <= JBI_VK_SCRATCH_BYTES &&
                   JBI_VRAM_W * JBI_MAX_SCALE * 4 <= JBI_VK_POOL * 2,
               "palettes beyond the serial copy's row");

static inline Pending *pending(jbi_vk *s)
{
    int words = PASS_WORDS + (s->recs_z ? 2 * ZTRI_WORDS : 0);

    return (Pending *)(void *)(s->recs + JBI_VK_QUEUE_MAX * words);
}

/* At scale 1 the queue has at most one record per primitive and
   there is no deferred pass. Use the same spare space to remember
   only possible replacements. Test opacity at draw time: a raw
   write can still change the texture before the queue is released. */
static void candidate_1x(jbi_vk *s, const jbi_prim *p)
{
    int i = s->nrecs - 1;
    jbi_vk_low *l = &s->low;

    if (i == 0)
        l->candidates = 0;
    if (jbi_box_include(&l->box, p, i == 0) && i > 0 && p->kind != JBI_PRIM_LINE) {
        pending(s)[i].p = *p;
        s->rec_flags[i] |= REC_COVER;
        l->candidates = i + 1;
    }
}

/* Leave the first 128 KiB of scratch alone for a serial copy's
   row. An averaged store can use all of scratch, so draws the
   retained work first (transfer.c). Units are 16-bit entries. */
static inline int palette_at(int i)
{
    return JBI_VK_POOL_ENTRIES + (i + 1) * JBI_VK_POOL;
}

void jbi_vk_hold(jbi_vk *s, const jbi_prim *p, int slot)
{
    jbi_vk_low *l = &s->low;
    Pending *q;

    if (l->history.kept + l->queued == PENDING_MAX)
        jbi_vk_finish_low(s);
    q = pending(s) + ((l->head + l->queued) & (PENDING_MAX - 1));
    q->p = *p;
    q->slot = slot;
    if (l->queued == 0)
        l->candidates = 0; /* the last run may have been at scale 1 */
    if (jbi_box_include(&l->box, p, l->queued == 0))
        l->candidates = l->queued + 1;
    if (slot >= 0) {
        int end = slot + (p->depth == 4 ? 16 : 256);

        l->colours = end > l->colours ? end : l->colours;
    }
    ++l->queued;
}

/* Every possible texel belongs to an opaque upload (transfer.c).
   Neither plane has been written since, so every sub-texel is still
   equal to its 1x pixel. */
static int direct_upload(const jbi_vk *s, const jbi_tex_source *tex)
{
    jbi_tiles t = {{0}};
    jbi_draw_box box;

    if (!jbi_direct_box(&box, tex))
        return 0;
    jbi_tiles_mark(&t, box.x0, box.y0, box.x1 - box.x0, box.y1 - box.y0);
    for (int r = 0; r < JBI_TILE_ROWS; ++r)
        if (t.row[r] & ~s->opaque.direct.row[r])
            return 0;
    return 1;
}

/* In a texture-independent scaled pass, a live palette is read
   from 1x VRAM. A snapshot may only borrow that proof if captured
   since the last write. Unknown palettes can still be hidden. */
static int replaces_samples(const jbi_vk *s, const Pending *v)
{
    const jbi_prim *p = &v->p;
    int x, y, n;
    uint64_t mask;

    if (p->check_mask || (p->flags & JBI_F_SEMI) ||
        (s->zwin && (!(p->flags & JBI_F_DEPTH) || p->zmode < JBI_Z_FRONT ||
                     p->zmode > JBI_Z_VERTS)))
        return 0;
    if (!(p->flags & JBI_F_TEXTURED))
        return 1;
    if (p->depth != 4 && p->depth != 8)
        return 0;
    n = 1 << p->depth;
    if (v->slot >= 0 && (v->slot < s->reuse.fresh || v->slot + n > s->reuse.end))
        return 0;
    x = p->tex.clut_x;
    y = p->tex.clut_y;
    if ((unsigned)y >= JBI_VRAM_H || x < 0 || (x & 15) || x > JBI_VRAM_W - n)
        return 0;
    mask = n == 16 ? 1 : 0xffff;
    return ((s->opaque.clut[y] >> (x / 16)) & mask) == mask;
}

/* The bin entries are scratch until all displayed records have
   been packed. Check visibility before the more expensive setup of
   each triangle's attribute and depth planes. Keep the original
   commands intact for the independent 1x pass. */
static const unsigned char *visible_rows(jbi_vk *s, int start, int count)
{
    const Pending *q = pending(s);
    unsigned char *table = (unsigned char *)s->bin_ents;
    jbi_visibility vis;

    if (!jbi_visibility_init(&vis, &s->low.box, s->scale, count, table,
                             BIN_ENTS * sizeof *s->bin_ents))
        return NULL;
    for (int i = count - 1; i >= 0; --i) {
        const Pending *v = q + ((start + i) & (PENDING_MAX - 1));
        jbi_htri_rec r;
        jbi_visible_rows rows = {0, -1};
        saved_shape shape;

        if (v->p.kind != JBI_PRIM_TRI)
            continue;
        shape.area = jbi_htri_shape(&r, &v->p, s->scale);
        if (shape.area) {
            shape.steps = jbi_htri_edges(&r);
            rows = jbi_visible_edges(&r, &vis, &shape.steps, replaces_samples(s, v));
            if (rows.bottom >= 0) {
                memcpy(shape.bounds, (const unsigned char *)&r + SHAPE_BOUNDS, sizeof shape.bounds);
                memcpy(shape.vertices, (const unsigned char *)&r + SHAPE_VERTICES, sizeof shape.vertices);
                memcpy(shape_at(s, i), &shape, sizeof shape);
            }
        }
        memcpy(table + (size_t)i * sizeof rows, &rows, sizeof rows);
    }
    return table;
}

/* All hazard decisions have been made. The scaled pass needs its
   packed edges but no tile map. At 1x the tile map is the bin list.
   Neither pass needs to count the same primitive's reads again. */
static JBI_ALWAYS_INLINE void single_pass(jbi_vk *s, int start, int count, int scaled, int palette)
{
    const Pending *q = pending(s);

    assert(!s->nrecs && !s->released && count <= JBI_VK_QUEUE_MAX);
    if (scaled) {
        /* Invalidate previous pictures when the displayed pixels
           actually change. Include the pending clear, if any. The
           same tiles cover the matching 1x pass when drawn later. */
        s->queue_writes = s->policy.dirty;
        if (s->low.clear) {
            const jbi_low_history *h = &s->low.history;

            tiles_add(&s->queue_writes, &h->run[h->runs - 1].writes);
            s->low.clear = 0;
        }
    }
    /* Reserve the CPU row walk for long queues. Small batches
       seldom save enough setup and device work to pay for it. */
    const unsigned char *visible = scaled && count >= 1024 ? visible_rows(s, start, count) : NULL;

    for (int i = 0; i < count; ++i) {
        const Pending *v = q + ((start + i) & (PENDING_MAX - 1));
        int slot = v->slot < 0 ? -1 : v->slot + palette;
        int k = s->nrecs;
        uint32_t *rec = s->recs + s->rec_at[k];
        jbi_visible_rows rows = {0, -1};
        saved_shape shape;
        const saved_shape *saved = NULL;

        if (visible && v->p.kind == JBI_PRIM_TRI) {
            memcpy(&rows, visible + (size_t)i * sizeof rows, sizeof rows);
            if (rows.bottom < 0)
                continue;
            memcpy(&shape, shape_at(s, i), sizeof shape);
            saved = &shape;
        }
        uint32_t words = scaled ? record_scaled(s, &v->p, slot, rec, saved)
                                : record_1x(s, &v->p, slot, rec);

        assert(words <= (uint32_t)(PASS_WORDS + (s->recs_z ? ZTRI_WORDS : 0)));
        if (words == 0)
            continue;
        if (scaled) {
            if (v->p.kind == JBI_PRIM_TRI) {
                /* This pass has no texture feedback. At depth 16
                   the shader can use tex_fetch and reuse a texel
                   across adjacent samples with the same integer UV. */
                if (rec[6] == 15 && direct_upload(s, &v->p.tex))
                    rec[6] = REPLICATED_15;
                if (visible) {
                    rec[3] = (uint32_t)rows.top;
                    rec[5] = (uint32_t)rows.bottom;
                }
                htri_blocks(rec, NULL, NULL, rec, saved ? &saved->steps : NULL);
            }
        } else {
            jbi_tiles *tiles = s->rec_tiles + k;

            memset(tiles, 0, sizeof *tiles);
            if (v->p.kind == JBI_PRIM_TRI) {
                blocks o = {1 << JBI_TILE_SHIFT, tiles, NULL};

                tri1_blocks(rec, &o, rec);
            } else
                jbi_vk_rec_tiles(rec, 1, tiles);
        }
        s->rec_flags[k] = (uint8_t)(scaled ? REC_SCALED : 0);
        s->rec_at[k + 1] = s->rec_at[k] + words;
        ++s->nrecs;
    }
    jbi_vk_draw_queue(s);
}

/* A solitary fill can wait over independent uploads (for example
   a palette change after clearing the screen). The next scaled pass
   can then initialise its bins directly from the clear. Its command
   is always the last one kept for 1x, so all texture, palette and
   transfer hazards are already checked by the 1x history. */
void jbi_vk_finish_clear(jbi_vk *s)
{
    if (s->low.clear) {
        int at = (s->low.head + PENDING_MAX - 1) & (PENDING_MAX - 1);

        assert(s->low.history.kept && pending(s)[at].p.kind == JBI_PRIM_FILL);
        single_pass(s, at, 1, 1, 0);
    }
}

/* Released primitives alone, even in the middle of a policy queue.
   Each run has its own bank of palette slots in the scratch area. */
void jbi_vk_finish_low(jbi_vk *s)
{
    jbi_low_history *h = &s->low.history;
    int start = s->low.head + PENDING_MAX - h->kept;

    jbi_vk_finish_clear(s);
    for (int i = 0; i < h->runs; ++i) {
        const jbi_low_run *g = h->run + i;

        single_pass(s, start, g->count, 0, palette_at(g->bank));
        start += g->count;
    }
    h->kept = h->runs = 0;
}

void jbi_vk_low_access(jbi_vk *s, int x, int y, int w, int h, int write)
{
    if (s->low.history.kept && jbi_low_touches(&s->low.history, x, y, w, h, write))
        jbi_vk_finish_low(s);
}

/* A palette can have been captured on the GPU. Only use the
   host's proof for directly addressed, uploaded texture tiles. */
static int opaque_texels(const jbi_vk *s, const jbi_prim *p)
{
    return !(p->flags & JBI_F_TEXTURED) || (p->depth == 15 && direct_upload(s, &p->tex));
}

/* The run is free of texture dependencies. Its snapshots are
   independent of which records we send to the device. */
static int hidden_prefix(jbi_vk *s, const jbi_vk_low *l)
{
    const Pending *q = pending(s);
    int scaled = s->scale > 1;
    int head = scaled ? l->head : 0;

    assert(l->candidates <= (scaled ? l->queued : s->nrecs));
    for (int i = l->candidates - 1; i > 0; --i) {
        const jbi_prim *a = NULL, *b;
        int count;

        if (!scaled && !(s->rec_flags[i] & REC_COVER))
            continue;
        b = &q[(head + i) & (PENDING_MAX - 1)].p;
        if (i > 1 && (scaled || (s->rec_flags[i - 1] & REC_COVER)))
            a = &q[(head + i - 1) & (PENDING_MAX - 1)].p;
        count = jbi_cover_count(a, b, &l->box, s->scale, jbi_vk_zwin(s) != 0);
        if (count && opaque_texels(s, b) && (count == 1 || opaque_texels(s, a)))
            return i + 1 - count;
    }
    return 0;
}

void jbi_vk_release_high(jbi_vk *s)
{
    jbi_vk_low *l = &s->low;
    jbi_low_history *h = &l->history;
    const Pending *q = pending(s);

    if (h->kept) {
        jbi_low_replace(h, &q[l->head].p);
        if (!h->kept)
            l->clear = 0; /* the incoming fill covers it in both passes */
    }
    if (!jbi_box_inside(&l->box) || jbi_tiles_meet(&s->policy.reads, &s->policy.dirty) ||
        (uint64_t)l->colours * JBI_VK_WORK_MOVE > s->batch_work) {
        /* This includes self-sampling on one thread. Preserve the
           original per-primitive order of both passes, serial flags
           and the limit on the work of a submission. */
        jbi_vk_finish_low(s);
        for (int k = 0; k < l->queued; ++k) {
            const Pending *v = q + ((l->head + k) & (PENDING_MAX - 1));

            if (k == JBI_VK_QUEUE_MAX / 2)
                jbi_vk_draw_queue(s);
            jbi_vk_queue_add(s, &v->p, v->slot, 0);
        }
        jbi_vk_draw_queue(s);
    } else {
        int skip;

        if (h->runs == JBI_VK_LOW_RUNS ||
            jbi_low_conflicts(h, &s->policy.reads, &s->policy.dirty))
            jbi_vk_finish_low(s);
        skip = l->candidates > 1 ? hidden_prefix(s, l) : 0;
        /* Never skip an earlier clear on the strength of this run's
           bounds alone. Leave space for a full queue of new draws.
           Even without bin reuse, a leading fill lets the shader
           initialise covered bins without reading their old colours. */
        if (l->clear && (skip || l->queued == JBI_VK_QUEUE_MAX))
            jbi_vk_finish_clear(s);
        if (l->clear) {
            int at = (l->head + PENDING_MAX - 1) & (PENDING_MAX - 1);

            single_pass(s, at, l->queued + 1, 1, 0);
        } else if (l->queued == 1 && q[l->head].p.kind == JBI_PRIM_FILL) {
            l->clear = 1;
        } else
            single_pass(s, l->head + skip, l->queued - skip, 1, 0);
        if (l->colours)
            jbi_vk_low_palette(s, palette_at(h->next), l->colours);
        jbi_low_append(h, &l->box, &s->policy, l->queued, JBI_VK_LOW_RUNS);
        l->head = (l->head + l->queued) & (PENDING_MAX - 1);
    }
    l->queued = l->colours = l->candidates = 0;
}

/* Record k's bins (rec_blocks at its pass's shift), their ids into out,
   row by row; how many. */
static uint32_t rec_bins(jbi_vk *s, int k, uint16_t *out)
{
    jbi_vk_bins *b = s->bins;
    uint32_t m = 0;

    b->n = rec_scale(s, k);
    b->shift = jbi_vk_bin_shift(b->n);
    if (b->n == 1 && b->shift == JBI_TILE_SHIFT) { /* the bins are its tiles, found */
        const uint32_t *rec = s->recs + s->rec_at[k];
        int first = 0, last = JBI_TILE_ROWS - 1;

        /* Only fills can wrap. Every other record starts with the
           clipped jbi_rec_draw, including the first and last row. */
        if (rec[0] != JBI_PRIM_FILL) {
            first = (int)(rec[3] >> JBI_TILE_SHIFT);
            last = (int)(rec[5] >> JBI_TILE_SHIFT);
        }
        for (int r = first; r <= last; ++r)
            for (uint32_t m32 = s->rec_tiles[k].row[r]; m32 != 0; m32 &= m32 - 1)
                out[m++] = (uint16_t)(r << 8 | jbi_ctz32(m32));
        return m;
    }
    if (b->n > 1 && s->recs[s->rec_at[k]] == JBI_PRIM_TRI) {
        blocks o = {1 << BIN_SHIFT_SCALED, NULL, b};

        return htri_blocks(s->recs + s->rec_at[k], &o, out, NULL, NULL);
    }
    jbi_vk_rec_bins(s->recs + s->rec_at[k], b);
    for (int r = b->y0; r <= b->y1; ++r)
        for (int w = 0; w < JBI_VK_BIN_WORDS; ++w) {
            for (uint32_t m32 = b->row[r][w]; m32 != 0; m32 &= m32 - 1)
                out[m++] = (uint16_t)(r << 8 | w << 5 | jbi_ctz32(m32));
            b->row[r][w] = 0;
        }
    b->y0 = JBI_VK_BIN_ROWS;
    b->y1 = -1;
    return m;
}

/*
 * A tiled dispatch of draw.comp in the pass (scaled or not) over the
 * nheads bin headers at word heads of the open batch's staging (each the
 * bin's id, row << 8 | column, and its entries' first and count), their
 * entries after them (bin_entry, below), the records
 * from word recs; with the perspective-correct code if persp. A
 * workgroup for each 128, 256 or 512 pixels of each bin (draw.comp).
 */
static void tiled_dispatch(jbi_vk *s, int scaled, int persp, uint32_t recs, uint32_t heads,
                           uint32_t nheads, int opaque, int narrow)
{
    uint32_t push[DRAW_WORDS], n = scaled ? (uint32_t)s->scale : 1;
    int shift = jbi_vk_bin_shift((int)n);
    /* Match PART_SHIFT in draw.comp. Depth export uses eight
       pixels per invocation even with shared perspective rows. */
    int longer = scaled && persp && jbi_vk_px_shared(&s->dev, s->px_shared) &&
                 depth_zw(s, scaled) == 0;

    push[0] = recs;
    push[1] = heads;
    push[2] = heads + nheads * HEAD_WORDS;
    push[3] = 0; /* tiled */
    push[4] = n;
    push[5] = rcp(n);
    push[6] = 0;
    push[7] = 0;
    push[8] = 0;
    push[9] = 0;
    push[10] = (uint32_t)shift;
    draw_params(s, scaled, push);
    if (opaque) {
        /* opaque.glsl: four dithered or eight scaled affine pixels,
           sixteen for either perspective loop. */
        int pipe = scaled ? JBI_VK_PIPE_OPAQUE : JBI_VK_PIPE_OPAQUE_1X;
        int adjust = persp ? 1 : scaled ? 0 : -1;

        s->persp_dispatches += persp != 0;
        push[6] = (uint32_t)persp;
        jbi_vk_dispatch(s, pipe, push, sizeof push, nheads,
                        1u << (2 * shift - GROUP_PIXELS_SHIFT - adjust));
        return;
    }
    int pipe = draw_pipe(s, scaled, persp, 0);

    if (persp && narrow)
        pipe = scaled ? JBI_VK_PIPE_NARROW_SCALED : JBI_VK_PIPE_NARROW_1X;
    jbi_vk_dispatch(s, pipe, push, sizeof push, nheads,
                    1u << (2 * shift - GROUP_PIXELS_SHIFT - longer));
}

/* A pass's bins with entries in the chunk forgotten, their counts 0. */
static void bins_drop(jbi_vk *s, int scaled)
{
    uint32_t *count = s->bin_count + (scaled ? JBI_VK_BINS : 0);
    const uint16_t *used = s->bin_used + (scaled ? JBI_VK_BINS : 0);

    for (uint32_t i = 0; i < s->bin_nused[scaled]; ++i)
        count[used[i]] = 0;
    s->bin_nused[scaled] = 0;
}

/* The low 18 bits are the record offset in words within this chunk.
   In the spare bits, encode its inclusive row bounds in units of
   eight pixels, so a workgroup can skip an entry before fetching
   the record. Store the first unit modulo 128 and the complement of
   the distance to the last one, saturated at 127. Zero high bits
   therefore allow every row, including wrapped fills and the single
   record in draw_bins_apart. See draw.comp for the overlap test. */
static inline uint32_t bin_entry(const uint32_t *rec, uint32_t offset)
{
    if (rec[0] != JBI_PRIM_FILL) {
        uint32_t first = rec[3] >> 3, distance = (rec[5] >> 3) - first;

        offset |= ((first & 127u) << 18) | ((distance < 127u ? ~distance : 0u) << 25);
    }
    return offset;
}

/* Both paths need opaque 15-bit textures with no STP, so even
   semi-transparent commands replace each covered pixel. Scaled
   records already have this proof. At 1x a raw write may change
   the texture between setup and dispatch. Check its window now. */
static int opaque_record(const jbi_vk *s, const uint32_t *rec, int scaled, int persp)
{
    unsigned flags = JBI_RM_GOURAUD | JBI_RM_DITHER | JBI_RM_RAW | JBI_RM_CHECK_MASK;
    unsigned want = JBI_RM_GOURAUD | (scaled ? 0 : JBI_RM_DITHER);

    if (rec[0] != JBI_PRIM_TRI || (rec[1] & flags) != want)
        return 0;
    if (scaled)
        return rec[6] == REPLICATED_15 && (persp || (rec[1] & JBI_RM_Q16));
    if (rec[6] != 15)
        return 0;
    jbi_tex_source t = {.tpx = (int)rec[12],
                        .tpy = (int)rec[13],
                        .and_x = rec[16],
                        .or_x = rec[17],
                        .and_y = rec[18],
                        .or_y = rec[19]};

    return direct_upload(s, &t);
}

/*
 * The dispatch of the records [first, end) of one pass whose bins' entry
 * counts are in its bin_count, the bins with any in its bin_used (draw_run;
 * each record's bins from bin_ents[bin_ent_at[k - first]]): their headers
 * at word *head_at of the open batch's staging, one for each of the
 * first draw bins (any already drawn bins come last). Then the entries
 * (bin_entry, bin by bin in queue order), the
 * records themselves from word recs. Advance *head_at past the entries.
 * The counts are 0 again afterwards.
 */
static void dispatch_pass(jbi_vk *s, int first, int end, int scaled, uint32_t recs,
                          uint32_t *head_at, uint32_t draw)
{
    uint32_t *count = s->bin_count + (scaled ? JBI_VK_BINS : 0);
    const uint16_t *used = s->bin_used + (scaled ? JBI_VK_BINS : 0);
    uint32_t nheads = s->bin_nused[scaled], pos = 0, base = s->rec_at[first];
    uint32_t *head = jbi_vk_staged(s, *head_at * 4), *index = head + draw * HEAD_WORDS;
    int persp = 0;
    int specialized = jbi_vk_specialized_draws(s) && depth_zw(s, scaled) == 0;
    int narrow = specialized;
    int opaque = (scaled || s->scale == 1) && specialized;
    int interpolation = -1;

    if (nheads == 0)
        return;
    for (uint32_t i = 0; i < nheads; ++i) {
        uint32_t c = count[used[i]];

        if (i < draw) {
            *head++ = used[i];
            *head++ = pos;
            *head++ = c;
        }
        count[used[i]] = pos; /* now where its next entry goes */
        pos += c;
    }
    for (int k = first; k < end; ++k) {
        const uint32_t *rec;
        uint32_t entry;
        int p;

        if (((s->rec_flags[k] & REC_SCALED) != 0) != scaled)
            continue;
        rec = s->recs + s->rec_at[k];
        p = rec_persp(rec);
        /* A single wide perspective record needs the general pipeline.
           Opaque draws have their own test per record in planes_at_w. */
        if (p && !rec[(scaled ? HTRI_HEAD : TRI_HEAD) + PERSP_NARROW])
            narrow = 0;
        /* The opaque dispatch has one interpolation mode. */
        if (opaque) {
            opaque = (interpolation < 0 || p == interpolation) && opaque_record(s, rec, scaled, p);
            interpolation = p;
        }
        persp |= p;
        entry = bin_entry(rec, s->rec_at[k] - base);
        for (uint32_t e = s->bin_ent_at[k - first]; e < s->bin_ent_at[k - first + 1]; ++e)
            index[count[s->bin_ents[e]]++] = entry;
    }
    bins_drop(s, scaled);
    if (opaque && !scaled && jbi_tiles_meet(&s->queue_reads, &s->queue_writes))
        opaque = 0;
    tiled_dispatch(s, scaled, persp, recs, *head_at, draw, opaque, narrow);
    *head_at += draw * HEAD_WORDS + pos;
}

/*
 * Record k alone, its work more than a submission holds (a perspective-
 * correct triangle over much of VRAM at a high scale: tiled, about 1.6 s
 * on the integrated Radeon for all of an 8x plane at a span of 1), its
 * nb bins in bin_ents (from 0), in dispatches of as many of them as a
 * submission holds, one at least, each with the record staged again in
 * its batch. Its bins are independent, as in one dispatch: each pixel is
 * the record's over what the bin held, and the record reads no tile it
 * writes (it is not serial), so neither does it read one an earlier
 * dispatch wrote.
 */
static void draw_bins_apart(jbi_vk *s, int k, uint32_t nb)
{
    int scaled = (s->rec_flags[k] & REC_SCALED) != 0;
    int persp = rec_persp(s->recs + s->rec_at[k]);
    uint32_t words = s->rec_at[k + 1] - s->rec_at[k], i = 0;
    uint64_t per = tiled_work(s, k, 1);

    while (i < nb && !s->failed) {
        uint64_t used = jbi_vk_batch_work(s), room;
        uint32_t m, off, *head;

        room = used < s->batch_work ? (s->batch_work - used) / per : 0;
        if (room == 0 && used > 0) {
            jbi_vk_submit(s);
            continue;
        }
        if (room == 0)
            room = 1;
        m = room < nb - i ? (uint32_t)room : nb - i;
        if (!jbi_vk_reserve_work(s, ((size_t)words + (size_t)m * (HEAD_WORDS + 1)) * 4, m * per,
                                 &off))
            return;
        memcpy(jbi_vk_staged(s, off), s->recs + s->rec_at[k], (size_t)words * 4);
        head = (uint32_t *)jbi_vk_staged(s, off) + words;
        for (uint32_t j = 0; j < m; ++j) {
            head[HEAD_WORDS * j] = s->bin_ents[i + j];
            head[HEAD_WORDS * j + 1] = j;
            head[HEAD_WORDS * j + 2] = 1;
            head[HEAD_WORDS * m + j] = 0; /* the record, at recs */
        }
        tiled_dispatch(s, scaled, persp, off / 4, off / 4 + words, m, 0, 0);
        i += m;
    }
}

/*
 * The records [first, end), none serial, in dispatches of draw.comp, in
 * order (vk.c, "Drawing"). Each chunk takes the next records whose
 * staging fits JBI_VK_CHUNK: the records as they are, and for each pass
 * its bin headers and entries (dispatch_pass); the 1x pass's dispatch,
 * then the scaled pass's. Records of the two passes write different
 * planes, and none reads what another of the queue writes (the policy's
 * hazards) or what its own other pass writes (that is a primitive read
 * serially, jbi_vk_queue_add), so the two dispatches' order is free. A
 * barrier comes between dispatches (batch.c), so a later one draws over
 * an earlier one.
 */
static void draw_run(jbi_vk *s, int first, int end)
{
    while (first < end && !s->failed) {
        uint32_t base = s->rec_at[first], nents = 0, off, head;
        uint64_t work = 0;
        size_t words;
        int last = first;

        /* As many records as fit, with room for a header for each bin
           with entries in either pass (the next record's bins that have
           none yet in its pass are new) and every entry, and as much
           work as a submission holds (one record at least). */
        s->bin_ent_at[0] = 0;
        while (last < end) {
            int p = (s->rec_flags[last] & REC_SCALED) != 0;
            uint32_t *count = s->bin_count + (p ? JBI_VK_BINS : 0);
            uint16_t *used = s->bin_used + (p ? JBI_VK_BINS : 0);
            uint32_t nb = rec_bins(s, last, s->bin_ents + nents);
            uint64_t w = tiled_work(s, last, nb);

            words = (size_t)(s->rec_at[last + 1] - base) +
                    (size_t)(s->bin_nused[0] + s->bin_nused[1]) * HEAD_WORDS + nents + nb;
            if (last > first) {
                if (work + w > s->batch_work)
                    break;
                /* Count new headers only when reserving one for
                   every bin would put this record over the limit. */
                if (words + nb * HEAD_WORDS > JBI_VK_CHUNK / 4) {
                    uint32_t heads = 0;

                    for (uint32_t i = nents; i < nents + nb; ++i)
                        heads += count[s->bin_ents[i]] == 0;
                    if (words + heads * HEAD_WORDS > JBI_VK_CHUNK / 4)
                        break;
                }
            }
            for (uint32_t i = nents; i < nents + nb; ++i)
                if (count[s->bin_ents[i]]++ == 0)
                    used[s->bin_nused[p]++] = s->bin_ents[i];
            nents += nb;
            work += w;
            s->bin_ent_at[last - first + 1] = nents;
            ++last;
        }
        if (nents == 0) { /* records that draw no pixel: nothing to dispatch */
            first = last;
            continue;
        }
        if (last == first + 1 && work > s->batch_work) {
            bins_drop(s, 0);
            bins_drop(s, 1);
            draw_bins_apart(s, first, nents);
            first = last;
            continue;
        }
        uint32_t draw[2] = {s->bin_nused[0], s->bin_nused[1]};
        int scaled = s->scale > 1;

        /* Only compare complete queues of the displayed pass. Do
           this before reserving staging and work, since the entire
           dispatch may disappear. Bound the cost for long lists. */
        if (!first && last == s->nrecs && !s->zpaused && draw[scaled] && !draw[!scaled] &&
            last > 1 && last <= REUSE_MAX && s->recs[0] == JBI_PRIM_FILL &&
            jbi_vk_bin_shift(s->scale) == 5) {
            int offset = scaled ? JBI_VK_BINS : 0;

            draw[scaled] = jbi_vk_reuse_bins(s, s->bin_count + offset, s->bin_used + offset,
                                              draw[scaled]);
            if (!draw[scaled]) {
                bins_drop(s, scaled);
                return;
            }
        }
        words = (size_t)(s->rec_at[last] - base) +
                (size_t)(draw[0] + draw[1]) * HEAD_WORDS + nents;
        if (!jbi_vk_reserve_work(s, words * 4, work, &off)) {
            bins_drop(s, 0);
            bins_drop(s, 1);
            break;
        }
        memcpy(jbi_vk_staged(s, off), s->recs + base, (size_t)(s->rec_at[last] - base) * 4);
        head = off / 4 + (s->rec_at[last] - base);
        dispatch_pass(s, first, last, 0, off / 4, &head, draw[0]);
        dispatch_pass(s, first, last, 1, off / 4, &head, draw[1]);
        first = last;
    }
}

/*
 * The queue, in order: runs of records drawn together (draw_run), and
 * between them each record marked serial drawn by itself (a queued
 * primitive's 1x record, then its scaled one, jbi_vk_queue_add).
 */
void jbi_vk_draw_queue(jbi_vk *s)
{
    int first = 0;

    if (s->scale == 1 && s->nrecs > 1 && s->low.candidates > 1 &&
        jbi_box_inside(&s->low.box) && !jbi_tiles_meet(&s->queue_reads, &s->queue_writes))
        first = hidden_prefix(s, &s->low);
    if (s->released)
        jbi_vk_forget_opacity(s, &s->queue_writes);
    s->released = 0;
    while (first < s->nrecs && !s->failed) {
        int end = first;

        if (s->rec_flags[first] & REC_SERIAL) {
            draw_serial(s, s->recs + s->rec_at[first], s->rec_at[first + 1] - s->rec_at[first],
                        (s->rec_flags[first] & REC_SCALED) != 0);
            ++first;
            continue;
        }
        while (end < s->nrecs && !(s->rec_flags[end] & REC_SERIAL))
            ++end;
        draw_run(s, first, end);
        first = end;
    }
    jbi_vk_reuse_changed(s, &s->queue_writes, -1);
    /* Drawn, or (the device failed) never to be. */
    jbi_vk_queue_drop(s);
}

void jbi_vk_queue_drop(jbi_vk *s)
{
    s->released = 0;
    s->nrecs = 0;
    memset(&s->queue_writes, 0, sizeof s->queue_writes);
    memset(&s->queue_reads, 0, sizeof s->queue_reads);
    s->pool_lo = s->pool_hi = 0;
}
