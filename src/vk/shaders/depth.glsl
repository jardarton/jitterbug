// Depth export (src/raster/depth.h; src/vk/vk.c, "Depth"): the depth
// plane, in the palette pool's buffer (binding 1) after scratch, from word
// DEPTH_WORD (vk_state.h, JBI_VK_DEPTH_AT, which checks it): the window's
// columns at the plane's scale (pc.zw pixels a row, the shader's own push
// constant) by all of its rows, a binary32's bits a pixel. Written only:
// nothing reads it while drawing, so a dispatch's writes of it need no
// order but each pixel's own. In draw.comp's shared rows the owner
// can change between records. The workgroup keeps each pixel's last
// written depth and stores it once at the end of the dispatch. Another
// declaration of binding 1 beside texture.glsl's and scratch.glsl's, of
// the same storage buffer, which Vulkan allows (the words they use never
// meet).
layout(set = 0, binding = 1, std430) buffer PoolDepth { uint pool_depth[]; };

#define DEPTH_WORD 295168u
// The bits of +INFINITY (depth.h, JBI_DEPTH_FAR).
#define DEPTH_FAR 0x7f800000u

// Pixel (x, y) of the plane gets depth bits z, where x is inside the
// window (zw of them a row).
void depth_store(uint x, uint y, uint zw, uint z)
{
    if (x < zw)
        pool_depth[DEPTH_WORD + y * zw + x] = z;
}

// jbi_depth_bits: v 2^-frac (0 < v < 2^31) as binary32 bits, rounded to
// the nearest, ties to even, held to FLT_MIN..FLT_MAX; integers only, so
// the same bits as the CPU's on any device. The mantissa m (2^23..2^24)
// is v rounded to 24 bits, ties to even, by adding half less one plus the
// kept part's low bit (no carry out: v < 2^31). For frac in -96..126
// (depth.h, JBI_DEPTH_FAST_LO..HI, which every record's is at the
// console's level) every such v is a normal binary32 that does not round
// to 2^128, and adding m - 2^23 to the exponent's field lets m = 2^24
// carry into it, as the round up to the next power of two must
// (jbi_depth_bits_fast): no more branches. Otherwise m = 2^24 moves to
// the next exponent, which is then held to the range.
uint depth_bits(uint v, int frac)
{
    if (v == 0u)
        return 0x00800000u;
    int l = findMSB(v) + 1, e;
    uint m;

    if (l > 24) {
        uint sh = uint(l - 24);

        m = (v + ((1u << (sh - 1u)) - 1u) + ((v >> sh) & 1u)) >> sh;
    } else {
        m = v << uint(24 - l);
    }
    if (frac >= -96 && frac <= 126)
        return (uint(l - 1 - frac + 127) << 23) + m - 0x800000u;
    if (m == (1u << 24)) {
        m >>= 1;
        ++l;
    }
    e = l - 1 - frac + 127;
    if (e >= 255)
        return 0x7f7fffffu;
    if (e <= 0)
        return 0x00800000u;
    return uint(e) << 23 | (m & 0x7fffffu);
}
