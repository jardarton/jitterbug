/*
 * A shared library opened at run time (dynlib.h). <windows.h> is
 * included here alone: its macros (CreateSemaphore, CreateEvent, ...)
 * would rename the Vulkan functions in loader.h's tables.
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L /* dlopen */
#endif

#include "vk/dynlib.h"

#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#ifdef _WIN32

void *jbi_dynlib_open(const char *name)
{
    /* The name in UTF-16; longer than any library path in practice. */
    wchar_t wide[1024];
    HMODULE lib, pinned;

    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, wide,
                            (int)(sizeof wide / sizeof wide[0])) == 0)
        return NULL;
    lib = LoadLibraryW(wide);
    if (lib == NULL)
        return NULL;
    /* Kept loaded until the process ends, as RTLD_NODELETE keeps it
       mapped: FreeLibrary then drops the reference alone. The module's
       handle is its base address, so it names the module. */
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            (LPCWSTR)(void *)lib, &pinned)) {
        FreeLibrary(lib);
        return NULL;
    }
    return (void *)lib;
}

jbi_dynlib_fn jbi_dynlib_symbol(void *lib, const char *name)
{
    FARPROC p = GetProcAddress((HMODULE)lib, name);
    jbi_dynlib_fn fn;

    _Static_assert(sizeof p == sizeof fn, "FARPROC and function pointers differ in size");
    memcpy(&fn, &p, sizeof fn);
    return fn;
}

void jbi_dynlib_close(void *lib)
{
    FreeLibrary((HMODULE)lib);
}

#else

void *jbi_dynlib_open(const char *name)
{
    return dlopen(name, RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
}

/* ISO C has no conversion between object and function pointers, so the
   bytes are copied (POSIX guarantees they are the same size for dlsym). */
jbi_dynlib_fn jbi_dynlib_symbol(void *lib, const char *name)
{
    void *p = dlsym(lib, name);
    jbi_dynlib_fn fn;

    _Static_assert(sizeof p == sizeof fn, "function and object pointers differ in size");
    memcpy(&fn, &p, sizeof fn);
    return fn;
}

void jbi_dynlib_close(void *lib)
{
    dlclose(lib);
}

#endif
