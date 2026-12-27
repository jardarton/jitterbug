/*
 * The workers of the friendly level's own parallel work (api.h,
 * jbi_api_pool): a mesh draw's faces (draw3d.c) and jb_frame's widening
 * (display.c). Faces are merged in order (jbi_pool_ordered), bands of
 * pixels are independent (jbi_pool_for). Both give the same results
 * with any number of workers, one included.
 *
 * A backend with workers of its own (backend.h, pool: the software one)
 * lends them: they are idle between the backend's calls, and the work here
 * runs inside the friendly calls, never during one of the backend's. For a
 * backend without (Vulkan, whose drawing is on the device), the context
 * makes a pool of its own, as many workers as the backend's thread count
 * says (jbi_threads: jb_config.threads, one per CPU up to 16 for 0), when
 * something first wants one, and keeps it until jb_destroy; it grows when
 * the count does and never shrinks. A pool that cannot be made, or threads
 * that will not start, leave the work on the calling thread (or on those
 * that did start), with nothing logged: the results are the same.
 *
 * The tests' knobs (jbi_api_parallel_test) make every mesh draw parallel
 * in chunks of a chosen size, poison the GTE between faces, and shrink the
 * workers' capture scratch.
 */
#include "api/api.h"
#include "soft/workers.h"

jbi_pool *jbi_api_pool(jb_context *jb, int *workers)
{
    struct jbi_api *a = jb->api;
    jbi_backend *b = jb->backend;
    int want, got;

    *workers = 1;
    if (b->pool != NULL)
        return b->pool(b, workers);
    want = jbi_threads(jb);
    if (want <= 1 || !jbi_pool_can_grow())
        return NULL;
    /* pool_tried: the most workers asked for so far; a pool that could
       not be made, or threads that would not start, are tried again only
       for more. */
    if (a->pool == NULL) {
        if (a->pool_tried >= want)
            return NULL;
        a->pool = jbi_pool_create(&jb->alloc);
        if (a->pool == NULL) {
            a->pool_tried = want;
            return NULL;
        }
        a->pool_tried = 0;
    }
    if (want > a->pool_tried) {
        a->pool_tried = want;
        a->pool_workers = jbi_pool_grow(a->pool, want);
    }
    got = a->pool_workers < want ? a->pool_workers : want;
    if (got <= 1)
        return NULL;
    *workers = got;
    return a->pool;
}

jbi_pool *jbi_api_pool_made(jb_context *jb, int *workers)
{
    struct jbi_api *a = jb->api;
    jbi_backend *b = jb->backend;
    int want, got;

    *workers = 1;
    if (b->pool != NULL)
        return b->pool(b, workers);
    want = jbi_threads(jb);
    if (a->pool == NULL || want <= 1)
        return NULL;
    got = a->pool_workers < want ? a->pool_workers : want;
    if (got <= 1)
        return NULL;
    *workers = got;
    return a->pool;
}

void jbi_api_pool_free(jb_context *jb)
{
    jbi_pool_destroy(jb->api->pool);
    jb->api->pool = NULL;
    jb->api->pool_workers = 0;
    jb->api->pool_tried = 0;
}

void jbi_api_parallel_test(jb_context *jb, int min_faces, int chunk, int poison, int rec_max)
{
    jb->api->par_min_faces = min_faces;
    jb->api->par_chunk = chunk;
    jb->api->par_poison = poison;
    jb->api->par_rec_max = rec_max;
}
