// The backend's descriptor set (src/vk/batch.c), all as 32-bit words:
//   0 VRAM, the 1x plane;
//   1 the palette pool (texture.glsl declares it);
//   2 the open batch's staging (uploads from the CPU: loads' pixels, fill
//     records, tile lists);
//   3 the scaled plane (vram.glsl has its layout; src/vk/scaled.c makes
//     it), or at 1x, where there is none, VRAM bound again in its place,
//     which no shader then reads or writes through this binding;
//   4 scratch, device-local: the serial copy's row (copy_rows.comp) and a
//     scaled store's averaged pixels (average.comp).
// VRAM, the scaled plane and scratch are coherent so that a serial copy
// (copy_rows.comp), one workgroup, sees its own earlier writes.
layout(set = 0, binding = 0, std430) coherent buffer Vram { uint vram[]; };
layout(set = 0, binding = 2, std430) readonly buffer Staging { uint staging[]; };
layout(set = 0, binding = 3, std430) coherent buffer Hvram { uint hvram[]; };
layout(set = 0, binding = 4, std430) coherent buffer Scratch { uint scratch[]; };

// Staged pixel k (16-bit, from the start of the staging buffer).
uint staged_pixel(uint k)
{
    return half_of(staging[k >> 1], k & 1u);
}

// Word `at` of a plane: plane 0 the 1x one (vram), 1 the scaled one
// (hvram). plane is the same in every invocation of a dispatch.
uint plane_get(uint plane, uint at)
{
    return plane == 0u ? vram[at] : hvram[at];
}

void plane_set(uint plane, uint at, uint word)
{
    if (plane == 0u)
        vram[at] = word;
    else
        hvram[at] = word;
}
