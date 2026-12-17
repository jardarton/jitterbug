/*
 * A shared library opened at run time (dynlib.c), for the Vulkan loader
 * (loader.c): the backend's only platform code.
 *
 *   POSIX    dlopen(RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE), dlsym, dlclose
 *   Windows  LoadLibraryExW, the module then pinned (GetModuleHandleExW,
 *            GET_MODULE_HANDLE_EX_FLAG_PIN), GetProcAddress, FreeLibrary;
 *            names and the environment in UTF-16, paths past MAX_PATH as
 *            \\?\ paths
 *
 * Either way every symbol is resolved up front, none is put in a global
 * namespace, and the library, once opened, stays loaded until the
 * process ends: closing it drops the reference alone (loader.h says
 * why). Opening is reference-counted and thread-safe on both.
 */
#ifndef JBI_VK_DYNLIB_H
#define JBI_VK_DYNLIB_H

#include <stddef.h>

/* A function from the library, to be converted to its own type. */
typedef void (*jbi_dynlib_fn)(void);

/* The library by name or path (UTF-8), as the platform searches for it,
   or NULL if it cannot be opened: one a program or its user named. */
void *jbi_dynlib_open(const char *name);

/* jbi_dynlib_open_if's test of a library it opens (path as tried):
   nonzero keeps it, 0 has it closed again. */
typedef int (*jbi_dynlib_accept)(void *user, void *lib, const char *path);

/* The library by name or path as jbi_dynlib_open, if accept takes it,
   else NULL: opened first without being kept loaded for good (no
   RTLD_NODELETE, not pinned), so that one turned down is closed and
   unloaded again, and only then kept as jbi_dynlib_open keeps one. */
void *jbi_dynlib_open_if(const char *name, jbi_dynlib_accept accept, void *user);

/* The first of the platform's own libraries by these names (n of them)
   that accept takes (each as jbi_dynlib_open_if), or NULL: on Windows
   each name's file in the system directory, by its full path
   (GetSystemDirectoryW, System32, redirected for a 32-bit process as any
   of its loads are) and checked to be that file once loaded, never one
   of that name from the program's or the current directory or PATH,
   where anyone may have put a vulkan-1.dll, nor one already loaded from
   elsewhere; on macOS directory by directory, every name in each, the
   program's LC_RPATHs (@rpath: a bundled library first), /usr/local/lib
   then /opt/homebrew/lib, never the current directory (dynlib.c);
   elsewhere each name as jbi_dynlib_open. */
void *jbi_dynlib_open_system(const char *const *names, size_t n, jbi_dynlib_accept accept,
                             void *user);

/* The library the environment variable `var` names, as jbi_dynlib_open
   (on Windows read as UTF-16, _wgetenv): 0 if it is unset or empty, else
   1 with the library or NULL in *lib. */
int jbi_dynlib_open_env(const char *var, void **lib);

/* The function called name in lib, or NULL. */
jbi_dynlib_fn jbi_dynlib_symbol(void *lib, const char *name);

/* Drops the reference jbi_dynlib_open took. */
void jbi_dynlib_close(void *lib);

#endif
