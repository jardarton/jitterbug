/*
 * jitterbug_vk: jitterbug's Vulkan backend, a library of its own beside
 * jitterbug (jitterbug.h). C99, and it also compiles as C++.
 *
 * A context made with it draws on a GPU, with Vulkan compute shaders, and
 * draws exactly the pixels the software backend draws: the same VRAM,
 * frames and read-backs at every scale (1x to 8x) and with every option,
 * so a program can move between the two at any time without a visible
 * difference. Everything in jitterbug.h works the same on it.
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
 * Linking: CMake's find_package(jitterbug 0.3 REQUIRED COMPONENTS vulkan)
 * and the target jitterbug::vulkan, or pkg-config's jitterbug_vk; either
 * brings jitterbug too, which must be the same release (jb_config.backend).
 * jitterbug never loads or links this library itself, and this library
 * does not link Vulkan: it opens the Vulkan loader (libvulkan.so.1, or
 * libvulkan.1.dylib, vulkan-1.dll) when a context is made, so a program
 * linking it starts on a system without Vulkan, where jb_vulkan fails
 * with JB_ERROR_UNSUPPORTED and backend_fallback gives the software
 * backend.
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
 * loader's order among equals. Each context opens its own Vulkan instance
 * and device, so contexts stay independent (Threads, jitterbug.h).
 *
 * Environment variables, read when a context is made:
 *   JB_VULKAN_DEVICE      the device to use instead: a decimal number is
 *                         its index in the loader's list, anything else a
 *                         part of its name (case-sensitive; the first
 *                         device whose name contains it). That device
 *                         alone is tried: missing, or without what is
 *                         needed, is JB_ERROR_UNSUPPORTED.
 *   JB_VULKAN_VALIDATION  1: run with Khronos' validation layer, its
 *                         synchronisation validation included, and give
 *                         every message it reports to the log (to stderr
 *                         when there is no log), errors beginning
 *                         "jitterbug: Vulkan validation error: ". For
 *                         developing jitterbug: without the layer it is
 *                         JB_ERROR_UNSUPPORTED.
 *   JB_VULKAN_LOADER      the Vulkan loader to open instead of the
 *                         platform's, a file name or a path (on Windows
 *                         read as UTF-16, long paths included). Without
 *                         it the platform's names are tried (on Windows
 *                         vulkan-1.dll from System32 alone, never from
 *                         the program's directory, the current one or
 *                         PATH), then the one the build was given (CMake
 *                         JB_VULKAN_LOADER_DEFAULT, as the flake's
 *                         packages are, for a loader on no library path).
 * Empty is the same as unset.
 *
 * After creation: a device that fails (lost, or out of memory in a
 * submission) is reported to the log once, and jb_check and jb_end_frame
 * report JB_ERROR_DEVICE_LOST from then on (jitterbug.h, jb_check); the
 * context draws nothing more, and reads back and shows zeros. A device
 * reset by its driver (a submission running too long, a driver update) is
 * the usual cause; a new context starts on it afresh.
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
JB_VK_API void jb_vulkan(jb_backend_request *request);

#ifdef __cplusplus
}
#endif

#endif /* JITTERBUG_VK_H */
