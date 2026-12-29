#ifndef JBI_GEOM_DIVIDE_H
#define JBI_GEOM_DIVIDE_H

#include <stdint.h>

#include "core/compiler.h"

/* The reciprocal seed table: entry i is max(0, (0x40000 / (i + 0x100) + 1)
   / 2 - 0x101), for i = 0..0x100, expanded at compile time. */
#define UNR_V(i) ((0x40000 / ((i) + 0x100) + 1) / 2 - 0x101)
#define UNR(i) (UNR_V(i) > 0 ? UNR_V(i) : 0)
#define UNR4(i) UNR(i), UNR((i) + 1), UNR((i) + 2), UNR((i) + 3)
#define UNR16(i) UNR4(i), UNR4((i) + 4), UNR4((i) + 8), UNR4((i) + 12)
#define UNR64(i) UNR16(i), UNR16((i) + 16), UNR16((i) + 32), UNR16((i) + 48)
static const unsigned char unr_table[0x101] = {
    UNR64(0), UNR64(64), UNR64(128), UNR64(192), UNR(256),
};

#undef UNR64
#undef UNR16
#undef UNR4
#undef UNR
#undef UNR_V

/* RTPS and RTPT after the overflow test. Both arguments are unsigned
   16-bit values with h < 2 * sz, so sz is nonzero. The reciprocal can
   still round the result up to the saturation limit. */
static JBI_ALWAYS_INLINE uint32_t jbi_gte_quotient(uint32_t h, uint32_t sz)
{
    uint32_t z, n, d, u;
    uint64_t q;

    z = (uint32_t)jbi_clz32(sz) - 16;
    n = h << z;
    d = sz << z;
    u = unr_table[(d - 0x7fc0) >> 7] + 0x101u;
    d = (0x2000080u - d * u) >> 8;
    d = (0x0000080u + d * u) >> 8;
    q = ((uint64_t)n * d + 0x8000u) >> 16;
    return q > 0x1ffff ? 0x1ffff : (uint32_t)q;
}

#endif
