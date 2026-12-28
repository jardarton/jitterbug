/*
 * jitterbug_vk where there is no Vulkan to open: the WebAssembly build
 * (CMakeLists.txt, JB_VULKAN_STUB). The same header, target, install and
 * exports as the Vulkan backend's library, so that a program links
 * jitterbug::vulkan on every platform and relies on
 * jb_config.backend_fallback: jb_vulkan always fails with
 * JB_ERROR_UNSUPPORTED (saying so to the log), jb_vulkan_devices finds no
 * Vulkan, and no context is on it.
 */
#include <jitterbug_vk.h>

#include <stddef.h>

#include "core/config.h"

void JB_CALL jb_vulkan(jb_backend_request *request)
{
    const jbi_config *cfg;

    if (request == NULL)
        return;
    /* The handshake as the real entry point makes it (entry.c): another
       release's request is refused before anything after the shared
       members is read. */
    request->backend_version = JB_VERSION;
    request->status = JBI_CREATE_UNSUPPORTED;
    if (request->version != JB_VERSION)
        return;
    cfg = request->config;
    if (cfg != NULL && cfg->log != NULL)
        cfg->log(cfg->log_user, "jitterbug: no Vulkan in a WebAssembly build (jitterbug_vk is a "
                                "stub there)");
    request->backend = NULL;
}

int JB_CALL jb_vulkan_devices(jb_vulkan_device *devices, int capacity, jb_result *result)
{
    if (result != NULL)
        *result = capacity < 0 || (devices == NULL && capacity > 0) ? JB_ERROR_INVALID_ARGUMENT
                                                                    : JB_ERROR_UNSUPPORTED;
    return 0;
}

jb_result JB_CALL jb_vulkan_context_device(const jb_context *jb, jb_vulkan_device *device)
{
    (void)jb;
    return device == NULL ? JB_ERROR_INVALID_ARGUMENT : JB_ERROR_UNSUPPORTED;
}

jb_result JB_CALL jb_vulkan_pipeline_cache(const jb_context *jb, void *data, size_t *size)
{
    (void)jb;
    (void)data;
    if (size == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    *size = 0;
    return JB_ERROR_UNSUPPORTED;
}
