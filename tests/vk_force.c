/*
 * jb_create on the Vulkan backend, for programs written against the public
 * API alone (the stored-hash scenes, the examples' headless runners), so
 * that they run on Vulkan unchanged. Linked with -Wl,--wrap=jb_create (the
 * jb_vk_force library, tests/CMakeLists.txt): every call of jb_create in
 * the program comes here. Apple's ld has no --wrap: there the
 * __wrap_ functions below are compiled as jb_create and jb_destroy
 * themselves, and the __real_ ones are the library's from a renamed copy
 * of its source (vk_force_real.c).
 *
 * Every context, at any scale, is made on Vulkan through the public API, as
 * a program asks for it: the program's configuration with jb_config.backend
 * jb_vulkan (include/jitterbug_vk.h) and no fallback, given to the real
 * jb_create, so if Vulkan cannot be had, jb_create fails with its reason.
 * A context made is checked to be on Vulkan by jb_backend (a context on any
 * other backend ends the process: "jb_vk_force: a context not on Vulkan",
 * exit status 1), and counted. At exit the count is printed; a program that
 * made none prints "jb_vk_force: no context on Vulkan", which the tests
 * registered with this library fail on. A context set to another scale
 * (jb_set_scale) stays on Vulkan.
 *
 * jb_destroy is wrapped too (-Wl,--wrap=jb_destroy): the primitives a
 * context on Vulkan did not draw because the backend does not support them
 * yet (jbi_vk_unsupported_draws) are counted when it goes, and at exit
 * for every one still live (a program may return without destroying its
 * contexts). A nonzero count prints "jb_vk_force: N primitives not drawn
 * on Vulkan" and makes the process exit with status 1 however it ended
 * (and the tests fail on the line too): a run that left primitives
 * undrawn must not pass because its hashes happened to match.
 *
 * With JB_VK_FORCE_PHANTOM set to 1 the contexts on Vulkan count every
 * rectangle among the primitives not drawn (jbi_vk_options.phantom_rects),
 * though they draw it, so that the guard above can be shown to fail a run
 * (vk_force_undrawn.c): the backend itself leaves nothing undrawn. That
 * option is the tests' own, so those contexts are made with an entry point
 * of this file's instead of jb_vulkan: jb_vulkan's internal form with the
 * option (src/vk/vk.h, jbi_vk_request), through jb_create all the same.
 *
 * The count of primitives not drawn is the backend's internals (vk.h),
 * which the static libraries hold: this is for static builds only.
 *
 * The counters are the program's own (no context's state): contexts are
 * created and destroyed on one thread in every program this is linked
 * into.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <jitterbug.h>
#include <jitterbug_vk.h>

#include "core/context.h"
#include "vk/vk.h"

jb_context *__real_jb_create(const jb_config *config, jb_result *result);
jb_context *__wrap_jb_create(const jb_config *config, jb_result *result);
void __real_jb_destroy(jb_context *jb);
void __wrap_jb_destroy(jb_context *jb);

static unsigned long on_vk;
static long undrawn;
/* The contexts on Vulkan not destroyed yet. */
static jb_context **live;
static size_t nlive, cap_live;
static jbi_vk_shared *shared_vk;
static int shared_vk_tried;

static jbi_vk_shared *get_shared_vk(void)
{
    if (!shared_vk_tried) {
        shared_vk_tried = 1;
        /* Intentionally kept alive in shared_vk until process exit: Khronos'
           validation layer destroys its static state before atexit handlers
           run and forbids Vulkan calls inside atexit(). */
        shared_vk = jbi_vk_shared_create(NULL, NULL, NULL, NULL);
    }
    return shared_vk;
}

static long undrawn_of(jb_context *jb)
{
    jbi_vk *v = jbi_vk_from(jbi_context_backend(jb));

    return v != NULL ? jbi_vk_unsupported_draws(v) : 0;
}

static void report(void)
{
    for (size_t i = 0; i < nlive; ++i)
        undrawn += undrawn_of(live[i]);
    if (on_vk == 0)
        printf("jb_vk_force: no context on Vulkan\n");
    else
        printf("jb_vk_force: %lu context%s on Vulkan\n", on_vk, on_vk == 1 ? "" : "s");
    if (undrawn != 0)
        printf("jb_vk_force: %ld primitive%s not drawn on Vulkan\n", undrawn,
               undrawn == 1 ? "" : "s");
    fflush(stdout);
    if (undrawn != 0) {
        fflush(stderr);
        _exit(1);
    }
}

/* At start, so that the counts are printed even when nothing is made. */
__attribute__((constructor)) static void report_at_exit(void)
{
    atexit(report);
}

/* jb_vulkan sharing the process's Vulkan device and pipelines. */
static void shared_vulkan(jb_backend_request *request)
{
    jbi_vk_options opt;

    memset(&opt, 0, sizeof opt);
    opt.shared = get_shared_vk();
    jbi_vk_request(request, &opt);
}

/* jb_vulkan with every rectangle counted as not drawn. */
static void phantom_vulkan(jb_backend_request *request)
{
    jbi_vk_options phantom;

    memset(&phantom, 0, sizeof phantom);
    phantom.phantom_rects = 1;
    phantom.shared = get_shared_vk();
    jbi_vk_request(request, &phantom);
}

jb_context *__wrap_jb_create(const jb_config *config, jb_result *result)
{
    const char *e = getenv("JB_VK_FORCE_PHANTOM");
    jb_config c;
    jb_context *jb;

    if (config != NULL)
        c = *config;
    else
        memset(&c, 0, sizeof c); /* jb_create's defaults */
    if (e != NULL && strcmp(e, "1") == 0)
        c.backend = phantom_vulkan;
    else if (c.backend_device != NULL && c.backend_device[0] != '\0')
        c.backend = jb_vulkan;
    else
        c.backend = shared_vulkan;
    c.backend_fallback = 0;
    jb = __real_jb_create(&c, result);
    if (jb != NULL && jb_backend(jb) != JB_BACKEND_VULKAN) {
        printf("jb_vk_force: a context not on Vulkan (%s)\n", jb_backend_name(jb));
        fflush(stdout);
        _exit(1);
    }
    if (jb != NULL) {
        ++on_vk;
        if (nlive == cap_live) {
            size_t cap = cap_live != 0 ? 2 * cap_live : 16;
            jb_context **grown = realloc(live, cap * sizeof *live);

            if (grown == NULL) {
                printf("jb_vk_force: out of memory\n");
                fflush(stdout);
                _exit(2);
            }
            live = grown;
            cap_live = cap;
        }
        live[nlive++] = jb;
    }
    return jb;
}

void __wrap_jb_destroy(jb_context *jb)
{
    for (size_t i = 0; i < nlive; ++i)
        if (live[i] == jb) {
            undrawn += undrawn_of(jb);
            live[i] = live[--nlive];
            break;
        }
    __real_jb_destroy(jb);
}
