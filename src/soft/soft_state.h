/*
 * The software backend's state, shared by its files: soft.c (configuration,
 * the queue, tiles), transfer.c (fill, load, store, copy) and scanout.c.
 */
#ifndef JBI_SOFT_SOFT_STATE_H
#define JBI_SOFT_SOFT_STATE_H

#include <stdint.h>

#include "core/backend.h"
#include "core/config.h"
#include "core/prim.h"
#include "raster/defer.h"
#include "soft/raster.h"
#include "soft/soft.h"
#include "soft/workers.h"

enum {
    JBI_SOFT_BAND_SHIFT = 4,   /* 16-row bands */
    /* The queue policy's tiles (src/raster/policy.h), which also say what
       a checkpoint saves. */
    JBI_SOFT_TILE_SHIFT = JBI_TILE_SHIFT,
    JBI_SOFT_TILE_COLS = JBI_TILE_COLS,
    JBI_SOFT_TILE_ROWS = JBI_TILE_ROWS,
    /* Entries of the palette pool (soft.c, "The CLUT cache"): 256 8-bit
       or 4096 4-bit palettes, 128 KB. */
    JBI_SOFT_PALETTE_POOL = 65536,
    /* With no queue the back of this allocation can hold shaded spans. */
    JBI_SOFT_DRAW_PALETTES = 4096,
    /* Primitives the queue holds before it is drawn. */
    JBI_SOFT_QUEUE_MAX = 8192,
    JBI_SOFT_LAYERS = 64,
};

_Static_assert((int)JBI_SOFT_PALETTE_POOL >= (int)JBI_POLICY_POOL_MIN, "the policy's smallest pool");
_Static_assert((int)JBI_SOFT_DRAW_PALETTES >= (int)JBI_POLICY_POOL_MIN, "DRAW palette capacity");

typedef struct {
    uint16_t *pixels;
    uint32_t tiles[JBI_SOFT_TILE_ROWS];
} jbi_saved_vram;

typedef struct {
    jbi_saved_vram lo, hi;
    int active, scale;
    uint16_t palette[256]; /* the cached palette (the policy keeps the rest) */
} jbi_soft_checkpoint;

/* Large, repeated triangles (reuse.c). Pixel rows borrow unused
   storage from the queue or the palette pool. A worker only
   receives the spans to save after drawing or to copy back in place. */
enum { JBI_SOFT_REPEATS = 4 };
typedef struct {
    jbi_prim key;
    int seen, saved;
    int offset, bytes;
    int y, rows, partial, depth;
} jbi_repeat;

typedef struct {
    jbi_repeat entry[JBI_SOFT_REPEATS];
    int bank;
    int recent, victim; /* DRAW mode: next key and next image to replace */
} jbi_repeat_cache;

typedef struct {
    unsigned char *data;
    int index, y, rows, partial, depth, save;
} jbi_repeat_job;

/* Above 1x a second bank makes the queue a ring. One bank can
   still take a full policy queue while the other holds earlier
   primitives for the exact 1x plane. Both banks can hold either. */
enum {
    JBI_SOFT_RING = 2 * JBI_SOFT_QUEUE_MAX,
    JBI_SOFT_RUNS = JBI_LOW_RUNS,
    JBI_SOFT_COLOURS = 4096,
};

typedef struct {
    uint8_t dither_col[JBI_VRAM_W * JBI_MAX_SCALE];
    jbi_prim second[JBI_SOFT_QUEUE_MAX];
    jbi_low_history low;
    /* Initially every scaled pixel is a replica of its 1x pixel.
       Mark tiles that a draw, copy or raw access can have changed
       in just one plane. Loads preserve equality even when masked,
       since every replica then makes the same mask decision. */
    jbi_tiles different;
    /* Fixed space for each run's distinct palettes. The live pool
       is reused by the policy after every flush. */
    uint16_t palette[JBI_SOFT_RUNS * JBI_SOFT_COLOURS];
    uint16_t slot[JBI_SOFT_RING];
} jbi_soft_scaled;

struct jbi_soft {
    jbi_backend base; /* first: the interface */

    /* Configuration. */
    uint16_t *vram;   /* 1x, 1024 x 512 */
    uint16_t *hvram;  /* scaled, 1024N x 512N, or NULL at 1x */
    int scale;        /* N */
    int threads;
    int dither;       /* -1: default for the scale */
    jbi_target target; /* the 1x pass's */
    jbi_hires hires;   /* the scaled pass's */
    jbi_soft_scaled *scaled; /* extra storage above 1x */
    jbi_log_fn log;
    void *log_user;
    jbi_allocator alloc; /* everything below and the backend itself */

    /* What the queue, the CLUT cache and the stale tiles decide (soft.c):
       when to draw the queue, which palettes to copy where, which tiles
       to fill in. */
    jbi_policy policy;

    /* The queue, NULL with one thread at 1x. In the ring above 1x,
       queued starts at head. The preceding scaled->low.kept commands have been
       drawn into the scaled plane and await the exact 1x pass. */
    jbi_prim *queue;
    int queued, head;
    int raw; /* a test or tool holds a writable pointer to the 1x VRAM */

    /* The palette pool, JBI_SOFT_PALETTE_POOL entries: the policy's slots,
       into which queued primitives point (jbi_tex_source.clut). */
    uint16_t *palettes;
    jbi_repeat_cache cache;

    /* Rasterising workers beyond the caller, created on demand. */
    jbi_pool *pool;

    /* A transfer finishes released DRAWs before it needs the row
       buffer. At 1x on one thread, use that space for large draws. */
    union {
        uint16_t line[JBI_VRAM_W * JBI_MAX_SCALE];
        jbi_prim layers[JBI_SOFT_LAYERS];
    };
    int held;

    jbi_soft_checkpoint checkpoint;

    /* Depth export (backend.h, depth): the plane, zwin 1x columns by 512
       rows at zscale (the scale), binary32 bits; NULL and 0 without. The
       pass displayed draws into it (target or hires, zbind in soft.c). */
    uint32_t *zplane;
    int zwin, zscale;

    /* The test-only operations (backend.h), which base.test points at. */
    jbi_backend_test test;
};

_Static_assert(sizeof(jbi_prim) * JBI_SOFT_LAYERS <=
                   sizeof(uint16_t) * JBI_VRAM_W * JBI_MAX_SCALE,
               "layers fit in the copy row");

/* With no scaled storage head is always zero and only the first
   bank is used. */
static inline jbi_prim *jbi_soft_entry(const jbi_soft *s, int i)
{
    i &= JBI_SOFT_RING - 1;
    return i < JBI_SOFT_QUEUE_MAX ? s->queue + i : s->scaled->second + (i - JBI_SOFT_QUEUE_MAX);
}

/* visibility.c: inclusive 1x rows that can still be seen in the
   scaled pass. The table occupies unused bytes in the command ring. */
const unsigned char *jbi_soft_visibility(const jbi_soft *s, int start, int count);

/* soft.c */
void jbi_soft_submit(jbi_soft *s, const jbi_prim *p);
void jbi_soft_flush(jbi_soft *s);
/* Before accessing the exact 1x plane, including as transfer source. */
void jbi_soft_low_access(jbi_soft *s, int x, int y, int w, int h, int write);
/* Before a transfer writes a rectangle in both VRAMs. */
void jbi_soft_checkpoint_touch(jbi_soft *s, int x, int y, int w, int h);
/* Writes a 1x pixel block of the scaled VRAM, honouring the mask bits;
   with zfar, every scaled pixel written in the depth window gets depth
   +INFINITY too (a transfer, at a scale above 1). */
void jbi_soft_hires_put(jbi_soft *s, int x, int y, uint16_t pix, int check_mask,
                        uint16_t set_mask, int zfar);
/* The depth at 1x pixel (x, y) +INFINITY, at 1x, if it is in the window
   (a transfer wrote it). */
void jbi_soft_zfar_1x(jbi_soft *s, int x, int y);
/*
 * The scaled VRAM's N x N block for a 1x pixel, averaged per component
 * (rounded), with the block's first mask bit. Uploaded pixels are
 * replicated, so this is the 1x pixel exactly; drawn ones come back
 * smoothed from the high-resolution image.
 */
uint16_t jbi_soft_hires_average(const jbi_soft *s, int x, int y);

/* reuse.c: selected draws at 1x or in an independent scaled pass. */
int jbi_soft_repeat_1x(jbi_soft *s, const jbi_rows *rows, const jbi_prim *p);
int jbi_soft_repeats(jbi_soft *s, int start, int count, jbi_repeat_job *jobs);
void jbi_soft_repeat(const jbi_soft *s, const jbi_rows *rows, const jbi_prim *p,
                     const jbi_repeat_job *job);

/* transfer.c: the backend operations. */
void jbi_soft_fill(jbi_backend *b, int x, int y, int w, int h, uint16_t color);
void jbi_soft_load(jbi_backend *b, int x, int y, int w, int h, const uint16_t *src,
                   jbi_mask mask);
void jbi_soft_store(jbi_backend *b, int x, int y, int w, int h, uint16_t *dst);
void jbi_soft_store_1x(jbi_backend *b, int x, int y, int w, int h, uint16_t *dst);
void jbi_soft_copy(jbi_backend *b, int sx, int sy, int dx, int dy, int w, int h, jbi_mask mask);

/* scanout.c */
int jbi_soft_scanout(jbi_backend *b, int x, int y, int w, int h, int rgb24, int enabled,
                     void *pixels, int *width, int *height, int *stride);
int jbi_soft_scanout_rgba(jbi_backend *b, int x, int y, int w, int h, int rgb24,
                          jbi_widen_fn widen, void *user, unsigned opaque, uint8_t *rgba,
                          int *width, int *height);
void jbi_soft_depth_scanout(jbi_backend *b, int x, int y, int w, int h, uint32_t *dst);

#endif
