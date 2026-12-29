/*
 * jitterbug_vk: jitterbug's Vulkan backend, a library of its own beside
 * jitterbug (jitterbug.h). C99, and it also compiles as C++.
 *
 * A context made with it draws on a GPU, with Vulkan compute shaders, and
 * draws exactly the pixels the software backend draws: the same VRAM,
 * frames and read-backs at every scale (1x to 8x) and with every option,
 * so a program can move between the two at any time without a visible
 * difference. Everything in jitterbug.h works the same on it. (A later
 * release may add options only one of them has: Backends, jitterbug.h.)
 *
 *     jb_config cfg = {0};
 *     jb_result r;
 *     jb_context *jb;
 *
 *     cfg.backend = jb_vulkan;   (Vulkan, or JB_ERROR_UNSUPPORTED)
 *     cfg.backend_fallback = 1;  (or the software backend instead)
 *     jb = jb_create(&cfg, &r);
 *     if (jb != NULL)
 *         printf("drawing with %s\n", jb_backend_name(jb));
 *
 * Linking: CMake's find_package(jitterbug 1.0 REQUIRED COMPONENTS
 * vulkan) and the target jitterbug::vulkan, or pkg-config's jitterbug_vk;
 * either brings jitterbug too, which must be the same release
 * (jb_config.backend).
 * jitterbug never loads or links this library itself, and this library
 * does not link Vulkan: it opens the Vulkan loader (libvulkan.so.1, or
 * libvulkan.1.dylib, vulkan-1.dll) when a context is made, so a program
 * linking it starts on a system without Vulkan, where jb_vulkan fails
 * with JB_ERROR_UNSUPPORTED and backend_fallback gives the software
 * backend. A WebAssembly build (emscripten) has no Vulkan at all, and
 * there this library is a stub with the same header, target, package
 * component and functions: jb_vulkan always fails with
 * JB_ERROR_UNSUPPORTED, jb_vulkan_devices finds no Vulkan,
 * jb_vulkan_context_device finds no context on it and
 * jb_vulkan_pipeline_cache reports JB_ERROR_UNSUPPORTED for a valid
 * size pointer. One program links it on every platform.
 *
 * What it needs: a device with Vulkan 1.2, shaderInt64 and
 * timelineSemaphore, and a compute queue; and above 1x, storage buffers
 * of 1 MB x scale x scale (maxStorageBufferRange: every Vulkan device
 * holds 8x's 64 MB). Without them jb_create fails with
 * JB_ERROR_UNSUPPORTED (and jb_set_scale too, with the old scale and its
 * picture kept), and the log says what is missing.
 *
 * Choosing the device: among the devices with what it needs, a discrete
 * GPU first, then an integrated one, a virtual one, a CPU one, and the
 * loader's order among equals (the device jb_vulkan_devices marks
 * preferred). A program can name another in jb_config.backend_device, and
 * a user in JB_VULKAN_DEVICE (below); the field wins over the variable.
 * Either is read, a selector, in this order:
 *   - exactly 32 hexadecimal digits, in any case: a device's id
 *     (jb_vulkan_device.id), even when they are all decimal digits; an id
 *     that two devices in the list both have is ambiguous, and
 *     JB_ERROR_UNSUPPORTED (the log says so): name the device by its
 *     index instead;
 *   - else decimal digits alone: its index in the loader's list (digits
 *     alone are always an index, never a part of a name);
 *   - else a part of its name, case-sensitive: the first device in the
 *     list whose name contains it.
 * The device named is found by that alone, and is then the only one
 * tried: none, an ambiguous id, or a device without what is needed is
 * JB_ERROR_UNSUPPORTED, and backend_fallback then gives the software
 * backend. Nothing about another device can fail a selection. Each context
 * opens its own Vulkan instance and device, so contexts stay independent
 * (Threads, jitterbug.h). jb_vulkan_context_device says which device a
 * context is on.
 *
 * An id is a preference to save, at best: Vulkan does not promise that a
 * device keeps its deviceUUID across driver updates or other changes to
 * the system, and the device may be gone. A program with a saved id that
 * no longer finds a device (jb_create JB_ERROR_UNSUPPORTED, or no row of
 * jb_vulkan_devices with that id) drops it: backend_device NULL or "",
 * which is the automatic choice (the ranking) when JB_VULKAN_DEVICE is
 * unset or empty too (a user's JB_VULKAN_DEVICE otherwise takes over); or
 * it keeps the id and sets backend_fallback to be
 * given the software backend instead.
 *
 *     jb_vulkan_device gpus[8];
 *     int n = jb_vulkan_devices(gpus, 8, NULL), i;
 *
 *     for (i = 0; i < n && i < 8; ++i)
 *         if (gpus[i].usable)
 *             printf("%s%s\n", gpus[i].name, gpus[i].preferred ? " (default)" : "");
 *     cfg.backend_device = saved_id;   (a gpus[i].id kept from an earlier run)
 *
 * Environment variables, read when a context is made:
 *   JB_VULKAN_DEVICE      the device to use, as above, where
 *                         jb_config.backend_device names none.
 *   JB_VULKAN_VALIDATION  1: run with Khronos' validation layer, its
 *                         synchronisation validation included, and give
 *                         every warning and error it reports to the log,
 *                         errors beginning "jitterbug: Vulkan validation
 *                         error: ". With no log they go to stderr, all
 *                         but the Vulkan loader's general warnings. For
 *                         developing jitterbug: without the layer it is
 *                         JB_ERROR_UNSUPPORTED.
 *   JB_VULKAN_LOADER      the Vulkan loader to open instead of automatic
 *                         search, a file name or a path (on Windows read
 *                         as UTF-16, long paths included); authoritative,
 *                         failing with no further loader search if it
 *                         cannot be opened or lacks vkGetInstanceProcAddr
 *                         (jb_config.backend_fallback still falls back to
 *                         software on JB_ERROR_UNSUPPORTED). Without it,
 *                         automatic search skips and closes any candidate
 *                         without vkGetInstanceProcAddr (logged) and stops
 *                         once a candidate with vkGetInstanceProcAddr is
 *                         accepted, even if later Vulkan initialisation
 *                         fails: trying the platform's loader first (on
 *                         Windows vulkan-1.dll from System32 alone,
 *                         redirected to SysWOW64 for a 32-bit process on
 *                         64-bit Windows, never from the program's
 *                         directory, the current one or PATH; on macOS
 *                         directory by directory in @rpath, /usr/local/lib
 *                         and /opt/homebrew/lib (with DYLD_LIBRARY_PATH
 *                         as a separate dyld override checked first),
 *                         trying libvulkan.1.dylib then libvulkan.dylib in
 *                         each, never the current directory for these
 *                         built-in candidates; elsewhere libvulkan.so.1
 *                         then libvulkan.so), then the one the build was
 *                         given (CMake JB_VULKAN_LOADER_DEFAULT, as the
 *                         flake's native Vulkan-enabled packages are, for
 *                         a loader on no library path), and on macOS, if
 *                         still none is found, libMoltenVK.dylib in those
 *                         same three directories (opened directly, with no
 *                         layers).
 * Empty is the same as unset.
 *
 * After creation: a device that fails (lost, or out of memory in a
 * submission) is reported to the log once, and from then on jb_check and a
 * valid jb_end_frame return JB_ERROR_DEVICE_LOST whenever no earlier
 * failure is latched (jitterbug.h, jb_check); the context draws nothing
 * more, and reads back and shows zeros. A device reset by its driver (a
 * submission running too long, a driver update) is the usual cause; a new
 * context starts on it afresh.
 */
#ifndef JITTERBUG_VK_H
#define JITTERBUG_VK_H

#include <jitterbug.h>

#ifdef __cplusplus
extern "C" {
#endif

/* JB_VK_API marks what the shared library exports, as JB_API does for
 * jitterbug. Define JB_VK_SHARED when using it as a DLL on Windows. */
#if defined(_WIN32) && defined(JB_VK_BUILD_SHARED)
#define JB_VK_API __declspec(dllexport)
#elif defined(_WIN32) && defined(JB_VK_SHARED)
#define JB_VK_API __declspec(dllimport)
#elif defined(__GNUC__)
#define JB_VK_API __attribute__((visibility("default")))
#else
#define JB_VK_API
#endif

/*
 * The Vulkan backend's entry point, for jb_config.backend (a
 * jb_backend_fn): jb_create calls it, and a program never does. A context
 * made with it is on Vulkan (jb_backend gives JB_BACKEND_VULKAN), or
 * jb_create fails: JB_ERROR_UNSUPPORTED for no Vulkan loader, no device
 * with what the backend needs (above), a scale whose VRAM the device
 * cannot hold (a limit, or the driver refusing it), a driver that will not
 * start, or a jitterbug of another release; JB_ERROR_OUT_OF_MEMORY when host memory (jb_config.alloc, or
 * the driver's) or device memory runs out. It never falls back by itself:
 * jb_config.backend_fallback does that, for JB_ERROR_UNSUPPORTED only.
 */
JB_VK_API void JB_CALL jb_vulkan(jb_backend_request *request);

/* The kinds of device (jb_vulkan_device.type), numbered as Vulkan's
   VkPhysicalDeviceType. */
enum {
    JB_VULKAN_TYPE_OTHER = 0,
    JB_VULKAN_TYPE_INTEGRATED = 1, /* a GPU sharing the CPU's memory */
    JB_VULKAN_TYPE_DISCRETE = 2,   /* a GPU of its own */
    JB_VULKAN_TYPE_VIRTUAL = 3,    /* a GPU in a virtual machine */
    JB_VULKAN_TYPE_CPU = 4         /* drawn on the CPU (lavapipe, SwiftShader) */
};

/*
 * A Vulkan device, as jb_vulkan_devices and jb_vulkan_context_device give
 * it. Everything is in the struct: nothing to free.
 *
 *   name       as its driver names it ("AMD Radeon 610M (RADV GFX1036)"),
 *              the name in jb_backend_name after "Vulkan: ".
 *   id         its deviceUUID as 32 lowercase hexadecimal digits, which
 *              does not depend on the loader's order: a preference a
 *              program can keep (a setting) and give to
 *              jb_config.backend_device later, at best ("An id is a
 *              preference to save", above: it may change or be gone, and
 *              two rows may share one, which then names neither). "" for a
 *              device older than Vulkan 1.1, which has none (and is not
 *              usable).
 *   index      its place in the loader's list, from 0: what
 *              JB_VULKAN_DEVICE and jb_config.backend_device take as
 *              digits. It may change when devices or drivers do.
 *   type       JB_VULKAN_TYPE_*.
 *   vendor_id, device_id
 *              the PCI vendor and device ids the driver reports (0x1002
 *              AMD, 0x10de NVIDIA, 0x8086 Intel), or the driver's own.
 *   usable     not 0 when the device meets what the backend requires
 *              (above: Vulkan 1.2, shaderInt64, timelineSemaphore, a
 *              compute queue, the limits Vulkan guarantees), as far as
 *              its driver reports them. No device is made and no device
 *              memory taken to find out, so jb_create may still fail on
 *              it (out of memory, a driver that will not start).
 *   unusable   "" when usable; else a short constant text saying what it
 *              lacks ("shaderInt64", "Vulkan 1.2"), as the log says it,
 *              valid while this library is loaded.
 *   max_scale  the largest jb_config.scale, 1 to 8 (more, if a later
 *              release draws at higher scales), whose scaled VRAM its
 *              storage buffers hold (maxStorageBufferRange): every Vulkan
 *              device holds 8. 0 when not usable. Memory may still run
 *              short at a scale it allows.
 *   preferred  not 0 for the one device jb_vulkan chooses when nothing
 *              names one (neither jb_config.backend_device nor
 *              JB_VULKAN_DEVICE): the first usable one of the best type.
 *              None is preferred when none is usable.
 */
typedef struct jb_vulkan_device {
    char name[256];
    char id[33];
    int index;
    int type;
    uint32_t vendor_id;
    uint32_t device_id;
    int usable;
    const char *unusable;
    int max_scale;
    int preferred;
} jb_vulkan_device;

/*
 * The Vulkan devices this system has, in the loader's order, for a
 * program to show or to choose from (jb_config.backend_device): a probe
 * of what each device reports, not a trial (usable, above). Fills
 * devices[0] to devices[min(count, capacity) - 1] and returns count, how
 * many there are, which may be more than capacity: devices NULL with
 * capacity 0 only counts them. The list is whole or not given: one that
 * grows while it is read is read again, a few times. *result (when result
 * is not NULL) gets JB_OK, even with no device; or, returning 0,
 * JB_ERROR_UNSUPPORTED for no Vulkan loader or no instance (no driver the
 * loader can use, a loader older than Vulkan 1.2) or a list that never
 * stopped changing, JB_ERROR_OUT_OF_MEMORY, or JB_ERROR_INVALID_ARGUMENT
 * for capacity negative, or above 0 with devices NULL. On failure the
 * entries are left in no particular state.
 *
 * It opens the Vulkan loader (JB_VULKAN_LOADER as a context does) and an
 * instance of its own, without validation (JB_VULKAN_VALIDATION is not
 * read) and makes no device, so no device memory is allocated (a little
 * host memory is, as scratch for what the drivers report); before it
 * returns it destroys the instance and releases its reference to the
 * loader. A call takes as long as the loader and drivers take to start,
 * so a program calls it when it shows its settings, not every frame.
 * Memory comes from the C library (malloc), the loader's and the drivers'
 * their own; nothing is logged. Like everything here it keeps no state,
 * and it may be called from any thread.
 */
JB_VK_API int JB_CALL jb_vulkan_devices(jb_vulkan_device *devices, int capacity,
                                        jb_result *result);

/*
 * The device a context draws on, in *device, as jb_vulkan_devices gives it
 * (usable, and its index as when the context was made; preferred when it
 * is the device the automatic choice would have made, and 0 too when that
 * could not be told: for a device named by backend_device or
 * JB_VULKAN_DEVICE the other devices are examined afterwards without
 * allocating anything, and one that would need memory to examine leaves
 * it untold).
 * JB_OK; JB_ERROR_UNSUPPORTED for a context that is not on Vulkan (made on
 * the software backend, or given it by backend_fallback), one whose
 * jitterbug is of another release, and jb NULL; JB_ERROR_INVALID_ARGUMENT
 * for device NULL. The context being const, a failure is not latched
 * (jb_check). jb must come from the jitterbug this library is linked
 * with: a context from another copy of the library is undefined
 * behaviour. It makes no Vulkan call, so it answers after the device has
 * failed too (jb_check).
 */
JB_VK_API jb_result JB_CALL jb_vulkan_context_device(const jb_context *jb,
                                                     jb_vulkan_device *device);

/*
 * Optional Vulkan-specific creation options, passed as backend_options to
 * jb_create_ex (jitterbug.h) with config->backend = jb_vulkan. Zero the
 * whole struct ({0}) before setting fields; NULL for backend_options is
 * all zero. Read only during jb_create_ex.
 *
 *   pipeline_cache       initial Vulkan pipeline cache bytes previously
 *                        returned by jb_vulkan_pipeline_cache (NULL for an
 *                        empty cache). Passing a saved cache avoids
 *                        repeating SPIR-V shader translation and may speed
 *                        up pipeline creation on platforms without an
 *                        automatic driver disk cache (such as iOS /
 *                        MoltenVK). The bytes must originate from a prior
 *                        jb_vulkan_pipeline_cache call (matching Vulkan's
 *                        VkPipelineCacheCreateInfo contract); genuine
 *                        caches from another driver, device or release are
 *                        safely ignored by Vulkan.
 *   pipeline_cache_size  length of pipeline_cache in bytes (0 with NULL;
 *                        nonzero with pipeline_cache NULL refuses the
 *                        backend with JB_ERROR_UNSUPPORTED, or falls back
 *                        to software with jb_config.backend_fallback).
 */
typedef struct jb_vulkan_options {
    const void *pipeline_cache;
    size_t pipeline_cache_size;
} jb_vulkan_options;

/*
 * Retrieves the Vulkan pipeline cache bytes built for a context (covering
 * every compute pipeline created so far, including any added by
 * jb_set_scale or jb_set_depth_export), to save to disk and pass back in
 * jb_vulkan_options.pipeline_cache on a later run.
 *
 *   - With data NULL: writes the cache size in bytes to *size and returns
 *     JB_OK (0 bytes is valid if the driver has nothing cached).
 *   - With data not NULL: copies the cache bytes into data (up to *size
 *     bytes), updates *size to the bytes written, and returns JB_OK; or
 *     updates *size to the required size and returns
 *     JB_ERROR_OUT_OF_MEMORY if the buffer is too small.
 *
 * Errors: JB_ERROR_INVALID_ARGUMENT for size NULL; JB_ERROR_UNSUPPORTED
 * for a context not on Vulkan (including the WebAssembly stub), a driver
 * that does not support pipeline caching, a context of another release, or
 * jb NULL; JB_ERROR_DEVICE_LOST once the device has failed;
 * JB_ERROR_OUT_OF_MEMORY when the buffer is too small or host memory runs
 * out. The context being const, a failure is not latched.
 */
JB_VK_API jb_result JB_CALL jb_vulkan_pipeline_cache(const jb_context *jb, void *data,
                                                     size_t *size);

#ifdef __cplusplus
}
#endif

#endif /* JITTERBUG_VK_H */
