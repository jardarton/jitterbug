/*
 * Contexts (context.h): creation, configuration and the calls that only
 * pass through to the backend.
 */
#include "core/context.h"

#include <string.h>

#include "soft/soft.h"

void jbi_config_default(jbi_config *cfg)
{
    memset(cfg, 0, sizeof *cfg);
    cfg->scale = 1;
    cfg->dither = -1;
    cfg->threads = 1;
    cfg->persp_span = JBI_PERSP_SPAN;
    cfg->persp_span_1x = JBI_PERSP_SPAN_1X;
}

jb_context *jbi_context_create(const jbi_config *cfg)
{
    jbi_create_status status;

    return jbi_context_create_status(cfg, &status);
}

jb_context *jbi_context_create_status(const jbi_config *cfg, jbi_create_status *status)
{
    jbi_config defaults;
    jbi_backend_factory factory;
    jb_context *ctx;

    if (cfg == NULL) {
        jbi_config_default(&defaults);
        cfg = &defaults;
    }
    *status = JBI_CREATE_NO_MEMORY;
    ctx = jbi_calloc(&cfg->alloc, 1, sizeof *ctx);
    if (ctx == NULL)
        return NULL;
    ctx->alloc = cfg->alloc;
    /* No fallback: a backend asked for by name that cannot be made fails
       the context, and the caller learns why. A factory that fails without
       a reason is taken to have run out of memory. */
    factory = cfg->backend != NULL ? cfg->backend : jbi_soft_factory;
    ctx->backend = factory(cfg, cfg->backend_user, &ctx->scale, status);
    if (ctx->backend == NULL) {
        if (*status == JBI_CREATE_OK)
            *status = JBI_CREATE_NO_MEMORY;
        jbi_free(&cfg->alloc, ctx);
        return NULL;
    }
    *status = JBI_CREATE_OK;
    ctx->texture_perspective = cfg->texture_perspective != 0;
    ctx->clut_cache = 1;
    jbi_set_precise_source(ctx, cfg->precise);
    return ctx;
}

void jbi_context_destroy(jb_context *ctx)
{
    jbi_allocator alloc;

    if (ctx == NULL)
        return;
    alloc = ctx->alloc;
    ctx->backend->destroy(ctx->backend);
    jbi_free(&alloc, ctx);
}

jbi_backend *jbi_context_backend(jb_context *ctx)
{
    return ctx->backend;
}

void jbi_flush(jb_context *ctx)
{
    ctx->backend->flush(ctx->backend);
}

jbi_checkpoint_result jbi_checkpoint_begin(jb_context *ctx)
{
    jbi_backend *backend = ctx->backend;

    if (ctx->checkpoint_active)
        return JBI_CHECKPOINT_ACTIVE;
    if (backend->checkpoint_begin == NULL || backend->checkpoint_rollback == NULL)
        return JBI_CHECKPOINT_UNSUPPORTED;
    if (!backend->checkpoint_begin(backend))
        return JBI_CHECKPOINT_NO_MEMORY;
    ctx->checkpoint_draw = ctx->draw;
    ctx->checkpoint_active = 1;
    return JBI_CHECKPOINT_OK;
}

void jbi_checkpoint_rollback(jb_context *ctx)
{
    if (!ctx->checkpoint_active)
        return;
    ctx->backend->checkpoint_rollback(ctx->backend);
    ctx->draw = ctx->checkpoint_draw;
    ctx->checkpoint_active = 0;
}

int jbi_configure(jb_context *ctx, int scale, int dither, int threads)
{
    /* refused says why this configure, not an earlier one, kept a scale. */
    ctx->backend->refused = JBI_CREATE_OK;
    if (!ctx->checkpoint_active)
        ctx->scale = ctx->backend->configure(ctx->backend, scale, dither, threads);
    return ctx->scale;
}

int jbi_threads(const jb_context *ctx)
{
    return ctx->backend->threads(ctx->backend);
}

int jbi_set_threads(jb_context *ctx, int threads)
{
    if (ctx->checkpoint_active)
        return 0;
    return ctx->backend->set_threads(ctx->backend, threads);
}

int jbi_scale(const jb_context *ctx)
{
    return ctx->scale;
}

void jbi_set_exact_1x(jb_context *ctx, int exact)
{
    if (!ctx->checkpoint_active)
        ctx->backend->set_exact_1x(ctx->backend, exact);
}

void jbi_set_clut_cache(jb_context *ctx, int on)
{
    if (ctx->checkpoint_active)
        return;
    ctx->backend->set_clut_cache(ctx->backend, on != 0);
    ctx->clut_cache = on != 0;
}

int jbi_clut_cache(const jb_context *ctx)
{
    return ctx->clut_cache;
}

void jbi_clear_cache(jb_context *ctx)
{
    ctx->backend->clear_cache(ctx->backend);
}

void jbi_set_texture_mapping(jb_context *ctx, int perspective)
{
    if (ctx->checkpoint_active)
        return;
    ctx->backend->flush(ctx->backend);
    ctx->texture_perspective = perspective != 0;
}

int jbi_texture_mapping(const jb_context *ctx)
{
    return ctx->texture_perspective;
}

void jbi_set_precise_source(jb_context *ctx, const jbi_precise_source *src)
{
    if (ctx->checkpoint_active)
        return;
    ctx->has_precise = src != NULL;
    if (src != NULL)
        ctx->precise = *src;
    else
        memset(&ctx->precise, 0, sizeof ctx->precise);
}

int jbi_set_depth(jb_context *ctx, int width)
{
    int status;

    if (width < 0 || width > JBI_VRAM_W || ctx->checkpoint_active)
        return JBI_CREATE_UNSUPPORTED;
    if (width == ctx->depth_width)
        return JBI_CREATE_OK;
    if (ctx->backend->depth == NULL)
        return width == 0 ? JBI_CREATE_OK : JBI_CREATE_UNSUPPORTED;
    status = ctx->backend->depth(ctx->backend, width);
    if (status == JBI_CREATE_OK)
        ctx->depth_width = width;
    return status;
}

int jbi_reset_depth(jb_context *ctx)
{
    if (ctx->depth_width <= 0)
        return JBI_CREATE_OK;
    if (ctx->checkpoint_active || ctx->backend->depth == NULL)
        return JBI_CREATE_UNSUPPORTED;
    return ctx->backend->depth(ctx->backend, ctx->depth_width);
}

int jbi_depth_width(const jb_context *ctx)
{
    return ctx->depth_width;
}

void jbi_depth_scanout(jb_context *ctx, int x, int y, int w, int h, uint32_t *dst)
{
    size_t i, n = (size_t)w * ctx->scale * (size_t)h * ctx->scale;

    if (ctx->depth_width > 0 && ctx->backend->depth_scanout != NULL) {
        ctx->backend->depth_scanout(ctx->backend, x, y, w, h, dst);
        return;
    }
    for (i = 0; i < n; ++i)
        dst[i] = 0x7f800000u;
}

void jbi_set_zclass(jb_context *ctx, int zclass, int zexp, int zrect)
{
    ctx->zclass = zclass;
    ctx->zexp = zexp;
    ctx->zrect = zrect;
}

/* Up to 1024N 15-bit pixels or 682N 24-bit pixels per row, 512N rows. */
size_t jbi_scanout_bytes(const jb_context *ctx)
{
    size_t n = (size_t)ctx->scale;

    return (size_t)JBI_VRAM_H * JBI_VRAM_W * 2 * n * n;
}

int jbi_scanout(jb_context *ctx, int x, int y, int w, int h, int rgb24, int enabled,
                void *pixels, int *width, int *height, int *stride)
{
    return ctx->backend->scanout(ctx->backend, x, y, w, h, rgb24, enabled, pixels, width, height,
                                 stride);
}

int jbi_scanout_rgba(jb_context *ctx, int x, int y, int w, int h, int rgb24, jbi_widen_fn widen,
                     void *user, unsigned opaque, uint8_t *rgba, int *width, int *height)
{
    return ctx->backend->scanout_rgba != NULL &&
           ctx->backend->scanout_rgba(ctx->backend, x, y, w, h, rgb24, widen, user, opaque, rgba,
                                      width, height);
}
