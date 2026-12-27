/*
 * vk_backend: the Vulkan backend (src/vk/vk.h) created directly and driven
 * beside a software backend through the same backend operations, with
 * every result compared byte for byte: fills (wrapping in x and y, many
 * queued, more than a queue holds), loads (odd x and widths, wrapping,
 * rectangles sharing 32-bit words without sharing pixels, every mask
 * check and set combination, a long row-by-row load from a buffer the
 * caller reuses at once), copies (overlapping in every direction, at the
 * edges, words shared without pixels, disjoint ones, every mask
 * combination), stores, and 15- and 24-bit scanout (the default area,
 * display off, wrapping, the limits), then a long random mix. Also: the
 * thread counts it reports equal soft's; configure to 3x and back keeps
 * VRAM; untextured triangles are drawn as soft draws them (crowded
 * in one tile, more than a dispatch or the queue holds, over every tile,
 * clipped), the tiles they are counted in and the bins they are drawn in
 * hold every pixel they cover;
 * lines and untextured rectangles are drawn as soft draws them (mixed
 * with triangles and fills in one tile, more than a dispatch or the queue
 * holds, over every tile, at and beyond VRAM's edges, clipped, flat lines
 * dithered and rectangles never), and a line's tiles and bins are exactly
 * those it draws in (and every record kind's, at every scale, hold every
 * pixel it writes, bins of every side from 4 to 128 pixels); the change
 * from drawing at once to a queue keeps released draws, POKEs and queued
 * ones in order, dithering switched off for the
 * backend stays off for what was drawn then; textured triangles' CLUT
 * snapshots come in command order (kept across loads over their CLUT,
 * loaded by primitives that draw nothing, after a triangle over the CLUT,
 * grown from 16 to 256 entries, wrapping at x = 1024, read live with the
 * cache off), triangles that sample their own pixels are drawn as one
 * thread draws them, released draws with hazards between them are not
 * drawn together, palettes outlive their slots' reuse across batches in
 * flight (and a full pool), a snapshot waits for a held draw over its
 * CLUT past x = 1024, a queue begun after a full pool flushes where
 * 0.3.1's did, snapshots held in runs keep their order (wrapping, across
 * a pending load over their CLUT, cut by a draw over the next one, a
 * rollback with a run held, slots meeting a held one's, at 1x to 3x on one
 * thread and four), and perspective-correct triangles at their
 * extremes (depths, shapes, clipping, spans 1 to 64) are drawn as soft
 * draws them, and so are textured rectangles (every depth, flipped,
 * from u 256, windows, clipped, sampling their own pixels, released
 * ones with hazards between them), and scaled triangles at the 64-bit
 * route's gradient cutoff, spans filling an invocation's pixels and lines
 * at exact colour quotients and exact halves (test_scaled_routes);
 * perspective-correct segments, whose ends are each evaluated once, at
 * every place a segment can start or end in a group of eight pixels and
 * through clip windows, at 1x to 8x, with precise vertices and without
 * (test_persp_segments); each dispatch drawn by a pipeline with the
 * perspective-correct code where one of its records is perspective-
 * correct, and by one without it where none is, through every route to a
 * dispatch (released runs, queued chunks, serial and ALONE draws, bins
 * drawn apart, checkpoints, both passes, forced wide:
 * test_persp_pipelines), and only the perspective pass's dispatch of a
 * 2x chunk given the perspective pipeline;
 * checkpoints roll back to the VRAM and cached palette of their begin,
 * with work held at begin drawn and at rollback dropped, palettes
 * snapshotted, grown and replaced around begin, transfers, repeated
 * cycles, batches in flight and the pool rolled over inside one, and a
 * begin without memory or on a failed device fails cleanly, and a
 * rollback on one says it did not restore; nothing at 1x is counted as
 * not drawn; at 2x, 3x, 4x, 5x and 8x, on one thread and four,
 * both raw planes equal soft's after loads (odd x and widths, every mask
 * over blocks whose mask bits differ pixel by pixel, neighbours sharing
 * words, which at odd scales share scaled words too, rows one at a time),
 * copies (overlapping every way, masked, wrapping), fills, POKEs, stores
 * (averaged) and store_1x, 15- and 24-bit scanout, stale tiles (exact_1x
 * off: resolved before a 4-bit primitive's CLUT snapshot, by store_1x, a
 * 24-bit scanout, LOWRES_RESOLVE, VRAM_GET, set_exact_1x and configure,
 * carried by a copy), HIRES_REPLICATE, checkpoints (both planes and the
 * marks put back, then at another scale), and configure from scale to
 * scale; scanout at every scale from 1x to 8x, 15- and 24-bit, wrapping
 * at both edges, odd sizes, widescreen, one readback a frame, and in bands
 * where the readback buffer may not grow; at 8x a chunk's staging at its
 * worst (records on every bin, chunks full of them) and records
 * with many submissions' work drawn bins apart;
 * without memory for the scaled plane at 8x creation falls back to
 * 1x, configure keeps the old scale and picture, and a checkpoint is not
 * begun; the device really ran the work (submissions, dispatches
 * and the timeline's value); creation fails cleanly and says why (no
 * loader, no such device, every allocation failing in turn); with depth
 * export on, a change of scale refused (its device memory or pipelines
 * failing) keeps the old scale's depths, and a depth readback stays
 * within the work budget, as soft reads it.
 *
 *   test_vk_backend [--validation] [--expect-device NAME]
 *
 * --validation runs with Khronos' validation layer (synchronisation
 * validation included) and fails on any error it reports;
 * --expect-device fails unless the device's name contains NAME (ctest:
 * lavapipe's "llvmpipe"). Exit status 0 when everything matches.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/backend.h"
#include "core/config.h"
#include "core/context.h"
#include "core/prim.h"
#include "raster/policy.h"
#include "raster/setup.h"
#include "soft/soft.h"
#include "vk/vk.h"

static jbi_backend *soft, *vk;
static jbi_vk_options opt;
/* opt with the device that most of the tests' own backends share, whose
   pipelines are then made once (jbi_vk_shared_create). Not the main
   backends, creation's tests, those of failures in making a device or its
   pipelines or of a device's teardown, nor the first of each kind of
   dropped work: these have devices of their own. */
static jbi_vk_options shared_opt;
static long failures, checks, validation_errors, abandoned, not_begun, not_rolled_back;
static long lost_batches, lost_readbacks; /* which mark found a submission not run */
static int quiet_log;

static void on_log(void *user, const char *message)
{
    (void)user;
    if (strstr(message, "Vulkan validation error") != NULL)
        ++validation_errors;
    if (strstr(message, "could not be shown idle") != NULL)
        ++abandoned;
    if (strstr(message, "no checkpoint begun") != NULL)
        ++not_begun;
    if (strstr(message, "the checkpoint was not rolled back") != NULL)
        ++not_rolled_back;
    if (strstr(message, "a submission (it did not run") != NULL)
        ++lost_batches;
    if (strstr(message, "a readback (its submission did not run") != NULL)
        ++lost_readbacks;
    if (!quiet_log)
        printf("log: %s\n", message);
}

static void fail(const char *what)
{
    if (++failures <= 40)
        printf("FAIL %s\n", what);
}

/* ------------------------------------------------------------------------ */

static uint64_t rng = 0x6a09e667f3bcc909u;

static uint32_t next(void)
{
    uint64_t z = (rng += 0x9e3779b97f4a7c15u);

    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9u;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebu;
    return (uint32_t)((z ^ (z >> 31)) >> 16);
}

static int below(int n)
{
    return (int)(next() % (uint32_t)n);
}

static jbi_mask mask_of(int check, int set)
{
    jbi_mask m;

    m.check = check;
    m.set = set ? 0x8000 : 0;
    return m;
}

static jbi_mask random_mask(void)
{
    return mask_of(below(2), below(2));
}

/* ------------------------------------------------------------------------ */
/* The operations on both */

static void both_fill(int x, int y, int w, int h, uint16_t color)
{
    /* As jbi_fill hands a fill to a backend (src/core/gp0.c). */
    x &= 0x3f0;
    y &= 0x1ff;
    w = ((w & 0x3ff) + 15) & ~15;
    h &= 0x1ff;
    if (w == 0 || h == 0)
        return;
    soft->fill(soft, x, y, w, h, color);
    vk->fill(vk, x, y, w, h, color);
}

static void both_load(int x, int y, int w, int h, const uint16_t *src, jbi_mask m)
{
    soft->load(soft, x & 1023, y & 511, w, h, src, m);
    vk->load(vk, x & 1023, y & 511, w, h, src, m);
}

static void both_copy(int sx, int sy, int dx, int dy, int w, int h, jbi_mask m)
{
    soft->copy(soft, sx & 1023, sy & 511, dx & 1023, dy & 511, w, h, m);
    vk->copy(vk, sx & 1023, sy & 511, dx & 1023, dy & 511, w, h, m);
}

static uint16_t *buf_a, *buf_b, *pixels;

static void compare_store(int x, int y, int w, int h, const char *what)
{
    char msg[200];
    size_t n = (size_t)w * h;

    x &= 1023;
    y &= 511;
    soft->store(soft, x, y, w, h, buf_a);
    vk->store(vk, x, y, w, h, buf_b);
    ++checks;
    if (memcmp(buf_a, buf_b, n * 2) != 0) {
        size_t i = 0;

        while (buf_a[i] == buf_b[i])
            ++i;
        snprintf(msg, sizeof msg,
                 "%s: store %dx%d at (%d, %d) differs at pixel (%d, %d): soft %04x, vulkan %04x",
                 what, w, h, x, y, (x + (int)(i % (size_t)w)) & 1023,
                 (y + (int)(i / (size_t)w)) & 511, buf_a[i], buf_b[i]);
        fail(msg);
    }
}

/* Where the time goes on a slow device: a comparison more than 2 s after
   the one before says how long (main's parts sum them). */
static double seconds(void);
static double lap_at;

static void lap(const char *what)
{
    double now = seconds();

    if (lap_at > 0 && now - lap_at > 2)
        printf("vk_backend:   %.1f s up to \"%s\"\n", now - lap_at, what);
    lap_at = now;
}

static void compare_vram(const char *what)
{
    compare_store(0, 0, JBI_VRAM_W, JBI_VRAM_H, what);
    lap(what);
}

/* Frames up to 8x's (backend.h: at most w N x 3 by h N bytes), and as
   RGBA8 (scanout_rgba: w N x 4 by h N bytes). */
static uint8_t *frame_a, *frame_b, *rgba_a, *rgba_b;
enum { FRAME_BYTES = JBI_VRAM_W * JBI_VRAM_H * 2 * JBI_MAX_SCALE * JBI_MAX_SCALE };

/* A row as jbi_frame_rgba widens it (display.c; frame_widen checks it), a
   pixel at a time. */
static void widen_row(const uint8_t *src, uint8_t *dst, size_t n, unsigned opaque)
{
    for (size_t i = 0; i < n; ++i) {
        unsigned p = (unsigned)src[2 * i] | (unsigned)src[2 * i + 1] << 8;

        dst[4 * i] = (uint8_t)((p & 31) << 3 | (p & 31) >> 2);
        dst[4 * i + 1] = (uint8_t)(((p >> 5) & 31) << 3 | ((p >> 5) & 31) >> 2);
        dst[4 * i + 2] = (uint8_t)(((p >> 10) & 31) << 3 | ((p >> 10) & 31) >> 2);
        dst[4 * i + 3] = (uint8_t)(opaque | (p >> 15) * 255u);
    }
}

/* backend.h's jbi_widen_fn written out with widen_row. */
static void widen_each(void *user, const uint8_t *src, size_t src_pitch, uint8_t *dst,
                       size_t dst_pitch, size_t rows, size_t n, unsigned opaque)
{
    (void)user;
    for (size_t k = 0; k < rows; ++k)
        widen_row(src + k * src_pitch, dst + k * dst_pitch, n, opaque);
}

/*
 * The Vulkan backend's scanout_rgba against soft's scanout widened (as
 * jb_frame did before it: scanout, then jbi_frame_rgba), opaque and in the
 * mask mode, for a shown area; a 24-bit one it declines (0), as jb_frame
 * then scans out.
 */
static void compare_scanout_rgba(int x, int y, int w, int h, int rgb24, const char *what)
{
    char msg[200];
    int wa, ha, sa;

    if (vk->scanout_rgba == NULL) {
        fail("scanout_rgba: none on the Vulkan backend");
        return;
    }
    if (soft->scanout(soft, x, y, w, h, rgb24, 1, frame_a, &wa, &ha, &sa) != JBI_SCANOUT_BGR555) {
        int wb, hb;

        ++checks;
        if (vk->scanout_rgba(vk, x, y, w, h, rgb24, widen_each, NULL, 255u, rgba_b, &wb, &hb) != 0) {
            snprintf(msg, sizeof msg, "%s: scanout_rgba (%d, %d) %dx%d rgb24 %d: a 24-bit area "
                     "not declined", what, x, y, w, h, rgb24);
            fail(msg);
        }
        return;
    }
    for (unsigned opaque = 0; opaque <= 255u; opaque += 255u) {
        size_t n = (size_t)wa * ha;
        int wb = -1, hb = -1, r;

        widen_row(frame_a, rgba_a, n, opaque);
        memset(rgba_b, 0xa5, n * 4);
        r = vk->scanout_rgba(vk, x, y, w, h, rgb24, widen_each, NULL, opaque, rgba_b, &wb, &hb);
        ++checks;
        if (r != 1 || wb != wa || hb != ha) {
            snprintf(msg, sizeof msg, "%s: scanout_rgba (%d, %d) %dx%d rgb24 %d opaque %u: %d %dx%d, "
                     "want 1 %dx%d", what, x, y, w, h, rgb24, opaque, r, wb, hb, wa, ha);
            fail(msg);
        } else if (memcmp(rgba_a, rgba_b, n * 4) != 0) {
            snprintf(msg, sizeof msg, "%s: scanout_rgba (%d, %d) %dx%d rgb24 %d opaque %u: bytes "
                     "differ", what, x, y, w, h, rgb24, opaque);
            fail(msg);
        }
    }
}

static void compare_scanout(int x, int y, int w, int h, int rgb24, int enabled, const char *what)
{
    char msg[200];
    int wa, ha, sa, wb, hb, sb, fa, fb, n = 1;
    size_t bytes;

    if (soft->test->plane_size(soft, JBI_PLANE_SCALED, &wa, &ha))
        n = wa / JBI_VRAM_W;
    bytes = (size_t)JBI_VRAM_W * JBI_VRAM_H * 2 * n * n;
    memset(frame_a, 0x5a, bytes);
    memset(frame_b, 0xa5, bytes);
    fa = soft->scanout(soft, x, y, w, h, rgb24, enabled, frame_a, &wa, &ha, &sa);
    fb = vk->scanout(vk, x, y, w, h, rgb24, enabled, frame_b, &wb, &hb, &sb);
    ++checks;
    if (fa != fb || wa != wb || ha != hb || sa != sb) {
        snprintf(msg, sizeof msg,
                 "%s: scanout (%d, %d) %dx%d rgb24 %d enabled %d: soft %d %dx%d stride %d, "
                 "vulkan %d %dx%d stride %d",
                 what, x, y, w, h, rgb24, enabled, fa, wa, ha, sa, fb, wb, hb, sb);
        fail(msg);
        return;
    }
    if (memcmp(frame_a, frame_b, (size_t)sa * ha) != 0) {
        snprintf(msg, sizeof msg, "%s: scanout (%d, %d) %dx%d rgb24 %d enabled %d: bytes differ",
                 what, x, y, w, h, rgb24, enabled);
        fail(msg);
    }
}

/* Random pixels, mask bits included, over all of VRAM. */
static void scramble(void)
{
    for (int i = 0; i < JBI_VRAM_W * JBI_VRAM_H; ++i)
        pixels[i] = (uint16_t)next();
    both_load(0, 0, JBI_VRAM_W, JBI_VRAM_H, pixels, mask_of(0, 0));
}

static void random_pixels(int n)
{
    for (int i = 0; i < n; ++i)
        pixels[i] = (uint16_t)next();
}

/* ------------------------------------------------------------------------ */
/* The cases */

static void test_fills(void)
{
    scramble();
    /* A bin initialised from a fill must also store zero words.
       Include exact bin edges, a later overwriting fill, partially
       covered bins and a fill wrapping at both edges. */
    both_fill(32, 32, 96, 64, 0x8001);
    both_fill(48, 46, 32, 4, 0);
    both_fill(145, 31, 94, 66, 0);
    both_fill(991, 479, 64, 64, 0x801f);
    compare_vram("full and partial bins cleared before drawing");
    /* Wrapping at the right and bottom edges, both, the whole VRAM, and
       one pixel row. */
    both_fill(1008, 100, 48, 20, 0x001f);
    both_fill(64, 500, 32, 40, 0x03e0);
    both_fill(1000, 490, 64, 64, 0x7c00);
    both_fill(0, 0, 1024, 511, 0x1234);
    both_fill(992, 511, 1023, 1, 0x7fff);
    compare_vram("fills at the edges");
    /* Many overlapping fills in one queue, then more than a queue holds
       (8192): later ones must win. */
    for (int i = 0; i < 300; ++i)
        both_fill(below(1024), below(512), 1 + below(200), 1 + below(100), (uint16_t)next());
    compare_vram("300 queued fills");
    for (int i = 0; i < 9000; ++i)
        both_fill(below(1024), below(512), 1 + below(40), 1 + below(20), (uint16_t)next());
    compare_vram("9000 fills");
    /* Whole-VRAM fills, which bin into every tile. */
    for (int i = 0; i < 200; ++i)
        both_fill(below(1024), below(512), 1024, 511, (uint16_t)next());
    compare_vram("200 whole fills");
    /* The fill ignores the mask bit: the colour's own bit 15 is written. */
    both_fill(16, 16, 32, 32, 0x8001);
    compare_store(0, 0, 64, 64, "fill with bit 15");
}

static void test_loads(void)
{
    static const int xs[] = {0, 1, 2, 3, 511, 512, 1000, 1021, 1022, 1023};
    static const int ws[] = {1, 2, 3, 4, 5, 31, 32, 33, 1023, 1024};

    scramble();
    for (int check = 0; check < 2; ++check)
        for (int set = 0; set < 2; ++set)
            for (size_t a = 0; a < sizeof xs / sizeof xs[0]; ++a)
                for (size_t b = 0; b < sizeof ws / sizeof ws[0]; ++b) {
                    int y = below(512), h = 1 + below(4);

                    if (b % 3 == 0)
                        y = 509; /* wraps at the bottom */
                    random_pixels(ws[b] * h);
                    both_load(xs[a], y, ws[b], h, pixels, mask_of(check, set));
                }
    compare_vram("loads at odd x and widths, every mask");
    /* Neighbours in one word: pixel 2k + 1, then 2k, then a run ending
       inside the next word, each its own load. */
    for (int k = 0; k < 64; ++k) {
        jbi_mask m = random_mask();
        int x = 2 * below(512), y = below(512);

        random_pixels(8);
        both_load(x + 1, y, 1, 1, pixels, m);
        both_load(x, y, 1, 1, pixels + 1, m);
        both_load(x + 2, y, 3, 1, pixels + 2, m);
        both_load(x + 5, y, 2, 1, pixels + 5, m);
    }
    compare_vram("loads sharing words");
    /* The whole VRAM at odd x, wrapping everywhere. */
    random_pixels(JBI_VRAM_W * JBI_VRAM_H);
    both_load(777, 333, JBI_VRAM_W, JBI_VRAM_H, pixels, mask_of(1, 1));
    compare_vram("a whole-VRAM load at (777, 333) with check and set");
}

/* As GP0 loads (src/core/gp0.c, load_words): one row at a time from a
   buffer on the caller's stack, overwritten as soon as each call returns. */
static void test_row_loads(void)
{
    uint16_t row[JBI_VRAM_W];
    jbi_mask m = mask_of(0, 0);
    jbi_vk_stats before, after;
    char msg[160];

    scramble();
    jbi_vk_stats_get(jbi_vk_from(vk), &before);
    for (int pass = 0; pass < 3; ++pass) {
        int x = pass == 0 ? 3 : pass == 1 ? 1000 : 0;
        int w = pass == 0 ? 1021 : pass == 1 ? 77 : 1024;
        int y = pass == 0 ? 100 : pass == 1 ? 500 : 0;

        if (pass == 2)
            m = mask_of(1, 0);
        for (int j = 0; j < JBI_VRAM_H; ++j) {
            for (int i = 0; i < w; ++i)
                row[i] = (uint16_t)next();
            both_load(x, y + j, w, 1, row, m);
            memset(row, 0xee, sizeof row);
        }
    }
    compare_vram("512 rows loaded one at a time, three times");
    /* The rows of a transfer are drawn together, and nothing waited for
       the device per row: a dispatch or two per pass (more where a
       batch's staging filled up), and a submission per full staging and
       the store. */
    jbi_vk_stats_get(jbi_vk_from(vk), &after);
    if (after.dispatches - before.dispatches > 8 || after.submits - before.submits > 4) {
        snprintf(msg, sizeof msg, "1536 row loads took %llu dispatches and %llu submissions",
                 (unsigned long long)(after.dispatches - before.dispatches),
                 (unsigned long long)(after.submits - before.submits));
        fail(msg);
    }
    printf("row loads: 1536 rows in %llu dispatches, %llu submissions\n",
           (unsigned long long)(after.dispatches - before.dispatches),
           (unsigned long long)(after.submits - before.submits));
}

static void test_copies(void)
{
    static const int shifts[] = {-33, -2, -1, 0, 1, 2, 33};
    static const int sizes[][2] = {{1, 1}, {5, 3}, {16, 16}, {31, 7}, {64, 40}};
    const int n = (int)(sizeof shifts / sizeof shifts[0]);
    char what[96];

    scramble();
    /* Overlapping in every direction, odd and even, at random places and
       wrapping at the edges, every mask combination. */
    for (size_t z = 0; z < sizeof sizes / sizeof sizes[0]; ++z)
        for (int a = 0; a < n; ++a)
            for (int b = 0; b < n; ++b) {
                int w = sizes[z][0], h = sizes[z][1];
                int sx = (a + b) % 3 == 0 ? 1024 - w / 2 : below(1024);
                int sy = (a + b) % 4 == 0 ? 512 - h / 2 : below(512);

                both_copy(sx, sy, sx + shifts[a], sy + shifts[b], w, h, random_mask());
            }
    compare_vram("overlapping copies");
    for (int check = 0; check < 2; ++check)
        for (int set = 0; set < 2; ++set) {
            /* Every direction, with each mask combination. */
            for (int a = 0; a < n; ++a)
                for (int b = 0; b < n; ++b)
                    both_copy(300, 200, 300 + shifts[a], 200 + shifts[b], 50, 30,
                              mask_of(check, set));
            /* Sharing words, not pixels: 10..14 to 15..19. */
            both_copy(10, 40, 15, 40, 5, 9, mask_of(check, set));
            both_copy(15, 50, 10, 50, 5, 9, mask_of(check, set));
            /* Disjoint, as one dispatch. */
            both_copy(0, 0, 513, 257, 300, 200, mask_of(check, set));
            /* Whole rows and the whole VRAM onto itself, shifted. */
            both_copy(1, 3, 0, 0, 1024, 20, mask_of(check, set));
            both_copy(0, 0, 1, 1, 1024, 512, mask_of(check, set));
            snprintf(what, sizeof what, "copies with check %d, set %d", check, set);
            compare_vram(what);
        }
    /* Onto itself exactly. */
    both_copy(123, 45, 123, 45, 200, 100, mask_of(0, 1));
    compare_vram("a copy onto itself");
}

static void test_scanout(void)
{
    scramble();
    for (int rgb24 = 0; rgb24 < 2; ++rgb24) {
        compare_scanout(0, 0, 320, 240, rgb24, 1, "320x240");
        compare_scanout(1000, 500, 100, 30, rgb24, 1, "wrapping");
        compare_scanout(1023, 511, 640, 480, rgb24, 1, "wrapping from the last pixel");
        for (int w = 1; w <= 5; ++w) {
            compare_scanout(1023, 511, w, 2, rgb24, 1, "partial word across a wrap");
            compare_scanout(1022, 511, w, 2, rgb24, 1, "partial word from an even pixel");
        }
        compare_scanout(5, 7, 682, 512, rgb24, 1, "682x512");
        compare_scanout(3, 0, 2000, 600, rgb24, 1, "beyond the limits");
        compare_scanout(-7, -3, 256, 240, rgb24, 1, "negative position");
        compare_scanout(0, 0, 0, 0, rgb24, 1, "the default area");
        compare_scanout(100, 100, -1, 50, rgb24, 1, "the default area (w < 0)");
        compare_scanout(100, 100, 50, 0, rgb24, 1, "the default area (h 0)");
        compare_scanout(64, 64, 320, 240, rgb24, 0, "display off");
        compare_scanout(0, 0, 0, 0, rgb24, 0, "display off, default area");
    }
    for (int i = 0; i < 40; ++i)
        compare_scanout(below(1024), below(512), 1 + below(1100), 1 + below(600), below(2), 1,
                        "random");
}

static void test_mix(void)
{
    scramble();
    for (int i = 0; i < 600; ++i) {
        int op = below(10), w = 1 + below(below(2) ? 1024 : 40), h = 1 + below(below(2) ? 512 : 30);

        switch (op) {
        case 0:
        case 1:
        case 2:
            both_fill(below(1024), below(512), w, h, (uint16_t)next());
            break;
        case 3:
        case 4:
            if (w * h > 64 * 1024)
                h = 64 * 1024 / w;
            random_pixels(w * h);
            both_load(below(1024), below(512), w, h, pixels, random_mask());
            break;
        case 5:
        case 6:
        case 7: {
            int sx = below(1024), sy = below(512);

            both_copy(sx, sy, below(2) ? sx + below(9) - 4 : below(1024),
                      below(2) ? sy + below(9) - 4 : below(512), w, h, random_mask());
            break;
        }
        case 8:
            compare_store(below(1024), below(512), w, h, "random mix");
            break;
        default:
            compare_scanout(below(1024), below(512), w, h, below(2), below(8) != 0, "random mix");
            break;
        }
    }
    compare_vram("after the random mix");
}

/* What soft and Vulkan report for thread requests, and configure at 3x
   and back, VRAM kept (the scaled cases are test_scaled's). */
static void test_config(void)
{
    static const int requests[] = {-5, 0, 1, 2, 3, 16, 63, 64, 65, 1000};
    char msg[120];

    for (size_t i = 0; i < sizeof requests / sizeof requests[0]; ++i) {
        int t = requests[i], a = soft->set_threads(soft, t), b = vk->set_threads(vk, t);

        if (a != b || soft->threads(soft) != vk->threads(vk)) {
            snprintf(msg, sizeof msg, "set_threads(%d): soft %d, vulkan %d", t, a, b);
            fail(msg);
        }
        a = soft->configure(soft, 1, -1, t);
        b = vk->configure(vk, 1, -1, t);
        if (a != b || soft->threads(soft) != vk->threads(vk)) {
            snprintf(msg, sizeof msg, "configure(1, -1, %d): soft %d (%d threads), vulkan %d (%d)",
                     t, a, soft->threads(soft), b, vk->threads(vk));
            fail(msg);
        }
        ++checks;
    }
    soft->set_threads(soft, 1);
    scramble();
    if (vk->configure(vk, 3, -1, 1) != 3 || soft->configure(soft, 3, -1, 1) != 3)
        fail("configure at 3x");
    compare_vram("VRAM kept by configure at 3x");
    if (vk->configure(vk, 1, -1, 1) != 1 || soft->configure(soft, 1, -1, 1) != 1)
        fail("configure back at 1x");
    compare_vram("VRAM kept by configure back at 1x");
    vk->set_exact_1x(vk, 1);
    vk->set_exact_1x(vk, 0);
    vk->set_clut_cache(vk, 0);
    vk->set_clut_cache(vk, 1);
    vk->clear_cache(vk);
    soft->set_clut_cache(soft, 0);
    soft->set_clut_cache(soft, 1);
    compare_vram("VRAM kept by the cache switches");
    vk->flush(vk);
    soft->flush(soft);
    ++checks;
}

/* Untextured and textured triangles, a textured rectangle and a line are
   drawn as soft draws them, and nothing is counted as not drawn: every
   primitive is drawn at 1x. */
static void both_submit(const jbi_prim *p);

static void test_unsupported(void)
{
    jbi_vk *v = jbi_vk_from(vk);
    long before = jbi_vk_unsupported_draws(v);
    jbi_prim p;

    scramble();
    memset(&p, 0, sizeof p);
    p.kind = JBI_PRIM_TRI;
    p.clip_x1 = 1023;
    p.clip_y1 = 511;
    p.u.tri.v[1].x = 100;
    p.u.tri.v[2].y = 100;
    p.u.tri.qx[1] = 100 << 8;
    p.u.tri.qy[2] = 100 << 8;
    p.row0 = 0;
    p.row1 = 100;
    p.u.tri.v[0].r = 200;
    vk->submit(vk, &p);
    soft->submit(soft, &p);
    p.flags = JBI_F_TEXTURED;
    p.depth = 4;
    p.tex.and_x = p.tex.and_y = 0xff;
    p.tex.tpx = 512;
    p.tex.clut_x = 1020; /* wraps at x = 1024 */
    p.tex.clut_y = 300;
    both_submit(&p);
    p.tex.clut_x = 0;
    p.tex.clut_y = 301;
    both_submit(&p);
    p.flags = JBI_F_TEXTURED;
    p.kind = JBI_PRIM_RECT;
    p.u.rect.w = p.u.rect.h = 10;
    p.u.rect.x = p.u.rect.y = 20;
    p.row0 = 20;
    p.row1 = 29;
    both_submit(&p);
    p.kind = JBI_PRIM_LINE;
    p.flags = 0;
    p.u.line.v[0].x = 40;
    p.u.line.v[0].y = 40;
    p.u.line.v[1].x = 90;
    p.u.line.v[1].y = 60;
    p.u.line.qx[0] = 40 << 8;
    p.u.line.qy[0] = 40 << 8;
    p.u.line.qx[1] = 90 << 8;
    p.u.line.qy[1] = 60 << 8;
    p.row0 = 40;
    p.row1 = 60;
    both_submit(&p);
    vk->fill(vk, 0, 400, 16, 16, 0x7fff);
    soft->fill(soft, 0, 400, 16, 16, 0x7fff);
    vk->flush(vk);
    soft->flush(soft);
    compare_vram("every kind of primitive drawn");
    if (jbi_vk_unsupported_draws(v) != before)
        fail("primitives counted as not drawn");
    ++checks;
}

/* ------------------------------------------------------------------------ */
/* Untextured triangles: what the fuzz reaches rarely */

/* An untextured triangle as the decoder hands it over (src/core/gp0.c):
   integer positions, the sub-pixel ones the same, its rows in the clip
   window; drawing state random unless the caller changes it. */
static void tri_prim(jbi_prim *p, const int *v, int clip_x0, int clip_y0, int clip_x1,
                     int clip_y1)
{
    int y0 = v[1], y1 = v[1];

    memset(p, 0, sizeof *p);
    p->kind = JBI_PRIM_TRI;
    p->flags = (uint8_t)((below(2) ? JBI_F_GOURAUD : 0) | (below(2) ? JBI_F_SEMI : 0));
    p->semi_mode = (uint8_t)below(4);
    p->dither = (uint8_t)below(2);
    p->check_mask = (uint8_t)(below(4) == 0);
    p->set_mask = below(4) == 0 ? 0x8000 : 0;
    p->clip_x0 = (int16_t)clip_x0;
    p->clip_y0 = (int16_t)clip_y0;
    p->clip_x1 = (int16_t)clip_x1;
    p->clip_y1 = (int16_t)clip_y1;
    for (int i = 0; i < 3; ++i) {
        jbi_vertex *q = &p->u.tri.v[i];

        q->x = v[2 * i];
        q->y = v[2 * i + 1];
        q->r = below(256);
        q->g = below(256);
        q->b = below(256);
        p->u.tri.qx[i] = q->x * 256;
        p->u.tri.qy[i] = q->y * 256;
        y0 = q->y < y0 ? q->y : y0;
        y1 = q->y > y1 ? q->y : y1;
    }
    p->row0 = (int16_t)(y0 < clip_y0 ? clip_y0 : y0);
    p->row1 = (int16_t)(y1 > clip_y1 ? clip_y1 : y1);
}

static void both_submit(const jbi_prim *p)
{
    soft->submit(soft, p);
    vk->submit(vk, p);
}

/* n triangles with vertices in the w x h rectangle at (x, y). */
static void random_tris(int n, int x, int y, int w, int h)
{
    jbi_prim p;
    int v[6];

    for (int i = 0; i < n; ++i) {
        for (int k = 0; k < 3; ++k) {
            v[2 * k] = x + below(w);
            v[2 * k + 1] = y + below(h);
        }
        tri_prim(&p, v, 0, 0, 1023, 511);
        both_submit(&p);
    }
}

/*
 * A record's blocks (src/vk/draw.c, rec_blocks) against the pixels it
 * writes, found by brute force: its 1x tiles (jbi_vk_rec_tiles, which the
 * hazards count) and, with bins, its bins (jbi_vk_rec_bins) of every side
 * a jbi_vk_bins holds at its scale, 4 to 128 pixels of its plane (draw.c
 * draws 32), every pixel written lying in one of each. cover_start for a
 * record (rec of the pass at scale n: 1 the 1x pass), cover_row for each
 * run of pixels of a row it writes, cover_end to count the blocks marked
 * that hold none (and, exact, fail on any).
 */
enum { COVER_SHIFT_LO = 2, COVER_SHIFT_HI = 7, COVER_BINS = COVER_SHIFT_HI - COVER_SHIFT_LO + 1 };
static struct cover {
    int n, first, bins; /* the scale; the least shift held, if bins */
    const char *what;
    jbi_tiles tiles, tiles_seen;
    jbi_vk_bins bin[COVER_BINS], seen[COVER_BINS];
    long missed, pixels, marked, empty;
} cover;

/* An empty set, clearing only the rows marked. */
static void bins_reset(jbi_vk_bins *b, int n, int shift)
{
    for (int r = b->y0; r <= b->y1; ++r)
        memset(b->row[r], 0, sizeof b->row[r]);
    b->n = n;
    b->shift = shift;
    b->y0 = JBI_VK_BIN_ROWS;
    b->y1 = -1;
}

static void cover_start(const void *rec, int n, int bins, const char *what)
{
    int first = COVER_SHIFT_LO;

    while ((JBI_VRAM_W * n) >> first > JBI_VK_BIN_COLS ||
           (JBI_VRAM_H * n) >> first > JBI_VK_BIN_ROWS)
        ++first;
    cover.n = n;
    cover.first = first;
    cover.bins = bins;
    cover.what = what;
    memset(&cover.tiles, 0, sizeof cover.tiles);
    memset(&cover.tiles_seen, 0, sizeof cover.tiles_seen);
    jbi_vk_rec_tiles(rec, n, &cover.tiles);
    for (int s = first; bins && s <= COVER_SHIFT_HI; ++s) {
        bins_reset(&cover.bin[s - COVER_SHIFT_LO], n, s);
        bins_reset(&cover.seen[s - COVER_SHIFT_LO], n, s);
        jbi_vk_rec_bins(rec, &cover.bin[s - COVER_SHIFT_LO]);
    }
}

static void cover_miss(const char *grid, int x, int y)
{
    char msg[300];

    if (++cover.missed <= 10) {
        snprintf(msg, sizeof msg, "%dx: %s: pixel (%d, %d) written, its %s not marked", cover.n,
                 cover.what, x, y, grid);
        fail(msg);
    }
}

/* The pixels x0..x1 of row y of the record's plane, written. */
static void cover_row(int y, int x0, int x1)
{
    int n = cover.n, r = (y / n) >> JBI_TILE_SHIFT;

    if (x0 > x1)
        return;
    cover.pixels += x1 - x0 + 1;
    for (int c = (x0 / n) >> JBI_TILE_SHIFT; c <= (x1 / n) >> JBI_TILE_SHIFT; ++c) {
        cover.tiles_seen.row[r] |= 1u << c;
        if (!(cover.tiles.row[r] >> c & 1u))
            cover_miss("tile", c * n << JBI_TILE_SHIFT > x0 ? c * n << JBI_TILE_SHIFT : x0, y);
    }
    for (int s = cover.first; cover.bins && s <= COVER_SHIFT_HI; ++s) {
        jbi_vk_bins *b = &cover.bin[s - COVER_SHIFT_LO], *seen = &cover.seen[s - COVER_SHIFT_LO];
        int br = y >> s;

        seen->y0 = br < seen->y0 ? br : seen->y0;
        seen->y1 = br > seen->y1 ? br : seen->y1;
        for (int c = x0 >> s; c <= x1 >> s; ++c) {
            seen->row[br][c >> 5] |= 1u << (c & 31);
            if (!(b->row[br][c >> 5] >> (c & 31) & 1u)) {
                char grid[40];

                snprintf(grid, sizeof grid, "bin of %d", 1 << s);
                cover_miss(grid, c << s > x0 ? c << s : x0, y);
            }
        }
    }
}

/* The blocks marked that hold no pixel written, counted; with exact,
   each a failure. */
static void cover_end(int exact)
{
    long extra = 0, marked = 0;
    char msg[300];

    for (int r = 0; r < JBI_TILE_ROWS; ++r) {
        marked += jbi_popcount32(cover.tiles.row[r]);
        extra += jbi_popcount32(cover.tiles.row[r] & ~cover.tiles_seen.row[r]);
    }
    for (int s = cover.first; cover.bins && s <= COVER_SHIFT_HI; ++s) {
        const jbi_vk_bins *b = &cover.bin[s - COVER_SHIFT_LO];
        const jbi_vk_bins *seen = &cover.seen[s - COVER_SHIFT_LO];

        for (int r = b->y0; r <= b->y1; ++r)
            for (int w = 0; w < JBI_VK_BIN_WORDS; ++w) {
                marked += jbi_popcount32(b->row[r][w]);
                extra += jbi_popcount32(b->row[r][w] & ~seen->row[r][w]);
            }
    }
    cover.marked += marked;
    cover.empty += extra;
    if (exact && extra > 0 && ++cover.missed <= 10) {
        snprintf(msg, sizeof msg, "%dx: %s: %ld blocks marked hold no pixel drawn", cover.n,
                 cover.what, extra);
        fail(msg);
    }
}

/* The totals, cleared. */
static void cover_totals(long *missed, long *drawn, long *marked, long *empty)
{
    *missed = cover.missed;
    *drawn = cover.pixels;
    *marked = cover.marked;
    *empty = cover.empty;
    cover.missed = cover.pixels = cover.marked = cover.empty = 0;
}

/* The first column at or right of the edge a-b on row y (setup.h's
   rule, written out again here). */
static int edge_col(int ax, int ay, int bx, int by, int y)
{
    long long n = (long long)ax * (by - ay) + (long long)(y - ay) * (bx - ax), d = by - ay;
    long long q = n / d;

    return (int)(q * d < n ? q + 1 : q); /* ceil, d > 0 */
}

/*
 * The tiles a triangle is counted in and the bins it is drawn in hold
 * every pixel it covers: for many random triangles (small, large, huge,
 * thin, clipped by random windows, beyond VRAM's edges), each row's span
 * by setup.h's rule, in the record's bounds, lies in tiles
 * jbi_vk_rec_tiles marked, and for every eighth in bins jbi_vk_rec_bins
 * marked of every side from 4 to 128. CPU only.
 */
static void test_bins(void)
{
    static const int spreads[] = {4, 40, 300, 1100};
    long tris = 0, rows = 0, missed, drawn, marked, empty;
    char what[160];

    for (int i = 0; i < 200000; ++i) {
        int sp = spreads[below(4)], cx = below(1400) - 200, cy = below(800) - 150, v[6];
        int x0 = below(1024), y0 = below(512), x1, y1;
        jbi_tri_rec r;
        jbi_pass ps;
        jbi_prim p;

        for (int k = 0; k < 3; ++k) {
            v[2 * k] = cx + below(2 * sp + 1) - sp;
            v[2 * k + 1] = cy + below(sp + 1) - sp / 2;
        }
        if (below(2)) {
            x0 = y0 = 0;
            x1 = 1023;
            y1 = 511;
        } else {
            x1 = x0 + below(1024 - x0);
            y1 = y0 + below(512 - y0);
        }
        tri_prim(&p, v, x0, y0, x1, y1);
        memset(&ps, 0, sizeof ps);
        ps.scale = 1;
        ps.dither = 1;
        if (!jbi_rec_tri(&r, &p, &ps))
            continue;
        ++tris;
        snprintf(what, sizeof what, "triangle (%d, %d) (%d, %d) (%d, %d) in (%d, %d)-(%d, %d)",
                 v[0], v[1], v[2], v[3], v[4], v[5], x0, y0, x1, y1);
        cover_start(&r, 1, i % 8 == 0, what);
        for (int y = r.d.y0; y <= r.d.y1; ++y) {
            int xl = edge_col(r.tx, r.ty, r.bx, r.by, y);
            int xr = y < r.my ? edge_col(r.tx, r.ty, r.mx, r.my, y)
                              : edge_col(r.mx, r.my, r.bx, r.by, y);

            if (r.cross < 0) {
                int tmp = xl;
                xl = xr;
                xr = tmp;
            }
            xl = xl < r.d.x0 ? r.d.x0 : xl;
            xr = xr > r.d.x1 + 1 ? r.d.x1 + 1 : xr;
            ++rows;
            cover_row(y, xl, xr - 1);
        }
        cover_end(0);
    }
    cover_totals(&missed, &drawn, &marked, &empty);
    printf("bins: %ld triangles, %ld rows, %ld pixels, every one in its tiles and bins; %ld of "
           "%ld blocks marked hold none\n",
           tris, rows, drawn, empty, marked);
    checks += 1;
    if (missed > 0 || tris < 10000)
        fail("triangles' bins");
}

/* Dispatches the Vulkan backend has made. */
/* What has run, from the backend's counters. */
static jbi_vk_stats stats_now(void)
{
    jbi_vk_stats st;

    memset(&st, 0, sizeof st);
    if (jbi_vk_from(vk) != NULL)
        jbi_vk_stats_get(jbi_vk_from(vk), &st);
    return st;
}

static uint64_t dispatches(void)
{
    jbi_vk_stats st;

    if (jbi_vk_from(vk) == NULL)
        return 0;
    jbi_vk_stats_get(jbi_vk_from(vk), &st);
    return st.dispatches;
}

/*
 * Each for one thread (no queue: every triangle a DRAW, released at once)
 * and for four (queued until the policy flushes), compared with soft
 * after a flush:
 *   - 3000 small triangles in one tile, semi-transparent, masked and
 *     dithered at random, which only the right order of each tile's list
 *     draws alike (the average of mode 0 depends on it);
 *   - 9000 of about 70 x 70 pixels over all of VRAM: more records than
 *     one dispatch's staging holds (JBI_VK_CHUNK), and with four threads
 *     more than the policy's queue (8192), which flushes;
 *   - triangles over every tile, clipped at every edge of VRAM, beyond it
 *     (vertices at -1024 and 2047 are too far apart to draw, at -1000 they
 *     are clipped), in an empty clip window and in a one-pixel one.
 * And one thread's 3000 DRAWs take a few dispatches, not one each.
 */
static void test_triangles(void)
{
    static const int whole[][6] = {
        {0, 0, 1023, 0, 0, 511},       {1023, 0, 1023, 511, 0, 511},
        {-1000, -400, 23, -400, -1000, 111}, {1000, 500, 1023, 0, 0, 511},
        {-1024, 0, 2047, 0, 0, 511},   {512, -300, 1023, 211, 0, 211},
    };
    char msg[160];

    for (int threads = 1; threads <= 4; threads += 3) {
        uint64_t before;

        if (vk->set_threads(vk, threads) != threads ||
            soft->set_threads(soft, threads) != threads) {
            printf("triangles: %d threads skipped, this build runs one\n", threads);
            continue;
        }
        scramble();
        before = dispatches();
        random_tris(3000, 64, 64, 32, 32);
        vk->flush(vk);
        soft->flush(soft);
        compare_vram(threads == 1 ? "3000 triangles in one tile, one thread"
                                  : "3000 triangles in one tile, queued");
        if (threads == 1 && dispatches() - before > 8) {
            snprintf(msg, sizeof msg, "3000 triangles drawn at once took %llu dispatches",
                     (unsigned long long)(dispatches() - before));
            fail(msg);
        }
        before = dispatches();
        for (int i = 0; i < 9000; ++i)
            random_tris(1, below(1024 - 70), below(512 - 70), 70, 70);
        vk->flush(vk);
        soft->flush(soft);
        compare_vram(threads == 1 ? "9000 triangles over VRAM, one thread"
                                  : "9000 triangles over VRAM, queued");
        printf("triangles: %d thread%s, 9000 over VRAM in %llu dispatches\n", threads,
               threads == 1 ? "" : "s", (unsigned long long)(dispatches() - before));
        if (dispatches() - before < 3) {
            snprintf(msg, sizeof msg, "9000 triangles in %llu dispatches: not split",
                     (unsigned long long)(dispatches() - before));
            fail(msg);
        }
        for (int i = 0; i < (int)(sizeof whole / sizeof whole[0]); ++i) {
            jbi_prim p;

            tri_prim(&p, whole[i], 0, 0, 1023, 511);
            both_submit(&p);
            tri_prim(&p, whole[i], 600, 300, 599, 300); /* empty */
            both_submit(&p);
            tri_prim(&p, whole[i], 300, 200, 300, 200); /* one pixel */
            both_submit(&p);
            tri_prim(&p, whole[i], 33, 31, 990, 480);
            both_submit(&p);
        }
        vk->flush(vk);
        soft->flush(soft);
        compare_vram("triangles over every tile and clipped");
        checks += 3;
    }
    vk->set_threads(vk, 1);
    soft->set_threads(soft, 1);
}

/* Both backends' raw 1x planes (backend.h, read_raw: the released work,
   nothing queued) compared, and on the Vulkan one pixel (x, y), if want
   is not -1, checked. */
static void compare_raw(int x, int y, int want, const char *what)
{
    char msg[200];

    soft->test->read_raw(soft, JBI_PLANE_1X, 0, 0, JBI_VRAM_W, JBI_VRAM_H, buf_a);
    vk->test->read_raw(vk, JBI_PLANE_1X, 0, 0, JBI_VRAM_W, JBI_VRAM_H, buf_b);
    ++checks;
    if (memcmp(buf_a, buf_b, (size_t)JBI_VRAM_W * JBI_VRAM_H * 2) != 0) {
        size_t i = 0;

        while (buf_a[i] == buf_b[i])
            ++i;
        snprintf(msg, sizeof msg, "%s: raw 1x plane differs at (%d, %d): soft %04x, vulkan %04x",
                 what, (int)(i % JBI_VRAM_W), (int)(i / JBI_VRAM_W), buf_a[i], buf_b[i]);
        fail(msg);
    } else if (want >= 0 && buf_b[(size_t)y * JBI_VRAM_W + x] != want) {
        snprintf(msg, sizeof msg, "%s: (%d, %d) is %04x on both, want %04x", what, x, y,
                 buf_b[(size_t)y * JBI_VRAM_W + x], want);
        fail(msg);
    }
}

/* An opaque flat triangle (0, 0) (n, 0) (0, n) moved by (dx, dy), of one
   colour, on both. */
static void both_flat_tri(int dx, int dy, int n, int r, int g, int b, int flags, int dither)
{
    int v[6] = {dx, dy, dx + n, dy, dx, dy + n};
    jbi_prim p;

    tri_prim(&p, v, 0, 0, 1023, 511);
    p.flags = (uint8_t)flags;
    p.dither = (uint8_t)dither;
    p.check_mask = 0;
    p.set_mask = 0;
    for (int i = 0; i < 3; ++i) {
        p.u.tri.v[i].r = r;
        p.u.tri.v[i].g = g;
        p.u.tri.v[i].b = b;
    }
    both_submit(&p);
}

/*
 * From drawing at once to a queue. On one thread triangle A is a DRAW,
 * released at once and (on Vulkan) kept to share a dispatch; then four
 * threads, and triangle B over it is queued. The raw plane must show A
 * and not B: the first QUEUE after the change draws the released A, and
 * does not release B with it. A POKE over both then lands after A and
 * before B, and after the flush B is drawn over it.
 */
static void test_release_to_queue(void)
{
    uint16_t poke[16 * 16];

    if (soft->set_threads(soft, 1) != 1 || vk->set_threads(vk, 1) != 1)
        return;
    both_fill(0, 0, 128, 64, 0x0000);
    vk->flush(vk);
    soft->flush(soft);
    both_flat_tri(0, 0, 60, 248, 0, 0, 0, 0); /* A: red, 0x001f */
    if (soft->set_threads(soft, 4) != 4 || vk->set_threads(vk, 4) != 4) {
        printf("release to queue: skipped, this build runs one thread\n");
        return;
    }
    both_flat_tri(10, 0, 60, 0, 248, 0, 0, 0); /* B: green, 0x03e0, queued */
    compare_raw(20, 5, 0x001f, "a released draw, then a queued one over it");
    for (int i = 0; i < 16 * 16; ++i)
        poke[i] = 0x7c00; /* blue */
    soft->test->write_raw(soft, JBI_PLANE_1X, 16, 0, 16, 16, poke);
    vk->test->write_raw(vk, JBI_PLANE_1X, 16, 0, 16, 16, poke);
    compare_raw(20, 5, 0x7c00, "a POKE after the released draw, before the queued one");
    compare_raw(5, 5, 0x001f, "the released draw beside the POKE");
    vk->flush(vk);
    soft->flush(soft);
    compare_raw(20, 5, 0x03e0, "the queued draw over the POKE after the flush");
    compare_vram("released, queued and poked");
    vk->set_threads(vk, 1);
    soft->set_threads(soft, 1);
}

/*
 * Dithering switched off for the backend (configure's dither 0) keeps an
 * equal-colour Gouraud triangle with its own dither bit undithered: red 8
 * is 0x0001 at (16, 0), where the matrix's -4 would make it 0x0000. Its
 * record is made when it comes, so dithering switched on afterwards (with
 * it still released on one thread, or after its queue's flush on four)
 * does not change it, and a second triangle then dithers.
 */
static void test_dither_switch(void)
{
    for (int threads = 1; threads <= 4; threads += 3) {
        char what[120];

        soft->configure(soft, 1, 0, threads);
        vk->configure(vk, 1, 0, threads);
        if (soft->threads(soft) != threads || vk->threads(vk) != threads)
            continue;
        both_fill(0, 0, 64, 128, 0x0000);
        both_flat_tri(0, 0, 40, 8, 8, 8, JBI_F_GOURAUD, 1);
        soft->configure(soft, 1, -1, threads);
        vk->configure(vk, 1, -1, threads);
        both_flat_tri(0, 64, 40, 8, 8, 8, JBI_F_GOURAUD, 1);
        snprintf(what, sizeof what, "%d thread%s: drawn with dithering off", threads,
                 threads == 1 ? "" : "s");
        compare_raw(16, 0, 0x0421, what);
        vk->flush(vk);
        soft->flush(soft);
        snprintf(what, sizeof what, "%d thread%s: drawn with dithering back on", threads,
                 threads == 1 ? "" : "s");
        compare_raw(16, 64, 0x0000, what);
        compare_raw(17, 64, 0x0421, what); /* matrix 0: a pixel the -4 leaves alone */
    }
    soft->configure(soft, 1, -1, 1);
    vk->configure(vk, 1, -1, 1);
}

/* ------------------------------------------------------------------------ */
/* Lines and untextured rectangles: what the fuzz reaches rarely */

/* A line from (x0, y0) to (x1, y1) as the decoder hands it over
   (src/core/gp0.c, submit_line): the sub-pixel positions the integer
   ones, its rows (one more each way) in the clip window; drawing state
   random. */
static void line_prim(jbi_prim *p, int x0, int y0, int x1, int y1, int clip_x0, int clip_y0,
                      int clip_x1, int clip_y1)
{
    int r0 = (y0 < y1 ? y0 : y1) - 1, r1 = (y0 > y1 ? y0 : y1) + 1;

    memset(p, 0, sizeof *p);
    p->kind = JBI_PRIM_LINE;
    p->flags = (uint8_t)((below(2) ? JBI_F_GOURAUD : 0) | (below(2) ? JBI_F_SEMI : 0));
    p->semi_mode = (uint8_t)below(4);
    p->dither = (uint8_t)below(2);
    p->check_mask = (uint8_t)(below(4) == 0);
    p->set_mask = below(4) == 0 ? 0x8000 : 0;
    p->clip_x0 = (int16_t)clip_x0;
    p->clip_y0 = (int16_t)clip_y0;
    p->clip_x1 = (int16_t)clip_x1;
    p->clip_y1 = (int16_t)clip_y1;
    p->u.line.v[0].x = x0;
    p->u.line.v[0].y = y0;
    p->u.line.v[1].x = x1;
    p->u.line.v[1].y = y1;
    for (int i = 0; i < 2; ++i) {
        jbi_vertex *q = &p->u.line.v[i];

        q->r = below(256);
        q->g = below(256);
        q->b = below(256);
        p->u.line.qx[i] = q->x * 256;
        p->u.line.qy[i] = q->y * 256;
    }
    p->row0 = (int16_t)(r0 < clip_y0 ? clip_y0 : r0);
    p->row1 = (int16_t)(r1 > clip_y1 ? clip_y1 : r1);
}

/* An untextured rectangle at (x, y), w x h, as the decoder hands it over
   (gp0.c, draw_rect); drawing state random. */
static void rect_prim(jbi_prim *p, int x, int y, int w, int h, int clip_x0, int clip_y0,
                      int clip_x1, int clip_y1)
{
    int r0 = y, r1 = y + h - 1;

    memset(p, 0, sizeof *p);
    p->kind = JBI_PRIM_RECT;
    p->flags = (uint8_t)(below(2) ? JBI_F_SEMI : 0);
    p->semi_mode = (uint8_t)below(4);
    p->dither = (uint8_t)below(2); /* never dithered all the same */
    p->check_mask = (uint8_t)(below(4) == 0);
    p->set_mask = below(4) == 0 ? 0x8000 : 0;
    p->flip_x = (uint8_t)below(2);
    p->flip_y = (uint8_t)below(2);
    p->clip_x0 = (int16_t)clip_x0;
    p->clip_y0 = (int16_t)clip_y0;
    p->clip_x1 = (int16_t)clip_x1;
    p->clip_y1 = (int16_t)clip_y1;
    p->u.rect.x = x;
    p->u.rect.y = y;
    p->u.rect.w = w;
    p->u.rect.h = h;
    p->u.rect.r = below(256);
    p->u.rect.g = below(256);
    p->u.rect.b = below(256);
    p->row0 = (int16_t)(r0 < clip_y0 ? clip_y0 : r0);
    p->row1 = (int16_t)(r1 > clip_y1 ? clip_y1 : r1);
}

/* floor((2 num + steps - (half_up ? 0 : 1)) / (2 steps)), steps > 0:
   setup.h's rounding of a line's minor offset, written out again. */
static int minor_of(int num, int steps, int half_up)
{
    long long n = 2LL * num + steps - (half_up ? 0 : 1), d = 2LL * steps;
    long long q = n / d;

    return (int)(q * d > n ? q - 1 : q);
}

/* A random line's end points: short, long, horizontal, vertical,
   diagonal, one pixel, steep or shallow, or anywhere beyond VRAM. */
static void random_line_ends(int *v)
{
    int shape = below(8), cx = below(1400) - 200, cy = below(800) - 150, d = below(1200) - 600;

    v[0] = cx;
    v[1] = cy;
    switch (shape) {
    case 0: v[2] = cx + d; v[3] = cy; break;           /* horizontal */
    case 1: v[2] = cx; v[3] = cy + d / 2; break;       /* vertical */
    case 2: v[2] = cx + d / 2; v[3] = cy + (below(2) ? d / 2 : -d / 2); break; /* diagonal */
    case 3: v[2] = cx + below(3) - 1; v[3] = cy + below(3) - 1; break; /* a pixel or two */
    case 4: v[2] = cx + d; v[3] = cy + below(9) - 4; break;  /* shallow */
    case 5: v[2] = cx + below(9) - 4; v[3] = cy + d / 2; break; /* steep */
    case 6: v[2] = below(1400) - 200; v[3] = below(800) - 150; break; /* long */
    default: v[2] = cx + below(81) - 40; v[3] = cy + below(81) - 40; break; /* short */
    }
}

/*
 * The tiles a line is counted in and the bins it is drawn in are exactly
 * those holding a pixel it draws: for many random lines (every shape
 * above, clipped by random windows, beyond VRAM's edges, too long to
 * draw), each step's pixel by setup.h's rule (written out again here),
 * where it is in the record's bounds, lies in a tile jbi_vk_rec_tiles
 * marked and (every fourth line) a bin jbi_vk_rec_bins marked of every
 * side from 4 to 128, and every tile and bin marked holds one. CPU only.
 */
static void test_line_bins(void)
{
    long lines = 0, missed, drawn, marked, empty;
    char what[160];

    for (int i = 0; i < 200000; ++i) {
        int v[4], x0 = below(1024), y0 = below(512), x1, y1;
        jbi_line_rec r;
        jbi_pass ps;
        jbi_prim p;

        random_line_ends(v);
        if (below(2)) {
            x0 = y0 = 0;
            x1 = 1023;
            y1 = 511;
        } else {
            x1 = x0 + below(1024 - x0);
            y1 = y0 + below(512 - y0);
        }
        line_prim(&p, v[0], v[1], v[2], v[3], x0, y0, x1, y1);
        memset(&ps, 0, sizeof ps);
        ps.scale = 1;
        ps.dither = 1;
        if (!jbi_rec_line(&r, &p, &ps))
            continue;
        ++lines;
        snprintf(what, sizeof what, "line (%d, %d) (%d, %d) in (%d, %d)-(%d, %d)", v[0], v[1],
                 v[2], v[3], x0, y0, x1, y1);
        cover_start(&r, 1, i % 4 == 0, what);
        for (int k = 0; k <= r.steps; ++k) {
            int px, py;

            if (r.steps == 0) {
                px = r.ax;
                py = r.ay;
            } else if (r.x_major) {
                px = r.ax + r.sgn * k;
                py = r.ay + minor_of(k * r.dy, r.steps, 1);
            } else {
                py = r.ay + r.sgn * k;
                px = r.ax + minor_of(k * r.dx, r.steps, 0);
            }
            if (px < r.d.x0 || px > r.d.x1 || py < r.d.y0 || py > r.d.y1)
                continue;
            cover_row(py, px, px);
        }
        cover_end(1);
    }
    cover_totals(&missed, &drawn, &marked, &empty);
    printf("line bins: %ld lines, %ld pixels, exactly the tiles and bins drawn marked\n", lines,
           drawn);
    checks += 1;
    if (missed > 0 || empty > 0 || lines < 50000)
        fail("lines' bins");
}

/* One random primitive of the mix in the w x h rectangle at (x, y):
   a line, an untextured rectangle, a triangle or (now and then) a fill. */
static void random_mixed(int x, int y, int w, int h)
{
    int kind = below(16), v[6];
    jbi_prim p;

    for (int k = 0; k < 3; ++k) {
        v[2 * k] = x + below(w);
        v[2 * k + 1] = y + below(h);
    }
    if (kind < 6) {
        line_prim(&p, v[0], v[1], v[2], v[3], 0, 0, 1023, 511);
    } else if (kind < 11) {
        static const int sizes[] = {1, 8, 16};
        int fixed = below(4), rw = fixed < 3 ? sizes[fixed] : 1 + below(w);
        int rh = fixed < 3 ? sizes[fixed] : 1 + below(h);

        rect_prim(&p, v[0], v[1], rw, rh, 0, 0, 1023, 511);
    } else if (kind < 15) {
        tri_prim(&p, v, 0, 0, 1023, 511);
    } else {
        both_fill(v[0], v[1], 16 + below(32), 1 + below(32), (uint16_t)next());
        return;
    }
    both_submit(&p);
}

/*
 * Each for one thread (every primitive a DRAW, released at once) and for
 * four (queued until the policy flushes), against soft after a flush:
 *   - 3000 lines, rectangles, triangles and fills mixed in one tile,
 *     semi-transparent, masked and dithered at random, which only the
 *     right order of each tile's list draws alike;
 *   - 9000 long lines and large rectangles over all of VRAM: more records
 *     than one dispatch's staging holds and, queued, more than the
 *     policy's queue (8192), which flushes;
 *   - lines over every tile and along its edges, corner to corner, too
 *     long to draw (1024 across), beyond VRAM and clipped there, in an
 *     empty clip window and a one-pixel one; rectangles of all of VRAM
 *     (1023 by 511, the largest a command gives), at and past its right
 *     and bottom edges (clipped, never wrapped), beyond its top-left,
 *     empty ones, and in empty and one-pixel windows.
 */
static void test_lines_rects(void)
{
    static const int lines[][4] = {
        {0, 0, 1023, 0},     {0, 511, 1023, 511}, {0, 0, 0, 511},     {1023, 0, 1023, 511},
        {0, 0, 1023, 511},   {1023, 0, 0, 511},   {0, 0, 511, 511},   {1023, 511, 512, 0},
        {-1, 0, 1023, 0},    {0, -1, 0, 511},     {-500, -100, 500, 400},
        {1500, 600, 600, 100}, {-1024, 3, 0, 3},  {2047, 511, 1024, 0}, {5, 5, 5, 5},
        {1023, 511, 1023, 511}, {0, 0, 0, 0},     {100, 200, 101, 201},
    };
    static const int rects[][4] = {
        {0, 0, 1023, 511},   {1, 1, 1023, 511},  {1000, 500, 100, 100}, {1020, 300, 16, 16},
        {-10, -10, 26, 26},  {-1024, -1024, 1023, 511}, {512, 256, 0, 10}, {512, 256, 10, 0},
        {1023, 511, 1, 1},   {0, 0, 1, 1},       {300, 200, 8, 8},
    };

    for (int threads = 1; threads <= 4; threads += 3) {
        uint64_t before;

        if (vk->set_threads(vk, threads) != threads ||
            soft->set_threads(soft, threads) != threads) {
            printf("lines and rectangles: %d threads skipped, this build runs one\n", threads);
            continue;
        }
        scramble();
        for (int i = 0; i < 3000; ++i)
            random_mixed(64, 64, 32, 32);
        vk->flush(vk);
        soft->flush(soft);
        compare_vram(threads == 1 ? "3000 mixed in one tile, one thread"
                                  : "3000 mixed in one tile, queued");
        before = dispatches();
        for (int i = 0; i < 9000; ++i) {
            jbi_prim p;
            int v[4];

            if (below(2)) {
                v[0] = below(1024);
                v[1] = below(512);
                v[2] = below(1024);
                v[3] = below(512);
                line_prim(&p, v[0], v[1], v[2], v[3], 0, 0, 1023, 511);
            } else {
                v[0] = below(1024);
                v[1] = below(512);
                v[2] = 1 + below(300);
                v[3] = 1 + below(200);
                rect_prim(&p, v[0], v[1], v[2], v[3], 0, 0, 1023, 511);
            }
            both_submit(&p);
        }
        vk->flush(vk);
        soft->flush(soft);
        compare_vram(threads == 1 ? "9000 long lines and large rectangles, one thread"
                                  : "9000 long lines and large rectangles, queued");
        printf("lines and rectangles: %d thread%s, 9000 over VRAM in %llu dispatches\n",
               threads, threads == 1 ? "" : "s", (unsigned long long)(dispatches() - before));
        if (dispatches() - before < 2)
            fail("9000 lines and rectangles in one dispatch: not split");
        for (int i = 0; i < (int)(sizeof lines / sizeof lines[0]); ++i) {
            const int *l = lines[i];
            jbi_prim p;

            line_prim(&p, l[0], l[1], l[2], l[3], 0, 0, 1023, 511);
            both_submit(&p);
            line_prim(&p, l[2], l[3], l[0], l[1], 0, 0, 1023, 511); /* reversed */
            both_submit(&p);
            line_prim(&p, l[0], l[1], l[2], l[3], 600, 300, 599, 300); /* empty */
            both_submit(&p);
            line_prim(&p, l[0], l[1], l[2], l[3], 0, 0, 0, 0); /* one pixel */
            both_submit(&p);
            line_prim(&p, l[0], l[1], l[2], l[3], 33, 31, 990, 480);
            both_submit(&p);
        }
        /* before the rectangles of all of VRAM cover them */
        vk->flush(vk);
        soft->flush(soft);
        compare_vram("lines over every tile and clipped");
        for (int i = 0; i < (int)(sizeof rects / sizeof rects[0]); ++i) {
            const int *r = rects[i];
            jbi_prim p;

            rect_prim(&p, r[0], r[1], r[2], r[3], 0, 0, 1023, 511);
            both_submit(&p);
            rect_prim(&p, r[0], r[1], r[2], r[3], 600, 300, 599, 300); /* empty */
            both_submit(&p);
            rect_prim(&p, r[0], r[1], r[2], r[3], 1023, 511, 1023, 511); /* one pixel */
            both_submit(&p);
            rect_prim(&p, r[0], r[1], r[2], r[3], 33, 31, 990, 480);
            both_submit(&p);
        }
        vk->flush(vk);
        soft->flush(soft);
        compare_vram("rectangles over every tile and clipped");
        checks += 4;
    }
    vk->set_threads(vk, 1);
    soft->set_threads(soft, 1);
}

/*
 * The policy's queue flushes at its capacity (JBI_VK_QUEUE_MAX, 8192, as
 * soft's), not one primitive later, which only a raw read without an
 * explicit flush shows: on four threads, 8191 one-pixel lines of red 8
 * (0x0001), each on a pixel of its own, are all still queued (the raw
 * planes 0x0000 there), and the 8192nd makes the policy flush, so the raw
 * planes show the first and the last at 0x0001.
 */
static void test_queue_capacity(void)
{
    jbi_prim p;

    if (soft->set_threads(soft, 4) != 4 || vk->set_threads(vk, 4) != 4) {
        printf("queue capacity: skipped, this build runs one thread\n");
        vk->set_threads(vk, 1);
        soft->set_threads(soft, 1);
        return;
    }
    both_fill(0, 96, 512, 16, 0x0000); /* a width of 1024 is 0 to a fill */
    both_fill(512, 96, 512, 16, 0x0000);
    vk->flush(vk);
    soft->flush(soft);
    for (int k = 0; k < 8192; ++k) {
        int x = k & 1023, y = 100 + (k >> 10);

        line_prim(&p, x, y, x, y, 0, 0, 1023, 511);
        p.flags = 0;
        p.dither = 0;
        p.check_mask = 0;
        p.set_mask = 0;
        p.u.line.v[0].r = 8;
        p.u.line.v[0].g = p.u.line.v[0].b = 0;
        both_submit(&p);
        if (k == 8190) {
            compare_raw(0, 100, 0x0000, "8191 queued lines: the first, not drawn yet");
            compare_raw(1022, 107, 0x0000, "8191 queued lines: the last, not drawn yet");
        }
    }
    compare_raw(0, 100, 0x0001, "8192 queued lines, the policy's flush: the first");
    compare_raw(1023, 107, 0x0001, "8192 queued lines, the policy's flush: the last");
    vk->set_threads(vk, 1);
    soft->set_threads(soft, 1);
}

static int both_scale(int n, int threads);
static void compare_raw_planes(const char *what, uint16_t first);

/*
 * The same above 1x on one thread, where the policy queues (soft's mode)
 * and each primitive takes two records, one a pass: 8191 one-pixel lines
 * are all still queued, both raw planes untouched, and the 8192nd makes
 * the policy's flush, which draws them all. A queue that released its
 * records at 8192 records, half as many primitives, would show the first
 * lines drawn early.
 */
static void test_queue_capacity_scaled(void)
{
    jbi_prim p;

    soft->set_exact_1x(soft, 1);
    vk->set_exact_1x(vk, 1);
    both_fill(0, 96, 512, 16, 0x0000);
    both_fill(512, 96, 512, 16, 0x0000);
    if (!both_scale(3, 1)) {
        fail("queue capacity at 3x: configure");
        return;
    }
    for (int k = 0; k < 8192; ++k) {
        int x = k & 1023, y = 100 + (k >> 10);

        line_prim(&p, x, y, x, y, 0, 0, 1023, 511);
        p.flags = 0;
        p.dither = 0;
        p.check_mask = 0;
        p.set_mask = 0;
        p.u.line.v[0].r = 8;
        p.u.line.v[0].g = p.u.line.v[0].b = 0;
        both_submit(&p);
        if (k == 4096 || k == 8190)
            compare_raw_planes(k == 4096 ? "3x, 4097 queued lines: not drawn yet"
                                         : "3x, 8191 queued lines: not drawn yet",
                               0x0000);
    }
    compare_raw_planes("3x, 8192 queued lines, the policy's flush", 0x0001);
    both_scale(1, 1);
    soft->set_exact_1x(soft, 0);
    vk->set_exact_1x(vk, 0);
}

/*
 * A flat line is dithered as a Gouraud one: colour 8, 8, 8 along row 0
 * with its dither bit is 0x0000 at (16, 0), where the matrix's -4 takes
 * it below 8, and 0x0421 at (17, 0) (matrix 0). With configure's dither 0
 * it is 0x0421 at both, and its record, made when it comes, stays so
 * after dithering is switched back on. configure flushes the policy
 * first (vk.c, vk_configure; soft alike): on four threads the queue is
 * drawn there, with the records made with dithering off, so raw reads
 * just before it show the line not drawn yet (queued) or drawn (one
 * thread, released), and just after it drawn. A rectangle is never
 * dithered: 0x0421 at (16, 8) either way.
 */
static void test_line_dither(void)
{
    for (int threads = 1; threads <= 4; threads += 3) {
        char what[120];
        jbi_prim p;

        for (int off = 0; off <= 1; ++off) {
            soft->configure(soft, 1, off ? 0 : -1, threads);
            vk->configure(vk, 1, off ? 0 : -1, threads);
            if (soft->threads(soft) != threads || vk->threads(vk) != threads)
                break;
            both_fill(0, 0, 64, 16, 0x0000);
            for (int gouraud = 0; gouraud <= 1; ++gouraud) {
                line_prim(&p, 0, 2 * gouraud, 40, 2 * gouraud, 0, 0, 1023, 511);
                p.flags = (uint8_t)(gouraud ? JBI_F_GOURAUD : 0);
                p.dither = 1;
                p.check_mask = 0;
                p.set_mask = 0;
                for (int i = 0; i < 2; ++i)
                    p.u.line.v[i].r = p.u.line.v[i].g = p.u.line.v[i].b = 8;
                both_submit(&p);
            }
            rect_prim(&p, 0, 8, 40, 4, 0, 0, 1023, 511);
            p.flags = 0;
            p.dither = 1;
            p.check_mask = 0;
            p.set_mask = 0;
            p.u.rect.r = p.u.rect.g = p.u.rect.b = 8;
            both_submit(&p);
            if (off) {
                /* Back on. configure flushes first: before it, queued (four
                   threads, the previous round's 0x0000 still there) or
                   released (one, drawn); after it, drawn either way. */
                snprintf(what, sizeof what, "%d thread%s: before configure", threads,
                         threads == 1 ? "" : "s");
                compare_raw(16, 0, threads == 1 ? 0x0421 : 0x0000, what);
                soft->configure(soft, 1, -1, threads);
                vk->configure(vk, 1, -1, threads);
                snprintf(what, sizeof what, "%d thread%s: after configure", threads,
                         threads == 1 ? "" : "s");
                compare_raw(16, 0, 0x0421, what);
                compare_raw(16, 2, 0x0421, what);
            }
            vk->flush(vk);
            soft->flush(soft);
            snprintf(what, sizeof what, "%d thread%s, dithering %s: a flat line", threads,
                     threads == 1 ? "" : "s", off ? "off" : "on");
            compare_raw(16, 0, off ? 0x0421 : 0x0000, what);
            compare_raw(17, 0, 0x0421, what);
            snprintf(what, sizeof what, "%d thread%s, dithering %s: a Gouraud line", threads,
                     threads == 1 ? "" : "s", off ? "off" : "on");
            compare_raw(16, 2, off ? 0x0421 : 0x0000, what);
            snprintf(what, sizeof what, "%d thread%s, dithering %s: a rectangle", threads,
                     threads == 1 ? "" : "s", off ? "off" : "on");
            compare_raw(16, 8, 0x0421, what);
        }
    }
    soft->configure(soft, 1, -1, 1);
    vk->configure(vk, 1, -1, 1);
}

/* A 4-bit textured triangle naming the CLUT at (x, y), which the policy
   snapshots into the palette pool, on both backends. */
static void submit_clut(int x, int y)
{
    jbi_prim p;

    memset(&p, 0, sizeof p);
    p.kind = JBI_PRIM_TRI;
    p.flags = JBI_F_TEXTURED;
    p.depth = 4;
    p.clip_x1 = 1023;
    p.clip_y1 = 511;
    p.u.tri.v[1].x = 30;
    p.u.tri.v[2].y = 30;
    p.u.tri.qx[1] = 30 << 8;
    p.u.tri.qy[2] = 30 << 8;
    p.row1 = 30;
    p.tex.and_x = p.tex.and_y = 0xff;
    p.tex.tpx = 512;
    p.tex.clut_x = x;
    p.tex.clut_y = y;
    both_submit(&p);
}

/* n pool entries from `at` (at most 256), against want. */
static void check_pool(int at, const uint16_t *want, int n, const char *what)
{
    uint16_t got[256];
    char msg[160];

    ++checks;
    if (!jbi_vk_read_pool(jbi_vk_from(vk), at, n, got)) {
        fail("the palette pool could not be read");
        return;
    }
    for (int i = 0; i < n; ++i)
        if (got[i] != want[i]) {
            snprintf(msg, sizeof msg, "%s: pool entry %d is %04x, want %04x", what, at + i,
                     got[i], want[i]);
            fail(msg);
            return;
        }
}

/*
 * The policy's palette events on the device, in queued mode (four
 * threads; with one there is no queue, no flush moves a palette and each
 * load takes the next slots, test_pool_lifetime): CLUT A, wrapping at
 * x = 1024, snapshotted into slot 0 by one dispatch;
 * after a flush the cached A stays at 0 and CLUT B goes to slot 16; the
 * next flush moves B to 0 through the scratch area after the pool (two
 * copies).
 */
static void test_palettes(void)
{
    jbi_vk *v = jbi_vk_from(vk);
    uint16_t a[16], b[16];
    jbi_vk_stats st0, st1;
    char msg[120];

    if (vk->set_threads(vk, 4) < 2) {
        printf("palettes: skipped, this build runs one thread (no queue)\n");
        return;
    }
    soft->set_threads(soft, 4);
    for (int i = 0; i < 16; ++i) {
        a[i] = (uint16_t)(0x1100 + i);
        b[i] = (uint16_t)(0x2200 + i);
    }
    both_load(1020, 300, 16, 1, a, mask_of(0, 0)); /* 1020..1023, then 0..11 */
    both_load(0, 301, 16, 1, b, mask_of(0, 0));
    /* No cached palette from earlier tests: the pool starts empty. */
    vk->clear_cache(vk);
    soft->clear_cache(soft);
    vk->flush(vk);
    soft->flush(soft);
    jbi_vk_stats_get(v, &st0);
    submit_clut(1020, 300);
    vk->flush(vk);
    jbi_vk_stats_get(v, &st1);
    if (st1.snapshots - st0.snapshots != 1 || st1.snapshot_dispatches - st0.snapshot_dispatches != 1 ||
        st1.copies != st0.copies) {
        snprintf(msg, sizeof msg, "CLUT A: %llu snapshots in %llu dispatches and %llu copies, "
                 "want 1 in 1 and none",
                 (unsigned long long)(st1.snapshots - st0.snapshots),
                 (unsigned long long)(st1.snapshot_dispatches - st0.snapshot_dispatches),
                 (unsigned long long)(st1.copies - st0.copies));
        fail(msg);
    }
    check_pool(0, a, 16, "CLUT A snapshotted into slot 0 (wrapping)");
    submit_clut(0, 301);
    check_pool(16, b, 16, "CLUT B snapshotted into slot 16");
    check_pool(0, a, 16, "the cached CLUT A kept at slot 0 beside B");
    jbi_vk_stats_get(v, &st0);
    vk->flush(vk);
    jbi_vk_stats_get(v, &st1);
    if (st1.copies - st0.copies != 2) {
        snprintf(msg, sizeof msg, "the flush: %llu copies, want the move's 2",
                 (unsigned long long)(st1.copies - st0.copies));
        fail(msg);
    }
    check_pool(0, b, 16, "CLUT B moved to slot 0");
    check_pool(65536, b, 16, "the move's scratch area after the pool's 65536 entries");
    check_pool(16, b, 16, "slot 16, the move's source");
    soft->flush(soft);
    compare_vram("the triangles drawn with CLUTs A and B");
    vk->set_threads(vk, 1);
    soft->set_threads(soft, 1);
}

/* ------------------------------------------------------------------------ */
/* Textured triangles: what the fuzz reaches rarely */

/* A textured triangle as the decoder hands it over: vertices v (x, y
   pairs) with texture coordinates uv (u, v pairs), colour 128 (modulated
   texels as they are), the texture page (tpx, tpy) of depth bits, the
   CLUT at (cx, cy), no window, the whole VRAM as the clip; flags besides
   JBI_F_TEXTURED. */
static void tex_prim(jbi_prim *p, const int *v, const int *uv, int depth, int tpx, int tpy,
                     int cx, int cy, int flags)
{
    int y0 = v[1], y1 = v[1];

    memset(p, 0, sizeof *p);
    p->kind = JBI_PRIM_TRI;
    p->flags = (uint8_t)(JBI_F_TEXTURED | flags);
    p->depth = (uint8_t)depth;
    p->clip_x1 = 1023;
    p->clip_y1 = 511;
    p->tex.tpx = tpx;
    p->tex.tpy = tpy;
    p->tex.clut_x = cx;
    p->tex.clut_y = cy;
    p->tex.and_x = p->tex.and_y = 0xff;
    for (int i = 0; i < 3; ++i) {
        jbi_vertex *q = &p->u.tri.v[i];

        q->x = v[2 * i];
        q->y = v[2 * i + 1];
        q->r = q->g = q->b = 128;
        q->u = uv[2 * i];
        q->v = uv[2 * i + 1];
        p->u.tri.qx[i] = q->x * 256;
        p->u.tri.qy[i] = q->y * 256;
        p->u.tri.pattr[i][0] = (uint8_t)q->u;
        p->u.tri.pattr[i][1] = (uint8_t)q->v;
        p->u.tri.pattr[i][2] = p->u.tri.pattr[i][3] = p->u.tri.pattr[i][4] = 128;
        y0 = q->y < y0 ? q->y : y0;
        y1 = q->y > y1 ? q->y : y1;
    }
    p->row0 = (int16_t)(y0 < 0 ? 0 : y0);
    p->row1 = (int16_t)(y1 > 511 ? 511 : y1);
}

/* A 4- or 8-bit triangle filling the box (x, y) .. (x + 64, y + 48), the
   texture page at (0, 0), with the CLUT at (cx, cy). */
static void clut_tri(int depth, int x, int y, int cx, int cy)
{
    int v[6] = {x, y, x + 64, y, x, y + 48};
    int uv[6] = {0, 0, 255, 0, 0, 255};
    jbi_prim p;

    tex_prim(&p, v, uv, depth, 0, 0, cx, cy, 0);
    both_submit(&p);
}

/* A textured rectangle as the decoder hands it over (src/core/gp0.c): at
   (x, y), w by h, from texel (u0, v0) of the page (tpx, tpy) of depth
   bits with the CLUT at (cx, cy), colour (r, g, b), flipped as asked (an
   x-flip starts a texel right of u0), no window, the whole VRAM as the
   clip; flags besides JBI_F_TEXTURED. */
static void tex_rect(jbi_prim *p, int x, int y, int w, int h, int u0, int v0, int depth,
                     int tpx, int tpy, int cx, int cy, int flags, int fx, int fy)
{
    memset(p, 0, sizeof *p);
    p->kind = JBI_PRIM_RECT;
    p->flags = (uint8_t)(JBI_F_TEXTURED | flags);
    p->depth = (uint8_t)depth;
    p->flip_x = (uint8_t)fx;
    p->flip_y = (uint8_t)fy;
    p->clip_x1 = 1023;
    p->clip_y1 = 511;
    p->tex.tpx = tpx;
    p->tex.tpy = tpy;
    p->tex.clut_x = cx;
    p->tex.clut_y = cy;
    p->tex.and_x = p->tex.and_y = 0xff;
    p->u.rect.x = x;
    p->u.rect.y = y;
    p->u.rect.w = w;
    p->u.rect.h = h;
    p->u.rect.r = p->u.rect.g = p->u.rect.b = 128;
    p->u.rect.u = u0 + (fx ? 1 : 0);
    p->u.rect.v = v0;
    p->row0 = (int16_t)(y < 0 ? 0 : y);
    p->row1 = (int16_t)(y + h - 1 > 511 ? 511 : y + h - 1);
}

/* n distinct palette entries (never 0, the transparent texel) from seed. */
static void palette(uint16_t *pal, int n, int seed)
{
    for (int i = 0; i < n; ++i)
        pal[i] = (uint16_t)(((seed * 977 + i * 131) & 0x7ffe) | 1);
}

/*
 * The CLUT cache's snapshots in command order, on one thread (every
 * triangle a DRAW, released and drawn later on Vulkan) and on four
 * (queued), each case drawn into its own box and compared at the end:
 *   - a palette kept across a load over its CLUT (a cache hit after the
 *     load draws the old colours), and the new one after clear_cache;
 *   - one loaded by a primitive that draws nothing (no rows), before a
 *     load over its CLUT, then used by one that draws;
 *   - a CLUT drawn over by a triangle just before (released on one
 *     thread, queued on four) is snapshotted with that triangle's pixels;
 *   - 16 entries grown to 256 after a load changed them all, the new 256
 *     then used by a 4-bit one;
 *   - a CLUT at x = 1008 (wrapping at 1024) loaded by a row the moment
 *     before, still pending on Vulkan;
 *   - with the cache off, the CLUT read as each triangle draws.
 */
static void test_clut_order(void)
{
    uint16_t pal[256], tex[128 * 256];
    int v[6] = {0, 0, 0, 0, 0, 0};
    jbi_prim p;

    for (int threads = 1; threads <= 4; threads += 3) {
        char what[120];

        if (vk->set_threads(vk, threads) != threads ||
            soft->set_threads(soft, threads) != threads) {
            printf("CLUT order: %d threads skipped, this build runs one\n", threads);
            continue;
        }
        scramble();
        for (int i = 0; i < 128 * 256; ++i)
            tex[i] = (uint16_t)next();
        both_load(0, 0, 128, 256, tex, mask_of(0, 0)); /* 8-bit indices, page (0, 0) */
        both_fill(0, 256, 1024, 256, 0x0000);
        vk->clear_cache(vk);
        soft->clear_cache(soft);

        /* kept across a load, then cleared */
        palette(pal, 256, 1);
        both_load(512, 300, 256, 1, pal, mask_of(0, 0));
        clut_tri(8, 600, 0, 512, 300);
        palette(pal, 256, 2);
        both_load(512, 300, 256, 1, pal, mask_of(0, 0));
        clut_tri(8, 680, 0, 512, 300); /* a hit: the first palette */
        vk->clear_cache(vk);
        soft->clear_cache(soft);
        clut_tri(8, 760, 0, 512, 300); /* the second */

        /* loaded by a primitive that draws nothing */
        palette(pal, 256, 3);
        both_load(512, 301, 256, 1, pal, mask_of(0, 0));
        tex_prim(&p, v, v, 8, 0, 0, 512, 301, 0);
        p.row0 = 1;
        p.row1 = 0;
        both_submit(&p);
        palette(pal, 256, 4);
        both_load(512, 301, 256, 1, pal, mask_of(0, 0));
        clut_tri(8, 840, 0, 512, 301); /* the third */

        /* drawn over just before */
        palette(pal, 256, 5);
        both_load(512, 302, 256, 1, pal, mask_of(0, 0));
        both_flat_tri(500, 280, 120, 248, 8, 128, 0, 0);
        clut_tri(8, 600, 60, 512, 302);

        /* grown from 16 to 256 after a load */
        palette(pal, 256, 6);
        both_load(512, 303, 256, 1, pal, mask_of(0, 0));
        clut_tri(4, 680, 60, 512, 303);
        palette(pal, 256, 7);
        both_load(512, 303, 256, 1, pal, mask_of(0, 0));
        clut_tri(8, 760, 60, 512, 303);
        clut_tri(4, 840, 60, 512, 303);

        /* wrapping, loaded the moment before */
        palette(pal, 256, 8);
        both_load(1008, 304, 16, 1, pal, mask_of(0, 0));
        both_load(0, 304, 240, 1, pal + 16, mask_of(0, 0));
        clut_tri(8, 600, 120, 1008, 304);
        palette(pal, 256, 9);
        both_load(1008, 304, 256, 1, pal, mask_of(0, 0)); /* wraps itself */
        vk->clear_cache(vk);
        soft->clear_cache(soft);
        clut_tri(8, 680, 120, 1008, 304);

        /* the cache off: read live, after a load over it */
        vk->set_clut_cache(vk, 0);
        soft->set_clut_cache(soft, 0);
        clut_tri(8, 760, 120, 1008, 304);
        palette(pal, 256, 10);
        both_load(1008, 304, 256, 1, pal, mask_of(0, 0));
        clut_tri(8, 840, 120, 1008, 304);
        both_flat_tri(1000, 290, 60, 8, 248, 8, 0, 0); /* over the CLUT, then read */
        clut_tri(4, 600, 180, 1008, 304);
        vk->set_clut_cache(vk, 1);
        soft->set_clut_cache(soft, 1);

        vk->flush(vk);
        soft->flush(soft);
        snprintf(what, sizeof what, "CLUT snapshots in command order, %d thread%s", threads,
                 threads == 1 ? "" : "s");
        compare_vram(what);
    }
    vk->set_threads(vk, 1);
    soft->set_threads(soft, 1);
}

/*
 * Triangles that sample pixels they draw themselves, which only rows top
 * to bottom and pixels left to right draw as soft does (on one thread a
 * DRAW, on four the policy's ALONE; both serial on Vulkan): a 15-bit one
 * whose every pixel copies its left neighbour, drawn just before, over
 * several tiles; one that copies the row above; a 4-bit one with the
 * cache off whose CLUT and indices it overwrites as it goes; and one
 * after a released (or queued) triangle over the same pixels. The
 * smeared rows differ from a parallel draw's in nearly every pixel.
 */
static void test_self_sampling(void)
{
    for (int threads = 1; threads <= 4; threads += 3) {
        int left[6] = {65, 0, 320, 0, 65, 255}, left_uv[6] = {0, 0, 255, 0, 0, 255};
        int up[6] = {400, 1, 639, 1, 400, 256}, up_uv[6] = {16, 0, 255, 0, 16, 255};
        int pal[6] = {700, 300, 900, 300, 700, 500}, pal_uv[6] = {0, 0, 200, 0, 0, 200};
        char what[120];
        jbi_prim p;
        uint64_t before;

        if (vk->set_threads(vk, threads) != threads ||
            soft->set_threads(soft, threads) != threads) {
            printf("self-sampling: %d threads skipped, this build runs one\n", threads);
            continue;
        }
        scramble();
        before = dispatches();
        /* (x, y) reads (x - 1, y): u = x - 65 from the page at x = 64 */
        tex_prim(&p, left, left_uv, 15, 64, 0, 0, 0, JBI_F_RAW);
        both_submit(&p);
        /* (x, y) reads (x, y - 1): the page at (384, 0), u = x - 384 and
           v = y - 1 */
        tex_prim(&p, up, up_uv, 15, 384, 0, 0, 0, 0);
        both_submit(&p);
        /* 4-bit, the cache off, its CLUT at (720, 320) under it */
        vk->set_clut_cache(vk, 0);
        soft->set_clut_cache(soft, 0);
        tex_prim(&p, pal, pal_uv, 4, 704, 256, 720, 320, JBI_F_SEMI);
        p.semi_mode = 1;
        both_submit(&p);
        vk->set_clut_cache(vk, 1);
        soft->set_clut_cache(soft, 1);
        /* after another triangle over the same pixels */
        both_flat_tri(66, 300, 150, 200, 40, 40, JBI_F_GOURAUD, 1);
        left[1] = left[3] = 300;
        left[5] = 450;
        tex_prim(&p, left, left_uv, 15, 64, 256, 0, 0, 0);
        both_submit(&p);
        vk->flush(vk);
        soft->flush(soft);
        snprintf(what, sizeof what, "self-sampling triangles, %d thread%s", threads,
                 threads == 1 ? "" : "s");
        compare_vram(what);
        if (dispatches() - before < 4) {
            snprintf(what, sizeof what, "self-sampling triangles in %llu dispatches, not alone",
                     (unsigned long long)(dispatches() - before));
            fail(what);
        }
    }
    vk->set_threads(vk, 1);
    soft->set_threads(soft, 1);
}

/*
 * Released draws (one thread) that soft draws one at a time and Vulkan
 * would put in one dispatch: a textured triangle reading what the one
 * before it wrote (read after write), and one whose texels the next one
 * overwrites (write after read), many of each in a row. The writer's
 * tiles come after the reader's in a dispatch's tile order, so drawing
 * them together would read the old texels in the first case and the new
 * ones in the second.
 */
static void test_draw_hazards(void)
{
    if (vk->set_threads(vk, 1) != 1 || soft->set_threads(soft, 1) != 1)
        return;
    scramble();
    {
        /* A short fill is all that waits. The triangle reading it
           has to move to the front of the queue, overlapping its
           original record. Check the texels and the rest of VRAM. */
        int v[6] = {0, 0, 64, 0, 0, 64}, uv[6] = {0, 0, 64, 0, 0, 64};
        jbi_prim p;

        both_fill(896, 256, 64, 64, 0x1234);
        tex_prim(&p, v, uv, 15, 896, 256, 0, 0, JBI_F_RAW);
        both_submit(&p);
        vk->flush(vk);
        soft->flush(soft);
        compare_vram("a released triangle sampling a short fill");
    }
    for (int i = 0; i < 24; ++i) {
        int dx = 8 * (i % 6), dy = 8 * (i / 6);
        int a[6] = {900 + dx, 400 + dy, 1000 + dx, 400 + dy, 900 + dx, 500 + dy};
        int b[6] = {dx, dy, 100 + dx, dy, dx, 100 + dy}, uv[6] = {0, 144, 255, 144, 0, 255};
        int c[6] = {200 + dx, 400 + dy, 300 + dx, 400 + dy, 200 + dx, 500 + dy};
        int d[6] = {100 + dx, 10 + dy, 230 + dx, 10 + dy, 100 + dx, 120 + dy};
        int cuv[6] = {0, 0, 255, 0, 0, 255};
        jbi_prim p;

        /* read after write: a writes (900.., 400..), b samples it */
        both_flat_tri(a[0], a[1], 100, 8 * i, 255 - 8 * i, 64, JBI_F_GOURAUD, 1);
        tex_prim(&p, b, uv, 15, 896, 256, 0, 0, JBI_F_RAW);
        both_submit(&p);
        /* write after read: c samples (0.., 0..), d then draws there */
        tex_prim(&p, c, cuv, 15, 64, 0, 0, 0, JBI_F_RAW);
        both_submit(&p);
        both_flat_tri(d[0], d[1], 130, 255 - 8 * i, 8 * i, 200, 0, 0);
    }
    vk->flush(vk);
    soft->flush(soft);
    compare_vram("released draws with hazards between them");
}

/*
 * Palettes outliving their slots' reuse while batches are in flight: 300
 * triangles, each with a CLUT of its own, with loads elsewhere filling the
 * batches' staging every three triangles so that submissions (three in
 * flight) come and go: on one thread each a DRAW whose palette takes
 * slots of its own, the snapshots recorded ahead of the released ones
 * before them and the loads drawing them; on four the loads flush the
 * queue. And with no transfer between them: 300 one-pixel rectangles,
 * each with an 8-bit CLUT of its own, so that their palettes fill the
 * pool's 65536 entries to its last slot (65280), and the 257th starts
 * again at slot 0. On four threads all queued (the last slot read back,
 * all 256 entries, while still queued, and a texel drawn with its entry
 * 255), and the 257th flushes, moves the cached palette to slot 0 and
 * starts again. On one thread all released and held, every snapshot
 * recorded ahead of them (a run of released draws is not cut at a load:
 * a few dispatches for the 300, not one each) until the 257th, whose
 * slot 0 the first rectangle's dispatch still reads: those are drawn
 * first, or the first rectangles would draw with the 257th's palette.
 * Drawn with the right palettes either way.
 */
static void pool_filled(int threads)
{
    uint16_t pal[256], last[256];
    jbi_vk_stats st0, st1;
    char what[160];
    jbi_prim p;

    scramble();
    both_load(127, 200, 1, 1, (const uint16_t[]){0xffff}, mask_of(0, 0)); /* index 255 */
    for (int y = 0; y < 300; ++y) {
        palette(pal, 256, 700 + y);
        both_load(512, y, 256, 1, pal, mask_of(0, 0));
        if (y == 255)
            memcpy(last, pal, sizeof last);
    }
    /* No cached palette, and the pool from its start: a rollback puts
       back none and goes on from slot 0 in either mode. */
    vk->clear_cache(vk);
    soft->clear_cache(soft);
    ++checks;
    if (soft->checkpoint_begin(soft) != 1 || vk->checkpoint_begin(vk) != 1) {
        fail("the pool filled: checkpoint_begin");
        return;
    }
    soft->checkpoint_rollback(soft);
    vk->checkpoint_rollback(vk);
    jbi_vk_stats_get(jbi_vk_from(vk), &st0);
    for (int i = 0; i < 300; ++i) {
        /* one pixel each, apart, its texel any of the page's 8-bit
           indices, its own CLUT */
        tex_rect(&p, 600 + 4 * (i % 100), 400 + 4 * (i / 100), 1, 1, i & 255, i >> 2, 8, 0, 0,
                 512, i, 0, 0, 0);
        both_submit(&p);
        if (i == 255 && threads > 1) {
            /* all of it, and a texel drawn with its last entry (the same
               CLUT: a cache hit, slot 65280 again); a readback on one
               thread would draw the released ones */
            check_pool(65280, last, 256, "the 256th palette in the pool's last slot, queued");
            tex_rect(&p, 990, 420, 1, 1, 255, 200, 8, 0, 0, 512, i, 0, 0, 0);
            both_submit(&p);
        }
    }
    vk->flush(vk);
    soft->flush(soft);
    jbi_vk_stats_get(jbi_vk_from(vk), &st1);
    snprintf(what, sizeof what,
             "300 palettes without transfers, the pool filled and reused, %d thread%s", threads,
             threads == 1 ? "" : "s");
    compare_vram(what);
    if (threads == 1) {
        check_pool(65280, last, 256, "the 256th palette in the pool's last slot, released");
        if (st1.dispatches - st0.dispatches > 4) {
            snprintf(what, sizeof what,
                     "300 released draws with their own palettes in %llu dispatches: cut at "
                     "every snapshot",
                     (unsigned long long)(st1.dispatches - st0.dispatches));
            fail(what);
        }
    }
}

/*
 * Snapshots and released draws at their edges, against soft and against
 * what 0.3.1 drew:
 *   - a held fill over entry 16 of an 8-bit CLUT at x = 1008, which lies
 *     at x = 0 past the wrap, then a load of that CLUT and a rectangle
 *     drawn with entry 16, on one thread with nothing between: the
 *     snapshot must wait for the fill (the CLUT's tiles left of x = 1024
 *     too), so the rectangle has the fill's colour;
 *   - from one thread to four with the pool full: 256 8-bit loads by
 *     primitives that draw nothing (the last at slot 65280), then a
 *     queue: a rectangle drawn with the last palette (a hit) and a load
 *     of another CLUT. The queue begins with the pool as 0.3.1 left it
 *     (the cached palette at slot 0), so the load does not flush the
 *     rectangle: a raw read finds its pixel undrawn, and a POKE there
 *     before the flush is drawn over.
 */
static void released_snapshots(void)
{
    uint16_t pal[256], one, before;
    jbi_prim p;

    if (vk->set_threads(vk, 1) != 1 || soft->set_threads(soft, 1) != 1)
        return;
    scramble();
    palette(pal, 256, 900);
    both_load(1008, 320, 16, 1, pal, mask_of(0, 0));
    both_load(0, 320, 240, 1, pal + 16, mask_of(0, 0));
    one = 0x1010; /* 8-bit indices 16, 16 */
    both_load(0, 260, 1, 1, &one, mask_of(0, 0));
    vk->clear_cache(vk);
    soft->clear_cache(soft);
    vk->flush(vk);
    soft->flush(soft);
    both_fill(0, 320, 1, 1, 0x1234); /* entry 16, held on Vulkan */
    tex_rect(&p, 760, 450, 1, 1, 0, 4, 8, 0, 256, 1008, 320, JBI_F_RAW, 0, 0);
    both_submit(&p);
    vk->flush(vk);
    soft->flush(soft);
    compare_raw(760, 450, 0x1234, "a load of a CLUT wrapping at x = 1024 after a held fill past it");

    if (vk->set_threads(vk, 4) != 4 || soft->set_threads(soft, 4) != 4) {
        printf("released snapshots: four threads skipped, this build runs one\n");
        vk->set_threads(vk, 1);
        soft->set_threads(soft, 1);
        return;
    }
    vk->set_threads(vk, 1);
    soft->set_threads(soft, 1);
    scramble();
    for (int y = 0; y < 256; ++y) {
        palette(pal, 256, 1000 + y);
        both_load(512, y, 256, 1, pal, mask_of(0, 0));
    }
    one = 0x0505; /* index 5 */
    both_load(0, 260, 1, 1, &one, mask_of(0, 0));
    /* the pool from its start (pool_filled) */
    vk->clear_cache(vk);
    soft->clear_cache(soft);
    ++checks;
    if (soft->checkpoint_begin(soft) != 1 || vk->checkpoint_begin(vk) != 1) {
        fail("released snapshots: checkpoint_begin");
        return;
    }
    soft->checkpoint_rollback(soft);
    vk->checkpoint_rollback(vk);
    for (int y = 0; y < 256; ++y) {
        tex_rect(&p, 700, 450, 1, 1, 0, 4, 8, 0, 256, 512, y, JBI_F_RAW, 0, 0);
        p.row0 = 1;
        p.row1 = 0;
        both_submit(&p);
    }
    vk->set_threads(vk, 4);
    soft->set_threads(soft, 4);
    soft->test->read_raw(soft, JBI_PLANE_1X, 700, 450, 1, 1, &before);
    tex_rect(&p, 700, 450, 1, 1, 0, 4, 8, 0, 256, 512, 255, JBI_F_RAW, 0, 0); /* a hit */
    both_submit(&p);
    tex_rect(&p, 800, 450, 1, 1, 0, 4, 8, 0, 256, 512, 0, JBI_F_RAW, 0, 0); /* a load */
    both_submit(&p);
    compare_raw(700, 450, before, "a queue after a full pool: the hit still queued");
    one = (uint16_t)(before ^ 0x7fff);
    soft->test->write_raw(soft, JBI_PLANE_1X, 700, 450, 1, 1, &one);
    vk->test->write_raw(vk, JBI_PLANE_1X, 700, 450, 1, 1, &one);
    vk->flush(vk);
    soft->flush(soft);
    palette(pal, 256, 1000 + 255);
    compare_raw(700, 450, pal[5], "a queue after a full pool: the hit drawn over a POKE");
    vk->set_threads(vk, 1);
    soft->set_threads(soft, 1);
}

/* The random stream left as it was: later parts search it for rare cases
   (test_scaled_draw's slivers beyond 64 bits, a few thousand tries), and
   what they reach must not depend on how much of it this part draws
   (taking it from where this part leaves it, a clang Release build's
   search at 4x on four threads fell short). */
static void test_released_snapshots(void)
{
    uint64_t kept = rng;

    released_snapshots();
    rng = kept;
}

static int both_begin(const char *what);
static void both_rollback(void);
static void compare_flushed(const char *what);

/* A 4- or 8-bit triangle naming the CLUT at (cx, cy) that draws nothing
   (no rows): it loads its palette all the same, and no draw follows. */
static void clut_nothing(int depth, int cx, int cy)
{
    int v[6] = {0, 0, 0, 0, 0, 0};
    jbi_prim p;

    tex_prim(&p, v, v, depth, 0, 0, cx, cy, 0);
    p.row0 = 1;
    p.row1 = 0;
    both_submit(&p);
}

/* No palette cached and the pool from its start, in either mode (a
   rollback puts back none and goes on from slot 0: pool_filled). */
static int pool_from_start(const char *what)
{
    vk->clear_cache(vk);
    soft->clear_cache(soft);
    if (!both_begin(what))
        return 0;
    both_rollback();
    return 1;
}

/*
 * Snapshots held in runs (src/vk/vk.c, "Palettes": recorded together in
 * one dispatch, after everything before the first and before everything
 * after the last) at their edges, at scale n (exact_1x off above 1x, so
 * that a CLUT drawn over is stale and resolved before its snapshot) on
 * `threads` threads, each case drawn into its own box or read from the
 * pool, all compared with soft at the end:
 *   - a run of an 8-bit CLUT at x = 1008 and a 4-bit one at x = 1020
 *     (both wrapping at x = 1024) and one inside, in one dispatch;
 *   - a run held across a load over its CLUT (by a primitive that draws
 *     nothing, so no draw or flush records it), the load still pending
 *     when the next snapshot of that CLUT (the cache cleared) comes, or
 *     a read of the pool: the held one has the old entries, the next the
 *     load's;
 *   - a run cut by a triangle (held on one thread at 1x, queued else)
 *     over the next CLUT, drawn before that snapshot and after the run;
 *   - a checkpoint rolled back with a run held (and a draw released or
 *     queued), the cached palette put back over the pool's start: a hit
 *     on it after the rollback draws the palette saved at begin, which
 *     its CLUT no longer holds, and a miss snapshots again.
 */
static void snapshot_runs(int n, int threads)
{
    uint16_t pal[256], old[256], tex[128 * 256];
    jbi_vk_stats st0, st1;
    char what[160];

    if (!both_scale(n, threads)) {
        printf("snapshot runs: %dx on %d threads skipped, this build runs one\n", n, threads);
        return;
    }
    soft->set_exact_1x(soft, n == 1);
    vk->set_exact_1x(vk, n == 1);
    scramble();
    for (int i = 0; i < 128 * 256; ++i)
        tex[i] = (uint16_t)next();
    both_load(0, 0, 128, 256, tex, mask_of(0, 0)); /* 8-bit indices, page (0, 0) */
    both_fill(512, 0, 512, 256, 0x0000);

    /* wrapping, in one run */
    palette(pal, 256, 30);
    both_load(1008, 310, 16, 1, pal, mask_of(0, 0));
    both_load(0, 310, 240, 1, pal + 16, mask_of(0, 0));
    palette(pal, 16, 31);
    both_load(1020, 311, 4, 1, pal, mask_of(0, 0));
    both_load(0, 311, 12, 1, pal + 4, mask_of(0, 0));
    palette(pal, 256, 32);
    both_load(512, 312, 256, 1, pal, mask_of(0, 0));
    if (!pool_from_start("snapshot runs"))
        return;
    st0 = stats_now();
    clut_tri(8, 600, 0, 1008, 310);
    clut_tri(4, 680, 0, 1020, 311);
    clut_tri(8, 760, 0, 512, 312);

    /* held across a pending load over its CLUT; the load records the
       three before it, in one dispatch */
    palette(old, 256, 33);
    both_load(512, 320, 256, 1, old, mask_of(0, 0));
    st1 = stats_now();
    ++checks;
    if (st1.snapshots - st0.snapshots != 3 || st1.snapshot_dispatches - st0.snapshot_dispatches != 1) {
        snprintf(what, sizeof what, "%dx, %d threads: the wrapping run, %llu snapshots in %llu "
                 "dispatches, want 3 in 1", n, threads,
                 (unsigned long long)(st1.snapshots - st0.snapshots),
                 (unsigned long long)(st1.snapshot_dispatches - st0.snapshot_dispatches));
        fail(what);
    }
    /* The decoder normally supplies aligned CLUTs. An odd source
       exercises both iterations of the half-word copy across a wrap. */
    palette(pal, 256, 39);
    both_load(1023, 313, 256, 1, pal, mask_of(0, 0));
    if (!pool_from_start("snapshot runs: an odd CLUT"))
        return;
    clut_nothing(8, 1023, 313);
    check_pool(0, pal, 256, "the full 8-bit CLUT beginning at the last pixel");

    if (!pool_from_start("snapshot runs: a load"))
        return;
    clut_nothing(8, 512, 320); /* slot 0, held */
    palette(pal, 256, 34);
    both_load(512, 320, 256, 1, pal, mask_of(0, 0)); /* pending */
    vk->clear_cache(vk);
    soft->clear_cache(soft);
    clut_tri(8, 840, 0, 512, 320); /* slot 256, after the load */
    snprintf(what, sizeof what, "%dx, %d threads: a held snapshot before a load over its CLUT",
             n, threads);
    check_pool(0, old, 256, what);
    snprintf(what, sizeof what, "%dx, %d threads: the snapshot after that load", n, threads);
    check_pool(256, pal, 256, what);
    /* and both still held when another command comes (a read of the
       pool): the snapshot first */
    palette(old, 256, 40);
    both_load(512, 321, 256, 1, old, mask_of(0, 0));
    if (!pool_from_start("snapshot runs: a load and a read"))
        return;
    clut_nothing(8, 512, 321);
    palette(pal, 256, 41);
    both_load(512, 321, 256, 1, pal, mask_of(0, 0));
    snprintf(what, sizeof what, "%dx, %d threads: a held snapshot read with a load over its "
             "CLUT pending", n, threads);
    check_pool(0, old, 256, what);

    /* cut by a triangle over the next CLUT */
    palette(pal, 256, 35);
    both_load(512, 330, 256, 1, pal, mask_of(0, 0));
    palette(pal, 256, 36);
    both_load(512, 331, 256, 1, pal, mask_of(0, 0));
    clut_tri(8, 600, 60, 512, 330);
    both_flat_tri(500, 300, 120, 248, 8, 128, 0, 0); /* over (512.., 331) */
    clut_tri(8, 680, 60, 512, 331);

    /* rolled back with a run held */
    palette(old, 256, 37);
    both_load(512, 340, 256, 1, old, mask_of(0, 0));
    clut_tri(8, 760, 60, 512, 340); /* cached */
    palette(pal, 256, 38);
    both_load(512, 340, 256, 1, pal, mask_of(0, 0)); /* the cache keeps the old */
    palette(pal, 256, 39);
    both_load(512, 341, 256, 1, pal, mask_of(0, 0));
    if (!both_begin("snapshot runs: rolled back"))
        return;
    clut_nothing(8, 512, 341);
    clut_nothing(4, 1020, 311);
    clut_tri(8, 840, 60, 512, 312);
    both_rollback();
    clut_tri(8, 600, 120, 512, 340); /* a hit: the old entries, saved at begin */
    clut_tri(8, 680, 120, 512, 341); /* a miss */

    snprintf(what, sizeof what, "snapshot runs at their edges, %dx, %d thread%s", n, threads,
             threads == 1 ? "" : "s");
    compare_flushed(what);
    soft->set_exact_1x(soft, 1);
    vk->set_exact_1x(vk, 1);
}

/*
 * A run's slots meeting a held snapshot's: 256 8-bit CLUTs loaded by
 * primitives that draw nothing fill the pool from its start (slots 0 to
 * 65280), all held in one run, and the 257th, by a one-pixel rectangle,
 * goes to slot 0 again on one thread at 1x (the pool goes on, policy.h,
 * "The pool"): the run is recorded first, so slot 0 ends with the 257th
 * palette, which a hit then draws with too. With a queue (four threads)
 * the full pool moves the cached 256th palette to slot 0 (PALETTE_MOVE,
 * reading slot 65280, which the run writes) and the 257th goes to slot
 * 256. The 256 recorded in one dispatch either way, and the 257th in
 * another by the time of the flush.
 */
static void snapshot_overlap(int threads)
{
    uint16_t pal[256], last[256], next_pal[256], one = 0xfefe; /* indices 254, at (0, 300) */
    jbi_vk_stats st0, st1, st2;
    char what[160];
    jbi_prim p;

    if (!both_scale(1, threads)) {
        printf("snapshot overlap: %d threads skipped, this build runs one\n", threads);
        return;
    }
    scramble();
    both_load(0, 300, 1, 1, &one, mask_of(0, 0));
    for (int y = 0; y < 257; ++y) {
        palette(pal, 256, 400 + y);
        both_load(512, y, 256, 1, pal, mask_of(0, 0));
        if (y == 255)
            memcpy(last, pal, sizeof last);
        if (y == 256)
            memcpy(next_pal, pal, sizeof next_pal);
    }
    if (!pool_from_start("snapshot overlap"))
        return;
    st0 = stats_now();
    for (int y = 0; y < 256; ++y)
        clut_nothing(8, 512, y);
    tex_rect(&p, 700, 400, 1, 1, 0, 44, 8, 0, 256, 512, 256, JBI_F_RAW, 0, 0); /* the 257th */
    both_submit(&p);
    tex_rect(&p, 702, 400, 1, 1, 0, 44, 8, 0, 256, 512, 256, JBI_F_RAW, 0, 0); /* a hit */
    both_submit(&p);
    st1 = stats_now();
    snprintf(what, sizeof what, "snapshot overlap, %d thread%s", threads, threads == 1 ? "" : "s");
    if (threads == 1) {
        check_pool(0, next_pal, 256, what);
        check_pool(65280, last, 256, what);
    } else {
        check_pool(0, last, 256, what);
        check_pool(256, next_pal, 256, what);
    }
    compare_flushed(what);
    compare_raw(702, 400, next_pal[254], what);
    st2 = stats_now();
    ++checks;
    if (st2.snapshot_dispatches - st0.snapshot_dispatches != 2) {
        snprintf(what, sizeof what, "snapshot overlap, %d threads: %llu snapshot dispatches after "
                 "the flush, want 2", threads,
                 (unsigned long long)(st2.snapshot_dispatches - st0.snapshot_dispatches));
        fail(what);
    }
    ++checks;
    if (st1.snapshots - st0.snapshots != 257 || st1.snapshot_dispatches - st0.snapshot_dispatches != 1) {
        snprintf(what, sizeof what,
                 "snapshot overlap, %d threads: %llu snapshots in %llu dispatches before the "
                 "last, want 257 in 1",
                 threads, (unsigned long long)(st1.snapshots - st0.snapshots),
                 (unsigned long long)(st1.snapshot_dispatches - st0.snapshot_dispatches));
        fail(what);
    }
}

static void test_snapshot_runs(void)
{
    uint64_t kept = rng;

    snapshot_runs(1, 1);
    snapshot_runs(1, 4);
    snapshot_runs(2, 1);
    snapshot_runs(3, 4);
    snapshot_overlap(1);
    snapshot_overlap(4);
    both_scale(1, 1);
    rng = kept; /* as test_released_snapshots */
}

static void test_pool_lifetime(void)
{
    uint16_t pal[256];

    for (int threads = 1; threads <= 4; threads += 3) {
        jbi_vk_stats st0, st1;
        char what[120];

        if (vk->set_threads(vk, threads) != threads ||
            soft->set_threads(soft, threads) != threads) {
            printf("pool lifetime: %d threads skipped, this build runs one\n", threads);
            continue;
        }
        scramble();
        for (int y = 0; y < 300; ++y) {
            palette(pal, 256, 100 + y);
            both_load(512, y, 256, 1, pal, mask_of(0, 0));
        }
        vk->clear_cache(vk);
        soft->clear_cache(soft);
        jbi_vk_stats_get(jbi_vk_from(vk), &st0);
        for (int i = 0; i < 300; ++i) {
            int x = 600 + 8 * (i % 48), y = 300 + 2 * (i / 48);

            clut_tri(8, x, y, 512, i);
            if (i % 3 == 2) {
                random_pixels(1024 * 100);
                both_load(0, 400 + (i % 12), 1024, 100, pixels, mask_of(0, 0));
            }
        }
        vk->flush(vk);
        soft->flush(soft);
        jbi_vk_stats_get(jbi_vk_from(vk), &st1);
        snprintf(what, sizeof what, "300 palettes, loads between, %d thread%s", threads,
                 threads == 1 ? "" : "s");
        compare_vram(what);
        if (st1.submits - st0.submits < 6) {
            snprintf(what, sizeof what, "300 palettes in %llu submissions: no batches in flight",
                     (unsigned long long)(st1.submits - st0.submits));
            fail(what);
        }
    }
    if (vk->set_threads(vk, 1) == 1 && soft->set_threads(soft, 1) == 1)
        pool_filled(1);
    if (vk->set_threads(vk, 4) == 4 && soft->set_threads(soft, 4) == 4)
        pool_filled(4);
    vk->set_threads(vk, 1);
    soft->set_threads(soft, 1);
}

/*
 * A triangle's clip window about its centroid (inside it), w x h 1x
 * pixels within VRAM, its rows clipped to it; and how many pixel centres
 * at scale n it covers there (up to cap), counted on the CPU from its
 * sub-pixel vertices, so that a case through a small window is known to
 * draw something.
 */
static void clip_about_centroid(jbi_prim *p, int w, int h)
{
    long long cx = 0, cy = 0;

    for (int k = 0; k < 3; ++k)
        cx += p->u.tri.qx[k], cy += p->u.tri.qy[k];
    cx = cx / 3 / 256 - w / 2;
    cy = cy / 3 / 256 - h / 2;
    cx = cx < 0 ? 0 : cx > 1023 - w ? 1023 - w : cx;
    cy = cy < 0 ? 0 : cy > 511 - h ? 511 - h : cy;
    p->clip_x0 = (int16_t)cx;
    p->clip_x1 = (int16_t)(cx + w);
    p->clip_y0 = (int16_t)cy;
    p->clip_y1 = (int16_t)(cy + h);
    p->row0 = (int16_t)(p->row0 < p->clip_y0 ? p->clip_y0 : p->row0);
    p->row1 = (int16_t)(p->row1 > p->clip_y1 ? p->clip_y1 : p->row1);
}

static long covered(const jbi_prim *p, int n, long cap)
{
    double x[3], y[3], area;
    long count = 0;

    for (int k = 0; k < 3; ++k) {
        x[k] = p->u.tri.qx[k] / 256.0;
        y[k] = p->u.tri.qy[k] / 256.0;
    }
    area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
    for (int yy = p->clip_y0 * n; yy < (p->clip_y1 + 1) * n && count < cap; ++yy)
        for (int xx = p->clip_x0 * n; xx < (p->clip_x1 + 1) * n && count < cap; ++xx) {
            double px = (xx + 0.5) / n, py = (yy + 0.5) / n;
            int in = 1;

            for (int k = 0; k < 3 && in; ++k) {
                int a = k, b = (k + 1) % 3;
                double e = (x[b] - x[a]) * (py - y[a]) - (y[b] - y[a]) * (px - x[a]);

                in = area > 0 ? e >= 0 : e <= 0;
            }
            count += in && area != 0;
        }
    return count;
}

/*
 * Perspective-correct triangles at their extremes, for spans of 1, 3, 4
 * (the default) and 64 pixels, each on a pair of backends of its own:
 * depths 1 against 2^31 - 1, a far and a near pair, equal depths; over
 * all of VRAM, slivers, a clip window cutting rows on the left (where
 * segments start at the clip) and the right; perspective attributes
 * other than the vertices' (a clipped polygon's), Gouraud colours (five
 * attributes), 4-, 8- and 15-bit texels; on one thread, and at spans 1
 * and 4 on four too. Each shape is drawn whole on one thread with the
 * two sets of depths at the extremes (1 against 2^31 - 1, and 1 and 2
 * against it) and otherwise through a small clip window about its
 * centroid, which it is checked to cover 16 pixels of at least: drawn
 * serially (each samples VRAM it writes), a whole one takes seconds on a
 * GPU.
 */
static void test_persp_extremes(void)
{
    static const int spans[] = {1, 3, 4, 64};
    static const int zs[][3] = {
        {1, 0x7fffffff, 1}, {0x7fffffff, 0x7fffffff, 1}, {65535, 1, 300}, {100, 100, 100},
        {1, 2, 0x7fffffff}, {40000, 40001, 39999},
    };
    static const int shapes[][6] = {
        {0, 0, 1023, 0, 0, 511},     {1023, 511, 0, 511, 1023, 0}, {0, 0, 1000, 3, 500, 5},
        {10, 500, 1010, 7, 1013, 9}, {-300, -50, 700, 200, 100, 450}, {300, 40, 310, 400, 290, 41},
    };
    jbi_backend *main_soft = soft, *main_vk = vk;

    for (int s = 0; s < 4; ++s) {
        jbi_config cfg;
        int scale, result;

        jbi_config_default(&cfg);
        cfg.log = on_log;
        cfg.persp_span_1x = spans[s];
        soft = jbi_soft_create(&cfg, &scale);
        vk = jbi_vk_create(&cfg, &shared_opt, &scale, &result);
        if (soft == NULL || vk == NULL) {
            fail("perspective: no backends");
            if (soft != NULL)
                soft->destroy(soft);
            if (vk != NULL)
                vk->destroy(vk);
            break;
        }
        for (int threads = 1; threads <= 4; threads += 3) {
            char what[120];

            if (threads == 4 && spans[s] != 1 && spans[s] != 4)
                continue;
            if (vk->set_threads(vk, threads) != threads ||
                soft->set_threads(soft, threads) != threads)
                continue;
            scramble();
            for (int i = 0; i < 36; ++i) {
                const int *v = shapes[i % 6];
                /* depth apart from shape and depths: every shape and every
                   set of depths gets all three */
                int uv[6], depth = (int[]){4, 8, 15}[(i % 6 + i / 6) % 3];
                jbi_prim p;

                for (int k = 0; k < 6; ++k)
                    uv[k] = below(256);
                tex_prim(&p, v, uv, depth, 64 * below(16), 256 * below(2), 16 * below(64),
                         below(512), (i & 4) ? JBI_F_GOURAUD : 0);
                p.flags |= JBI_F_PERSP;
                p.dither = (uint8_t)below(2);
                for (int k = 0; k < 3; ++k) {
                    p.u.tri.z[k] = zs[i / 6][k];
                    p.u.tri.v[k].r = below(256);
                    p.u.tri.v[k].g = below(256);
                    p.u.tri.v[k].b = below(256);
                    for (int a = 0; a < 5; ++a)
                        p.u.tri.pattr[k][a] = (uint8_t)(i & 8 ? below(256)
                                                        : a == 0 ? p.u.tri.v[k].u
                                                        : a == 1 ? p.u.tri.v[k].v
                                                        : a == 2 ? p.u.tri.v[k].r
                                                        : a == 3 ? p.u.tri.v[k].g
                                                                 : p.u.tri.v[k].b);
                }
                if (threads > 1 || (i / 6 != 0 && i / 6 != 4)) {
                    /* a clip window about the centroid, cutting rows on
                       both sides, through which it draws */
                    clip_about_centroid(&p, 90 + below(9), 40);
                    ++checks;
                    if (covered(&p, 1, 16) < 16) {
                        snprintf(what, sizeof what,
                                 "perspective extremes: shape %d's clip window covers nothing",
                                 i % 6);
                        fail(what);
                    }
                }
                both_submit(&p);
            }
            vk->flush(vk);
            soft->flush(soft);
            snprintf(what, sizeof what, "perspective extremes, span %d, %d thread%s", spans[s],
                     threads, threads == 1 ? "" : "s");
            compare_vram(what);

            /* Even after dividing out 256^2 at 1x, these W and N need
               the third word of each plane. Draw through a small window
               with a disjoint texture page, in both windings. */
            for (int i = 0; i < 2; ++i) {
                const int uv[6] = {255, 7, 33, 230, 104, 111};
                const int v[2][6] = {{0, 0, 1023, 0, 0, 511}, {0, 0, 0, 511, 1023, 0}};
                jbi_prim p;

                tex_prim(&p, v[i], uv, 15, 768, 256, 0, 0, JBI_F_GOURAUD | JBI_F_PERSP);
                for (int k = 0; k < 3; ++k) {
                    p.u.tri.z[k] = 0x7fffffff - k * 0x12345678;
                    p.u.tri.pattr[k][k + 2] = 255;
                }
                p.clip_x0 = 295;
                p.clip_x1 = 420;
                p.clip_y0 = 160;
                p.clip_y1 = 195;
                both_submit(&p);
                compare_flushed("1x perspective planes above 64 bits");
            }
            /* |D| = 2^32 in 1/256 pixel units. The smallest depth
               products straddle W = 2^38, the largest W = 2^64.
               Check each draw before the next one overwrites it. */
            for (int i = 0; i < 4; ++i) {
                static const int z[][3] = {{7, 8, 9}, {8, 8, 9}, {65535, 65535, 65534},
                                           {65536, 65536, 65534}};
                const int uv[6] = {255, 7, 33, 230, 104, 111};
                const int v[6] = {21, 33, 277, 33, 21, 289};
                jbi_prim p;

                tex_prim(&p, v, uv, 15, 768, 256, 0, 0, JBI_F_GOURAUD | JBI_F_PERSP);
                for (int k = 0; k < 3; ++k) {
                    p.u.tri.z[k] = z[i][k];
                    p.u.tri.pattr[k][k + 2] = 255;
                }
                p.clip_x0 = 30;
                p.clip_x1 = 187;
                p.clip_y0 = 40;
                p.clip_y1 = 75;
                both_submit(&p);
                compare_flushed("1x perspective plane width cutoff");
            }
            /* One wide record between two narrow ones must keep the
               general shader for all three. Leave each strip visible. */
            {
                const int uv[6] = {255, 7, 33, 230, 104, 111};
                const int v[6] = {21, 33, 277, 33, 21, 289};
                jbi_vk_stats before, after;
                jbi_prim p;

                jbi_vk_stats_get(jbi_vk_from(vk), &before);
                tex_prim(&p, v, uv, 15, 768, 256, 0, 0, JBI_F_GOURAUD | JBI_F_PERSP);
                for (int i = 0; i < 3; ++i) {
                    for (int k = 0; k < 3; ++k)
                        p.u.tri.z[k] = (i == 1 ? 100000 : 100) * (k + 1);
                    p.clip_y0 = 80 + 16 * i;
                    p.clip_y1 = p.clip_y0 + 15;
                    both_submit(&p);
                }
                compare_flushed("mixed perspective plane widths");
                jbi_vk_stats_get(jbi_vk_from(vk), &after);
                ++checks;
                if (after.persp_dispatches - before.persp_dispatches != 1)
                    fail("mixed plane widths did not share one perspective dispatch");
            }
        }
        vk->destroy(vk);
        soft->destroy(soft);
    }
    soft = main_soft;
    vk = main_vk;
}

/*
 * Textured rectangles, on one thread and on four, compared with soft:
 *   - every depth, unflipped and flipped either way and both, from u 255
 *     (256 when x-flipped), raw and modulated, semi-transparent (only
 *     texels with bit 15 blend), masked, with the palette cached and with
 *     the cache off, over texels with many transparent ones;
 *   - texture windows, a clip window cutting all four sides, one pixel,
 *     and one over all of VRAM;
 *   - rectangles sampling their own pixels, which only rows top to
 *     bottom and pixels left to right draw as soft does: one copying its
 *     left neighbour, a mirror (x-flipped over itself), one copying the
 *     row above, and a 4-bit one over its own CLUT with the cache off;
 *   - on one thread, released rectangles reading what the one before
 *     wrote and writing what it read, and with the cache off reading as
 *     their CLUT what the one before drew, placed so that a dispatch
 *     would get them wrong.
 */
static void test_textured_rects(void)
{
    static const int depths[] = {4, 8, 15};
    uint16_t pal[256];

    for (int threads = 1; threads <= 4; threads += 3) {
        char what[120];
        jbi_prim p;
        int k = 0;

        if (vk->set_threads(vk, threads) != threads ||
            soft->set_threads(soft, threads) != threads) {
            printf("textured rectangles: %d threads skipped, this build runs one\n", threads);
            continue;
        }
        scramble();
        /* texels: a quarter transparent, a quarter with bit 15 */
        for (int i = 0; i < 256 * 256; ++i) {
            int kind = below(4);

            pixels[i] = (uint16_t)(kind == 0 ? 0 : kind == 1 ? (next() | 0x8000u) : next());
        }
        both_load(0, 256, 256, 256, pixels, mask_of(0, 0));
        palette(pal, 256, 40);
        pal[3] = 0;          /* a transparent entry */
        pal[5] |= 0x8000u;   /* a semi-transparent one */
        both_load(768, 500, 256, 1, pal, mask_of(0, 0));
        vk->clear_cache(vk);
        soft->clear_cache(soft);
        for (int d = 0; d < 3; ++d)
            for (int f = 0; f < 4; ++f)
                for (int m = 0; m < 4; ++m, ++k) {
                    int x = 300 + 44 * (k % 16), y = 10 + 34 * (k / 16), flags = 0;

                    if (m & 1)
                        flags |= JBI_F_RAW;
                    if (m & 2)
                        flags |= JBI_F_SEMI;
                    tex_rect(&p, x, y, 40, 30, (k & 1) ? 255 : below(256), below(256),
                             depths[d], 0, 256, 768, 500, flags, f & 1, f >> 1);
                    p.semi_mode = (uint8_t)below(4);
                    p.u.rect.r = below(256);
                    p.u.rect.g = below(256);
                    p.u.rect.b = below(256);
                    p.check_mask = (uint8_t)(below(4) == 0);
                    p.set_mask = below(4) == 0 ? 0x8000 : 0;
                    if (k % 5 == 0) {
                        vk->set_clut_cache(vk, 0);
                        soft->set_clut_cache(soft, 0);
                    }
                    both_submit(&p);
                    if (k % 5 == 0) {
                        vk->set_clut_cache(vk, 1);
                        soft->set_clut_cache(soft, 1);
                    }
                }
        /* windows: u and v through (c & and) | or */
        tex_rect(&p, 300, 380, 100, 60, 3, 7, 15, 0, 256, 0, 0, 0, 0, 0);
        p.tex.and_x = 0xe7;
        p.tex.or_x = 0x10;
        p.tex.and_y = 0xf0;
        p.tex.or_y = 0x08;
        both_submit(&p);
        tex_rect(&p, 420, 380, 100, 60, 250, 200, 8, 0, 256, 768, 500, 0, 1, 1);
        p.tex.and_x = 0x3f;
        p.tex.and_y = 0x1f;
        both_submit(&p);
        /* clipped on every side, one pixel, all of VRAM (a 4-bit page) */
        tex_rect(&p, 540, 370, 200, 100, 10, 20, 4, 0, 256, 768, 500, 0, 1, 0);
        p.clip_x0 = 560;
        p.clip_y0 = 380;
        p.clip_x1 = 700;
        p.clip_y1 = 450;
        p.row0 = 380;
        p.row1 = 450;
        both_submit(&p);
        tex_rect(&p, 760, 400, 1, 1, 9, 9, 15, 0, 256, 0, 0, 0, 0, 0);
        both_submit(&p);
        tex_rect(&p, 0, 0, 1023, 511, 0, 0, 4, 64, 256, 768, 500, JBI_F_SEMI, 0, 0);
        p.semi_mode = 1;
        both_submit(&p);
        vk->flush(vk);
        soft->flush(soft);
        snprintf(what, sizeof what, "textured rectangles, %d thread%s", threads,
                 threads == 1 ? "" : "s");
        compare_vram(what);

        /* sampling their own pixels */
        scramble();
        tex_rect(&p, 65, 0, 200, 60, 0, 0, 15, 64, 0, 0, 0, JBI_F_RAW, 0, 0); /* reads x - 1 */
        both_submit(&p);
        tex_rect(&p, 300, 100, 128, 50, 106, 100, 15, 320, 0, 0, 0, 0, 1, 0); /* a mirror */
        both_submit(&p);
        tex_rect(&p, 500, 1, 100, 100, 52, 0, 15, 448, 0, 0, 0, 0, 0, 0); /* reads y - 1 */
        both_submit(&p);
        vk->set_clut_cache(vk, 0);
        soft->set_clut_cache(soft, 0);
        tex_rect(&p, 700, 300, 200, 150, 0, 0, 4, 704, 256, 720, 320, JBI_F_SEMI, 0, 0);
        p.semi_mode = 3;
        both_submit(&p);
        vk->set_clut_cache(vk, 1);
        soft->set_clut_cache(soft, 1);
        vk->flush(vk);
        soft->flush(soft);
        snprintf(what, sizeof what, "self-sampling textured rectangles, %d thread%s", threads,
                 threads == 1 ? "" : "s");
        compare_vram(what);
    }
    /* released rectangles with hazards between them */
    if (vk->set_threads(vk, 1) == 1 && soft->set_threads(soft, 1) == 1) {
        scramble();
        for (int i = 0; i < 24; ++i) {
            int dx = 8 * (i % 6), dy = 8 * (i / 6);
            jbi_prim p;

            /* read after write: a writes (900.., 400..), b samples it */
            both_fill(896, 400 + 2 * dy, 128, 16, (uint16_t)(0x1234 + 77 * i));
            tex_rect(&p, 900 + dx, 400 + dy, 100, 100, 0, 0, 15, 128, 0, 0, 0, 0, 0, 0);
            both_submit(&p);
            tex_rect(&p, dx, dy, 100, 100, 0, 144, 15, 896, 256, 0, 0, JBI_F_RAW, 0, 0);
            both_submit(&p);
            /* write after read: c samples (64.., 0..), d then draws there */
            tex_rect(&p, 200 + dx, 400 + dy, 100, 100, 0, 0, 15, 64, 0, 0, 0, JBI_F_RAW, 0, 0);
            both_submit(&p);
            tex_rect(&p, 100 + dx, 10 + dy, 130, 110, 0, 0, 15, 512, 0, 0, 0, 0, 1, 1);
            both_submit(&p);
        }
        vk->flush(vk);
        soft->flush(soft);
        compare_vram("released textured rectangles with hazards between them");
        /* the cache off: e writes over (512.., 480), the CLUT f then reads
           as it draws, from tiles before e's */
        vk->set_clut_cache(vk, 0);
        soft->set_clut_cache(soft, 0);
        for (int i = 0; i < 24; ++i) {
            jbi_prim p;

            both_fill(480, 464, 320, 32, (uint16_t)(0x0421 * (i + 1)));
            tex_rect(&p, 500, 470 + (i & 7), 300, 20, 0, 0, 15, 768, 256, 0, 0, JBI_F_RAW, 0,
                     0);
            both_submit(&p);
            tex_rect(&p, 8 * i, 8 * (i % 4), 100, 100, 0, 0, i & 1 ? 8 : 4, 320, 0, 512,
                     470 + (i & 7), 0, 0, 0);
            both_submit(&p);
        }
        vk->set_clut_cache(vk, 1);
        soft->set_clut_cache(soft, 1);
        vk->flush(vk);
        soft->flush(soft);
        compare_vram("released textured rectangles reading a CLUT drawn just before");
    }
    vk->set_threads(vk, 1);
    soft->set_threads(soft, 1);
}

/* ------------------------------------------------------------------------ */
/* The scaled pass */

/*
 * Above 1x everything is drawn in both passes (the scaled one into the
 * scaled plane), or one. These compare both raw planes after a flush
 * (compare_flushed); VRAM's pixels mostly come from a load at 1x before
 * configure, which fills the scaled plane from the 1x one on both
 * (soft.c, soft_configure; vk scaled.c).
 */

static void compare_planes(const char *what);

/* Both backends at scale n on `threads` threads; 0 if either is not. */
static int both_scale(int n, int threads)
{
    int a = soft->configure(soft, n, -1, threads), b = vk->configure(vk, n, -1, threads);

    return a == n && b == n && soft->threads(soft) == threads && vk->threads(vk) == threads;
}

/* Both planes of both backends, everything queued drawn. */
static void compare_flushed(const char *what)
{
    soft->flush(soft);
    vk->flush(vk);
    compare_planes(what);
    lap(what);
}

/* Both planes of both backends as the released work left them (no
   flush, compare_planes), and in each the first line's pixel, (0, 100) at
   1x and its n x n block's first scaled pixel, `first` on both. */
static void compare_raw_planes(const char *what, uint16_t first)
{
    char msg[240];

    compare_planes(what);
    for (int plane = 0; plane < 2; ++plane) {
        int w, h, n;
        uint16_t px;

        if (!vk->test->plane_size(vk, plane, &w, &h))
            continue;
        n = w / JBI_VRAM_W;
        vk->test->read_raw(vk, plane, 0, 100 * n, 1, 1, &px);
        ++checks;
        if (px != first) {
            snprintf(msg, sizeof msg, "%s: the %s plane's first line pixel is %04x, want %04x",
                     what, plane == 0 ? "1x" : "scaled", px, first);
            fail(msg);
        }
    }
}

/* round(n / d), d > 0 */
static long long round_div(long long n, long long d)
{
    long long m = 2 * n + d, q = m / (2 * d);

    return m < 0 && m % (2 * d) != 0 ? q - 1 : q;
}

static long long ext_gcd(long long a, long long b, long long *x, long long *y)
{
    long long x1, y1, g;

    if (b == 0) {
        *x = a >= 0 ? 1 : -1;
        *y = 0;
        return a >= 0 ? a : -a;
    }
    g = ext_gcd(b, a % b, &x1, &y1);
    *x = y1;
    *y = x1 - (a / b) * y1;
    return g;
}

/* Vertex i of a triangle at sub-pixel position (qx, qy) (1/256 pixels),
   its pixel the nearest one, as a precise source gives it (gp0.c). */
static void tri_at(jbi_prim *p, int i, long long qx, long long qy)
{
    p->u.tri.v[i].x = (int)round_div(qx, 256);
    p->u.tri.v[i].y = (int)round_div(qy, 256);
    p->u.tri.qx[i] = (int)qx;
    p->u.tri.qy[i] = (int)qy;
}

/* The rows a triangle's record set out (the decoder's, gp0.c: the
   pixels' rows and the sub-pixel positions', a row of margin), in the
   clip. */
static void tri_rows(jbi_prim *p)
{
    int y0 = 1 << 20, y1 = -(1 << 20);

    for (int i = 0; i < 3; ++i) {
        int a = p->u.tri.v[i].y, b = jbi_q_pixel(p->u.tri.qy[i]);

        y0 = a - 1 < y0 ? a - 1 : y0;
        y0 = b < y0 ? b : y0;
        y1 = a + 1 > y1 ? a + 1 : y1;
        y1 = b + 1 > y1 ? b + 1 : y1;
    }
    p->row0 = (int16_t)(y0 < p->clip_y0 ? p->clip_y0 : y0);
    p->row1 = (int16_t)(y1 > p->clip_y1 ? p->clip_y1 : y1);
}

/*
 * A sliver: positions P0 and P1 near (x, y) and (x + dx, y + dy) (1x
 * pixels), the step between them made primitive, and P2 the lattice
 * point at doubled area +-m (1/256 pixels squared) off the line through
 * them nearest where t (0..1) of the way along it is. With m 1 the
 * thinnest triangles there are, covering hardly a pixel; with m 512 L /
 * n (L about its length in pixels) about 1 / 128n of a pixel across, and
 * thinner by powers of two below that, covering a few scaled pixels with
 * steps near or beyond 64 bits. Their scaled values need 128 bits
 * (JBI_RM_WIDE) where attributes differ.
 */
static void sliver_m(jbi_prim *p, int x, int y, int dx, int dy, int t256, long long m)
{
    long long p0x = (long long)x * 256 + below(577) - 288, p0y = (long long)y * 256 + below(577) - 288;
    long long a = (long long)dx * 256 + below(65) - 32, b = (long long)dy * 256 + below(65) - 32;
    long long u, w, c, d, k;
    int sign = below(2) ? 1 : -1;

    if (b == 0)
        b = 1; /* else only a = +-1 would do */
    while (ext_gcd(a, b, &u, &w) != 1)
        ++a;
    c = -w * sign * m;
    d = u * sign * m;
    /* along the line to t of the way, then the lattice point there */
    k = round_div(((a * t256) / 256 - c) * a + ((b * t256) / 256 - d) * b, a * a + b * b);
    tri_at(p, 0, p0x, p0y);
    tri_at(p, 1, p0x + a, p0y + b);
    tri_at(p, 2, p0x + c + k * a, p0y + d + k * b);
}

static void sliver(jbi_prim *p, int x, int y, int dx, int dy, int t256)
{
    sliver_m(p, x, y, dx, dy, t256, 1);
}

/* An untextured Gouraud or textured triangle's state over the whole
   VRAM, its attributes (colours, texture coordinates) at random or at
   the range's ends. */
static void scaled_prim(jbi_prim *p, int textured, int depth)
{
    memset(p, 0, sizeof *p);
    p->kind = JBI_PRIM_TRI;
    p->flags = (uint8_t)(JBI_F_GOURAUD | (textured ? JBI_F_TEXTURED : 0) |
                         (below(3) == 0 ? JBI_F_SEMI : 0) |
                         (textured && below(4) == 0 ? JBI_F_RAW : 0));
    p->depth = (uint8_t)depth;
    p->semi_mode = (uint8_t)below(4);
    p->dither = (uint8_t)below(2);
    p->check_mask = (uint8_t)(below(6) == 0);
    p->set_mask = below(6) == 0 ? 0x8000 : 0;
    p->clip_x1 = 1023;
    p->clip_y1 = 511;
    p->tex.tpx = 64 * below(16);
    p->tex.tpy = 256 * below(2);
    p->tex.clut_x = 16 * below(64);
    p->tex.clut_y = below(512);
    p->tex.and_x = p->tex.and_y = 0xff;
    for (int i = 0; i < 3; ++i) {
        jbi_vertex *q = &p->u.tri.v[i];
        int ends = below(2);

        q->r = ends ? 255 * below(2) : below(256);
        q->g = ends ? 255 * below(2) : below(256);
        q->b = ends ? 255 * below(2) : below(256);
        q->u = ends ? 255 * below(2) : below(256);
        q->v = ends ? 255 * below(2) : below(256);
    }
}

/*
 * The values a scaled triangle's record gives covered pixel (x, y) before
 * they are held to their range (setup.h, "Triangles scaled"), in __int128
 * written out again; how many of a record's pixels fall below and above
 * their ranges, over its first rows (at most `budget` pixels).
 */
static void count_clamps(const jbi_htri_rec *r, long *below_lo, long *above_hi, long beyond[2],
                         long budget)
{
    int first = (r->d.mode & JBI_RM_GOURAUD) ? 0 : 3;
    int last = r->d.depth != 0 && !(r->d.mode & JBI_RM_PERSP) ? 5 : 3;

    for (int y = r->d.y0; y <= r->d.y1 && budget > 0; ++y) {
        long long yq = (long long)y * 256;
        int xl = (int)jbi_w_ceildiv64((long long)r->tx * (r->by - r->ty) +
                                          (yq - r->ty) * (r->bx - r->tx),
                                      (long long)(r->by - r->ty) * 256);
        int xr;

        if (yq < r->my)
            xr = (int)jbi_w_ceildiv64((long long)r->tx * (r->my - r->ty) +
                                          (yq - r->ty) * (r->mx - r->tx),
                                      (long long)(r->my - r->ty) * 256);
        else
            xr = (int)jbi_w_ceildiv64((long long)r->mx * (r->by - r->my) +
                                          (yq - r->my) * (r->bx - r->mx),
                                      (long long)(r->by - r->my) * 256);
        if (r->cross < 0) {
            int t = xl;
            xl = xr;
            xr = t;
        }
        xl = xl < r->d.x0 ? r->d.x0 : xl;
        xr = xr > r->d.x1 + 1 ? r->d.x1 + 1 : xr;
        for (int x = xl; x < xr && budget > 0; ++x, --budget) {
            long long dxq = (long long)x * 256 + 128 - 128 * r->n - r->ax;
            long long dyq = yq + 128 - 128 * r->n - r->ay;

            for (int k = first; k < last; ++k) {
                jbi_i128 sx = jbi_w_value(r->sx[k]), sy = jbi_w_value(r->sy[k]);
                jbi_i128 d = jbi_w_add(jbi_w_mul32(sx, (int32_t)dxq),
                                       jbi_w_mul32(sy, (int32_t)dyq));
                jbi_i128 f = jbi_w_sar(d, 8);
                jbi_i128 v = jbi_w_add(f, jbi_w_from64(((int64_t)r->a0[k] << 40) +
                                                       ((int64_t)1 << 39) + ((int64_t)1 << 20)));
                jbi_i128 imax = jbi_w_from64(INT64_MAX), imin = jbi_w_from64(INT64_MIN);

                *below_lo += jbi_w_lt(v, jbi_w_from64(r->lo[k]));
                *above_hi += jbi_w_gt(v, jbi_w_from64(r->hi[k]));
                /* 64-bit products would wrap, or the step itself not fit
                   (soft's narrow form needs none of these, raster_hires.c) */
                beyond[0] += jbi_w_ge(d, imax) || jbi_w_le(d, imin);
                beyond[1] += jbi_w_ge(sx, imax) || jbi_w_le(sx, imin);
            }
        }
    }
}

/*
 * The tiles a scaled record is counted in and the bins it is drawn in
 * hold every scaled pixel it draws, at every scale from 2 to 8, CPU only:
 * triangles with sub-pixel vertices (anywhere in the precise slack,
 * slivers of doubled area one, at and beyond VRAM's edges, clipped by
 * random windows), every covered pixel of every row by setup.h's rule
 * written out again; lines with sub-pixel ends, every pixel drawn
 * (setup.h, "Lines scaled"). Bins of every side jbi_vk_bins holds at the
 * scale, to 128 (from 8 at 2x, 16 at 3x and 4x, 32 above). The blocks
 * marked with no pixel are counted (triangles are binned by each block
 * row's span extremes, lines by each block column's minor extremes, so
 * both may mark a few).
 */
static void test_scaled_bins(void)
{
    char what[200];

    for (int n = 2; n <= JBI_MAX_SCALE; ++n) {
        long tris = 0, lines = 0, missed, drawn, marked, empty;
        jbi_pass ps;

        memset(&ps, 0, sizeof ps);
        ps.scale = n;
        for (int i = 0; i < 3000; ++i) {
            static const int spreads[] = {3, 40, 200, 3, 40, 200, 3, 1000};
            int sp = spreads[below(8)], cx = below(1300) - 150, cy = below(700) - 100;
            jbi_htri_rec r;
            jbi_prim p;

            scaled_prim(&p, 0, 0);
            if (below(4) == 0) {
                sliver(&p, cx, cy, below(2 * sp + 1) - sp, below(sp + 1) - sp / 2, below(257));
            } else {
                for (int k = 0; k < 3; ++k)
                    tri_at(&p, k, (long long)(cx + below(2 * sp + 1) - sp) * 256 + below(577) - 288,
                           (long long)(cy + below(sp + 1) - sp / 2) * 256 + below(577) - 288);
            }
            if (below(2)) {
                p.clip_x0 = (int16_t)below(1024);
                p.clip_y0 = (int16_t)below(512);
                p.clip_x1 = (int16_t)(p.clip_x0 + below(1024 - p.clip_x0));
                p.clip_y1 = (int16_t)(p.clip_y0 + below(512 - p.clip_y0));
            }
            if (!jbi_rec_htri(&r, &p, &ps))
                continue;
            ++tris;
            snprintf(what, sizeof what, "triangle (%d, %d) (%d, %d) (%d, %d)", p.u.tri.qx[0],
                     p.u.tri.qy[0], p.u.tri.qx[1], p.u.tri.qy[1], p.u.tri.qx[2], p.u.tri.qy[2]);
            cover_start(&r, n, 1, what);
            for (int y = r.d.y0; y <= r.d.y1; ++y) {
                long long yq = (long long)y * 256;
                long long ndl = (long long)r.tx * (r.by - r.ty) + (yq - r.ty) * (r.bx - r.tx);
                long long ddl = (long long)(r.by - r.ty) * 256;
                int xl = (int)(ndl / ddl + (ndl % ddl > 0)), xr; /* ceil */

                if (yq < r.my) {
                    long long nd = (long long)r.tx * (r.my - r.ty) + (yq - r.ty) * (r.mx - r.tx);
                    long long dd = (long long)(r.my - r.ty) * 256;

                    xr = (int)(nd / dd + (nd % dd > 0));
                } else {
                    long long nd = (long long)r.mx * (r.by - r.my) + (yq - r.my) * (r.bx - r.mx);
                    long long dd = (long long)(r.by - r.my) * 256;

                    xr = (int)(nd / dd + (nd % dd > 0));
                }
                if (r.cross < 0) {
                    int tmp = xl;
                    xl = xr;
                    xr = tmp;
                }
                xl = xl < r.d.x0 ? r.d.x0 : xl;
                xr = xr > r.d.x1 + 1 ? r.d.x1 + 1 : xr;
                cover_row(y, xl, xr - 1);
            }
            cover_end(0);
        }
        for (int i = 0; i < 1500; ++i) {
            jbi_hline_rec l;
            jbi_prim p;
            int v[4];

            random_line_ends(v);
            line_prim(&p, v[0], v[1], v[2], v[3], 0, 0, 1023, 511);
            for (int k = 0; k < 2; ++k) {
                p.u.line.qx[k] += below(577) - 288;
                p.u.line.qy[k] += below(577) - 288;
            }
            if (below(2)) {
                p.clip_x0 = (int16_t)below(1024);
                p.clip_y0 = (int16_t)below(512);
                p.clip_x1 = (int16_t)(p.clip_x0 + below(1024 - p.clip_x0));
                p.clip_y1 = (int16_t)(p.clip_y0 + below(512 - p.clip_y0));
            }
            if (!jbi_rec_hline(&l, &p, &ps))
                continue;
            ++lines;
            snprintf(what, sizeof what, "line (%d, %d) (%d, %d)", p.u.line.qx[0], p.u.line.qy[0],
                     p.u.line.qx[1], p.u.line.qy[1]);
            cover_start(&l, n, 1, what);
            for (int m = l.ms; m <= l.me; ++m) {
                int minor = l.major ^ 1;
                int lo = jbi_line_nearest(l.p0[minor], l.p1[minor], 2 * (int64_t)(m - l.ms) - (n - 1),
                                          2 * (int64_t)l.len, l.major == 0);

                for (int k = lo; k < lo + n; ++k) {
                    int x = l.major == 0 ? m : k, y = l.major == 0 ? k : m;

                    if (x >= l.d.x0 && x <= l.d.x1 && y >= l.d.y0 && y <= l.d.y1)
                        cover_row(y, x, x);
                }
            }
            cover_end(0);
        }
        cover_totals(&missed, &drawn, &marked, &empty);
        printf("scaled bins %dx: %ld triangles, %ld lines, %ld pixels, every one in its tiles "
               "and bins; %ld of %ld blocks marked hold none\n",
               n, tris, lines, drawn, empty, marked);
        ++checks;
        if (missed > 0 || tris < 700 || lines < 300)
            fail("scaled bins");
    }
}

/*
 * The same for rectangles and fills, in the 1x pass and the scaled pass
 * at every scale from 2 to 8, CPU only: rectangles of every size at and
 * beyond VRAM's edges, clipped by random windows, writing every pixel of
 * their bounds; fills of every size to all of VRAM, wrapping at both
 * edges, writing each 1x pixel's n x n pixels of the pass. Their blocks
 * are exactly those holding a pixel written.
 */
static void test_rect_fill_bins(void)
{
    char what[200];

    for (int n = 1; n <= JBI_MAX_SCALE; ++n) {
        long rects = 0, fills = 0, missed, drawn, marked, empty;
        jbi_pass ps;

        memset(&ps, 0, sizeof ps);
        ps.scale = n;
        for (int i = 0; i < 300; ++i) {
            static const int sizes[] = {1, 8, 40, 300, 1100};
            jbi_rect_rec r;
            jbi_prim p;

            memset(&p, 0, sizeof p);
            p.kind = JBI_PRIM_RECT;
            p.u.rect.w = 1 + below(sizes[below(5)]);
            p.u.rect.h = 1 + below(sizes[below(4)]);
            p.u.rect.x = below(1024 + p.u.rect.w) - p.u.rect.w;
            p.u.rect.y = below(512 + p.u.rect.h) - p.u.rect.h;
            p.u.rect.r = p.u.rect.g = p.u.rect.b = 100;
            p.clip_x1 = 1023;
            p.clip_y1 = 511;
            if (below(2)) {
                p.clip_x0 = (int16_t)below(1024);
                p.clip_y0 = (int16_t)below(512);
                p.clip_x1 = (int16_t)(p.clip_x0 + below(1024 - p.clip_x0));
                p.clip_y1 = (int16_t)(p.clip_y0 + below(512 - p.clip_y0));
            }
            p.row0 = (int16_t)(p.u.rect.y < 0 ? 0 : p.u.rect.y);
            p.row1 = (int16_t)(p.u.rect.y + p.u.rect.h - 1 > 511 ? 511
                                                                 : p.u.rect.y + p.u.rect.h - 1);
            if (!jbi_rec_rect(&r, &p, &ps))
                continue;
            ++rects;
            snprintf(what, sizeof what, "rectangle %d x %d at (%d, %d) in (%d, %d)-(%d, %d)",
                     p.u.rect.w, p.u.rect.h, p.u.rect.x, p.u.rect.y, p.clip_x0, p.clip_y0,
                     p.clip_x1, p.clip_y1);
            cover_start(&r, n, 1, what);
            for (int y = r.d.y0; y <= r.d.y1; ++y)
                cover_row(y, r.d.x0, r.d.x1);
            cover_end(1);
        }
        for (int i = 0; i < 300; ++i) {
            static const int sizes[] = {1, 16, 200, 1024, 1100};
            jbi_fill_rec f;
            jbi_prim p;
            int w, h;

            memset(&p, 0, sizeof p);
            p.kind = JBI_PRIM_FILL;
            p.u.fill.x = below(1024);
            p.u.fill.y = below(512);
            p.u.fill.w = below(sizes[below(5)] + 1);
            p.u.fill.h = below(sizes[below(5)] / 2 + 1);
            p.u.fill.color = 0x1234;
            jbi_rec_fill(&f, &p, &ps);
            ++fills;
            snprintf(what, sizeof what, "fill %d x %d at (%d, %d)", f.w, f.h, f.x, f.y);
            cover_start(&f, n, 1, what);
            w = f.w > JBI_VRAM_W ? JBI_VRAM_W : f.w;
            h = f.h > JBI_VRAM_H ? JBI_VRAM_H : f.h;
            for (int j = 0; w > 0 && j < h; ++j) {
                int y = (f.y + j) & (JBI_VRAM_H - 1), a = f.x & (JBI_VRAM_W - 1);
                int b = a + w - 1; /* a to b, 1x, wrapping past 1023 */

                for (int k = 0; k < n; ++k) {
                    cover_row(y * n + k, a * n, (b < JBI_VRAM_W ? b + 1 : JBI_VRAM_W) * n - 1);
                    if (b >= JBI_VRAM_W)
                        cover_row(y * n + k, 0, (b - JBI_VRAM_W + 1) * n - 1);
                }
            }
            cover_end(1);
        }
        cover_totals(&missed, &drawn, &marked, &empty);
        printf("rectangle and fill bins %dx: %ld rectangles, %ld fills, %ld pixels, exactly "
               "their tiles and bins marked\n",
               n, rects, fills, drawn);
        ++checks;
        if (missed > 0 || empty > 0 || rects < 100 || fills < 300)
            fail("rectangles' and fills' bins");
    }
}

/* Perspective-correct triangles at their extremes at scale n on
   `threads` threads (both backends there), and one pass only. A couple
   of hundred 1x pixels across at most, and clip windows about them: at
   8x a triangle drawn serially costs seconds on a GPU. */
static void scaled_persp(int n, int threads)
{
    char what[160];
    jbi_prim p;
    int windows = 0;

    for (int i = 0; i < 48; ++i) {
        static const int zs[][3] = {{1, 0x7fffffff, 1}, {0x7fffffff, 0x7fffffff, 1},
                                    {65535, 1, 300},    {100, 100, 100},
                                    {1, 2, 0x7fffffff}, {40000, 40001, 39999}};

        /* half as far across from 5x */
        int cx = below(1024), cy = below(512), r = n >= 5 ? 50 : 100;

        scaled_prim(&p, 1, (int[]){4, 8, 15}[i % 3]);
        if (i % 4 == 0) {
            sliver(&p, cx, cy, below(4 * r + 1) - 2 * r, below(2 * r + 1) - r, below(257));
        } else {
            for (int k = 0; k < 3; ++k)
                tri_at(&p, k, (long long)(cx + below(2 * r + 1) - r) * 256 + below(577) - 288,
                       (long long)(cy + below(r + 1) - r / 2) * 256 + below(577) - 288);
        }
        p.flags |= JBI_F_PERSP;
        if (i % 5 == 0)
            p.flags |= i % 10 == 0 ? JBI_F_NO_1X : JBI_F_NO_SCALED;
        for (int k = 0; k < 3; ++k) {
            p.u.tri.z[k] = zs[i % 6][k];
            for (int a = 0; a < 5; ++a)
                p.u.tri.pattr[k][a] = (uint8_t)below(256);
        }
        tri_rows(&p);
        if (i & 8 && i % 4 != 0) {
            /* a window about its centroid cutting its rows on both sides,
               used where the triangle covers 16 scaled pixels through it
               (not one whose centroid is off VRAM, or too small) */
            clip_about_centroid(&p, r * 3 / 5 + below(9), r * 4 / 5);
            if (covered(&p, n, 16) >= 16) {
                ++windows;
            } else {
                p.clip_x0 = p.clip_y0 = 0;
                p.clip_x1 = 1023;
                p.clip_y1 = 511;
                tri_rows(&p);
            }
        }
        both_submit(&p);
    }
    snprintf(what, sizeof what, "%dx, %d thread%s: perspective extremes", n, threads,
             threads == 1 ? "" : "s");
    compare_flushed(what);
    ++checks;
    if (windows < 9) { /* half of them at least */
        snprintf(what, sizeof what, "%dx: %d of 18 perspective extremes drawn through a window", n,
                 windows);
        fail(what);
    }
}

/*
 * The scaled pass's divisions and triangle routes at their edges, which
 * random streams may never hit: small deterministic draws, each checked
 * against soft (both planes, everything flushed), each asserting the case
 * it was built for, and each covering scaled pixels (set_mask over a
 * cleared plane shows which). Vulkan with every triangle forced wide
 * (parity_vk_wide_*) shares the span set-up and the column exit with
 * routed Vulkan, so only soft can catch a fault common to both.
 *   - The gradient cutoff (setup.c: JBI_RM_WIDE from 2^18 a 1x pixel):
 *     (0, 0), (1023, 1), (1022, 1) with one channel 0, 0, 255 has gy =
 *     1023 255 = 260,865, just under; the third vertex 1/256 pixel
 *     towards the second makes it 261,888, still under (the 64-bit route),
 *     and 2/256 makes it 262,919, over (the 128-bit route). The record's
 *     route is asserted. Channels 255, 255, 0 for negative gradients; the
 *     vertices moved a little in x so that every one covers samples; at
 *     2x, 3x, 5x and 8x.
 *   - A pixel only the 128-bit route gets right: red 0, 0, 255 at
 *     (257, 256), (131328, 65792), (131330, 65793) (1/256 pixels), a wide
 *     record; at 3x pixel (1539, 771) is d19f (red 31), d180 (red 0) by
 *     the 64-bit route.
 *   - floor_div_est's corrections, each needed by one pixel: at 8x the
 *     triangle (256000, 1023), (257024, 66559), (255999, 66559) has an
 *     edge whose estimate is a column high (r < 0), without whose
 *     correction pixel (8000, 32) is lost; at 3x the line from (2, 172) to
 *     (940, -63), its positions' y 44153 and -16249, has one a pixel low
 *     with r exactly d (r >= d), and pixel (1414, 163) must stay undrawn
 *     (drawn without the correction, or with r > d for r >= d).
 *   - The column exit (scaled.glsl, apply_htri): a triangle through
 *     clip windows of eight 1x pixels from a multiple of 8, so its spans
 *     are exactly an invocation's eight-pixel parts, the first to the
 *     last, and windows a 1x pixel either way of that; at 3x and 5x also
 *     windows whose record starts on a part's last pixel and ends on a
 *     part's first (at 2x and 8x its columns, multiples of n, cannot);
 *     both ends of each covered.
 *   - Lines at 3x (floor_div_est's quotients): a horizontal line 1020
 *     pixels long, red 0 to 255, undithered, whose colour quotient at
 *     ms + 2971 is exactly 1,013,760 (248 2^12 - 2048: red 31 there, 30
 *     with one less), and its reverse (exact at ms + 91); a vertical
 *     line 510 long, exact at ms + 1486, and its reverse (ms + 46). Each
 *     half a pixel off in its minor coordinate, so that every pixel's
 *     position is an exact half: the larger row along x, the smaller
 *     column along y. Soft's pixels on both sides of each transition are
 *     asserted, then Vulkan's against them.
 */
static uint16_t route_rows[8 * JBI_VRAM_W * 24];

/* Scaled pixels of the w x h 1x rectangle at (x, y) with set_mask's bit
   in soft's scaled plane, n the scale; *first and *last whether its
   first and last scaled columns have one. */
static long route_covered(int n, int x, int y, int w, int h, int *first, int *last)
{
    long count = 0;
    int sw = w * n, sh = h * n;

    *first = *last = 0;
    if ((size_t)sw * (size_t)sh > sizeof route_rows / sizeof route_rows[0])
        return -1;
    soft->test->read_raw(soft, 1, x * n, y * n, sw, sh, route_rows);
    for (int r = 0; r < sh; ++r)
        for (int c = 0; c < sw; ++c)
            if (route_rows[(size_t)r * sw + c] & 0x8000) {
                ++count;
                *first |= c == 0;
                *last |= c == sw - 1;
            }
    return count;
}

/* An untextured Gouraud triangle at sub-pixel positions q (1/256 1x
   pixels), red at its vertices r, green and blue fixed, undithered,
   opaque, set_mask on, in the clip window. */
static void route_tri(jbi_prim *p, const long long *q, const int *r, int cx0, int cy0, int cx1,
                      int cy1)
{
    memset(p, 0, sizeof *p);
    p->kind = JBI_PRIM_TRI;
    p->flags = JBI_F_GOURAUD;
    p->set_mask = 0x8000;
    p->clip_x0 = (int16_t)cx0;
    p->clip_y0 = (int16_t)cy0;
    p->clip_x1 = (int16_t)cx1;
    p->clip_y1 = (int16_t)cy1;
    for (int k = 0; k < 3; ++k) {
        tri_at(p, k, q[2 * k], q[2 * k + 1]);
        p->u.tri.v[k].r = r[k];
        p->u.tri.v[k].g = 96;
        p->u.tri.v[k].b = 160;
    }
    tri_rows(p);
}

static void route_clear(void)
{
    both_fill(0, 0, 512, 511, 0);
    both_fill(512, 0, 512, 511, 0);
    both_fill(0, 511, 512, 1, 0);
    both_fill(512, 511, 512, 1, 0);
}

static long route_counts[3]; /* narrow and wide cutoff triangles, lines */

static void scaled_route_tris(int n)
{
    char what[200];
    jbi_pass ps;

    memset(&ps, 0, sizeof ps);
    ps.scale = n;
    route_clear();
    /* the cutoff */
    for (int c = 0; c < 6; ++c) {
        int shift = c % 3, neg = c / 3, y = 4 + 4 * c, first, last;
        long long dx = 37; /* a little off the pixel grid, in x */
        long long q[6] = {dx, y * 256LL, 1023 * 256LL + dx, (y + 1) * 256LL,
                          1022 * 256LL + shift + dx, (y + 1) * 256LL};
        int red[3] = {neg ? 255 : 0, neg ? 255 : 0, neg ? 0 : 255};
        jbi_htri_rec rec;
        jbi_prim p;
        long cov;

        route_tri(&p, q, red, 0, 0, 1023, 511);
        ++checks;
        if (!jbi_rec_htri(&rec, &p, &ps)) {
            snprintf(what, sizeof what, "%dx: cutoff triangle %d has no scaled record", n, c);
            fail(what);
            continue;
        }
        if (((rec.d.mode & JBI_RM_WIDE) != 0) != (shift == 2)) {
            snprintf(what, sizeof what,
                     "%dx: cutoff triangle %d (third vertex %d/256 on, %s gradients) not routed "
                     "%s",
                     n, c, shift, neg ? "negative" : "positive", shift == 2 ? "wide" : "narrow");
            fail(what);
        }
        ++route_counts[(rec.d.mode & JBI_RM_WIDE) != 0];
        both_submit(&p);
        soft->flush(soft);
        cov = route_covered(n, 0, y - 1, 1024, 3, &first, &last);
        ++checks;
        if (cov <= 0) {
            snprintf(what, sizeof what, "%dx: cutoff triangle %d covers no scaled pixel", n, c);
            fail(what);
        }
    }
    snprintf(what, sizeof what, "%dx: triangles at the 64-bit route's gradient cutoff", n);
    compare_flushed(what);
    /* the column exit: eight 1x pixels from 8k, and one either way; and,
       at a scale where the record's columns can start on a part's last
       pixel (1x column a with a n = 7 mod 8) and end on a part's first
       (1x column b with (b + 1) n - 1 = 0 mod 8), such a window */
    route_clear();
    {
        int lo = -1, hi = -1;

        for (int a = 0; a < 8; ++a) {
            lo = (a * n) % 8 == 7 ? a : lo;
            hi = ((a + 1) * n - 1) % 8 == 0 ? a : hi;
        }
        for (int c = 0; c < 8; ++c) {
            int k = 8 + 13 * c, x0 = 8 * k + c % 3 - 1, x1 = x0 + 7, y = 40 + 12 * c;
            int first, last;
            long long q[6];
            int red[3] = {c % 2 ? 255 : 0, 128, c % 2 ? 0 : 255};
            jbi_prim p;
            long cov;

            if (c >= 6) {
                if (lo < 0 || hi < 0)
                    break;
                x0 = 8 * k + lo;
                x1 = 8 * k + 8 + hi; /* a part's first pixel, 9 to 16 1x pixels on */
            }
            q[0] = (x0 - 30) * 256LL + 77;
            q[1] = y * 256LL - 300;
            q[2] = (x0 + 40) * 256LL + 11;
            q[3] = (y + 2) * 256LL + 90;
            q[4] = (x0 - 10) * 256LL;
            q[5] = (y + 9) * 256LL + 200;
            route_tri(&p, q, red, x0, y, x1, y + 4);
            both_submit(&p);
            soft->flush(soft);
            cov = route_covered(n, x0, y, x1 - x0 + 1, 5, &first, &last);
            ++checks;
            if (cov <= 0 || !first || !last) {
                snprintf(what, sizeof what,
                         "%dx: window at 1x columns %d to %d: %ld scaled pixels, first column %s, "
                         "last %s",
                         n, x0, x1, cov, first ? "covered" : "not", last ? "covered" : "not");
                fail(what);
            }
        }
    }
    snprintf(what, sizeof what, "%dx: spans from an eight-pixel part's first pixel to the last", n);
    compare_flushed(what);
}

/* Soft's scaled pixel (x, y). */
static uint16_t route_pixel(int x, int y)
{
    uint16_t px;

    soft->test->read_raw(soft, 1, x, y, 1, 1, &px);
    return px;
}

/* On both rows the scaled gradient's remainder puts red just below
   120 at the sample, so ignoring it gives 15 instead of 14. At 3x
   the first triangle borrows over part of its box and the second
   over all of it. At 5x their roles reverse (draw.c, store_affine). */
static void scaled_affine_borrow(int n)
{
    static const int x[2][2] = {{55, 79}, {92, 132}};

    for (int k = 0; k < 2; k++) {
        int y = 24 + 24 * k, left = k ? 4185 : 4255;
        long long q[6] = {left, y * 256, k ? 7673 : 6456, y * 256, left, (y + 16) * 256};
        int red[3] = {128, k ? 116 : 75, 128};
        jbi_prim p;

        route_tri(&p, q, red, 0, 0, 1023, 511);
        both_submit(&p);
        soft->flush(soft);
        ++checks;
        if ((route_pixel(x[n == 5][k], y * n) & 31) != 14)
            fail("the affine borrow sample on soft must have red 14");
    }
}

/* The wide-only pixel (at 3x) and floor_div_est's correction arms (r < 0
   at 8x, r >= d at 3x), each by its pixel on soft, then soft's planes
   against Vulkan's (test_scaled_routes' notes). */
static void scaled_route_pixels(int n)
{
    char what[200];
    jbi_pass ps;
    jbi_prim p;

    memset(&ps, 0, sizeof ps);
    ps.scale = n;
    route_clear();
    if (n == 3) {
        static const long long q[6] = {257, 256, 131328, 65792, 131330, 65793};
        static const int red[3] = {0, 0, 255};
        jbi_htri_rec rec;
        uint16_t px;

        route_tri(&p, q, red, 0, 0, 1023, 511);
        ++checks;
        if (!jbi_rec_htri(&rec, &p, &ps) || !(rec.d.mode & JBI_RM_WIDE))
            fail("3x: the wide-only triangle's record is not wide");
        both_submit(&p);
        soft->flush(soft);
        px = route_pixel(1539, 771);
        ++checks;
        if (px != 0xd19f) {
            snprintf(what, sizeof what, "3x: the wide-only triangle's pixel (1539, 771) is %04x "
                     "on soft, want d19f", px);
            fail(what);
        }
        /* r >= d: the line's minor position at a pixel whose estimate is
           one low, with r exactly d */
        line_prim(&p, 2, 172, 940, -63, 0, 0, 1023, 511);
        p.flags = JBI_F_GOURAUD;
        p.dither = 0;
        p.check_mask = 0;
        p.set_mask = 0x8000;
        p.u.line.qy[0] = 44153;
        p.u.line.qy[1] = -16249;
        both_submit(&p);
        soft->flush(soft);
        ++checks;
        if (route_pixel(1414, 163) & 0x8000)
            fail("3x: the line from (2, 172) to (940, -63) draws pixel (1414, 163) on soft");
    } else if (n == 8) {
        /* r < 0: an edge's column estimate one high */
        static const long long q[6] = {256000, 1023, 257024, 66559, 255999, 66559};
        static const int red[3] = {0, 128, 255};

        route_tri(&p, q, red, 0, 0, 1023, 511);
        both_submit(&p);
        soft->flush(soft);
        ++checks;
        if (!(route_pixel(8000, 32) & 0x8000))
            fail("8x: the triangle at (256000, 1023) leaves pixel (8000, 32) undrawn on soft");
    } else {
        return;
    }
    snprintf(what, sizeof what, "%dx: the wide-only pixel and floor_div_est's corrections", n);
    compare_flushed(what);
}

/* Red (5 bits) of the pixel with set_mask's bit at major pixel m of a
   scaled line along `major` near minor pixel `minor`, in soft's scaled
   plane; -1 if none. */
static int route_red(int major, int m, int minor)
{
    for (int k = minor - 4; k <= minor + 4; ++k) {
        uint16_t px;

        soft->test->read_raw(soft, 1, major == 0 ? m : k, major == 0 ? k : m, 1, 1, &px);
        if (px & 0x8000)
            return px & 31;
    }
    return -1;
}

static void scaled_route_lines(void)
{
    static const struct {
        int x0, y0, x1, y1, at; /* at: the exact quotient's major offset from ms */
    } lines[] = {
        {2, 100, 1022, 100, 2971}, /* along x */
        {1022, 104, 2, 104, 91},   /* along x, reversed */
        {300, 1, 300, 511, 1486},  /* along y */
        {310, 511, 310, 1, 46},    /* along y, reversed */
    };
    const int n = 3;
    char what[200];
    jbi_pass ps;

    memset(&ps, 0, sizeof ps);
    ps.scale = n;
    route_clear();
    for (size_t i = 0; i < sizeof lines / sizeof lines[0]; ++i) {
        int along_y = lines[i].x0 == lines[i].x1, minor = along_y ? 0 : 1;
        jbi_hline_rec rec;
        jbi_prim p;

        line_prim(&p, lines[i].x0, lines[i].y0, lines[i].x1, lines[i].y1, 0, 0, 1023, 511);
        p.flags = JBI_F_GOURAUD;
        p.dither = 0;
        p.check_mask = 0;
        p.set_mask = 0x8000;
        p.u.line.v[0].r = 0;
        p.u.line.v[1].r = 255;
        for (int k = 0; k < 2; ++k) {
            p.u.line.v[k].g = p.u.line.v[k].b = 0;
            if (along_y)
                p.u.line.qx[k] += 128;
            else
                p.u.line.qy[k] += 128;
        }
        ++checks;
        if (!jbi_rec_hline(&rec, &p, &ps) || rec.major != (along_y ? 1 : 0) ||
            rec.swapped != (int)(i & 1) || rec.p0[minor] % 256 != 128 ||
            rec.p0[minor] != rec.p1[minor]) {
            snprintf(what, sizeof what, "3x: line %zu not set up as built (every position a half)",
                     i);
            fail(what);
            continue;
        }
        both_submit(&p);
        soft->flush(soft);
        {
            int m = rec.ms + lines[i].at, step = rec.swapped ? 1 : -1;
            int near = rec.p0[minor] / 256;
            int here = route_red(rec.major, m, near), before = route_red(rec.major, m + step, near);

            ++checks;
            ++route_counts[2];
            if (here != 31 || before != 30) {
                snprintf(what, sizeof what,
                         "3x: line %zu: red %d at its exact quotient (ms + %d), %d beside it; "
                         "want 31 and 30",
                         i, here, lines[i].at, before);
                fail(what);
            }
        }
    }
    compare_flushed("3x: lines at exact colour quotients and exact halves");
}

/* Paletted affine draws with identical colour planes, a constant
   tint, or a difference at just one corner. Cover both ways of
   rescaling and both pure affine and mixed perspective batches. */
static void scaled_neutral_ramps(void)
{
    static const int uv[6] = {2, 0, 181, 0, 35, 0};
    uint16_t tex[128], pal[256];

    for (int i = 0; i < 128; ++i)
        tex[i] = (uint16_t)(i * 149 + 0x5283);
    both_load(768, 256, 128, 1, tex, mask_of(0, 0));
    palette(pal, 256, 73);
    pal[3] = 0;
    pal[9] |= 0x8000;
    both_load(768, 500, 256, 1, pal, mask_of(0, 0));
    for (int mixed = 0; mixed <= 1; ++mixed) {
        both_fill(0, 0, 320, 28, 0x3241);
        for (int i = 0; i < 8 + mixed; ++i) {
            int x = i * 35, v[] = {x, 1, x + 35, 4, x + 9, 27};
            jbi_prim p;

            tex_prim(&p, v, uv, i & 1 ? 4 : 8, 768, 256, 768, 500,
                     JBI_F_GOURAUD | (i == 8 ? JBI_F_PERSP : 0));
            p.clip_x0 = (int16_t)(x + 3);
            p.clip_x1 = (int16_t)(x + 31);
            p.set_mask = i & 1 ? 0x8000 : 0;
            for (int j = 0; j < 3; ++j) {
                jbi_vertex *a = &p.u.tri.v[j];

                p.u.tri.z[j] = 31 + 73 * j;
                p.u.tri.qx[j] += 27 * j - 51;
                a->r = a->g = a->b = 238 - j * 106;
                if (i / 2 == 1)
                    a->g -= 17;
                if (i / 2 == 2 && j == 1)
                    a->b += 1;
            }
            both_submit(&p);
        }
        compare_flushed(mixed ? "mixed affine ramps" : "neutral and tinted affine ramps");
    }
}

static void test_scaled_routes(void)
{
    static const int scales[] = {2, 3, 5, 8};

    route_counts[0] = route_counts[1] = route_counts[2] = 0;
    soft->set_exact_1x(soft, 1);
    vk->set_exact_1x(vk, 1);
    for (size_t i = 0; i < sizeof scales / sizeof scales[0]; ++i) {
        if (!both_scale(scales[i], 1)) {
            fail("scaled routes: configure");
            continue;
        }
        scaled_route_tris(scales[i]);
        scaled_route_pixels(scales[i]);
        if (scales[i] == 2 || scales[i] == 3)
            scaled_neutral_ramps();
        if (scales[i] == 3 || scales[i] == 5) {
            route_clear();
            scaled_affine_borrow(scales[i]);
            compare_flushed("scaled affine gradient remainders");
        }
        if (scales[i] == 3)
            scaled_route_lines();
    }
    both_scale(1, 1);
    printf("scaled routes: %ld cutoff triangles narrow and %ld wide at 2x, 3x, 5x and 8x, "
           "spans over whole invocations and part ends, %ld lines at exact quotients, the "
           "wide-only pixel and both corrections' pixels\n",
           route_counts[0], route_counts[1], route_counts[2]);
}

/*
 * The scaled pass drawn as soft draws it, at scales 2, 3, 4, 5 and 8, on
 * one thread (the policy's queue, unsplit: a self-sampling primitive
 * queued and drawn serially in its place) and on four (split: ALONE),
 * both planes compared:
 *   - slivers with attributes at their range's ends, the 128-bit values
 *     (JBI_RM_WIDE, counted), untextured and textured at every depth:
 *     of doubled area one, and thin enough for a few covered pixels
 *     whose products pass 64 bits; from 4x, long ones found on the CPU
 *     whose steps themselves pass 64 bits at a covered pixel; and small
 *     triangles with sub-pixel vertices whose values pass their ranges'
 *     ends at the pixels' centres (the 40-bit clamps). Each counted by
 *     setup.h's rule on the CPU, in __int128;
 *   - sub-pixel vertices at the precise slack's corners about the
 *     coordinates' extremes (-2048 to 2046) and VRAM's edges, clipped
 *     (above 2x to the corner of VRAM nearest the extreme);
 *   - perspective-correct triangles at their extremes (depths 1 and
 *     2^31 - 1, slivers, clip windows, spans 1 to 64), and one pass only
 *     (JBI_F_NO_1X, JBI_F_NO_SCALED);
 *   - textured rectangles (15-bit sub-texels, flipped, u 256) and lines
 *     with sub-pixel ends, Gouraud and dithered with dithering on;
 *   - triangles and rectangles sampling their own pixels (15-bit from
 *     the scaled plane, 4-bit with the cache off over their CLUT), and at
 *     8x one over an eighth of VRAM (3.9 million scaled pixels drawn by
 *     one invocation, which must be cut into many submissions), timed;
 *     and at 8x a short, wide perspective-correct one whose every row is
 *     more than a submission holds, cut into groups of eight pixels.
 * Nothing is counted as not drawn.
 */
static void test_scaled_draw(void)
{
    static const int scales[] = {2, 3, 4, 5, 8};
    jbi_vk *v = jbi_vk_from(vk);
    long undrawn = v ? jbi_vk_unsupported_draws(v) : 0;
    char what[160];

    /* exact_1x on: nothing stale (test_scaled_stale and the scaled plane's
       test_scaled have stale tiles) */
    soft->set_exact_1x(soft, 1);
    vk->set_exact_1x(vk, 1);

    for (size_t si = 0; si < sizeof scales / sizeof scales[0]; ++si) {
        int n = scales[si];

        for (int threads = 1; threads <= 4; threads += 3) {
            long wide = 0, records = 0, lo_clamps = 0, hi_clamps = 0, beyond[2] = {0, 0};
            jbi_pass ps;
            jbi_prim p;

            memset(&ps, 0, sizeof ps);
            ps.scale = n;
            if (!both_scale(1, threads)) {
                printf("scaled: %d threads skipped, this build runs one\n", threads);
                continue;
            }
            scramble();
            if (!both_scale(n, threads)) {
                fail("scaled: configure");
                continue;
            }
            /* dithering on in both passes */
            soft->configure(soft, n, 1, threads);
            vk->configure(vk, n, 1, threads);
            for (int i = 0; i < 400; ++i) {
                jbi_htri_rec r;
                int depth = (int[]){0, 4, 8, 15}[i % 4];

                scaled_prim(&p, depth != 0, depth);
                if (i % 3 != 2) {
                    int dx = below(801) - 400, dy = below(401) - 200;
                    long long len = (long long)(dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy) + 1;

                    /* half of them a few scaled pixels' worth wide */
                    sliver_m(&p, below(1100) - 40, below(560) - 20, dx, dy, below(257),
                             i % 2 ? 1 : ((4 * 512 * len / n) >> below(7)) + 1);
                } else {
                    int cx = below(1024), cy = below(512);

                    for (int k = 0; k < 3; ++k)
                        tri_at(&p, k, (long long)(cx + below(7) - 3) * 256 + below(577) - 288,
                               (long long)(cy + below(7) - 3) * 256 + below(577) - 288);
                }
                tri_rows(&p);
                if (jbi_rec_htri(&r, &p, &ps)) {
                    ++records;
                    wide += (r.d.mode & JBI_RM_WIDE) != 0;
                    count_clamps(&r, &lo_clamps, &hi_clamps, beyond, 4096);
                }
                both_submit(&p);
            }
            snprintf(what, sizeof what, "%dx, %d thread%s: slivers and clamps", n, threads,
                     threads == 1 ? "" : "s");
            compare_flushed(what);
            /* Steps beyond 64 bits at a covered pixel need a sliver under
               2^-15 / n of a pixel across (sx = 255 2^40 / (width n)), which
               covers a scaled pixel about once in 2^15 / (L n) for a length
               of L: long ones are searched for on the CPU, and drawn. */
            /* and more, found the same way, until the slivers' products
               have passed 64 bits at 20 covered pixels (at every scale) */
            {
                long found = 0, steps[2] = {0, 0};

                for (int tries = 0; tries < 30000 &&
                                    ((n >= 4 && found < 12) || beyond[0] + steps[0] < 20);
                     ++tries) {
                    jbi_htri_rec r;
                    int dx = (700 + below(301)) * (below(2) ? 1 : -1), dy = below(401) - 200;
                    long long len = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
                    long l0 = 0, h0 = 0, b0[2] = {0, 0};

                    scaled_prim(&p, below(2), (int[]){4, 8, 15}[below(3)]);
                    if (!(p.flags & JBI_F_TEXTURED))
                        p.depth = 0;
                    sliver_m(&p, dx > 0 ? below(100) : 1000 + below(23), 100 + below(300), dx, dy,
                             below(257), 1 + below((int)(2 * len / n) + 1));
                    tri_rows(&p);
                    if (!jbi_rec_htri(&r, &p, &ps))
                        continue;
                    count_clamps(&r, &l0, &h0, b0, 1 << 20);
                    if (!(n >= 4 && found < 12 && b0[1] > 0) &&
                        !(beyond[0] + steps[0] < 20 && b0[0] > 0))
                        continue;
                    found += b0[1] > 0;
                    steps[0] += b0[0];
                    steps[1] += b0[1];
                    both_submit(&p);
                }
                beyond[0] += steps[0];
                beyond[1] += steps[1];
                snprintf(what, sizeof what, "%dx, %d thread%s: beyond 64 bits", n, threads,
                         threads == 1 ? "" : "s");
                compare_flushed(what);
            }
            if (threads == 1)
                printf("scaled %dx: %ld of %ld triangles 128-bit, %ld values held up, %ld "
                       "down; %ld with products, %ld with steps beyond 64 bits\n",
                       n, wide, records, lo_clamps, hi_clamps, beyond[0], beyond[1]);
            ++checks;
            if (wide < 40 || lo_clamps == 0 || hi_clamps == 0 || beyond[0] < 20 ||
                (n >= 4 && beyond[1] < 2))
                fail("scaled: the slivers and clamps were not reached");

            /* the coordinates' extremes and VRAM's edges */
            for (int i = 0; i < 120; ++i) {
                static const int ex[][2] = {{-2048, 0}, {2046, 0}, {0, -2048}, {0, 2046},
                                            {-1000, -400}, {1500, 900}, {0, 0}, {1023, 511}};
                const int *e = ex[i % 8];
                int corner = below(2);

                scaled_prim(&p, below(2), (int[]){4, 8, 15}[below(3)]);
                if (!(p.flags & JBI_F_TEXTURED))
                    p.depth = 0;
                for (int k = 0; k < 3; ++k) {
                    int x = e[0] + (k == 1 ? (e[0] > 0 ? -1 : 1) * below(1024) : below(3)),
                        y = e[1] + (k == 2 ? (e[1] > 0 ? -1 : 1) * below(512) : below(3));

                    tri_at(&p, k, (long long)x * 256 + (corner ? 288 : -288),
                           (long long)y * 256 + (below(2) ? 288 : -288));
                    p.u.tri.v[k].x = x;
                    p.u.tri.v[k].y = y;
                }
                if (n > 2) {
                    /* Above 2x only the 256 x 128 corner of VRAM nearest
                       the extreme, its outer edges VRAM's or (every other
                       one) up to 63 pixels in: whole, they are millions of
                       scaled pixels each, seconds a scale on a GPU. */
                    int right = e[0] >= 512, bottom = e[1] >= 256, in = i & 1;

                    p.clip_x0 = (int16_t)(right ? 768 : in ? below(64) : 0);
                    p.clip_x1 = (int16_t)(right ? (in ? 1023 - below(64) : 1023) : 255);
                    p.clip_y0 = (int16_t)(bottom ? 384 : in ? below(64) : 0);
                    p.clip_y1 = (int16_t)(bottom ? (in ? 511 - below(64) : 511) : 127);
                } else if (i & 1) {
                    p.clip_x0 = (int16_t)below(64);
                    p.clip_y0 = (int16_t)below(64);
                    p.clip_x1 = (int16_t)(1023 - below(64));
                    p.clip_y1 = (int16_t)(511 - below(64));
                }
                tri_rows(&p);
                both_submit(&p);
            }
            snprintf(what, sizeof what, "%dx, %d thread%s: extremes", n, threads,
                     threads == 1 ? "" : "s");
            compare_flushed(what);

            scaled_persp(n, threads);

            /* textured rectangles and sub-pixel lines */
            for (int i = 0; i < 200; ++i) {
                int ends[4];

                if (i & 1) {
                    int depth = (int[]){4, 8, 15}[below(3)], fx = below(2), fy = below(2);

                    tex_rect(&p, below(1100) - 40, below(560) - 20, 1 + below(200),
                             1 + below(120), below(2) ? 255 : below(256), below(256), depth,
                             64 * below(16), 256 * below(2), 16 * below(64), below(512),
                             (below(2) ? JBI_F_SEMI : 0) | (below(3) == 0 ? JBI_F_RAW : 0), fx,
                             fy);
                    p.semi_mode = (uint8_t)below(4);
                    p.check_mask = (uint8_t)(below(6) == 0);
                    p.set_mask = below(6) == 0 ? 0x8000 : 0;
                } else {
                    random_line_ends(ends);
                    line_prim(&p, ends[0], ends[1], ends[2], ends[3], below(64), below(64),
                              1023 - below(64), 511 - below(64));
                    for (int k = 0; k < 2; ++k) {
                        p.u.line.qx[k] += below(577) - 288;
                        p.u.line.qy[k] += below(577) - 288;
                    }
                    p.row0 = (int16_t)(p.row0 - 1 < p.clip_y0 ? p.clip_y0 : p.row0 - 1);
                    p.row1 = (int16_t)(p.row1 + 1 > p.clip_y1 ? p.clip_y1 : p.row1 + 1);
                }
                both_submit(&p);
            }
            snprintf(what, sizeof what, "%dx, %d thread%s: rectangles and lines", n, threads,
                     threads == 1 ? "" : "s");
            compare_flushed(what);
        }
    }

    /* Sampling their own pixels, at 8x and 3x, timed. */
    for (int k = 0; k < 2; ++k) {
        int n = k == 0 ? 8 : 3;

        for (int threads = 1; threads <= 4; threads += 3) {
            int left[6] = {65, 0, 320, 0, 65, 255}, left_uv[6] = {0, 0, 255, 0, 0, 255};
            int pal[6] = {700, 300, 900, 300, 700, 500}, pal_uv[6] = {0, 0, 200, 0, 0, 200};
            uint64_t before, serial;
            struct timespec t0, t1;
            jbi_prim p;

            if (!both_scale(1, threads))
                continue;
            scramble();
            if (!both_scale(n, threads)) {
                fail("scaled self-sampling: configure");
                continue;
            }
            before = dispatches();
            serial = stats_now().serial_dispatches;
            timespec_get(&t0, TIME_UTC);
            /* 15-bit: scaled (x, y) reads the texel left of its 1x pixel's,
               which this triangle has drawn, in the scaled plane */
            tex_prim(&p, left, left_uv, 15, 64, 0, 0, 0, JBI_F_RAW);
            both_submit(&p);
            /* 4-bit with the cache off over its own CLUT */
            soft->set_clut_cache(soft, 0);
            vk->set_clut_cache(vk, 0);
            tex_prim(&p, pal, pal_uv, 4, 704, 256, 720, 320, JBI_F_SEMI);
            p.semi_mode = 1;
            both_submit(&p);
            soft->set_clut_cache(soft, 1);
            vk->set_clut_cache(vk, 1);
            /* a 15-bit rectangle mirroring itself */
            tex_rect(&p, 300, 100, 128, 50, 106, 100, 15, 320, 0, 0, 0, 0, 1, 0);
            both_submit(&p);
            if (n == 8) { /* an eighth of VRAM, over its own texels */
                int big[6] = {65, 0, 1023, 0, 65, 127};

                tex_prim(&p, big, left_uv, 15, 64, 0, 0, 0, JBI_F_RAW);
                both_submit(&p);
            }
            vk->flush(vk);
            vk->test->read_raw(vk, JBI_PLANE_1X, 0, 0, 1, 1, buf_b); /* waits for the device */
            timespec_get(&t1, TIME_UTC);
            snprintf(what, sizeof what, "%dx, %d thread%s: sampling their own pixels", n,
                     threads, threads == 1 ? "" : "s");
            compare_flushed(what);
            serial = stats_now().serial_dispatches - serial;
            printf("scaled self-sampling %dx, %d thread%s: %.2f s on the device, %llu "
                   "dispatches (%llu serial)\n",
                   n, threads, threads == 1 ? "" : "s",
                   (double)(t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) * 1e-9,
                   (unsigned long long)(dispatches() - before), (unsigned long long)serial);
            /* The eighth of VRAM at 8x, 3.9 million pixels for one
               invocation, some 5 s on an integrated Radeon, past Windows'
               2 s for a submission: cut into dispatches of rows, some 30
               ms of work each there (vk_state.h, JBI_VK_BATCH_WORK), about
               600 of them. */
            if (n == 8 && serial < 200) {
                snprintf(what, sizeof what,
                         "8x self-sampling an eighth of VRAM in %llu serial dispatches, not cut",
                         (unsigned long long)serial);
                fail(what);
            }
        }
    }

    /* At 8x, at the budget every submission has (JBI_VK_BATCH_WORK), a
       short, wide perspective-correct triangle over its own texels: each
       scaled row, 5,600 pixels of 700 groups of eight at 8 x 256 x 4 x 8
       units each, is three submissions' worth, cut into dispatches of
       groups (draw.c, draw_serial), and must be soft's. */
    for (int threads = 1; threads <= 4; threads += 3) {
        int wide[6] = {65, 300, 765, 300, 65, 303}, wide_uv[6] = {0, 44, 255, 44, 0, 47};
        uint64_t serial;
        jbi_prim p;

        if (!both_scale(1, threads))
            continue;
        scramble();
        if (!both_scale(8, threads)) {
            fail("scaled self-sampling perspective: configure");
            continue;
        }
        serial = stats_now().serial_dispatches;
        tex_prim(&p, wide, wide_uv, 15, 64, 256, 0, 0, JBI_F_RAW | JBI_F_PERSP);
        p.u.tri.z[0] = 1;
        p.u.tri.z[1] = 40000;
        p.u.tri.z[2] = 300;
        both_submit(&p);
        snprintf(what, sizeof what, "8x, %d thread%s: a wide perspective-correct row over itself",
                 threads, threads == 1 ? "" : "s");
        compare_flushed(what);
        serial = stats_now().serial_dispatches - serial;
        ++checks;
        /* 3 rows of 8 scaled rows each, three dispatches a row at least */
        if (serial < 3 * 3 * 8) {
            snprintf(what, sizeof what,
                     "8x: a wide perspective-correct row over itself in %llu serial dispatches, "
                     "its rows not cut into groups",
                     (unsigned long long)serial);
            fail(what);
        }
    }

    soft->set_exact_1x(soft, 0);
    vk->set_exact_1x(vk, 0);

    ++checks;
    if (v && jbi_vk_unsupported_draws(v) != undrawn)
        fail("scaled: counted as not drawn");
    both_scale(1, 1);
}

/*
 * With exact_1x off, the scaled pass alone draws a primitive (the 1x
 * plane takes only fills: the policy's stale tiles), untextured and
 * 15-bit ones here, which read nothing stale (one sampling its own
 * pixels in the scaled plane, with no 1x record), on backends of their own:
 * what fills stale tiles in (a change of configuration, 4- and 8-bit
 * texels) the scaled plane's test_scaled checks.
 */
static void test_scaled_stale(void)
{
    jbi_backend *main_soft = soft, *main_vk = vk;
    char what[160];

    for (int threads = 1; threads <= 4; threads += 3) {
        jbi_config cfg;
        jbi_prim p;
        int scale, result;
        long undrawn;

        jbi_config_default(&cfg);
        cfg.log = on_log;
        cfg.exact_1x = 0;
        soft = jbi_soft_create(&cfg, &scale);
        vk = jbi_vk_create(&cfg, &shared_opt, &scale, &result);
        if (soft == NULL || vk == NULL) {
            fail("scaled stale: no backends");
            if (soft != NULL)
                soft->destroy(soft);
            if (vk != NULL)
                vk->destroy(vk);
            break;
        }
        undrawn = jbi_vk_unsupported_draws(jbi_vk_from(vk));
        if (both_scale(1, threads)) {
            scramble();
            if (both_scale(4, threads)) {
                random_tris(300, 0, 0, 1024, 512);
                for (int i = 0; i < 100; ++i) {
                    int ends[4];

                    random_line_ends(ends);
                    line_prim(&p, ends[0], ends[1], ends[2], ends[3], 0, 0, 1023, 511);
                    both_submit(&p);
                }
                tex_rect(&p, 500, 300, 200, 100, 0, 0, 15, 128, 256, 0, 0, 0, 0, 0);
                both_submit(&p);
                { /* sampling its own pixels in the scaled plane, with no 1x pass */
                    int left[6] = {65, 0, 320, 0, 65, 255}, left_uv[6] = {0, 0, 255, 0, 0, 255};

                    tex_prim(&p, left, left_uv, 15, 64, 0, 0, 0, JBI_F_RAW);
                    both_submit(&p);
                }
                snprintf(what, sizeof what, "4x, exact_1x off, %d thread%s", threads,
                         threads == 1 ? "" : "s");
                compare_flushed(what);
                ++checks;
                if (jbi_vk_unsupported_draws(jbi_vk_from(vk)) != undrawn)
                    fail("scaled stale: counted as not drawn");
            }
        }
        vk->destroy(vk);
        soft->destroy(soft);
    }
    soft = main_soft;
    vk = main_vk;
}

/* Perspective at its extremes with the scaled pass's spans 1, 3, 8 and
   64 (backends of their own), at 3x and 8x. */
static void test_scaled_spans(void)
{
    static const int spans[] = {1, 3, 8, 64};
    jbi_backend *main_soft = soft, *main_vk = vk;

    for (int s = 0; s < 4; ++s) {
        jbi_config cfg;
        int scale, result;

        jbi_config_default(&cfg);
        cfg.log = on_log;
        cfg.persp_span = spans[s];
        cfg.exact_1x = 1;
        soft = jbi_soft_create(&cfg, &scale);
        vk = jbi_vk_create(&cfg, &shared_opt, &scale, &result);
        if (soft == NULL || vk == NULL) {
            fail("scaled spans: no backends");
            if (soft != NULL)
                soft->destroy(soft);
            if (vk != NULL)
                vk->destroy(vk);
            break;
        }
        for (int n = 3; n <= 8; n += 5)
            for (int threads = 1; threads <= 4; threads += 3) {
                if (!both_scale(1, threads))
                    continue;
                scramble();
                if (both_scale(n, threads))
                    scaled_persp(n, threads);
            }
        vk->destroy(vk);
        soft->destroy(soft);
    }
    soft = main_soft;
    vk = main_vk;
}

/* ------------------------------------------------------------------------ */
/* Pipelines and perspective segments */

static int both_begin(const char *what);
static void both_rollback(void);

/*
 * A textured triangle about (x, y), r 1x pixels across, from the 15- or
 * 4-bit page at (768, 256) (its CLUT at (768, 500)), which the mixes
 * below never draw over: perspective-correct with persp, its depths far
 * apart so that its texels and colours are far from an affine
 * triangle's, Gouraud or not; with precise its vertices at random
 * sub-pixel positions (which the scaled pass draws), else on whole
 * pixels; clipped to the window cx0..cx1 (whole VRAM: 0, 1023).
 */
static void page_tri(jbi_prim *p, int x, int y, int r, int persp, int precise, int cx0, int cx1)
{
    static const int zs[][3] = {{200, 3000, 60000}, {65535, 300, 1}, {1, 40, 9000}};
    const int *z = zs[below(3)];
    int v[6], uv[6];

    for (int k = 0; k < 3; ++k) {
        v[2 * k] = x + below(2 * r + 1) - r;
        v[2 * k + 1] = y + below(r + 1) - r / 2;
        uv[2 * k] = below(256);
        uv[2 * k + 1] = below(256);
    }
    tex_prim(p, v, uv, below(2) ? 15 : 4, 768, 256, 768, 500,
             (persp ? JBI_F_PERSP : 0) | (below(2) ? JBI_F_GOURAUD : 0));
    p->dither = (uint8_t)below(2);
    for (int k = 0; k < 3; ++k) {
        jbi_vertex *q = &p->u.tri.v[k];

        q->r = below(256);
        q->g = below(256);
        q->b = below(256);
        p->u.tri.z[k] = z[k];
        p->u.tri.pattr[k][2] = (uint8_t)q->r;
        p->u.tri.pattr[k][3] = (uint8_t)q->g;
        p->u.tri.pattr[k][4] = (uint8_t)q->b;
        if (precise)
            tri_at(p, k, (long long)q->x * 256 + below(577) - 288,
                   (long long)q->y * 256 + below(577) - 288);
    }
    p->clip_x0 = (int16_t)cx0;
    p->clip_x1 = (int16_t)cx1;
    tri_rows(p);
}

/* A mix's primitives (a fill as JBI_PRIM_FILL with u.fill), so that one
   mix can be drawn on more than one pair of backends. */
static jbi_prim mix[64];
static int mix_n;

static void mix_add(const jbi_prim *p)
{
    if (mix_n < (int)(sizeof mix / sizeof mix[0]))
        mix[mix_n++] = *p;
}

/*
 * A mix about (x, y), each kind of record in one dispatch's tiles: an
 * affine textured triangle first, then lines, untextured triangles and
 * rectangles, a fill, and (with persp) a perspective-correct triangle
 * between them, never first or last, then another affine textured one;
 * with self also two triangles that sample their own pixels (their page
 * at (0, 0) over them: drawn serially), small, as a serial draw at 8x is
 * slow, the first perspective-correct with persp.
 */
static void make_mix(int x, int y, int persp, int self, int precise)
{
    jbi_prim p;
    int v[6];

    mix_n = 0;
    page_tri(&p, x, y, 24, 0, precise, 0, 1023);
    mix_add(&p);
    for (int i = 0; i < 6; ++i) {
        for (int k = 0; k < 3; ++k) {
            v[2 * k] = x + below(64) - 32;
            v[2 * k + 1] = y + below(48) - 24;
        }
        if (i % 3 == 0)
            line_prim(&p, v[0], v[1], v[2], v[3], 0, 0, 1023, 511);
        else if (i % 3 == 1)
            tri_prim(&p, v, 0, 0, 1023, 511);
        else
            rect_prim(&p, v[0], v[1], 1 + below(24), 1 + below(16), 0, 0, 1023, 511);
        mix_add(&p);
        if (i == 2) {
            memset(&p, 0, sizeof p);
            p.kind = JBI_PRIM_FILL;
            p.u.fill.x = x - 8;
            p.u.fill.y = y + 30;
            p.u.fill.w = 40;
            p.u.fill.h = 3;
            p.u.fill.color = (uint16_t)next();
            mix_add(&p);
        }
        if (persp && (i == 1 || i == 4)) {
            page_tri(&p, x, y, 28, 1, precise, 0, 1023);
            mix_add(&p);
        }
    }
    page_tri(&p, x, y, 24, 0, precise, 0, 1023);
    mix_add(&p);
    if (!self)
        return;
    for (int k = 0; k < 2; ++k) {
        int sx = 40 + 40 * k + below(8), sy = 40 + below(8);
        int sv[6] = {sx, sy, sx + 12, sy + 2, sx + 3, sy + 10};
        int suv[6] = {sx - 6, sy, sx + 6, sy - 3, sx, sy + 8};

        tex_prim(&p, sv, suv, 15, 0, 0, 0, 0, k == 0 && persp ? JBI_F_PERSP : 0);
        for (int j = 0; j < 3; ++j)
            p.u.tri.z[j] = (int[]){100, 4000, 30}[j];
        mix_add(&p);
    }
}

static void mix_draw(jbi_backend *a, jbi_backend *b, int strip_persp)
{
    for (int i = 0; i < mix_n; ++i) {
        jbi_prim p = mix[i];

        if (strip_persp)
            p.flags &= (uint8_t)~JBI_F_PERSP;
        for (int k = 0; k < 2; ++k) {
            jbi_backend *t = k == 0 ? a : b;

            if (t == NULL)
                continue;
            if (p.kind == JBI_PRIM_FILL)
                t->fill(t, p.u.fill.x, p.u.fill.y, p.u.fill.w, p.u.fill.h, p.u.fill.color);
            else
                t->submit(t, &p);
        }
    }
}

/* The pixels by which two backends' raw planes differ. */
static long planes_differ(jbi_backend *a, jbi_backend *b, int plane)
{
    int w, h, band;
    long d = 0;

    if (!a->test->plane_size(a, plane, &w, &h))
        return 0;
    band = JBI_VRAM_W * JBI_VRAM_H / w;
    for (int y = 0; y < h; y += band) {
        int rows = h - y < band ? h - y : band;

        a->test->read_raw(a, plane, 0, y, w, rows, buf_a);
        b->test->read_raw(b, plane, 0, y, w, rows, buf_b);
        for (size_t i = 0; i < (size_t)w * rows; ++i)
            d += buf_a[i] != buf_b[i];
    }
    return d;
}

/*
 * The mixes on one pair of backends (with o's options) at scale n on
 * `threads` threads, against soft, through every route by which records
 * reach a dispatch (draw.c, "Pipelines"): on one thread at 1x released
 * runs (DRAW: drawn together at the next command) and self-sampling ones
 * drawn alone at once; queued (four threads, or above 1x one) FLUSH's
 * chunks, ALONE (four threads) or a queued serial record in its place
 * (above 1x, one thread); with a small batch_work many chunks of a few
 * records, records over too many bins drawn bins apart, and serial rows
 * cut by their groups of eight; at a checkpoint's begin (its FLUSH) and
 * after its rollback; above 1x the 1x pass (never perspective there) and
 * the scaled pass in dispatches of their own. First mixes with no
 * perspective-correct triangle, which no dispatch may give a
 * perspective-correct record (jbi_vk_stats.persp_dispatches: no tiled one
 * a pipeline with the perspective code, or the pipelines without it would
 * be made for nothing; a serial one has it always), then mixes with them,
 * which must be drawn as soft draws them.
 */
static void pipeline_mixes(int n, int threads, const char *how)
{
    jbi_vk_stats st0, st1;
    char what[200];
    int precise = n > 1 && below(2);

    if (!both_scale(1, threads))
        return;
    scramble();
    if (n > 1 && !both_scale(n, threads))
        return;
    jbi_vk_stats_get(jbi_vk_from(vk), &st0);
    for (int r = 0; r < 3; ++r) {
        make_mix(100 + 160 * r, 120 + 40 * r, 0, 1, precise);
        mix_draw(soft, vk, 0);
    }
    snprintf(what, sizeof what, "pipelines, %s, %dx, %d thread%s: no perspective", how, n,
             threads, threads == 1 ? "" : "s");
    compare_flushed(what);
    jbi_vk_stats_get(jbi_vk_from(vk), &st1);
    ++checks;
    if (st1.persp_dispatches != st0.persp_dispatches) {
        snprintf(what, sizeof what, "pipelines, %s, %dx: %llu dispatches with perspective code "
                 "for no perspective-correct record", how, n,
                 (unsigned long long)(st1.persp_dispatches - st0.persp_dispatches));
        fail(what);
    }
    for (int r = 0; r < 4; ++r) {
        make_mix(80 + 150 * r, 100 + 30 * r, 1, r % 2 == 0, precise);
        mix_draw(soft, vk, 0);
    }
    snprintf(what, sizeof what, "pipelines, %s, %dx, %d thread%s, precise %d: mixed", how, n,
             threads, threads == 1 ? "" : "s", precise);
    compare_flushed(what);
    st0 = st1;
    jbi_vk_stats_get(jbi_vk_from(vk), &st1);
    ++checks;
    if (st1.persp_dispatches == st0.persp_dispatches)
        fail("pipelines: perspective-correct records drawn with no perspective pipeline");
    /* held at begin (flushed into the saved state), drawn and dropped
       inside, then drawn after the rollback */
    make_mix(300, 200, 1, 1, precise);
    mix_draw(soft, vk, 0);
    if (both_begin("pipelines")) {
        make_mix(500, 150, 1, 1, precise);
        mix_draw(soft, vk, 0);
        snprintf(what, sizeof what, "pipelines, %s, %dx, %d thread%s: in a checkpoint", how, n,
                 threads, threads == 1 ? "" : "s");
        compare_flushed(what);
        make_mix(200, 300, 1, 0, precise);
        mix_draw(soft, vk, 0);
        both_rollback();
    }
    make_mix(400, 260, 1, 1, precise);
    mix_draw(soft, vk, 0);
    snprintf(what, sizeof what, "pipelines, %s, %dx, %d thread%s: after a rollback", how, n,
             threads, threads == 1 ? "" : "s");
    compare_flushed(what);
}

/*
 * The pipeline is the pass's own choice (draw.c, dispatch_pass): at 2x
 * with exact_1x on, one perspective-correct triangle (its page apart from
 * it, so not drawn serially) is two records in one chunk, its 1x one
 * affine (the 1x pass beside a scaled one is never perspective-correct)
 * and its scaled one perspective-correct, so of the chunk's two
 * dispatches exactly one, the scaled pass's, has the perspective code.
 * Drawn as soft draws it.
 */
static void pass_local_pipelines(void)
{
    jbi_backend *main_soft = soft, *main_vk = vk;
    int v[6] = {300, 100, 420, 130, 330, 190}, uv[6] = {0, 0, 255, 20, 30, 255};
    int scale, result, z[3] = {200, 3000, 60000};
    jbi_vk_stats st0, st1;
    jbi_config cfg;
    jbi_htri_rec h;
    jbi_pass ps;
    jbi_prim p, q;
    char what[160];

    jbi_config_default(&cfg);
    cfg.log = on_log;
    cfg.scale = 2;
    cfg.exact_1x = 1;
    soft = jbi_soft_create(&cfg, &scale);
    vk = jbi_vk_create(&cfg, &shared_opt, &scale, &result);
    if (soft == NULL || vk == NULL || !both_scale(2, 1)) {
        fail("pass-local pipelines: no backends at 2x");
    } else {
        tex_prim(&p, v, uv, 15, 768, 256, 0, 0, JBI_F_PERSP);
        for (int k = 0; k < 3; ++k)
            p.u.tri.z[k] = z[k];
        memset(&ps, 0, sizeof ps);
        ps.scale = 2;
        ps.persp = 1;
        ps.persp_span = JBI_PERSP_SPAN;
        q = p;
        q.tex.clut = NULL;
        ++checks;
        if (!jbi_rec_htri(&h, &q, &ps) || !(h.d.mode & JBI_RM_PERSP))
            fail("pass-local pipelines: the scaled record is not perspective-correct");
        scramble();
        compare_flushed("pass-local pipelines: before");
        jbi_vk_stats_get(jbi_vk_from(vk), &st0);
        both_submit(&p);
        compare_flushed("pass-local pipelines: one perspective-correct triangle at 2x");
        jbi_vk_stats_get(jbi_vk_from(vk), &st1);
        ++checks;
        if (st1.persp_dispatches - st0.persp_dispatches != 1 ||
            st1.serial_dispatches != st0.serial_dispatches ||
            st1.dispatches - st0.dispatches < 2) {
            snprintf(what, sizeof what,
                     "pass-local pipelines: %llu of %llu dispatches (%llu serial) with "
                     "perspective code, want 1 of 2",
                     (unsigned long long)(st1.persp_dispatches - st0.persp_dispatches),
                     (unsigned long long)(st1.dispatches - st0.dispatches),
                     (unsigned long long)(st1.serial_dispatches - st0.serial_dispatches));
            fail(what);
        }
    }
    if (vk != NULL)
        vk->destroy(vk);
    if (soft != NULL)
        soft->destroy(soft);
    soft = main_soft;
    vk = main_vk;
}

/*
 * Each dispatch of draw.comp gets the pipeline its records need: the
 * mixes (pipeline_mixes) on one thread and four: at 1x, 2x, 3x and 8x
 * with the default batches; at 1x, 2x and 3x with a small one
 * (batch_work 40,000: a perspective-correct triangle over two bins is
 * drawn bins apart; thousands of submissions at 8x, slow under
 * validation); and with every affine scaled triangle forced wide
 * (vk-wide's pipelines, at 2x and 8x, and at 1x, where it changes
 * nothing). That the test can tell: drawn on two soft backends with and
 * without their perspective flags, the mixes differ in the plane of the
 * perspective pass (1x at 1x, scaled above), so a perspective-correct
 * record drawn by a pipeline without that code is a difference from soft.
 * Then pass_local_pipelines: the perspective pipeline for a 2x chunk's
 * scaled pass only.
 */
static void test_persp_pipelines(void)
{
    static const int scales[] = {1, 2, 3, 8};
    jbi_backend *main_soft = soft, *main_vk = vk;

    for (int kind = 0; kind < 3; ++kind) {
        static const char *const hows[] = {"default batches", "small batches", "forced wide"};
        jbi_vk_options o = shared_opt;
        jbi_config cfg;
        int scale, result;

        jbi_config_default(&cfg);
        cfg.log = on_log;
        o.batch_work = kind == 1 ? 40000 : 0;
        o.force_wide = kind == 2;
        soft = jbi_soft_create(&cfg, &scale);
        vk = jbi_vk_create(&cfg, &o, &scale, &result);
        if (soft == NULL || vk == NULL) {
            fail("pipelines: no backends");
            if (soft != NULL)
                soft->destroy(soft);
            if (vk != NULL)
                vk->destroy(vk);
            break;
        }
        for (size_t i = 0; i < sizeof scales / sizeof scales[0]; ++i)
            for (int threads = 1; threads <= 4; threads += 3)
                if ((kind != 1 || scales[i] <= 3) && (kind != 2 || scales[i] != 3))
                    pipeline_mixes(scales[i], threads, hows[kind]);
        ++checks;
        if (jbi_vk_failed(jbi_vk_from(vk)))
            fail("pipelines: the backend failed");
        vk->destroy(vk);
        soft->destroy(soft);
    }
    soft = main_soft;
    vk = main_vk;
    pass_local_pipelines();
    /* The power: perspective flags change the mixes' pixels. */
    for (size_t i = 0; i < sizeof scales / sizeof scales[0]; ++i) {
        jbi_config cfg;
        jbi_backend *a, *b;
        int scale, n = scales[i];
        long d;
        char what[160];

        jbi_config_default(&cfg);
        cfg.scale = n;
        a = jbi_soft_create(&cfg, &scale);
        b = jbi_soft_create(&cfg, &scale);
        if (a == NULL || b == NULL) {
            fail("pipelines: no soft backends");
            if (a != NULL)
                a->destroy(a);
            if (b != NULL)
                b->destroy(b);
            continue;
        }
        for (int k = 0; k < 2; ++k) { /* both pages: a texel 0 draws nothing */
            jbi_backend *t = k == 0 ? a : b;

            for (int j = 0; j < 256 * 256; ++j)
                pixels[j] = (uint16_t)(j * 0x9e37u + (j >> 7) * 0x79b9u + 1u);
            t->load(t, 768, 256, 256, 256, pixels, mask_of(0, 0));
            t->load(t, 0, 0, 256, 256, pixels, mask_of(0, 0));
        }
        make_mix(300, 200, 1, 1, n > 1);
        mix_draw(a, NULL, 0);
        mix_draw(b, NULL, 1);
        a->flush(a);
        b->flush(b);
        d = planes_differ(a, b, n > 1 ? JBI_PLANE_SCALED : JBI_PLANE_1X);
        ++checks;
        if (d < 50) {
            snprintf(what, sizeof what,
                     "pipelines, %dx: the mix drawn affine differs by %ld pixels only", n, d);
            fail(what);
        }
        a->destroy(a);
        b->destroy(b);
    }
}

/* What the perspective segment rows of a set of triangles meet
   (persp_cases). */
typedef struct {
    long rows, inside, at_group, partial, one, clipped;
} seg_cases;

/* The first scaled column at or right of the edge a-b on the row at yq
   (1/256 scaled pixels), setup.h's rule, written out again. */
static int hedge_col(long long xa, long long ya, long long xb, long long yb, long long yq)
{
    long long n = xa * (yb - ya) + (yq - ya) * (xb - xa), d = (yb - ya) * 256;
    long long q = n / d;

    return (int)(q * d < n ? q + 1 : q); /* ceil, d > 0 */
}

/*
 * Tallies, for p's perspective-correct record in the pass of scale n with
 * segments of span pixels, the cases of draw.comp's persp_segment that its
 * rows' spans [xl, xr) (in the record's bounds) give, per group of eight
 * pixels an invocation draws: a segment starting inside a group (its A is
 * the last one's B, kept), one starting on a group's first pixel (a new
 * group: evaluated afresh), a group entered partway into a segment, a
 * last segment of one pixel after another (e = s0: B is A), and rows cut
 * by the record's bounds (a clip window).
 */
static void persp_cases(const jbi_prim *p, int n, int span, seg_cases *c)
{
    jbi_pass ps;
    int x0, x1, y0, y1;
    jbi_tri_rec r;
    jbi_htri_rec h;
    jbi_prim q = *p;

    memset(&ps, 0, sizeof ps);
    ps.scale = n;
    ps.persp = 1;
    ps.persp_span = span;
    q.tex.clut = NULL;
    if (n == 1 ? !jbi_rec_tri(&r, &q, &ps) : !jbi_rec_htri(&h, &q, &ps))
        return;
    if (!((n == 1 ? r.d.mode : h.d.mode) & JBI_RM_PERSP))
        return; /* its perspective set-up failed: affine */
    x0 = n == 1 ? r.d.x0 : h.d.x0;
    x1 = n == 1 ? r.d.x1 : h.d.x1;
    y0 = n == 1 ? r.d.y0 : h.d.y0;
    y1 = n == 1 ? r.d.y1 : h.d.y1;
    for (int y = y0; y <= y1; ++y) {
        int a, b, xl, xr, last;

        if (n == 1) {
            a = edge_col(r.tx, r.ty, r.bx, r.by, y);
            b = y < r.my ? edge_col(r.tx, r.ty, r.mx, r.my, y)
                         : edge_col(r.mx, r.my, r.bx, r.by, y);
            xl = r.cross < 0 ? b : a;
            xr = r.cross < 0 ? a : b;
        } else {
            long long yq = (long long)y * 256;

            a = hedge_col(h.tx, h.ty, h.bx, h.by, yq);
            b = yq < h.my ? hedge_col(h.tx, h.ty, h.mx, h.my, yq)
                          : hedge_col(h.mx, h.my, h.bx, h.by, yq);
            xl = h.cross < 0 ? b : a;
            xr = h.cross < 0 ? a : b;
        }
        c->clipped += (xl < x0 && xr > x0) || (xr > x1 + 1 && xl <= x1);
        xl = xl < x0 ? x0 : xl;
        xr = xr > x1 + 1 ? x1 + 1 : xr;
        if (xl >= xr)
            continue;
        ++c->rows;
        last = xl + (xr - 1 - xl) / span * span;
        for (int s = xl + span; s < xr; s += span) {
            c->inside += (s & 7) != 0;
            c->at_group += (s & 7) == 0;
        }
        for (int g = (xl + 8) & ~7; g < xr; g += 8)
            c->partial += (g - xl) % span != 0;
        c->one += last > xl && last == xr - 1;
    }
}

/* Several triangles write opposite halves of the same words in a
   single dispatch. Keep the clipped edges, texture window, STP-free
   blending and set-mask values in the comparison, including the odd
   tail of a perspective segment. */
static void opaque_pairs(int persp)
{
    static const int uv[6] = {1, 251, 237, 3, 19, 41};
    uint16_t tex[32 * 32];

    for (int i = 0; i < 32 * 32; ++i)
        tex[i] = (uint16_t)(1 + (i * 1297) % 32767);
    both_load(768, 256, 32, 32, tex, mask_of(0, 0));
    /* The second window reaches (1023, 511). Include nonzero
       offsets on both axes and the two halves of the last word. */
    for (int i = 0; i < 32 * 32; ++i)
        tex[i] = (uint16_t)(32768 - tex[i]);
    both_load(992, 480, 32, 32, tex, mask_of(0, 0));
    for (int k = 0; k < 41; ++k) {
        int x = (k * 11) % 51, y = k % 9, w = 1 + (k * 17) % 73;
        int v[6] = {x, y, x + w, y + 1, x + w / 3, y + 43};
        jbi_prim p;

        tex_prim(&p, v, uv, 15, 768, 256, 0, 0,
                 JBI_F_GOURAUD | (persp ? JBI_F_PERSP : 0) | (k & 1 ? JBI_F_SEMI : 0));
        p.tex.and_x = p.tex.and_y = 31;
        if (k & 4) {
            p.tex.tpx = 960;
            p.tex.or_x = 32;
            p.tex.or_y = 224;
        }
        p.dither = 1; /* enabled only in the 1x pass by default */
        p.clip_x0 = 3;
        p.clip_x1 = 113;
        p.semi_mode = (uint8_t)(k % 4);
        p.set_mask = k & 2 ? 0x8000 : 0;
        for (int i = 0; i < 3; ++i) {
            jbi_vertex *a = &p.u.tri.v[i];

            p.u.tri.z[i] = 41 + (k + i * 27) % 59;
            p.u.tri.qx[i] += ((k + i * 13) * 17) % 241 - 120;
            a->r = p.u.tri.pattr[i][2] = (uint8_t)(k * 13 + i * 53);
            a->g = p.u.tri.pattr[i][3] = (uint8_t)(k * 79 + i * 19);
            a->b = p.u.tri.pattr[i][4] = (uint8_t)(k * 31 + i * 89);
        }
        both_submit(&p);
    }
    compare_flushed(persp ? "opaque upload: perspective pairs" : "opaque upload: affine pairs");
}

/* Mix packed records with two, three and five perspective attributes.
   The depth part follows the last plane, including on a triangle
   whose lighting is neutral after clipping but coloured at 1x. */
static void neutral_planes(int n)
{
    enum { W = 208, H = 19, MAX_N = 3 };
    static uint32_t za[W * H * MAX_N * MAX_N], zb[W * H * MAX_N * MAX_N];
    static const uint16_t tex[] = {0x1847, 0x783e, 0x27ab, 0x3ab0, 0xc327, 0, 0x5aa5, 0x7559};
    static const int uv[] = {1, 0, 243, 0, 51, 0};
    size_t len = (size_t)W * H * n * n;
    int written = 0;

    if (soft->depth(soft, W) != JBI_CREATE_OK || vk->depth(vk, W) != JBI_CREATE_OK) {
        fail("neutral lighting: no depth plane");
    } else {
        both_load(768, 256, 8, 1, tex, mask_of(0, 0));
        both_fill(0, 0, W, H, 0x2356);
        for (int i = 0; i < 8; ++i) {
            int x = 26 * i;
            int v[] = {x, 0, x + 26, 3, x + 11, H};
            int flags = JBI_F_DEPTH | JBI_F_PERSP | (i < 6 ? JBI_F_GOURAUD : 0);
            jbi_prim p;

            tex_prim(&p, v, uv, 15, 768, 256, 0, 0, flags);
            p.tex.and_x = 7;
            p.tex.and_y = 0;
            p.clip_x0 = (int16_t)(x + 3);
            p.dither = 1;
            p.zmode = JBI_Z_VERTS;
            for (int j = 0; j < 3; ++j) {
                uint8_t *a = p.u.tri.pattr[j];

                p.u.tri.z[j] = (1 + j) * (i & 1 ? 2048 : 1);
                p.zq[j] = p.u.tri.z[j] + (i & 2 ? 7 : 0);
                p.u.tri.v[j].b = 31;
                a[2] = a[3] = a[4] = (uint8_t)(251 - j * 117);
                if ((i == 4 || i == 5) && j == 2)
                    a[3 + (i & 1)] ^= 127;
            }
            both_submit(&p);
        }
        compare_flushed("neutral lighting: colours");
        soft->depth_scanout(soft, 0, 0, W, H, za);
        vk->depth_scanout(vk, 0, 0, W, H, zb);
        ++checks;
        for (size_t i = 0; i < len; ++i)
            written |= za[i] != JBI_DEPTH_FAR;
        if (!written || memcmp(za, zb, len * sizeof *za) != 0)
            fail("neutral lighting: missing or different depths");
    }
    soft->depth(soft, 0);
    vk->depth(vk, 0);
}

/*
 * Perspective-correct segments where a value is reused (draw.comp,
 * persp_segment: each segment's end the next one's start), against soft,
 * at 1x and at 2x, 3x, 5x and 8x, with segments of 1, 3, 4, 6, 8 and 12 pixels
 * (backends of their own, the same span in both passes), on four threads
 * (queued and tiled: their page apart from them), with precise vertices
 * (sub-pixel) and without above 1x (1x draws whole pixels either way):
 * wide triangles with slanted edges over many rows, so that their spans'
 * ends fall at every column of a group of eight, a few of them through
 * clip windows whose edges cut their rows. persp_cases counts, on the
 * CPU, that the rows drawn hold every case: segments starting inside a
 * group and on its first pixel, groups entered partway into a segment
 * (but at a span of 1), last segments of one pixel, and clipped rows.
 */
static void test_persp_segments(void)
{
    static const int spans[] = {1, 3, 4, 8, 6, 12}, scales[] = {1, 2, 3, 5, 8};
    jbi_backend *main_soft = soft, *main_vk = vk;

    for (size_t s = 0; s < sizeof spans / sizeof spans[0]; ++s) {
        jbi_config cfg;
        int scale, result, span = spans[s];

        jbi_config_default(&cfg);
        cfg.log = on_log;
        cfg.persp_span = cfg.persp_span_1x = span;
        cfg.exact_1x = 1;
        soft = jbi_soft_create(&cfg, &scale);
        vk = jbi_vk_create(&cfg, &shared_opt, &scale, &result);
        if (soft == NULL || vk == NULL) {
            fail("perspective segments: no backends");
            if (soft != NULL)
                soft->destroy(soft);
            if (vk != NULL)
                vk->destroy(vk);
            break;
        }
        for (size_t i = 0; i < sizeof scales / sizeof scales[0]; ++i)
            for (int precise = 0; precise <= (scales[i] > 1); ++precise) {
                int n = scales[i];
                seg_cases c;
                char what[200];
                jbi_prim p;

                if (!both_scale(1, 4))
                    continue;
                scramble();
                if (n > 1 && !both_scale(n, 4))
                    continue;
                memset(&c, 0, sizeof c);
                /* half as large from 5x: tiled, but a whole 8x plane
                   compared each time */
                for (int k = 0; k < 8; ++k) {
                    int r = n >= 5 ? 40 : 70, x = 100 + 140 * (k % 4), y = 100 + 200 * (k / 4);
                    int lo = 1023, hi = 0;

                    page_tri(&p, x, y, r, 1, precise, 0, 1023);
                    /* wide: across twice as far as down */
                    p.u.tri.v[1].x = x + r + below(r / 2);
                    p.u.tri.qx[1] = p.u.tri.v[1].x * 256 + (precise ? below(577) - 288 : 0);
                    p.u.tri.v[1].x = (int)round_div(p.u.tri.qx[1], 256);
                    for (int j = 0; j < 3; ++j) {
                        lo = p.u.tri.v[j].x < lo ? p.u.tri.v[j].x : lo;
                        hi = p.u.tri.v[j].x > hi ? p.u.tri.v[j].x : hi;
                    }
                    if (k % 4 == 3) { /* a window cutting both ends of its rows */
                        p.clip_x0 = (int16_t)(lo + (hi - lo) / 4 + below(8));
                        p.clip_x1 = (int16_t)(hi - (hi - lo) / 4 - below(8));
                    }
                    tri_rows(&p);
                    persp_cases(&p, n, span, &c);
                    both_submit(&p);
                }
                snprintf(what, sizeof what, "perspective segments, span %d, %dx, precise %d", span,
                         n, precise);
                compare_flushed(what);
                if (n == 1 || (n == 3 && precise)) {
                    neutral_planes(n);
                    opaque_pairs(1);
                    if (span == 8)
                        opaque_pairs(0);
                }
                ++checks;
                if (c.rows < 100 || c.inside == 0 || c.at_group == 0 ||
                    (span > 1 && c.partial == 0) || c.one == 0 || c.clipped == 0) {
                    snprintf(what, sizeof what,
                             "perspective segments, span %d, %dx: %ld rows, %ld starts inside a "
                             "group, %ld at its first pixel, %ld groups entered partway, %ld "
                             "one-pixel last segments, %ld clipped rows",
                             span, n, c.rows, c.inside, c.at_group, c.partial, c.one, c.clipped);
                    fail(what);
                }
            }
        vk->destroy(vk);
        soft->destroy(soft);
    }
    soft = main_soft;
    vk = main_vk;
}

/*
 * Slide short and long spans across the boundaries between parts
 * of a row. A different lane can own a pixel in successive
 * records. Blends and mask tests read the preceding colour, and the
 * last opaque writer determines the depth, even across that handoff.
 */
static void test_row_owners(int n, int persp)
{
    uint64_t kept = rng;
    enum { W = 64, H = 24, MAX_N = 3 };
    static uint32_t za[W * H * MAX_N * MAX_N], zb[W * H * MAX_N * MAX_N];
    static const int uv[6] = {6, 0, 250, 0, 73, 0};
    static const uint16_t texels[] = {0, 0x7c00, 0x801f, 0xf800, 0x1234, 0x83e0, 0x1f, 0x3e0};
    size_t pixel_count = (size_t)W * H * n * n;

    if (!both_scale(n, 1) || soft->depth(soft, W - 7) != JBI_CREATE_OK ||
        vk->depth(vk, W - 7) != JBI_CREATE_OK) {
        fail("row owners: no depth plane");
    } else {
        int written = 0;

        both_load(768, 256, 8, 1, texels, mask_of(0, 0));
        both_fill(0, 0, W, H, 0x4210);
        for (int i = 0; i < 96; ++i) {
            int x = i * 13 % 37, w = 1 + i * 7 % 31;
            int y = i % 2 ? i % (H - 1) : 0;
            int v[6] = {x, y, x + w, y + 1, x + w / 2, y + 2 + i * 11 % (H - 1 - y)};
            jbi_prim p;

            tex_prim(&p, v, uv, 15, 768, 256, 0, 0, JBI_F_DEPTH | (persp ? JBI_F_PERSP : 0));
            p.tex.and_x = 7;
            p.tex.and_y = 0;
            p.clip_x1 = W - 1;
            if (i % 3 == 1)
                p.flags |= JBI_F_SEMI;
            p.semi_mode = (uint8_t)(i & 3);
            p.check_mask = i % 5 == 2;
            p.zmode = JBI_Z_VERTS;
            for (int k = 0; k < 3; ++k)
                p.zq[k] = p.u.tri.z[k] = 50 + 13 * i + 79 * k;
            both_submit(&p);
            /* Hand part of the same row to a rectangle or a line.
               Include lines whose minor coordinate is x, and points. */
            if (i % 3 == 0)
                rect_prim(&p, x, i % 9, w, 3, 0, 0, W - 1, H - 1);
            else if (i % 3 == 1)
                line_prim(&p, x + w, i % 7, x, 9, 0, 0, W - 1, H - 1);
            else
                line_prim(&p, x, 0, x, i / 3 % H, 0, 0, W - 1, H - 1);
            p.flags |= JBI_F_DEPTH;
            p.zmode = JBI_Z_VERTS;
            p.zq[0] = 340 + i;
            p.zq[1] = 719 - i;
            both_submit(&p);
        }
        compare_flushed("row owners: colours");
        soft->depth_scanout(soft, 0, 0, W, H, za);
        vk->depth_scanout(vk, 0, 0, W, H, zb);
        ++checks;
        for (size_t i = 0; i < pixel_count; ++i)
            written |= za[i] != JBI_DEPTH_FAR;
        if (!written)
            fail("row owners: no depths written");
        if (memcmp(za, zb, pixel_count * sizeof *za) != 0)
            fail("row owners: depths differ");
    }
    soft->depth(soft, 0);
    vk->depth(vk, 0);
    both_scale(1, 1);
    rng = kept;
}

/* An uploaded direct texture is replicated in the scaled plane.
   A write to only one plane makes the 1x shortcut invalid, even if
   every texel in both planes remains opaque. */
static void test_direct_upload(void)
{
    static const int v[6] = {2, 3, 98, 3, 2, 99};
    static const int uv[6] = {0, 0, 63, 0, 0, 63};
    uint16_t tex[32 * 32], other[32 * 32];

    if (!both_scale(3, 1)) {
        fail("direct upload: scale");
        return;
    }
    for (int i = 0; i < 32 * 32; ++i) {
        tex[i] = (uint16_t)(i + 1);
        other[i] = (uint16_t)(0x7fff - i);
    }
    for (int persp = 0; persp <= 1; ++persp) {
        jbi_prim p;

        tex_prim(&p, v, uv, 15, 768, 0, 0, 0, JBI_F_RAW | (persp ? JBI_F_PERSP : 0));
        p.tex.and_x = p.tex.and_y = 31;
        for (int i = 0; i < 3; ++i)
            p.u.tri.z[i] = 17 + 11 * i;
        both_load(768, 0, 32, 32, tex, mask_of(0, 0));
        both_submit(&p);
        compare_flushed("direct upload: identical planes");

        soft->test->write_raw(soft, JBI_PLANE_1X, 768, 0, 32, 32, other);
        vk->test->write_raw(vk, JBI_PLANE_1X, 768, 0, 32, 32, other);
        both_fill(0, 0, 128, 128, 0);
        both_submit(&p);
        compare_flushed("direct upload: changed 1x plane");
    }
    /* Queued 1x triangles see raw writes made after record setup.
       Both transparency and STP invalidate the opaque shader. */
    both_scale(1, 4);
    for (int stp = 0; stp <= 1; ++stp) {
        jbi_prim p;
        uint16_t px = stp ? 0x801f : 0;

        tex_prim(&p, v, uv, 15, 768, 0, 0, 0, JBI_F_GOURAUD | JBI_F_SEMI);
        p.u.tri.v[1].r = 199;
        p.dither = 1;
        p.tex.and_x = p.tex.and_y = 0;
        both_fill(0, 0, 128, 128, 0x3e0);
        both_load(768, 0, 32, 32, tex, mask_of(0, 0));
        compare_flushed("direct upload: before 1x draw");
        both_submit(&p);
        soft->test->write_raw(soft, JBI_PLANE_1X, 768, 0, 1, 1, &px);
        vk->test->write_raw(vk, JBI_PLANE_1X, 768, 0, 1, 1, &px);
        compare_flushed("direct upload: texture changed while queued");
    }
    both_scale(1, 1);
}

/* At 4x each 256 lines is a period of the packed bin entries.
   Cross the wrap in both short and long records, and cross the
   saturation point at 128 groups of eight. Include the pipeline
   that assigns two such groups to each workgroup. */
static void test_entry_rows(void)
{
    uint64_t kept = rng;
    static const int v[6] = {1, 241, 62, 259, 47, 284};
    static const int uv[6] = {0};
    uint16_t texel = 0x7fff;

    if (!both_scale(4, 1)) {
        fail("bin row bounds: scale");
        return;
    }
    both_load(768, 0, 1, 1, &texel, mask_of(0, 0));
    for (int persp = 0; persp <= 1; ++persp) {
        jbi_prim p;

        both_fill(0, 0, 64, 512, 0);
        if (persp) {
            tex_prim(&p, v, uv, 15, 768, 0, 0, 0, JBI_F_PERSP);
            for (int k = 0; k < 3; ++k)
                p.u.tri.z[k] = 37 + 101 * k;
            both_submit(&p);
        }
        for (int i = 0; i < 64; ++i) {
            int y = i < 32 ? 240 + i : i - 32;
            int h = i < 32 ? 1 + (i * 7) % 29 : 247 + (i % 19);

            rect_prim(&p, i, y, 1, h, 0, 0, 63, 511);
            p.flags = 0;
            p.check_mask = 0;
            p.u.rect.r = 248;
            both_submit(&p);
        }
        compare_flushed("bin row bounds: wrap and saturation");
    }
    both_scale(1, 1);
    rng = kept;
}

/*
 * The perspective-correct values' divisions (src/vk/shaders/persp.glsl:
 * estimates and exact corrections, with no 64-bit division) at the edges
 * a pixel can show, against soft, at 1x and every scale from 2x to 8x, at
 * spans of 1 and the default (4 at 1x, 8 scaled), and of 64 at 1x and 8x
 * (backends of their own, as test_persp_segments'), 15-bit texels raw,
 * each texel its u, so that a pixel shows its u's integer part. Each case
 * is a whole triangle in vertex units, the pass's positions the scale
 * times them; the pixel it is built for is asserted on soft, then both
 * planes compared:
 *   - u exactly k - 2^-16 at the first pixel of a row (an exact point at
 *     any span), which the bias, 2^-16, takes exactly to k: on the left
 *     edge halfway between vertex 0 (u k, depth 1) and 1 (u k - 1, depth
 *     65535), where u is k - 1 / (1 + 65535); M is 2^34 n^2 times the third
 *     depth, and persp.h's step 4 divides exactly, q = k 2^22 - 64 with no
 *     remainder, the case persp_quot's correction (and its >=) is there
 *     for: one short, the pixel shows k - 1. Beside it depths 65534 (u
 *     just below, so k - 1) and 65536 (just above, k), and each with the
 *     vertices in the other order (the area's other sign);
 *   - persp.h's two failures of 0.1's double evaluator
 *     (tests/persp_exact.c's counterexamples): the exact value 121 at
 *     (132, 126) of (0, 0), (242, 231), (583, 0), drawn at every scale (at
 *     the scale times that pixel), and the scaled sliver whose middle
 *     vertex, covered, is exactly 255, where W came out 0, from 2x;
 *   - the largest steps persp_step divides: u from 0 to 255 and from 255 to
 *     0 across rows of 100 pixels, depths 2^31 - 1 against 1, so that each
 *     segment's ends are up to 255 2^frac apart, at segment lengths up to 64.
 * persp_at's quotients one off show in a pixel only where the bias is used
 * up exactly, the first case; tests/vk_wide.c checks every quotient's
 * value at its bounds' edges.
 */
static void persp_div_tri(jbi_prim *p, const int *v, int u0, int u1, int u2, const int *z)
{
    static const int uv[6] = {0, 0, 0, 0, 0, 0};

    tex_prim(p, v, uv, 15, 512, 0, 0, 0, JBI_F_RAW | JBI_F_PERSP);
    for (int k = 0; k < 3; ++k) {
        p->u.tri.z[k] = z[k];
        p->u.tri.pattr[k][0] = (uint8_t)(k == 0 ? u0 : k == 1 ? u1 : u2);
        p->u.tri.pattr[k][1] = 0;
        p->u.tri.v[k].u = p->u.tri.pattr[k][0];
    }
}

/* Soft's pixel (x, y) of the pass at scale n is the texel of u. */
static void persp_div_pixel(int n, int x, int y, int u, const char *what)
{
    char msg[200];
    uint16_t px;

    soft->test->read_raw(soft, n == 1 ? JBI_PLANE_1X : JBI_PLANE_SCALED, x, y, 1, 1, &px);
    ++checks;
    if (px != (0x8000 | u)) {
        snprintf(msg, sizeof msg, "%s: soft's pixel (%d, %d) at %dx is %04x, want u %d", what, x,
                 y, n, px, u);
        fail(msg);
    }
}

/* Put a different colour at every sub-texel of u = 20 on row 8
   by drawing a steep red gradient. Sample it across one 1x pixel.
   At equal depths each scaled pixel i hits boundary i/n plus the
   bias. Raising the right depth moves each i > 0 into sub-texel
   i - 1, even when the final segment is stepped. */
static void persp_subtexels(int n)
{
    static const int src[6] = {531, 8, 533, 8, 531, 10};
    static const int uv[6] = {20, 8, 21, 8, 20, 8};
    uint16_t colours[8], samples[8];
    jbi_prim p;

    tex_prim(&p, src, uv, 15, 0, 0, 0, 0, 0);
    p.flags = JBI_F_GOURAUD;
    p.depth = 0;
    p.u.tri.v[0].r = p.u.tri.v[2].r = 16;
    p.u.tri.v[1].r = 240;
    both_submit(&p);
    soft->flush(soft);
    soft->test->read_raw(soft, JBI_PLANE_SCALED, 532 * n, 8 * n, n, 1, colours);
    for (int i = 1; i < n; ++i) {
        ++checks;
        if (colours[i] == colours[i - 1])
            fail("perspective sub-texel gradient has repeated colours");
    }
    for (int c = -1; c <= 1; ++c) {
        int x = 210 + c * 4, y = 190;
        int dst[6] = {x, y, x + 1, y, x, y + 2};

        tex_prim(&p, dst, uv, 15, 512, 0, 0, 0, JBI_F_RAW | JBI_F_PERSP);
        p.u.tri.z[0] = p.u.tri.z[2] = 512;
        p.u.tri.z[1] = 512 + 8 * c;
        both_submit(&p);
        soft->flush(soft);
        soft->test->read_raw(soft, JBI_PLANE_SCALED, x * n, y * n, n, 1, samples);
        for (int i = 0; i < n; ++i) {
            int sub = c > 0 && i > 0 ? i - 1 : i;

            ++checks;
            if (samples[i] != colours[sub])
                fail("perspective sub-texel on the wrong side of a boundary");
        }
    }
}

static void test_persp_divisions(void)
{
    static const int spans[] = {1, 0, 64};
    jbi_backend *main_soft = soft, *main_vk = vk;
    uint16_t texels[256];
    long drawn = 0;

    for (int u = 0; u < 256; ++u)
        texels[u] = (uint16_t)(0x8000 | u);
    for (int s = 0; s < 3; ++s) {
        jbi_config cfg;
        int scale, result;

        jbi_config_default(&cfg);
        cfg.log = on_log;
        cfg.persp_span = cfg.persp_span_1x = spans[s];
        cfg.exact_1x = 1;
        soft = jbi_soft_create(&cfg, &scale);
        vk = jbi_vk_create(&cfg, &shared_opt, &scale, &result);
        if (soft == NULL || vk == NULL) {
            fail("perspective divisions: no backends");
            if (soft != NULL)
                soft->destroy(soft);
            if (vk != NULL)
                vk->destroy(vk);
            break;
        }
        for (int n = 1; n <= 8; ++n) {
            char what[160];
            jbi_prim p;

            if (spans[s] == 64 && n != 1 && n != 8)
                continue;
            if (!both_scale(n, 1)) {
                fail("perspective divisions: configure");
                continue;
            }
            route_clear();
            both_load(512, 0, 256, 1, texels, mask_of(0, 0));
            /* The top left vertex has W = 2^38 or 2^64 - 2^33.
               The doubled area is 64 * 32 * 256^2 in this pass.
               Swapping two depths exercises both extremes of the
               compact denominator at an exact endpoint. */
            if ((n & (n - 1)) == 0) {
                for (int c = 0; c < 2; ++c) {
                    int x = 200 + c * 80, y = 130;
                    int v[6] = {x, y, x + 64 / n, y, x, y + 32 / n};
                    int z[3] = {c ? 32 : 0x7fffffff, c ? 0x7fffffff : 32, 64};

                    persp_div_tri(&p, v, 87, 0, 255, z);
                    both_submit(&p);
                    soft->flush(soft);
                    persp_div_pixel(n, n * x, n * y, 87, "compact denominator");
                }
            }
            if (n > 1)
                persp_subtexels(n);
            /* u at k - 2^-16 (and just below and above), k = 100 */
            for (int c = 0; c < 6; ++c) {
                static const int z1s[3] = {65535, 65534, 65536};
                int x = 700 + 10 * c, y = 300, z[3] = {1, z1s[c % 3], 300};
                int v[6] = {x, y, x, y + 2, x + 4, y + 1};

                if (c >= 3) { /* vertices 0 and 1 the other way round */
                    int t[6] = {x, y + 2, x, y, x + 4, y + 1}, zt = z[0];

                    memcpy(v, t, sizeof t);
                    z[0] = z[1];
                    z[1] = zt;
                    persp_div_tri(&p, v, 99, 100, 100, z);
                } else {
                    persp_div_tri(&p, v, 100, 99, 100, z);
                }
                both_submit(&p);
                soft->flush(soft);
                snprintf(what, sizeof what, "u at 100 - 1/%d, span %d", 1 + z1s[c % 3], spans[s]);
                persp_div_pixel(n, n * x, n * (y + 1), c % 3 == 1 ? 99 : 100, what);
            }
            /* 121 at (132, 126) */
            {
                static const int v[6] = {0, 260, 242, 491, 583, 260};
                static const int z[3] = {0x7fffffff, 0x7fffffff, 1};

                persp_div_tri(&p, v, 1, 221, 204, z);
                both_submit(&p);
                soft->flush(soft);
                snprintf(what, sizeof what, "u exactly 121, span %d", spans[s]);
                persp_div_pixel(n, n * 132, n * (260 + 126), 121, what);
            }
            /* the scaled sliver: its middle vertex 255 */
            if (n > 1) {
                static const long long q[6] = {6001, 696, 256000, 125696, 256002, 125697};
                static const int v[6] = {0, 0, 0, 0, 0, 0}, z[3] = {1, 0x7fffffff, 1};

                persp_div_tri(&p, v, 0, 255, 0, z);
                for (int k = 0; k < 3; ++k)
                    tri_at(&p, k, q[2 * k], q[2 * k + 1]);
                tri_rows(&p);
                both_submit(&p);
                soft->flush(soft);
                snprintf(what, sizeof what, "the sliver's vertex 255, span %d", spans[s]);
                persp_div_pixel(n, n * 1000, n * 491, 255, what);
            }
            /* the largest steps */
            for (int c = 0; c < 2; ++c) {
                int v[6] = {20, 20 + 40 * c, 20, 50 + 40 * c, 120, 35 + 40 * c};
                static const int z[3] = {0x7fffffff, 0x7fffffff, 1};

                persp_div_tri(&p, v, c ? 255 : 0, c ? 255 : 0, c ? 0 : 255, z);
                both_submit(&p);
            }
            snprintf(what, sizeof what, "perspective divisions' edges, span %d, %dx", spans[s], n);
            compare_flushed(what);
            ++drawn;
        }
        vk->destroy(vk);
        soft->destroy(soft);
    }
    soft = main_soft;
    vk = main_vk;
    printf("perspective divisions: %ld scale and span pairs, u at the bias's edge, 121, the "
           "sliver's 255, the largest steps\n",
           drawn);
}

/* ------------------------------------------------------------------------ */
/* Checkpoints */

static int both_begin(const char *what)
{
    int a = soft->checkpoint_begin(soft), b = vk->checkpoint_begin(vk);
    char msg[200];

    ++checks;
    if (a != 1 || b != 1) {
        snprintf(msg, sizeof msg, "%s: checkpoint_begin: soft %d, vulkan %d", what, a, b);
        fail(msg);
    }
    return a == 1 && b == 1;
}

static void both_rollback(void)
{
    soft->checkpoint_rollback(soft);
    vk->checkpoint_rollback(vk);
}

/* The raw 1x plane as it is now on soft, which a checkpoint begun just
   before has saved. */
static uint16_t at_begin[JBI_VRAM_W * JBI_VRAM_H];

static void keep_at_begin(void)
{
    soft->test->read_raw(soft, JBI_PLANE_1X, 0, 0, JBI_VRAM_W, JBI_VRAM_H, at_begin);
}

/* After a rollback, Vulkan's raw plane (nothing flushed) is what it was at
   begin, pixel for pixel, and so is soft's; then both as stored. */
static void check_restored(const char *what)
{
    char msg[200];

    for (int k = 0; k < 2; ++k) {
        jbi_backend *b = k == 0 ? soft : vk;

        b->test->read_raw(b, JBI_PLANE_1X, 0, 0, JBI_VRAM_W, JBI_VRAM_H, buf_b);
        ++checks;
        if (memcmp(at_begin, buf_b, sizeof at_begin) != 0) {
            size_t i = 0;

            while (at_begin[i] == buf_b[i])
                ++i;
            snprintf(msg, sizeof msg,
                     "%s: %s's raw plane after rollback differs from begin's at (%d, %d): "
                     "%04x, was %04x", what, k == 0 ? "soft" : "vulkan", (int)(i % JBI_VRAM_W),
                     (int)(i / JBI_VRAM_W), buf_b[i], at_begin[i]);
            fail(msg);
        }
    }
    compare_vram(what);
}

/* An 8-bit page of random indices at (0, 0), 256 x 256 texels. */
static void index_page(void)
{
    for (int i = 0; i < 128 * 256; ++i)
        pixels[i] = (uint16_t)next();
    both_load(0, 0, 128, 256, pixels, mask_of(0, 0));
}

/* Lines, rectangles, triangles, textured triangles (each with a CLUT of
   the rows at x 512, y 300..307) and fills over a box, n of them. */
static void random_work(int n)
{
    for (int i = 0; i < n; ++i) {
        if (below(5) == 0)
            clut_tri(below(2) ? 4 : 8, 600 + below(300), below(200), 512, 300 + below(8));
        else
            random_mixed(200, 100, 600, 300);
    }
}

/*
 * Checkpoints at 1x against soft's, each for one thread (every primitive
 * a DRAW, released at once and on Vulkan drawn later) and for four
 * (queued until the policy flushes): after every rollback both raw planes
 * (no flush) are what they were at begin, pixel for pixel, and equal.
 *   - work held at begin (a released or queued triangle and fill) is
 *     drawn into the saved state; work held at rollback (released or
 *     queued) is not drawn: no dispatch, its pixels gone;
 *   - palettes: a CLUT snapshotted just before begin, after a triangle
 *     over it (released or queued, so the snapshot copies its pixels),
 *     and then overwritten in VRAM; after begin grown from 16 entries to
 *     256 and a new CLUT loaded after clear_cache (each into slots after
 *     the saved palette's). After rollback the pool's
 *     slot 0 holds the 16 entries saved, a 4-bit triangle draws with them
 *     (a hit) and an 8-bit one loads 256 from the restored VRAM. Then a
 *     checkpoint begun with no cached palette: none after rollback;
 *   - a long row-by-row load pending on Vulkan at begin, with nothing
 *     else held and no palette cached; loads (one pending at rollback), overlapping copies,
 *     fills and stores in between, rolled back;
 *   - 40 begin/rollback cycles, with and without work inside and between;
 *   - batches in flight: whole-VRAM loads just before begin (the saved
 *     plane must have them) and more than six batches' worth (the
 *     backend's ring, src/vk/vk_state.h) between begin and rollback
 *     (submissions counted);
 *   - the pool rolled over across begin: 200 palettes before it (queued
 *     with four threads, released on one), 300 after, filling the pool
 *     inside the checkpoint (with four threads, flushing; on one, started
 *     again at slot 0, over the saved palette's slot); after rollback
 *     the palette cached at begin is the one a hit draws with.
 */
static void test_checkpoints(void)
{
    uint16_t pal[256], saved16[16];
    jbi_vk_stats st0, st1;
    char what[200];

    for (int threads = 1; threads <= 4; threads += 3) {
        const char *mode = threads == 1 ? "drawn at once" : "queued";

        if (vk->set_threads(vk, threads) != threads ||
            soft->set_threads(soft, threads) != threads) {
            printf("checkpoints: %d threads skipped, this build runs one\n", threads);
            continue;
        }
        scramble();
        index_page();
        for (int y = 300; y < 308; ++y) {
            palette(pal, 256, y);
            both_load(512, y, 256, 1, pal, mask_of(0, 0));
        }
        vk->clear_cache(vk);
        soft->clear_cache(soft);
        vk->flush(vk);
        soft->flush(soft);

        /* held at begin and at rollback */
        both_flat_tri(300, 20, 100, 248, 0, 0, 0, 0); /* red */
        both_fill(400, 0, 64, 32, 0x03e0);
        if (!both_begin("held work"))
            return;
        keep_at_begin();
        snprintf(what, sizeof what, "the triangle and fill held at begin, %s", mode);
        compare_raw(310, 30, 0x001f, what);
        compare_raw(410, 10, 0x03e0, what);
        both_flat_tri(300, 20, 100, 0, 0, 248, 0, 0); /* blue over it */
        both_fill(400, 0, 64, 32, 0x7fff);
        clut_tri(8, 450, 40, 512, 300);
        jbi_vk_stats_get(jbi_vk_from(vk), &st0);
        both_rollback();
        jbi_vk_stats_get(jbi_vk_from(vk), &st1);
        if (st1.dispatches != st0.dispatches) {
            snprintf(what, sizeof what, "rollback, %s: %llu dispatches for work it drops", mode,
                     (unsigned long long)(st1.dispatches - st0.dispatches));
            fail(what);
        }
        snprintf(what, sizeof what, "the work held at rollback dropped, %s", mode);
        check_restored(what);

        /* palettes before and after begin */
        both_flat_tri(500, 290, 30, 8, 248, 8, 0, 0); /* over CLUT 300's first entries */
        clut_tri(4, 600, 0, 512, 300);                /* snapshot 16, with its pixels */
        soft->test->read_raw(soft, JBI_PLANE_1X, 512, 300, 16, 1, saved16);
        both_fill(512, 300, 256, 1, 0x001f); /* the CLUT overwritten; the cache keeps it */
        clut_tri(4, 680, 0, 512, 300);
        if (!both_begin("palettes"))
            return;
        keep_at_begin();
        clut_tri(8, 760, 0, 512, 300); /* grown to 256, from the fill */
        clut_tri(4, 840, 0, 512, 300); /* a hit on the 256 */
        vk->clear_cache(vk);
        soft->clear_cache(soft);
        clut_tri(8, 600, 60, 512, 301); /* another CLUT */
        clut_tri(8, 680, 60, 512, 301);
        both_rollback();
        snprintf(what, sizeof what, "palettes after begin rolled back, %s", mode);
        check_restored(what);
        check_pool(0, saved16, 16, "the 16 entries cached at begin, back at slot 0");
        clut_tri(4, 760, 60, 512, 300); /* a hit: the 16 saved */
        clut_tri(8, 840, 60, 512, 300); /* loads 256 from the restored VRAM */
        vk->flush(vk);
        soft->flush(soft);
        snprintf(what, sizeof what, "the palette cached at begin after rollback, %s", mode);
        compare_vram(what);
        vk->clear_cache(vk);
        soft->clear_cache(soft);
        if (!both_begin("no cached palette"))
            return;
        keep_at_begin();
        clut_tri(4, 600, 120, 512, 302);
        both_rollback();
        check_restored("no cached palette at begin, rolled back");
        both_fill(512, 302, 256, 1, 0x7c00);
        clut_tri(4, 680, 120, 512, 302); /* loads again: the fill's entries */
        snprintf(what, sizeof what, "no cached palette after rollback, %s", mode);
        compare_raw(-1, -1, -1, what);

        /* loads, copies, fills and stores; a load still pending at begin
           (nothing else held, and no palette to save: the copy itself
           must record it first) */
        random_pixels(333 * 64);
        vk->flush(vk);
        soft->flush(soft);
        vk->clear_cache(vk);
        soft->clear_cache(soft);
        for (int y = 0; y < 64; ++y)
            both_load(40, 140 + y, 333, 1, pixels + 333 * y, mask_of(0, 0));
        if (!both_begin("transfers"))
            return;
        keep_at_begin();
        random_pixels(333 * 64);
        for (int y = 0; y < 64; ++y)
            both_load(5, 200 + y, 333, 1, pixels + 333 * y, mask_of(0, 0));
        both_copy(100, 100, 104, 98, 200, 100, mask_of(0, 0));
        both_copy(1000, 500, 10, 10, 100, 30, mask_of(1, 1));
        both_fill(1008, 500, 48, 20, 0x1234);
        compare_store(0, 0, 400, 300, "a store inside a checkpoint");
        for (int y = 0; y < 64; ++y)
            both_load(700, 400 + y, 77, 1, pixels + 77 * y, random_mask());
        both_rollback();
        snprintf(what, sizeof what, "loads, copies and fills rolled back, %s", mode);
        check_restored(what);

        /* repeated cycles */
        for (int c = 0; c < 40; ++c) {
            if (c % 3 == 0)
                random_work(below(40));
            if (!both_begin("cycles"))
                return;
            keep_at_begin();
            if (c % 4 != 0)
                random_work(below(60));
            if (c % 5 == 0)
                compare_store(0, 0, 1024, 512, "a cycle's store");
            if (c % 7 == 0) {
                random_pixels(64 * 64);
                both_load(below(1024), below(512), 64, 64, pixels, random_mask());
            }
            both_rollback();
            snprintf(what, sizeof what, "cycle %d, %s", c, mode);
            check_restored(what);
        }

        /* batches in flight */
        for (int i = 0; i < 3; ++i) {
            random_pixels(JBI_VRAM_W * JBI_VRAM_H);
            both_load(0, 0, JBI_VRAM_W, JBI_VRAM_H, pixels, mask_of(0, 0));
        }
        index_page();
        both_flat_tri(10, 10, 40, 8, 8, 248, 0, 0);
        jbi_vk_stats_get(jbi_vk_from(vk), &st0);
        if (!both_begin("batches in flight"))
            return;
        keep_at_begin();
        for (int i = 0; i < 16; ++i) {
            random_pixels(JBI_VRAM_W * JBI_VRAM_H);
            both_load(0, 0, JBI_VRAM_W, JBI_VRAM_H, pixels, mask_of(0, 0));
            random_work(30);
        }
        jbi_vk_stats_get(jbi_vk_from(vk), &st1);
        if (st1.submits - st0.submits < 7) {
            snprintf(what, sizeof what, "batches in flight: %llu submissions inside a checkpoint",
                     (unsigned long long)(st1.submits - st0.submits));
            fail(what);
        }
        both_rollback();
        snprintf(what, sizeof what, "more than six batches rolled back, %s", mode);
        check_restored(what);

        /* the pool rolled over across begin */
        for (int y = 0; y < 300; ++y) {
            palette(pal, 256, 500 + y);
            both_load(512, y, 256, 1, pal, mask_of(0, 0));
        }
        vk->clear_cache(vk);
        soft->clear_cache(soft);
        for (int i = 0; i < 200; ++i)
            clut_tri(8, 600 + 8 * (i % 48), 300 + 2 * (i / 48), 512, i);
        if (!both_begin("the pool across begin"))
            return;
        keep_at_begin();
        for (int i = 0; i < 300; ++i)
            clut_tri(8, 600 + 8 * (i % 48), 400 + 2 * (i / 48), 512, (i * 7) % 300);
        both_rollback();
        snprintf(what, sizeof what, "the pool rolled over inside a checkpoint, %s", mode);
        check_restored(what);
        clut_tri(8, 300, 300, 512, 199); /* a hit on the palette cached at begin */
        clut_tri(4, 380, 300, 512, 199);
        vk->flush(vk);
        soft->flush(soft);
        snprintf(what, sizeof what, "the palette cached at begin, after the pool rolled over, %s",
                 mode);
        compare_vram(what);
    }
    vk->set_threads(vk, 1);
    soft->set_threads(soft, 1);
}

/* A backend that fails the given Vulkan call; NULL with *result. */
/* A backend that fails the given Vulkan calls; NULL with *result. */
/* ------------------------------------------------------------------------ */
/* The scaled plane (2x to 8x) */

/* Both raw planes of both backends, compared pixel for pixel (nothing
   flushed or resolved), in bands of rows. */
static void compare_planes(const char *what)
{
    char msg[240];

    for (int plane = 0; plane < 2; ++plane) {
        int wa, ha, wb, hb, ea = soft->test->plane_size(soft, plane, &wa, &ha);
        int eb = vk->test->plane_size(vk, plane, &wb, &hb), band;

        ++checks;
        if (ea != eb || wa != wb || ha != hb) {
            snprintf(msg, sizeof msg, "%s: plane %d is %dx%d (%d) on soft, %dx%d (%d) on vulkan",
                     what, plane, wa, ha, ea, wb, hb, eb);
            fail(msg);
            return;
        }
        if (!ea)
            continue;
        band = JBI_VRAM_W * JBI_VRAM_H / wa;
        for (int y = 0; y < ha; y += band) {
            int rows = ha - y < band ? ha - y : band;

            soft->test->read_raw(soft, plane, 0, y, wa, rows, buf_a);
            vk->test->read_raw(vk, plane, 0, y, wa, rows, buf_b);
            if (memcmp(buf_a, buf_b, (size_t)wa * rows * 2) != 0) {
                size_t i = 0;

                while (buf_a[i] == buf_b[i])
                    ++i;
                snprintf(msg, sizeof msg,
                         "%s: the %s plane differs at (%d, %d): soft %04x, vulkan %04x", what,
                         plane == 0 ? "1x" : "scaled", (int)(i % (size_t)wa),
                         y + (int)(i / (size_t)wa), buf_a[i], buf_b[i]);
                fail(msg);
                break;
            }
        }
    }
}

/* Both backends configured alike; the scale each reports must be n. */
static void both_configure(int n, int threads, const char *what)
{
    int a = soft->configure(soft, n, -1, threads), b = vk->configure(vk, n, -1, threads);
    char msg[160];

    ++checks;
    if (a != n || b != n) {
        snprintf(msg, sizeof msg, "%s: configure at %dx: soft %d, vulkan %d", what, n, a, b);
        fail(msg);
    }
}

/* Random pixels, mask bits among them, POKEd into a rectangle of a plane
   on both (backend.h, write_raw: no mask, the other plane untouched). */
static void both_poke(int plane, int x, int y, int w, int h)
{
    random_pixels(w * h);
    soft->test->write_raw(soft, plane, x, y, w, h, pixels);
    vk->test->write_raw(vk, plane, x, y, w, h, pixels);
}

/* The whole scaled plane POKEd with random pixels, in bands, so that no
   block is one 1x pixel any more and mask bits differ inside blocks. */
static void scramble_scaled(int n)
{
    int band = JBI_VRAM_W * JBI_VRAM_H / (JBI_VRAM_W * n);

    for (int y = 0; y < JBI_VRAM_H * n; y += band)
        both_poke(JBI_PLANE_SCALED, 0, y, JBI_VRAM_W * n,
                  JBI_VRAM_H * n - y < band ? JBI_VRAM_H * n - y : band);
}

static void compare_store_1x(int x, int y, int w, int h, const char *what)
{
    char msg[200];

    x &= 1023;
    y &= 511;
    soft->store_1x(soft, x, y, w, h, buf_a);
    vk->store_1x(vk, x, y, w, h, buf_b);
    ++checks;
    if (memcmp(buf_a, buf_b, (size_t)w * h * 2) != 0) {
        snprintf(msg, sizeof msg, "%s: store_1x %dx%d at (%d, %d) differs", what, w, h, x, y);
        fail(msg);
    }
}

/*
 * The whole scaled plane POKEd in one call (more rows than one staging
 * holds above 2x: write_raw goes in bands), then read back in one call
 * (more rows than the readback buffer holds: read_raw goes in bands), on
 * both, the whole plane compared; frame_a and frame_b hold an 8x plane.
 */
static void whole_scaled_plane(int n)
{
    int w = JBI_VRAM_W * n, h = JBI_VRAM_H * n;
    uint16_t *a = (uint16_t *)frame_a, *b = (uint16_t *)frame_b;
    char msg[160];

    for (size_t i = 0; i < (size_t)w * h; ++i)
        a[i] = (uint16_t)next();
    soft->test->write_raw(soft, JBI_PLANE_SCALED, 0, 0, w, h, a);
    vk->test->write_raw(vk, JBI_PLANE_SCALED, 0, 0, w, h, a);
    memset(b, 0, (size_t)w * h * 2);
    vk->test->read_raw(vk, JBI_PLANE_SCALED, 0, 0, w, h, b);
    ++checks;
    if (memcmp(a, b, (size_t)w * h * 2) != 0) {
        size_t i = 0;

        while (a[i] == b[i])
            ++i;
        snprintf(msg, sizeof msg, "%dx: the whole scaled plane POKEd and read in one call "
                 "differs at (%d, %d)", n, (int)(i % (size_t)w), (int)(i / (size_t)w));
        fail(msg);
    }
    /* An odd rectangle across bands, inside the plane. */
    vk->test->read_raw(vk, JBI_PLANE_SCALED, 3, 5, w - 7, h - 9, b);
    soft->test->read_raw(soft, JBI_PLANE_SCALED, 3, 5, w - 7, h - 9, a);
    ++checks;
    if (memcmp(a, b, (size_t)(w - 7) * (h - 9) * 2) != 0) {
        snprintf(msg, sizeof msg, "%dx: an odd rectangle of the scaled plane read in one call",
                 n);
        fail(msg);
    }
}

/* Every transfer at scale n against soft's, both planes compared. */
static void scaled_transfers(int n, int threads)
{
    static const int xs[] = {0, 1, 2, 3, 5, 511, 1021, 1022, 1023};
    static const int ws[] = {1, 2, 3, 4, 5, 7, 33, 1023, 1024};
    static const int shifts[] = {-17, -2, -1, 0, 1, 2, 17};
    char what[160];

    both_configure(n, threads, "transfers");
    scramble();
    whole_scaled_plane(n);
    scramble_scaled(n);
    compare_planes("both planes scrambled");
    /* Loads at odd x and widths, wrapping, every mask, over blocks whose
       mask bits differ pixel by pixel: checked per scaled pixel in the
       scaled plane, per 1x pixel in the 1x one. */
    for (int check = 0; check < 2; ++check)
        for (int set = 0; set < 2; ++set)
            for (size_t a = 0; a < sizeof xs / sizeof xs[0]; ++a)
                for (size_t b = 0; b < sizeof ws / sizeof ws[0]; ++b) {
                    int y = b % 3 == 0 ? 510 : below(512), h = 1 + below(3);

                    random_pixels(ws[b] * h);
                    both_load(xs[a], y, ws[b], h, pixels, mask_of(check, set));
                }
    snprintf(what, sizeof what, "%dx: loads at odd x and widths, every mask", n);
    compare_planes(what);
    /* Neighbours in one 1x word, each its own load: at an odd scale their
       blocks share scaled words too. */
    for (int k = 0; k < 48; ++k) {
        jbi_mask m = random_mask();
        int x = 2 * below(512), y = below(512);

        random_pixels(8);
        both_load(x + 1, y, 1, 1, pixels, m);
        both_load(x, y, 1, 1, pixels + 1, m);
        both_load(x + 2, y, 3, 1, pixels + 2, m);
        both_load(x + 5, y, 2, 1, pixels + 5, m);
    }
    snprintf(what, sizeof what, "%dx: loads sharing words", n);
    compare_planes(what);
    /* Rows one at a time, as GP0 loads, merged into one dispatch a plane. */
    for (int j = 0; j < 40; ++j) {
        random_pixels(301);
        both_load(723, 490 + j, 301, 1, pixels, mask_of(j & 1, 0));
    }
    /* Copies overlapping in every direction, at odd places and sizes,
       wrapping, every mask; disjoint ones; whole rows onto themselves. */
    for (int a = 0; a < 7; ++a)
        for (int b = 0; b < 7; ++b) {
            int w = 1 + below(40), h = 1 + below(20);
            int sx = (a + b) % 3 == 0 ? 1024 - w / 2 : below(1024);
            int sy = (a + b) % 4 == 0 ? 512 - h / 2 : below(512);

            both_copy(sx, sy, sx + shifts[a], sy + shifts[b], w, h, random_mask());
        }
    both_copy(10, 40, 15, 40, 5, 9, mask_of(1, 0));
    both_copy(15, 50, 10, 50, 5, 9, mask_of(0, 1));
    both_copy(0, 0, 513, 257, 300, 200, mask_of(1, 1));
    both_copy(1, 3, 0, 0, 1024, 20, mask_of(0, 0));
    both_copy(0, 0, 1, 1, 1024, 512, mask_of(1, 0));
    snprintf(what, sizeof what, "%dx: row loads and copies", n);
    compare_planes(what);
    /* Stores average each block (rounding, the top-left mask bit). */
    compare_store(0, 0, JBI_VRAM_W, JBI_VRAM_H, "a whole store averaged");
    compare_store(1000, 500, 77, 30, "a store wrapping");
    compare_store(3, 7, 1, 1, "a one-pixel store");
    compare_store_1x(0, 0, JBI_VRAM_W, JBI_VRAM_H, "store_1x");
    /* Fills in both planes: wrapping, many queued, bit 15. */
    both_fill(1008, 100, 48, 20, 0x001f);
    both_fill(1000, 490, 64, 64, 0x7c00);
    both_fill(16, 16, 32, 32, 0x8001);
    for (int i = 0; i < 300; ++i)
        both_fill(below(1024), below(512), 1 + below(100), 1 + below(60), (uint16_t)next());
    snprintf(what, sizeof what, "%dx: fills", n);
    compare_planes(what);
    vk->flush(vk);
    soft->flush(soft);
    compare_planes(what);
    /* Scanout: 15-bit from the scaled plane, 24-bit from 1x, repeated. */
    for (int rgb24 = 0; rgb24 < 2; ++rgb24) {
        compare_scanout(0, 0, 320, 240, rgb24, 1, "320x240 at scale");
        compare_scanout(1000, 500, 100, 30, rgb24, 1, "wrapping at scale");
        compare_scanout(1023, 511, 640, 480, rgb24, 1, "from the last pixel at scale");
        compare_scanout(3, 0, 2000, 600, rgb24, 1, "beyond the limits at scale");
        compare_scanout(0, 0, 0, 0, rgb24, 1, "the default area at scale");
        compare_scanout(64, 64, 320, 240, rgb24, 0, "display off at scale");
    }
}

/*
 * Stale tiles (exact_1x off) at scale n: the scaled plane scrambled so a
 * resolve's averages differ from the 1x pixels, then
 *   - a tile marked stale is resolved before a 4-bit primitive's CLUT
 *     snapshot (drawn in the scaled pass alone: the 1x plane skips it),
 *     the pool holds the averages, and the primitive draws with them;
 *   - store_1x and a 24-bit scanout resolve what they read;
 *   - a copy from a stale tile marks its destination, and store_1x there
 *     gives the copied blocks' averages;
 *   - LOWRES_RESOLVE, VRAM_GET, set_exact_1x and configure resolve the
 *     rest, and HIRES_REPLICATE makes the plane from the 1x one again.
 */
static void scaled_stale(int n, int threads)
{
    uint16_t want[16];
    jbi_prim p;
    char what[160];

    soft->set_exact_1x(soft, 0);
    vk->set_exact_1x(vk, 0);
    both_configure(n, threads, "stale tiles");
    scramble();
    scramble_scaled(n);
    /* A CLUT in a stale tile, read by a 4-bit primitive: resolved first. */
    for (int i = 0; i < 16; ++i)
        pixels[i] = (uint16_t)(0x0421 * (i + 1));
    both_load(512 + 40, 300, 16, 1, pixels, mask_of(0, 0));
    both_poke(JBI_PLANE_SCALED, (512 + 40) * n, 300 * n, 16 * n, n);
    soft->test->lowres_mark(soft, 512 + 40, 300, 16, 1);
    vk->test->lowres_mark(vk, 512 + 40, 300, 16, 1);
    vk->flush(vk);
    soft->flush(soft);
    vk->clear_cache(vk);
    soft->clear_cache(soft);
    memset(&p, 0, sizeof p);
    p.kind = JBI_PRIM_TRI;
    p.flags = JBI_F_TEXTURED;
    p.depth = 4;
    p.clip_x1 = 1023;
    p.clip_y1 = 511;
    p.u.tri.v[1].x = 30;
    p.u.tri.v[2].y = 30;
    p.u.tri.qx[1] = 30 << 8;
    p.u.tri.qy[2] = 30 << 8;
    p.row1 = 30;
    p.tex.and_x = p.tex.and_y = 0xff;
    p.tex.tpx = 768;
    p.tex.clut_x = 512 + 40;
    p.tex.clut_y = 300;
    both_submit(&p);
    soft->test->read_raw(soft, JBI_PLANE_1X, 512 + 40, 300, 16, 1, want);
    snprintf(what, sizeof what, "%dx: the CLUT resolved before its snapshot", n);
    check_pool(0, want, 16, what);
    ++checks;
    if (memcmp(want, pixels, sizeof want) == 0)
        fail("the resolved CLUT is the 1x one: the test resolves nothing");
    compare_planes(what);
    /* store_1x and a 24-bit scanout over stale tiles. */
    soft->test->lowres_mark(soft, 0, 0, 1024, 512);
    vk->test->lowres_mark(vk, 0, 0, 1024, 512);
    both_poke(JBI_PLANE_1X, 0, 0, 1024, 512);
    compare_store_1x(100, 100, 200, 50, "store_1x over stale tiles");
    compare_planes("after store_1x's resolve");
    compare_scanout(600, 300, 200, 100, 1, 1, "24-bit over stale tiles");
    compare_scanout(0, 0, 320, 240, 0, 1, "15-bit over stale tiles (no resolve)");
    compare_planes("after the scanouts");
    /* A copy from stale tiles carries the mark. */
    both_copy(200, 200, 700, 400, 50, 40, mask_of(0, 0));
    compare_planes("after a copy from stale tiles");
    compare_store_1x(700, 400, 50, 40, "store_1x of a copy from stale tiles");
    compare_planes("after the copy's destination is resolved");
    soft->test->lowres_resolve(soft, 900, 10, 100, 100);
    vk->test->lowres_resolve(vk, 900, 10, 100, 100);
    compare_planes("after LOWRES_RESOLVE");
    soft->test->resolve(soft);
    vk->test->resolve(vk);
    compare_planes("after VRAM_GET");
    soft->test->lowres_mark(soft, 0, 0, 1024, 512);
    vk->test->lowres_mark(vk, 0, 0, 1024, 512);
    both_poke(JBI_PLANE_1X, 0, 0, 1024, 512);
    soft->set_exact_1x(soft, 1);
    vk->set_exact_1x(vk, 1);
    compare_planes("after set_exact_1x");
    soft->set_exact_1x(soft, 0);
    vk->set_exact_1x(vk, 0);
    soft->test->lowres_mark(soft, 300, 0, 400, 512);
    vk->test->lowres_mark(vk, 300, 0, 400, 512);
    scramble_scaled(n);
    both_configure(n, threads, "configure over stale tiles");
    compare_planes("configure over stale tiles, the same scale");
    scramble_scaled(n);
    soft->test->replicate(soft);
    vk->test->replicate(vk);
    compare_planes("after HIRES_REPLICATE");
    soft->set_exact_1x(soft, 1);
    vk->set_exact_1x(vk, 1);
}

/* Checkpoints at scale n: both planes put back, then a scale change and
   another. */
static void scaled_checkpoints(int n, int threads)
{
    char what[160];

    soft->set_exact_1x(soft, 0);
    vk->set_exact_1x(vk, 0);
    both_configure(n, threads, "checkpoints");
    scramble();
    scramble_scaled(n);
    for (int k = 0; k < 2; ++k)
        soft->test->lowres_mark(soft, 64 * k, 64, 100, 100), vk->test->lowres_mark(vk, 64 * k, 64, 100, 100);
    compare_planes("before begin");
    if (!both_begin("at scale"))
        return;
    soft->test->read_raw(soft, JBI_PLANE_1X, 0, 0, JBI_VRAM_W, JBI_VRAM_H, at_begin);
    for (int i = 0; i < 40; ++i) {
        int x = below(1024), y = below(512);

        both_fill(x, y, 1 + below(200), 1 + below(100), (uint16_t)next());
        random_pixels(300);
        both_load(below(1024), below(512), 30, 10, pixels, random_mask());
        both_copy(x, y, below(1024), below(512), 1 + below(64), 1 + below(32), random_mask());
    }
    compare_store_1x(0, 0, 1024, 512, "store_1x inside the checkpoint (resolving)");
    compare_store(0, 0, 1024, 512, "store inside the checkpoint");
    both_rollback();
    snprintf(what, sizeof what, "%dx: rolled back", n);
    compare_planes(what);
    vk->test->read_raw(vk, JBI_PLANE_1X, 0, 0, JBI_VRAM_W, JBI_VRAM_H, buf_b);
    ++checks;
    if (memcmp(at_begin, buf_b, sizeof at_begin) != 0)
        fail("the 1x plane after a rollback at scale is not begin's");
    /* The stale marks came back with it: store_1x resolves them alike. */
    compare_store_1x(0, 0, 1024, 512, "store_1x after a rollback at scale");
    compare_planes("after store_1x after the rollback");
    /* Another scale, and a checkpoint there (a new saved scaled plane). */
    both_configure(n == 2 ? 3 : 2, threads, "checkpoints at another scale");
    scramble_scaled(n == 2 ? 3 : 2);
    if (both_begin("at another scale")) {
        both_fill(0, 0, 1024, 511, 0x1234);
        both_rollback();
        compare_planes("rolled back at another scale");
    }
    soft->set_exact_1x(soft, 1);
    vk->set_exact_1x(vk, 1);
}

/* Two released draws around an upload on one thread at 1x. Only
   independent uploads may precede the first draw. A palette already
   captured from the destination must still be the original one. */
static void test_released_upload(void)
{
    uint16_t texel = 0x1111, red = 31, green = 0x3e0;
    jbi_prim p;
    uint64_t before;

    if (!both_scale(1, 1)) {
        fail("released upload: configure");
        return;
    }
    soft->set_clut_cache(soft, 1);
    vk->set_clut_cache(vk, 1);
    soft->clear_cache(soft);
    vk->clear_cache(vk);
    compare_flushed("released upload: before");

    before = dispatches();
    both_fill(0, 0, 64, 48, 0x15);
    both_load(640, 0, 1, 1, &red, mask_of(0, 0));
    tex_rect(&p, 7, 5, 1, 1, 0, 0, 15, 640, 0, 0, 0, JBI_F_RAW, 0, 0);
    both_submit(&p);
    vk->flush(vk);
    ++checks;
    if (dispatches() - before != 2)
        fail("released upload: expected one upload and one draw");
    compare_raw(7, 5, red, "released upload: disjoint from a clear");

    p.u.rect.x = 8;
    both_submit(&p);
    both_load(640, 0, 1, 1, &green, mask_of(0, 0));
    compare_raw(8, 5, red, "released upload: overwrite a texture");
    both_submit(&p);
    both_load(8, 5, 1, 1, &red, mask_of(0, 0));
    compare_raw(8, 5, red, "released upload: overwrite a destination");

    both_load(640, 0, 1, 1, &texel, mask_of(0, 0));
    both_load(769, 480, 1, 1, &red, mask_of(0, 0));
    tex_rect(&p, 9, 5, 1, 1, 0, 0, 4, 640, 0, 768, 480, JBI_F_RAW, 0, 0);
    both_submit(&p);
    both_load(769, 480, 1, 1, &green, mask_of(0, 0));
    soft->clear_cache(soft);
    vk->clear_cache(vk);
    p.u.rect.x = 10;
    both_submit(&p);
    compare_raw(9, 5, red, "released upload: before a palette change");
    compare_raw(10, 5, green, "released upload: after a palette change");
    compare_flushed("released upload: after");
}

/* A palette upload between the clear and the scene. A disjoint upload
   can run first. The same fill must also be available by itself on a
   raw access, a transfer or a texture read, before any queued writes. */
static void test_clear_upload(void)
{
    uint64_t kept = rng, before;
    uint16_t v = 0x801f, got;
    jbi_prim p;

    if (!both_scale(2, 1)) {
        fail("clear upload: configure");
        return;
    }
    soft->set_exact_1x(soft, 1);
    vk->set_exact_1x(vk, 1);
    soft->clear_cache(soft);
    vk->clear_cache(vk);
    compare_flushed("clear upload: before");

    before = dispatches();
    both_fill(0, 0, 64, 48, 0x4400);
    both_load(768, 448, 1, 1, &v, mask_of(0, 0));
    rect_prim(&p, 3, 5, 31, 27, 0, 0, 63, 47);
    p.flags = JBI_F_SEMI;
    both_submit(&p);
    soft->flush(soft);
    vk->flush(vk);
    ++checks;
    if (dispatches() - before != 3)
        fail("clear upload: expected two loads and one scaled draw");
    compare_flushed("clear upload: blended rectangle over the clear");

    both_fill(0, 0, 64, 48, 0x54);
    both_load(768, 448, 1, 1, &v, mask_of(0, 0));
    both_submit(&p);
    vk->test->read_raw(vk, JBI_PLANE_SCALED, 9, 11, 1, 1, &got);
    ++checks;
    if (got != 0x54)
        fail("clear upload: released fill without the rectangle");
    compare_flushed("clear upload: after a raw read");

    both_fill(0, 0, 64, 48, 0x271);
    both_load(768, 448, 1, 1, &v, mask_of(0, 0));
    both_poke(JBI_PLANE_SCALED, 1, 1, 3, 3);
    both_submit(&p);
    compare_flushed("clear upload: after a raw write");

    both_fill(0, 0, 64, 48, 0x713);
    both_load(15, 15, 1, 1, &v, mask_of(1, 0));
    compare_flushed("clear upload: overlapping load");
    both_fill(0, 0, 64, 48, 0x67);
    both_load(768, 448, 1, 1, &v, mask_of(0, 0));
    tex_rect(&p, 352, 48, 16, 16, 0, 0, 15, 0, 0, 0, 0, JBI_F_RAW, 0, 0);
    both_submit(&p);
    compare_flushed("clear upload: sample the cleared texture");

    both_fill(0, 0, 64, 48, 0x4321);
    both_load(768, 448, 1, 1, &v, mask_of(0, 0));
    compare_scanout_rgba(1, 1, 34, 23, 0, "clear upload: display the fill alone");
    compare_flushed("clear upload: after scanout");
    both_scale(1, 1);
    rng = kept;
}

/* Repeating a cleared area may cost no displayed dispatch. The
   separate 1x pass is still needed when a test reads both planes. */
static void test_repeat_bins(int n)
{
    uint64_t kept = rng, before;
    uint16_t v = 0xffff;
    jbi_prim p, q;

    if (!both_scale(n, 1)) {
        fail("repeat bins: configure");
        return;
    }
    soft->set_exact_1x(soft, 1);
    vk->set_exact_1x(vk, 1);
    soft->clear_cache(soft);
    vk->clear_cache(vk);
    compare_flushed("repeat bins: before");
    rect_prim(&p, 3, 3, 15, 13, 0, 0, 63, 63);
    p.flags = JBI_F_SEMI;
    p.check_mask = 0;
    rect_prim(&q, 36, 37, 20, 19, 0, 0, 63, 63);
    q.flags = 0;
    q.check_mask = 0;
    q.u.rect.r = 255;

    both_fill(0, 0, 64, 64, 0x54);
    both_submit(&p);
    both_submit(&q);
    compare_flushed("repeat bins: first frame");
    before = dispatches();
    for (int i = 0; i < 1024; ++i) {
        both_fill(0, 0, 64, 64, 0x54);
        both_submit(&p);
        both_submit(&q);
        soft->flush(soft);
        vk->flush(vk);
    }
    ++checks;
    if (dispatches() != before)
        fail("repeat bins: redrew identical pixels");
    compare_flushed("repeat bins: same draws");

    both_fill(0, 0, 64, 64, 0x54);
    both_submit(&p);
    compare_flushed("repeat bins: last draw removed");
    both_fill(0, 0, 64, 64, 0x54);
    both_submit(&p);
    both_submit(&q);
    compare_flushed("repeat bins: last draw restored");
    q.u.rect.x -= 30;
    both_fill(0, 0, 64, 64, 0x54);
    both_submit(&p);
    both_submit(&q);
    compare_flushed("repeat bins: moved between bins");
    p.u.rect.r ^= 255;
    both_fill(0, 0, 64, 64, 0x54);
    both_submit(&p);
    both_submit(&q);
    compare_flushed("repeat bins: one colour changed");
    both_fill(0, 0, 64, 64, 0x42);
    both_submit(&p);
    both_submit(&q);
    compare_flushed("repeat bins: clear changed");

    for (int i = 0; i < 4; ++i) {
        if (i == 0)
            both_load(24, 24, 1, 1, &v, mask_of(0, 0));
        if (i == 1)
            both_copy(10, 42, 54, 54, 2, 2, mask_of(0, 1));
        if (i == 2)
            both_poke(n > 1 ? JBI_PLANE_SCALED : JBI_PLANE_1X, 3, 3, 1, 1);
        if (i == 3)
            both_fill(32, 2, 16, 16, 0x7c00);
        compare_flushed("repeat bins: intervening write");
        both_fill(0, 0, 64, 64, 0x42);
        both_submit(&p);
        both_submit(&q);
        compare_flushed("repeat bins: restore after a write");
    }

    /* A blend in the partial bin accumulates outside the fill. */
    p.u.rect.x = 45;
    for (int i = 0; i < 3; ++i) {
        both_fill(0, 0, 48, 61, 0x42);
        both_submit(&p);
        compare_flushed("repeat bins: partial clear");
    }
    both_scale(1, 1);
    rng = kept;
}

static void repeated_texture(const jbi_prim *p)
{
    both_fill(0, 0, 64, 64, 0x157);
    both_submit(p);
    soft->flush(soft);
    vk->flush(vk);
}

/* Equal draw records are not enough. Texture, live CLUT and snapshot
   changes can each alter the result without changing the commands. */
static void test_repeat_sources(int n)
{
    const int depths[] = {4, 8, 15};
    uint16_t pal[256], v = 0x9999, u = 0xaaaa;
    uint64_t before;
    jbi_prim p;

    if (!both_scale(n, 1)) {
        fail("repeat sources: configure");
        return;
    }
    soft->set_exact_1x(soft, 1);
    vk->set_exact_1x(vk, 1);
    for (int k = 0; k < 3; ++k) {
        int depth = depths[k];
        int entry = (1020 + (depth == 4 ? 9 : 153)) & 1023;

        soft->set_clut_cache(soft, 0);
        vk->set_clut_cache(vk, 0);
        palette(pal, 256, 31);
        both_load(1020, 480, 256, 1, pal, mask_of(0, 0));
        both_load(640, 256, 1, 1, &v, mask_of(0, 0));
        tex_rect(&p, 5, 4, 3, 3, 0, 0, depth, 640, 256, 1020, 480, JBI_F_RAW, 0, 0);
        p.tex.and_x = p.tex.and_y = 0;
        repeated_texture(&p);
        compare_flushed("repeat sources: first draw");
        both_load(entry, 481, 1, 1, &u, mask_of(0, 0));
        compare_flushed("repeat sources: upload to an adjacent palette");
        before = dispatches();
        repeated_texture(&p);
        ++checks;
        if (dispatches() != before)
            fail("repeat sources: redrew an unchanged texture");
        both_load(640, 256, 1, 1, &u, mask_of(0, 0));
        repeated_texture(&p);
        compare_flushed("repeat sources: texel changed");
        both_copy(640, 256, 641, 256, 1, 1, mask_of(0, 0));
        both_load(640, 256, 1, 1, &v, mask_of(0, 0));
        repeated_texture(&p);
        both_copy(641, 256, 640, 256, 1, 1, mask_of(0, 0));
        repeated_texture(&p);
        compare_flushed("repeat sources: copied texel");
        if (depth == 15)
            continue;

        both_load(640, 256, 1, 1, &v, mask_of(0, 0));
        repeated_texture(&p);
        both_load(entry, 480, 1, 1, &u, mask_of(0, 0));
        repeated_texture(&p);
        compare_flushed("repeat sources: live wrapped CLUT");
        soft->set_clut_cache(soft, 1);
        vk->set_clut_cache(vk, 1);
        soft->clear_cache(soft);
        vk->clear_cache(vk);
        repeated_texture(&p);
        both_load(entry, 480, 1, 1, &v, mask_of(0, 0));
        repeated_texture(&p);
        compare_flushed("repeat sources: cached old palette");
        soft->clear_cache(soft);
        vk->clear_cache(vk);
        repeated_texture(&p);
        compare_flushed("repeat sources: recaptured palette");
    }
    soft->set_clut_cache(soft, 1);
    vk->set_clut_cache(vk, 1);
    both_scale(1, 1);
}

/* A long queue of overlapping blended triangles. Only the last
   textured draw can hide any of them. Check both the reduction in
   staging and the cases where the earlier samples still matter. */
static void test_visible_rows(void)
{
    enum { W = 64, N = 2, X = 768, Y = 480 };
    const int v[] = {5, 4, 15, 5, 6, 16}, uv[] = {0, 0, 0, 0, 0, 0};
    static uint32_t a[W * N * W * N], b[W * N * W * N];
    uint16_t texel = 0x9999, zero = 0, pal[256];
    jbi_prim p, behind;
    jbi_vk_stats before, after;

    if (!both_scale(N, 1) || soft->depth(soft, W) != JBI_CREATE_OK ||
        vk->depth(vk, W) != JBI_CREATE_OK) {
        fail("visible rows: configure");
        goto done;
    }
    soft->set_exact_1x(soft, 1);
    vk->set_exact_1x(vk, 1);
    both_load(640, 256, 1, 1, &texel, mask_of(0, 0));
    both_load(X, Y + 1, 1, 1, &zero, mask_of(0, 0));
    for (int i = 0; i < 256; ++i)
        pal[i] = (uint16_t)(0x8300 + i);
    tex_prim(&behind, v, uv, 4, 640, 256, X, Y, 0);
    behind.clip_x1 = behind.clip_y1 = W - 1;
    behind.flags = JBI_F_SEMI | JBI_F_DEPTH;
    behind.depth = 0;
    behind.set_mask = 0x8000;
    behind.zmode = JBI_Z_FRONT;
    for (int k = 0; k < 10; ++k) {
        int depth = k == 1 || k == 4 ? 8 : 4;
        int entry = X + (depth == 8 ? 153 : 9);

        tex_prim(&p, v, uv, depth, 640, 256, X, Y, JBI_F_RAW | JBI_F_DEPTH);
        p.clip_x1 = p.clip_y1 = W - 1;
        p.zmode = JBI_Z_FAR;
        soft->set_clut_cache(soft, k != 4);
        vk->set_clut_cache(vk, k != 4);
        soft->clear_cache(soft);
        vk->clear_cache(vk);
        both_load(X, Y, 1 << depth, 1, pal, mask_of(0, 0));
        if (k == 2 || k == 3)
            both_load(entry, Y, 1, 1, &zero, mask_of(0, 0));
        if (k == 3) {
            /* The cached palette still has a hole after re-upload. */
            both_submit(&p);
            both_load(X, Y, 16, 1, pal, mask_of(0, 0));
        }
        if (k == 4)
            both_copy(X, Y + 1, entry, Y, 1, 1, mask_of(0, 0));
        if (k == 5) {
            soft->test->write_raw(soft, JBI_PLANE_1X, entry, Y, 1, 1, &zero);
            vk->test->write_raw(vk, JBI_PLANE_1X, entry, Y, 1, 1, &zero);
        }
        if (k == 6)
            p.check_mask = 1;
        if (k == 7)
            p.flags |= JBI_F_SEMI;
        if (k == 8)
            p.flags = JBI_F_TEXTURED | JBI_F_RAW; /* preserves earlier depth */
        if (k == 9)
            p.u.tri.qy[0] += 163; /* partial coverage of the first row */
        jbi_vk_stats_get(jbi_vk_from(vk), &before);
        both_fill(0, 0, W, W, 0x30);
        for (int i = 0; i < 1152; ++i)
            both_submit(&behind);
        both_submit(&p);
        soft->flush(soft);
        vk->flush(vk);
        jbi_vk_stats_get(jbi_vk_from(vk), &after);
        ++checks;
        if (k < 2 && after.staged - before.staged > 32768)
            fail("visible rows: staged hidden triangles");
        soft->depth_scanout(soft, 0, 0, W, W, a);
        vk->depth_scanout(vk, 0, 0, W, W, b);
        ++checks;
        if (memcmp(a, b, sizeof a))
            fail("visible rows: difference in depth");
        compare_flushed("visible rows: both colour planes");
    }
done:
    soft->depth(soft, 0);
    vk->depth(vk, 0);
    soft->set_clut_cache(soft, 1);
    vk->set_clut_cache(vk, 1);
    both_scale(1, 1);
}

/* Depth must be observable separately, including a clear held over
   an unrelated upload, before the following primitives are released. */
static void test_repeat_depth(void)
{
    enum { W = 64, H = 64, N = 2 };
    static uint32_t a[W * N * H * N], b[W * N * H * N];
    uint64_t kept = rng;
    uint16_t v = 0x281;
    jbi_prim p;

    if (!both_scale(N, 1) || soft->depth(soft, W) != JBI_CREATE_OK ||
        vk->depth(vk, W) != JBI_CREATE_OK) {
        fail("repeat depth: configure");
    } else {
        soft->set_exact_1x(soft, 1);
        vk->set_exact_1x(vk, 1);
        rect_prim(&p, 3, 3, 48, 48, 0, 0, W - 1, H - 1);
        p.flags = JBI_F_DEPTH;
        p.zmode = JBI_Z_VERTS;
        p.check_mask = 0;
        for (int i = 0; i < 4; ++i) {
            p.zq[0] = i == 2 ? 72 : 42;
            both_fill(0, 0, W, H, 0x454);
            both_load(640, 0, 1, 1, &v, mask_of(0, 0));
            both_submit(&p);
            if (i == 3) {
                vk->test->read_depth(vk, 7, 7, 1, 1, b);
                ++checks;
                if (b[0] != JBI_DEPTH_FAR)
                    fail("repeat depth: raw read did not see just the released clear");
            }
            soft->depth_scanout(soft, 0, 0, W, H, a);
            vk->depth_scanout(vk, 0, 0, W, H, b);
            ++checks;
            if (a[7 * W * N + 7] == JBI_DEPTH_FAR || memcmp(a, b, sizeof a))
                fail("repeat depth: repeated or changed depth");
        }
        both_fill(0, 0, W, H, 0x454);
        soft->depth_scanout(soft, 0, 0, W, H, a);
        vk->depth_scanout(vk, 0, 0, W, H, b);
        ++checks;
        if (b[7 * W * N + 7] != JBI_DEPTH_FAR || memcmp(a, b, sizeof a))
            fail("repeat depth: cleared depth");
        compare_flushed("repeat depth: both colour planes");
    }
    soft->depth(soft, 0);
    vk->depth(vk, 0);
    both_scale(1, 1);
    rng = kept;
}

/*
 * With exact 1x above 1x, count when each pass runs, and exercise
 * both rings in draw.c: the primitives held until a read, and the
 * seven palette banks in scratch. Read soft's released pixels between
 * runs so that it always finishes its 1x work first.
 */
static void test_deferred_1x(void)
{
    uint16_t v = 0xffff;
    uint64_t before;
    jbi_prim p;

    if (!both_scale(2, 1)) {
        fail("deferred 1x: configure");
        return;
    }
    soft->set_exact_1x(soft, 1);
    vk->set_exact_1x(vk, 1);
    soft->set_clut_cache(soft, 1);
    vk->set_clut_cache(vk, 1);
    compare_flushed("deferred 1x: before");
    before = dispatches();
    for (int i = 1; i <= 3; ++i) {
        both_fill(16, 8, 16, 3, (uint16_t)i);
        soft->flush(soft);
        soft->test->resolve(soft);
        vk->flush(vk);
    }
    ++checks;
    if (dispatches() - before != 3)
        fail("deferred 1x: the displayed passes alone before a read");
    both_fill(16, 8, 16, 2, 4);
    compare_raw(16, 8, 3, "deferred 1x: only the released fills");
    ++checks;
    if (dispatches() - before != 4)
        fail("deferred 1x: only the last covered frame at 1x");
    compare_flushed("deferred 1x: one uncovered row");

    /* A full pool per run. Slot 65535 of the last bank is the last
       half-word of scratch. A serial copy uses the start of scratch,
       a store of the whole plane then uses every word. */
    both_load(0, 0, 1, 1, &v, mask_of(0, 0));
    for (int r = 0; r < 7; ++r) {
        soft->clear_cache(soft);
        vk->clear_cache(vk);
        for (int i = 0; i < 256; ++i)
            palette(pixels + i * 256, 256, i + 300 * r);
        both_load(512, 0, 256, 256, pixels, mask_of(0, 0));
        for (int i = 0; i < 256; ++i) {
            tex_rect(&p, 300 + i, 300 + r, 1, 1, 0, 0, 8, 0, 0, 512, i, JBI_F_RAW, 0, 0);
            both_submit(&p);
        }
        soft->test->resolve(soft);
        vk->flush(vk);
    }
    both_copy(100, 400, 105, 400, 800, 1, mask_of(0, 0));
    compare_store(0, 0, 1024, 512, "deferred 1x: scratch reused");
    compare_raw(555, 306, pixels[65535], "deferred 1x: seven full banks");

    /* More than two policy queues. Put a self-sampling rectangle
       in the last one, beyond the split between its two halves. */
    for (int i = 0; i < 3 * 8192; ++i) {
        int x = 64 + (i & 511), y = 320 + (i >> 9);

        if (i == 3 * 8192 - 2)
            tex_rect(&p, 0, 64, 2, 1, 0, 64, 15, 0, 0, 0, 0, JBI_F_RAW, 0, 0);
        else
            tex_rect(&p, x, y, 1, 1, 0, 0, 15, 0, 0, 0, 0, JBI_F_RAW, 0, 0);
        both_submit(&p);
        if ((i & 8191) == 8191)
            soft->test->resolve(soft);
    }
    compare_flushed("deferred 1x: ring wrap and a mixed queue");
    compare_raw(575, 367, v, "deferred 1x: the end of the mixed queue");
    both_scale(1, 1);
}

/*
 * The worst cases of a chunk's staging and of the work model, at 8x
 * against soft (src/vk/draw.c, draw_run and draw_bins_apart; the chunk's
 * static assertion that one primitive's records on every bin fit), with
 * exact_1x on so that every primitive has a record in each pass, on one
 * thread (the policy's queue above 1x), both planes compared after each
 * step:
 *   - with a budget no record reaches (jbi_vk_options.batch_work), fills
 *     of all of VRAM but a row, each one record on every 1x tile and one
 *     on every one of the 8x plane's 32,768 bins (half a chunk's staging
 *     for the first, its headers most of it, an eighth for each after
 *     it): two of them alone in one chunk per pass, each bin's header counted
 *     once; then six more queued before six semi-transparent triangles
 *     over half of VRAM each, all of which show, and small ones, in
 *     several chunks, every bin's list growing to the most a chunk
 *     holds;
 *   - with the library's own budget (JBI_VK_BATCH_WORK), a perspective-
 *     correct triangle over half of VRAM at a span of 1 (every pixel's
 *     values exact, the costliest path; its texture page and CLUT apart
 *     from it, so drawn tiled), its scaled record about eight times the
 *     work a submission holds, drawn in dispatches of as many of its bins
 *     as one does (draw_bins_apart) and compared before anything covers
 *     it; then a fill of all of VRAM, 2^25 units, drawn so too.
 * The dispatches made are counted (one chunk's two for the two fills,
 * three chunks' at least after them; at least the submissions the work
 * needs for the triangle and the fill), and no batch may hold more work
 * than its budget (jbi_vk_stats.work_peak), nor may a step's drawing go
 * in fewer submissions than its work needs.
 */
static void test_bins_worst(void)
{
    jbi_backend *main_soft = soft, *main_vk = vk;

    for (int k = 0; k < 2; ++k) {
        jbi_vk_options o = shared_opt;
        jbi_vk_stats a, b;
        jbi_config cfg;
        jbi_prim p;
        int scale = 0, result;
        char what[200];

        o.batch_work = k == 0 ? (long long)1 << 40 : 0;
        jbi_config_default(&cfg);
        cfg.log = on_log;
        cfg.scale = 8;
        cfg.threads = 1;
        cfg.persp_span = k == 0 ? 0 : 1;
        soft = jbi_soft_create(&cfg, &scale);
        vk = soft != NULL && scale == 8 ? jbi_vk_create(&cfg, &o, &scale, &result) : NULL;
        if (soft == NULL || vk == NULL || scale != 8) {
            fail("worst bins: no backends at 8x");
            if (soft != NULL)
                soft->destroy(soft);
            if (vk != NULL)
                vk->destroy(vk);
            soft = main_soft;
            vk = main_vk;
            continue;
        }
        soft->set_exact_1x(soft, 1);
        vk->set_exact_1x(vk, 1);
        scramble();
        compare_flushed("worst bins: loaded");
        for (int step = 0; step < 2; ++step) {
            uint64_t want = 0; /* dispatches at least (exactly, with exact) */
            int exact = 0;

            a = stats_now();
            if (k == 0 && step == 0) {
                /* Two fills on every bin share one chunk per pass.
                   Count each bin's header once (draw_run). */
                both_fill(0, 0, 1023, 511, 0x0421);
                both_fill(0, 0, 1023, 511, 0x7c1f);
                want = 2;
                exact = 1;
                snprintf(what, sizeof what, "worst bins: two fills of all of VRAM in one chunk");
            } else if (k == 0) {
                static const int halves[2][6] = {{0, 0, 1023, 0, 0, 511},
                                                 {1023, 0, 1023, 511, 0, 511}};

                for (int i = 0; i < 6; ++i)
                    both_fill(0, i, 1023, 511, (uint16_t)next());
                for (int i = 0; i < 6; ++i) {
                    tri_prim(&p, halves[i & 1], 0, 0, 1023, 511);
                    p.flags = JBI_F_GOURAUD | JBI_F_SEMI;
                    p.semi_mode = (uint8_t)(i % 4);
                    both_submit(&p);
                }
                random_tris(40, 0, 0, 1023, 511);
                want = 6;
                snprintf(what, sizeof what, "worst bins: fills, then triangles over VRAM, in "
                                            "chunks");
            } else if (step == 0) {
                /* 4-bit, the page at (960, 0), its CLUT at (960, 300); the
                   triangle left of x = 960 */
                int v[6] = {0, 0, 959, 0, 0, 511}, uv[6] = {0, 0, 255, 0, 0, 255};

                tex_prim(&p, v, uv, 4, 960, 0, 960, 300, JBI_F_GOURAUD | JBI_F_PERSP);
                p.clip_x1 = 959;
                p.dither = 1;
                p.u.tri.z[0] = 1;
                p.u.tri.z[1] = 40000;
                p.u.tri.z[2] = 300;
                both_submit(&p);
                /* its scaled record: about 15,500 bins of 1024 pixels at 8
                   units, over seven submissions' work */
                want = 7;
                snprintf(what, sizeof what, "worst bins: a perspective-correct triangle over half "
                                            "of VRAM at a span of 1, bins apart");
            } else {
                both_fill(0, 0, 1023, 511, 0x1234);
                want = 2; /* 2^25 units scaled */
                snprintf(what, sizeof what, "worst bins: a fill of all of VRAM, bins apart");
            }
            /* Request both planes before counting their dispatches.
               A flush alone may leave the 1x pass deferred. */
            soft->test->resolve(soft);
            vk->test->resolve(vk);
            soft->flush(soft);
            vk->flush(vk);
            b = stats_now(); /* the drawing alone, before the comparison's readbacks */
            compare_planes(what);
            ++checks;
            printf("%s: %llu dispatches, %llu submissions, the most work a batch held %llu of "
                   "%llu\n",
                   what, (unsigned long long)(b.dispatches - a.dispatches),
                   (unsigned long long)(b.submits - a.submits), (unsigned long long)b.work_peak,
                   (unsigned long long)b.work_budget);
            if (exact ? b.dispatches - a.dispatches != want : b.dispatches - a.dispatches < want) {
                fail(what);
                fail("worst bins: drawn in the wrong number of dispatches");
            }
            if (b.work_budget != (k == 0 ? (uint64_t)1 << 40 : (uint64_t)1 << 24) ||
                b.work_peak > b.work_budget) {
                fail(what);
                fail("worst bins: a batch held more work than its budget");
            }
            if (k == 1 && b.submits - a.submits < want) {
                fail(what);
                fail("worst bins: more work than a submission's in one");
            }
        }
        soft->destroy(soft);
        vk->destroy(vk);
        soft = main_soft;
        vk = main_vk;
    }
}

/*
 * Drawing cut into submissions (src/vk/vk_state.h, JBI_VK_BATCH_WORK): a
 * GPU driver loses the device when one submission runs too long (amdgpu
 * after 10 s), as one serial draw of half of VRAM at 8x did on radv. With
 * a budget of one unit (jbi_vk_options.batch_work) every tiled record has
 * a submission of its own, and every row of a serial draw, more than the
 * budget, is cut into its groups of eight pixels, each a dispatch and a
 * submission of its own, left to right (draw.c, draw_serial; the
 * perspective-correct ones at a span of 3 at 1x, so that spans and groups
 * do not line up); the pixels must be soft's still, at 1x and 3x,
 * one thread and four: serial draws reading the pixel left of theirs and
 * the one above (a row's texels from the rows dispatches before it), a
 * 4-bit one over its own CLUT, a rectangle mirroring itself, perspective-
 * correct ones over themselves, and tiled triangles and lines over them;
 * then a triangle over hundreds of bins, each bin a dispatch of its own
 * (draw.c, draw_bins_apart), a copy onto itself, a dispatch a row
 * (transfer.c, copy_plane), each read row by row from what the rows
 * before it wrote, and a copy apart, a row a dispatch too; at 3x a load
 * into both planes and an averaged store a row a dispatch, stale tiles
 * resolved a tile a dispatch, and a checkpoint's planes saved and put
 * back in bands. Small primitives, every piece being a submission waited
 * for (vk_backend took minutes on GPUs with larger ones).
 */
static void test_work_split(void)
{
    jbi_backend *main_soft = soft, *main_vk = vk;
    jbi_vk_options o = shared_opt;

    o.batch_work = 1;
    for (int k = 0; k < 4; ++k) {
        /* Small, as every piece is a submission waited on (some 3,000 at
           3x): H rows of W pixels, half as many at 3x, whose scaled
           rows are three times as many and as wide. */
        int n = k < 2 ? 1 : 3, threads = k % 2 ? 4 : 1, scale, result;
        int h = n == 1 ? 32 : 16, w = 2 * h;
        int left[6] = {65, 0, 65 + w, 0, 65, h}, left_uv[6] = {0, 0, w, 0, 0, h};
        int up[6] = {400, 1, 400 + w, 1, 400, 1 + h}, up_uv[6] = {16, 0, 16 + w, 0, 16, h};
        /* over its CLUT at (704, 304) */
        int pal[6] = {700, 300, 732, 300, 700, 332}, pal_uv[6] = {0, 0, 32, 0, 0, 32};
        jbi_vk_stats before, after;
        jbi_config cfg;
        jbi_prim p;
        char what[120];

        jbi_config_default(&cfg);
        cfg.log = on_log;
        cfg.scale = n;
        cfg.threads = threads;
        cfg.persp_span_1x = 3;
        soft = jbi_soft_create(&cfg, &scale);
        vk = jbi_vk_create(&cfg, &o, &scale, &result);
        if (soft == NULL || vk == NULL || scale != n ||
            soft->threads(soft) != threads || vk->threads(vk) != threads) {
            if (soft != NULL && vk != NULL && (soft->threads(soft) != threads ||
                                               vk->threads(vk) != threads))
                printf("work split: %d threads skipped, this build runs one\n", threads);
            else
                fail("work split: no backends");
            if (soft != NULL)
                soft->destroy(soft);
            if (vk != NULL)
                vk->destroy(vk);
            soft = main_soft;
            vk = main_vk;
            continue;
        }
        scramble();
        before = stats_now();
        tex_prim(&p, left, left_uv, 15, 64, 0, 0, 0, JBI_F_RAW);
        both_submit(&p);
        tex_prim(&p, up, up_uv, 15, 384, 0, 0, 0, 0);
        both_submit(&p);
        vk->set_clut_cache(vk, 0);
        soft->set_clut_cache(soft, 0);
        tex_prim(&p, pal, pal_uv, 4, 704, 256, 704, 304, JBI_F_SEMI);
        p.semi_mode = 1;
        both_submit(&p);
        vk->set_clut_cache(vk, 1);
        soft->set_clut_cache(soft, 1);
        tex_rect(&p, 300, 100, w, h / 2, 10, 100, 15, 320, 0, 0, 0, 0, 1, 0);
        both_submit(&p);
        for (int i = 0; i < 2; ++i) { /* perspective-correct, over themselves */
            tex_prim(&p, i ? up : left, i ? up_uv : left_uv, 15, i ? 384 : 64, 0, 0, 0,
                     JBI_F_GOURAUD | JBI_F_PERSP);
            p.dither = 1;
            p.u.tri.z[0] = 1;
            p.u.tri.z[1] = 40000 + i;
            p.u.tri.z[2] = 300;
            both_submit(&p);
        }
        random_tris(40, 0, 0, 1023, 511);
        both_flat_tri(66, 300, 150, 200, 40, 40, JBI_F_GOURAUD, 1);
        snprintf(what, sizeof what, "work split, %dx, %d thread%s", n, threads,
                 threads == 1 ? "" : "s");
        compare_flushed(what);
        after = stats_now();
        {
            jbi_vk_stats a, b;

            a = stats_now();
            both_flat_tri(0, 0, 511, 200, 30, 90, JBI_F_GOURAUD, 1); /* 136 bins at least */
            compare_flushed("work split: a triangle over many bins");
            b = stats_now();
            if (b.dispatches - a.dispatches < 136)
                fail("work split: a triangle over many bins not drawn a bin at a time");
            both_copy(0, 0, 3, 2, 200, 100, mask_of(0, 0)); /* onto itself: row by row */
            compare_flushed("work split: a copy onto itself, a row at a time");
            a = stats_now();
            if (a.dispatches - b.dispatches < (uint64_t)(n == 1 ? 100 : 100 * (n + 1)))
                fail("work split: a copy onto itself not copied a row a dispatch");
            both_copy(0, 0, 500, 200, 200, 100, mask_of(0, 0)); /* apart: in parallel */
            compare_flushed("work split: a copy, a row at a time");
            b = stats_now();
            if (b.dispatches - a.dispatches < (uint64_t)(n == 1 ? 100 : 100 * (n + 1)))
                fail("work split: a copy not copied a row a dispatch");
            if (n > 1) {
                /* The scaled plane's transfers by rows and tiles, and a
                   checkpoint's planes by bands (the creation's scaled
                   plane, made from the 1x one, was already a row a
                   dispatch). */
                random_pixels(64 * 16);
                both_load(100, 400, 64, 16, pixels, mask_of(0, 0));
                compare_flushed("work split: a load into both planes, a row at a time");
                a = stats_now();
                if (a.dispatches - b.dispatches < 16 * 2)
                    fail("work split: a load not loaded a row a dispatch");
                b = stats_now();
                compare_store(100, 400, 64, 16, "work split: a store averaged a row at a time");
                a = stats_now();
                if (a.dispatches - b.dispatches < 16)
                    fail("work split: a store not averaged a row a dispatch");
                soft->set_exact_1x(soft, 0);
                vk->set_exact_1x(vk, 0);
                soft->test->lowres_mark(soft, 0, 0, 128, 64);
                vk->test->lowres_mark(vk, 0, 0, 128, 64);
                b = stats_now();
                compare_store_1x(0, 0, 128, 64, "work split: stale tiles resolved one at a time");
                a = stats_now();
                if (a.dispatches - b.dispatches < 4 * 2) /* 4 x 2 tiles */
                    fail("work split: stale tiles not resolved a tile a dispatch");
                soft->set_exact_1x(soft, 1);
                vk->set_exact_1x(vk, 1);
                b = stats_now();
                if (both_begin("work split")) {
                    /* the 1x plane in 16 bands of 64 KiB, the 3x one in 144 */
                    a = stats_now();
                    if (a.copies - b.copies < 16 + 144)
                        fail("work split: a checkpoint's planes not saved in bands");
                    both_fill(0, 0, 1024, 511, 0x1234);
                    b = stats_now();
                    both_rollback();
                    a = stats_now();
                    if (a.copies - b.copies < 16 + 144)
                        fail("work split: a checkpoint's planes not put back in bands");
                    compare_planes("work split: a checkpoint's planes copied in bands");
                }
                checks += 4;
            }
        }
        /* every group of eight of every row its own dispatch: up's h n
           rows of w n / 8 groups at least, twice (affine and perspective) */
        if (after.serial_dispatches - before.serial_dispatches <
                (uint64_t)(2 * h * n * (w * n / 8)) ||
            after.submits - before.submits < after.serial_dispatches - before.serial_dispatches) {
            snprintf(what, sizeof what,
                     "work split, %dx, %d threads: %llu serial dispatches in %llu submissions", n,
                     threads, (unsigned long long)(after.serial_dispatches - before.serial_dispatches),
                     (unsigned long long)(after.submits - before.submits));
            fail(what);
        }
        printf("work split %dx, %d thread%s: %llu serial dispatches, %llu submissions\n", n,
               threads, threads == 1 ? "" : "s",
               (unsigned long long)(after.serial_dispatches - before.serial_dispatches),
               (unsigned long long)(after.submits - before.submits));
        vk->destroy(vk);
        soft->destroy(soft);
        soft = main_soft;
        vk = main_vk;
    }
    ++checks;
}

/*
 * A readback whose submission never ran (as amdgpu drops a lost context's
 * submissions while every wait succeeds: src/vk/transfer.c, "the mark")
 * fails the backend as lost (VK_ERROR_DEVICE_LOST), and returns zeros, not
 * whatever the readback buffer held: jbi_vk_options.drop_readbacks records
 * no copy and no mark. The pixels loaded are read back as zeros, the
 * failure is -4, the backend says it is lost for the core
 * (jbi_backend.lost, which jb_check reports as JB_ERROR_DEVICE_LOST:
 * vk_entry.c), and nothing more is submitted.
 */
static void test_readback_mark(void)
{
    jbi_vk_options o = opt;
    jbi_config cfg;
    jbi_backend *b;
    jbi_vk *v;
    uint16_t px[4] = {0x1234, 0x5678, 0x9abc, 0xdef0}, got[4] = {1, 1, 1, 1};
    jbi_vk_stats st0, st1;
    int scale, result;

    jbi_config_default(&cfg);
    cfg.log = on_log;
    o.drop_readbacks = 1;
    b = jbi_vk_create(&cfg, &o, &scale, &result);
    if (b == NULL) {
        fail("readback mark: no backend");
        return;
    }
    v = jbi_vk_from(b);
    quiet_log = 1;
    if (jbi_vk_failure(v) != 0 || b->lost)
        fail("readback mark: failed before anything was read back");
    b->load(b, 10, 10, 4, 1, px, mask_of(0, 0));
    b->store(b, 10, 10, 4, 1, got);
    if (!jbi_vk_failed(v) || jbi_vk_failure(v) != -4) /* VK_ERROR_DEVICE_LOST */
        fail("readback mark: a readback that did not run is not a lost device");
    if (!b->lost)
        fail("readback mark: the loss is not told to the core (jbi_backend.lost)");
    if (got[0] != 0 || got[1] != 0 || got[2] != 0 || got[3] != 0)
        fail("readback mark: a readback that did not run returned pixels");
    jbi_vk_stats_get(v, &st0);
    b->fill(b, 0, 0, 64, 64, 0x1234);
    b->flush(b);
    b->store(b, 0, 0, 4, 1, got);
    jbi_vk_stats_get(v, &st1);
    if (st1.submits != st0.submits)
        fail("readback mark: submitted after the device was lost");
    b->destroy(b);
    /* A scanout packed on the device at 2x: its dispatch dropped with its
       mark, a lost device and a black frame. */
    cfg.scale = 2;
    o.shared = shared_opt.shared;
    b = jbi_vk_create(&cfg, &o, &scale, &result);
    if (b == NULL || scale != 2) {
        fail("readback mark: no 2x backend");
    } else {
        int fw, fh, fs;

        v = jbi_vk_from(b);
        b->fill(b, 0, 0, 64, 64, 0x1234);
        memset(frame_b, 0xa5, 640 * 480 * 2);
        (void)b->scanout(b, 0, 0, 320, 240, 0, 1, frame_b, &fw, &fh, &fs);
        if (!jbi_vk_failed(v) || jbi_vk_failure(v) != -4)
            fail("readback mark: a scanout that did not run is not a lost device");
        for (int i = 0; i < 640 * 480 * 2; ++i)
            if (frame_b[i] != 0) {
                fail("readback mark: a scanout that did not run returned pixels");
                break;
            }
    }
    if (b != NULL)
        b->destroy(b);
    quiet_log = 0;
    checks += 7;
}

/*
 * Memory that is not host-coherent (jbi_vk_options.check_sync: taken for
 * not coherent on any device, which neither radv nor lavapipe has, in
 * atoms of 256 bytes): every range flushed or invalidated is whole atoms
 * of its memory and meets nothing a submission still running may write
 * (src/vk/batch.c, jbi_vk_sync_check), through loads in many submissions
 * while others run (a budget of one unit: every row its own), stores,
 * scanouts, a checkpoint and a change of scale, at 1x, 2x and 3x.
 * The pixels must agree with software.
 */
static void test_sync_ranges(void)
{
    jbi_backend *main_soft = soft, *main_vk = vk; /* NULL after main's */
    jbi_vk_options o = shared_opt;

    o.check_sync = 1;
    o.batch_work = 1;
    for (int n = 1; n <= 3; ++n) {
        int scale, result;
        jbi_vk_stats st;
        jbi_config cfg;
        char what[160];

        jbi_config_default(&cfg);
        cfg.log = on_log;
        cfg.scale = n;
        soft = jbi_soft_create(&cfg, &scale);
        vk = jbi_vk_create(&cfg, &o, &scale, &result);
        if (soft == NULL || vk == NULL) {
            fail("sync ranges: no backends");
            if (soft != NULL)
                soft->destroy(soft);
            if (vk != NULL)
                vk->destroy(vk);
            soft = main_soft;
            vk = main_vk;
            continue;
        }
        for (int i = 0; i < 8; ++i) {
            random_pixels(64 * 32);
            both_load(below(1024), below(512), 64, 32, pixels, mask_of(0, 0));
            vk->flush(vk);
            soft->flush(soft);
            both_fill(below(1024), below(512), 1 + below(100), 1 + below(50), (uint16_t)next());
            both_copy(below(1024), below(512), below(1024), below(512), 40, 20, mask_of(0, 0));
            compare_store(below(1024), below(512), 1 + below(200), 1 + below(100),
                          "sync ranges: a store");
        }
        /* Odd origins and widths exercise a mapped plane's stride
           and the rounding of both ends of its invalidated range.
           Read a pending scaled clear first, then the final word. */
        both_fill(0, 0, 320, 240, 0x5a5a);
        compare_scanout_rgba(3, 7, 317, 231, 0, "sync ranges: a pending clear");
        both_fill(1008, 510, 16, 2, 0x7bde);
        compare_scanout(961, 493, 63, 19, 0, 1, "sync ranges: the last pixel");
        compare_scanout_rgba(961, 493, 63, 19, 0, "sync ranges: read again");
        compare_scanout(0, 0, 320, 240, 0, 1, "sync ranges: a scanout");
        compare_scanout(100, 50, 320, 240, 1, 1, "sync ranges: a 24-bit scanout");
        if (both_begin("sync ranges")) {
            both_fill(0, 0, 300, 200, 0x1234);
            both_rollback();
        }
        both_configure(n == 1 ? 2 : 1, 1, "sync ranges: another scale");
        compare_planes("sync ranges: at the other scale");
        jbi_vk_stats_get(jbi_vk_from(vk), &st);
        snprintf(what, sizeof what, "sync ranges %dx: %llu of %llu ranges not whole atoms or "
                 "meeting a running submission's writes", n,
                 (unsigned long long)st.sync_faults, (unsigned long long)st.sync_checks);
        printf("%s\n", what);
        if (st.sync_faults != 0 || st.sync_checks < 100)
            fail(what);
        /* and the race the slots are for was there to be had: a batch's
           mark invalidated while another batch still ran */
        snprintf(what, sizeof what, "sync ranges %dx: %llu batch marks invalidated while another "
                 "batch ran", n, (unsigned long long)st.sync_marks_live);
        printf("%s\n", what);
        if (st.sync_marks_live == 0)
            fail(what);
        vk->destroy(vk);
        soft->destroy(soft);
        soft = main_soft;
        vk = main_vk;
        checks += 2;
    }
}

/*
 * A submission the device dropped (src/vk/batch.c, "Marks";
 * jbi_vk_options.drop_submission: its value signalled, nothing run),
 * here the second of two loads, is found by its batch's missing mark even
 * though the store after it runs, readback and mark: the backend fails as
 * lost (-4, jbi_backend.lost), and the store gives zeros, not the first
 * load's pixels. Also over stale marks (jbi_vk_options.
 * stale_marks: the readback buffer's marks first hold the values the
 * first readback and each batch's first submission write, as memory used
 * before may), which the backend must zero before anything runs: the
 * dropped submission, and a dropped readback (drop_readbacks).
 */
static void test_dropped_submission(void)
{
    static const struct {
        int stale, submission, readback;
        const char *what;
    } cases[] = {
        {0, 2, 0, "a dropped submission"},
        {1, 2, 0, "a dropped submission over stale marks"},
        {1, 0, 1, "a dropped readback over stale marks"},
    };

    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; ++c) {
        jbi_vk_options o = c == 0 ? opt : shared_opt;
        jbi_config cfg;
        jbi_backend *b;
        jbi_vk *v;
        jbi_vk_stats st;
        uint16_t px[4] = {0x1234, 0x5678, 0x9abc, 0xdef0}, got[4] = {1, 1, 1, 1};
        uint16_t px2[4] = {0x1111, 0x2222, 0x3333, 0x4444};
        char what[160];
        int scale, result;

        jbi_config_default(&cfg);
        cfg.log = on_log;
        o.stale_marks = cases[c].stale;
        o.drop_submission = cases[c].submission;
        o.drop_readbacks = cases[c].readback;
        b = jbi_vk_create(&cfg, &o, &scale, &result);
        if (b == NULL) {
            snprintf(what, sizeof what, "%s: no backend", cases[c].what);
            fail(what);
            continue;
        }
        v = jbi_vk_from(b);
        quiet_log = 1;
        jbi_vk_stats_get(v, &st);
        /* The stale marks are those of the first submissions: creation's
           is batch 0's first, the one dropped batch 2's. */
        snprintf(what, sizeof what, "%s: creation submitted once", cases[c].what);
        if (st.submits != 1)
            fail(what);
        snprintf(what, sizeof what, "%s: failed before anything was dropped", cases[c].what);
        if (jbi_vk_failure(v) != 0 || b->lost)
            fail(what);
        b->load(b, 10, 10, 4, 1, px, mask_of(0, 0));
        b->flush(b); /* the first submission after creation */
        b->load(b, 10, 10, 4, 1, px2, mask_of(0, 0));
        b->flush(b); /* the second */
        b->store(b, 10, 10, 4, 1, got);
        snprintf(what, sizeof what, "%s: not a lost device", cases[c].what);
        if (!jbi_vk_failed(v) || jbi_vk_failure(v) != -4 || !b->lost)
            fail(what);
        snprintf(what, sizeof what, "%s: the store returned pixels", cases[c].what);
        if (got[0] != 0 || got[1] != 0 || got[2] != 0 || got[3] != 0)
            fail(what);
        b->destroy(b);
        quiet_log = 0;
        checks += 4;
    }
}

/*
 * Scanout at every scale from 1x to 8x (src/vk/transfer.c, "Scanout": the
 * frame packed on the device and read back at once, the readback buffer
 * grown to hold it), 15- and 24-bit, with both planes scrambled: areas
 * wrapping at the right edge, at the bottom, at both, from the last
 * pixel, at odd places and of odd sizes (rows of an odd number of bytes,
 * rounded up to words in the readback buffer), one pixel, widescreen
 * (16:9 at 240 and 480 lines), all of VRAM, all of it wrapping, and
 * beyond the limits. A 15-bit frame is one readback at every scale; the
 * readback buffer, grown to 64 MB at 8x, is a megabyte again at 1x.
 */
static const int scan_areas[][4] = {
    {0, 0, 320, 240},  {1000, 500, 100, 30}, {1023, 511, 640, 480}, {1, 3, 317, 239},
    {1019, 2, 333, 7}, {7, 509, 255, 9},     {5, 3, 1, 1},          {0, 0, 427, 240},
    {100, 20, 853, 480}, {0, 0, 1024, 512},  {513, 257, 1024, 512}, {3, 0, 2000, 600},
};
enum { SCAN_AREAS = sizeof scan_areas / sizeof scan_areas[0] };

static void scan_areas_compare(int n, const char *how)
{
    char what[160];

    for (int rgb24 = 0; rgb24 < 2; ++rgb24)
        for (int i = 0; i < SCAN_AREAS; ++i) {
            const int *a = scan_areas[i];

            snprintf(what, sizeof what, "%dx scanout%s, area %d", n, how, i);
            compare_scanout(a[0], a[1], a[2], a[3], rgb24, 1, what);
            compare_scanout_rgba(a[0], a[1], a[2], a[3], rgb24, what);
        }
}

static void test_scanout_scales(void)
{
    for (int n = 1; n <= JBI_MAX_SCALE; ++n) {
        jbi_vk_stats st0, st1;
        char what[160];

        both_configure(n, 1, "scanout scales");
        scramble();
        if (n > 1)
            scramble_scaled(n);
        st0 = stats_now();
        compare_scanout(1019, 509, 333, 241, 0, 1, "scanout scales: one frame");
        st1 = stats_now();
        ++checks;
        if (st1.readbacks - st0.readbacks != 1) {
            snprintf(what, sizeof what, "%dx: a 15-bit frame in %llu readbacks, want 1", n,
                     (unsigned long long)(st1.readbacks - st0.readbacks));
            fail(what);
        }
        scan_areas_compare(n, "");
    }
    /* grown for 8x's frames, and back to a megabyte when the scale drops */
    ++checks;
    if (jbi_vk_readback_bytes(jbi_vk_from(vk)) < (uint64_t)64 << 20)
        fail("scanout scales: the readback buffer not grown for an 8x frame of all of VRAM");
    both_configure(1, 1, "scanout scales: back to 1x");
    ++checks;
    if (jbi_vk_readback_bytes(jbi_vk_from(vk)) != (uint64_t)1 << 20)
        fail("scanout scales: the readback buffer not back to a megabyte at 1x");
}

/*
 * Frames in flight (backend.h, frame_submit; src/vk/transfer.c, "Frames in
 * flight"): a frame submitted is what soft's scanout gives at the submit
 * (15-bit widened opaque and in the mask mode, 24-bit as scanout writes
 * it), whatever is written after it: at every scale, over the scan areas,
 * two in flight (one in each slot) with VRAM loaded, filled and copied
 * over both between the submits and the collects; frame_ready 1 in the
 * end; each frame taken on the device (jbi_vk_stats.frames_taken), its
 * plane, with the depth plane made, +INFINITY where it shows none. Its
 * readback buffer is its own: the readback buffer is not grown by it.
 */

/* The frame soft's scanout gives for the area now, as frame_collect writes
   it: widened with opaque (15-bit) or as it is (24-bit). Its size in
   *bytes, malloc'ed. */
static uint8_t *soft_frame(int x, int y, int w, int h, int rgb24, unsigned opaque,
                           size_t *bytes)
{
    int wa, ha, sa;
    int f = soft->scanout(soft, x, y, w, h, rgb24, 1, frame_a, &wa, &ha, &sa);
    size_t n = (size_t)wa * ha;
    uint8_t *e = malloc(n * 4 + 1);

    if (e == NULL)
        return NULL;
    if (f == JBI_SCANOUT_BGR555) {
        widen_row(frame_a, e, n, opaque);
        *bytes = n * 4;
    } else {
        memcpy(e, frame_a, (size_t)sa * ha);
        *bytes = (size_t)sa * ha;
    }
    return e;
}

/* Collects slot's frame and compares it with want (bytes long). */
static void collect_compare(int slot, unsigned opaque, const uint8_t *want, size_t bytes,
                            int planes, const char *what)
{
    int wb = -1, hb = -1, r;
    char msg[200];

    memset(rgba_b, 0xa5, bytes);
    r = vk->frame_collect(vk, slot, widen_each, NULL, opaque, rgba_b,
                          planes ? (uint32_t *)rgba_b + bytes / 4 + 16 : NULL, &wb, &hb);
    ++checks;
    if (r != 1) {
        snprintf(msg, sizeof msg, "%s: frame_collect %d", what, r);
        fail(msg);
    } else if (memcmp(rgba_b, want, bytes) != 0) {
        snprintf(msg, sizeof msg, "%s: the frame's bytes differ from soft's at the submit", what);
        fail(msg);
    } else if (planes) {
        const uint32_t *z = (const uint32_t *)rgba_b + bytes / 4 + 16;

        for (size_t i = 0; i < (size_t)wb * hb; ++i)
            if (z[i] != 0x7f800000u) {
                snprintf(msg, sizeof msg, "%s: plane pixel %zu 0x%08x, want +INFINITY", what, i,
                         (unsigned)z[i]);
                fail(msg);
                break;
            }
    }
}

static void test_frames_in_flight(void)
{
    static const int scales[] = {1, 2, 3, 8};
    char what[200];

    if (vk->frame_submit == NULL || vk->frame_collect == NULL || vk->frame_ready == NULL) {
        fail("frames in flight: none on the Vulkan backend");
        return;
    }
    for (size_t si = 0; si < sizeof scales / sizeof scales[0]; ++si) {
        int n = scales[si];
        uint64_t readback = 0;

        both_configure(n, 1, "frames in flight");
        readback = jbi_vk_readback_bytes(jbi_vk_from(vk));
        for (int rgb24 = 0; rgb24 < 2; ++rgb24)
            for (int i = 0; i < SCAN_AREAS; i += n == 8 ? 3 : 1) {
                const int *a = scan_areas[i];
                const int *b2 = scan_areas[(i + 5) % SCAN_AREAS];
                unsigned opaque = (unsigned)(i & 1) * 255u;
                size_t bytes_a = 0, bytes_b = 0;
                uint8_t *want_a, *want_b;
                jbi_vk_stats st0, st1;

                if (n == 8 && (a[2] * a[3] > 400 * 300 || b2[2] * b2[3] > 400 * 300))
                    continue; /* the test's buffers: kept under 8x a 400 x 300 frame */
                scramble();
                if (n > 1)
                    scramble_scaled(n);
                st0 = stats_now();
                want_a = soft_frame(a[0], a[1], a[2], a[3], rgb24, opaque, &bytes_a);
                if (vk->frame_submit(vk, 0, a[0], a[1], a[2], a[3], rgb24, 0) != 1)
                    fail("frames in flight: the first frame declined");
                /* written over before the second, which sees it */
                both_fill(0, 0, 1024, 256, (uint16_t)next());
                both_copy(0, 0, 512, 256, 512, 256, mask_of(0, 0));
                random_pixels(200 * 100);
                both_load(a[0] & 1023, a[1] & 511, 200, 100, pixels, mask_of(0, 0));
                want_b = soft_frame(b2[0], b2[1], b2[2], b2[3], rgb24, opaque, &bytes_b);
                if (vk->frame_submit(vk, 1, b2[0], b2[1], b2[2], b2[3], rgb24, 0) != 1)
                    fail("frames in flight: the second frame declined");
                /* and after both */
                both_fill(0, 0, 1024, 512, 0x7fff);
                if (want_a == NULL || want_b == NULL) {
                    fail("frames in flight: no memory");
                } else {
                    snprintf(what, sizeof what, "%dx frame in flight %d rgb24 %d (first)", n, i,
                             rgb24);
                    collect_compare(0, opaque, want_a, bytes_a, 0, what);
                    snprintf(what, sizeof what, "%dx frame in flight %d rgb24 %d (second)", n, i,
                             rgb24);
                    while (!vk->frame_ready(vk, 1))
                        ;
                    collect_compare(1, opaque, want_b, bytes_b, 0, what);
                }
                free(want_a);
                free(want_b);
                st1 = stats_now();
                ++checks;
                if (st1.frames_taken - st0.frames_taken != 2) {
                    snprintf(what, sizeof what, "%dx frames in flight: %llu taken, want 2", n,
                             (unsigned long long)(st1.frames_taken - st0.frames_taken));
                    fail(what);
                }
            }
        ++checks;
        if (jbi_vk_readback_bytes(jbi_vk_from(vk)) != readback)
            fail("frames in flight: the readback buffer changed by frames in flight");
        /* with the depth plane: +INFINITY where nothing wrote one */
        if (soft->depth(soft, 640) == JBI_CREATE_OK && vk->depth(vk, 640) == JBI_CREATE_OK) {
            size_t bytes = 0;
            uint8_t *want = soft_frame(0, 0, 320, 240, 0, 255u, &bytes);

            if (vk->frame_submit(vk, 0, 0, 0, 320, 240, 0, 1) != 1)
                fail("frames in flight: a frame with its plane declined");
            else if (want != NULL)
                collect_compare(0, 255u, want, bytes, 1, "frames in flight: with the plane");
            free(want);
            soft->depth(soft, 0);
            vk->depth(vk, 0);
        } else {
            fail("frames in flight: no depth plane");
        }
    }
    both_configure(1, 1, "frames in flight: back to 1x");
}

/*
 * A frame in flight whose rows and plane together pass what one storage
 * buffer binding reaches (maxStorageBufferRange, 128 MiB on lavapipe and
 * radv): 800 x 512 at 8x with the depth plane, 52 MB of rows and 105 MB
 * of plane. Only the rows are bound to scanout.comp (the plane is copied
 * into the buffer after them), which validation, on in these runs, would
 * report otherwise; the bytes are soft's, the plane +INFINITY as soft's
 * depth scanout gives it.
 */
static void test_frames_in_flight_large(void)
{
    enum { W = 800, H = 512, N = 8 };
    size_t pixels_n = (size_t)W * N * H * N, bytes = 0;
    uint8_t *want = NULL, *got = malloc(pixels_n * 4);
    uint32_t *z = malloc(pixels_n * 4), *zwant = malloc(pixels_n * 4);
    int wb = 0, hb = 0;

    both_configure(N, 1, "large frame in flight");
    if (got == NULL || z == NULL || zwant == NULL) {
        fail("large frame in flight: no memory for the test");
    } else if (soft->depth(soft, W) != JBI_CREATE_OK || vk->depth(vk, W) != JBI_CREATE_OK) {
        fail("large frame in flight: no depth plane");
    } else {
        scramble();
        scramble_scaled(N);
        want = soft_frame(0, 0, W, H, 0, 255u, &bytes);
        soft->depth_scanout(soft, 0, 0, W, H, zwant);
        ++checks;
        if (vk->frame_submit(vk, 0, 0, 0, W, H, 0, 1) != 1) {
            fail("large frame in flight: declined");
        } else if (vk->frame_collect(vk, 0, widen_each, NULL, 255u, got, z, &wb, &hb) != 1 ||
                   wb != W * N || hb != H * N) {
            fail("large frame in flight: not collected");
        } else if (want == NULL || bytes != pixels_n * 4 || memcmp(got, want, bytes) != 0) {
            fail("large frame in flight: not soft's bytes");
        } else if (memcmp(z, zwant, pixels_n * 4) != 0) {
            fail("large frame in flight: not soft's depth scanout");
        }
        soft->depth(soft, 0);
        vk->depth(vk, 0);
    }
    free(want);
    free(got);
    free(z);
    free(zwant);
    both_configure(1, 1, "large frame in flight: back to 1x");
}

/*
 * Frames in flight when things fail (src/vk/transfer.c, "Frames in
 * flight"):
 *   - no memory for a frame's own readback buffer (readback_fixed):
 *     frame_submit declines (0), the caller then taking the frame itself;
 *   - its reads dropped (drop_readbacks): taken (1), but collected as a
 *     lost device, black with A opaque (0), jbi_backend.lost set;
 *   - a later submission dropped (drop_submission): the frame submitted
 *     after it collected black (0), its plane +INFINITY, the backend lost;
 *     and the frame before it, though it had finished (frame_ready),
 *     black too, nothing being read once the backend has failed (a lost
 *     device's memory may hold anything), without a wait.
 */
static void test_frames_in_flight_faults(void)
{
    jbi_backend *main_soft = soft, *main_vk = vk; /* NULL after main's */
    jbi_vk_options o;
    jbi_config cfg;
    int scale, result, wb, hb;

    jbi_config_default(&cfg);
    cfg.log = on_log;
    quiet_log = 1;

    o = shared_opt;
    o.readback_fixed = 1;
    vk = jbi_vk_create(&cfg, &o, &scale, &result);
    ++checks;
    if (vk == NULL)
        fail("frames in flight faults: no backend");
    else if (vk->frame_submit(vk, 0, 0, 0, 320, 240, 0, 0) != 0)
        fail("frames in flight faults: a frame without memory for its buffer not declined");
    if (vk != NULL)
        vk->destroy(vk);

    o = shared_opt;
    o.drop_readbacks = 1;
    vk = jbi_vk_create(&cfg, &o, &scale, &result);
    ++checks;
    if (vk == NULL) {
        fail("frames in flight faults: no backend");
    } else {
        vk->fill(vk, 0, 0, 64, 64, 0x1234);
        if (vk->frame_submit(vk, 0, 0, 0, 320, 240, 0, 0) != 1)
            fail("frames in flight faults: dropped reads: not taken");
        memset(rgba_b, 0xa5, 320 * 240 * 4);
        if (vk->frame_collect(vk, 0, widen_each, NULL, 255u, rgba_b, NULL, &wb, &hb) != 0 ||
            !vk->lost || jbi_vk_failure(jbi_vk_from(vk)) != -4)
            fail("frames in flight faults: dropped reads not a lost device");
        for (int i = 0; i < 320 * 240; ++i)
            if (rgba_b[4 * i] != 0 || rgba_b[4 * i + 3] != 255) {
                fail("frames in flight faults: dropped reads not black");
                break;
            }
        vk->destroy(vk);
    }

    /* creation is submission 1, the first frame's 2, the dropped load's 3 */
    o = shared_opt;
    o.drop_submission = 3;
    soft = jbi_soft_create(&cfg, &scale);
    vk = jbi_vk_create(&cfg, &o, &scale, &result);
    ++checks;
    if (soft == NULL || vk == NULL) {
        fail("frames in flight faults: no backends");
    } else {
        size_t bytes = 0;
        uint8_t *want;
        uint32_t *z = (uint32_t *)(rgba_b + 320 * 240 * 4);

        random_pixels(320 * 240);
        both_load(0, 0, 320, 240, pixels, mask_of(0, 0));
        want = soft_frame(0, 0, 320, 240, 0, 255u, &bytes);
        if (vk->frame_submit(vk, 0, 0, 0, 320, 240, 0, 0) != 1)
            fail("frames in flight faults: the first frame not taken");
        while (!vk->frame_ready(vk, 0))
            ;
        vk->depth(vk, 640);
        random_pixels(64);
        vk->load(vk, 0, 0, 8, 8, pixels, mask_of(0, 0));
        vk->flush(vk); /* dropped */
        if (vk->frame_submit(vk, 1, 0, 0, 320, 240, 0, 1) != 1)
            fail("frames in flight faults: the second frame not taken");
        memset(rgba_b, 0xa5, 320 * 240 * 4);
        if (vk->frame_collect(vk, 1, widen_each, NULL, 255u, rgba_b, z, &wb, &hb) != 0 ||
            !vk->lost)
            fail("frames in flight faults: a frame after a dropped submission not lost");
        for (int i = 0; i < 320 * 240; ++i)
            if (rgba_b[4 * i + 1] != 0 || rgba_b[4 * i + 3] != 255 || z[i] != 0x7f800000u) {
                fail("frames in flight faults: a frame after a dropped submission not black");
                break;
            }
        ++checks;
        if (!vk->frame_ready(vk, 0))
            fail("frames in flight faults: a frame on a failed backend not ready");
        memset(rgba_b, 0xa5, 320 * 240 * 4);
        if (vk->frame_collect(vk, 0, widen_each, NULL, 255u, rgba_b, NULL, &wb, &hb) != 0)
            fail("frames in flight faults: a finished frame read after the failure");
        for (int i = 0; i < 320 * 240; ++i)
            if (rgba_b[4 * i + 1] != 0 || rgba_b[4 * i + 3] != 255) {
                fail("frames in flight faults: a finished frame not black after the failure");
                break;
            }
        free(want);
    }
    if (soft != NULL)
        soft->destroy(soft);
    if (vk != NULL)
        vk->destroy(vk);
    soft = main_soft;
    vk = main_vk;
    quiet_log = 0;
}

/*
 * Scanout in bands, as where there is no memory for a frame's readback:
 * a backend whose readback buffer keeps its first megabyte
 * (jbi_vk_options.readback_fixed) and whose submissions hold 2^16 units
 * of work (a few 8x rows), at 3x and 8x, so that a large frame takes many
 * readbacks of many dispatches each; the frames are soft's.
 */
static void test_scanout_bands(void)
{
    jbi_backend *main_soft = soft, *main_vk = vk; /* NULL after main's */
    jbi_vk_options o = shared_opt;

    o.readback_fixed = 1;
    o.batch_work = 1 << 16;
    for (int n = 3; n <= 8; n += 5) {
        jbi_vk_stats st0, st1;
        jbi_config cfg;
        int scale, result;
        char what[160];

        jbi_config_default(&cfg);
        cfg.log = on_log;
        cfg.scale = n;
        soft = jbi_soft_create(&cfg, &scale);
        vk = jbi_vk_create(&cfg, &o, &scale, &result);
        if (soft == NULL || vk == NULL || scale != n) {
            fail("scanout bands: no backends");
        } else {
            scramble();
            scramble_scaled(n);
            st0 = stats_now();
            compare_scanout(0, 0, 1024, 512, 0, 1, "scanout bands: all of VRAM");
            st1 = stats_now();
            ++checks;
            /* rows of 2048 n bytes, 512 / n of them a megabyte */
            if (st1.readbacks - st0.readbacks != (uint64_t)((512 * n + 512 / n - 1) / (512 / n)) ||
                st1.submits - st0.submits < st1.readbacks - st0.readbacks + 1) {
                snprintf(what, sizeof what, "%dx scanout bands: %llu readbacks in %llu "
                         "submissions", n, (unsigned long long)(st1.readbacks - st0.readbacks),
                         (unsigned long long)(st1.submits - st0.submits));
                fail(what);
            }
            compare_scanout_rgba(0, 0, 1024, 512, 0, "scanout bands: all of VRAM");
            scan_areas_compare(n, " in bands");
        }
        if (soft != NULL)
            soft->destroy(soft);
        if (vk != NULL)
            vk->destroy(vk);
        soft = main_soft;
        vk = main_vk;
    }
}

/*
 * A self-sampling primitive the policy holds queued is not drawn before
 * the queue is (backend.h, "Released work"), and is drawn in both passes,
 * its whole 1x pass before its scaled pass (policy.h, ALONE). Above 1x on
 * one thread the queue is not split, so a raw 4-bit triangle over (4, 0)
 * .. (16, 4), whose texels are the 1x pixels it writes (u = 4x from the
 * texture page at (0, 0): pixel (x, y) reads word (x, y)), is QUEUEd, not
 * ALONE, after a fill also held. Before a flush both raw planes are as
 * before it on both backends; a POKE then changes one of its texels, and
 * the flush draws it with the POKEd one, its scaled pass reading the 1x
 * pixels its 1x pass wrote (4- and 8-bit texels come from the 1x plane).
 * With four threads the policy draws it ALONE at once, on both, at 1x
 * and at 3x (where draw.c draws its two passes serially in turn). Then
 * the same at 3x with exact_1x off, where its 1x pass is skipped and the
 * scaled pass reads the 1x pixels as they were.
 */
static void test_held_self_sampling(void)
{
    static const struct {
        int scale, threads, exact;
    } cases[] = {{3, 1, 1}, {2, 1, 1}, {1, 4, 1}, {3, 4, 1}, {3, 1, 0}};
    int v[6] = {4, 0, 16, 0, 4, 4}, uv[6] = {16, 0, 64, 0, 16, 4};
    uint16_t clut[16], poke = 0x9abc, before, after;
    jbi_prim p;
    char what[160];

    for (int i = 0; i < 16; ++i)
        clut[i] = (uint16_t)(0x0421 * (i + 1) + (i & 1) * 0x8000);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        int n = cases[i].scale, threads = cases[i].threads;

        if (threads > 1 && vk->set_threads(vk, threads) != threads) {
            printf("held self-sampling: %d threads skipped, this build runs one\n", threads);
            continue;
        }
        soft->set_exact_1x(soft, cases[i].exact);
        vk->set_exact_1x(vk, cases[i].exact);
        both_configure(n, threads, "held self-sampling");
        scramble();
        if (n > 1)
            scramble_scaled(n);
        both_load(0, 300, 16, 1, clut, mask_of(0, 0));
        vk->flush(vk);
        soft->flush(soft);
        vk->clear_cache(vk);
        soft->clear_cache(soft);
        both_fill(512, 256, 16, 16, 0x7fff); /* held too */
        tex_prim(&p, v, uv, 4, 0, 0, 0, 300, JBI_F_RAW);
        vk->test->read_raw(vk, n > 1 ? JBI_PLANE_SCALED : JBI_PLANE_1X, 8 * n, n, 1, 1, &before);
        both_submit(&p);
        snprintf(what, sizeof what, "%dx, %d thread%s, exact_1x %d: a held self-sampling "
                 "triangle, before the flush", n, threads, threads == 1 ? "" : "s",
                 cases[i].exact);
        compare_planes(what);
        soft->test->write_raw(soft, JBI_PLANE_1X, 8, 1, 1, 1, &poke);
        vk->test->write_raw(vk, JBI_PLANE_1X, 8, 1, 1, 1, &poke);
        vk->flush(vk);
        soft->flush(soft);
        snprintf(what, sizeof what, "%dx, %d thread%s, exact_1x %d: the triangle after a POKE "
                 "of its texel and the flush", n, threads, threads == 1 ? "" : "s",
                 cases[i].exact);
        compare_planes(what);
        compare_store_1x(0, 0, 20, 6, what);
        /* It drew where the comparison looks (1x, or the scaled pass). */
        vk->test->read_raw(vk, n > 1 ? JBI_PLANE_SCALED : JBI_PLANE_1X, 8 * n, n, 1, 1, &after);
        ++checks;
        if (after == before) {
            snprintf(what, sizeof what, "%dx, %d thread%s, exact_1x %d: the held triangle drew "
                     "nothing at (8, 1)", n, threads, threads == 1 ? "" : "s", cases[i].exact);
            fail(what);
        }
    }
    soft->set_exact_1x(soft, 1);
    vk->set_exact_1x(vk, 1);
    vk->set_threads(vk, 1);
    both_configure(1, 1, "back to 1x");
}

/*
 * The scaled plane against soft's at 2x, 3x, 4x, 5x and 8x (odd scales
 * share words between blocks), on one thread and four (queued: at scale
 * both queue anyway, and four split it): every transfer, fills, scanout,
 * stale tiles and checkpoints; then configure from scale to scale, VRAM
 * kept and the plane made again from 1x each time.
 */
static void test_scaled(void)
{
    static const int scales[] = {2, 3, 4, 5, 8};
    jbi_vk *v = jbi_vk_from(vk);
    long undrawn = jbi_vk_unsupported_draws(v);

    for (size_t i = 0; i < sizeof scales / sizeof scales[0]; ++i) {
        int n = scales[i], threads = i % 2 ? 4 : 1;

        printf("scaled: %dx on %d thread%s\n", n, threads, threads == 1 ? "" : "s");
        scaled_transfers(n, threads);
        scaled_stale(n, threads);
        scaled_checkpoints(n, threads);
    }
    /* From scale to scale: each configure keeps the 1x plane and makes the
       scaled one from it; down to 1x and up again. */
    scramble();
    both_configure(2, 1, "to 2x");
    scramble_scaled(2);
    compare_planes("at 2x");
    both_configure(7, 1, "to 7x");
    compare_planes("2x to 7x");
    both_configure(1, 1, "to 1x");
    compare_planes("7x to 1x");
    both_configure(8, 4, "to 8x");
    compare_planes("1x to 8x");
    both_configure(3, 1, "to 3x");
    compare_planes("8x to 3x");
    both_configure(1, 1, "back to 1x");
    compare_vram("back at 1x");
    ++checks;
    if (jbi_vk_unsupported_draws(v) != undrawn)
        fail("a fill or a 1x-only primitive at scale counted as not drawn");
}

/* base: opt, or shared_opt for faults in calls a backend on the shared
   device makes itself. */
static jbi_backend *create_faults(const jbi_vk_options *base, const jbi_vk_fault *f, int n,
                                  int *result)
{
    jbi_config cfg;
    jbi_vk_options o = *base;
    int scale;

    jbi_config_default(&cfg);
    cfg.log = on_log;
    o.faults = f;
    o.nfaults = n;
    return jbi_vk_create(&cfg, &o, &scale, result);
}

static jbi_backend *create_faulty(const jbi_vk_options *base, const char *call, int skip,
                                  int vk_result, int *result)
{
    jbi_vk_fault f;

    f.call = call;
    f.skip = skip;
    f.result = vk_result;
    return create_faults(base, &f, 1, result);
}

/* VK_ERROR_OUT_OF_HOST_MEMORY, _INITIALIZATION_FAILED, _DEVICE_LOST */
enum { VK_OOM = -1, VK_INIT_FAILED = -3, VK_LOST = -4 };

/*
 * Every Vulkan call creation makes, failed in turn (each instance of it,
 * for out of memory): creation fails cleanly with the right reason,
 * JBI_VK_NO_MEMORY for out of memory and JBI_VK_UNSUPPORTED for the
 * rest, whether the call is the loader's, the device's or the first
 * batch's (begin, end, submit, wait, reset). Leaks show in the sanitizer
 * build. The first instance of each fails on a device of the backend's
 * own; the later ones, of the calls a backend on the shared device makes
 * itself, on that.
 */
static void test_creation_faults(void)
{
    const char *const calls[] = {
        "vkEnumerateInstanceVersion", "vkEnumerateInstanceLayerProperties",
        "vkEnumerateInstanceExtensionProperties", "vkCreateInstance",
        "vkCreateDebugUtilsMessengerEXT", "vkEnumeratePhysicalDevices",
        "vkEnumerateDeviceExtensionProperties", "vkCreateDevice",
        "vkCreateBuffer", "vkAllocateMemory", "vkBindBufferMemory", "vkMapMemory",
        "vkCreateSemaphore", "vkCreateDescriptorSetLayout", "vkCreatePipelineLayout",
        "vkCreateDescriptorPool", "vkCreateCommandPool", "vkAllocateCommandBuffers",
        "vkAllocateDescriptorSets", "vkCreateShaderModule", "vkCreateComputePipelines",
        "vkBeginCommandBuffer", "vkEndCommandBuffer", "vkQueueSubmit", "vkWaitSemaphores",
        "vkResetCommandPool",
    };
    /* of them, those a backend on the shared device makes itself */
    const char *const own[] = {
        "vkCreateBuffer", "vkAllocateMemory", "vkBindBufferMemory", "vkMapMemory",
        "vkCreateSemaphore", "vkCreateDescriptorPool", "vkCreateCommandPool",
        "vkAllocateCommandBuffers", "vkAllocateDescriptorSets", "vkBeginCommandBuffer",
        "vkEndCommandBuffer", "vkQueueSubmit", "vkWaitSemaphores", "vkResetCommandPool",
    };
    char msg[200];
    int tried = 0;

    quiet_log = 1;
    for (size_t c = 0; c < sizeof calls / sizeof calls[0]; ++c) {
        /* The layer's queries and messenger are made only with validation;
           the instance's extensions are asked for every time (portability
           enumeration, loader.c), and the device's (portability subset). */
        int validation_only = strstr(calls[c], "Layer") != NULL ||
                              strstr(calls[c], "Debug") != NULL;
        int shares = 0;

        if (validation_only && !opt.validation)
            continue;
        for (size_t i = 0; i < sizeof own / sizeof own[0]; ++i)
            shares |= strcmp(calls[c], own[i]) == 0;
        for (int k = 0; k < 2; ++k) {
            int code = k == 0 ? VK_OOM : VK_INIT_FAILED, want = k == 0 ? JBI_VK_NO_MEMORY
                                                                       : JBI_VK_UNSUPPORTED;

            /* The shader-module and compute-pipeline loops iterate identically
               over JBI_VK_PIPES: failing the first and second covers both empty
               and partial cleanup without compiling all 9 pipelines 9 times. */
            int max_skip = (strcmp(calls[c], "vkCreateShaderModule") == 0 ||
                            strcmp(calls[c], "vkCreateComputePipelines") == 0)
                               ? 2
                               : 12;

            for (int skip = 0; skip < max_skip; ++skip) {
                int result = -1;
                jbi_backend *b = create_faulty(shares && skip > 0 ? &shared_opt : &opt, calls[c],
                                               skip, code, &result);

                ++tried;
                if (b != NULL) {
                    /* Past the last such call: every one was failed. */
                    if (skip == 0) {
                        snprintf(msg, sizeof msg, "%s failing: created anyway", calls[c]);
                        fail(msg);
                    }
                    b->destroy(b);
                    break;
                }
                if (result != want) {
                    snprintf(msg, sizeof msg, "%s failing (%d, after %d): result %d, want %d",
                             calls[c], code, skip, result, want);
                    fail(msg);
                }
                if (k == 1)
                    break; /* the first instance is enough for the other result */
            }
        }
    }
    quiet_log = 0;
    printf("creation faults: %d creations, each with one call failed\n", tried);
    ++checks;
}

/*
 * A wait that fails when a batch is reused (vkWaitSemaphores, out of host
 * memory): the device may still be reading that batch's staging, so the
 * backend must stop without writing it. It fails, the load that needed
 * the room stages nothing, and from then on nothing is staged or
 * submitted; stores and scanouts return zeros; destroy is clean.
 */
static void test_wait_fault(void)
{
    jbi_backend *b;
    jbi_vk *v;
    jbi_vk_stats st0, st1;
    uint16_t px[16];
    int result, i, frame_w, frame_h, stride;

    /* Creation's wait succeeds. Batches 1 to 5 are new and batch 0
       has already completed. The first reuse still needing a wait
       (batch 1) fails. */
    b = create_faulty(&shared_opt, "vkWaitSemaphores", 1, VK_OOM, &result);
    if (b == NULL) {
        fail("wait fault: not created");
        return;
    }
    v = jbi_vk_from(b);
    quiet_log = 1;
    random_pixels(JBI_VRAM_W * JBI_VRAM_H);
    for (i = 0; i < 16 && !jbi_vk_failed(v); ++i) {
        jbi_vk_stats_get(v, &st0);
        b->load(b, 0, 0, JBI_VRAM_W, JBI_VRAM_H, pixels, mask_of(0, 0)); /* 1 MiB each */
    }
    jbi_vk_stats_get(v, &st1);
    if (!jbi_vk_failed(v))
        fail("wait fault: the backend did not fail");
    else if (st1.staged != st0.staged)
        fail("wait fault: the load that met the failed wait staged its pixels anyway");
    b->load(b, 3, 4, 5, 6, pixels, mask_of(0, 0));
    b->fill(b, 0, 0, 64, 64, 0x1234);
    b->copy(b, 0, 0, 7, 9, 100, 100, mask_of(0, 0));
    b->flush(b);
    b->store(b, 0, 0, 16, 1, px);
    for (i = 0; i < 16; ++i)
        if (px[i] != 0)
            break;
    if (i < 16)
        fail("wait fault: a store after the failure returned pixels");
    (void)b->scanout(b, 0, 0, 320, 240, 0, 1, frame_a, &frame_w, &frame_h, &stride);
    jbi_vk_stats_get(v, &st0);
    if (st0.staged != st1.staged || st0.submits != st1.submits)
        fail("wait fault: staged or submitted after the failure");
    b->destroy(b);
    quiet_log = 0;
    checks += 5;
}

/*
 * Teardown when the device cannot be shown idle (src/vk/vk.c,
 * "Teardown"): the timeline wait and every vkDeviceWaitIdle fail, so
 * work may still be running, and nothing it may use is destroyed: the
 * device is abandoned, with a message, and the process carries on. At run
 * time (a batch's reuse waits and fails, then destroy) and in a creation
 * that fails after submitting its first work. Validation must stay quiet
 * (nothing in use is destroyed) and the sanitizer must find nothing of
 * the backend's own left.
 */
static void test_teardown_faults(void)
{
    jbi_vk_fault f[2];
    jbi_backend *b;
    long before = abandoned;
    int result, i;

    f[0].call = "vkWaitSemaphores";
    f[0].skip = 1; /* creation's wait succeeds */
    f[0].result = VK_OOM;
    /* Out of memory, not VK_ERROR_DEVICE_LOST: a lost device is idle by
       definition and torn down (vk_entry.c), but this one may still be
       running the work the failed wait could not see finish. */
    f[1].call = "vkDeviceWaitIdle";
    f[1].skip = 0;
    f[1].result = VK_OOM;
    quiet_log = 1;
    b = create_faults(&opt, f, 2, &result);
    if (b == NULL) {
        fail("teardown fault: not created");
    } else {
        random_pixels(JBI_VRAM_W * JBI_VRAM_H);
        for (i = 0; i < 16 && !jbi_vk_failed(jbi_vk_from(b)); ++i)
            b->load(b, 0, 0, JBI_VRAM_W, JBI_VRAM_H, pixels, mask_of(0, 0));
        if (!jbi_vk_failed(jbi_vk_from(b)))
            fail("teardown fault: the wait did not fail");
        b->destroy(b);
        if (abandoned != before + 1)
            fail("teardown fault: destroy did not abandon a device it could not show idle");
    }
    f[0].skip = 0; /* creation's own wait fails */
    b = create_faults(&opt, f, 2, &result);
    if (b != NULL) {
        fail("teardown fault at creation: created anyway");
        b->destroy(b);
    } else if (result != JBI_VK_NO_MEMORY) {
        fail("teardown fault at creation: not JBI_VK_NO_MEMORY (the wait's out of memory)");
    }
    if (abandoned != before + 2)
        fail("teardown fault at creation: the device was not abandoned");
    quiet_log = 0;
    checks += 3;
}

/*
 * A checkpoint whose saved plane cannot be had (every vkAllocateMemory
 * after creation's out of memory): begin returns 0, as soft's does without
 * memory, says so, and starts nothing; the backend draws and reads on as
 * before, and a later begin fails the same way.
 */
static void test_checkpoint_fault(void)
{
    jbi_backend *b = NULL;
    uint16_t px[4] = {0, 0, 0, 0};
    int result, skip;

    quiet_log = 1;
    for (skip = 0; skip < 32 && b == NULL; ++skip)
        b = create_faulty(&shared_opt, "vkAllocateMemory", skip, VK_OOM, &result);
    ++checks;
    if (b == NULL) {
        quiet_log = 0;
        fail("checkpoint fault: never created");
        return;
    }
    if (b->checkpoint_begin(b) != 0)
        fail("checkpoint without memory for its saved plane: begun");
    b->fill(b, 0, 0, 16, 1, 0x1234);
    if (b->checkpoint_begin(b) != 0)
        fail("checkpoint without memory, again: begun");
    b->fill(b, 0, 1, 16, 1, 0x4321);
    b->store(b, 0, 0, 2, 2, px);
    quiet_log = 0;
    if (px[0] != 0x1234 || px[2] != 0x4321 || jbi_vk_failed(jbi_vk_from(b)))
        fail("checkpoint fault: the backend stopped drawing");
    b->destroy(b);
}

/* A backend at scale n with vkAllocateMemory failing after the first
   skip allocations; *scale its scale (0 when there is none). */
static jbi_backend *create_alloc_fault(int n, int skip, int *scale, int *result)
{
    jbi_config cfg;
    jbi_vk_options o = shared_opt;
    jbi_vk_fault f;

    jbi_config_default(&cfg);
    cfg.log = on_log;
    cfg.scale = n;
    f.call = "vkAllocateMemory";
    f.skip = skip;
    f.result = VK_OOM;
    o.faults = &f;
    o.nfaults = 1;
    *scale = 0;
    return jbi_vk_create(&cfg, &o, scale, result);
}

/* A backend's VRAM as stored, rows 0 and 1 from x 0, against want. */
static int holds(jbi_backend *b, const uint16_t *want)
{
    uint16_t got[4];

    b->store(b, 0, 0, 2, 2, got);
    return memcmp(got, want, sizeof got) == 0;
}

/* A Vulkan backend at scale n with options o; NULL unless it is at n. */
static jbi_backend *readback_backend(int n, const jbi_vk_options *o)
{
    jbi_config cfg;
    jbi_backend *b;
    int scale, result;

    jbi_config_default(&cfg);
    cfg.log = on_log;
    cfg.scale = n;
    b = jbi_vk_create(&cfg, o, &scale, &result);
    if (b != NULL && scale != n) {
        b->destroy(b);
        b = NULL;
    }
    return b;
}

/* Whether all of a frame's bytes are 0. */
static int black(const uint8_t *frame, size_t bytes)
{
    for (size_t i = 0; i < bytes; ++i)
        if (frame[i] != 0)
            return 0;
    return 1;
}

/*
 * The readback buffer's faults (src/vk/transfer.c, "Scanout"), at 2x:
 *   - no memory to grow it (vkAllocateMemory failing after creation's):
 *     a 640 x 480 frame (2.4 MB) goes in bands of the megabyte there is,
 *     three readbacks, soft's pixels, the backend working on; the refused
 *     3 MB is not asked for again by a frame that rounds to it, nor by a
 *     larger one;
 *   - a failed backend (a readback dropped, so lost): a frame that would
 *     grow it allocates nothing and keeps the buffer, and so the
 *     descriptor set that names it;
 *   - a submission dropped in the middle of a frame cut into many by a
 *     small work budget, the frame's last submission and its readback
 *     mark still run: the dropped one's batch mark is missing, so the
 *     backend is lost and the frame black.
 */
/* scanout_rgba on a failed backend: every pixel black, A opaque (as
   scanout's zeros widened), in both alpha modes. */
static int failed_rgba_black(jbi_backend *b)
{
    for (unsigned opaque = 0; opaque <= 255u; opaque += 255u) {
        int w = 0, h = 0;

        memset(rgba_b, 0xa5, (size_t)640 * 480 * 4);
        if (b->scanout_rgba == NULL ||
            b->scanout_rgba(b, 0, 0, 320, 240, 0, widen_each, NULL, opaque, rgba_b, &w, &h) != 1 ||
            w != 640 || h != 480)
            return 0;
        for (size_t i = 0; i < (size_t)w * h; ++i)
            if (rgba_b[4 * i] != 0 || rgba_b[4 * i + 1] != 0 || rgba_b[4 * i + 2] != 0 ||
                rgba_b[4 * i + 3] != opaque)
                return 0;
    }
    return 1;
}

static void test_readback_faults(void)
{
    jbi_backend *main_soft = soft, *main_vk = vk, *b; /* NULL after main's */
    jbi_vk_options o = shared_opt;
    jbi_vk_stats st0, st1;
    jbi_vk_fault f;
    jbi_config cfg;
    int scale, allocs, fw, fh, fs;
    char what[200];

    quiet_log = 1;
    jbi_config_default(&cfg);
    cfg.log = on_log;
    cfg.scale = 2;
    /* creation's allocations at 2x, counted by a fault that never fails */
    f.call = "vkAllocateMemory";
    f.skip = 1 << 30;
    f.result = VK_OOM;
    o.faults = &f;
    o.nfaults = 1;
    b = readback_backend(2, &o);
    if (b == NULL) {
        fail("readback faults: no backend");
        quiet_log = 0;
        return;
    }
    allocs = jbi_vk_fault_calls(jbi_vk_from(b), 0);
    b->destroy(b);

    /* no memory to grow it */
    f.skip = allocs;
    vk = readback_backend(2, &o);
    soft = jbi_soft_create(&cfg, &scale);
    if (vk == NULL || soft == NULL || scale != 2) {
        fail("readback faults: no backends without memory");
    } else {
        jbi_vk *v = jbi_vk_from(vk);

        scramble();
        scramble_scaled(2);
        st0 = stats_now();
        compare_scanout(0, 0, 640, 480, 0, 1, "readback faults: a frame without memory to grow");
        st1 = stats_now();
        ++checks;
        if (st1.readbacks - st0.readbacks != 3 || jbi_vk_failed(v) ||
            jbi_vk_readback_bytes(v) != (uint64_t)1 << 20 ||
            jbi_vk_fault_calls(v, 0) != allocs + 1) {
            snprintf(what, sizeof what, "readback faults: without memory, %llu readbacks, "
                     "failed %d, a buffer of %llu, %d allocations after creation's",
                     (unsigned long long)(st1.readbacks - st0.readbacks), jbi_vk_failed(v),
                     (unsigned long long)jbi_vk_readback_bytes(v),
                     jbi_vk_fault_calls(v, 0) - allocs);
            fail(what);
        }
        compare_scanout(0, 0, 600, 480, 0, 1, "readback faults: a frame rounding to the refused");
        compare_scanout(0, 0, 1024, 512, 0, 1, "readback faults: a frame larger than the refused");
        ++checks;
        if (jbi_vk_fault_calls(v, 0) != allocs + 1 || jbi_vk_failed(v))
            fail("readback faults: a refused size asked for again");
    }
    if (soft != NULL)
        soft->destroy(soft);
    if (vk != NULL)
        vk->destroy(vk);
    soft = main_soft;
    vk = main_vk;

    /* a failed backend */
    o = shared_opt;
    f.skip = 1 << 30;
    o.faults = &f;
    o.nfaults = 1;
    o.drop_readbacks = 1;
    b = readback_backend(2, &o);
    if (b == NULL) {
        fail("readback faults: no backend to fail");
    } else {
        jbi_vk *v = jbi_vk_from(b);
        int calls;

        b->fill(b, 0, 0, 64, 64, 0x1234);
        (void)b->scanout(b, 0, 0, 320, 240, 0, 1, frame_b, &fw, &fh, &fs);
        calls = jbi_vk_fault_calls(v, 0);
        (void)b->scanout(b, 0, 0, 1024, 512, 0, 1, frame_b, &fw, &fh, &fs);
        ++checks;
        if (!jbi_vk_failed(v) || jbi_vk_fault_calls(v, 0) != calls ||
            jbi_vk_readback_bytes(v) != (uint64_t)1 << 20 || !black(frame_b, 2048u * 1024 * 2) ||
            !failed_rgba_black(b)) {
            snprintf(what, sizeof what, "readback faults: a frame on a failed backend made %d "
                     "allocations, a buffer of %llu", jbi_vk_fault_calls(v, 0) - calls,
                     (unsigned long long)jbi_vk_readback_bytes(v));
            fail(what);
        }
        b->destroy(b);
    }

    /* a submission dropped inside a frame: the frame's submissions counted
       on a twin, then the last but one dropped */
    o = shared_opt;
    o.batch_work = 1 << 13;
    for (int k = 0; k < 2; ++k) {
        static int frame_submits;
        long batches = lost_batches, readbacks = lost_readbacks;
        uint8_t *frame = k == 0 ? frame_a : frame_b;
        jbi_vk_stats c, e;

        if (k == 1)
            o.drop_submission = frame_submits - 1;
        b = readback_backend(2, &o);
        if (b == NULL) {
            fail("readback faults: no backend to drop a submission of");
            break;
        }
        jbi_vk_stats_get(jbi_vk_from(b), &c);
        b->fill(b, 0, 0, 320, 240, 0x1234);
        b->flush(b);
        memset(frame, 0xa5, 640 * 480 * 2);
        (void)b->scanout(b, 0, 0, 320, 240, 0, 1, frame, &fw, &fh, &fs);
        jbi_vk_stats_get(jbi_vk_from(b), &e);
        ++checks;
        if (k == 0) {
            frame_submits = (int)(e.submits - c.submits);
            if (frame_submits < 8 || black(frame, 640 * 480 * 2) || jbi_vk_failed(jbi_vk_from(b)))
                fail("readback faults: the twin's frame");
        } else if (jbi_vk_failure(jbi_vk_from(b)) != -4 || !black(frame, 640 * 480 * 2) ||
                   lost_batches != batches + 1 || lost_readbacks != readbacks) {
            snprintf(what, sizeof what, "readback faults: submission %d of %d dropped: failure "
                     "%d, frame black %d, %ld batch marks and %ld readback marks missing",
                     frame_submits - 1, frame_submits, jbi_vk_failure(jbi_vk_from(b)),
                     black(frame, 640 * 480 * 2), lost_batches - batches,
                     lost_readbacks - readbacks);
            fail(what);
        }
        b->destroy(b);
    }
    quiet_log = 0;
}

/*
 * Device memory running out for the scaled plane, at 8x:
 *   - at creation, every allocation failing in turn: either creation fails
 *     (JBI_VK_NO_MEMORY) or, when the scaled plane's is the one, the
 *     backend runs at 1x (as soft falls back, which jb_create reports as
 *     out of memory), drawing;
 *   - configure from 1x and from 2x to 8x without memory keeps the old
 *     scale and its picture (both planes);
 *   - a checkpoint at 8x without memory for either saved plane is not
 *     begun, and the backend draws on.
 */
static void test_scaled_faults(void)
{
    static const uint16_t want[4] = {0x1234, 0x1234, 0x4321, 0x4321};
    jbi_backend *b;
    int result, scale, skip, fell_back = 0, made = -1;
    char msg[160];

    quiet_log = 1;
    for (skip = 0; skip < 32 && made < 0; ++skip) {
        b = create_alloc_fault(8, skip, &scale, &result);
        if (b == NULL) {
            if (result != JBI_VK_NO_MEMORY) {
                snprintf(msg, sizeof msg, "8x, allocation %d failing: result %d", skip, result);
                fail(msg);
            }
            continue;
        }
        if (scale == 1) {
            /* The scaled plane's allocation failed: 1x, drawing. */
            int w, h;

            ++fell_back;
            if (b->test->plane_size(b, JBI_PLANE_SCALED, &w, &h))
                fail("8x without memory: a scaled plane");
            b->fill(b, 0, 0, 16, 1, 0x1234);
            b->fill(b, 0, 1, 16, 1, 0x4321);
            if (!holds(b, want) || jbi_vk_failed(jbi_vk_from(b)))
                fail("8x without memory: the 1x backend does not draw");
        } else if (scale == 8) {
            made = skip; /* every allocation creation makes succeeded */
        } else {
            snprintf(msg, sizeof msg, "8x, allocation %d failing: scale %d", skip, scale);
            fail(msg);
        }
        b->destroy(b);
    }
    checks += 2;
    if (fell_back != 1 || made < 0) {
        snprintf(msg, sizeof msg, "8x creation faults: %d fell back to 1x, made with %d", fell_back,
                 made);
        fail(msg);
        quiet_log = 0;
        return;
    }
    /* made allocations at creation at 8x, the scaled plane last: at 1x
       creation takes made - 1, at 2x made. */
    for (int from = 1; from <= 2; ++from) {
        int w, h;

        b = create_alloc_fault(from, made - 2 + from, &scale, &result);
        ++checks;
        if (b == NULL || scale != from) {
            fail("a backend for configure without memory");
            if (b != NULL)
                b->destroy(b);
            continue;
        }
        b->fill(b, 0, 0, 16, 1, 0x1234);
        b->fill(b, 0, 1, 16, 1, 0x4321);
        if (b->configure(b, 8, -1, 1) != from)
            fail("configure to 8x without memory: not the old scale");
        if (!holds(b, want))
            fail("configure to 8x without memory: VRAM not kept");
        if (from == 2) {
            uint16_t px[4];

            if (!b->test->plane_size(b, JBI_PLANE_SCALED, &w, &h) || w != 2048 || h != 1024)
                fail("configure to 8x without memory: not the 2x plane");
            b->test->read_raw(b, JBI_PLANE_SCALED, 0, 0, 2, 2, px);
            if (px[0] != 0x1234 || px[1] != 0x1234 || px[2] != 0x1234 || px[3] != 0x1234)
                fail("configure to 8x without memory: the 2x picture not kept");
        }
        if (jbi_vk_failed(jbi_vk_from(b)))
            fail("configure to 8x without memory: the device failed");
        b->destroy(b);
    }
    /* Checkpoints at 8x: the 1x saved plane's memory, then the scaled
       one's, failing. */
    for (int k = 0; k < 2; ++k) {
        b = create_alloc_fault(8, made + k, &scale, &result);
        ++checks;
        if (b == NULL || scale != 8) {
            fail("an 8x backend for a checkpoint without memory");
            if (b != NULL)
                b->destroy(b);
            continue;
        }
        if (b->checkpoint_begin(b) != 0)
            fail("a checkpoint at 8x without memory for a saved plane: begun");
        b->fill(b, 0, 0, 16, 1, 0x1234);
        b->fill(b, 0, 1, 16, 1, 0x4321);
        if (!holds(b, want) || jbi_vk_failed(jbi_vk_from(b)))
            fail("a checkpoint at 8x without memory: the backend stopped drawing");
        b->destroy(b);
    }
    quiet_log = 0;
}

/* A context's factory for a Vulkan backend with the faults below, on the
   shared device but for a fault in making pipelines. */
static jbi_vk_fault context_fault;

static jbi_backend *faulty_factory(const jbi_config *cfg, void *user, int *scale,
                                   jbi_create_status *status)
{
    jbi_vk_options o =
        strcmp(context_fault.call, "vkCreateComputePipelines") == 0 ? opt : shared_opt;
    int result;
    jbi_backend *b;

    (void)user;
    o.faults = &context_fault;
    o.nfaults = 1;
    b = jbi_vk_create(cfg, &o, scale, &result);
    *status = b != NULL ? JBI_CREATE_OK : JBI_CREATE_UNSUPPORTED;
    return b;
}

static jb_context *faulty_context(const char *call, int skip, int vk_result)
{
    jbi_config cfg;

    context_fault.call = call;
    context_fault.skip = skip;
    context_fault.result = vk_result;
    jbi_config_default(&cfg);
    cfg.log = on_log;
    cfg.backend = faulty_factory;
    return jbi_context_create(&cfg);
}

/*
 * Checkpoints on a device that fails, through a context, so that what the
 * context records is checked too: the device lost at the first command
 * buffer begun after creation's (vkBeginCommandBuffer), which the save's
 * copy needs. Begin fails (no memory, the only failure it has), says why,
 * and leaves no checkpoint active, in the context or in the policy: a
 * second begin fails the same way, not as nested. And a device lost at the
 * command buffer a rollback's restore needs (after a flush submitted
 * begin's): the rollback says VRAM was not restored, the context's
 * checkpoint ends, and the backend has stopped. No wait is needed for
 * either.
 */
static void test_checkpoint_device_fault(void)
{
    jb_context *ctx;
    jbi_checkpoint_result r1, r2;
    long begun = not_begun, rolled = not_rolled_back;

    quiet_log = 1;
    ctx = faulty_context("vkBeginCommandBuffer", 1, VK_LOST);
    if (ctx == NULL) {
        quiet_log = 0;
        fail("checkpoint device fault: no context");
        return;
    }
    r1 = jbi_checkpoint_begin(ctx);
    r2 = jbi_checkpoint_begin(ctx);
    ++checks;
    if (r1 == JBI_CHECKPOINT_OK || ctx->checkpoint_active)
        fail("checkpoint on a device lost at its save: begun");
    if (r2 == JBI_CHECKPOINT_OK || r2 == JBI_CHECKPOINT_ACTIVE)
        fail("checkpoint on a lost device, again: begun or nested");
    if (!jbi_vk_failed(jbi_vk_from(jbi_context_backend(ctx))))
        fail("checkpoint device fault: the device did not fail");
    if (not_begun - begun != 1)
        fail("checkpoint on a lost device: not said once");
    jbi_checkpoint_rollback(ctx); /* none active: harmless */
    jbi_context_destroy(ctx);

    ctx = faulty_context("vkBeginCommandBuffer", 2, VK_LOST);
    if (ctx == NULL) {
        quiet_log = 0;
        fail("rollback device fault: no context");
        return;
    }
    ++checks;
    if (jbi_checkpoint_begin(ctx) != JBI_CHECKPOINT_OK)
        fail("rollback device fault: begin failed before the fault");
    jbi_fill(ctx, 0, 0, 64, 64, 0xffu);
    jbi_flush(ctx);
    jbi_checkpoint_rollback(ctx);
    if (ctx->checkpoint_active)
        fail("rollback on a lost device: the checkpoint is still active");
    if (!jbi_vk_failed(jbi_vk_from(jbi_context_backend(ctx))))
        fail("rollback device fault: the device did not fail");
    if (not_rolled_back - rolled != 1)
        fail("rollback on a lost device: not said");
    jbi_context_destroy(ctx);
    quiet_log = 0;
}

/*
 * Depth export across a change of scale that fails (src/vk/vk.c,
 * vk_configure; include/jitterbug.h, jb_set_depth_export): a context at 1x
 * with a depth plane 320 wide, a rectangle drawn in front (0.0f) over
 * part of it, then a change to 2x with the k-th allocation of device
 * memory from there failing, k counting up until the change succeeds, and
 * the scaled pipelines' creation failing once. Each failure keeps 1x and
 * the plane as it was, its depths too (the plane's buffer is made before
 * the scaled plane, and put in place only once that is); the change that
 * succeeds gives the plane at 2x, every depth +INFINITY.
 */
static int depth_rect_ctx(jb_context *ctx)
{
    const uint32_t area[3] = {0xe3000000u, 0xe4000000u | 1023u | 511u << 10, 0xe5000000u};
    const uint32_t rect[3] = {0x60123456u, 10u | 20u << 16, 40u | 30u << 16};

    if (jbi_set_depth(ctx, 320) != JBI_CREATE_OK)
        return 0;
    jbi_gp0(ctx, area, 3);
    jbi_set_zclass(ctx, JBI_ZC_FRONT, 0, 0);
    jbi_gp0(ctx, rect, 3);
    jbi_set_zclass(ctx, JBI_ZC_CONSOLE, 0, 0);
    jbi_flush(ctx);
    return 1;
}

/* The plane at 1x: 0.0f in the rectangle, +INFINITY elsewhere. */
static int depth_as_drawn(jb_context *ctx)
{
    jbi_backend *b = jbi_context_backend(ctx);
    static uint32_t z[320 * 512];
    int w = 0, h = 0, bad = 0;

    b->test->depth_size(b, &w, &h);
    if (w != 320 || h != 512)
        return 0;
    b->test->read_depth(b, 0, 0, 320, 512, z);
    for (int y = 0; y < 512; ++y)
        for (int x = 0; x < 320; ++x)
            bad += z[y * 320 + x] !=
                   (x >= 10 && x < 50 && y >= 20 && y < 50 ? 0u : 0x7f800000u);
    return bad == 0;
}

static void test_depth_scale_faults(void)
{
    jb_context *ctx;
    int base, k, done = 0;
    char what[200];

    quiet_log = 1;
    /* the allocations before the change, counted by a fault that never
       fails */
    ctx = faulty_context("vkAllocateMemory", 1 << 30, VK_OOM);
    if (ctx == NULL || !depth_rect_ctx(ctx)) {
        fail("depth scale faults: no context");
        if (ctx != NULL)
            jbi_context_destroy(ctx);
        quiet_log = 0;
        return;
    }
    base = jbi_vk_fault_calls(jbi_vk_from(jbi_context_backend(ctx)), 0);
    jbi_context_destroy(ctx);
    for (k = 0; k < 8 && !done; ++k) {
        int got;

        ctx = faulty_context("vkAllocateMemory", base + k, VK_OOM);
        if (ctx == NULL || !depth_rect_ctx(ctx)) {
            snprintf(what, sizeof what, "depth scale faults: no context for allocation %d", k);
            fail(what);
            if (ctx != NULL)
                jbi_context_destroy(ctx);
            continue;
        }
        got = jbi_configure(ctx, 2, -1, 1);
        ++checks;
        if (got == 1) {
            if (!depth_as_drawn(ctx)) {
                snprintf(what, sizeof what, "depth scale faults: allocation %d failing: the "
                         "depths at 1x changed", k);
                fail(what);
            }
        } else if (got == 2) {
            uint32_t z[4];
            jbi_backend *b = jbi_context_backend(ctx);
            int w = 0, h = 0;

            done = 1;
            b->test->depth_size(b, &w, &h);
            b->test->read_depth(b, 20, 40, 2, 2, z);
            if (k < 2 || w != 640 || h != 1024 || z[0] != 0x7f800000u || z[3] != 0x7f800000u) {
                snprintf(what, sizeof what, "depth scale faults: at 2x after %d failing: a %d x "
                         "%d plane, 0x%08x", k, w, h, z[0]);
                fail(what);
            }
        } else {
            fail("depth scale faults: a scale neither 1x nor 2x");
        }
        if (jbi_vk_failed(jbi_vk_from(jbi_context_backend(ctx))))
            fail("depth scale faults: the device failed");
        jbi_context_destroy(ctx);
    }
    if (!done)
        fail("depth scale faults: 2x never made");
    /* the scaled pipelines refused, after the plane's buffer was made */
    ctx = faulty_context("vkCreateComputePipelines", 0, VK_OOM);
    ++checks;
    if (ctx == NULL) {
        /* creation makes pipelines too: count them first */
        ctx = faulty_context("vkCreateComputePipelines", 1 << 30, VK_OOM);
        if (ctx != NULL && depth_rect_ctx(ctx)) {
            int made = jbi_vk_fault_calls(jbi_vk_from(jbi_context_backend(ctx)), 0);

            jbi_context_destroy(ctx);
            ctx = faulty_context("vkCreateComputePipelines", made, VK_OOM);
        } else if (ctx != NULL) {
            jbi_context_destroy(ctx);
            ctx = NULL;
        }
    }
    if (ctx == NULL || !depth_rect_ctx(ctx)) {
        fail("depth scale faults: no context for the pipelines");
    } else if (jbi_configure(ctx, 2, -1, 1) != 1 || !depth_as_drawn(ctx) ||
               jbi_vk_failed(jbi_vk_from(jbi_context_backend(ctx)))) {
        fail("depth scale faults: the scaled pipelines refused: the depths at 1x changed");
    }
    if (ctx != NULL)
        jbi_context_destroy(ctx);
    quiet_log = 0;
}

/*
 * A depth readback within the work budget (src/vk/transfer.c,
 * depth_rows; vk_state.h, JBI_VK_BATCH_WORK): at 2x with a budget of 2^13
 * units (three rows of a 640-wide display at 2x), the plane of a whole
 * 1024 x 512 display read back in submissions of that much at most
 * (jbi_vk_stats.work_peak), and as soft reads it.
 */
static void test_depth_readback_work(void)
{
    jbi_vk_options o = shared_opt;
    jbi_config cfg;
    jbi_backend *s = NULL, *b;
    jbi_vk_stats st;
    uint32_t *za = NULL, *zb = NULL;
    size_t n = (size_t)2048 * 1024;
    int scale;

    o.batch_work = 1 << 13;
    b = readback_backend(2, &o);
    jbi_config_default(&cfg);
    cfg.log = on_log;
    cfg.scale = 2;
    s = jbi_soft_create(&cfg, &scale);
    za = calloc(n, sizeof *za);
    zb = calloc(n, sizeof *zb);
    if (b == NULL || s == NULL || scale != 2 || za == NULL || zb == NULL ||
        b->depth(b, 640) != JBI_CREATE_OK || s->depth(s, 640) != JBI_CREATE_OK) {
        fail("depth readback work: no backends");
    } else {
        jbi_prim p;

        memset(&p, 0, sizeof p);
        p.kind = JBI_PRIM_RECT;
        p.flags = JBI_F_DEPTH;
        p.zmode = JBI_Z_FRONT;
        p.clip_x1 = 1023;
        p.clip_y1 = 511;
        p.row0 = 100;
        p.row1 = 299;
        p.u.rect.x = 600;
        p.u.rect.y = 100;
        p.u.rect.w = 100;
        p.u.rect.h = 200;
        p.u.rect.g = 255;
        b->submit(b, &p);
        s->submit(s, &p);
        b->depth_scanout(b, 512, 0, 1024, 512, za);
        s->depth_scanout(s, 512, 0, 1024, 512, zb);
        jbi_vk_stats_get(jbi_vk_from(b), &st);
        ++checks;
        if (st.work_peak > st.work_budget || st.work_budget != (uint64_t)1 << 13)
            fail("depth readback work: a batch held more work than its budget");
        if (memcmp(za, zb, n * sizeof *za) != 0)
            fail("depth readback work: the depths differ from soft's");
        if (jbi_vk_failed(jbi_vk_from(b)))
            fail("depth readback work: the device failed");
    }
    free(za);
    free(zb);
    if (s != NULL)
        s->destroy(s);
    if (b != NULL)
        b->destroy(b);
}

/* The work ran on the device: submissions made and finished, dispatches
   and copies recorded, and a store's pixels can only have come back from
   it. */
static void test_ran(const char *expect)
{
    jbi_vk *v = jbi_vk_from(vk);
    jbi_vk_stats st;
    uint16_t px[2] = {0x1357, 0x2468}, got[2];

    vk->load(vk, 511, 255, 2, 1, px, mask_of(0, 0));
    vk->store(vk, 511, 255, 2, 1, got);
    jbi_vk_stats_get(v, &st);
    printf("device: %s; %llu submissions (%llu finished), %llu dispatches, %llu copies\n",
           jbi_vk_device_name(v), (unsigned long long)st.submits,
           (unsigned long long)st.completed, (unsigned long long)st.dispatches,
           (unsigned long long)st.copies);
    if (got[0] != px[0] || got[1] != px[1])
        fail("a load and a store on the device");
    if (st.submits == 0 || st.dispatches == 0 || st.copies == 0 || st.completed != st.submits)
        fail("the work did not run on the device");
    if (jbi_vk_failed(v))
        fail("the device failed");
    if (expect != NULL && strstr(jbi_vk_device_name(v), expect) == NULL)
        fail("not the expected device");
    ++checks;
}

/* ------------------------------------------------------------------------ */
/* Creation */

typedef struct {
    int left; /* allocations that succeed before one fails; -1 none fails */
    int made;
} budget;

static void *budget_alloc(void *user, size_t size)
{
    budget *b = user;

    if (b->left == 0)
        return NULL;
    if (b->left > 0)
        --b->left;
    ++b->made;
    return malloc(size);
}

static void budget_free(void *user, void *ptr)
{
    (void)user;
    free(ptr);
}

static void test_creation(void)
{
    jbi_config cfg;
    jbi_vk_options o = opt;
    jbi_backend *b;
    budget bud;
    int scale, result, k;
    char msg[120];

    jbi_config_default(&cfg);
    cfg.log = on_log;
    quiet_log = 1;
    o.loader = "libjitterbug-no-such-vulkan.so";
    b = jbi_vk_create(&cfg, &o, &scale, &result);
    if (b != NULL || result != JBI_VK_UNSUPPORTED)
        fail("no loader: not JBI_VK_UNSUPPORTED");
    o = opt;
    o.device = "no such device, surely";
    b = jbi_vk_create(&cfg, &o, &scale, &result);
    if (b != NULL || result != JBI_VK_UNSUPPORTED)
        fail("no such device: not JBI_VK_UNSUPPORTED");
    o.device = "99";
    b = jbi_vk_create(&cfg, &o, &scale, &result);
    if (b != NULL || result != JBI_VK_UNSUPPORTED)
        fail("device 99: not JBI_VK_UNSUPPORTED");
    /* Above 1x, at the scale asked for, through the factory too. */
    {
        jbi_create_status status;

        cfg.scale = 2;
        b = jbi_vk_create(&cfg, &opt, &scale, &result);
        if (b == NULL || result != JBI_VK_OK || scale != 2)
            fail("scale 2: not created at 2x");
        if (b != NULL)
            b->destroy(b);
        b = jbi_vk_factory(&cfg, &opt, &scale, &status);
        if (b == NULL || status != JBI_CREATE_OK || scale != 2)
            fail("the factory at scale 2: not created at 2x");
        if (b != NULL)
            b->destroy(b);
        cfg.scale = 1;
    }
    o.device = "0";
    b = jbi_vk_create(&cfg, &o, &scale, NULL);
    if (b == NULL)
        fail("device 0 not created");
    else
        b->destroy(b);
    /* Every allocation of the backend's own failing in turn. */
    cfg.alloc.alloc = budget_alloc;
    cfg.alloc.free = budget_free;
    cfg.alloc.user = &bud;
    for (k = 0; k < 100; ++k) {
        bud.left = k;
        bud.made = 0;
        b = jbi_vk_create(&cfg, &opt, &scale, &result);
        if (b != NULL)
            break;
        if (result != JBI_VK_NO_MEMORY) {
            snprintf(msg, sizeof msg, "allocation %d failing: result %d, not JBI_VK_NO_MEMORY",
                     k, result);
            fail(msg);
        }
    }
    if (b == NULL) {
        fail("no backend with 100 allocations");
    } else {
        printf("creation: %d allocations of its own\n", bud.made);
        b->destroy(b);
    }
    quiet_log = 0;
    checks += 5;
}

/* Seconds since some fixed time (C11's clock, which every platform has). */
static double seconds(void)
{
    struct timespec t;

    timespec_get(&t, TIME_UTC);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

/* Each part's time, printed as it ends: a run stopped from outside (a
   step's time limit) still says how far it got and what took long. */
static double started, part_began;

static void part_done(const char *name)
{
    double now = seconds();

    printf("vk_backend: %-28s %7.1f s (%.1f s in all)\n", name, now - part_began, now - started);
    part_began = lap_at = now;
}

#define PART(call) (call, part_done(#call))

int main(int argc, char **argv)
{
    const char *expect = NULL;
    jbi_config cfg;
    int scale, result, part = 0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--validation") == 0) {
            opt.validation = 1;
        } else if (strcmp(argv[i], "--expect-device") == 0 && i + 1 < argc) {
            expect = argv[++i];
        } else if (strcmp(argv[i], "--part") == 0 && i + 1 < argc) {
            part = atoi(argv[++i]);
            if (part < 1 || part > 4) {
                fprintf(stderr, "vk_backend: --part must be 1..4\n");
                return 2;
            }
        } else {
            fprintf(stderr, "usage: test_vk_backend [--validation] [--expect-device NAME] [--part 1..4]\n");
            return 2;
        }
    }
    /* Unbuffered: what a stopped run printed is in its log (Windows'
       runtime has no line buffering). */
    setvbuf(stdout, NULL, _IONBF, 0);
    started = part_began = seconds();
    buf_a = calloc(JBI_VRAM_W * JBI_VRAM_H, sizeof *buf_a);
    buf_b = calloc(JBI_VRAM_W * JBI_VRAM_H, sizeof *buf_b);
    pixels = calloc(JBI_VRAM_W * JBI_VRAM_H, sizeof *pixels);
    frame_a = calloc(FRAME_BYTES, 1);
    frame_b = calloc(FRAME_BYTES, 1);
    rgba_a = calloc(FRAME_BYTES, 2);
    rgba_b = calloc(FRAME_BYTES, 2);
    if (buf_a == NULL || buf_b == NULL || pixels == NULL || frame_a == NULL || frame_b == NULL ||
        rgba_a == NULL || rgba_b == NULL)
        return 1;

    shared_opt = opt;
    shared_opt.shared = jbi_vk_shared_create(&opt, on_log, NULL, &result);
    if (shared_opt.shared == NULL) {
        printf("FAIL: no Vulkan device to share\n");
        return 1;
    }
    if (part == 0 || part == 1 || part == 2) {
        jbi_config_default(&cfg);
        cfg.log = on_log;
        soft = jbi_soft_create(&cfg, &scale);
        vk = jbi_vk_create(&cfg, &opt, &scale, &result);
        if (soft == NULL || vk == NULL || scale != 1) {
            printf("FAIL: no backends (Vulkan: %s)\n",
                   vk != NULL ? "scale" : result == JBI_VK_NO_MEMORY ? "out of memory" : "unsupported");
            return 1;
        }
    }
    if (part == 0 || part == 1) {
        compare_vram("fresh VRAM");
        PART(test_fills());
        PART(test_loads());
        PART(test_row_loads());
        PART(test_copies());
        PART(test_scanout());
        PART(test_mix());
        PART(test_config());
        PART(test_unsupported());
        PART(test_bins());
        PART(test_triangles());
        PART(test_release_to_queue());
        PART(test_dither_switch());
        PART(test_line_bins());
        PART(test_lines_rects());
        PART(test_queue_capacity());
        PART(test_queue_capacity_scaled());
        PART(test_line_dither());
        PART(test_palettes());
        PART(test_clut_order());
        PART(test_self_sampling());
        PART(test_draw_hazards());
        PART(test_pool_lifetime());
        PART(test_released_snapshots());
        PART(test_snapshot_runs());
        PART(test_persp_extremes());
        PART(test_textured_rects());
        PART(test_scaled_bins());
        PART(test_rect_fill_bins());
        PART(test_scaled_draw());
        PART(test_scaled_routes());
        PART(test_scaled_spans());
        PART(test_persp_segments());
        PART(test_row_owners(1, 0));
        PART(test_row_owners(1, 1));
        PART(test_row_owners(3, 0));
        PART(test_row_owners(3, 1));
        PART(test_entry_rows());
        PART(test_direct_upload());
        PART(test_persp_divisions());
        PART(test_persp_pipelines());
    }
    if (part == 0 || part == 2) {
        PART(test_scaled_stale());
        PART(test_checkpoints());
        PART(test_scaled());
        PART(test_scanout_scales());
        PART(test_frames_in_flight());
        PART(test_frames_in_flight_large());
        PART(test_held_self_sampling());
        PART(test_work_split());
        PART(test_released_upload());
        PART(test_clear_upload());
        PART(test_repeat_bins(1));
        PART(test_repeat_bins(3));
        PART(test_repeat_sources(1));
        PART(test_repeat_sources(2));
        PART(test_repeat_depth());
        PART(test_visible_rows());
        PART(test_deferred_1x());
        PART(test_bins_worst());
        PART(test_ran(expect));
    }
    if (vk != NULL) {
        if (jbi_vk_from(vk) != NULL && jbi_vk_failure(jbi_vk_from(vk)) != 0)
            fail("the main backend failed");
        vk->destroy(vk);
        soft->destroy(soft);
        vk = NULL;
        soft = NULL;
    }
    /* The tests from here make backends of their own. */
    if (part == 0 || part == 3) {
        PART(test_creation());
        PART(test_creation_faults());
        PART(test_wait_fault());
        PART(test_teardown_faults());
        PART(test_checkpoint_fault());
        PART(test_scaled_faults());
    }
    if (part == 0 || part == 4) {
        PART(test_checkpoint_device_fault());
        PART(test_readback_mark());
        PART(test_dropped_submission());
        PART(test_frames_in_flight_faults());
        PART(test_sync_ranges());
        PART(test_scanout_bands());
        PART(test_readback_faults());
        PART(test_depth_scale_faults());
        PART(test_depth_readback_work());
    }
    /* what the backends left behind on it, the layer says here */
    jbi_vk_shared_destroy(shared_opt.shared);

    free(buf_a);
    free(buf_b);
    free(pixels);
    free(frame_a);
    free(frame_b);
    free(rgba_a);
    free(rgba_b);
    if (validation_errors > 0) {
        printf("FAIL: %ld validation errors\n", validation_errors);
        return 1;
    }
    if (failures > 0) {
        printf("FAIL: %ld of %ld checks\n", failures, checks);
        return 1;
    }
    printf("ok: %ld checks\n", checks);
    return 0;
}
