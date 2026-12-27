// The backend's descriptor set (src/vk/batch.c), all as 32-bit words:
//   0 VRAM, the 1x plane;
//   1 the palette pool (texture.glsl declares it);
//   2 the open batch's staging (uploads from the CPU: loads' pixels, fill
//     records, tile lists);
//   3 the scaled plane (vram.glsl has its layout; src/vk/scaled.c makes
//     it), or at 1x, where there is none, VRAM bound again in its place,
//     which no shader then reads or writes through this binding.
// Four storage buffers, the most every device has for a stage; scratch is
// the pool's buffer after its entries (scratch.glsl).
//
// A scaled draw only samples 1x VRAM. Tiled 1x draws own disjoint
// words and never sample a tile being written. Keep coherent access
// for pipelines that can draw serially from their own output, and
// for transfers such as copy_rows.comp with its workgroup barriers.
#if defined(JB_DRAW) && defined(JB_SCALED)
layout(set = 0, binding = 0, std430) readonly buffer Vram { uint vram[]; };
#elif defined(JB_DRAW) && (!defined(JB_PERSP) || defined(JB_OPAQUE))
layout(set = 0, binding = 0, std430) buffer Vram { uint vram[]; };
#else
layout(set = 0, binding = 0, std430) coherent buffer Vram { uint vram[]; };
#endif
layout(set = 0, binding = 2, std430) readonly buffer Staging { uint staging[]; };
layout(set = 0, binding = 3, std430) coherent buffer Hvram { uint hvram[]; };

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

void plane_set(uint plane, uint at, uint word)
{
    if (plane == 0u)
        vram[at] = word;
    else
        hvram[at] = word;
}
#endif
