/*
 * Released 1x commands above 1x. Check both the actual pixels and
 * where the software backend can keep or discard work. A raw plane
 * read finishes released commands alone, a store finishes the live
 * queue too. Exercise each kind of dependency across that boundary.
 */
#include <stdio.h>

#include "soft/soft_state.h"

static int failures;

static void check(const char *what, int got, int want)
{
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %d, wanted %d\n", what, got, want);
        ++failures;
    }
}

static uint16_t pixel(jbi_backend *b, int x, int y)
{
    uint16_t v;

    b->store_1x(b, x, y, 1, 1, &v);
    return v;
}

static jbi_prim rect(int x, int y)
{
    jbi_prim p = {0};

    p.kind = JBI_PRIM_RECT;
    p.clip_x0 = p.clip_x1 = p.u.rect.x = x;
    p.clip_y0 = p.clip_y1 = p.row0 = p.row1 = p.u.rect.y = y;
    p.u.rect.w = p.u.rect.h = 1;
    p.u.rect.r = 248;
    return p;
}

static void clears(jbi_backend *b, jbi_soft *s)
{
    uint16_t v;
    jbi_prim p = rect(31, 30);

    b->fill(b, 16, 27, 16, 4, 1);
    b->submit(b, &p);
    b->flush(b);
    check("unrelated store", pixel(b, 200, 197), 0);
    check("retained", s->scaled->low.kept, 2);
    b->test->read_raw(b, JBI_PLANE_SCALED, 62, 60, 1, 1, &v);
    check("scaled already drawn", v, 31);
    b->fill(b, 16, 27, 16, 4, 2);
    b->flush(b);
    check("complete replacement", s->scaled->low.kept, 1);
    b->submit(b, &p);
    b->flush(b);
    b->fill(b, 16, 27, 16, 3, 3);
    b->flush(b);
    check("same tile, one row short", s->scaled->low.kept, 3);
    b->fill(b, 16, 27, 16, 4, 4);
    b->test->read_raw(b, JBI_PLANE_1X, 31, 30, 1, 1, &v);
    check("raw sees released only", v, 31);
    check("live fill remains", s->queued, 1);
    check("store sees the fill", pixel(b, 31, 30), 4);

    b->fill(b, 1008, 511, 32, 2, 5);
    check("wrap in both directions", pixel(b, 0, 0), 5);
    b->fill(b, 0, 0, 16, 1, 6);
    b->copy(b, 0, 0, 64, 64, 1, 1, (jbi_mask){0, 0});
    check("copy source", pixel(b, 64, 64), 6);
    b->fill(b, 64, 64, 16, 1, 7);
    b->copy(b, 0, 0, 64, 64, 1, 1, (jbi_mask){0, 0});
    check("copy destination", pixel(b, 64, 64), 6);
    p.set_mask = 0x8000;
    b->submit(b, &p);
    v = 9;
    b->load(b, 31, 30, 1, 1, &v, (jbi_mask){1, 0});
    check("masked load", pixel(b, 31, 30), 0x801f);
}

static void textures(jbi_backend *b, jbi_soft *s)
{
    const jbi_mask mask = {0, 0};
    jbi_prim p = rect(64, 32), q;
    uint16_t v = 0x2020;

    p.flags = JBI_F_TEXTURED | JBI_F_RAW;
    p.depth = 8;
    p.tex.and_x = p.tex.and_y = 255;
    p.tex.tpx = 640;
    p.tex.clut_x = 1008;
    p.tex.clut_y = 511;
    b->load(b, 640, 0, 1, 1, &v, mask);
    /* Index 32 wraps onto column 16 of the same row. */
    b->fill(b, 16, 511, 16, 1, 123);
    b->flush(b);
    b->submit(b, &p);
    check("snapshot reads released work", s->scaled->low.kept, 0);
    b->flush(b);
    v = 456;
    b->load(b, 16, 511, 1, 1, &v, mask);
    check("cached CLUT is independent", s->scaled->low.kept, 1);
    b->clear_cache(b);
    q = p;
    q.clip_x0 = q.clip_x1 = q.u.rect.x = 65;
    b->submit(b, &q);
    b->flush(b);
    check("two palettes from one address", s->scaled->low.kept, 2);
    v = 0;
    b->load(b, 640, 0, 1, 1, &v, mask);
    check("write to earlier texture", s->scaled->low.kept, 0);
    check("first palette", pixel(b, 64, 32), 123);
    check("second palette", pixel(b, 65, 32), 456);

    b->fill(b, 640, 0, 16, 1, 32);
    b->flush(b);
    b->submit(b, &p);
    b->flush(b);
    b->test->read_raw(b, JBI_PLANE_SCALED, 128, 64, 1, 1, &v);
    check("scaled samples earlier 1x", v, 456);
    b->set_clut_cache(b, 0);
    b->submit(b, &q);
    b->fill(b, 16, 511, 16, 1, 789);
    b->flush(b);
    check("write to live CLUT", pixel(b, 65, 32), 456);
    b->set_clut_cache(b, 1);

    /* The first pixel this rectangle writes is the second one's
       source. With one worker the policy does not split it out. */
    {
        uint16_t words[] = {12, 13, 14};
        jbi_prim r = rect(1, 80);

        b->load(b, 0, 80, 3, 1, words, mask);
        r.flags = JBI_F_TEXTURED | JBI_F_RAW;
        r.depth = 15;
        r.tex.and_x = r.tex.and_y = 255;
        r.u.rect.v = 80;
        r.u.rect.w = 2;
        r.clip_x1 = 2;
        b->submit(b, &r);
        b->flush(b);
        check("self-sampling is immediate", s->scaled->low.kept, 0);
        check("reads its own write", pixel(b, 2, 80), 12);
    }

    /* More different 256-entry palettes than a run has room for.
       The original slots must remain usable for an immediate draw. */
    for (int i = 0; i <= JBI_SOFT_COLOURS / 256; ++i)
        b->fill(b, 800, 256 + i, 16, 1, (uint16_t)(333 + i));
    b->flush(b);
    p.tex.clut_x = 768;
    for (int i = 0; i <= JBI_SOFT_COLOURS / 256; ++i) {
        p.tex.clut_y = 256 + i;
        p.clip_x0 = p.clip_x1 = p.u.rect.x = 128 + i;
        b->submit(b, &p);
    }
    b->flush(b);
    check("palette space exhausted", s->scaled->low.kept, 0);
    for (int i = 0; i <= JBI_SOFT_COLOURS / 256; ++i)
        check("overflow palette", pixel(b, 128 + i, 32), 333 + i);
}

static void boundaries(jbi_backend *b, jbi_soft *s, int threads)
{
    jbi_prim p = rect(129, 16);
    uint16_t *vram;
    _Alignas(uint16_t) uint8_t rgb[12];
    int w, h, stride;

    for (int i = 0; i <= JBI_SOFT_RING; ++i) {
        p.u.rect.r = ((i % 31) + 1) << 3;
        b->submit(b, &p);
    }
    check("ring wrap", pixel(b, 129, 16), (JBI_SOFT_RING % 31) + 1);
    for (int i = 0; i <= JBI_SOFT_RUNS; ++i) {
        p.u.rect.r = (i + 1) << 3;
        b->submit(b, &p);
        b->flush(b);
    }
    check("run wrap", pixel(b, 129, 16), JBI_SOFT_RUNS + 1);

    b->fill(b, 0, 64, 16, 1, 0x3210);
    b->scanout(b, 1023, 64, 1, 1, 1, 1, rgb, &w, &h, &stride);
    check("24-bit fetch wraps", rgb[2], 0x10);
    b->fill(b, 0, 64, 16, 1, 11);
    if (!b->checkpoint_begin(b)) {
        ++failures;
        return;
    }
    b->fill(b, 0, 64, 16, 1, 12);
    check("checkpoint draw", pixel(b, 0, 64), 12);
    b->checkpoint_rollback(b);
    check("checkpoint restores released work", pixel(b, 0, 64), 11);
    b->fill(b, 0, 64, 16, 1, 13);
    b->set_exact_1x(b, 0);
    check("exactness change", pixel(b, 0, 64), 13);
    b->set_exact_1x(b, 1);
    b->fill(b, 0, 64, 16, 1, 14);
    b->configure(b, 1, 0, threads);
    check("scale change", pixel(b, 0, 64), 14);
    b->configure(b, 2, 0, threads);
    b->fill(b, 0, 64, 16, 1, 15);
    b->flush(b);
    vram = jbi_soft_vram_raw(s);
    check("writable pointer", vram[64 * JBI_VRAM_W], 15);
    b->fill(b, 0, 64, 16, 1, 16);
    b->flush(b);
    check("pointer stays current", vram[64 * JBI_VRAM_W], 16);
}

/* Without a policy queue, raw reads and writes see every DRAW.
   The layer buffer shares space with a copy row, and the DRAW
   palettes keep their slots only until the next pool wrap. */
static void layers(void)
{
    jbi_config cfg = {0};
    jbi_backend *b;
    jbi_soft *s;
    jbi_prim p = rect(0, 0), q;
    uint16_t v, *words;
    uint32_t z;
    int scale;

    cfg.scale = cfg.threads = cfg.exact_1x = 1;
    b = jbi_soft_create(&cfg, &scale);
    if (!b) {
        ++failures;
        return;
    }
    s = jbi_soft_from(b);
    p.clip_x1 = p.clip_y1 = p.row1 = 63;
    p.u.rect.w = p.u.rect.h = 64;
    b->submit(b, &p);
    check("large DRAW", s->held, 1);
    b->test->read_raw(b, JBI_PLANE_1X, 1, 1, 1, 1, &v);
    check("raw read of DRAW", v, 31);
    b->submit(b, &p);
    v = 5;
    b->test->write_raw(b, JBI_PLANE_1X, 1, 1, 1, 1, &v);
    check("poke follows DRAW", pixel(b, 1, 1), 5);
    b->submit(b, &p);
    b->copy(b, 1, 1, 100, 100, 8, 8, (jbi_mask){0, 0x8000});
    check("copy row follows DRAW", pixel(b, 100, 100), 0x801f);
    if (b->depth(b, 64) != JBI_CREATE_OK) {
        ++failures;
        b->destroy(b);
        return;
    }
    p.flags = JBI_F_DEPTH;
    p.zmode = JBI_Z_FRONT;
    b->submit(b, &p);
    b->test->read_depth(b, 1, 1, 1, 1, &z);
    check("raw depth of DRAW", (int)z, JBI_DEPTH_FRONT);

    b->fill(b, 768, 128, 16, 1, 41);
    b->fill(b, 768, 129, 16, 1, 42);
    q = p;
    q.depth = 8;
    q.flags = JBI_F_TEXTURED | JBI_F_RAW;
    q.tex.tpx = 640;
    q.tex.clut_x = 768;
    q.tex.clut_y = 128;
    b->submit(b, &q);
    /* Overwrite slot zero via cache misses without any more DRAWs. */
    q.row0 = 1;
    q.row1 = 0;
    q.tex.clut_y = 129;
    for (int i = 0; i < JBI_SOFT_PALETTE_POOL / 256; ++i) {
        b->clear_cache(b);
        b->submit(b, &q);
    }
    check("palette before pool wrap", pixel(b, 0, 0), 41);

    /* The next snapshot needs a pixel still held in the layer buffer. */
    b->submit(b, &p);
    q.tex.clut_x = q.tex.clut_y = 0;
    q.clip_x0 = q.u.rect.x = 64;
    q.clip_x1 = 127;
    q.row0 = 0;
    q.row1 = 63;
    b->submit(b, &q);
    check("palette after DRAW", pixel(b, 64, 0), 31);
    for (int i = 0; i <= JBI_SOFT_LAYERS; ++i)
        b->fill(b, 0, 0, 64, 64, (uint16_t)(i + 1));
    words = jbi_soft_vram_raw(s);
    check("layer buffer wrap", words[0], JBI_SOFT_LAYERS + 1);
    b->submit(b, &p);
    check("retained pointer sees DRAW", words[0], 31);
    b->destroy(b);
}

int main(void)
{
    layers();
    for (int threads = 1; threads <= 4; threads *= 4) {
        jbi_config cfg = {0};
        jbi_backend *b;
        jbi_soft *s;
        int scale;

        cfg.scale = 2;
        cfg.exact_1x = 1;
        cfg.threads = threads;
        b = jbi_soft_create(&cfg, &scale);
        if (!b || scale != 2)
            return 2;
        s = jbi_soft_from(b);
        clears(b, s);
        textures(b, s);
        boundaries(b, s, threads);
        b->destroy(b);
    }
    return failures != 0;
}
