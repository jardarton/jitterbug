/*
 * A Vulkan "loader" for the tests (JB_VULKAN_LOADER, include/jitterbug_vk.h):
 * a shared library that opens the real loader (libvulkan.so.1) and passes
 * every call through to it, but for what the environment variable
 * JB_FAKE_VULKAN asks it to change in what the devices report:
 *   no-devices       vkEnumeratePhysicalDevices finds none
 *   no-int64         every device lacks shaderInt64 (vkGetPhysicalDeviceFeatures2)
 *   storage=BYTES    every device's maxStorageBufferRange is BYTES
 *                    (vkGetPhysicalDeviceProperties)
 * so that the Vulkan backend's checks of devices, features and limits can
 * be shown on a machine whose one device (lavapipe) has everything
 * (tests/api_backend.c). It is a test fixture: its writable state is its
 * own, and the programs using it make their contexts on one thread.
 */
#define _POSIX_C_SOURCE 200809L /* dlopen */

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

#include <vulkan/vulkan.h>

/* The real loader's entry point, and the functions changed. */
static PFN_vkGetInstanceProcAddr real_gipa;
static PFN_vkEnumeratePhysicalDevices real_enumerate;
static PFN_vkGetPhysicalDeviceFeatures2 real_features2;
static PFN_vkGetPhysicalDeviceProperties real_properties;

static const char *mode(void)
{
    const char *m = getenv("JB_FAKE_VULKAN");

    return m != NULL ? m : "";
}

static VKAPI_ATTR VkResult VKAPI_CALL fake_enumerate(VkInstance instance, uint32_t *count,
                                                     VkPhysicalDevice *devices)
{
    if (strcmp(mode(), "no-devices") == 0) {
        *count = 0;
        return VK_SUCCESS;
    }
    return real_enumerate(instance, count, devices);
}

static VKAPI_ATTR void VKAPI_CALL fake_features2(VkPhysicalDevice phys,
                                                 VkPhysicalDeviceFeatures2 *features)
{
    real_features2(phys, features);
    if (strcmp(mode(), "no-int64") == 0)
        features->features.shaderInt64 = VK_FALSE;
}

static VKAPI_ATTR void VKAPI_CALL fake_properties(VkPhysicalDevice phys,
                                                  VkPhysicalDeviceProperties *props)
{
    real_properties(phys, props);
    if (strncmp(mode(), "storage=", 8) == 0)
        props->limits.maxStorageBufferRange = (uint32_t)strtoul(mode() + 8, NULL, 10);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance,
                                                              const char *name);

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance,
                                                              const char *name)
{
    if (real_gipa == NULL) {
        void *lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
        void *sym = lib != NULL ? dlsym(lib, "vkGetInstanceProcAddr") : NULL;

        if (sym == NULL)
            return NULL;
        /* An object pointer to a function pointer: as bytes (POSIX makes
           them the same size for dlsym). */
        memcpy(&real_gipa, &sym, sizeof real_gipa);
    }
    if (strcmp(name, "vkGetInstanceProcAddr") == 0)
        return (PFN_vkVoidFunction)vkGetInstanceProcAddr;
    if (instance != VK_NULL_HANDLE && strcmp(name, "vkEnumeratePhysicalDevices") == 0) {
        real_enumerate = (PFN_vkEnumeratePhysicalDevices)real_gipa(instance, name);
        return (PFN_vkVoidFunction)fake_enumerate;
    }
    if (instance != VK_NULL_HANDLE && strcmp(name, "vkGetPhysicalDeviceFeatures2") == 0) {
        real_features2 = (PFN_vkGetPhysicalDeviceFeatures2)real_gipa(instance, name);
        return (PFN_vkVoidFunction)fake_features2;
    }
    if (instance != VK_NULL_HANDLE && strcmp(name, "vkGetPhysicalDeviceProperties") == 0) {
        real_properties = (PFN_vkGetPhysicalDeviceProperties)real_gipa(instance, name);
        return (PFN_vkVoidFunction)fake_properties;
    }
    return real_gipa(instance, name);
}
