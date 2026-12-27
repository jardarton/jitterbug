// The scaled pass for draw.comp, which includes this after its record
// readers, floor_div, divide.glsl's floor_div_est, blend, the dither
// matrix, its pixel buffer px with put(), and persp_segment: triangles
// (jbi_htri_rec), rectangles (jbi_rect_rec at scale n), lines
// (jbi_hline_rec) and fills
// (jbi_fill_rec) drawn into the scaled plane (bindings.glsl's hvram,
// vram.glsl's layout: 512 n words a row), each pixel by setup.h's closed
// forms ("Triangles scaled", "Perspective-correct triangles",
// "Rectangles", "Lines scaled", "Fills"), which src/soft/raster_hires.c
// steps along its rows. Every wide value through wide.glsl.
// 4- and 8-bit texels and CLUT entries come from the 1x plane
// (texture.glsl's tex_fetch), 15-bit ones from the scaled plane at
// their sub-texel. Dithering is by the 1x pixel, (x / n, y / n).

// Packed scaled triangle words (draw.c, htri_blocks and store_htri).
#define HTRI_HEAD 36u
#define AFFINE_NEUTRAL 1024u
#define HT_SY 56u
#define HT_LO 76u
#define HT_HI 86u
#define HT_AX 96u
#define HT_AY 97u
#define HT_MY 34u
#define HT_CROSS 35u
#define HT_A0 98u
// The scaled pass's fixed point (setup.h, JBI_REC_HF).
#define HF 40

// The scaled plane's pixel (x, y), at scale pc.n.
uint scaled_pixel(uint x, uint y)
{
    return half_of(hvram[y * WORDS_W * pc.n + (x >> 1u)], x & 1u);
}

// A 40-bit value's integer part, and its sub-texel at scale n,
// floor(fract(a) n) (setup.h): a is in [0, 256 2^40), held to its range.
// fract(a) 2^40 is a's low 40 bits (a modulo 2^40, whatever its sign), and
// times n (at most 8) under 2^43: one unsigned product, no wider value.
int hf_int(int64_t a)
{
    return int(jbi_w_sar64(a, HF));
}

int hf_sub(int64_t a, int n)
{
    // At 2x, 4x and 8x the sub-texel is the top one, two or
    // three fractional bits. n is uniform for the dispatch.
    if ((n & (n - 1)) == 0)
        return int(a >> (HF - findLSB(n))) & (n - 1);
    uint64_t f = uint64_t(a) & 0xffffffffffUL;

    return int((f * uint64_t(n)) >> 40);
}

// The texel at (u, v) of the record at word base in the scaled pass (u
// and v modulo 256, then through the window): 15-bit ones from the
// scaled plane, sub-texel (su, sv) of the 1x texel's n x n block, as
// raster_hires.c's fetch_15_hires; 4- and 8-bit ones as at 1x.
uint tex_fetch_15hi(uint base, uint u, uint v, int su, int sv)
{
    uint n = pc.n;
    uint row = (staging[base + REC_TPY] + (((v & 0xffu) & staging[base + REC_AND_Y]) |
                                           staging[base + REC_OR_Y])) &
               (VRAM_H - 1u);
    uint col = (staging[base + REC_TPX] + (((u & 0xffu) & staging[base + REC_AND_X]) |
                                           staging[base + REC_OR_X])) &
               (VRAM_W - 1u);

    return scaled_pixel(col * n + uint(su), row * n + uint(sv));
}

uint tex_fetch_hi(uint base, uint u, uint v, int su, int sv)
{
    return staging[base + REC_DEPTH] == 15u ? tex_fetch_15hi(base, u, v, su, sv)
                                            : tex_fetch(base, u, v);
}

// floor(v / n) for 0 <= v < 2^13 (a scaled coordinate, or one less
// another), as (v rcp) >> 18 with rcp = ceil(2^18 / n) = 2^18 / n + e,
// 0 <= e < 1: v rcp / 2^18 is v / n plus under 2^13 / 2^18 = 1/32, and
// v / n is an integer plus at most (n - 1) / n <= 7/8, so the floor is
// the same; v rcp < 2^31. No division by the scale (draw.comp's top).
int div_n(int v)
{
    return (v * int(pc.rcp)) >> 18;
}

// The dither matrix's entry for scaled pixel (x, y): its 1x pixel's.
int hdither(int x, int y)
{
    return dither_matrix[(div_n(y) & 3) * 4 + (div_n(x) & 3)];
}

// ---------------------------------------------------------------------------
// Triangles

// The signed high bits of start + yq step give the first scaled
// column at or right of this edge. The intercept includes the
// ceiling bias. The step has 38 fractional bits, and the vertex
// coordinates are in units of 1/256 pixel (raster/edge.h).
int hedge(uint base, int yq)
{
    int64_t a = rec_wide(base, 0u), b = rec_wide(base, 2u);
    return int(jbi_w_sar64(jbi_w_addw64(a, jbi_w_mulw64(b, jbi_w_from32(yq))), 46));
}

// A scaled triangle's span on row y, [xl, xr) in its bounds; false if
// empty. Row y is taken at 256 y, the short edge top-mid serving the rows
// with 256 y < my.
bool htri_span(uint base, int y, out int xl, out int xr)
{
    xl = 0;
    xr = 0;
    if (y < rec_int(base, 3u) || y > rec_int(base, 5u))
        return false;
    int yq = y * 256;
    xl = hedge(base + 22u, yq);
    xr = yq < rec_int(base, HT_MY) ? hedge(base + 26u, yq) : hedge(base + 30u, yq);
    if (rec_int(base, HT_CROSS) < 0) {
        int s = xl;
        xl = xr;
        xr = s;
    }
    xl = max(xl, rec_int(base, 2u));
    xr = min(xr, rec_int(base, 4u) + 1);
    return xl < xr;
}

// The 128-bit record field at word w (sx[k], sy[k]).
jbi_w128 rec_w128(uint base, uint w)
{
    return jbi_w2_join(staging[base + w], staging[base + w + 1u], staging[base + w + 2u],
                       staging[base + w + 3u]);
}

// Scaled pixel x of row y, pixel x - x0 of px, drawn by the triangle at word base
// (its mode, its texture depth tdepth, 0 untextured, its semi-transparency
// mode and mask bit) with colour c0, c1, c2 (r, g, b: the integer parts of
// its values where Gouraud, else its flat colour) and, textured, the
// texel at (u, v), the integer parts of its values, and for a 15-bit
// texture the sub-texel (su, sv) (hf_sub): textured, modulated, dithered,
// mask checked and blended; with zon, its depth bits (zput) from zv, the
// depth there (zrun), 2^-zfrac. A 4- or 8-bit texel is kept in last_texel,
// keyed by (u, v) modulo 256 in last_uv (~0u: none yet), as
// raster_hires.c keeps it: the next pixel of the record that takes the
// same one takes it from there. Its texels and CLUT come from the 1x
// plane or the palette pool, which the scaled pass never writes, so the
// texel kept is the one a fetch would read again.
void htri_pixel(uint base, int x, int y, int x0, int c0, int c1, int c2, uint u, uint v, int su,
                int sv, uint mode, uint tdepth, int semi_mode, uint set_mask, bool zon, uint zv,
                int zfrac, inout uint last_uv, inout uint last_texel)
{
    uint i = uint(x - x0);

    if ((mode & RM_CHECK_MASK) != 0u && (px_get(i) & 0x8000u) != 0u)
        return;
    int ch[3] = int[3](c0, c1, c2);
    uint texel = 0u, stp = 0u;
    bool keep = false, dither = (mode & RM_DITHER) != 0u;
    int d = dither ? hdither(x, y) : 0;

    if (tdepth != 0u) {
        if (tdepth == 15u) {
            texel = tex_fetch_15hi(base, u, v, su, sv);
        } else {
            uint uv = (u & 0xffu) | (v & 0xffu) << 8;

            if (uv != last_uv) {
                last_uv = uv;
                last_texel = tex_fetch(base, u, v);
            }
            texel = last_texel;
        }
        keep = texel == 0u; // transparent
        stp = texel & 0x8000u;
        for (uint k = 0u; k < 3u; ++k) {
            int t = int((texel >> (5u * k)) & 31u);

            if ((mode & RM_RAW) != 0u)
                ch[k] = t;
            else if (dither)
                ch[k] = clamp(((t * ch[k]) >> 4) + d, 0, 255) >> 3;
            else
                ch[k] = min((t * ch[k]) >> 7, 31);
        }
    } else {
        for (uint k = 0u; k < 3u; ++k)
            ch[k] = (dither ? clamp(ch[k] + d, 0, 255) : ch[k]) >> 3;
    }
    if (!keep) {
        bool blends = (mode & RM_SEMI) != 0u && (tdepth == 0u || stp != 0u);
        uint out_px = blends ? blend(px_get(i), ch[0], ch[1], ch[2], semi_mode)
                             : uint(ch[0]) | uint(ch[1]) << 5 | uint(ch[2]) << 10;

        put(i, (out_px | stp | set_mask) & 0xffffu);
        if (DEPTH && !blends && (mode & RM_ZCONST) != 0u)
            zput(i, staging[base + REC_ZBITS]);
        else if (zon && !blends)
            zput(i, depth_bits(zv, zfrac));
    }
}

#ifndef JB_DEPTH_EXPORT
// The no-blend Gouraud loops can use integer UVs and write a
// nonzero texel's result directly. A replicated 15-bit upload
// (depth 16) has no STP bits, even with RM_SEMI set. A normal
// 15-bit texture needs sub-texels. Serial drawing needs put().
bool plain_gouraud(uint mode, uint tdepth)
{
    const uint flags = RM_GOURAUD | RM_RAW | RM_DITHER | RM_CHECK_MASK;

    return WORD_TEXELS && !px_serial && (mode & flags) == RM_GOURAUD &&
           (tdepth == 16u || (tdepth != 15u && (mode & RM_SEMI) == 0u));
}

uint modulate(uint t, int r, int g, int b)
{
    return min(((t & 31u) * uint(r)) >> 7, 31u) |
           min((((t >> 5) & 31u) * uint(g)) >> 7, 31u) << 5 |
           min((((t >> 10) & 31u) * uint(b)) >> 7, 31u) << 10;
}

void plain_pixel(uint base, uint i, int r, int g, int b, uint u, uint v, uint tdepth, uint set_mask)
{
    uint p;

    if (tdepth == 0u) {
        p = uint(r >> 3) | uint(g >> 3) << 5 | uint(b >> 3) << 10;
    } else {
        uint t = tex_fetch(base, u, v);

        if (t == 0u)
            return;
        p = modulate(t, r, g, b) | (t & 0x8000u);
    }
    px_set(i, p | set_mask);
}

// Constant arguments keep the scale and lighting choices outside
// the loop. The clamped value is nonnegative and below 256 * n.
void plain_affine(uint base, int x0, int lo, int hi, uint q[5], uint step[5],
                  int low[5], int high[5], uint tdepth, uint set_mask, bool power, bool neutral)
{
    int shift = findLSB(pc.n);

    for (int x = lo; x < hi; ++x) {
        int val[5];

        for (uint k = 0u; k < 5u; ++k) {
            if (neutral && (k == 1u || k == 2u)) {
                val[k] = val[0];
                continue;
            }
            int c = clamp(int(q[k]) >> 16, low[k], high[k]);
            val[k] = power ? c >> shift : div_n(c);
            q[k] += step[k];
        }
        plain_pixel(base, uint(x - x0), val[0], val[1], val[2], uint(val[3]), uint(val[4]),
                    tdepth, set_mask);
    }
}
#endif

// Short perspective spans keep colours in Q24. The direct
// Gouraud loop can keep UV in Q24 too. Otherwise use Q40.
int htri_attr(int64_t a, bool compact)
{
    return compact ? int(uint(a) >> 24) : hf_int(a);
}

void htri_pixel_hf(uint base, int x, int y, int x0, int64_t e[5], int fc[3], uint mode,
                   bool gouraud, uint tdepth, int semi_mode, uint set_mask, bool zon, uint zv,
                   int zfrac, inout uint last_uv, inout uint last_texel, bool short_colour)
{
    int n = int(pc.n);
    bool sub = tdepth == 15u;

    htri_pixel(base, x, y, x0, gouraud ? htri_attr(e[0], short_colour) : fc[0],
               gouraud ? htri_attr(e[1], short_colour) : fc[1],
               gouraud ? htri_attr(e[2], short_colour) : fc[2],
               uint(hf_int(e[3])), uint(hf_int(e[4])),
               sub ? hf_sub(e[3], n) : 0, sub ? hf_sub(e[4], n) : 0, mode, tdepth, semi_mode,
               set_mask, zon, zv, zfrac, last_uv, last_texel);
}

// The values a0 2^40 + 2^39 + 2^20 (half a unit, and HBIAS) of attribute
// k's vertex 0 (apply_htri).
int64_t htri_at0(uint base, uint k)
{
    return jbi_w_addw64(jbi_w_mulw64(jbi_w_from32(rec_int(base, HT_A0 + k)), jbi_w_join64(0u, 256u)),
                        jbi_w_join64(1u << 20, 128u));
}

// apply_htri's 128-bit route, for the pixels [lo, hi) of row y: a
// function of its own, so that its 128-bit values are not live in the
// others' code (a driver gives a shader the registers of its largest
// path).
void apply_htri_wide(uint base, int y, int x0, int xl, int xr, int lo, int hi, uint mode,
                     bool gouraud, uint tdepth, int fc[3], int semi_mode, uint set_mask, bool zon,
                     int zfrac)
{
    int n = int(pc.n);
    jbi_w128 v[5], st[5];
    int64_t e[5];
    int dxq = lo * 256 + 128 - 128 * n - rec_int(base, HT_AX);
    int dyq = y * 256 + 128 - 128 * n - rec_int(base, HT_AY);
    uint last_uv = ~0u, last_texel = 0u;
    zrun z = zrun(0u, 0u, 0);
    bool held = false;
    int next = hi;

    for (uint k = 0u; k < 5u; ++k) {
        v[k] = jbi_w2_from64(jbi_w_from32(0));
        st[k] = v[k];
        if (!(k < 3u ? gouraud : tdepth != 0u))
            continue;
        st[k] = rec_w128(base, HTRI_HEAD + 4u * k);
        v[k] = jbi_w2_add(jbi_w2_sar(jbi_w2_add(jbi_w2_mul32(st[k], dxq),
                                                jbi_w2_mul32(rec_w128(base, HT_SY + 4u * k), dyq)),
                                     8),
                          jbi_w2_from64(htri_at0(base, k)));
    }
    // by depth segments where it has depths (apply_tri)
    for (int x = lo; x < hi;) {
        if (zon)
            depth_segment(tri_depth(base, mode), y, xl, xr, x, next, held, z);
        for (int stop = zon ? min(next, hi) : hi; x < stop; ++x) {
            // held to [lo_k, hi_k] (lo_k <= hi_k)
            for (uint k = 0u; k < 5u; ++k)
                e[k] = jbi_w2_clamp64(v[k], rec_wide(base, HT_LO + 2u * k),
                                      rec_wide(base, HT_HI + 2u * k));
            htri_pixel_hf(base, x, y, x0, e, fc, mode, gouraud, tdepth, semi_mode, set_mask, zon,
                          z.v, zfrac, last_uv, last_texel, false);
            for (uint k = 0u; k < 5u; ++k)
                v[k] = jbi_w2_add(v[k], st[k]);
            z.v += uint(z.st);
        }
    }
}

// This lane's share of the scaled triangle at word base on row y.
// Affine: store_affine (draw.c) leaves RM_Q16 set where the scaled
// values, including sub-texels, can be stepped exactly in 32 bits.
// Otherwise use the original 128-bit planes, also used for FORCE_WIDE.
// Perspective-correct triangles take their own route at 40 bits.
void apply_htri(uint base, int y, int x0)
{
    int xl, xr, lo, hi;
    bool share = PX_SHARED && !px_serial;
    int origin = share ? x0 & ~31 : x0;
    int end = origin + (share ? 32 : part_width());

    if (origin > rec_int(base, 4u) || end <= rec_int(base, 2u))
        return;
    if (!htri_span(base, y, xl, xr) ||
        !row_part(PERSP && (staging[base + 1u] & RM_PERSP) != 0u, x0, xl, xr, lo, hi))
        return;

    int n = int(pc.n);
    uint mode = staging[base + 1u], set_mask = staging[base + 8u];
    uint tdepth = staging[base + REC_DEPTH];
    bool textured = tdepth != 0u;
    bool gouraud = (mode & RM_GOURAUD) != 0u, persp = PERSP && (mode & RM_PERSP) != 0u;
    bool wide = !persp && (FORCE_WIDE || (mode & RM_Q16) == 0u);
    int semi_mode = rec_int(base, 7u);
    int fc[3] = int[3](rec_int(base, 9u), rec_int(base, 10u), rec_int(base, 11u)); // flat
    // its depths interpolated where any pixel may take one (apply_tri)
    bool zon = DEPTH && (mode & RM_ZINTERP) != 0u && (textured || (mode & RM_SEMI) == 0u);
    int zfrac = zon ? rec_int(tri_depth(base, mode), ZD_FRAC) : 0;
    uint last_uv = ~0u, last_texel = 0u;
    zrun z = zrun(0u, 0u, 0);
    bool held = false;
    int next = lo;

    // Perspective: a loop of its own, so that the affine routes' values
    // are not live across persp_segment, which the device would otherwise
    // give registers for at once; and a segment at a time, so that a
    // wave's lanes call persp_segment together (draw.comp, apply_tri).
#ifdef JB_PERSP
    if (persp) {
        int64_t pv[5], pst[5];
        uint ends[5] = uint[5](0u, 0u, 0u, 0u, 0u);

#ifndef JB_DEPTH_EXPORT
        if (plain_gouraud(mode, tdepth)) {
            for (int x = lo; x < hi;) {
                persp_segment(base + HTRI_HEAD, HF, y, xl, xr, x, pv, pst, next, held, ends,
                              tri_depth(base, mode), zon, z, true);
                for (int stop = min(next, hi); x < stop; ++x) {
                    plain_pixel(base, uint(x - x0), htri_attr(pv[0], SHORT_SPAN),
                                htri_attr(pv[1], SHORT_SPAN), htri_attr(pv[2], SHORT_SPAN),
                                uint(htri_attr(pv[3], SHORT_SPAN)), uint(htri_attr(pv[4], SHORT_SPAN)),
                                tdepth, set_mask);
                    for (uint k = 0u; k < 5u; ++k)
                        pv[k] = SHORT_SPAN ? int64_t(uint(pv[k]) + uint(pst[k]))
                                           : jbi_w_addw64(pv[k], pst[k]);
                }
            }
            return;
        }
#endif
        for (int x = lo; x < hi;) {
            persp_segment(base + HTRI_HEAD, HF, y, xl, xr, x, pv, pst, next, held, ends,
                          tri_depth(base, mode), zon, z, false);
            for (int stop = min(next, hi); x < stop; ++x) {
                htri_pixel_hf(base, x, y, x0, pv, fc, mode, gouraud, tdepth, semi_mode, set_mask,
                              zon, z.v, zfrac, last_uv, last_texel, SHORT_SPAN);
                for (uint k = 0u; k < 5u; ++k)
                    pv[k] = SHORT_SPAN && k < 3u ? int64_t(uint(pv[k]) + uint(pst[k]))
                                                 : jbi_w_addw64(pv[k], pst[k]);
                z.v += uint(z.st);
            }
        }
        return;
    }
#endif
    if (wide) {
        apply_htri_wide(base, y, x0, xl, xr, lo, hi, mode, gouraud, tdepth, fc, semi_mode,
                        set_mask, zon, zfrac);
        return;
    }

    // Q16 planes of n times each attribute. Start and advance modulo
    // 2^32. At a covered pixel the signed value fits, and the clamped
    // integer is in [0, 256 n), so div_n gives its 1x value exactly.
    // The remainder selects the sub-texel for a 15-bit texture.
    uint q[5], step[5];
    int low[5], high[5];
    for (uint k = 0u; k < 5u; ++k) {
        uint a = base + HTRI_HEAD + k;
        step[k] = staging[a + 5u];
        q[k] = staging[a] + step[k] * uint(lo) + staging[a + 10u] * uint(y);
        low[k] = int(staging[a + 15u]);
        high[k] = int(staging[a + 20u]);
    }
#ifndef JB_DEPTH_EXPORT
    if (plain_gouraud(mode, tdepth)) {
        // Keep the extra two loops out of mixed perspective shaders,
        // where they increase register pressure throughout the dispatch.
        if (!PERSP && (mode & AFFINE_NEUTRAL) != 0u) {
            if ((n & (n - 1)) == 0)
                plain_affine(base, x0, lo, hi, q, step, low, high, tdepth, set_mask, true, true);
            else
                plain_affine(base, x0, lo, hi, q, step, low, high, tdepth, set_mask, false, true);
        } else if ((n & (n - 1)) == 0) {
            plain_affine(base, x0, lo, hi, q, step, low, high, tdepth, set_mask, true, false);
        } else {
            plain_affine(base, x0, lo, hi, q, step, low, high, tdepth, set_mask, false, false);
        }
        return;
    }
#endif
    for (int x = lo; x < hi;) {
        if (zon)
            depth_segment(tri_depth(base, mode), y, xl, xr, x, next, held, z);
        for (int stop = zon ? min(next, hi) : hi; x < stop; ++x) {
            int val[5];
            for (uint k = 0u; k < 5u; ++k) {
                val[k] = clamp(int(q[k]) >> 16, low[k], high[k]);
                q[k] += step[k];
            }
            int u = div_n(val[3]), v = div_n(val[4]);
            int su = val[3] - u * n, sv = val[4] - v * n;
            htri_pixel(base, x, y, x0, gouraud ? div_n(val[0]) : fc[0],
                       gouraud ? div_n(val[1]) : fc[1], gouraud ? div_n(val[2]) : fc[2],
                       uint(u), uint(v), su, sv, mode, tdepth, semi_mode, set_mask, zon, z.v,
                       zfrac, last_uv, last_texel);
            z.v += uint(z.st);
        }
    }
}

// ---------------------------------------------------------------------------
// Rectangles

// Share short rows of rectangles and lines. In the scaled pipeline
// with both perspective and depth the fixed parts measured faster on
// radv. Keep the original owners there, including in serial dispatches.
bool scaled_bounds(uint base, int x0, out int lo, out int hi)
{
    int l = rec_int(base, 2u), h = rec_int(base, 4u) + 1;

    if (DEPTH && PERSP) {
        lo = max(l, x0);
        hi = min(h, x0 + part_width());
        return lo < hi;
    }
    return row_part(false, x0, l, h, lo, hi);
}

// A rectangle at scale n: every scaled pixel in its bounds; pixel (x, y)
// is in 1x pixel tx = floor((x - ox) / n) of it, sub-pixel sx = (x - ox)
// - n tx (likewise ty, sy), and takes the texel (u + du tx, v + dv ty),
// a 15-bit one's sub-texel (du > 0 ? sx : n - 1 - sx, dv > 0 ? sy :
// n - 1 - sy) (raster_hires.c, draw_hrect). Never dithered.
void draw_hrect(uint base, int y, int x0)
{
    if (y < rec_int(base, 3u) || y > rec_int(base, 5u))
        return;
    int n = int(pc.n);
    int xl, xr;

    if (!scaled_bounds(base, x0, xl, xr))
        return;
    uint mode = staging[base + 1u], set_mask = staging[base + 8u];
    int semi_mode = rec_int(base, 7u);
    int c[3] = int[3](rec_int(base, 9u), rec_int(base, 10u), rec_int(base, 11u));
    bool textured = staging[base + REC_DEPTH] != 0u, semi = (mode & RM_SEMI) != 0u;
    int ox = rec_int(base, 22u), u = rec_int(base, 24u), du = rec_int(base, 26u);
    int dv = rec_int(base, 27u), ry = y - rec_int(base, 23u), ty = div_n(ry), sv = ry - ty * n;
    uint tv = uint(rec_int(base, 25u) + ty * dv);

    if (dv < 0)
        sv = n - 1 - sv;
    for (int x = xl; x < xr; ++x) {
        uint i = uint(x - x0), dst = px_get(i);

        if ((mode & RM_CHECK_MASK) != 0u && (dst & 0x8000u) != 0u)
            continue;
        if (!textured) {
            put(i, rl_write(dst, c[0] >> 3, c[1] >> 3, c[2] >> 3, semi, semi_mode, 0u, set_mask));
            if (DEPTH && !semi && (mode & RM_ZCONST) != 0u)
                zput(i, staging[base + REC_ZBITS]);
            continue;
        }
        int rx = x - ox, tx = div_n(rx), sx = rx - tx * n;
        uint texel = tex_fetch_hi(base, uint(u + tx * du), tv, du > 0 ? sx : n - 1 - sx, sv);
        uint stp = texel & 0x8000u;
        int ch[3];

        if (texel == 0u)
            continue; // transparent
        for (uint k = 0u; k < 3u; ++k) {
            int t = int((texel >> (5u * k)) & 31u);

            ch[k] = (mode & RM_RAW) != 0u ? t : min((t * c[k]) >> 7, 31);
        }
        put(i, rl_write(dst, ch[0], ch[1], ch[2], semi && stp != 0u, semi_mode, stp, set_mask));
        if (DEPTH && !(semi && stp != 0u) && (mode & RM_ZCONST) != 0u)
            zput(i, staging[base + REC_ZBITS]);
    }
}

// ---------------------------------------------------------------------------
// Lines

// The pixel nearest to c = a + (b - a) num / den (1/256 scaled pixels,
// num held to [0, den]): an exact half to the larger pixel with half_up,
// floor((c den + 128 den) / (256 den)), else the smaller, the ceiling of
// (c den - 128 den) / (256 den) (setup.h, jbi_line_nearest), by
// floor_div_est. At 8x |a|, |b| <= 4,196,608 (setup.c's bound for a precise
// vertex), |b - a| / 256 <= 8,202 and den < 2^15: the products fit 64
// bits and 256 den 32 bits. The quotient, a pixel between a / 256 and
// b / 256 less or plus a half, is at most 16,394 in magnitude, and so
// is the first sum's; in units of it the products' roundings are under
// (16,393 + 8,202) 2^-23, the two sums' under 2 16,394 2^-23 and the
// division's under 2.5 2^-9: the estimate is within 0.012 of the quotient.
int hline_nearest(int a, int b, int num, int den, bool half_up)
{
    if (den <= 0 || num <= 0) {
        num = 0;
        den = 1;
    } else if (num > den) {
        num = den;
    }
    int64_t c = jbi_w_addw64(jbi_w_mulw64(jbi_w_from32(a), jbi_w_from32(den)),
                             jbi_w_mulw64(jbi_w_from32(b - a), jbi_w_from32(num)));
    int d256 = den * 256, h = half_up ? den * 128 : -(den * 128);
    precise float f = (float(a) * float(den) + float(b - a) * float(num) + float(h)) / float(d256);
    int64_t r;
    int q = floor_div_est(jbi_w_addw64(c, jbi_w_from32(h)), d256, f, r);

    return !half_up && r != jbi_w_from32(0) ? q + 1 : q; // the floor, or the ceiling
}

// A line's colour channel at fraction num / den of its way (held to
// [0, 1]): c0 + 1/2 plus g12 (12 fractional bits a 1x step) times steps
// times that fraction, rounded down (raster_hires.c, line_colour), by
// floor_div_est. g12 = (c1 - c0) 2^12 / steps truncated (setup.c), so
// |g12 steps| <= 255 2^12 = 1,044,480 < 2^24: an int, and their product
// an exact float. Only the multiply by m (<= den < 2^15) rounds before the
// division, by under 1,044,480 2^-23 in units of the quotient (at most
// 1,044,480 too), and the division by under 2.5 ULP of it, 2.5 2^-4: the
// estimate is within 0.281 of the quotient.
int hline_colour(int c0, int64_t g12, int steps, int num, int den)
{
    int64_t v = jbi_w_from32((c0 << 12) + 2048), r;

    if (den > 0 && num > 0) {
        int m = min(num, den);
        precise float f = float(int(g12)) * float(steps) * float(m) / float(den);

        v = jbi_w_addw64(v, jbi_w_from32(floor_div_est(
                                jbi_w_mulw64(jbi_w_mulw64(g12, jbi_w_from32(steps)), jbi_w_from32(m)),
                                den, f, r)));
    }
    return int(jbi_w_sar64(v, 12));
}

// The scaled line's pixel (x, y) at major pixel m, over dst (which
// hline_put has mask checked): its colour from the 1x line's first
// vertex, dithered by the 1x pixel (flat lines too), blended and masked
// (raster_hires.c, hi_plot).
uint hline_pixel(uint base, int m, int x, int y, uint dst)
{
    uint mode = staging[base + 1u];
    int n = int(pc.n), den = 2 * rec_int(base, 36u);
    int num = 2 * (m - rec_int(base, 34u)) - (n - 1);
    int from = rec_int(base, 33u) != 0 ? den - clamp(num, 0, max(den, 0)) : num;
    int ch[3];

    for (uint k = 0u; k < 3u; ++k) {
        int c = hline_colour(rec_int(base, 39u + k), rec_wide(base, 22u + 2u * k),
                             rec_int(base, 38u), from, den);

        if ((mode & RM_DITHER) != 0u)
            c = clamp(c + hdither(x, y), 0, 255);
        ch[k] = c >> 3;
    }
    return rl_write(dst, ch[0], ch[1], ch[2], (mode & RM_SEMI) != 0u, rec_int(base, 7u), 0u,
                    staging[base + 8u]);
}

// The scaled line's pixel (x, y) at major pixel m into px, unless the
// mask check keeps the pixel there, and its depth (depth.glsl) at the
// colour's fraction where the pipeline writes depth and the pixel is
// written without a blend. The mask is checked once, before anything is
// written, as rect_line.glsl's line_put does it (and why).
void hline_put(uint base, int m, int x, int y, int x0)
{
    uint xi = uint(x - x0), mode = staging[base + 1u], dst = px_get(xi), z;

    if ((mode & RM_CHECK_MASK) != 0u && (dst & 0x8000u) != 0u)
        return;
    put(xi, hline_pixel(base, m, x, y, dst));
    if (DEPTH && (mode & RM_SEMI) == 0u) {
        int n = int(pc.n), den = 2 * rec_int(base, 36u);
        int num = 2 * (m - rec_int(base, 34u)) - (n - 1);
        int from = rec_int(base, 33u) != 0 ? den - clamp(num, 0, max(den, 0)) : num;

        if (depth_line_bits(base, LINE_Z, from, z))
            zput(xi, z);
    }
}

// A scaled line: at each major pixel m in [ms, me], the n minor pixels
// from the one nearest the line there (setup.h, "Lines scaled"), in the
// bounds. Along x, each column is a major pixel of its own;
// along y, row y is one.
void draw_hline(uint base, int y, int x0)
{
    if (y < rec_int(base, 3u) || y > rec_int(base, 5u))
        return;
    int n = int(pc.n);
    int xl, xr;

    if (!scaled_bounds(base, x0, xl, xr))
        return;
    int ms = rec_int(base, 34u), me = rec_int(base, 35u), den = 2 * rec_int(base, 36u);

    if (rec_int(base, 32u) == 0) { // along x
        for (int x = xl; x < xr; ++x) {
            if (x < ms || x > me)
                continue;
            int lo = hline_nearest(rec_int(base, 29u), rec_int(base, 31u),
                                   2 * (x - ms) - (n - 1), den, true);

            if (y >= lo && y < lo + n)
                hline_put(base, x, x, y, x0);
        }
        return;
    }
    if (y < ms || y > me) // along y
        return;
    int lo = hline_nearest(rec_int(base, 28u), rec_int(base, 30u), 2 * (y - ms) - (n - 1), den,
                           false);

    for (int x = max(xl, lo); x < min(xr, lo + n); ++x)
        hline_put(base, y, x, y, x0);
}

// ---------------------------------------------------------------------------
// Fills

// A fill's scaled pass on scaled row y, over px:
// every scaled pixel of each 1x pixel's n x n block (setup.h,
// "Fills"), as src/soft/raster_hires.c's draw_hfill, wrapping at the 1x
// edges; no mask, no clip.
void apply_hfill(uint base, int y, int x0)
{
    // kind, x, y, w, h, color, n, pad
    uint fx = staging[base + 1u], fy = staging[base + 2u];
    uint fw = staging[base + 3u], fh = staging[base + 4u];
    uint color = staging[base + 5u] & 0xffffu;

    if (((uint(div_n(y)) - fy) & (VRAM_H - 1u)) >= fh)
        return;
    for (int i = 0; i < part_width(); ++i)
        if (((uint(div_n(x0 + i)) - fx) & (VRAM_W - 1u)) < fw) {
            put(uint(i), color);
            if (DEPTH)
                zput(uint(i), DEPTH_FAR);
        }
}

// ---------------------------------------------------------------------------

// The scaled record at word base on row y, over px.
void apply_scaled(uint base, uint kind, int y, int x0)
{
    if (kind == KIND_TRI)
        apply_htri(base, y, x0);
    else if (kind == KIND_FILL)
        apply_hfill(base, y, x0);
    else if (kind == KIND_RECT)
        draw_hrect(base, y, x0);
    else if (kind == KIND_LINE)
        draw_hline(base, y, x0);
}
