/*
 * The Vulkan devices through the public API (include/jitterbug_vk.h):
 * jb_vulkan_devices (jbi_vk_list with options: vk.h) and
 * jb_vulkan_context_device, both from what loader.c's survey of the
 * devices describes (loader.h, jbi_vk_desc). A file of its own: it calls
 * the core's public jb_backend and jb_version, which the tests linking
 * the backend's internals alone (jb_vk_internal) do not have.
 */
#include <jitterbug_vk.h>

#include <limits.h>
#include <string.h>

#include "core/context.h"
#include "vk/vk_state.h"

_Static_assert((int)JB_VULKAN_TYPE_OTHER == (int)VK_PHYSICAL_DEVICE_TYPE_OTHER &&
                   (int)JB_VULKAN_TYPE_INTEGRATED == (int)VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU &&
                   (int)JB_VULKAN_TYPE_DISCRETE == (int)VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU &&
                   (int)JB_VULKAN_TYPE_VIRTUAL == (int)VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU &&
                   (int)JB_VULKAN_TYPE_CPU == (int)VK_PHYSICAL_DEVICE_TYPE_CPU,
               "JB_VULKAN_TYPE_* are VkPhysicalDeviceType's numbers");
_Static_assert(sizeof((jb_vulkan_device *)0)->name == VK_MAX_PHYSICAL_DEVICE_NAME_SIZE &&
                   sizeof((jb_vulkan_device *)0)->id == JBI_VK_ID_CHARS + 1,
               "jb_vulkan_device holds a device's name and id");

/* A device as the public API gives it; preferred is the caller's. */
static void to_public(const jbi_vk_desc *desc, int preferred, jb_vulkan_device *out)
{
    memset(out, 0, sizeof *out);
    memcpy(out->name, desc->props.deviceName, sizeof out->name);
    out->name[sizeof out->name - 1] = '\0';
    memcpy(out->id, desc->id, sizeof out->id);
    out->index = (int)desc->index;
    out->type = desc->props.deviceType <= VK_PHYSICAL_DEVICE_TYPE_CPU ? (int)desc->props.deviceType
                                                                      : JB_VULKAN_TYPE_OTHER;
    out->vendor_id = desc->props.vendorID;
    out->device_id = desc->props.deviceID;
    out->usable = desc->why == NULL;
    out->unusable = desc->why != NULL ? desc->why : "";
    out->max_scale = out->usable ? jbi_vk_max_scale(&desc->props.limits) : 0;
    out->preferred = preferred;
}

typedef struct {
    jb_vulkan_device *out;
    int capacity;
} device_list;

static void list_one(void *user, const jbi_vk_desc *desc)
{
    device_list *l = user;

    if (desc->index < (uint32_t)l->capacity)
        to_public(desc, 0, &l->out[desc->index]);
}

int jbi_vk_list(const jbi_vk_options *opt, jb_vulkan_device *devices, int capacity,
                jb_result *result)
{
    /* The C library's memory (jitterbug_vk.h): there is no configuration. */
    const jbi_allocator libc = {0};
    jb_result dummy;
    device_list l;
    uint32_t n = 0;
    int preferred = -1, r;

    if (result == NULL)
        result = &dummy;
    if (capacity < 0 || (devices == NULL && capacity > 0)) {
        *result = JB_ERROR_INVALID_ARGUMENT;
        return 0;
    }
    l.out = devices;
    l.capacity = capacity;
    r = jbi_vk_devices(opt, &libc, list_one, &l, &n, &preferred);
    if (r != JBI_VK_OK) {
        *result = r == JBI_VK_NO_MEMORY ? JB_ERROR_OUT_OF_MEMORY : JB_ERROR_UNSUPPORTED;
        return 0;
    }
    if (preferred >= 0 && preferred < capacity)
        devices[preferred].preferred = 1;
    *result = JB_OK;
    return n > (uint32_t)INT_MAX ? INT_MAX : (int)n;
}

int JB_CALL jb_vulkan_devices(jb_vulkan_device *devices, int capacity, jb_result *result)
{
    return jbi_vk_list(NULL, devices, capacity, result);
}

/*
 * A context is told to be on this library's backend without reading
 * another release's structs: first the core's release, which must be
 * this one's (jb_version: the core this library is linked with, which
 * must be the one that made the context, jitterbug_vk.h), for only then
 * is jb_context laid out as core/context.h says and jb_backend of this
 * release; then jb_backend; then the backend's destroy, which is this
 * library's own only in a backend this library made (jbi_vk_from).
 */
jb_result JB_CALL jb_vulkan_context_device(const jb_context *jb, jb_vulkan_device *device)
{
    jbi_vk_desc desc;
    jbi_vk *v;

    if (device == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    if (jb == NULL || jb_version() != JB_VERSION || jb_backend(jb) != JB_BACKEND_VULKAN)
        return JB_ERROR_UNSUPPORTED;
    v = jbi_vk_from(jb->backend);
    if (v == NULL)
        return JB_ERROR_UNSUPPORTED;
    /* What choose_device kept (loader.c): no Vulkan call, so a failed
       device answers too. */
    memset(&desc, 0, sizeof desc);
    desc.phys = v->dev.phys;
    desc.props = v->dev.props;
    memcpy(desc.id, v->dev.id, sizeof desc.id);
    desc.index = v->dev.index;
    desc.family = v->dev.family;
    desc.why = NULL;
    to_public(&desc, v->dev.preferred, device);
    return JB_OK;
}

jb_result JB_CALL jb_vulkan_pipeline_cache(const jb_context *jb, void *data, size_t *size)
{
    jbi_vk *v;
    VkResult r;

    if (size == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    if (jb == NULL || jb_version() != JB_VERSION || jb_backend(jb) != JB_BACKEND_VULKAN) {
        *size = 0;
        return JB_ERROR_UNSUPPORTED;
    }
    v = jbi_vk_from(jb->backend);
    if (v == NULL || v->pipe_cache == VK_NULL_HANDLE) {
        *size = 0;
        return JB_ERROR_UNSUPPORTED;
    }
    if (v->failed) {
        *size = 0;
        return JB_ERROR_DEVICE_LOST;
    }
    if (data != NULL) {
        size_t need = 0;

        /* Query size first: MoltenVK computes its serialised size during the
           NULL-data query and resets it whenever pipelines are added. */
        r = v->dev.vk.GetPipelineCacheData(v->dev.device, v->pipe_cache, &need, NULL);
        if (r != VK_SUCCESS) {
            *size = 0;
            if (r == VK_ERROR_OUT_OF_HOST_MEMORY || r == VK_ERROR_OUT_OF_DEVICE_MEMORY)
                return JB_ERROR_OUT_OF_MEMORY;
            if (r == VK_ERROR_DEVICE_LOST)
                return JB_ERROR_DEVICE_LOST;
            return JB_ERROR_UNSUPPORTED;
        }
        if (*size < need) {
            *size = need;
            return JB_ERROR_OUT_OF_MEMORY;
        }
        if (need == 0) {
            *size = 0;
            return JB_OK;
        }
    }
    r = v->dev.vk.GetPipelineCacheData(v->dev.device, v->pipe_cache, size, data);
    if (r == VK_SUCCESS)
        return JB_OK;
    if (r == VK_INCOMPLETE || r == VK_ERROR_OUT_OF_HOST_MEMORY ||
        r == VK_ERROR_OUT_OF_DEVICE_MEMORY)
        return JB_ERROR_OUT_OF_MEMORY;
    if (r == VK_ERROR_DEVICE_LOST)
        return JB_ERROR_DEVICE_LOST;
    return JB_ERROR_UNSUPPORTED;
}
