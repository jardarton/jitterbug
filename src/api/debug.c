/*
 * Debug draw IDs (include/jitterbug.h, Debug draw IDs): which friendly
 * draw painted each pixel, through depth export's plane (display.c,
 * jb_set_depth_export; src/raster/depth.h).
 *
 * The plane. With IDs on, the context's depth plane exists whatever depth
 * export says, and every record of a friendly draw is drawn with the
 * class JBI_ZC_CONST (src/core/context.h) at its draw's ID and exponent
 * 0: every vertex of every primitive it decodes at that one depth, which
 * the records' set-up turns into a constant (src/raster/setup.c,
 * depth_state: equal depths write jbi_depth_bits of the one zq, and with
 * exponent 0 that is the float of the integer, exact below 2^24), so no
 * interpolation, W-plane sharing or per-pixel division touches it on any
 * backend. Everything else rests in front (jbi_api_zrest: 0.0f, read as
 * JB_DEBUG_ID_CONSOLE) but the frame's clear, fills and transfers
 * (+INFINITY, read as JB_DEBUG_ID_NONE).
 *
 * The descriptions. Two sets of them: the frame being recorded (rec),
 * whose draws get their IDs at their first record (jbi_debug_attach_on,
 * from frame.c's record_at), and the frame jb_end_frame last ended
 * (shown), which jb_debug_record reads; jb_end_frame swaps them, and
 * jb_begin_frame empties rec. Labels are copied into the set's own
 * buffer of strings, and an entry keeps its label's offset there.
 */
#include <string.h>

#include "api/api.h"
#include "core/alloc.h"
#include "raster/depth.h"

/* Every ID fits the plane's integers: at most max_primitives a frame,
   each with a record of its own. */
typedef char jbi_ids_fit[JB_LIMIT_MAX_PRIMITIVES < JBI_ZQ_MAX ? 1 : -1];

typedef struct jbi_debug_entry {
    int32_t face, bucket, otz, records;
    float bias;
    uint32_t label; /* offset + 1 in the set's labels, 0 for none */
    uint16_t flags; /* JB_DEBUG_* flags */
    int8_t kind;    /* JB_DEBUG_* kinds */
    int8_t layer;   /* JB_LAYER_*, -1 for 3D */
} jbi_debug_entry;

typedef struct jbi_debug_set {
    jbi_debug_entry *e;
    uint32_t count, cap;
    char *labels;
    size_t len, lcap;
} jbi_debug_set;

struct jbi_debug {
    jbi_debug_set rec, shown;
    /* The draw being recorded: begun (jbi_debug_begin_on), its ID once its
       first record has one (0 before), and its description so far. */
    int active;
    uint32_t cur;
    jbi_debug_entry pend;
    int sorted; /* pend's bucket and otz are set (jbi_debug_sort_on) */
    uint32_t label; /* the sticky label, as an entry's */
};

/* ------------------------------------------------------------------------ */
/* Growing arrays (the allocator has no realloc) */

static int grow(const jbi_allocator *al, void **p, size_t *cap, size_t need, size_t size)
{
    size_t n = *cap > 0 ? *cap : 64;
    void *q;

    if (need <= *cap)
        return 1;
    while (n < need) {
        if (n > ((size_t)-1) / 2 / size)
            return 0;
        n *= 2;
    }
    q = jbi_calloc(al, n, size);
    if (q == NULL)
        return 0;
    if (*p != NULL) {
        memcpy(q, *p, *cap * size);
        jbi_free(al, *p);
    }
    *p = q;
    *cap = n;
    return 1;
}

static void set_free(const jbi_allocator *al, jbi_debug_set *s)
{
    jbi_free(al, s->e);
    jbi_free(al, s->labels);
    memset(s, 0, sizeof *s);
}

/* ------------------------------------------------------------------------ */
/* The internal interface (api.h) */

void jbi_api_zrest(jb_context *jb)
{
    jbi_set_zclass(jb, jb->api->debug_ids ? JBI_ZC_FRONT : JBI_ZC_CONSOLE, 0, 0);
}

void jbi_debug_begin_on(jb_context *jb, int kind, int face, float bias)
{
    struct jbi_debug *g = jb->api->debug;

    g->active = 1;
    g->cur = 0;
    g->sorted = 0;
    memset(&g->pend, 0, sizeof g->pend);
    g->pend.kind = (int8_t)kind;
    g->pend.face = face;
    g->pend.bucket = -1;
    g->pend.bias = bias;
    g->pend.label = g->label;
    g->pend.layer = (int8_t)(kind == JB_DEBUG_2D ? jb->api->layer : -1);
}

void jbi_debug_sort_on(jb_context *jb, int bucket, int32_t otz, unsigned flags)
{
    struct jbi_debug *g = jb->api->debug;

    if (!g->sorted) {
        g->sorted = 1;
        g->pend.bucket = bucket;
        g->pend.otz = otz;
    }
    g->pend.flags = (uint16_t)(g->pend.flags | flags);
    if (g->cur != 0)
        g->rec.e[g->cur - 1].flags = (uint16_t)(g->rec.e[g->cur - 1].flags | flags);
}

jb_result jbi_debug_attach_on(jb_context *jb, const char *fn, int where, uint32_t *id)
{
    struct jbi_debug *g = jb->api->debug;
    jbi_debug_entry *e;

    if (!g->active) {
        /* A record no draw began: none is made so (every friendly draw
           begins), but it would otherwise take the last draw's ID. */
        jbi_debug_begin_on(jb, JB_DEBUG_2D, -1, 0.0f);
    }
    if (g->cur == 0) {
        size_t cap = g->rec.cap;

        if (!grow(&jb->alloc, (void **)&g->rec.e, &cap, (size_t)g->rec.count + 1,
                  sizeof *g->rec.e))
            return jbi_api_fail(jb, JB_ERROR_OUT_OF_MEMORY,
                                "%s: no memory for the draw's debug description", fn);
        g->rec.cap = (uint32_t)cap;
        g->rec.e[g->rec.count] = g->pend;
        g->cur = ++g->rec.count;
    }
    e = &g->rec.e[g->cur - 1];
    e->records++;
    /* Records in a bucket other than its first polygon's: a clipped quad's
       two triangles, each by its own vertices. */
    if (e->kind != JB_DEBUG_2D && where >= 0 && where != e->bucket)
        e->flags = (uint16_t)(e->flags | JB_DEBUG_BUCKETS);
    *id = g->cur;
    return JB_OK;
}

void jbi_debug_frame_begin(jb_context *jb)
{
    struct jbi_debug *g = jb->api->debug;

    g->rec.count = 0;
    g->rec.len = 0;
    g->active = 0;
    g->cur = 0;
    g->label = 0;
}

void jbi_debug_frame_end(jb_context *jb)
{
    struct jbi_debug *g = jb->api->debug;
    jbi_debug_set t = g->shown;

    g->shown = g->rec;
    g->rec = t;
    g->rec.count = 0;
    g->rec.len = 0;
    g->active = 0;
    g->cur = 0;
    g->label = 0;
}

void jbi_debug_free(jb_context *jb)
{
    struct jbi_api *a = jb->api;

    if (a->debug != NULL) {
        set_free(&jb->alloc, &a->debug->rec);
        set_free(&jb->alloc, &a->debug->shown);
        jbi_free(&jb->alloc, a->debug);
        a->debug = NULL;
    }
    jbi_free(&jb->alloc, a->idframe);
    a->idframe = NULL;
    a->idframe_bytes = 0;
}

/* ------------------------------------------------------------------------ */
/* The public calls */

jb_result jb_set_debug_ids(jb_context *jb, int on)
{
    struct jbi_api *a;
    jb_result r;

    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    a = jb->api;
    on = on != 0;
    if (a->in_frame)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                            "jb_set_debug_ids: a frame is begun (switch between frames)");
    if (on == a->debug_ids)
        return JB_OK;
    if (on) {
        a->debug = jbi_calloc(&jb->alloc, 1, sizeof *a->debug);
        if (a->debug == NULL)
            return jbi_api_fail(jb, JB_ERROR_OUT_OF_MEMORY,
                                "jb_set_debug_ids: no memory for the draws' descriptions");
    }
    r = jbi_set_debug_plane(jb, on);
    if (r != JB_OK) {
        if (on) {
            jbi_free(&jb->alloc, a->debug);
            a->debug = NULL;
        }
        return r;
    }
    a->debug_ids = on;
    if (!on)
        jbi_debug_free(jb);
    jbi_api_zrest(jb);
    jbi_api_apply_options(jb);
    return JB_OK;
}

jb_result jb_debug_label(jb_context *jb, const char *label)
{
    struct jbi_api *a;
    struct jbi_debug *g;
    size_t n, need;

    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    a = jb->api;
    if (!a->debug_ids)
        return JB_OK;
    if (!a->in_frame)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                            "jb_debug_label: no frame begun (call jb_begin_frame first)");
    g = a->debug;
    if (label == NULL) {
        g->label = 0;
        return JB_OK;
    }
    /* The same string as the label now: kept, not copied again. */
    if (g->label != 0 && strcmp(g->rec.labels + g->label - 1, label) == 0)
        return JB_OK;
    n = strlen(label);
    need = g->rec.len + n + 1;
    if (need < n || need > 0xffffffffu ||
        !grow(&jb->alloc, (void **)&g->rec.labels, &g->rec.lcap, need, 1)) {
        g->label = 0;
        return jbi_api_fail(jb, JB_ERROR_OUT_OF_MEMORY,
                            "jb_debug_label: no memory for a label of %lu bytes",
                            (unsigned long)n);
    }
    memcpy(g->rec.labels + g->rec.len, label, n + 1);
    g->label = (uint32_t)(g->rec.len + 1);
    g->rec.len = need;
    return JB_OK;
}

uint32_t jb_debug_record_count(const jb_context *jb)
{
    if (jb == NULL || !jb->api->debug_ids)
        return 0;
    return jb->api->debug->shown.count;
}

jb_result jb_debug_record(jb_context *jb, uint32_t id, jb_debug_draw *out)
{
    const jbi_debug_entry *e;
    const jbi_debug_set *s;

    if (out != NULL)
        memset(out, 0, sizeof *out);
    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    if (out == NULL)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "jb_debug_record: out is NULL");
    if (!jb->api->debug_ids)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                            "jb_debug_record: debug IDs are off (jb_set_debug_ids)");
    s = &jb->api->debug->shown;
    if (id == 0 || id > s->count)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                            "jb_debug_record: %lu is not an ID of the last frame (1..%lu)",
                            (unsigned long)id, (unsigned long)s->count);
    e = &s->e[id - 1];
    out->id = id;
    out->kind = e->kind;
    out->label = e->label != 0 ? s->labels + e->label - 1 : NULL;
    out->bucket = e->bucket;
    out->otz = e->otz;
    out->depth_bias = e->bias;
    out->face = e->face;
    out->flags = e->flags;
    out->layer = e->layer;
    out->records = e->records;
    return JB_OK;
}
