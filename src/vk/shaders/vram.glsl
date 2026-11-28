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
// The scaled plane (src/vk/scaled.c), at scale N from 2 to 8: 1024N x
// 512N pixels in the same layout, 512N words a row: pixel (X, Y) is half
// X & 1 of word Y * 512N + X / 2. The 1x pixel (x, y) is the N x N block
// of scaled pixels (xN + i, yN + j), i and j in 0..N-1, as in the software
// backend (src/soft/soft.c). At an odd N a block's columns start at an odd
// X every other 1x pixel, so the word holding a block's last column may
// hold the next block's first: an owner of scaled words works out each
// half's 1x pixel (X / N) by itself.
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

// The words a row of a plane at scale n has (n 1 for the 1x plane), and
// the word holding the plane's pixel (x, y).
uint plane_words_w(uint n)
{
    return WORDS_W * n;
}

uint plane_word_at(uint n, uint x, uint y)
{
    return y * (WORDS_W * n) + (x >> 1u);
}
