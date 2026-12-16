/*
 * A Vulkan instance and a device with what the Vulkan backend needs
 * (src/vk/loader.c): Vulkan 1.2, a compute queue, and shaderInt64 and
 * timelineSemaphore enabled, with no display. ctest points the loader at
 * Mesa's software driver (JB_LAVAPIPE_ICD), so this runs without a GPU, or
 * with JB_VK_TEST_DEVICE at the device JB_VULKAN_DEVICE names (as the
 * backend reads it, src/vk/loader.c: an index if all digits, else part of
 * the name). It tests the machine, not jitterbug: the Vulkan backend's
 * tests (vk_backend, vk_wide) need exactly this to work in the sandbox
 * that `nix flake check` builds in, and this says plainly when it does not.
 * As the backend does, it asks for portability drivers (MoltenVK on macOS)
 * where the loader has VK_KHR_portability_enumeration, and enables
 * VK_KHR_portability_subset on a device that has it.
 */
#include <vulkan/vulkan.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DEVICES 8
#define MAX_FAMILIES 16
#define MAX_EXTENSIONS 512

/* Whether the instance (phys NULL) or the device lists the extension. */
static int has_extension(VkPhysicalDevice phys, const char *name)
{
    static VkExtensionProperties ext[MAX_EXTENSIONS];
    uint32_t n = MAX_EXTENSIONS;
    VkResult r = phys == VK_NULL_HANDLE ? vkEnumerateInstanceExtensionProperties(NULL, &n, ext)
                                        : vkEnumerateDeviceExtensionProperties(phys, NULL, &n, ext);

    if (r != VK_SUCCESS && r != VK_INCOMPLETE)
        return 0;
    for (uint32_t i = 0; i < n; ++i)
        if (strcmp(ext[i].extensionName, name) == 0)
            return 1;
    return 0;
}

int main(void)
{
    VkApplicationInfo app = {0};
    VkInstanceCreateInfo instance_info = {0};
    VkInstance instance;
    VkPhysicalDevice devices[MAX_DEVICES];
    VkPhysicalDeviceProperties props;
    VkPhysicalDeviceVulkan12Features f12 = {0};
    VkPhysicalDeviceFeatures2 features = {0};
    VkQueueFamilyProperties families[MAX_FAMILIES];
    VkDeviceQueueCreateInfo queue_info = {0};
    VkDeviceCreateInfo device_info = {0};
    VkDevice device;
    VkPhysicalDevice chosen = VK_NULL_HANDLE;
    const char *named = getenv("JB_VULKAN_DEVICE");
    uint32_t device_count = MAX_DEVICES, family_count = MAX_FAMILIES, family, version = 0;
    const float priority = 1.0f;
    const char *portability_enumeration = "VK_KHR_portability_enumeration";
    const char *portability_subset = "VK_KHR_portability_subset";
    VkResult r;

    if (vkEnumerateInstanceVersion(&version) != VK_SUCCESS || version < VK_API_VERSION_1_2) {
        printf("FAIL: the Vulkan loader is older than 1.2\n");
        return 1;
    }
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "jitterbug vk_smoke";
    app.apiVersion = VK_API_VERSION_1_2;
    instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instance_info.pApplicationInfo = &app;
    if (has_extension(VK_NULL_HANDLE, portability_enumeration)) {
        instance_info.flags = 0x00000001; /* VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR */
        instance_info.enabledExtensionCount = 1;
        instance_info.ppEnabledExtensionNames = &portability_enumeration;
    }
    r = vkCreateInstance(&instance_info, NULL, &instance);
    if (r != VK_SUCCESS) {
        printf("FAIL: vkCreateInstance returned %d\n", (int)r);
        return 1;
    }

    r = vkEnumeratePhysicalDevices(instance, &device_count, devices);
    if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || device_count == 0) {
        printf("FAIL: no Vulkan device (result %d, VK_DRIVER_FILES=%s)\n", (int)r,
               getenv("VK_DRIVER_FILES") ? getenv("VK_DRIVER_FILES") : "unset");
        return 1;
    }
    if (named != NULL && *named != '\0') {
        size_t digits = strspn(named, "0123456789");

        for (uint32_t i = 0; i < device_count && chosen == VK_NULL_HANDLE; ++i) {
            vkGetPhysicalDeviceProperties(devices[i], &props);
            if (named[digits] == '\0' ? strtoul(named, NULL, 10) == i
                                        : strstr(props.deviceName, named) != NULL)
                chosen = devices[i];
        }
        if (chosen == VK_NULL_HANDLE) {
            printf("FAIL: no Vulkan device matches JB_VULKAN_DEVICE=%s\n", named);
            return 1;
        }
    } else {
        chosen = devices[0];
    }
    vkGetPhysicalDeviceProperties(chosen, &props);
    if (props.apiVersion < VK_API_VERSION_1_2) {
        printf("FAIL: %s is older than Vulkan 1.2\n", props.deviceName);
        return 1;
    }
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features.pNext = &f12;
    vkGetPhysicalDeviceFeatures2(chosen, &features);
    if (!features.features.shaderInt64 || !f12.timelineSemaphore) {
        printf("FAIL: %s lacks shaderInt64 or timelineSemaphore\n", props.deviceName);
        return 1;
    }

    vkGetPhysicalDeviceQueueFamilyProperties(chosen, &family_count, families);
    for (family = 0; family < family_count; family++)
        if (families[family].queueFlags & VK_QUEUE_COMPUTE_BIT)
            break;
    if (family == family_count) {
        printf("FAIL: %s has no compute queue\n", props.deviceName);
        return 1;
    }

    /* Only the two features the backend enables. */
    {
        VkPhysicalDeviceVulkan12Features want = {0};

        want.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        want.timelineSemaphore = VK_TRUE;
        features.features = (VkPhysicalDeviceFeatures){0};
        features.features.shaderInt64 = VK_TRUE;
        features.pNext = &want;
        queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queue_info.queueFamilyIndex = family;
        queue_info.queueCount = 1;
        queue_info.pQueuePriorities = &priority;
        device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        device_info.pNext = &features;
        device_info.queueCreateInfoCount = 1;
        device_info.pQueueCreateInfos = &queue_info;
        if (has_extension(chosen, portability_subset)) {
            device_info.enabledExtensionCount = 1;
            device_info.ppEnabledExtensionNames = &portability_subset;
        }
        r = vkCreateDevice(chosen, &device_info, NULL, &device);
    }
    if (r != VK_SUCCESS) {
        printf("FAIL: vkCreateDevice returned %d on %s\n", (int)r, props.deviceName);
        return 1;
    }

    printf("ok: %s, Vulkan %u.%u.%u, compute queue family %u\n", props.deviceName,
           VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion),
           VK_VERSION_PATCH(props.apiVersion), family);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
