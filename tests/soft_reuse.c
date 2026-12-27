/*
 * A repeated backdrop changes render target, texture or palette.
 * Compare with the regular rasteriser (a writable 1x pointer rules
 * out deferral and reuse), including uncovered pixels and the 1x pass.
 */
#include <stdio.h>
#include <string.h>

#include "soft/soft_state.h"

static jbi_prim triangle(int top, int bits, int persp)
{
    jbi_prim p = {0};
    jbi_vertex v[3] = {{-11, top - 5, 81, 168, 128, 1, 4},
                       {326, top + 6, 183, 69, 221, 62, 0},
                       {16, top + 176, 143, 152, 93, 3, 61}};

    p.kind = JBI_PRIM_TRI;
    p.flags = JBI_F_GOURAUD | JBI_F_TEXTURED | (persp ? JBI_F_PERSP : 0);
    p.clip_x0 = 3;
    p.clip_x1 = 315;
    p.clip_y0 = p.row0 = top + 1;
    p.clip_y1 = p.row1 = top + 163;
    p.depth = bits;
    p.dither = 1;
    p.tex.tpx = 640;
    p.tex.and_x = p.tex.and_y = 63;
    p.tex.clut_x = 768;
    p.tex.clut_y = 500;
    for (int i = 0; i < 3; ++i) {
        p.u.tri.v[i] = v[i];
        p.u.tri.qx[i] = v[i].x * 256 + i * 27;
        p.u.tri.qy[i] = v[i].y * 256 + i * 45;
        p.u.tri.z[i] = 121 + 205 * i;
        p.u.tri.pattr[i][0] = v[i].u;
        p.u.tri.pattr[i][1] = v[i].v;
        p.u.tri.pattr[i][2] = v[i].r;
        p.u.tri.pattr[i][3] = v[i].g;
        p.u.tri.pattr[i][4] = v[i].b;
    }
    return p;
}

static void setup(jbi_backend *b)
{
    uint16_t clut[256], words[64 * 32];

    for (int i = 0; i < 256; ++i)
        clut[i] = (uint16_t)(1 + i * 221);
    for (int i = 0; i < 64 * 32; ++i)
        words[i] = 0x1111;
    b->load(b, 768, 500, 256, 1, clut, (jbi_mask){0, 0});
    b->load(b, 640, 0, 32, 64, words, (jbi_mask){0, 0});
}

/* Walk over the next boundary with a live queue. The old snapshot
   storage now holds commands, and vice versa after the flush. */
static void cross_bank(jbi_backend *b, int count)
{
    jbi_prim p = {0};

    p.kind = JBI_PRIM_RECT;
    p.clip_x1 = p.clip_y1 = 15;
    p.u.rect.w = p.u.rect.h = 1;
    for (int i = 0; i < count; ++i) {
        p.u.rect.b = i & 255;
        b->submit(b, &p);
    }
    b->flush(b);
}

static void draw(jbi_backend *b, int top, int bits, int persp, int frame, int depth)
{
    jbi_prim p = triangle(top, bits, persp);
    jbi_prim q = p;
    int index = bits == 4 ? 1 : 17;
    uint16_t v = 0x8421;

    if (depth) {
        p.flags |= JBI_F_DEPTH;
        p.zmode = JBI_Z_VERTS;
        p.zq[0] = 151;
        p.zq[1] = 410;
        p.zq[2] = frame == 4 ? 307 : 304;
        p.zexp = frame == 5 ? 2 : 1;
        if (frame >= 19) {
            /* Sloping in y only. All endpoints on a row agree. */
            p.u.tri.v[1].y = p.u.tri.v[0].y;
            p.u.tri.qy[1] = p.u.tri.qy[0];
            p.zq[1] = p.zq[0];
        }
    }
    if (frame == 3)
        b->load(b, 642, 9, 1, 1, &v, (jbi_mask){0, 0});
    if (frame == 5 || frame == 8 || frame == 10) {
        if (frame == 8)
            v = 0; /* preserve the changing background */
        b->load(b, 768 + index, 500, 1, 1, &v, (jbi_mask){0, 0});
        b->clear_cache(b);
    }
    if (frame == 12)
        p.flags |= JBI_F_SEMI;
    if (frame == 13)
        p.check_mask = 1;
    if (frame == 14)
        p.set_mask = 0x8000;
    if (frame == 15)
        p.u.tri.qx[2] += 112;
    if (frame == 16)
        p.u.tri.pattr[1][0] += 1;
    if (frame == 17)
        p.u.tri.z[1] += 17;
    if (frame == 18)
        p.u.tri.v[0].g += 31;
    if (frame == 19)
        p.tex.or_y = 32;
    b->fill(b, 0, top, 320, 168, (uint16_t)(frame + 1));
    b->flush(b);

    /* Later commands must neither leak into the saved pixels nor
       change the order in which a worker restores them. */
    q.flags = JBI_F_GOURAUD | (depth ? JBI_F_DEPTH : 0);
    q.zmode = JBI_Z_FRONT;
    q.depth = 0;
    q.u.tri.qx[0] += 71 * 256;
    q.u.tri.v[0].x += 71;
    b->submit(b, &q);
    b->submit(b, &p);
    q.u.tri.v[1].b = frame * 7;
    q.u.tri.qx[0] += 129 * 256;
    q.u.tri.v[0].x += 129;
    if (frame % 3)
        b->submit(b, &q);
    b->flush(b);
}

/* Hold more than a DRAW pool's worth of distinct palettes at once.
   Every column must keep the colour bound when it was submitted. */
static int palettes(jbi_backend *b)
{
    enum { N = JBI_SOFT_DRAW_PALETTES / 256 + 3 };
    jbi_prim p = {0};
    uint16_t colours[256 * N], out[N];

    for (int i = 0; i < N * 256; ++i)
        colours[i] = (uint16_t)(1 + i / 256);
    b->load(b, 768, 448, 256, N, colours, (jbi_mask){0, 0});
    p.kind = JBI_PRIM_RECT;
    p.flags = JBI_F_TEXTURED | JBI_F_RAW;
    p.depth = 8;
    p.tex.tpx = 640;
    p.tex.clut_x = 768;
    p.clip_x1 = N - 1;
    p.clip_y1 = p.row1 = 31;
    p.u.rect.w = 1;
    p.u.rect.h = 32;
    for (int i = 0; i < N; ++i) {
        p.tex.clut_y = 448 + i;
        p.u.rect.x = i;
        b->submit(b, &p);
    }
    b->store(b, 0, 0, N, 1, out);
    for (int i = 0; i < N; ++i)
        if (out[i] != 1 + i)
            return 1;
    return 0;
}

/* Move the same textured triangle alternately onto and away from
   its source. A hit at the second position must not suppress feedback
   at the first one. Change modes with a cached palette as well. */
static int feedback(jbi_backend *b, jbi_backend *ref, size_t bytes)
{
    jbi_soft *s = jbi_soft_from(b), *r = jbi_soft_from(ref);

    if (palettes(b) || palettes(ref))
        return 1;
    for (int i = 0; i < 16; ++i) {
        int top = i % 4 == 3 ? 0 : 240;
        jbi_prim p = triangle(top, 8, 1);

        if (i == 4 || i == 8) {
            int n = i == 4 ? 2 : 1;
            if (b->configure(b, n, 1, 1) != n || ref->configure(ref, n, 1, 1) != n)
                return 1;
        }
        p.tex.tpx = 0;
        p.clip_y1 = top + 190; /* draw directly, outside the layer buffer */
        p.row1 = top + 177;
        b->submit(b, &p);
        ref->submit(ref, &p);
        b->flush(b);
        ref->flush(ref);
        b->test->resolve(b);
        ref->test->resolve(ref);
        if (memcmp(s->vram, r->vram, bytes))
            return 1;
    }
    return 0;
}

static int run(int n, int threads, int bits, int persp, int depth)
{
    jbi_config cfg = {0};
    jbi_backend *b, *ref;
    jbi_soft *s, *r;
    int scale, failed = 0;
    size_t plane = (size_t)JBI_VRAM_W * JBI_VRAM_H * sizeof(uint16_t);

    cfg.scale = n;
    cfg.threads = threads;
    cfg.dither = cfg.exact_1x = 1;
    b = jbi_soft_create(&cfg, &scale);
    cfg.threads = 1;
    ref = jbi_soft_create(&cfg, &scale);
    if (!b || !ref || jbi_soft_from(b)->scale != n || scale != n) {
        if (b)
            b->destroy(b);
        if (ref)
            ref->destroy(ref);
        return 1;
    }
    s = jbi_soft_from(b);
    r = jbi_soft_from(ref);
    (void)jbi_soft_vram_raw(r);
    setup(b);
    setup(ref);
    for (int frame = 0; frame < 30; ++frame) {
        int top = (frame & 1) * 240 + (frame == 23);
        if (depth && (frame == 0 || frame == 9 || frame == 13 || frame == 17)) {
            int width = frame == 0 ? 191 : frame == 9 ? 31 : frame == 13 ? 0 : 282;

            if (b->depth(b, width) != JBI_CREATE_OK || ref->depth(ref, width) != JBI_CREATE_OK) {
                failed = 1;
                break;
            }
        }
        if (frame == 20 || frame == 26) {
            int count = JBI_SOFT_QUEUE_MAX - s->head % JBI_SOFT_QUEUE_MAX + 4;

            if (n == 1 && frame == 20)
                count = JBI_SOFT_QUEUE_MAX / 2 + 1;
            cross_bank(b, count);
            cross_bank(ref, count);
        }
        draw(b, top, bits, persp, frame, depth);
        draw(ref, top, bits, persp, frame, depth);
        if (frame == 2) {
            jbi_repeat *slot = s->cache.entry;
            if (!slot->saved || slot->partial != (n == 8 || (n == 1 && !s->queue))) {
                fprintf(stderr, "unexpected snapshot at %dx, %d-bit, depth %d: "
                                "saved %d, partial %d, rows %d\n",
                        n, bits, depth, slot->saved, slot->partial, slot->rows);
                failed = 1;
            }
        }
        b->test->resolve(b);
        if (memcmp(s->vram, r->vram, plane) ||
            (n > 1 && memcmp(s->hvram, r->hvram, plane * n * n)) ||
            (s->zplane && memcmp(s->zplane, r->zplane,
                                 (size_t)s->zwin * n * JBI_VRAM_H * n * sizeof(uint32_t)))) {
            fprintf(stderr, "mismatch at %dx, %d threads, %d-bit, perspective %d, frame %d\n", n,
                    threads, bits, persp, frame);
            failed = 1;
            break;
        }
    }
    if (!failed && n == 1 && bits == 8 && !depth && feedback(b, ref, plane)) {
        fprintf(stderr, "1x palette wrap or feedback mismatch\n");
        failed = 1;
    }
    b->destroy(b);
    ref->destroy(ref);
    return failed;
}

int main(void)
{
    return run(1, 1, 4, 0, 0) || run(1, 1, 8, 1, 0) || run(1, 1, 8, 0, 1) ||
           run(1, 1, 4, 1, 1) || run(1, 4, 8, 1, 0) || run(1, 4, 4, 0, 1) ||
           run(2, 1, 4, 0, 0) || run(3, 4, 8, 1, 0) ||
           run(8, 4, 4, 1, 0) || run(2, 1, 8, 0, 1) || run(3, 4, 4, 1, 1);
}
