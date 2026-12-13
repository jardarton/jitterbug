/*
 * The frame's statistics, the draws' part (stats.c; api.h has the rest;
 * include/jitterbug.h, Frame statistics). Cheap enough for every draw:
 * nothing is counted a record, the records of a call or an item being the
 * frame's count of records (jb_ot.count) since it began; the layers and
 * buckets they went into are counted once, at jb_end_frame; the counts are
 * 64 bits, saturated only then; and an item's notes are one word.
 *
 * Every friendly draw call is counted by its public function: begun with
 * jbi_stats_draw_begin (kind the call's item kind, JB_DEBUG_*) and ended
 * with jbi_stats_draw_end on its result, which it returns; a mesh draw,
 * whose faces are its items, with jbi_stats_mesh_begin and
 * jbi_stats_mesh_end. Outside a frame none counts anything (a draw that
 * succeeds is in one). A mesh draw begins and ends an item a face
 * (jbi_stats_item_begin, jbi_stats_item_end with whether the face failed);
 * a face that stops the draw is ended with
 * jbi_stats_faces_dropped, which counts the faces after it as dropped too
 * when the frame was full, without looking at them. Between them:
 *   - the frame's record_at adds its template's JB_DEBUG_* flags to the
 *     item, and JBI_ITEM_FULL when a record does not fit;
 *   - jbi_stats_why notes why the item recorded nothing
 *     (JBI_GEOM_NOTE_*), wherever that is found: the 3D pipeline
 *     (jbi_geom_draw.notes), the frame's splitting, the 2D draws;
 *   - jbi_stats_flag adds JB_DEBUG_* flags to the item (a billboard cut
 *     to the frame: JB_DEBUG_CLIPPED).
 * A 2D draw's own work is JBI_ALWAYS_INLINE in its public function, so
 * the counting adds no call to it.
 */
#ifndef JBI_API_STATS_H
#define JBI_API_STATS_H

#include "api/record.h"
#include "core/compiler.h"

/* An item over: what it recorded, or why it recorded nothing (stats.c);
   for jbi_stats_item_end, which handles the common case itself. */
void jbi_stats_item_close(jb_context *jb, int failed);
void jbi_stats_faces_dropped(jb_context *jb, jb_result r, int left);

static inline void jbi_stats_item_begin(jb_context *jb, int kind)
{
    struct jbi_api *a = jb->api;

    a->item_kind = kind;
    a->item_start = a->frame_ot->count;
    a->item_bits = 0;
    if (kind == JB_DEBUG_MESH_FACE)
        a->counts.faces++;
}

/* A 2D draw that recorded something is counted by the call alone, a mesh
   face that did here; the rest by jbi_stats_item_close. */
static inline void jbi_stats_item_end(jb_context *jb, int failed)
{
    struct jbi_api *a = jb->api;
    int recorded = a->frame_ot->count != a->item_start;

    if (recorded && a->item_kind == JB_DEBUG_MESH_FACE) {
        unsigned flags = a->item_bits >> JBI_ITEM_FLAGS;

        a->counts.faces_recorded++;
        a->counts.faces_clipped += (flags & JB_DEBUG_CLIPPED) != 0;
        a->counts.faces_subdivided += (flags & JB_DEBUG_SUBDIVIDED) != 0;
    } else if (!recorded || a->item_kind != JB_DEBUG_2D) {
        jbi_stats_item_close(jb, failed);
    }
    a->item_kind = 0;
}

/* A draw of one item (a 2D draw, a billboard, a 3D line: kind). */
static inline void jbi_stats_draw_begin(jb_context *jb, int kind)
{
    struct jbi_api *a = jb->api;

    if (!a->in_frame)
        return;
    a->counts.draws++;
    a->item_start = a->frame_ot->count;
    a->item_kind = kind;
    a->item_bits = 0;
}

static inline jb_result jbi_stats_draw_end(jb_context *jb, jb_result r)
{
    struct jbi_api *a = jb->api;
    int recorded;

    if (r != JB_OK) {
        if (!a->in_frame)
            return r;
        a->counts.draws_refused++;
    }
    recorded = a->frame_ot->count != a->item_start;
    a->counts.draws_recorded += (uint64_t)recorded;
    if (!recorded || a->item_kind != JB_DEBUG_2D)
        jbi_stats_item_close(jb, r != JB_OK);
    return r;
}

/* A mesh draw, its faces the items (jbi_stats_item_begin, _end). */
static inline void jbi_stats_mesh_begin(jb_context *jb)
{
    struct jbi_api *a = jb->api;

    if (!a->in_frame)
        return;
    a->counts.draws++;
    a->call_start = a->frame_ot->count;
    a->item_kind = 0;
}

static inline jb_result jbi_stats_mesh_end(jb_context *jb, jb_result r)
{
    struct jbi_api *a = jb->api;

    if (!a->in_frame)
        return r;
    if (r != JB_OK)
        a->counts.draws_refused++;
    a->counts.draws_recorded += (uint64_t)(a->frame_ot->count != a->call_start);
    return r;
}

static inline void jbi_stats_why(jb_context *jb, unsigned why)
{
    jb->api->item_bits |= why;
}

static inline void jbi_stats_flag(jb_context *jb, unsigned flags)
{
    jb->api->item_bits |= flags << JBI_ITEM_FLAGS;
}

#endif
