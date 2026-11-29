/*
 * The Vulkan backend's state, shared by its files: vk.c (the backend
 * operations, the queue policy's events), batch.c (command buffers,
 * staging, barriers, submission), draw.c (the queue of records, its
 * binning into tiles and its hazards), transfer.c (fill, load, store,
 * copy, scanout), scaled.c (the scaled plane) and shaders.c (the
 * embedded SPIR-V). vk.c's opening comment is the design:
 * memory, batches, drawing and synchronisation.
 */
#ifndef JBI_VK_VK_STATE_H
#define JBI_VK_VK_STATE_H

#include <stdint.h>

#include "core/backend.h"
#include "core/config.h"
#include "raster/policy.h"
#include "raster/setup.h"
#include "vk/loader.h"
#include "vk/vk.h"

enum {
    /* Batches (vk.c, "Batches"): command buffers in flight at once, each
       with its own staging. */
    JBI_VK_BATCHES = 3,
    /* A batch's staging: a whole-VRAM load (1 MiB) fits, as do two
       drawing dispatches (JBI_VK_CHUNK) and many row loads. */
    JBI_VK_STAGING = 2 << 20,
    /* The most staging one drawing dispatch's records, tile headers and
       record lists take (vk.c, "Drawing"): a queue that needs more is
       drawn in several dispatches, in order. */
    JBI_VK_CHUNK = JBI_VK_STAGING / 2,
    /* Commands a batch records before it is submitted, which bounds the
       command buffer and how long the device waits for work. */
    JBI_VK_BATCH_COMMANDS = 2048,
    /* Primitives the queue policy lets wait (as the software backend's
       queue, so that both see the same flushes). */
    JBI_VK_QUEUE_MAX = 8192,
    /* The palette pool, in 16-bit entries (as the software backend's),
       and after it two areas of 256: where PALETTE_MOVE goes through, and
       the checkpoint's saved palette. */
    JBI_VK_POOL = 65536,
    JBI_VK_POOL_SCRATCH = JBI_VK_POOL,
    JBI_VK_POOL_SAVED = JBI_VK_POOL + 256,
    JBI_VK_POOL_ENTRIES = JBI_VK_POOL + 512,
    /* The 1x VRAM in 32-bit words, and the readback buffer, which holds
       all of it (and as many rows of the scaled plane as fit: transfer.c,
       read_rows). */
    JBI_VK_WORDS_W = JBI_VRAM_W / 2,
    JBI_VK_VRAM_BYTES = JBI_VRAM_W * JBI_VRAM_H * 2,
    /* Scratch (scratch.glsl): a store's averaged pixels, at most all of
       the 1x VRAM, and the serial copy's row, at most a scaled one. It is
       the pool's buffer after its entries, from byte JBI_VK_SCRATCH_AT,
       so that the descriptor set has four storage buffers, the most every
       device has for a stage (maxPerStageDescriptorStorageBuffers). */
    JBI_VK_SCRATCH_BYTES = JBI_VK_VRAM_BYTES,
    JBI_VK_SCRATCH_AT = JBI_VK_POOL_ENTRIES * 2,
    JBI_VK_POOL_BYTES = JBI_VK_SCRATCH_AT + JBI_VK_SCRATCH_BYTES,
    /* The descriptor set's bindings (bindings.glsl), storage buffers all. */
    JBI_VK_BINDINGS = 4,
    /* Push constants every pipeline may have. */
    JBI_VK_PUSH_BYTES = 64,
};

_Static_assert((int)JBI_VK_POOL >= (int)JBI_POLICY_POOL_MIN, "the policy's smallest pool");
_Static_assert((int)JBI_VK_SCRATCH_BYTES >= JBI_VRAM_W * JBI_MAX_SCALE * 4,
               "scratch holds a scaled row, a word a pixel (copy_rows.comp)");
_Static_assert(JBI_VK_SCRATCH_AT / 4 == 33024 && JBI_VK_SCRATCH_AT % 4 == 0,
               "scratch.glsl: SCRATCH_WORD");
_Static_assert(JBI_VK_BINDINGS <= 4, "Vulkan's maxPerStageDescriptorStorageBuffers minimum");

/* The pipelines (shaders.c). */
enum {
    JBI_VK_PIPE_DRAW,
    JBI_VK_PIPE_LOAD,
    JBI_VK_PIPE_COPY,
    JBI_VK_PIPE_COPY_ROWS,
    JBI_VK_PIPE_REPLICATE,
    JBI_VK_PIPE_AVERAGE,
    JBI_VK_PIPES,
};

/* The passes a queued record is drawn in (draw.c): the 1x pass, over the
   1x plane, and the scaled one. */
enum {
    JBI_VK_PASS_1X = 1,
    JBI_VK_PASS_SCALED = 2,
    /* Not a pass: the record reads tiles it writes, so it is drawn by
       itself, serially, where it stands in the queue (draw.c). */
    JBI_VK_SERIAL = 4,
};

/* Where a load goes (transfer.c): a load into both planes (the scaled
   one above 1x, each pixel an N x N block), or a raw write (POKE) into
   one, in its own pixels. */
enum {
    JBI_VK_LOAD_PLANES,
    JBI_VK_LOAD_RAW_1X,
    JBI_VK_LOAD_RAW_SCALED,
};

typedef struct jbi_vk_batch {
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkDescriptorSet set;  /* binds this batch's staging */
    jbi_vk_buffer staging;
    size_t used;          /* staging bytes handed out */
    uint64_t value;       /* the timeline value its last submission signals; 0 none */
    int recording;
    int commands;
} jbi_vk_batch;

/* A load recorded but not yet in the command buffer, which the next row
   of the same transfer may extend (vk.c, "Loads"). */
typedef struct jbi_vk_load {
    int active;
    int target;          /* JBI_VK_LOAD_* */
    uint32_t x, y, w, h; /* in the target's pixels: 1x ones, or scaled for a raw write */
    uint32_t src, pitch; /* staged pixels */
    jbi_mask mask;
} jbi_vk_load;

struct jbi_vk {
    jbi_backend base; /* first: the interface */
    jbi_allocator alloc;
    jbi_vk_device dev;

    jbi_vk_buffer vram;     /* device-local, JBI_VK_VRAM_BYTES */
    jbi_vk_buffer pool;     /* device-local, JBI_VK_POOL_ENTRIES 16-bit entries, then scratch */
    jbi_vk_buffer readback; /* host-visible, JBI_VK_VRAM_BYTES */
    jbi_vk_buffer saved;    /* device-local, JBI_VK_VRAM_BYTES: a checkpoint's (vk.c) */
    /* The scaled plane (scaled.c): device-local, jbi_vk_plane_bytes(scale)
       above 1x, else none; and a checkpoint's copy of it, made by the
       first checkpoint_begin at this scale. */
    jbi_vk_buffer hvram;
    jbi_vk_buffer hsaved;
    int scale;              /* N: 1, or the scaled plane's scale */

    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkDescriptorPool descriptors;
    VkPipeline pipes[JBI_VK_PIPES];

    VkSemaphore timeline;
    uint64_t submitted; /* the value the last submission signals */
    jbi_vk_batch batches[JBI_VK_BATCHES];
    int open;           /* the batch commands go to */
    int barrier_due;    /* a command since the last barrier may write */
    jbi_vk_load load;

    jbi_policy policy;
    /* The primitives to draw (vk.c, "Drawing"), in order: their records
       packed in recs (JBI_VK_QUEUE_MAX of the largest, jbi_tri_rec),
       record k at word rec_at[k] (rec_at[nrecs] the end), the tiles each
       may write, and the tiles all of them write and read (vk.c,
       "Textures"). released: they are released work (DRAW events), drawn
       before anything else is recorded; else they are the policy's
       queue, drawn at its FLUSH. */
    uint32_t *recs;
    uint32_t *rec_at;    /* JBI_VK_QUEUE_MAX + 1 */
    jbi_tiles *rec_tiles; /* JBI_VK_QUEUE_MAX */
    uint8_t rec_pass[JBI_VK_QUEUE_MAX]; /* the passes each is drawn in, JBI_VK_PASS_* */
    jbi_tiles queue_writes, queue_reads; /* the records' tiles together (draw.c) */
    int nrecs;
    int released;

    int threads, dither;
    int persp_span, persp_span_1x; /* jbi_config's, after their defaults */
    jbi_backend_test test;         /* the test-only operations (vk.c) */
    long unsupported;
    int failed;
    uint64_t dispatches, copies, submits, staged;
    VkResult fail_result; /* the first failure's (jbi_vk_fail) */
};

/* batch.c */

/* Creates the batches' command pools, staging and descriptor sets and the
   timeline semaphore (JBI_VK_OK or why not); destroy after a wait. */
int jbi_vk_batches_create(jbi_vk *s);
void jbi_vk_batches_destroy(jbi_vk *s);
/*
 * Room for `bytes` of staging (aligned to 4) and for one more command in
 * the open batch, submitting it first when it has not. Returns 1 with the
 * byte offset in the open batch's staging in *offset (0 for bytes 0),
 * whose memory is at jbi_vk_staged; or 0 once the device has failed,
 * including when that submission or the wait for the next batch's
 * previous one failed: then the device may still be using that staging,
 * and nothing may be written to it or recorded. Called before the command
 * that uses it is recorded, which then goes into the same batch. bytes is
 * at most JBI_VK_STAGING.
 */
int jbi_vk_reserve(jbi_vk *s, size_t bytes, uint32_t *offset);
void *jbi_vk_staged(jbi_vk *s, uint32_t offset);
/* The open batch's command buffer, ready for one more command after the
   pending load and the barrier it needs; NULL once the device failed. */
VkCommandBuffer jbi_vk_cmd(jbi_vk *s);
/* A dispatch of pipeline pipe with push constants, groups x by y. */
void jbi_vk_dispatch(jbi_vk *s, int pipe, const void *push, uint32_t push_size, uint32_t gx,
                     uint32_t gy);
/* Records the pending load (vk.c, "Loads"), if there is one. */
void jbi_vk_emit_load(jbi_vk *s);
/* Points every batch's descriptor set at the buffers (bindings.glsl);
   only while no batch is in flight (at creation, after jbi_vk_finish). */
void jbi_vk_batches_bind(jbi_vk *s);
/* Submits the open batch, if it has commands; no wait. */
void jbi_vk_submit(jbi_vk *s);
/* Submits and waits for everything submitted. */
void jbi_vk_finish(jbi_vk *s);
/* Logs a failed call and stops the backend using the device. */
void jbi_vk_fail(jbi_vk *s, const char *what, VkResult r);

/* shaders.c: the pipelines, created on the backend's layout. */
int jbi_vk_pipelines_create(jbi_vk *s);
void jbi_vk_pipelines_destroy(jbi_vk *s);

/* draw.c: the queue of records (vk.c, "Drawing"). */
/* Allocates the queue (JBI_VK_OK or JBI_VK_NO_MEMORY); freed by
   jbi_vk_queue_free. */
int jbi_vk_queue_alloc(jbi_vk *s);
void jbi_vk_queue_free(jbi_vk *s);
/* p's record, with its palette in pool slot `slot` (-1: none), added to
   the queue if this version draws p and it draws anything; drawn first
   or alone where it meets the queue's tiles or its own (draw.c). */
void jbi_vk_queue_add(jbi_vk *s, const jbi_prim *p, int slot);
/* The queue drawn, then p alone, serially (the policy's ALONE). */
void jbi_vk_draw_alone(jbi_vk *s, const jbi_prim *p, int slot);
/* Whether this version draws p's 1x pass, and, above 1x, its scaled
   pass (else it is counted as not drawn: vk.c, vk_submit). */
int jbi_vk_draws(const jbi_prim *p);
int jbi_vk_scaled_draws(const jbi_prim *p);
/* Draws every record in the queue, in order, and empties it. */
void jbi_vk_draw_queue(jbi_vk *s);
/* Empties the queue, released records too, drawing nothing (at a
   rollback, which puts back every pixel they could draw). */
void jbi_vk_queue_drop(jbi_vk *s);

/* transfer.c: the backend operations. */
void jbi_vk_op_fill(jbi_backend *b, int x, int y, int w, int h, uint16_t color);
void jbi_vk_op_load(jbi_backend *b, int x, int y, int w, int h, const uint16_t *src,
                    jbi_mask mask);
void jbi_vk_op_store(jbi_backend *b, int x, int y, int w, int h, uint16_t *dst);
void jbi_vk_op_store_1x(jbi_backend *b, int x, int y, int w, int h, uint16_t *dst);
void jbi_vk_op_copy(jbi_backend *b, int sx, int sy, int dx, int dy, int w, int h,
                    jbi_mask mask);
void jbi_vk_read_raw(jbi_vk *s, int plane, int x, int y, int w, int h, uint16_t *dst);
void jbi_vk_write_raw(jbi_vk *s, int plane, int x, int y, int w, int h, const uint16_t *src);
int jbi_vk_op_scanout(jbi_backend *b, int x, int y, int w, int h, int rgb24, int enabled,
                      void *pixels, int *width, int *height, int *stride);
/* n regions of buffer `from` copied into the readback buffer once
   everything recorded before has run, bytes of it (from its start) then
   visible to the host. Returns 1, or 0 once the device failed. Waits. */
int jbi_vk_readback(jbi_vk *s, VkBuffer from, uint32_t n, const VkBufferCopy *regions,
                    VkDeviceSize bytes);

/* scaled.c: the scaled plane (vk.c, "The scaled plane"). */
/* Its bytes at scale n (2 to 8). */
VkDeviceSize jbi_vk_plane_bytes(int n);
/* Whether a scaled plane at scale n fits one storage-buffer binding on
   this device (maxStorageBufferRange). */
int jbi_vk_plane_fits(const jbi_vk *s, int n);
/* The scale (1 to JBI_MAX_SCALE) made the backend's, as configure does:
   a new scaled plane made from the 1x one (also at the same scale), or
   none at 1x. Returns the scale in effect, the old one when the plane
   cannot be had (logged; nothing changed). After jbi_policy_configure. */
int jbi_vk_scaled_set(jbi_vk *s, int scale);
/* The scaled plane made from the 1x one (replicate.comp), recorded. */
void jbi_vk_scaled_replicate(jbi_vk *s);
/* The stale 1x tiles filled in from the scaled plane (the policy's
   RESOLVE; average.comp), recorded. */
void jbi_vk_scaled_resolve(jbi_vk *s, const jbi_tiles *tiles);
/* A store above 1x: the w x h 1x pixels from (x, y), wrapping, averaged
   from the scaled plane into dst; zeros once the device failed. Waits. */
void jbi_vk_scaled_store(jbi_vk *s, int x, int y, int w, int h, uint16_t *dst);

#endif
