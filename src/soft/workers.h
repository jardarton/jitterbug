/*
 * A pool of worker threads for the software backend's parallel
 * rasterisation (soft.c) and the friendly level's parallel geometry and
 * frame widening (src/api: draw3d.c, display.c), and the one place that
 * includes a platform thread header (workers.c).
 *
 * A pool belongs to one backend (or, for a backend without one, to the
 * context: src/api/pool.c) and is driven from one thread at a time.
 * Pools are independent of each other.
 *
 * With JBI_NO_THREADS (JB_THREADS=OFF) the same interface is a pool that
 * is always the calling thread alone: jbi_cpu_count is 1 and
 * jbi_pool_grow never starts a thread (it returns 1).
 */
#ifndef JBI_SOFT_WORKERS_H
#define JBI_SOFT_WORKERS_H

#include "core/alloc.h"

typedef struct jbi_pool jbi_pool;

/* The host's online CPUs. */
int jbi_cpu_count(void);

/* Whether this build can start threads at all (0 with JBI_NO_THREADS). */
int jbi_pool_can_grow(void);

/*
 * The rasterising threads a request for `threads` means (jbi_config), at
 * least 1: 0 or less is one per CPU up to 16, and no request gets more
 * than 64. The software backend starts that many where the build can
 * (jbi_pool_can_grow); a backend without a pool reports the same count
 * for the same request, which the trace replayer and determinism_threads
 * check.
 */
enum { JBI_THREADS_AUTO = 16, JBI_THREADS_MAX = 64 };
int jbi_threads_wanted(int threads);

/* A pool of one worker, the calling thread, in memory from a (copied);
   NULL without memory. */
jbi_pool *jbi_pool_create(const jbi_allocator *a);

/* Stops and joins every worker thread, and frees the pool. Call between
   jobs. NULL is ignored. */
void jbi_pool_destroy(jbi_pool *p);

/*
 * Grows the pool to count workers (the caller is one of them; at most
 * JBI_POOL_MAX). It never shrinks; a job gives the extra workers nothing to
 * do. Returns count, or fewer if threads cannot be started. Call between
 * jobs.
 */
enum { JBI_POOL_MAX = 64 };
int jbi_pool_grow(jbi_pool *p, int count);

/* Runs fn(ctx, i) for every worker i of the pool, i = 0 on the calling
   thread, and returns when all have finished. */
void jbi_pool_run(jbi_pool *p, void (*fn)(void *ctx, int index), void *ctx);

/* Independent integer jobs. Call fn(ctx, i) exactly once for each
   i in [0, count), in any order, on the caller and up to workers - 1
   helpers. Each takes the next index when free. No allocation, floating
   point environment changes or wait for helpers that have yet to start.
   A NULL pool or one worker runs the indices in order on the caller. */
void jbi_pool_for(jbi_pool *p, int workers, int count, void (*fn)(void *ctx, int i), void *ctx);

/*
 * An ordered job: items 0..count-1, handed out in chunks of chunk items
 * (at least 1) to the calling thread and to those of the pool's first
 * `workers` workers (the caller included) that wake while the job runs.
 * work(ctx, worker, first, n) computes items first..first+n-1 on worker
 * `worker` (0: the caller), which only it touches meanwhile. merge(ctx,
 * item), on the calling thread alone and in item order, takes each item
 * once its chunk is computed (NULL: nothing to take); a merge that
 * returns not 0 stops the job: no chunk is handed out after it, chunks
 * already being computed are finished, and no item after it is merged.
 * The caller computes chunks itself while the next item to merge is not
 * ready, so a worker that has not woken by the time the items run out
 * never takes part, and the job never waits for one to start: only for
 * chunks a worker has taken. Workers compute in the caller's
 * floating-point environment (fegetenv, fesetenv), and keep their own
 * otherwise.
 *
 * With one worker (the caller alone, a NULL pool, JBI_NO_THREADS), or
 * without memory for the job's chunk marks, every chunk is computed and
 * merged in order on the caller: the same calls of work for the same
 * chunks, and of merge for the same items, in an order a merged item
 * never tells apart. Returns 1 when a merge stopped the job, else 0.
 */
int jbi_pool_ordered(jbi_pool *p, int workers, int count, int chunk,
                     void (*work)(void *ctx, int worker, int first, int n),
                     int (*merge)(void *ctx, int item), void *ctx);

/* Room made now for the marks of ordered jobs of up to `chunks` chunks,
   so that such a job allocates nothing (jb_frame_get's widening); 1, or
   0 without memory (a job then runs serially, as above). And whether an
   ordered job of count items in chunks of chunk runs without making room
   (1), or would allocate (0: the caller then runs it serially). */
int jbi_pool_reserve(jbi_pool *p, int chunks);
int jbi_pool_has_room(const jbi_pool *p, int count, int chunk);

#endif
