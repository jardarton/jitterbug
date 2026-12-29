// Scratch, for the shaders that use it (copy_rows.comp, average.comp):
// the palette pool's buffer (binding 1, which texture.glsl reads as the
// pool) after its entries, from word SCRATCH_WORD (src/vk/vk_state.h,
// JBI_VK_SCRATCH_AT, which checks it), 1 MiB. The serial copy's row
// fits before the retained palette banks (draw.c, palette_at). An
// averaged store can use all of scratch after those draws finish.
// The barrier before every command orders the uses of this buffer.
// Coherent only in the serial copy (copy_rows.comp: JB_COHERENT_BUFFERS),
// whose workgroup reads back its own writes after memoryBarrierBuffer().
#ifdef JB_COHERENT_BUFFERS
layout(set = 0, binding = 1, std430) coherent buffer PoolScratch { uint pool_words[]; };
#else
layout(set = 0, binding = 1, std430) writeonly buffer PoolScratch { uint pool_words[]; };
#endif

#define SCRATCH_WORD 33024u

#ifdef JB_COHERENT_BUFFERS
uint scratch_get(uint i)
{
    return pool_words[SCRATCH_WORD + i];
}
#endif

void scratch_set(uint i, uint word)
{
    pool_words[SCRATCH_WORD + i] = word;
}
