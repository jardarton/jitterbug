/* Hidden scaled rows, including conditional colour and depth writes.
   A second backend with a writable 1x pointer draws the complete list. */
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "raster/visibility.h"
#include "soft/soft_state.h"

enum { PREFIX = 101, X = 3, Y = 7, END = 43 };

enum { ENDS, CLUT4, BLEND, CHECK_MASK, HOLES, STP, SEMI_SOLID, NO_DEPTH, DIRECT, LOW_ONLY, MODES };

static jbi_prim triangle(void)
{
    const jbi_vertex v[3] = {
        {2, 6, 201, 110, 26, 1, 2}, {91, 6, 20, 60, 180, 17, 1}, {2, 48, 40, 50, 99, 2, 19}};
    jbi_prim p = {0};

    p.kind = JBI_PRIM_TRI;
    p.flags = JBI_F_GOURAUD | JBI_F_DEPTH;
    p.clip_x0 = X;
    p.clip_x1 = X + 63;
    p.clip_y0 = p.row0 = Y;
    p.clip_y1 = p.row1 = END;
    p.zmode = JBI_Z_VERTS;
    p.dither = 1;
    p.tex.tpx = 640;
    p.tex.clut_x = 768;
    p.tex.clut_y = 480;
    p.tex.and_x = p.tex.and_y = 31;
    for (int i = 0; i < 3; ++i) {
        p.u.tri.v[i] = v[i];
        p.u.tri.qx[i] = v[i].x * 256 + i * 23;
        p.u.tri.qy[i] = v[i].y * 256 - i * 17;
        p.u.tri.z[i] = p.zq[i] = 53 + 67 * i;
        p.u.tri.pattr[i][0] = v[i].u;
        p.u.tri.pattr[i][1] = v[i].v;
        p.u.tri.pattr[i][2] = v[i].r;
        p.u.tri.pattr[i][3] = v[i].g;
        p.u.tri.pattr[i][4] = v[i].b;
    }
    return p;
}

static void draw(jbi_backend *b, int mode)
{
    jbi_prim p = triangle(), q = p;
    uint16_t clut[256], words[32 * 32];

    for (int i = 0; i < 256; ++i)
        clut[i] = (uint16_t)(1 + i * 68);
    if (mode == HOLES)
        clut[17] = 0;
    if (mode == STP)
        clut[1] |= 0x8000;
    for (int i = 0; i < 32 * 32; ++i)
        words[i] = 0x1111;
    b->load(b, 768, 480, 256, 1, clut, (jbi_mask){0, 0});
    b->load(b, 640, 0, 32, 32, words, (jbi_mask){0, 0});
    b->clear_cache(b);

    /* A long queue with a mixture of both edge orientations, thin
       triangles and spans crossing one or more bitmap words. */
    for (int i = 0; i < PREFIX; ++i) {
        jbi_prim t = p;

        t.clip_x1 = X + i % 64;
        t.clip_y1 = t.row1 = Y + i % 13;
        t.u.tri.qx[0] -= i;
        if (i & 1) {
            t.u.tri.qx[1] = p.u.tri.qx[2];
            t.u.tri.qx[2] = p.u.tri.qx[1];
            t.u.tri.qy[1] = p.u.tri.qy[2];
            t.u.tri.qy[2] = p.u.tri.qy[1];
            t.u.tri.v[1] = p.u.tri.v[2];
            t.u.tri.v[2] = p.u.tri.v[1];
        }
        b->submit(b, &t);
    }
    p.set_mask = 0x8000;
    if (mode == ENDS) {
        p.flags |= JBI_F_TEXTURED | JBI_F_PERSP;
        p.depth = 4;
    }
    b->submit(b, &p);
    q.zmode = JBI_Z_FAR;
    q.flags = JBI_F_DEPTH;
    q.u.tri.v[0].r = 8;
    if (mode == ENDS) {
        q.clip_y1 = q.row1 = 15;
        b->submit(b, &q);
        q.clip_y0 = q.row0 = 34;
        q.clip_y1 = q.row1 = END;
    }
    if (mode == CLUT4 || mode == HOLES || mode == STP || mode == SEMI_SOLID || mode == DIRECT) {
        q.flags |= JBI_F_TEXTURED | JBI_F_RAW;
        q.depth = mode == DIRECT ? 15 : (mode == HOLES || mode == SEMI_SOLID) ? 8 : 4;
    }
    if (mode == BLEND || mode == STP || mode == SEMI_SOLID)
        q.flags |= JBI_F_SEMI;
    if (mode == CHECK_MASK)
        q.check_mask = 1;
    if (mode == NO_DEPTH)
        q.flags = 0;
    if (mode == LOW_ONLY)
        q.flags |= JBI_F_NO_SCALED;
    b->submit(b, &q);
    b->flush(b);
}

/* Inspect the proof while the commands and their bound palettes are
   still in place. A full ring must always select the ordinary path. */
static int proof(jbi_soft *s, int mode, int depth)
{
    jbi_low_history *h = &s->scaled->low;
    int count = PREFIX + 2 + (mode == ENDS);
    int start = (s->head + JBI_SOFT_RING - count) & (JBI_SOFT_RING - 1);
    int hidden = mode == CLUT4 || mode == SEMI_SOLID || (mode == NO_DEPTH && !depth);
    int top = mode == ENDS ? 16 : Y, bottom = mode == ENDS ? 33 : END;
    jbi_rows job = {JBI_SOFT_BAND_SHIFT, 1, 0};

    if (h->runs != 1 || h->kept != count)
        return 1;
    /* Compare each job with a direct walk of the visible interval,
       including jobs with no bands and partially clipped end bands. */
    for (job.count = 1; job.count <= 8; ++job.count) {
        for (job.index = 0; job.index < job.count; ++job.index) {
            const unsigned char *table = jbi_soft_visibility(s, start, count, &job);
            jbi_visible_rows rows;
            int lo = -1, hi = -1;

            if (!table) {
                if (jbi_rows_touch(&job, Y * s->scale, (END + 1) * s->scale - 1))
                    return 1;
                continue;
            }
            memcpy(&rows, table + PREFIX * sizeof rows, sizeof rows);
            for (int y = top * s->scale; !hidden && y < (bottom + 1) * s->scale; ++y)
                if (jbi_rows_owns(&job, y)) {
                    if (lo < 0)
                        lo = y / s->scale;
                    hi = y / s->scale;
                }
            if (rows.bottom != hi || (hi >= 0 && rows.top != lo))
                return 1;
        }
    }
    job.count = 1;
    job.index = 0;
    h->kept = JBI_SOFT_RING;
    const unsigned char *table = jbi_soft_visibility(s, start, count, &job);

    h->kept = count;
    return table != NULL;
}

static int run(int n, int depth, int threads)
{
    jbi_config cfg = {0};
    int scale, failed = 0;
    size_t plane = (size_t)JBI_VRAM_W * JBI_VRAM_H * sizeof(uint16_t);

    cfg.scale = n;
    cfg.threads = threads;
    cfg.exact_1x = cfg.dither = 1;
    cfg.persp_span = 6;
    jbi_backend *b = jbi_soft_create(&cfg, &scale);
    cfg.threads = 1;
    jbi_backend *ref = jbi_soft_create(&cfg, &scale);
    jbi_soft *s = jbi_soft_from(b), *r = jbi_soft_from(ref);

    if (!s || !r || s->scale != n || r->scale != n ||
        (depth && (b->depth(b, 53) != JBI_CREATE_OK || ref->depth(ref, 53) != JBI_CREATE_OK))) {
        failed = 1;
    } else {
        (void)jbi_soft_vram_raw(r);
        for (int mode = 0; mode < MODES; ++mode) {
            /* Cross both bank boundaries with a live queue. */
            s->head = (mode & 1 ? JBI_SOFT_RING : JBI_SOFT_QUEUE_MAX) - 33;
            draw(b, mode);
            draw(ref, mode);
            if (proof(s, mode, depth)) {
                fprintf(stderr, "unexpected coverage at %dx, depth %d, mode %d\n", n, depth, mode);
                failed = 1;
            }
            b->test->resolve(b);
            if (memcmp(s->vram, r->vram, plane) || memcmp(s->hvram, r->hvram, plane * n * n) ||
                (depth && memcmp(s->zplane, r->zplane,
                                 (size_t)53 * n * JBI_VRAM_H * n * sizeof(uint32_t)))) {
                fprintf(stderr, "pixel mismatch at %dx, depth %d, mode %d\n", n, depth, mode);
                failed = 1;
            }
        }
    }
    if (b)
        b->destroy(b);
    if (ref)
        ref->destroy(ref);
    return failed;
}

/* A visibility pass keeps only the bounds and the sorted coordinates
   through n. Check the fields consumed by each interpolation path
   against full setup, including the original anchor and signed area. */
static int resume(jbi_htri_rec *r, jbi_prim p, int n, int64_t area, int perspective)
{
    jbi_pass ps = {n, 1, 1, 8, NULL};
    jbi_htri_rec full;

    p.flags |= JBI_F_TEXTURED | (perspective ? JBI_F_PERSP : 0);
    p.depth = 4;
    r->ax = r->ay = r->pad = -1234567;
    if (!jbi_rec_htri(&full, &p, &ps) || !jbi_rec_htri_draw(r, &p, &ps, area))
        return 0;
    if (((full.d.mode & JBI_RM_PERSP) != 0) != perspective)
        return 0;
    if (!perspective)
        return !memcmp(r, &full, offsetof(jbi_htri_rec, persp));
    return !memcmp(r, &full, offsetof(jbi_htri_rec, sx)) && r->ax == full.ax &&
           r->ay == full.ay && !memcmp(&r->persp, &full.persp, sizeof full.persp);
}

/* A single remaining sample, including bit 63 of an unaligned
   word. Testing a span must leave the hole for the marking pass.
   Neighbouring bits and the spare word must stay untouched. */
static int spans(void)
{
    unsigned char row[32], full[sizeof row];

    for (int l = 0; l < 64; ++l) {
        uint64_t mask = 0;

        for (int e = l; e < 64; ++e) {
            if (jbi_visible_mask(l, e) != mask)
                return 1;
            mask |= UINT64_C(1) << e;
        }
        memset(full, 0, sizeof full);
        for (int x = l; x < 192; ++x) {
            unsigned char bit = (unsigned char)(1u << (x & 7));

            memcpy(row, full, sizeof row);
            full[x >> 3] |= bit;
            if (!jbi_visible_span(row, l, x + 1, 0) || (row[x >> 3] & bit) ||
                !jbi_visible_span(row, l, x + 1, 1) || memcmp(row, full, sizeof row) ||
                jbi_visible_span(row, l, x + 1, 1)) {
                fprintf(stderr, "visibility mismatch on span [%d, %d)\n", l, x + 1);
                return 1;
            }
        }
    }
    return 0;
}

/* Check both sides of the middle vertex, either winding, clipped
   edges, nearly horizontal edges and spans crossing word boundaries.
   Compare the whole bitmap against the ordinary rasteriser's edges. */
static int walk(int n)
{
    static unsigned char space[64 * 8 * 37 + 16], ref[sizeof space];
    const jbi_draw_box box = {X, Y, X + 64, END + 1};
    jbi_visibility v;
    uint32_t state = 57;

    if (!jbi_visibility_init(&v, &box, n, 1, space, sizeof space))
        return 1;
    for (int k = 0; k < 512; ++k) {
        jbi_prim p = triangle();
        jbi_htri_rec r;
        int top = -1, bottom = -1;

        if ((k & 7) == 0) {
            memset(space, 0, sizeof space);
            memset(ref, 0, sizeof ref);
        }
        if (k >= 256) {
            if (k & 16)
                ++p.clip_x0;
            if (k & 32)
                p.clip_x1 = X + 53 / n;
        }
        for (int i = 0; i < 3; ++i) {
            state = state * 1664525u + 1013904223u;
            p.u.tri.qx[i] = (int)(state % (140 * 256)) - 32 * 256;
            p.u.tri.qy[i] = (int)((state >> 12) % (70 * 256)) - 9 * 256;
            if (k >= 256) {
                /* Straddle both limits of the single-word walk,
                   with and without horizontal clipping. */
                int left = X * 256 - 256 / n + (k & 3) - 1;
                int right = X * 256 + 63 * 256 / n + ((k >> 2) & 3) - 1;

                p.u.tri.qx[i] = i == 0 ? left : i == 1 ? right : X * 256 + (k % 60) * 256 / n;
            }
            if ((k & 15) == 1 && i < 2)
                p.u.tri.qy[i] = Y * 256 + i;
            p.u.tri.v[i].x = jbi_q_pixel(p.u.tri.qx[i]);
            p.u.tri.v[i].y = jbi_q_pixel(p.u.tri.qy[i]);
        }
        int64_t area = jbi_htri_shape(&r, &p, n);

        if (!area)
            continue;
        if (!resume(&r, p, n, area, k & 1)) {
            fprintf(stderr, "saved coverage mismatch at %dx, triangle %d\n", n, k);
            return 1;
        }
        jbi_hedges edges = jbi_htri_edges(&r);

        for (int y = r.d.y0; y <= r.d.y1; ++y) {
            unsigned char *row = ref + (v.bits - space) + (y - v.y0) * v.stride;
            int l, end;

            jbi_htri_span(&r, &edges, y * 256, &l, &end);
            for (int x = l - v.x0; x < end - v.x0; ++x) {
                unsigned char bit = (unsigned char)(1u << (x & 7));

                if (!(row[x >> 3] & bit)) {
                    top = top < 0 ? y : top;
                    bottom = y;
                    row[x >> 3] |= bit;
                }
            }
        }
        for (int mark = 0; mark < 2; ++mark) {
            jbi_visible_rows rows = jbi_visible_edges(&r, &v, &edges, mark);

            if (rows.bottom != bottom || (top >= 0 && rows.top != top) ||
                (mark && memcmp(space, ref, sizeof space))) {
                fprintf(stderr, "visibility mismatch at %dx, triangle %d, mark %d\n", n, k, mark);
                return 1;
            }
        }
    }
    return 0;
}

/* Check the band distance used to reject a whole primitive against
   the first owned row. Include empty and partly off-screen ranges,
   the edges of bands and intervals just short of a full cycle. */
static int bands(void)
{
    jbi_rows rs = {JBI_SOFT_BAND_SHIFT, 1, 0};
    int size = 1 << rs.shift;

    for (rs.count = 1; rs.count <= JBI_THREADS_MAX; ++rs.count) {
        for (rs.index = 0; rs.index < rs.count; ++rs.index) {
            for (int i = -1; i <= rs.count; ++i) {
                int first = i * size;
                for (int offset = -1; offset <= 1; ++offset) {
                    int lo = first + offset;
                    int next = jbi_rows_next(&rs, lo < 0 ? 0 : lo);

                    if (jbi_rows_touch(&rs, lo, next - 1) || !jbi_rows_touch(&rs, lo, next) ||
                        !jbi_rows_touch(&rs, lo, next + size)) {
                        fprintf(stderr, "band mismatch at %d, job %d of %d\n", lo, rs.index,
                                rs.count);
                        return 1;
                    }
                }
            }
        }
    }
    return 0;
}

int main(void)
{
    if (bands() || spans())
        return 1;
    for (int n = 2; n <= JBI_MAX_SCALE; ++n)
        if (walk(n))
            return 1;
    return run(2, 0, 1) || run(3, 1, 3) || run(5, 0, 4);
}
