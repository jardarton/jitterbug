// The backend's descriptor set (src/vk/batch.c), all as 32-bit words:
//   0 VRAM, the 1x plane;
//   1 the palette pool (texture.glsl declares it);
//   2 the open batch's staging (uploads from the CPU: loads' pixels, fill
//     records, tile lists);
//   3 the scaled plane (vram.glsl has its layout; src/vk/scaled.c makes
//     it), or at 1x, where there is none, VRAM bound again in its place,
//     which no shader then reads or writes through this binding.
// Four storage buffers, the most every device has for a stage; scratch is
// the pool's buffer after its entries (scratch.glsl). Only the serial copy
// (copy_rows.comp), which synchronises within one workgroup via
// memoryBarrierBuffer(), needs `coherent` (JB_COHERENT_BUFFERS); every
// other dispatch is ordered by global pipeline barriers between commands.
// Shaders that only read VRAM or the scaled plane define JB_VRAM_READONLY
// or JB_HVRAM_READONLY before including this file.
#ifdef JB_COHERENT_BUFFERS
layout(set = 0, binding = 0, std430) coherent buffer Vram { uint vram[]; };
layout(set = 0, binding = 2, std430) readonly buffer Staging { uint staging[]; };
layout(set = 0, binding = 3, std430) coherent buffer Hvram { uint hvram[]; };
#else
#ifdef JB_VRAM_READONLY
layout(set = 0, binding = 0, std430) readonly buffer Vram { uint vram[]; };
#else
layout(set = 0, binding = 0, std430) buffer Vram { uint vram[]; };
#endif
layout(set = 0, binding = 2, std430) readonly buffer Staging { uint staging[]; };
#ifdef JB_HVRAM_READONLY
layout(set = 0, binding = 3, std430) readonly buffer Hvram { uint hvram[]; };
#else
layout(set = 0, binding = 3, std430) buffer Hvram { uint hvram[]; };
#endif
#endif

#ifndef JB_DRAW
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

#if !defined(JB_VRAM_READONLY) && !defined(JB_HVRAM_READONLY)
void plane_set(uint plane, uint at, uint word)
{
    if (plane == 0u)
        vram[at] = word;
    else
        hvram[at] = word;
}
#endif
#endif
