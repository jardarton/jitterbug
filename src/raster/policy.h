/*
 * The queue policy: when queued drawing must be finished, when a palette
 * is copied out of VRAM and where it goes, which stale 1x tiles must be
 * filled in, and which primitives must be drawn alone. Every backend makes
 * exactly these decisions, so that the software backend (src/soft) and a
 * GPU one draw the same primitives against the same VRAM and palettes; the
 * decisions are made here once, and a backend only carries them out.
 *
 * It is a state machine that holds no pixels and no pointer into VRAM.
 * The backend tells it each operation in command order (a primitive or
 * fill, a transfer, a checkpoint, a configuration change, a cache switch)
 * and it answers with events, in order, through the backend's sink, each
 * of which the backend acts on before the sink returns (and without
 * calling the policy):
 *
 *   FLUSH           draw every queued primitive, in queue order, then
 *                   forget them. tiles and tiles_1x are the tiles they may
 *                   write (in either VRAM, and in the 1x VRAM); with
 *                   fills_only_1x, only fills are drawn into the 1x VRAM
 *                   (stale tiles, below).
 *   PALETTE_MOVE    move n palette entries in the pool from slot `from` to
 *                   slot `slot` (0), after a FLUSH: nothing queued refers
 *                   to the pool any more, and the cached palette is kept
 *                   at its start.
 *   SNAPSHOT        copy the n entries of the CLUT at (x, y) out of the 1x
 *                   VRAM, as everything before it has left them, into pool
 *                   slots slot..slot + n - 1. The CLUT wraps at x = 1024:
 *                   the first `first` entries come from (x, y), the rest
 *                   from (0, y).
 *   RESOLVE         fill in the 1x tiles in `tiles`, all stale, from the
 *                   scaled VRAM (the software backend averages each N x N
 *                   block).
 *   STALE           the 1x tiles in `tiles` are now stale. Nothing to do;
 *                   said so that a stream of events shows it.
 *   QUEUE           queue prim, with the palette in pool slot `slot`
 *                   (-1: none, or the CLUT read from VRAM as it draws).
 *   ALONE           prim reads tiles it may write itself, so its rows must
 *                   not be drawn concurrently: the queue is empty; draw it
 *                   now, by itself, every row in order, the 1x pass before
 *                   the scaled one (whose 4- and 8-bit texels come from the
 *                   updated 1x VRAM). count, tiles, tiles_1x and
 *                   fills_only_1x as for a FLUSH of the one primitive.
 *                   Nothing stays queued.
 *   DRAW            draw prim now (the backend does not queue: mode, below).
 *   PALETTE_SAVE    a checkpoint began: keep the n entries at pool slot
 *                   `slot`, the cached palette.
 *   PALETTE_RESTORE the checkpoint is rolled back: put the kept n entries
 *                   back at pool slot `slot` (0).
 *
 * The pool. The backend owns a palette pool of pool_size entries;
 * jbi_tex_source.clut of a queued primitive points at its slot there. The
 * policy hands out slots in order and reuses the pool after every flush,
 * keeping only the cached palette, moved to the start; a load that does
 * not fit flushes first. The rules of the cache itself (src/soft/soft.c,
 * "The CLUT cache") are kept here.
 *
 * Tiles. Hazards and staleness are tracked in 32x32-pixel tiles of the 1x
 * VRAM, a 32-bit mask of columns per tile row. A primitive's reads are its
 * texels' bounding box (affine and perspective-correct coordinates) and,
 * when it reads one from VRAM, its CLUT; its writes are its clipped
 * bounds.
 *
 * Stale tiles. With a scaled VRAM and exact_1x off, primitives other than
 * fills are drawn into the scaled VRAM only, and the 1x tiles they cover
 * become stale until something reads them at 1x: a 4- or 8-bit primitive
 * (its texels and a CLUT it loads or reads), store_1x, a 24-bit or 1x
 * scanout, the backend's own reads of the whole 1x VRAM, and a
 * configuration change. A copy carries the mark to its destination.
 *
 * What stays the backend's choice, as the mode (jbi_policy_set_mode):
 *   queue  how many primitives may wait in the queue (the software backend:
 *          8192); 0 draws each one at once (DRAW), which is only right
 *          without a scaled VRAM, where nothing is stale. The software
 *          backend does so with one thread at 1x.
 *   split  whether a queue's rows are drawn concurrently (the software
 *          backend: more than one thread; a GPU backend always), which
 *          makes a self-sampling primitive ALONE.
 *   scaled whether there is a scaled VRAM.
 * and pool_size (jbi_policy_init). How a backend draws a FLUSH, and what
 * it saves for a checkpoint, are its own.
 */
#ifndef JBI_RASTER_POLICY_H
#define JBI_RASTER_POLICY_H

#include <stdint.h>

#include "core/prim.h"

enum {
    JBI_TILE_SHIFT = 5,                         /* 32x32-pixel tiles */
    JBI_TILE_COLS = JBI_VRAM_W >> JBI_TILE_SHIFT, /* 32: one bit each */
    JBI_TILE_ROWS = JBI_VRAM_H >> JBI_TILE_SHIFT, /* 16 */
    /* The smallest palette pool: a flush keeps the cached palette (up to
       256 entries) at the pool's start, and the load that flushed must
       still fit after it. */
    JBI_POLICY_POOL_MIN = 512,
};

/* A set of 1x tiles: bit c of row[r] is the tile at column c, row r. */
typedef struct jbi_tiles {
    uint32_t row[JBI_TILE_ROWS];
} jbi_tiles;

/* Adds the tiles of the 1x rectangle, which may wrap at the VRAM edges;
   nothing for an empty one. */
void jbi_tiles_mark(jbi_tiles *t, int x, int y, int w, int h);

/* The 1x pixels a primitive may write (clipped, unwrapped). */
void jbi_policy_prim_bounds(const jbi_prim *p, int *x, int *y, int *w, int *h);

enum {
    JBI_POLICY_FLUSH,
    JBI_POLICY_PALETTE_MOVE,
    JBI_POLICY_SNAPSHOT,
    JBI_POLICY_RESOLVE,
    JBI_POLICY_STALE,
    JBI_POLICY_QUEUE,
    JBI_POLICY_ALONE,
    JBI_POLICY_DRAW,
    JBI_POLICY_PALETTE_SAVE,
    JBI_POLICY_PALETTE_RESTORE,
};

/* An event (above); fields an event does not name are unset. Pointers are
   valid until the sink returns. */
typedef struct jbi_policy_event {
    int kind;                  /* JBI_POLICY_* */
    const jbi_prim *prim;      /* QUEUE, ALONE, DRAW */
    int slot;                  /* the pool slot, or -1 for no palette */
    int from;                  /* PALETTE_MOVE */
    int x, y, n, first;        /* SNAPSHOT; n also PALETTE_* */
    int count;                 /* FLUSH: primitives queued; ALONE: 1 */
    int fills_only_1x;         /* FLUSH, ALONE */
    const jbi_tiles *tiles;    /* FLUSH, ALONE: written; RESOLVE, STALE */
    const jbi_tiles *tiles_1x; /* FLUSH, ALONE: written in the 1x VRAM */
} jbi_policy_event;

typedef void (*jbi_policy_sink)(void *user, const jbi_policy_event *e);

typedef struct jbi_policy {
    jbi_policy_sink sink;
    void *user;
    int pool_size;

    /* The mode (above) and exact_1x (jbi_config). */
    int queue_max, split, scaled, exact_1x;

    /* The queue. */
    int queued;
    jbi_tiles dirty;    /* tiles queued primitives may write */
    jbi_tiles dirty_1x; /* ... of those, in the 1x VRAM */
    jbi_tiles reads;    /* tiles queued primitives read */

    /* Stale 1x tiles. stale_any may be set with none. */
    jbi_tiles stale;
    int stale_any;

    /* The CLUT cache. */
    int clut_cache;     /* on */
    int clut_valid;     /* holds a palette */
    int clut_x, clut_y; /* the CLUT it was loaded from */
    int clut_n;         /* entries loaded: 16 or 256 */
    int clut_at;        /* the palette's pool slot */
    int pool_used;      /* pool entries that queued primitives may refer to */

    /* What a checkpoint restores. */
    struct {
        int active;
        jbi_tiles stale;
        int stale_any;
        int clut_valid, clut_x, clut_y, clut_n;
    } saved;
} jbi_policy;

/* A policy for a pool of pool_size entries, with the cache on, nothing
   queued or stale, and the mode queue 0, split 0, scaled 0. Returns 0,
   and makes no policy, for a pool smaller than JBI_POLICY_POOL_MIN, in
   which a snapshot could land past the pool's end. */
int jbi_policy_init(jbi_policy *pol, int pool_size, int exact_1x, jbi_policy_sink sink,
                    void *user);

/* The backend's mode (above), with nothing queued: after jbi_policy_flush
   or jbi_policy_configure. queue is 0 or at least 1, and 0 needs !scaled. */
void jbi_policy_set_mode(jbi_policy *pol, int queue, int split, int scaled);

/* A decoded primitive or a fill (JBI_PRIM_FILL), in command order. */
void jbi_policy_submit(jbi_policy *pol, const jbi_prim *p);

/* Everything queued drawn (backend.h, flush; also before set_threads). */
void jbi_policy_flush(jbi_policy *pol);

/* Transfers. Each comes before the backend touches VRAM for it. */
void jbi_policy_load(jbi_policy *pol);
void jbi_policy_store(jbi_policy *pol);
void jbi_policy_store_1x(jbi_policy *pol, int x, int y, int w, int h);
void jbi_policy_copy(jbi_policy *pol, int sx, int sy, int dx, int dy, int w, int h);
/* The display area, w x h 1x pixels at (x, y) as the backend reads it
   (in 24-bit mode, the (3w + 1) / 2 pixels of its bytes), wrapping. */
void jbi_policy_scanout(jbi_policy *pol, int x, int y, int w, int h, int rgb24, int enabled);

/* Before the backend changes its configuration (backend.h, configure):
   everything queued drawn, every stale tile filled in, none stale. Then
   jbi_policy_set_mode. */
void jbi_policy_configure(jbi_policy *pol);
void jbi_policy_set_exact_1x(jbi_policy *pol, int exact);
void jbi_policy_set_clut_cache(jbi_policy *pol, int on);
/* GP0(01h), GP1(01h), GP1(00h): in command order, no event. */
void jbi_policy_clear_cache(jbi_policy *pol);

/* Checkpoints (backend.h): the stale tiles and the cached palette saved,
   and restored on rollback. The mode must not change in between. */
void jbi_policy_checkpoint_begin(jbi_policy *pol);
void jbi_policy_checkpoint_rollback(jbi_policy *pol);

/* Stale tiles, for the backend's own reads and tests (src/soft/soft.h):
   a rectangle filled in where stale (flushing first if any tile is), and
   marked stale when the 1x VRAM is not drawn. */
void jbi_policy_resolve(jbi_policy *pol, int x, int y, int w, int h);
void jbi_policy_mark_stale(jbi_policy *pol, int x, int y, int w, int h);
/* Whether the 1x VRAM skips everything but fills. */
int jbi_policy_skips_1x(const jbi_policy *pol);

#endif
