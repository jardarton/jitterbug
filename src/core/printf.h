/*
 * JBI_PRINTF(fmt, first): the format attribute of a printf-like function,
 * its format string the fmt-th parameter and its arguments from the
 * first-th, so that GCC and Clang check every call.
 *
 * MinGW's GCC takes plain `printf` as the old Microsoft runtime's
 * (msvcrt: no %zu, %lld or %llx); MinGW's headers name the runtime they
 * are for in __MINGW_PRINTF_FORMAT, gnu_printf for the UCRT (whose
 * printf is C99's, as the Windows build uses: flake.nix) and with
 * __USE_MINGW_ANSI_STDIO. Elsewhere it is C99's printf.
 */
#ifndef JBI_CORE_PRINTF_H
#define JBI_CORE_PRINTF_H

#include <stdio.h> /* __MINGW_PRINTF_FORMAT */

#if defined(__MINGW_PRINTF_FORMAT)
#define JBI_PRINTF(fmt, first) __attribute__((format(__MINGW_PRINTF_FORMAT, fmt, first)))
#elif defined(__GNUC__)
#define JBI_PRINTF(fmt, first) __attribute__((format(printf, fmt, first)))
#else
#define JBI_PRINTF(fmt, first)
#endif

#endif
