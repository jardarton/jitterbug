// Exact divisions for the perspective planes in draw.comp and the
// general evaluator in tests/vk_persp.comp. The latter also checks
// points outside a triangle, where the planes have different bounds.
// Every wide value through wide.glsl, and no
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
// uses a reciprocal, with an exact remainder where needed.
//   - persp_attr_recip estimates 2^62 / M' with one float division
//     and 32-bit integer products. For depth and general points
//     persp_recip corrects this to floor((2^62 - 1) / M').
//   - persp_attr_quot for covered attributes and persp_quot for depth
//     and general points take that reciprocal and use 32-bit products
//     and one correction (persp.h's step 4);
//   - persp_step: a segment's steps from a small table of reciprocals
//     of all possible lengths, accurate enough to need no correction.
// Each is the exact floor the division would give, for every input in
// its bounds (each one's proof), on any device: the float ones under
// Vulkan's precision rules alone (divide.glsl's floor_div_est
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
// Estimate just the high bits. For F = 2^51 / m, f = F (1 + e2) /
// (1 + e1), where |e1| <= 2^-23 for float(m) and |e2| <= 2.5 2^-23
// for OpFDiv. All values are normal. Since 2^20 < F <= 2^21, the
// absolute error is at most 2^21 * 3.5 / (2^23 - 1) < 1. Therefore
// h = floor((f - 1) / 2) satisfies 0 < F - 2h < 4. With r = h 2^12
// we have 0 < 2^62 / m - r < 8192, so R = K - r m is nonnegative
// and below 8192 m < 2^44.
//
// A = floor(R / 2^12) = 2^50 - 1 - h m fits in a word. Its low
// word is just ~(h m). Approximate R / m by A r / 2^50. It falls
// short by less than
//   (R / m) (2^62 / m - r) m / 2^62 + r / 2^50
//   < 8192^2 / 2^31 + 2^-18.
// Adding the floor of the estimate thus gives 0 < 2^62 / m - r
// < 1 + 2^-5 + 2^-18 + 1/m < 17/16. This suffices for attributes.
uint persp_attr_recip(uint m)
{
    precise float f = 2251799813685248.0 / float(m);
    uint h = (uint(f) - 1u) >> 1;
    uint r = h << 12;
    uint t, unused;

    umulExtended(~(h * m), r, t, unused);
    return r + (t >> 18);
}

uint persp_recip(uint m)
{
    uint r = persp_attr_recip(m);

    // K - r m is in [0, 2m). Its low word gives the exact correction.
    return ~(r * m) >= m ? r + 1u : r;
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
    uint rem = (nl << 22) - q0 * m; // under 2^32, so in 32 bits

    return rem >= m ? q0 + 1u : q0;
}

// As in soft/persp_x86.h, floor(n / 128) r / 2^33 falls short of
// n 2^22 / m by n t / 2^40 + (n % 128) r / 2^40. With persp_recip
// each term is below 1/2 for n < 2^39. With persp_attr_recip use
// n < 256 m at a covered endpoint (N <= 255 M before normalising).
// For m < 3 * 2^29 the error is below (3/8)(17/16) + 1/2. Otherwise
// r <= 2^33 / 3 and the error is below (1/2)(17/16) + 1/3. Both
// are below one, so the same single remainder correction suffices.
uint persp_attr_quot(uint64_t n, uint m, uint r)
{
    uint hi, lo;

    umulExtended(uint(n >> 7), r, hi, lo);
    uint q = hi >> 1;
    uint rem = (uint(n) << 22) - q * m;

    return rem >= m ? q + 1u : q;
}

// For lengths d in [1, 64], ceil(2^54 / d). These are compile-time
// constants. The table also avoids the run-time uint division that
// Metal miscompiled on the M4 (tests/vk_miscompile/metal_udiv.comp).
#define R(i) ((0x3fffffffffffffUL / (i)) + 1UL)
const uint64_t persp_inv[64] = uint64_t[64](
    R(1), R(2), R(3), R(4), R(5), R(6), R(7), R(8),
    R(9), R(10), R(11), R(12), R(13), R(14), R(15), R(16),
    R(17), R(18), R(19), R(20), R(21), R(22), R(23), R(24),
    R(25), R(26), R(27), R(28), R(29), R(30), R(31), R(32),
    R(33), R(34), R(35), R(36), R(37), R(38), R(39), R(40),
    R(41), R(42), R(43), R(44), R(45), R(46), R(47), R(48),
    R(49), R(50), R(51), R(52), R(53), R(54), R(55), R(56),
    R(57), R(58), R(59), R(60), R(61), R(62), R(63), R(64)
);
#undef R

// Depth's floor((2^32 - 1) / d). The subtraction gives
// floor((2^54 - 1) / d), so the shift drops the last 22 places
// of the same binary division.
uint persp_step_rcp(int d)
{
    return uint((persp_inv[d - 1] - 1UL) >> 22);
}

// For a Q22 endpoint difference delta, return the step at frac = 32
// or 40 fractional bits. Let v = |delta| < 2^30, s = frac - 22 and
// r = ceil(2^54 / d). Then v r / 2^(54-s) exceeds v 2^s / d by
// less than 2^(30+18-54) = 1/64 <= 1/d. The latter is at least 1/d
// below the next integer, so both floors agree. Restore the sign
// after taking the floor to truncate towards zero.
//
// The final shift is at least 36. Drop the low word of the product
// straight away, leaving at most 52 significant bits.
int64_t persp_step(int delta, uint64_t r, int frac)
{
    uint v = uint(abs(delta)), hi, unused;

    umulExtended(v, uint(r), hi, unused);
    uint64_t q = (uint64_t(v) * uint(r >> 32) + hi) >> (54 - 32 - (frac - 22));

    return delta < 0 ? -int64_t(q) : int64_t(q);
}

// Segment lengths 1..4 at 1x. Encode the position and step in Q24
// modulo 2^32. Only the integer byte is consumed. Lengths 1, 2
// and 4 divide the four Q24 units per Q22 unit exactly.
//
// For length 3 write delta = 3m + r, truncating towards zero.
// In Q22 the exact step is m + trunc(1024 r / 3) / 1024.
// The following Q24 biases and steps give the same floor in Q22
// for all four positions, hence also after adding any Q22 start
// and shifting to the integer byte. Column k omits the term km.
//    r   bias  step-4m    k=0  1  2  3
//   -2     1     -3          0 -1 -2 -2
//   -1     0     -1          0 -1 -1 -1
//    0     0      0          0  0  0  0
//    1     0      1          0  0  0  0
//    2     0      2          0  0  1  1
// h = floor(2 |delta| / 3). Rounding the multiplier up adds
// less than 1/4 to the product since |delta| < 2^30. Its low
// bit distinguishes |r| = 2, and h >> 1 is |m|.
uint persp_step24(int delta, int len, out uint bias)
{
    bias = 0u;
    if (len == 3) {
        uint h, unused;

        umulExtended(uint(abs(delta)), 0xaaaaaaabu, h, unused);
        bias = delta < 0 ? h & 1u : 0u;
        int m = delta < 0 ? -int(h >> 1) : int(h >> 1);

        return uint(delta) + uint(m) - bias;
    }
    return uint(delta) << (2 - findLSB(len));
}

// Scaled colour, lengths 1..8. Use one Q24 word per channel in
// the pixel loop. Keep texture coordinates in Q40 for sub-texels.
//
// Write delta = d m + r (signed, truncating towards zero). For a
// Q22 start A the Q40 value at k, in units of 2^20, rounds down to
//   floor((4 A + k (4 m + trunc(r 2^18 / d) / 2^16)) / 16).
// Find integral b and e giving that floor with
//   floor((4 A + b + k (4 m + e)) / 16).
// This matches even the top twenty fractional bits, hence the
// integer byte. Only A and m modulo 4 matter. At d = 8 the last
// position k = 8 starts a new segment. A terminal segment's length
// is at most seven (persp_segment), and includes k = d.
//
// Each word holds the four answers for A & 3, low byte first,
// signed nibbles b (low) and e (high). To reproduce, for each
// d = 1..8, r = 1-d..d-1, m = 0..3 and A = 0..3:
//   Try e = -8..7 in increasing (abs(d e - 4 r), e) order.
//   For k = 0..min(d,7), let t be the first floor above and
//   u = 16 t - 4 A - k (4 m + e). Intersect [-8,7] with every
//   [u,u+15]. Take the first nonempty intersection and b in it
//   nearest zero. tests/vk_wide.c checks every case on the device.
const uint persp_colour_round[256] = uint[256](
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0xe0e0e0e0u, 0xe0e0e0e0u, 0xe0e0e0e0u, 0xe0e0e0e0u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x20202020u, 0x20202020u, 0x20202020u, 0x20202020u,
    0xd0d1d0d0u, 0xd1d0d0d0u, 0xd0d0d0d1u, 0xd0d0d1d0u, 0xf0f0f0f0u, 0xf0f0f0f0u, 0xf0f0f0f0u, 0xf0f0f0f0u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x10101010u, 0x10101010u, 0x10101010u, 0x10101010u,
    0x303e3030u, 0x3e303030u, 0x30303020u, 0x30303e30u, 0xd0d0d0d0u, 0xd0d0d0d0u, 0xd0d0d0d0u, 0xd0d0d0d0u,
    0xe0e0e0e0u, 0xe0e0e0e0u, 0xe0e0e0e0u, 0xe0e0e0e0u, 0xf0f0f0f0u, 0xf0f0f0f0u, 0xf0f0f0f0u, 0xf0f0f0f0u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x10101010u, 0x10101010u, 0x10101010u, 0x10101010u,
    0x20202020u, 0x20202020u, 0x20202020u, 0x20202020u, 0x30303030u, 0x30303030u, 0x30303030u, 0x30303030u,
    0xdfd0d0d0u, 0xdfd0d0d0u, 0xdfd0d0d0u, 0xdfd0d0d0u, 0xe0efefe0u, 0xefefe0e0u, 0xe0efefe0u, 0xefefe0e0u,
    0xe0e2e0e0u, 0xe0e0e2e0u, 0xe0e0e0e2u, 0xe2e0e0e0u, 0xf0f0f1f0u, 0xf0f0f0f1u, 0xf1f0f0f0u, 0xf0f1f0f0u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x1e101010u, 0x1f1e1010u, 0x1f101e10u, 0x1f101000u,
    0x2f2d2020u, 0x202f2d20u, 0x2f2f2010u, 0x2d2f2f20u, 0x20202020u, 0x20202020u, 0x20202020u, 0x20202020u,
    0x30303030u, 0x30303030u, 0x30303030u, 0x30303030u, 0xdfd0d0c0u, 0xded0d0d0u, 0xdfded0d0u, 0xdfd0ded0u,
    0xd0d1d0d2u, 0xd1d2d0d0u, 0xd0d0d0d2u, 0xd0d2d1d0u, 0xe0e0e0e0u, 0xe0e0e0e0u, 0xe0e0e0e0u, 0xe0e0e0e0u,
    0xf0f0fff0u, 0xf0f0fff0u, 0xf0f0fff0u, 0xf0f0fff0u, 0xf0f0f2f0u, 0x0ff0f0f1u, 0xf1f0f2f0u, 0xf2f1f0f0u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x1d101010u, 0x1f1e1d10u, 0x1d101e10u, 0x1f100000u,
    0x10101010u, 0x10101010u, 0x10101010u, 0x10101010u, 0x20202020u, 0x20202020u, 0x20202020u, 0x20202020u,
    0x303e3f20u, 0x3e3d3f30u, 0x30303f20u, 0x303d3e30u, 0x30303031u, 0x31303030u, 0x30313030u, 0x30303130u,
    0xdfd0c0c0u, 0xddd0d0d0u, 0xdfdeddd0u, 0xddd0ded0u, 0xd0d0d1d0u, 0xd0d1d0d0u, 0xd1d0d0d0u, 0xd0d0d0d1u,
    0xefefefe0u, 0xefefefe0u, 0xefefefe0u, 0xefefefe0u, 0xe2e0e0e0u, 0xe0e0e0e2u, 0xe0e0e2e0u, 0xe0e2e0e0u,
    0xf0f0fff0u, 0xf0f0fff0u, 0xf0f0fff0u, 0xf0f0fff0u, 0xf0f0f3f0u, 0x0f0ff0f1u, 0xf3f0f2f0u, 0xf2f1f0f3u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x1c101010u, 0x1f1e1d00u, 0x1d101c10u, 0x1f000000u,
    0x10101010u, 0x10101010u, 0x10101010u, 0x10101010u, 0x2f2f2d20u, 0x2f2d2f20u, 0x2d2f2f20u, 0x2f2f2f12u,
    0x20202020u, 0x20202020u, 0x20202020u, 0x20202020u, 0x3e303f30u, 0x30303f22u, 0x30303e30u, 0x303e3f30u,
    0x4f303031u, 0x31303230u, 0x32313030u, 0x30303230u, 0xc0c0c0c0u, 0xc0c0c0c0u, 0xc0c0c0c0u, 0xc0c0c0c0u,
    0xd0d0d0d0u, 0xd0d0d0d0u, 0xd0d0d0d0u, 0xd0d0d0d0u, 0xd0d1d1d2u, 0xd1d2d0d0u, 0xd1d0d0d2u, 0xd0d2d1d1u,
    0xe0e0e0e0u, 0xe0e0e0e0u, 0xe0e0e0e0u, 0xe0e0e0e0u, 0xe2e2e0e0u, 0xe0e0e2e2u, 0xe0e0e2e2u, 0xe2e2e0e0u,
    0xf0f0f0f0u, 0xf0f0f0f0u, 0xf0f0f0f0u, 0xf0f0f0f0u, 0xf0f0f3f0u, 0x0f0ff0f1u, 0xf3f0f2f0u, 0xf2f1f0f3u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x10101010u, 0x10101010u, 0x10101010u, 0x10101010u, 0x11121010u, 0x11101012u, 0x10121111u, 0x10111112u,
    0x20202020u, 0x20202020u, 0x20202020u, 0x20202020u, 0x20202222u, 0x20202222u, 0x22222020u, 0x22222020u,
    0x30303030u, 0x30303030u, 0x30303030u, 0x30303030u, 0x4f4f3031u, 0x33303230u, 0x32313033u, 0x30303330u
);

uint persp_colour_step(int delta, int d, uint a, out uint bias)
{
    // For 2..8, d ceil(2^32 / d) - 2^32 <= 4. The high product
    // is therefore exact for |delta| < 2^30 (error below 1/d).
    // For d = 1 the multiplier wraps to zero. Use delta directly.
    uint q, unused;

    umulExtended(uint(abs(delta)), persp_step_rcp(d) + 1u, q, unused);
    int m = d == 1 ? delta : (delta < 0 ? -int(q) : int(q));
    int r = delta - m * d;
    int j = (d * (d - 1) + r) * 4 + (m & 3);
    int code = int(persp_colour_round[j] >> ((a & 3u) * 8u));

    bias = uint(bitfieldExtract(code, 0, 4));
    return (uint(m) << 2) + uint(bitfieldExtract(code, 4, 4));
}
