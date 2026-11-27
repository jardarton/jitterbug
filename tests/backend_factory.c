/*
 * backend_factory: a context's backend comes from the configuration's
 * factory (src/core/config.h, jbi_config.backend), the software one by
 * default, and a backend that cannot be made is never replaced:
 *   - the factory is called once, with the configuration and its user
 *     data, and the context draws with what it returns;
 *   - a factory that fails gives no context, and the reason it gives
 *     comes back from jbi_context_create_status (unsupported, or out of
 *     memory; out of memory when it gives none), with nothing left
 *     allocated;
 *   - jb_create's internal form (src/api/api.h, jbi_api_create) maps them
 *     to JB_ERROR_UNSUPPORTED and JB_ERROR_OUT_OF_MEMORY, and logs why: a
 *     scale the backend reports unsupported stays unsupported, and only a
 *     fallback to a lower scale (the software backend without memory) is
 *     out of memory.
 * It is built from the library's sources, as api_records is, to reach
 * jbi_api_create.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "api/api.h"
#include "core/context.h"
#include "soft/soft.h"

static int failures, checks;

static void check(const char *what, long long got, long long want)
{
    ++checks;
    if (got != want) {
        ++failures;
        printf("FAIL %s: got %lld, want %lld\n", what, got, want);
    }
}

/* What the factories saw, and what they are to do. */
typedef struct {
    int calls;
    int scale_asked;
    int fail; /* 0: make a software backend; else fail with this status */
    int live; /* allocations not freed */
} Probe;

static void *count_alloc(void *user, size_t size)
{
    void *p = malloc(size);

    ((Probe *)user)->live += p != NULL;
    return p;
}

static void count_free(void *user, void *p)
{
    ((Probe *)user)->live -= p != NULL;
    free(p);
}

static jbi_backend *probe_factory(const jbi_config *cfg, void *user, int *scale,
                                  jbi_create_status *status)
{
    Probe *p = user;

    ++p->calls;
    p->scale_asked = cfg->scale;
    if (p->fail != 0) {
        *status = (jbi_create_status)p->fail;
        return NULL;
    }
    return jbi_soft_factory(cfg, NULL, scale, status);
}

/* A backend that draws only at 1x: unsupported above it, as a backend
   without a scaled pass says. */
static jbi_backend *only_1x_factory(const jbi_config *cfg, void *user, int *scale,
                                    jbi_create_status *status)
{
    (void)user;
    if (cfg->scale > 1) {
        *status = JBI_CREATE_UNSUPPORTED;
        return NULL;
    }
    return jbi_soft_factory(cfg, NULL, scale, status);
}

/* A backend that falls back to 1x for any scale, as the software one does
   without memory for the scaled VRAM. */
static jbi_backend *fallback_factory(const jbi_config *cfg, void *user, int *scale,
                                     jbi_create_status *status)
{
    jbi_config one = *cfg;

    (void)user;
    one.scale = 1;
    return jbi_soft_factory(&one, NULL, scale, status);
}

/* A factory that fails and says nothing. */
static jbi_backend *silent_factory(const jbi_config *cfg, void *user, int *scale,
                                   jbi_create_status *status)
{
    (void)cfg, (void)scale, (void)status;
    ++((Probe *)user)->calls;
    return NULL;
}

static char logged[256];

static void log_fn(void *user, const char *msg)
{
    (void)user;
    snprintf(logged, sizeof logged, "%s", msg);
}

static void internal(void)
{
    Probe probe;
    jbi_config cfg;
    jbi_create_status status = JBI_CREATE_OK;
    jb_context *ctx;
    uint16_t px = 0;

    /* The default is the software backend. */
    ctx = jbi_context_create_status(NULL, &status);
    check("default: context", ctx != NULL, 1);
    check("default: status", status, JBI_CREATE_OK);
    check("default: software backend", jbi_soft_from(jbi_context_backend(ctx)) != NULL, 1);
    jbi_context_destroy(ctx);

    /* A factory that works: called once, with the configuration. */
    memset(&probe, 0, sizeof probe);
    jbi_config_default(&cfg);
    cfg.scale = 2;
    cfg.backend = probe_factory;
    cfg.backend_user = &probe;
    cfg.alloc.alloc = count_alloc;
    cfg.alloc.free = count_free;
    cfg.alloc.user = &probe;
    ctx = jbi_context_create_status(&cfg, &status);
    check("factory: context", ctx != NULL, 1);
    check("factory: status", status, JBI_CREATE_OK);
    check("factory: calls", probe.calls, 1);
    check("factory: scale asked", probe.scale_asked, 2);
    check("factory: scale in effect", jbi_scale(ctx), 2);
    jbi_fill(ctx, 16, 16, 16, 16, 0x0000ffu);
    jbi_store(ctx, 20, 20, 1, 1, &px);
    check("factory: draws", px, 0x001f);
    jbi_context_destroy(ctx);
    check("factory: memory freed", probe.live, 0);

    /* Failures: no context, the reason given back, nothing left. */
    probe.calls = 0;
    probe.fail = JBI_CREATE_UNSUPPORTED;
    status = JBI_CREATE_OK;
    ctx = jbi_context_create_status(&cfg, &status);
    check("unsupported: no context", ctx == NULL, 1);
    check("unsupported: status", status, JBI_CREATE_UNSUPPORTED);
    check("unsupported: no fallback (one call)", probe.calls, 1);
    check("unsupported: memory freed", probe.live, 0);

    probe.calls = 0;
    probe.fail = JBI_CREATE_NO_MEMORY;
    ctx = jbi_context_create_status(&cfg, &status);
    check("no memory: no context", ctx == NULL, 1);
    check("no memory: status", status, JBI_CREATE_NO_MEMORY);
    check("no memory: one call", probe.calls, 1);

    probe.calls = 0;
    cfg.backend = silent_factory;
    status = JBI_CREATE_OK;
    ctx = jbi_context_create_status(&cfg, &status);
    check("silent failure: no context", ctx == NULL, 1);
    check("silent failure: taken as no memory", status, JBI_CREATE_NO_MEMORY);
    check("silent failure: memory freed", probe.live, 0);
    check("silent failure: jbi_context_create", jbi_context_create(&cfg) == NULL, 1);
}

static void api(void)
{
    Probe probe;
    jb_config c;
    jb_result r = JB_OK;
    jb_context *jb;

    memset(&probe, 0, sizeof probe);
    memset(&c, 0, sizeof c);
    c.log = log_fn;

    jb = jbi_api_create(&c, probe_factory, &probe, &r);
    check("api: context", jb != NULL, 1);
    check("api: result", r, JB_OK);
    check("api: factory called", probe.calls, 1);
    jb_destroy(jb);

    probe.fail = JBI_CREATE_UNSUPPORTED;
    logged[0] = '\0';
    jb = jbi_api_create(&c, probe_factory, &probe, &r);
    check("api unsupported: no context", jb == NULL, 1);
    check("api unsupported: JB_ERROR_UNSUPPORTED", r, JB_ERROR_UNSUPPORTED);
    check("api unsupported: logged", strstr(logged, "cannot run") != NULL, 1);

    probe.fail = JBI_CREATE_NO_MEMORY;
    logged[0] = '\0';
    jb = jbi_api_create(&c, probe_factory, &probe, &r);
    check("api no memory: no context", jb == NULL, 1);
    check("api no memory: JB_ERROR_OUT_OF_MEMORY", r, JB_ERROR_OUT_OF_MEMORY);
    check("api no memory: logged", strstr(logged, "no memory") != NULL, 1);

    /* A scale the backend does not draw: unsupported, not out of memory;
       at 1x the same backend works. */
    c.scale = 2;
    logged[0] = '\0';
    jb = jbi_api_create(&c, only_1x_factory, NULL, &r);
    check("api unsupported scale: no context", jb == NULL, 1);
    check("api unsupported scale: JB_ERROR_UNSUPPORTED", r, JB_ERROR_UNSUPPORTED);
    check("api unsupported scale: logged with the scale", strstr(logged, "at 2x") != NULL, 1);
    c.scale = 1;
    jb = jbi_api_create(&c, only_1x_factory, NULL, &r);
    check("api only 1x at 1x: context", jb != NULL, 1);
    jb_destroy(jb);

    /* A fallback to a lower scale is out of memory, as with soft. */
    c.scale = 3;
    logged[0] = '\0';
    jb = jbi_api_create(&c, fallback_factory, NULL, &r);
    check("api fallback: no context", jb == NULL, 1);
    check("api fallback: JB_ERROR_OUT_OF_MEMORY", r, JB_ERROR_OUT_OF_MEMORY);
    check("api fallback: logged", strstr(logged, "no memory for the 3x") != NULL, 1);
    c.scale = 0;

    /* jb_create is the software backend, as before. */
    jb = jb_create(NULL, &r);
    check("jb_create: context", jb != NULL, 1);
    check("jb_create: software backend", jbi_soft_from(jbi_context_backend(jb)) != NULL, 1);
    jb_destroy(jb);
}

int main(void)
{
    internal();
    api();
    printf("backend_factory: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
