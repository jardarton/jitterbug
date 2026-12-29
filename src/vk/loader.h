/*
 * The Vulkan backend's own loader and device (loader.c): libvulkan opened
 * at run time, the functions the backend calls looked up into tables of
 * the backend's own, an instance and a device for Vulkan 1.2 with
 * shaderInt64 and timelineSemaphore, and one compute queue.
 *
 * Why not link libvulkan, or use volk: linking would make every program
 * that links jitterbug_vk fail to start where there is no Vulkan, and
 * volk keeps its function pointers in writable globals, which the library
 * has none of (tests/exports.cmake). Here each backend has its tables, so
 * contexts on different threads (include/jitterbug.h) create and use
 * theirs independently; opening a library is reference-counted and
 * thread-safe.
 *
 * libvulkan (vulkan-1.dll on Windows) is opened through dynlib.h: every
 * symbol resolved up front, none put in the global namespace, and the
 * library never unloaded (RTLD_NODELETE, or a pinned module on Windows),
 * so that LeakSanitizer can still name its frames at exit
 * (tests/lsan.supp suppresses the driver's own leaks by them).
 */
#ifndef JBI_VK_LOADER_H
#define JBI_VK_LOADER_H

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "core/alloc.h"
#include "core/config.h"
#include "core/printf.h"
#include "vk/vk.h"

/* Functions from vkGetInstanceProcAddr(NULL, ...). */
#define JBI_VK_GLOBAL_FNS(X)                                                                   \
    X(CreateInstance)                                                                          \
    X(EnumerateInstanceLayerProperties)                                                        \
    X(EnumerateInstanceExtensionProperties)

/* From the instance. */
#define JBI_VK_INSTANCE_FNS(X)                                                                 \
    X(DestroyInstance)                                                                         \
    X(EnumeratePhysicalDevices)                                                                \
    X(GetPhysicalDeviceProperties)                                                             \
    X(GetPhysicalDeviceProperties2)                                                            \
    X(GetPhysicalDeviceFeatures2)                                                              \
    X(GetPhysicalDeviceQueueFamilyProperties)                                                  \
    X(GetPhysicalDeviceMemoryProperties)                                                       \
    X(EnumerateDeviceExtensionProperties)                                                      \
    X(CreateDevice)                                                                            \
    X(GetDeviceProcAddr)

/* From the device (vkGetDeviceProcAddr). */
#define JBI_VK_DEVICE_FNS(X)                                                                   \
    X(DestroyDevice)                                                                           \
    X(DeviceWaitIdle)                                                                          \
    X(GetDeviceQueue)                                                                          \
    X(QueueSubmit)                                                                             \
    X(CreateBuffer)                                                                            \
    X(DestroyBuffer)                                                                           \
    X(GetBufferMemoryRequirements)                                                             \
    X(AllocateMemory)                                                                          \
    X(FreeMemory)                                                                              \
    X(BindBufferMemory)                                                                        \
    X(MapMemory)                                                                               \
    X(UnmapMemory)                                                                             \
    X(FlushMappedMemoryRanges)                                                                 \
    X(InvalidateMappedMemoryRanges)                                                            \
    X(CreateShaderModule)                                                                      \
    X(DestroyShaderModule)                                                                     \
    X(CreateDescriptorSetLayout)                                                               \
    X(DestroyDescriptorSetLayout)                                                              \
    X(CreatePipelineLayout)                                                                    \
    X(DestroyPipelineLayout)                                                                   \
    X(CreatePipelineCache)                                                                     \
    X(DestroyPipelineCache)                                                                    \
    X(GetPipelineCacheData)                                                                    \
    X(CreateComputePipelines)                                                                  \
    X(DestroyPipeline)                                                                         \
    X(CreateDescriptorPool)                                                                    \
    X(DestroyDescriptorPool)                                                                   \
    X(AllocateDescriptorSets)                                                                  \
    X(UpdateDescriptorSets)                                                                    \
    X(CreateCommandPool)                                                                       \
    X(DestroyCommandPool)                                                                      \
    X(ResetCommandPool)                                                                        \
    X(AllocateCommandBuffers)                                                                  \
    X(BeginCommandBuffer)                                                                      \
    X(EndCommandBuffer)                                                                        \
    X(CmdBindPipeline)                                                                         \
    X(CmdBindDescriptorSets)                                                                   \
    X(CmdPushConstants)                                                                        \
    X(CmdDispatch)                                                                             \
    X(CmdPipelineBarrier)                                                                      \
    X(CmdCopyBuffer)                                                                           \
    X(CmdFillBuffer)                                                                           \
    X(CreateSemaphore)                                                                         \
    X(DestroySemaphore)                                                                        \
    X(WaitSemaphores)                                                                          \
    X(GetSemaphoreCounterValue)

/* One backend's tables: vk.Name is vkName. */
typedef struct jbi_vk_fns {
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
#define JBI_VK_FN_(name) PFN_vk##name name;
    JBI_VK_GLOBAL_FNS(JBI_VK_FN_)
    JBI_VK_INSTANCE_FNS(JBI_VK_FN_)
    JBI_VK_DEVICE_FNS(JBI_VK_FN_)
#undef JBI_VK_FN_
    /* With validation (VK_EXT_debug_utils). */
    PFN_vkCreateDebugUtilsMessengerEXT CreateDebugUtilsMessengerEXT;
    PFN_vkDestroyDebugUtilsMessengerEXT DestroyDebugUtilsMessengerEXT;
} jbi_vk_fns;

struct jbi_vk_buffer;

/* A device's id: its deviceUUID as lowercase hexadecimal digits. */
enum { JBI_VK_ID_CHARS = 2 * VK_UUID_SIZE };

/*
 * One physical device as the backend sees it (loader.c, "The device"):
 * what jitterbug_vk.h's jb_vulkan_device is made from, and what the
 * choice of a device is made on.
 */
typedef struct jbi_vk_desc {
    VkPhysicalDevice phys;
    VkPhysicalDeviceProperties props;
    /* deviceUUID (VkPhysicalDeviceIDProperties), JBI_VK_ID_CHARS digits;
       "" for a device older than Vulkan 1.1, which has none. */
    char id[JBI_VK_ID_CHARS + 1];
    uint32_t index;  /* in the loader's list */
    uint32_t family; /* its compute queue family, when why is NULL */
    /* NULL when it has what the backend needs, else what it lacks, a
       constant string ("shaderInt64"). */
    const char *why;
} jbi_vk_desc;

/* The device a backend runs on. Its address is the validation callback's
   user data, so it must not move while open. */
typedef struct jbi_vk_device {
    void *lib; /* the loader (jbi_dynlib_open) */
    jbi_vk_fns vk;
    VkInstance instance;
    VkDebugUtilsMessengerEXT messenger;
    VkPhysicalDevice phys;
    VkPhysicalDeviceProperties props;
    VkPhysicalDeviceMemoryProperties mem;
    VkDevice device;
    VkQueue queue;
    uint32_t family;
    /* The chosen device's id and index (jbi_vk_desc), and whether it is
       the one the backend prefers when nothing names one. */
    char id[JBI_VK_ID_CHARS + 1];
    uint32_t index;
    int preferred;
    jbi_log_fn log;
    void *log_user;
    long validation_errors;
    /* Tests only (jbi_vk_options.check_sync): host-visible memory taken
       for not coherent, flushes and invalidates rounded to this atom at
       least, and each range handed to sync_check first. */
    int noncoherent;
    VkDeviceSize atom_min;
    void (*sync_check)(void *user, const struct jbi_vk_buffer *b, VkDeviceSize offset,
                       VkDeviceSize size);
    void *sync_user;
#ifdef JBI_VK_FAULT_HOOK
    /* Calls made to fail (vk.h, jbi_vk_fault), each with its count. */
    jbi_vk_fault faults[JBI_VK_FAULTS];
    int fault_calls[JBI_VK_FAULTS];
    int nfaults;
    VkResult injected; /* what jbi_vk_faulted last made a call return */
#endif
} jbi_vk_device;

/*
 * Every call whose failure the backend handles goes through JBI_VK_TRY.
 * In the build the tests make failures with (JBI_VK_FAULT_HOOK, set only
 * for jitterbug_vk_faults: CMakeLists.txt) it first asks jbi_vk_faulted
 * whether this call of vk<name> is one made to fail (vk.h,
 * jbi_vk_fault), counting the call, and returns d->injected instead of
 * making it if so. In every other build, jitterbug_vk included, it is the
 * call and nothing else: no hook in the dispatch.
 */
#ifdef JBI_VK_FAULT_HOOK
int jbi_vk_faulted(jbi_vk_device *d, const char *name);
#define JBI_VK_TRY(d, name, ...)                                                               \
    (jbi_vk_faulted((d), #name) ? (d)->injected : (d)->vk.name(__VA_ARGS__))
#define JBI_VK_FAULTED(d, name) jbi_vk_faulted((d), name)
#define JBI_VK_INJECTED(d) ((d)->injected)
#else
#define JBI_VK_TRY(d, name, ...) ((d)->vk.name(__VA_ARGS__))
#define JBI_VK_FAULTED(d, name) 0
#define JBI_VK_INJECTED(d) VK_SUCCESS
#endif

/* Opens the loader, the instance and the device; JBI_VK_OK, or
   JBI_VK_UNSUPPORTED or JBI_VK_NO_MEMORY with everything opened closed
   again (and the reason logged). Host arrays come from alloc. */
int jbi_vk_device_open(jbi_vk_device *d, const jbi_vk_options *opt, const jbi_allocator *alloc,
                       jbi_log_fn log, void *log_user);
/* opt's faults (vk.h, jbi_vk_fault) made d's: JBI_VK_OK, or
   JBI_VK_UNSUPPORTED (logged) in a build without the fault hook. */
int jbi_vk_device_faults(jbi_vk_device *d, const jbi_vk_options *opt);
/*
 * jb_vulkan_devices' work (entry.c): the loader opened as
 * jbi_vk_device_open opens it (opt->loader, else JB_VULKAN_LOADER, else
 * the platform's; opt NULL for none, its faults made as there), an
 * instance without validation, and every device it has described, in
 * the loader's order, to each(user, desc) (each NULL for none); then all
 * of it closed. *count gets how many there are, *preferred the index of
 * the one the backend chooses when nothing names one, or -1 for none.
 * Returns JBI_VK_OK, or JBI_VK_UNSUPPORTED (no loader, no instance) or
 * JBI_VK_NO_MEMORY. Host arrays come from alloc; nothing is logged.
 */
int jbi_vk_devices(const jbi_vk_options *opt, const jbi_allocator *alloc,
                   void (*each)(void *user, const jbi_vk_desc *desc), void *user,
                   uint32_t *count, int *preferred);
/* Closes what jbi_vk_device_open opened; harmless on a zeroed device.
   Only when nothing submitted to the device may still be running (none
   was, or jbi_vk_device_idle said so). */
void jbi_vk_device_close(jbi_vk_device *d);
/* Whether the device is idle: vkDeviceWaitIdle succeeded, at the third try
   at most, or the device is lost (VK_ERROR_DEVICE_LOST, which is not
   tried again): a lost device runs nothing more, and its objects, the
   device and the instance may then be destroyed (the Vulkan
   specification, "Lost Device"). Any other failure leaves completion
   uncertain: not idle. */
int jbi_vk_device_idle(jbi_vk_device *d);
/*
 * Lets go of a device that could not be shown idle without destroying it
 * (vk.c, "Teardown"): the debug messenger is destroyed, which is valid at
 * any time and stops the layer calling back into d; the device, the
 * objects made on it, the instance and the loader stay, leaked, and that
 * is logged.
 */
void jbi_vk_device_abandon(jbi_vk_device *d);

/* JBI_VK_NO_MEMORY for the results that mean memory ran out, else
   JBI_VK_UNSUPPORTED. */
int jbi_vk_result(VkResult r);

/* A message through the log, if there is one. */
void jbi_vk_log(const jbi_vk_device *d, const char *fmt, ...)
    JBI_PRINTF(2, 3)
    ;

/* A buffer with memory of its own, mapped for good when host-visible. */
typedef struct jbi_vk_buffer {
    VkBuffer buf;
    VkDeviceMemory mem;
    VkDeviceSize size;
    VkDeviceSize alloc; /* its memory's size, at least size */
    void *map;    /* NULL unless host-visible */
    int coherent; /* host-coherent: no flush or invalidate */
} jbi_vk_buffer;

/*
 * A buffer of size bytes for usage, in memory with every flag of
 * required and, where some memory type has them, those of preferred.
 * Returns JBI_VK_OK or why not (with nothing left allocated).
 */
int jbi_vk_buffer_create(jbi_vk_device *d, jbi_vk_buffer *b, VkDeviceSize size,
                         VkBufferUsageFlags usage, VkMemoryPropertyFlags required,
                         VkMemoryPropertyFlags preferred);
/* An active colour plane. For small planes, scanout requests an
   optional cacheable mapping on integrated devices. */
int jbi_vk_plane_create(jbi_vk_device *d, jbi_vk_buffer *b, VkDeviceSize size,
                        VkBufferUsageFlags usage, int scanout);
void jbi_vk_buffer_destroy(jbi_vk_device *d, jbi_vk_buffer *b);
/* Makes host writes to [offset, offset + size) visible to the device
   (vkFlushMappedMemoryRanges where the memory is not coherent), or device
   writes visible to the host (invalidate). The range given to Vulkan is
   that one widened to whole nonCoherentAtomSize blocks, the last one
   ending at the memory's end where it would pass it: all of each block
   counts as accessed, so no other range in one of them may be written by
   the device meanwhile (vk_state.h, the marks' slots). */
VkResult jbi_vk_buffer_flush(jbi_vk_device *d, const jbi_vk_buffer *b, VkDeviceSize offset,
                             VkDeviceSize size);
VkResult jbi_vk_buffer_invalidate(jbi_vk_device *d, const jbi_vk_buffer *b, VkDeviceSize offset,
                                  VkDeviceSize size);

#endif
