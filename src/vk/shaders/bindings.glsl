// The backend's descriptor set (src/vk/batch.c): VRAM, the palette pool
// and the open batch's staging (uploads from the CPU: loads' pixels, fill
// records, tile lists), all as 32-bit words. VRAM is coherent so that the
// serial copy (copy_rows.comp) sees its own earlier rows within one
// workgroup.
layout(set = 0, binding = 0, std430) coherent buffer Vram { uint vram[]; };
layout(set = 0, binding = 2, std430) readonly buffer Staging { uint staging[]; };

// Staged pixel k (16-bit, from the start of the staging buffer).
uint staged_pixel(uint k)
{
    return half_of(staging[k >> 1], k & 1u);
}
