/*
 * jb-bench's backend choice (bench.c, --backend): the workloads call
 * jb_create (the first-light one is tests/console_scene/scene.c, written
 * against <jitterbug.h> alone), which this build wraps (-Wl,--wrap=
 * jb_create, tools/jb-bench/CMakeLists.txt) so that with --backend vk
 * every context is made on the Vulkan backend (src/vk/vk.h) through the
 * context's backend factory (src/api/api.h, jbi_api_create with
 * jbi_vk_factory), as tests/vk_force.c does for the tests: no fallback to
 * software, so a run that cannot have Vulkan fails with its reason. The
 * device is the backend's choice, or JB_VULKAN_DEVICE's (src/vk/vk.h).
 *
 * Built only where jitterbug_vk is (and the library is static, whose
 * internals the factory needs); bench.c knows by JB_BENCH_VK.
 */
#include <stddef.h>

#include <jitterbug.h>

#include "api/api.h"
#include "core/context.h"
#include "vk/vk.h"

#include "backend.h"

jb_context *__real_jb_create(const jb_config *config, jb_result *result);
jb_context *__wrap_jb_create(const jb_config *config, jb_result *result);

/* The tool's own choice, set once by main before any context. */
static int on_vk;

void jb_bench_use_vk(int vk)
{
    on_vk = vk;
}

jb_context *__wrap_jb_create(const jb_config *config, jb_result *result)
{
    if (!on_vk)
        return __real_jb_create(config, result);
    return jbi_api_create(config, jbi_vk_factory, NULL, result);
}

const char *jb_bench_device(jb_context *jb)
{
    jbi_vk *v = jbi_vk_from(jbi_context_backend(jb));

    return v != NULL ? jbi_vk_device_name(v) : NULL;
}

long jb_bench_undrawn(jb_context *jb)
{
    jbi_vk *v = jbi_vk_from(jbi_context_backend(jb));

    return v != NULL ? jbi_vk_unsupported_draws(v) : 0;
}
