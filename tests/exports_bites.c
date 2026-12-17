/*
 * exports_bites (tests/CMakeLists.txt): a library for tests/exports.cmake
 * to read on macOS, with jb_bites its one API function (this file is its
 * header too). Built with JB_BITES it also exports what C does not
 * spell: an absolute symbol and writable data named without C's leading
 * underscore (an assembler label), which the check must refuse, both in
 * the dylib's exports and in the archive's data.
 */
#define JB_BITES_API __attribute__((visibility("default")))

JB_BITES_API int jb_bites(void);

int jb_bites(void)
{
    return 0;
}

#ifdef JB_BITES
JB_BITES_API int jb_bites_counter __asm__("counter") = 1;
__asm__(".globl _absolute_extra\n_absolute_extra = 0x1234\n");
#endif
