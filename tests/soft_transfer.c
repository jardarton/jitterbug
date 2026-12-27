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
    b->destroy(b);
    return !ok;
}
