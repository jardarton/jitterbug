/*
 * abi_layout: what a program compiled against the public headers has built
 * into it, pinned (docs/testing.md, "The ABI's tables and symbol lists").
 * Compiled as C11 and, through abi_layout_cxx.cpp, as C++11; nearly all of
 * it is checked by the compiler:
 *   - every struct's size, alignment and tail padding, and each field's
 *     offset and exact type;
 *   - an initialiser of every member of every struct, built with
 *     -Werror=missing-field-initializers: a field added anywhere stops it
 *     compiling, one that fits a struct's tail padding (and so moves
 *     nothing) included;
 *   - every constant, jb_result's among them, and the words the helper
 *     macros make;
 *   - every function's and callback's signature, jitterbug_vk's without
 *     linking it, so this builds without the Vulkan backend too;
 *   - the start of jb_backend_request and the JBI_CREATE_* values, which
 *     two releases of the libraries tell each other apart with
 *     (src/core/config.h).
 * abi/tables.h holds the values, made by abi/tables.py. The program itself
 * takes the address of every function of jitterbug, so each one links.
 *
 * A failure here means the header breaks programs already compiled: put it
 * back, or see docs/testing.md for what may be added.
 */
#include <jitterbug.h>
#include <jitterbug_vk.h>

#include <stddef.h>
#include <stdio.h>

#include "core/config.h"

/* ABI_SAME(expr, type): expr has exactly that type. */
#ifdef __cplusplus
#include <type_traits>
#define ABI_ASSERT(cond, what) static_assert(cond, what);
#define ABI_ALIGNOF(type) alignof(type)
#define ABI_SAME(expr, type) (std::is_same<decltype(expr), type>::value)
#else
#define ABI_ASSERT(cond, what) _Static_assert(cond, what);
#define ABI_ALIGNOF(type) _Alignof(type)
#define ABI_SAME(expr, type) _Generic((expr), type : 1, default : 0)
#endif

/*
 * Which column of the table: every 64-bit target's (LP64, and Windows'
 * LLP64: no public struct has a long), or wasm32's. Another target, such
 * as i386, which aligns double to 4, has no table: its layouts are not
 * checked, everything else is.
 */
#if defined(__LP64__) || defined(_WIN64)
#define ABI_TARGET "64-bit"
#define ABI_LAYOUT(of64, of32) (of64)
#elif defined(__wasm__)
#define ABI_TARGET "wasm32"
#define ABI_LAYOUT(of64, of32) (of32)
#endif

#ifdef ABI_TARGET
#define ABI_STRUCT(s, size64, align64, size32, align32)                                           \
    ABI_ASSERT(sizeof(s) == ABI_LAYOUT(size64, size32), "the size of " #s)                        \
    ABI_ASSERT(ABI_ALIGNOF(s) == ABI_LAYOUT(align64, align32), "the alignment of " #s)
#define ABI_FIELD(s, field, pointer, at64, at32)                                                  \
    ABI_ASSERT(offsetof(s, field) == ABI_LAYOUT(at64, at32), "the offset of " #s "." #field)      \
    ABI_ASSERT(ABI_SAME(&((s *)0)->field, pointer), "the type of " #s "." #field)
#define ABI_TAIL(s, last, tail64, tail32)                                                         \
    ABI_ASSERT(sizeof(s) - offsetof(s, last) - sizeof(((s *)0)->last) ==                          \
                   ABI_LAYOUT(tail64, tail32),                                                    \
               "the tail padding of " #s)
#else
#define ABI_TARGET "no table for this target's"
#define ABI_FIELD(s, field, pointer, at64, at32)                                                  \
    ABI_ASSERT(ABI_SAME(&((s *)0)->field, pointer), "the type of " #s "." #field)
#endif
#define ABI_INIT(s, ...) static const s abi_init_##s = __VA_ARGS__;
/* An enumerator is an int in C, and of its enum's type in C++. */
#ifdef __cplusplus
#define ABI_CONSTANT(name, type, value) ABI_ASSERT((name) == (value), "the value of " #name)
#else
#define ABI_CONSTANT(name, type, value)                                                           \
    ABI_ASSERT((name) == (value), "the value of " #name)                                          \
    ABI_ASSERT(ABI_SAME(name, type), "the type of " #name)
#endif
#define ABI_CALLBACK(name, result, params)                                                        \
    ABI_ASSERT(ABI_SAME((name)0, result(JB_CALL *) params), "the signature of " #name)
#define ABI_FUNCTION(name, result, params)                                                        \
    ABI_ASSERT(ABI_SAME(&name, result(JB_CALL *) params), "the signature of " #name)
#define ABI_VK_FUNCTION ABI_FUNCTION
#include "abi/tables.h"

/* The version: how JB_VERSION packs its parts, not what they are. */
ABI_ASSERT(JB_VERSION == ((JB_VERSION_MAJOR) << 16 | (JB_VERSION_MINOR) << 8 | (JB_VERSION_PATCH)),
           "JB_VERSION's encoding")
ABI_ASSERT(ABI_SAME(JB_VERSION, int), "JB_VERSION's type")

/* The helper macros, whose words are compiled into callers too: every
   branch of each, and every masked field full and past its width. */
#define ABI_MACRO(call, type, value)                                                              \
    ABI_ASSERT((call) == (value), "the value of " #call)                                          \
    ABI_ASSERT(ABI_SAME(call, type), "the type of " #call)
ABI_MACRO(JB_VERSION_NUMBER(1, 2, 3), int, 0x10203)
ABI_MACRO(JB_RGB(1, 2, 3), uint32_t, 0x30201u)
ABI_MACRO(JB_GTE_PAIR(-1, 2), uint32_t, 0x2ffffu)
ABI_MACRO(JB_GTE_PAIR(1, -1), uint32_t, 0xffff0001u)
ABI_MACRO(JB_GTE_SX(0x00028000u), int, -32768)
ABI_MACRO(JB_GTE_SX(0xffff7fffu), int, 32767)
ABI_MACRO(JB_GTE_SY(0x80000001u), int, -32768)
ABI_MACRO(JB_GTE_SY(0x7fffffffu), int, 32767)
ABI_MACRO(JB_RGB15(1, 2, 3), uint16_t, 0xc41)
ABI_MACRO(JB_RGB15(31, 0, 31), uint16_t, 0x7c1f)
ABI_MACRO(JB_RGB15(0, 31, 0), uint16_t, 0x3e0)
ABI_MACRO(JB_RGB15(33, 33, 33), uint16_t, 0x421)
ABI_MACRO(JB_RGB15(32, 32, 32), uint16_t, 0)
ABI_MACRO(JB_RGB_TO_15(0x112233), uint16_t, 0x886)
ABI_MACRO(JB_RGB_TO_15(0xff00ff), uint16_t, 0x7c1f)
ABI_MACRO(JB_RGB_TO_15(0xff00ff00u), uint16_t, 0x3e0)
ABI_MACRO(JB_GP1_DISPLAY_ENABLE(1), uint32_t, 0x3000000u)
ABI_MACRO(JB_GP1_DISPLAY_ENABLE(2), uint32_t, 0x3000000u)
ABI_MACRO(JB_GP1_DISPLAY_ENABLE(0), uint32_t, 0x3000001u)
ABI_MACRO(JB_GP1_DMA(3), uint32_t, 0x4000003u)
ABI_MACRO(JB_GP1_DMA(6), uint32_t, 0x4000002u)
ABI_MACRO(JB_GP1_DMA(0), uint32_t, 0x4000000u)
ABI_MACRO(JB_GP1_DISPLAY_AREA(3, 5), uint32_t, 0x5001403u)
ABI_MACRO(JB_GP1_DISPLAY_AREA(1023, 511), uint32_t, 0x507ffffu)
ABI_MACRO(JB_GP1_DISPLAY_AREA(1024, 512), uint32_t, 0x5000000u)
ABI_MACRO(JB_GP1_DISPLAY_MODE(256, 240), uint32_t, 0x8000000u)
ABI_MACRO(JB_GP1_DISPLAY_MODE(320, 240), uint32_t, 0x8000001u)
ABI_MACRO(JB_GP1_DISPLAY_MODE(368, 480), uint32_t, 0x8000064u)
ABI_MACRO(JB_GP1_DISPLAY_MODE(512, 240), uint32_t, 0x8000002u)
ABI_MACRO(JB_GP1_DISPLAY_MODE(640, 480), uint32_t, 0x8000027u)
ABI_MACRO(JB_GP1_DISPLAY_MODE(384, 256), uint32_t, 0x8000000u)
ABI_MACRO(JB_GP0_XY(-1, 2), uint32_t, 0x2ffffu)
ABI_MACRO(JB_GP0_XY(1, -1), uint32_t, 0xffff0001u)
ABI_MACRO(JB_GP0_DRAW_MODE(0, 0, JB_BLEND_NONE, JB_TEX_15BIT, 0), uint32_t, 0xe1000100u)
ABI_MACRO(JB_GP0_DRAW_MODE(0, 0, JB_BLEND_HALF, JB_TEX_4BIT, 0), uint32_t, 0xe1000000u)
ABI_MACRO(JB_GP0_DRAW_MODE(64, 256, JB_BLEND_ADD, JB_TEX_8BIT, 1), uint32_t, 0xe10002b1u)
ABI_MACRO(JB_GP0_DRAW_MODE(0, 0, JB_BLEND_SUB, JB_TEX_4BIT, 0), uint32_t, 0xe1000040u)
ABI_MACRO(JB_GP0_DRAW_MODE(0, 0, JB_BLEND_QUARTER, JB_TEX_4BIT, 0), uint32_t, 0xe1000060u)
ABI_MACRO(JB_GP0_DRAW_MODE(960, 256, JB_BLEND_NONE, JB_TEX_4BIT, 2), uint32_t, 0xe100021fu)
ABI_MACRO(JB_GP0_DRAW_MODE(1024, 512, JB_BLEND_NONE, JB_TEX_4BIT, 0), uint32_t, 0xe1000000u)
ABI_MACRO(JB_GP0_TEXTURE_WINDOW(1, 2, 3, 4), uint32_t, 0xe2020c41u)
ABI_MACRO(JB_GP0_TEXTURE_WINDOW(31, 0, 31, 0), uint32_t, 0xe2007c1fu)
ABI_MACRO(JB_GP0_TEXTURE_WINDOW(0, 31, 0, 31), uint32_t, 0xe20f83e0u)
ABI_MACRO(JB_GP0_TEXTURE_WINDOW(32, 32, 32, 32), uint32_t, 0xe2000000u)
ABI_MACRO(JB_GP0_DRAW_AREA_TOP_LEFT(3, 5), uint32_t, 0xe3001403u)
ABI_MACRO(JB_GP0_DRAW_AREA_TOP_LEFT(1023, 511), uint32_t, 0xe307ffffu)
ABI_MACRO(JB_GP0_DRAW_AREA_TOP_LEFT(1024, 512), uint32_t, 0xe3000000u)
ABI_MACRO(JB_GP0_DRAW_AREA_BOTTOM_RIGHT(319, 239), uint32_t, 0xe403bd3fu)
ABI_MACRO(JB_GP0_DRAW_AREA_BOTTOM_RIGHT(1023, 511), uint32_t, 0xe407ffffu)
ABI_MACRO(JB_GP0_DRAW_AREA_BOTTOM_RIGHT(1024, 512), uint32_t, 0xe4000000u)
ABI_MACRO(JB_GP0_DRAW_OFFSET(-1, 2), uint32_t, 0xe50017ffu)
ABI_MACRO(JB_GP0_DRAW_OFFSET(2, -1), uint32_t, 0xe53ff802u)
ABI_MACRO(JB_GP0_DRAW_OFFSET(0, 0), uint32_t, 0xe5000000u)
ABI_MACRO(JB_GP0_MASK(1, 0), uint32_t, 0xe6000001u)
ABI_MACRO(JB_GP0_MASK(0, 1), uint32_t, 0xe6000002u)
ABI_MACRO(JB_GP0_MASK(2, 2), uint32_t, 0xe6000003u)
ABI_MACRO(JB_GP0_MASK(0, 0), uint32_t, 0xe6000000u)

/* jb_result crosses the ABI by value and through pointers, as an int. Its
   values and JB_STATS_RESULTS are in the table; and it never gains one
   (the size of jb_stats.refused_results is compiled into programs), which
   -Werror=switch checks here. */
ABI_ASSERT(sizeof(jb_result) == 4 && ABI_ALIGNOF(jb_result) == 4, "the size of jb_result")
static int abi_is_result(jb_result result)
{
    switch (result) {
    case JB_OK:
    case JB_ERROR_INVALID_ARGUMENT:
    case JB_ERROR_OUT_OF_MEMORY:
    case JB_ERROR_UNSUPPORTED:
    case JB_ERROR_DEVICE_LOST:
        return 1;
    }
    return 0;
}

/* The handshake between a core and a backend library of two releases. */
#define ABI_REQUEST(field, type, at)                                                              \
    ABI_ASSERT(offsetof(jb_backend_request, field) == (at), "the offset of request." #field)       \
    ABI_ASSERT(ABI_SAME(&((jb_backend_request *)0)->field, type *), "the type of request." #field)
ABI_REQUEST(version, unsigned, 0)
ABI_REQUEST(backend_version, unsigned, 4)
ABI_REQUEST(status, int, 8)
ABI_ASSERT(JBI_CREATE_OK == 0 && JBI_CREATE_NO_MEMORY == 1 && JBI_CREATE_UNSUPPORTED == 2,
           "the JBI_CREATE_* values")

typedef void (*abi_function)(void);

int main(void)
{
    /* Filled in as it runs: a DLL's functions have no address before. */
    const abi_function functions[] = {
#define ABI_FUNCTION(name, result, params) (abi_function)name,
#include "abi/tables.h"
    };
    const void *const zeroed[] = {
#define ABI_INIT(s, ...) &abi_init_##s,
#include "abi/tables.h"
    };
    const int n = (int)(sizeof functions / sizeof functions[0]);
    int missing = 0, i;

    for (i = 0; i < n; ++i) {
        const abi_function volatile f = functions[i];

        missing += f == NULL;
    }
    if (missing != 0)
        printf("abi_layout: %d functions without an address\n", missing);
    printf("abi_layout: %d structs (%s layouts), %d functions\n",
           (int)(sizeof zeroed / sizeof zeroed[0]), ABI_TARGET, n);
    return missing != 0 || !abi_is_result(JB_OK);
}
