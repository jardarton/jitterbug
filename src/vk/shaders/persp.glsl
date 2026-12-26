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
// comes instead from estimates corrected by an exact integer remainder:
//   - persp_recip: the reciprocal of M' a point, floor((2^62 - 1) / M'),
//     from one float estimate and 32-bit integer products;
//   - persp_attr_quot for covered attributes and persp_quot for depth
//     and general points take that reciprocal and use 32-bit products
//     and one correction (persp.h's step 4);
//   - persp_step: a segment's steps (draw.comp's persp_segment) from the
//     reciprocal of its length, one 32-bit division a segment, by two
//     32-bit multiplies an attribute, and one correction.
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
//   < 8192^2 / 2^31 + 2^-18 < 1.
// Add the floor of that estimate to r. The remaining K - r m is
// now in [0, 2m), so its low word ~(r m) gives the exact correction.
uint persp_recip(uint m)
{
    precise float f = 2251799813685248.0 / float(m);
    uint h = (uint(f) - 1u) >> 1;
    uint r = h << 12;
    uint t, unused;

    umulExtended(~(h * m), r, t, unused);
    r += t >> 18;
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

// At a covered endpoint the attribute numerator n is below 2^39.
// As in soft/persp_x86.h, floor(n / 128) r / 2^33 falls short of
// n 2^22 / m by n t / 2^40 + (n % 128) r / 2^40, each term below
// 1/2. So one high product and the same correction suffice. Depth
// can use all 40 bits and takes persp_quot above.
uint persp_attr_quot(uint64_t n, uint m, uint r)
{
    uint hi, lo;

    umulExtended(uint(n >> 7), r, hi, lo);
    uint q = hi >> 1;
    uint rem = (uint(n) << 22) - q * m;

    return rem >= m ? q + 1u : q;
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
