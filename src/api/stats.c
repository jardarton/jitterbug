/*
 * The frame's statistics (include/jitterbug.h, Frame statistics; api.h
 * and stats.h say who calls what): integer counts in the context's API
 * state, kept as the calls are made in a frame, in 64 bits and saturated
 * at INT_MAX when the frame ends, never allocating and never reaching a
 * backend, so they are the same on every backend, scale and thread count.
 */
#include <limits.h>
#include <string.h>

#include "api/frame.h"
#include "api/stats.h"

/* refused_results has a place for every jb_result, the last
   JB_ERROR_DEVICE_LOST (jb_result_string: create.c). */
typedef char jbi_results_fit[(int)JB_STATS_RESULTS == (int)JB_ERROR_DEVICE_LOST + 1 ? 1 : -1];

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
    memset(&a->counts, 0, sizeof a->counts);
}

void jbi_stats_frame_begin(jb_context *jb)
{
    struct jbi_api *a = jb->api;

    reset(a, &a->stats);
    memset(&a->counts, 0, sizeof a->counts);
    a->item_kind = 0;
}

static int sat(uint64_t v)
{
    return v > (uint64_t)INT_MAX ? INT_MAX : (int)v;
}

/* The records in bucket b of the frame's table. */
static int bucket_records(const jb_ot *ot, int b)
{
    int n = 0;
    int32_t k;

    for (k = ot->head[b]; k >= 0; k = ot->rec[k].next)
        ++n;
    return n;
}

void jbi_stats_frame_end(jb_context *jb)
{
    struct jbi_api *a = jb->api;
    const struct jbi_counts *c = &a->counts;
    jb_stats *s = &a->stats;
    const jb_ot *ot = a->frame_ot;
    int b;

    s->draws = sat(c->draws);
    s->draws_recorded = sat(c->draws_recorded);
    s->draws_refused = sat(c->draws_refused);
    s->console_draws = sat(c->console_draws);
    s->refused = sat(c->refused);
    for (b = 0; b < JB_STATS_RESULTS; ++b)
        s->refused_results[b] = sat(c->refused_results[b]);
    s->culled_back = sat(c->culled_back);
    s->culled_near = sat(c->culled_near);
    s->culled_far = sat(c->culled_far);
    s->culled_outside = sat(c->culled_outside);
    s->empty = sat(c->empty);
    s->dropped_full = sat(c->dropped_full);
    s->faces = sat(c->faces);
    s->faces_recorded = sat(c->faces_recorded);
    s->faces_clipped = sat(c->faces_clipped);
    s->faces_subdivided = sat(c->faces_subdivided);
    s->billboards_clipped = sat(c->billboards_clipped);
    s->lines3d_clipped = sat(c->lines3d_clipped);
    /* Where the records went (frame.h: the overlay in bucket 0, the scene
       in 1..ot_size, the background in ot_size + 1); at most
       max_primitives of them. */
    s->records = ot->count;
    s->records_overlay = bucket_records(ot, 0);
    s->records_background = bucket_records(ot, a->ot_size + 1);
    s->records_scene = ot->count - s->records_overlay - s->records_background;
    for (b = 1; b <= a->ot_size && s->records_scene > 0; ++b)
        if (ot->head[b] >= 0) {
            if (s->bucket_nearest < 0)
                s->bucket_nearest = b - 1;
            s->bucket_farthest = b - 1;
        }
    a->frames_ended++;
    s->frame = sat(a->frames_ended);
    s->device_lost = jbi_context_backend(jb)->lost != 0;
    a->stats_shown = *s;
}

/* The function a detail names: the identifier it starts with, before its
   ':' ("jb_draw_mesh: ..."), or "" if it starts otherwise (out is all 0
   before). */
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

    if (r == JB_OK || !a->in_frame)
        return;
    if (a->counts.refused == 0) {
        /* The text alone, the rest of the array 0 (the counts are compared
           whole, byte for byte, in the tests). */
        size_t n = strlen(a->error);

        if (n >= sizeof s->first_refused_detail)
            n = sizeof s->first_refused_detail - 1;
        s->first_refused_result = (int)r;
        function_of(a->error, s->first_refused_function, sizeof s->first_refused_function);
        memcpy(s->first_refused_detail, a->error, n);
    }
    a->counts.refused++;
    if (k < JB_STATS_RESULTS)
        a->counts.refused_results[k]++;
}

/* Why an item recorded nothing, by the first reason noted, in the order
   the header gives them; nothing noted is empty. */
static void culled(struct jbi_counts *c, unsigned why)
{
    if (why & JBI_GEOM_NOTE_BACK)
        c->culled_back++;
    else if (why & JBI_GEOM_NOTE_NEAR)
        c->culled_near++;
    else if (why & JBI_GEOM_NOTE_FAR)
        c->culled_far++;
    else if (why & JBI_GEOM_NOTE_OUTSIDE)
        c->culled_outside++;
    else
        c->empty++;
}

void jbi_stats_item_close(jb_context *jb, int failed)
{
    struct jbi_api *a = jb->api;
    struct jbi_counts *c = &a->counts;
    unsigned flags = a->item_bits >> JBI_ITEM_FLAGS;
    int clipped = (flags & JB_DEBUG_CLIPPED) != 0;

    if (a->item_kind == 0)
        return;
    if (a->frame_ot->count != a->item_start) {
        switch (a->item_kind) {
        case JB_DEBUG_MESH_FACE:
            c->faces_recorded++;
            c->faces_clipped += clipped;
            c->faces_subdivided += (flags & JB_DEBUG_SUBDIVIDED) != 0;
            break;
        case JB_DEBUG_BILLBOARD:
            c->billboards_clipped += clipped;
            break;
        case JB_DEBUG_LINE3D:
            c->lines3d_clipped += clipped;
            break;
        default:
            break;
        }
    } else if (a->item_bits & JBI_ITEM_FULL) {
        c->dropped_full++;
    } else if (!failed) {
        culled(c, a->item_bits);
    }
    a->item_kind = 0;
}

void jbi_stats_faces_dropped(jb_context *jb, jb_result r, int left)
{
    struct jbi_api *a = jb->api;
    int full = (a->item_bits & JBI_ITEM_FULL) != 0;

    jbi_stats_item_end(jb, r != JB_OK);
    if (full && left > 0) {
        a->counts.faces += (uint64_t)left;
        a->counts.dropped_full += (uint64_t)left;
    }
}

jb_result JB_CALL jb_frame_stats(jb_context *jb, jb_stats *out)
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
