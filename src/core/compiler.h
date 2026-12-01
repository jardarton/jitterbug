/*
 * Portable compiler attributes and bit-scan helpers for GCC, Clang and MSVC.
 *
 * Keeps the core free of raw GNU extensions (__attribute__, __builtin_*) so
 * MSVC can build the library and Vulkan backend directly.
 */
#ifndef JBI_CORE_COMPILER_H
#define JBI_CORE_COMPILER_H

#include <stddef.h>
#include <stdint.h>

#if defined(_MSC_VER)
#include <intrin.h>
#define JBI_ALWAYS_INLINE __forceinline
#define JBI_NOINLINE __declspec(noinline)
#define JBI_RETURN_ADDRESS() _ReturnAddress()
#elif defined(__GNUC__)
#define JBI_ALWAYS_INLINE inline __attribute__((always_inline))
#define JBI_NOINLINE __attribute__((noinline))
#define JBI_RETURN_ADDRESS() __builtin_return_address(0)
#else
#define JBI_ALWAYS_INLINE inline
#define JBI_NOINLINE
#define JBI_RETURN_ADDRESS() ((void *)0)
#endif

/* Leading zero bits of a non-zero 32-bit unsigned integer (0..31). */
static inline int jbi_clz32(uint32_t x)
{
#if defined(_MSC_VER)
    unsigned long idx;

    _BitScanReverse(&idx, x);
    return 31 - (int)idx;
#elif defined(__GNUC__)
    return __builtin_clz(x);
#else
    int n = 0;

    if ((x & 0xffff0000u) == 0) {
        n += 16;
        x <<= 16;
    }
    if ((x & 0xff000000u) == 0) {
        n += 8;
        x <<= 8;
    }
    if ((x & 0xf0000000u) == 0) {
        n += 4;
        x <<= 4;
    }
    if ((x & 0xc0000000u) == 0) {
        n += 2;
        x <<= 2;
    }
    if ((x & 0x80000000u) == 0)
        n += 1;
    return n;
#endif
}

/* Trailing zero bits of a non-zero 32-bit unsigned integer (0..31). */
static inline int jbi_ctz32(uint32_t x)
{
#if defined(_MSC_VER)
    unsigned long idx;

    _BitScanForward(&idx, x);
    return (int)idx;
#elif defined(__GNUC__)
    return __builtin_ctz(x);
#else
    int n = 0;

    if ((x & 0x0000ffffu) == 0) {
        n += 16;
        x >>= 16;
    }
    if ((x & 0x000000ffu) == 0) {
        n += 8;
        x >>= 8;
    }
    if ((x & 0x0000000fu) == 0) {
        n += 4;
        x >>= 4;
    }
    if ((x & 0x00000003u) == 0) {
        n += 2;
        x >>= 2;
    }
    if ((x & 0x00000001u) == 0)
        n += 1;
    return n;
#endif
}

/* Number of set bits in a 32-bit unsigned integer (0..32). */
static inline int jbi_popcount32(uint32_t x)
{
#if defined(__GNUC__)
    return __builtin_popcount(x);
#else
    x -= (x >> 1) & 0x55555555u;
    x = (x & 0x33333333u) + ((x >> 2) & 0x33333333u);
    x = (x + (x >> 4)) & 0x0f0f0f0fu;
    return (int)((x * 0x01010101u) >> 24);
#endif
}

#endif
