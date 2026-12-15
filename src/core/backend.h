/*
 * The backend interface: what the core (command decode and drawing state,
 * context.h) asks of whatever owns the pixels. The core never touches
 * VRAM; it decodes commands into primitive records (prim.h) and transfer
 * calls, and a backend carries them out. src/soft is the one
 * implementation; a GPU backend, whose VRAM lives on the card, implements
 * the same operations, and pixels come back only through store and
 * scanout.
 *
 * A backend is a struct whose first member is jbi_backend, with the
 * operations filled in when it is created (they live in the instance rather
 * than in a shared table so the library keeps no relocated data). The
 * context that created it owns it and is its only caller, on one thread at
 * a time; a backend may run threads of its own inside an operation.
 *
 * Coordinates and sizes arrive already reduced as the hardware reduces
 * them: transfers are 1..1024 by 1..512 pixels at x < 1024, y < 512 and
 * wrap at the VRAM edges; a fill is aligned to 16 pixels and not empty.
 */
#ifndef JBI_CORE_BACKEND_H
#define JBI_CORE_BACKEND_H

#include <stddef.h>
#include <stdint.h>

#include "core/prim.h"

/* GP0(E6h) mask bit handling for transfers that honour it. */
typedef struct jbi_mask {
    int check;    /* do not write pixels with the mask bit set */
    uint16_t set; /* 0x8000: set the mask bit in every pixel written */
} jbi_mask;

/* Frame formats of scanout. */
enum { JBI_SCANOUT_BGR555 = 0, JBI_SCANOUT_RGB24 = 1 };

typedef struct jbi_backend jbi_backend;
typedef struct jbi_pool jbi_pool; /* src/soft/workers.h */

/* rows rows of n 15-bit pixels (scanout's, below), src_pitch bytes apart
   from src, widened into rows of 4n bytes of RGBA8, dst_pitch bytes apart
   from dst, A opaque (255 or 0) or'ed with each pixel's mask bit as 0xff
   (jb_frame's, src/api/display.c, which may share the rows between
   workers); src and dst do not overlap. user: scanout_rgba's. */
typedef void (*jbi_widen_fn)(void *user, const uint8_t *src, size_t src_pitch, uint8_t *dst,
                             size_t dst_pitch, size_t rows, size_t n, unsigned opaque);
typedef struct jbi_backend_test jbi_backend_test;

struct jbi_backend {
    /* Finishes everything, stops the backend's threads and frees it. */
    void (*destroy)(jbi_backend *b);

    /*
     * Configuration, VRAM contents kept. scale 1..JBI_MAX_SCALE, dither
     * and threads as in jbi_config (config.h). Finishes queued work first.
     * Returns the scale in effect (a backend may fall back to 1).
     */
    int (*configure)(jbi_backend *b, int scale, int dither, int threads);
    /* The rasterising threads in effect. */
    int (*threads)(const jbi_backend *b);
    /*
     * Only the rasterising threads, as in jbi_config; no pixel changes.
     * Finishes queued work first. Returns the threads in effect, or 0 if
     * it could not be done, with the old threads kept.
     */
    int (*set_threads)(jbi_backend *b, int threads);
    /*
     * Optional (NULL: the backend has no CPU workers of its own): the pool
     * of workers the backend rasterises with, for the friendly level's
     * own parallel work (src/api/pool.c: mesh geometry, frame widening),
     * which never runs while the backend is using it; *workers the
     * workers it uses, the caller included. NULL (with *workers 1) when it
     * draws on the calling thread alone. A backend without this hook gets
     * a pool the context makes itself, sized by its threads.
     */
    jbi_pool *(*pool)(jbi_backend *b, int *workers);
    /* jbi_config.exact_1x, changed at run time. */
    void (*set_exact_1x)(jbi_backend *b, int exact);
    /*
     * The CLUT cache (src/soft/soft.c): on (the console's behaviour, the
     * default), a 4- or 8-bit primitive draws with the palette the cache
     * holds, which is loaded from VRAM only when a primitive names another
     * CLUT or needs more entries than were loaded, or after clear_cache;
     * off, every texel's CLUT entry is read from VRAM as it is drawn.
     * Finishes queued work first.
     */
    void (*set_clut_cache)(jbi_backend *b, int on);
    /* GP0(01h), GP1(01h), GP1(00h): the next 4- or 8-bit primitive loads
       its palette from VRAM. In command order with the primitives. */
    void (*clear_cache)(jbi_backend *b);

    /* Draw or queue a decoded triangle, rectangle or line. The record is
       copied before the call returns. */
    void (*submit)(jbi_backend *b, const jbi_prim *p);
    /* GP0(02h): not clipped, no offset, no mask; queued like a primitive.
       color is a 15-bit pixel. */
    void (*fill)(jbi_backend *b, int x, int y, int w, int h, uint16_t color);
    /* CPU to VRAM: w x h pixels, row-major, honouring the mask settings.
       Finishes queued primitives first. */
    void (*load)(jbi_backend *b, int x, int y, int w, int h, const uint16_t *src,
                 jbi_mask mask);
    /* VRAM to CPU: w x h pixels into dst, row-major. Finishes queued
       primitives first. */
    void (*store)(jbi_backend *b, int x, int y, int w, int h, uint16_t *dst);
    /* The same from the 1x VRAM, which holds the console's pixels when
       exact_1x is on (with it off, stale 1x pixels are filled in from the
       scaled VRAM first). At 1x it is store. */
    void (*store_1x)(jbi_backend *b, int x, int y, int w, int h, uint16_t *dst);
    /* VRAM to VRAM, honouring the mask settings. Finishes queued
       primitives first. */
    void (*copy)(jbi_backend *b, int sx, int sy, int dx, int dy, int w, int h, jbi_mask mask);
    /* Finish every queued primitive. */
    void (*flush)(jbi_backend *b);

    /*
     * Optional backend checkpoint. Backends without support leave both
     * operations NULL. Begin finishes queued work and saves
     * the state needed to undo rendering and transfers. It returns 0 on an
     * allocation failure. Rollback finishes temporary work and restores
     * the saved state. The context owns the lifetime and drawing registers.
     */
    int (*checkpoint_begin)(jbi_backend *b);
    void (*checkpoint_rollback)(jbi_backend *b);

    /*
     * The display area as the console's display fetch reads it, at the
     * internal resolution N. The area is w x h pixels at (x, y) in VRAM and
     * wraps at the VRAM edges; w or h <= 0 means 512 x 256 (and 15-bit). h
     * is at most 512, w at most 1024 (682 in 24-bit mode).
     *   - rgb24 0: 15-bit pixels, the VRAM format (bits 0-4 red, 5-9 green,
     *     10-14 blue, bit 15 the mask bit), two bytes each, low first.
     *   - rgb24 1: 3 bytes per pixel, R, G, B, read straight through VRAM
     *     from the byte address of (x, y), as the 24-bit display mode does.
     *   - enabled 0 (display off, or no display area set): a black frame.
     * Writes the frame, *width = w * N by *height = h * N pixels with rows
     * *stride bytes apart, to pixels, which must hold jbi_scanout_bytes
     * (context.h) bytes, or at least the *stride x *height bytes this area
     * gives (the rows are not padded: *stride is *width x 2, or x 3 in
     * 24-bit mode), and be aligned for uint16_t. Returns JBI_SCANOUT_*.
     * Finishes queued primitives first.
     */
    int (*scanout)(jbi_backend *b, int x, int y, int w, int h, int rgb24, int enabled,
                   void *pixels, int *width, int *height, int *stride);
    /*
     * Optional (NULL: none), for jb_frame: a scanout shown (enabled 1)
     * whose display area is 15-bit (scanout's rgb24 0, or an area that
     * jbi_display_area makes 15-bit) written straight as RGBA8, the 15-bit
     * pixels scanout would write widened by widen(user, ...) a run of rows
     * at a time (each the same columns of some rows) into rgba, rows of
     * *width x 4 bytes, with no copy of the 15-bit frame between: as
     * scanout followed by jbi_frame_rgba, in place of both. Returns 1
     * having done so; 0 for a 24-bit area, having done nothing (the caller
     * then calls scanout).
     */
    int (*scanout_rgba)(jbi_backend *b, int x, int y, int w, int h, int rgb24, jbi_widen_fn widen,
                        void *user, unsigned opaque, uint8_t *rgba, int *width, int *height);

    /*
     * Optional (all three NULL: none, and the friendly level takes a frame
     * in flight during jb_frame_submit, as jb_frame would take it then):
     * frames in flight (include/jitterbug.h, jb_frame_submit;
     * src/api/inflight.c), one in each of JBI_FRAME_SLOTS slots from its
     * frame_submit to its frame_collect.
     *
     * frame_submit: the display area shown (enabled), w x h at (x, y) as
     * scanout takes them (rgb24 its mode: a 15-bit frame as scanout_rgba
     * reads it, a 24-bit one as scanout does), and with plane not 0 the
     * depth plane's pixels of that area as depth_scanout reads them (15-bit
     * only), both read as everything before the call leaves VRAM and
     * nothing after it, into the slot's own memory, the reads put in the
     * backend's order of work without waiting for them. Finishes queued
     * primitives first, as scanout does. Returns 1 having done so; 0
     * having read nothing (a failed device, no memory for the slot, or
     * rows more than the device binds), the caller then taking the frame
     * itself. Called only for a slot
     * that holds no frame.
     *
     * frame_ready: 1 when frame_collect would not wait for the slot's
     * frame (finished, or its device lost, which finishes nothing more),
     * else 0: also while the device still runs it after a later call
     * failed.
     *
     * frame_collect: waits for the slot's frame, then writes it: a 15-bit
     * one widened by widen(user, ...) (backend.h's jbi_widen_fn, as
     * scanout_rgba) into rgba, rows of *width x 4 bytes; a 24-bit one as
     * scanout writes it (3 bytes a pixel, rows unpadded) for the caller to
     * widen; with the plane, its bits into zbits, *width apart. Returns 1
     * when the frame's reads are known to have run (they finished before
     * any failure of the device: the same bytes as frame_submit's moment
     * would have given; a frame a wait has reached is known so whatever
     * fails after), else 0, having written what a failed device's
     * scanout gives: rgba black, A opaque (a 24-bit frame all zero bytes),
     * zbits +INFINITY. The slot holds no frame afterwards. *width,
     * *height: the frame's size, as scanout's.
     */
    int (*frame_submit)(jbi_backend *b, int slot, int x, int y, int w, int h, int rgb24,
                        int plane);
    int (*frame_ready)(jbi_backend *b, int slot);
    int (*frame_collect)(jbi_backend *b, int slot, jbi_widen_fn widen, void *user,
                         unsigned opaque, uint8_t *rgba, uint32_t *zbits, int *width,
                         int *height);

    /*
     * Depth export (src/raster/depth.h, include/jitterbug.h's
     * jb_set_depth_export). depth: width 1..1024 makes the depth plane, the
     * window of VRAM columns [0, width) by all 512 rows at the current
     * scale, every pixel +INFINITY, which the pass displayed (1x at scale
     * 1, else the scaled one) writes from then on, as fills and transfers
     * (+INFINITY) do; 0 drops it. Finishes queued work first. At a new
     * scale (configure) the plane is made again at it, all +INFINITY,
     * before the scale changes: without it the scale stays (refused as for
     * the scaled VRAM). Nothing writes depth while a checkpoint is active
     * (what a rollback drops or puts back leaves none, on any backend; a
     * checkpoint does not save depth). Returns a jbi_create_status:
     * JBI_CREATE_NO_MEMORY or JBI_CREATE_UNSUPPORTED (a device limit) with
     * nothing changed.
     *
     * depth_scanout: the plane's pixels of the display area w x h at (x, y)
     * (1x pixels, wrapping at the VRAM edges, w and h > 0) at the scale N,
     * w N by h N binary32 bits into dst, rows w N apart; +INFINITY where a
     * pixel lies outside the window, or there is no plane. Finishes queued
     * primitives first.
     */
    int (*depth)(jbi_backend *b, int width);
    void (*depth_scanout)(jbi_backend *b, int x, int y, int w, int h, uint32_t *dst);

    /* The test-only operations below, or NULL for a backend without them.
       The core never calls them. */
    const jbi_backend_test *test;

    /* Which backend this is (JBI_BACKEND_*: the public API's jb_backend),
       and the device it draws on as its driver names it, or NULL for the
       CPU; set when it is made, and the name valid while it lives. A
       backend all zero is a software one. */
    int kind;
    const char *device;
    /*
     * Set by the backend, read by the core. refused: why the last
     * configure (which the core clears it before) that kept a scale other
     * than the one asked for did
     * (jbi_create_status, config.h: JBI_CREATE_UNSUPPORTED for a limit of
     * the device or a driver refusing the plane; JBI_CREATE_OK, as a
     * backend that never sets it leaves it, is taken as no memory). lost:
     * not 0 once the device has failed (lost, or out of memory in a
     * submission) and the backend draws nothing more; it stays set.
     */
    int refused;
    int lost;
};

/* Frames in flight a backend holds at once (frame_submit): as many as
   include/jitterbug.h's JB_FRAMES_IN_FLIGHT. */
enum { JBI_FRAME_SLOTS = 2 };

/* jbi_backend.kind, as include/jitterbug.h numbers them (JB_BACKEND_*). */
enum { JBI_BACKEND_SOFTWARE = 0, JBI_BACKEND_VULKAN = 1 };

/*
 * Test-only operations: what the seed traces did to the seed's software
 * GPU directly, below the interface above (tests/seed/FORMAT.md: CAPTURE,
 * POKE, VRAM_GET, LOWRES_RESOLVE, LOWRES_MARK, HIRES_REPLICATE), and the
 * queries the trace players make. They exist so that the tests replaying
 * those traces (tests/backend_select.h) run on any backend, and so each has
 * exactly the software backend's semantics, which the traces were recorded
 * against: the same trace must give the same results everywhere. Like the
 * operations above they live in the backend instance (no relocated table),
 * and are called on the context's thread.
 *
 * The planes are the 1x VRAM, 1024 x 512, and above 1x the scaled one,
 * 1024N x 512N, both of 16-bit pixels in the VRAM format, row-major.
 *
 * Released work: what the queue policy (src/raster/policy.h) has sent to
 * be drawn (DRAW, FLUSH and ALONE events, with the SNAPSHOT, RESOLVE and
 * palette events between them) and every transfer (fill aside, which is
 * queued like a primitive), but not the primitives it holds queued (QUEUE
 * events since the last FLUSH). The software backend carries out each event
 * as it comes, so its planes always hold exactly the released work and
 * nothing else; a backend that records work and runs it later finishes
 * what it has recorded, and only that, before a raw read or write. With
 * the same queue mode (jbi_policy_set_mode) two backends then agree on
 * every raw read. A backend on the queue policy implements resolve,
 * lowres_resolve and lowres_mark with the policy calls named, acting on
 * the events they emit, as the software backend does.
 */
enum { JBI_PLANE_1X = 0, JBI_PLANE_SCALED = 1 };

struct jbi_backend_test {
    /* The plane's size in pixels; 1 if it exists, else 0 with 0 x 0 (the
       scaled plane at 1x). Nothing is drawn. */
    int (*plane_size)(const jbi_backend *b, int plane, int *width, int *height);
    /*
     * CAPTURE: the w x h pixels at (x, y) of an existing plane into dst,
     * row-major (w apart), as the released work left them: queued
     * primitives are not drawn and stale 1x tiles are not filled in. The
     * rectangle lies inside the plane (no wrapping), w and h at least 1.
     */
    void (*read_raw)(jbi_backend *b, int plane, int x, int y, int w, int h, uint16_t *dst);
    /*
     * POKE: the same rectangle of an existing plane overwritten from src,
     * after the released work and before anything queued (which is drawn
     * over it later). No mask applies, the other plane is not touched and
     * no tile becomes or stops being stale. Not while a checkpoint is
     * active (its saved tiles would miss the write).
     */
    void (*write_raw)(jbi_backend *b, int plane, int x, int y, int w, int h, const uint16_t *src);
    /*
     * VRAM_GET (the software backend's jbi_soft_vram): everything queued
     * drawn (jbi_policy_flush), then every stale 1x tile filled in from
     * the scaled plane (jbi_policy_resolve over all of VRAM: the software
     * backend averages each N x N block, jbi_soft_hires_average), so the
     * 1x plane is what a program reading it would see.
     */
    void (*resolve)(jbi_backend *b);
    /*
     * LOWRES_RESOLVE: the stale 1x tiles a rectangle of 1x pixels touches
     * (wrapping at the VRAM edges) filled in, as resolve does; the queue is
     * drawn first only when one of them is stale (jbi_policy_resolve).
     */
    void (*lowres_resolve)(jbi_backend *b, int x, int y, int w, int h);
    /*
     * LOWRES_MARK: the 1x tiles of the rectangle (wrapping) marked stale,
     * as a primitive drawn only into the scaled plane marks them; nothing
     * unless the 1x plane skips primitives (above 1x with exact_1x off,
     * jbi_policy_mark_stale). Nothing is drawn and no pixel changes.
     */
    void (*lowres_mark)(jbi_backend *b, int x, int y, int w, int h);
    /*
     * HIRES_REPLICATE (jbi_soft_replicate): every pixel of the scaled plane
     * set from the 1x plane as the released work left it, each 1x pixel an
     * N x N block; nothing at 1x. Nothing queued is drawn first (it is
     * drawn later, over the result), and stale marks are kept. Not while a
     * checkpoint is active.
     */
    void (*replicate)(jbi_backend *b);
    /* The perspective spans in effect: jbi_config.persp_span and
       persp_span_1x after their defaults (config.h). */
    void (*persp_spans)(const jbi_backend *b, int *span, int *span_1x);
    /* The depth plane (backend.h, depth) as the released work left it: its
       size in pixels of the pass displayed (0 x 0 without one), and the
       w x h pixels at (x, y), inside it, into dst (w apart). */
    void (*depth_size)(const jbi_backend *b, int *width, int *height);
    void (*read_depth)(jbi_backend *b, int x, int y, int w, int h, uint32_t *dst);
};

#endif
