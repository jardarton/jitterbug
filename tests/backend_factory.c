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
 *     out of memory;
 *   - the public API's jb_config.backend, a backend library's entry point
 *     (include/jitterbug.h, jb_backend_fn; the request, core/config.h),
 *     with entry points of the test's own standing in for jb_vulkan: it
 *     is called once with the context's configuration and this release's
 *     version, its answers become jb_create's results (none at all is
 *     unsupported; another release's refusal is logged as such), a
 *     configuration jb_create refuses never reaches it, and
 *     jb_config.backend_fallback gives the software backend for
 *     unsupported alone, never for out of memory nor for a scale given
 *     up; jb_backend and jb_backend_name say which backend a context got.
 * And jb_set_debug_ids on a backend whose device fails during the change
 * of its depth plane, after making or dropping it: switched, and saying
 * so; and the frame's statistics on a failed device (jb_frame_stats). It
 * is built from the library's sources, as api_records is, to reach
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

/* Every message since it was last emptied, one a line. */
static char logged[2048];

static void log_fn(void *user, const char *msg)
{
    size_t n = strlen(logged);

    (void)user;
    snprintf(logged + n, sizeof logged - n, "%s\n", msg);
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

/* ------------------------------------------------------------------------ */
/* jb_config.backend: entry points of the test's own. */

/* What the entry points saw, and what they are to do. */
static struct {
    int calls;
    unsigned version;
    int scale, threads;
    int answer;        /* 0: a backend (below); else this status */
    unsigned release;  /* backend_version to give; 0: JB_VERSION */
    int only_1x;       /* unsupported above 1x */
    int give_up_scale; /* a backend at 1x whatever the scale */
    int vulkan;        /* the backend says it is a Vulkan one */
} ent;

static void entry_point(jb_backend_request *req)
{
    jbi_create_status st = JBI_CREATE_OK;
    jbi_config one;

    ++ent.calls;
    ent.version = req->version;
    ent.scale = req->config->scale;
    ent.threads = req->config->threads;
    req->backend_version = ent.release != 0 ? ent.release : JB_VERSION;
    if (ent.answer != 0 || (ent.only_1x && req->config->scale > 1)) {
        req->status = ent.answer != 0 ? ent.answer : JBI_CREATE_UNSUPPORTED;
        return;
    }
    one = *req->config;
    if (ent.give_up_scale)
        one.scale = 1;
    req->backend = jbi_soft_factory(&one, NULL, &req->scale, &st);
    req->status = st;
    if (req->backend != NULL && ent.vulkan) {
        req->backend->kind = JBI_BACKEND_VULKAN;
        req->backend->device = "Phantom GPU 9000";
    }
}

/* Says nothing at all. */
static void mute_entry_point(jb_backend_request *req)
{
    (void)req;
    ++ent.calls;
}

static void entry_reset(void)
{
    memset(&ent, 0, sizeof ent);
    logged[0] = '\0';
}

static void entry(void)
{
    Probe probe;
    jb_config c;
    jb_result r = JB_OK;
    jb_context *jb;
    uint16_t px = 0;

    memset(&probe, 0, sizeof probe);
    memset(&c, 0, sizeof c);
    c.log = log_fn;
    c.alloc = count_alloc;
    c.free = count_free;
    c.alloc_user = &probe;

    /* Queries without a context; jb_create's default. */
    check("jb_backend(NULL)", jb_backend(NULL), -1);
    check("jb_backend_name(NULL)", strcmp(jb_backend_name(NULL), "no context"), 0);
    jb = jb_create(NULL, &r);
    check("default: software", jb_backend(jb), JB_BACKEND_SOFTWARE);
    check("default: named", strcmp(jb_backend_name(jb), "software"), 0);
    jb_destroy(jb);

    /* An entry point that makes a backend: called once, with this
       release's version and the context's configuration. */
    entry_reset();
    c.backend = entry_point;
    c.scale = 3;
    c.threads = 2;
    jb = jb_create(&c, &r);
    check("entry: context", jb != NULL, 1);
    check("entry: result", r, JB_OK);
    check("entry: one call", ent.calls, 1);
    check("entry: this release's version", ent.version, JB_VERSION);
    check("entry: the scale asked", ent.scale, 3);
    check("entry: the threads asked", ent.threads, 2);
    check("entry: the backend's kind", jb_backend(jb), JB_BACKEND_SOFTWARE);
    check("entry: drawing at 3x", jb_set_scale(jb, 3), JB_OK);
    jb_vram_fill(jb, 16, 16, 16, 16, 0x0000ffu);
    jb_vram_read(jb, 20, 20, 1, 1, &px);
    check("entry: draws", px, 0x001f);
    jb_destroy(jb);
    check("entry: memory freed", probe.live, 0);

    /* A backend that says it draws on Vulkan, and its device. */
    entry_reset();
    ent.vulkan = 1;
    c.scale = 1;
    jb = jb_create(&c, &r);
    check("vulkan kind: context", jb != NULL, 1);
    check("vulkan kind: jb_backend", jb_backend(jb), JB_BACKEND_VULKAN);
    check("vulkan kind: named with its device",
          strcmp(jb_backend_name(jb), "Vulkan: Phantom GPU 9000"), 0);
    jb_destroy(jb);

    /* Unsupported: no context, no fallback, said why. */
    entry_reset();
    ent.answer = JBI_CREATE_UNSUPPORTED;
    jb = jb_create(&c, &r);
    check("unsupported: no context", jb == NULL, 1);
    check("unsupported: JB_ERROR_UNSUPPORTED", r, JB_ERROR_UNSUPPORTED);
    check("unsupported: one call", ent.calls, 1);
    check("unsupported: logged", strstr(logged, "cannot run") != NULL, 1);
    check("unsupported: not as another release", strstr(logged, "release") == NULL, 1);
    check("unsupported: memory freed", probe.live, 0);

    /* With backend_fallback: the software backend, said so. */
    entry_reset();
    ent.answer = JBI_CREATE_UNSUPPORTED;
    c.backend_fallback = 1;
    c.scale = 2;
    jb = jb_create(&c, &r);
    check("fallback: context", jb != NULL, 1);
    check("fallback: result", r, JB_OK);
    check("fallback: one call", ent.calls, 1);
    check("fallback: software", jb_backend(jb), JB_BACKEND_SOFTWARE);
    check("fallback: named", strcmp(jb_backend_name(jb), "software"), 0);
    check("fallback: logged", strstr(logged, "software backend instead") != NULL, 1);
    check("fallback: at the scale asked", jbi_scale(jb), 2);
    check("fallback: the software backend",
          jbi_soft_from(jbi_context_backend(jb)) != NULL, 1);
    px = 0;
    jb_vram_fill(jb, 16, 16, 16, 16, 0x00ff00u);
    jb_vram_read(jb, 20, 20, 1, 1, &px);
    check("fallback: draws", px, 0x03e0);
    jb_destroy(jb);
    check("fallback: memory freed", probe.live, 0);

    /* Unsupported only above 1x: the fallback at 2x, the backend at 1x. */
    entry_reset();
    ent.only_1x = 1;
    ent.vulkan = 1;
    jb = jb_create(&c, &r);
    check("fallback above 1x: software", jb_backend(jb), JB_BACKEND_SOFTWARE);
    jb_destroy(jb);
    c.scale = 1;
    jb = jb_create(&c, &r);
    check("fallback above 1x: the backend at 1x", jb_backend(jb), JB_BACKEND_VULKAN);
    jb_destroy(jb);

    /* Out of memory: never a fallback. */
    entry_reset();
    ent.answer = JBI_CREATE_NO_MEMORY;
    jb = jb_create(&c, &r);
    check("no memory: no context", jb == NULL, 1);
    check("no memory: JB_ERROR_OUT_OF_MEMORY", r, JB_ERROR_OUT_OF_MEMORY);
    check("no memory: one call", ent.calls, 1);
    check("no memory: no fallback logged", strstr(logged, "instead") == NULL, 1);
    check("no memory: memory freed", probe.live, 0);

    /* A scale given up (a backend at 1x without memory for 3x): out of
       memory, as with soft, and no fallback either. */
    entry_reset();
    ent.give_up_scale = 1;
    c.scale = 3;
    jb = jb_create(&c, &r);
    check("scale given up: no context", jb == NULL, 1);
    check("scale given up: JB_ERROR_OUT_OF_MEMORY", r, JB_ERROR_OUT_OF_MEMORY);
    check("scale given up: one call", ent.calls, 1);
    check("scale given up: memory freed", probe.live, 0);
    c.scale = 1;

    /* Another release's backend library: refused, said so; the fallback
       still works. */
    entry_reset();
    ent.answer = JBI_CREATE_UNSUPPORTED;
    ent.release = JB_VERSION_NUMBER(0, 9, 7);
    c.backend_fallback = 0;
    jb = jb_create(&c, &r);
    check("other release: JB_ERROR_UNSUPPORTED", r, JB_ERROR_UNSUPPORTED);
    check("other release: logged",
          strstr(logged, "jitterbug 0.9.7's, not ") != NULL &&
              strstr(logged, "must be of this release") != NULL,
          1);
    c.backend_fallback = 1;
    jb = jb_create(&c, &r);
    check("other release, fallback: software", jb_backend(jb), JB_BACKEND_SOFTWARE);
    jb_destroy(jb);

    /* An entry point that answers nothing: unsupported, and not taken for
       another release. */
    entry_reset();
    c.backend = mute_entry_point;
    c.backend_fallback = 0;
    jb = jb_create(&c, &r);
    check("mute: JB_ERROR_UNSUPPORTED", r, JB_ERROR_UNSUPPORTED);
    check("mute: one call", ent.calls, 1);
    check("mute: not as another release", strstr(logged, "release") == NULL, 1);
    check("mute: memory freed", probe.live, 0);

    /* What jb_create refuses never reaches the backend, nor falls back. */
    entry_reset();
    c.backend = entry_point;
    c.backend_fallback = 1;
    c.threads = 99;
    jb = jb_create(&c, &r);
    check("bad threads: JB_ERROR_INVALID_ARGUMENT", r, JB_ERROR_INVALID_ARGUMENT);
    c.threads = 0;
    c.scale = 9;
    jb = jb_create(&c, &r);
    check("scale 9: JB_ERROR_UNSUPPORTED", r, JB_ERROR_UNSUPPORTED);
    check("refused configurations: not called", ent.calls, 0);
    c.scale = 0;

    /* backend_fallback alone is the software backend. */
    c.backend = NULL;
    jb = jb_create(&c, &r);
    check("fallback alone: software", jb_backend(jb), JB_BACKEND_SOFTWARE);
    jb_destroy(jb);
    check("entry: all memory freed", probe.live, 0);
}


/* A software backend whose device "fails" during the next change of its
   depth plane once armed, after the plane is made or dropped (as a
   device lost while waiting for the plane's fill would): debug IDs then
   switched, the error saying so, and the state agreeing with it. */
static int (*soft_depth_fn)(jbi_backend *b, int width);
static int lose_in_depth;

static int losing_depth(jbi_backend *b, int width)
{
    int r = soft_depth_fn(b, width);

    if (lose_in_depth) {
        lose_in_depth = 0;
        b->lost = 1;
    }
    return r;
}

static jbi_backend *losing_factory(const jbi_config *cfg, void *user, int *scale,
                                   jbi_create_status *status)
{
    jbi_backend *b = jbi_soft_factory(cfg, user, scale, status);

    if (b != NULL) {
        soft_depth_fn = b->depth;
        b->depth = losing_depth;
    }
    return b;
}

static void debug_ids_lost(void)
{
    static const struct {
        int export_on, then_off;
    } cases[3] = {{0, 0}, {1, 0}, {0, 1}};
    jb_config c;
    jb_result r = JB_OK;
    int k;

    memset(&c, 0, sizeof c);
    c.log = log_fn;
    for (k = 0; k < 3; ++k) {
        jb_context *jb = jbi_api_create(&c, losing_factory, NULL, &r);
        const char *detail = "";
        char what[96];
        int want_on = !cases[k].then_off;

        check("debug IDs lost: context", jb != NULL, 1);
        if (jb == NULL)
            continue;
        if (cases[k].export_on)
            check("debug IDs lost: export on", jb_set_depth_export(jb, 1), JB_OK);
        if (cases[k].then_off)
            check("debug IDs lost: on first", jb_set_debug_ids(jb, 1), JB_OK);
        lose_in_depth = 1;
        snprintf(what, sizeof what, "debug IDs lost (case %d): the device's failure", k);
        check(what, jb_set_debug_ids(jb, want_on), JB_ERROR_DEVICE_LOST);
        detail = jb_error_string(jb);
        snprintf(what, sizeof what, "debug IDs lost (case %d): the detail says %s", k,
                 want_on ? "on" : "off");
        check(what,
              strstr(detail, want_on ? "debug IDs are on" : "debug IDs are off") != NULL, 1);
        snprintf(what, sizeof what, "debug IDs lost (case %d): switched", k);
        check(what, jb_frame_ids(jb, NULL, NULL) != NULL, want_on);
        jb_check(jb, NULL);
        jb_destroy(jb);
    }
}

/* The frame's statistics on a device that has failed (jb_frame_stats):
   the calls counted as ever, device_lost set, and the device's failure,
   which jb_end_frame returns, no refused call. */
static void stats_lost(void)
{
    jb_config c;
    jb_result r = JB_OK;
    jb_context *jb;
    jb_rect rect;
    jb_stats s;

    memset(&c, 0, sizeof c);
    c.log = log_fn;
    jb = jbi_api_create(&c, NULL, NULL, &r);
    check("stats lost: context", jb != NULL, 1);
    if (jb == NULL)
        return;
    memset(&rect, 0, sizeof rect);
    rect.w = rect.h = 10;
    jb_begin_frame(jb, 0);
    jb_draw_rect(jb, &rect);
    jb_end_frame(jb);
    check("stats lost: before", jb_frame_stats(jb, &s) == JB_OK && s.device_lost == 0, 1);
    jbi_context_backend(jb)->lost = 1;
    jb_begin_frame(jb, 0);
    jb_draw_rect(jb, &rect);
    /* Reported, by jb_check and jb_end_frame, not a new failure. */
    check("stats lost: jb_check", jb_check(jb, NULL), JB_ERROR_DEVICE_LOST);
    jb_draw_rect(jb, &rect);
    check("stats lost: end", jb_end_frame(jb), JB_ERROR_DEVICE_LOST);
    check("stats lost: ok", jb_frame_stats(jb, &s), JB_OK);
    check("stats lost: device_lost", s.device_lost, 1);
    check("stats lost: draws", s.draws, 2);
    check("stats lost: records", s.records, 2);
    check("stats lost: no refusal", s.refused, 0);
    /* A call failing with it itself is a new failure. */
    jb_begin_frame(jb, 0);
    check("stats lost: jb_set_scale", jb_set_scale(jb, 2), JB_ERROR_DEVICE_LOST);
    jb_end_frame(jb);
    check("stats lost: jb_set_scale counted", jb_frame_stats(jb, &s) == JB_OK && s.refused == 1 &&
                                                  s.refused_results[JB_ERROR_DEVICE_LOST] == 1,
          1);
    jb_begin_frame(jb, 0);
    jb_end_frame(jb);
    check("stats lost: still", jb_frame_stats(jb, &s) == JB_OK && s.device_lost == 1 &&
                                    s.frame == 4 && s.refused == 0,
          1);
    jb_destroy(jb);
}

int main(void)
{
    debug_ids_lost();
    stats_lost();
    internal();
    api();
    entry();
    printf("backend_factory: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
