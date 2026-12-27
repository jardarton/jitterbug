/*
 * The public API's state (include/jitterbug.h): what a console's GPU keeps
 * at its ports beside the drawing state the core context holds
 * (src/core/context.h). A context made by jb_create owns one, through
 * jb_context.api.
 *
 *   create.c   jb_create, jb_destroy, results and error strings, the
 *              run-time scale and threads
 *   stream.c   GP0 as a word stream (the command accumulator), GPUREAD
 *   display.c  GP1, GPUSTAT, jb_frame
 *   vram.c     jb_vram_*: VRAM transfers as calls
 *   prim.c     jb_prim_* and the drawing-state calls: GP0 commands built
 *              from structured arguments
 *   gte.c      jb_gte_*: the context's GTE, its precise-vertex table, and
 *              the precise-vertex and perspective-correct options
 *   texture.c  jb_texture_* and the VRAM placer's table (texture.h)
 *   font.c     the library's text font (texture.h)
 *   jbt.c      texture files: jb_texture_parse, jb_texture_load(_mem)
 *   jbm.c      mesh files: jb_mesh_load(_mem), jb_mesh_destroy, and the
 *              context's list of loaded meshes
 *   files.c    what the two share: sections, reading a file (files.h);
 *              the formats' layout is formats.h
 *   gte_helpers.c  the GTE helpers over it (jb_gte_set_matrix ...)
 *   scene.c    the friendly scene's setters (jb_set_camera ...)
 *   record.c   recorded primitives and the ordering table, jb_ot_*
 *              (record.h)
 *   frame.c    the frame: jb_begin_frame, jb_end_frame, layers, the
 *              buffers, widescreen, the options without a home elsewhere,
 *              the sticky error's jb_check, and the 2D draws (frame.h)
 *   debug.c    debug draw IDs: jb_set_debug_ids, jb_frame_ids, labels and
 *              the draws' descriptions (jb_debug_record)
 *   stats.c    the frame's statistics (jb_frame_stats): what the draws did
 *   pool.c     the workers of the friendly level's parallel work (mesh
 *              faces, jb_frame's widening): the backend's or the context's
 *   png.c      PNG files: jb_png_write, jb_frame_save_png
 */
#ifndef JBI_API_API_H
#define JBI_API_API_H

#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#include <jitterbug.h>

#include "core/context.h"
#include "core/layout.h"
#include "core/printf.h"
#include "geom/gte.h"
#include "geom/pipeline.h"
#include "geom/precise.h"
#include "geom/scene.h"

/* The longest fixed-length GP0 command: a textured Gouraud quad. */
enum { JBI_CMD_MAX = 12 };

/* What the next GP0 word is. */
enum {
    JBI_IN_COMMAND,  /* the first word of a command */
    JBI_IN_FIXED,    /* more of a fixed-length command (cmd, have, need) */
    JBI_IN_POLYLINE, /* a polyline's next word (pl_*) */
    JBI_IN_LOAD      /* CPU-to-VRAM pixel data (ld_*) */
};

struct jbi_api {
    /* GP0 input (stream.c). */
    int state; /* JBI_IN_* */
    uint32_t cmd[JBI_CMD_MAX];
    int have, need;
    /* A polyline: its command word, the last complete vertex, and the
       colour word of a Gouraud vertex whose position is still to come. */
    uint32_t pl_cmd, pl_color, pl_xy, pl_next_color;
    int pl_verts;   /* complete vertices, counted up to 2 */
    int pl_want_xy; /* the next word is a position, never a terminator */
    /* A CPU-to-VRAM transfer: its rectangle (already reduced), the row
       being assembled, and the pixels still to come. */
    int ld_x, ld_y, ld_w, ld_row, ld_col;
    size_t ld_left;
    uint16_t ld_line[JBI_VRAM_W];
    /* A VRAM-to-CPU transfer: the rectangle's pixels, and the next one to
       read; nothing to read when rd_next == rd_count. */
    uint16_t *rd_pix; /* JBI_VRAM_W x JBI_VRAM_H */
    size_t rd_count, rd_next;
    uint32_t latch; /* what GPUREAD returns otherwise */
    /* GP0 state the core does not keep: E2h-E5h as sent (GP1(10h)) and
       the interrupt flag. */
    uint32_t env[4];
    int irq;

    /* Display (display.c). */
    int dma;         /* GP1(04h) */
    int display_off; /* GP1(03h) */
    int disp_x, disp_y;
    uint32_t hrange, vrange; /* GP1(06h), GP1(07h): kept, nothing reads them */
    uint32_t mode;           /* GP1(08h) bits 0-7 */
    int disp_w, disp_h, rgb24; /* what jb_frame shows */
    int mode_explicit;         /* GP1(08h) sent since GP1(00h) */
    int cfg_w, cfg_h;          /* jb_config's display size */
    uint8_t *frame;            /* allocation containing jb_frame's pixels */
    size_t frame_bytes;
    jbi_frame_view_fn frame_view; /* optional backend-owned pixels */
    int frame_alpha;           /* JB_FRAME_ALPHA_* (jb_set_frame_alpha) */
    /* Depth export (jb_set_depth_export, display.c): on, and
       jb_frame_depth's floats. */
    int depth_export;
    float *zframe;
    size_t zframe_bytes;
    /* Debug draw IDs (jb_set_debug_ids, debug.c): on (the depth plane
       then holds IDs, whatever depth_export says), the draws' descriptions
       (made when turned on, NULL while off) and jb_frame_ids's buffer. */
    int debug_ids;
    struct jbi_debug *debug;
    uint32_t *idframe;
    size_t idframe_bytes;
    /* Frames in flight (inflight.c): NULL until the first jb_frame_submit. */
    struct jbi_inflight *inflight;
    /* The exponent of the 3D draw being recorded (draw3d.c, begin):
       depths in GTE units x 256 are world units x 2^draw_zexp. */
    int draw_zexp;

    /* Geometry (gte.c). The GTE records its projections into precise
       while either option is on; the context's precise source is this
       table then, giving positions only with precise_vertices. */
    jbi_gte gte;
    jbi_precise *precise; /* owned, jbi_precise_size() bytes */
    int precise_vertices, perspective_correct;

    /* The friendly scene: camera, lights, fog, the geometry path and its
       own GTE (src/geom/scene.h; set in scene.c, used by the 3D draws). */
    jbi_scene scene;
    /* World-space set-up for meshes, then for lines and billboards.
       Unset (width 0) on creation and after any scene change. */
    jbi_geom_draw world[2];

    int threads; /* jb_config.threads as last set: 0 for one per CPU */

    /* Workers for the friendly level's parallel work (pool.c): the
       context's own pool, for a backend without one (NULL until wanted),
       the workers it has, and the most asked for. */
    struct jbi_pool *pool;
    int pool_workers, pool_tried;
    /* The tests' knobs (jbi_api_parallel_test; 0 for the defaults). */
    int par_min_faces, par_chunk, par_poison, par_rec_max;
    /* Mesh faces on the workers (draw3d.c): scratch, made when first
       wanted. */
    struct jbi_par *par;
    jbi_geom_cache placed; /* a mesh draw's vertices on the calling thread */

    /* Textures placed in VRAM (texture.c): owned. */
    struct jbi_textures *textures;
    /* Meshes loaded from .jbm files and not yet destroyed (jbm.c): owned,
       a doubly linked list. */
    struct jbi_mesh_block *meshes;
    /* The frame (frame.c). The buffers are fixed when the context is
       made, from the reserved size: res_w is the larger of narrow_w (the
       configured width) and, when widescreen is reserved, wide_w. */
    int narrow_w, wide_w, res_w, res_h;
    int ws_reserved;   /* jb_config.widescreen */
    int widescreen;    /* as last asked for (jb_set_widescreen) */
    int nbuffers;      /* 1 or 2 */
    jbi_rect buffer[2];
    int frame_w;       /* the width frames are drawn at now */
    int shown_w;       /* the frame width the display last took (frame.c) */
    int in_frame, back; /* between jb_begin_frame and jb_end_frame; the
                           buffer being drawn */
    int ended;         /* a frame has ended (the display is enabled after
                          the first) */
    int parity;        /* the back buffer of the next frame, of two */
    int layer;         /* JB_LAYER_* for 2D draws */
    int max_records, ot_size;
    struct jb_ot *frame_ot; /* from the first jb_begin_frame: ot_size + 2
                               buckets (frame.c) */

    /* The backend (jb_backend, jb_backend_name): JB_BACKEND_*, and its
       name, with the device's (VK_MAX_PHYSICAL_DEVICE_NAME_SIZE, 256). */
    int backend_kind;
    char backend_name[272];
    int lost_said; /* the device's failure has been latched once */

    /* The frame's statistics (stats.c, stats.h): the counts since
       jb_begin_frame (counts, 64 bits, which no frame can overflow; and
       in stats the first refusal), those of the frame jb_end_frame ended
       last (stats_shown, each count saturated at INT_MAX), the frames
       ended so far; the draw call being counted (the frame's record count
       when it began) and its item (a 2D draw, billboard or 3D line call,
       or a mesh face: its kind, JB_DEBUG_* or 0 for none, the record count
       when it began, and item_bits: JBI_GEOM_NOTE_* bits for why it
       recorded nothing, JBI_ITEM_FULL when a record of it did not fit, and
       the JB_DEBUG_* flags of what it recorded from JBI_ITEM_FLAGS up). */
    struct jbi_counts {
        uint64_t draws, draws_recorded, draws_refused, console_draws, refused;
        uint64_t refused_results[JB_STATS_RESULTS];
        uint64_t culled_back, culled_near, culled_far, culled_outside, empty, dropped_full;
        uint64_t faces, faces_recorded, faces_clipped, faces_subdivided;
        uint64_t billboards_clipped, lines3d_clipped;
    } counts;
    jb_stats stats, stats_shown;
    uint64_t frames_ended;
    int call_start, item_kind, item_start;
    unsigned item_bits;

    jb_log_fn log;
    void *log_user;
    char error[200];
    /* The sticky error: the first failure since it was last taken
       (jb_check, jb_end_frame), JB_OK if none, and its detail. */
    jb_result sticky;
    char sticky_detail[200];
};

/* Records the detail of a failure on jb (jb_error_string), latches it as
   the sticky error if none is latched, and logs it; returns r. */
jb_result jbi_api_fail(jb_context *jb, jb_result r, const char *fmt, ...)
    JBI_PRINTF(3, 4)
    ;

/* Takes the sticky error (create.c): returns it (JB_OK if none) and clears
   it; *detail (when detail is not NULL) gets its detail, "" for none,
   valid until the next failure. */
jb_result jbi_api_take_error(jb_context *jb, const char **detail);

/*
 * jb_create on a given backend (create.c; core/config.h, backend): factory
 * NULL is config->backend's (include/jitterbug.h, jb_config.backend), the
 * software one when that is NULL too, which is what jb_create uses. A
 * backend that cannot be made fails the call: JB_ERROR_UNSUPPORTED when
 * it cannot run here (JBI_CREATE_UNSUPPORTED), JB_ERROR_OUT_OF_MEMORY
 * without memory; only with config->backend_fallback does an unsupported
 * one give way to the software backend. The tests create contexts on
 * backends of their own with it.
 */
jb_context *jbi_api_create(const jb_config *config, jbi_backend_factory factory, void *user,
                           jb_result *result);

/* Frees the meshes jb_mesh_load(_mem) made that are still loaded (jbm.c),
   for jb_destroy. */
void jbi_meshes_destroy(jb_context *jb);

/* GP1(01h): drop partial input and unread data (stream.c). */
void jbi_api_reset_input(struct jbi_api *a);
/* GP1(00h) (display.c). */
void jbi_api_reset(jb_context *jb);

/* One complete fixed-length GP0 command of n words, exactly as jb_gp0
   carries it out once its last word has arrived (stream.c), without
   touching jb_gp0's partial input. */
void jbi_api_command(jb_context *jb, const uint32_t *w, int n);

/* Makes the precise table, the context's precise source and its texture
   mapping follow the two options in jb->api (gte.c). */
void jbi_api_apply_options(jb_context *jb);

/*
 * The structured commands (prim.c), with separate checks and emitters.
 * A check fails through jbi_api_fail with fn's name, as the jb_prim_* call
 * of that kind does; with positions 0 it checks everything but the
 * positions (and a rectangle's size only for being >= 0), for the friendly
 * draws, which clip instead. An emitter draws a checked argument whose
 * positions fit, exactly as the jb_prim_* call does. sp supplies optional
 * sub-pixel data for a polygon or line (core/context.h).
 * jbi_polyline_segment is segment i (from v[i] to
 * v[i + 1]) of a checked polyline as a line: sending each segment so,
 * each with its own blend mode word, draws what jb_prim_polyline draws.
 */
jb_result jbi_check_poly(jb_context *jb, const char *fn, const jb_poly *p, int positions);
void jbi_emit_poly(jb_context *jb, const jb_poly *p, const jbi_subpixel *sp);
jb_result jbi_check_line(jb_context *jb, const char *fn, int gouraud, int blend,
                         const jb_vertex *v, size_t count, int positions);
void jbi_emit_line(jb_context *jb, const jb_line *l, const jbi_subpixel *sp);
jb_result jbi_check_polyline(jb_context *jb, const char *fn, const jb_polyline *l,
                             int positions);
jb_line jbi_polyline_segment(const jb_polyline *l, size_t i);
jb_result jbi_check_rect(jb_context *jb, const char *fn, const jb_rect *r, int positions);
void jbi_emit_rect(jb_context *jb, const jb_rect *r);

/*
 * jb_frame's pixels from a scanout's (display.c): the n pixels of format
 * (JBI_SCANOUT_*, backend.h) at the start of f, which holds 4 n bytes,
 * widened in place to R, G, B, A, with A by mode (JB_FRAME_ALPHA_*,
 * include/jitterbug.h: jb_frame); enabled 0 for a disabled display, whose
 * bytes are not read.
 */
void jbi_frame_rgba(uint8_t *f, size_t n, int format, int enabled, int mode);

/* jb_frame for jb not NULL (display.c), its failure named fn's: the call
   that asked for the frame (jb_frame, jb_frame_save_png). */
const uint8_t *jbi_frame_pixels(jb_context *jb, const char *fn, int *width, int *height);

/*
 * The same into any frame allocation (display.c). Keep *buf for the
 * allocator and *bytes as the capacity from the aligned pointer returned
 * by jbi_frame_room. Grow only for a larger frame or reservation, returning
 * NULL with fn's name on failure, the old buffer kept. jbi_frame_pixels is
 * jbi_frame_into with jb_frame's own buffer; frames in flight (inflight.c)
 * take theirs into their own.
 */
uint8_t *jbi_frame_room(jb_context *jb, const char *fn, uint8_t **buf, size_t *bytes);
const uint8_t *jbi_frame_into(jb_context *jb, const char *fn, uint8_t **buf, size_t *bytes,
                              int *width, int *height);

/* backend.h's jbi_widen_fn that jb_frame gives a backend (display.c):
   user is the context, whose workers share a large frame's rows. */
void jbi_widen_rows(void *user, const uint8_t *src, size_t src_pitch, uint8_t *dst,
                    size_t dst_pitch, size_t rows, size_t n, unsigned opaque);
/* The same on the workers there are (jbi_api_pool_made), allocating
   nothing (serially where the pool lacks room for the job): jb_frame_get's,
   whose submit made the pool and its room where it could
   (jbi_widen_prepare: for rows of n 15-bit pixels, only where they are
   widened on workers at all). */
void jbi_widen_prepare(jb_context *jb, size_t rows, size_t n);
void jbi_widen_rows_made(void *user, const uint8_t *src, size_t src_pitch, uint8_t *dst,
                         size_t dst_pitch, size_t rows, size_t n, unsigned opaque);

/*
 * The depth plane's bits of the display area as jb_frame shows it now
 * (display.c: jb_frame_depth's and jb_frame_ids's), into *buf grown as
 * jbi_frame_room grows a frame's (jbi_plane_room; what names the frame in
 * the failure: "depth", "ID"): what is drawn finished first, then
 * +INFINITY for a disabled display or a failed device, 0 for a 24-bit
 * one, else the plane. The count of values, *wout x *hout of them, or 0
 * without memory. jbi_depth_floats makes n such bits the floats they are,
 * in place.
 */
int jbi_plane_room(jb_context *jb, const char *fn, const char *what, void **buf, size_t *bytes);
size_t jbi_plane_frame(jb_context *jb, const char *fn, const char *what, void **buf,
                       size_t *bytes, int *wout, int *hout);
void jbi_depth_floats(void *buf, size_t n);

/*
 * Debug draw IDs (debug.c). Every friendly draw calls jbi_debug_begin
 * (kind JB_DEBUG_*, face its mesh face or -1, bias its depth_bias) before
 * its first record. jbi_debug_reserve makes sure the draw's description
 * has room, failing through jbi_api_fail with fn when there is no memory
 * for it; it does nothing once the draw has its ID, and is called when
 * the draw's first record is about to be made (record_at, before the
 * record), or earlier where the draw would change VRAM before it (text:
 * the font), never for a draw that records nothing, so culled draws never
 * fail. With debug IDs on, the frame's record_at then calls
 * jbi_debug_attach_on for every record it makes, with the record's scene
 * bucket (below 0 for a layer) and its template's otz and dflags: the
 * draw's first record gives it its ID (in call order) and its
 * description's bucket, OTZ and flags, the rest add flags
 * (JB_DEBUG_BUCKETS for a bucket of their own) and are counted; it cannot
 * fail. The inline ones do nothing while debug IDs are off, at the cost
 * of one test.
 */
void jbi_debug_begin_on(jb_context *jb, int kind, int face, float bias);
jb_result jbi_debug_reserve_on(jb_context *jb, const char *fn);
uint32_t jbi_debug_attach_on(jb_context *jb, int where, int32_t otz, unsigned flags);

static inline void jbi_debug_begin(jb_context *jb, int kind, int face, float bias)
{
    if (jb->api->debug_ids)
        jbi_debug_begin_on(jb, kind, face, bias);
}

static inline jb_result jbi_debug_reserve(jb_context *jb, const char *fn)
{
    return jb->api->debug_ids ? jbi_debug_reserve_on(jb, fn) : JB_OK;
}

/* The frame's part (frame.c): jb_begin_frame starts the frame's
   descriptions afresh, jb_end_frame keeps them as the shown frame's. */
void jbi_debug_frame_begin(jb_context *jb);
void jbi_debug_frame_end(jb_context *jb);

/* The depth class the context rests in between records (record.c,
   frame.c): the console's rule, or with debug IDs on in front, so that
   every primitive with no ID of its own gives JB_DEBUG_ID_CONSOLE. */
void jbi_api_zrest(jb_context *jb);

/* The depth plane as debug IDs switched on or off need it (display.c):
   made, or made again all +INFINITY when depth export has it already; or
   made again for depth export, or dropped. *made says whether that was
   done (the caller then switches, whatever the result). JB_OK, or the
   failure through jbi_api_fail, as jb_set_depth_export's: nothing changed,
   or a device that failed during the change (JB_ERROR_DEVICE_LOST, with
   *made as the plane is). */
jb_result jbi_set_debug_plane(jb_context *jb, int on, int *made);

/* jb_frame_ids's values from the plane's bits of the display area as
   jb_frame shows it now, w x h at the scale (debug.c), in place. */
void jbi_debug_ids(jb_context *jb, uint32_t *bits, int w, int h);
/* The same in two halves, for a frame in flight (inflight.c), whose
   values are made later from what was shown when it was submitted: what
   the values depend on (the display area's corner, the scale, and the
   VRAM rectangle the frame jb_end_frame ended last was drawn in), taken
   now (debug IDs on); and the values made from it. */
typedef struct jbi_ids_view {
    int disp_x, disp_y, scale;
    int sx, sy, sw, sh;
} jbi_ids_view;
void jbi_debug_view_now(const jb_context *jb, jbi_ids_view *v);
void jbi_debug_ids_at(const jbi_ids_view *v, uint32_t *bits, int w, int h);

/* jb_destroy's part: everything debug IDs hold. */
void jbi_debug_free(jb_context *jb);

/* jb_destroy's part: the frames in flight's memory (inflight.c). */
void jbi_inflight_free(jb_context *jb);

/*
 * The frame's statistics (stats.c, stats.h; include/jitterbug.h, Frame
 * statistics). Counted only between jb_begin_frame and jb_end_frame
 * (in_frame), in 64 bits (struct jbi_counts), and saturated at INT_MAX
 * when jb_end_frame keeps them (jbi_stats_frame_end; jb_begin_frame
 * starts them afresh, jbi_stats_frame_begin). jbi_api_fail counts every
 * failure it reports in a frame (jbi_stats_refused, with the detail just
 * written). The draws' part is stats.h.
 */
enum { JBI_ITEM_FULL = 0x100u, JBI_ITEM_FLAGS = 12 };

void jbi_stats_init(jb_context *jb);
void jbi_stats_frame_begin(jb_context *jb);
void jbi_stats_frame_end(jb_context *jb);
void jbi_stats_refused(jb_context *jb, jb_result r);

/* The frame's part of jb_create (frame.c): the buffers and capacities
   from the configuration, which create.c has checked. */
void jbi_frame_init(jb_context *jb, const jb_config *c);
/* And of jb_destroy. */
void jbi_frame_free(jb_context *jb);

/*
 * The workers the friendly level's parallel work runs on (pool.c): the
 * backend's own (backend.h, pool) or, for a backend without, the
 * context's, made when first wanted; *workers how many, the caller
 * included. NULL (*workers 1) for the calling thread alone.
 * jbi_api_pool_free: the context's pool joined and freed (jb_destroy).
 */
struct jbi_pool *jbi_api_pool(jb_context *jb, int *workers);
void jbi_api_pool_free(jb_context *jb);
/* The same as it is now: the backend's, or the context's pool as made so
   far, with no more workers than the thread count says, never made or
   grown (so never allocating; inflight.c: jb_frame_get). */
struct jbi_pool *jbi_api_pool_made(jb_context *jb, int *workers);
/* draw3d.c's scratch for mesh faces on workers, freed (jb_destroy). */
void jbi_draw3d_free(jb_context *jb);

/*
 * For tests: mesh draws of min_faces faces or more go to the workers
 * (draw3d.c; 0 for the default threshold) in chunks of chunk faces (0 for
 * the default), with poison not 0 the private GTE's data registers are
 * overwritten before every face, billboard and 3D line, and with rec_max
 * above 0 each worker captures at most that many records a draw (so that
 * faces that do not fit are done again on the calling thread); none of
 * which may change anything drawn or counted.
 */
void jbi_api_parallel_test(jb_context *jb, int min_faces, int chunk, int poison, int rec_max);

#endif
