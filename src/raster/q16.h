/* Compact affine triangle planes at (0, 0) for both backends.
   In each group of five the order is r, g, b, u, v. All subsequent
   evaluation uses unsigned 32-bit multiplication and addition. */
#ifndef JBI_RASTER_Q16_H
#define JBI_RASTER_Q16_H

#include "raster/setup.h"

/* At 1x the Q32 start and both gradients are multiples of 2^20.
   At a covered pixel the exact affine value is in [0,255] plus
   a half and the gradient truncation error, at most (1023+511)/4096.
   The integer part fits in the high half with room to spare. */
static inline void jbi_tri_q16(uint32_t out[15], const jbi_tri_rec *r)
{
    for (int k = 0; k < 5; ++k) {
        uint32_t dx = (uint32_t)((uint64_t)r->dx[k] >> 16);
        uint32_t dy = (uint32_t)((uint64_t)r->dy[k] >> 16);
        uint32_t start = (uint32_t)((uint64_t)r->start[k] >> 16);

        out[k] = start - dx * (uint32_t)r->ax - dy * (uint32_t)r->ay;
        out[k + 5] = dx;
        out[k + 10] = dy;
    }
}

/*
 * At scale n, JBI_RM_Q16 bounds each covered value even after
 * multiplying by n, so bits 24..55 of its Q40 representation suffice
 * (Q16_G in setup.c). To get these at (0, 0) the low 64 bits before
 * shifting by eight suffice. Shifting the unsigned sum yields the
 * same low 56 bits as flooring the full signed one.
 *
 * At powers of two we can keep 1x units for colours and paletted
 * textures. The steps are multiples of 2^25 and never change the
 * bits discarded from the origin.
 *
 * In scaled units, for a Q12 gradient g and Q40 step s = floor(g 2^28 / n),
 * n s = g 2^28 - r, 0 <= r < n. With C the scaled origin, we have
 *
 *   C + (gx x + gy y) 2^28 - (rx x + ry y).
 *
 * The last term is at most 7 (8192 + 4096) in magnitude. Dropping
 * 28 bits therefore borrows at most one from the high part. Fold a
 * constant borrow into the origin. If it could vary over the clipped
 * box, return zero before drawing. Store Q12 with four low zero bits
 * to put the integer part in the high half-word.
 */
static inline int jbi_htri_q16(uint32_t out[15], const jbi_htri_rec *r, int k, int rescale)
{
    uint64_t dx = (uint64_t)(128 - 128 * r->n - r->ax);
    uint64_t dy = (uint64_t)(128 - 128 * r->n - r->ay);
    uint64_t sx = r->sx[k].lo, sy = r->sy[k].lo;
    uint64_t c = ((uint64_t)r->a0[k] << 40) + ((uint64_t)1 << 39) + (1u << 20);

    c += (sx * dx + sy * dy) >> 8;
    if (rescale) {
        uint32_t mask = (1u << 28) - 1, n = (uint32_t)r->n;
        uint32_t rx, ry, low;

        sx *= n;
        sy *= n;
        c *= n;
        rx = (uint32_t)-sx & mask;
        ry = (uint32_t)-sy & mask;
        low = (uint32_t)c & mask;
        if (low < rx * (uint32_t)r->d.x0 + ry * (uint32_t)r->d.y0)
            c -= (uint64_t)1 << 28;
        else if (low < rx * (uint32_t)r->d.x1 + ry * (uint32_t)r->d.y1)
            return 0;
        c &= ~(uint64_t)mask;
        sx += rx;
        sy += ry;
    }
    out[k] = (uint32_t)(c >> 24);
    out[k + 5] = (uint32_t)(sx >> 24);
    out[k + 10] = (uint32_t)(sy >> 24);
    return 1;
}

/* A scaled colour plane is its origin, two steps and two limits.
   Equal steps alone would miss a constant tint or a different clamp. */
static inline int jbi_htri_q16_neutral(const uint32_t a[15], const jbi_htri_rec *h)
{
    for (int i = 0; i < 15; i += 5)
        if (a[i] != a[i + 1] || a[i] != a[i + 2])
            return 0;
    return h->lo[0] == h->lo[1] && h->lo[0] == h->lo[2] &&
           h->hi[0] == h->hi[1] && h->hi[0] == h->hi[2];
}

#endif
