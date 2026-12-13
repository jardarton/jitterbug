/*
 * The frame's statistics (include/jitterbug.h, Frame statistics; api.h
 * says who calls what): integer counts in the context's API state, kept
 * as the calls are made, never allocating and never reaching a backend,
 * so they are the same on every backend, scale and thread count.
 */
#include <string.h>

#include "api/frame.h"

/* Every jb_result has a place in refused_results. */
typedef char jbi_results_fit[(int)JB_ERROR_DEVICE_LOST < (int)JB_STATS_RESULTS ? 1 : -1];

/* The counts of a frame that has recorded nothing yet. */
static void reset(const struct jbi_api *a, jb_stats *s)
{
    memset(s, 0, sizeof *s);
    s->records_limit = a->max_records;
    s->buckets = a->ot_size;
    s->bucket_nearest = -1;
    s->bucket_farthest = -1;
}

void jbi_stats_init(jb_context *jb)
{
    struct jbi_api *a = jb->api;

    reset(a, &a->stats);
    reset(a, &a->stats_shown);
}

void jbi_stats_frame_begin(jb_context *jb)
{
    struct jbi_api *a = jb->api;

    reset(a, &a->stats);
    a->call_records = a->call_full = 0;
    a->item_kind = a->item_records = a->item_full = 0;
    a->item_why = a->item_flags = 0;
}

void jbi_stats_frame_end(jb_context *jb)
{
    struct jbi_api *a = jb->api;

    a->stats.frame = ++a->frames_ended;
    a->stats.device_lost = jbi_context_backend(jb)->lost != 0;
    a->stats.records = a->frame_ot != NULL ? a->frame_ot->count : 0;
    a->stats_shown = a->stats;
}

/* The function a detail names: the identifier it starts with, before its
   ':' ("jb_draw_mesh: ..."), or "" if it starts otherwise. */
static void function_of(const char *detail, char *out, size_t n)
{
    size_t k = 0;

    while (detail[k] == '_' || (detail[k] >= 'a' && detail[k] <= 'z') ||
           (detail[k] >= '0' && detail[k] <= '9'))
        ++k;
    if (detail[k] != ':' || k == 0 || k >= n)
        k = 0;
    memcpy(out, detail, k);
}

void jbi_stats_refused(jb_context *jb, jb_result r)
{
    struct jbi_api *a = jb->api;
    jb_stats *s = &a->stats;
    unsigned k = (unsigned)r;

    if (r == JB_OK)
        return;
    if (s->refused++ == 0) {
        /* The text alone, the rest of the array 0 (the counts are compared
           whole, byte for byte, in the tests). */
        size_t n = strlen(a->error);

        if (n >= sizeof s->first_refused_detail)
            n = sizeof s->first_refused_detail - 1;
        s->first_refused_result = (int)r;
        function_of(a->error, s->first_refused_function, sizeof s->first_refused_function);
        memcpy(s->first_refused_detail, a->error, n);
    }
    if (k < JB_STATS_RESULTS)
        s->refused_results[k]++;
}

void jbi_stats_item_begin(jb_context *jb, int kind)
{
    struct jbi_api *a = jb->api;

    a->item_kind = kind;
    a->item_records = 0;
    a->item_full = 0;
    a->item_why = 0;
    a->item_flags = 0;
    if (kind == JB_DEBUG_MESH_FACE)
        a->stats.faces++;
}

/* Why an item recorded nothing, by the first reason noted, in the order
   the header gives them; nothing noted is empty. */
static void culled(jb_stats *s, unsigned why)
{
    if (why & JBI_GEOM_NOTE_BACK)
        s->culled_back++;
    else if (why & JBI_GEOM_NOTE_NEAR)
        s->culled_near++;
    else if (why & JBI_GEOM_NOTE_FAR)
        s->culled_far++;
    else if (why & JBI_GEOM_NOTE_OUTSIDE)
        s->culled_outside++;
    else
        s->empty++;
}

void jbi_stats_item_end(jb_context *jb, int failed)
{
    struct jbi_api *a = jb->api;
    jb_stats *s = &a->stats;
    int clipped = (a->item_flags & JB_DEBUG_CLIPPED) != 0;

    if (a->item_kind == 0)
        return;
    if (a->item_records > 0) {
        switch (a->item_kind) {
        case JB_DEBUG_MESH_FACE:
            s->faces_recorded++;
            s->faces_clipped += clipped;
            s->faces_subdivided += (a->item_flags & JB_DEBUG_SUBDIVIDED) != 0;
            break;
        case JB_DEBUG_BILLBOARD:
            s->billboards_clipped += clipped;
            break;
        case JB_DEBUG_LINE3D:
            s->lines3d_clipped += clipped;
            break;
        default:
            break;
        }
    } else if (a->item_full) {
        s->dropped_full++;
    } else if (!failed) {
        culled(s, a->item_why);
    }
    a->item_kind = 0;
}

void jbi_stats_draw_begin(jb_context *jb, int item)
{
    struct jbi_api *a = jb->api;

    a->stats.draws++;
    a->call_records = 0;
    a->call_full = 0;
    a->item_kind = 0;
    if (item != 0)
        jbi_stats_item_begin(jb, item);
}

jb_result jbi_stats_draw_end(jb_context *jb, jb_result r)
{
    struct jbi_api *a = jb->api;

    jbi_stats_item_end(jb, r != JB_OK);
    if (a->call_records > 0)
        a->stats.draws_recorded++;
    if (r != JB_OK)
        a->stats.draws_refused++;
    a->call_full = 0;
    return r;
}

void jbi_stats_record(jb_context *jb, int bucket, unsigned dflags)
{
    struct jbi_api *a = jb->api;
    jb_stats *s = &a->stats;

    a->call_records++;
    a->item_records++;
    a->item_flags |= dflags;
    if (bucket >= 0) {
        s->records_scene++;
        if (s->bucket_nearest < 0 || bucket < s->bucket_nearest)
            s->bucket_nearest = bucket;
        if (bucket > s->bucket_farthest)
            s->bucket_farthest = bucket;
    } else if (bucket == JBI_FRAME_BACKGROUND) {
        s->records_background++;
    } else {
        s->records_overlay++;
    }
}

void jbi_stats_dropped(jb_context *jb)
{
    struct jbi_api *a = jb->api;

    a->stats.records_dropped++;
    a->item_full = 1;
}

int jbi_stats_full(jb_context *jb)
{
    struct jbi_api *a = jb->api;

    jbi_stats_dropped(jb);
    if (a->call_full)
        return 0;
    a->call_full = 1;
    return 1;
}

jb_result jb_frame_stats(jb_context *jb, jb_stats *out)
{
    if (out != NULL)
        memset(out, 0, sizeof *out);
    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    if (out == NULL)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "jb_frame_stats: out is NULL");
    *out = jb->api->stats_shown;
    return JB_OK;
}
