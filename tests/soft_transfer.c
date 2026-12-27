/* Scaled rows agree with the source plane from the first through
 * the last word, including when a scale change follows a draw. */
#include <stdio.h>

#include "soft/soft_state.h"

static int expanded(const jbi_soft *s, int y)
{
    int n = s->scale;

    for (int j = 0; j < n; ++j) {
        const uint16_t *d = s->hvram + (y * n + j) * JBI_VRAM_W * n;

        for (int i = 0; i < JBI_VRAM_W * n; ++i)
            if (d[i] != s->vram[y * JBI_VRAM_W + i / n]) {
                fprintf(stderr, "%dx: row %d, column %d differs from the 1x plane\n", n, y * n + j,
                        i);
                return 0;
            }
    }
    return 1;
}

static int scale_rows(jbi_backend *b, jbi_soft *s, int n)
{
    uint16_t row[JBI_VRAM_W];

    for (int i = 0; i < JBI_VRAM_W; ++i)
        row[i] = (uint16_t)(i * 1237 + n);
    b->load(b, 0, 511, JBI_VRAM_W, 1, row, (jbi_mask){0});
    b->fill(b, 16, 0, 960, 1, (uint16_t)(0x3456 + n));
    if (b->configure(b, n, 0, 1) != n || !expanded(s, 0) || !expanded(s, 1) || !expanded(s, 511))
        return 0;
    /* The tool hook also expands an existing picture in place. */
    uint16_t *vram = jbi_soft_vram(s);

    vram[255 * JBI_VRAM_W] = (uint16_t)n;
    vram[256 * JBI_VRAM_W - 1] = (uint16_t)(0xffff - n);
    jbi_soft_vram_changed(s);
    return expanded(s, 255) && b->configure(b, 1, 0, 1) == 1;
}

/* Include samples that disagree with the corresponding 1x mask bit.
   Check the entire destination rows, the neighbours, and the narrow
   depth window. The first row is at the bottom edge of VRAM. */
static int upload(jbi_backend *b, jbi_soft *s, int x, int w, jbi_mask mask, int checkpoint)
{
    uint16_t data[3 * JBI_VRAM_W + 1], *src = data + 1;
    int n = s->scale;

    for (int i = 0; i < 3 * w; ++i)
        src[i] = (uint16_t)(3437 * i + n);
    for (int row = -1; row < 4; ++row) {
        int y = (511 + row) & 511;

        for (int i = 0; i < JBI_VRAM_W; ++i)
            s->vram[y * JBI_VRAM_W + i] = (i & 1) ? 0x8001 : 1;
        for (int j = 0; j < n; ++j) {
            int r = y * n + j;

            if (s->hvram)
                for (int i = 0; i < JBI_VRAM_W * n; ++i)
                    s->hvram[r * JBI_VRAM_W * n + i] = ((j + i) & 1) ? 1 : 0x8001;
            for (int i = 0; i < s->zwin * n; ++i)
                s->zplane[r * s->zwin * n + i] = 42;
        }
    }
    if (checkpoint && !b->checkpoint_begin(b))
        return 0;
    b->load(b, x, 511, w, 3, src, mask);
    if (checkpoint)
        b->checkpoint_rollback(b);

    for (int row = -1; row < 4; ++row) {
        int y = (511 + row) & 511;

        for (int i = 0; i < JBI_VRAM_W; ++i) {
            int u = (i - x) & 1023;
            int hit = !checkpoint && row >= 0 && row < 3 && u < w;
            uint16_t pix = hit ? (uint16_t)(src[row * w + u] | mask.set) : 0;
            uint16_t old = (i & 1) ? 0x8001 : 1;
            int write = hit && !(mask.check && (old & 0x8000));

            if (s->vram[y * JBI_VRAM_W + i] != (write ? pix : old))
                return 0;
            for (int j = 0; j < n; ++j)
                for (int k = 0; k < n; ++k) {
                    int r = y * n + j, c = i * n + k;

                    if (s->hvram) {
                        old = ((j + c) & 1) ? 1 : 0x8001;
                        write = hit && !(mask.check && (old & 0x8000));
                        if (s->hvram[r * JBI_VRAM_W * n + c] != (write ? pix : old))
                            return 0;
                    }
                    if (i < s->zwin &&
                        s->zplane[r * s->zwin * n + c] != (write ? JBI_DEPTH_FAR : 42))
                        return 0;
                }
        }
    }
    return 1;
}

static int readback(jbi_backend *b, jbi_soft *s)
{
    uint16_t data[3 * JBI_VRAM_W + 2];
    const int widths[] = {1, 17, 253, JBI_VRAM_W};
    const int start[] = {0, 7, 1017};
    uint16_t *v = jbi_soft_vram(s);

    for (int i = 0; i < 3 * JBI_VRAM_W; ++i)
        v[(511 * JBI_VRAM_W + i) & (512 * JBI_VRAM_W - 1)] = (uint16_t)(i + 53);
    for (int exact = s->scale > 1; exact <= 1; ++exact)
        for (int a = 0; a < 3; ++a)
            for (int k = 0; k < 4; ++k) {
                int x = start[a], w = widths[k];

                data[0] = data[3 * w + 1] = 0xabcd;
                (exact ? b->store_1x : b->store)(b, x, 511, w, 3, data + 1);
                if (data[0] != 0xabcd || data[3 * w + 1] != 0xabcd)
                    return 0;
                for (int y = 0; y < 3; ++y)
                    for (int i = 0; i < w; ++i)
                        if (data[1 + y * w + i] != 53 + y * JBI_VRAM_W + ((x + i) & 1023))
                            return 0;
            }
    b->store_1x(b, 0, 0, 17, 1, v + 1);
    return v[17] == 53 + JBI_VRAM_W;
}

/* The first destination becomes the next source before y wraps
   through zero. Then test horizontal overlap within a single row. */
static int copy_depth(jbi_backend *b, jbi_soft *s, int checkpoint)
{
    int n = s->scale;

    for (int row = 0; row < 3; ++row) {
        int y = (510 + row) & 511;

        for (int i = 0; i < 120; ++i)
            s->vram[y * JBI_VRAM_W + i] = (uint16_t)(row * 120 + i);
        for (int j = 0; j < n; ++j) {
            int r = y * n + j;

            if (s->hvram)
                for (int i = 0; i < 120 * n; ++i)
                    s->hvram[r * JBI_VRAM_W * n + i] = (uint16_t)(row * 8000 + j * 1000 + i);
            for (int i = 0; i < s->zwin * n; ++i)
                s->zplane[r * s->zwin * n + i] = 123;
        }
    }
    if (checkpoint && !b->checkpoint_begin(b))
        return 0;
    b->copy(b, 1, 510, 5, 511, 113, 2, (jbi_mask){0});
    for (int row = 0; row < 3; ++row) {
        int y = (510 + row) & 511;

        for (int i = 0; i < 120; ++i) {
            int src = i, sy = row;

            while (sy && src >= 5 && src < 118) {
                --sy;
                src -= 4;
            }
            if (s->vram[y * JBI_VRAM_W + i] != sy * 120 + src)
                return 0;
            for (int j = 0; j < n; ++j)
                for (int k = 0; k < n; ++k) {
                    int r = y * n + j, c = i * n + k;

                    if (s->hvram &&
                        s->hvram[r * JBI_VRAM_W * n + c] != sy * 8000 + j * 1000 + src * n + k)
                        return 0;
                    if (i < s->zwin && s->zplane[r * s->zwin * n + c] !=
                                           (sy != row && !checkpoint ? JBI_DEPTH_FAR : 123))
                        return 0;
                }
        }
    }
    b->copy(b, 1, 510, 5, 510, 113, 1, (jbi_mask){0});
    if (s->vram[510 * JBI_VRAM_W + 117] != 113)
        return 0;
    if (s->hvram && s->hvram[(510 * n * JBI_VRAM_W + 117) * n] != 113 * n)
        return 0;
    if (checkpoint)
        b->checkpoint_rollback(b);
    return 1;
}

/* Independent per-component sums. Use different samples inside
   each block, including the mask bit, and cross both edges. */
static int averages(jbi_backend *b, jbi_soft *s)
{
    enum { W = 257, H = 3 };
    int n = s->scale, area = n * n;
    uint16_t *hi = jbi_soft_scaled_raw(s);
    uint16_t expected[W * H], out[W * H];

    for (int j = 0; j < H; ++j)
        for (int i = 0; i < W; ++i) {
            int x = (895 + i) & 1023, y = (511 + j) & 511;
            uint16_t *p = hi + (y * n * JBI_VRAM_W + x) * n;
            int sum[3] = {0};

            for (int k = 0; k < area; ++k) {
                unsigned v = 12347u * (unsigned)(k + 31 * i + j) + 197u * (unsigned)(i * k);
                uint16_t c = (uint16_t)(i % 5 ? v : (k & 1) ? 0xffff : 0x7fff);

                p[(k / n) * JBI_VRAM_W * n + k % n] = c;
                for (int ch = 0; ch < 3; ++ch)
                    sum[ch] += (c >> (5 * ch)) & 31;
            }
            int pix = p[0] & 0x8000;

            for (int ch = 0; ch < 3; ++ch)
                pix |= ((sum[ch] + area / 2) / area) << (5 * ch);
            expected[j * W + i] = (uint16_t)pix;
        }
    b->store(b, 895, 511, W, H, out);
    for (int i = 0; i < W * H; ++i)
        if (out[i] != expected[i])
            return 0;
    b->set_exact_1x(b, 0);
    jbi_soft_lowres_mark(s, 895, 511, W, H);
    b->store_1x(b, 895, 511, W, H, out);
    b->set_exact_1x(b, 1);
    for (int i = 0; i < W * H; ++i)
        if (out[i] != expected[i])
            return 0;
    return 1;
}

static int transfers(jbi_backend *b, jbi_soft *s, int n)
{
    if (b->configure(b, n, 0, 1) != n || b->depth(b, 67) != JBI_CREATE_OK)
        return 0;
    if (!upload(b, s, 3, 1, (jbi_mask){0}, 0) || !upload(b, s, 65, 3, (jbi_mask){0}, 0) ||
        !upload(b, s, 997, 253, (jbi_mask){0, 0x8000}, 0) ||
        !upload(b, s, 17, 1024, (jbi_mask){0}, 0) ||
        !upload(b, s, 13, 89, (jbi_mask){1, 0x8000}, 0) ||
        !upload(b, s, 1021, 97, (jbi_mask){0}, 1))
        return 0;

    /* A tool may upload from either plane. The first pixel written
       overlaps the next source pixel, and so on along the row. */
    uint16_t *v = jbi_soft_vram(s);

    for (int i = 0; i < 11; ++i)
        v[i] = (uint16_t)(17 + i);
    b->load(b, 1, 0, 10, 1, v, (jbi_mask){0});
    if (v[10] != 17)
        return 0;
    if (s->hvram) {
        uint16_t *hi = jbi_soft_scaled_raw(s);

        for (int i = 0; i < 11; ++i)
            hi[i] = (uint16_t)(27 + i);
        b->load(b, 0, 0, 10, 1, hi, (jbi_mask){0});
        if (v[9] != 27)
            return 0;
    }
    return copy_depth(b, s, 0) && copy_depth(b, s, 1) && readback(b, s) &&
           (n == 1 || averages(b, s)) && b->depth(b, 0) == JBI_CREATE_OK;
}

int main(void)
{
    jbi_config cfg = {0};
    int scale, ok = 1;

    cfg.scale = 1;
    cfg.exact_1x = 1;
    cfg.threads = 1;
    jbi_backend *b = jbi_soft_create(&cfg, &scale);

    if (!b)
        return 2;
    for (int n = 2; n <= JBI_MAX_SCALE && ok; ++n)
        ok = scale_rows(b, jbi_soft_from(b), n);
    for (int n = 1; n <= JBI_MAX_SCALE && ok; ++n) {
        ok = transfers(b, jbi_soft_from(b), n);
        if (!ok)
            fprintf(stderr, "%dx: VRAM transfer differs\n", n);
    }
    b->destroy(b);
    return !ok;
}
