/*
 * jb-view's images (cli.h): frames rescaled for the sheet, debug IDs in
 * false colour and the bucket heatmap, written with the library's own PNG
 * writer (jb_png_write). Integer arithmetic only, so the same bytes
 * everywhere.
 */
#include "cli.h"

#include <stdlib.h>
#include <string.h>

int jv_image_alloc(jv_image *im, int width, int height, uint32_t fill)
{
    size_t i, n = (size_t)width * (size_t)height;

    im->width = width;
    im->height = height;
    im->rgba = malloc(n * 4 + 1);
    if (im->rgba == NULL) {
        jv_error("no memory for a %d x %d image", width, height);
        return 0;
    }
    for (i = 0; i < n; ++i) {
        im->rgba[4 * i] = (uint8_t)(fill & 0xff);
        im->rgba[4 * i + 1] = (uint8_t)(fill >> 8 & 0xff);
        im->rgba[4 * i + 2] = (uint8_t)(fill >> 16 & 0xff);
        im->rgba[4 * i + 3] = 255;
    }
    return 1;
}

void jv_image_free(jv_image *im)
{
    free(im->rgba);
    memset(im, 0, sizeof *im);
}

void jv_image_blit(jv_image *dst, int x, int y, const uint8_t *src, int width, int height)
{
    int row, x0 = x < 0 ? -x : 0, x1 = x + width > dst->width ? dst->width - x : width;

    if (x1 <= x0)
        return;
    for (row = 0; row < height; ++row) {
        if (y + row < 0 || y + row >= dst->height)
            continue;
        memcpy(dst->rgba + ((size_t)(y + row) * (size_t)dst->width + (size_t)(x + x0)) * 4,
               src + ((size_t)row * (size_t)width + (size_t)x0) * 4, (size_t)(x1 - x0) * 4);
    }
}

int jv_image_rescale(jv_image *out, const uint8_t *src, int width, int height, int from, int to)
{
    int w = width / from * to, h = height / from * to, x, y, c;

    if (!jv_image_alloc(out, w, h, 0))
        return 0;
    if (from > to && from % to == 0) {
        int k = from / to, i, j;

        for (y = 0; y < h; ++y)
            for (x = 0; x < w; ++x)
                for (c = 0; c < 4; ++c) {
                    unsigned sum = 0;

                    for (j = 0; j < k; ++j)
                        for (i = 0; i < k; ++i)
                            sum += src[((size_t)(y * k + j) * (size_t)width + (size_t)(x * k + i)) *
                                           4 +
                                       (size_t)c];
                    out->rgba[((size_t)y * (size_t)w + (size_t)x) * 4 + (size_t)c] =
                        (uint8_t)((sum + (unsigned)(k * k) / 2) / (unsigned)(k * k));
                }
        return 1;
    }
    for (y = 0; y < h; ++y)
        for (x = 0; x < w; ++x)
            memcpy(out->rgba + ((size_t)y * (size_t)w + (size_t)x) * 4,
                   src + ((size_t)(y * from / to) * (size_t)width + (size_t)(x * from / to)) * 4, 4);
    return 1;
}

static void id_colour(uint32_t id, uint8_t *p)
{
    uint32_t h = id * 2654435761u;

    if (id == JB_DEBUG_ID_NONE || id == JB_DEBUG_ID_CONSOLE || id == JB_DEBUG_ID_OTHER) {
        p[0] = p[1] = p[2] = id == JB_DEBUG_ID_NONE ? 0 : 255;
    } else {
        p[0] = (uint8_t)(64 + (h >> 24) % 192);
        p[1] = (uint8_t)(64 + (h >> 16) % 192);
        p[2] = (uint8_t)(64 + (h >> 8) % 192);
    }
    p[3] = 255;
}

int jv_ids_image(jv_image *out, const jv_capture *cap)
{
    size_t i, n = (size_t)cap->width * (size_t)cap->height;

    if (!jv_image_alloc(out, cap->width, cap->height, 0))
        return 0;
    for (i = 0; i < n; ++i)
        id_colour(cap->ids[i], out->rgba + 4 * i);
    return 1;
}

int jv_buckets_image(jv_image *out, const jv_capture *cap)
{
    size_t i, n = (size_t)cap->width * (size_t)cap->height;
    int lo = 1 << 30, hi = -1;
    uint32_t id;

    if (!jv_image_alloc(out, cap->width, cap->height, 0))
        return 0;
    for (id = 1; id <= cap->count; ++id) {
        int b = cap->records[id].bucket;

        if (b >= 0) {
            lo = b < lo ? b : lo;
            hi = b > hi ? b : hi;
        }
    }
    for (i = 0; i < n; ++i) {
        uint8_t *p = out->rgba + 4 * i;
        uint32_t v = cap->ids[i];

        if (v != JB_DEBUG_ID_NONE && v <= cap->count && cap->records[v].bucket >= 0) {
            /* near red, far blue, over the buckets in use */
            int b = hi > lo ? (cap->records[v].bucket - lo) * 255 / (hi - lo) : 0;

            p[0] = (uint8_t)(255 - b);
            p[1] = (uint8_t)(b < 128 ? 2 * b : 2 * (255 - b));
            p[2] = (uint8_t)b;
        }
    }
    return 1;
}

int jv_write_png(const char *path, const jv_image *im)
{
    jb_result r = jb_png_write(path, im->rgba, im->width, im->height, 0);

    if (r != JB_OK) {
        jv_error("%s: cannot write it (%s)", path, jb_result_string(r));
        return 0;
    }
    return 1;
}
