/*
 * jb-view's few calls beyond C99 (cli.h): whether two output paths name one
 * file, and stdout set up so that its failures are reported (no CR before
 * LF on Windows; a closed pipe an error, not a signal). POSIX where there
 * is one, Windows' own calls on Windows.
 */
#if !defined(_WIN32)
#define _XOPEN_SOURCE 700 /* POSIX.1-2008 with realpath, which musl keeps under X/Open */
#endif

#include "cli.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <errno.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

void jv_platform_init(void)
{
#ifdef _WIN32
    /* The report's bytes as on every other system: no CR before each LF. */
    _setmode(_fileno(stdout), _O_BINARY);
#elif defined(SIGPIPE) && !defined(__EMSCRIPTEN__)
    /* A reader that went away: writes fail with EPIPE, which the verbs
       report (status 1), rather than the signal ending the process. */
    signal(SIGPIPE, SIG_IGN);
#endif
}

FILE *jv_create_new(const char *path, int *taken)
{
    FILE *f = NULL;
#ifdef _WIN32
    int fd = _open(path, _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
    /* O_EXCL: nothing there, not even a symbolic link to nothing. */
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
#endif

    *taken = fd < 0 && errno == EEXIST;
    if (fd < 0)
        return NULL;
#ifdef _WIN32
    f = _fdopen(fd, "wb");
    if (f == NULL)
        _close(fd);
#else
    f = fdopen(fd, "wb");
    if (f == NULL)
        close(fd);
#endif
    if (f == NULL)
        remove(path);
    return f;
}

int jv_path_taken(const char *path)
{
#ifdef _WIN32
    return _access(path, 0) == 0;
#else
    struct stat st;

    /* lstat: a symbolic link is there even when what it names is not. */
    return lstat(path, &st) == 0;
#endif
}

#ifdef _WIN32

int jv_same_file(const char *a, const char *b)
{
    char fa[_MAX_PATH], fb[_MAX_PATH];

    /* The full paths, compared without regard to case. Links (symbolic or
       hard) are not followed: two names for one file through a link are
       not caught. */
    if (_fullpath(fa, a, sizeof fa) == NULL || _fullpath(fb, b, sizeof fb) == NULL)
        return strcmp(a, b) == 0;
    return _stricmp(fa, fb) == 0;
}

#else

/* Where path leads: symbolic links followed (up to 16), and the directory
   resolved with the file name after it, so that a file not made yet (or a
   link to one) still has its name. 1, or 0 when it cannot be worked out
   (a directory that does not exist). */
static int destination(const char *path, char *out)
{
    char cur[PATH_MAX], dir[PATH_MAX], real[PATH_MAX];
    int depth;

    if (strlen(path) >= sizeof cur)
        return 0;
    strcpy(cur, path);
    for (depth = 0; depth < 16; ++depth) {
        struct stat st;
        char target[PATH_MAX];
        const char *name;
        char *slash;
        ssize_t n;

        if (lstat(cur, &st) != 0 || !S_ISLNK(st.st_mode))
            break;
        n = readlink(cur, target, sizeof target - 1);
        if (n < 0)
            break;
        target[n] = '\0';
        if (target[0] == '/') {
            strcpy(cur, target);
            continue;
        }
        /* relative to the link's own directory */
        slash = strrchr(cur, '/');
        name = target;
        if (slash != NULL) {
            size_t len = (size_t)(slash - cur) + 1;

            if (len + strlen(name) >= sizeof cur)
                return 0;
            memmove(cur + len, name, strlen(name) + 1);
        } else {
            strcpy(cur, name);
        }
    }
    /* the directory resolved, the name kept */
    {
        char *slash = strrchr(cur, '/');
        const char *name = slash ? slash + 1 : cur;

        if (slash == cur) {
            strcpy(dir, "/");
        } else if (slash != NULL) {
            memcpy(dir, cur, (size_t)(slash - cur));
            dir[slash - cur] = '\0';
        } else {
            strcpy(dir, ".");
        }
        if (realpath(dir, real) == NULL)
            return 0;
        if (strlen(real) + 1 + strlen(name) >= PATH_MAX)
            return 0;
        {
            size_t n = strlen(real);

            memcpy(out, real, n);
            if (strcmp(real, "/") != 0)
                out[n++] = '/';
            strcpy(out + n, name);
        }
    }
    return 1;
}

int jv_same_file(const char *a, const char *b)
{
    char da[PATH_MAX], db[PATH_MAX];
    struct stat sa, sb;

    /* Files that are there: one file whatever the names (hard links). */
    if (stat(a, &sa) == 0 && stat(b, &sb) == 0)
        return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
    if (!destination(a, da) || !destination(b, db))
        return strcmp(a, b) == 0;
    return strcmp(da, db) == 0;
}

#endif
