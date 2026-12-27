/*
 * The software backend's VRAM transfers (backend.h): fill, CPU to VRAM,
 * VRAM to CPU and VRAM to VRAM, with the hardware's wrapping at the VRAM
 * edges. Each updates both VRAMs above 1x. With depth export, every pixel
 * a load or a copy writes in the pass displayed (the scaled VRAM above 1x)
 * gets depth +INFINITY where it lies in the window (backend.h, depth).
 */
#include <stddef.h>
#include <string.h>

#include "core/compiler.h"
#include "soft/soft_state.h"

/* Queued like a primitive (an isbg DR_ENV fills inside a primitive list),
   as the policy's record (jbi_policy_fill). */
void jbi_soft_fill(jbi_backend *b, int x, int y, int w, int h, uint16_t color)
{
    jbi_policy_fill(&((jbi_soft *)b)->policy, x, y, w, h, color);
}

static void hires_put(jbi_soft *s, int x, int y, uint16_t pix, int check_mask, uint16_t set_mask)
{
    int n = s->scale, hw = JBI_VRAM_W * n, i, j;
    uint16_t *d = s->hvram + (size_t)y * n * hw + (size_t)x * n;
    uint32_t *z = NULL;

    if (s->zplane != NULL && !s->checkpoint.active && x < s->zwin)
        z = s->zplane + (size_t)y * n * (size_t)(s->zwin * n) + (size_t)x * n;
    for (j = 0; j < n; ++j) {
        for (i = 0; i < n; ++i) {
            if (check_mask && (d[j * hw + i] & 0x8000))
                continue;
            d[j * hw + i] = (uint16_t)(pix | set_mask);
            if (z != NULL)
                z[j * s->zwin * n + i] = JBI_DEPTH_FAR;
        }
    }
}

static void zfar_1x(jbi_soft *s, int x, int y)
{
    if (s->zplane != NULL && !s->checkpoint.active && s->hvram == NULL && x < s->zwin)
        s->zplane[(size_t)y * (size_t)s->zwin + (size_t)x] = JBI_DEPTH_FAR;
}

/* Keep the repetition count constant in the inner loop so the
   compiler can expand several source pixels together. */
static JBI_ALWAYS_INLINE void repeat_row(uint16_t *restrict dst, const uint16_t *restrict src,
                                         int w, int n)
{
    for (int i = 0; i < w; ++i) {
        uint16_t v = src[i];

        for (int k = 0; k < n; ++k)
            dst[n * i + k] = v;
    }
}

void jbi_soft_expand_row(uint16_t *dst, const uint16_t *src, int w, int n)
{
    int stride = JBI_VRAM_W * n;

    /* Each expanded row supplies all n rows, at VRAM stride. */
    _Static_assert(JBI_MAX_SCALE == 8, "one case per scale");
    switch (n) {
    case 2:
        repeat_row(dst, src, w, 2);
        break;
    case 3:
        repeat_row(dst, src, w, 3);
        break;
    case 4:
        repeat_row(dst, src, w, 4);
        break;
    case 5:
        repeat_row(dst, src, w, 5);
        break;
    case 6:
        repeat_row(dst, src, w, 6);
        break;
    case 7:
        repeat_row(dst, src, w, 7);
        break;
    case 8:
        repeat_row(dst, src, w, 8);
        break;
    }
    for (int j = 1; j < n; ++j)
        memcpy(dst + j * stride, dst, (size_t)w * n * 2);
}

/* A tool may pass a pointer into a VRAM plane. Keep the original
   pixel order for those transfers, even on overlapping rows. */
static int in_plane(const uint16_t *p, const uint16_t *plane, int n)
{
    return (uintptr_t)p - (uintptr_t)plane < (size_t)JBI_VRAM_W * JBI_VRAM_H * n * n * sizeof *p;
}

/* A contiguous run was written, including all its scaled samples. */
static void clear_depth(jbi_soft *s, int x, int y, int w)
{
    int n = s->scale;

    if (!s->zplane || s->checkpoint.active || x >= s->zwin)
        return;
    if (w > s->zwin - x)
        w = s->zwin - x;
    for (int j = 0; j < n; ++j) {
        uint32_t *z = s->zplane + ((y * n + j) * s->zwin + x) * n;

        for (int i = 0; i < w * n; ++i)
            z[i] = JBI_DEPTH_FAR;
    }
}

static void load_run(jbi_soft *s, int x, int y, int w, const uint16_t *restrict src, uint16_t set)
{
    uint16_t *dst = s->vram + y * JBI_VRAM_W + x;

    if (set) {
        for (int i = 0; i < w; ++i)
            dst[i] = (uint16_t)(src[i] | set);
    } else {
        memcpy(dst, src, (size_t)w * sizeof *dst);
    }
    if (s->hvram) {
        int n = s->scale;

        jbi_soft_expand_row(s->hvram + (y * n * JBI_VRAM_W + x) * n, dst, w, n);
    }
    clear_depth(s, x, y, w);
}

/* Mask decisions can differ between the two planes and even
   between samples of a single scaled pixel. */
static inline void load_pixel(jbi_soft *s, int x, int y, uint16_t pix, jbi_mask mask)
{
    uint16_t *dst = s->vram + y * JBI_VRAM_W + x;

    if (s->hvram)
        hires_put(s, x, y, pix, mask.check, mask.set);
    if (mask.check && (*dst & 0x8000))
        return;
    *dst = (uint16_t)(pix | mask.set);
    zfar_1x(s, x, y);
}

/* CPU to VRAM writes honour the mask settings. */
void jbi_soft_load(jbi_backend *b, int x, int y, int w, int h, const uint16_t *src, jbi_mask mask)
{
    jbi_soft *s = (jbi_soft *)b;
    int i, j;

    jbi_policy_load(&s->policy);
    jbi_soft_low_access(s, x, y, w, h, 1);
    jbi_soft_checkpoint_touch(s, x, y, w, h);
    if (w == 1 && h == 1) {
        load_pixel(s, x & (JBI_VRAM_W - 1), y & (JBI_VRAM_H - 1), *src, mask);
        return;
    }
    if (!mask.check && w > 0 && w <= JBI_VRAM_W && !in_plane(src, s->vram, 1) &&
        (!s->hvram || !in_plane(src, s->hvram, s->scale))) {
        int start = x & (JBI_VRAM_W - 1);
        int first = w < JBI_VRAM_W - start ? w : JBI_VRAM_W - start;

        for (j = 0; j < h; ++j) {
            int yy = (y + j) & (JBI_VRAM_H - 1);

            load_run(s, start, yy, first, src, mask.set);
            if (first < w)
                load_run(s, 0, yy, w - first, src + first, mask.set);
            src += w;
        }
        return;
    }
    for (j = 0; j < h; ++j) {
        int yy = (y + j) & (JBI_VRAM_H - 1);

        for (i = 0; i < w; ++i)
            load_pixel(s, (x + i) & (JBI_VRAM_W - 1), yy, *src++, mask);
    }
}

/* Copy each 1x row in at most two runs, split at the right edge. */
static JBI_ALWAYS_INLINE void store_rows(const jbi_soft *s, int x, int y, int w, int h,
                                         uint16_t *dst)
{
    int start = x & (JBI_VRAM_W - 1);
    int first = w < JBI_VRAM_W - start ? w : JBI_VRAM_W - start;

    if (w == 1 && h == 1) {
        *dst = s->vram[(y & (JBI_VRAM_H - 1)) * JBI_VRAM_W + start];
        return;
    }
    if (w <= 1 || w > JBI_VRAM_W || in_plane(dst, s->vram, 1)) {
        for (int j = 0; j < h; ++j) {
            const uint16_t *row = s->vram + ((y + j) & (JBI_VRAM_H - 1)) * JBI_VRAM_W;

            for (int i = 0; i < w; ++i)
                *dst++ = row[(start + i) & (JBI_VRAM_W - 1)];
        }
        return;
    }
    /* Complete rows are a single run up to the bottom edge. */
    if (start == 0 && w == JBI_VRAM_W && h > 0 && h <= JBI_VRAM_H) {
        int top = y & (JBI_VRAM_H - 1);
        int rows = h < JBI_VRAM_H - top ? h : JBI_VRAM_H - top;

        memcpy(dst, s->vram + top * w, (size_t)rows * w * sizeof *dst);
        if (rows < h)
            memcpy(dst + rows * w, s->vram, (size_t)(h - rows) * w * sizeof *dst);
        return;
    }
    for (int j = 0; j < h; ++j) {
        const uint16_t *row = s->vram + ((y + j) & (JBI_VRAM_H - 1)) * JBI_VRAM_W;

        memcpy(dst, row + start, (size_t)first * sizeof *dst);
        if (first < w)
            memcpy(dst + first, row, (size_t)(w - first) * sizeof *dst);
        dst += w;
    }
}

/* Above 1x, reads back the scaled VRAM (jbi_soft_hires_average), as
   emulators that render at a higher resolution do: what a program reads
   back of a frame it drew (say, as a backdrop) keeps some of its detail. */
void jbi_soft_store(jbi_backend *b, int x, int y, int w, int h, uint16_t *dst)
{
    jbi_soft *s = (jbi_soft *)b;
    int i, j;

    jbi_policy_store(&s->policy);
    if (s->hvram == NULL) {
        store_rows(s, x, y, w, h, dst);
        return;
    }
    if (w <= 1 || w > JBI_VRAM_W || in_plane(dst, s->hvram, s->scale)) {
        for (j = 0; j < h; ++j)
            for (i = 0; i < w; ++i)
                *dst++ = jbi_soft_hires_average(s, (x + i) & (JBI_VRAM_W - 1),
                                                (y + j) & (JBI_VRAM_H - 1));
        return;
    }
    int start = x & (JBI_VRAM_W - 1);
    int first = w < JBI_VRAM_W - start ? w : JBI_VRAM_W - start;

    for (j = 0; j < h; ++j) {
        int yy = (y + j) & (JBI_VRAM_H - 1);

        jbi_soft_average_row(s, start, yy, first, dst);
        if (first < w)
            jbi_soft_average_row(s, 0, yy, w - first, dst + first);
        dst += w;
    }
}

/* The 1x VRAM as it is kept, after filling in stale tiles (soft.c), which
   only exist with exact_1x off. */
void jbi_soft_store_1x(jbi_backend *b, int x, int y, int w, int h, uint16_t *dst)
{
    jbi_soft *s = (jbi_soft *)b;

    jbi_policy_store_1x(&s->policy, x, y, w, h);
    jbi_soft_low_access(s, x, y, w, h, 0);
    store_rows(s, x, y, w, h, dst);
}

/*
 * Row by row, each row read completely before it is written, which equals
 * the hardware for every non-pathological overlap. The scaled VRAM copies
 * its N rows per 1x row the same way.
 */
void jbi_soft_copy(jbi_backend *b, int sx, int sy, int dx, int dy, int w, int h, jbi_mask mask)
{
    jbi_soft *s = (jbi_soft *)b;
    uint16_t *line = s->line;
    int i, j;

    /* Queued drawing finished; stale 1x source pixels make the
       destination's stale too (soft.c). */
    jbi_policy_copy(&s->policy, sx, sy, dx, dy, w, h);
    jbi_soft_low_access(s, sx, sy, w, h, 0);
    jbi_soft_low_access(s, dx, dy, w, h, 1);
    jbi_soft_checkpoint_touch(s, dx, dy, w, h);
    if (s->scaled)
        jbi_tiles_mark(&s->scaled->different, dx, dy, w, h);
    for (j = 0; j < h; ++j) {
        int syy = (sy + j) & (JBI_VRAM_H - 1), dyy = (dy + j) & (JBI_VRAM_H - 1);
        const uint16_t *src = s->vram + (size_t)syy * JBI_VRAM_W;
        uint16_t *dst = s->vram + (size_t)dyy * JBI_VRAM_W;

        /* memmove has the row's overlap rule. Keep row order, since
           even an entire source row may be an earlier destination. */
        if (!mask.check && !mask.set && sx >= 0 && dx >= 0 && w > 0 && sx <= JBI_VRAM_W - w &&
            dx <= JBI_VRAM_W - w) {
            memmove(dst + dx, src + sx, (size_t)w * 2);
            if (s->hvram != NULL) {
                int n = s->scale, hw = JBI_VRAM_W * n;
                for (i = 0; i < n; ++i)
                    memmove(s->hvram + (dyy * n + i) * hw + dx * n,
                            s->hvram + (syy * n + i) * hw + sx * n, (size_t)w * n * 2);
            }
            clear_depth(s, dx, dyy, w);
            continue;
        }
        if (s->hvram != NULL) {
            int n = s->scale, hw = JBI_VRAM_W * n, zw = s->zwin * n, k, r;

            for (r = 0; r < n; ++r) {
                const uint16_t *hsrc = s->hvram + (size_t)(syy * n + r) * hw;
                uint16_t *hdst = s->hvram + (size_t)(dyy * n + r) * hw;
                uint32_t *zrow = s->zplane != NULL && !s->checkpoint.active
                                     ? s->zplane + (size_t)(dyy * n + r) * (size_t)zw
                                     : NULL;

                for (i = 0; i < w; ++i) {
                    const uint16_t *a = hsrc + ((sx + i) & (JBI_VRAM_W - 1)) * n;
                    for (k = 0; k < n; ++k)
                        line[i * n + k] = a[k];
                }
                for (i = 0; i < w; ++i) {
                    int at = ((dx + i) & (JBI_VRAM_W - 1)) * n;
                    uint16_t *c = hdst + at;
                    for (k = 0; k < n; ++k) {
                        if (mask.check && (c[k] & 0x8000))
                            continue;
                        c[k] = (uint16_t)(line[i * n + k] | mask.set);
                        if (zrow != NULL && at + k < zw)
                            zrow[at + k] = JBI_DEPTH_FAR;
                    }
                }
            }
        }
        for (i = 0; i < w; ++i)
            line[i] = src[(sx + i) & (JBI_VRAM_W - 1)];
        for (i = 0; i < w; ++i) {
            int xx = (dx + i) & (JBI_VRAM_W - 1);
            uint16_t *d = &dst[xx];
            if (mask.check && (*d & 0x8000))
                continue;
            *d = (uint16_t)(line[i] | mask.set);
            zfar_1x(s, xx, dyy);
        }
    }
}
