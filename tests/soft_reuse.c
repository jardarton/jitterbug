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

            cross_bank(b, count);
            cross_bank(ref, count);
        }
        draw(b, top, bits, persp, frame, depth);
        draw(ref, top, bits, persp, frame, depth);
        if (frame == 2) {
            jbi_repeat *slot = s->scaled->cache.entry;
            if (!slot->saved || slot->partial != (n == 8)) {
                fprintf(stderr, "unexpected snapshot at %dx\n", n);
                failed = 1;
            }
        }
        b->test->resolve(b);
        if (memcmp(s->vram, r->vram, plane) || memcmp(s->hvram, r->hvram, plane * n * n) ||
            (s->zplane && memcmp(s->zplane, r->zplane,
                                 (size_t)s->zwin * n * JBI_VRAM_H * n * sizeof(uint32_t)))) {
            fprintf(stderr, "mismatch at %dx, %d threads, %d-bit, perspective %d, frame %d\n", n,
                    threads, bits, persp, frame);
            failed = 1;
            break;
        }
    }
    b->destroy(b);
    ref->destroy(ref);
    return failed;
}

int main(void)
{
    return run(2, 1, 4, 0, 0) || run(3, 4, 8, 1, 0) || run(8, 4, 4, 1, 0) || run(2, 1, 8, 0, 1) ||
           run(3, 4, 4, 1, 1);
}
