/*
 * jb_create and jb_destroy as the library has them, under the names
 * vk_force.c calls them by (__real_jb_create, __real_jb_destroy), for
 * jb_vk_force where the linker has no --wrap: Apple's ld. There
 * vk_force.c's __wrap_jb_create and __wrap_jb_destroy are named jb_create
 * and jb_destroy themselves (tests/CMakeLists.txt), and this file is
 * src/api/create.c whole beside them, linked as objects ahead of the
 * library: every symbol create.c's object in the library defines is
 * defined here first, so the linker never takes that object, and every
 * call of jb_create in the program (its own and its libraries') reaches
 * vk_force.c, as --wrap makes it elsewhere.
 */
#define jb_create __real_jb_create
#define jb_destroy __real_jb_destroy
#include "api/create.c"
