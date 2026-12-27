/*
 * The few 128-bit integer vector operations the span loops use (vspan.h),
 * on SSE2 (x86-64's baseline) and on arm64's NEON. JBI_SIMD is 0 anywhere
 * else, and with JBI_NO_SIMD: there the rasterisers' scalar loops draw
 * everything. So they do on WebAssembly, where vector spans were slower
 * (docs/performance.md). Integers only: the results are the scalar code's
 * whatever the compiler and the floating-point environment.
 *
 * jbi_v16 is eight 16-bit lanes, jbi_v64 two 64-bit ones; lane 0 is the
 * leftmost pixel's. A mask has every bit of a lane set or none.
 */
#ifndef JBI_SOFT_SIMD_H
#define JBI_SOFT_SIMD_H

#include <stdint.h>

#include "core/compiler.h"

#if defined(JBI_NO_SIMD)
#define JBI_SIMD 0
#elif (defined(__x86_64__) && defined(__SSE2__)) || (defined(_M_X64) && !defined(_M_ARM64EC))
#define JBI_SIMD 1
#include <emmintrin.h>
#elif defined(__aarch64__) && defined(__ARM_NEON) && defined(__AARCH64EL__)
#define JBI_SIMD 1
#include <arm_neon.h>
#else
#define JBI_SIMD 0
#endif

#if JBI_SIMD

#if defined(__aarch64__)

typedef uint16x8_t jbi_v16;
typedef uint64x2_t jbi_v64;
typedef uint32x4_t jbi_v32;

#define jbi_v16_load(p) vld1q_u16(p)
#define jbi_v16_store(p, a) vst1q_u16(p, a)
#define jbi_v16_set1(x) vdupq_n_u16((uint16_t)(x))
#define jbi_v16_add(a, b) vaddq_u16(a, b)
#define jbi_v16_addsat(a, b) vqaddq_u16(a, b)
#define jbi_v16_sub(a, b) vsubq_u16(a, b)
#define jbi_v16_subsat(a, b) vqsubq_u16(a, b)
#define jbi_v16_mul(a, b) vmulq_u16(a, b)
/* The products' high halves, unsigned. */
#define jbi_v16_mulhi(a, b)                                                              \
    vuzp2q_u16(vreinterpretq_u16_u32(vmull_u16(vget_low_u16(a), vget_low_u16(b))),        \
               vreinterpretq_u16_u32(vmull_high_u16(a, b)))
#define jbi_v16_and(a, b) vandq_u16(a, b)
#define jbi_v16_or(a, b) vorrq_u16(a, b)
#define jbi_v16_xor(a, b) veorq_u16(a, b)
#define jbi_v16_shr(a, n) vshrq_n_u16(a, n)
#define jbi_v16_shl(a, n) vshlq_n_u16(a, n)
/* All of a lane its bit 15. */
#define jbi_v16_sign(a) vreinterpretq_u16_s16(vshrq_n_s16(vreinterpretq_s16_u16(a), 15))
/* Signed. */
#define jbi_v16_min(a, b) \
    vreinterpretq_u16_s16(vminq_s16(vreinterpretq_s16_u16(a), vreinterpretq_s16_u16(b)))
#define jbi_v16_max(a, b) \
    vreinterpretq_u16_s16(vmaxq_s16(vreinterpretq_s16_u16(a), vreinterpretq_s16_u16(b)))
#define jbi_v16_eq(a, b) vceqq_u16(a, b)
/* m ? a : b */
#define jbi_v16_select(m, a, b) vbslq_u16(m, a, b)
/* Every lane a's lane 0. */
#define jbi_v16_dup0(a) vdupq_laneq_u16(a, 0)
/* Whether any bit is set. */
#define jbi_v16_any(a) (vmaxvq_u16(a) != 0)
/* Lanes 0-3 and 4-7 as 64-bit integers, lane 0 or 4 lowest, and back. */
#define jbi_v16_lo64(a) vgetq_lane_u64(vreinterpretq_u64_u16(a), 0)
#define jbi_v16_hi64(a) vgetq_lane_u64(vreinterpretq_u64_u16(a), 1)
#define jbi_v16_from64(lo, hi) \
    vreinterpretq_u16_u64(vcombine_u64(vcreate_u64(lo), vcreate_u64(hi)))
/* Eight bytes as lanes. */
#define jbi_v16_load8(p) vmovl_u8(vld1_u8(p))
/* x + w y, in 32 bits, of lanes 0-3 and 4-7 (x, y and w under 2^15). */
#define jbi_v16_offsets_lo(x, y, w)                                                  \
    vreinterpretq_u16_u32(                                                           \
        vmlal_n_u16(vmovl_u16(vget_low_u16(x)), vget_low_u16(y), (uint16_t)(w)))
#define jbi_v16_offsets_hi(x, y, w) \
    vreinterpretq_u16_u32(vmlal_high_n_u16(vmovl_high_u16(x), y, (uint16_t)(w)))

#define jbi_v64_set1(x) vdupq_n_u64((uint64_t)(x))
#define jbi_v64_set2(lo, hi) vcombine_u64(vcreate_u64((uint64_t)(lo)), vcreate_u64((uint64_t)(hi)))
#define jbi_v64_add(a, b) vaddq_u64(a, b)
#define jbi_v64_sub(a, b) vsubq_u64(a, b)
#define jbi_v64_and(a, b) vandq_u64(a, b)
/* a & ~b */
#define jbi_v64_andnot(a, b) vbicq_u64(a, b)
#define jbi_v64_or(a, b) vorrq_u64(a, b)
#define jbi_v64_shr(a, n) vshrq_n_u64(a, n)
/* By a count known only at run time, 0..127: 0 from 64 on. */
#define jbi_v64_shlv(a, n) vshlq_u64(a, vdupq_n_s64(n))
#define jbi_v64_shrv(a, n) vshlq_u64(a, vdupq_n_s64(-(int64_t)(n)))
/* Whether any bit is set. */
#define jbi_v64_any(a) (vmaxvq_u32(vreinterpretq_u32_u64(a)) != 0)
/* The product of the lanes' low halves. */
#define jbi_v64_mul32(a, b) vmull_u32(vmovn_u64(a), vmovn_u64(b))
/* All of a lane its sign. */
#define jbi_v64_sign(a) vreinterpretq_u64_s64(vshrq_n_s64(vreinterpretq_s64_u64(a), 63))
/* The first, and the second, lanes of a and b. */
#define jbi_v64_firsts(a, b) vzip1q_u64(a, b)
#define jbi_v64_seconds(a, b) vzip2q_u64(a, b)
#define jbi_v64_store(p, a) vst1q_s64(p, vreinterpretq_s64_u64(a))

/* Eight 64-bit values' floors over 2^40 and over 2^32, held to int16. */
static JBI_ALWAYS_INLINE jbi_v16 jbi_v16_top40(jbi_v64 a, jbi_v64 b, jbi_v64 c, jbi_v64 d)
{
    int32x4_t lo = vuzp2q_s32(vreinterpretq_s32_u64(a), vreinterpretq_s32_u64(b));
    int32x4_t hi = vuzp2q_s32(vreinterpretq_s32_u64(c), vreinterpretq_s32_u64(d));

    return vreinterpretq_u16_s16(vqshrn_high_n_s32(vqshrn_n_s32(lo, 8), hi, 8));
}

static JBI_ALWAYS_INLINE jbi_v16 jbi_v16_top32(jbi_v64 a, jbi_v64 b, jbi_v64 c, jbi_v64 d)
{
    int32x4_t lo = vuzp2q_s32(vreinterpretq_s32_u64(a), vreinterpretq_s32_u64(b));
    int32x4_t hi = vuzp2q_s32(vreinterpretq_s32_u64(c), vreinterpretq_s32_u64(d));

    return vreinterpretq_u16_s16(vqmovn_high_s32(vqmovn_s32(lo), hi));
}

#define jbi_v32_load(p) vld1q_u32(p)
#define jbi_v32_store(p, a) vst1q_u32(p, a)
#define jbi_v32_set1(x) vdupq_n_u32(x)
#define jbi_v32_set4(a, b, c, d)                                                \
    vcombine_u32(vcreate_u32((uint64_t)(uint32_t)(b) << 32 | (uint32_t)(a)),       \
                 vcreate_u32((uint64_t)(uint32_t)(d) << 32 | (uint32_t)(c)))
#define jbi_v32_add(a, b) vaddq_u32(a, b)
/* High halves of the even and odd pixels in display order. */
#define jbi_v32_high16(e, o) vreinterpretq_u16_u32(vsriq_n_u32(o, e, 16))
#define jbi_v32_and(a, b) vandq_u32(a, b)
#define jbi_v32_eq(a, b) vceqq_u32(a, b)
#define jbi_v32_negative(a) (vmaxvq_u32(a) >> 31)
/* By a count known only at run time. */
#define jbi_v32_shrv(a, n) vshlq_u32(a, vdupq_n_s32(-(n)))
#define jbi_v32_shlv(a, n) vshlq_u32(a, vdupq_n_s32(n))
#define jbi_v32_select(m, a, b) vbslq_u32(m, a, b)
/* A mask of 16-bit lanes widened: lanes 0-3 and 4-7. */
#define jbi_v32_masklo(m) vreinterpretq_u32_u16(vzip1q_u16(m, m))
#define jbi_v32_maskhi(m) vreinterpretq_u32_u16(vzip2q_u16(m, m))

#else /* SSE2 */

typedef __m128i jbi_v16;
typedef __m128i jbi_v64;
typedef __m128i jbi_v32;

#define jbi_v16_load(p) _mm_loadu_si128((const __m128i *)(const void *)(p))
#define jbi_v16_store(p, a) _mm_storeu_si128((__m128i *)(void *)(p), a)
#define jbi_v16_set1(x) _mm_set1_epi16((short)(x))
#define jbi_v16_add(a, b) _mm_add_epi16(a, b)
#define jbi_v16_addsat(a, b) _mm_adds_epu16(a, b)
#define jbi_v16_sub(a, b) _mm_sub_epi16(a, b)
#define jbi_v16_subsat(a, b) _mm_subs_epu16(a, b)
#define jbi_v16_mul(a, b) _mm_mullo_epi16(a, b)
/* The products' high halves, unsigned. */
#define jbi_v16_mulhi(a, b) _mm_mulhi_epu16(a, b)
#define jbi_v16_and(a, b) _mm_and_si128(a, b)
#define jbi_v16_or(a, b) _mm_or_si128(a, b)
#define jbi_v16_xor(a, b) _mm_xor_si128(a, b)
#define jbi_v16_shr(a, n) _mm_srli_epi16(a, n)
#define jbi_v16_shl(a, n) _mm_slli_epi16(a, n)
/* All of a lane its bit 15. */
#define jbi_v16_sign(a) _mm_srai_epi16(a, 15)
/* Signed. */
#define jbi_v16_min(a, b) _mm_min_epi16(a, b)
#define jbi_v16_max(a, b) _mm_max_epi16(a, b)
#define jbi_v16_eq(a, b) _mm_cmpeq_epi16(a, b)
/* m ? a : b */
static JBI_ALWAYS_INLINE __m128i jbi_v16_select(__m128i m, __m128i a, __m128i b)
{
    return _mm_or_si128(_mm_and_si128(m, a), _mm_andnot_si128(m, b));
}
/* Every lane a's lane 0. */
static JBI_ALWAYS_INLINE __m128i jbi_v16_dup0(__m128i a)
{
    a = _mm_shufflelo_epi16(a, 0);
    return _mm_unpacklo_epi64(a, a);
}
/* Whether any bit is set (a mask: whole lanes). */
#define jbi_v16_any(a) (_mm_movemask_epi8(a) != 0)
/* Lanes 0-3 and 4-7 as 64-bit integers, lane 0 or 4 lowest, and back. */
#define jbi_v16_lo64(a) ((uint64_t)_mm_cvtsi128_si64(a))
#define jbi_v16_hi64(a) ((uint64_t)_mm_cvtsi128_si64(_mm_unpackhi_epi64(a, a)))
#define jbi_v16_from64(lo, hi) \
    _mm_unpacklo_epi64(_mm_cvtsi64_si128((long long)(lo)), _mm_cvtsi64_si128((long long)(hi)))
/* Eight bytes as lanes. */
#define jbi_v16_load8(p) \
    _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(const void *)(p)), _mm_setzero_si128())

/* x + w y, in 32 bits, of lanes 0-3 and 4-7 (x, y and w under 2^15). */
#define jbi_v16_offsets_lo(x, y, w) \
    _mm_madd_epi16(_mm_unpacklo_epi16(x, y), _mm_set1_epi32((w) << 16 | 1))
#define jbi_v16_offsets_hi(x, y, w) \
    _mm_madd_epi16(_mm_unpackhi_epi16(x, y), _mm_set1_epi32((w) << 16 | 1))

static JBI_ALWAYS_INLINE __m128i jbi_v64_set1(int64_t x)
{
    __m128i a = _mm_cvtsi64_si128(x);

    return _mm_unpacklo_epi64(a, a);
}
#define jbi_v64_set2(lo, hi) jbi_v16_from64(lo, hi)
#define jbi_v64_add(a, b) _mm_add_epi64(a, b)
#define jbi_v64_sub(a, b) _mm_sub_epi64(a, b)
#define jbi_v64_and(a, b) _mm_and_si128(a, b)
/* a & ~b */
#define jbi_v64_andnot(a, b) _mm_andnot_si128(b, a)
#define jbi_v64_or(a, b) _mm_or_si128(a, b)
#define jbi_v64_shr(a, n) _mm_srli_epi64(a, n)
/* By a count known only at run time, 0..127: 0 from 64 on. */
#define jbi_v64_shlv(a, n) _mm_sll_epi64(a, _mm_cvtsi32_si128(n))
#define jbi_v64_shrv(a, n) _mm_srl_epi64(a, _mm_cvtsi32_si128(n))
/* Whether any bit is set. */
#define jbi_v64_any(a) (_mm_movemask_epi8(_mm_cmpeq_epi8(a, _mm_setzero_si128())) != 0xffff)
/* The product of the lanes' low halves. */
#define jbi_v64_mul32(a, b) _mm_mul_epu32(a, b)
/* All of a lane its sign. */
#define jbi_v64_sign(a) _mm_shuffle_epi32(_mm_srai_epi32(a, 31), _MM_SHUFFLE(3, 3, 1, 1))
/* The first, and the second, lanes of a and b. */
#define jbi_v64_firsts(a, b) _mm_unpacklo_epi64(a, b)
#define jbi_v64_seconds(a, b) _mm_unpackhi_epi64(a, b)
#define jbi_v64_store(p, a) _mm_storeu_si128((__m128i *)(void *)(p), a)

/* The high halves of four 64-bit lanes. */
static JBI_ALWAYS_INLINE __m128i jbi_v64_highs(__m128i a, __m128i b)
{
    return _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(a), _mm_castsi128_ps(b),
                                           _MM_SHUFFLE(3, 1, 3, 1)));
}

/* Eight 64-bit values' floors over 2^40 and over 2^32, held to int16. */
static JBI_ALWAYS_INLINE jbi_v16 jbi_v16_top40(jbi_v64 a, jbi_v64 b, jbi_v64 c, jbi_v64 d)
{
    return _mm_packs_epi32(_mm_srai_epi32(jbi_v64_highs(a, b), 8),
                           _mm_srai_epi32(jbi_v64_highs(c, d), 8));
}

static JBI_ALWAYS_INLINE jbi_v16 jbi_v16_top32(jbi_v64 a, jbi_v64 b, jbi_v64 c, jbi_v64 d)
{
    return _mm_packs_epi32(jbi_v64_highs(a, b), jbi_v64_highs(c, d));
}

#define jbi_v32_load(p) _mm_loadu_si128((const __m128i *)(const void *)(p))
#define jbi_v32_store(p, a) _mm_storeu_si128((__m128i *)(void *)(p), a)
#define jbi_v32_set1(x) _mm_set1_epi32((int)(x))
#define jbi_v32_set4(a, b, c, d) _mm_set_epi32((int)(d), (int)(c), (int)(b), (int)(a))
#define jbi_v32_add(a, b) _mm_add_epi32(a, b)
#define jbi_v32_high16(e, o) \
    _mm_or_si128(_mm_srli_epi32(e, 16), _mm_and_si128(o, _mm_set1_epi32(-65536)))
#define jbi_v32_and(a, b) _mm_and_si128(a, b)
#define jbi_v32_eq(a, b) _mm_cmpeq_epi32(a, b)
#define jbi_v32_negative(a) (_mm_movemask_epi8(a) & 0x8888)
/* By a count known only at run time. */
#define jbi_v32_shrv(a, n) _mm_srl_epi32(a, _mm_cvtsi32_si128(n))
#define jbi_v32_shlv(a, n) _mm_sll_epi32(a, _mm_cvtsi32_si128(n))
#define jbi_v32_select(m, a, b) jbi_v16_select(m, a, b)
/* A mask of 16-bit lanes widened: lanes 0-3 and 4-7. */
#define jbi_v32_masklo(m) _mm_unpacklo_epi16(m, m)
#define jbi_v32_maskhi(m) _mm_unpackhi_epi16(m, m)

#endif

#endif /* JBI_SIMD */

#endif
