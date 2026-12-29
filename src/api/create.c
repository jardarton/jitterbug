/* jb_create, jb_destroy, results and error strings (include/jitterbug.h). */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "api/api.h"
#include "api/texture.h"
#include "core/alloc.h"
#include "core/config.h"
#include "core/printf.h"

enum { MAX_THREADS = 64 };

/* One constant string and offsets into it, rather than a table of
   pointers, which a position-independent library would have to relocate
   (writable data). */
static const char result_text[] = "ok\0invalid argument\0out of memory\0unsupported\0"
                                  "device lost\0unknown result";
static const unsigned char result_at[] = {0, 3, 20, 34, 46, 58};

const char *JB_CALL jb_result_string(jb_result result)
{
    unsigned k = (unsigned)result;

    return result_text + result_at[k < 5 ? k : 5];
}

const char *JB_CALL jb_error_string(const jb_context *jb)
{
    if (jb == NULL)
        return "no context";
    return jb->api->error;
}

/* The failure whose detail a->error holds: latched if nothing is, and
   logged. */
static jb_result latch(jb_context *jb, jb_result r)
{
    struct jbi_api *a = jb->api;

    if (a->sticky == JB_OK && r != JB_OK) {
        a->sticky = r;
        memcpy(a->sticky_detail, a->error, sizeof a->sticky_detail);
    }
    if (a->log != NULL)
        a->log(a->log_user, a->error);
    return r;
}

jb_result jbi_api_fail(jb_context *jb, jb_result r, const char *fmt, ...)
{
    struct jbi_api *a = jb->api;
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(a->error, sizeof a->error, fmt, ap);
    va_end(ap);
    /* A failed call, for the frame's statistics. */
    jbi_stats_refused(jb, r);
    return latch(jb, r);
}

/* A device that has failed (jbi_backend.lost) is latched as a failure
   whenever the sticky error is taken with nothing else latched, so that
   jb_check and jb_end_frame keep saying it; logged the first time. It is
   no call's failure: the frame's statistics do not count it (their
   device_lost says it). */
static void latch_lost(jb_context *jb)
{
    struct jbi_api *a = jb->api;
    static const char detail[] = "the backend's device failed (lost, or out of memory in a "
                                 "submission): nothing more is drawn";

    if (!jbi_context_backend(jb)->lost || a->sticky != JB_OK)
        return;
    if (!a->lost_said) {
        a->lost_said = 1;
        memcpy(a->error, detail, sizeof detail);
        (void)latch(jb, JB_ERROR_DEVICE_LOST);
        return;
    }
    a->sticky = JB_ERROR_DEVICE_LOST;
    memcpy(a->sticky_detail, detail, sizeof detail);
}

jb_result jbi_api_take_error(jb_context *jb, const char **detail)
{
    struct jbi_api *a = jb->api;
    jb_result r;

    latch_lost(jb);
    r = a->sticky;

    if (detail != NULL)
        *detail = r != JB_OK ? a->sticky_detail : "";
    a->sticky = JB_OK;
    return r;
}

jb_result JB_CALL jb_check(jb_context *jb, const char **detail)
{
    if (jb == NULL) {
        if (detail != NULL)
            *detail = "no context";
        return JB_ERROR_INVALID_ARGUMENT;
    }
    return jbi_api_take_error(jb, detail);
}

/* A failure before there is a context: to the log only. */
static jb_context *create_failed(const jb_config *c, jb_result *result, jb_result r,
                                 const char *fmt, ...)
    JBI_PRINTF(4, 5)
    ;

static jb_context *create_failed(const jb_config *c, jb_result *result, jb_result r,
                                 const char *fmt, ...)
{
    char msg[200];
    va_list ap;

    if (result != NULL)
        *result = r;
    if (c->log != NULL) {
        va_start(ap, fmt);
        vsnprintf(msg, sizeof msg, fmt, ap);
        va_end(ap);
        c->log(c->log_user, msg);
    }
    return NULL;
}

/* A message to the log before there is a context (a fallback). */
static void create_log(const jb_config *c, const char *fmt, ...) JBI_PRINTF(2, 3);

static void create_log(const jb_config *c, const char *fmt, ...)
{
    char msg[200];
    va_list ap;

    if (c->log == NULL)
        return;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    c->log(c->log_user, msg);
}

static jb_context *api_create_impl(const jb_config *config, const void *backend_options,
                                   jbi_backend_factory factory, void *user, jb_result *result);

jb_context *JB_CALL jb_create(const jb_config *config, jb_result *result)
{
    return api_create_impl(config, NULL, NULL, NULL, result);
}

jb_context *JB_CALL jb_create_ex(const jb_config *config, const void *backend_options,
                                 jb_result *result)
{
    return api_create_impl(config, backend_options, NULL, NULL, result);
}

/* ------------------------------------------------------------------------ */
/* Backends: jb_config.backend, a backend library's entry point, as the
   context's factory (core/config.h, jb_backend_request). */

_Static_assert((int)JB_BACKEND_SOFTWARE == (int)JBI_BACKEND_SOFTWARE &&
                   (int)JB_BACKEND_VULKAN == (int)JBI_BACKEND_VULKAN,
               "jb_backend's numbers are jbi_backend.kind's");

typedef struct {
    jb_backend_fn entry;
    const void *options;
    jb_backend_request req;
} entry_call;

static jbi_backend *entry_factory(const jbi_config *cfg, void *user, int *scale,
                                  jbi_create_status *status)
{
    entry_call *e = user;
    jb_backend_request *req = &e->req;

    req->version = JB_VERSION;
    req->backend_version = 0;
    /* Offer the optional tail. A silent entry still gives unsupported. */
    req->status = -(int)sizeof *req;
    req->frame_view = NULL;
    req->config = cfg;
    req->backend_options = e->options;
    req->backend = NULL;
    req->scale = cfg->scale;
    e->entry(req);
    if (req->backend == NULL) {
        *status = req->status == JBI_CREATE_NO_MEMORY ? JBI_CREATE_NO_MEMORY
                                                       : JBI_CREATE_UNSUPPORTED;
        return NULL;
    }
    *scale = req->scale;
    *status = JBI_CREATE_OK;
    return req->backend;
}

int JB_CALL jb_backend(const jb_context *jb)
{
    return jb != NULL ? jb->api->backend_kind : -1;
}

const char *JB_CALL jb_backend_name(const jb_context *jb)
{
    return jb != NULL ? jb->api->backend_name : "no context";
}

jb_context *jbi_api_create(const jb_config *config, jbi_backend_factory factory, void *user,
                           jb_result *result)
{
    return api_create_impl(config, NULL, factory, user, result);
}

static jb_context *api_create_impl(const jb_config *config, const void *backend_options,
                                   jbi_backend_factory factory, void *user, jb_result *result)
{
    jb_config c;
    jbi_config ic;
    jbi_create_status status;
    jb_context *jb;
    struct jbi_api *a;
    const jbi_backend *b;
    entry_call entry;
    int scale;

    memset(&entry, 0, sizeof entry);
    if (config != NULL)
        c = *config;
    else
        memset(&c, 0, sizeof c);
    if (c.scale < 0)
        return create_failed(&c, result, JB_ERROR_INVALID_ARGUMENT,
                             "jb_create: scale %d is negative", c.scale);
    if (c.scale > JBI_MAX_SCALE)
        return create_failed(&c, result, JB_ERROR_UNSUPPORTED,
                             "jb_create: scale %d: jitterbug draws at 1x to %dx",
                             c.scale, JBI_MAX_SCALE);
    if (c.width < 0 || c.width > JBI_VRAM_W || c.height < 0 || c.height > JBI_VRAM_H)
        return create_failed(&c, result, JB_ERROR_INVALID_ARGUMENT,
                             "jb_create: display size %d x %d is outside 0..%d x 0..%d", c.width,
                             c.height, JBI_VRAM_W, JBI_VRAM_H);
    if (c.threads < 0 || c.threads > MAX_THREADS)
        return create_failed(&c, result, JB_ERROR_INVALID_ARGUMENT,
                             "jb_create: threads %d is outside 0..%d", c.threads, MAX_THREADS);
    if ((c.alloc == NULL) != (c.free == NULL))
        return create_failed(&c, result, JB_ERROR_INVALID_ARGUMENT,
                             "jb_create: alloc and free must both be set or both be NULL");
    if (c.max_primitives < 0 || c.max_primitives > JB_LIMIT_MAX_PRIMITIVES)
        return create_failed(&c, result, JB_ERROR_INVALID_ARGUMENT,
                             "jb_create: max_primitives %d is outside 0..%d", c.max_primitives,
                             JB_LIMIT_MAX_PRIMITIVES);
    if (c.ot_size < 0 || c.ot_size > JB_LIMIT_OT_SIZE)
        return create_failed(&c, result, JB_ERROR_INVALID_ARGUMENT,
                             "jb_create: ot_size %d is outside 0..%d", c.ot_size,
                             JB_LIMIT_OT_SIZE);
    if (c.geometry != JB_GEOMETRY_GTE && c.geometry != JB_GEOMETRY_FLOAT)
        return create_failed(&c, result, JB_ERROR_INVALID_ARGUMENT,
                             "jb_create: geometry %d is neither JB_GEOMETRY_GTE (0) nor "
                             "JB_GEOMETRY_FLOAT (1)",
                             c.geometry);
    if (c.frame_alpha != JB_FRAME_ALPHA_OPAQUE && c.frame_alpha != JB_FRAME_ALPHA_MASK)
        return create_failed(&c, result, JB_ERROR_INVALID_ARGUMENT,
                             "jb_create: frame_alpha %d is neither JB_FRAME_ALPHA_OPAQUE (0) "
                             "nor JB_FRAME_ALPHA_MASK (1)",
                             c.frame_alpha);
    if (c.subdivision != 0 && !jbi_scene_subdivision_valid(c.subdivision))
        return create_failed(&c, result, JB_ERROR_INVALID_ARGUMENT,
                             "jb_create: subdivision %d is not 0 (off) or %d..%d pixels",
                             c.subdivision, JBI_SUBDIVISION_MIN, JBI_SUBDIVISION_MAX);
    scale = c.scale > 1 ? c.scale : 1;

    jbi_config_default(&ic);
    ic.scale = scale;
    ic.threads = c.threads;
    ic.exact_1x = 1; /* 1x stays the console's at every scale */
    ic.log = c.log;
    ic.log_user = c.log_user;
    ic.alloc.alloc = c.alloc;
    ic.alloc.free = c.free;
    ic.alloc.user = c.alloc_user;
    ic.backend = factory;
    ic.backend_user = user;
    ic.backend_device = c.backend_device; /* read by the backend in jb_create alone */
    if (factory == NULL && c.backend != NULL) {
        entry.entry = c.backend;
        entry.options = backend_options;
        ic.backend = entry_factory;
        ic.backend_user = &entry;
    }
    jb = jbi_context_create_status(&ic, &status);
    if (jb == NULL && status == JBI_CREATE_UNSUPPORTED && ic.backend == entry_factory &&
        entry.req.backend_version != 0 && entry.req.backend_version != JB_VERSION)
        create_log(&c,
                   "jb_create: the backend library is jitterbug %u.%u.%u's, not %s's: a backend "
                   "library (jb_config.backend) must be of this release",
                   entry.req.backend_version >> 16, entry.req.backend_version >> 8 & 0xffu,
                   entry.req.backend_version & 0xffu, jb_version_string());
    /* An unsupported backend gives way to the software one only when the
       configuration asks; running out of memory never does. */
    if (jb == NULL && status == JBI_CREATE_UNSUPPORTED && ic.backend != NULL &&
        c.backend_fallback) {
        create_log(&c, "jb_create: the backend cannot run on this system at %dx; drawing with "
                       "the software backend instead (jb_config.backend_fallback)",
                   scale);
        ic.backend = NULL;
        ic.backend_user = NULL;
        jb = jbi_context_create_status(&ic, &status);
    }
    /* The factory's reason, as it gave it: unsupported is never taken for
       a lack of memory (core/config.h, jbi_backend_factory). */
    if (jb == NULL && status == JBI_CREATE_UNSUPPORTED)
        return create_failed(&c, result, JB_ERROR_UNSUPPORTED,
                             "jb_create: the backend cannot run on this system at %dx", scale);
    if (jb == NULL)
        return create_failed(&c, result, JB_ERROR_OUT_OF_MEMORY,
                             "jb_create: no memory for the context and its VRAM");
    if (jbi_scale(jb) != scale) {
        /* The backend fell back to a lower scale rather than fail, which
           is how the software backend runs out of memory for the scaled
           VRAM. */
        jbi_context_destroy(jb);
        return create_failed(&c, result, JB_ERROR_OUT_OF_MEMORY,
                             "jb_create: no memory for the %dx scaled VRAM", scale);
    }
    a = jbi_calloc(&jb->alloc, 1, sizeof *a);
    if (a != NULL)
        a->rd_pix = jbi_calloc(&jb->alloc, (size_t)JBI_VRAM_W * JBI_VRAM_H, sizeof(uint16_t));
    if (a == NULL || a->rd_pix == NULL) {
        jbi_free(&jb->alloc, a);
        jbi_context_destroy(jb);
        return create_failed(&c, result, JB_ERROR_OUT_OF_MEMORY,
                             "jb_create: no memory for the read buffer");
    }
    a->precise = jbi_calloc(&jb->alloc, 1, jbi_precise_size());
    if (a->precise == NULL) {
        jbi_free(&jb->alloc, a->rd_pix);
        jbi_free(&jb->alloc, a);
        jbi_context_destroy(jb);
        return create_failed(&c, result, JB_ERROR_OUT_OF_MEMORY,
                             "jb_create: no memory for the GTE's vertex table");
    }
    jb->api = a;
    b = jbi_context_backend(jb);
    a->backend_kind = b->kind;
    if (ic.backend == entry_factory)
        a->frame_view = entry.req.frame_view;
    if (b->kind == JBI_BACKEND_VULKAN)
        snprintf(a->backend_name, sizeof a->backend_name, "Vulkan: %s",
                 b->device != NULL ? b->device : "");
    else
        snprintf(a->backend_name, sizeof a->backend_name, "software");
    a->cfg_w = c.width > 0 ? c.width : 320;
    a->cfg_h = c.height > 0 ? c.height : 240;
    a->textures = jbi_textures_create(jb);
    if (a->textures == NULL) {
        jbi_free(&jb->alloc, a->precise);
        jbi_free(&jb->alloc, a->rd_pix);
        jbi_free(&jb->alloc, a);
        jb->api = NULL;
        jbi_context_destroy(jb);
        return create_failed(&c, result, JB_ERROR_OUT_OF_MEMORY,
                             "jb_create: no memory for the table of textures");
    }
    jbi_precise_init(a->precise);
    jbi_gte_init(&a->gte);
    jbi_scene_init(&a->scene);
    jbi_gte_set_precise(&a->gte, a->precise);
    a->precise_vertices = c.precise_vertices != 0;
    a->perspective_correct = c.perspective_correct != 0;
    a->frame_alpha = c.frame_alpha;
    a->threads = c.threads;
    a->exact_1x = 1;
    a->log = c.log;
    a->log_user = c.log_user;
    a->cfg_w = c.width > 0 ? c.width : 320;
    a->cfg_h = c.height > 0 ? c.height : 240;
    jb->api = a;
    jbi_frame_init(jb, &c); /* may make cfg_w the 16:9 width */
    jbi_stats_init(jb);
    jbi_textures_mark_buffers(jb, a->buffer, a->nbuffers); /* the frame's, exactly */
    jbi_api_reset(jb);
    jbi_api_apply_options(jb);
    if (result != NULL)
        *result = JB_OK;
    return jb;
}

void JB_CALL jb_destroy(jb_context *jb)
{
    if (jb == NULL)
        return;
    jbi_api_pool_free(jb);
    jbi_draw3d_free(jb);
    jbi_meshes_destroy(jb);
    jbi_textures_destroy(jb);
    jbi_frame_free(jb);
    jbi_free(&jb->alloc, jb->api->frame);
    jbi_free(&jb->alloc, jb->api->zframe);
    jbi_debug_free(jb);
    jbi_inflight_free(jb);
    jbi_free(&jb->alloc, jb->api->rd_pix);
    jbi_free(&jb->alloc, jb->api->precise);
    jbi_free(&jb->alloc, jb->api);
    jb->api = NULL;
    jbi_context_destroy(jb);
}

/* ------------------------------------------------------------------------ */
/* The scale at run time: jbi_configure, which keeps the 1x VRAM and makes
   the scaled one again from it, or changes nothing if it can't. The dither
   setting is jb_create's, the default (-1). The threads: jbi_set_threads,
   which touches no pixel. */

enum { DITHER_DEFAULT = -1 };

jb_result JB_CALL jb_set_scale(jb_context *jb, int scale)
{
    int old, want;

    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    if (scale < 0)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "jb_set_scale: scale %d is negative",
                            scale);
    if (scale > JBI_MAX_SCALE)
        return jbi_api_fail(jb, JB_ERROR_UNSUPPORTED,
                            "jb_set_scale: scale %d: jitterbug draws at 1x to %dx",
                            scale, JBI_MAX_SCALE);
    want = scale > 1 ? scale : 1;
    old = jbi_scale(jb);
    /* A failed device first, the scale it has too (jitterbug.h). */
    if (jbi_context_backend(jb)->lost)
        return jbi_api_fail(jb, JB_ERROR_DEVICE_LOST,
                            "jb_set_scale: the backend's device failed; at %dx", old);
    if (want == old)
        return JB_OK;
    /* With the threads there are (jbi_threads), not those once asked for:
       a change of scale starts none. A device that failed while changing
       (a submission made the scaled plane, and failed) is that failure,
       whatever scale it has now. */
    if (jbi_configure(jb, want, DITHER_DEFAULT, jbi_threads(jb)) == want &&
        !jbi_context_backend(jb)->lost)
        return JB_OK;
    /* Why the backend kept its scale (core/backend.h). */
    if (jbi_context_backend(jb)->lost)
        return jbi_api_fail(jb, JB_ERROR_DEVICE_LOST,
                            "jb_set_scale: the backend's device failed; at %dx", jbi_scale(jb));
    if (jbi_context_backend(jb)->refused == JBI_CREATE_UNSUPPORTED)
        return jbi_api_fail(jb, JB_ERROR_UNSUPPORTED,
                            "jb_set_scale: the device cannot hold the %dx scaled VRAM%s (the log "
                            "says why); still drawing at %dx",
                            want, jbi_depth_width(jb) > 0 ? " or depth plane" : "", old);
    return jbi_api_fail(jb, JB_ERROR_OUT_OF_MEMORY,
                        "jb_set_scale: no memory for the %dx scaled VRAM%s; still drawing at %dx",
                        want, jbi_depth_width(jb) > 0 ? " and depth plane" : "", old);
}

jb_result JB_CALL jb_set_threads(jb_context *jb, int threads)
{
    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    if (threads < 0 || threads > MAX_THREADS)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                            "jb_set_threads: threads %d is outside 0..%d", threads, MAX_THREADS);
    if (threads == jb->api->threads)
        return JB_OK;
    /* Fewer threads than asked for is logged by the backend, not an error;
       only a primitive queue it cannot get is (src/soft/soft.c). */
    if (jbi_set_threads(jb, threads) != 0) {
        jb->api->threads = threads;
        return JB_OK;
    }
    return jbi_api_fail(jb, JB_ERROR_OUT_OF_MEMORY,
                        "jb_set_threads: no memory for the primitive queue for %d threads",
                        threads);
}

jb_result JB_CALL jb_set_exact_1x(jb_context *jb, int on)
{
    int exact;

    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    exact = on != 0;
    if (exact == jb->api->exact_1x)
        return JB_OK;
    jbi_set_exact_1x(jb, exact);
    jb->api->exact_1x = exact;
    return JB_OK;
}
