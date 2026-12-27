/*
 * soft_spans: the rasterisers' vector spans (src/soft/vspan.h) give what
 * their scalar loops do. Both passes are compiled a second time with the
 * scalar loops alone (soft_spans_1x.c, soft_spans_hi.c), and random
 * triangles and rectangles are drawn by the library's copy and by that one
 * into identical VRAMs and depth planes, at every scale:
 *   - of every depth, shading, blend and mask mode, with texture windows,
 *     cached palettes and CLUTs in VRAM, dithered, affine and
 *     perspective-correct with exact values 1 to 64 pixels apart, integer
 *     and precise vertices, slivers among them;
 *   - mostly a few pixels wide, some hundreds, many against the VRAM's
 *     right edge and across the depth plane's;
 *   - many whose texture page is where they draw, which must see their own
 *     pixels in order;
 *   - whole, and as one worker's bands of rows.
 * The clip window is compared after each, and everything after each scale,
 * so that a pixel written outside shows. Where the library has no vector
 * spans (simd.h) the two copies are the same code.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "raster/q16.h"
#include "soft/raster.h"
#include "soft/simd.h"
#include "soft/vspan.h"

void jbi_raster_prim_scalar(const jbi_prim *p, const jbi_rows *rows, const jbi_target *t);
void jbi_raster_prim_hires_scalar(const jbi_prim *p, const jbi_rows *rows, const jbi_hires *h);

static uint64_t rng = 0x2545f4914f6cdd1du;

static uint32_t next(void)
{
    uint64_t z = (rng += 0x9e3779b97f4a7c15u);

    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9u;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebu;
    return (uint32_t)((z ^ (z >> 31)) >> 32);
}

/* lo..hi inclusive */
static int range(int lo, int hi)
{
    return lo + (int)(next() % (uint32_t)(hi - lo + 1));
}

static int attr(void)
{
    uint32_t k = next() % 4;

    return k == 0 ? 0 : k == 1 ? 255 : range(0, 255);
}

/* A VRAM word: often transparent, often with bit 15 clear. */
static uint16_t word(void)
{
    uint32_t v = next();

    return (uint16_t)((v >> 16) % 5 == 0 ? 0 : (v >> 20) & 1 ? v & 0x7fff : v);
}

static uint16_t palettes[512];

/* The state every kind shares; the clip window is w by h at (x, y). */
static void random_state(jbi_prim *p, int x, int y, int w, int h)
{
    uint32_t f = next();

    memset(p, 0, sizeof *p);
    p->clip_x0 = (int16_t)x;
    p->clip_y0 = (int16_t)y;
    p->clip_x1 = (int16_t)(x + w - 1);
    p->clip_y1 = (int16_t)(y + h - 1);
    p->row1 = JBI_VRAM_H - 1;
    p->flags = (uint8_t)((f & 1 ? JBI_F_GOURAUD : 0) | (f & 6 ? JBI_F_TEXTURED : 0) |
                         ((f & 24) == 24 ? JBI_F_RAW : 0) | (f & 32 ? JBI_F_SEMI : 0));
    p->dither = (uint8_t)((f >> 6) & 1);
    p->semi_mode = (uint8_t)((f >> 7) & 3);
    p->check_mask = (f >> 9) % 4 == 0;
    p->set_mask = (f >> 11) % 4 == 0 ? 0x8000 : 0;
    if (p->flags & JBI_F_TEXTURED) {
        uint32_t m = (f >> 13) & 3;

        p->depth = (uint8_t)(m == 0 ? 8 : m == 1 ? 15 : 4);
        p->tex.tpx = range(0, 15) * 64;
        p->tex.tpy = range(0, 1) * 256;
        if ((f >> 15) % 4 == 0) { /* its own page */
            p->tex.tpx = x / 64 * 64;
            p->tex.tpy = y / 256 * 256;
        }
        p->tex.clut_x = range(0, 63) * 16;
        p->tex.clut_y = (f >> 17) % 4 == 0 ? range(y, y + h - 1) : range(0, 511);
        p->tex.clut = (f >> 19) & 1 ? palettes + 16 * range(0, 15) : NULL;
        p->tex.and_x = p->tex.and_y = 0xff;
        if ((f >> 20) % 4 == 0) {
            uint32_t mx = next() & 31, my = next() & 31;

            p->tex.and_x = ~(mx * 8) & 0xff;
            p->tex.and_y = ~(my * 8) & 0xff;
            p->tex.or_x = (next() & mx) * 8;
            p->tex.or_y = (next() & my) * 8;
        }
    }
    if ((f >> 22) & 1) {
        p->flags |= JBI_F_DEPTH;
        p->zmode = (uint8_t)range(JBI_Z_NONE, JBI_Z_VERTS);
        p->zexp = (int16_t)((f >> 23) % 8 == 0 ? range(-140, 160) : range(0, 16));
        p->zq[0] = range(1, 1 << range(1, 23));
        p->zq[1] = range(1, 1 << range(1, 23));
        p->zq[2] = (f >> 26) & 1 ? p->zq[0] + range(0, 99) : range(1, 1 << 20);
    }
}

static void random_tri(jbi_prim *p, int x, int y, int w, int h, int precise)
{
    int i, k, sliver = next() % 8 == 0, out = next() % 4 == 0 ? 200 : 6;

    p->kind = JBI_PRIM_TRI;
    if (next() & 1)
        p->flags |= JBI_F_PERSP;
    for (i = 0; i < 3; ++i) {
        jbi_vertex *v = &p->u.tri.v[i];

        v->x = range(x - out, x + w + out);
        v->y = range(y - out, y + h + out);
        if (sliver && i == 2) { /* near the middle of the long edge */
            v->x = (v[-1].x + v[-2].x) / 2 + range(-1, 1);
            v->y = (v[-1].y + v[-2].y) / 2 + range(-1, 1);
        }
        v->r = attr();
        v->g = attr();
        v->b = attr();
        v->u = attr();
        v->v = attr();
        p->u.tri.qx[i] = v->x * 256 + (precise ? range(-288, 288) : 0);
        p->u.tri.qy[i] = v->y * 256 + (precise ? range(-288, 288) : 0);
        p->u.tri.z[i] = range(1, 1 << range(1, 30));
        for (k = 0; k < 5; ++k)
            p->u.tri.pattr[i][k] = (uint8_t)attr();
    }
}

static void random_rect(jbi_prim *p, int x, int y, int w, int h)
{
    p->kind = JBI_PRIM_RECT;
    p->flags &= (uint8_t)~JBI_F_GOURAUD;
    p->flip_x = next() & 1;
    p->flip_y = next() & 1;
    p->u.rect.x = range(x - 9, x + w - 1);
    p->u.rect.y = range(y - 9, y + h - 1);
    p->u.rect.w = range(1, w + 9);
    p->u.rect.h = range(1, h + 9);
    p->u.rect.r = attr();
    p->u.rect.g = attr();
    p->u.rect.b = attr();
    p->u.rect.u = range(0, 256);
    p->u.rect.v = attr();
}

/* One scale's VRAM and depth plane, twice: [0] the library's, [1] the
   scalar copy's. */
typedef struct {
    int n, width, zw;
    uint16_t *pix[2];
    uint32_t *z[2];
} Planes;

/* The first difference in the 1x window, or -1. */
static long long differs(const Planes *s, int x, int y, int w, int h)
{
    int n = s->n, row;
    size_t zlen = (size_t)(x * n < s->zw ? (s->zw - x * n < w * n ? s->zw - x * n : w * n) : 0);

    for (row = y * n; row < (y + h) * n; ++row) {
        size_t at = (size_t)row * (size_t)s->width + (size_t)(x * n);
        size_t zat = (size_t)row * (size_t)s->zw + (size_t)(x * n);

        if (memcmp(s->pix[0] + at, s->pix[1] + at, (size_t)(w * n) * 2) != 0 ||
            (zlen > 0 && memcmp(s->z[0] + zat, s->z[1] + zat, zlen * 4) != 0))
            return row;
    }
    return -1;
}

static int run(int n, int count, const uint16_t *vram1x)
{
    static const int spans[] = {1, 2, 3, 4, 8, 8, 16, 64};
    Planes s;
    uint8_t *cols = malloc((size_t)JBI_VRAM_W * (size_t)n);
    size_t pixels, zpixels, i;
    int k, t, failures = 0;

    s.n = n;
    s.width = JBI_VRAM_W * n;
    s.zw = 517 * n; /* across the middle of many */
    pixels = (size_t)s.width * JBI_VRAM_H * (size_t)n;
    zpixels = (size_t)s.zw * JBI_VRAM_H * (size_t)n;
    for (k = 0; k < 2; ++k) {
        s.pix[k] = malloc(pixels * 2);
        s.z[k] = calloc(zpixels, 4);
        if (s.pix[k] == NULL || s.z[k] == NULL || cols == NULL)
            exit(2);
    }
    for (i = 0; i < pixels; ++i)
        s.pix[0][i] = word();
    memcpy(s.pix[1], s.pix[0], pixels * 2);
    for (i = 0; i < (size_t)s.width; ++i)
        cols[i] = (uint8_t)((i / (size_t)n) & 3);

    int extra = n <= 3 ? 3000 : 500;

    int short_rows = (n == 1 ? 17 : 33) * 32;

    int neutral = count + extra + short_rows + 768;
    int blended = neutral + 512;
    int direct = blended + 512;
    int sprites = direct + (n > 1 ? 320 : 0);
    int affine = sprites + 512;
    int end = affine + (n == 1 ? 49 * 32 : 640);
    for (t = 0; t < end && failures < 10; ++t) {
        int wide = next() % 16 == 0;
        int w = wide ? range(100, 400) : range(1, 28), h = range(1, wide ? 6 : 24);
        int x = next() % 3 == 0   ? JBI_VRAM_W - w
                : next() % 3 == 0 ? 517 - range(0, w)
                                  : range(0, JBI_VRAM_W - w);
        int y = range(0, JBI_VRAM_H - h), span = spans[next() % 8];
        jbi_rows rows = {4, 1, 0};
        jbi_prim p;
        long long at;

        /* Complete groups of eight segments, often clipped in
           the middle of a group by the right edge of the depth plane. */
        int trial = t - count - extra;
        int groups = t >= count && trial < 0 && (t % 4 == 0);
        int lighting = t >= neutral && t < blended;

        if (t >= affine && n > 1) {
            /* Neutral and tinted affine ramps on both sides of
               the half-vector cutoff and across the depth edge. */
            w = range(1, (t & 1) ? 128 : 16);
            h = range(1, 10);
            x = 517 - range(1, w);
            y = range(260, 480);
        } else if (t >= affine) {
            /* Every length through six runs of eight and one beyond.
               Include groups that span non-adjacent rows and end at
               the last word of VRAM. */
            w = 1 + (t - affine) / 32;
            h = 1 + (t - affine) % 16;
            x = JBI_VRAM_W - w;
            y = JBI_VRAM_H - h;
        } else if (t >= sprites) {
            w = 1 + (t - sprites) % 17;
            h = range(1, 12);
            x = (t & 4) ? 517 - range(1, w) : JBI_VRAM_W - w;
            y = range(1, 230);
        } else if (t >= direct) {
            /* The last 64 by 32 words of the page, replicated at
               every scale, including the very last VRAM word. */
            if (t == direct)
                for (int j = 480 * n; j < 512 * n; ++j)
                    for (int a = 960 * n; a < s.width; ++a) {
                        size_t dst = (size_t)j * s.width + a;

                        s.pix[0][dst] = s.pix[1][dst] = vram1x[j / n * JBI_VRAM_W + a / n];
                    }
            w = (t & 2) ? range(1, 32) : range(130, 330);
            h = range(1, 5);
            x = range(0, 300);
            y = range(1, 205);
        } else if (lighting) {
            /* Short groups, longer rows and both sides of the
               depth window, with a coloured palette. */
            w = range(1, (t & 16) ? 400 : 40);
            h = range(1, 8);
            x = (t & 32) ? 517 - range(1, w) : 517 - w;
            y = range(1, 239);
        } else if (trial >= short_rows) {
            /* Several rows of short perspective segments in one
               vector, with a partial last group. Include the last
               possible destination word, varying dither phases and
               rows from disjoint worker bands. Repeat ending on the
               depth boundary and crossing it, with interpolated Z. */
            w = (1 + (trial & 31) + n - 1) / n;
            h = 1 + (trial / 32) % 8;
            if (t >= blended) {
                /* Four blend modes with and without dither. Include
                   partial segments and lanes in different worker bands. */
                w = (1 + ((t - blended) >> 3) + n - 1) / n;
                x = JBI_VRAM_W - w;
            } else if (trial < short_rows + 256)
                x = JBI_VRAM_W - w;
            else if (trial < short_rows + 512)
                x = 517 - w;
            else
                x = 517 - range(1, w);
            y = (trial & 8) ? JBI_VRAM_H - h : range(1, 240);
        } else if (trial >= 0) {
            /* Every length through four segments, then the first
               length outside. The right edge is vertical, just
               inside the last covered pixel at fractional scales. */
            w = (1 + trial / 32 + n - 1) / n;
            h = 1;
            x = (trial & 16) ? 517 - range(1, w) : JBI_VRAM_W - w;
            y = range(1, 249);
        } else if (groups) {
            w = range(200, 400);
            h = range(1, 4);
            x = 517 - range(1, w);
            y = range(0, 250);
        }
        if (next() % 4 == 0) {
            rows.shift = range(0, 2);
            rows.count = range(2, 5);
            rows.index = range(0, rows.count - 1);
        }
        random_state(&p, x, y, w, h);
        if (t >= affine) {
            random_tri(&p, x, y, w, h, 0);
            p.flags = JBI_F_GOURAUD | JBI_F_TEXTURED;
            p.depth = ((t - affine) & 16) ? 8 : 4;
            p.dither = 1;
            p.check_mask = 0;
            p.tex.tpx = 960;
            p.tex.tpy = 0;
            p.tex.clut = palettes + 512 - (1 << p.depth);
            p.tex.and_x = (t & 4) ? 247 : 255;
            p.tex.or_x = (t & 4) ? 8 : 0;
            p.tex.and_y = 255;
            p.tex.or_y = 0;
            for (int j = 0; j < 3; ++j) {
                p.u.tri.v[j].x = j ? x + w : x - 64;
                p.u.tri.v[j].y = j == 2 ? y + h : y;
            }
            if (n > 1) {
                p.dither = (t >> 1) & 1;
                p.check_mask = (t >> 2) & 1;
                if (t & 8) {
                    p.flags |= JBI_F_DEPTH;
                    p.zmode = JBI_Z_VERTS;
                    p.zexp = 8;
                }
                for (int j = 0; j < 3; ++j) {
                    jbi_vertex *v = &p.u.tri.v[j];

                    p.u.tri.qx[j] = v->x * 256 + range(-64, 64);
                    p.u.tri.qy[j] = v->y * 256 + range(-64, 64);
                    p.zq[j] = 64 + 31 * j;
                    v->r = v->g = v->b = j == 1 ? 255 : j == 2 ? 0 : range(1, 254);
                    if ((t & 32) && j == t % 3)
                        v->b ^= 63;
                    if (t & 64)
                        v->g = 255 - v->g;
                }
            }
        } else if (t >= sprites) {
            /* A clipped sprite in the last four VRAM words, or one
               texel beyond the group. Include flipped origins wrapping
               through zero, split worker bands and partial depth rows. */
            int clip = range(0, 7);

            random_rect(&p, x, y, w, h);
            p.flags = JBI_F_TEXTURED | JBI_F_DEPTH | (t & 1 ? JBI_F_SEMI : 0) |
                      (t & 2 ? JBI_F_RAW : 0);
            p.zmode = JBI_Z_FAR;
            p.depth = 4;
            p.tex.tpx = (t & 32) ? 960 : 961;
            p.tex.tpy = 256;
            p.tex.clut = palettes + 512 - 16;
            p.tex.and_x = (t & 8) ? 247 : 255;
            p.tex.or_x = (t & 8) ? 8 : 0;
            p.tex.and_y = 255;
            p.tex.or_y = 0;
            p.u.rect.x = x - clip;
            p.u.rect.y = y;
            p.u.rect.w = w + clip;
            p.u.rect.h = h;
            p.u.rect.u = p.flip_x ? (255 + clip) & 255 : 240 - clip;
            p.u.rect.v = 255;
        } else if (t >= direct) {
            /* Cover the regular eight-pixel row and the other segment
               lengths in the portable perspective loop. */
            static const int lengths[] = {2, 4, 16, 64};
            int extra_span = t - direct - 192;

            span = extra_span < 0 ? 8 : lengths[extra_span / 32];
            random_tri(&p, x, y, w, h, 1);
            p.depth = 15;
            p.flags = (uint8_t)(JBI_F_GOURAUD | JBI_F_TEXTURED | (t & 1 ? JBI_F_PERSP : 0) |
                                (t & 4 ? JBI_F_SEMI : 0) | (p.flags & JBI_F_DEPTH));
            p.tex.tpx = 960;
            p.tex.tpy = 256;
            p.tex.and_x = 63;
            p.tex.and_y = 31;
            p.tex.or_x = 0;
            p.tex.or_y = 224;
            p.tex.clut = NULL;
            for (int a = 0; a < 3; ++a) {
                jbi_vertex *v = &p.u.tri.v[a];

                v->x = a == 1 ? x + w + 10 : x - 10;
                v->y = a == 2 ? y + h + 10 : y - 2;
                p.u.tri.qx[a] = v->x * 256;
                p.u.tri.qy[a] = v->y * 256;
                p.u.tri.z[a] = range(512, 8191);
                if (t & 8)
                    p.u.tri.pattr[a][1] = (uint8_t)(v->v = 255);
            }
        } else if (trial >= 0) {
            int grouped = trial >= short_rows;
            int len = grouped ? w * n : 1 + trial / 32;
            int blend = t >= blended || (lighting && (t & 8));

            span = n == 1 ? 4 : 8;
            if (!grouped)
                rows = (jbi_rows){4, 1, 0};
            p.kind = JBI_PRIM_TRI;
            p.flags = JBI_F_GOURAUD | JBI_F_TEXTURED | JBI_F_PERSP | JBI_F_DEPTH;
            p.depth = (trial & 1) ? 4 : 8;
            p.dither = (trial >> 1) & 1;
            p.check_mask = grouped ? 0 : (trial >> 2) & 1;
            if (blend) {
                int mode = t - (lighting ? neutral : blended);

                p.flags = JBI_F_GOURAUD | JBI_F_TEXTURED | JBI_F_PERSP | JBI_F_SEMI;
                p.semi_mode = mode & 3;
                p.dither = (mode >> 2) & 1;
                p.depth = 4;
            }
            p.tex.tpx = 960;
            p.tex.tpy = y < 256 ? 256 : 0;
            p.tex.clut = palettes + 512 - (1 << p.depth);
            p.tex.and_x = p.tex.and_y = 255;
            p.tex.or_x = p.tex.or_y = 0;
            p.zmode = (grouped ? trial >= short_rows + 256 && !blend : trial & 8)
                          ? JBI_Z_VERTS
                          : JBI_Z_NONE;
            if (lighting && (t & 4))
                p.flags &= (uint8_t)~JBI_F_DEPTH;
            p.zexp = 8;
            for (int j = 0; j < 3; ++j) {
                jbi_vertex *v = &p.u.tri.v[j];

                v->x = j ? x + w : x - 64;
                v->y = j == 2 ? y + h + 1 : y - 1;
                p.u.tri.qx[j] = j ? x * 256 + len * 256 / n : v->x * 256;
                p.u.tri.qy[j] = v->y * 256;
                p.zq[j] = p.u.tri.z[j] = range(512, 8191);
                if (grouped && (trial & 32))
                    p.zq[j] <<= 8;
                for (k = 0; k < 5; ++k)
                    p.u.tri.pattr[j][k] = (uint8_t)attr();
                if (lighting) {
                    /* The affine and perspective colours can disagree
                       after clipping. Perturb just one channel at one
                       vertex in some of the perspective records. */
                    uint8_t *a = p.u.tri.pattr[j];

                    a[3] = a[4] = a[2];
                    if ((t & 64) && j == t % 3)
                        a[2 + t / 3 % 3] ^= 127;
                    else if (!(t & 64))
                        v->g = 255;
                }
            }
        } else if (t >= count) {
            /* Same W, and ratios 2^2 and 2^16 between the W planes.
               Include clipped tails and spans crossing chunk boundaries. */
            int shift = t % 3 == 0 ? 0 : t % 3 == 1 ? 1 : 8;

            p.flags |= JBI_F_TEXTURED | JBI_F_PERSP | JBI_F_DEPTH;
            if (p.depth == 0) {
                p.depth = 15;
                p.tex.and_x = p.tex.and_y = 255;
            }
            p.zmode = JBI_Z_VERTS;
            p.zexp = 8;
            span = n == 1 ? 4 : 8;
            random_tri(&p, x, y, w, h, next() & 1);
            if (groups) {
                p.flags = (uint8_t)((p.flags | JBI_F_GOURAUD) & ~JBI_F_RAW);
                p.tex.tpy = 256;
                p.tex.clut = palettes;
                for (int j = 0; j < 3; ++j) {
                    p.u.tri.v[j].x = x + (j == 1 ? w + 24 : -16);
                    p.u.tri.v[j].y = y + (j == 2 ? h + 6 : -1);
                    p.u.tri.qx[j] = p.u.tri.v[j].x * 256 + range(-64, 64);
                    p.u.tri.qy[j] = p.u.tri.v[j].y * 256 + range(-64, 64);
                }
            }
            for (int j = 0; j < 3; ++j) {
                p.u.tri.z[j] = groups ? range(512, 16383) : range(64, 65535);
                p.zq[j] = p.u.tri.z[j] << shift;
            }
        } else if (next() % 4 == 0)
            random_rect(&p, x, y, w, h);
        else
            random_tri(&p, x, y, w, h, next() & 1);
        for (k = 0; k < 2; ++k) {
            if (n == 1) {
                jbi_target g;

                g.vram = s.pix[k];
                g.dither_off = 0;
                g.persp = 1;
                g.persp_span = span;
                g.palettes = palettes;
                g.zplane = s.z[k];
                g.zw = s.zw;
                (k == 0 ? jbi_raster_prim : jbi_raster_prim_scalar)(&p, &rows, &g);
            } else {
                jbi_hires g;

                g.pix = s.pix[k];
                g.scale = n;
                g.width = s.width;
                g.dither = 1;
                g.dither_col = cols;
                g.vram = vram1x;
                g.persp_span = span;
                g.palettes = palettes;
                g.zplane = s.z[k];
                g.zw = s.zw;
                g.replicated = t >= direct && t < sprites && k == 0;
                g.top = g.end = 0;
                (k == 0 ? jbi_raster_prim_hires : jbi_raster_prim_hires_scalar)(&p, &rows, &g);
            }
        }
        at = differs(&s, x, y, w, h);
        if (at >= 0) {
            ++failures;
            printf("FAIL %dx, primitive %d (kind %d, flags %02x, depth %d, blend %d, dither %d, "
                   "span %d, window %d,%d %dx%d): row %lld differs from the scalar loops'\n",
                   n, t, p.kind, p.flags, p.depth, p.semi_mode, p.dither, span, x, y, w, h, at);
            memcpy(s.pix[1], s.pix[0], pixels * 2); /* go on from equal ones */
            memcpy(s.z[1], s.z[0], zpixels * 4);
        }
    }
    if (memcmp(s.pix[0], s.pix[1], pixels * 2) != 0 || memcmp(s.z[0], s.z[1], zpixels * 4) != 0) {
        ++failures;
        printf("FAIL %dx: pixels outside the clip windows differ\n", n);
    }
    printf("%dx: %d primitives, %d failures\n", n, t, failures);
    for (k = 0; k < 2; ++k) {
        free(s.pix[k]);
        free(s.z[k]);
    }
    free(cols);
    return failures;
}

#if JBI_SIMD
/* Every channel, modulation value and dither offset. Four consecutive
   columns in the first two matrix rows give all eight offsets. Keep
   bit 15 set so that even a black texel writes a pixel. */
static int check_dither(const uint16_t *vram)
{
    jbi_rec_draw d = {0};
    jbi_vspan c;
    jbi_vbuf b;
    uint16_t out[128];

    d.mode = JBI_RM_PERSP | JBI_RM_GOURAUD | JBI_RM_DITHER;
    d.tpy = 256;
    d.clut = JBI_REC_NO_CLUT;
    for (int t = -1; t < 32; ++t) {
        d.depth = t < 0 ? 0 : 15;
        if (!jbi_vspan_setup(&c, &d, out, 1, vram, NULL, NULL, 0, 0))
            return 1;
        for (int start = 0; start < 256; start += 32) {
            for (int x = 0; x < 128; ++x) {
                b.texel[x] = (uint16_t)(t < 0 ? 0 : 0x8000 | t * 0x421);
                b.c[0][x] = b.c[1][x] = b.c[2][x] = (uint16_t)(start + x / 4);
            }
            for (int y = 0; y < 2; ++y) {
                c.shade(&c, &b, b.texel, out, NULL, y, 0, 128);
                for (int x = 0; x < 128; ++x) {
                    int colour = start + x / 4, offset = jbi_dither_matrix[y][x & 3];
                    int v = (t < 0 ? colour : t * colour / 16) + offset;
                    int channel = (v < 0 ? 0 : v > 255 ? 255 : v) >> 3;

                    if (out[x] != (channel * 0x421 | (t < 0 ? 0 : 0x8000))) {
                        printf("FAIL dither %d, texel %d, colour %d\n", offset, t, colour);
                        return 1;
                    }
                }
            }
        }
    }
    return 0;
}

/* Keep the attributes themselves so a transparent texel or a small
   change in colour hidden by modulation can't hide a bad step. */
enum { LONG_ROW = 2 * JBI_VCHUNK + 64 };

static void keep_values(const jbi_vspan *c, const jbi_vbuf *b, const uint16_t *texels,
                        uint16_t *dst, uint32_t *zrow, int y1x, int x, int n)
{
    (void)zrow;
    (void)y1x;
    if (c->depth != 15 || c->scale == 1)
        memcpy(dst + x, b->uv, (size_t)n * 2);
    memcpy(dst + 4 * LONG_ROW + x, texels, (size_t)n * 2);
    if (c->gouraud)
        for (int k = 0; k < 3; ++k)
            memcpy(dst + (k + 1) * LONG_ROW + x, b->c[k], (size_t)n * 2);
}

/* Both default spans, both attribute counts, short final segments of
   every length, including at a chunk boundary. Vary W across the word
   boundary and the limits of the fast quotient, including W < 2^30.
   The reference evaluates both endpoints afresh for each pixel. */
static int check_values(const uint16_t *vram, uint16_t *out, int bits)
{
    static const int shifts[] = {0, 1, 22, 33, 34, 40, 62, 63, 64, 72};
    jbi_vspan c = {0};

    c.dst = out;
    c.tpy = 256;
    c.page = vram + c.tpy * JBI_VRAM_W;
    c.and_u = c.and_v = 255;
    c.and_uv = jbi_v16_set1(0xffff);
    c.shade = keep_values;
    enum { GROUPS_START = 2640 + 640 + 320, PER_SCALE = 3 * 128, PER_COUNT = 8 * PER_SCALE };
    for (int t = 0; t < GROUPS_START + 3 * PER_COUNT; ++t) {
        jbi_persp pp = {0};
        jbi_persp_rec rec;
        jbi_i128 row[JBI_PERSP_ATTRS + 1];
        jbi_vpersp_fn draw;
        int sh = shifts[t / 4 % 10], frac;
        int64_t bias;
        int len = 1 + (t / 40 % 8) + (t / 320 % 2 ? JBI_VCHUNK : 0);

        c.scale = t & 1 ? 1 : 3;
        c.gouraud = (t >> 1) & 1;
        /* The last pair of words, wrapping pages and odd origins. */
        c.tpx = JBI_VRAM_W - 2 + (t % 3 == 0);
        c.depth = (t >= 2000 && (t < 2640 || (t & 16))) ? 15 : t % 5 < 2 ? 4 : 8;
        /* Straddle the 15-bit gather threshold and every tail of a
           32-pixel group, at even and odd page origins. */
        if (t >= 2640 + 640 && t < GROUPS_START) {
            c.depth = 15;
            len = 12 + (t / 2) % 40;
        }
        if (t >= GROUPS_START) {
            /* Every tail after two groups and after two complete
               chunks, with coloured, flat and neutral lighting. */
            int trial = (t - GROUPS_START) % PER_COUNT;

            c.scale = 1 + trial / PER_SCALE;
            c.gouraud = (t - GROUPS_START) / PER_COUNT != 1;
            c.tpx = JBI_VRAM_W - 2;
            c.depth = (int[]){4, 8, 15}[trial / 128 % 3];
            len = (trial & 64 ? 2 * JBI_VCHUNK : c.scale == 1 ? 64 : 128) + 1 + trial % 64;
        }
        frac = c.scale == 1 ? JBI_REC_FRAC : JBI_REC_HF;
        bias = (int64_t)1 << (frac - 16);
        c.width = c.scale * JBI_VRAM_W;
        if (c.scale > 1)
            c.inv = jbi_v16_set1((65535 + c.scale) / c.scale);
        c.tpx_lanes = jbi_v16_set1(c.tpx);
        c.clut = c.depth == 15 ? NULL : palettes + 512 - (1 << c.depth);
        pp.span = c.scale == 1 ? 4 : 8;
        pp.count = c.gouraud ? 5 : 2;
        if (t < 2640) {
            pp.a[0] = jbi_w_shl(jbi_w_from64((1 << 30) + range(-100, 100)), sh);
            pp.gx[0] = jbi_w_shl(jbi_w_from64(range(-1000, 1000)), sh);
            for (int k = 1; k <= pp.count; ++k) {
                int64_t start = (int64_t)attr() << 30;
                int64_t step = (int64_t)range(-255, 255) * (1 << 30) / len;

                pp.a[k] = jbi_w_shl(jbi_w_from64(start + range(-50000, 50000)), sh);
                pp.gx[k] = jbi_w_add(jbi_w_shl(jbi_w_from64(step), sh), jbi_w_from64(next()));
                pp.hi[k - 1] = 255;
            }
            for (int k = 0; k <= pp.count; ++k)
                pp.gs[k] = jbi_w_mul32(pp.gx[k], pp.span);
        } else {
            /* Row zero through x = 575 is inside. The anchor is to
               the right and above or below it. Keep the fractional
               coordinates so A need not be divisible by 256. */
            int64_t X[] = {700 * 256 + 13, -220 * 256 + 27, 700 * 256 + 13};
            int64_t Y[] = {-12 * 256 + 7, -12 * 256 + 7, 52 * 256 + 39};
            jbi_prim p = {0};

            for (int k = 0; k < 3; ++k) {
                if (t & 4)
                    Y[k] = -Y[k];
                p.u.tri.z[k] = t & 8 ? 65000 - 3 * k : range(32, 65000);
                for (int v = 0; v < 5; ++v)
                    p.u.tri.pattr[k][v] = (uint8_t)attr();
                if (t >= GROUPS_START + 2 * PER_COUNT) {
                    uint8_t *a = p.u.tri.pattr[k];

                    a[3] = a[4] = a[2];
                }
            }
            if (!jbi_persp_rec_setup(&rec, &p, X, Y, c.gouraud, pp.span) ||
                !jbi_persp_fits64(&rec)) {
                printf("FAIL setting up bounded perspective row %d\n", t);
                return 1;
            }
            /* The selector must set up the row from the record alone. */
            memset(&pp, 0, sizeof pp);
        }
        draw = jbi_vspan_persp_select(&c, &pp, t < 2640 ? NULL : &rec, bits);
        draw(&c, &pp, 0, 0, len, NULL);
        if (t >= 2640)
            jbi_persp_planes(&pp, &rec);
        jbi_persp_row(&pp, 0, row);
        for (int x = 0; x < len; ++x) {
            int i = x - x % pp.span, j = i + pp.span < len ? i + pp.span : len - 1;
            long long a[5], b[5];
            int uv[2] = {0}, texel;

            jbi_persp_at(&pp, row, i, frac, bias, a);
            jbi_persp_at(&pp, row, j, frac, bias, b);
            for (int k = 0; k < pp.count; ++k) {
                long long step = i == j ? 0 : (b[k] - a[k]) / (j - i);
                long long v = a[k] + step * (x - i);
                int got;

                if (k < 2) {
                    uv[k] = (int)((v * c.scale) >> frac);
                    if (c.depth == 15 && c.scale > 1)
                        continue;
                    got = (out[x] >> (8 * k)) & 255;
                } else {
                    got = out[(k - 1) * LONG_ROW + x];
                }
                if (got != v >> frac) {
                    printf("FAIL perspective row %d, length %d, pixel %d, attribute %d\n", t, len, x, k);
                    return 1;
                }
            }
            if (c.depth == 15) {
                int col = (c.tpx * c.scale + uv[0]) % c.width;

                texel = c.scale == 1 ? c.page[uv[1] * c.width + col]
                                     : out[(c.tpy * c.scale + uv[1]) * c.width + col];
            } else {
                int bit = (out[x] & 255) * c.depth;
                int col = (c.tpx + bit / 16) & (JBI_VRAM_W - 1);
                int w = c.page[(out[x] >> 8) * JBI_VRAM_W + col];

                texel = c.clut[(w >> (bit % 16)) & ((1 << c.depth) - 1)];
            }
            if (out[4 * LONG_ROW + x] != texel) {
                printf("FAIL %d-bit texel, row %d, pixel %d\n", c.depth, t, x);
                return 1;
            }
        }
    }
    return 0;
}

/* A Q40 unit either side of a colour boundary in the last pixel.
   Its distance is enough for the remainder of the scaled step to
   borrow from the next bit, even with the smallest nonzero gradient. */
static int check_affine_ties(void)
{
    jbi_rec_draw d = {0};
    uint16_t out[64];
    jbi_vspan c;

    d.mode = JBI_RM_GOURAUD | JBI_RM_Q16;
    for (int n = 2; n <= 8; ++n) {
        if (!jbi_vspan_setup(&c, &d, out, n, NULL, NULL, NULL, 0, 0))
            return 1;
        for (int sign = -1; sign <= 1; sign += 2) {
            int64_t step = (sign * (1 << 28) - (sign < 0 ? n - 1 : 0)) / n;

            for (int k = 0; k < 3; ++k) {
                jbi_vspan_range(&c, k, 0, 255);
                jbi_vspan_step(&c, k, step);
            }
            for (int error = -1; error <= 1; ++error) {
                int64_t start = ((int64_t)80 << 40) - 32 * step + error;
                int64_t a[5] = {start, start, start, 0, 0};

                c.affine(&c, 0, 0, 33, a, NULL);
                for (int x = 0; x <= 32; ++x) {
                    if (out[x] != ((start + x * step) >> 43) * 0x421) {
                        printf("FAIL affine tie at %dx, sign %d, error %d, x %d\n",
                               n, sign, error, x);
                        return 1;
                    }
                }
            }
        }
    }
    return 0;
}

/* A step towards an integer from one Q22 unit on either side.
   A positive inexact step must still fall short in the last pixel.
   Check the sub-texel address at every scale against Q40 stepping. */
static int check_ties(uint16_t *out, int bits)
{
    jbi_vspan c = {0};
    jbi_persp pp = {0};

    c.dst = out;
    c.depth = 15;
    c.and_u = c.and_v = 255;
    c.and_uv = jbi_v16_set1(0xffff);
    c.shade = keep_values;
    pp.span = 8;
    pp.count = 2;
    pp.a[0] = jbi_w_from64((int64_t)1 << 30);
    pp.hi[0] = pp.hi[1] = 255;
    for (int n = 2; n <= 8; ++n) {
        int at = 16 * n;

        c.scale = n;
        c.width = n * JBI_VRAM_W;
        c.inv = jbi_v16_set1((65535 + n) / n);
        for (int y = at - 1; y <= at + 1; ++y)
            for (int x = at - 1; x <= at + 1; ++x)
                out[y * c.width + x] = (uint16_t)(1 + (y - at + 1) * 3 + x - at + 1);
        for (int d = 1; d <= 7; ++d) {
            long long a[2], b[2];
            jbi_vpersp_fn draw;

            for (int k = 1; k <= 2; ++k) {
                int q = (16 << 22) + (k == 1 ? -1 : 1);

                pp.a[k] = jbi_w_from64((int64_t)(q - 64) * 256);
                pp.gx[k] = jbi_w_from64(k == 1 ? (255 + d) / d : -1);
                pp.gs[k] = jbi_w_mul32(pp.gx[k], pp.span);
            }
            draw = jbi_vspan_persp_select(&c, &pp, NULL, bits);
            draw(&c, &pp, 0, 0, d + 1, NULL);
            jbi_persp_at(&pp, pp.a, 0, 40, 1 << 24, a);
            jbi_persp_at(&pp, pp.a, d, 40, 1 << 24, b);
            for (int i = 0; i <= d; ++i) {
                int u = (int)((n * (a[0] + (b[0] - a[0]) / d * i)) >> 40);
                int v = (int)((n * (a[1] + (b[1] - a[1]) / d * i)) >> 40);

                if (out[4 * LONG_ROW + i] != out[c.width * v + u]) {
                    printf("FAIL perspective tie at %dx, length %d, pixel %d\n", n, d, i);
                    return 1;
                }
            }
        }
    }
    return 0;
}

/* The numerator and W across both word boundaries, including cases
   in which the quotient needs fewer than 40 bits of the numerator,
   all of them, or more than fit. A single marked pixel uses the same
   endpoint as the scalar definition. */
static int check_depth_values(void)
{
    jbi_depth_rec zr = {0};
    jbi_persp zp = {0};
    jbi_i128 one = jbi_w_from64(1);

    zr.lo = 1;
    zr.hi = INT32_MAX;
    zr.frac = 22;
    for (int n = 0; n <= 126; ++n) {
        zr.n = jbi_w_words(jbi_w_sub(jbi_w_shl(one, n), one));
        for (int w = 0; w <= 126; ++w) {
            uint32_t z = JBI_ZMARK;
            int64_t v;

            zp.a[0] = jbi_w_sub(jbi_w_shl(one, w), one);
            zp.span = (n ^ w) & 1 ? 8 : 12; /* 12 always uses the baseline */
            zr.c = w & 15;
            v = jbi_depth_eval(&zr, zp.a[0]);
            jbi_vspan_zrow(&zr, &zp, NULL, &z, 1, 0, 0, 1);
            if (z != jbi_depth_bits((uint64_t)v, zr.frac)) {
                printf("FAIL depth quotient, Zc %d bits, W %d bits\n", n, w);
                return 1;
            }
        }
    }
    return 0;
}

/* Compact planes, both signs of the step, wide and narrow gradients,
   complete and clipped segments across two chunk boundaries. Compare
   unmarked pixels too. */
static int check_depth_rows(void)
{
    const int64_t x[3] = {-32 * 256, 960 * 256, -32 * 256};
    const int64_t y[3] = {-4 * 256, -4 * 256, 320 * 256};
    const int32_t depths[][3] = {{1, 4, 8}, {917504, 32768, 65536}, {3, 4096, 17}};
    enum { WIDTH = 2 * JBI_VCHUNK + 36 };
    uint32_t actual[WIDTH], expected[WIDTH];

    for (int d = 0; d < 3; ++d) {
        for (int span = 4; span <= 64; span *= 2) {
            jbi_depth_rec zr;
            jbi_persp zp;
            jbi_vdepth v;

            if (!jbi_depth_rec_setup(&zr, x, y, depths[d], 8, span))
                return 1;
            jbi_persp_planes(&zp, &zr.w);
            jbi_vspan_zprepare(&v, &zr, &zp);
            if (!v.n) {
                printf("FAIL expected compact depth plane %d\n", d);
                return 1;
            }
            for (int len = 1; len < WIDTH - 3; ++len) {
                int xr = 3 + len, zw = len % 3 ? WIDTH : xr - len % span;

                /* Only this triangle's pixels inside the depth plane
                   can have outstanding marks. */
                for (int i = 0; i < WIDTH; ++i) {
                    int mark = i >= 3 && i < xr && i < zw && (i + len) % 23 < 10;

                    actual[i] = expected[i] = mark ? JBI_ZMARK : JBI_DEPTH_FAR;
                }
                jbi_zrow_resolve(&zr, &zp, expected, zw, 1, 3, xr);
                jbi_vspan_zrow(&zr, &zp, &v, actual, zw, 1, 3, xr);
                if (memcmp(actual, expected, sizeof actual)) {
                    printf("FAIL depth row %d, span %d, len %d, width %d\n", d, span, len, zw);
                    return 1;
                }
            }
        }
    }
    return 0;
}

/* A constant endpoint isolates the integer-to-binary32 conversion.
   Cover every remainder at every bit length, both tie directions and
   carries across powers of two. Clip inside a segment. */
static int check_rounding(void)
{
    jbi_depth_rec zr = {0};
    jbi_persp zp = {0};

    for (int bits = 1; bits <= 31; ++bits) {
        uint32_t top = 1u << bits;

        for (uint32_t i = 1; i < top && i <= 256; ++i) {
            uint32_t z[10], v = top - i;
            int end = 1 + (int)(i % 10);

            zp.span = i & 1 ? 4 : 8;
            zr.frac = i & 2 ? JBI_DEPTH_FAST_LO : JBI_DEPTH_FAST_HI;
            zr.lo = zr.hi = (int32_t)v;
            for (int x = 0; x < 10; ++x)
                z[x] = x == 3 ? JBI_DEPTH_FAR : JBI_ZMARK;
            jbi_vspan_zrow(&zr, &zp, NULL, z, end, 0, 0, 10);
            for (int x = 0; x < 10; ++x) {
                uint32_t want = x < end ? jbi_depth_bits(v, zr.frac) : JBI_ZMARK;

                if (z[x] != (x == 3 ? JBI_DEPTH_FAR : want)) {
                    printf("FAIL depth %u, frac %d, pixel %d\n", v, zr.frac, x);
                    return 1;
                }
            }
        }
    }
    return 0;
}
#endif

/* At 3x let gx = 1, so 3 sx = 2^28 - 1. At an anchor of
   (3, 0) the offset -259 gives floor(-259 sx / 256) = -sx - 2^20.
   The bias cancels. In scaled units the low 28 bits are therefore
   1 - x before borrowing. Clipping to either side of x = 2 makes a
   single origin possible, but straddling it requires the fallback. */
static int check_q16_borrow(void)
{
    jbi_htri_rec r = {0};
    uint32_t a[15];

    r.n = 3;
    r.ax = 3;
    r.sx[0].lo = (1u << 28) / 3;
    for (int x0 = 0; x0 <= 4; ++x0) {
        for (int x1 = x0; x1 <= 6; ++x1) {
            int constant = x0 >= 2 || x1 < 2;

            r.d.x0 = x0;
            r.d.x1 = x1;
            if (jbi_htri_q16(a, &r, 0, 1) != constant) {
                printf("FAIL affine plane borrow selection, x = %d..%d\n", x0, x1);
                return 1;
            }
            for (int x = x0; constant && x <= x1; ++x) {
                uint32_t want = (uint32_t)((3 << 15) + 16 * (x - 1 - (x >= 2)));

                if (a[0] + a[5] * (uint32_t)x != want || a[10] != 0) {
                    printf("FAIL affine plane borrow, x = %d in %d..%d\n", x, x0, x1);
                    return 1;
                }
            }
        }
    }
    return 0;
}

/* A difference of 248 over 31/256 of a pixel is exactly 2^11.
   Straddle the scaled Q16 cutoff in both directions on each axis. */
static int check_gradients(void)
{
    jbi_prim p = {0};
    jbi_pass pass = {0};
    jbi_htri_rec rec;

    p.kind = JBI_PRIM_TRI;
    p.flags = JBI_F_GOURAUD;
    p.clip_x1 = p.clip_y1 = 63;
    p.u.tri.v[1].x = p.u.tri.v[2].y = 1;
    p.u.tri.qx[1] = p.u.tri.qy[2] = 31;
    for (int n = 2; n <= 8; ++n) {
        pass.scale = n;
        for (int k = 0; k <= 3; ++k) {
            for (int a = 247; a <= 249; ++a) {
                int want = a < 248;

                for (int v = 0; v < 3; ++v)
                    p.u.tri.v[v].r = ((v == 1 + (k & 1)) != (k >= 2)) ? a : 0;
                if (!jbi_rec_htri(&rec, &p, &pass) || ((rec.d.mode & JBI_RM_Q16) != 0) != want) {
                    printf("FAIL scaled affine gradient at %dx, case %d, difference %d\n", n, k, a);
                    return 1;
                }
            }
        }
    }
    return 0;
}

int main(void)
{
    uint16_t *vram = malloc((size_t)JBI_VRAM_W * JBI_VRAM_H * 2);
    int i, failures = 0;

    if (vram == NULL)
        return 2;
    for (i = 0; i < JBI_VRAM_W * JBI_VRAM_H; ++i)
        vram[i] = word();
    for (i = 0; i < 512; ++i)
        palettes[i] = word();
    printf("vector spans: %s\n", JBI_SIMD ? "yes" : "no");
    failures += check_gradients();
    failures += check_q16_borrow();
    failures += run(1, 60000, vram);
    failures += run(2, 30000, vram);
    failures += run(3, 20000, vram);
    failures += run(8, 4000, vram);
    failures += run(4, 12000, vram);
    for (int n = 5; n <= 7; ++n)
        failures += run(n, 5000, vram);
#if JBI_SIMD
    /* Give every available width the same rows, even on a CPU where
       the primitive test above always selects the widest. */
    jbi_vspan c = {0};
    jbi_persp pp = {0};
    jbi_vpersp_fn last = NULL;
    uint64_t seed = rng;

    /* The output precedes the 15-bit texture at every scale. */
    size_t pixels = 64u * JBI_VRAM_W * JBI_VRAM_H;
    uint16_t *out = malloc(pixels * sizeof *out);

    if (out == NULL) {
        free(vram);
        return 2;
    }
    for (size_t j = 2u * JBI_VRAM_W * JBI_VRAM_H; j < pixels; ++j)
        out[j] = word();

    c.scale = 1;
    pp.span = 4;
    for (int bits = 128; bits <= 512; bits *= 2) {
        jbi_vpersp_fn draw = jbi_vspan_persp_select(&c, &pp, NULL, bits);

        if (draw != last) {
            printf("perspective rows: %s\n",
                   bits == 512 ? "AVX-512" : bits == 256 ? "AVX2" : "baseline");
            rng = seed;
            failures += check_values(vram, out, bits);
            failures += check_ties(out, bits);
            last = draw;
        }
    }
    free(out);
    failures += check_dither(vram);
    failures += check_affine_ties();
    failures += check_depth_values();
    failures += check_depth_rows();
    failures += check_rounding();
#endif
    free(vram);
    return failures != 0;
}
