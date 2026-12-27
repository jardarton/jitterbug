// A tiled dispatch made entirely of opaque, modulated 15-bit uploads.
// The 1x source is immutable throughout this dispatch. No destination
// colour can affect a covered pixel. Each invocation owns the same words
// for every record in its bin, so it can store the pairs directly, reading
// the other half of a word only at a triangle boundary.

#ifdef JB_SCALED
#define OPAQUE_HEAD HTRI_HEAD
#define OPAQUE_FRAC HF
#define opaque_span htri_span
#else
#define OPAQUE_HEAD TRI_HEAD
#define OPAQUE_FRAC 32
#define opaque_span tri_span
#endif

// direct_upload proved the whole window lies inside VRAM. Pack u
// and v at their final bit positions in the 1024-pixel row. Mask and
// set both coordinates together, then add the page in one operation.
// Even at column 1023 there is no carry into the row.
uint upload_texel(uint base, uint uv)
{
    uint page = staging[base + REC_TPX] | (staging[base + REC_TPY] << 10);
    uint keep = (staging[base + REC_AND_X] & 255u) | ((staging[base + REC_AND_Y] & 255u) << 10);
    uint set_bits = staging[base + REC_OR_X] | (staging[base + REC_OR_Y] << 10);
    uint addr = page + ((uv & keep) | set_bits);

    return half_of(vram[addr >> 1], addr & 1u);
}

uint opaque_pixel(uint t, int r, int g, int b, int x, int y)
{
#ifdef JB_SCALED
    return modulate(t, r, g, b);
#else
    ivec3 c = modulate_dither(t, r, g, b, x, y);

    return uint(c.r | c.g << 5 | c.b << 10);
#endif
}

// Start at the first touched word. A discarded outer half can
// only fetch within the same proven texture window.
void opaque_affine(uint base, int y, int x0, int lo, int hi, bool power)
{
    int start = lo & ~1;
    uint q[5], step[5];
#ifdef JB_SCALED
    int low[5], high[5];
    int shift = findLSB(pc.n);
#endif
    uint set_mask = staging[base + 8u];

    for (uint k = 0u; k < 5u; ++k) {
        uint a = base + OPAQUE_HEAD + k;
        step[k] = staging[a + 5u];
        q[k] = staging[a] + step[k] * uint(start) + staging[a + 10u] * uint(y);
#ifdef JB_SCALED
        low[k] = int(staging[a + 15u]);
        high[k] = int(staging[a + 20u]);
#endif
    }
    // Expose the fixed word budget to the compiler. A lane starts
    // on an even column and owns four pixels at 1x, eight scaled.
    for (int iword = 0; iword < (SCALED ? 4 : 2); ++iword) {
        int x = start + iword * 2;
        if (x >= hi)
            break;
        uint word = 0u;
        for (int j = 0; j < 2; ++j) {
            int val[5];

            for (uint k = 0u; k < 5u; ++k) {
#ifdef JB_SCALED
                int c = clamp(int(q[k]) >> 16, low[k], high[k]);
                val[k] = power ? c >> shift : div_n(c);
#else
                val[k] = int(q[k] >> 16);
#endif
                q[k] += step[k];
            }
            uint uv = (uint(val[3]) & 255u) | (uint(val[4]) << 10);
            uint t = upload_texel(base, uv);
            uint p = opaque_pixel(t, val[0], val[1], val[2], x + j, y) | set_mask;
            word |= p << (16 * j);
        }
        uint i = uint(x - x0) >> 1;
        if (x < lo)
            word = (word & 0xffff0000u) | (plane_word(i) & 0xffffu);
        if (x + 1 >= hi)
            word = (word & 0xffffu) | (plane_word(i) & 0xffff0000u);
        plane_put(i, word);
    }
}

int opaque_attr(int64_t a)
{
    return SHORT_SPAN ? int(uint(a) >> 24) : int(jbi_w_sar64(a, OPAQUE_FRAC));
}

// Keep one low half across segment boundaries. Segment origins and
// endpoints are the triangle's, even when the invocation starts mid-span.
void opaque_persp(uint base, int y, int x0, int xl, int xr, int lo, int hi)
{
    int64_t v[5], step[5];
    uint ends[5] = uint[5](0u, 0u, 0u, 0u, 0u);
    zrun z = zrun(0u, 0u, 0);
    int next = lo;
    bool held = false;
    uint first = 0u, set_mask = staging[base + 8u];
    uint last_uv = ~0u, t = 0u;

    for (uint k = 0u; k < 5u; ++k) {
        v[k] = 0L;
        step[k] = 0L;
    }
    if ((lo & 1) != 0)
        first = plane_word(uint(lo - x0) >> 1) & 0xffffu;
    for (int x = lo; x < hi;) {
        persp_segment(base + OPAQUE_HEAD, OPAQUE_FRAC, y, xl, xr, x, v, step, next, held, ends,
                      0u, false, z, true);
        for (int stop = min(next, hi); x < stop; ++x) {
            uint u = uint(opaque_attr(v[3])) & 255u;
            uint w = uint(opaque_attr(v[4])) & 255u;
            uint uv = u | (w << 10);

            if (!SCALED || uv != last_uv) {
                t = upload_texel(base, uv);
                last_uv = uv;
            }
            uint p = opaque_pixel(t, opaque_attr(v[0]), opaque_attr(v[1]), opaque_attr(v[2]),
                                  x, y) | set_mask;
            if ((x & 1) != 0)
                plane_put(uint(x - x0) >> 1, first | (p << 16));
            else
                first = p;
            for (uint k = 0u; k < 5u; ++k)
                v[k] = SHORT_SPAN ? int64_t(uint(v[k]) + uint(step[k]))
                                  : jbi_w_addw64(v[k], step[k]);
        }
    }
    if ((hi & 1) != 0) {
        uint last = uint(hi - x0) >> 1;
        plane_put(last, first | (plane_word(last) & 0xffff0000u));
    }
}

void main()
{
    uint head = pc.bins + gl_WorkGroupID.x * 3u;
    uint b = staging[head], first = staging[head + 1u], count = staging[head + 2u];
    // As in tiled_dispatch: four or eight affine pixels, sixteen perspective.
    bool persp = pc.row0 != 0u;
    int part = persp ? 16 : SCALED ? 8 : 4;
    uint at = (gl_WorkGroupID.y * GROUP + gl_LocalInvocationID.x) * uint(part);
    int y = int(((b >> 8u) << pc.shift) + (at >> pc.shift));
    int x0 = int(((b & 255u) << pc.shift) + (at & ((1u << pc.shift) - 1u)));
    px_at = uint(y) * WORDS_W * pc.n + uint(x0 >> 1);

    for (uint k = 0u; k < count; ++k) {
        uint base = pc.recs + (staging[pc.index + first + k] & ENTRY_OFFSET);
        int xl, xr;

        if (!opaque_span(base, y, xl, xr))
            continue;
        int lo = max(x0, xl), hi = min(x0 + part, xr);
        if (lo >= hi)
            continue;
        if (persp)
            opaque_persp(base, y, x0, xl, xr, lo, hi);
        else if (!SCALED || (pc.n & (pc.n - 1u)) == 0u)
            opaque_affine(base, y, x0, lo, hi, true);
        else
            opaque_affine(base, y, x0, lo, hi, false);
    }
}
