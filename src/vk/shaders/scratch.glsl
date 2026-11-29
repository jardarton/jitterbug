// Scratch, for the shaders that use it (copy_rows.comp, average.comp):
// the palette pool's buffer (binding 1, which texture.glsl reads as the
// pool) after its entries, from word SCRATCH_WORD (src/vk/vk_state.h,
// JBI_VK_SCRATCH_AT, which checks it), 1 MiB: the serial copy's row and a
// scaled store's averaged pixels. No dispatch both reads palettes and
// uses scratch, and the barrier before every command orders the two.
// Coherent, so that the serial copy's workgroup sees its own writes.
layout(set = 0, binding = 1, std430) coherent buffer PoolScratch { uint pool_words[]; };

#define SCRATCH_WORD 33024u

uint scratch_get(uint i)
{
    return pool_words[SCRATCH_WORD + i];
}

void scratch_set(uint i, uint word)
{
    pool_words[SCRATCH_WORD + i] = word;
}
