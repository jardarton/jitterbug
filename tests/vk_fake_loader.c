/*
 * A Vulkan "loader" for the tests (JB_VULKAN_LOADER, include/jitterbug_vk.h):
 * a shared library that opens the real loader (libvulkan.so.1; on macOS
 * libvulkan.1.dylib) and passes every call through to it, but for what the
 * environment asks it to change in what the devices report. JB_FAKE_VULKAN:
 *   no-devices           vkEnumeratePhysicalDevices finds none
 *   no-int64             every device lacks shaderInt64 (vkGetPhysicalDeviceFeatures2)
 *   storage=BYTES        every device's maxStorageBufferRange is BYTES
 *                        (vkGetPhysicalDeviceProperties)
 *   no-destroy-instance  an instance has no vkDestroyInstance
 *                        (vkGetInstanceProcAddr gives NULL for it)
 * JB_FAKE_DEVICES=SPEC,SPEC,...: devices of the test's own in place of the
 * real ones, in that order, each the real first device (lavapipe) under
 * another identity, SPEC being TYPE:NAME:BYTE[:FLAGS]:
 *   TYPE   d discrete, i integrated, v virtual, c CPU, o other
 *   NAME   its deviceName
 *   BYTE   two hexadecimal digits: its deviceUUID is 16 of that byte (two
 *          devices given the same byte share an id)
 *   FLAGS  n: it lacks shaderInt64; h: it reports 2^28 queue families, so
 *          that an allocator that refuses large blocks runs out of memory
 *          probing it
 * Each is a handle of this library's own (a fake VkPhysicalDevice) that it
 * turns back into the real one in every call taking one that the backend
 * makes (properties, features, queue families, memory, device extensions,
 * vkCreateDevice).
 * The real device under them is lavapipe (llvmpipe) where the loader has
 * it, else its first.
 * JB_FAKE_INCOMPLETE=K, with JB_FAKE_DEVICES: for each instance, the first
 * K times the devices are enumerated, the count is one short and the fill,
 * given room for no more, VK_INCOMPLETE (a device that appeared in
 * between). JB_FAKE_VANISH set, with JB_FAKE_DEVICES: the count says them
 * all and the fill gives none with VK_SUCCESS (all gone in between).
 *
 * So the Vulkan backend's handling of devices, features and limits can be
 * shown on a machine whose one device (lavapipe) has everything
 * (tests/api_backend.c). It is a test fixture: its writable state is its
 * own, and the programs using it make their contexts on one thread.
 */
#define _POSIX_C_SOURCE 200809L /* dlopen */

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vulkan/vulkan.h>

/* The real loader's entry point, and the functions changed. */
static PFN_vkGetInstanceProcAddr real_gipa;
static PFN_vkEnumeratePhysicalDevices real_enumerate;
static PFN_vkGetPhysicalDeviceFeatures2 real_features2;
static PFN_vkGetPhysicalDeviceProperties real_properties;
static PFN_vkGetPhysicalDeviceProperties2 real_properties2;
static PFN_vkGetPhysicalDeviceQueueFamilyProperties real_families;
static PFN_vkGetPhysicalDeviceMemoryProperties real_memory;
static PFN_vkCreateDevice real_create_device;
static PFN_vkEnumerateDeviceExtensionProperties real_device_extensions;

enum { MAX_FAKES = 8 };

/* A fake device: its handle is its address. */
typedef struct fake {
    VkPhysicalDevice real;
    VkPhysicalDeviceType type;
    char name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
    unsigned char uuid;
    int no_int64, huge;
} fake;

static fake fakes[MAX_FAKES];
static int nfakes = -1;      /* -1: JB_FAKE_DEVICES not read yet */
static int incomplete_left; /* JB_FAKE_INCOMPLETE, for this instance */

static const char *mode(void)
{
    const char *m = getenv("JB_FAKE_VULKAN");

    return m != NULL ? m : "";
}

/* JB_FAKE_DEVICES read once; 0 fakes when it is not set. */
static int fake_count(void)
{
    const char *spec = getenv("JB_FAKE_DEVICES");

    if (nfakes >= 0)
        return nfakes;
    nfakes = 0;
    while (spec != NULL && *spec != '\0' && nfakes < MAX_FAKES) {
        fake *f = &fakes[nfakes];
        const char *end = strchr(spec, ','), *c;
        char item[200], *name, *byte, *flags;
        size_t len = end != NULL ? (size_t)(end - spec) : strlen(spec);

        if (len >= sizeof item)
            len = sizeof item - 1;
        memcpy(item, spec, len);
        item[len] = '\0';
        memset(f, 0, sizeof *f);
        switch (item[0]) {
        case 'd': f->type = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU; break;
        case 'i': f->type = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU; break;
        case 'v': f->type = VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU; break;
        case 'c': f->type = VK_PHYSICAL_DEVICE_TYPE_CPU; break;
        default: f->type = VK_PHYSICAL_DEVICE_TYPE_OTHER; break;
        }
        name = strchr(item, ':');
        byte = name != NULL ? strchr(name + 1, ':') : NULL;
        if (name == NULL || byte == NULL)
            break;
        *byte++ = '\0';
        flags = strchr(byte, ':');
        if (flags != NULL)
            *flags++ = '\0';
        snprintf(f->name, sizeof f->name, "%s", name + 1);
        f->uuid = (unsigned char)strtoul(byte, NULL, 16);
        for (c = flags; c != NULL && *c != '\0'; ++c) {
            f->no_int64 |= *c == 'n';
            f->huge |= *c == 'h';
        }
        ++nfakes;
        spec = end != NULL ? end + 1 : NULL;
    }
    return nfakes;
}

/* The fake behind a handle, or NULL for a real one. */
static fake *fake_of(VkPhysicalDevice phys)
{
    for (int i = 0; i < fake_count(); ++i)
        if ((void *)phys == (void *)&fakes[i])
            return &fakes[i];
    return NULL;
}

static VkPhysicalDevice real_of(VkPhysicalDevice phys)
{
    fake *f = fake_of(phys);

    return f != NULL ? f->real : phys;
}

static VKAPI_ATTR VkResult VKAPI_CALL fake_enumerate(VkInstance instance, uint32_t *count,
                                                     VkPhysicalDevice *devices)
{
    VkPhysicalDevice real[8];
    uint32_t nreal = 8, shown, i;
    VkResult r;

    if (strcmp(mode(), "no-devices") == 0) {
        *count = 0;
        return VK_SUCCESS;
    }
    if (fake_count() == 0)
        return real_enumerate(instance, count, devices);
    /* Each fake is one real device, whose handle is the instance's:
       lavapipe (llvmpipe) where the loader has it, else the first. */
    r = real_enumerate(instance, &nreal, real);
    if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || nreal == 0)
        return r != VK_SUCCESS ? r : VK_ERROR_INITIALIZATION_FAILED;
    for (i = 0; i < (uint32_t)nfakes; ++i)
        fakes[i].real = real[0];
    for (uint32_t k = nreal; k-- > 0 && real_properties != NULL;) {
        VkPhysicalDeviceProperties p;

        real_properties(real[k], &p);
        if (strstr(p.deviceName, "llvmpipe") != NULL)
            for (i = 0; i < (uint32_t)nfakes; ++i)
                fakes[i].real = real[k];
    }
    shown = (uint32_t)nfakes - (incomplete_left > 0 && nfakes > 1 ? 1 : 0);
    if (devices == NULL) {
        *count = shown;
        return VK_SUCCESS;
    }
    /* JB_FAKE_VANISH: gone between the count and the fill. */
    if (getenv("JB_FAKE_VANISH") != NULL) {
        *count = 0;
        return VK_SUCCESS;
    }
    /* A fill after a count one short: the list has grown, and a capacity
       short of it is VK_INCOMPLETE (one with room has them all). */
    if (incomplete_left > 0 && *count < (uint32_t)nfakes) {
        --incomplete_left;
        for (i = 0; i < *count; ++i)
            devices[i] = (VkPhysicalDevice)(void *)&fakes[i];
        return VK_INCOMPLETE;
    }
    for (i = 0; i < *count && i < (uint32_t)nfakes; ++i)
        devices[i] = (VkPhysicalDevice)(void *)&fakes[i];
    r = *count < (uint32_t)nfakes ? VK_INCOMPLETE : VK_SUCCESS;
    *count = i;
    return r;
}

static VKAPI_ATTR void VKAPI_CALL fake_features2(VkPhysicalDevice phys,
                                                 VkPhysicalDeviceFeatures2 *features)
{
    fake *f = fake_of(phys);

    real_features2(real_of(phys), features);
    if (strcmp(mode(), "no-int64") == 0 || (f != NULL && f->no_int64))
        features->features.shaderInt64 = VK_FALSE;
}

static void dress(const fake *f, VkPhysicalDeviceProperties *props)
{
    if (strncmp(mode(), "storage=", 8) == 0)
        props->limits.maxStorageBufferRange = (uint32_t)strtoul(mode() + 8, NULL, 10);
    if (f == NULL)
        return;
    props->deviceType = f->type;
    memcpy(props->deviceName, f->name, sizeof props->deviceName);
}

static VKAPI_ATTR void VKAPI_CALL fake_properties(VkPhysicalDevice phys,
                                                  VkPhysicalDeviceProperties *props)
{
    real_properties(real_of(phys), props);
    dress(fake_of(phys), props);
}

static VKAPI_ATTR void VKAPI_CALL fake_properties2(VkPhysicalDevice phys,
                                                   VkPhysicalDeviceProperties2 *props)
{
    fake *f = fake_of(phys);

    real_properties2(real_of(phys), props);
    dress(f, &props->properties);
    for (VkBaseOutStructure *s = props->pNext; f != NULL && s != NULL; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES)
            memset(((VkPhysicalDeviceIDProperties *)(void *)s)->deviceUUID, f->uuid, VK_UUID_SIZE);
}

static VKAPI_ATTR void VKAPI_CALL fake_families(VkPhysicalDevice phys, uint32_t *count,
                                                VkQueueFamilyProperties *families)
{
    fake *f = fake_of(phys);

    if (f != NULL && f->huge && families == NULL) {
        *count = 1u << 28;
        return;
    }
    real_families(real_of(phys), count, families);
}

static VKAPI_ATTR void VKAPI_CALL fake_memory(VkPhysicalDevice phys,
                                              VkPhysicalDeviceMemoryProperties *memory)
{
    real_memory(real_of(phys), memory);
}

static VKAPI_ATTR VkResult VKAPI_CALL fake_create_device(VkPhysicalDevice phys,
                                                         const VkDeviceCreateInfo *info,
                                                         const VkAllocationCallbacks *alloc,
                                                         VkDevice *device)
{
    return real_create_device(real_of(phys), info, alloc, device);
}

static VKAPI_ATTR VkResult VKAPI_CALL fake_device_extensions(VkPhysicalDevice phys,
                                                             const char *layer, uint32_t *count,
                                                             VkExtensionProperties *props)
{
    return real_device_extensions(real_of(phys), layer, count, props);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance,
                                                              const char *name);

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance,
                                                              const char *name)
{
    PFN_vkVoidFunction fn;

    if (real_gipa == NULL) {
#ifdef __APPLE__
        /* The test's DYLD_LIBRARY_PATH has it (tests/CMakeLists.txt). */
        void *lib = dlopen("libvulkan.1.dylib", RTLD_NOW | RTLD_LOCAL);
#else
        void *lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
#endif
        void *sym = lib != NULL ? dlsym(lib, "vkGetInstanceProcAddr") : NULL;

        if (sym == NULL)
            return NULL;
        /* An object pointer to a function pointer: as bytes (POSIX makes
           them the same size for dlsym). */
        memcpy(&real_gipa, &sym, sizeof real_gipa);
    }
    if (strcmp(name, "vkGetInstanceProcAddr") == 0)
        return (PFN_vkVoidFunction)vkGetInstanceProcAddr;
    if (instance == VK_NULL_HANDLE)
        return real_gipa(instance, name);
    if (strcmp(name, "vkDestroyInstance") == 0 && strcmp(mode(), "no-destroy-instance") == 0)
        return NULL;
    /* The real function kept for ours to call, ours given in its place. */
#define KEEP(var) var = (__typeof__(var))fn
    fn = real_gipa(instance, name);
    if (strcmp(name, "vkEnumeratePhysicalDevices") == 0) {
        const char *k = getenv("JB_FAKE_INCOMPLETE");

        /* Once an instance: its count of incomplete fills starts again. */
        incomplete_left = k != NULL ? atoi(k) : 0;
        KEEP(real_enumerate);
        return (PFN_vkVoidFunction)fake_enumerate;
    }
    if (strcmp(name, "vkGetPhysicalDeviceFeatures2") == 0) {
        KEEP(real_features2);
        return (PFN_vkVoidFunction)fake_features2;
    }
    if (strcmp(name, "vkGetPhysicalDeviceProperties") == 0) {
        KEEP(real_properties);
        return (PFN_vkVoidFunction)fake_properties;
    }
    if (strcmp(name, "vkGetPhysicalDeviceProperties2") == 0) {
        KEEP(real_properties2);
        return (PFN_vkVoidFunction)fake_properties2;
    }
    if (strcmp(name, "vkGetPhysicalDeviceQueueFamilyProperties") == 0) {
        KEEP(real_families);
        return (PFN_vkVoidFunction)fake_families;
    }
    if (strcmp(name, "vkGetPhysicalDeviceMemoryProperties") == 0) {
        KEEP(real_memory);
        return (PFN_vkVoidFunction)fake_memory;
    }
    if (strcmp(name, "vkCreateDevice") == 0) {
        KEEP(real_create_device);
        return (PFN_vkVoidFunction)fake_create_device;
    }
    if (strcmp(name, "vkEnumerateDeviceExtensionProperties") == 0) {
        KEEP(real_device_extensions);
        return (PFN_vkVoidFunction)fake_device_extensions;
    }
#undef KEEP
    return real_gipa(instance, name);
}
