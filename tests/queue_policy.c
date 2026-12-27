/*
 * queue_policy: the queue policy (src/raster/policy.h) alone, with no
 * backend. Crafted streams of primitives and transfers go in, and the
 * events that come out are written as text and compared with what the
 * rules say, so that every backend can be held to the same sequences:
 *   cache      CLUT misses, hits, the 16-to-256 upgrade, clear_cache, the
 *              cache switched off, and primitives that leave it alone
 *   empty      loads by primitives that draw nothing (clipped) or that a
 *              rasteriser rejects (too far, zero area, the one pass not
 *              drawn), followed by a load, a copy, a fill, a checkpoint
 *   kept       the cached palette unaffected by later VRAM writes
 *   hazards    RAW and WAR on texels and CLUTs, perspective attributes
 *   fill       a fill's record wrapping at the VRAM's edges
 *   alone      self-sampling primitives
 *   stale      stale tiles marked and filled in with exact_1x off
 *   pool       a full palette pool, with and without anything queued
 *   draw pool  without a queue, slots in turn through the whole pool
 *              (flushes, transfers, checkpoints and changes of mode
 *              between), started again only when full, and no slot a
 *              load wrote reused before then
 *   wrap       a CLUT that wraps at x = 1024
 *   queue      a full queue, and no queue at all
 *   checkpoint the cached palette and stale tiles saved and restored
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "raster/policy.h"

static int failures;
static char got[16384]; /* room for several full grids of tiles */
static size_t got_len;

static void add(const char *fmt, ...)
#if defined(__MINGW_PRINTF_FORMAT)
    __attribute__((format(__MINGW_PRINTF_FORMAT, 1, 2)))
#elif defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

static void add(const char *fmt, ...)
{
    va_list ap;
    int n;

    if (got_len > 0 && got_len + 1 < sizeof got)
        got[got_len++] = ' ';
    va_start(ap, fmt);
    n = vsnprintf(got + got_len, sizeof got - got_len, fmt, ap);
    va_end(ap);
    if (n > 0)
        got_len += (size_t)n < sizeof got - got_len ? (size_t)n : sizeof got - got_len - 1;
}

/* Tiles as {column,row ...}, row by row, into buf (TILES_TEXT bytes: the
   whole grid, at most " 31,15" a tile, fits). */
enum { TILES_TEXT = 2 + JBI_TILE_ROWS * JBI_TILE_COLS * 6 + 1 };

static void tiles_text(char *buf, const jbi_tiles *t)
{
    size_t len = 0;

    buf[len++] = '{';
    for (int r = 0; r < JBI_TILE_ROWS; ++r)
        for (int c = 0; c < JBI_TILE_COLS; ++c) {
            int n;

            if (!((t->row[r] >> c) & 1))
                continue;
            n = snprintf(buf + len, TILES_TEXT - len, "%s%d,%d", len > 1 ? " " : "", c, r);
            if (n < 0 || (size_t)n >= TILES_TEXT - len) {
                buf[len] = '\0';
                return;
            }
            len += (size_t)n;
        }
    snprintf(buf + len, TILES_TEXT - len, "}");
}

static void add_tiles(const char *what, const jbi_tiles *t)
{
    char buf[TILES_TEXT];

    tiles_text(buf, t);
    add("%s%s", what, buf);
}

/* With show_tiles, FLUSH and ALONE say which tiles they write. */
static int show_tiles;

/* The pool of the policy under test: every slot range an event names must
   lie in it, or the log says so. */
static int pool_now;

static void check_slots(const char *what, int slot, int n)
{
    if (slot < 0 || n < 0 || slot + n > pool_now)
        add("OUT-OF-POOL:%s@%d:%d", what, slot, n);
}

static void slot_of(const char *what, int slot)
{
    if (slot < 0)
        add("%s", what);
    else
        add("%s@%d", what, slot);
}

static void sink(void *user, const jbi_policy_event *e)
{
    (void)user;
    switch (e->kind) {
    case JBI_POLICY_SNAPSHOT:
    case JBI_POLICY_PALETTE_SAVE:
    case JBI_POLICY_PALETTE_RESTORE:
        check_slots("slot", e->slot, e->n);
        break;
    case JBI_POLICY_PALETTE_MOVE:
        check_slots("from", e->from, e->n);
        check_slots("to", e->slot, e->n);
        break;
    case JBI_POLICY_QUEUE:
    case JBI_POLICY_ALONE:
    case JBI_POLICY_DRAW:
        if (e->slot != -1)
            check_slots("palette", e->slot, 16);
        break;
    default:
        break;
    }
    switch (e->kind) {
    case JBI_POLICY_FLUSH:
        add("flush%d%s", e->count, e->fills_only_1x ? "f" : "");
        if (show_tiles) {
            add_tiles("w", e->tiles);
            add_tiles("w1", e->tiles_1x);
        }
        break;
    case JBI_POLICY_PALETTE_MOVE:
        add("move%d>%d:%d", e->from, e->slot, e->n);
        break;
    case JBI_POLICY_SNAPSHOT:
        if (e->first != e->n)
            add("snap%d,%d:%d@%d/%d", e->x, e->y, e->n, e->slot, e->first);
        else
            add("snap%d,%d:%d@%d", e->x, e->y, e->n, e->slot);
        break;
    case JBI_POLICY_RESOLVE:
        add_tiles("resolve", e->tiles);
        break;
    case JBI_POLICY_STALE:
        add_tiles("stale", e->tiles);
        break;
    case JBI_POLICY_QUEUE:
        slot_of("queue", e->slot);
        break;
    case JBI_POLICY_ALONE:
        if (e->count != 1)
            add("alone-count%d", e->count);
        slot_of(e->fills_only_1x ? "alonef" : "alone", e->slot);
        if (show_tiles) {
            add_tiles("w", e->tiles);
            add_tiles("w1", e->tiles_1x);
        }
        break;
    case JBI_POLICY_DRAW:
        slot_of("draw", e->slot);
        break;
    case JBI_POLICY_PALETTE_SAVE:
        add("save@%d:%d", e->slot, e->n);
        break;
    case JBI_POLICY_PALETTE_RESTORE:
        add("restore@%d:%d", e->slot, e->n);
        break;
    default:
        add("?%d", e->kind);
        break;
    }
}

/* The events since the last expect. */
static void expect(const char *what, const char *want)
{
    if (strcmp(got, want) != 0) {
        ++failures;
        printf("FAIL %s:\n  got  \"%s\"\n  want \"%s\"\n", what, got, want);
    }
    got_len = 0;
    got[0] = '\0';
}

/* ------------------------------------------------------------------------ */
/* Primitives, clipped to the whole VRAM unless said */

enum { QUEUE = 8192, POOL = 65536 };

static void init(jbi_policy *pol, int queue, int split, int scaled, int exact_1x, int pool)
{
    if (!jbi_policy_init(pol, pool, exact_1x, sink, NULL)) {
        printf("FAIL: a pool of %d refused\n", pool);
        exit(1);
    }
    pool_now = pool;
    jbi_policy_set_mode(pol, queue, split, scaled);
    got_len = 0;
    got[0] = '\0';
}

static jbi_prim base(int kind, int flags, int depth)
{
    jbi_prim p;

    memset(&p, 0, sizeof p);
    p.kind = (uint8_t)kind;
    p.flags = (uint8_t)flags;
    p.depth = (uint8_t)depth;
    p.clip_x0 = 0;
    p.clip_y0 = 0;
    p.clip_x1 = JBI_VRAM_W - 1;
    p.clip_y1 = JBI_VRAM_H - 1;
    p.tex.and_x = p.tex.and_y = 0xff;
    return p;
}

static void rows(jbi_prim *p, int y0, int y1)
{
    p->row0 = (int16_t)(y0 < p->clip_y0 ? p->clip_y0 : y0);
    p->row1 = (int16_t)(y1 > p->clip_y1 ? p->clip_y1 : y1);
}

/* An untextured rectangle. */
static jbi_prim tile(int x, int y, int w, int h)
{
    jbi_prim p = base(JBI_PRIM_RECT, 0, 0);

    p.u.rect.x = x;
    p.u.rect.y = y;
    p.u.rect.w = w;
    p.u.rect.h = h;
    rows(&p, y, y + h - 1);
    return p;
}

/* A sprite of the texture page at (tpx, tpy), texels from (0, 0), with
   the CLUT at (cx, cy) for 4 and 8 bits. */
static jbi_prim sprite(int x, int y, int w, int h, int depth, int tpx, int tpy, int cx, int cy)
{
    jbi_prim p = tile(x, y, w, h);

    p.flags = JBI_F_TEXTURED | JBI_F_RAW;
    p.depth = (uint8_t)depth;
    p.tex.tpx = tpx;
    p.tex.tpy = tpy;
    p.tex.clut_x = cx;
    p.tex.clut_y = cy;
    return p;
}

/* The record every backend queues for a fill. */
static jbi_prim fill(int x, int y, int w, int h)
{
    jbi_prim p;

    jbi_policy_fill_record(&p, x, y, w, h, 0x1234);
    return p;
}

/* A textured triangle with integer vertices and texels (0..15, 0..15). */
static jbi_prim tri(const int *xy, int depth, int tpx, int tpy, int cx, int cy)
{
    jbi_prim p = base(JBI_PRIM_TRI, JBI_F_TEXTURED, depth);
    int y0 = xy[1], y1 = xy[1];

    for (int i = 0; i < 3; ++i) {
        p.u.tri.v[i].x = xy[2 * i];
        p.u.tri.v[i].y = xy[2 * i + 1];
        p.u.tri.v[i].u = i == 1 ? 15 : 0;
        p.u.tri.v[i].v = i == 2 ? 15 : 0;
        p.u.tri.qx[i] = xy[2 * i] * 256;
        p.u.tri.qy[i] = xy[2 * i + 1] * 256;
        y0 = xy[2 * i + 1] < y0 ? xy[2 * i + 1] : y0;
        y1 = xy[2 * i + 1] > y1 ? xy[2 * i + 1] : y1;
    }
    p.tex.tpx = tpx;
    p.tex.tpy = tpy;
    p.tex.clut_x = cx;
    p.tex.clut_y = cy;
    rows(&p, y0 - 1, y1 + 1);
    return p;
}

static void submit(jbi_policy *pol, jbi_prim p)
{
    jbi_policy_submit(pol, &p);
}

/* ------------------------------------------------------------------------ */

static void test_cache(void)
{
    jbi_policy pol;
    static const int far[] = {600, 300, 640, 300, 620, 320};

    init(&pol, QUEUE, 1, 0, 1, POOL);
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 400));
    expect("cache: first 4-bit primitive misses", "snap0,400:16@0 queue@0");
    submit(&pol, sprite(512, 288, 16, 16, 4, 64, 0, 0, 400));
    expect("cache: same CLUT hits", "queue@0");
    submit(&pol, tile(600, 300, 8, 8));
    submit(&pol, sprite(600, 300, 8, 8, 15, 128, 0, 0, 0));
    submit(&pol, tri(far, 15, 128, 0, 0, 0));
    expect("cache: untextured and 15-bit leave it alone", "queue queue queue");
    submit(&pol, sprite(512, 320, 16, 16, 4, 64, 0, 16, 400));
    expect("cache: another CLUT x misses", "snap16,400:16@16 queue@16");
    submit(&pol, sprite(512, 320, 16, 16, 8, 64, 0, 16, 400));
    expect("cache: 8-bit after 4-bit, same CLUT, loads 256", "snap16,400:256@32 queue@32");
    submit(&pol, sprite(512, 352, 16, 16, 4, 64, 0, 16, 400));
    expect("cache: 4-bit after 8-bit hits", "queue@32");
    jbi_policy_clear_cache(&pol);
    expect("cache: clear_cache emits nothing", "");
    submit(&pol, sprite(512, 384, 16, 16, 4, 64, 0, 16, 400));
    expect("cache: after clear_cache it misses", "snap16,400:16@288 queue@288");
    jbi_policy_flush(&pol);
    expect("cache: flush keeps the cached palette, moved", "flush9 move288>0:16");
    jbi_policy_flush(&pol);
    expect("cache: nothing more to flush", "");
    submit(&pol, sprite(512, 384, 16, 16, 4, 64, 0, 16, 400));
    expect("cache: kept across the flush", "queue@0");
    submit(&pol, sprite(512, 384, 16, 16, 4, 64, 0, 16, 401));
    expect("cache: another CLUT y misses", "snap16,401:16@16 queue@16");

    jbi_policy_set_clut_cache(&pol, 0);
    expect("cache: switched off, after a flush", "flush2 move16>0:16");
    submit(&pol, sprite(512, 384, 16, 16, 4, 64, 0, 16, 401));
    expect("cache off: no palette", "queue");
    jbi_policy_set_clut_cache(&pol, 1);
    submit(&pol, sprite(512, 400, 16, 16, 4, 64, 0, 16, 401));
    expect("cache on again: it misses", "flush1 snap16,401:16@0 queue@0");
}

static void test_empty(void)
{
    jbi_policy pol;
    jbi_prim clipped = sprite(512, 256, 16, 16, 4, 64, 0, 0, 400);
    /* Too far apart for the hardware, zero area, and a piece drawn in the
       scaled pass only: queued like others, drawn as nothing. */
    static const int too_far[] = {0, 100, 1100, 100, 500, 120};
    static const int flat[] = {600, 100, 610, 110, 620, 120};
    static const int piece[] = {600, 100, 620, 100, 600, 120};

    clipped.clip_y0 = 0;
    clipped.clip_y1 = 239;
    rows(&clipped, 256, 271);

    init(&pol, QUEUE, 1, 0, 1, POOL);
    jbi_policy_submit(&pol, &clipped);
    expect("empty: a clipped 4-bit sprite still loads", "snap0,400:16@0");
    jbi_policy_load(&pol);
    expect("empty: then a load", "");
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 400));
    expect("empty: the palette loaded before the load is kept", "queue@0");

    /* Something queued writes the CLUT (tile row 12; 448 is in row 14):
       the empty one's load waits for it. */
    submit(&pol, fill(0, 400, 16, 1));
    clipped.tex.clut_y = 448;
    jbi_policy_submit(&pol, &clipped);
    expect("empty: no hazard, loads", "queue snap0,448:16@16");
    clipped.tex.clut_y = 400;
    jbi_policy_submit(&pol, &clipped);
    expect("empty: its CLUT written by the queue", "flush2 move16>0:16 snap0,400:16@16");
    jbi_policy_copy(&pol, 0, 0, 0, 400, 16, 1);
    expect("empty: then a copy", "move16>0:16");
    submit(&pol, fill(0, 400, 16, 1));
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 400));
    expect("empty: then a fill over the CLUT, the palette kept", "queue queue@0");

    clipped.tex.clut_y = 448;
    jbi_policy_submit(&pol, &clipped);
    expect("empty: no hazard, loads after the queue", "snap0,448:16@16");
    jbi_policy_checkpoint_begin(&pol);
    expect("empty: then a checkpoint", "flush2 move16>0:16 save@0:16");
    jbi_policy_checkpoint_rollback(&pol);
    expect("empty: rolled back", "restore@0:16");

    /* Rejected by a rasteriser, but not by the policy. */
    submit(&pol, tri(too_far, 4, 64, 0, 0, 480));
    expect("empty: too far, loads and is queued", "snap0,480:16@16 queue@16");
    submit(&pol, tri(flat, 8, 64, 0, 0, 481));
    expect("empty: zero area, loads and is queued", "snap0,481:256@32 queue@32");
    {
        jbi_prim p = tri(piece, 4, 64, 0, 0, 482);

        p.flags |= JBI_F_NO_1X;
        jbi_policy_submit(&pol, &p);
    }
    expect("empty: the pass not drawn at 1x, loads and is queued", "snap0,482:16@288 queue@288");
    jbi_policy_load(&pol);
    expect("empty: then a load", "flush3 move288>0:16");

    /* Without a queue (one thread at 1x). */
    init(&pol, 0, 0, 0, 1, POOL);
    jbi_policy_submit(&pol, &clipped);
    expect("empty, no queue: loads", "snap0,448:16@0");
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 448));
    expect("empty, no queue: drawn with the palette", "draw@0");
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 480));
    expect("empty, no queue: a load takes the next slots", "snap0,480:256@16 draw@16");
}

static void test_kept(void)
{
    jbi_policy pol;

    for (int queue = 0; queue <= QUEUE; queue += QUEUE) {
        init(&pol, queue, 0, 0, 1, POOL);
        submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 400));
        submit(&pol, tile(0, 400, 256, 1));
        jbi_policy_load(&pol);
        jbi_policy_copy(&pol, 0, 0, 0, 400, 256, 1);
        submit(&pol, fill(0, 400, 256, 1));
        submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 400));
        if (queue)
            expect("kept: queued, VRAM writes after the load", "snap0,400:256@0 queue@0 queue "
                   "flush2 queue queue@0");
        else
            expect("kept: drawn at once, VRAM writes after the load",
                   "snap0,400:256@0 draw@0 draw draw draw@0");
    }
}

static void test_hazards(void)
{
    jbi_policy pol;
    /* Texels (0..15, 0..15) of the page at x 64 (tile column 2), the
       perspective ones reaching u 200: x 264, column 8. */
    static const int xy[] = {600, 300, 620, 300, 600, 320};
    jbi_prim persp = tri(xy, 15, 64, 0, 0, 0);

    persp.flags |= JBI_F_PERSP;
    for (int i = 0; i < 3; ++i) {
        persp.u.tri.pattr[i][0] = (uint8_t)(i == 1 ? 200 : 0);
        persp.u.tri.pattr[i][1] = (uint8_t)(i == 2 ? 15 : 0);
    }

    init(&pol, QUEUE, 1, 0, 1, POOL);
    submit(&pol, tile(64, 0, 16, 16));
    submit(&pol, sprite(512, 256, 16, 16, 15, 64, 0, 0, 0));
    expect("RAW: texels a queued primitive writes", "queue flush1 queue");
    submit(&pol, tile(64, 0, 16, 16));
    expect("WAR: a write over texels a queued primitive reads", "flush1 queue");
    submit(&pol, tile(96, 0, 16, 16));
    submit(&pol, sprite(512, 256, 16, 16, 15, 64, 32, 0, 0));
    expect("no hazard: other tiles", "queue queue");
    jbi_policy_flush(&pol);
    expect("flush", "flush3");

    submit(&pol, tile(256, 0, 32, 32));
    jbi_policy_submit(&pol, &persp);
    expect("RAW: perspective texels a queued primitive writes", "queue flush1 queue");
    persp.flags &= (uint8_t)~JBI_F_PERSP;
    submit(&pol, tile(256, 0, 32, 32));
    jbi_policy_submit(&pol, &persp);
    expect("no hazard: the same attributes, not perspective", "flush1 queue queue");
    persp.flags |= JBI_F_PERSP;
    submit(&pol, tile(256, 0, 32, 32));
    expect("no WAR: the affine one's reads", "queue");
    jbi_policy_submit(&pol, &persp);
    submit(&pol, tile(256, 0, 32, 32));
    expect("WAR: over perspective texels a queued primitive reads", "flush3 queue flush1 queue");
    jbi_policy_flush(&pol);
    expect("flush", "flush1");

    /* CLUTs: read on a load, live with the cache off, not on a hit. */
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 400));
    submit(&pol, fill(0, 400, 16, 1));
    expect("WAR: a cached CLUT is read already", "snap0,400:16@0 queue@0 queue");
    submit(&pol, sprite(512, 288, 16, 16, 4, 64, 0, 0, 400));
    expect("no RAW: a hit reads no CLUT", "queue@0");
    submit(&pol, sprite(512, 288, 16, 16, 4, 64, 0, 16, 400));
    expect("RAW: a miss on a CLUT tile a queued fill writes", "flush3 snap16,400:16@16 queue@16");
    submit(&pol, fill(0, 400, 16, 1));
    submit(&pol, sprite(512, 288, 16, 16, 4, 64, 0, 0, 400));
    expect("no WAR on a snapshot taken; RAW on the next miss",
           "queue flush2 move16>0:16 snap0,400:16@16 queue@16");
    jbi_policy_set_clut_cache(&pol, 0);
    expect("cache off: flushed first", "flush1 move16>0:16");
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 400));
    submit(&pol, fill(0, 400, 16, 1));
    expect("WAR: a live CLUT", "queue flush1 queue");
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 400));
    expect("RAW: a live CLUT", "flush1 queue");
}

static void test_fill(void)
{
    jbi_policy pol;

    show_tiles = 1;
    init(&pol, QUEUE, 1, 1, 0, POOL);
    jbi_policy_fill(&pol, 1008, 496, 32, 32, 0x7fff);
    submit(&pol, sprite(512, 256, 16, 16, 15, 0, 0, 0, 0));
    expect("fill: wraps at both edges, drawn at 1x, and a RAW at (0, 0)",
           "queue flush1f w{0,0 31,0 0,15 31,15} w1{0,0 31,0 0,15 31,15} "
           "stale{16,8} queue");
    show_tiles = 0;
}

static void test_alone(void)
{
    jbi_policy pol;
    /* Its texels (x 0..15 at the page x 64, y 0..15) under it. */
    jbi_prim self = sprite(64, 0, 16, 16, 15, 64, 0, 0, 0);
    jbi_prim self8 = sprite(64, 0, 16, 16, 8, 64, 0, 0, 401);

    init(&pol, QUEUE, 1, 0, 1, POOL);
    jbi_policy_submit(&pol, &self);
    expect("alone: self-sampling, split", "alone");
    submit(&pol, sprite(512, 256, 16, 16, 4, 128, 0, 0, 400));
    jbi_policy_submit(&pol, &self8);
    expect("alone: after a flush, its palette moved after it",
           "snap0,400:16@0 queue@0 flush1 snap0,401:256@16 alone@16 move16>0:256");
    submit(&pol, sprite(512, 256, 16, 16, 8, 128, 0, 0, 401));
    expect("alone: nothing stays queued", "queue@0");

    init(&pol, QUEUE, 0, 0, 1, POOL);
    jbi_policy_submit(&pol, &self);
    expect("alone: not split, queued", "queue");

    /* The scaled pass after the 1x one: flags and tiles as a flush's. */
    show_tiles = 1;
    init(&pol, QUEUE, 1, 1, 0, POOL);
    jbi_policy_submit(&pol, &self);
    expect("alone: exact_1x off", "stale{2,0} alonef w{2,0} w1{}");
    init(&pol, QUEUE, 1, 1, 1, POOL);
    jbi_policy_submit(&pol, &self);
    expect("alone: exact_1x on", "alone w{2,0} w1{2,0}");
    show_tiles = 0;
}

static void test_stale(void)
{
    jbi_policy pol;

    show_tiles = 1;
    init(&pol, QUEUE, 1, 1, 0, POOL);
    submit(&pol, tile(0, 0, 32, 32));
    expect("stale: an untextured rectangle", "stale{0,0} queue");
    submit(&pol, fill(32, 0, 32, 32));
    expect("stale: a fill is drawn at 1x too", "queue");
    submit(&pol, sprite(512, 256, 16, 16, 15, 0, 0, 0, 0));
    expect("stale: 15-bit texels come from the scaled VRAM",
           "flush2f w{0,0 1,0} w1{1,0} stale{16,8} queue");
    show_tiles = 0;
    submit(&pol, sprite(512, 288, 16, 16, 4, 0, 0, 0, 400));
    expect("stale: 4-bit texels, after the queue",
           "flush1f resolve{0,0} snap0,400:16@0 stale{16,9} queue@0");
    submit(&pol, tile(0, 384, 256, 32));
    submit(&pol, sprite(512, 320, 16, 16, 8, 0, 0, 0, 400));
    expect("stale: an 8-bit load reads a stale CLUT",
           "stale{0,12 1,12 2,12 3,12 4,12 5,12 6,12 7,12} queue "
           "flush2f resolve{0,12 1,12 2,12 3,12 4,12 5,12 6,12 7,12} "
           "snap0,400:256@16 stale{16,10} queue@16");

    jbi_policy_store(&pol);
    expect("stale: store reads the scaled VRAM", "flush1f move16>0:256");
    jbi_policy_store_1x(&pol, 512, 256, 64, 64);
    expect("stale: store_1x fills them in", "resolve{16,8 16,9}");
    jbi_policy_scanout(&pol, 512, 288, 16, 48, 0, 1);
    expect("stale: 15-bit scanout reads the scaled VRAM", "");
    jbi_policy_scanout(&pol, 512, 288, 16, 48, 1, 0);
    expect("stale: a black frame reads nothing", "");
    jbi_policy_scanout(&pol, 512, 288, 16, 48, 1, 1);
    expect("stale: 24-bit scanout reads the 1x VRAM", "resolve{16,10}");
    jbi_policy_mark_stale(&pol, 512, 352, 64, 16);
    jbi_policy_scanout(&pol, 512 + JBI_VRAM_W, 352, 32, 16, 1, 1);
    expect("stale: 24-bit scanout, 32 pixels' bytes in 48 at 1x, x wrapping",
           "stale{16,11 17,11} resolve{16,11 17,11}");
    submit(&pol, tile(0, 448, 64, 32));
    jbi_policy_copy(&pol, 0, 448, 512, 448, 16, 16);
    expect("stale: a copy carries the mark", "stale{0,14 1,14} queue flush1f stale{16,14}");
    jbi_policy_copy(&pol, 128, 448, 640, 448, 16, 16);
    expect("stale: a copy of fresh pixels does not", "");
    jbi_policy_mark_stale(&pol, 992, 0, 64, 1);
    expect("stale: a mark wraps", "stale{0,0 31,0}");

    /* Every one filled in for exact_1x, and none marked after it. */
    jbi_policy_set_exact_1x(&pol, 1);
    expect("stale: exact_1x on", "resolve{0,0 31,0 0,14 1,14 16,14}");
    submit(&pol, tile(0, 0, 32, 32));
    jbi_policy_mark_stale(&pol, 0, 0, 32, 32);
    jbi_policy_store_1x(&pol, 0, 0, 32, 32);
    expect("stale: exact_1x on, nothing stale", "queue flush1");
    jbi_policy_set_exact_1x(&pol, 0);
    submit(&pol, tile(0, 0, 32, 32));
    jbi_policy_configure(&pol);
    expect("stale: configure fills them in", "stale{0,0} queue flush1f resolve{0,0}");

    /* The scaled VRAM goes and comes back: configure first, and nothing
       marked for the old one is filled in from the new one. */
    submit(&pol, tile(0, 0, 32, 32));
    jbi_policy_configure(&pol);
    jbi_policy_set_mode(&pol, QUEUE, 1, 0);
    jbi_policy_set_mode(&pol, QUEUE, 1, 1);
    jbi_policy_store_1x(&pol, 0, 0, 32, 32);
    expect("stale: configured away and back", "stale{0,0} queue flush1f resolve{0,0}");
    /* Only the queue and split change: a flush is enough. */
    submit(&pol, tile(0, 0, 32, 32));
    jbi_policy_flush(&pol);
    jbi_policy_set_mode(&pol, 1, 0, 1);
    jbi_policy_store_1x(&pol, 0, 0, 32, 32);
    expect("stale: kept across a change of queue and split",
           "stale{0,0} queue flush1f resolve{0,0}");
    jbi_policy_set_mode(&pol, QUEUE, 1, 1);

    /* The whole grid at once. */
    {
        jbi_tiles all;
        char want[2 * TILES_TEXT + 32], text[TILES_TEXT];

        memset(&all, 0xff, sizeof all);
        tiles_text(text, &all);
        snprintf(want, sizeof want, "stale%s resolve%s", text, text);
        jbi_policy_mark_stale(&pol, 0, 0, JBI_VRAM_W, JBI_VRAM_H);
        jbi_policy_store_1x(&pol, 0, 0, JBI_VRAM_W, JBI_VRAM_H);
        expect("stale: every tile", want);
        if (strncmp(text, "{0,0 1,0 ", 9) != 0 ||
            strcmp(text + strlen(text) - 13, " 30,15 31,15}") != 0) {
            ++failures;
            printf("FAIL stale: the whole grid as text is cut short\n");
        }
    }

    /* At 1x there is no stale tile. */
    init(&pol, QUEUE, 1, 0, 0, POOL);
    submit(&pol, tile(0, 0, 32, 32));
    jbi_policy_mark_stale(&pol, 0, 0, 32, 32);
    jbi_policy_store_1x(&pol, 0, 0, 32, 32);
    expect("stale: none at 1x", "queue flush1");

    /* A checkpoint keeps them. */
    init(&pol, QUEUE, 1, 1, 0, POOL);
    submit(&pol, tile(0, 0, 32, 32));
    jbi_policy_checkpoint_begin(&pol);
    submit(&pol, tile(32, 0, 32, 32));
    jbi_policy_store_1x(&pol, 0, 0, 64, 32);
    jbi_policy_checkpoint_rollback(&pol);
    jbi_policy_store_1x(&pol, 0, 0, 64, 32);
    expect("stale: a checkpoint restores them",
           "stale{0,0} queue flush1f stale{1,0} queue flush1f resolve{0,0 1,0} resolve{0,0}");
}

static void test_pool(void)
{
    jbi_policy pol;
    jbi_prim clipped = sprite(512, 256, 16, 16, 8, 64, 0, 0, 400);

    init(&pol, QUEUE, 1, 0, 1, 512);
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 400));
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 401));
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 400));
    expect("pool: full, flushed first",
           "snap0,400:256@0 queue@0 snap0,401:256@256 queue@256 flush2 move256>0:256 "
           "snap0,400:256@256 queue@256");
    jbi_policy_flush(&pol);
    expect("pool: flush", "flush1 move256>0:256");

    clipped.row0 = 1;
    clipped.row1 = 0;
    jbi_policy_submit(&pol, &clipped);
    clipped.tex.clut_y = 401;
    jbi_policy_submit(&pol, &clipped);
    clipped.tex.clut_y = 402;
    jbi_policy_submit(&pol, &clipped);
    expect("pool: full with nothing queued",
           "snap0,401:256@256 move256>0:256 snap0,402:256@256");

    /* The smallest pool. A flush keeps the cached palette, so a pool of
       one 8-bit palette's 256 entries put the next snapshot at 256..511;
       it is refused. At exactly 512 the snapshot after a flush ends at the
       pool's end, also when the kept palette is moved from the middle. */
    if (jbi_policy_init(&pol, 256, 1, sink, NULL) ||
        jbi_policy_init(&pol, JBI_POLICY_POOL_MIN - 1, 1, sink, NULL)) {
        ++failures;
        printf("FAIL pool: a pool under %d entries is accepted\n", JBI_POLICY_POOL_MIN);
    }
    init(&pol, QUEUE, 1, 0, 1, JBI_POLICY_POOL_MIN);
    for (int i = 0; i < 4; ++i)
        submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 400 + i));
    expect("pool: 512, 8-bit loads up to its end",
           "snap0,400:256@0 queue@0 snap0,401:256@256 queue@256 "
           "flush2 move256>0:256 snap0,402:256@256 queue@256 "
           "flush1 move256>0:256 snap0,403:256@256 queue@256");
    init(&pol, QUEUE, 1, 0, 1, JBI_POLICY_POOL_MIN);
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 400));
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 401));
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 402));
    expect("pool: 512, the kept palette moved from the middle",
           "snap0,400:16@0 queue@0 snap0,401:256@16 queue@16 "
           "flush2 move16>0:256 snap0,402:256@256 queue@256");
    init(&pol, QUEUE, 1, 0, 1, JBI_POLICY_POOL_MIN);
    clipped.tex.clut_y = 400;
    for (int i = 0; i < 3; ++i) {
        jbi_policy_submit(&pol, &clipped);
        clipped.tex.clut_y++;
    }
    expect("pool: 512, full with nothing queued",
           "snap0,400:256@0 snap0,401:256@256 move256>0:256 snap0,402:256@256");
}

/*
 * Without a queue every primitive is a DRAW, which a sink may hold to draw
 * a run of them together (src/vk/vk.c), each with the slot it was given:
 * so each load takes the slots after the last, through flushes and
 * transfers, and only one that does not fit goes back to the pool's start,
 * with no event of its own (nothing to drain, no PALETTE_MOVE). Then a
 * model of the pool over a long random stream: no load writes a slot that
 * another load wrote since the pool last started again (from 0, and only
 * when full), across checkpoints, whose rollback puts the cached palette
 * back at 0 and goes on after it.
 */
static int last_slot, last_n;

static void sink_last(void *user, const jbi_policy_event *e)
{
    if (e->kind == JBI_POLICY_SNAPSHOT) {
        last_slot = e->slot;
        last_n = e->n;
    }
    sink(user, e);
}

static void draw_pool_model(void)
{
    static unsigned char used[POOL];
    jbi_policy pol;
    unsigned r = 12345;
    int restarts = 0, start = 0, bad = 0, in_checkpoint = 0;

    if (!jbi_policy_init(&pol, POOL, 1, sink_last, NULL)) {
        printf("FAIL: a pool of %d refused\n", POOL);
        exit(1);
    }
    pool_now = POOL;
    jbi_policy_set_mode(&pol, 0, 0, 0);
    memset(used, 0, sizeof used);
    for (int i = 0; i < 20000 && !bad; ++i) {
        int op, depth;
        jbi_prim p;

        r = r * 1103515245u + 12345u;
        /* checkpoints begun now and then, rolled back rarely enough for
           the pool to fill between */
        op = (int)(r >> 16) % 64;
        if (op == 5 && (r >> 24) % 64 != 0)
            op = 6;
        depth = (r >> 12) & 1 ? 8 : 4;
        p = sprite(512, 256, 16, 16, depth, 64, 0, 16 * (int)((r >> 8) % 4),
                   256 + (int)((r >> 20) % 200));
        if (op == 0)
            p.row0 = 1, p.row1 = 0; /* draws nothing, loads all the same */
        last_n = 0;
        if (op == 1) {
            jbi_policy_flush(&pol);
        } else if (op == 2) {
            jbi_policy_load(&pol);
        } else if (op == 3) {
            jbi_policy_clear_cache(&pol);
        } else if (op == 4 && !in_checkpoint) {
            jbi_policy_checkpoint_begin(&pol);
            in_checkpoint = 1;
        } else if (op == 5 && in_checkpoint) {
            jbi_policy_checkpoint_rollback(&pol);
            in_checkpoint = 0;
            memset(used, 0, sizeof used);
            if (pol.clut_valid)
                memset(used, 1, (size_t)pol.clut_n);
            start = pol.clut_valid ? pol.clut_n : 0;
        } else {
            jbi_policy_submit(&pol, &p);
        }
        /* the log is not kept: it would fill */
        got_len = 0;
        got[0] = '\0';
        if (last_n == 0)
            continue;
        if (last_slot != start) {
            /* started again: from 0, and only when the load did not fit */
            if (last_slot != 0 || start + last_n <= POOL)
                bad = 1;
            memset(used, 0, sizeof used);
            ++restarts;
        }
        for (int k = last_slot; k < last_slot + last_n && !bad; ++k)
            bad = used[k];
        memset(used + last_slot, 1, (size_t)last_n);
        start = last_slot + last_n;
    }
    if (bad || restarts < 3) {
        ++failures;
        printf("FAIL draw pool: a slot reused before the pool filled (%d restarts)\n", restarts);
    }
}

/*
 * From no queue to a queue with the pool full: 256 8-bit loads by
 * primitives that draw nothing (each into slots of its own, the last at
 * 65280), with or without clear_cache after them, then a queue: a
 * primitive drawn with the last palette (a hit, or a load after
 * clear_cache) and a load of another CLUT. The queue must flush where
 * 0.3.1's did, when every DRAW's palette went to slot 0: so the same
 * stream after a single load (that state) must give the same events,
 * and those are 0.3.1's (both queued, nothing flushed until asked). A
 * flush there would draw the first one early, which a raw read shows.
 */
static void to_queue(int clear)
{
    static const char *want[2] = {
        "queue@0 snap0,300:256@256 queue@256 flush2 move256>0:256",
        "snap0,255:256@0 queue@0 snap0,300:256@256 queue@256 flush2 move256>0:256",
    };
    char after[2][512];
    jbi_policy pol;
    jbi_prim clipped = sprite(512, 256, 16, 16, 8, 64, 0, 0, 0);

    clipped.row0 = 1;
    clipped.row1 = 0;
    for (int run = 0; run < 2; ++run) {
        init(&pol, 0, 0, 0, 1, POOL);
        /* run 0: the pool filled; run 1: the last load alone */
        for (int y = run ? 255 : 0; y < 256; ++y) {
            clipped.tex.clut_y = y;
            jbi_policy_submit(&pol, &clipped);
        }
        if (clear)
            jbi_policy_clear_cache(&pol);
        expect("to a queue: the loads", run ? "snap0,255:256@0" : got);
        jbi_policy_flush(&pol);
        jbi_policy_set_mode(&pol, QUEUE, 1, 0);
        expect(run ? "to a queue: from one load, nothing to move"
                   : clear ? "to a queue: from a full pool, no palette cached"
                           : "to a queue: from a full pool, the cached palette moved to 0",
               run || clear ? "" : "move65280>0:256");
        submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 255));
        submit(&pol, sprite(600, 300, 16, 16, 8, 64, 0, 0, 300));
        jbi_policy_flush(&pol);
        snprintf(after[run], sizeof after[run], "%s", got);
        expect(clear ? "to a queue after clear_cache: as 0.3.1" : "to a queue: as 0.3.1",
               want[clear]);
    }
    if (strcmp(after[0], after[1]) != 0) {
        ++failures;
        printf("FAIL to a queue: after a full pool \"%s\", after one load \"%s\"\n", after[0],
               after[1]);
    }
}

static void test_draw_pool(void)
{
    jbi_policy pol;
    jbi_prim clipped = sprite(512, 256, 16, 16, 8, 64, 0, 0, 400);

    init(&pol, 0, 0, 0, 1, POOL);
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 400));
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 401));
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 401));
    expect("draw pool: slots in turn", "snap0,400:16@0 draw@0 snap0,401:256@16 draw@16 draw@16");
    jbi_policy_flush(&pol);
    jbi_policy_load(&pol);
    jbi_policy_copy(&pol, 0, 0, 0, 0, 16, 16);
    jbi_policy_store(&pol);
    jbi_policy_scanout(&pol, 0, 0, 320, 240, 0, 1);
    expect("draw pool: no move at a flush or a transfer", "");
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 401));
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 402));
    expect("draw pool: the cached palette where it was, the next after it",
           "draw@16 snap0,402:16@272 draw@272");
    jbi_policy_clear_cache(&pol);
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 402));
    expect("draw pool: the same CLUT after clear_cache, new slots", "snap0,402:16@288 draw@288");

    /* A checkpoint: saved where it is, put back at 0, the next load after
       it there. */
    jbi_policy_checkpoint_begin(&pol);
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 403));
    jbi_policy_checkpoint_rollback(&pol);
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 402));
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 403));
    expect("draw pool: a checkpoint",
           "save@288:16 snap0,403:256@304 draw@304 restore@0:16 draw@0 snap0,403:256@16 draw@16");

    /* The smallest pool: full, started again at 0 with no event of its
       own; a load by a primitive that draws nothing takes slots too. */
    init(&pol, 0, 0, 0, 1, JBI_POLICY_POOL_MIN);
    for (int i = 0; i < 3; ++i)
        submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 400 + i));
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 403));
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 404));
    clipped.row0 = 1;
    clipped.row1 = 0;
    jbi_policy_submit(&pol, &clipped);
    expect("draw pool: 512, full and started again",
           "snap0,400:256@0 draw@0 snap0,401:256@256 draw@256 snap0,402:256@0 draw@0 "
           "snap0,403:16@256 draw@256 snap0,404:256@0 draw@0 snap0,400:256@256");

    /* To a queue and back: the queue begins with the cached palette moved
       to slot 0 and the pool after it, as a flush leaves it, and keeps its
       own rules; then without one, after the flush set_mode needs, the
       DRAWs go on from there. */
    init(&pol, 0, 0, 0, 1, POOL);
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 400));
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 401));
    jbi_policy_flush(&pol);
    jbi_policy_set_mode(&pol, QUEUE, 1, 0);
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 401));
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 402));
    jbi_policy_flush(&pol);
    jbi_policy_set_mode(&pol, 0, 0, 0);
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 402));
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 403));
    expect("draw pool: to a queue and back",
           "snap0,400:16@0 draw@0 snap0,401:256@16 draw@16 move16>0:256 queue@0 "
           "snap0,402:16@256 queue@256 flush2 move256>0:16 draw@0 snap0,403:16@16 draw@16");

    to_queue(0);
    to_queue(1);
    draw_pool_model();
}

static void test_wrap(void)
{
    jbi_policy pol;
    jbi_tiles tiles = {{0}};

    jbi_tiles_mark(&tiles, -1, -1, 33, 33);
    jbi_tiles_mark(&tiles, 64, 64, 0, 16);
    jbi_tiles_mark(&tiles, 64, 64, 16, 0);
    add_tiles("", &tiles);
    expect("negative origin and empty marks", "{0,0 31,0 0,15 31,15}");

    /* Both ends land in the starting tile after crossing each edge.
       Every tile has at least one pixel inside the rectangle. */
    memset(&tiles, 0, sizeof tiles);
    jbi_tiles_mark(&tiles, 18, 18, JBI_VRAM_W - 2, JBI_VRAM_H - 2);
    for (int r = 0; r < JBI_TILE_ROWS; ++r) {
        if (tiles.row[r] != UINT32_MAX) {
            ++failures;
            printf("FAIL wrapped rectangle missed tiles on row %d\n", r);
        }
    }

    init(&pol, QUEUE, 1, 0, 1, POOL);
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 960, 400));
    expect("wrap: 8-bit at x 960", "snap960,400:256@0/64 queue@0");
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 1008, 400));
    expect("wrap: 4-bit at x 1008 does not", "snap1008,400:16@256 queue@256");
    submit(&pol, fill(0, 401, 32, 1));
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 960, 401));
    expect("wrap: the wrapped part's tiles are read",
           "queue flush3 move256>0:16 snap960,401:256@16/64 queue@16");

    /* A sprite writing over its wrapped palette only samples itself
       if it uses the live entries while drawing. */
    init(&pol, QUEUE, 1, 0, 1, POOL);
    submit(&pol, sprite(0, 400, 16, 16, 8, 64, 0, 960, 400));
    expect("snapshot before drawing over the CLUT", "snap960,400:256@0/64 queue@0");
    jbi_policy_set_clut_cache(&pol, 0);
    submit(&pol, sprite(0, 400, 16, 16, 8, 64, 0, 960, 400));
    expect("live reads while drawing over the CLUT", "flush1 alone");
}

static void test_queue(void)
{
    jbi_policy pol;

    init(&pol, 3, 1, 0, 1, POOL);
    for (int i = 0; i < 4; ++i)
        submit(&pol, tile(32 * i, 0, 16, 16));
    expect("queue: full after 3", "queue queue queue flush3 queue");

    init(&pol, 0, 0, 0, 1, POOL);
    submit(&pol, tile(0, 0, 16, 16));
    submit(&pol, sprite(64, 0, 16, 16, 15, 64, 0, 0, 0));
    jbi_policy_load(&pol);
    jbi_policy_flush(&pol);
    jbi_policy_checkpoint_begin(&pol);
    expect("no queue: drawn at once", "draw draw");
}

static void test_checkpoint(void)
{
    jbi_policy pol;

    init(&pol, QUEUE, 1, 0, 1, POOL);
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 400));
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 401));
    jbi_policy_checkpoint_begin(&pol);
    expect("checkpoint: begin", "snap0,400:16@0 queue@0 snap0,401:256@16 queue@16 "
           "flush2 move16>0:256 save@0:256");
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 402));
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 402));
    jbi_policy_checkpoint_rollback(&pol);
    expect("checkpoint: rollback", "snap0,402:16@256 queue@256 queue@256 "
           "flush2 move256>0:16 restore@0:256");
    submit(&pol, sprite(512, 256, 16, 16, 8, 64, 0, 0, 401));
    expect("checkpoint: the cached palette is the saved one", "queue@0");
    jbi_policy_clear_cache(&pol);
    jbi_policy_checkpoint_begin(&pol);
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 402));
    jbi_policy_checkpoint_rollback(&pol);
    submit(&pol, sprite(512, 256, 16, 16, 4, 64, 0, 0, 402));
    expect("checkpoint: an empty cache is restored empty",
           "flush1 snap0,402:16@0 queue@0 flush1 snap0,402:16@0 queue@0");
}

int main(void)
{
    test_cache();
    test_empty();
    test_kept();
    test_hazards();
    test_fill();
    test_alone();
    test_stale();
    test_pool();
    test_draw_pool();
    test_wrap();
    test_queue();
    test_checkpoint();
    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("queue_policy: ok\n");
    return 0;
}
