/*
 * Display output (backend.h, scanout): the display area read out of VRAM
 * as the console's display fetch does, at the internal resolution.
 *
 * Taken from the seed's libgpu present without PsyQ's DISPENV: the display
 * area and mode are arguments, and the frame goes to the caller's buffer.
 */
#include <string.h>

#include "soft/soft_state.h"

/*
 * Copies the display area into pixels, wrapping at the VRAM edges like the
 * display fetch. In 24-bit mode the area's bytes are R, G, B triples read
 * straight through VRAM, starting at the byte address of (x, y). With the
 * display disabled the frame is black.
 *
 * The frame is written as bytes (a 15-bit pixel low byte first), so the
 * caller's buffer may be of any type.
 *
 * At scale N the frame is N times as wide and high: 15-bit frames come
 * from the scaled VRAM, and 24-bit ones (decoded video, uploaded by the
 * CPU) from the 1x VRAM, each pixel repeated N x N.
 */
int jbi_soft_scanout(jbi_backend *b, int x0, int y0, int w0, int h0, int rgb24_mode, int enabled,
                     void *pixels, int *width, int *height, int *stride_out)
{
    jbi_soft *s = (jbi_soft *)b;
    int w, h, rgb24, row, stride, n = s->scale;
    uint8_t *frame = pixels;

    /* The default area and the limits every backend applies. */
    jbi_display_area(w0, h0, rgb24_mode, &w, &h, &rgb24);
    stride = (rgb24 ? w * 3 : w * 2) * n;
    /* Queued drawing finished, and stale 1x tiles filled in where the 1x
       VRAM is read: for 24-bit display above 1x (soft.c), and at 1x. */
    jbi_policy_scanout(&s->policy, x0, y0, w, h, rgb24, enabled);

    if (enabled && rgb24)
        jbi_soft_low_access(s, x0, y0, (w * 3 + 1) / 2, h, 0);
    if (!enabled) {
        int i;
        for (i = 0; i < stride * h * n; ++i)
            frame[i] = 0;
    } else if (n > 1 && !rgb24) {
        int x = x0 & (JBI_VRAM_W - 1), y = y0, hw = JBI_VRAM_W * n;

        for (row = 0; row < h * n; ++row) {
            const uint16_t *src =
                s->hvram + (size_t)((((y + row / n) & (JBI_VRAM_H - 1)) * n) + row % n) * hw;
            uint8_t *d = frame + (size_t)row * stride;
            int first = w * n, start = x * n;

            if (start + first > hw)
                first = hw - start;
            memcpy(d, src + start, (size_t)first * 2);
            memcpy(d + (size_t)first * 2, src, (size_t)(w * n - first) * 2);
        }
    } else {
        int x = x0 & (JBI_VRAM_W - 1), y = y0;

        for (row = 0; row < h; ++row) {
            const uint16_t *src = s->vram + (size_t)((y + row) & (JBI_VRAM_H - 1)) * JBI_VRAM_W;
            uint8_t *dst = frame + (size_t)row * n * stride;
            int i, k;

            if (rgb24) {
                /* The row's bytes as the display fetch sees them: each
                   pixel low byte first. */
                int start = x * 2;
                for (i = 0; i < w * 3; ++i) {
                    int at = (start + i) & (JBI_VRAM_W * 2 - 1);
                    uint8_t c = (uint8_t)(src[at >> 1] >> ((at & 1) * 8));
                    for (k = 0; k < n; ++k)
                        dst[(i / 3 * n + k) * 3 + i % 3] = c;
                }
            } else {
                for (i = 0; i < w; ++i) {
                    uint16_t p = src[(x + i) & (JBI_VRAM_W - 1)];
                    dst[2 * i] = (uint8_t)p;
                    dst[2 * i + 1] = (uint8_t)(p >> 8);
                }
            }
            for (k = 1; k < n; ++k)
                memcpy(dst + (size_t)k * stride, dst, (size_t)stride);
        }
    }
    *width = w * n;
    *height = h * n;
    *stride_out = stride;
    return rgb24 ? JBI_SCANOUT_RGB24 : JBI_SCANOUT_BGR555;
}

/*
 * backend.h's scanout_rgba: a shown 15-bit area widened straight out of
 * the plane it is drawn in (the scaled VRAM above 1x, the 1x one at 1x),
 * with no copy of the 15-bit frame first: the bytes scanout followed by
 * jbi_frame_rgba gives. Row r of the frame is row (y N + r) mod 512 N of
 * the plane (y wrapping at 512, each row N times), and its columns start
 * at x N, wrapping at the plane's width: at most two runs of rows (the
 * plane's bottom edge) by two of columns (its right edge), each given to
 * widen whole.
 */
int jbi_soft_scanout_rgba(jbi_backend *b, int x0, int y0, int w0, int h0, int rgb24_mode,
                          jbi_widen_fn widen, void *user, unsigned opaque, uint8_t *rgba,
                          int *width, int *height)
{
    jbi_soft *s = (jbi_soft *)b;
    int w, h, rgb24, n = s->scale;
    const uint16_t *plane;
    size_t hw, rows, wn, start, first, r0, r;
    size_t stride;

    jbi_display_area(w0, h0, rgb24_mode, &w, &h, &rgb24);
    if (rgb24)
        return 0;
    jbi_policy_scanout(&s->policy, x0, y0, w, h, 0, 1);
    plane = n > 1 ? s->hvram : s->vram;
    hw = (size_t)JBI_VRAM_W * n;
    rows = (size_t)JBI_VRAM_H * n;
    wn = (size_t)w * n;
    stride = wn * 4;
    start = (size_t)(x0 & (JBI_VRAM_W - 1)) * n;
    first = start + wn > hw ? hw - start : wn;
    r0 = (size_t)(y0 & (JBI_VRAM_H - 1)) * n;
    for (r = 0; r < (size_t)h * n;) {
        size_t at = (r0 + r) % rows, count = (size_t)h * n - r;
        const uint8_t *src = (const uint8_t *)(plane + at * hw);
        uint8_t *dst = rgba + r * stride;

        if (count > rows - at)
            count = rows - at; /* up to the plane's bottom edge */
        widen(user, src + start * 2, hw * 2, dst, stride, count, first, opaque);
        if (first < wn)
            widen(user, src, hw * 2, dst + first * 4, stride, count, wn - first, opaque);
        r += count;
    }
    *width = w * n;
    *height = h * n;
    return 1;
}

/*
 * The depth of the display area (backend.h, depth_scanout): each scaled
 * pixel's from the plane where its 1x column lies in the window, else
 * +INFINITY; rows and columns wrap at the VRAM edges as the picture's do.
 */
void jbi_soft_depth_scanout(jbi_backend *b, int x0, int y0, int w, int h, uint32_t *dst)
{
    jbi_soft *s = (jbi_soft *)b;
    /* In the plane's own pixels: rows from (y0 N) and columns from (x0 N),
       each wrapping at the plane's edge (512N, 1024N), which is where the
       1x rows and columns wrap. A row is two runs at most (before and
       after its wrap), each copied where it is in the window. */
    int n = s->scale, zw = s->zwin * n, pw = JBI_VRAM_W * n, ph = JBI_VRAM_H * n;
    int x = (x0 & (JBI_VRAM_W - 1)) * n, y = (y0 & (JBI_VRAM_H - 1)) * n, wn = w * n, row;
    int first = wn < pw - x ? wn : pw - x;

    jbi_policy_flush(&s->policy);
    for (row = 0; row < h * n; ++row) {
        const uint32_t *src =
            s->zplane != NULL ? s->zplane + (size_t)((y + row) % ph) * (size_t)zw : NULL;
        uint32_t *d = dst + (size_t)row * (size_t)wn;
        int run;

        for (run = 0; run < 2; ++run) {
            int from = run == 0 ? x : 0, at = run == 0 ? 0 : first;
            int len = run == 0 ? first : wn - first, in = 0, i;

            if (src != NULL && from < zw)
                in = from + len <= zw ? len : zw - from;
            if (in > 0)
                memcpy(d + at, src + from, (size_t)in * sizeof *d);
            for (i = in; i < len; ++i)
                d[at + i] = JBI_DEPTH_FAR;
        }
    }
}
