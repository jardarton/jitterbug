/*
 * The Vulkan backend's loader, instance and device (loader.h).
 */
#include "vk/loader.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk/dynlib.h"
#include "vk_loader_default.h" /* JBI_VK_LOADER_DEFAULT, if the build has one (CMakeLists.txt) */

void jbi_vk_log(const jbi_vk_device *d, const char *fmt, ...)
{
    char msg[1024];
    va_list ap;

    if (d->log == NULL)
        return;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    d->log(d->log_user, msg);
}

#ifdef JBI_VK_FAULT_HOOK
int jbi_vk_faulted(jbi_vk_device *d, const char *name)
{
    for (int i = 0; i < d->nfaults; ++i) {
        const char *call = d->faults[i].call;

        if (call == NULL || strncmp(call, "vk", 2) != 0 || strcmp(call + 2, name) != 0)
            continue;
        if (d->fault_calls[i]++ < d->faults[i].skip)
            return 0;
        d->injected = (VkResult)d->faults[i].result;
        return 1;
    }
    return 0;
}
#endif

int jbi_vk_result(VkResult r)
{
    switch (r) {
    case VK_ERROR_OUT_OF_HOST_MEMORY:
    case VK_ERROR_OUT_OF_DEVICE_MEMORY:
    case VK_ERROR_OUT_OF_POOL_MEMORY:
    case VK_ERROR_FRAGMENTED_POOL:
    case VK_ERROR_FRAGMENTATION:
        return JBI_VK_NO_MEMORY;
    default:
        return JBI_VK_UNSUPPORTED;
    }
}

/* ------------------------------------------------------------------------ */
/* The loader */

/* The loader's entry point, from the library (dynlib.h). */
static PFN_vkGetInstanceProcAddr entry_point(void *lib)
{
    return (PFN_vkGetInstanceProcAddr)jbi_dynlib_symbol(lib, "vkGetInstanceProcAddr");
}

static void close_lib(void *lib)
{
    jbi_dynlib_close(lib);
}

/* jbi_dynlib_open_system's test of what its search finds: a Vulkan loader,
   or MoltenVK, has vkGetInstanceProcAddr; a library of the name without
   it is passed over (logged) for the next. */
static int is_loader(void *user, void *lib, const char *path)
{
    if (entry_point(lib) != NULL)
        return 1;
    jbi_vk_log(user, "jitterbug: %s has no vkGetInstanceProcAddr: not a Vulkan loader; passed "
                     "over", path);
    return 0;
}

static int open_loader(jbi_vk_device *d, const char *name)
{
    /* Not static: a table of pointers would be relocated data, which the
       library keeps none of (tests/exports.cmake). */
#if defined(_WIN32)
    const char *const names[] = {"vulkan-1.dll"};
#elif defined(__APPLE__)
    const char *const names[] = {"libvulkan.1.dylib", "libvulkan.dylib"};
    const char *const moltenvk[] = {"libMoltenVK.dylib"};
#else
    const char *const names[] = {"libvulkan.so.1", "libvulkan.so"};
#endif
    const char *said = names[0];

    /* The one named, by the options or JB_VULKAN_LOADER (include/
       jitterbug_vk.h), as the platform finds a library, and nothing else:
       one that cannot be opened or is no loader fails. Else a search,
       which takes the first library that is a loader (is_loader) and goes
       past any that is not: the platform's own by its names (on Windows,
       System32's alone; on macOS where loaders are installed, a bundled
       one first: dynlib.h), then the build's (CMake
       JB_VULKAN_LOADER_DEFAULT): where the loader is on no library path,
       as in a Nix store. On macOS, with no loader anywhere, MoltenVK
       itself, which has vkGetInstanceProcAddr as a loader does and is
       often installed or bundled alone (Homebrew's molten-vk, an app's
       Frameworks), searched for as the loader is: its one device then,
       with no layers. */
    if (name != NULL) {
        d->lib = jbi_dynlib_open(name);
        said = name;
    } else if (jbi_dynlib_open_env("JB_VULKAN_LOADER", &d->lib)) {
        said = getenv("JB_VULKAN_LOADER"); /* for the message alone */
        if (said == NULL)
            said = "JB_VULKAN_LOADER's";
    } else {
        d->lib = jbi_dynlib_open_system(names, sizeof names / sizeof names[0], is_loader, d);
#ifdef JBI_VK_LOADER_DEFAULT
        if (d->lib == NULL)
            d->lib = jbi_dynlib_open_if(JBI_VK_LOADER_DEFAULT, is_loader, d);
#endif
#ifdef __APPLE__
        if (d->lib == NULL) {
            d->lib = jbi_dynlib_open_system(moltenvk, 1, is_loader, d);
            if (d->lib != NULL)
                jbi_vk_log(d, "jitterbug: no Vulkan loader; MoltenVK opened directly");
        }
#endif
    }
    if (d->lib == NULL) {
        jbi_vk_log(d, "jitterbug: no Vulkan loader (%s)", said);
        return 0;
    }
    d->vk.GetInstanceProcAddr = entry_point(d->lib);
    if (d->vk.GetInstanceProcAddr == NULL) {
        jbi_vk_log(d, "jitterbug: the Vulkan loader has no vkGetInstanceProcAddr");
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------------ */
/* The instance */

static const char validation_layer[] = "VK_LAYER_KHRONOS_validation";

/* VK_KHR_portability_enumeration (create_instance) and its
   VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR, which headers before
   1.3.216 lack: the backend builds against older ones too. */
static const char portability_enumeration[] = "VK_KHR_portability_enumeration";
enum { ENUMERATE_PORTABILITY = 0x00000001 };

/* The lists query reads, and how many times a list is read again when it
   grows between its count and its fill (query, enumerate). */
enum { LAYERS, INSTANCE_EXTENSIONS, DEVICE_EXTENSIONS };
enum { ENUMERATE_TRIES = 4 };

/* One call of the list `kind`'s function: the count (props NULL) or the
   fill. */
static VkResult list_call(jbi_vk_device *d, int kind, const char *layer, uint32_t *n,
                          void *props)
{
    switch (kind) {
    case LAYERS: return JBI_VK_TRY(d, EnumerateInstanceLayerProperties, n, props);
    case INSTANCE_EXTENSIONS:
        return JBI_VK_TRY(d, EnumerateInstanceExtensionProperties, layer, n, props);
    default: return JBI_VK_TRY(d, EnumerateDeviceExtensionProperties, d->phys, layer, n, props);
    }
}

/*
 * Whether `name` is listed, in *found: 0 if not, else the extension's
 * specVersion (at least 1), or 1 for a layer. The list is kind's: the
 * loader's layers (LAYERS); the instance extensions provided by the layer
 * `layer`, or with layer NULL by the loader and its drivers
 * (INSTANCE_EXTENSIONS); or d->phys's device extensions
 * (DEVICE_EXTENSIONS, layer NULL).
 * A fill that comes back VK_INCOMPLETE without the name (the list grew
 * between the count and the fill) proves nothing: the list is counted and
 * read again, up to ENUMERATE_TRIES times, as the devices are (enumerate),
 * and one that never settles is JBI_VK_UNSUPPORTED, logged. A short list
 * that has the name is enough.
 * Returns JBI_VK_OK, or why the question could not be answered. A query
 * that runs out of memory (the driver's or the configuration's
 * allocator) is JBI_VK_NO_MEMORY, not a missing layer; any other failed
 * query is JBI_VK_UNSUPPORTED.
 */
static int query(jbi_vk_device *d, const jbi_allocator *alloc, int kind, const char *layer,
                 const char *name, int *found)
{
    size_t size = kind == LAYERS ? sizeof(VkLayerProperties) : sizeof(VkExtensionProperties);

    *found = 0;
    for (int tries = 0; tries < ENUMERATE_TRIES; ++tries) {
        uint32_t n = 0, i;
        void *props;
        VkResult r = list_call(d, kind, layer, &n, NULL);

        if (r != VK_SUCCESS)
            return jbi_vk_result(r);
        if (n == 0)
            return JBI_VK_OK;
        props = jbi_calloc(alloc, n, size);
        if (props == NULL)
            return JBI_VK_NO_MEMORY;
        r = list_call(d, kind, layer, &n, props);
        for (i = 0; r >= 0 && i < n && !*found; ++i) {
            if (kind == LAYERS) {
                *found = strcmp(((const VkLayerProperties *)props)[i].layerName, name) == 0;
            } else {
                const VkExtensionProperties *e = (const VkExtensionProperties *)props + i;

                if (strcmp(e->extensionName, name) == 0)
                    *found = e->specVersion > 0 ? (int)e->specVersion : 1;
            }
        }
        jbi_free(alloc, props);
        if (r != VK_INCOMPLETE || *found)
            return r >= 0 ? JBI_VK_OK : jbi_vk_result(r);
    }
    jbi_vk_log(d, "jitterbug: the list of Vulkan %s kept changing (VK_INCOMPLETE %d times)",
               kind == LAYERS                ? "layers"
               : kind == INSTANCE_EXTENSIONS ? "instance extensions"
                                             : "device extensions",
               ENUMERATE_TRIES);
    return JBI_VK_UNSUPPORTED;
}

/* The validation layer's messages: every one logged, errors counted. */
static VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                 VkDebugUtilsMessageTypeFlagsEXT types,
                                                 const VkDebugUtilsMessengerCallbackDataEXT *data,
                                                 void *user)
{
    jbi_vk_device *d = user;
    int error = (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0;

    const char *text = data != NULL && data->pMessage != NULL ? data->pMessage : "";

    if (error)
        ++d->validation_errors;
    if (d->log != NULL) {
        jbi_vk_log(d, "jitterbug: Vulkan validation %s: %s", error ? "error" : "warning", text);
    } else if (error || (types & ~VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT)) {
        /* Validation was asked for (only then is there a messenger) by a
           caller with no log, such as a test choosing the backend through
           JB_VULKAN_VALIDATION: its findings must still be seen. The
           loader's general notes are left out. */
        fprintf(stderr, "jitterbug: Vulkan validation %s: %s\n", error ? "error" : "warning",
                text);
    }
    return VK_FALSE;
}

static int create_instance(jbi_vk_device *d, const jbi_allocator *alloc, int validation)
{
    PFN_vkEnumerateInstanceVersion version_fn;
    uint32_t version = VK_API_VERSION_1_0;
    VkApplicationInfo app;
    VkInstanceCreateInfo info;
    VkDebugUtilsMessengerCreateInfoEXT messenger;
    const char *layers[1], *extensions[3];
    uint32_t nlayers = 0, nextensions = 0;
    int portability = 0, q;
    VkResult r;
    const VkValidationFeatureEnableEXT sync =
        VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
    VkValidationFeaturesEXT features;
#ifdef VK_EXT_layer_settings
    VkBool32 on = VK_TRUE;
    VkLayerSettingEXT setting[2];
    VkLayerSettingsCreateInfoEXT settings;
#endif

#define JBI_VK_GLOBAL_(name)                                                                   \
    d->vk.name = (PFN_vk##name)d->vk.GetInstanceProcAddr(NULL, "vk" #name);                     \
    if (d->vk.name == NULL)                                                                    \
        return JBI_VK_UNSUPPORTED;
    JBI_VK_GLOBAL_FNS(JBI_VK_GLOBAL_)
#undef JBI_VK_GLOBAL_

    /* Vulkan 1.0 loaders have no vkEnumerateInstanceVersion. */
    version_fn = (PFN_vkEnumerateInstanceVersion)d->vk.GetInstanceProcAddr(
        NULL, "vkEnumerateInstanceVersion");
    if (version_fn != NULL) {
        r = JBI_VK_FAULTED(d, "EnumerateInstanceVersion") ? JBI_VK_INJECTED(d)
                                                           : version_fn(&version);
        if (r != VK_SUCCESS)
            return jbi_vk_result(r); /* out of memory is the one it may give */
    }
    if (version < VK_API_VERSION_1_2) {
        jbi_vk_log(d, "jitterbug: the Vulkan loader is older than 1.2");
        return JBI_VK_UNSUPPORTED;
    }

    memset(&app, 0, sizeof app);
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "jitterbug";
    app.pEngineName = "jitterbug";
    app.apiVersion = VK_API_VERSION_1_2;
    memset(&info, 0, sizeof info);
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;

    /* Drivers that implement Vulkan on another API (MoltenVK on Metal:
       macOS, iOS) are portability drivers, which the loader lists only to
       an instance that asks for them with VK_KHR_portability_enumeration;
       a device of theirs then says what it lacks of Vulkan through
       VK_KHR_portability_subset (create_device). Every loader since 1.3.216
       has the extension, on every platform; an older one has no such
       drivers to hide. Asked for by name and flag value, whatever the
       headers the backend is built with (portability_enumeration), since
       what counts is what the loader it runs on lists. */
    q = query(d, alloc, INSTANCE_EXTENSIONS, NULL, portability_enumeration, &portability);
    if (q != JBI_VK_OK)
        return q;
    if (portability) {
        extensions[nextensions++] = portability_enumeration;
        info.flags |= (VkInstanceCreateFlags)ENUMERATE_PORTABILITY;
    }

    memset(&messenger, 0, sizeof messenger);
    messenger.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    messenger.pfnUserCallback = on_message;
    messenger.pUserData = d;

    if (validation) {
        int layer = 0, debug = 0, settings_ext = 0, features_ext = 0;

        q = query(d, alloc, LAYERS, NULL, validation_layer, &layer);
        if (q == JBI_VK_OK && layer)
            q = query(d, alloc, INSTANCE_EXTENSIONS, validation_layer,
                      VK_EXT_DEBUG_UTILS_EXTENSION_NAME, &debug);
#ifdef VK_EXT_layer_settings
        if (q == JBI_VK_OK && debug)
            q = query(d, alloc, INSTANCE_EXTENSIONS, validation_layer,
                      VK_EXT_LAYER_SETTINGS_EXTENSION_NAME, &settings_ext);
#endif
        if (q == JBI_VK_OK && debug && !settings_ext)
            q = query(d, alloc, INSTANCE_EXTENSIONS, validation_layer,
                      VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME, &features_ext);
        if (q != JBI_VK_OK)
            return q;
        if (!layer || !debug) {
            jbi_vk_log(d, "jitterbug: Vulkan validation asked for, but %s is not there "
                          "(VK_ADD_LAYER_PATH)", validation_layer);
            return JBI_VK_UNSUPPORTED;
        }
        /* Synchronisation validation checks the barriers (vk.c), which
           plain validation does not: through VK_EXT_layer_settings, or on
           older layers VK_EXT_validation_features from its revision 4,
           which added VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_
           VALIDATION_EXT (an older one would take the struct and not
           validate). Validation without it is refused rather than run
           short. */
        if (!settings_ext && features_ext < 4) {
            jbi_vk_log(d, "jitterbug: Vulkan validation asked for, but %s cannot enable "
                          "synchronisation validation (neither VK_EXT_layer_settings nor "
                          "VK_EXT_validation_features revision 4; it has %d)",
                       validation_layer, features_ext);
            return JBI_VK_UNSUPPORTED;
        }
        layers[nlayers++] = validation_layer;
        extensions[nextensions++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
        /* The messenger also hears vkCreateInstance and vkDestroyInstance. */
        info.pNext = &messenger;
#ifdef VK_EXT_layer_settings
        if (settings_ext) {
            extensions[nextensions++] = VK_EXT_LAYER_SETTINGS_EXTENSION_NAME;
            /* And the shaders' own accesses: without
               syncval_shader_accesses_heuristic the layer does not see
               two dispatches writing VRAM through storage buffers with no
               barrier between them (the drawing dispatches, vk.c), which
               it then reports. A layer without the setting ignores it. */
            memset(setting, 0, sizeof setting);
            for (int k = 0; k < 2; ++k) {
                setting[k].pLayerName = validation_layer;
                setting[k].type = VK_LAYER_SETTING_TYPE_BOOL32_EXT;
                setting[k].valueCount = 1;
                setting[k].pValues = &on;
            }
            setting[0].pSettingName = "validate_sync";
            setting[1].pSettingName = "syncval_shader_accesses_heuristic";
            memset(&settings, 0, sizeof settings);
            settings.sType = VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT;
            settings.settingCount = 2;
            settings.pSettings = setting;
            messenger.pNext = &settings;
        }
#endif
        if (!settings_ext) {
            extensions[nextensions++] = VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME;
            memset(&features, 0, sizeof features);
            features.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
            features.enabledValidationFeatureCount = 1;
            features.pEnabledValidationFeatures = &sync;
            messenger.pNext = &features;
        }
    }
    info.enabledLayerCount = nlayers;
    info.ppEnabledLayerNames = nlayers > 0 ? layers : NULL;
    info.enabledExtensionCount = nextensions;
    info.ppEnabledExtensionNames = nextensions > 0 ? extensions : NULL;
    r = JBI_VK_TRY(d, CreateInstance, &info, NULL, &d->instance);
    if (r != VK_SUCCESS) {
        d->instance = VK_NULL_HANDLE;
        if (r == VK_ERROR_INCOMPATIBLE_DRIVER)
            jbi_vk_log(d, "jitterbug: no Vulkan driver the loader can use (vkCreateInstance: "
                          "VK_ERROR_INCOMPATIBLE_DRIVER)");
        else
            jbi_vk_log(d, "jitterbug: vkCreateInstance failed (%d)", (int)r);
        return jbi_vk_result(r);
    }

#define JBI_VK_INSTANCE_(name)                                                                 \
    d->vk.name = (PFN_vk##name)d->vk.GetInstanceProcAddr(d->instance, "vk" #name);              \
    if (d->vk.name == NULL) {                                                                  \
        jbi_vk_log(d, "jitterbug: the Vulkan instance has no vk" #name);                       \
        return JBI_VK_UNSUPPORTED;                                                             \
    }
    JBI_VK_INSTANCE_FNS(JBI_VK_INSTANCE_)
#undef JBI_VK_INSTANCE_

    if (validation) {
        d->vk.CreateDebugUtilsMessengerEXT = (PFN_vkCreateDebugUtilsMessengerEXT)
            d->vk.GetInstanceProcAddr(d->instance, "vkCreateDebugUtilsMessengerEXT");
        d->vk.DestroyDebugUtilsMessengerEXT = (PFN_vkDestroyDebugUtilsMessengerEXT)
            d->vk.GetInstanceProcAddr(d->instance, "vkDestroyDebugUtilsMessengerEXT");
        if (d->vk.CreateDebugUtilsMessengerEXT == NULL ||
            d->vk.DestroyDebugUtilsMessengerEXT == NULL)
            return JBI_VK_UNSUPPORTED;
        messenger.pNext = NULL;
        r = JBI_VK_TRY(d, CreateDebugUtilsMessengerEXT, d->instance, &messenger, NULL,
                       &d->messenger);
        if (r != VK_SUCCESS) {
            d->messenger = VK_NULL_HANDLE;
            return jbi_vk_result(r);
        }
    }
    return JBI_VK_OK;
}

/* ------------------------------------------------------------------------ */
/* The device */

/* Preference among device types: lower is better. */
static int type_rank(VkPhysicalDeviceType t)
{
    switch (t) {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 0;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 1;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return 2;
    case VK_PHYSICAL_DEVICE_TYPE_CPU: return 3;
    default: return 4;
    }
}

/*
 * Whether phys, whose properties are props, has what the backend needs,
 * and its compute queue family (one without graphics if there is one: it
 * may run beside a renderer's graphics work). why says what is missing.
 * Nothing is allocated for a device of up to LOCAL_FAMILIES queue
 * families; one with more takes its list from alloc, and with alloc NULL
 * (nothing to be allocated) or no memory sets *oom: not told.
 */
enum { LOCAL_FAMILIES = 32 };

static int suitable(jbi_vk_device *d, const jbi_allocator *alloc, VkPhysicalDevice phys,
                    const VkPhysicalDeviceProperties *props, uint32_t *family, const char **why,
                    int *oom)
{
    VkPhysicalDeviceVulkan12Features f12;
    VkPhysicalDeviceFeatures2 f;
    VkQueueFamilyProperties local[LOCAL_FAMILIES], *families;
    uint32_t n = 0, i, best = UINT32_MAX;

    if (props->apiVersion < VK_API_VERSION_1_2) {
        *why = "Vulkan 1.2";
        return 0;
    }
    memset(&f12, 0, sizeof f12);
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    memset(&f, 0, sizeof f);
    f.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f.pNext = &f12;
    d->vk.GetPhysicalDeviceFeatures2(phys, &f);
    if (!f.features.shaderInt64) {
        *why = "shaderInt64";
        return 0;
    }
    if (!f12.timelineSemaphore) {
        *why = "timelineSemaphore";
        return 0;
    }
    /* The VRAM and a batch's staging are bound whole (vk_state.h), four
       storage buffers in all for every stage (bindings.glsl), the load,
       copy and replicate shaders dispatch a row of workgroups per row of
       a plane (up to 512 x 8), as does scanout.comp a row of the frame,
       average.comp a workgroup per 1x tile (512) in x, draw.comp one per
       bin with records (up to JBI_VK_BINS, 32768) in x and up to 64 for
       each in y, and snapshot.comp a workgroup per snapshot of a run (up
       to JBI_VK_SNAPS_MAX, 4096) in x. Vulkan
       guarantees all of it (65535 each way); a broken driver is told apart
       here. */
    if (props->limits.maxStorageBufferRange < (2u << 20) ||
        props->limits.maxPerStageDescriptorStorageBuffers < 4 ||
        props->limits.maxDescriptorSetStorageBuffers < 4 ||
        props->limits.maxComputeWorkGroupCount[0] < 32768 ||
        props->limits.maxComputeWorkGroupCount[1] < 512 * 8 ||
        props->limits.maxPushConstantsSize < 128) {
        *why = "the limits Vulkan guarantees";
        return 0;
    }
    d->vk.GetPhysicalDeviceQueueFamilyProperties(phys, &n, NULL);
    if (n == 0) {
        *why = "a queue";
        return 0;
    }
    /* On the stack for every device there is (a handful of families);
       from alloc beyond that, and with alloc NULL not at all. */
    families = n <= LOCAL_FAMILIES ? local
               : alloc != NULL     ? jbi_calloc(alloc, n, sizeof *families)
                                   : NULL;
    if (families == NULL) {
        *oom = 1;
        return 0;
    }
    d->vk.GetPhysicalDeviceQueueFamilyProperties(phys, &n, families);
    for (i = 0; i < n; ++i) {
        if (families[i].queueCount == 0 || !(families[i].queueFlags & VK_QUEUE_COMPUTE_BIT))
            continue;
        if (best == UINT32_MAX ||
            ((families[best].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
             !(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)))
            best = i;
    }
    if (families != local)
        jbi_free(alloc, families);
    if (best == UINT32_MAX) {
        *why = "a compute queue";
        return 0;
    }
    *family = best;
    return 1;
}

/* Device `index`, phys, identified: its properties and id, with nothing
   probed or allocated (why NULL and family 0 until probe). */
static void identify(jbi_vk_device *d, VkPhysicalDevice phys, uint32_t index, jbi_vk_desc *out)
{
    static const char hex[] = "0123456789abcdef";

    memset(out, 0, sizeof *out);
    out->phys = phys;
    out->index = index;
    d->vk.GetPhysicalDeviceProperties(phys, &out->props);
    /* The id, from Vulkan 1.1's VkPhysicalDeviceIDProperties. Vulkan does
       not promise that a deviceUUID lasts beyond the driver and the system
       as they are, nor that two entries never share one (the same GPU
       through two drivers): a saved preference at best (matches). */
    if (out->props.apiVersion >= VK_API_VERSION_1_1) {
        VkPhysicalDeviceIDProperties ids;
        VkPhysicalDeviceProperties2 p2;

        memset(&ids, 0, sizeof ids);
        ids.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
        memset(&p2, 0, sizeof p2);
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2.pNext = &ids;
        d->vk.GetPhysicalDeviceProperties2(phys, &p2);
        for (int k = 0; k < (int)VK_UUID_SIZE; ++k) {
            out->id[2 * k] = hex[ids.deviceUUID[k] >> 4];
            out->id[2 * k + 1] = hex[ids.deviceUUID[k] & 15];
        }
    }
}

/* An identified device probed for what the backend needs (suitable): why
   and family filled in. JBI_VK_OK, or JBI_VK_NO_MEMORY when it could not
   be told (no memory, or alloc NULL and memory needed). */
static int probe(jbi_vk_device *d, const jbi_allocator *alloc, jbi_vk_desc *desc)
{
    int oom = 0;

    desc->why = NULL;
    if (!suitable(d, alloc, desc->phys, &desc->props, &desc->family, &desc->why, &oom) && oom) {
        desc->why = NULL;
        return JBI_VK_NO_MEMORY;
    }
    return JBI_VK_OK;
}

/* Whether want is an id: JBI_VK_ID_CHARS hexadecimal digits, no more. */
static int is_id(const char *want)
{
    int n = 0;

    for (; want[n] != '\0'; ++n)
        if (n == JBI_VK_ID_CHARS || !((want[n] >= '0' && want[n] <= '9') ||
                                      (want[n] >= 'a' && want[n] <= 'f') ||
                                      (want[n] >= 'A' && want[n] <= 'F')))
            return 0;
    return n == JBI_VK_ID_CHARS;
}

/*
 * Whether want (jbi_vk_options.device, jb_config.backend_device or
 * JB_VULKAN_DEVICE: vk.h, "Choosing the device") names the device, by its
 * identity alone: JBI_VK_ID_CHARS hexadecimal digits are an id, that
 * device's in either case (an id first, so that one of decimal digits
 * alone is never an index); else decimal digits alone are its index; else
 * want is a part of its name, case-sensitive.
 */
static int matches(const char *want, const jbi_vk_desc *desc)
{
    const char *c = want;

    if (is_id(want)) {
        for (int k = 0; k < JBI_VK_ID_CHARS; ++k) {
            char w = want[k] >= 'A' && want[k] <= 'F' ? (char)(want[k] - 'A' + 'a') : want[k];

            if (w != desc->id[k])
                return 0;
        }
        return 1;
    }
    while (*c >= '0' && *c <= '9')
        ++c;
    if (*want != '\0' && *c == '\0')
        return strtoul(want, NULL, 10) == desc->index;
    return strstr(desc->props.deviceName, want) != NULL;
}

/*
 * The instance's devices in *devs (*n of them; NULL for none), to be
 * freed with alloc. A list that grows between the count and the fill
 * (VK_INCOMPLETE: a device appeared) is asked for again, up to
 * ENUMERATE_TRIES times, and never taken short: one that never settles is
 * JBI_VK_UNSUPPORTED, logged.
 */
static int enumerate(jbi_vk_device *d, const jbi_allocator *alloc, VkPhysicalDevice **devs,
                     uint32_t *n)
{
    *devs = NULL;
    *n = 0;
    for (int tries = 0; tries < ENUMERATE_TRIES; ++tries) {
        uint32_t count = 0;
        VkPhysicalDevice *list;
        VkResult vr = JBI_VK_TRY(d, EnumeratePhysicalDevices, d->instance, &count, NULL);

        if (vr != VK_SUCCESS)
            return jbi_vk_result(vr);
        if (count == 0)
            return JBI_VK_OK;
        list = jbi_calloc(alloc, count, sizeof *list);
        if (list == NULL)
            return JBI_VK_NO_MEMORY;
        vr = JBI_VK_TRY(d, EnumeratePhysicalDevices, d->instance, &count, list);
        if (vr == VK_SUCCESS && count == 0) {
            /* Gone between the count and the fill: none, nothing kept. */
            jbi_free(alloc, list);
            return JBI_VK_OK;
        }
        if (vr == VK_SUCCESS) {
            *devs = list;
            *n = count;
            return JBI_VK_OK;
        }
        jbi_free(alloc, list);
        if (vr != VK_INCOMPLETE)
            return jbi_vk_result(vr);
    }
    jbi_vk_log(d, "jitterbug: the list of Vulkan devices kept changing (VK_INCOMPLETE %d times)",
               ENUMERATE_TRIES);
    return JBI_VK_UNSUPPORTED;
}

/*
 * The ranking (the automatic choice): every device identified, probed and
 * handed to each (NULL for none), *preferred the index of the first
 * suitable one of the best type_rank, or -1, described in *best. With log,
 * each unsuitable one is logged. A probe that cannot tell (out of memory,
 * or with alloc NULL a device that would need memory: suitable) ends it
 * with JBI_VK_NO_MEMORY: the ranking cannot be told without every device.
 * known, when not NULL, is a device already probed, whose description is
 * taken as it is.
 */
static int rank(jbi_vk_device *d, const jbi_allocator *alloc, const VkPhysicalDevice *devs,
                uint32_t n, int log, void (*each)(void *user, const jbi_vk_desc *desc), void *user,
                const jbi_vk_desc *known, int *preferred, jbi_vk_desc *best)
{
    jbi_vk_desc cur;
    int best_rank = 0;

    *preferred = -1;
    for (uint32_t i = 0; i < n; ++i) {
        if (known != NULL && known->index == i) {
            cur = *known;
        } else {
            identify(d, devs[i], i, &cur);
            if (probe(d, alloc, &cur) != JBI_VK_OK) {
                *preferred = -1;
                return JBI_VK_NO_MEMORY;
            }
        }
        if (each != NULL)
            each(user, &cur);
        if (cur.why != NULL && log)
            jbi_vk_log(d, "jitterbug: Vulkan device %u (%s) lacks %s", i, cur.props.deviceName,
                       cur.why);
        if (cur.why == NULL && (*preferred < 0 || type_rank(cur.props.deviceType) < best_rank)) {
            *preferred = (int)i;
            best_rank = type_rank(cur.props.deviceType);
            *best = cur;
        }
    }
    return JBI_VK_OK;
}

/*
 * The device want names, by identity alone before anything is probed:
 * the first device it matches (matches), then probed itself. None,
 * an id two devices have, or the one named unsuitable are
 * JBI_VK_UNSUPPORTED, logged; out of memory probing the device named is
 * JBI_VK_NO_MEMORY. No other device is probed, so nothing about another
 * device can fail a selection.
 */
static int select_named(jbi_vk_device *d, const jbi_allocator *alloc, const VkPhysicalDevice *devs,
                        uint32_t n, const char *want, jbi_vk_desc *desc)
{
    jbi_vk_desc cur;
    int found = -1, r;

    for (uint32_t i = 0; i < n; ++i) {
        identify(d, devs[i], i, &cur);
        if (!matches(want, &cur))
            continue;
        if (found >= 0) {
            /* Only an id can match twice and matter: an index matches once,
               and a name takes the first. */
            if (!is_id(want))
                continue;
            jbi_vk_log(d, "jitterbug: the Vulkan device id %s is ambiguous: devices %d (%s) and "
                          "%u (%s) both have it; name the device by its index instead",
                       want, found, desc->props.deviceName, i, cur.props.deviceName);
            return JBI_VK_UNSUPPORTED;
        }
        found = (int)i;
        *desc = cur;
    }
    if (found < 0) {
        jbi_vk_log(d, "jitterbug: no suitable Vulkan device matches \"%s\" (no device has that "
                      "id, index or name)", want);
        return JBI_VK_UNSUPPORTED;
    }
    r = probe(d, alloc, desc);
    if (r != JBI_VK_OK)
        return r;
    if (desc->why != NULL) {
        jbi_vk_log(d, "jitterbug: Vulkan device %d (%s) lacks %s", found, desc->props.deviceName,
                   desc->why);
        jbi_vk_log(d, "jitterbug: no suitable Vulkan device matches \"%s\"", want);
        return JBI_VK_UNSUPPORTED;
    }
    return JBI_VK_OK;
}

/*
 * The one place the rules for choosing a device are applied: jb_vulkan's
 * choice (choose_device) and jb_vulkan_devices' list (jbi_vk_devices)
 * both come from here. *count gets how many devices there are. With want,
 * the device it names is resolved first (select_named), and only then the
 * ranking made, for *preferred alone and at best: with the named device's
 * description as select_named made it (no second probe) and nothing
 * allocated (alloc NULL), so that it takes nothing from the caller's
 * allocator that the required work could need; if it cannot be made (a
 * device whose probe would need memory), *preferred is -1 and the
 * selection stands. A selection thus allocates no more than the automatic
 * choice of the same device. Without want, the ranking chooses (rank,
 * every device handed to each and every unsuitable one logged), and out
 * of memory in it is JBI_VK_NO_MEMORY. *chosen is the device to open, or
 * -1, described in *desc.
 */
static int survey(jbi_vk_device *d, const jbi_allocator *alloc, const char *want,
                  void (*each)(void *user, const jbi_vk_desc *desc), void *user,
                  uint32_t *count, int *preferred, int *chosen, jbi_vk_desc *desc)
{
    VkPhysicalDevice *devs;
    jbi_vk_desc best;
    uint32_t n;
    int r;

    *count = 0;
    *preferred = -1;
    *chosen = -1;
    r = enumerate(d, alloc, &devs, &n);
    if (r != JBI_VK_OK)
        return r;
    if (n == 0) {
        jbi_free(alloc, devs); /* NULL from enumerate; freed all the same */
        return JBI_VK_OK;
    }
    if (want != NULL) {
        r = select_named(d, alloc, devs, n, want, desc);
        if (r == JBI_VK_OK) {
            *chosen = (int)desc->index;
            if (rank(d, NULL, devs, n, 0, NULL, NULL, desc, preferred, &best) != JBI_VK_OK)
                *preferred = -1;
        }
    } else {
        r = rank(d, alloc, devs, n, 1, each, user, NULL, preferred, &best);
        if (r == JBI_VK_OK && *preferred >= 0) {
            *chosen = *preferred;
            *desc = best;
        }
    }
    jbi_free(alloc, devs);
    if (r == JBI_VK_OK)
        *count = n;
    return r;
}

static int choose_device(jbi_vk_device *d, const jbi_allocator *alloc, const char *want)
{
    jbi_vk_desc desc;
    uint32_t n;
    int preferred, chosen, r;

    r = survey(d, alloc, want, NULL, NULL, &n, &preferred, &chosen, &desc);
    if (r != JBI_VK_OK)
        return r;
    if (n == 0) {
        jbi_vk_log(d, "jitterbug: no Vulkan device");
        return JBI_VK_UNSUPPORTED;
    }
    if (chosen < 0) {
        jbi_vk_log(d, "jitterbug: no Vulkan device with Vulkan 1.2, shaderInt64, "
                      "timelineSemaphore and a compute queue");
        return JBI_VK_UNSUPPORTED;
    }
    d->phys = desc.phys;
    d->family = desc.family;
    d->props = desc.props;
    memcpy(d->id, desc.id, sizeof d->id);
    d->index = desc.index;
    /* Not preferred when the ranking could not be made (survey). */
    d->preferred = preferred >= 0 && chosen == preferred;
    d->vk.GetPhysicalDeviceMemoryProperties(d->phys, &d->mem);
    return JBI_VK_OK;
}

/*
 * VK_KHR_portability_subset (vulkan_beta.h, which the backend does not
 * include for one name): a device that has it implements Vulkan on
 * another API (MoltenVK on Metal) short of what
 * VkPhysicalDevicePortabilitySubsetFeaturesKHR lists, and must have it
 * enabled. Every feature there is of graphics, images, samplers or
 * events (triangle fans, point polygons, image view reinterpretation,
 * events, ...), none of which the backend uses: it records compute
 * dispatches, barriers and copies on storage buffers alone. So the
 * extension is enabled with no feature of the struct asked for, and a
 * device is taken whatever the struct says.
 */
static const char portability_subset[] = "VK_KHR_portability_subset";

static int create_device(jbi_vk_device *d, const jbi_allocator *alloc)
{
    const float priority = 1.0f;
    const char *extensions[1];
    uint32_t nextensions = 0;
    VkDeviceQueueCreateInfo queue;
    VkPhysicalDeviceVulkan12Features f12;
    VkPhysicalDeviceFeatures2 f;
    VkDeviceCreateInfo info;
    VkResult r;
    int subset, q;

    q = query(d, alloc, DEVICE_EXTENSIONS, NULL, portability_subset, &subset);
    if (q != JBI_VK_OK)
        return q;
    if (subset)
        extensions[nextensions++] = portability_subset;

    memset(&queue, 0, sizeof queue);
    queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue.queueFamilyIndex = d->family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    memset(&f12, 0, sizeof f12);
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    f12.timelineSemaphore = VK_TRUE;
    memset(&f, 0, sizeof f);
    f.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f.pNext = &f12;
    f.features.shaderInt64 = VK_TRUE;
    memset(&info, 0, sizeof info);
    info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    info.pNext = &f;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = nextensions;
    info.ppEnabledExtensionNames = nextensions > 0 ? extensions : NULL;
    r = JBI_VK_TRY(d, CreateDevice, d->phys, &info, NULL, &d->device);
    if (r != VK_SUCCESS) {
        d->device = VK_NULL_HANDLE;
        jbi_vk_log(d, "jitterbug: vkCreateDevice failed on %s (%d)", d->props.deviceName, (int)r);
        return jbi_vk_result(r);
    }

#define JBI_VK_DEVICE_(name)                                                                   \
    d->vk.name = (PFN_vk##name)d->vk.GetDeviceProcAddr(d->device, "vk" #name);                  \
    if (d->vk.name == NULL)                                                                    \
        return JBI_VK_UNSUPPORTED;
    JBI_VK_DEVICE_FNS(JBI_VK_DEVICE_)
#undef JBI_VK_DEVICE_

    d->vk.GetDeviceQueue(d->device, d->family, 0, &d->queue);
    return JBI_VK_OK;
}

int jbi_vk_device_faults(jbi_vk_device *d, const jbi_vk_options *opt)
{
#ifdef JBI_VK_FAULT_HOOK
    d->nfaults = 0; /* not those of the shared device it is a copy of */
    memset(d->fault_calls, 0, sizeof d->fault_calls);
#endif
    if (opt != NULL && opt->faults != NULL && opt->nfaults > 0) {
#ifdef JBI_VK_FAULT_HOOK
        for (int i = 0; i < opt->nfaults && i < JBI_VK_FAULTS; ++i)
            d->faults[d->nfaults++] = opt->faults[i];
#else
        /* Faults asked of a build without the hook: refused, not ignored,
           so that a test cannot pass by not failing anything. */
        jbi_vk_log(d, "jitterbug: Vulkan faults asked for, but this build has no fault hook "
                      "(jitterbug_vk_faults has it)");
        return JBI_VK_UNSUPPORTED;
#endif
    }
    return JBI_VK_OK;
}

/* The device zeroed with its log, the faults asked for and the loader:
   JBI_VK_OK, or JBI_VK_UNSUPPORTED (logged). */
static int device_start(jbi_vk_device *d, const jbi_vk_options *opt, jbi_log_fn log,
                        void *log_user)
{
    memset(d, 0, sizeof *d);
    d->log = log;
    d->log_user = log_user;
    if (jbi_vk_device_faults(d, opt) != JBI_VK_OK)
        return JBI_VK_UNSUPPORTED;
    return open_loader(d, opt != NULL ? opt->loader : NULL) ? JBI_VK_OK : JBI_VK_UNSUPPORTED;
}

int jbi_vk_device_open(jbi_vk_device *d, const jbi_vk_options *opt, const jbi_allocator *alloc,
                       jbi_log_fn log, void *log_user)
{
    const char *want = opt != NULL ? opt->device : NULL;
    const char *env = getenv("JB_VULKAN_VALIDATION");
    int validation = (opt != NULL && opt->validation) || (env != NULL && strcmp(env, "1") == 0);
    int r;

    if (want == NULL)
        want = getenv("JB_VULKAN_DEVICE");
    if (want != NULL && *want == '\0')
        want = NULL;
    r = device_start(d, opt, log, log_user);
    if (r == JBI_VK_OK)
        r = create_instance(d, alloc, validation);
    if (r == JBI_VK_OK)
        r = choose_device(d, alloc, want);
    if (r == JBI_VK_OK)
        r = create_device(d, alloc);
    if (r != JBI_VK_OK)
        jbi_vk_device_close(d);
    return r;
}

int jbi_vk_devices(const jbi_vk_options *opt, const jbi_allocator *alloc,
                   void (*each)(void *user, const jbi_vk_desc *desc), void *user,
                   uint32_t *count, int *preferred)
{
    jbi_vk_device d;
    jbi_vk_desc desc;
    int chosen, r;

    *count = 0;
    *preferred = -1;
    r = device_start(&d, opt, NULL, NULL);
    if (r == JBI_VK_OK)
        r = create_instance(&d, alloc, 0);
    if (r == JBI_VK_OK)
        r = survey(&d, alloc, NULL, each, user, count, preferred, &chosen, &desc);
    jbi_vk_device_close(&d);
    return r;
}

int jbi_vk_device_idle(jbi_vk_device *d)
{
    VkResult r = VK_ERROR_UNKNOWN;

    for (int tries = 0; tries < 3 && r != VK_SUCCESS && r != VK_ERROR_DEVICE_LOST; ++tries)
        r = JBI_VK_TRY(d, DeviceWaitIdle, d->device);
    if (r == VK_ERROR_DEVICE_LOST) {
        jbi_vk_log(d, "jitterbug: the Vulkan device is lost; its objects are destroyed");
        return 1;
    }
    if (r != VK_SUCCESS)
        jbi_vk_log(d, "jitterbug: vkDeviceWaitIdle failed (Vulkan result %d)", (int)r);
    return r == VK_SUCCESS;
}

void jbi_vk_device_abandon(jbi_vk_device *d)
{
    jbi_vk_log(d, "jitterbug: the Vulkan device could not be shown idle, so its objects, the "
                  "device and the instance are left as they are (leaked) rather than "
                  "destroyed while it may still use them");
    if (d->messenger != VK_NULL_HANDLE)
        d->vk.DestroyDebugUtilsMessengerEXT(d->instance, d->messenger, NULL);
    d->messenger = VK_NULL_HANDLE;
    d->device = VK_NULL_HANDLE;
    d->instance = VK_NULL_HANDLE;
    d->lib = NULL; /* never unloaded regardless (dynlib.h) */
}

void jbi_vk_device_close(jbi_vk_device *d)
{
    /* A loader or driver that made an object but gives no function to
       destroy it (its table filled only up to the missing one: create_
       instance, create_device) leaves it, leaked, and the instance under
       a device left too: never a call through NULL. */
    int leave = 0;

    if (d->device != VK_NULL_HANDLE && d->vk.DestroyDevice != NULL)
        d->vk.DestroyDevice(d->device, NULL);
    else if (d->device != VK_NULL_HANDLE)
        leave = 1;
    if (d->messenger != VK_NULL_HANDLE && d->vk.DestroyDebugUtilsMessengerEXT != NULL)
        d->vk.DestroyDebugUtilsMessengerEXT(d->instance, d->messenger, NULL);
    if (d->instance != VK_NULL_HANDLE && (leave || d->vk.DestroyInstance == NULL))
        jbi_vk_log(d, "jitterbug: the Vulkan %s has no function to destroy it; left as it is "
                      "(leaked)", leave ? "device" : "instance");
    else if (d->instance != VK_NULL_HANDLE)
        d->vk.DestroyInstance(d->instance, NULL);
    if (d->lib != NULL)
        close_lib(d->lib);
    d->device = VK_NULL_HANDLE;
    d->messenger = VK_NULL_HANDLE;
    d->instance = VK_NULL_HANDLE;
    d->lib = NULL;
}

/* ------------------------------------------------------------------------ */
/* Buffers */

static int memory_type(const jbi_vk_device *d, uint32_t bits, VkMemoryPropertyFlags required,
                       VkMemoryPropertyFlags preferred)
{
    int pass;

    for (pass = 0; pass < 2; ++pass) {
        VkMemoryPropertyFlags want = pass == 0 ? required | preferred : required;

        for (uint32_t i = 0; i < d->mem.memoryTypeCount; ++i)
            if ((bits & (1u << i)) && (d->mem.memoryTypes[i].propertyFlags & want) == want)
                return (int)i;
    }
    return -1;
}

static int buffer_create(jbi_vk_device *d, jbi_vk_buffer *b, VkDeviceSize size,
                         VkBufferUsageFlags usage, VkMemoryPropertyFlags required,
                         VkMemoryPropertyFlags preferred, int scanout)
{
    VkBufferCreateInfo info;
    VkMemoryRequirements req;
    VkMemoryAllocateInfo mem;
    int type;
    VkResult r;

    memset(b, 0, sizeof *b);
    memset(&info, 0, sizeof info);
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    r = JBI_VK_TRY(d, CreateBuffer, d->device, &info, NULL, &b->buf);
    if (r != VK_SUCCESS) {
        b->buf = VK_NULL_HANDLE;
        return jbi_vk_result(r);
    }
    d->vk.GetBufferMemoryRequirements(d->device, b->buf, &req);
    type = -1;
    if (scanout && d->props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
        /* A shared-memory GPU may put its cacheable heap outside
           DEVICE_LOCAL even when both use the same physical RAM. */
        VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                     VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

        type = memory_type(d, req.memoryTypeBits, host, preferred);
    }
    int direct = type >= 0;

    if (!direct)
        type = memory_type(d, req.memoryTypeBits, required, preferred);
    if (type < 0) {
        jbi_vk_log(d, "jitterbug: no Vulkan memory type for a buffer of %llu bytes",
                   (unsigned long long)size);
        jbi_vk_buffer_destroy(d, b);
        return JBI_VK_UNSUPPORTED;
    }
    memset(&mem, 0, sizeof mem);
    mem.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mem.allocationSize = req.size;
    mem.memoryTypeIndex = (uint32_t)type;
    /* A failed call leaves its output undefined, so each handle is kept
       only once its call succeeded. */
    r = JBI_VK_TRY(d, AllocateMemory, d->device, &mem, NULL, &b->mem);
    if (r != VK_SUCCESS)
        b->mem = VK_NULL_HANDLE;
    if (r == VK_SUCCESS)
        r = JBI_VK_TRY(d, BindBufferMemory, d->device, b->buf, b->mem, 0);
    if (r == VK_SUCCESS && (direct || (required & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))) {
        r = JBI_VK_TRY(d, MapMemory, d->device, b->mem, 0, VK_WHOLE_SIZE, 0, &b->map);
        if (r != VK_SUCCESS)
            b->map = NULL;
        /* A plane is usable through the ordinary scanout shader
           even if its optional host mapping was refused. */
        if (direct && r == VK_ERROR_MEMORY_MAP_FAILED)
            r = VK_SUCCESS;
    }
    if (r != VK_SUCCESS) {
        jbi_vk_buffer_destroy(d, b);
        return jbi_vk_result(r);
    }
    b->size = size;
    b->alloc = req.size;
    b->coherent =
        !d->noncoherent &&
        (d->mem.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    return JBI_VK_OK;
}

int jbi_vk_buffer_create(jbi_vk_device *d, jbi_vk_buffer *b, VkDeviceSize size,
                         VkBufferUsageFlags usage, VkMemoryPropertyFlags required,
                         VkMemoryPropertyFlags preferred)
{
    return buffer_create(d, b, size, usage, required, preferred, 0);
}

int jbi_vk_plane_create(jbi_vk_device *d, jbi_vk_buffer *b, VkDeviceSize size,
                        VkBufferUsageFlags usage, int scanout)
{
    return buffer_create(d, b, size, usage, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, scanout);
}

void jbi_vk_buffer_destroy(jbi_vk_device *d, jbi_vk_buffer *b)
{
    if (b->map != NULL)
        d->vk.UnmapMemory(d->device, b->mem);
    if (b->buf != VK_NULL_HANDLE)
        d->vk.DestroyBuffer(d->device, b->buf, NULL);
    if (b->mem != VK_NULL_HANDLE)
        d->vk.FreeMemory(d->device, b->mem, NULL);
    memset(b, 0, sizeof *b);
}

/* A mapped range for flush or invalidate: [offset, offset + size) widened
   to whole nonCoherentAtomSize blocks (at least atom_min, for tests), its
   end the memory's (VK_WHOLE_SIZE) where the last block would pass it. */
static VkMappedMemoryRange mapped_range(const jbi_vk_device *d, const jbi_vk_buffer *b,
                                        VkDeviceSize offset, VkDeviceSize size)
{
    VkMappedMemoryRange m;
    VkDeviceSize atom = d->props.limits.nonCoherentAtomSize, end;

    atom = atom < 1 ? 1 : atom;
    atom = d->atom_min > atom ? d->atom_min : atom;
    end = (offset + size + atom - 1) / atom * atom;
    memset(&m, 0, sizeof m);
    m.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
    m.memory = b->mem;
    m.offset = offset - offset % atom;
    m.size = end >= b->alloc ? VK_WHOLE_SIZE : end - m.offset;
    if (d->sync_check != NULL)
        d->sync_check(d->sync_user, b, m.offset,
                      m.size == VK_WHOLE_SIZE ? b->alloc - m.offset : m.size);
    return m;
}

VkResult jbi_vk_buffer_flush(jbi_vk_device *d, const jbi_vk_buffer *b, VkDeviceSize offset,
                             VkDeviceSize size)
{
    VkMappedMemoryRange m;

    if (b->coherent || size == 0)
        return VK_SUCCESS;
    m = mapped_range(d, b, offset, size);
    return JBI_VK_TRY(d, FlushMappedMemoryRanges, d->device, 1, &m);
}

VkResult jbi_vk_buffer_invalidate(jbi_vk_device *d, const jbi_vk_buffer *b, VkDeviceSize offset,
                                  VkDeviceSize size)
{
    VkMappedMemoryRange m;

    if (b->coherent || size == 0)
        return VK_SUCCESS;
    m = mapped_range(d, b, offset, size);
    return JBI_VK_TRY(d, InvalidateMappedMemoryRanges, d->device, 1, &m);
}
