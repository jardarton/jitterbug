// The perspective-correct values of a triangle in either pass
// (src/raster/persp.h, jbi_persp_rec_at) from its record (jbi_persp_rec),
// for draw.comp and for tests/vk_persp.comp, which checks them on the
// device against persp.h: every wide value through wide.glsl, and no
// 64-bit division (below). src/raster/setup.h ("How a pixel is computed
// from a record") is the specification.
//
// Included after wide.glsl and divide.glsl, and after the includer's
//   uint persp_word(uint p, uint w)
// which reads word w of the record at p (draw.comp's from staging).
//
// No 64-bit division, which a GPU makes a long run of 32-bit steps (radv
// does: five of them a point and five a segment took the perspective
// pipelines' every register, with over a thousand spills). Each quotient
// comes instead from estimates corrected by an exact integer remainder:
//   - persp_recip: the reciprocal of M' a point, floor((2^62 - 1) / M'),
//     from two float estimates and one correction;
//   - persp_quot: each attribute's quotient (persp.h's step 4) from that
//     reciprocal by 32-bit multiplies, and one correction;
//   - persp_step: a segment's steps (draw.comp's persp_segment) from the
//     reciprocal of its length, one 32-bit division a segment, by two
//     32-bit multiplies an attribute, and one correction.
// Each is the exact floor the division would give, for every input in
// its bounds (each one's proof), on any device: the float ones under
// Vulkan's precision rules alone, by divide.glsl's floor_div_est (whose
// comment has the model: precise, so SPIR-V NoContraction and no fused
// or rearranged steps; any rounding mode, so each conversion, multiply
// and add within 1 ULP of its value, under 2^-23 of it; OpFDiv within 2.5
// ULP), the rest integers. tests/vk_persp.comp runs each at its bounds'
// edges, the reciprocal at every M', on the device against C.

// jbi_persp_rec's words, from its start (jbi_tri_rec.persp; draw.c checks
// them).
#define PERSP_ZETA 0u
#define PERSP_D0 6u
#define PERSP_DDX 12u
#define PERSP_DDY 18u
#define PERSP_XA 24u
#define PERSP_YA 25u
#define PERSP_COUNT 26u
#define PERSP_SPAN 27u
#define PERSP_ATTR 28u

int64_t persp_wide(uint p, uint w)
{
    return jbi_w_join64(persp_word(p, w), persp_word(p, w + 1u));
}

// Vertex i's attribute k of the planes: 0 is 1 (for W), then u, v, r, g, b.
int persp_attr(uint p, int i, int k)
{
    return k == 0 ? 1 : int((persp_word(p, PERSP_ATTR + uint(k - 1)) >> uint(8 * i)) & 0xffu);
}

// The low 64 bits of a >> s, or of a << -s for s < 0 (-s < 64).
uint64_t persp_norm(jbi_w128 a, int s)
{
    return s >= 0 ? jbi_w2_shr(a, s).lo : jbi_w_shl64(a.lo, -s);
}

// r = floor(K / m), K = 2^62 - 1, for 2^30 <= m < 2^31 (persp.h's M'):
// at least 2^31 (K / m > K / 2^31) and under 2^32 (K / m < 2^32), so a
// uint. persp.h's step 4 has r = floor(2^62 / M'), which is 2^32 at M' =
// 2^30; with K it is a 32-bit factor, and persp_quot's bound holds for it.
//
// f estimates 2^62 / m: float(m) is m (1 + e1) with |e1| <= 2^-23 (an ULP
// of m, under 2^31, is at most 2^-23 m), and the division adds e2, |e2|
// <= 2.5 2^-23, so f = (2^62 / m) (1 + e2) / (1 + e1), within 3.5 2^-23
// (1 + 2^-22) of 2^62 / m in proportion. 2^62 / m <= 2^32, so f is within
// 1792.001 of it, and |f - K / m| <= |f - 2^62 / m| + 1 / m < 1793. f is
// held to 2^32 - 256 at most (the largest float under 2^32), so that the
// conversion is defined: f may be 2^32 itself (at m = 2^30, say), and
// held it may be further from K / m than f was, but never by more than
// 1793: where it is held f is above 2^32 - 256, and K / m, under 2^32,
// is either above 2^32 - 256 too, so within 256 of the held value, or
// below it, and the held value then lies between K / m and f. So q1, the
// held f's floor, is within 1794 of K / m. The remainder R = K - q1 m
// is then exact in int64: q1 m < 2^63, and |R| < 1794 m < 2^42. g
// estimates R / m: float(R) is R (1 + e3), |e3| <= 2^-23, so g is R / m
// times (1 + e3)(1 + e2) / (1 + e1), within 4.6 2^-23 of it in
// proportion, and as |R / m| < 1794, within 0.001 of it, and
// floor_div_est (m < 2^31, the quotient and floor(g) under 1795 in
// magnitude) gives floor(R / m) from it: r = q1 + floor(R / m), exactly.
// Every float on the way is an integer, or a quotient of integers with a
// divisor under 2^31 (at least 2^-31 if not zero), so normal, and
// flushing denormals changes nothing.
uint persp_recip(uint m)
{
    precise float f = 4611686018427387904.0 / float(m); // 2^62, exact
    uint q1 = uint(min(f, 4294967040.0));
    int64_t big = jbi_w_join64(0xffffffffu, 0x3fffffffu); // K
    int64_t rem = jbi_w_subw64(big, jbi_w_from_u64(uint64_t(q1) * uint64_t(m)));
    precise float g = float(rem) / float(m);

    return q1 + uint(floor_div_est(rem, int(m), g, rem));
}

// floor(n 2^22 / m) for n < 2^40 and 2^30 <= m < 2^31 (persp.h's N' and
// M', step 4), with r = persp_recip(m), so under 2^32: no division. With
// K = 2^62 - 1 = r m + b, 0 <= b < m, r = 2^62 / m - t for t = (b + 1) /
// m, 0 < t <= 1, so
//   n r / 2^40 = n 2^22 / m - n t / 2^40,
// at most n 2^22 / m and more than it less 1 (n < 2^40, t <= 1), and its
// floor q0 is the quotient q or q - 1: q - 1 always when n 2^22 / m is a
// positive integer, which t > 0 makes n r / 2^40 fall short of, and at
// other n too, wherever n t / 2^40 passes the quotient's fraction (m =
// 2^30, n = 2^39 + 1, for one). The exact remainder n 2^22 - q0 m, in [0,
// 2m), says which, whatever the case. n r is under 2^72: n =
// 2^32 nh + nl, and floor(n r / 2^40) = (nh r + floor(nl r / 2^32)) >> 8,
// both products of 32 bits (nh < 2^8), their sum under 2^41.
uint persp_quot(uint64_t n, uint m, uint r)
{
    uint nh = uint(n >> 32), nl = uint(n);
    uint64_t t = uint64_t(nh) * uint64_t(r) + ((uint64_t(nl) * uint64_t(r)) >> 32);
    uint q0 = uint(t >> 8);
    uint64_t rem = (n << 22) - uint64_t(q0) * uint64_t(m);

    return rem >= uint64_t(m) ? q0 + 1u : q0;
}

// c = floor((2^32 - 1) / d), 1 <= d <= 64, for persp_step: a 32-bit
// division, which persp_segment makes once a segment, for all five of its
// attributes. It divides x = 2^32 - d, not the constant 2^32 - 1: Apple's
// Metal compiler (macOS 27.3, Apple M4, under MoltenVK) gets a 32-bit
// unsigned division wrong when its dividend is a constant just under 2^32
// (0xfffffff0u to 0xffffffffu, of those tried) and its divisor is not a
// constant: 0xffffffffu / d is 0xd555557e at d = 3, and 0xfffffffeu / d
// one too many at d = 5, 15 and 17 (tests/vk_miscompile/metal_udiv.comp).
// With x = q d + r, 0 <= r < d, 2^32 - 1 = q d + r + d - 1, so c = q + 1
// when r > 0, else q.
uint persp_step_rcp(int d)
{
    uint ud = uint(d), x = 0u - ud, q = x / ud;

    return x - q * ud != 0u ? q + 1u : q;
}

// trunc(n / d) for |n| < 2^48 and 1 <= d <= 64 (draw.comp's persp_segment:
// the difference of two values held to [0, 255 2^40], over a segment's
// length, at most its span), from c = persp_step_rcp(d): no 64-bit
// division. trunc(n / d) is floor(|n| / d) with n's sign. As persp_quot's
// r, c = 2^32 / d - t with 0 < t <= 1, so for 0 < x < 2^32
//   floor(x c / 2^32) = floor(x / d - x t / 2^32)
// is floor(x / d) or one less (x t / 2^32 in (0, 1)). |n| = 2^24 a + b (a,
// b < 2^24), and qa = floor(a c / 2^32) leaves ra = a - qa d in [0, 2d),
// uncorrected: |n| = 2^24 qa d + x with x = 2^24 ra + b, under 2^25 d <=
// 2^31, so floor(|n| / d) = 2^24 qa + floor(x / d), and floor(x c / 2^32)
// is floor(x / d) or one less, which the exact remainder x - qb d, in [0,
// 2d), says.
int64_t persp_step(int64_t n, int d, uint c)
{
    uint64_t an = uint64_t(n < jbi_w_from32(0) ? -n : n);
    uint ud = uint(d);
    uint a = uint(an >> 24), b = uint(an) & 0xffffffu, qa, qb, lo;

    umulExtended(a, c, qa, lo);
    uint x = (a - qa * ud) << 24 | b;

    umulExtended(x, c, qb, lo);
    if (x - qb * ud >= ud)
        ++qb;

    int64_t q = jbi_w_from_u64((uint64_t(qa) << 24) + uint64_t(qb));

    return n < jbi_w_from32(0) ? -q : q;
}

// The attributes at pixel (x, y) of the pass of the perspective record at
// word p, in fixed point with frac fractional bits (32 at 1x, 40 scaled)
// and the pass's bias 2^(frac - 16), each clamped to the vertices' range
// (jbi_persp_rec_at): out[0] u, out[1] v, out[2..4] r, g, b when its
// count is 5. D_i(p) in int64, w_i = zeta_i D_i(p) by three 64x64-bit
// products, M and N_k their sums, then the normalised quotient, from M''s
// reciprocal (persp_recip, persp_quot). Also M's normalisation there, for
// draw.comp's depth (depth_quot_w): mpos whether M > 0, and then its
// shift s, M' (mn) and M''s reciprocal (r).
void persp_at_w(uint p, int frac, int x, int y, out int64_t res[5], out bool mpos, out int s,
                out uint mn, out uint r)
{
    int count = int(persp_word(p, PERSP_COUNT));
    int64_t dx = jbi_w_from32(x - int(persp_word(p, PERSP_XA)));
    int64_t dy = jbi_w_from32(y - int(persp_word(p, PERSP_YA)));
    jbi_w128 w[3], m, n;

    mn = 0u;
    r = 0u;
    s = 0;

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
        mn = uint(persp_norm(m, s)); // in [2^30, 2^31)
        r = persp_recip(mn);
    }
    for (int k = 0; k < 5; ++k) {
        int a0, a1, a2, lo, hi;
        uint q = 0u;

        res[k] = jbi_w_from32(0);
        if (k >= count)
            continue;
        a0 = persp_attr(p, 0, k + 1);
        a1 = persp_attr(p, 1, k + 1);
        a2 = persp_attr(p, 2, k + 1);
        lo = min(min(a0, a1), a2);
        hi = max(max(a0, a1), a2);
        // a_ik in 0..255: unsigned products (modulo 2^128, as mul32's are,
        // without its negative factor's fix-up)
        n = jbi_w2_add(jbi_w2_add(jbi_w2_mulu32(w[0], uint(a0)), jbi_w2_mulu32(w[1], uint(a1))),
                       jbi_w2_mulu32(w[2], uint(a2)));
        if (mpos && jbi_w2_pos(n)) {
            // N' >= 2^40 exactly when N_k >= 2^(40 + s), tested before any
            // shift.
            if (jbi_w2_bitlen(n) > 40 + s) {
                res[k] = jbi_w_join64(0u, uint(hi) << uint(frac - 32));
                continue;
            }
            q = persp_quot(persp_norm(n, s), mn, r);
        }
        // lo << frac and hi << frac (under 2^48), and q << (frac - 22)
        // plus the bias (under 2^51): all int64, so held in 64 bits
        res[k] = clamp(jbi_w_addw64(jbi_w_from_u64(jbi_w_shl64(uint64_t(q), frac - 22)),
                                    jbi_w_from32(1 << (frac - 16))),
                       jbi_w_join64(0u, uint(lo) << uint(frac - 32)),
                       jbi_w_join64(0u, uint(hi) << uint(frac - 32)));
    }
}

void persp_at(uint p, int frac, int x, int y, out int64_t res[5])
{
    bool mpos;
    int s;
    uint mn, r;

    persp_at_w(p, frac, x, y, res, mpos, s, mn, r);
}
