/*
 * pool_ordered: the worker pool's ordered job (src/soft/workers.h,
 * jbi_pool_ordered) on its own.
 *
 * Thousands of jobs of random sizes (none at all included), chunk sizes
 * and worker counts, most too small for a woken worker to find anything
 * left, some stopped by a merge part of the way, some with no merge at
 * all, with independent (jbi_pool_for) and ordinary jobs (jbi_pool_run)
 * between them, and the pool grown from 2 workers to 8 as they go.
 * Every item must be computed once by one worker, chunk by chunk as the
 * job hands them out, and merged once, in order, on the calling thread,
 * after its chunk was computed; a stopped job must merge nothing after
 * the item that stopped it and say so; each ordinary job must run on
 * every worker. Workers must compute in the caller's floating-point
 * rounding mode where the host lets it be set (fesetround), and keep
 * their own for ordinary jobs. The same jobs run on a NULL pool, which
 * computes and merges everything on the caller.
 */
#include <fenv.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "soft/workers.h"

enum { MAX_ITEMS = 600, JOBS = 6000 };

static int checks, failures;

static void check(const char *what, long long got, long long want)
{
    ++checks;
    if (got != want && ++failures <= 20)
        printf("FAIL %s: got %lld, want %lld\n", what, got, want);
}

typedef struct {
    int count, chunk, stop_at;
    int computed[MAX_ITEMS]; /* how many times */
    uint32_t value[MAX_ITEMS];
    int worker[MAX_ITEMS];
    int merged, last, early; /* items merged; the last; merged before computed */
    int spin;
    float third[MAX_ITEMS]; /* 1 / 3 in the worker's rounding mode */
} job;

static uint32_t value_of(int i)
{
    uint32_t h = (uint32_t)i * 2654435761u;

    return h ^ (h >> 15);
}

static void work(void *ctx, int worker, int first, int n)
{
    job *j = ctx;
    volatile float one = 1.0f, three = 3.0f;
    int i, k;

    for (i = first; i < first + n; ++i) {
        volatile uint32_t sink = 0;

        for (k = 0; k < j->spin; ++k)
            sink += (uint32_t)k;
        (void)sink;
        ++j->computed[i];
        j->value[i] = value_of(i);
        j->worker[i] = worker;
        j->third[i] = one / three;
    }
}

static int merge(void *ctx, int item)
{
    job *j = ctx;

    if (item != j->last + 1)
        check("merged in order", item, j->last + 1);
    if (j->computed[item] != 1 || j->value[item] != value_of(item))
        ++j->early;
    j->last = item;
    ++j->merged;
    return item == j->stop_at;
}

typedef struct {
    int ran[JBI_POOL_MAX];
    float third[JBI_POOL_MAX];
} plain;

static void plain_fn(void *ctx, int index)
{
    plain *p = ctx;
    volatile float one = 1.0f, three = 3.0f;

    ++p->ran[index];
    p->third[index] = one / three;
}

static uint64_t rng = 0x9e3779b97f4a7c15ull;

static int below(int n)
{
    rng = rng * 6364136223846793005ull + 1442695040888963407ull;
    return (int)((rng >> 33) % (uint64_t)n);
}

static job jb;

/* Integer jobs may run anywhere. Reuse the same storage straight after
   each return, mixing all three kinds of job and varying worker counts. */
static void independent(void *ctx, int i)
{
    job *j = ctx;

    ++j->computed[i];
    j->value[i] = value_of(i) ^ (uint32_t)j->count;
}

static void independent_job(jbi_pool *p, int workers, int count)
{
    memset(&jb, 0, sizeof jb);
    jb.count = count;
    jbi_pool_for(p, workers, count, independent, &jb);
    for (int i = 0; i < count; ++i) {
        check("independent item computed once", jb.computed[i], 1);
        check("independent result ready", jb.value[i], value_of(i) ^ (uint32_t)count);
    }
    if (count < MAX_ITEMS)
        check("past independent job", jb.computed[count], 0);
}

/* One ordered job on pool p (or NULL) with workers workers, checked; with
   no merge (as jb_frame's widening runs) every item must be computed by
   the time it returns. */
static void one_job(jbi_pool *p, int workers, int rounding, float want_third)
/* rounding: the caller's mode is not the default (for the message) */
{
    int i, got, want_merged, merging = below(4) != 0;

    memset(&jb, 0, sizeof jb);
    jb.count = below(5) == 0 ? below(4) : 1 + below(MAX_ITEMS);
    jb.chunk = below(10);              /* 0 means 1 */
    jb.stop_at = merging && below(3) == 0 ? below(MAX_ITEMS) : -1;
    jb.spin = below(4) == 0 ? below(2000) : 0;
    jb.last = -1;
    (void)rounding;
    got = jbi_pool_ordered(p, workers, jb.count, jb.chunk, work, merging ? merge : NULL, &jb);
    if (!merging) {
        check("no merge: not stopped", got, 0);
        check("no merge: nothing merged", jb.merged, 0);
        for (i = 0; i < jb.count; ++i) {
            check("no merge: computed once", jb.computed[i], 1);
            if (memcmp(&jb.third[i], &want_third, sizeof want_third) != 0)
                check("no merge: caller's rounding mode", 1, 0);
        }
        return;
    }
    want_merged = jb.stop_at >= 0 && jb.stop_at < jb.count ? jb.stop_at + 1 : jb.count;
    check("stopped", got, jb.stop_at >= 0 && jb.stop_at < jb.count);
    check("items merged", jb.merged, want_merged);
    check("merged before computed", jb.early, 0);
    for (i = 0; i < jb.count; ++i) {
        if (jb.computed[i] > 1)
            check("computed once", jb.computed[i], 1);
        if (i < want_merged) {
            check("computed", jb.computed[i], 1);
            if (jb.worker[i] < 0 || jb.worker[i] >= (workers > 0 ? workers : 1))
                check("worker in range", jb.worker[i], 0);
            if (memcmp(&jb.third[i], &want_third, sizeof want_third) != 0)
                check("caller's rounding mode", 1, 0);
        }
    }
}

int main(void)
{
    jbi_allocator a;
    jbi_pool *p;
    int n, workers, i, k, modes = 0;
    volatile float one = 1.0f, three = 3.0f;
    float nearest = one / three, downward = nearest;
    plain pl;

    memset(&a, 0, sizeof a); /* calloc and free */
    p = jbi_pool_create(&a);
    if (p == NULL) {
        printf("FAIL no pool\n");
        return 1;
    }
    workers = jbi_pool_can_grow() ? 8 : 1;
    n = jbi_pool_grow(p, workers > 2 ? 2 : workers);
    check("workers started", n, workers > 2 ? 2 : workers);
    /* Nothing to do: no call of either. */
    memset(&jb, 0, sizeof jb);
    jb.last = -1;
    check("no items: not stopped", jbi_pool_ordered(p, workers, 0, 3, work, merge, &jb), 0);
    check("no items: nothing computed or merged", jb.merged + jb.computed[0], 0);
#ifdef FE_DOWNWARD
    if (fesetround(FE_DOWNWARD) == 0) {
        downward = one / three;
        modes = downward != nearest;
        fesetround(FE_TONEAREST);
    }
#endif
    for (k = 0; k < JOBS; ++k) {
        int use_down = modes && below(4) == 0;

        if (k % 1000 == 999 && n < workers) {
            /* More workers between jobs: they join the next ones. */
            int more = n + 2 < workers ? n + 2 : workers;

            check("workers grown", jbi_pool_grow(p, more), more);
            n = more;
        }
        int w = 1 + below(workers + 2); /* sometimes more than the pool has */

#ifdef FE_DOWNWARD
        if (use_down)
            fesetround(FE_DOWNWARD);
#endif
        one_job(k % 7 == 6 ? NULL : p, w, use_down, use_down ? downward : nearest);
        independent_job(k % 11 == 0 ? NULL : p, w, k % 3 ? k % 17 : k % (MAX_ITEMS + 1));
        if (below(3) == 0) {
            /* Workers in their own mode again; the caller in its. */
            memset(&pl, 0, sizeof pl);
            jbi_pool_run(p, plain_fn, &pl);
            for (i = 0; i < n; ++i) {
                float want = i == 0 && use_down ? downward : nearest;

                check("ordinary job ran on every worker", pl.ran[i], 1);
                if (memcmp(&pl.third[i], &want, sizeof want) != 0)
                    check("a worker's own rounding mode", i, -1);
            }
        }
#ifdef FE_DOWNWARD
        if (use_down)
            fesetround(FE_TONEAREST);
#endif
    }
    jbi_pool_destroy(p);
    printf("pool_ordered: %d workers, %d jobs, rounding modes %s; %d checks, %d failures\n", n,
           JOBS, modes ? "checked" : "not settable here", checks, failures);
    return failures != 0;
}
