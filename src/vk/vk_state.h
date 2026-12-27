/*
 * The Vulkan backend's state, shared by its files: vk.c (the backend
 * operations, the queue policy's events), batch.c (command buffers,
 * staging, barriers, submission), draw.c (the queue of records, its
 * bins and its hazards by tiles), transfer.c (fill, load, store,
 * copy, scanout), scaled.c (the scaled plane) and shaders.c (the
 * embedded SPIR-V). vk.c's opening comment is the design:
 * memory, batches, drawing and synchronisation.
 */
#ifndef JBI_VK_VK_STATE_H
#define JBI_VK_VK_STATE_H

#include <stdint.h>

#include "core/backend.h"
#include "core/compiler.h"
#include "core/config.h"
#include "raster/defer.h"
#include "raster/setup.h"
#include "vk/loader.h"
#include "vk/vk.h"

enum {
    /* Batches (vk.c, "Batches"): command buffers in flight at once, each
       with its own staging. Six, so that a frame in flight
       (include/jitterbug.h, jb_frame_submit) of a few submissions can run
       on the device while the next is recorded without the ring waiting
       for it (a 3x frame of examples/demo takes about three); the
       synchronous path takes no longer with more. */
    JBI_VK_BATCHES = 6,
    /* A batch's staging: a whole-VRAM load (1 MiB) fits, as do two
       drawing dispatches (JBI_VK_CHUNK) and many row loads. */
    JBI_VK_STAGING = 2 << 20,
    /* The most staging one drawing dispatch's records, bin headers and
       record lists take (vk.c, "Drawing"): a queue that needs more is
       drawn in several dispatches, in order. */
    JBI_VK_CHUNK = JBI_VK_STAGING / 2,
    /* Commands a batch records before it is submitted, which bounds the
       command buffer and how long the device waits for work. */
    JBI_VK_BATCH_COMMANDS = 2048,
    /* The work a batch holds before it is submitted, in units of about a
       pixel's work in a tiled dispatch (draw.c, "Work"): a GPU driver
       stops (loses the device for) a submission that runs too long,
       amdgpu after 10 s and Windows after 2 (TdrDelay), and one serial
       draw (vk.c, "Textures") of half of VRAM at 8x is 15.7 million
       pixels for one invocation, some 20 s on an integrated Radeon 610M.
       Every command counts its work (drawing, serial or tiled, copies,
       loads, resolves, the scaled plane made, checkpoints' copies,
       readbacks), and work is cut into submissions of at most this much:
       a serial draw by rows, and a row too long by its groups of eight
       pixels, a tiled record over too many bins by bins, copies, loads,
       the scaled plane made and averaged stores by rows, resolves by
       tiles, a checkpoint's planes by bands of 64 KiB (the largest pieces
       never cut: draw.c, "Work"). On that GPU, two compute
       units, among the slowest with Vulkan 1.2, a submission is then
       under a tenth of a second (draw.c, "Work"), twenty times under
       Windows' 2 s, for a GPU of half its speed a lane (int64 emulated,
       say) and a few times slower overall. More submissions cost little
       (a frame of heavy at 8x has some fifteen). */
    JBI_VK_BATCH_WORK = 1 << 24,
    /* The work of a pixel moved by a transfer: written in parallel (a
       copy, a load into a plane, the scaled plane made, a block averaged,
       a buffer copied or read back, two bytes a pixel), and a pixel of the
       serial copy (copy_rows.comp: one workgroup, row by row). Measured
       on the integrated Radeon at a few times less (0.2 ns and 4 ns a
       pixel, against 5 ns for a unit of tiled drawing), and so counted
       with room for a GPU whose memory is slower still. */
    JBI_VK_WORK_MOVE = 1,
    JBI_VK_WORK_MOVE_SERIAL = 4,
    /* Primitives the queue policy lets wait (as the software backend's
       queue, so that both see the same flushes). */
    JBI_VK_QUEUE_MAX = 8192,
    /* Their records: one for each pass a primitive is drawn in (draw.c). */
    JBI_VK_RECS = 2 * JBI_VK_QUEUE_MAX,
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
    /* The readback buffer at its smallest: all of VRAM. It grows to hold
       a whole scaled frame where memory allows (transfer.c, "Scanout"). */
    JBI_VK_READBACK_BYTES = JBI_VK_VRAM_BYTES,
    /* jb_frame's view is independent of both the readback buffer and
       all frames in flight. Only the latter have timeline slots. */
    JBI_VK_DISPLAY_SLOT = JBI_FRAME_SLOTS,
    JBI_VK_OUTPUTS = JBI_FRAME_SLOTS + 1,
    /* Snapshots held in one run (vk.c, "Palettes"), at most: a run's
       slots never share a pool word, so the pool's 65536 entries hold no
       more than 4096 runs of 16, and one dispatch has a workgroup each,
       under Vulkan's least maxComputeWorkGroupCount (65535). Each is
       SNAP_WORDS words of staging. */
    JBI_VK_SNAPS_MAX = 4096,
    JBI_VK_SNAP_WORDS = 4,
    /* The marks buffer (host-visible): the word each readback's command
       buffer writes after its copy (transfer.c, "the mark"), and a word
       for each batch, which its command buffer's last command writes, its
       timeline value (batch.c, "Marks"), and a word for each frame in
       flight, which its reads' command buffer writes after them
       (transfer.c, "Frames in flight"), each the first word of a slot of
       its own of JBI_VK_MARK_SLOT bytes: nonCoherentAtomSize is at most
       256, so each is its own atoms, and invalidating one counts as
       accessing no other, which submissions still running may be
       writing. Zeroed by the host before the device first runs anything,
       and never written by it again. */
    JBI_VK_MARK_SLOT = 256,
    JBI_VK_READBACK_MARK = 0,
    JBI_VK_BATCH_MARKS = JBI_VK_MARK_SLOT,
    JBI_VK_FRAME_MARKS = JBI_VK_MARK_SLOT * (1 + JBI_VK_BATCHES),
    JBI_VK_MARKS_BYTES = JBI_VK_MARK_SLOT * (1 + JBI_VK_BATCHES + JBI_FRAME_SLOTS),
    /* Scratch (scratch.glsl): a store's averaged pixels, at most all of
       the 1x VRAM, or the serial copy's row (at most a scaled one)
       alongside the retained palettes (draw.c, palette_at). It is
       the pool's buffer after its entries, from byte JBI_VK_SCRATCH_AT,
       so that the descriptor set has four storage buffers, the most every
       device has for a stage (maxPerStageDescriptorStorageBuffers). */
    JBI_VK_SCRATCH_BYTES = JBI_VK_VRAM_BYTES,
    JBI_VK_SCRATCH_AT = JBI_VK_POOL_ENTRIES * 2,
    JBI_VK_POOL_BYTES = JBI_VK_SCRATCH_AT + JBI_VK_SCRATCH_BYTES,
    /* Depth export's plane (vk.c, "Depth"; depth.glsl): the pool's buffer
       after scratch, from this byte, while depth export is on (the buffer
       is made again to hold it), so that the descriptor set keeps its
       four storage buffers. */
    JBI_VK_DEPTH_AT = JBI_VK_POOL_BYTES,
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
_Static_assert(JBI_VK_DEPTH_AT / 4 == 295168 && JBI_VK_DEPTH_AT % 4 == 0,
               "depth.glsl: DEPTH_WORD");
_Static_assert(JBI_VK_SNAPS_MAX <= 4096, "a run's dispatch: loader.c checks maxComputeWorkGroupCount[0]");

/* The pipelines (shaders.c), in the order jb_create makes them: the small
   ones, then draw.comp's eight, each a pass (the 1x one, or the scaled
   one) with or without the perspective-correct code (draw.comp, PERSP and
   SCALED), and without or with depth export's (DEPTH: made only while it
   is on), in the order draw.c's draw_pipe counts them. Specialised
   tiled pipelines follow those eight. */
enum {
    JBI_VK_PIPE_LOAD,
    JBI_VK_PIPE_COPY,
    JBI_VK_PIPE_COPY_ROWS,
    JBI_VK_PIPE_REPLICATE,
    JBI_VK_PIPE_AVERAGE,
    JBI_VK_PIPE_SNAPSHOT,
    JBI_VK_PIPE_SCANOUT,
    JBI_VK_PIPE_DRAW_1X,
    JBI_VK_PIPE_DRAW_1X_PERSP,
    JBI_VK_PIPE_DRAW_SCALED,
    JBI_VK_PIPE_DRAW_SCALED_PERSP,
    JBI_VK_PIPE_DRAW_1X_Z,
    JBI_VK_PIPE_DRAW_1X_PERSP_Z,
    JBI_VK_PIPE_DRAW_SCALED_Z,
    JBI_VK_PIPE_DRAW_SCALED_PERSP_Z,
    JBI_VK_PIPE_OPAQUE, /* opaque.glsl, a scaled tiled pass */
    JBI_VK_PIPE_OPAQUE_1X, /* its dithered 1x counterpart */
    JBI_VK_PIPE_NARROW_1X, /* all perspective planes fit in 64 bits */
    JBI_VK_PIPE_NARROW_SCALED,
    JBI_VK_PIPES,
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
    uint64_t work;        /* the drawing recorded, JBI_VK_BATCH_WORK's units */
    uint64_t checked;     /* the last value whose mark was found (batch.c, "Marks") */
    int reads_back;       /* its last submission's commands write the readback buffer */
} jbi_vk_batch;

/* A frame in flight (transfer.c, "Frames in flight"): its own readback
   buffer and the scanout's descriptor set pointed at it, the timeline
   value of the submission that holds its reads, its mark's value, and
   what it holds: a w x h display area at scale n (1x pixels), 15-bit rows
   pitch words apart or 24-bit 1x rows, then with zplane the depth plane's
   rows from byte zat (zinf: none to read, +INFINITY), the window's 1x
   columns zw and the area's first scaled column zx at the submit. */
typedef struct jbi_vk_frame {
    jbi_vk_buffer buf;
    VkDescriptorSet set;
    uint64_t value;
    uint32_t mark;
    int busy;
    int rgb24, zplane, zinf;
    uint32_t w, h, n, pitch, zw, zx;
    VkDeviceSize bytes, zat;
} jbi_vk_frame;

/* A load recorded but not yet in the command buffer, which the next row
   of the same transfer may extend (vk.c, "Loads"). */
typedef struct jbi_vk_load {
    int active;
    int target;          /* JBI_VK_LOAD_* */
    uint32_t x, y, w, h; /* in the target's pixels: 1x ones, or scaled for a raw write */
    uint32_t src, pitch; /* staged pixels */
    jbi_mask mask;
} jbi_vk_load;

/* CLUT snapshots held, not yet in the command buffer, which the next
   snapshot may join (vk.c, "Palettes"): count of them, their entries
   (JBI_VK_SNAP_WORDS words each) from word `at` of the open batch's
   staging, and the pool words they write, lo..hi - 1. */
typedef struct jbi_vk_snaps {
    int count;
    uint32_t at;
    uint32_t lo, hi;
} jbi_vk_snaps;

/* Above 1x the policy queue can be held as raw primitives with
   palette slots, after the released commands in a ring (draw.c).
   The saved palettes occupy seven banks of the pool's scratch. */
enum { JBI_VK_LOW_RUNS = 7 };

typedef struct {
    jbi_low_history history;
    jbi_draw_box box;
    int queued, head, colours, candidates;
    int clear; /* last retained fill still needed at the displayed scale */
} jbi_vk_low;

/* Repeated bins (reuse.c). Each tracked rectangle starts with a
   clear. Track all later writes until that rectangle is seen again. */
typedef struct {
    jbi_tiles changed;
    uint32_t rows[JBI_TILE_ROWS]; /* rows touched in each 32-row band */
    int valid, x, y;
} jbi_vk_picture;

typedef struct {
    jbi_vk_picture picture[2];
    int victim, recording; /* next to replace, current index + 1 or 0 */
    int fresh, end; /* consecutive palette slots captured since the last write */
} jbi_vk_reuse;

struct jbi_vk {
    jbi_backend base; /* first: the interface */
    jbi_allocator alloc;
    jbi_vk_device dev;
    jbi_vk_shared *shared; /* tests only (jbi_vk_options.shared); NULL when owned */

    jbi_vk_buffer vram;     /* JBI_VK_VRAM_BYTES, optionally host mapped */
    jbi_vk_buffer pool;     /* device-local, JBI_VK_POOL_ENTRIES 16-bit entries, then scratch */
    jbi_vk_buffer readback; /* host-visible, JBI_VK_READBACK_BYTES or a frame's (transfer.c) */
    jbi_vk_buffer marks;    /* host-visible, JBI_VK_MARKS_BYTES */
    jbi_vk_buffer saved;    /* device-local, JBI_VK_VRAM_BYTES: a checkpoint's (vk.c) */
    /* The scaled plane (scaled.c), optionally mapped at 2x, jbi_vk_plane_bytes(scale)
       above 1x, else none; and a checkpoint's copy of it, made by the
       first checkpoint_begin at this scale. */
    jbi_vk_buffer hvram;
    jbi_vk_buffer hsaved;
    int scale;              /* N: 1, or the scaled plane's scale */

    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkDescriptorPool descriptors;
    /* The scanout's descriptor set: the batches' bindings with the
       readback buffer in the staging's place (transfer.c, "Scanout"). */
    VkDescriptorSet readback_set;
    /* Frames in flight and a synchronous view (transfer.c).
       frames_taken counts only those in flight (jbi_vk_stats). */
    jbi_vk_frame frames[JBI_VK_OUTPUTS];
    VkDeviceSize view_refused; /* least refused size of the mapped view */
    uint32_t frame_marks;
    uint64_t frames_taken;
    VkPipeline pipes[JBI_VK_PIPES];

    VkSemaphore timeline;
    uint64_t submitted; /* the value the last submission signals */
    uint64_t waited;    /* the highest value a wait has returned for */
    uint64_t sync_checks, sync_faults; /* jbi_vk_options.check_sync (tests) */
    uint64_t sync_marks_live; /* of them, batch marks invalidated with another batch running */
    jbi_vk_batch batches[JBI_VK_BATCHES];
    int open;           /* the batch commands go to */
    int barrier_due;    /* a command since the last barrier may write */
    jbi_vk_load load;
    jbi_vk_snaps snaps;

    jbi_policy policy;
    /* The primitives to draw (vk.c, "Drawing"), in order: their records,
       a primitive's 1x one before its scaled one, packed in recs
       (JBI_VK_QUEUE_MAX primitives' worth of the largest of each pass,
       jbi_tri_rec and jbi_htri_rec), record k at word rec_at[k]
       (rec_at[nrecs] the end), the tiles each may write, its pass and
       whether it is drawn serially (draw.c, rec_flags), and the tiles all
       of them write and read (vk.c, "Textures"). released: they are
       released work (DRAW events), drawn before anything else is
       recorded except independent loads and snapshots (vk.c, "Palettes
       ahead"); else they are the policy's queue, drawn at its FLUSH.
       pool_lo..pool_hi - 1: the pool entries the records' palettes may
       take (none when equal). */
    uint32_t *recs;      /* JBI_VK_QUEUE_MAX primitives' worst (draw.c) */
    int recs_z;          /* recs holds depth parts too (depth export on) */
    uint32_t *rec_at;    /* JBI_VK_RECS + 1 */
    jbi_tiles *rec_tiles; /* JBI_VK_RECS */
    uint8_t *rec_flags;   /* JBI_VK_RECS */
    jbi_tiles queue_writes, queue_reads; /* the records' tiles together (draw.c) */
    int nrecs;
    int released;
    int pool_lo, pool_hi;
    jbi_vk_low low;
    struct {
        jbi_tiles direct; /* unmodified opaque uploads, identical in both planes */
        uint64_t clut[JBI_VRAM_H]; /* one bit per 16 nonzero 1x entries */
        jbi_tiles palettes; /* tiles that may contain such palettes */
    } opaque;
    jbi_vk_reuse reuse;
    /* A chunk's bins (draw.c, draw_run): for each pass (JBI_VK_BINS
       apiece, the 1x pass's first) the entries of each bin and the bins
       with any, in the order first used, bin_nused of them; each record's
       bins' ids, record first + i's from bin_ents[bin_ent_at[i]] to
       bin_ents[bin_ent_at[i + 1]]; and a set of bins being found. */
    uint32_t *bin_count;  /* 2 JBI_VK_BINS */
    uint16_t *bin_used;   /* 2 JBI_VK_BINS */
    uint32_t bin_nused[2];
    uint16_t *bin_ents;   /* draw.c's BIN_ENTS */
    uint32_t *bin_ent_at; /* JBI_VK_RECS + 1 */
    jbi_vk_bins *bins;

    int threads, dither;
    int persp_span, persp_span_1x; /* jbi_config's, after their defaults */
    /* Depth export (vk.c, "Depth"): the window's 1x columns, its plane in
       the pool's buffer at the scale; 0 off. zpaused: a checkpoint is
       active, and nothing writes depth (backend.h, depth). */
    int zwin, zpaused;
    jbi_backend_test test;         /* the test-only operations (vk.c) */
    long unsupported;
    int phantom_rects; /* jbi_vk_options' (tests only) */
    int force_wide;    /* jbi_vk_options' (tests only) */
    int px_shared;     /* jbi_vk_options' (tests only) */
    int no_depth_share; /* jbi_vk_options' (tests only) */
    int drop_readbacks; /* jbi_vk_options' (tests only) */
    int readback_fixed; /* jbi_vk_options' (tests only) */
    VkDeviceSize readback_refused; /* the least size the readback buffer was refused (transfer.c) */
    uint64_t drop_at;   /* jbi_vk_options.drop_submission's count of submits (tests only) */
    uint32_t readbacks; /* readbacks recorded: each one's mark (transfer.c) */
    uint64_t batch_work; /* JBI_VK_BATCH_WORK, or jbi_vk_options' (tests) */
    uint64_t work_peak;  /* the most work a batch has held (jbi_vk_stats) */
    int failed;
    uint64_t dispatches, copies, submits, staged;
    uint64_t serial_dispatches; /* draw.c, draw_serial: of dispatches */
    uint64_t persp_dispatches;  /* draw.c, "Pipelines": of dispatches */
    uint64_t snapshots, snapshot_dispatches; /* vk.c, "Palettes": the second of dispatches */
    VkResult fail_result; /* the first failure's (jbi_vk_fail) */
};

/* Every possible write invalidates an upload's opacity proof.
   A tile covers two 16-colour groups on each of its rows. */
_Static_assert(JBI_TILE_SHIFT == 5 && JBI_VRAM_W == 1024, "palette groups");
static inline void jbi_vk_forget_direct(jbi_vk *s, const jbi_tiles *writes)
{
    for (int r = 0; r < JBI_TILE_ROWS; ++r)
        s->opaque.direct.row[r] &= ~writes->row[r];
}

static inline void jbi_vk_forget_opacity(jbi_vk *s, const jbi_tiles *writes)
{
    jbi_vk_forget_direct(s, writes);
    for (int r = 0; r < JBI_TILE_ROWS; ++r) {
        uint32_t hit = writes->row[r] & s->opaque.palettes.row[r];

        if (hit) {
            enum { H = 1 << JBI_TILE_SHIFT };
            uint64_t mask = 0;

            s->opaque.palettes.row[r] &= ~hit;
            for (; hit; hit &= hit - 1)
                mask |= UINT64_C(3) << (2 * jbi_ctz32(hit));
            for (int i = 0; i < H; ++i)
                s->opaque.clut[r * H + i] &= ~mask;
        }
    }
}

/* reuse.c. Ordinary queues account for their writes as they are
   drawn. Transfers and draws outside the queue invalidate both. */
void jbi_vk_reuse_changed(jbi_vk *s, const jbi_tiles *writes, int single_row);
uint32_t jbi_vk_reuse_bins(jbi_vk *s, uint32_t *count, uint16_t *used, uint32_t nheads);

static inline void jbi_vk_forget(jbi_vk *s, const jbi_tiles *writes)
{
    jbi_vk_forget_opacity(s, writes);
    jbi_vk_reuse_changed(s, writes, -1);
}

/* The window's columns depth is written in now: 0 with depth export off
   or a checkpoint active (vk.c, "Depth"). */
static inline int jbi_vk_zwin(const jbi_vk *s)
{
    return s->zpaused ? 0 : s->zwin;
}

/* vk.c: save the queued primitives' palette slots in scratch. */
void jbi_vk_low_palette(jbi_vk *s, int slot, int n);

/* draw.c: the exact 1x pass above 1x. Keep the policy's primitives
   until a flush, draw the displayed pass and retain 1x commands
   where possible. Finish those before touching the pixels they
   need or produce. */
void jbi_vk_finish_clear(jbi_vk *s);
void jbi_vk_finish_low(jbi_vk *s);
void jbi_vk_hold(jbi_vk *s, const jbi_prim *p, int slot);
void jbi_vk_release_high(jbi_vk *s);
void jbi_vk_low_access(jbi_vk *s, int x, int y, int w, int h, int write);

/* batch.c */

/* Creates the descriptor set layout and pipeline layout on dev. */
VkResult jbi_vk_layouts_create(jbi_vk_device *dev, VkDescriptorSetLayout *set_layout,
                               VkPipelineLayout *layout);

/* Shared device/pipeline helpers (vk.c; tests only). */
void jbi_vk_shared_lock(jbi_vk_shared *sh);
void jbi_vk_shared_unlock(jbi_vk_shared *sh);
jbi_vk_device *jbi_vk_shared_device(jbi_vk_shared *sh);
VkDescriptorSetLayout jbi_vk_shared_set_layout(const jbi_vk_shared *sh);
VkPipelineLayout jbi_vk_shared_layout(const jbi_vk_shared *sh);
VkPipeline *jbi_vk_shared_pipe_slot(jbi_vk_shared *sh, int variant, int pipe);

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
/* The same for a command doing `work` (JBI_VK_BATCH_WORK's units) of
   drawing: the open batch is submitted first when it holds drawing
   already and this would take it past s->batch_work (JBI_VK_BATCH_WORK
   but in tests); then the work is counted in the batch the command goes
   to. */
int jbi_vk_reserve_work(jbi_vk *s, size_t bytes, uint64_t work, uint32_t *offset);
/* The drawing the open batch holds, in the same units. */
uint64_t jbi_vk_batch_work(const jbi_vk *s);
/*
 * How many of `count` pieces of a command, each doing `each` units of
 * work, the open batch has room for: as many as fit (at most count), the
 * batch being submitted first when not one fits and it holds work; one at
 * least, as a piece is never cut. 0 once the device has failed. For a
 * command cut into pieces recorded in turn (rows, tiles, bands), each
 * then reserved with jbi_vk_reserve_work.
 */
uint32_t jbi_vk_pieces(jbi_vk *s, uint64_t each, uint32_t count);
void *jbi_vk_staged(jbi_vk *s, uint32_t offset);
/* The open batch's command buffer, ready for one more command after what
   is held (the snapshots, then the pending load: vk.c, "Palettes") and
   the barrier it needs; NULL once the device failed. */
VkCommandBuffer jbi_vk_cmd(jbi_vk *s);
/* A dispatch of pipeline pipe with push constants, groups x by y. */
void jbi_vk_dispatch(jbi_vk *s, int pipe, const void *push, uint32_t push_size, uint32_t gx,
                     uint32_t gy);
/* Records the pending load (vk.c, "Loads"), if there is one. */
void jbi_vk_emit_load(jbi_vk *s);
/* Records the snapshots held (vk.c, "Palettes"), if there are any, in one
   dispatch. */
void jbi_vk_emit_snapshots(jbi_vk *s);
/* Points every batch's descriptor set, and the scanout's, at the buffers
   (bindings.glsl); only while no batch is in flight (at creation, after
   jbi_vk_finish). */
void jbi_vk_batches_bind(jbi_vk *s);
/* Points the scanout's descriptor set at the buffers: only while no
   submission that may use it is in flight (every one that does is waited
   for at once: transfer.c, "Scanout"). */
void jbi_vk_readback_bind(jbi_vk *s);
/* Points a frame in flight's descriptor set at the buffers, with its
   readback buffer at binding 2 (transfer.c, "Frames in flight"): only
   while it is not in flight. */
void jbi_vk_frame_bind(jbi_vk *s, jbi_vk_frame *f);
/* Submits the open batch, if it has commands; no wait. */
void jbi_vk_submit(jbi_vk *s);
/* Waits for timeline value `value` and finds every submission up to it
   run (its batch's mark, batch.c "Marks"): 1 if so; 0 once the backend has
   failed (then or before). */
int jbi_vk_wait_value(jbi_vk *s, uint64_t value);
/* Submits and waits for everything submitted. */
void jbi_vk_finish(jbi_vk *s);
/* Logs a failed call and stops the backend using the device. */
void jbi_vk_fail(jbi_vk *s, const char *what, VkResult r);
/* jbi_vk_options.check_sync's check of a flushed or invalidated range
   (jbi_vk_device.sync_check; batch.c). */
void jbi_vk_sync_check(void *user, const jbi_vk_buffer *buf, VkDeviceSize offset,
                       VkDeviceSize size);

/* Keep the packed depth payload in step with draw.comp's DEPTH_SHARE.
   Its 1x path on CPU devices needs an independent W plane (shaders.c). */
static inline int jbi_vk_can_share_depth(const jbi_vk_device *dev, int scaled)
{
    return scaled || dev->props.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU;
}

/* draw.comp's PX_SHARED also determines how many pixels a tiled
   dispatch assigns to each invocation. */
static inline int jbi_vk_px_shared(const jbi_vk_device *dev, int force)
{
    return force || dev->props.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU;
}

/* Keep CPU devices on the general pass and respect the tests forcing
   wide affine steps. Only GPUs need the extra tiled pipelines. */
static inline int jbi_vk_specialized_draws(const jbi_vk *s)
{
    return !s->force_wide && s->dev.props.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU;
}

/* shaders.c: create the non-depth pipelines for this scale at creation
   and before a change to a scale above 1x. JBI_VK_OK or why not, logged.
   Kept until jbi_vk_pipelines_destroy. */
int jbi_vk_pipelines_create(jbi_vk *s, int scaled);
int jbi_vk_pipelines_scaled(jbi_vk *s);
/* Depth export's DEPTH pipelines (draw.comp): the 1x pass's two, and the
   scaled pass's with scaled, those not made yet: JBI_VK_OK or why not
   (logged). Kept like the others. */
int jbi_vk_pipelines_depth(jbi_vk *s, int scaled);
/* Returns pipeline `pipe`, lazily populating it from s->shared when
   s->shared != NULL; VK_NULL_HANDLE on failure (which fails s). */
VkPipeline jbi_vk_pipeline_get(jbi_vk *s, int pipe);
void jbi_vk_pipelines_destroy(jbi_vk *s);

/* draw.c: the queue of records (vk.c, "Drawing"). */
/* Allocates the queue (JBI_VK_OK or JBI_VK_NO_MEMORY); freed by
   jbi_vk_queue_free. */
int jbi_vk_queue_alloc(jbi_vk *s);
void jbi_vk_queue_free(jbi_vk *s);
/* The records' room made for depth export's parts (on) or without them
   (off), with nothing queued: JBI_VK_OK, or JBI_VK_NO_MEMORY with the
   room as it was (turning off keeps the larger room then, which holds
   records without depth parts as well). */
int jbi_vk_queue_depth(jbi_vk *s, int on);
/* p's records, a pass each, with its palette in pool slot `slot` (-1:
   none), added to the queue if it draws anything; released (a DRAW),
   drawn first or alone where it meets the queue's tiles or its own;
   queued, marked serial where it meets its own (draw.c). */
void jbi_vk_queue_add(jbi_vk *s, const jbi_prim *p, int slot, int released);
/* The queue drawn, then p alone, serially, its 1x pass before its scaled
   one (the policy's ALONE). */
void jbi_vk_draw_alone(jbi_vk *s, const jbi_prim *p, int slot);
/* Whether this version draws p, in every pass (else it is counted as not
   drawn: vk.c, vk_submit). */
int jbi_vk_draws(const jbi_prim *p);
/* Draws every record in the queue, in order, and empties it. */
void jbi_vk_draw_queue(jbi_vk *s);
/* Whether the records held must be drawn before a SNAPSHOT of the CLUT
   of n entries at (x, y) into pool slots slot..slot + n - 1: one may
   write a tile of the CLUT, or read one of those entries (vk.c, "Palettes
   ahead"). */
int jbi_vk_queue_meets_snapshot(const jbi_vk *s, int x, int y, int n, int slot);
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
int jbi_vk_op_scanout_rgba(jbi_backend *b, int x, int y, int w, int h, int rgb24,
                           jbi_widen_fn widen, void *user, unsigned opaque, uint8_t *rgba, int *width,
                           int *height);
/* backend.h's frames in flight (transfer.c, "Frames in flight"). */
int jbi_vk_op_frame_submit(jbi_backend *b, int slot, int x, int y, int w, int h, int rgb24,
                           int plane);
int jbi_vk_op_frame_ready(jbi_backend *b, int slot);
int jbi_vk_op_frame_collect(jbi_backend *b, int slot, jbi_widen_fn widen, void *user,
                            unsigned opaque, uint8_t *rgba, uint32_t *zbits, int *width,
                            int *height);
/* Depth export (backend.h, depth_scanout; read_depth). */
void jbi_vk_op_depth_scanout(jbi_backend *b, int x, int y, int w, int h, uint32_t *dst);
void jbi_vk_read_depth(jbi_vk *s, int x, int y, int w, int h, uint32_t *dst);
/* n regions of buffer `from` copied into the readback buffer once
   everything recorded before has run, bytes of it (from its start) then
   visible to the host. Returns 1, or 0 once the device failed. Waits. */
int jbi_vk_readback(jbi_vk *s, VkBuffer from, uint32_t n, const VkBufferCopy *regions,
                    VkDeviceSize bytes);
/* The readback buffer at its first size (JBI_VK_READBACK_BYTES), made at
   creation: JBI_VK_OK or why not. */
int jbi_vk_readback_create(jbi_vk *s);
/* At a change of scale, with nothing in flight (after jbi_vk_finish) and
   the scanout's descriptor set bound again after it: a refused size may
   be asked for again, and when the scale went down a grown readback
   buffer is replaced by one of JBI_VK_READBACK_BYTES (kept where there is
   no memory for that). */
void jbi_vk_readback_rescale(jbi_vk *s, int down);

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
