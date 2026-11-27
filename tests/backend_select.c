/*
 * The backend a test runs on (backend_select.h), and the deliberately
 * broken software backend that proves a test notices a wrong one.
 */
#include "backend_select.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "soft/soft.h"

#ifdef JB_TEST_VK
#include "vk/vk.h" /* jbi_vk_factory */
#endif

/* ------------------------------------------------------------------------ */
/* soft-broken-copy: the software backend behind a forwarding backend whose
   copy, once done, changes the low red bit of its first destination pixel
   (in both planes, as a 1 x 1 load would). Every other operation is the
   software backend's. */

typedef struct {
    jbi_backend base; /* first: the interface */
    jbi_backend_test test;
    jbi_backend *soft;
    jbi_allocator alloc;
} Broken;

static jbi_backend *inner(jbi_backend *b)
{
    return ((Broken *)b)->soft;
}

static jbi_backend *inner_c(const jbi_backend *b)
{
    return ((const Broken *)b)->soft;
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
    inner(b)->submit(inner(b), p);
}

static void broken_fill(jbi_backend *b, int x, int y, int w, int h, uint16_t color)
{
    inner(b)->fill(inner(b), x, y, w, h, color);
}

static void broken_load(jbi_backend *b, int x, int y, int w, int h, const uint16_t *src,
                        jbi_mask mask)
{
    inner(b)->load(inner(b), x, y, w, h, src, mask);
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
    s->store(s, dx, dy, 1, 1, &pixel);
    pixel ^= 1;
    s->load(s, dx, dy, 1, 1, &pixel, none);
}

static void broken_flush(jbi_backend *b)
{
    inner(b)->flush(inner(b));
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
    inner(b)->test->read_raw(inner(b), plane, x, y, w, h, dst);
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

static jbi_backend *broken_factory(const jbi_config *cfg, void *user, int *scale,
                                   jbi_create_status *status)
{
    Broken *k = jbi_calloc(&cfg->alloc, 1, sizeof *k);

    (void)user;
    *status = JBI_CREATE_NO_MEMORY;
    if (k == NULL)
        return NULL;
    k->soft = jbi_soft_factory(cfg, NULL, scale, status);
    if (k->soft == NULL) {
        jbi_free(&cfg->alloc, k);
        return NULL;
    }
    k->alloc = cfg->alloc;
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
        *factory = broken_factory;
        return 0;
    }
    if (strcmp(name, "vk") == 0) {
#ifdef JB_TEST_VK
        *factory = jbi_vk_factory;
        return 0;
#else
        *why = "this build has no Vulkan backend (jitterbug_vk), so the test cannot run on it";
        return -1;
#endif
    }
    *why = "unknown backend; the backends are soft, vk and soft-broken-copy";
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
#ifdef JB_TEST_VK
    jbi_vk *v = jbi_vk_from(jbi_context_backend(ctx));

    if (v != NULL)
        return jbi_vk_unsupported_draws(v);
#else
    (void)ctx;
#endif
    return 0;
}
