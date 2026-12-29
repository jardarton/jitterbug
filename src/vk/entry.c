/*
 * The Vulkan backend's public entry point, jb_vulkan (include/jitterbug_vk.h),
 * and its internal form with options (vk.h, jbi_vk_request).
 */
#include <jitterbug_vk.h>

#include "core/config.h"
#include "vk/vk.h"

void jbi_vk_request(jb_backend_request *req, const jbi_vk_options *opt)
{
    jbi_vk_options o;
    jbi_create_status status;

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
        if (req->backend_options != NULL) {
            const jb_vulkan_options *pub = (const jb_vulkan_options *)req->backend_options;

            if (pub->pipeline_cache == NULL && pub->pipeline_cache_size > 0) {
                if (req->config != NULL && req->config->log != NULL)
                    req->config->log(req->config->log_user,
                                     "jitterbug: jb_vulkan_options.pipeline_cache is NULL with "
                                     "nonzero pipeline_cache_size");
                req->status = JBI_CREATE_UNSUPPORTED;
                return;
            }
            o.pipeline_cache = pub->pipeline_cache;
            o.pipeline_cache_size = pub->pipeline_cache_size;
        }
    }
    /* o.loader NULL: JB_VULKAN_LOADER, read where the loader is opened
       (loader.c, in UTF-16 on Windows), or the platform's. */
    req->backend = jbi_vk_factory(req->config, &o, &req->scale, &status);
    if (req->backend != NULL && req->status == -(int)sizeof *req)
        req->frame_view = jbi_vk_frame_view;
    req->status = status;
}

void JB_CALL jb_vulkan(jb_backend_request *request)
{
    jbi_vk_request(request, NULL);
}
