/*
 * A shared library opened at run time (dynlib.c), for the Vulkan loader
 * (loader.c): the backend's only platform code.
 *
 *   POSIX    dlopen(RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE), dlsym, dlclose
 *   Windows  LoadLibraryW, the module then pinned (GetModuleHandleExW,
 *            GET_MODULE_HANDLE_EX_FLAG_PIN), GetProcAddress, FreeLibrary
 *
 * Either way every symbol is resolved up front, none is put in a global
 * namespace, and the library, once opened, stays loaded until the
 * process ends: closing it drops the reference alone (loader.h says
 * why). Opening is reference-counted and thread-safe on both.
 */
#ifndef JBI_VK_DYNLIB_H
#define JBI_VK_DYNLIB_H

/* A function from the library, to be converted to its own type. */
typedef void (*jbi_dynlib_fn)(void);

/* The library by name or path (UTF-8), as the platform searches for it,
   or NULL if it cannot be opened. */
void *jbi_dynlib_open(const char *name);

/* The function called name in lib, or NULL. */
jbi_dynlib_fn jbi_dynlib_symbol(void *lib, const char *name);

/* Drops the reference jbi_dynlib_open took. */
void jbi_dynlib_close(void *lib);

#endif
