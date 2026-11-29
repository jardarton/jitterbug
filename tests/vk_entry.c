/*
 * vk_entry: the Vulkan backend's entry point (src/vk/entry.c: jb_vulkan,
 * and jbi_vk_request with options) as jb_create meets it, in what the
 * public API alone cannot bring about (api_backend.c does the rest). Built
 * from the library's sources with the fault build of the backend
 * (jitterbug_vk_faults), on lavapipe:
 *   - jb_vulkan(NULL) does nothing; a request of another release is
 *     refused (status unsupported, backend_version this release's) before
 *     anything after the members every release shares is read or written;
 *   - device memory running out at creation (vkAllocateMemory failing
 *     with VK_ERROR_OUT_OF_DEVICE_MEMORY after each number of successful
 *     calls in turn) is JB_ERROR_OUT_OF_MEMORY from jb_create, forced or
 *     with jb_config.backend_fallback, which never gives the software
 *     backend for it, until the device has what it needs;
 *   - host memory running out in the driver (vkCreateDevice failing with
 *     VK_ERROR_OUT_OF_HOST_MEMORY) likewise;
 *   - a driver that will not start (vkCreateInstance failing with
 *     VK_ERROR_INITIALIZATION_FAILED or VK_ERROR_INCOMPATIBLE_DRIVER) is
 *     JB_ERROR_UNSUPPORTED forced, and the software backend with the
 *     fallback;
 *   - the loader: JB_VULKAN_LOADER naming one that is not there is
 *     unsupported, and an option naming one overrides it.
 *
 *   test_vk_entry [--validation]
 */
#define _POSIX_C_SOURCE 200809L /* setenv */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jitterbug.h>
#include <jitterbug_vk.h>

#include "core/config.h"
#include "vk/vk.h"

enum {
    VK_OOM_HOST = -1,   /* VK_ERROR_OUT_OF_HOST_MEMORY */
    VK_OOM_DEVICE = -2, /* VK_ERROR_OUT_OF_DEVICE_MEMORY */
    VK_INIT_FAILED = -3,
    VK_INCOMPATIBLE = -9
};

static int failures, checks;

static void check(const char *what, long got, long want)
{
    ++checks;
    if (got != want) {
        ++failures;
        printf("FAIL %s: got %ld, want %ld\n", what, got, want);
    }
}

static char logged[8192];

static void log_fn(void *user, const char *message)
{
    size_t n = strlen(logged);

    (void)user;
    /* Validation errors printed, which the test fails on. */
    if (strstr(message, "Vulkan validation error") != NULL)
        printf("log: %s\n", message);
    snprintf(logged + n, sizeof logged - n, "%s\n", message);
}

/* The options the entry point below passes. */
static jbi_vk_options opt;
static jbi_vk_fault fault;
static int validation;

static void faulty_vulkan(jb_backend_request *req)
{
    jbi_vk_request(req, &opt);
}

static void set_fault(const char *call, int skip, int result)
{
    memset(&opt, 0, sizeof opt);
    opt.validation = validation;
    fault.call = call;
    fault.skip = skip;
    fault.result = result;
    opt.faults = call != NULL ? &fault : NULL;
    opt.nfaults = call != NULL;
}

static jb_context *create(int fallback, jb_result *r)
{
    jb_config c;

    memset(&c, 0, sizeof c);
    c.log = log_fn;
    c.backend = faulty_vulkan;
    c.backend_fallback = fallback;
    logged[0] = '\0';
    return jb_create(&c, r);
}

static void test_requests(void)
{
    jb_backend_request req;
    jbi_backend *poison = (jbi_backend *)&req;

    jb_vulkan(NULL);
    memset(&req, 0, sizeof req);
    req.version = JB_VERSION + 1;
    req.backend_version = 0;
    req.status = -7;
    req.config = (const jbi_config *)poison; /* must not be read */
    req.backend = poison;
    req.scale = -5;
    jb_vulkan(&req);
    check("another release: unsupported", req.status, JBI_CREATE_UNSUPPORTED);
    check("another release: says its own", req.backend_version, JB_VERSION);
    check("another release: backend untouched", req.backend == poison, 1);
    check("another release: scale untouched", req.scale, -5);
}

/* Creation with a call failing after each number of good ones in turn,
   forced and with the fallback: `want` until a context is made, which is
   on Vulkan. Returns how many calls were good when it was. */
static int in_turn(const char *call, int result, jb_result want)
{
    char what[200];
    int skip;

    for (skip = 0; skip < 64; ++skip) {
        int made = 0;

        for (int fallback = 0; fallback <= 1; ++fallback) {
            jb_result r = JB_OK;
            jb_context *jb;

            set_fault(call, skip, result);
            jb = create(fallback, &r);
            if (jb != NULL) {
                snprintf(what, sizeof what, "%s after %d (fallback %d): on Vulkan", call, skip,
                         fallback);
                check(what, jb_backend(jb), JB_BACKEND_VULKAN);
                jb_destroy(jb);
                ++made;
                continue;
            }
            snprintf(what, sizeof what, "%s failing after %d (fallback %d): result", call, skip,
                     fallback);
            check(what, r, want);
            snprintf(what, sizeof what, "%s failing after %d (fallback %d): no fallback", call,
                     skip, fallback);
            check(what, strstr(logged, "instead") == NULL, 1);
        }
        snprintf(what, sizeof what, "%s after %d: made forced and with the fallback alike",
                 call, skip);
        check(what, made == 0 || made == 2, 1);
        if (made != 0)
            return skip;
    }
    check("a context in the end", 0, 1);
    return skip;
}

static void test_memory(void)
{
    int n = in_turn("vkAllocateMemory", VK_OOM_DEVICE, JB_ERROR_OUT_OF_MEMORY);

    printf("device memory: %d allocations at creation\n", n);
    check("device memory: allocations at creation", n > 0, 1);
    n = in_turn("vkCreateDevice", VK_OOM_HOST, JB_ERROR_OUT_OF_MEMORY);
    check("host memory in vkCreateDevice: one call", n, 1);
}

static void test_driver(void)
{
    int results[2] = {VK_INIT_FAILED, VK_INCOMPATIBLE};

    for (int i = 0; i < 2; ++i) {
        jb_result r = JB_OK;
        jb_context *jb;

        set_fault("vkCreateInstance", 0, results[i]);
        jb = create(0, &r);
        check("a driver that will not start: no context", jb == NULL, 1);
        check("a driver that will not start: unsupported", r, JB_ERROR_UNSUPPORTED);
        check("a driver that will not start: said", strstr(logged, "vkCreateInstance") != NULL,
              1);
        jb = create(1, &r);
        check("a driver that will not start, fallback: software", jb_backend(jb),
              JB_BACKEND_SOFTWARE);
        check("a driver that will not start, fallback: said",
              strstr(logged, "software backend instead") != NULL, 1);
        jb_destroy(jb);
    }
}

static void test_loader(void)
{
    jb_result r = JB_OK;
    jb_context *jb;

    setenv("JB_VULKAN_LOADER", "/nonexistent/libvulkan.so.1", 1);
    set_fault(NULL, 0, 0);
    jb = create(0, &r);
    check("JB_VULKAN_LOADER not there: unsupported", r, JB_ERROR_UNSUPPORTED);
    check("JB_VULKAN_LOADER not there: said", strstr(logged, "no Vulkan loader") != NULL, 1);
    jb_destroy(jb);
    opt.loader = "libvulkan.so.1";
    jb = create(0, &r);
    check("a loader option over JB_VULKAN_LOADER", jb_backend(jb), JB_BACKEND_VULKAN);
    jb_destroy(jb);
    setenv("JB_VULKAN_LOADER", "", 1);
    opt.loader = NULL;
    jb = create(0, &r);
    check("JB_VULKAN_LOADER empty: the platform's", jb_backend(jb), JB_BACKEND_VULKAN);
    jb_destroy(jb);
    unsetenv("JB_VULKAN_LOADER");
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--validation") == 0) {
            validation = 1;
        } else {
            fprintf(stderr, "usage: test_vk_entry [--validation]\n");
            return 2;
        }
    }
    test_requests();
    test_memory();
    test_driver();
    test_loader();
    printf("vk_entry: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
