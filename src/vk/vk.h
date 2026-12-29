/*
 * The Vulkan backend (backend.h), jitterbug_vk: VRAM on the device, drawn
 * by compute shaders that follow the software backend's rules
 * (src/soft) to the bit, from the records and the queue policy every
 * backend shares (src/raster). The core never depends on it: whoever
 * links jitterbug_vk creates the backend and hands it to a context.
 *
 * This version draws every primitive at every scale up to JBI_MAX_SCALE,
 * in the passes the software backend draws it in: fills, triangles, lines
 * and rectangles, untextured and textured (4-, 8- and 15-bit, the CLUT
 * cache, perspective-correct texturing). Transfers, fills, scanout, stale
 * tiles (exact_1x off), the configuration calls, the test-only operations
 * (backend.h) and checkpoints are complete, in both planes.
 *
 * libvulkan is opened when a backend is created (src/vk/loader.c), not
 * linked: a program linking jitterbug_vk runs, and can fall back to the
 * software backend, where Vulkan is missing.
 *
 * Choosing the device. Among the devices with what the backend needs
 * (Vulkan 1.2, shaderInt64, timelineSemaphore, a compute queue), a
 * discrete GPU is preferred, then an integrated one, a virtual one, a CPU
 * one, in that order, and the loader's order among equals. The choice can
 * be forced by jbi_vk_options.device or, when that is NULL, the
 * configuration's backend_device (jb_config.backend_device) or, when that
 * is NULL or empty, the environment variable JB_VULKAN_DEVICE: 32
 * hexadecimal digits are a device's id (its deviceUUID, as
 * jb_vulkan_devices gives it, in either case), a decimal number is an
 * index in the loader's list of devices, anything else a part of the
 * device's name (case-sensitive; the first device whose name contains
 * it). A forced device is found by that identity alone, before any
 * device is probed, and is then the only one tried: if it is missing, an
 * id two devices share, or it lacks what is needed, creation fails with
 * JBI_VK_UNSUPPORTED, and nothing about another device can fail it. One
 * survey of the devices (loader.c, survey) makes both this choice and
 * jb_vulkan_devices' list.
 */
#ifndef JBI_VK_VK_H
#define JBI_VK_VK_H

#include <stddef.h>
#include <stdint.h>

#include <jitterbug.h>

#include "core/backend.h"
#include "core/config.h"

/* Why jbi_vk_create returned NULL. */
enum {
    JBI_VK_OK = 0,
    /* No loader, no device with what the backend needs, a forced device
       that is not there or lacks it, a validation layer asked for and
       missing, or the driver refusing to start. */
    JBI_VK_UNSUPPORTED,
    /* Host memory (the configuration's allocator, or the driver's) or
       device memory ran out. */
    JBI_VK_NO_MEMORY,
};

/*
 * A Vulkan call made to fail, for tests of the failure paths, in the
 * build with the fault hook only (jitterbug_vk_faults, which the tests of
 * failures link; jitterbug_vk refuses faults with JBI_VK_UNSUPPORTED and
 * has no hook in its calls): every call
 * of the function named (as in the API, "vkWaitSemaphores") after the
 * first `skip` returns `result` (a VkResult, such as -1,
 * VK_ERROR_OUT_OF_HOST_MEMORY, or -3, VK_ERROR_INITIALIZATION_FAILED)
 * without being made. The calls that can be failed are those whose
 * failure the backend handles: creation's (the loader's queries,
 * instance, device, memory, buffers, pipelines, command pools and
 * buffers, descriptors, the semaphore) and the batches' (begin, end,
 * submit, wait, reset, flush and invalidate).
 */
typedef struct jbi_vk_fault {
    const char *call;
    int skip;
    int result;
} jbi_vk_fault;

enum { JBI_VK_FAULTS = 4 };

typedef struct jbi_vk_shared jbi_vk_shared;

typedef struct jbi_vk_options {
    /* The device to use (above, "Choosing the device"); NULL takes the
       configuration's backend_device, then JB_VULKAN_DEVICE, and without
       either the best device is chosen. */
    const char *device;
    /* The Vulkan loader to open, a file name or path; NULL for the
       platform's (libvulkan.so.1 and libvulkan.so, libvulkan.1.dylib,
       vulkan-1.dll). */
    const char *loader;
    /* Nonzero, or JB_VULKAN_VALIDATION set to 1: run with Khronos'
       validation layer, synchronisation validation included where the
       layer has it, and report every message it gives through the
       configuration's log, errors beginning "jitterbug: Vulkan validation
       error: " (to stderr when there is no log). Fails with
       JBI_VK_UNSUPPORTED without the layer. */
    int validation;
    /* Tests only: calls made to fail (above), up to JBI_VK_FAULTS. */
    const jbi_vk_fault *faults;
    int nfaults;
    /* Tests only: nonzero, every rectangle is counted among the primitives
       not drawn (jbi_vk_unsupported_draws), though it is drawn, as a
       backend that did not draw everything would count it: the guards on
       that count (tests/vk_force.c, tests/backend_select.c) are tested
       with it, now that nothing else is counted. */
    int phantom_rects;
    /* Tests only: nonzero, every affine scaled triangle is drawn by the
       128-bit route, as if its record were JBI_RM_WIDE (draw.comp's
       FORCE_WIDE; raster_hires.c's JBI_HIRES_FORCE_WIDE in software), so
       that the compact route can be compared with it on the
       device (backend_select.h, vk-wide). A perspective-correct one
       (JBI_RM_PERSP) takes neither route, forced or not. */
    int force_wide;
    /* Tests only: the drawing a submission holds (vk_state.h,
       JBI_VK_BATCH_WORK, in its units) when above 0, so that a small
       one cuts drawing into many submissions, serial draws into a row
       or a few each. */
    long long batch_work;
    /* Tests only: nonzero, a readback records no copy, as if the device
       had dropped the submission (as amdgpu drops a lost context's): its
       mark is missing, which must fail the backend as lost. */
    int drop_readbacks;
    /* Tests only: n above 0, the n-th submission after creation signals
       its timeline value without running its commands, as a submission
       the device dropped (batch.c, "Marks"): its batch's mark is missing,
       which must fail the backend as lost. */
    int drop_submission;
    /* Tests only: nonzero, the readback buffer's marks hold, before the
       backend zeroes them, the values the first readback and each batch's
       first submission write, as memory used before may: a dropped one
       must still be found. */
    int stale_marks;
    /* Tests only: nonzero, host-visible memory is taken for not coherent
       (flushed and invalidated, as on devices whose memory is not), in
       atoms of 256 bytes (Vulkan's largest nonCoherentAtomSize), and each
       range flushed or invalidated is checked: whole atoms of its memory,
       and meeting nothing a submission not yet waited for may write
       (jbi_vk_stats.sync_faults, logged). */
    int check_sync;
    /* Tests only: nonzero, the readback buffer keeps its first size (all
       of the 1x VRAM) and never grows to hold a frame, so that a large
       scanout goes in bands of rows, a readback each (src/vk/transfer.c,
       "Scanout"), as where there is no memory for more. */
    int readback_fixed;
    /* Tests only: where draw.comp keeps the pixels it draws (its
       PX_SHARED): 0 by the device (workgroup memory, but on a CPU device
       its own arrays: shaders.c), 1 workgroup memory on any device, so
       that a CPU device's tests run that code too (backend_select.h,
       vk-px-shared). */
    int px_shared;
    /* Tests only: nonzero, no triangle's depth is taken from its
       perspective-correct W plane (draw.c, depth_share), so that the
       depth's own evaluation beside perspective-correct values, which
       the console's depths never reach, is tested too
       (backend_select.h, vk-no-depth-share). */
    int no_depth_share;
    /* Optional initial VkPipelineCache blob (jb_vulkan_options). */
    const void *pipeline_cache;
    size_t pipeline_cache_size;
    /* Tests only: a Vulkan device, layouts and pipeline cache owned by
       the test harness (jbi_vk_shared_create) and shared across contexts
       in the same process so software drivers without a pipeline cache
       (lavapipe) compile each shader once. NULL for a device of the
       backend's own. */
    jbi_vk_shared *shared;
} jbi_vk_options;

/*
 * A Vulkan backend configured from cfg (scale, dither, threads, exact_1x,
 * log, alloc), with VRAM zero; opt NULL for the defaults. *scale gets the
 * scale in effect: cfg->scale, or 1 when there is no memory for the
 * scaled plane, as the software backend falls back. A scale whose plane
 * the device's storage buffers cannot hold (maxStorageBufferRange) is
 * JBI_VK_UNSUPPORTED. NULL on failure, with *result saying why
 * (JBI_VK_*); result may be NULL.
 */
jbi_backend *jbi_vk_create(const jbi_config *cfg, const jbi_vk_options *opt, int *scale,
                           int *result);

/*
 * jbi_vk_create as a backend factory (config.h, jbi_backend_factory), for
 * jbi_config.backend: user is a jbi_vk_options (NULL for the defaults),
 * JBI_VK_UNSUPPORTED becomes JBI_CREATE_UNSUPPORTED and JBI_VK_NO_MEMORY
 * JBI_CREATE_NO_MEMORY. Any Vulkan failure that is not out of memory, the
 * initial clear's included, is JBI_CREATE_UNSUPPORTED. It never falls
 * back to another backend; host memory comes from cfg->alloc.
 */
jbi_backend *jbi_vk_factory(const jbi_config *cfg, void *user, int *scale,
                            jbi_create_status *status);

/*
 * The public entry point, jb_vulkan (include/jitterbug_vk.h; entry.c), with
 * options: req answered (core/config.h, jb_backend_request) through
 * jbi_vk_factory with opt (NULL for the defaults), opt->loader NULL taking
 * the environment's JB_VULKAN_LOADER, and another release's request
 * refused. jb_vulkan is this with NULL; tests pass options (faults).
 */
struct jb_backend_request;
void jbi_vk_request(struct jb_backend_request *req, const jbi_vk_options *opt);
/* The optional synchronous frame in cached device memory (config.h). */
const uint8_t *jbi_vk_frame_view(jbi_backend *b, int x, int y, int w, int h, unsigned opaque);

/*
 * jb_vulkan_devices (include/jitterbug_vk.h; entry.c) with options: opt's
 * loader and faults (NULL for none, as jb_vulkan_devices has), the rest
 * of it unused. tests/vk_entry.c makes its calls fail with it.
 */
struct jb_vulkan_device;
int jbi_vk_list(const jbi_vk_options *opt, struct jb_vulkan_device *devices, int capacity,
                jb_result *result);

typedef struct jbi_vk jbi_vk;

/* The backend as a Vulkan one made by this library (its destroy is this
   library's), or NULL if it is another kind. */
jbi_vk *jbi_vk_from(jbi_backend *b);

/* The largest scale, 1 to JBI_MAX_SCALE, whose scaled plane a device with
   these limits holds (maxStorageBufferRange; scaled.c): the rule
   jbi_vk_create and configure refuse a scale by. */
struct VkPhysicalDeviceLimits;
int jbi_vk_max_scale(const struct VkPhysicalDeviceLimits *limits);

/* ------------------------------------------------------------------------ */
/* Tests only. */

/* Tests only: a Vulkan device, layouts and lazily compiled pipelines
   shared across contexts in one test process (jbi_vk_options.shared).
   Every context still allocates its own buffers, pools, command buffers,
   timeline semaphore and queue policy, and has its own faults
   (jbi_vk_options.faults) in the calls it makes itself: not in those that
   made the device, its layouts and its pipelines, which a test that fails
   them, or one of a device's own teardown, needs a device of its own for.
   log gets the validation layer's messages about every context's calls
   (NULL: none). */
jbi_vk_shared *jbi_vk_shared_create(const jbi_vk_options *opt, jbi_log_fn log, void *log_user,
                                    int *result);
void jbi_vk_shared_destroy(jbi_vk_shared *sh);

/* How many primitives were submitted that this version does not draw in
   full (vk.c, "Drawing"): none, but for jbi_vk_options.phantom_rects. */
long jbi_vk_unsupported_draws(const jbi_vk *v);

/* Whether the device failed after creation (lost, or out of memory in a
   submission). From then on nothing reaches VRAM, and store and scanout
   return zeros; the failure is logged. A lost device is noticed by the
   first call that reports it (a submission, a wait) or by a readback
   whose copy did not run (transfer.c, "the mark"): before any store or
   scanout returns pixels of it, so that none returns a lost device's
   pixels as if they were drawn. */
int jbi_vk_failed(const jbi_vk *v);
/* The Vulkan result of that failure (VkResult, negative): -4,
   VK_ERROR_DEVICE_LOST, for a lost device, or an out-of-memory one; 0
   while the backend has not failed. */
int jbi_vk_failure(const jbi_vk *v);

/* The device in use, as the driver names it. */
const char *jbi_vk_device_name(const jbi_vk *v);

/* n entries of the palette pool from entry `at` (the queue policy's
   slots: SNAPSHOT, PALETTE_MOVE), after the work recorded so far; the
   queue stays queued. Returns 1, or 0 for a range outside the pool or a
   failed device. */
int jbi_vk_read_pool(jbi_vk *v, int at, int n, uint16_t *dst);

/* What has run on the device: command buffers submitted, dispatches and
   copies recorded, staging bytes handed out, and the timeline semaphore's
   value (the submissions the device has finished). */
typedef struct jbi_vk_stats {
    uint64_t submits, dispatches, copies, staged, completed;
    uint64_t serial_dispatches; /* of dispatches, those drawing serially */
    /* of dispatches, draw.comp's given a perspective-correct triangle,
       which have the perspective-correct code (draw.c, "Pipelines"; a
       serial one has it whatever its record) */
    uint64_t persp_dispatches;
    /* CLUT snapshots recorded, and the dispatches that recorded them (of
       dispatches: src/vk/vk.c, "Palettes") */
    uint64_t snapshots, snapshot_dispatches;
    /* readbacks, each a wait for the device (src/vk/transfer.c) */
    uint64_t readbacks;
    /* jbi_vk_options.check_sync: ranges flushed or invalidated, checked,
       and those that were not whole atoms or met what a submission
       still running may write */
    uint64_t sync_checks, sync_faults;
    /* and of them, batch marks invalidated while another batch was not
       yet waited for */
    uint64_t sync_marks_live;
    /* the work one submission may hold (src/vk/vk_state.h,
       JBI_VK_BATCH_WORK, or jbi_vk_options.batch_work), and the most any
       batch has held since creation: over the budget only where one
       piece never cut is (src/vk/draw.c, "Work") */
    uint64_t work_budget, work_peak;
    /* frames in flight taken on the device (src/vk/transfer.c, "Frames in
       flight"), not by the caller in their place */
    uint64_t frames_taken;
} jbi_vk_stats;
void jbi_vk_stats_get(jbi_vk *v, jbi_vk_stats *st);

/* The readback buffer's size in bytes (src/vk/transfer.c, "Scanout"). */
uint64_t jbi_vk_readback_bytes(const jbi_vk *v);
/* How many times the call of fault i (jbi_vk_options.faults) has been
   made, failed or not, counting from creation; -1 in a build without the
   fault hook or for no such fault. */
int jbi_vk_fault_calls(const jbi_vk *v, int i);

/*
 * Bins (src/vk/draw.c, "Bins"): the squares of a plane's pixels, 1 <<
 * shift a side, that draw.comp's tiled dispatches draw, a workgroup's
 * worth or a few. A set of them in the plane at scale n (1 the 1x plane,
 * else the scaled one, 1024 n x 512 n pixels): bit c of row[r][w] is the
 * bin at column 32 w + c, row r; (1024 n) >> shift columns and
 * (512 n) >> shift rows, at most JBI_VK_BIN_COLS and JBI_VK_BIN_ROWS. A
 * bin's id is row << 8 | column. Every bin marked is in rows y0..y1
 * (none when y0 > y1).
 */
enum {
    JBI_VK_BIN_COLS = 256,
    JBI_VK_BIN_ROWS = 128,
    JBI_VK_BIN_WORDS = JBI_VK_BIN_COLS / 32,
    JBI_VK_BINS = JBI_VK_BIN_COLS * JBI_VK_BIN_ROWS, /* ids 0..JBI_VK_BINS - 1 */
};
typedef struct jbi_vk_bins {
    int n, shift;
    int y0, y1;
    uint32_t row[JBI_VK_BIN_ROWS][JBI_VK_BIN_WORDS];
} jbi_vk_bins;

/* An empty set of bins of 1 << shift pixels a side in the plane at scale
   n, whose columns and rows must fit. */
void jbi_vk_bins_init(jbi_vk_bins *b, int n, int shift);

/* The shift of the bins draw.c draws the pass at scale n in (1: the 1x
   pass). */
int jbi_vk_bin_shift(int n);

/* The 1x tiles (src/raster/policy.h) the queue counts a record as
   writing, for its hazards, added to *out, and the bins it is drawn in
   (src/vk/draw.c), added to *out at its scale and shift. rec is a
   record of the pass at scale n: n 1 the 1x pass's (jbi_fill_rec,
   jbi_tri_rec, jbi_line_rec, jbi_rect_rec), above 1 the scaled pass's
   (jbi_fill_rec, jbi_htri_rec, jbi_hline_rec, jbi_rect_rec at scale n).
   Every pixel the record can write must lie in one of them (scaled
   pixels by the 1x pixel holding them, for tiles); a line's are exactly
   those holding a pixel it draws. For tests (tests/vk_backend.c). */
struct jbi_tiles;
void jbi_vk_rec_tiles(const void *rec, int n, struct jbi_tiles *out);
void jbi_vk_rec_bins(const void *rec, jbi_vk_bins *out);

/*
 * Runs a compute shader on the backend's device, after everything
 * recorded so far has finished (queued primitives stay queued): spirv
 * (bytes long) with one storage buffer at set 0, binding 0, holding a copy
 * of data (size bytes, a multiple of 4) that is copied back when it is
 * done, push constants push (push_size bytes, at most 128, 0 for none) and
 * groups x 1 x 1 workgroups. Returns 1, or 0 if it could not be run
 * (logged). For shader tests (tests/vk_wide.c).
 */
int jbi_vk_run_compute(jbi_vk *v, const uint32_t *spirv, size_t bytes, void *data, size_t size,
                       const void *push, uint32_t push_size, uint32_t groups);

#endif
