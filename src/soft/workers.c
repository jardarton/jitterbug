/*
 * Worker threads for the software backend's parallel rasterisation
 * (workers.h).
 *
 * An ordinary job runs fn(ctx, i) on every worker i, caller 0. Jobs
 * come in bursts (each flush of the primitive queue, a few per frame), so
 * idle workers spin for a short while on the job counter before sleeping
 * on a condition variable, and the caller spins before sleeping while it
 * waits for the others. Destroying the pool raises `stop` and wakes every
 * worker as a new job would; each sees it and returns, and is joined.
 *
 * An ordered job (jbi_pool_ordered) is a job of another kind: the caller
 * hands out chunks of items through a counter and merges their results in
 * order, and a worker joins in only if it wakes while chunks are left.
 * Independent integer jobs (jbi_pool_for) share that counter and
 * entry protocol, without marks, a merge or floating-point state.
 * Ordinary jobs have even generations and the others odd: a worker that
 * sees an odd generation counts itself in (active), and works only if
 * that very job is still open; the caller closes it when its items are
 * taken or merged and waits for the workers inside it, so it never waits
 * for a worker that has not started, and one that wakes after the job is
 * closed does nothing. Workers on an ordered job use the caller's floating-point
 * environment and restore their own afterwards.
 *
 * Built with JBI_NO_THREADS (CMake: JB_THREADS=OFF, as for the web build
 * unless JB_WASM_THREADS is on), the pool is the caller alone: it never
 * grows past one worker, runs every job on the calling thread, reports one
 * CPU, and nothing here includes a thread header or needs a thread
 * library.
 *
 * On Windows (_WIN32), threads use Win32 CreateThread, SRWLOCK and
 * CONDITION_VARIABLE directly so both MinGW-w64 and MSVC build with no
 * external pthread library. Elsewhere POSIX pthreads and C11 atomics are
 * used, emscripten's with JB_WASM_THREADS: its threads are Web Workers
 * from a pool the program makes before it starts (CMakeLists.txt), and on
 * a browser's main thread, which may not block, its mutex and condition
 * variable waits spin, so the caller's wait for the workers spins there
 * all the way, as it does here for its first SPIN rounds anyway.
 */
#if !defined(JBI_NO_THREADS) && !defined(_WIN32)
#define _GNU_SOURCE
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#endif
#include "soft/workers.h"

#include <limits.h>

/* The ordered job on the caller alone (workers.h): each chunk computed
   and its items merged, in order. */
static int ordered_serial(int count, int chunk, void (*work)(void *ctx, int worker, int first, int n),
                          int (*merge)(void *ctx, int item), void *ctx)
{
    int first, i, n;

    for (first = 0; first < count; first += n) {
        n = count - first < chunk ? count - first : chunk;
        work(ctx, 0, first, n);
        if (merge != NULL)
            for (i = first; i < first + n; ++i)
                if (merge(ctx, i) != 0)
                    return 1;
    }
    return 0;
}

static int chunk_of(int count, int chunk)
{
    return chunk < 1 ? 1 : chunk > count ? (count > 0 ? count : 1) : chunk;
}

#ifdef JBI_NO_THREADS

struct jbi_pool {
    jbi_allocator alloc; /* the pool's own memory */
};

int jbi_cpu_count(void)
{
    return 1;
}

int jbi_pool_can_grow(void)
{
    return 0;
}

jbi_pool *jbi_pool_create(const jbi_allocator *a)
{
    jbi_pool *p = jbi_calloc(a, 1, sizeof *p);

    if (p != NULL)
        p->alloc = *a;
    return p;
}

void jbi_pool_destroy(jbi_pool *p)
{
    jbi_allocator alloc;

    if (p == NULL)
        return;
    alloc = p->alloc;
    jbi_free(&alloc, p);
}

int jbi_pool_grow(jbi_pool *p, int count)
{
    (void)p;
    (void)count;
    return 1;
}

void jbi_pool_run(jbi_pool *p, void (*fn)(void *ctx, int index), void *ctx)
{
    (void)p;
    fn(ctx, 0);
}

void jbi_pool_for(jbi_pool *p, int workers, int count, void (*fn)(void *ctx, int i), void *ctx)
{
    (void)p;
    (void)workers;
    for (int i = 0; i < count; ++i)
        fn(ctx, i);
}

int jbi_pool_ordered(jbi_pool *p, int workers, int count, int chunk,
                     void (*work)(void *ctx, int worker, int first, int n),
                     int (*merge)(void *ctx, int item), void *ctx)
{
    (void)p;
    (void)workers;
    return count > 0 ? ordered_serial(count, chunk_of(count, chunk), work, merge, ctx) : 0;
}

#elif defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <fenv.h>

enum { SPIN = 4000 };

typedef struct {
    struct jbi_pool *pool;
    int index;
    unsigned start_generation; /* the last job before it started */
} Worker;

struct jbi_pool {
    jbi_allocator alloc; /* the pool's own memory */
    int count;           /* workers, the caller included */
    HANDLE threads[JBI_POOL_MAX];
    Worker workers[JBI_POOL_MAX];
    SRWLOCK lock;
    CONDITION_VARIABLE wake;
    CONDITION_VARIABLE done;
    volatile LONG generation;
    volatile LONG remaining;
    volatile LONG stop;
    int sleeping_caller;
    void (*job_fn)(void *ctx, int index);
    void *job_ctx;
    /* The ordered job (jbi_pool_ordered, below the platforms). */
    volatile LONG open;   /* its generation while it runs, else 0 */
    volatile LONG active; /* workers inside it */
    volatile LONG next;   /* the next chunk to hand out */
    volatile LONG halt;   /* a merge stopped it */
    volatile LONG *marks; /* a chunk's job serial once computed */
    int mark_cap;
    unsigned serial;
    int o_workers, o_count, o_chunk, o_chunks;
    void (*o_work)(void *ctx, int worker, int first, int n);
    void *o_ctx;
    fenv_t env;
};

typedef volatile LONG at_u;

#ifdef _MSC_VER
static inline unsigned w_load_acq(const volatile LONG *p)
{
    return (unsigned)ReadAcquire(p);
}

static inline LONG w_load_rlx(const volatile LONG *p)
{
    return ReadNoFence(p);
}

static inline void w_store_rel(volatile LONG *p, LONG v)
{
    WriteRelease(p, v);
}

static inline void w_store_rlx(volatile LONG *p, LONG v)
{
    WriteNoFence(p, v);
}

static inline LONG w_fetch_add_rel(volatile LONG *p, LONG v)
{
    return InterlockedExchangeAdd(p, v);
}

static inline LONG w_fetch_sub_acqrel(volatile LONG *p, LONG v)
{
    return InterlockedExchangeAdd(p, -v);
}
#else
static inline unsigned w_load_acq(const volatile LONG *p)
{
    return (unsigned)__atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static inline LONG w_load_rlx(const volatile LONG *p)
{
    return __atomic_load_n(p, __ATOMIC_RELAXED);
}

static inline void w_store_rel(volatile LONG *p, LONG v)
{
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}

static inline void w_store_rlx(volatile LONG *p, LONG v)
{
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
}

static inline LONG w_fetch_add_rel(volatile LONG *p, LONG v)
{
    return __atomic_fetch_add(p, v, __ATOMIC_RELEASE);
}

static inline LONG w_fetch_sub_acqrel(volatile LONG *p, LONG v)
{
    return __atomic_fetch_sub(p, v, __ATOMIC_ACQ_REL);
}
#endif

/* For the ordered job: acquire loads and release stores, a counter's
   fetch-and-add (the old value), and the sequentially consistent
   operations that keep a worker from entering a job the caller has
   closed: the worker's add to active then load of open, against the
   caller's store to open then load of active. */
static inline unsigned at_load(at_u *a)
{
    return w_load_acq(a);
}

static inline void at_store(at_u *a, unsigned v)
{
    w_store_rel(a, (LONG)v);
}

static inline unsigned at_add(at_u *a, unsigned v)
{
    return (unsigned)InterlockedExchangeAdd(a, (LONG)v);
}

static inline unsigned at_add_sc(at_u *a, unsigned v)
{
    return (unsigned)InterlockedExchangeAdd(a, (LONG)v); /* a full barrier */
}

static inline unsigned at_load_sc(at_u *a)
{
    return (unsigned)InterlockedCompareExchange(a, 0, 0);
}

static inline void at_store_sc(at_u *a, unsigned v)
{
    InterlockedExchange(a, (LONG)v);
}

static inline void cpu_relax(void)
{
    YieldProcessor();
}

static inline void yield_now(void)
{
    SwitchToThread();
}

/* The generation of a new job: even for an ordinary one, odd for an
   ordered one; published (workers woken) by publish. */
static unsigned next_generation(jbi_pool *p, int ordered)
{
    unsigned g = (unsigned)w_load_rlx(&p->generation) + 1;

    if ((g & 1u) != (unsigned)(ordered != 0))
        ++g;
    return g;
}

static void publish(jbi_pool *p, unsigned gen)
{
    AcquireSRWLockExclusive(&p->lock);
    w_store_rel(&p->generation, (LONG)gen);
    WakeAllConditionVariable(&p->wake);
    ReleaseSRWLockExclusive(&p->lock);
}

static void sharing_worker(jbi_pool *p, int index, unsigned gen);

static void finish_one(jbi_pool *p)
{
    if (w_fetch_sub_acqrel(&p->remaining, 1) == 1) {
        AcquireSRWLockExclusive(&p->lock);
        if (p->sleeping_caller)
            WakeConditionVariable(&p->done);
        ReleaseSRWLockExclusive(&p->lock);
    }
}

static DWORD WINAPI worker_main(LPVOID arg)
{
    Worker *w = arg;
    jbi_pool *p = w->pool;
    unsigned seen = w->start_generation;

    for (;;) {
        unsigned gen;
        int spins = 0;

        while ((gen = w_load_acq(&p->generation)) == seen) {
            if (++spins < SPIN) {
                YieldProcessor();
                continue;
            }
            AcquireSRWLockExclusive(&p->lock);
            while (w_load_acq(&p->generation) == seen)
                SleepConditionVariableSRW(&p->wake, &p->lock, INFINITE, 0);
            ReleaseSRWLockExclusive(&p->lock);
        }
        seen = gen;
        if (w_load_acq(&p->stop))
            break;
        if (gen & 1u) {
            sharing_worker(p, w->index, gen);
            continue;
        }
        p->job_fn(p->job_ctx, w->index);
        finish_one(p);
    }
    return 0;
}

int jbi_cpu_count(void)
{
    long n = (long)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);

    return n < 1 ? 1 : (int)n;
}

int jbi_pool_can_grow(void)
{
    return 1;
}

jbi_pool *jbi_pool_create(const jbi_allocator *a)
{
    jbi_pool *p = jbi_calloc(a, 1, sizeof *p);

    if (p == NULL)
        return NULL;
    p->alloc = *a;
    p->count = 1;
    InitializeSRWLock(&p->lock);
    InitializeConditionVariable(&p->wake);
    InitializeConditionVariable(&p->done);
    return p;
}

void jbi_pool_destroy(jbi_pool *p)
{
    jbi_allocator alloc;
    int i;

    if (p == NULL)
        return;
    if (p->count > 1) {
        w_store_rel(&p->stop, 1);
        AcquireSRWLockExclusive(&p->lock);
        w_fetch_add_rel(&p->generation, 1);
        WakeAllConditionVariable(&p->wake);
        ReleaseSRWLockExclusive(&p->lock);
        for (i = 1; i < p->count; ++i) {
            WaitForSingleObject(p->threads[i], INFINITE);
            CloseHandle(p->threads[i]);
        }
    }
    alloc = p->alloc;
    jbi_free(&alloc, (void *)p->marks);
    jbi_free(&alloc, p);
}

int jbi_pool_grow(jbi_pool *p, int count)
{
    if (count > JBI_POOL_MAX)
        count = JBI_POOL_MAX;
    if (count <= p->count)
        return count < 1 ? 1 : count;
    for (int i = p->count; i < count; ++i) {
        Worker *w = &p->workers[i];
        HANDLE h;

        w->pool = p;
        w->index = i;
        w->start_generation = (unsigned)w_load_rlx(&p->generation);
        h = CreateThread(NULL, 0, worker_main, w, 0, NULL);
        if (h == NULL) {
            count = i;
            break;
        }
        p->threads[i] = h;
        p->count = i + 1;
    }
    return p->count < count ? p->count : count;
}

void jbi_pool_run(jbi_pool *p, void (*fn)(void *ctx, int index), void *ctx)
{
    int spins = 0;

    if (p->count <= 1) {
        fn(ctx, 0);
        return;
    }
    p->job_fn = fn;
    p->job_ctx = ctx;
    w_store_rlx(&p->remaining, p->count - 1);
    publish(p, next_generation(p, 0));

    fn(ctx, 0);

    while ((LONG)w_load_acq(&p->remaining) > 0) {
        if (++spins < SPIN) {
            YieldProcessor();
            continue;
        }
        AcquireSRWLockExclusive(&p->lock);
        p->sleeping_caller = 1;
        while ((LONG)w_load_acq(&p->remaining) > 0)
            SleepConditionVariableSRW(&p->done, &p->lock, INFINITE, 0);
        p->sleeping_caller = 0;
        ReleaseSRWLockExclusive(&p->lock);
    }
}

#else

#include <fenv.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <unistd.h>

enum { SPIN = 4000 };

typedef struct {
    struct jbi_pool *pool;
    int index;
    unsigned start_generation; /* the last job before it started */
} Worker;

struct jbi_pool {
    jbi_allocator alloc; /* the pool's own memory */
    int count; /* workers, the caller included */
    pthread_t threads[JBI_POOL_MAX];
    Worker workers[JBI_POOL_MAX];
    pthread_mutex_t lock;
    pthread_cond_t wake;
    pthread_cond_t done;
    atomic_uint generation;
    atomic_int remaining;
    atomic_int stop;
    int sleeping_caller;
    void (*job_fn)(void *ctx, int index);
    void *job_ctx;
    /* The ordered job (jbi_pool_ordered, below the platforms). */
    atomic_uint open;   /* its generation while it runs, else 0 */
    atomic_uint active; /* workers inside it */
    atomic_uint next;   /* the next chunk to hand out */
    atomic_uint halt;   /* a merge stopped it */
    atomic_uint *marks; /* a chunk's job serial once computed */
    int mark_cap;
    unsigned serial;
    int o_workers, o_count, o_chunk, o_chunks;
    void (*o_work)(void *ctx, int worker, int first, int n);
    void *o_ctx;
    fenv_t env;
};

typedef atomic_uint at_u;

static inline void cpu_relax(void)
{
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__) && defined(__APPLE__)
    /* Apple Silicon executes `yield` as a 1-cycle no-op; `isb` pauses the
       pipeline (~8 ns on M4, matching x86 `pause`) and avoids hot speculative
       loads while spinning. */
    __asm__ __volatile__("isb" ::: "memory");
#elif defined(__aarch64__)
    __asm__ __volatile__("yield" ::: "memory");
#endif
}

static inline void yield_now(void)
{
    sched_yield();
}

/* For the ordered job: acquire loads and release stores, a counter's
   fetch-and-add (the old value), and the sequentially consistent
   operations that keep a worker from entering a job the caller has
   closed: the worker's add to active then load of open, against the
   caller's store to open then load of active. */
static inline unsigned at_load(at_u *a)
{
    return atomic_load_explicit(a, memory_order_acquire);
}

static inline void at_store(at_u *a, unsigned v)
{
    atomic_store_explicit(a, v, memory_order_release);
}

static inline unsigned at_add(at_u *a, unsigned v)
{
    return atomic_fetch_add_explicit(a, v, memory_order_acq_rel);
}

static inline unsigned at_add_sc(at_u *a, unsigned v)
{
    return atomic_fetch_add(a, v);
}

static inline unsigned at_load_sc(at_u *a)
{
    return atomic_load(a);
}

static inline void at_store_sc(at_u *a, unsigned v)
{
    atomic_store(a, v);
}

/* The generation of a new job: even for an ordinary one, odd for an
   ordered one; published (workers woken) by publish. */
static unsigned next_generation(jbi_pool *p, int ordered)
{
    unsigned g = atomic_load_explicit(&p->generation, memory_order_relaxed) + 1;

    if ((g & 1u) != (unsigned)(ordered != 0))
        ++g;
    return g;
}

static void publish(jbi_pool *p, unsigned gen)
{
    pthread_mutex_lock(&p->lock);
    atomic_store_explicit(&p->generation, gen, memory_order_release);
    pthread_cond_broadcast(&p->wake);
    pthread_mutex_unlock(&p->lock);
}

static void sharing_worker(jbi_pool *p, int index, unsigned gen);

static void finish_one(jbi_pool *p)
{
    if (atomic_fetch_sub_explicit(&p->remaining, 1, memory_order_acq_rel) == 1) {
        pthread_mutex_lock(&p->lock);
        if (p->sleeping_caller) {
            pthread_cond_signal(&p->done);
        }
        pthread_mutex_unlock(&p->lock);
    }
}

static void *worker_main(void *arg)
{
    Worker *w = arg;
    jbi_pool *p = w->pool;
    unsigned seen = w->start_generation;

    for (;;) {
        unsigned gen;
        int spins = 0;

        while ((gen = atomic_load_explicit(&p->generation, memory_order_acquire)) == seen) {
            if (++spins < SPIN) {
                cpu_relax();
                continue;
            }
            pthread_mutex_lock(&p->lock);
            while (atomic_load_explicit(&p->generation, memory_order_acquire) == seen) {
                pthread_cond_wait(&p->wake, &p->lock);
            }
            pthread_mutex_unlock(&p->lock);
        }
        seen = gen;
        if (atomic_load_explicit(&p->stop, memory_order_acquire))
            break;
        if (gen & 1u) {
            sharing_worker(p, w->index, gen);
            continue;
        }
        p->job_fn(p->job_ctx, w->index);
        finish_one(p);
    }
    return NULL;
}

int jbi_cpu_count(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);

    return n < 1 ? 1 : (int)n;
}

int jbi_pool_can_grow(void)
{
    return 1;
}

jbi_pool *jbi_pool_create(const jbi_allocator *a)
{
    jbi_pool *p = jbi_calloc(a, 1, sizeof *p);

    if (p == NULL)
        return NULL;
    p->alloc = *a;
    p->count = 1;
    if (pthread_mutex_init(&p->lock, NULL) != 0) {
        jbi_free(a, p);
        return NULL;
    }
    if (pthread_cond_init(&p->wake, NULL) != 0) {
        pthread_mutex_destroy(&p->lock);
        jbi_free(a, p);
        return NULL;
    }
    if (pthread_cond_init(&p->done, NULL) != 0) {
        pthread_cond_destroy(&p->wake);
        pthread_mutex_destroy(&p->lock);
        jbi_free(a, p);
        return NULL;
    }
    atomic_init(&p->generation, 0);
    atomic_init(&p->remaining, 0);
    atomic_init(&p->stop, 0);
    atomic_init(&p->open, 0);
    atomic_init(&p->active, 0);
    atomic_init(&p->next, 0);
    atomic_init(&p->halt, 0);
    return p;
}

void jbi_pool_destroy(jbi_pool *p)
{
    jbi_allocator alloc;
    int i;

    if (p == NULL)
        return;
    if (p->count > 1) {
        atomic_store_explicit(&p->stop, 1, memory_order_release);
        pthread_mutex_lock(&p->lock);
        atomic_fetch_add_explicit(&p->generation, 1, memory_order_release);
        pthread_cond_broadcast(&p->wake);
        pthread_mutex_unlock(&p->lock);
        for (i = 1; i < p->count; ++i)
            pthread_join(p->threads[i], NULL);
    }
    pthread_cond_destroy(&p->done);
    pthread_cond_destroy(&p->wake);
    pthread_mutex_destroy(&p->lock);
    alloc = p->alloc;
    jbi_free(&alloc, (void *)p->marks);
    jbi_free(&alloc, p);
}

int jbi_pool_grow(jbi_pool *p, int count)
{
#ifdef __APPLE__
    pthread_attr_t attr;
    int have_attr = 0;
#endif

    if (count > JBI_POOL_MAX) {
        count = JBI_POOL_MAX;
    }
    if (count <= p->count) {
        return count < 1 ? 1 : count;
    }
#ifdef __APPLE__
    /* Inherit the caller's QoS class (e.g. QOS_CLASS_USER_INTERACTIVE on
       iOS/macOS render threads) so worker threads are scheduled alongside
       the caller on performance cores rather than straggling on E-cores. */
    if (pthread_attr_init(&attr) == 0) {
        qos_class_t qos = qos_class_self();

        if (qos != QOS_CLASS_UNSPECIFIED)
            (void)pthread_attr_set_qos_class_np(&attr, qos, 0);
        have_attr = 1;
    }
#endif
    for (int i = p->count; i < count; ++i) {
        Worker *w = &p->workers[i];

        w->pool = p;
        w->index = i;
        w->start_generation = atomic_load_explicit(&p->generation, memory_order_relaxed);
#ifdef __APPLE__
        if (pthread_create(&p->threads[i], have_attr ? &attr : NULL, worker_main, w) != 0) {
#else
        if (pthread_create(&p->threads[i], NULL, worker_main, w) != 0) {
#endif
            count = i;
            break;
        }
        p->count = i + 1;
    }
#ifdef __APPLE__
    if (have_attr)
        pthread_attr_destroy(&attr);
#endif
    return p->count < count ? p->count : count;
}

void jbi_pool_run(jbi_pool *p, void (*fn)(void *ctx, int index), void *ctx)
{
    int spins = 0;

    if (p->count <= 1) {
        fn(ctx, 0);
        return;
    }
    p->job_fn = fn;
    p->job_ctx = ctx;
    atomic_store_explicit(&p->remaining, p->count - 1, memory_order_relaxed);
    publish(p, next_generation(p, 0));

    fn(ctx, 0);

    while (atomic_load_explicit(&p->remaining, memory_order_acquire) > 0) {
        if (++spins < SPIN) {
            cpu_relax();
            continue;
        }
        pthread_mutex_lock(&p->lock);
        p->sleeping_caller = 1;
        while (atomic_load_explicit(&p->remaining, memory_order_acquire) > 0) {
            pthread_cond_wait(&p->done, &p->lock);
        }
        p->sleeping_caller = 0;
        pthread_mutex_unlock(&p->lock);
    }
}

#endif /* JBI_NO_THREADS */

#ifndef JBI_NO_THREADS

/* Hands out and computes chunks on worker index until none is left or the
   job is halted, marking each one computed with the job's serial. */
static void ordered_chunks(jbi_pool *p, int index)
{
    for (;;) {
        unsigned c = at_add(&p->next, 1);
        int first, n;

        if (c >= (unsigned)p->o_chunks || at_load(&p->halt))
            return;
        first = (int)c * p->o_chunk;
        n = p->o_count - first < p->o_chunk ? p->o_count - first : p->o_chunk;
        p->o_work(p->o_ctx, index, first, n);
        at_store(&p->marks[c], p->serial);
    }
}

/* An independent job (o_work NULL): each index is taken once. */
static void independent_items(jbi_pool *p)
{
    for (;;) {
        unsigned i = at_add(&p->next, 1);

        if (i >= (unsigned)p->o_count)
            return;
        p->job_fn(p->job_ctx, (int)i);
    }
}

/* A worker that saw a shared job of generation gen: in only while that
   job is open (the caller waits for active to fall to 0 after closing
   it), and only as one of its first o_workers workers. */
static void sharing_worker(jbi_pool *p, int index, unsigned gen)
{
    at_add_sc(&p->active, 1);
    if (at_load_sc(&p->open) == gen && index < p->o_workers) {
        if (p->o_work == NULL) {
            independent_items(p);
        } else {
            fenv_t own;

            fegetenv(&own);
            fesetenv(&p->env);
            ordered_chunks(p, index);
            fesetenv(&own);
        }
    }
    at_add(&p->active, (unsigned)-1);
}

static void close_job(jbi_pool *p)
{
    at_store_sc(&p->open, 0);
    if (at_load_sc(&p->active) != 0) {
        /* Workers inside are finishing one item or chunk; one that comes in
           from now on finds the job closed. */
        int spins = 0;

        do {
            if (spins < SPIN) {
                ++spins;
                cpu_relax();
            } else {
                yield_now();
            }
        } while (at_load(&p->active) != 0);
    }
}

void jbi_pool_for(jbi_pool *p, int workers, int count, void (*fn)(void *ctx, int i), void *ctx)
{
    unsigned gen;

    if (p == NULL || p->count <= 1 || workers <= 1 || count <= 1) {
        for (int i = 0; i < count; ++i)
            fn(ctx, i);
        return;
    }
    p->job_fn = fn;
    p->job_ctx = ctx;
    p->o_workers = workers < p->count ? workers : p->count;
    p->o_count = count;
    p->o_work = NULL;
    at_store(&p->next, 0);
    gen = next_generation(p, 1);
    at_store_sc(&p->open, gen);
    publish(p, gen);
    independent_items(p);
    close_job(p);
}

/* Room for n chunk marks (kept between jobs); 0 without memory. */
static int marks_fit(jbi_pool *p, int n)
{
    at_u *m;
    int cap;

    if (n <= p->mark_cap)
        return 1;
    cap = p->mark_cap > 0 ? p->mark_cap : 64;
    while (cap < n)
        cap = cap > INT_MAX / 2 ? n : cap * 2;
    m = (at_u *)jbi_calloc(&p->alloc, (size_t)cap, sizeof *m);
    if (m == NULL)
        return 0;
    jbi_free(&p->alloc, (void *)p->marks);
    p->marks = m;
    p->mark_cap = cap;
    p->serial = 0; /* the new marks are all 0 */
    return 1;
}

int jbi_pool_ordered(jbi_pool *p, int workers, int count, int chunk,
                     void (*work)(void *ctx, int worker, int first, int n),
                     int (*merge)(void *ctx, int item), void *ctx)
{
    unsigned gen, serial;
    int chunks, m = 0, stopped = 0;

    if (count <= 0)
        return 0;
    chunk = chunk_of(count, chunk);
    chunks = count / chunk + (count % chunk != 0);
    if (p == NULL || p->count <= 1 || workers <= 1 || chunks <= 1 || !marks_fit(p, chunks))
        return ordered_serial(count, chunk, work, merge, ctx);
    if (++p->serial == 0) {
        /* Round the serials: no mark may keep an old job's. */
        int i;

        for (i = 0; i < p->mark_cap; ++i)
            at_store(&p->marks[i], 0);
        p->serial = 1;
    }
    serial = p->serial;
    p->o_workers = workers < p->count ? workers : p->count;
    p->o_count = count;
    p->o_chunk = chunk;
    p->o_chunks = chunks;
    p->o_work = work;
    p->o_ctx = ctx;
    fegetenv(&p->env);
    at_store(&p->next, 0);
    at_store(&p->halt, 0);
    gen = next_generation(p, 1);
    at_store_sc(&p->open, gen);
    publish(p, gen);

    while (m < count) {
        int c = m / chunk, spins = 0;

        if (at_load(&p->marks[c]) == serial) {
            int end = count - c * chunk > chunk ? c * chunk + chunk : count;

            if (merge == NULL) {
                m = end;
                continue;
            }
            for (; m < end; ++m)
                if (merge(ctx, m) != 0) {
                    stopped = 1;
                    break;
                }
            if (stopped)
                break;
            continue;
        }
        {
            unsigned k = at_add(&p->next, 1);

            if (k < (unsigned)chunks) {
                int first = (int)k * chunk;

                work(ctx, 0, first, count - first < chunk ? count - first : chunk);
                at_store(&p->marks[k], serial);
                continue;
            }
        }
        /* Every chunk is out: wait for the one item m is in. */
        while (at_load(&p->marks[c]) != serial) {
            if (spins < SPIN) {
                ++spins;
                cpu_relax();
            } else {
                yield_now();
            }
        }
    }
    at_store(&p->halt, 1);
    close_job(p);
    return stopped;
}

#endif

int jbi_threads_wanted(int threads)
{
    if (threads <= 0) {
        /* auto: the CPUs there are, up to 16. Even at 1x, rasterising in
           parallel halves the frame time. */
        threads = jbi_cpu_count();
        if (threads > JBI_THREADS_AUTO)
            threads = JBI_THREADS_AUTO;
    }
    if (threads > JBI_THREADS_MAX)
        threads = JBI_THREADS_MAX;
    return threads < 1 ? 1 : threads;
}
