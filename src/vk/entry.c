/*
 * The Vulkan backend's public entry point, jb_vulkan (include/jitterbug_vk.h),
 * and its internal form with options (vk.h, jbi_vk_request).
 */
#include <stdlib.h>

#include <jitterbug_vk.h>

#include "core/config.h"
#include "vk/vk.h"

void jbi_vk_request(jb_backend_request *req, const jbi_vk_options *opt)
{
    jbi_vk_options o;
    jbi_create_status status;
    const char *loader;

    if (req == NULL)
        return;
    /* The members every release shares (core/config.h): another release's
       request is refused before anything else in it is read. */
    req->backend_version = JB_VERSION;
    if (req->version != JB_VERSION) {
        req->status = JBI_CREATE_UNSUPPORTED;
        return;
    }
    if (opt != NULL) {
        o = *opt;
    } else {
        jbi_vk_options none = {0};

        o = none;
    }
    loader = getenv("JB_VULKAN_LOADER");
    if (o.loader == NULL && loader != NULL && loader[0] != '\0')
        o.loader = loader;
    req->backend = jbi_vk_factory(req->config, &o, &req->scale, &status);
    req->status = status;
}

void jb_vulkan(jb_backend_request *request)
{
    jbi_vk_request(request, NULL);
}
