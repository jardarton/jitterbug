/*
 * A shared library opened at run time (dynlib.h). <windows.h> is
 * included here alone: its macros (CreateSemaphore, CreateEvent, ...)
 * would rename the Vulkan functions in loader.h's tables.
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L /* dlopen */
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* RTLD_NODELETE, which <dlfcn.h> hides under _POSIX_C_SOURCE alone */
#endif

#include "vk/dynlib.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800 /* Windows 8, and 7 with KB2533623 */
#endif
#else
#include <dlfcn.h>
#endif

#ifdef _WIN32

/* UTF-16 paths up to Windows' longest (32767 units), with room for the
   \\?\UNC\ prefix: 64 KiB of stack, only while a context is made. */
enum { WIDE = 32768 + 8 };

/* lib pinned, kept loaded until the process ends as RTLD_NODELETE keeps
   it mapped: FreeLibrary then drops the reference alone. The module's
   handle is its base address, so it names the module. */
static void *pinned(HMODULE lib)
{
    HMODULE pin;

    if (lib == NULL)
        return NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            (LPCWSTR)(void *)lib, &pin)) {
        FreeLibrary(lib);
        return NULL;
    }
    return (void *)lib;
}

/* The library at wide (in buf, from buf + 8, so that a prefix fits before
   it), not pinned yet, or NULL: as named, then, for an absolute path too
   long for the plain functions (MAX_PATH), as a \\?\ path, which takes
   no / for \. */
static HMODULE load_wide(wchar_t *buf, DWORD flags)
{
    wchar_t *w = buf + 8, *from;
    size_t n = wcslen(w);
    HMODULE lib = LoadLibraryExW(w, NULL, flags);

    if (lib != NULL || n < MAX_PATH - 12)
        return lib;
    for (size_t i = 0; i < n; ++i)
        if (w[i] == L'/')
            w[i] = L'\\';
    if (((w[0] >= L'A' && w[0] <= L'Z') || (w[0] >= L'a' && w[0] <= L'z')) && w[1] == L':' &&
        w[2] == L'\\') {
        from = w - 4;
        memcpy(from, L"\\\\?\\", 4 * sizeof *from);
    } else if (w[0] == L'\\' && w[1] == L'\\' && w[2] != L'?' && w[2] != L'.') {
        from = w - 6; /* \\server\share as \\?\UNC\server\share */
        memcpy(from, L"\\\\?\\UNC", 7 * sizeof *from);
    } else {
        return NULL;
    }
    return LoadLibraryExW(from, NULL, flags);
}

static HMODULE load_utf8(const char *name)
{
    wchar_t buf[WIDE];

    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, buf + 8, WIDE - 8) == 0)
        return NULL;
    return load_wide(buf, 0);
}

void *jbi_dynlib_open(const char *name)
{
    return pinned(load_utf8(name));
}

/* lib pinned if accept takes it; else let go, never pinned. */
static void *accepted(HMODULE lib, const char *name, jbi_dynlib_accept accept, void *user)
{
    if (lib == NULL)
        return NULL;
    if (!accept(user, (void *)lib, name)) {
        FreeLibrary(lib);
        return NULL;
    }
    return pinned(lib);
}

void *jbi_dynlib_open_if(const char *name, jbi_dynlib_accept accept, void *user)
{
    return accepted(load_utf8(name), name, accept, user);
}

/* Whether module lib's file is in directory dir (n units, no trailing
   separator) itself, its case aside. */
static int module_in(HMODULE lib, const wchar_t *dir, UINT n)
{
    wchar_t file[MAX_PATH + 1];
    DWORD m = GetModuleFileNameW(lib, file, MAX_PATH + 1);

    if (m == 0 || m > MAX_PATH || m <= n + 1 || file[n] != L'\\' ||
        CompareStringOrdinal(file, (int)n, dir, (int)n, TRUE) != CSTR_EQUAL)
        return 0;
    for (DWORD i = n + 1; i < m; ++i)
        if (file[i] == L'\\' || file[i] == L'/')
            return 0;
    return 1;
}

/*
 * The file `name` in the system directory, by its full path
 * (GetSystemDirectoryW: System32, which a 32-bit process on 64-bit
 * Windows has redirected to SysWOW64 as for any of its loads), not by its
 * name alone, which would also take a module of that name already loaded
 * from anywhere (say one a program named by JB_VULKAN_LOADER first); and
 * kept only if the module loaded is that file (GetModuleFileNameW: in
 * System32, or for a 32-bit process SysWOW64), else let go. Not pinned
 * yet: NULL if it is not there.
 */
static HMODULE open_system(const char *name)
{
    wchar_t dir[MAX_PATH + 1], wow[MAX_PATH + 1], path[2 * MAX_PATH + 2];
    UINT n = GetSystemDirectoryW(dir, MAX_PATH + 1), nw = 0;
    HMODULE lib;

    if (n == 0 || n > MAX_PATH)
        return NULL;
    memcpy(path, dir, n * sizeof *path);
    path[n] = L'\\';
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, path + n + 1,
                            (int)(sizeof path / sizeof *path) - (int)n - 1) == 0)
        return NULL;
    lib = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (lib == NULL)
        return NULL;
    if (sizeof(void *) == 4)
        nw = GetSystemWow64DirectoryW(wow, MAX_PATH + 1);
    if (!module_in(lib, dir, n) && !(nw > 0 && nw <= MAX_PATH && module_in(lib, wow, nw))) {
        FreeLibrary(lib);
        return NULL;
    }
    return lib;
}

void *jbi_dynlib_open_system(const char *const *names, size_t n, jbi_dynlib_accept accept,
                             void *user)
{
    for (size_t i = 0; i < n; ++i) {
        void *lib = accepted(open_system(names[i]), names[i], accept, user);

        if (lib != NULL)
            return lib;
    }
    return NULL;
}

int jbi_dynlib_open_env(const char *var, void **lib)
{
    wchar_t wvar[64], buf[WIDE];
    DWORD n;

    *lib = NULL;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, var, -1, wvar, 64) == 0)
        return 0;
    n = GetEnvironmentVariableW(wvar, buf + 8, WIDE - 8);
    if (n == 0 || n >= WIDE - 8)
        return n != 0; /* unset or empty; or too long for any path */
    *lib = pinned(load_wide(buf, 0));
    return 1;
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

/* Opened without RTLD_NODELETE, so that one accept turns down is unloaded
   again when closed; one it takes is then made RTLD_NODELETE as
   jbi_dynlib_open's are, by opening it again, and the first reference
   dropped. Again with RTLD_NOLOAD, which only finds it loaded; but dyld
   (macOS 27) finds no library with it that was opened through a symbolic
   link (an install's libvulkan.dylib), so there by its name as before,
   which finds it loaded too: kept only if that is the same library. */
void *jbi_dynlib_open_if(const char *name, jbi_dynlib_accept accept, void *user)
{
    void *lib = dlopen(name, RTLD_NOW | RTLD_LOCAL), *kept;

    if (lib == NULL)
        return NULL;
    if (!accept(user, lib, name)) {
        dlclose(lib);
        return NULL;
    }
    kept = dlopen(name, RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE | RTLD_NOLOAD);
    if (kept == NULL)
        kept = dlopen(name, RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
    if (kept != NULL && kept != lib) {
        dlclose(kept);
        kept = NULL;
    }
    dlclose(lib);
    return kept;
}

#ifdef __APPLE__
/*
 * On macOS, by the places a library is installed, never by the name alone:
 * dyld (macOS 27) looks for a bare name in the current directory, the
 * program's LC_RPATHs and /usr/lib alone (and DYLD_LIBRARY_PATH and
 * DYLD_FALLBACK_LIBRARY_PATH where set), so it would take a library of
 * that name from whatever directory the program was started in and miss
 * every usual install. Directory by directory, every name in each before
 * the next directory, so that where a library is wins over what it is
 * called:
 *   1. @rpath: the LC_RPATHs of the program and of jitterbug_vk where
 *      shared, such as an app bundle's Contents/Frameworks (a library
 *      bundled with the program wins over any installed), and
 *      DYLD_LIBRARY_PATH, which dyld tries first for any path, as the
 *      Vulkan SDK's setup-env.sh sets it;
 *   2. /usr/local/lib: the LunarG Vulkan SDK's system install, and
 *      Homebrew on Intel;
 *   3. /opt/homebrew/lib: Homebrew on Apple silicon.
 */
void *jbi_dynlib_open_system(const char *const *names, size_t n, jbi_dynlib_accept accept,
                             void *user)
{
    /* Not static: a table of pointers would be relocated data, which the
       library keeps none of (tests/exports.cmake). */
    const char *const dirs[] = {"@rpath/", "/usr/local/lib/", "/opt/homebrew/lib/"};
    char path[256];

    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; ++i) {
        size_t d = strlen(dirs[i]);

        for (size_t k = 0; k < n; ++k) {
            size_t len = strlen(names[k]);
            void *lib;

            if (d + len >= sizeof path)
                continue;
            memcpy(path, dirs[i], d);
            memcpy(path + d, names[k], len + 1);
            lib = jbi_dynlib_open_if(path, accept, user);
            if (lib != NULL)
                return lib;
        }
    }
    return NULL;
}
#else
void *jbi_dynlib_open_system(const char *const *names, size_t n, jbi_dynlib_accept accept,
                             void *user)
{
    for (size_t i = 0; i < n; ++i) {
        void *lib = jbi_dynlib_open_if(names[i], accept, user);

        if (lib != NULL)
            return lib;
    }
    return NULL;
}
#endif

int jbi_dynlib_open_env(const char *var, void **lib)
{
    const char *name = getenv(var);

    *lib = NULL;
    if (name == NULL || name[0] == '\0')
        return 0;
    *lib = jbi_dynlib_open(name);
    return 1;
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
