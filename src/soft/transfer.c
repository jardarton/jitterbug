/*
 * The software backend's VRAM transfers (backend.h): fill, CPU to VRAM,
 * VRAM to CPU and VRAM to VRAM, with the hardware's wrapping at the VRAM
 * edges. Each updates both VRAMs above 1x. With depth export, every pixel
 * a load or a copy writes in the pass displayed (the scaled VRAM above 1x)
 * gets depth +INFINITY where it lies in the window (backend.h, depth).
 */
#include <stddef.h>
#include <string.h>

#include "soft/soft_state.h"

/* Queued like a primitive (an isbg DR_ENV fills inside a primitive list),
   as the policy's record (jbi_policy_fill). */
void jbi_soft_fill(jbi_backend *b, int x, int y, int w, int h, uint16_t color)
{
    jbi_policy_fill(&((jbi_soft *)b)->policy, x, y, w, h, color);
}

/* CPU to VRAM writes honour the mask settings. */
void jbi_soft_load(jbi_backend *b, int x, int y, int w, int h, const uint16_t *src,
                   jbi_mask mask)
{
    jbi_soft *s = (jbi_soft *)b;
    int i, j;

    jbi_policy_load(&s->policy);
    jbi_soft_low_access(s, x, y, w, h, 1);
    jbi_soft_checkpoint_touch(s, x, y, w, h);
    for (j = 0; j < h; ++j) {
        int yy = (y + j) & (JBI_VRAM_H - 1);
        uint16_t *row = s->vram + (size_t)yy * JBI_VRAM_W;
        for (i = 0; i < w; ++i) {
            int xx = (x + i) & (JBI_VRAM_W - 1);
            uint16_t *dst = &row[xx];
            uint16_t pix = *src++;
            if (s->hvram != NULL)
                jbi_soft_hires_put(s, xx, yy, pix, mask.check, mask.set, 1);
            if (mask.check && (*dst & 0x8000))
                continue;
            *dst = (uint16_t)(pix | mask.set);
            jbi_soft_zfar_1x(s, xx, yy);
        }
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
    if (s->hvram != NULL) {
        for (j = 0; j < h; ++j)
            for (i = 0; i < w; ++i)
                *dst++ = jbi_soft_hires_average(s, (x + i) & (JBI_VRAM_W - 1),
                                                (y + j) & (JBI_VRAM_H - 1));
        return;
    }
    for (j = 0; j < h; ++j) {
        const uint16_t *row = s->vram + (size_t)((y + j) & (JBI_VRAM_H - 1)) * JBI_VRAM_W;
        for (i = 0; i < w; ++i)
            *dst++ = row[(x + i) & (JBI_VRAM_W - 1)];
    }
}

/* The 1x VRAM as it is kept, after filling in stale tiles (soft.c), which
   only exist with exact_1x off. */
void jbi_soft_store_1x(jbi_backend *b, int x, int y, int w, int h, uint16_t *dst)
{
    jbi_soft *s = (jbi_soft *)b;
    int i, j;

    jbi_policy_store_1x(&s->policy, x, y, w, h);
    jbi_soft_low_access(s, x, y, w, h, 0);
    for (j = 0; j < h; ++j) {
        const uint16_t *row = s->vram + (size_t)((y + j) & (JBI_VRAM_H - 1)) * JBI_VRAM_W;
        for (i = 0; i < w; ++i)
            *dst++ = row[(x + i) & (JBI_VRAM_W - 1)];
    }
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
        if (!mask.check && !mask.set && (s->zplane == NULL || s->checkpoint.active) &&
            sx >= 0 && dx >= 0 && w > 0 && sx <= JBI_VRAM_W - w && dx <= JBI_VRAM_W - w) {
            memmove(dst + dx, src + sx, (size_t)w * 2);
            if (s->hvram != NULL) {
                int n = s->scale, hw = JBI_VRAM_W * n;
                for (i = 0; i < n; ++i)
                    memmove(s->hvram + (dyy * n + i) * hw + dx * n,
                            s->hvram + (syy * n + i) * hw + sx * n, (size_t)w * n * 2);
            }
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
            jbi_soft_zfar_1x(s, xx, dyy);
        }
    }
}
