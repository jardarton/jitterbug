// What every VRAM shader of the Vulkan backend shares (src/vk/vk.c says
// how they are run): the bindings, and pixels inside 32-bit words.
//
// VRAM is the 1x plane, 1024 x 512 16-bit pixels, as 512 x 512 words, two
// pixels a word: pixel (x, y) is the low half of word y * 512 + x / 2 for
// an even x, the high half for an odd one. Every invocation that writes
// VRAM owns whole words, and no two invocations of a dispatch own the
// same one, so a word is read, changed and written by one invocation:
// transfers at odd x or of odd widths change one half of a word and keep
// the other.
//
// The bindings are the same in every shader (one descriptor set for the
// whole backend, src/vk/batch.c); a shader declares only those it uses.

#define VRAM_W 1024u
#define VRAM_H 512u
#define WORDS_W 512u

// The 16-bit pixel in half hw of a word (0 low, 1 high), and the word
// with it replaced by p. (half is a reserved word in GLSL.)
uint half_of(uint word, uint hw)
{
    return (word >> (hw * 16u)) & 0xffffu;
}

uint with_half(uint word, uint hw, uint p)
{
    uint shift = hw * 16u;
    return (word & ~(0xffffu << shift)) | (p << shift);
}
