/*
 * exports_bites (tests/CMakeLists.txt): a library for tests/exports.cmake
 * to read on macOS, with jb_bites its one API function (this file is its
 * header too). Built as it is, the check passes it; with one of these, the
 * check must refuse it, both the dylib and the archive:
 *   JB_BITES_EXTRA       also an absolute symbol, and writable data named
 *                        without C's leading underscore (an assembler label)
 *   JB_BITES_UNPREFIXED  jb_bites under the assembler's name "jb_bites"
 *                        alone, which C cannot link to (it wants _jb_bites)
 *   JB_BITES_LC          writable data under C names that look like GCC's
 *                        own labels: a global lC42 and a static lC43 that
 *                        jb_bites changes (_lC42 and _lC43 to Mach-O)
 */
#define JB_BITES_API __attribute__((visibility("default")))

JB_BITES_API int jb_bites(void);

#ifdef JB_BITES_LC
JB_BITES_API int lC42 = 7;
static int lC43;
#endif

#ifdef JB_BITES_UNPREFIXED
JB_BITES_API int bites_raw(void) __asm__("jb_bites");

int bites_raw(void)
{
    return 0;
}
#else
int jb_bites(void)
{
#ifdef JB_BITES_LC
    return ++lC43 + lC42;
#else
    return 0;
#endif
}
#endif

#ifdef JB_BITES_EXTRA
JB_BITES_API int jb_bites_counter __asm__("counter") = 1;
__asm__(".globl _absolute_extra\n_absolute_extra = 0x1234\n");
#endif
