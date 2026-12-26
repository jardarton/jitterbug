/*
 * The backend a test runs on (backend_select.h), and the deliberately
 * broken software backends that prove a test notices a wrong one.
 */
#include "backend_select.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <stdatomic.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "soft/soft.h"

#ifdef JB_TEST_VK
#include "vk/vk.h" /* jbi_vk_factory */
#endif

/* ------------------------------------------------------------------------ */
/*
 * Software backends known to be wrong: the software backend behind a
 * forwarding backend that changes one thing.
 *   soft-broken-copy     a copy, once done, changes the low red bit of its
 *                        first destination pixel (in both planes, as a
 *                        1 x 1 load would);
 *   soft-drop-last-fill  a fill is held back and passed on when the next
 *                        operation that may draw or read pixels arrives,
 *                        except an explicit flush, which drops it: the last
 *                        fill of a batch is lost, as by a backend that
 *                        forgets queued work. Raw reads (read_raw) see
 *                        released work only, which a held fill is not, so
 *                        with a queue (threads above 1, where the software
 *                        backend's fills wait too) only finishing the queue
 *                        shows it;
 *   soft-merged-loads    a load that reaches the backend straight after
 *                        another load, with no other operation between
 *                        them (a raw read included), loses its first row,
 *                        as a backend coalescing consecutive loads into one
 *                        upload might: a fault of batching alone, which a
 *                        raw read between the two hides;
 *   soft-phantom-undrawn draws everything, but once it has been given a
 *                        primitive reports one it did not draw
 *                        (jbt_unsupported_draws), as a backend that does
 *                        not support everything yet does: its pixels
 *                        agree, and only that report can make a test
 *                        fail.
 * Every other operation is the software backend's.
 */

enum { BROKEN_COPY, BROKEN_DROP_FILL, BROKEN_MERGED_LOADS, BROKEN_PHANTOM_UNDRAWN };

typedef struct {
    jbi_backend base; /* first: the interface */
    jbi_backend_test test;
    jbi_backend *soft;
    jbi_allocator alloc;
    int mode;
    int held; /* soft-drop-last-fill: a fill not passed on yet */
    int after_load; /* soft-merged-loads: the last operation was a load */
    long undrawn;   /* soft-phantom-undrawn: what it reports */
    int fx, fy, fw, fh;
    uint16_t fcolor;
} Broken;

static jbi_backend *inner_c(const jbi_backend *b)
{
    return ((const Broken *)b)->soft;
}

/* The software backend, with a held fill passed on first: what every
   operation but a flush, a raw read and the queries calls. */
static jbi_backend *inner(jbi_backend *b)
{
    Broken *k = (Broken *)b;

    k->after_load = 0;
    if (k->held) {
        k->held = 0;
        k->soft->fill(k->soft, k->fx, k->fy, k->fw, k->fh, k->fcolor);
    }
    return k->soft;
}

static void broken_destroy(jbi_backend *b)
{
    Broken *k = (Broken *)b;
    jbi_allocator alloc = k->alloc;

    k->soft->destroy(k->soft);
    jbi_free(&alloc, k);
}

static int broken_configure(jbi_backend *b, int scale, int dither, int threads)
{
    return inner(b)->configure(inner(b), scale, dither, threads);
}

static int broken_threads(const jbi_backend *b)
{
    return inner_c(b)->threads(inner_c(b));
}

static int broken_set_threads(jbi_backend *b, int threads)
{
    return inner(b)->set_threads(inner(b), threads);
}

static void broken_set_exact_1x(jbi_backend *b, int exact)
{
    inner(b)->set_exact_1x(inner(b), exact);
}

static void broken_set_clut_cache(jbi_backend *b, int on)
{
    inner(b)->set_clut_cache(inner(b), on);
}

static void broken_clear_cache(jbi_backend *b)
{
    inner(b)->clear_cache(inner(b));
}

static void broken_submit(jbi_backend *b, const jbi_prim *p)
{
    Broken *k = (Broken *)b;

    if (k->mode == BROKEN_PHANTOM_UNDRAWN)
        k->undrawn = 1;
    inner(b)->submit(inner(b), p);
}

static void broken_fill(jbi_backend *b, int x, int y, int w, int h, uint16_t color)
{
    Broken *k = (Broken *)b;
    jbi_backend *s = inner(b);

    if (k->mode != BROKEN_DROP_FILL) {
        s->fill(s, x, y, w, h, color);
        return;
    }
    k->held = 1;
    k->fx = x, k->fy = y, k->fw = w, k->fh = h;
    k->fcolor = color;
}

static void broken_load(jbi_backend *b, int x, int y, int w, int h, const uint16_t *src,
                        jbi_mask mask)
{
    Broken *k = (Broken *)b;
    int merged = k->mode == BROKEN_MERGED_LOADS && k->after_load;
    jbi_backend *s = inner(b);

    if (!merged)
        s->load(s, x, y, w, h, src, mask);
    else if (h > 1) /* rows wrap at the bottom edge */
        s->load(s, x, (y + 1) & (JBI_VRAM_H - 1), w, h - 1, src + w, mask);
    k->after_load = 1;
}

static void broken_store(jbi_backend *b, int x, int y, int w, int h, uint16_t *dst)
{
    inner(b)->store(inner(b), x, y, w, h, dst);
}

static void broken_store_1x(jbi_backend *b, int x, int y, int w, int h, uint16_t *dst)
{
    inner(b)->store_1x(inner(b), x, y, w, h, dst);
}

static void broken_copy(jbi_backend *b, int sx, int sy, int dx, int dy, int w, int h,
                        jbi_mask mask)
{
    static const jbi_mask none = {0, 0};
    jbi_backend *s = inner(b);
    uint16_t pixel;

    s->copy(s, sx, sy, dx, dy, w, h, mask);
    if (((Broken *)b)->mode != BROKEN_COPY)
        return;
    s->store(s, dx, dy, 1, 1, &pixel);
    pixel ^= 1;
    s->load(s, dx, dy, 1, 1, &pixel, none);
}

static void broken_flush(jbi_backend *b)
{
    Broken *k = (Broken *)b;

    k->held = 0; /* soft-drop-last-fill's fault */
    k->soft->flush(k->soft);
}

static int broken_checkpoint_begin(jbi_backend *b)
{
    return inner(b)->checkpoint_begin(inner(b));
}

static void broken_checkpoint_rollback(jbi_backend *b)
{
    inner(b)->checkpoint_rollback(inner(b));
}

static int broken_scanout(jbi_backend *b, int x, int y, int w, int h, int rgb24, int enabled,
                          void *pixels, int *width, int *height, int *stride)
{
    return inner(b)->scanout(inner(b), x, y, w, h, rgb24, enabled, pixels, width, height,
                             stride);
}

static int broken_plane_size(const jbi_backend *b, int plane, int *width, int *height)
{
    return inner_c(b)->test->plane_size(inner_c(b), plane, width, height);
}

static void broken_read_raw(jbi_backend *b, int plane, int x, int y, int w, int h,
                            uint16_t *dst)
{
    jbi_backend *s = ((Broken *)b)->soft;

    ((Broken *)b)->after_load = 0; /* a read runs what was recorded */
    s->test->read_raw(s, plane, x, y, w, h, dst);
}

static void broken_write_raw(jbi_backend *b, int plane, int x, int y, int w, int h,
                             const uint16_t *src)
{
    inner(b)->test->write_raw(inner(b), plane, x, y, w, h, src);
}

static void broken_resolve(jbi_backend *b)
{
    inner(b)->test->resolve(inner(b));
}

static void broken_lowres_resolve(jbi_backend *b, int x, int y, int w, int h)
{
    inner(b)->test->lowres_resolve(inner(b), x, y, w, h);
}

static void broken_lowres_mark(jbi_backend *b, int x, int y, int w, int h)
{
    inner(b)->test->lowres_mark(inner(b), x, y, w, h);
}

static void broken_replicate(jbi_backend *b)
{
    inner(b)->test->replicate(inner(b));
}

static void broken_persp_spans(const jbi_backend *b, int *span, int *span_1x)
{
    inner_c(b)->test->persp_spans(inner_c(b), span, span_1x);
}

static jbi_backend *broken_make(const jbi_config *cfg, int mode, int *scale,
                                jbi_create_status *status)
{
    Broken *k = jbi_calloc(&cfg->alloc, 1, sizeof *k);

    *status = JBI_CREATE_NO_MEMORY;
    if (k == NULL)
        return NULL;
    k->soft = jbi_soft_factory(cfg, NULL, scale, status);
    if (k->soft == NULL) {
        jbi_free(&cfg->alloc, k);
        return NULL;
    }
    k->alloc = cfg->alloc;
    k->mode = mode;
    k->base.destroy = broken_destroy;
    k->base.configure = broken_configure;
    k->base.threads = broken_threads;
    k->base.set_threads = broken_set_threads;
    k->base.set_exact_1x = broken_set_exact_1x;
    k->base.set_clut_cache = broken_set_clut_cache;
    k->base.clear_cache = broken_clear_cache;
    k->base.submit = broken_submit;
    k->base.fill = broken_fill;
    k->base.load = broken_load;
    k->base.store = broken_store;
    k->base.store_1x = broken_store_1x;
    k->base.copy = broken_copy;
    k->base.flush = broken_flush;
    k->base.checkpoint_begin = broken_checkpoint_begin;
    k->base.checkpoint_rollback = broken_checkpoint_rollback;
    k->base.scanout = broken_scanout;
    k->test.plane_size = broken_plane_size;
    k->test.read_raw = broken_read_raw;
    k->test.write_raw = broken_write_raw;
    k->test.resolve = broken_resolve;
    k->test.lowres_resolve = broken_lowres_resolve;
    k->test.lowres_mark = broken_lowres_mark;
    k->test.replicate = broken_replicate;
    k->test.persp_spans = broken_persp_spans;
    k->base.test = &k->test;
    *status = JBI_CREATE_OK;
    return &k->base;
}

static jbi_backend *broken_copy_factory(const jbi_config *cfg, void *user, int *scale,
                                        jbi_create_status *status)
{
    (void)user;
    return broken_make(cfg, BROKEN_COPY, scale, status);
}

static jbi_backend *merged_loads_factory(const jbi_config *cfg, void *user, int *scale,
                                         jbi_create_status *status)
{
    (void)user;
    return broken_make(cfg, BROKEN_MERGED_LOADS, scale, status);
}

static jbi_backend *phantom_undrawn_factory(const jbi_config *cfg, void *user, int *scale,
                                            jbi_create_status *status)
{
    (void)user;
    return broken_make(cfg, BROKEN_PHANTOM_UNDRAWN, scale, status);
}

static jbi_backend *drop_fill_factory(const jbi_config *cfg, void *user, int *scale,
                                      jbi_create_status *status)
{
    (void)user;
    return broken_make(cfg, BROKEN_DROP_FILL, scale, status);
}

#ifdef JB_TEST_VK
static jbi_vk_shared *vk_shared_inst;
#ifdef _WIN32
static INIT_ONCE vk_shared_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK init_vk_shared_cb(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    vk_shared_inst = jbi_vk_shared_create(NULL, NULL, NULL, NULL);
    return TRUE;
}

static jbi_vk_shared *get_vk_shared(void)
{
    InitOnceExecuteOnce(&vk_shared_once, init_vk_shared_cb, NULL, NULL);
    return vk_shared_inst;
}
#else
static atomic_int vk_shared_state; /* 0 uninit, 1 initing, 2 ready */

static jbi_vk_shared *get_vk_shared(void)
{
    int expected = 0;

    if (atomic_load_explicit(&vk_shared_state, memory_order_acquire) == 2)
        return vk_shared_inst;
    if (atomic_compare_exchange_strong(&vk_shared_state, &expected, 1)) {
        /* Intentionally kept alive in vk_shared_inst until process exit:
           Khronos' validation layer destroys its static state before atexit
           handlers run and explicitly forbids Vulkan calls inside atexit(). */
        vk_shared_inst = jbi_vk_shared_create(NULL, NULL, NULL, NULL);
        atomic_store_explicit(&vk_shared_state, 2, memory_order_release);
    } else {
        while (atomic_load_explicit(&vk_shared_state, memory_order_acquire) != 2)
            ;
    }
    return vk_shared_inst;
}
#endif

static jbi_backend *shared_vk_factory(const jbi_config *cfg, void *user, int *scale,
                                      jbi_create_status *status)
{
    jbi_vk_options opt;

    if (user != NULL)
        opt = *(const jbi_vk_options *)user;
    else
        memset(&opt, 0, sizeof opt);
    if ((cfg->backend_device == NULL || cfg->backend_device[0] == '\0') && opt.device == NULL &&
        opt.nfaults == 0)
        opt.shared = get_vk_shared();
    return jbi_vk_factory(cfg, &opt, scale, status);
}
#endif

/* ------------------------------------------------------------------------ */
/* Choosing the backend */

const char *jbt_backend_name(void)
{
    const char *name = getenv("JB_TEST_BACKEND");

    return name != NULL && name[0] != '\0' ? name : "soft";
}

int jbt_backend_lookup(const char *name, jbi_backend_factory *factory, void **user,
                       const char **why)
{
    *user = NULL;
    *why = "";
    if (strcmp(name, "soft") == 0) {
        *factory = NULL;
        return 0;
    }
    if (strcmp(name, "soft-broken-copy") == 0) {
        *factory = broken_copy_factory;
        return 0;
    }
    if (strcmp(name, "soft-drop-last-fill") == 0) {
        *factory = drop_fill_factory;
        return 0;
    }
    if (strcmp(name, "soft-merged-loads") == 0) {
        *factory = merged_loads_factory;
        return 0;
    }
    if (strcmp(name, "soft-phantom-undrawn") == 0) {
        *factory = phantom_undrawn_factory;
        return 0;
    }
    if (strcmp(name, "vk") == 0 || strcmp(name, "vk-phantom-undrawn") == 0 ||
        strcmp(name, "vk-wide") == 0 || strcmp(name, "vk-px-shared") == 0 ||
        strcmp(name, "vk-no-depth-share") == 0) {
#ifdef JB_TEST_VK
        static const jbi_vk_options plain = {0};
        static const jbi_vk_options phantom = {.phantom_rects = 1};
        static const jbi_vk_options wide = {.force_wide = 1};
        static const jbi_vk_options px_shared = {.px_shared = 1};
        static const jbi_vk_options no_share = {.no_depth_share = 1};

        *factory = shared_vk_factory;
        if (strcmp(name, "vk-wide") == 0)
            *user = (void *)&wide;
        else if (strcmp(name, "vk-px-shared") == 0)
            *user = (void *)&px_shared;
        else if (strcmp(name, "vk-no-depth-share") == 0)
            *user = (void *)&no_share;
        else if (name[2] != '\0')
            *user = (void *)&phantom;
        else
            *user = (void *)&plain;
        return 0;
#else
        *why = "this build has no Vulkan backend (jitterbug_vk), so the test cannot run on it";
        return -1;
#endif
    }
    *why = "unknown backend; the backends are soft, vk, soft-broken-copy, "
           "soft-drop-last-fill, soft-merged-loads, soft-phantom-undrawn, "
           "vk-phantom-undrawn, vk-wide, vk-px-shared and vk-no-depth-share";
    return -1;
}

void jbt_config(jbi_config *cfg)
{
    const char *name = jbt_backend_name(), *why;

    if (jbt_backend_lookup(name, &cfg->backend, &cfg->backend_user, &why) != 0) {
        fprintf(stderr, "JB_TEST_BACKEND=%s: %s\n", name, why);
        exit(2);
    }
}

jb_context *jbt_create(const jbi_config *cfg)
{
    jbi_config c;
    jbi_create_status status;
    jb_context *ctx;

    if (cfg != NULL)
        c = *cfg;
    else
        jbi_config_default(&c);
    jbt_config(&c);
    ctx = jbi_context_create_status(&c, &status);
    if (ctx == NULL) {
        fprintf(stderr, "JB_TEST_BACKEND=%s: no context: %s\n", jbt_backend_name(),
                status == JBI_CREATE_UNSUPPORTED ? "the backend cannot run on this system"
                                                 : "out of memory");
        exit(2);
    }
    return ctx;
}

const jbi_backend_test *jbt_ops(jb_context *ctx)
{
    const jbi_backend_test *t = jbi_context_backend(ctx)->test;

    if (t == NULL) {
        fprintf(stderr, "the context's backend has no test-only operations (backend.h)\n");
        exit(2);
    }
    return t;
}

int jbt_plane_size(jb_context *ctx, int plane, int *width, int *height)
{
    return jbt_ops(ctx)->plane_size(jbi_context_backend(ctx), plane, width, height);
}

uint16_t *jbt_plane_read(jb_context *ctx, int plane, uint16_t **buf, size_t *cap, int *width,
                         int *height)
{
    int w, h;
    size_t n;

    if (!jbt_plane_size(ctx, plane, &w, &h)) {
        if (width != NULL)
            *width = 0, *height = 0;
        return NULL;
    }
    n = (size_t)w * h;
    if (*cap < n) {
        free(*buf);
        *buf = malloc(n * sizeof **buf);
        *cap = *buf != NULL ? n : 0;
        if (*buf == NULL) {
            fprintf(stderr, "out of memory for a %d x %d plane\n", w, h);
            exit(2);
        }
    }
    jbt_ops(ctx)->read_raw(jbi_context_backend(ctx), plane, 0, 0, w, h, *buf);
    if (width != NULL)
        *width = w, *height = h;
    return *buf;
}

uint64_t jbt_plane_hash(jb_context *ctx, int plane)
{
    enum { BAND = 64 };
    const jbi_backend_test *t = jbt_ops(ctx);
    uint64_t h = 0xcbf29ce484222325ull;
    uint16_t *rows;
    int w, ph, y;

    if (!t->plane_size(jbi_context_backend(ctx), plane, &w, &ph))
        return 0;
    rows = malloc((size_t)w * BAND * sizeof *rows);
    if (rows == NULL) {
        fprintf(stderr, "out of memory\n");
        exit(2);
    }
    for (y = 0; y < ph; y += BAND) {
        int n = ph - y < BAND ? ph - y : BAND;
        size_t i, count = (size_t)w * n;

        t->read_raw(jbi_context_backend(ctx), plane, 0, y, w, n, rows);
        for (i = 0; i < count; ++i) {
            h = (h ^ (rows[i] & 0xffu)) * 0x100000001b3ull;
            h = (h ^ (unsigned)(rows[i] >> 8)) * 0x100000001b3ull;
        }
    }
    free(rows);
    return h;
}

uint16_t *jbt_vram(jb_context *ctx, uint16_t **buf, size_t *cap)
{
    jbt_ops(ctx)->resolve(jbi_context_backend(ctx));
    return jbt_plane_read(ctx, JBI_PLANE_1X, buf, cap, NULL, NULL);
}

uint16_t *jbt_drawn(jb_context *ctx, uint16_t **buf, size_t *cap, int *width, int *height)
{
    jbi_flush(ctx);
    if (jbt_plane_size(ctx, JBI_PLANE_SCALED, width, height))
        return jbt_plane_read(ctx, JBI_PLANE_SCALED, buf, cap, width, height);
    return jbt_plane_read(ctx, JBI_PLANE_1X, buf, cap, width, height);
}

long jbt_unsupported_draws(jb_context *ctx)
{
    jbi_backend *b = jbi_context_backend(ctx);
#ifdef JB_TEST_VK
    jbi_vk *v = jbi_vk_from(b);

    if (v != NULL)
        return jbi_vk_unsupported_draws(v);
#endif
    if (b != NULL && b->destroy == broken_destroy)
        return ((const Broken *)b)->undrawn;
    return 0;
}

/* The undrawn primitives of every context counted (jbt_note_undrawn), and
   whether the exit handler that fails the process for them is in place. */
#ifdef _WIN32
static volatile LONG undrawn_total;
static volatile LONG undrawn_handler;
#else
static atomic_long undrawn_total;
static atomic_flag undrawn_handler = ATOMIC_FLAG_INIT;
#endif

static void fail_if_undrawn(void)
{
#ifdef _WIN32
    long n = (long)InterlockedCompareExchange(&undrawn_total, 0, 0);
#else
    long n = atomic_load(&undrawn_total);
#endif

    if (n == 0)
        return;
    printf("FAIL %s: %ld primitive%s left undrawn (not supported yet): the run fails\n",
           jbt_backend_name(), n, n == 1 ? "" : "s");
    fflush(stdout);
    fflush(stderr);
    _Exit(1);
}

long jbt_note_undrawn(jb_context *ctx)
{
    long n = ctx != NULL ? jbt_unsupported_draws(ctx) : 0;

    if (n == 0)
        return 0;
#ifdef _WIN32
    if (InterlockedExchange(&undrawn_handler, 1) == 0)
        atexit(fail_if_undrawn);
    InterlockedExchangeAdd(&undrawn_total, (LONG)n);
#else
    if (!atomic_flag_test_and_set(&undrawn_handler))
        atexit(fail_if_undrawn);
    atomic_fetch_add(&undrawn_total, n);
#endif
    printf("FAIL %s did not draw %ld primitive%s it does not support yet\n", jbt_backend_name(),
           n, n == 1 ? "" : "s");
    fflush(stdout);
    return n;
}

void jbt_destroy(jb_context *ctx)
{
    if (ctx == NULL)
        return;
    (void)jbt_note_undrawn(ctx);
    jbi_context_destroy(ctx);
}
