/*
 * Dropping hidden work. Compare a run of primitives with the same
 * draws individually finished, including both VRAMs and the depth
 * plane. The first rectangle must survive wherever a replacement
 * leaves a hole, blends, observes the mask or leaves depth alone.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backend_select.h"
#include "raster/cover.h"
#include "soft/soft.h"

enum { SIDE = 64, MAX_N = 3, PIXELS = SIDE * SIDE * MAX_N * MAX_N, PAGE = 512 };

static int failures;

static jbi_prim rect(void)
{
    jbi_prim p = {0};

    p.kind = JBI_PRIM_RECT;
    p.clip_x1 = p.clip_y1 = p.row1 = SIDE - 1;
    p.u.rect.w = p.u.rect.h = SIDE;
    p.u.rect.r = 248;
    p.flags = JBI_F_DEPTH;
    p.zmode = JBI_Z_FRONT;
    p.set_mask = 0x8000;
    return p;
}

/* The two triangles of a quad, in the order emitted by the decoder. */
static jbi_prim triangle(int second, int mirror)
{
    jbi_prim p = {0};

    p.kind = JBI_PRIM_TRI;
    p.clip_x1 = p.clip_y1 = p.row1 = SIDE - 1;
    p.flags = JBI_F_DEPTH | JBI_F_RAW | JBI_F_TEXTURED | JBI_F_SEMI;
    p.zmode = JBI_Z_VERTS;
    p.depth = 15;
    p.tex.tpx = PAGE;
    p.tex.and_x = p.tex.and_y = SIDE - 1;
    for (int i = 0; i < 3; ++i) {
        int x = (((i + second) & 1) ^ mirror) * SIDE;
        int y = ((i + second) >> 1) * SIDE;
        jbi_vertex *v = &p.u.tri.v[i];

        v->x = v->u = x;
        v->y = v->v = y;
        p.u.tri.qx[i] = x * 256;
        p.u.tri.qy[i] = y * 256;
        p.zq[i] = i + second + 1;
    }
    return p;
}

static void geometry(void)
{
    jbi_draw_box box = {0, 0, SIDE, SIDE};

    for (int n = 1; n <= JBI_MAX_SCALE; ++n) {
        for (int m = 0; m <= 1; ++m) {
            jbi_prim a = triangle(0, m), b = triangle(1, m);
            jbi_prim c = rect();

            if (jbi_cover_count(&a, &b, &box, n, 1) != 2 ||
                jbi_cover_count(NULL, &c, &box, n, 1) != 1)
                ++failures;
            /* A one-unit gap in scaled coordinates. The integer
               vertices are still shared. */
            ++b.u.tri.qx[0];
            if (jbi_cover_count(&a, &b, &box, n, 1) != (n == 1 ? 2 : 0))
                ++failures;
            b = triangle(1, m);
            b.u.tri.v[2].x = -1100;
            if (jbi_cover_count(&a, &b, &box, n, 1))
                ++failures;
        }
    }
    if (failures)
        fprintf(stderr, "FAIL coverage geometry\n");
}

enum {
    DIRECT,
    MIRROR,
    GAP,
    COLUMN,
    CLIP,
    MISSING_PASS,
    MASK,
    NO_Z,
    NONE_Z,
    ZERO,
    BLEND,
    SCALED_COPY,
    SCALED_DRAW,
    BLEND_1X,
    PARTIAL_LOAD,
    MASKED_LOAD,
    MASK_TEST,
    COPY,
    DRAW,
    RAW,
    RAW_QUEUED,
    ROLLBACK,
    PALETTE,
    PALETTE_ZERO,
    PALETTE_BLEND,
    WRAP,
    FEEDBACK,
    SINGLE,
    RECT,
    SEMI_RECT,
    CASES
};

static void submit(jbi_backend *b, const jbi_prim *p, int separate)
{
    b->submit(b, p);
    if (separate) {
        uint16_t pixel;

        b->flush(b);
        b->test->read_raw(b, JBI_PLANE_1X, 0, 0, 1, 1, &pixel);
    }
}

static void run(jbi_backend *b, int which, int n, int separate)
{
    static const uint16_t clear[SIDE * SIDE] = {0};
    uint16_t tex[SIDE * SIDE], zero = 0;
    const jbi_mask mask = {0, 0};
    jbi_prim first = rect(), a = triangle(0, which == MIRROR), d = triangle(1, which == MIRROR);

    for (int i = 0; i < SIDE * SIDE; ++i)
        tex[i] = 0x1111;
    if (which == ZERO || which == ROLLBACK)
        tex[0] = 0;
    if (which == BLEND)
        tex[SIDE * SIDE - 1] |= 0x8000;
    b->load(b, 0, 0, SIDE, SIDE, clear, mask);
    b->load(b, PAGE, 0, SIDE, SIDE, tex, mask);
    switch (which) {
    case SCALED_COPY:
    case SCALED_DRAW: {
        /* Punch a hole only in the scaled texture. Also reach the
           sampled page by copying the different planes separately. */
        int x = which == SCALED_COPY ? PAGE + 128 : PAGE + 256;
        jbi_prim hole = triangle(0, 0);

        b->load(b, x, 0, SIDE, SIDE, tex, mask);
        hole.flags = JBI_F_NO_1X;
        hole.depth = 0;
        hole.clip_x0 = (int16_t)x;
        hole.clip_x1 = (int16_t)(x + SIDE - 1);
        for (int k = 0; k < 3; ++k) {
            hole.u.tri.v[k].x += x;
            hole.u.tri.qx[k] += x * 256;
            hole.u.tri.v[k].r = hole.u.tri.v[k].g = hole.u.tri.v[k].b = 0;
        }
        b->submit(b, &hole);
        b->flush(b);
        if (which == SCALED_COPY)
            b->copy(b, x, 0, PAGE, 0, SIDE, SIDE, mask);
        else
            a.tex.tpx = d.tex.tpx = x;
        break;
    }
    case BLEND_1X:
        /* The scaled texture is opaque. Its 1x counterpart still
           blends when a deferred pass is forced by compare(). */
        for (int i = 0; i < SIDE * SIDE; ++i)
            tex[i] |= 0x8000;
        b->test->write_raw(b, JBI_PLANE_1X, PAGE, 0, SIDE, SIDE, tex);
        break;
    case GAP:
        ++d.u.tri.qx[1];
        break;
    case COLUMN:
        for (int i = 0; i < 3; ++i) {
            if (d.u.tri.v[i].x) {
                --d.u.tri.v[i].x;
                d.u.tri.qx[i] -= 256;
            }
        }
        break;
    case CLIP:
        ++a.clip_y0;
        break;
    case MISSING_PASS:
        a.flags |= JBI_F_NO_SCALED;
        d.flags |= JBI_F_NO_1X;
        break;
    case MASK:
        a.check_mask = 1;
        break;
    case NO_Z:
        d.flags &= ~JBI_F_DEPTH;
        break;
    case NONE_Z:
        a.zmode = JBI_Z_NONE;
        break;
    case PARTIAL_LOAD:
        b->load(b, PAGE, 0, 1, 1, &zero, mask);
        break;
    case MASKED_LOAD:
        b->load(b, PAGE, 0, SIDE, SIDE, tex, (jbi_mask){0, 0x8000});
        break;
    case MASK_TEST: {
        uint16_t set = 0x8011;

        b->load(b, PAGE, 0, 1, 1, &set, mask);
        b->load(b, PAGE, 0, SIDE, SIDE, tex, (jbi_mask){1, 0});
        break;
    }
    case COPY:
        b->copy(b, 0, 0, PAGE, 0, 1, 1, mask);
        break;
    case DRAW:
        b->fill(b, PAGE, 0, 16, 1, 0);
        break;
    case RAW_QUEUED:
        if (!separate)
            break;
        /* The reference draws immediately, so poke first. */
        /* fall through */
    case RAW:
        b->test->write_raw(b, n == 1 ? JBI_PLANE_1X : JBI_PLANE_SCALED, PAGE * n, 0, 1, 1, &zero);
        break;
    case ROLLBACK:
        if (!b->checkpoint_begin(b))
            exit(2);
        tex[0] = 1;
        b->load(b, PAGE, 0, SIDE, SIDE, tex, mask);
        b->checkpoint_rollback(b);
        break;
    case PALETTE:
    case PALETTE_ZERO:
    case PALETTE_BLEND:
        b->clear_cache(b);
        a.depth = d.depth = 4;
        a.tex.clut_x = d.tex.clut_x = 768;
        d.tex.clut_y = 1;
        if (which == PALETTE_ZERO)
            tex[1] = 0;
        if (which == PALETTE_BLEND)
            tex[1] |= 0x8000;
        b->load(b, 768, 0, 16, 2, tex, mask);
        break;
    case WRAP:
        a.tex.tpx = d.tex.tpx = 960;
        a.tex.or_x = d.tex.or_x = 64;
        break;
    case FEEDBACK:
        a.tex.tpx = d.tex.tpx = 0;
        break;
    default:
        break;
    }
    submit(b, &first, separate);
    if (which == RECT || which == SEMI_RECT) {
        jbi_prim p = first;

        p.set_mask = 0;
        p.u.rect.g = 248;
        p.zmode = JBI_Z_FAR;
        if (which == SEMI_RECT)
            p.flags |= JBI_F_SEMI;
        submit(b, &p, separate);
    } else if (which == SINGLE) {
        a.u.tri.qx[1] *= 2;
        a.u.tri.qy[2] *= 2;
        a.u.tri.v[1].x *= 2;
        a.u.tri.v[2].y *= 2;
        submit(b, &a, separate);
    } else {
        submit(b, &a, separate);
        submit(b, &d, separate);
    }
    if (which == RAW_QUEUED && !separate)
        b->test->write_raw(b, n == 1 ? JBI_PLANE_1X : JBI_PLANE_SCALED, PAGE * n, 0, 1, 1, &zero);
    b->flush(b);
}

static void compare(jbi_backend *b, jbi_backend *ref, int n, int threads, int which, int depth)
{
    static uint16_t got[PIXELS], want[PIXELS];
    static uint32_t z[PIXELS], wz[PIXELS];
    int size = SIDE * n;

    for (int pass = 0; pass <= (n > 1); ++pass) {
        int plane = pass ? JBI_PLANE_SCALED : JBI_PLANE_1X;
        int k = pass ? size : SIDE;

        b->test->read_raw(b, plane, 0, 0, k, k, got);
        ref->test->read_raw(ref, plane, 0, 0, k, k, want);
        if (memcmp(got, want, (size_t)k * k * sizeof *got)) {
            fprintf(stderr, "FAIL case %d at %dx, %d threads, plane %d\n", which, n, threads,
                    plane);
            ++failures;
        }
    }
    if (!depth)
        return;
    b->test->read_depth(b, 0, 0, size, size, z);
    ref->test->read_depth(ref, 0, 0, size, size, wz);
    if (memcmp(z, wz, (size_t)size * size * sizeof *z)) {
        fprintf(stderr, "FAIL case %d at %dx, %d threads, depth\n", which, n, threads);
        ++failures;
    }
}

/* A run at 1x can have several possible replacements. The first
   scaled run has just one draw, covering only the top row. */
static void change_scale(jbi_backend *b, jbi_backend *ref, int threads)
{
    for (int i = 0; i < 2; ++i) {
        jbi_prim p = rect();

        submit(b, &p, 0);
        submit(ref, &p, 1);
        p.u.rect.g = 248;
        submit(b, &p, 0);
        submit(ref, &p, 1);
        if (b->configure(b, MAX_N, 0, threads) != MAX_N ||
            ref->configure(ref, MAX_N, 0, 1) != MAX_N)
            exit(2);
        p.u.rect.h = 1;
        p.row1 = 0;
        p.u.rect.r = 16;
        submit(b, &p, 1);
        submit(ref, &p, 1);
        compare(b, ref, MAX_N, threads, CASES + i, 1);
        if (b->configure(b, 1, 0, threads) != 1 || ref->configure(ref, 1, 0, 1) != 1)
            exit(2);
    }
}

static void exercise(int n, int threads)
{
    jbi_config cfg;
    jb_context *ctx;
    jbi_backend *b, *ref;
    int scale;

    jbi_config_default(&cfg);
    cfg.threads = threads;
    cfg.scale = n;
    cfg.exact_1x = 1;
    ctx = jbt_create(&cfg);
    b = jbi_context_backend(ctx);
    cfg.threads = 1;
    ref = jbi_soft_create(&cfg, &scale);
    if (!ref || n != scale)
        exit(2);
    for (int depth = 0; depth <= 1; ++depth) {
        if (depth && (b->depth(b, SIDE) != JBI_CREATE_OK || ref->depth(ref, SIDE) != JBI_CREATE_OK))
            exit(2);
        for (int i = 0; i < CASES; ++i) {
            if (i == RAW_QUEUED && n == 1 && b->threads(b) == 1)
                continue; /* DRAW is already released at submit */
            run(b, i, n, 0);
            run(ref, i, n, 1);
            compare(b, ref, n, threads, i, depth);
        }
    }
    if (n == 1)
        change_scale(b, ref, threads);
    ref->destroy(ref);
    jbt_destroy(ctx);
}

int main(void)
{
    geometry();
    for (int n = 1; n <= MAX_N; n += 2) {
        exercise(n, 1);
        exercise(n, 4);
    }
    return failures != 0;
}
