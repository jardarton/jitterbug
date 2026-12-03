// Texturing for draw.comp: texel fetches through the texture window, from
// the 1x VRAM and the palette pool, as src/soft/raster.c's tex_fetch does
// (src/raster/setup.h, "How a pixel is computed from a record", is the
// specification). The perspective-correct values are persp.glsl's.
//
// Included after wide.glsl, vram.glsl and bindings.glsl.

// The palette pool (src/vk/vk.c, "Memory"): 16-bit entries, two a word,
// written only by copies (the queue policy's palette events), which the
// barriers between commands order with the dispatches that read it.
layout(set = 0, binding = 1, std430) readonly buffer Pool { uint pool[]; };

// The words of a record (jbi_rec_draw, draw.c checks the offsets).
#define REC_DEPTH 6u
#define REC_TPX 12u
#define REC_TPY 13u
#define REC_CLUT_X 14u
#define REC_CLUT_Y 15u
#define REC_AND_X 16u
#define REC_OR_X 17u
#define REC_AND_Y 18u
#define REC_OR_Y 19u
#define REC_CLUT 20u

// The 1x pixel (x, y), x in 0..1023, y in 0..511.
uint vram_pixel(uint x, uint y)
{
    return half_of(vram[y * WORDS_W + (x >> 1u)], x & 1u);
}

// The texel at (u, v) of the record at word base (u and v modulo 256,
// then through the window): 4- and 8-bit indices into the palette in
// force, the pool's slot (jbi_rec_draw.clut) or, with none
// (JBI_REC_NO_CLUT, the cache off), the CLUT in VRAM; 15-bit texels as
// they are.
uint tex_fetch(uint base, uint u, uint v)
{
    uint depth = staging[base + REC_DEPTH];
    uint tpx = staging[base + REC_TPX];
    uint row = (staging[base + REC_TPY] + (((v & 0xffu) & staging[base + REC_AND_Y]) |
                                           staging[base + REC_OR_Y])) &
               (VRAM_H - 1u);
    uint index;
    int clut;

    u = ((u & 0xffu) & staging[base + REC_AND_X]) | staging[base + REC_OR_X];
    if (depth == 15u)
        return vram_pixel((tpx + u) & (VRAM_W - 1u), row);
    if (depth == 4u)
        index = (vram_pixel((tpx + (u >> 2u)) & (VRAM_W - 1u), row) >> ((u & 3u) << 2u)) & 0xfu;
    else
        index = (vram_pixel((tpx + (u >> 1u)) & (VRAM_W - 1u), row) >> ((u & 1u) << 3u)) & 0xffu;
    clut = int(staging[base + REC_CLUT]);
    if (clut >= 0) {
        uint k = uint(clut) + index;
        return half_of(pool[k >> 1u], k & 1u);
    }
    return vram_pixel((staging[base + REC_CLUT_X] + index) & (VRAM_W - 1u),
                      staging[base + REC_CLUT_Y]);
}
