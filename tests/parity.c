/*
 * parity: the same command streams on two backends, compared where the
 * streams themselves look. A reference backend (the software one) and a
 * candidate (the backend under test, given as a factory: backend_select.h)
 * each get a context, every operation goes to both, and wherever a stream
 * observes the GPU the two must agree exactly: both VRAM planes, raw
 * (backend.h, read_raw), and whatever the observation returns (stored
 * pixels, GPUREAD and GPUSTAT words, scanout bytes, frames, return values).
 *
 * The contexts run under normal batching: nothing is flushed for the
 * comparison's sake, so a backend that misses a hazard's flush, or takes a
 * palette snapshot at the wrong moment, shows it. Comparing after every
 * operation would flush every batch and hide exactly those, so that is
 * only the localising mode (--per-op): after each operation both contexts
 * finish their queued work and their planes are compared, which names the
 * first operation after which they differ. Unless --no-localise is given,
 * an input that differs is played again that way to localise it; when the
 * per-operation run shows no difference, the difference depends on
 * batching and the report says so.
 *
 * Each input is played twice, and differs if either run differs:
 *   - plain: compared only where the stream itself looks (a capture the
 *     trace records, a store, a scanout, a GPUREAD or GPUSTAT read, a
 *     return value) and at the end, so the batching is the stream's own;
 *   - instrumented: the raw planes compared as well at every observation
 *     point, before any call that can finish queued work or fill in stale
 *     tiles (and after it), and at a conformance list's pass boundaries.
 *     A raw read makes a backend that records work run what it recorded
 *     (backend.h, "Released work"), which changes how that backend batches:
 *     a fault that needs two operations batched together can be hidden by
 *     a read between them, which is why the plain run is there.
 * The instrumented run's frequent points (a raw snapshot after every seed
 * GP0 command, and at every wait of a conformance list) are sampled: the
 * first, every SAMPLE-th and, for waits, the last; --exhaustive takes them
 * all.
 *
 *   parity [OPTIONS] seed TRACE.jbt...
 *       the seed traces (tests/seed/FORMAT.md) in sequence on one pair of
 *       contexts (with --alone, each from its prelude on fresh ones),
 *       compared at every CAPTURE, STORE, PRESENT, VRAM_GET, CONFIGURE,
 *       GP0 return, PRECISE_STATS and at each scene's end;
 *   parity [OPTIONS] jbc LIST.jbc...
 *       conformance lists (tests/conformance/FORMAT.md) through the public
 *       API (jb_create's internal form with a factory, src/api/api.h),
 *       compared at every READ, WAIT and DRAWSYNC, at LOOP and at the end
 *       of every pass of the main loop (jb_vram_read and the planes), and
 *       at the end (the planes, and jb_frame of all of VRAM);
 *   parity [OPTIONS] fuzz FIRST LAST OPS FEATURES
 *       seeded random streams for seeds FIRST..LAST of OPS operations
 *       each, made only of the features listed (below), compared at every
 *       store and scanout and at the end.
 *
 * Options:
 *   --backend NAME     the candidate (backend_select.h; default
 *                      JB_TEST_BACKEND, else soft)
 *   --reference NAME   the reference (default soft)
 *   --scale S          seed: every scale above 1x the traces set becomes
 *                      S (FORMAT.md, "Other scales"); jbc and fuzz: the
 *                      contexts' scale (default 1)
 *   --threads N        seed: N threads forced at every configuration;
 *                      jbc and fuzz: the contexts' threads (default 1)
 *   --exact-1x 0|1     fuzz: jbi_config.exact_1x (default 1)
 *   --passes P         jbc: passes of the main loop played, the first
 *                      included (default 3: the fixtures' pass 1 and
 *                      their window of 2)
 *   --require-threads N   refuse to run (exit status 2) unless both
 *                      contexts run on N rasterising threads (jbi_threads):
 *                      a run meant to test queued work must not quietly
 *                      draw at once, as a build without threads would
 *   --run plain|instrumented|both   which of the two runs (default both)
 *   --exhaustive       every frequent observation point of the instrumented
 *                      run, not a sample
 *   --per-op           compare after every operation (localising mode)
 *   --no-localise      report a difference without localising it
 *
 * Fuzz features, comma-separated, as each phase of the Vulkan backend
 * (docs/plan.md) adds them: fill, load, store, copy, mask (GP0(E6h) mask
 * settings for loads, copies and drawing), scanout (15- and 24-bit,
 * display off, the default area); tri (untextured flat and Gouraud
 * triangles and quads, equal-colour Gouraud too, small, large, huge,
 * crowded and at the coordinates' extremes (fuzz_tri), with
 * semi-transparency, dithering, drawing areas, one-pixel and empty ones
 * too, and offsets); line (flat and Gouraud lines and polylines, short,
 * long, horizontal, vertical, diagonal, one pixel, steep and shallow, at
 * the coordinates' extremes, at the drawing area's edges and crowded,
 * fuzz_line); rect (untextured rectangles of every size, up to 1023 by
 * 511 and empty, at the extremes, the area's edges and crowded,
 * fuzz_rect), both with the drawing areas and offsets triangles have;
 * tex (textured triangles and rectangles, only the one of the two when
 * the stream names only tri or rect: 4-, 8- and 15-bit, the stream's own
 * few CLUTs at the hot spot and where 8-bit ones wrap at x = 1024, with
 * transfers landing on them, the hot spot's texture page, which crowded
 * triangles sample, windows, raw and modulated, loads with transparent
 * and semi-transparent texels; perspective-correct triangles, the depths
 * given with jbi_gp0_subpixel, some with attributes of their own or drawn
 * in one pass only, texture mapping switched, a perspective span from the
 * seed; with rect too, the textured rectangles placed, sized and crowded
 * as untextured ones, flipped, from u 0 or 255, which flipped is 256);
 * cache (the CLUT cache switched and cleared); config (jbi_configure mid-stream: dithering
 * default, off or on, and now and then one thread against four, so that
 * drawing at once and queueing follow each other); checkpoint
 * (jbi_checkpoint_begin, then later in the stream mostly a rollback, at
 * times a nested begin, which must be refused, or configuration, threads
 * and the CLUT cache switch, which must be left as they are; a stream may
 * end inside one, rolled back or not, and the other operations go on
 * inside it); stale (the 1x plane's stale tiles, which without primitives
 * nothing else makes: LOWRES_MARK over random rectangles, LOWRES_RESOLVE,
 * VRAM_GET, and exact_1x switched); raw (POKE, backend.h's write_raw, of
 * random rectangles of either plane, so that a scaled block holds
 * different pixels and the planes differ, and HIRES_REPLICATE, both
 * outside checkpoints); rescale (jbi_configure at another scale, 1x to 5x
 * and now and then 8x, which makes the scaled plane again from the 1x
 * one; config goes back to the stream's own); blocks (above 1x, scaled
 * blocks POKEd with different pixels, the top-left one's mask bit unlike
 * the rest's, read back by store and, marked stale, store_1x: averaging
 * and resolving on blocks that are not one colour); precise (every
 * triangle, quad and single line given sub-pixel positions with
 * jbi_gp0_subpixel, used above 1x: the vertex's own, the slack's corners
 * or anywhere in it, now and then only some vertices', a quarter of the
 * polygons slivers of doubled area one in 1/256 pixels, rarely one pass
 * only: precise_positions); preload (the contexts made at 1x, all of VRAM
 * loaded, then configured at the stream's scale, which fills the scaled
 * plane from it: texels and CLUTs for a stream that loads nothing); alpha
 * (every scanout also widened to jb_frame's R, G, B, A by jbi_frame_rgba,
 * as jb_frame does, in a frame alpha mode switched between scanouts,
 * opaque or mask, by a sequence of its own that leaves the stream's
 * operations as they are without it; both compared, and the reference's
 * A checked against its scanout's mask bits); depth (depth export on, a
 * window of 64 to 640 columns by the seed, the depth planes compared with
 * the VRAM planes and every scanout's display area read as
 * jb_frame_depth reads it, wrapping at the plane's edges and +INFINITY
 * outside the window: perspective-correct triangles' and some untextured
 * triangles' given depths by the console's rule, and now and then
 * untextured triangles and single lines with depths of their own at an
 * exponent of their own, as the friendly level's records give them
 * (JBI_ZC_VERTS), a whole operation's primitives far, or all at one
 * integer depth at exponent 0, as debug draw IDs give them, JBI_ZC_CONST,
 * whatever their own). And sets: phase2 (fill,
 * load, store, copy, mask, scanout), phase3 (phase2, tri and config),
 * phase4 (tri, line, rect, tex, cache and phase3), all (phase4 and
 * checkpoint) and vram (phase2, checkpoint, config, stale, raw, rescale
 * and blocks: everything but primitives).
 *
 * A candidate that leaves primitives undrawn because it does not support
 * them yet (backend_select.h, jbt_unsupported_draws) differs on that
 * input, whatever its pixels show, and is not localised.
 *
 * Exit status: 0 when every input agrees, 1 when one differs (each
 * difference printed as a DIFF line, and its localisation as a LOCALISED
 * line), 2 for a usage error, an unreadable input or a backend that cannot
 * be created.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jitterbug.h>

#include "api/api.h"
#include "backend_select.h"
#include "core/context.h"
#include "core/printf.h"
#include "raster/depth.h"
#include "raster/policy.h"
#include "jbc.h"
#include "trace.h"

static struct {
    const char *name[2]; /* reference, candidate */
    jbi_backend_factory factory[2];
    void *user[2];
    int per_op, localise, alone;
    int scale, threads, exact_1x, passes;
    int require_threads; /* --require-threads: 0, or the threads both must run on */
    int runs;            /* --run: bit 0 plain, bit 1 instrumented */
    int exhaustive;
} opt = {{"soft", NULL}, {NULL, NULL}, {NULL, NULL}, 0, 1, 0, 0, 0, 1, 3, 0, 3, 0};

/* The instrumented run's sampling of frequent observation points. */
enum { SAMPLE = 256 };

static void die(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    fprintf(stderr, "parity: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(2);
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n != 0 ? n : 1);

    if (p == NULL)
        die("out of memory");
    return p;
}

/* ------------------------------------------------------------------------ */
/* A fake precise table per context (FORMAT.md, "Fake precise-vertex
   table"), for the seed traces */

enum { PRECISE_MAX = 2048 };

typedef struct {
    int enabled, count;
    uint32_t key[PRECISE_MAX];
    jbi_precise_vertex v[PRECISE_MAX];
    unsigned lookups, hits;
} Fake;

static void fake_record(Fake *f, uint32_t sxy, const jbi_precise_vertex *v)
{
    int i;

    if (!f->enabled)
        return;
    for (i = 0; i < f->count && f->key[i] != sxy; ++i)
        ;
    if (i < f->count) {
        f->v[i] = *v;
    } else if (f->count < PRECISE_MAX) {
        f->key[f->count] = sxy;
        f->v[f->count++] = *v;
    }
}

static int fake_enabled(void *user)
{
    return ((Fake *)user)->enabled;
}

static int fake_lookup(void *user, uint32_t sxy, jbi_precise_vertex *v)
{
    Fake *f = user;
    int i;

    ++f->lookups;
    for (i = 0; i < f->count; ++i)
        if (f->key[i] == sxy) {
            ++f->hits;
            *v = f->v[i];
            return 1;
        }
    return 0;
}

static unsigned fake_lookup_poly(void *user, const uint32_t *sxy, int n, jbi_precise_vertex *v)
{
    unsigned mask = 0;
    int i;

    for (i = 0; i < n; ++i)
        if (fake_lookup(user, sxy[i], &v[i]))
            mask |= 1u << i;
    return mask;
}

/* ------------------------------------------------------------------------ */
/* The pair of contexts, and the comparisons */

typedef struct {
    jb_context *ctx[2];
    Fake fake[2];
    jbi_precise_source source[2];
    int per_op;
    int instrumented;  /* the instrumented run (above), or the plain one */
    unsigned long frequent; /* frequent observation points met so far */
    unsigned op;       /* the current operation's index in the input */
    char what[256];    /* the current operation */
    int differs;
    int unsupported;   /* the difference: a backend left primitives undrawn */
    const char *kind;  /* what the first difference is in (planes, a returned value, ...) */
    char diff[640];    /* the first difference */
    unsigned long observations;
} Pair;

static Pair pair;

static void differ(Pair *p, const char *kind, const char *fmt, ...)
    JBI_PRINTF(3, 4);

/* Whether either backend has left primitives undrawn that it does not
   support yet (backend_select.h): a difference of its own, reported as
   such (and not localised), whether or not any pixel shows it. The
   reference is checked too, since --reference may name any backend. */
static int undrawn(Pair *p)
{
    int k;

    if (p->differs)
        return p->unsupported;
    for (k = 0; k < 2; ++k) {
        long n = p->ctx[k] != NULL ? jbt_unsupported_draws(p->ctx[k]) : 0;

        if (n == 0)
            continue;
        p->differs = p->unsupported = 1;
        p->kind = "undrawn primitives";
        snprintf(p->diff, sizeof p->diff,
                 "%s (the %s) did not draw %ld primitive%s it does not support yet, so this "
                 "input cannot be compared on it",
                 opt.name[k], k == 0 ? "reference" : "candidate", n, n == 1 ? "" : "s");
        return 1;
    }
    return 0;
}

/* The first difference of the input: kind says what differs ("the
   planes", "a returned value", ...), for the localiser's report. */
static void differ(Pair *p, const char *kind, const char *fmt, ...)
{
    va_list ap;

    if (p->differs || undrawn(p))
        return;
    p->differs = 1;
    p->kind = kind;
    va_start(ap, fmt);
    vsnprintf(p->diff, sizeof p->diff, fmt, ap);
    va_end(ap);
}

static void compare_int(Pair *p, const char *what, long long a, long long b)
{
    if (a != b)
        differ(p, "a returned value", "%s: %s %lld, %s %lld", what, opt.name[0], a, opt.name[1], b);
}

/* n 16-bit pixels returned by both, rows w apart. */
static void compare_pixels(Pair *p, const char *what, const uint16_t *a, const uint16_t *b,
                           size_t n, int w)
{
    size_t i, count = 0, first = 0;

    for (i = 0; i < n; ++i)
        if (a[i] != b[i] && count++ == 0)
            first = i;
    if (count != 0)
        differ(p, "the returned pixels", "%s: %zu of %zu pixels differ; first at (%d, %d) of the rectangle: %s 0x%04x, "
                  "%s 0x%04x",
               what, count, n, (int)(first % (size_t)w), (int)(first / (size_t)w), opt.name[0],
               a[first], opt.name[1], b[first]);
}

static void compare_bytes(Pair *p, const char *what, const unsigned char *a,
                          const unsigned char *b, size_t n, size_t stride)
{
    size_t i, count = 0, first = 0;

    for (i = 0; i < n; ++i)
        if (a[i] != b[i] && count++ == 0)
            first = i;
    if (count != 0)
        differ(p, "the returned bytes", "%s: %zu of %zu bytes differ; first at byte %zu of row %zu: %s 0x%02x, "
                  "%s 0x%02x",
               what, count, n, first % stride, first / stride, opt.name[0], a[first],
               opt.name[1], b[first]);
}

/* Both planes of both contexts, raw, in bands of rows. */
enum { BAND = 32, WIDTH_MAX = JBI_VRAM_W * JBI_MAX_SCALE };
static uint16_t band[2][(size_t)WIDTH_MAX * BAND];

static void compare_depth(Pair *p, const char *where);

static void compare_planes(Pair *p, const char *where)
{
    static const char *const plane_name[2] = {"1x", "scaled"};
    int plane;

    ++p->observations;
    (void)undrawn(p);
    for (plane = 0; plane < 2 && !p->differs; ++plane) {
        int w[2], h[2], has[2], k, y;
        unsigned long count = 0;
        int x0 = 0, y0 = 0, x1 = -1, y1 = -1, fx = 0, fy = 0;
        uint16_t fa = 0, fb = 0;

        for (k = 0; k < 2; ++k)
            has[k] = jbt_plane_size(p->ctx[k], plane, &w[k], &h[k]);
        if (has[0] != has[1] || w[0] != w[1] || h[0] != h[1]) {
            differ(p, "the planes", "%s: the %s plane is %d x %d on %s, %d x %d on %s", where,
                   plane_name[plane], w[0], h[0], opt.name[0], w[1], h[1], opt.name[1]);
            return;
        }
        if (!has[0])
            continue;
        for (y = 0; y < h[0]; y += BAND) {
            int rows = h[0] - y < BAND ? h[0] - y : BAND, x, r;

            for (k = 0; k < 2; ++k)
                jbt_ops(p->ctx[k])->read_raw(jbi_context_backend(p->ctx[k]), plane, 0, y, w[0],
                                            rows, band[k]);
            if (memcmp(band[0], band[1], (size_t)w[0] * rows * sizeof band[0][0]) == 0)
                continue;
            for (r = 0; r < rows; ++r)
                for (x = 0; x < w[0]; ++x) {
                    size_t i = (size_t)r * w[0] + x;

                    if (band[0][i] == band[1][i])
                        continue;
                    if (count++ == 0) {
                        fx = x0 = x1 = x;
                        fy = y0 = y + r;
                        fa = band[0][i];
                        fb = band[1][i];
                    }
                    x0 = x < x0 ? x : x0;
                    x1 = x > x1 ? x : x1;
                    y1 = y + r;
                }
        }
        if (count != 0)
            differ(p, "the planes", "%s: the %s plane (%d x %d): %lu pixel%s differ%s in (%d, %d)-(%d, %d); "
                      "first at (%d, %d): %s 0x%04x, %s 0x%04x",
                   where, plane_name[plane], w[0], h[0], count, count == 1 ? "" : "s",
                   count == 1 ? "s" : "", x0, y0, x1, y1, fx, fy,
                   opt.name[0], fa, opt.name[1], fb);
    }
    if (!p->differs && jbi_depth_width(p->ctx[0]) > 0)
        compare_depth(p, where);
}

/* The depth planes (backend.h, depth; read_depth) of both contexts, where
   depth export is on: their sizes and every pixel's bits. */
static uint32_t zband[2][(size_t)WIDTH_MAX * BAND];
/* Of the depth pixels compared, how many held a depth drawn from vertices
   (neither 0.0f nor +INFINITY): that the comparison saw some. */
static unsigned long long depth_compared, depth_drawn;

static void compare_depth(Pair *p, const char *where)
{
    int w[2], h[2], k, y;
    unsigned long count = 0;
    int fx = 0, fy = 0;
    uint32_t fa = 0, fb = 0;

    if (p->differs)
        return;
    for (k = 0; k < 2; ++k)
        jbt_ops(p->ctx[k])->depth_size(jbi_context_backend(p->ctx[k]), &w[k], &h[k]);
    if (w[0] != w[1] || h[0] != h[1]) {
        differ(p, "the depth planes", "%s: the depth plane is %d x %d on %s, %d x %d on %s",
               where, w[0], h[0], opt.name[0], w[1], h[1], opt.name[1]);
        return;
    }
    for (y = 0; y < h[0]; y += BAND) {
        int rows = h[0] - y < BAND ? h[0] - y : BAND;
        size_t i;

        for (k = 0; k < 2; ++k)
            jbt_ops(p->ctx[k])->read_depth(jbi_context_backend(p->ctx[k]), 0, y, w[0], rows,
                                          zband[k]);
        depth_compared += (unsigned long long)w[0] * rows;
        for (i = 0; i < (size_t)w[0] * rows; ++i)
            depth_drawn += zband[0][i] != 0u && zband[0][i] != 0x7f800000u;
        if (memcmp(zband[0], zband[1], (size_t)w[0] * rows * sizeof zband[0][0]) == 0)
            continue;
        for (i = 0; i < (size_t)w[0] * rows; ++i)
            if (zband[0][i] != zband[1][i] && count++ == 0) {
                fx = (int)(i % (size_t)w[0]);
                fy = y + (int)(i / (size_t)w[0]);
                fa = zband[0][i];
                fb = zband[1][i];
            }
    }
    if (count != 0)
        differ(p, "the depth planes", "%s: the depth plane (%d x %d): %lu pixels differ; first at "
                  "(%d, %d): %s 0x%08x, %s 0x%08x",
               where, w[0], h[0], count, fx, fy, opt.name[0], fa, opt.name[1], fb);
}

/* The raw planes at an observation point of the instrumented run only:
   a raw read changes how a backend that records work batches it. */
static void observe(Pair *p, const char *where)
{
    if (p->instrumented)
        compare_planes(p, where);
}

/* The same at a frequent point (a seed GP0 command, a conformance list's
   wait), sampled: the first, every SAMPLE-th, and last when the caller
   knows it is the last; every one with --exhaustive or op by op. */
static void observe_frequent(Pair *p, const char *where, int last)
{
    unsigned long k = p->frequent++;

    if (p->instrumented && (opt.exhaustive || p->per_op || last || k % SAMPLE == 0))
        compare_planes(p, where);
}

/* After an operation: in the localising mode, everything finished on both
   and the planes compared. */
static void after_op(Pair *p)
{
    if (!p->per_op || p->differs)
        return;
    jbi_flush(p->ctx[0]);
    jbi_flush(p->ctx[1]);
    compare_planes(p, "with everything queued drawn");
}

/*
 * The end of an input: the planes as the released work left them, then
 * again with everything still queued drawn on both. The second look is the
 * one that tests the final batch: without it a backend that loses queued
 * work (a fill never drawn) agrees with the reference to the end, which
 * holds it queued too.
 */
static void compare_end(Pair *p, const char *where)
{
    char what[160];

    snprintf(what, sizeof what, "%s, raw", where);
    compare_planes(p, what);
    jbi_flush(p->ctx[0]);
    jbi_flush(p->ctx[1]);
    snprintf(what, sizeof what, "%s, with everything queued drawn", where);
    compare_planes(p, what);
}

static void set_what(Pair *p, const char *fmt, ...) JBI_PRINTF(2, 3);

static void set_what(Pair *p, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(p->what, sizeof p->what, fmt, ap);
    va_end(ap);
}

/* More of the current operation's description. */
static void add_what(Pair *p, const char *fmt, ...) JBI_PRINTF(2, 3);

static void add_what(Pair *p, const char *fmt, ...)
{
    size_t at = strlen(p->what);
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(p->what + at, sizeof p->what - at, fmt, ap);
    va_end(ap);
}

static jb_context *create_internal(Pair *p, int k, const jbi_config *base)
{
    jbi_config cfg = *base;
    jbi_create_status status;
    jb_context *ctx;

    cfg.backend = opt.factory[k];
    cfg.backend_user = opt.user[k];
    memset(&p->fake[k], 0, sizeof p->fake[k]);
    p->source[k].enabled = fake_enabled;
    p->source[k].lookup = fake_lookup;
    p->source[k].lookup_poly = fake_lookup_poly;
    p->source[k].user = &p->fake[k];
    cfg.precise = &p->source[k];
    ctx = jbi_context_create_status(&cfg, &status);
    if (ctx == NULL)
        die("%s: no context: %s", opt.name[k],
            status == JBI_CREATE_UNSUPPORTED ? "the backend cannot run on this system"
                                             : "out of memory");
    (void)jbt_ops(ctx);
    return ctx;
}

/* --require-threads: the contexts as configured run on the threads asked
   for, so the run tests what it is meant to (queued work, with soft's
   queue mode above one thread). */
static void check_threads(Pair *p)
{
    int k;

    if (opt.require_threads == 0)
        return;
    for (k = 0; k < 2; ++k)
        if (jbi_threads(p->ctx[k]) != opt.require_threads)
            die("%s runs on %d thread%s, not the %d --require-threads asks for: this run "
                "would not test queued work",
                opt.name[k], jbi_threads(p->ctx[k]), jbi_threads(p->ctx[k]) == 1 ? "" : "s",
                opt.require_threads);
}

static void destroy_pair(Pair *p)
{
    int k;

    (void)undrawn(p);
    for (k = 0; k < 2; ++k) {
        if (p->ctx[k] != NULL && p->ctx[k]->api != NULL)
            jb_destroy(p->ctx[k]);
        else
            jbi_context_destroy(p->ctx[k]);
        p->ctx[k] = NULL;
    }
}

/* ------------------------------------------------------------------------ */
/* The seed traces */

static int map_scale(int scale)
{
    return opt.scale > 1 && scale > 1 ? opt.scale : scale;
}

/* The prelude of a scene alone (FORMAT.md, "Running a scene alone"). */
static void seed_prelude(Pair *p, const trace_reader *r, const trace_prelude *pre)
{
    int k;
    uint32_t i;

    for (k = 0; k < 2; ++k) {
        jb_context *c = p->ctx[k];
        Fake *f = &p->fake[k];

        jbi_configure(c, map_scale(pre->scale), pre->dither,
                      opt.threads > 0 ? opt.threads : pre->threads);
        jbi_reset_state(c);
        jbi_set_exact_1x(c, pre->exact_1x);
        jbi_set_texture_mapping(c, pre->texture_mapping);
        f->enabled = 1;
        f->count = 0;
        for (i = 0; i < pre->precise_count; ++i) {
            uint32_t key;
            jbi_precise_vertex v;

            trace_precise_entry(r, pre, i, &key, &v.x, &v.y, &v.z);
            fake_record(f, key, &v);
        }
        f->enabled = pre->precise_enabled != 0;
        f->lookups = pre->precise_lookups;
        f->hits = pre->precise_hits;
    }
}

static void seed_store(Pair *p, trace_reader *r)
{
    int v[4], k, i;
    uint32_t n;
    uint16_t *got[2];

    for (i = 0; i < 4; ++i)
        v[i] = trace_i32(r);
    n = trace_u32(r);
    free(trace_u16s(r, n)); /* the recording's pixels are seed_replay's to check */
    add_what(p, " (%d, %d) %d x %d", v[0], v[1], v[2], v[3]);
    /* Raw first: the store finishes queued work and may fill in stale
       tiles, which could hide a difference in either. */
    observe(p, "the planes before the store");
    for (k = 0; k < 2; ++k) {
        got[k] = xmalloc((size_t)n * sizeof *got[k]);
        jbi_store(p->ctx[k], v[0], v[1], v[2], v[3], got[k]);
    }
    compare_pixels(p, "the pixels stored", got[0], got[1], n, ((v[2] - 1) & 0x3ff) + 1);
    observe(p, "the planes after the store");
    free(got[0]);
    free(got[1]);
}

/*
 * The fuzz's alpha feature (fuzz_run): with scan_alpha set, each scanout
 * is also widened to jb_frame's R, G, B, A, as jb_frame widens it
 * (jbi_frame_rgba), in the frame alpha mode the stream has come to: the
 * mode switches between scanouts by a sequence of the stream's own
 * (scan_alpha_state), not the operations' generator, so that a stream's
 * operations are the same with the feature as without it.
 */
static int scan_alpha;
static uint32_t scan_alpha_state;
static unsigned char rgba_row[2][(size_t)JBI_VRAM_W * JBI_MAX_SCALE * 4];

/* Both scanouts f (format, w x h pixels, rows stride bytes apart, of a
   display enabled or not) widened a row at a time in the next mode and
   compared, and the reference's A checked against its own scanout's
   mask bits: 255 where set and 0 where clear in the mask mode (255 in
   24-bit mode, 0 for a disabled display), 255 everywhere opaque. */
static void compare_rgba(Pair *p, unsigned char *const *f, int format, int w, int h, int stride,
                         int enabled)
{
    size_t n = (size_t)w * h, count = 0, first = 0, bad = 0, i;
    int mode, k, y;

    scan_alpha_state = scan_alpha_state * 1103515245u + 12345u;
    mode = (scan_alpha_state >> 16 & 1) ? JB_FRAME_ALPHA_MASK : JB_FRAME_ALPHA_OPAQUE;
    add_what(p, ", frame alpha %s", mode == JB_FRAME_ALPHA_MASK ? "mask" : "opaque");
    for (y = 0; y < h; ++y) {
        const unsigned char *src = f[0] + (size_t)y * stride;

        for (k = 0; k < 2; ++k) {
            memcpy(rgba_row[k], f[k] + (size_t)y * stride, (size_t)stride);
            jbi_frame_rgba(rgba_row[k], (size_t)w, format, enabled, mode);
        }
        for (i = 0; i < (size_t)w * 4; ++i)
            if (rgba_row[0][i] != rgba_row[1][i] && count++ == 0)
                first = (size_t)y * w * 4 + i;
        for (i = 0; i < (size_t)w; ++i) {
            int want = 255;

            if (mode == JB_FRAME_ALPHA_MASK)
                want = !enabled ? 0
                       : format == JBI_SCANOUT_RGB24 ? 255
                       : (src[2 * i + 1] & 0x80) ? 255
                                                 : 0;
            bad += rgba_row[0][4 * i + 3] != want;
        }
    }
    if (count != 0)
        differ(p, "the returned bytes",
               "jb_frame's R, G, B, A (jbi_frame_rgba): %zu of %zu bytes differ; first at byte "
               "%zu of row %zu",
               count, n * 4, first % ((size_t)w * 4), first / ((size_t)w * 4));
    compare_int(p, "jb_frame's A bytes unlike the scanout's mask bits", (long long)bad, 0);
}

/* A scanout on both, compared: the frame's size, format and bytes (and
   with the fuzz's alpha feature, jb_frame's R, G, B, A of them). */
/* The depth of the display area at (x, y), w x h (jbi_display_area's,
   as jb_frame_depth takes it) on both, as jb_frame_depth reads it
   (jbi_depth_scanout: wrapping at the plane's edges, +INFINITY outside the
   window), in bands of 1x rows, compared bit for bit. */
static void compare_depth_scanout(Pair *p, int x, int y, int w0, int h0, int rgb24_mode)
{
    enum { ROWS = 16 };
    int w, h, rgb24, n = jbi_scale(p->ctx[0]), r, k;
    size_t count;
    uint32_t *z[2];

    jbi_display_area(w0, h0, rgb24_mode, &w, &h, &rgb24);
    count = (size_t)w * n * ROWS * n;
    z[0] = xmalloc(count * sizeof *z[0]);
    z[1] = xmalloc(count * sizeof *z[1]);
    for (r = 0; r < h && !p->differs; r += ROWS) {
        int rows = h - r < ROWS ? h - r : ROWS;
        size_t i, m = (size_t)w * n * rows * n;

        for (k = 0; k < 2; ++k)
            jbi_depth_scanout(p->ctx[k], x, y + r, w, rows, z[k]);
        if (memcmp(z[0], z[1], m * sizeof *z[0]) == 0)
            continue;
        for (i = 0; i < m && z[0][i] == z[1][i]; ++i)
            ;
        differ(p, "the depth scanout", "the depth of the display area (%d, %d) %d x %d at %dx: "
               "first difference at (%d, %d): %s 0x%08x, %s 0x%08x",
               x, y, w, h, n, (int)(i % ((size_t)w * n)), r * n + (int)(i / ((size_t)w * n)),
               opt.name[0], z[0][i], opt.name[1], z[1][i]);
    }
    free(z[0]);
    free(z[1]);
}

static void compare_scanout(Pair *p, int x, int y, int w, int h, int rgb24, int enabled)
{
    unsigned char *f[2];
    int fw[2], fh[2], fs[2], ff[2], k;

    /* Raw first, as before a store: a scanout finishes queued work and
       fills in the stale tiles it reads. */
    observe(p, "the planes before the scanout");
    for (k = 0; k < 2; ++k) {
        f[k] = xmalloc(jbi_scanout_bytes(p->ctx[k]));
        ff[k] = jbi_scanout(p->ctx[k], x, y, w, h, rgb24, enabled, f[k], &fw[k], &fh[k], &fs[k]);
    }
    compare_int(p, "scanout format", ff[0], ff[1]);
    compare_int(p, "scanout width", fw[0], fw[1]);
    compare_int(p, "scanout height", fh[0], fh[1]);
    compare_int(p, "scanout stride", fs[0], fs[1]);
    if (!p->differs)
        compare_bytes(p, "the scanout's bytes", f[0], f[1], (size_t)fs[0] * fh[0],
                      (size_t)fs[0]);
    if (scan_alpha && !p->differs)
        compare_rgba(p, f, ff[0], fw[0], fh[0], fs[0], enabled);
    free(f[0]);
    free(f[1]);
    if (!p->differs && jbi_depth_width(p->ctx[0]) > 0)
        compare_depth_scanout(p, x, y, w, h, rgb24);
    observe(p, "the planes after the scanout");
}

static void seed_present(Pair *p, trace_reader *r)
{
    int a[8], i;

    for (i = 0; i < 8; ++i)
        a[i] = trace_i32(r);
    for (i = 0; i < 4; ++i)
        (void)trace_i32(r);
    (void)trace_u64(r);
    compare_scanout(p, a[2], a[3], a[1] ? a[4] : 0, a[1] ? a[5] : 0, a[6], a[0] && a[1]);
}

static void seed_poke(Pair *p, trace_reader *r)
{
    uint32_t plane = trace_u32(r), w = trace_u32(r), h = trace_u32(r), runs = trace_u32(r), i, c;
    size_t at = 0, size = (size_t)w * h;
    uint16_t *pix;
    int k, pw, ph;

    for (k = 0; k < 2; ++k)
        if (plane > 1 || !jbt_plane_size(p->ctx[k], (int)plane, &pw, &ph) ||
            (uint32_t)pw != w || (uint32_t)ph != h)
            trace_die(r, "POKE of a plane that does not fit");
    pix = xmalloc(size * sizeof *pix);
    for (i = 0; i < runs; ++i) {
        uint32_t count = trace_u32(r), value = trace_u32(r);

        if (count > size - at)
            trace_die(r, "POKE runs overflow the plane");
        for (c = 0; c < count; ++c)
            pix[at++] = (uint16_t)value;
    }
    if (at != size)
        trace_die(r, "POKE runs do not cover the plane");
    for (k = 0; k < 2; ++k)
        jbt_ops(p->ctx[k])->write_raw(jbi_context_backend(p->ctx[k]), (int)plane, 0, 0, (int)w,
                                      (int)h, pix);
    free(pix);
}

static void seed_op(Pair *p, trace_reader *r, unsigned code)
{
    int v[6], k, i;

    switch (code) {
    case TRACE_OP_GP0: {
        uint32_t n = trace_u32(r), j;
        uint32_t *words;
        int ret[2];

        (void)trace_i32(r);
        words = xmalloc((size_t)n * 4);
        for (j = 0; j < n; ++j)
            words[j] = trace_u32(r);
        if (n > 0)
            add_what(p, ", %u words from 0x%08x", (unsigned)n, words[0]);
        for (k = 0; k < 2; ++k)
            ret[k] = jbi_gp0(p->ctx[k], words, (int)n);
        compare_int(p, "jbi_gp0's words consumed", ret[0], ret[1]);
        observe_frequent(p, "the planes after jbi_gp0", 0);
        free(words);
        break;
    }
    case TRACE_OP_FILL:
        for (i = 0; i < 5; ++i)
            v[i] = trace_i32(r);
        add_what(p, " (%d, %d) %d x %d", v[0], v[1], v[2], v[3]);
        for (k = 0; k < 2; ++k)
            jbi_fill(p->ctx[k], v[0], v[1], v[2], v[3], (uint32_t)v[4]);
        break;
    case TRACE_OP_LOAD: {
        uint16_t *pix;

        for (i = 0; i < 4; ++i)
            v[i] = trace_i32(r);
        pix = trace_u16s(r, trace_u32(r));
        add_what(p, " (%d, %d) %d x %d", v[0], v[1], v[2], v[3]);
        for (k = 0; k < 2; ++k)
            jbi_load(p->ctx[k], v[0], v[1], v[2], v[3], pix);
        free(pix);
        break;
    }
    case TRACE_OP_STORE: seed_store(p, r); break;
    case TRACE_OP_COPY:
        for (i = 0; i < 6; ++i)
            v[i] = trace_i32(r);
        add_what(p, " (%d, %d) to (%d, %d), %d x %d", v[0], v[1], v[2], v[3], v[4],
                 v[5]);
        for (k = 0; k < 2; ++k)
            jbi_copy(p->ctx[k], v[0], v[1], v[2], v[3], v[4], v[5]);
        break;
    case TRACE_OP_FLUSH:
        for (k = 0; k < 2; ++k)
            jbi_flush(p->ctx[k]);
        break;
    case TRACE_OP_RESET_STATE:
        for (k = 0; k < 2; ++k)
            jbi_reset_state(p->ctx[k]);
        break;
    case TRACE_OP_HIRES_REPLICATE:
        for (k = 0; k < 2; ++k)
            jbt_ops(p->ctx[k])->replicate(jbi_context_backend(p->ctx[k]));
        break;
    case TRACE_OP_LOWRES_MARK:
    case TRACE_OP_LOWRES_RESOLVE:
        for (i = 0; i < 4; ++i)
            v[i] = trace_i32(r);
        for (k = 0; k < 2; ++k) {
            const jbi_backend_test *t = jbt_ops(p->ctx[k]);

            (code == TRACE_OP_LOWRES_MARK ? t->lowres_mark : t->lowres_resolve)(
                jbi_context_backend(p->ctx[k]), v[0], v[1], v[2], v[3]);
        }
        break;
    case TRACE_OP_CONFIGURE: {
        int ret[2], threads[2];

        for (i = 0; i < 5; ++i)
            v[i] = trace_i32(r);
        add_what(p, " (%d, %d, %d)", map_scale(v[0]), v[1],
                 opt.threads > 0 ? opt.threads : v[2]);
        /* Raw first: a configuration finishes queued work and fills in
           every stale tile. */
        observe(p, "the planes before jbi_configure");
        for (k = 0; k < 2; ++k) {
            ret[k] = jbi_configure(p->ctx[k], map_scale(v[0]), v[1],
                                   opt.threads > 0 ? opt.threads : v[2]);
            threads[k] = jbi_threads(p->ctx[k]);
        }
        compare_int(p, "jbi_configure's scale", ret[0], ret[1]);
        compare_int(p, "jbi_threads", threads[0], threads[1]);
        observe(p, "the planes after jbi_configure");
        break;
    }
    case TRACE_OP_SET_EXACT_1X:
        v[0] = trace_i32(r);
        for (k = 0; k < 2; ++k)
            jbi_set_exact_1x(p->ctx[k], v[0]);
        break;
    case TRACE_OP_SET_TEXTURE_MAPPING:
        v[0] = trace_i32(r);
        for (k = 0; k < 2; ++k)
            jbi_set_texture_mapping(p->ctx[k], v[0]);
        break;
    case TRACE_OP_VRAM_GET:
        observe(p, "the planes before VRAM_GET");
        for (k = 0; k < 2; ++k)
            jbt_ops(p->ctx[k])->resolve(jbi_context_backend(p->ctx[k]));
        observe(p, "the planes after VRAM_GET");
        break;
    case TRACE_OP_PRECISE_ENABLE:
        v[0] = trace_i32(r);
        for (k = 0; k < 2; ++k)
            p->fake[k].enabled = v[0] != 0;
        break;
    case TRACE_OP_PRECISE_BEGIN_FRAME:
        for (k = 0; k < 2; ++k)
            p->fake[k].count = 0;
        break;
    case TRACE_OP_PRECISE_RECORD: {
        uint32_t sxy = trace_u32(r);
        jbi_precise_vertex pv;

        pv.x = trace_i32(r);
        pv.y = trace_i32(r);
        pv.z = trace_i32(r);
        for (k = 0; k < 2; ++k)
            fake_record(&p->fake[k], sxy, &pv);
        break;
    }
    case TRACE_OP_PRECISE_STATS:
        (void)trace_i32(r);
        (void)trace_i32(r);
        observe(p, "the planes at PRECISE_STATS");
        compare_int(p, "precise lookups", p->fake[0].lookups, p->fake[1].lookups);
        compare_int(p, "precise hits", p->fake[0].hits, p->fake[1].hits);
        for (k = 0; k < 2; ++k)
            p->fake[k].lookups = p->fake[k].hits = 0;
        break;
    case TRACE_OP_PRESENT: seed_present(p, r); break;
    case TRACE_OP_CAPTURE:
        for (i = 0; i < 5; ++i)
            (void)trace_u32(r);
        (void)trace_u64(r);
        (void)trace_u64(r);
        compare_planes(p, "the capture");
        break;
    case TRACE_OP_POKE: seed_poke(p, r); break;
    case TRACE_OP_SYNC:
    case TRACE_OP_TRACE_CALL: break;
    case TRACE_OP_TRACE_TIME: (void)trace_i32(r); break;
    default: trace_die(r, "unknown op");
    }
    trace_op_done(r);
}

static void seed_run(Pair *p, char **paths, int n)
{
    jbi_config cfg;
    int i, k;

    jbi_config_default(&cfg);
    for (i = 0; i < n && !p->differs; ++i) {
        trace_reader r;
        trace_prelude pre;
        char name[96];
        unsigned code;

        if (i == 0 || opt.alone) {
            destroy_pair(p);
            for (k = 0; k < 2; ++k)
                p->ctx[k] = create_internal(p, k, &cfg);
            if (!opt.alone && opt.threads > 0)
                for (k = 0; k < 2; ++k)
                    jbi_configure(p->ctx[k], 1, -1, opt.threads);
        }
        trace_open(&r, paths[i], name, sizeof name, &pre);
        if (opt.alone)
            seed_prelude(p, &r, &pre);
        check_threads(p);
        for (p->op = 0; !p->differs; ++p->op) {
            code = trace_next_op(&r);
            set_what(p, "op %u of %s (%s)", p->op, name, trace_op_name(code));
            if (code == TRACE_OP_END) {
                /* A scene's end inside a sequence goes on into the next
                   scene: raw only, so as not to flush its batch. */
                if (opt.alone || i == n - 1)
                    compare_end(p, "the end of the input");
                else
                    observe(p, "the scene's end");
                break;
            }
            seed_op(p, &r, code);
            after_op(p);
        }
        trace_close(&r);
    }
}

/* ------------------------------------------------------------------------ */
/* Conformance lists, through the public API */

static void jbc_vram(Pair *p, const char *where)
{
    static uint16_t got[2][JBC_VRAM_PIXELS];
    int k, ret[2];
    char what[96];

    /* The harness's own read, not the stream's: the instrumented run only
       (it finishes queued work). Raw first: jb_vram_read finishes queued
       work and fills in stale tiles. */
    if (!p->instrumented)
        return;
    snprintf(what, sizeof what, "the planes at %s, before jb_vram_read", where);
    compare_planes(p, what);
    for (k = 0; k < 2; ++k)
        ret[k] = jb_vram_read(p->ctx[k], 0, 0, JBC_VRAM_W, JBC_VRAM_H, got[k]);
    compare_int(p, "jb_vram_read's result", ret[0], ret[1]);
    snprintf(what, sizeof what, "jb_vram_read at %s", where);
    compare_pixels(p, what, got[0], got[1], JBC_VRAM_PIXELS, JBC_VRAM_W);
    snprintf(what, sizeof what, "the planes at %s, after jb_vram_read", where);
    compare_planes(p, what);
}

/*
 * The end's frame again with JB_FRAME_ALPHA_MASK (jb_set_frame_alpha) on
 * both: the same on both, R, G, B those of opaque, the frame already
 * taken (w x h pixels, all of VRAM at the contexts' scale), and A 255
 * exactly where the reference's VRAM read back has bit 15, at the top
 * left of each pixel's block (where a store above 1x takes the bit,
 * src/soft/soft.c: jbi_soft_hires_average).
 */
static void jbc_frame_alpha(Pair *p, const unsigned char *opaque, int w, int h)
{
    static uint16_t vram[JBC_VRAM_PIXELS];
    const uint8_t *f[2];
    unsigned char *copy;
    int n = w / JBC_VRAM_W, k;
    size_t i, rgb = 0, bad = 0;

    for (k = 0; k < 2; ++k)
        compare_int(p, "jb_set_frame_alpha's result", jb_set_frame_alpha(p->ctx[k],
                                                                          JB_FRAME_ALPHA_MASK),
                    JB_OK);
    if (jb_vram_read(p->ctx[0], 0, 0, JBC_VRAM_W, JBC_VRAM_H, vram) != JB_OK)
        die("jb_vram_read: failed on %s", opt.name[0]);
    f[0] = jb_frame(p->ctx[0], NULL, NULL);
    if (f[0] == NULL)
        die("jb_frame: no frame on %s", opt.name[0]);
    copy = xmalloc((size_t)w * h * 4);
    memcpy(copy, f[0], (size_t)w * h * 4);
    f[1] = jb_frame(p->ctx[1], NULL, NULL);
    if (f[1] == NULL)
        die("jb_frame: no frame on %s", opt.name[1]);
    compare_bytes(p, "jb_frame's bytes with JB_FRAME_ALPHA_MASK", copy, f[1], (size_t)w * h * 4,
                  (size_t)w * 4);
    for (i = 0; i < (size_t)w * h; ++i) {
        size_t x = i % (size_t)w, y = i / (size_t)w;

        rgb += memcmp(copy + 4 * i, opaque + 4 * i, 3) != 0;
        if (x % (size_t)n == 0 && y % (size_t)n == 0)
            bad += copy[4 * i + 3] !=
                   ((vram[(y / (size_t)n) * JBC_VRAM_W + x / (size_t)n] & 0x8000u) ? 255 : 0);
    }
    compare_int(p, "JB_FRAME_ALPHA_MASK's R, G, B unlike the opaque frame's", (long long)rgb, 0);
    compare_int(p, "JB_FRAME_ALPHA_MASK's A unlike the mask bits read back", (long long)bad, 0);
    free(copy);
}

/* The end: all of VRAM as the display shows it (jbc.c's picture), and
   again with JB_FRAME_ALPHA_MASK. */
static void jbc_frame(Pair *p)
{
    const uint8_t *f[2];
    int w[2], h[2], k;
    unsigned char *copy;

    for (k = 0; k < 2; ++k) {
        jb_gp1(p->ctx[k], 0x00000000u);
        jb_gp1(p->ctx[k], 0x05000000u);
        jb_gp1(p->ctx[k], 0x03000000u);
    }
    f[0] = jb_frame(p->ctx[0], &w[0], &h[0]);
    if (f[0] == NULL)
        die("jb_frame: no frame on %s", opt.name[0]);
    /* jb_frame's pointer lasts until the next call on that context. */
    copy = xmalloc((size_t)w[0] * h[0] * 4);
    memcpy(copy, f[0], (size_t)w[0] * h[0] * 4);
    f[1] = jb_frame(p->ctx[1], &w[1], &h[1]);
    if (f[1] == NULL)
        die("jb_frame: no frame on %s", opt.name[1]);
    compare_int(p, "jb_frame's width", w[0], w[1]);
    compare_int(p, "jb_frame's height", h[0], h[1]);
    if (!p->differs)
        compare_bytes(p, "jb_frame's bytes", copy, f[1], (size_t)w[0] * h[0] * 4,
                      (size_t)w[0] * 4);
    compare_planes(p, "the planes after jb_frame");
    if (!p->differs)
        jbc_frame_alpha(p, copy, w[0], h[0]);
    free(copy);
}

/* The waits (WAIT, DRAWSYNC) a play of the list meets, so that the last
   one can be sampled: those before LOOP once, those of the main loop's
   body once for each pass after the first. */
static unsigned long jbc_waits(const jbc_list *l)
{
    unsigned long before = 0, body = 0;
    int in_body = 0;
    size_t i;

    for (i = l->first;; i += 1 + JBC_OP_COUNT(l->w[i])) {
        unsigned code = JBC_OP_CODE(l->w[i]);

        if (code == JBC_END)
            break;
        if (code == JBC_LOOP)
            in_body = 1;
        if (code == JBC_WAIT || code == JBC_DRAWSYNC)
            ++*(in_body ? &body : &before);
    }
    return before + (opt.passes > 1 ? body * (unsigned long)(opt.passes - 1) : 0);
}

static void jbc_run(Pair *p, const char *path)
{
    jbc_list l;
    jb_config cfg;
    char err[512];
    size_t i, body = 0;
    unsigned pass = 0;
    unsigned long waits;
    int k;

    if (jbc_load(path, &l, err, sizeof err) != 0)
        die("%s: %s", path, err);
    waits = jbc_waits(&l);
    memset(&cfg, 0, sizeof cfg);
    cfg.scale = opt.scale;
    cfg.threads = opt.threads > 0 ? opt.threads : 1;
    cfg.width = JBC_VRAM_W;
    cfg.height = JBC_VRAM_H;
    destroy_pair(p);
    for (k = 0; k < 2; ++k) {
        jb_result r = JB_OK;

        p->ctx[k] = jbi_api_create(&cfg, opt.factory[k], opt.user[k], &r);
        if (p->ctx[k] == NULL)
            die("%s: jb_create: %s", opt.name[k], jb_result_string(r));
        (void)jbt_ops(p->ctx[k]);
    }
    check_threads(p);
    for (i = l.first, p->op = 0; !p->differs; ++p->op) {
        uint32_t op = l.w[i];
        unsigned code = JBC_OP_CODE(op), j;
        size_t cnt = JBC_OP_COUNT(op);
        const uint32_t *w = l.w + i + 1;
        char where[64];

        set_what(p, "op %u of %s (word %zu, code %u)", p->op, l.name, i, code);
        switch (code) {
        case JBC_GP0:
        case JBC_GP0_DMA: {
            jb_result ret[2];

            add_what(p, ", %zu GP0 words from 0x%08x", cnt, w[0]);
            for (k = 0; k < 2; ++k)
                ret[k] = jb_gp0(p->ctx[k], w, cnt);
            compare_int(p, "jb_gp0's result", ret[0], ret[1]);
            break;
        }
        case JBC_GP1:
            for (j = 0; j < cnt; ++j) {
                jb_result ret[2];

                for (k = 0; k < 2; ++k)
                    ret[k] = jb_gp1(p->ctx[k], w[j]);
                compare_int(p, "jb_gp1's result", ret[0], ret[1]);
            }
            break;
        case JBC_READ:
            observe(p, "the planes before the reads");
            for (j = 0; j < w[1]; ++j) {
                uint32_t got[2];

                for (k = 0; k < 2; ++k)
                    got[k] = w[0] == JBC_PORT_GPUSTAT ? jb_gpustat(p->ctx[k])
                                                      : jb_gpuread(p->ctx[k]);
                compare_int(p, w[0] == JBC_PORT_GPUSTAT ? "GPUSTAT read" : "GPUREAD read",
                            got[0], got[1]);
            }
            break;
        case JBC_WAIT:
        case JBC_DRAWSYNC:
            observe_frequent(p, "the planes at a wait", p->frequent + 1 == waits);
            compare_int(p, "GPUSTAT at a wait", jb_gpustat(p->ctx[0]), jb_gpustat(p->ctx[1]));
            break;
        case JBC_LOOP:
            jbc_vram(p, "LOOP (pass 1)");
            body = i + 1 + cnt;
            pass = 1;
            if (opt.passes <= 1)
                goto done;
            break;
        case JBC_END:
            if (body != 0)
                snprintf(where, sizeof where, "the end of pass %u", pass + 1);
            else
                snprintf(where, sizeof where, "END");
            jbc_vram(p, where);
            if (body == 0 || ++pass >= (unsigned)opt.passes)
                goto done;
            after_op(p);
            i = body;
            continue;
        default: /* VSYNC, EXPECT (its read is compared), CALL */
            break;
        }
        after_op(p);
        i += 1 + cnt;
    }
done:
    compare_end(p, "the end of the input");
    if (!p->differs)
        jbc_frame(p);
    destroy_pair(p);
    jbc_free(&l);
}

/* ------------------------------------------------------------------------ */
/* Seeded, feature-restricted streams */

enum {
    F_FILL = 1 << 0, F_LOAD = 1 << 1, F_STORE = 1 << 2, F_COPY = 1 << 3, F_MASK = 1 << 4,
    F_SCANOUT = 1 << 5, F_TRI = 1 << 6, F_LINE = 1 << 7, F_RECT = 1 << 8, F_TEX = 1 << 9,
    F_CACHE = 1 << 10, F_CONFIG = 1 << 11, F_CHECKPOINT = 1 << 12, F_STALE = 1 << 13,
    F_RAW = 1 << 14, F_RESCALE = 1 << 15, F_BLOCKS = 1 << 16, F_PRECISE = 1 << 17,
    F_PRELOAD = 1 << 18, F_ALPHA = 1 << 19, F_DEPTH = 1 << 20,
    F_PHASE2 = F_FILL | F_LOAD | F_STORE | F_COPY | F_MASK | F_SCANOUT,
    F_PHASE3 = F_PHASE2 | F_TRI | F_CONFIG,
    F_PHASE4 = F_PHASE3 | F_LINE | F_RECT | F_TEX | F_CACHE,
    F_ALL = F_PHASE4 | F_CHECKPOINT,
    F_VRAM = F_PHASE2 | F_CHECKPOINT | F_CONFIG | F_STALE | F_RAW | F_RESCALE | F_BLOCKS,
};

static const struct {
    const char *name;
    unsigned bits;
} feature_names[] = {
    {"fill", F_FILL}, {"load", F_LOAD}, {"store", F_STORE}, {"copy", F_COPY},
    {"mask", F_MASK}, {"scanout", F_SCANOUT}, {"tri", F_TRI}, {"line", F_LINE},
    {"rect", F_RECT}, {"tex", F_TEX}, {"cache", F_CACHE}, {"config", F_CONFIG},
    {"checkpoint", F_CHECKPOINT}, {"stale", F_STALE}, {"raw", F_RAW},
    {"rescale", F_RESCALE}, {"blocks", F_BLOCKS}, {"precise", F_PRECISE},
    {"preload", F_PRELOAD}, {"alpha", F_ALPHA}, {"depth", F_DEPTH},
    {"phase2", F_PHASE2}, {"phase3", F_PHASE3},
    {"phase4", F_PHASE4}, {"all", F_ALL}, {"vram", F_VRAM},
};

static unsigned parse_features(const char *list)
{
    unsigned bits = 0;
    const char *s = list;

    while (*s != '\0') {
        size_t n = strcspn(s, ","), k;

        for (k = 0; k < sizeof feature_names / sizeof feature_names[0]; ++k)
            if (strlen(feature_names[k].name) == n && strncmp(s, feature_names[k].name, n) == 0)
                break;
        if (k == sizeof feature_names / sizeof feature_names[0])
            die("unknown fuzz feature \"%.*s\" in %s", (int)n, s, list);
        bits |= feature_names[k].bits;
        s += n + (s[n] == ',');
    }
    if (bits == 0)
        die("no fuzz features in \"%s\"", list);
    return bits;
}

static uint32_t rng_state;

static uint32_t rnd(void)
{
    /* xorshift32 */
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static int below(int n)
{
    return (int)(rnd() % (uint32_t)n);
}

/* A coordinate in 0..max-1, often at an edge (where transfers wrap). */
static int coord(int max)
{
    switch (below(6)) {
    case 0: return below(8);
    case 1: return max - 1 - below(8);
    default: return below(max);
    }
}

/* A transfer's size: mostly small, sometimes up to max, odd ones too. */
static int extent(int max)
{
    switch (below(10)) {
    case 0: return 1 + below(max);
    case 1: return 1 + below(2);
    default: return 1 + below(48);
    }
}

static uint32_t xy(int x, int y)
{
    return ((uint32_t)x & 0xffffu) | ((uint32_t)y & 0xffffu) << 16;
}

/* A vertex near (cx, cy). */
/*
 * The generator draws every random value into a variable of its own, in
 * a written order: the order in which a compiler evaluates function
 * arguments or the operands of | is unspecified, and a seed must give the
 * same stream with every compiler.
 */
static uint32_t vertex(int cx, int cy, int spread)
{
    int x = cx + below(2 * spread + 1) - spread;
    int y = cy + below(2 * spread + 1) - spread;

    return xy(x, y);
}

/* The same with spreads of their own along x and y. */
static uint32_t vertex2(int cx, int cy, int sx, int sy)
{
    int x = cx + below(2 * sx + 1) - sx;
    int y = cy + below(2 * sy + 1) - sy;

    return xy(x, y);
}

static uint32_t colour(void)
{
    return rnd() & 0xffffffu;
}

static void gp0_both(Pair *p, const uint32_t *w, int n)
{
    int ret[2], k;

    for (k = 0; k < 2; ++k)
        ret[k] = jbi_gp0(p->ctx[k], w, n);
    compare_int(p, "jbi_gp0's words consumed", ret[0], ret[1]);
}

/* Where a stream's crowded triangles go (fuzz_run sets it from the seed,
   drawing nothing from the generator): many of them in one tile. */
static int hot_x, hot_y;

/*
 * A stream with textures (tex) draws most of its 4- and 8-bit primitives
 * with a few CLUTs of its own, so that the CLUT cache hits, misses,
 * reloads after a write over a CLUT and grows from 16 to 256 entries:
 * one at the hot spot, under the crowded triangles; two at x = 1008 and
 * 992, which 8-bit palettes wrap at x = 1024; one anywhere. Its fills,
 * loads and copies land on them now and then, and its texture pages are
 * now and then the hot spot's, so that crowded textured triangles sample
 * pixels they draw. Set from the seed (fuzz_run); in a stream without
 * textures nothing here draws from the generator.
 */
static int stream_tex;
static int stream_clut[4][2]; /* CLUT words' x (in 16 pixels) and y */
/* A stream with textured rectangles (tex and rect): they are placed,
   sized and crowded as untextured ones, often start at u 0 or 255 (256
   with an x-flip), and its draw modes flip them. */
static int stream_rect_tex;

/* A texture page word (GP0(E1h) bits 0-8): base, semi-transparency mode,
   depth (4, 8 or 15 bits). */
/*
 * After a rollback, what shows the palette it put back: for the next few
 * ops (checkpoint_probe), textured primitives with the texture page and
 * the CLUT last generated before the checkpoint began, most likely the
 * palette cached then (a hit draws with the entries saved; a miss loads
 * them from the VRAM put back). Only in streams with checkpoints.
 */
static int checkpoint_probe;
static uint32_t last_tpage, last_clut, begin_tpage, begin_clut;

static uint32_t tpage(void)
{
    uint32_t x = (uint32_t)below(16);
    uint32_t y = (uint32_t)below(2);
    uint32_t semi = (uint32_t)below(4);
    uint32_t depth = (uint32_t)below(3);

    if (stream_tex && below(4) == 0) { /* the hot spot's page */
        x = (uint32_t)hot_x >> 6;
        y = (uint32_t)hot_y >> 8;
    }
    last_tpage = x | y << 4 | semi << 5 | depth << 7;
    if (checkpoint_probe > 0)
        last_tpage = begin_tpage;
    return last_tpage;
}

static uint32_t clut(void)
{
    uint32_t x = (uint32_t)below(64);
    uint32_t y = (uint32_t)coord(512);

    if (stream_tex && below(4) != 0) {
        int k = below(4);

        x = (uint32_t)stream_clut[k][0];
        y = (uint32_t)stream_clut[k][1];
    }
    last_clut = x | y << 6;
    if (checkpoint_probe > 0)
        last_clut = begin_clut;
    return last_clut;
}

/* Where a texturing stream's transfer goes, now and then: on one of its
   CLUTs, from up to 8 pixels left of it. */
static void on_clut(int *x, int *y)
{
    if (stream_tex && below(4) == 0) {
        int k = below(4), dx = below(9);

        *x = (stream_clut[k][0] * 16 + dx - 8) & (JBI_VRAM_W - 1);
        *y = stream_clut[k][1];
    }
}

/* A loaded pixel: in a texturing stream also many transparent (0) ones
   and ones with bit 15 set (semi-transparent texels). */
static uint16_t load_pixel(void)
{
    uint16_t v = (uint16_t)rnd();

    if (stream_tex) {
        int k = below(4);

        v = k == 0 ? 0 : k == 1 ? (uint16_t)(v | 0x8000u) : v;
    }
    return v;
}

static uint32_t uv(void)
{
    return rnd() & 0xffffu;
}

/*
 * Drawing commands: words into w, their count returned.
 *
 * Triangles and quads come in shapes chosen to reach what matters to a
 * tiled backend: mostly small ones anywhere; large ones (up to 800 pixels,
 * over many tiles); huge ones (up to 1080 by 540, often over the
 * console's 1023 by 511 limits and not drawn, the rest across most of
 * VRAM's 512 tiles); some at the 11-bit coordinates' extremes (-1024 and
 * 1023, off VRAM's edges); and a crowd of tiny and small ones around the
 * stream's hot spot, many to a tile, overlapping (crowd: one of those).
 * Gouraud ones have equal colours a quarter of the time (still dithered,
 * setup.h).
 */
static int fuzz_tri(uint32_t *w, int textured, int crowd)
{
    int gouraud = below(2), quad = below(2), n = 0, verts = quad ? 4 : 3, i;
    int shape = below(16), same = below(4) == 0, spread, cx, cy;
    uint32_t cmd = 0x20u | (uint32_t)gouraud << 4 | (uint32_t)quad << 3 |
                   (uint32_t)below(2) << 1, c0;

    if (crowd)
        shape = 4;

    switch (shape) {
    case 0:
    case 1: /* large */
        spread = 400;
        cx = below(1200) - 88;
        cy = below(640) - 64;
        break;
    case 2: /* huge: often all of VRAM, and often too large to draw */
        spread = -1;
        cx = 512 + below(65) - 32;
        cy = 256 + below(65) - 32;
        break;
    case 3: { /* at the coordinates' extremes */
        int ex = below(2), ey = below(2), dx = below(16), dy = below(16);

        spread = 600;
        cx = ex ? 1023 - dx : -1024 + dx;
        cy = ey ? 1023 - dy : -1024 + dy;
        break;
    }
    case 4:
    case 5:
    case 6:
    case 7: { /* crowded */
        int dx = below(9), dy = below(9);

        spread = below(2) ? 4 : 24;
        cx = hot_x + dx - 4;
        cy = hot_y + dy - 4;
        break;
    }
    default:
        spread = 48;
        cx = below(1200) - 88;
        cy = below(640) - 64;
        break;
    }
    if (textured)
        cmd |= 0x04u | (uint32_t)below(2);
    c0 = colour();
    w[n++] = cmd << 24 | c0;
    for (i = 0; i < verts; ++i) {
        if (i > 0 && gouraud) {
            uint32_t c = colour();

            w[n++] = same ? c0 : c;
        }
        w[n++] = spread < 0 ? vertex2(cx, cy, 540, 270) : vertex(cx, cy, spread);
        if (textured) {
            uint32_t t = uv();

            w[n++] = t | (i == 0 ? clut() << 16 : i == 1 ? tpage() << 16 : 0);
        }
    }
    return n;
}

/* The drawing area and offset the stream last set (fuzz_run follows its
   GP0(E3h), E4h and E5h words), so that lines and rectangles can be put
   at the area's edges: its left, top, right and bottom (inclusive), and
   the offset. */
static int area_x0, area_y0, area_x1, area_y1, off_x, off_y;

/* A coordinate near the drawing area's edge along x (axis 0) or y,
   before the offset: on it, just inside or just outside. */
static int at_edge(int axis)
{
    int lo = axis == 0 ? area_x0 : area_y0, hi = axis == 0 ? area_x1 : area_y1;
    int off = axis == 0 ? off_x : off_y, side = below(2), d = below(7) - 3;

    return (side ? hi : lo) + d - off;
}

/*
 * A line's or polyline's vertices come in shapes, as the triangles' do,
 * chosen to reach what matters to a tiled backend: short ones anywhere;
 * long ones (up to about 1100 by 600, across many tiles, often over the
 * console's 1023 by 511 limits and not drawn); horizontal, vertical,
 * diagonal (|dx| = |dy|, drawn along y), one pixel long, or one off a
 * diagonal; steep or shallow (one axis a few pixels, the other long, with
 * exact halves to round); at the 11-bit coordinates' extremes; on, just
 * inside or just outside the drawing area's edges; and crowded around the
 * stream's hot spot (crowd: one of those, short and many to a tile).
 */
static int fuzz_line(uint32_t *w, int crowd)
{
    int gouraud = below(2), poly = below(2), n = 0, i, shape = below(16);
    int verts = poly ? 2 + below(crowd ? 3 : 7) : 2, x = 0, y = 0;
    uint32_t cmd = 0x40u | (uint32_t)gouraud << 4 | (uint32_t)poly << 3 | (uint32_t)below(2) << 1;
    int cx = below(1200) - 88, cy = below(640) - 64;

    if (crowd)
        shape = 7;
    w[n++] = cmd << 24 | colour();
    for (i = 0; i < verts; ++i) {
        int dx = 0, dy = 0, kind = 0;

        if (i > 0 && gouraud)
            w[n++] = colour();
        switch (shape) {
        case 0:
        case 1: /* long, anywhere */
            x = below(1200) - 88;
            y = below(640) - 64;
            break;
        case 2:
        case 3: /* horizontal, vertical, diagonal, a pixel, near a diagonal */
            kind = below(5);
            dx = below(2 * 300 + 1) - 300;
            dy = below(2 * 300 + 1) - 300;
            if (i == 0) {
                x = cx;
                y = cy;
            } else if (kind == 0) {
                x += dx;
            } else if (kind == 1) {
                y += dy;
            } else if (kind == 2) {
                x += dx;
                y += below(2) ? dx : -dx;
            } else if (kind == 3) {
                x += below(3) - 1;
                y += below(3) - 1;
            } else {
                int sign = below(2), off = below(3) - 1;

                x += dx;
                y += (sign ? dx : -dx) + off;
            }
            break;
        case 4: /* steep or shallow, long */
            kind = below(2);
            dx = below(2 * 900 + 1) - 900;
            dy = below(9) - 4;
            if (i == 0) {
                x = cx;
                y = cy;
            } else {
                x += kind ? dx : dy;
                y += kind ? dy : dx / 2;
            }
            break;
        case 5: { /* at the coordinates' extremes */
            int ex = below(2), ey = below(2), ox = below(600), oy = below(600);

            x = ex ? 1023 - ox : -1024 + ox;
            y = ey ? 1023 - oy : -1024 + oy;
            break;
        }
        case 6: /* at the drawing area's edges */
            kind = below(3);
            dx = at_edge(0);
            dy = at_edge(1);
            x = kind == 1 ? cx - off_x + below(129) - 64 : dx;
            y = kind == 0 ? cy - off_y + below(129) - 64 : dy;
            break;
        case 7: { /* crowded */
            int ddx = below(9), ddy = below(9);

            x = hot_x + ddx - 4;
            y = hot_y + ddy - 4;
            if (below(2)) {
                dx = below(49);
                dy = below(49);
                x += dx - 24;
                y += dy - 24;
            }
            break;
        }
        default: { /* short */
            uint32_t v = vertex(cx, cy, 64);

            x = (int16_t)(v & 0xffffu);
            y = (int16_t)(v >> 16);
            break;
        }
        }
        w[n++] = xy(x, y);
    }
    if (poly)
        w[n++] = 0x55555555u;
    return n;
}

/*
 * A rectangle: variable, 1x1, 8x8 or 16x16. An untextured one (rect) is
 * variable mostly small, sometimes up to the 1023 by 511 the command
 * holds, empty at times; anywhere, at the 11-bit coordinates' extremes,
 * at the drawing area's edges (on, just inside or just outside) or
 * crowded around the stream's hot spot (crowd). A textured one (tex) is
 * anywhere and variable up to 256 by 256, as tex streams have always had
 * it.
 */
static int fuzz_rect(uint32_t *w, int textured, int crowd)
{
    int size = below(4), n = 0, x, y;
    int place = textured && !stream_rect_tex ? 8 : crowd ? 3 : below(8);
    uint32_t cmd = 0x60u | (uint32_t)size << 3 | (uint32_t)below(2) << 1;

    if (textured)
        cmd |= 0x04u | (uint32_t)below(2);

    w[n++] = cmd << 24 | colour();
    switch (place) {
    case 0: { /* at the coordinates' extremes */
        int ex = below(2), ey = below(2), ox = below(64), oy = below(64);

        x = ex ? 1023 - ox : -1024 + ox;
        y = ey ? 1023 - oy : -1024 + oy;
        break;
    }
    case 1: /* at the drawing area's edges */
    case 2:
        x = at_edge(0);
        x -= below(17);
        y = at_edge(1);
        y -= below(17);
        break;
    case 3: { /* crowded */
        int dx = below(41), dy = below(41);

        x = hot_x + dx - 20;
        y = hot_y + dy - 20;
        break;
    }
    default:
        x = below(1200) - 88;
        y = below(640) - 64;
        break;
    }
    w[n++] = xy(x, y);
    if (textured) {
        uint32_t t = uv();

        if (stream_rect_tex && below(4) == 0) /* u at an end: 256 when x-flipped */
            t = (t & ~0xffu) | (below(2) ? 255u : 0u);
        w[n++] = t | clut() << 16;
    }
    if (size == 0 && textured && !stream_rect_tex) {
        x = extent(256);
        y = extent(256);
        w[n++] = xy(x, y);
    } else if (size == 0) {
        int big = !crowd && below(8) == 0, empty = below(16) == 0;

        x = big ? below(1024) : crowd ? 1 + below(24) : extent(256);
        y = big ? below(512) : crowd ? 1 + below(24) : extent(256);
        if (empty && below(2))
            x = 0;
        else if (empty)
            y = 0;
        w[n++] = xy(x, y);
    }
    return n;
}

/*
 * Sub-pixel data for a texturing stream's textured polygon of verts
 * vertices, half the time (else 0): depths, with which the polygon is
 * drawn perspective-correct where texture mapping is perspective (on
 * from the stream's start, switched now and then), close together,
 * GTE-like 16-bit ones, the extremes of int (1 and 2^31 - 1 together), or
 * with one vertex at 0 or below (affine); half of the time perspective
 * attributes of their own, as a clipped polygon's pieces have (the read
 * bounds cover both); rarely drawn in one pass only (at 1x the scaled
 * pass alone: nothing drawn, its CLUT still loaded). No positions.
 */
static int fuzz_subpixel(jbi_subpixel *sp, int verts)
{
    int kind, base, which, i, k;

    memset(sp, 0, sizeof *sp);
    if (below(2))
        return 0;
    kind = below(4);
    base = 1 + below(65535);
    which = below(verts);
    for (i = 0; i < verts; ++i) {
        int z;

        switch (kind) {
        case 0: z = base + below(64); break;
        case 1: z = 1 + below(65535); break;
        case 2: {
            int top = below(2), d = below(4);

            z = top ? 0x7fffffff - d : 1 + d;
            break;
        }
        default: {
            int z0 = -below(2), z1 = 1 + below(1 << 20);

            z = i == which ? z0 : z1;
            break;
        }
        }
        sp->v[i].z = z;
    }
    sp->has_pattr = below(2);
    if (sp->has_pattr)
        for (i = 0; i < verts; ++i)
            for (k = 0; k < 5; ++k)
                sp->pattr[i][k] = (uint8_t)below(256);
    k = below(32);
    sp->skip = k == 0 ? JBI_F_NO_1X : k == 1 ? JBI_F_NO_SCALED : 0;
    return 1;
}

/* Depth streams: depths of their own for a primitive of verts vertices
   (jbi_subpixel's zq, read with JBI_ZC_VERTS), as the friendly level's
   records give them, and their exponent: near each other, anywhere in
   1..JBI_ZQ_MAX, at its ends, or one vertex without (the primitive then
   in front); the exponent mostly the friendly level's range, at times
   past it either way. */
static int fuzz_zq(jbi_subpixel *sp, int verts)
{
    int kind = below(4), base = 1 + below(JBI_ZQ_MAX - 64), which = below(verts), i;

    for (i = 0; i < verts; ++i) {
        int top = below(2), d = below(4);

        switch (kind) {
        case 0: sp->zq[i] = base + below(64); break;
        case 1: sp->zq[i] = 1 + below(JBI_ZQ_MAX); break;
        case 2: sp->zq[i] = top ? JBI_ZQ_MAX - d : 1 + d; break;
        default: sp->zq[i] = i == which ? -below(2) : 1 + below(JBI_ZQ_MAX); break;
        }
    }
    return below(4) == 0 ? below(271) - 135 : below(214) - 105;
}

/* The depth class of what both draw next (jbi_set_zclass), zrect the
   one depth of JBI_ZC_CONST. */
static void zclass_both(Pair *p, int zclass, int zexp, int zrect)
{
    int k;

    for (k = 0; k < 2; ++k)
        jbi_set_zclass(p->ctx[k], zclass, zexp, zrect);
}

static void subpixel_both(Pair *p, const uint32_t *w, int n, const jbi_subpixel *sp)
{
    int ret[2], k;

    for (k = 0; k < 2; ++k)
        ret[k] = jbi_gp0_subpixel(p->ctx[k], w, n, sp);
    compare_int(p, "jbi_gp0_subpixel's words consumed", ret[0], ret[1]);
}

/*
 * The precise feature: sub-pixel positions for the scaled pass, given
 * with jbi_gp0_subpixel (as a precise source gives them: within 288/256
 * pixel of the vertex, src/core/gp0.c), for every triangle and quad and
 * every single line (a polyline's are looked up, and the fuzz has no
 * source). A vertex's position is its own (offset 0), at the slack's
 * corners, or anywhere within it; most of the time every vertex's is
 * known, else a random few. A quarter of the polygons are made slivers
 * of doubled area one in 1/256 pixels (setup.c: the thin triangles whose
 * scaled values need 128 bits, JBI_RM_WIDE): vertex 2 moved onto the
 * line through the positions of vertices 0 and 1, at the lattice point
 * one unit of area off it nearest the projection of where it was (its
 * command word rewritten to match). Rarely one pass only. Only in streams
 * with the feature, which draw these from the generator.
 */
static int stream_precise;
/* depth streams (the depth feature): untextured triangles given depths
   as textured ones are (fuzz_subpixel). */
static int stream_depth;

static int sext11(uint32_t v)
{
    int x = (int)(v & 0x7ffu);

    return x >= 1024 ? x - 2048 : x;
}

static long long gcd_ext(long long a, long long b, long long *x, long long *y)
{
    long long x1, y1, g;

    if (b == 0) {
        *x = a >= 0 ? 1 : -1;
        *y = 0;
        return a >= 0 ? a : -a;
    }
    g = gcd_ext(b, a % b, &x1, &y1);
    *x = y1;
    *y = x1 - (a / b) * y1;
    return g;
}

/* floor(n / d) for d > 0, rounded to the nearest with half */
static long long nearest_div(long long n, long long d)
{
    long long q = (2 * n + d) / (2 * d);

    return 2 * n + d < 0 && (2 * n + d) % (2 * d) != 0 ? q - 1 : q;
}

/* One vertex's offset from 256 times its position: 0, a corner of the
   slack, or anywhere in it. */
static int precise_offset(int kind)
{
    int r = below(577) - 288;

    return kind == 0 ? 0 : kind == 1 ? (below(2) ? 288 : -288) : r;
}

/*
 * Positions for the polygon or single line at w (n words) into sp (kept:
 * depths, attributes and passes already there), rewriting vertex 2's word
 * of a sliver. Returns 0 for a polyline, which takes none.
 */
static int precise_positions(jbi_subpixel *sp, uint32_t *w, int n)
{
    uint32_t cmd = w[0] >> 24;
    int at[4], verts, i, kind = below(4);

    (void)n;
    if ((cmd >> 5) == 1) { /* polygon: colour, xy, uv per vertex */
        int gouraud = (cmd & 0x10) != 0, textured = (cmd & 0x04) != 0;

        verts = (cmd & 0x08) ? 4 : 3;
        for (i = 0; i < verts; ++i)
            at[i] = 1 + i * (1 + textured) + (gouraud ? i : 0);
    } else if ((cmd >> 5) == 2 && !(cmd & 0x08)) { /* single line */
        verts = 2;
        at[0] = 1;
        at[1] = (cmd & 0x10) ? 3 : 2;
    } else {
        return 0;
    }
    sp->positions = 1;
    sp->known = below(8) != 0 ? (1u << verts) - 1 : (unsigned)below(1 << verts);
    for (i = 0; i < verts; ++i) {
        int ox = precise_offset(kind), oy = precise_offset(kind);

        sp->v[i].x = sext11(w[at[i]]) * 256 + ox;
        sp->v[i].y = sext11(w[at[i]] >> 16) * 256 + oy;
    }
    if (verts >= 3 && below(4) == 0) {
        /* A sliver: P0 to P1 made primitive (a, b), then P2 = P0 + (c, d)
           + k (a, b) with a d - b c = +-1. */
        long long a, b, c, d, x, y, k, px, py;
        int tries, vx, vy;

        for (tries = 0; tries < 8; ++tries) {
            a = sp->v[1].x - sp->v[0].x;
            b = sp->v[1].y - sp->v[0].y;
            if (gcd_ext(a, b, &x, &y) == 1)
                break;
            sp->v[1].x += sp->v[1].x - sext11(w[at[1]]) * 256 < 288 ? 1 : -1;
        }
        if (tries < 8 && (a != 0 || b != 0)) {
            int sign = below(2) ? 1 : -1;
            long long tx = (long long)sext11(w[at[2]]) * 256, ty = (long long)sext11(w[at[2]] >> 16) * 256;

            c = -y * sign;
            d = x * sign;
            k = nearest_div((tx - sp->v[0].x - c) * a + (ty - sp->v[0].y - d) * b, a * a + b * b);
            px = sp->v[0].x + c + k * a;
            py = sp->v[0].y + d + k * b;
            vx = (int)nearest_div(px, 256);
            vy = (int)nearest_div(py, 256);
            if (vx >= -1024 && vx <= 1023 && vy >= -1024 && vy <= 1023) {
                w[at[2]] = xy(vx, vy);
                sp->v[2].x = (int)px;
                sp->v[2].y = (int)py;
                sp->known |= 7u;
            }
        }
    }
    if (sp->skip == 0) {
        int one = below(32);

        sp->skip = one == 0 ? JBI_F_NO_1X : one == 1 ? JBI_F_NO_SCALED : 0;
    }
    return 1;
}

/*
 * The words w[0..n) with the primitives at starts[0..count) (the words
 * before the first set the drawing state), each primitive given its
 * positions (precise_positions) and sub-pixel data of its own; sp, if
 * not NULL, is the last one's (depths and attributes, fuzz_subpixel).
 */
static void precise_both(Pair *p, uint32_t *w, int n, const int *starts, int count,
                         const jbi_subpixel *last)
{
    int j;

    if (count > 0 && starts[0] > 0)
        gp0_both(p, w, starts[0]);
    for (j = 0; j < count; ++j) {
        int len = (j + 1 < count ? starts[j + 1] : n) - starts[j];
        jbi_subpixel q;

        if (last != NULL && j == count - 1)
            q = *last;
        else
            memset(&q, 0, sizeof q);
        if (precise_positions(&q, w + starts[j], len))
            subpixel_both(p, w + starts[j], len, &q);
        else
            gp0_both(p, w + starts[j], len);
    }
}

/*
 * The checkpoint feature: a stream's checkpoint, and the generator's view
 * of the drawing area and offset when it began, which the rollback gives
 * back with the context's drawing registers.
 */
static int checkpoint_active;
static int checkpoint_area[6];

/*
 * The palette a checkpoint saves, made to show (in streams with textures):
 * before begin, an 8-bit page row of 32 indices from 16 to 255 is loaded,
 * a one-pixel raw rectangle caches a stream CLUT's 256 entries, and a fill
 * then overwrites that CLUT in VRAM, so the cached palette and its VRAM
 * differ. Right after the rollback a 32-pixel raw rectangle samples the
 * row with that CLUT: a hit, which must draw the entries cached at begin
 * (16 to 255, beyond a 4-bit palette's), not the fill's.
 */
static int probe_valid, probe_u, probe_v;
static uint32_t probe_mode, probe_clut;

static void probe_registers(Pair *p)
{
    uint32_t w[6];

    w[0] = probe_mode;
    w[1] = 0xe2000000u;
    w[2] = 0xe3000000u;
    w[3] = 0xe4000000u | 1023u | 511u << 10;
    w[4] = 0xe5000000u;
    w[5] = 0xe6000000u;
    gp0_both(p, w, 6);
    area_x0 = area_y0 = off_x = off_y = 0;
    area_x1 = 1023;
    area_y1 = 511;
}

static void probe_rect(Pair *p, int width)
{
    uint32_t w[4];

    w[0] = 0x65000000u;
    w[1] = xy(below(JBI_VRAM_W - width), below(JBI_VRAM_H));
    w[2] = (uint32_t)probe_u | (uint32_t)probe_v << 8 | probe_clut << 16;
    w[3] = (uint32_t)width | 1u << 16;
    gp0_both(p, w, 4);
}

static void probe_before_begin(Pair *p, uint32_t seed)
{
    static const uint32_t clear_cache = 0x01000000u;
    uint16_t row[16];
    int k = below(4), cx = stream_clut[k][0] * 16, cy = stream_clut[k][1];
    int page_x = below(16), page_y = below(2), y, i;

    probe_u = 2 * below(48);
    probe_v = below(256);
    y = page_y * 256 + probe_v;
    if (y == cy) { /* the row apart from the CLUT the fill overwrites */
        probe_v = (probe_v + 1) & 255;
        y = page_y * 256 + probe_v;
    }
    probe_mode = 0xe1000000u | (uint32_t)page_x | (uint32_t)page_y << 4 | 1u << 7 | 1u << 10;
    probe_clut = (uint32_t)(cx >> 4) | (uint32_t)cy << 6;
    probe_valid = 1;
    set_what(p, "op %u of seed %u: the palette probe's CLUT (%d, %d) cached, then overwritten",
             p->op, seed, cx, cy);
    for (i = 0; i < 16; ++i)
        row[i] = (uint16_t)((16 + below(240)) | (16 + below(240)) << 8);
    for (k = 0; k < 2; ++k)
        jbi_load(p->ctx[k], page_x * 64 + probe_u / 2, y, 16, 1, row);
    probe_registers(p);
    gp0_both(p, &clear_cache, 1);
    probe_rect(p, 1);
    i = (int)colour();
    for (k = 0; k < 2; ++k)
        jbi_fill(p->ctx[k], cx, cy, 256, 1, (uint32_t)i);
}

static void checkpoint_begin_both(Pair *p, uint32_t seed)
{
    int r[2], k;

    probe_valid = 0;
    if (stream_tex && below(2))
        probe_before_begin(p, seed);
    set_what(p, "op %u of seed %u: checkpoint begin", p->op, seed);
    observe(p, "the planes before jbi_checkpoint_begin");
    for (k = 0; k < 2; ++k)
        r[k] = (int)jbi_checkpoint_begin(p->ctx[k]);
    compare_int(p, "jbi_checkpoint_begin", r[0], r[1]);
    if (r[0] != JBI_CHECKPOINT_OK)
        differ(p, "a returned value", "jbi_checkpoint_begin: %s %d, want %d (begun)",
               opt.name[0], r[0], JBI_CHECKPOINT_OK);
    checkpoint_active = 1;
    begin_tpage = last_tpage;
    begin_clut = last_clut;
    checkpoint_area[0] = area_x0;
    checkpoint_area[1] = area_y0;
    checkpoint_area[2] = area_x1;
    checkpoint_area[3] = area_y1;
    checkpoint_area[4] = off_x;
    checkpoint_area[5] = off_y;
    observe(p, "the planes after jbi_checkpoint_begin");
}

static void checkpoint_rollback_both(Pair *p, uint32_t seed)
{
    int k;

    set_what(p, "op %u of seed %u: checkpoint rollback", p->op, seed);
    observe(p, "the planes before jbi_checkpoint_rollback");
    for (k = 0; k < 2; ++k)
        jbi_checkpoint_rollback(p->ctx[k]);
    checkpoint_active = 0;
    checkpoint_probe = stream_tex ? 1 + below(3) : 0;
    area_x0 = checkpoint_area[0];
    area_y0 = checkpoint_area[1];
    area_x1 = checkpoint_area[2];
    area_y1 = checkpoint_area[3];
    off_x = checkpoint_area[4];
    off_y = checkpoint_area[5];
    observe(p, "the planes after jbi_checkpoint_rollback");
    if (probe_valid) {
        set_what(p, "op %u of seed %u: the palette probe after rollback", p->op, seed);
        probe_registers(p);
        probe_rect(p, 32);
        probe_valid = 0;
    }
}

/* Inside a checkpoint: mostly rolled back; else a nested begin, refused,
   or configuration, threads and the CLUT cache switch, all left as they
   are (src/core/context.c). */
static void fuzz_checkpoint(Pair *p, uint32_t seed)
{
    int pick = below(8), k;

    if (pick >= 2) {
        checkpoint_rollback_both(p, seed);
    } else if (pick == 0) {
        int r[2];

        set_what(p, "op %u of seed %u: nested checkpoint begin", p->op, seed);
        for (k = 0; k < 2; ++k)
            r[k] = (int)jbi_checkpoint_begin(p->ctx[k]);
        compare_int(p, "a nested jbi_checkpoint_begin", r[0], r[1]);
        if (r[0] != JBI_CHECKPOINT_ACTIVE)
            differ(p, "a returned value", "a nested jbi_checkpoint_begin: %s %d, want %d "
                   "(refused)", opt.name[0], r[0], JBI_CHECKPOINT_ACTIVE);
    } else {
        int dither = below(3) - 1, start = opt.threads > 0 ? opt.threads : 1;
        int threads = start == 1 ? 4 : 1;

        set_what(p, "op %u of seed %u: configuration refused in a checkpoint (%d, %d, %d)",
                 p->op, seed, opt.scale, dither, threads);
        for (k = 0; k < 2; ++k) {
            int before = jbi_threads(p->ctx[k]), cache = jbi_clut_cache(p->ctx[k]);
            int scale = jbi_configure(p->ctx[k], opt.scale + 1, dither, threads);
            int set = jbi_set_threads(p->ctx[k], threads);

            jbi_set_clut_cache(p->ctx[k], !cache);
            if (scale != jbi_scale(p->ctx[k]) || set != 0 || jbi_threads(p->ctx[k]) != before ||
                jbi_clut_cache(p->ctx[k]) != cache)
                differ(p, "a returned value", "%s: configuration changed in a checkpoint "
                       "(scale %d, set_threads %d, threads %d to %d, cache %d to %d)",
                       opt.name[k], scale, set, before, jbi_threads(p->ctx[k]), cache,
                       jbi_clut_cache(p->ctx[k]));
        }
        observe(p, "the planes after configuration refused in a checkpoint");
    }
}

/* The last rectangle the stale feature marked (fuzz_run resets it). */
static int stale_rect[4];

/* The stale feature: a rectangle of 1x tiles marked stale (often, so
   that some stay stale until a copy, store_1x, 24-bit scanout or
   configuration reads them), store_1x or a 24-bit scanout over part of
   the last one marked (where a POKE or a load with the mask may have made
   the planes differ, so a missed resolve shows), or a rectangle filled
   in, or every stale tile filled in (VRAM_GET), or exact_1x switched. */
static void fuzz_stale(Pair *p, uint32_t seed)
{
    int pick = below(10), x = coord(JBI_VRAM_W), y = coord(JBI_VRAM_H), k;
    int w = below(2) ? extent(JBI_VRAM_W) : 1 + below(300);
    int h = below(2) ? extent(JBI_VRAM_H) : 1 + below(200);

    if (pick < 4) {
        set_what(p, "op %u of seed %u: LOWRES_MARK (%d, %d) %d x %d", p->op, seed, x, y, w, h);
        for (k = 0; k < 2; ++k)
            jbt_ops(p->ctx[k])->lowres_mark(jbi_context_backend(p->ctx[k]), x, y, w, h);
        stale_rect[0] = x, stale_rect[1] = y, stale_rect[2] = w, stale_rect[3] = h;
    } else if (pick < 6) {
        /* Within the last marked rectangle (wrapping as it does), at most
           64 rows, half the time from its corner, where the raw feature
           POKEs the 1x plane. */
        int corner = below(2);
        int sx = (stale_rect[0] + (corner ? 0 : below(stale_rect[2]))) & (JBI_VRAM_W - 1);
        int sy = (stale_rect[1] + (corner ? 0 : below(stale_rect[3]))) & (JBI_VRAM_H - 1);
        int sw = 1 + below(stale_rect[2]), sh = 1 + below(stale_rect[3] < 64 ? stale_rect[3] : 64);

        if (pick == 4) {
            uint16_t *got[2];

            set_what(p, "op %u of seed %u: store_1x over stale tiles (%d, %d) %d x %d", p->op,
                     seed, sx, sy, sw, sh);
            observe(p, "the planes before the store");
            for (k = 0; k < 2; ++k) {
                got[k] = xmalloc((size_t)sw * sh * sizeof *got[k]);
                jbi_store_1x(p->ctx[k], sx, sy, sw, sh, got[k]);
            }
            compare_pixels(p, "the pixels stored", got[0], got[1], (size_t)sw * sh, sw);
            observe(p, "the planes after the store");
            free(got[0]);
            free(got[1]);
        } else {
            sw = sw > 682 ? 682 : sw;
            set_what(p, "op %u of seed %u: 24-bit scanout over stale tiles (%d, %d) %d x %d",
                     p->op, seed, sx, sy, sw, sh);
            compare_scanout(p, sx, sy, sw, sh, 1, 1);
        }
    } else if (pick < 8) {
        set_what(p, "op %u of seed %u: LOWRES_RESOLVE (%d, %d) %d x %d", p->op, seed, x, y, w,
                 h);
        for (k = 0; k < 2; ++k)
            jbt_ops(p->ctx[k])->lowres_resolve(jbi_context_backend(p->ctx[k]), x, y, w, h);
        observe(p, "the planes after LOWRES_RESOLVE");
    } else if (pick == 8) {
        set_what(p, "op %u of seed %u: VRAM_GET", p->op, seed);
        for (k = 0; k < 2; ++k)
            jbt_ops(p->ctx[k])->resolve(jbi_context_backend(p->ctx[k]));
        observe(p, "the planes after VRAM_GET");
    } else {
        x = below(2);
        set_what(p, "op %u of seed %u: exact_1x %d", p->op, seed, x);
        for (k = 0; k < 2; ++k)
            jbi_set_exact_1x(p->ctx[k], x);
        observe(p, "the planes after exact_1x is set");
    }
}

/* Both backends' store or store_1x of a rectangle, compared. */
static void compare_store_op(Pair *p, int one, int x, int y, int w, int h)
{
    uint16_t *got[2];
    int k;

    observe(p, "the planes before the store");
    for (k = 0; k < 2; ++k) {
        got[k] = xmalloc((size_t)w * h * sizeof *got[k]);
        (one ? jbi_store_1x : jbi_store)(p->ctx[k], x, y, w, h, got[k]);
    }
    compare_pixels(p, "the pixels stored", got[0], got[1], (size_t)w * h, w);
    observe(p, "the planes after the store");
    free(got[0]);
    free(got[1]);
}

/*
 * The blocks feature: scaled blocks of different pixels, read back. Up to
 * 8 x 4 1x pixels' blocks POKEd with random colours, each block's
 * top-left pixel with the mask bit and every other pixel of it without,
 * or the other way round (once per block), then stored (each block
 * averaged, its top-left pixel's mask bit), then marked stale with other
 * pixels POKEd into the 1x plane there and stored with store_1x (the
 * blocks averaged into the 1x plane, where exact_1x is off). Only with a
 * scaled plane and outside a checkpoint (backend.h: no POKE in one), else
 * the op does nothing.
 */
static void fuzz_blocks(Pair *p, uint32_t seed, uint16_t *pixels)
{
    int w = 1 + below(8), h = 1 + below(4), x = below(JBI_VRAM_W - w + 1);
    int y = below(JBI_VRAM_H - h + 1), pw, ph, n, k;
    int polarity[4][8];

    if (checkpoint_active || !jbt_plane_size(p->ctx[0], JBI_PLANE_SCALED, &pw, &ph)) {
        set_what(p, "op %u of seed %u: no mixed blocks at 1x or in a checkpoint", p->op, seed);
        return;
    }
    n = pw / JBI_VRAM_W;
    for (int j = 0; j < h; ++j)
        for (int i = 0; i < w; ++i)
            polarity[j][i] = below(2);
    for (int j = 0; j < h * n; ++j)
        for (int i = 0; i < w * n; ++i) {
            uint16_t c = (uint16_t)(rnd() & 0x7fffu);
            int corner = i % n == 0 && j % n == 0;

            pixels[(size_t)j * w * n + i] =
                (uint16_t)(c | (corner == polarity[j / n][i / n] ? 0x8000u : 0u));
        }
    set_what(p, "op %u of seed %u: POKE mixed %dx blocks of (%d, %d) %d x %d, then store", p->op,
             seed, n, x, y, w, h);
    for (k = 0; k < 2; ++k)
        jbt_ops(p->ctx[k])->write_raw(jbi_context_backend(p->ctx[k]), JBI_PLANE_SCALED, x * n,
                                      y * n, w * n, h * n, pixels);
    compare_store_op(p, 0, x, y, w, h);
    if (p->differs) /* reported as the store's */
        return;
    for (int i = 0; i < w * h; ++i)
        pixels[i] = (uint16_t)rnd();
    set_what(p, "op %u of seed %u: the mixed blocks of (%d, %d) %d x %d marked stale, the 1x "
                "plane POKEd there, then store_1x", p->op, seed, x, y, w, h);
    for (k = 0; k < 2; ++k) {
        jbt_ops(p->ctx[k])->lowres_mark(jbi_context_backend(p->ctx[k]), x, y, w, h);
        jbt_ops(p->ctx[k])->write_raw(jbi_context_backend(p->ctx[k]), JBI_PLANE_1X, x, y, w, h,
                                      pixels);
    }
    compare_store_op(p, 1, x, y, w, h);
}

/* The raw feature: a POKE of random pixels into a rectangle of either
   plane (the scaled one where there is one; the 1x one half the time at
   the stale feature's last marked rectangle), or HIRES_REPLICATE; neither
   while a checkpoint is active (backend.h), when the op does nothing. */
static void fuzz_raw(Pair *p, uint32_t seed, uint16_t *pixels)
{
    int replicate = below(4) == 0, plane = below(2), pw, ph, x, y, w, h, k;

    if (!jbt_plane_size(p->ctx[0], plane, &pw, &ph))
        plane = JBI_PLANE_1X, pw = JBI_VRAM_W, ph = JBI_VRAM_H;
    x = below(pw);
    y = below(ph);
    if (plane == JBI_PLANE_1X && below(2)) {
        /* Where the stale feature last marked, so that the 1x plane there
           differs from its blocks' averages and a missed resolve shows. */
        x = stale_rect[0];
        y = stale_rect[1];
    }
    w = 1 + below(below(4) == 0 ? pw - x : (pw - x < 64 ? pw - x : 64));
    h = 1 + below(below(4) == 0 ? ph - y : (ph - y < 64 ? ph - y : 64));
    if (checkpoint_active) {
        set_what(p, "op %u of seed %u: no POKE or HIRES_REPLICATE in a checkpoint", p->op, seed);
        return;
    }
    if (replicate) {
        set_what(p, "op %u of seed %u: HIRES_REPLICATE", p->op, seed);
        for (k = 0; k < 2; ++k)
            jbt_ops(p->ctx[k])->replicate(jbi_context_backend(p->ctx[k]));
        observe(p, "the planes after HIRES_REPLICATE");
        return;
    }
    if ((size_t)w * h > (size_t)JBI_VRAM_W * JBI_VRAM_H)
        h = JBI_VRAM_W * JBI_VRAM_H / w;
    for (size_t j = 0; j < (size_t)w * h; ++j)
        pixels[j] = (uint16_t)rnd();
    set_what(p, "op %u of seed %u: POKE the %s plane (%d, %d) %d x %d", p->op, seed,
             plane == JBI_PLANE_1X ? "1x" : "scaled", x, y, w, h);
    for (k = 0; k < 2; ++k)
        jbt_ops(p->ctx[k])->write_raw(jbi_context_backend(p->ctx[k]), plane, x, y, w, h, pixels);
    observe(p, "the planes after POKE");
}

/* The operations a stream picks from, each a feature's, with its weight;
   precise and preload have none (they change how others are made). */
static const struct {
    unsigned feature;
    int weight;
} kinds[] = {
    {F_FILL, 3}, {F_LOAD, 3}, {F_STORE, 2}, {F_COPY, 3}, {F_MASK, 1}, {F_SCANOUT, 1},
    {F_TRI, 6},  {F_LINE, 3}, {F_RECT, 3},  {F_TEX, 6},  {F_CACHE, 1},
    {F_CONFIG, 1}, {F_CHECKPOINT, 1}, {F_STALE, 3}, {F_RAW, 2}, {F_RESCALE, 1},
    {F_BLOCKS, 1},
};

/* The weights of the operations the features give, 0 if none. */
static int fuzz_weight(unsigned features)
{
    int total = 0;

    for (int i = 0; i < (int)(sizeof kinds / sizeof kinds[0]); ++i)
        total += (features & kinds[i].feature) ? kinds[i].weight : 0;
    return total;
}

static void fuzz_run(Pair *p, uint32_t seed, int ops, unsigned features)
{
    /* A texturing stream's perspective spans (jbi_config; 0 the default). */
    static const int spans[] = {0, 1, 2, 3, 5, 8, 17, 64};
    static const uint32_t env[] = {0xe3000000u, 0xe4000000u | 1023u | 511u << 10, 0xe5000000u};
    static uint16_t pixels[JBI_VRAM_W * JBI_VRAM_H];
    jbi_config cfg;
    int k, total = fuzz_weight(features), i;

    jbi_config_default(&cfg);
    /* preload: made at 1x, VRAM loaded, then configured at the scale */
    cfg.scale = (features & F_PRELOAD) ? 1 : opt.scale;
    cfg.threads = opt.threads > 0 ? opt.threads : 1;
    cfg.exact_1x = opt.exact_1x;
    stream_tex = (features & F_TEX) != 0;
    stream_precise = (features & F_PRECISE) != 0;
    stream_depth = (features & F_DEPTH) != 0;
    stream_rect_tex = stream_tex && (features & F_RECT);
    scan_alpha = (features & F_ALPHA) != 0;
    scan_alpha_state = seed;
    if (stream_tex) {
        cfg.texture_perspective = 1;
        cfg.persp_span_1x = spans[seed % 8];
        cfg.persp_span = spans[seed / 8 % 8];
    }
    destroy_pair(p);
    for (k = 0; k < 2; ++k) {
        p->ctx[k] = create_internal(p, k, &cfg);
        jbi_reset_state(p->ctx[k]);
    }
    check_threads(p);
    if (features & F_DEPTH) {
        /* Depth export on, its window narrow to wide by the seed (64
           columns, much of what is drawn outside it), compared with the
           planes; the perspective-correct triangles' given depths (tex)
           are interpolated, everything else front or far. */
        static const int windows[] = {64, 320, 427, 640};
        int ret[2];

        for (k = 0; k < 2; ++k)
            ret[k] = jbi_set_depth(p->ctx[k], windows[seed % 4]);
        compare_int(p, "jbi_set_depth", ret[0], ret[1]);
    }
    gp0_both(p, env, 3);
    area_x0 = area_y0 = off_x = off_y = 0;
    area_x1 = 1023;
    area_y1 = 511;
    checkpoint_active = 0;
    checkpoint_probe = 0;
    last_tpage = last_clut = 0;
    stale_rect[0] = stale_rect[1] = 0;
    stale_rect[2] = JBI_VRAM_W;
    stale_rect[3] = JBI_VRAM_H;
    rng_state = seed * 2654435761u + 0x9e3779b9u;
    if (rng_state == 0)
        rng_state = 1;
    hot_x = (int)((seed * 7919u) & (JBI_VRAM_W - 1));
    hot_y = (int)((seed * 104729u >> 3) & (JBI_VRAM_H - 1));
    stream_clut[0][0] = hot_x >> 4;
    stream_clut[0][1] = hot_y;
    stream_clut[1][0] = 63;
    stream_clut[1][1] = (int)((seed * 31u + 7u) & (JBI_VRAM_H - 1));
    stream_clut[2][0] = 62;
    stream_clut[2][1] = (int)((seed * 211u + 300u) & (JBI_VRAM_H - 1));
    stream_clut[3][0] = (int)((seed * 13u) & 63u);
    stream_clut[3][1] = (int)((seed * 17u + 100u) & (JBI_VRAM_H - 1));
    if (features & F_PRELOAD) {
        /* All of VRAM loaded at 1x (texels and CLUTs to draw with in a
           stream that loads nothing more), then the stream's scale, which
           fills the scaled plane from it. */
        int ret[2];

        for (i = 0; i < JBI_VRAM_W * JBI_VRAM_H; ++i)
            pixels[i] = load_pixel();
        set_what(p, "seed %u: preload", seed);
        for (k = 0; k < 2; ++k)
            jbi_load(p->ctx[k], 0, 0, JBI_VRAM_W, JBI_VRAM_H, pixels);
        for (k = 0; k < 2; ++k)
            ret[k] = jbi_configure(p->ctx[k], opt.scale, -1, cfg.threads);
        compare_int(p, "jbi_configure's scale", ret[0], ret[1]);
        observe(p, "the planes after the preload");
    }

    for (p->op = 0; (int)p->op < ops && !p->differs; ++p->op) {
        int pick = below(total), kind = 0, probing;
        uint32_t w[512];
        int n, x, y, ww, hh, x2, y2;

        for (i = 0; i < (int)(sizeof kinds / sizeof kinds[0]); ++i) {
            if (!(features & kinds[i].feature))
                continue;
            if (pick < kinds[i].weight) {
                kind = (int)kinds[i].feature;
                break;
            }
            pick -= kinds[i].weight;
        }
        probing = checkpoint_probe > 0;
        if (probing)
            kind = F_TEX;
        switch (kind) {
        case F_FILL:
            x = coord(JBI_VRAM_W), y = coord(JBI_VRAM_H);
            on_clut(&x, &y);
            ww = below(4) == 0 ? below(JBI_VRAM_W + 1) : extent(64);
            hh = below(4) == 0 ? below(JBI_VRAM_H + 1) : extent(64);
            n = (int)colour();
            set_what(p, "op %u of seed %u: fill (%d, %d) %d x %d", p->op, seed, x, y, ww, hh);
            for (k = 0; k < 2; ++k)
                jbi_fill(p->ctx[k], x, y, ww, hh, (uint32_t)n);
            break;
        case F_LOAD: {
            size_t count;

            x = coord(JBI_VRAM_W), y = coord(JBI_VRAM_H);
            on_clut(&x, &y);
            ww = extent(JBI_VRAM_W), hh = extent(below(8) == 0 ? JBI_VRAM_H : 32);
            count = (size_t)ww * hh;
            for (size_t j = 0; j < count; ++j)
                pixels[j] = load_pixel();
            set_what(p, "op %u of seed %u: load (%d, %d) %d x %d", p->op, seed, x, y, ww, hh);
            for (k = 0; k < 2; ++k)
                jbi_load(p->ctx[k], x, y, ww, hh, pixels);
            break;
        }
        case F_STORE: {
            uint16_t *got[2];
            int one = below(3) == 0;

            x = coord(JBI_VRAM_W), y = coord(JBI_VRAM_H);
            ww = extent(JBI_VRAM_W), hh = extent(64);
            set_what(p, "op %u of seed %u: %s (%d, %d) %d x %d", p->op, seed,
                     one ? "store_1x" : "store", x, y, ww, hh);
            observe(p, "the planes before the store");
            for (k = 0; k < 2; ++k) {
                got[k] = xmalloc((size_t)ww * hh * sizeof *got[k]);
                (one ? jbi_store_1x : jbi_store)(p->ctx[k], x, y, ww, hh, got[k]);
            }
            compare_pixels(p, "the pixels stored", got[0], got[1], (size_t)ww * hh, ww);
            observe(p, "the planes after the store");
            free(got[0]);
            free(got[1]);
            break;
        }
        case F_COPY:
            x = coord(JBI_VRAM_W), y = coord(JBI_VRAM_H);
            ww = extent(256), hh = extent(128);
            if (below(2)) { /* overlapping, in any direction */
                x2 = (x + below(33) - 16) & (JBI_VRAM_W - 1);
                y2 = (y + below(33) - 16) & (JBI_VRAM_H - 1);
            } else {
                x2 = coord(JBI_VRAM_W), y2 = coord(JBI_VRAM_H);
                on_clut(&x2, &y2);
            }
            set_what(p, "op %u of seed %u: copy (%d, %d) to (%d, %d), %d x %d", p->op, seed, x,
                     y, x2, y2, ww, hh);
            for (k = 0; k < 2; ++k)
                jbi_copy(p->ctx[k], x, y, x2, y2, ww, hh);
            break;
        case F_MASK:
            w[0] = 0xe6000000u | (uint32_t)below(4);
            set_what(p, "op %u of seed %u: GP0(E6h) 0x%08x", p->op, seed, w[0]);
            gp0_both(p, w, 1);
            break;
        case F_SCANOUT: {
            static const int widths[] = {0, 256, 320, 368, 512, 640, 1024};
            static const int heights[] = {0, 240, 256, 480, 512};
            int rgb = below(3) == 0, on = below(8) != 0;

            x = coord(JBI_VRAM_W), y = coord(JBI_VRAM_H);
            ww = below(2) ? widths[below(7)] : 1 + below(JBI_VRAM_W);
            hh = below(2) ? heights[below(5)] : 1 + below(JBI_VRAM_H);
            if (rgb && ww > 682)
                ww = 682;
            set_what(p, "op %u of seed %u: scanout (%d, %d) %d x %d%s%s", p->op, seed, x, y, ww,
                     hh, rgb ? ", 24-bit" : "", on ? "" : ", display off");
            compare_scanout(p, x, y, ww, hh, rgb, on);
            break;
        }
        case F_TRI:
        case F_LINE:
        case F_RECT:
        case F_TEX: {
            jbi_subpixel sp = {0};
            int prim_at, persp = 0, starts[64], nprims, depth_at = -1;
            /* depth streams: the class the op's primitives are drawn in */
            int zclass = JBI_ZC_CONSOLE, zexp = 0, zrect = 0;

            if (kind == F_TEX && below(16) == 0) {
                x = below(2);
                set_what(p, "op %u of seed %u: texture mapping %s", p->op, seed,
                         x ? "perspective" : "affine");
                for (k = 0; k < 2; ++k)
                    jbi_set_texture_mapping(p->ctx[k], x);
                break;
            }
            n = 0;
            switch (below(8)) {
            case 0: /* draw mode: page, semi-transparency, dithering */
                x = (int)tpage();
                y = below(2); /* dithering */
                if (stream_rect_tex) /* the rectangles' flips, bits 12 and 13 */
                    x |= below(4) << 12;
                w[n++] = 0xe1000000u | (uint32_t)x | (uint32_t)y << 9 | 1u << 10;
                break;
            case 1: /* drawing area (one pixel or empty at times) and offset */
                if (kind == F_TRI || kind == F_LINE || kind == F_RECT || below(4) == 0) {
                    int area = below(8), wide_offset = below(8) == 0;

                    x = coord(JBI_VRAM_W), y = coord(JBI_VRAM_H);
                    w[n++] = 0xe3000000u | (uint32_t)x | (uint32_t)y << 10;
                    x2 = x + below(JBI_VRAM_W - x);
                    y2 = y + below(JBI_VRAM_H - y);
                    if (area == 0) {
                        x2 = x;
                        y2 = y;
                    } else if (area == 2) { /* all of VRAM, for the huge ones */
                        w[n - 1] = 0xe3000000u;
                        x2 = JBI_VRAM_W - 1;
                        y2 = JBI_VRAM_H - 1;
                    } else if (area == 1) {
                        x2 = x > 0 ? x - 1 - below(x) : x;
                        y2 = y > 0 ? y - below(y + 1) : y;
                    }
                    w[n++] = 0xe4000000u | (uint32_t)x2 | (uint32_t)y2 << 10;
                    x2 = wide_offset ? below(2048) - 1024 : below(256) - 128;
                    y2 = wide_offset ? below(2048) - 1024 : below(256) - 128;
                    w[n++] = 0xe5000000u | ((uint32_t)x2 & 0x7ffu) | ((uint32_t)y2 & 0x7ffu) << 11;
                    /* as GP0 decodes them (src/core/gp0.c) */
                    area_x0 = (int)(w[n - 3] & 0x3ffu);
                    area_y0 = (int)((w[n - 3] >> 10) & 0x1ffu);
                    area_x1 = (int)(w[n - 2] & 0x3ffu);
                    area_y1 = (int)((w[n - 2] >> 10) & 0x1ffu);
                    off_x = x2;
                    off_y = y2;
                }
                break;
            case 3: /* mask settings among the primitives */
                if (features & F_MASK)
                    w[n++] = 0xe6000000u | (uint32_t)below(4);
                break;
            case 2: /* texture window */
                if (kind == F_TEX)
                    w[n++] = 0xe2000000u | (rnd() & 0xfffffu);
                break;
            default: break;
            }
            /* (the primitives' first words, for precise streams) */
            nprims = 0;
            if (kind == F_TRI && below(8) == 0) {
                /* a burst in the crowd: many queued together, to a tile */
                int burst = 2 + below(31);

                for (i = 0; i < burst; ++i) {
                    starts[nprims++] = n;
                    n += fuzz_tri(w + n, 0, 1);
                }
            } else if (kind == F_TRI) {
                int verts;

                starts[nprims++] = n;
                n += fuzz_tri(w + n, 0, 0);
                verts = (w[starts[0]] >> 24 & 0x08u) ? 4 : 3;
                /* depth streams: an untextured one with depths too, which
                   depth export interpolates: the console's rule's (SZ) or,
                   a quarter of the time, depths of its own */
                if (stream_depth && below(4) == 0) {
                    zexp = fuzz_zq(&sp, verts);
                    zclass = JBI_ZC_VERTS;
                    persp = 1;
                    depth_at = starts[0];
                } else if (stream_depth) {
                    persp = fuzz_subpixel(&sp, verts);
                    depth_at = starts[0];
                }
            } else if ((kind == F_LINE || kind == F_RECT) && below(8) == 0) {
                /* a burst in the crowd, as for triangles */
                int burst = 2 + below(23);

                for (i = 0; i < burst; ++i) {
                    starts[nprims++] = n;
                    n += kind == F_LINE ? fuzz_line(w + n, 1) : fuzz_rect(w + n, 0, 1);
                }
            } else if (kind == F_LINE) {
                starts[nprims++] = n;
                n += fuzz_line(w + n, 0);
                /* depth streams: a single line, half the time with depths
                   of its own, interpolated along it (a polyline's are
                   looked up, and have none) */
                if (stream_depth && !(w[starts[0]] >> 24 & 0x08u) && below(2)) {
                    zexp = fuzz_zq(&sp, 2);
                    zclass = JBI_ZC_VERTS;
                    persp = 1;
                    depth_at = starts[0];
                }
            } else if (kind == F_RECT) {
                starts[nprims++] = n;
                n += fuzz_rect(w + n, 0, 0);
            }
            prim_at = depth_at >= 0 ? depth_at : n;
            if (kind == F_TEX) {
                /* the shapes the stream draws: both if it names neither */
                int tri = !(features & F_RECT) && (features & F_TRI) ? 1
                          : (features & F_RECT) && !(features & F_TRI) ? 0
                                                                       : below(2);

                if (tri) {
                    starts[nprims++] = n;
                    n += fuzz_tri(w + n, 1, 0);
                    persp = fuzz_subpixel(&sp, (w[prim_at] >> 24 & 0x08u) ? 4 : 3);
                } else if (stream_rect_tex && below(4) == 0) {
                    /* a burst in the crowd, over the hot spot's page */
                    int burst = 2 + below(15);

                    for (i = 0; i < burst; ++i) {
                        starts[nprims++] = n;
                        n += fuzz_rect(w + n, 1, 1);
                    }
                } else {
                    starts[nprims++] = n;
                    n += fuzz_rect(w + n, 1, 0);
                }
            }
            /* depth streams: now and then every primitive of the op far
               (as the friendly level's background), unless its own; or
               every one at one integer depth at exponent 0, whatever its
               own (JBI_ZC_CONST: a debug draw ID, src/api/debug.c), which
               must come out as exactly that float on both */
            if (stream_depth && zclass == JBI_ZC_CONSOLE) {
                k = below(16);
                if (k < 2) {
                    zclass = JBI_ZC_FAR;
                } else if (k == 2) {
                    zclass = JBI_ZC_CONST;
                    zrect = below(4) == 0 ? JBI_ZQ_MAX - below(4) : 1 + below(JBI_ZQ_MAX);
                }
            }
            if (zclass != JBI_ZC_CONSOLE)
                zclass_both(p, zclass, zexp, zrect);
            if (stream_precise) {
                set_what(p, "op %u of seed %u: GP0 %d words, 0x%08x 0x%08x ..., with positions%s, "
                            "depth class %d (exponent %d)",
                         p->op, seed, n, w[0], n > 1 ? w[1] : 0u, persp ? " and depths" : "",
                         zclass, zexp);
                precise_both(p, w, n, starts, nprims, persp ? &sp : NULL);
            } else if (persp) {
                set_what(p, "op %u of seed %u: GP0 %d words, 0x%08x 0x%08x ..., with depths %d "
                            "%d %d%s, depth class %d, zq %d %d %d at exponent %d",
                         p->op, seed, n, w[0], n > 1 ? w[1] : 0u, sp.v[0].z, sp.v[1].z,
                         sp.v[2].z, sp.has_pattr ? " and attributes" : "", zclass, sp.zq[0],
                         sp.zq[1], sp.zq[2], zexp);
                if (prim_at > 0)
                    gp0_both(p, w, prim_at);
                subpixel_both(p, w + prim_at, n - prim_at, &sp);
            } else {
                set_what(p, "op %u of seed %u: GP0 %d words, 0x%08x 0x%08x ..., depth class %d",
                         p->op, seed, n, w[0], n > 1 ? w[1] : 0u, zclass);
                gp0_both(p, w, n);
            }
            if (zclass != JBI_ZC_CONSOLE)
                zclass_both(p, JBI_ZC_CONSOLE, 0, 0);
            break;
        }
        case F_CONFIG: {
            /* Mid-stream: dithering default, off or on, and mostly the
               stream's threads, else one or four (drawing at once against
               a queue). The scale stays. */
            int dither = below(3) - 1, other = below(3) == 0, ret[2], thr[2];
            int start = opt.threads > 0 ? opt.threads : 1;
            int threads = other ? (start == 1 ? 4 : 1) : start;

            set_what(p, "op %u of seed %u: configure (%d, %d, %d)", p->op, seed, opt.scale,
                     dither, threads);
            observe(p, "the planes before jbi_configure");
            for (k = 0; k < 2; ++k) {
                ret[k] = jbi_configure(p->ctx[k], opt.scale, dither, threads);
                thr[k] = jbi_threads(p->ctx[k]);
            }
            compare_int(p, "jbi_configure's scale", ret[0], ret[1]);
            compare_int(p, "jbi_threads", thr[0], thr[1]);
            observe(p, "the planes after jbi_configure");
            break;
        }
        case F_CHECKPOINT:
            if (checkpoint_active)
                fuzz_checkpoint(p, seed);
            else
                checkpoint_begin_both(p, seed);
            break;
        case F_STALE:
            fuzz_stale(p, seed);
            break;
        case F_RAW:
            fuzz_raw(p, seed, pixels);
            break;
        case F_BLOCKS:
            fuzz_blocks(p, seed, pixels);
            break;
        case F_RESCALE: {
            /* Another scale (refused in a checkpoint); the stream's
               threads. */
            int scale = below(8) == 0 ? 8 : 1 + below(5), dither = below(3) - 1, ret[2];
            int threads = opt.threads > 0 ? opt.threads : 1;

            set_what(p, "op %u of seed %u: configure at another scale (%d, %d, %d)", p->op, seed,
                     scale, dither, threads);
            observe(p, "the planes before jbi_configure");
            for (k = 0; k < 2; ++k)
                ret[k] = jbi_configure(p->ctx[k], scale, dither, threads);
            compare_int(p, "jbi_configure's scale", ret[0], ret[1]);
            observe(p, "the planes after jbi_configure");
            break;
        }
        case F_CACHE:
            if (below(2)) {
                x = below(2);
                set_what(p, "op %u of seed %u: CLUT cache %s", p->op, seed, x ? "on" : "off");
                for (k = 0; k < 2; ++k)
                    jbi_set_clut_cache(p->ctx[k], x);
            } else {
                set_what(p, "op %u of seed %u: CLUT cache cleared", p->op, seed);
                for (k = 0; k < 2; ++k)
                    jbi_clear_cache(p->ctx[k]);
            }
            break;
        default: break;
        }
        /* After the op, so that its own textured primitives (the last
           of a probe too) take the keys of begin. */
        if (probing)
            --checkpoint_probe;
        after_op(p);
    }
    /* Ending inside a checkpoint: rolled back or not. */
    if (checkpoint_active && !p->differs && below(2))
        checkpoint_rollback_both(p, seed);
    if (!p->differs) {
        set_what(p, "the end of seed %u", seed);
        compare_end(p, "the end of the input");
    }
    destroy_pair(p);
}

/* ------------------------------------------------------------------------ */

typedef struct {
    int kind; /* 0 seed, 1 jbc, 2 fuzz */
    char **paths;
    int npaths;
    uint32_t seed;
    int ops;
    unsigned features;
} Input;

static void describe(const Input *in, char *buf, size_t size)
{
    if (in->kind == 0 && !opt.alone)
        snprintf(buf, size, "the seed traces in sequence (%d)", in->npaths);
    else if (in->kind == 0 || in->kind == 1)
        snprintf(buf, size, "%s", in->paths[0]);
    else
        snprintf(buf, size, "fuzz seed %u (%d ops)", in->seed, in->ops);
}

/* Plays the input once; 1 if the backends differ (pair.diff, pair.what).
   A localising run's observations are not counted. */
static int play(const Input *in, int per_op, int instrumented, int localising)
{
    Pair *p = &pair;
    unsigned long observations = p->observations;

    memset(p->diff, 0, sizeof p->diff);
    p->differs = 0;
    p->unsupported = 0;
    p->kind = "";
    p->per_op = per_op;
    p->instrumented = instrumented || per_op;
    p->frequent = 0;
    if (in->kind == 0)
        seed_run(p, in->paths, in->npaths);
    else if (in->kind == 1)
        jbc_run(p, in->paths[0]);
    else
        fuzz_run(p, in->seed, in->ops, in->features);
    destroy_pair(p);
    if (localising)
        p->observations = observations;
    return p->differs;
}

static int run(const Input *in)
{
    char name[512];

    static const char *const run_name[2] = {"plain", "instrumented"};
    int k, differs = 0, unsupported = 0;

    describe(in, name, sizeof name);
    if (opt.per_op) {
        if (!play(in, 1, 1, 0))
            return 0;
        printf("DIFF %s: after %s: %s\n", name, pair.what, pair.diff);
        return 1;
    }
    /* Plain first, then instrumented: each its own play from the start. */
    for (k = 0; k < 2; ++k) {
        if (!(opt.runs & 1 << k) || !play(in, 0, k, 0))
            continue;
        printf("DIFF %s (%s run): at %s: %s\n", name, run_name[k], pair.what, pair.diff);
        differs = 1;
        unsupported |= pair.unsupported;
    }
    if (!differs)
        return 0;
    if (!opt.localise || unsupported)
        return 1;
    /* The first mismatch of any kind under per-operation flushing: the
       planes after an operation, or a value, pixels or bytes it returned. */
    if (play(in, 1, 1, 1))
        printf("LOCALISED %s: op by op, with all queued work finished after each, the first "
               "mismatch is in %s, at %s: %s\n",
               name, pair.kind, pair.what, pair.diff);
    else
        printf("LOCALISED %s: played op by op, finishing all queued work after each, the "
               "backends agree throughout: the difference depends on batching (a missing "
               "flush, or a snapshot taken at the wrong moment)\n",
               name);
    return 1;
}

static void usage(void)
{
    fprintf(stderr,
            "usage: parity [OPTIONS] seed TRACE.jbt...\n"
            "       parity [OPTIONS] jbc LIST.jbc...\n"
            "       parity [OPTIONS] fuzz FIRST LAST OPS FEATURES\n"
            "options: --backend NAME, --reference NAME, --scale S, --threads N, "
            "--exact-1x 0|1,\n"
            "         --passes P, --alone, --require-threads N, --run plain|instrumented|both,\n"
            "         --exhaustive, --per-op, --no-localise\n");
    exit(2);
}

int main(int argc, char **argv)
{
    int i = 1, k, differ_count = 0, inputs = 0;
    const char *mode, *why;

    /* Unbuffered, so that a run stopped from outside leaves its output
       (Windows' runtime has no line buffering). */
    setvbuf(stdout, NULL, _IONBF, 0);

    opt.name[1] = jbt_backend_name();
    for (; i < argc && strncmp(argv[i], "--", 2) == 0; ++i) {
        if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc)
            opt.name[1] = argv[++i];
        else if (strcmp(argv[i], "--reference") == 0 && i + 1 < argc)
            opt.name[0] = argv[++i];
        else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc)
            opt.scale = atoi(argv[++i]);
        else if (strcmp(argv[i], "--threads") == 0 && i + 1 < argc)
            opt.threads = atoi(argv[++i]);
        else if (strcmp(argv[i], "--exact-1x") == 0 && i + 1 < argc)
            opt.exact_1x = atoi(argv[++i]) != 0;
        else if (strcmp(argv[i], "--require-threads") == 0 && i + 1 < argc)
            opt.require_threads = atoi(argv[++i]);
        else if (strcmp(argv[i], "--passes") == 0 && i + 1 < argc)
            opt.passes = atoi(argv[++i]);
        else if (strcmp(argv[i], "--alone") == 0)
            opt.alone = 1;
        else if (strcmp(argv[i], "--exhaustive") == 0)
            opt.exhaustive = 1;
        else if (strcmp(argv[i], "--run") == 0 && i + 1 < argc) {
            ++i;
            opt.runs = strcmp(argv[i], "plain") == 0          ? 1
                       : strcmp(argv[i], "instrumented") == 0 ? 2
                       : strcmp(argv[i], "both") == 0         ? 3
                                                              : 0;
            if (opt.runs == 0)
                usage();
        } else if (strcmp(argv[i], "--per-op") == 0)
            opt.per_op = 1;
        else if (strcmp(argv[i], "--no-localise") == 0)
            opt.localise = 0;
        else
            usage();
    }
    if (i >= argc || opt.scale < 0 || opt.scale > JBI_MAX_SCALE || opt.threads < 0 ||
        opt.threads > 64 || opt.passes < 1 || opt.require_threads < 0)
        usage();
    for (k = 0; k < 2; ++k)
        if (jbt_backend_lookup(opt.name[k], &opt.factory[k], &opt.user[k], &why) != 0)
            die("backend %s: %s", opt.name[k], why);
    mode = argv[i++];
    if (strcmp(mode, "seed") == 0 || strcmp(mode, "jbc") == 0) {
        Input in;

        if (i >= argc)
            usage();
        memset(&in, 0, sizeof in);
        in.kind = mode[0] == 's' ? 0 : 1;
        if (in.kind == 0 && !opt.alone) {
            in.paths = argv + i;
            in.npaths = argc - i;
            ++inputs;
            differ_count += run(&in);
        } else {
            for (; i < argc; ++i) {
                in.paths = argv + i;
                in.npaths = 1;
                ++inputs;
                differ_count += run(&in);
            }
        }
    } else if (strcmp(mode, "fuzz") == 0) {
        Input in;
        long first, last;

        if (argc - i != 4)
            usage();
        memset(&in, 0, sizeof in);
        in.kind = 2;
        first = atol(argv[i]);
        last = atol(argv[i + 1]);
        in.ops = atoi(argv[i + 2]);
        in.features = parse_features(argv[i + 3]);
        if (first < 0 || last < first || in.ops < 1)
            usage();
        if (fuzz_weight(in.features) == 0)
            die("fuzz features \"%s\" give no operation (precise and preload only change how "
                "other features' operations are made)", argv[i + 3]);
        for (; first <= last; ++first) {
            in.seed = (uint32_t)first;
            ++inputs;
            differ_count += run(&in);
        }
    } else {
        usage();
    }
    printf("parity: %s against %s: %d input%s, %lu observations, %d differ%s\n", opt.name[1],
           opt.name[0], inputs, inputs == 1 ? "" : "s", pair.observations, differ_count,
           differ_count == 1 ? "s" : "");
    if (depth_compared > 0)
        printf("parity: %llu depth pixels compared, %llu of them depths drawn from vertices\n",
               depth_compared, depth_drawn);
    return differ_count != 0;
}
