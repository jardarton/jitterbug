/*
 * Frames in flight (include/jitterbug.h, Frames in flight): jb_frame in two
 * halves, jb_frame_submit and jb_frame_get.
 *
 * Sets. A frame's pixels, depths or IDs, and the jb_stats and
 * jb_projection taken with it, are kept in one of JB_FRAMES_IN_FLIGHT + 1
 * sets of the context's memory, which frames take in turn. Frames are
 * taken in the order they were submitted and at most two are pending, so
 * the pending frames and the one jb_frame_get returned last are always
 * in three different sets (the one after the last returned, and the one
 * after that): no submit writes the set of the frame last returned, which therefore
 * stays valid until the next jb_frame_get (the header's promise), whether
 * the frame is written at the submit (the software backend, or a frame a
 * backend could not hold) or at the get (Vulkan). Each set's memory is
 * made by the submit that first needs it larger (jbi_frame_room,
 * jbi_plane_room: as jb_frame's own), so jb_frame_get never allocates.
 *
 * The two ways a frame is taken:
 *   - by the backend (backend.h, frame_submit: Vulkan), into its slots in
 *     turn (the two pending frames are in different slots), its reads queued after everything before the submit and
 *     before everything after it; jb_frame_get collects it (frame_collect),
 *     widening it as jb_frame does (jbi_widen_rows, jbi_frame_rgba for a
 *     24-bit frame) with the frame alpha mode, display area, scale and
 *     debug ID view taken at the submit;
 *   - at once, with jb_frame's own code into the set (jbi_frame_into,
 *     jbi_plane_frame), where the backend has no frame_submit (software),
 *     declines (a failed device, no memory for its slot), or the display is
 *     disabled (nothing to read).
 * Either way the bytes are those jb_frame, jb_frame_depth and jb_frame_ids
 * would return at the submit.
 */
#include <string.h>

#include "api/api.h"
#include "core/alloc.h"
#include "raster/policy.h"
#include "soft/workers.h"

enum { SETS = JB_FRAMES_IN_FLIGHT + 1 };
/* The most chunks a frame's widening takes on a pool: 8 a worker, for up
   to 127 workers. */
enum { INFLIGHT_CHUNKS = 1024 };
enum { PLANE_NONE = 0, PLANE_DEPTH = 1, PLANE_IDS = 2 };

typedef char jbi_slots_fit[(int)JB_FRAMES_IN_FLIGHT == (int)JBI_FRAME_SLOTS ? 1 : -1];

typedef struct inflight_set {
    uint8_t *rgba;
    size_t rgba_bytes;
    void *plane; /* depths (floats) or IDs, as bits until made */
    size_t plane_bytes;
    jb_stats stats;
    jb_projection proj;
    int proj_ok;
    int width, height;
    int plane_kind;  /* PLANE_* */
    int on_device;   /* the backend holds it until jb_frame_get */
    int enabled;     /* the display on */
    int rgb24;       /* a 24-bit display area */
    int mode;        /* JB_FRAME_ALPHA_* at the submit */
    jbi_ids_view view; /* PLANE_IDS: what the IDs are made with */
    uint32_t number;
    int device_lost;
} inflight_set;

struct jbi_inflight {
    inflight_set set[SETS];
    uint32_t submitted, taken; /* frames, from 1 (wrapping) */
    int head_set, head_slot;   /* the oldest pending frame's */
};

void jbi_inflight_free(jb_context *jb)
{
    struct jbi_inflight *q = jb->api->inflight;
    int i;

    if (q == NULL)
        return;
    for (i = 0; i < SETS; ++i) {
        jbi_free(&jb->alloc, q->set[i].rgba);
        jbi_free(&jb->alloc, q->set[i].plane);
    }
    jbi_free(&jb->alloc, q);
    jb->api->inflight = NULL;
}

/* What a failed device gives for the frame (jb_frame, jb_frame_depth,
   jb_frame_ids then), its size, display and alpha mode as submitted:
   black, A as a failed scanout leaves it (255 for a 24-bit picture shown,
   else the mode's opaque value), the plane +INFINITY (IDs
   JB_DEBUG_ID_NONE); device_lost set. */
static void failed_frame(inflight_set *f)
{
    size_t n = (size_t)f->width * (size_t)f->height, i;
    uint8_t alpha = f->rgb24 && f->enabled ? 255 : f->mode == JB_FRAME_ALPHA_MASK ? 0 : 255;

    for (i = 0; i < n; ++i) {
        f->rgba[4 * i] = f->rgba[4 * i + 1] = f->rgba[4 * i + 2] = 0;
        f->rgba[4 * i + 3] = alpha;
    }
    if (f->plane_kind != PLANE_NONE) {
        uint32_t *z = (uint32_t *)f->plane;

        for (i = 0; i < n; ++i)
            z[i] = 0x7f800000u;
        if (f->plane_kind == PLANE_DEPTH)
            jbi_depth_floats(f->plane, n);
        else
            jbi_debug_ids_at(&f->view, z, f->width, f->height);
    }
    f->device_lost = 1;
}

int jb_frame_pending(const jb_context *jb)
{
    const struct jbi_inflight *q;

    if (jb == NULL || (q = jb->api->inflight) == NULL)
        return 0;
    return (int)(q->submitted - q->taken);
}

jb_result jb_frame_submit(jb_context *jb, unsigned flags)
{
    struct jbi_api *a;
    struct jbi_inflight *q;
    inflight_set *f;
    jbi_backend *b;
    uint32_t k;
    int kind, w, h, rgb24, pending;

    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    a = jb->api;
    if ((flags & ~(unsigned)(JB_SUBMIT_DEPTH | JB_SUBMIT_IDS)) != 0)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                            "jb_frame_submit: flags 0x%x are not JB_SUBMIT_DEPTH (1) and "
                            "JB_SUBMIT_IDS (2)",
                            flags);
    if (a->inflight == NULL) {
        a->inflight = jbi_calloc(&jb->alloc, 1, sizeof *a->inflight);
        if (a->inflight == NULL)
            return jbi_api_fail(jb, JB_ERROR_OUT_OF_MEMORY,
                                "jb_frame_submit: no memory for frames in flight");
    }
    q = a->inflight;
    if (q->submitted - q->taken >= JB_FRAMES_IN_FLIGHT)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                            "jb_frame_submit: %d frames are in flight already (take one with "
                            "jb_frame_get first)",
                            JB_FRAMES_IN_FLIGHT);
    k = q->submitted + 1;
    pending = (int)(q->submitted - q->taken);
    f = &q->set[(q->head_set + pending) % SETS];
    /* The plane asked for, as jb_frame_depth and jb_frame_ids give one:
       depths with depth export on and debug IDs off, IDs with debug IDs
       on. */
    kind = PLANE_NONE;
    if ((flags & JB_SUBMIT_DEPTH) && a->depth_export && !a->debug_ids)
        kind = PLANE_DEPTH;
    else if ((flags & JB_SUBMIT_IDS) && a->debug_ids)
        kind = PLANE_IDS;
    /* All the memory first, so that a failure takes nothing. */
    if (!jbi_frame_room(jb, "jb_frame_submit", &f->rgba, &f->rgba_bytes))
        return JB_ERROR_OUT_OF_MEMORY;
    if (kind != PLANE_NONE &&
        !jbi_plane_room(jb, "jb_frame_submit", kind == PLANE_DEPTH ? "depth" : "ID", &f->plane,
                        &f->plane_bytes))
        return JB_ERROR_OUT_OF_MEMORY;

    (void)jb_frame_stats(jb, &f->stats);
    f->proj_ok = jb_frame_projection(jb, &f->proj) == JB_OK;
    f->number = k;
    f->plane_kind = kind;
    f->mode = a->frame_alpha;
    f->device_lost = 0;
    if (kind == PLANE_IDS)
        jbi_debug_view_now(jb, &f->view);
    jbi_display_area(a->disp_w, a->disp_h, a->rgb24, &w, &h, &rgb24);
    f->rgb24 = rgb24;
    f->enabled = !a->display_off;
    b = jbi_context_backend(jb);
    f->on_device = !a->display_off && b->frame_submit != NULL &&
                   b->frame_submit(b, (q->head_slot + pending) % JBI_FRAME_SLOTS, a->disp_x,
                                   a->disp_y,
                                   a->disp_w, a->disp_h, a->rgb24, kind != PLANE_NONE);
    if (f->on_device) {
        int workers;

        /* A 24-bit picture's depth or ID bits: 0, as jb_frame_depth's
           (in front of everything); the backend reads no plane for it. */
        if (kind != PLANE_NONE && rgb24)
            memset(f->plane, 0, (size_t)w * jbi_scale(jb) * (size_t)h * jbi_scale(jb) * 4);
        /* The workers that widen it at the get made now, if they are to
           be, with room for the marks of its widening's chunks (fewer than
           8 a worker: display.c), so that jb_frame_get allocates nothing
           (it widens on the workers there are then, jbi_widen_rows_made,
           whatever the thread count has become). */
        (void)jbi_pool_reserve(jbi_api_pool(jb, &workers), INFLIGHT_CHUNKS);
    } else {
        /* Taken now, as jb_frame (and jb_frame_depth or jb_frame_ids) would
           take it: no memory is needed any more. */
        (void)jbi_frame_into(jb, "jb_frame_submit", &f->rgba, &f->rgba_bytes, &f->width,
                             &f->height);
        if (kind != PLANE_NONE) {
            int pw, ph;
            size_t n = jbi_plane_frame(jb, "jb_frame_submit", kind == PLANE_DEPTH ? "depth" : "ID",
                                       &f->plane, &f->plane_bytes, &pw, &ph);

            if (kind == PLANE_DEPTH)
                jbi_depth_floats(f->plane, n);
            else
                jbi_debug_ids(jb, (uint32_t *)f->plane, pw, ph);
        }
        /* The device failed by the end of it (before, or during any of its
           reads): one failed frame, whole, as jb_frame and the rest give
           on a failed device, never a part read before the failure with
           a part after it. */
        if (b->lost)
            failed_frame(f);
    }
    q->submitted = k;
    return JB_OK;
}

jb_result jb_frame_get(jb_context *jb, jb_frame_result *out)
{
    struct jbi_inflight *q;
    inflight_set *f;
    uint32_t k;

    if (out != NULL)
        memset(out, 0, sizeof *out);
    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    if (out == NULL)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "jb_frame_get: out is NULL");
    q = jb->api->inflight;
    if (q == NULL || q->submitted == q->taken)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                            "jb_frame_get: no frame in flight (jb_frame_submit first)");
    k = q->taken + 1;
    f = &q->set[q->head_set];
    if (f->on_device) {
        jbi_backend *b = jbi_context_backend(jb);
        unsigned opaque = f->mode == JB_FRAME_ALPHA_MASK ? 0u : 255u;
        uint32_t *zbits = f->plane_kind != PLANE_NONE && !f->rgb24 ? (uint32_t *)f->plane : NULL;
        int ran = b->frame_collect(b, q->head_slot, jbi_widen_rows_made, jb, opaque,
                                   f->rgba, zbits, &f->width, &f->height);
        size_t n = (size_t)f->width * (size_t)f->height;

        f->on_device = 0;
        if (!ran) {
            failed_frame(f); /* the backend failed: nothing was read */
        } else {
            if (f->rgb24)
                jbi_frame_rgba(f->rgba, n, JBI_SCANOUT_RGB24, 1, f->mode);
            if (f->plane_kind == PLANE_DEPTH)
                jbi_depth_floats(f->plane, n);
            else if (f->plane_kind == PLANE_IDS)
                jbi_debug_ids_at(&f->view, (uint32_t *)f->plane, f->width, f->height);
            f->device_lost = 0;
        }
    }
    /* Once the backend has failed, every frame still pending is a failed
       one, also one taken at its submit before the failure, as jb_frame
       gives then. */
    if (jbi_context_backend(jb)->lost && !f->device_lost)
        failed_frame(f);
    q->taken = k;
    q->head_set = (q->head_set + 1) % SETS;
    q->head_slot = (q->head_slot + 1) % JBI_FRAME_SLOTS;
    out->rgba = f->rgba;
    out->width = f->width;
    out->height = f->height;
    out->depth = f->plane_kind == PLANE_DEPTH ? (const float *)f->plane : NULL;
    out->ids = f->plane_kind == PLANE_IDS ? (const uint32_t *)f->plane : NULL;
    out->stats = &f->stats;
    out->projection = f->proj_ok ? &f->proj : NULL;
    out->number = f->number;
    out->device_lost = f->device_lost;
    return JB_OK;
}

int jb_frame_ready(jb_context *jb)
{
    struct jbi_inflight *q;
    const inflight_set *f;
    jbi_backend *b;

    if (jb == NULL || (q = jb->api->inflight) == NULL || q->submitted == q->taken)
        return 0;
    f = &q->set[q->head_set];
    if (!f->on_device)
        return 1;
    b = jbi_context_backend(jb);
    return b->frame_ready(b, q->head_slot) != 0;
}
