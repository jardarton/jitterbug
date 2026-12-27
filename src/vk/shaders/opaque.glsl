// A tiled dispatch made entirely of opaque, modulated 15-bit uploads.
// The 1x source is immutable throughout this scaled pass. No destination
// colour can affect a covered pixel. Each invocation owns the same words
// for every record in its bin, so it can store the pairs directly, reading
// the other half of a word only at a triangle boundary.

// Choose the scale conversion once for the entire span (plain_affine).
// Start at the first touched word. Both samples are clamped to the
// vertex bounds even when the outer half will be discarded.
void opaque_affine(uint base, int y, int x0, int lo, int hi, bool power)
{
    int start = lo & ~1;
    uint q[5], step[5];
    int low[5], high[5];
    int shift = findLSB(pc.n);
    uint set_mask = staging[base + 8u];

    for (uint k = 0u; k < 5u; ++k) {
        uint a = base + HTRI_HEAD + k;
        step[k] = staging[a + 5u];
        q[k] = staging[a] + step[k] * uint(start) + staging[a + 10u] * uint(y);
        low[k] = int(staging[a + 15u]);
        high[k] = int(staging[a + 20u]);
    }
    for (int x = start; x < hi; x += 2) {
        uint word = 0u;
        for (int j = 0; j < 2; ++j) {
            int val[5];

            for (uint k = 0u; k < 5u; ++k) {
                int c = clamp(int(q[k]) >> 16, low[k], high[k]);
                val[k] = power ? c >> shift : div_n(c);
                q[k] += step[k];
            }
            uint t = tex_fetch_depth(base, uint(val[3]), uint(val[4]), 16u);
            uint p = modulate(t, val[0], val[1], val[2]) | set_mask;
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
        persp_segment(base + HTRI_HEAD, HF, y, xl, xr, x, v, step, next, held, ends,
                      0u, false, z, true);
        for (int stop = min(next, hi); x < stop; ++x) {
            uint u = uint(htri_attr(v[3], SHORT_SPAN)) & 255u;
            uint w = uint(htri_attr(v[4], SHORT_SPAN)) & 255u;
            uint uv = u | (w << 8u);

            if (uv != last_uv) {
                t = tex_fetch_depth(base, u, w, 16u);
                last_uv = uv;
            }
            uint p = modulate(t, htri_attr(v[0], SHORT_SPAN), htri_attr(v[1], SHORT_SPAN),
                              htri_attr(v[2], SHORT_SPAN)) | set_mask;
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
    // As in tiled_dispatch: eight affine or sixteen perspective pixels.
    bool persp = pc.row0 != 0u;
    int part = persp ? 16 : 8;
    uint at = (gl_WorkGroupID.y * GROUP + gl_LocalInvocationID.x) * uint(part);
    int y = int(((b >> 8u) << pc.shift) + (at >> pc.shift));
    int x0 = int(((b & 255u) << pc.shift) + (at & ((1u << pc.shift) - 1u)));
    px_at = uint(y) * WORDS_W * pc.n + uint(x0 >> 1);

    for (uint k = 0u; k < count; ++k) {
        uint base = pc.recs + (staging[pc.index + first + k] & ENTRY_OFFSET);
        int xl, xr;

        if (!htri_span(base, y, xl, xr))
            continue;
        int lo = max(x0, xl), hi = min(x0 + part, xr);
        if (lo >= hi)
            continue;
        if (persp)
            opaque_persp(base, y, x0, xl, xr, lo, hi);
        else if ((pc.n & (pc.n - 1u)) == 0u)
            opaque_affine(base, y, x0, lo, hi, true);
        else
            opaque_affine(base, y, x0, lo, hi, false);
    }
}
