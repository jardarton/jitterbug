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
 *   - the same at 2x, where the scaled plane is one of the buffers: out of
 *     memory (vkAllocateMemory) stays JB_ERROR_OUT_OF_MEMORY; any other
 *     refusal of a buffer (vkCreateBuffer failing with VK_ERROR_UNKNOWN
 *     after each number of good calls in turn), the scaled plane's
 *     included, is JB_ERROR_UNSUPPORTED forced and the software backend at
 *     2x with the fallback, never taken for a lack of memory;
 *   - a driver that will not start (vkCreateInstance failing with
 *     VK_ERROR_INITIALIZATION_FAILED or VK_ERROR_INCOMPATIBLE_DRIVER) is
 *     JB_ERROR_UNSUPPORTED forced, and the software backend with the
 *     fallback;
 *   - the device lost mid-frame (vkWaitSemaphores, or vkQueueSubmit,
 *     failing with VK_ERROR_DEVICE_LOST after creation's): jb_check and
 *     jb_end_frame report JB_ERROR_DEVICE_LOST, again and again, logged
 *     once; every later call is harmless (reads zeros, a frame, and
 *     jb_set_scale JB_ERROR_DEVICE_LOST, to the scale it has too);
 *     jb_destroy frees every host
 *     allocation, and where vkDeviceWaitIdle confirms the loss it destroys
 *     the device's objects, the device and the instance rather than
 *     abandoning them;
 *   - the device lost while jb_set_scale makes the scaled plane:
 *     JB_ERROR_DEVICE_LOST from it and from jb_check after it;
 *   - with depth export, the device lost while jb_set_depth_export makes
 *     the plane: JB_ERROR_DEVICE_LOST, depth export still off; and lost by
 *     work queued before jb_frame_depth on a 24-bit display: that work
 *     finished first, so +INFINITY, as a failed device gives, not 0.0f;
 *   - a readback whose submission did not run (jbi_vk_options.
 *     drop_readbacks: as amdgpu drops a lost context's work while every
 *     wait succeeds; src/vk/transfer.c, "the mark"): the read gives zeros,
 *     not the readback buffer's bytes, and the loss reaches the program
 *     as for any lost device: jb_check and jb_end_frame report
 *     JB_ERROR_DEVICE_LOST, logged once, and jb_destroy frees everything;
 *     and the same for an earlier submission dropped whole (jbi_vk_options.
 *     drop_submission: the fill's, a frame ended before the read, whose
 *     own submission runs), which its batch's mark shows (batch.c);
 *   - the drawing pipelines (src/vk/shaders.c, "When each pipeline is
 *     made"): each pipeline jb_create makes failing in turn
 *     (vkCreateComputePipelines out of host memory) is
 *     JB_ERROR_OUT_OF_MEMORY from it, nine at 1x (all but the scaled
 *     pass's two, the snapshot and scanout shaders' among them) and two
 *     more at 2x; a shader module refused (vkCreateShaderModule,
 *     VK_ERROR_UNKNOWN) at 2x is JB_ERROR_UNSUPPORTED forced, the
 *     software backend with the fallback, and logged by its call; and the
 *     scaled pass's made by jb_set_scale failing (out of memory, or
 *     refused) is that jb_set_scale's JB_ERROR_OUT_OF_MEMORY or
 *     JB_ERROR_UNSUPPORTED, with nothing submitted for it, the context
 *     still at 1x, drawing, never a lost device;
 *   - frames in flight (jb_frame_submit, jb_frame_get) as the device
 *     fails: on a healthy device a frame comes back as drawn, jb_frame's
 *     bytes, waited for by a plain jb_frame or not; once a later
 *     submission has failed (VK_ERROR_DEVICE_LOST, every wait after it
 *     too, or out of memory) every frame still pending comes back black
 *     with device_lost, even one that had finished, ready and without a
 *     wait, and frames submitted after that are taken at the submit,
 *     black, using no slot of the device's; jb_frame_ready is 0 while the
 *     timeline counter is behind or cannot be read on a healthy device,
 *     and jb_frame_get then waits; a frame whose own readback buffer is
 *     refused (jbi_vk_options.readback_fixed) taken at the submit instead,
 *     its bytes and depths jb_frame's and jb_frame_depth's, and, where its
 *     depths' submission is lost after its colours were read, one failed
 *     frame whole (black, +INFINITY, device_lost), never the colours read
 *     before the failure; and jb_frame_get allocating nothing through the
 *     configuration's allocator on a fresh large frame (widened on four
 *     workers), also after the thread count went up between the submit
 *     and the get, and where the submit could not start the workers;
 *   - the loader: JB_VULKAN_LOADER naming one that is not there is
 *     unsupported, and an option naming one overrides it;
 *   - jb_vulkan_devices (jbi_vk_list with the faults): host memory running
 *     out in the enumeration (vkEnumeratePhysicalDevices, its count or its
 *     list), the instance (vkCreateInstance) or the loader's version
 *     (vkEnumerateInstanceVersion) is 0 with JB_ERROR_OUT_OF_MEMORY; a
 *     refused enumeration, a driver that will not start or no loader 0
 *     with JB_ERROR_UNSUPPORTED; and a lost device still says which it
 *     was (jb_vulkan_context_device).
 *
 * What makes a device or its pipelines fail, or loses a device and tears
 * it down, has a device of its own, as has the first of each kind of
 * failure and one of each two contexts made alike (forced, and with the
 * fallback); the other contexts share one device and its pipelines
 * (share_device), which take most of the test's time to make.
 *
 *   test_vk_entry [--validation]
 */
#define _POSIX_C_SOURCE 200809L /* setenv */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jitterbug.h>
#include <jitterbug_vk.h>

#include "api/api.h"
#include "core/config.h"
#include "core/context.h"
#include "soft/workers.h"
#include "vk/vk.h"

enum {
    VK_OOM_HOST = -1,   /* VK_ERROR_OUT_OF_HOST_MEMORY */
    VK_OOM_DEVICE = -2, /* VK_ERROR_OUT_OF_DEVICE_MEMORY */
    VK_INIT_FAILED = -3,
    VK_LOST = -4,
    VK_INCOMPATIBLE = -9,
    VK_UNKNOWN = -13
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
static jbi_vk_fault fault[2];
static int validation;
/* The device the contexts of share_device's options share. */
static jbi_vk_shared *shared;

/* Host allocations still live, and allocations made; refuse_size: one
   allocation of that size is refused (0: none), refused counting it. */
static long live, allocs, refused;
static size_t refuse_size;

static void *count_alloc(void *user, size_t size)
{
    void *p;

    if (user != NULL)
        *(size_t *)user = size;
    ++allocs;
    if (refuse_size != 0 && size == refuse_size) {
        refuse_size = 0;
        ++refused;
        return NULL;
    }
    p = malloc(size);
    live += p != NULL;
    return p;
}

static void count_free(void *user, void *p)
{
    (void)user;
    --live;
    free(p);
}

static void faulty_vulkan(jb_backend_request *req)
{
    jbi_vk_request(req, &opt);
}

static void set_fault(const char *call, int skip, int result)
{
    memset(&opt, 0, sizeof opt);
    opt.validation = validation;
    fault[0].call = call;
    fault[0].skip = skip;
    fault[0].result = result;
    opt.faults = call != NULL ? fault : NULL;
    opt.nfaults = call != NULL;
}

/* The options set so far on the shared device, for a context whose test
   makes no device or pipeline fail. */
static void share_device(void)
{
    opt.shared = shared;
}

/* A second call made to fail, after set_fault's. */
static void add_fault(const char *call, int skip, int result)
{
    fault[1].call = call;
    fault[1].skip = skip;
    fault[1].result = result;
    opt.nfaults = 2;
}

static int create_scale = 1, create_threads = 0;

static jb_context *create(int fallback, jb_result *r)
{
    jb_config c;

    memset(&c, 0, sizeof c);
    c.scale = create_scale;
    c.threads = create_threads;
    c.log = log_fn;
    c.alloc = count_alloc;
    c.free = count_free;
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

    /* A core of this version with the shorter request supplies no tail.
       Guard the first field it would not have. */
    {
        jbi_config cfg;
        jbi_vk_options options = {0};

        jbi_config_default(&cfg);
        options.shared = shared;
        req.version = JB_VERSION;
        req.config = &cfg;
        req.status = JBI_CREATE_UNSUPPORTED;
        req.backend = NULL;
        req.frame_view = NULL;
        jbi_vk_request(&req, &options);
        check("short request: created", req.backend != NULL, 1);
        check("short request: tail untouched", req.frame_view == NULL, 1);
        if (req.backend)
            req.backend->destroy(req.backend);
    }
}

/* Creation with a call failing after each number of good ones in turn,
   forced and with the fallback: `want` until a context is made, which is
   on Vulkan. Returns how many calls were good when it was. share: the
   contexts with the fallback on the shared device (not for a call that
   makes a device or a pipeline, which they do not make). */
static int in_turn(const char *call, int result, jb_result want, int share)
{
    char what[200];
    int skip;

    for (skip = 0; skip < 64; ++skip) {
        int made = 0;

        for (int fallback = 0; fallback <= 1; ++fallback) {
            jb_result r = JB_OK;
            jb_context *jb;

            set_fault(call, skip, result);
            if (share && fallback)
                share_device();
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
    int n = in_turn("vkAllocateMemory", VK_OOM_DEVICE, JB_ERROR_OUT_OF_MEMORY, 1), n2;

    printf("device memory: %d allocations at creation\n", n);
    check("device memory: allocations at creation", n > 0, 1);
    n = in_turn("vkCreateDevice", VK_OOM_HOST, JB_ERROR_OUT_OF_MEMORY, 0);
    check("host memory in vkCreateDevice: one call", n, 1);
    /* At 2x, the scaled plane one allocation more. */
    create_scale = 2;
    n2 = in_turn("vkAllocateMemory", VK_OOM_DEVICE, JB_ERROR_OUT_OF_MEMORY, 1);
    create_scale = 1;
    printf("device memory: %d allocations at creation at 2x\n", n2);
    check("device memory at 2x: the scaled plane's allocation too", n2 > n, 1);
    check("device memory: all freed", live, 0);
}

/* At 2x, every buffer refused in turn for a reason other than memory,
   the scaled plane's among them: unsupported forced, the software
   backend at 2x with the fallback. */
static void test_buffers_refused(void)
{
    char what[200];
    int skip, made = 0;

    create_scale = 2;
    for (skip = 0; skip < 64 && !made; ++skip) {
        jb_result r = JB_OK;
        jb_context *jb;

        set_fault("vkCreateBuffer", skip, VK_UNKNOWN);
        jb = create(0, &r);
        if (jb != NULL) {
            snprintf(what, sizeof what, "vkCreateBuffer after %d: on Vulkan at 2x", skip);
            check(what, jb_backend(jb) == JB_BACKEND_VULKAN && jb_set_scale(jb, 2) == JB_OK, 1);
            jb_destroy(jb);
            made = 1;
            break;
        }
        snprintf(what, sizeof what, "vkCreateBuffer failing after %d: unsupported", skip);
        check(what, r, JB_ERROR_UNSUPPORTED);
        share_device();
        jb = create(1, &r);
        snprintf(what, sizeof what, "vkCreateBuffer failing after %d, fallback: software at 2x",
                 skip);
        check(what, jb != NULL && jb_backend(jb) == JB_BACKEND_SOFTWARE, 1);
        if (jb != NULL) {
            int w = 0, h = 0;

            jb_frame(jb, &w, &h);
            check("the fallback at 2x: a 2x frame", w, 640);
        }
        jb_destroy(jb);
    }
    create_scale = 1;
    printf("buffers at 2x: %d made before the last\n", skip);
    check("buffers refused at 2x: a context in the end", made, 1);
    check("buffers refused at 2x: several buffers, the scaled plane last", skip > 1, 1);
    check("buffers refused: all freed", live, 0);
}

/* Counts the occurrences of text in the log. */
static int said(const char *text)
{
    int n = 0;

    for (const char *p = logged; (p = strstr(p, text)) != NULL; p += strlen(text))
        ++n;
    return n;
}

/* A frame that needs the device: a fill, the frame ended, then read. */
static jb_result frame(jb_context *jb, uint16_t *px)
{
    jb_result r;
    int w, h;

    jb_begin_frame(jb, JB_RGB(255, 0, 0));
    r = jb_end_frame(jb);
    jb_vram_fill(jb, 0, 0, 16, 16, JB_RGB(0, 255, 0));
    *px = 0x1234;
    jb_vram_read(jb, 4, 4, 1, 1, px);
    jb_frame(jb, &w, &h);
    return r;
}

static void test_device_lost(void)
{
    const char *calls[2] = {"vkWaitSemaphores", "vkQueueSubmit"};

    for (int i = 0; i < 2; ++i) {
        char what[160];
        const char *detail = "";
        jb_result r = JB_OK;
        jb_context *jb;
        uint16_t px = 0;

        set_fault(calls[i], 1, VK_LOST);
        if (i == 1) /* the loss confirmed at teardown */
            add_fault("vkDeviceWaitIdle", 0, VK_LOST);
        jb = create(0, &r);
        snprintf(what, sizeof what, "%s lost: created on Vulkan", calls[i]);
        check(what, jb != NULL && jb_backend(jb) == JB_BACKEND_VULKAN, 1);
        if (jb == NULL)
            continue;
        frame(jb, &px);
        frame(jb, &px);
        snprintf(what, sizeof what, "%s lost: jb_check says so", calls[i]);
        check(what, jb_check(jb, &detail), JB_ERROR_DEVICE_LOST);
        snprintf(what, sizeof what, "%s lost: with its detail", calls[i]);
        check(what, strstr(detail, "device failed") != NULL, 1);
        snprintf(what, sizeof what, "%s lost: again at the next frame's end", calls[i]);
        check(what, frame(jb, &px), JB_ERROR_DEVICE_LOST);
        snprintf(what, sizeof what, "%s lost: and at jb_check after that", calls[i]);
        check(what, jb_check(jb, NULL), JB_ERROR_DEVICE_LOST);
        snprintf(what, sizeof what, "%s lost: reads give zeros", calls[i]);
        check(what, px, 0);
        snprintf(what, sizeof what, "%s lost: jb_set_scale", calls[i]);
        check(what, jb_set_scale(jb, 2), JB_ERROR_DEVICE_LOST);
        snprintf(what, sizeof what, "%s lost: jb_set_scale to the scale it has", calls[i]);
        check(what, jb_set_scale(jb, 1), JB_ERROR_DEVICE_LOST);
        snprintf(what, sizeof what, "%s lost: still on Vulkan", calls[i]);
        check(what, jb_backend(jb), JB_BACKEND_VULKAN);
        {
            jb_vulkan_device dev;

            memset(&dev, 0, sizeof dev);
            snprintf(what, sizeof what, "%s lost: its device still said", calls[i]);
            check(what,
                  jb_vulkan_context_device(jb, &dev) == JB_OK && dev.usable &&
                      strstr(jb_backend_name(jb), dev.name) != NULL,
                  1);
        }
        snprintf(what, sizeof what, "%s lost: latched with a message once", calls[i]);
        check(what, said("device failed (lost"), 1);
        logged[0] = '\0';
        jb_destroy(jb);
        snprintf(what, sizeof what, "%s lost: every allocation freed", calls[i]);
        check(what, live, 0);
        snprintf(what, sizeof what, "%s lost: %s", calls[i],
                 i == 1 ? "a confirmed loss destroys the device" : "an idle device destroyed");
        check(what, said("left as they are (leaked)"), 0);
        if (i == 1)
            check("a confirmed loss: said", said("the Vulkan device is lost"), 1);
    }
}

static void test_readback_lost(int submission)
{
    const char *detail = "";
    jb_result r = JB_OK;
    jb_context *jb;
    uint16_t px = 0x1234;

    set_fault(NULL, 0, 0);
    if (submission)
        opt.drop_submission = 1;
    else
        opt.drop_readbacks = 1;
    jb = create(0, &r);
    check("readback not run: created on Vulkan", jb != NULL && jb_backend(jb) == JB_BACKEND_VULKAN,
          1);
    if (jb == NULL)
        return;
    check("readback not run: nothing to report before", jb_check(jb, NULL), JB_OK);
    if (submission) {
        /* the frame's submission, dropped; the read's runs */
        jb_begin_frame(jb, JB_RGB(255, 0, 0));
        jb_vram_fill(jb, 0, 0, 16, 16, JB_RGB(0, 255, 0));
        jb_end_frame(jb);
    } else {
        jb_vram_fill(jb, 0, 0, 16, 16, JB_RGB(0, 255, 0));
    }
    jb_vram_read(jb, 4, 4, 1, 1, &px);
    check("readback not run: the read gives zeros", px, 0);
    check("readback not run: jb_check says the device is lost", jb_check(jb, &detail),
          JB_ERROR_DEVICE_LOST);
    check("readback not run: with its detail", strstr(detail, "device failed") != NULL, 1);
    check("readback not run: the backend said why",
          said(submission ? "a submission (it did not run: the device was lost)"
                          : "its submission did not run: the device was lost"),
          1);
    check("readback not run: and at the frame's end", frame(jb, &px), JB_ERROR_DEVICE_LOST);
    check("readback not run: latched with a message once", said("device failed (lost"), 1);
    logged[0] = '\0';
    jb_destroy(jb);
    check("readback not run: every allocation freed", live, 0);
    opt.drop_readbacks = 0;
    opt.drop_submission = 0;
}

/* The device lost while jb_set_scale makes the scaled plane (every
   vkQueueSubmit after creation's failing: at 8x the plane is made in two
   submissions, scaled.c, and the first fails before jb_set_scale
   returns): that is JB_ERROR_DEVICE_LOST, not JB_OK at the new scale, and
   stays so. */
static void test_scale_lost(void)
{
    for (int skip = 1; skip <= 1; ++skip) {
        char what[160];
        jb_result r = JB_OK;
        jb_context *jb;

        /* a device of its own, as in test_depth_lost: for the pipelines */
        set_fault("vkQueueSubmit", skip, VK_LOST);
        jb = create(0, &r);
        snprintf(what, sizeof what, "lost in jb_set_scale (submit %d): created", skip + 1);
        check(what, jb != NULL && jb_backend(jb) == JB_BACKEND_VULKAN, 1);
        if (jb == NULL)
            continue;
        snprintf(what, sizeof what, "lost in jb_set_scale (submit %d): to 8x", skip + 1);
        check(what, jb_set_scale(jb, 8), JB_ERROR_DEVICE_LOST);
        snprintf(what, sizeof what, "lost in jb_set_scale (submit %d): jb_check", skip + 1);
        check(what, jb_check(jb, NULL), JB_ERROR_DEVICE_LOST);
        snprintf(what, sizeof what, "lost in jb_set_scale (submit %d): said", skip + 1);
        check(what, said("jb_set_scale: the backend's device failed"), 1);
        logged[0] = '\0';
        jb_destroy(jb);
        snprintf(what, sizeof what, "lost in jb_set_scale (submit %d): freed", skip + 1);
        check(what, live, 0);
    }
}

/* Depth export on a device lost (include/jitterbug.h, jb_set_depth_export,
   jb_frame_depth; every vkQueueSubmit after creation's failing):
   - lost while jb_set_depth_export makes the plane (its fill's
     submission): JB_ERROR_DEVICE_LOST, not JB_ERROR_UNSUPPORTED, with
     depth export still off;
   - lost by work queued before jb_frame_depth on a 24-bit display (which
     reads no plane): the work is finished first and the loss seen,
     +INFINITY everywhere as for any failed device, not 0.0f, and
     JB_ERROR_DEVICE_LOST from jb_check. */
static void test_depth_lost(void)
{
    jb_result r = JB_OK;
    jb_context *jb;

    /* A device of its own: the depth pipelines made before the loss are the
       context's, and it must destroy them. */
    set_fault("vkQueueSubmit", 1, VK_LOST);
    jb = create(0, &r);
    check("lost in jb_set_depth_export: created", jb != NULL, 1);
    if (jb != NULL) {
        check("lost in jb_set_depth_export", jb_set_depth_export(jb, 1), JB_ERROR_DEVICE_LOST);
        check("lost in jb_set_depth_export: said",
              said("jb_set_depth_export: the backend's device failed; depth export is off"), 1);
        check("lost in jb_set_depth_export: off", jb_frame_depth(jb, NULL, NULL) == NULL, 1);
        logged[0] = '\0';
        jb_destroy(jb);
    }
    /* creation's submission, then depth export's */
    set_fault("vkQueueSubmit", 2, VK_LOST);
    share_device();
    jb = create(0, &r);
    check("lost before jb_frame_depth: created", jb != NULL, 1);
    if (jb != NULL) {
        const float *z;
        uint32_t bits = 0;
        int w = 0, h = 0;

        check("lost before jb_frame_depth: on", jb_set_depth_export(jb, 1), JB_OK);
        jb_gp1(jb, 0x03000000u);
        jb_gp1(jb, 0x08000010u);
        jb_vram_fill(jb, 0, 0, 64, 64, JB_RGB(0, 255, 0));
        z = jb_frame_depth(jb, &w, &h);
        if (z != NULL)
            memcpy(&bits, &z[0], sizeof bits);
        check("lost before jb_frame_depth: a frame", z != NULL && w > 0 && h > 0, 1);
        check("lost before jb_frame_depth: +INFINITY", bits, 0x7f800000u);
        check("lost before jb_frame_depth: jb_check", jb_check(jb, NULL), JB_ERROR_DEVICE_LOST);
        logged[0] = '\0';
        jb_destroy(jb);
    }
    check("depth export lost: every allocation freed", live, 0);
}

/* The submissions the context's Vulkan backend has made. */
static unsigned long long submits(jb_context *jb)
{
    jbi_vk *v = jbi_vk_from(jbi_context_backend(jb));
    jbi_vk_stats st;

    if (v == NULL)
        return 0;
    jbi_vk_stats_get(v, &st);
    return (unsigned long long)st.submits;
}

static void test_pipelines(void)
{
    static const struct {
        const char *call;
        int result;
        jb_result want;
    } fails[2] = {
        {"vkCreateComputePipelines", VK_OOM_HOST, JB_ERROR_OUT_OF_MEMORY},
        {"vkCreateShaderModule", VK_UNKNOWN, JB_ERROR_UNSUPPORTED},
    };
    int n1 = in_turn("vkCreateComputePipelines", VK_OOM_HOST, JB_ERROR_OUT_OF_MEMORY, 0), n2;
    char what[200];

    create_scale = 2;
    n2 = in_turn("vkCreateComputePipelines", VK_OOM_HOST, JB_ERROR_OUT_OF_MEMORY, 0);
    printf("pipelines: %d made by jb_create at 1x, %d at 2x\n", n1, n2);
    /* At 1x the two general draw pipelines, load, copy, copy_rows,
       replicate, average, snapshot (CLUT snapshots' runs) and scanout.
       On GPUs each pass also has a narrow perspective pipeline. */
    {
        jb_result r;
        jb_vulkan_device dev = {0};
        jb_context *jb;

        set_fault(NULL, 0, 0);
        share_device();
        jb = create(0, &r);
        check("pipelines: type", jb_vulkan_context_device(jb, &dev), JB_OK);
        int extra = dev.type != JB_VULKAN_TYPE_CPU ? 1 : 0;

        check("pipelines: 1x including GPU specialisations", n1, 9 + extra);
        check("pipelines: scaled pass including GPU specialisations", n2, n1 + 2 + extra);
        jb_destroy(jb);
    }
    for (int fallback = 0; fallback <= 1; ++fallback) {
        jb_result r = JB_OK;
        jb_context *jb;

        set_fault("vkCreateShaderModule", n1, VK_UNKNOWN);
        jb = create(fallback, &r);
        snprintf(what, sizeof what, "pipelines: a module refused at 2x (fallback %d)", fallback);
        check(what, fallback ? jb != NULL && jb_backend(jb) == JB_BACKEND_SOFTWARE : r,
              fallback ? 1 : JB_ERROR_UNSUPPORTED);
        check("pipelines: the refused call logged", said("vkCreateShaderModule failed") > 0, 1);
        jb_destroy(jb);
    }
    create_scale = 1;
    for (int i = 0; i < 2; ++i) {
        jb_result r = JB_OK;
        jb_context *jb;
        unsigned long long before;
        uint16_t px = 0;

        set_fault(fails[i].call, n1, fails[i].result);
        jb = create(0, &r);
        snprintf(what, sizeof what, "pipelines: %s failing after creation's: created",
                 fails[i].call);
        check(what, jb != NULL && jb_backend(jb) == JB_BACKEND_VULKAN, 1);
        if (jb == NULL)
            continue;
        frame(jb, &px);
        before = submits(jb);
        snprintf(what, sizeof what, "pipelines: %s failing: jb_set_scale refused", fails[i].call);
        check(what, jb_set_scale(jb, 2), fails[i].want);
        snprintf(what, sizeof what, "pipelines: %s failing: nothing submitted for it",
                 fails[i].call);
        check(what, (long)(submits(jb) - before), 0);
        snprintf(what, sizeof what, "pipelines: %s failing: still at 1x", fails[i].call);
        check(what, jbi_scale(jb), 1);
        snprintf(what, sizeof what, "pipelines: %s failing: jb_check has the refusal",
                 fails[i].call);
        check(what, jb_check(jb, NULL), fails[i].want);
        snprintf(what, sizeof what, "pipelines: %s failing: the next frame drawn", fails[i].call);
        px = 0;
        check(what, frame(jb, &px) == JB_OK && px == JB_RGB_TO_15(JB_RGB(0, 255, 0)), 1);
        snprintf(what, sizeof what, "pipelines: %s failing: no device lost", fails[i].call);
        check(what, jb_check(jb, NULL) == JB_OK && said("device failed") == 0, 1);
        logged[0] = '\0';
        jb_destroy(jb);
    }
    check("pipelines: all freed", live, 0);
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

static void set_env(const char *name, const char *val)
{
#ifdef _WIN32
    _putenv_s(name, val != NULL ? val : "");
#else
    if (val != NULL)
        setenv(name, val, 1);
    else
        unsetenv(name);
#endif
}

static void test_loader(void)
{
    jb_result r = JB_OK;
    jb_context *jb;

    set_env("JB_VULKAN_LOADER", "/nonexistent/libvulkan.so.1");
    set_fault(NULL, 0, 0);
    jb = create(0, &r);
    check("JB_VULKAN_LOADER not there: unsupported", r, JB_ERROR_UNSUPPORTED);
    check("JB_VULKAN_LOADER not there: said", strstr(logged, "no Vulkan loader") != NULL, 1);
    jb_destroy(jb);
    /* The tests' loader, by its path (JB_TEST_VK_LOADER: on MoltenVK
       alone MoltenVK's, tests/CMakeLists.txt), else by the platform's
       name for it. */
    opt.loader = getenv("JB_TEST_VK_LOADER");
    if (opt.loader == NULL || opt.loader[0] == '\0') {
#if defined(_WIN32)
        opt.loader = "vulkan-1.dll";
#elif defined(__APPLE__)
        opt.loader = "libvulkan.1.dylib"; /* on the test's DYLD_LIBRARY_PATH */
#else
        opt.loader = "libvulkan.so.1";
#endif
    }
    jb = create(0, &r);
    check("a loader option over JB_VULKAN_LOADER", jb_backend(jb), JB_BACKEND_VULKAN);
    jb_destroy(jb);
    set_env("JB_VULKAN_LOADER", "");
    opt.loader = NULL;
    jb = create(0, &r);
    check("JB_VULKAN_LOADER empty: the platform's", jb_backend(jb), JB_BACKEND_VULKAN);
    jb_destroy(jb);
    set_env("JB_VULKAN_LOADER", NULL);
}

/* jb_vulkan_devices' failures (jbi_vk_list with faults): out of memory in
   the enumeration (either call) is JB_ERROR_OUT_OF_MEMORY, a refusal of it
   or of the instance JB_ERROR_UNSUPPORTED, each 0; the loader not there
   too; and with nothing failed the list of the tests' device. */
static void test_devices(void)
{
    static const struct {
        const char *call;
        int skip, result;
        jb_result want;
    } cases[] = {
        {"vkEnumeratePhysicalDevices", 0, VK_OOM_HOST, JB_ERROR_OUT_OF_MEMORY},
        {"vkEnumeratePhysicalDevices", 1, VK_OOM_HOST, JB_ERROR_OUT_OF_MEMORY},
        {"vkEnumeratePhysicalDevices", 0, VK_INIT_FAILED, JB_ERROR_UNSUPPORTED},
        {"vkCreateInstance", 0, VK_INCOMPATIBLE, JB_ERROR_UNSUPPORTED},
        {"vkCreateInstance", 0, VK_OOM_HOST, JB_ERROR_OUT_OF_MEMORY},
        {"vkEnumerateInstanceVersion", 0, VK_OOM_HOST, JB_ERROR_OUT_OF_MEMORY},
    };
    jb_vulkan_device dev[4];
    jb_result r = JB_OK;
    char what[160];
    int n, all;

    set_fault(NULL, 0, 0);
    all = jbi_vk_list(&opt, dev, 4, &r);
    check("devices: listed", r == JB_OK && all >= 1, 1);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        set_fault(cases[i].call, cases[i].skip, cases[i].result);
        r = JB_OK;
        n = jbi_vk_list(&opt, dev, 4, &r);
        snprintf(what, sizeof what, "devices, %s failing (%d) after %d: none", cases[i].call,
                 cases[i].result, cases[i].skip);
        check(what, n, 0);
        snprintf(what, sizeof what, "devices, %s failing (%d) after %d: why", cases[i].call,
                 cases[i].result, cases[i].skip);
        check(what, r, cases[i].want);
    }
    set_fault(NULL, 0, 0);
    opt.loader = "/nonexistent/libvulkan.so.1";
    n = jbi_vk_list(&opt, NULL, 0, &r);
    check("devices, no loader: none", n, 0);
    check("devices, no loader: unsupported", r, JB_ERROR_UNSUPPORTED);
    opt.loader = NULL;
    n = jbi_vk_list(&opt, NULL, 0, &r);
    check("devices: counted again", n == all && r == JB_OK, 1);
}

/* ------------------------------------------------------------------------ */
/* Frames in flight */

enum { F_RED = 0x001f };

/* The scene of the in-flight tests: the display on, a red block among
   green; with depth, depth export on. The same on any context. */
static void inflight_scene(jb_context *jb, int depth)
{
    static uint16_t red[64 * 64];

    for (int i = 0; i < 64 * 64; ++i)
        red[i] = F_RED;
    jb_gp1(jb, 0x03000000u);
    if (depth)
        jb_set_depth_export(jb, 1);
    jb_vram_fill(jb, 0, 0, 320, 240, JB_RGB(0, 255, 0));
    jb_vram_load(jb, 16, 16, 64, 64, red);
}

/* What jb_frame and jb_frame_depth give for the scene, on the software
   backend: malloc'ed, *bytes long. */
static uint8_t *inflight_reference(int depth, size_t *bytes, float **z)
{
    jb_config c;
    jb_context *jb;
    const uint8_t *f;
    uint8_t *copy = NULL;
    int w = 0, h = 0;

    memset(&c, 0, sizeof c);
    c.scale = create_scale;
    jb = jb_create(&c, NULL);
    if (jb == NULL)
        return NULL;
    inflight_scene(jb, depth);
    f = jb_frame(jb, &w, &h);
    *bytes = (size_t)w * h * 4;
    if (f != NULL && (copy = malloc(*bytes)) != NULL)
        memcpy(copy, f, *bytes);
    if (z != NULL) {
        const float *d = jb_frame_depth(jb, NULL, NULL);

        *z = d != NULL ? malloc((size_t)w * h * sizeof *d) : NULL;
        if (*z != NULL)
            memcpy(*z, d, (size_t)w * h * sizeof *d);
    }
    jb_destroy(jb);
    return copy;
}

/* The calls of faults 0 and 1 so far (jbi_vk_fault_calls), the faults set
   to count rather than fail. */
static int fault_calls(jb_context *jb, int i)
{
    return jbi_vk_fault_calls(jbi_vk_from(jbi_context_backend(jb)), i);
}

/* A frame black, A 255, as a failed device gives it (opaque mode). */
static int all_black(const jb_frame_result *f)
{
    for (size_t i = 0; i < (size_t)f->width * f->height; ++i)
        if (f->rgba[4 * i] != 0 || f->rgba[4 * i + 1] != 0 || f->rgba[4 * i + 2] != 0 ||
            f->rgba[4 * i + 3] != 255)
            return 0;
    return 1;
}

/* At 3x, this displayed rectangle is large enough for jb_frame's
   optional mapped view, starts on an odd half-word, wraps in both
   directions and splits into several dispatches. The 321-column case
   takes the packed path. Hold the pointer across all other readbacks. */
static void test_frame_view(void)
{
    enum { X = 981, Y = 437, W = 321, H = 240, N = 3 };
    static uint16_t src[W * H];
    int waits = 0, allocations = 0;

    for (unsigned i = 0; i < W * H; ++i)
        src[i] = (uint16_t)(i * 29123u + 37u);
    for (int pass = 0; pass < 4; ++pass) {
        jb_config c = {0};
        jb_context *jb, *ref;
        jb_frame_result frame;
        jbi_vk_stats st;
        const uint8_t *pixels = NULL, *want = NULL;
        size_t bytes;
        uint16_t word = 0;
        int w = 0, h = 0;

        c.scale = N;
        c.width = W - (pass != 1);
        c.height = H;
        bytes = (size_t)c.width * H * N * N * 4;
        ref = jb_create(&c, NULL);
        c.backend = faulty_vulkan;
        c.log = log_fn;
        set_fault("vkWaitSemaphores", pass == 3 ? waits : 1 << 30, VK_LOST);
        add_fault("vkAllocateMemory", pass == 2 ? allocations : 1 << 30, VK_OOM_DEVICE);
        opt.batch_work = 256 * 1024;
        opt.check_sync = 1;
        share_device();
        jb = jb_create(&c, NULL);
        check("frame view: contexts", jb != NULL && ref != NULL, 1);
        if (!jb || !ref) {
            jb_destroy(jb);
            jb_destroy(ref);
            return;
        }
        for (int i = 0; i < 2; ++i) {
            jb_context *ctx = i ? jb : ref;

            jb_gp1(ctx, 0x03000000u);
            jb_gp1(ctx, 0x05000000u | X | (Y << 10));
            check("frame view: upload", jb_vram_load(ctx, X, Y, W, H, src), JB_OK);
        }
        if (pass == 0) {
            waits = fault_calls(jb, 0);
            allocations = fault_calls(jb, 1);
        }
        if (pass == 3) {
            jb_frame_result black = {0};

            black.rgba = jb_frame(jb, &black.width, &black.height);
            check("frame view: failed wait", jb_check(jb, NULL), JB_ERROR_DEVICE_LOST);
            check("frame view: failed frame",
                  black.rgba != NULL && black.width == c.width * N && black.height == H * N &&
                      all_black(&black),
                  1);
            jb_destroy(jb);
            jb_destroy(ref);
            break;
        }
        for (int mask = 0; mask <= 1; ++mask) {
            jb_set_frame_alpha(ref, mask);
            jb_set_frame_alpha(jb, mask);
            want = jb_frame(ref, NULL, NULL);
            pixels = jb_frame(jb, &w, &h);
            check("frame view: bytes",
                  pixels && want && w == c.width * N && h == H * N &&
                      memcmp(pixels, want, bytes) == 0,
                  1);
        }
        if (pass == 2) {
            /* Refused growth of either buffer: both alpha modes still work,
               with no further allocation attempted for that size. */
            check("frame view: healthy after refused growth", jb_check(jb, NULL), JB_OK);
            check("frame view: bounded retries", fault_calls(jb, 1) <= allocations + 2, 1);
            jb_destroy(jb);
            jb_destroy(ref);
            continue;
        }
        check("frame view: depth enabled", jb_set_depth_export(jb, 1), JB_OK);
        check("frame view: submit", jb_frame_submit(jb, JB_SUBMIT_DEPTH), JB_OK);
        jb_vram_fill(jb, 0, 0, 1023, 511, 0);
        check("frame view: VRAM", jb_vram_read(jb, X, Y, 1, 1, &word), JB_OK);
        check("frame view: later pixel", word, 0);
        check("frame view: depth read", jb_frame_depth(jb, NULL, NULL) != NULL, 1);
        check("frame view: change scale", jb_set_scale(jb, 1), JB_OK);
        check("frame view: get", jb_frame_get(jb, &frame), JB_OK);
        check("frame view: snapshot",
              frame.rgba && frame.depth && !frame.device_lost && frame.width == w &&
                  frame.height == h && want && memcmp(frame.rgba, want, bytes) == 0,
              1);
        check("frame view: retained",
              pixels && want && w == c.width * N && h == H * N && memcmp(pixels, want, bytes) == 0,
              1);
        jbi_vk_stats_get(jbi_vk_from(jbi_context_backend(jb)), &st);
        check("frame view: range checks", st.sync_checks > 0 && !st.sync_faults, 1);
        jb_destroy(jb);
        jb_destroy(ref);
    }
    logged[0] = '\0';
}

enum { FAIL_NONE, FAIL_LOST, FAIL_OOM };

/*
 * A frame in flight and, after its submit, a later submission that fails
 * (lost: VK_ERROR_DEVICE_LOST, every wait after it failing so too; oom:
 * out of memory, the device carrying on) or none; waited: a plain
 * jb_frame waits for everything first. Healthy, the frame comes back as
 * drawn, jb_frame's bytes, waited for or not. Once the backend has
 * failed, every frame still pending comes back black with device_lost,
 * even one that had finished, ready and without a wait (a lost device's
 * memory may hold anything); and a frame submitted then is taken at the
 * submit, black, no slot of the device's used again. The calls are
 * counted on a run of the same scene first (faults that never fire, the
 * waits' fault counting them), then failed from that count on. own_device:
 * not on the shared device.
 */
static void inflight_after(int waited, int fail, int own_device, const char *name)
{
    char what[200];
    size_t bytes = 0;
    uint8_t *ref = inflight_reference(0, &bytes, NULL);
    int nsubmit = 0, nwait = 0;

    for (int pass = 0; pass < 2 && ref != NULL; ++pass) {
        jb_result r = JB_OK;
        jb_frame_result f;
        jb_context *jb;
        jbi_vk_stats st0, st1;
        uint16_t px = 0;
        int waits;

        set_fault("vkQueueSubmit", 1 << 30, VK_LOST);
        add_fault("vkWaitSemaphores", 1 << 30, VK_LOST);
        if (pass == 1 && fail != FAIL_NONE) {
            set_fault("vkQueueSubmit", nsubmit, fail == FAIL_LOST ? VK_LOST : VK_OOM_HOST);
            add_fault("vkWaitSemaphores", fail == FAIL_LOST ? nwait : 1 << 30, VK_LOST);
        }
        if (!own_device)
            share_device();
        jb = create(0, &r);
        snprintf(what, sizeof what, "%s: created", name);
        check(what, jb != NULL && jb_backend(jb) == JB_BACKEND_VULKAN, 1);
        if (jb == NULL)
            break;
        inflight_scene(jb, 0);
        check("in flight: submit", jb_frame_submit(jb, 0), JB_OK);
        if (waited)
            jb_frame(jb, NULL, NULL);
        if (pass == 0) {
            nsubmit = fault_calls(jb, 0);
            nwait = fault_calls(jb, 1);
            jb_frame_get(jb, &f);
            jb_destroy(jb);
            continue;
        }
        /* a later submission (and a wait) */
        jb_vram_fill(jb, 0, 0, 16, 16, JB_RGB(0, 0, 255));
        jb_vram_read(jb, 0, 0, 1, 1, &px);
        snprintf(what, sizeof what, "%s: jb_check", name);
        check(what, jb_check(jb, NULL), fail == FAIL_NONE ? JB_OK : JB_ERROR_DEVICE_LOST);
        if (fail != FAIL_NONE) {
            snprintf(what, sizeof what, "%s: ready, the backend failed", name);
            check(what, jb_frame_ready(jb), 1);
        }
        waits = fault_calls(jb, 1);
        snprintf(what, sizeof what, "%s: get", name);
        check(what, jb_frame_get(jb, &f), JB_OK);
        /* The later VRAM read has already drained the timeline, or
           the backend has failed. Neither needs a second wait. */
        snprintf(what, sizeof what, "%s: get waited for nothing", name);
        check(what, fault_calls(jb, 1), waits);
        if (fail == FAIL_NONE) {
            snprintf(what, sizeof what, "%s: drawn, jb_frame's bytes", name);
            check(what,
                  f.rgba != NULL && (size_t)f.width * f.height * 4 == bytes &&
                      memcmp(f.rgba, ref, bytes) == 0 && !f.device_lost,
                  1);
        } else {
            snprintf(what, sizeof what, "%s: black, device_lost", name);
            check(what, f.rgba != NULL && f.device_lost && all_black(&f), 1);
            /* later frames: taken at the submit, black, no slot used */
            jbi_vk_stats_get(jbi_vk_from(jbi_context_backend(jb)), &st0);
            check("in flight after a failure: submit", jb_frame_submit(jb, JB_SUBMIT_DEPTH), JB_OK);
            check("in flight after a failure: submit", jb_frame_submit(jb, 0), JB_OK);
            jbi_vk_stats_get(jbi_vk_from(jbi_context_backend(jb)), &st1);
            check("in flight after a failure: no slot used",
                  (long)(st1.frames_taken - st0.frames_taken), 0);
            for (int k = 0; k < 2; ++k) {
                check("in flight after a failure: get", jb_frame_get(jb, &f), JB_OK);
                check("in flight after a failure: black, device_lost",
                      f.device_lost && all_black(&f), 1);
            }
        }
        logged[0] = '\0';
        jb_destroy(jb);
    }
    free(ref);
    check("in flight after a failure: every allocation freed", live, 0);
}

/*
 * jb_frame_ready on a healthy device whose timeline counter says the frame
 * is not there yet (vkGetSemaphoreCounterValue faulted to succeed without
 * a value: 0) or cannot be read (out of memory): 0, progress unknown,
 * and jb_frame_get then waits for the frame and gives it as drawn.
 */
static void inflight_ready_counter(int result, const char *name)
{
    char what[200];
    size_t bytes = 0;
    uint8_t *ref = inflight_reference(0, &bytes, NULL);
    jb_result r = JB_OK;
    jb_frame_result f;
    jb_context *jb;

    set_fault("vkGetSemaphoreCounterValue", 0, result);
    share_device();
    jb = create(0, &r);
    if (ref != NULL && jb != NULL) {
        inflight_scene(jb, 0);
        check("ready: submit", jb_frame_submit(jb, 0), JB_OK);
        snprintf(what, sizeof what, "%s: not ready", name);
        check(what, jb_frame_ready(jb), 0);
        snprintf(what, sizeof what, "%s: get, drawn", name);
        check(what,
              jb_frame_get(jb, &f) == JB_OK && !f.device_lost &&
                  (size_t)f.width * f.height * 4 == bytes && memcmp(f.rgba, ref, bytes) == 0,
              1);
        check("ready: none pending", jb_frame_ready(jb), 0);
    } else {
        check("ready: created", 0, 1);
    }
    jb_destroy(jb);
    free(ref);
    check("ready: every allocation freed", live, 0);
}

/* A frame whose own readback buffer is refused (readback_fixed): taken at
   the submit, with its depths, as jb_frame and jb_frame_depth give them;
   with the submission of its depths' read lost after its colours' ran
   (counted first, as above), one failed frame whole. */
static void inflight_fallback(void)
{
    size_t bytes = 0;
    float *zref = NULL;
    uint8_t *ref = inflight_reference(1, &bytes, &zref);
    int nsubmit = 0;

    for (int pass = 0; pass < 3 && ref != NULL && zref != NULL; ++pass) {
        jb_result r = JB_OK;
        jb_frame_result f;
        jb_context *jb;
        jbi_vk_stats st0, st1;

        if (pass == 2)
            set_fault("vkQueueSubmit", nsubmit + 1, VK_LOST); /* the colours' runs */
        else
            set_fault("vkQueueSubmit", 1 << 30, VK_LOST);
        opt.readback_fixed = 1;
        share_device();
        jb = create(0, &r);
        check("fallback: created", jb != NULL && jb_backend(jb) == JB_BACKEND_VULKAN, 1);
        if (jb == NULL)
            break;
        inflight_scene(jb, 1);
        if (pass == 1)
            nsubmit = fault_calls(jb, 0);
        jbi_vk_stats_get(jbi_vk_from(jbi_context_backend(jb)), &st0);
        check("fallback: submit", jb_frame_submit(jb, JB_SUBMIT_DEPTH), JB_OK);
        jbi_vk_stats_get(jbi_vk_from(jbi_context_backend(jb)), &st1);
        check("fallback: taken at the submit, not on the device",
              (long)(st1.frames_taken - st0.frames_taken), 0);
        check("fallback: get", jb_frame_get(jb, &f), JB_OK);
        if (pass < 2) {
            check("fallback: jb_frame's bytes",
                  f.rgba != NULL && (size_t)f.width * f.height * 4 == bytes &&
                      memcmp(f.rgba, ref, bytes) == 0 && !f.device_lost,
                  1);
            check("fallback: jb_frame_depth's depths",
                  f.depth != NULL && memcmp(f.depth, zref, bytes) == 0, 1);
        } else {
            uint32_t bits = 0;
            int inf = f.depth != NULL;

            for (size_t i = 0; inf && i < (size_t)f.width * f.height; ++i) {
                memcpy(&bits, &f.depth[i], sizeof bits);
                inf = bits == 0x7f800000u;
            }
            check("fallback lost in its depths: device_lost", f.device_lost, 1);
            check("fallback lost in its depths: black whole, not the colours read",
                  f.rgba != NULL && all_black(&f), 1);
            check("fallback lost in its depths: +INFINITY", inf, 1);
            check("fallback lost in its depths: jb_check", jb_check(jb, NULL),
                  JB_ERROR_DEVICE_LOST);
        }
        logged[0] = '\0';
        jb_destroy(jb);
    }
    opt.readback_fixed = 0;
    free(ref);
    free(zref);
    check("fallback: every allocation freed", live, 0);
}

/* jb_frame_get allocates nothing through the configuration's allocator.
   Try a fresh 4x frame, the thread count raised between submit and get,
   and a fresh context whose submit cannot make the pool. Measure its
   allocation through the same callback, independent of platform. */
static void inflight_no_alloc(void)
{
    size_t pool_bytes = 0;
    jbi_allocator alloc = {count_alloc, count_free, &pool_bytes};

    jbi_pool_destroy(jbi_pool_create(&alloc));
    check("get without allocating: measured pool", pool_bytes != 0, 1);
    for (int fresh = 0; fresh < 2; ++fresh) {
        jb_result r = JB_OK;
        jb_context *jb;
        jb_frame_result f;

        set_fault(NULL, 0, 0);
        share_device();
        create_scale = 4;
        create_threads = 4;
        jb = create(0, &r);
        create_scale = 1;
        create_threads = 0;
        check("get without allocating: created", jb != NULL, 1);
        if (jb == NULL)
            return;
        inflight_scene(jb, 0);
        for (int k = 0; k < 2 - fresh; ++k) {
            if (fresh) {
                refused = 0;
                refuse_size = pool_bytes;
            }
            check("get without allocating: submit", jb_frame_submit(jb, 0), JB_OK);
            refuse_size = 0;
            if (fresh) {
                int workers;

                check("get without allocating: pool refused at the submit", refused,
                      jbi_pool_can_grow());
                check("get without allocating: no pool after refusal",
                      jbi_api_pool_made(jb, &workers) == NULL, 1);
            }
            if (k == 1)
                check("get without allocating: more threads", jb_set_threads(jb, 8), JB_OK);
            allocs = 0;
            check("get without allocating: get", jb_frame_get(jb, &f), JB_OK);
            check(fresh    ? "get without allocating: no pool made at the submit"
                  : k == 0 ? "get without allocating: fresh, 4 workers"
                           : "get without allocating: threads raised since the submit",
                  allocs, 0);
            check("get without allocating: drawn", f.device_lost == 0 && f.width == 1280, 1);
        }
        jb_destroy(jb);
    }
    check("get without allocating: every allocation freed", live, 0);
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
    set_fault(NULL, 0, 0);
    shared = jbi_vk_shared_create(&opt, log_fn, NULL, NULL);
    if (shared == NULL) {
        printf("FAIL: no Vulkan device to share\n");
        return 1;
    }
    test_requests();
    test_memory();
    test_buffers_refused();
    test_driver();
    test_device_lost();
    test_readback_lost(0);
    test_readback_lost(1);
    test_scale_lost();
    test_depth_lost();
    test_frame_view();
    inflight_after(1, FAIL_NONE, 0, "in flight, waited for, healthy");
    inflight_after(0, FAIL_NONE, 0, "in flight, not waited for, healthy");
    inflight_after(1, FAIL_LOST, 1, "in flight, waited for, then lost");
    inflight_after(0, FAIL_LOST, 0, "in flight, not waited for, then lost");
    inflight_after(0, FAIL_OOM, 0, "in flight, not waited for, then out of memory");
    inflight_ready_counter(0, "ready, the counter behind");
    inflight_ready_counter(VK_OOM_HOST, "ready, the counter unread");
    inflight_fallback();
    inflight_no_alloc();
    test_pipelines();
    test_loader();
    test_devices();
    /* what the contexts left behind on it, the layer says here */
    jbi_vk_shared_destroy(shared);
    printf("vk_entry: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
