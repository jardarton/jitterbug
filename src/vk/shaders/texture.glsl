// Texturing for draw.comp: texel fetches through the texture window, from
// the 1x VRAM and the palette pool, as src/soft/raster.c's tex_fetch does,
// and the perspective-correct values of a triangle in either pass
// (src/raster/persp.h, jbi_persp_rec_at) from its record (jbi_persp_rec),
// every wide value through wide.glsl. src/raster/setup.h ("How a pixel is computed from a
// record") is the specification of both.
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
// jbi_persp_rec's, from its start (jbi_tri_rec.persp).
#define PERSP_ZETA 0u
#define PERSP_D0 6u
#define PERSP_DDX 12u
#define PERSP_DDY 18u
#define PERSP_XA 24u
#define PERSP_YA 25u
#define PERSP_COUNT 26u
#define PERSP_SPAN 27u
#define PERSP_ATTR 28u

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

// ---------------------------------------------------------------------------
// Perspective-correct values (persp.h, the file's top: steps 1 to 5)

int64_t persp_wide(uint p, uint w)
{
    return jbi_w_join64(staging[p + w], staging[p + w + 1u]);
}

// Vertex i's attribute k of the planes: 0 is 1 (for W), then u, v, r, g, b.
int persp_attr(uint p, int i, int k)
{
    return k == 0 ? 1 : int((staging[p + PERSP_ATTR + uint(k - 1)] >> uint(8 * i)) & 0xffu);
}

// The low 64 bits of a >> s, or of a << -s for s < 0 (-s < 64).
uint64_t persp_norm(jbi_w128 a, int s)
{
    return s >= 0 ? jbi_w2_shr(a, s).lo : jbi_w_shl64(a.lo, -s);
}

// The attributes at pixel (x, y) of the pass of the perspective record at
// word p, in fixed point with frac fractional bits (32 at 1x, 40 scaled)
// and the pass's bias 2^(frac - 16), each clamped to the vertices' range
// (jbi_persp_rec_at): out[0] u, out[1] v, out[2..4] r, g, b when its
// count is 5. D_i(p) in int64, w_i = zeta_i D_i(p) by three 64x64-bit
// products, M and N_k their sums, then the normalised quotient.
void persp_at(uint p, int frac, int x, int y, out int64_t res[5])
{
    int count = int(staging[p + PERSP_COUNT]);
    int64_t dx = jbi_w_from32(x - int(staging[p + PERSP_XA]));
    int64_t dy = jbi_w_from32(y - int(staging[p + PERSP_YA]));
    jbi_w128 w[3], m, n;
    uint64_t mn = 0ul;
    int s = 0;
    bool mpos;

    for (uint i = 0u; i < 3u; ++i) {
        int64_t d = jbi_w_addw64(
            jbi_w_addw64(persp_wide(p, PERSP_D0 + 2u * i),
                         jbi_w_mulw64(persp_wide(p, PERSP_DDX + 2u * i), dx)),
            jbi_w_mulw64(persp_wide(p, PERSP_DDY + 2u * i), dy));
        w[i] = jbi_w2_mul64(persp_wide(p, PERSP_ZETA + 2u * i), d);
    }
    // M = sum w_i (attribute 1 at every vertex).
    m = jbi_w2_add(jbi_w2_add(w[0], w[1]), w[2]);
    mpos = jbi_w2_pos(m);
    if (mpos) {
        s = jbi_w2_bitlen(m) - 31;
        mn = persp_norm(m, s);
    }
    for (int k = 0; k < 5; ++k) {
        int a0, a1, a2, lo, hi;
        uint64_t q = 0ul;

        res[k] = jbi_w_from32(0);
        if (k >= count)
            continue;
        a0 = persp_attr(p, 0, k + 1);
        a1 = persp_attr(p, 1, k + 1);
        a2 = persp_attr(p, 2, k + 1);
        lo = min(min(a0, a1), a2);
        hi = max(max(a0, a1), a2);
        n = jbi_w2_add(jbi_w2_add(jbi_w2_mul32(w[0], a0), jbi_w2_mul32(w[1], a1)),
                       jbi_w2_mul32(w[2], a2));
        if (mpos && jbi_w2_pos(n)) {
            // N' >= 2^40 exactly when N_k >= 2^(40 + s), tested before any
            // shift.
            if (jbi_w2_bitlen(n) > 40 + s) {
                res[k] = jbi_w_join64(0u, uint(hi) << uint(frac - 32));
                continue;
            }
            q = jbi_w_udiv64(jbi_w_shl64(persp_norm(n, s), 22), mn);
        }
        // lo << frac and hi << frac (under 2^48), and q << (frac - 22)
        // plus the bias (under 2^51)
        res[k] = jbi_w2_clamp64(
            jbi_w2_from64(jbi_w_addw64(jbi_w_from_u64(jbi_w_shl64(q, frac - 22)),
                                       jbi_w_from32(1 << (frac - 16)))),
            jbi_w_join64(0u, uint(lo) << uint(frac - 32)),
            jbi_w_join64(0u, uint(hi) << uint(frac - 32)));
    }
}
