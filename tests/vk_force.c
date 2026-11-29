/*
 * jb_create on the Vulkan backend, for programs written against the public
 * API alone (the stored-hash scenes, the examples' headless runners), so
 * that they run on Vulkan unchanged. Linked with -Wl,--wrap=jb_create (the
 * jb_vk_force library, tests/CMakeLists.txt): every call of jb_create in
 * the program comes here.
 *
 * A context at 1x (scale 0 or 1) is made on Vulkan through the backend
 * factory (src/api/api.h, jbi_api_create with jbi_vk_factory), never
 * falling back: if Vulkan cannot be had, jb_create fails with its reason.
 * One above 1x, whose primitives' scaled pass the Vulkan backend does not
 * draw yet, is made on the software backend by the real jb_create, and
 * counted. At exit the counts are printed; a program that made none on
 * Vulkan, or none at all, prints "jb_vk_force: no context on Vulkan",
 * which the tests registered with this library fail on. A context made at
 * 1x and then set above it (jb_set_scale) stays on Vulkan, which does not
 * draw primitives' scaled pass yet: its frames then differ from the stored
 * hashes, and the test fails.
 *
 * jb_destroy is wrapped too (-Wl,--wrap=jb_destroy): before a context on
 * Vulkan goes, the primitives it did not draw because the backend does not
 * support them yet (jbi_vk_unsupported_draws) are counted, and at exit a
 * nonzero count prints "jb_vk_force: N primitives not drawn on Vulkan",
 * which the tests fail on too: a run that left primitives undrawn must not
 * pass because its hashes happened to match.
 *
 * The counters are the program's own (no context's state): contexts are
 * created and destroyed on one thread in every program this is linked
 * into.
 */
#include <stdio.h>
#include <stdlib.h>

#include <jitterbug.h>

#include "api/api.h"
#include "core/context.h"
#include "vk/vk.h"

jb_context *__real_jb_create(const jb_config *config, jb_result *result);
jb_context *__wrap_jb_create(const jb_config *config, jb_result *result);
void __real_jb_destroy(jb_context *jb);
void __wrap_jb_destroy(jb_context *jb);

static unsigned long on_vk, on_soft;
static long undrawn;

static void report(void)
{
    if (on_vk == 0)
        printf("jb_vk_force: no context on Vulkan\n");
    else
        printf("jb_vk_force: %lu contexts at 1x on Vulkan, %lu above 1x on soft\n", on_vk,
               on_soft);
    if (undrawn != 0)
        printf("jb_vk_force: %ld primitive%s not drawn on Vulkan\n", undrawn,
               undrawn == 1 ? "" : "s");
    fflush(stdout);
}

/* At start, so that the counts are printed even when nothing is made. */
__attribute__((constructor)) static void report_at_exit(void)
{
    atexit(report);
}

jb_context *__wrap_jb_create(const jb_config *config, jb_result *result)
{
    if (config != NULL && config->scale > 1) {
        ++on_soft;
        return __real_jb_create(config, result);
    }
    ++on_vk;
    return jbi_api_create(config, jbi_vk_factory, NULL, result);
}

void __wrap_jb_destroy(jb_context *jb)
{
    jbi_vk *v = jb != NULL ? jbi_vk_from(jbi_context_backend(jb)) : NULL;

    if (v != NULL)
        undrawn += jbi_vk_unsupported_draws(v);
    __real_jb_destroy(jb);
}
