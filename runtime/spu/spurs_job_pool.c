#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE   /* sched_setaffinity, CPU_SET: lane placement */
#endif
#include "spurs_job_pool.h"
#include "../platform/thread_name.h"
#include "spurs_job_ls.h"
#include "../platform/win32_compat.h"
#include "ps3emu/ps3_ftrace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

extern void spurs_job_set_spu_num(uint32_t);
extern uint32_t spurs_job_get_spu_num(void);
extern int spurs_job_idle_step(void);
typedef struct Batch {
    uint32_t first, stride, chain;
    unsigned count, next, remaining;
    int first_index;
    spurs_pool_job_fn run;
    struct Batch* next_batch;
    uint64_t queued_ns, finished_ns;
    const SpursPoolRange* ranges;
    unsigned range_count;
    /* Sequence state. finished, not remaining == 0, releases the owner:
     * between stages remaining is 0 while the last completer prepares the
     * next stage in range_buf, which lives in the owner's stack Batch. */
    int finished;
    spurs_pool_next_fn next_stage;
    void* context;
    SpursPoolRange range_buf[32];
} Batch;
static struct {
    SRWLOCK admission;
    HANDLE threads[8];
    unsigned workers;        /* lanes = virtual SPU ids 1..workers */
    unsigned thread_count;   /* workers + helpers */
    int dynamic;
    SRWLOCK token_lock;
    CONDITION_VARIABLE token_free;
    unsigned token_busy;
    uint32_t instance;
    int initialized;
    /* Idle workers sample stopping, head and borrowed_lanes without the
     * queue lock. All concurrent writes must pair with those atomic reads.
     * Only the locked path may dereference a batch or claim a lane. */
    int stopping;
    Batch* head;
    Batch* tail;
    unsigned active_batches;
    unsigned busy_lanes, borrowed_lanes;
    int caller_help;
} pool;
/* The queue is exclusively locked, including at the stage barrier. On
 * macOS let pthread_cond_wait release and reacquire that same mutex instead
 * of passing through the SRW emulation and a second mutex per condition.
 * Admission and dynamic lane tokens have separate synchronization. */
#ifdef __APPLE__
static pthread_mutex_t queue_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t work_ready = PTHREAD_COND_INITIALIZER;
static pthread_cond_t done_ready = PTHREAD_COND_INITIALIZER;
static inline void queue_lock(void) { pthread_mutex_lock(&queue_mutex); }
static inline void queue_unlock(void) { pthread_mutex_unlock(&queue_mutex); }
static inline void queue_wait(pthread_cond_t* cv) { pthread_cond_wait(cv, &queue_mutex); }
static inline void queue_broadcast(pthread_cond_t* cv) { pthread_cond_broadcast(cv); }
#else
static SRWLOCK queue_mutex = SRWLOCK_INIT;
static CONDITION_VARIABLE work_ready = CONDITION_VARIABLE_INIT;
static CONDITION_VARIABLE done_ready = CONDITION_VARIABLE_INIT;
static inline void queue_lock(void) { AcquireSRWLockExclusive(&queue_mutex); }
static inline void queue_unlock(void) { ReleaseSRWLockExclusive(&queue_mutex); }
static inline void queue_wait(CONDITION_VARIABLE* cv) {
    SleepConditionVariableSRW(cv, &queue_mutex, INFINITE, 0);
}
static inline void queue_broadcast(CONDITION_VARIABLE* cv) { WakeAllConditionVariable(cv); }
#endif

static _Thread_local int in_worker;
static _Thread_local unsigned t_lane_token, t_lane_preferred;
/* Dynamic lane ids (SPURS_POOL_HELPERS): with more workers than ids, a job
 * binds an id only when it first needs one (spurs_job_bind_lane), and the
 * worker loop returns it after the job; at most one job holds an id. */
int spurs_job_pool_lane_dynamic(void) { return in_worker && pool.dynamic; }
uint32_t spurs_job_pool_lane_acquire(void)
{
    if (!in_worker || !pool.dynamic) return spurs_job_get_spu_num();
    if (t_lane_token) return t_lane_token;
    AcquireSRWLockExclusive(&pool.token_lock);
    unsigned id = 0;
    for (;;) {
        if (!(pool.token_busy & (1u << t_lane_preferred))) id = t_lane_preferred;
        else for (unsigned n = 1; n <= pool.workers && !id; ++n)
            if (!(pool.token_busy & (1u << n))) id = n;
        if (id) break;
        SleepConditionVariableSRW(&pool.token_free, &pool.token_lock, INFINITE, 0);
    }
    pool.token_busy |= 1u << id;
    ReleaseSRWLockExclusive(&pool.token_lock);
    t_lane_token = id;
    spurs_job_set_spu_num(id);
    return id;
}
void spurs_job_pool_lane_release(void)
{
    if (!t_lane_token) return;
    AcquireSRWLockExclusive(&pool.token_lock);
    pool.token_busy &= ~(1u << t_lane_token);
    ReleaseSRWLockExclusive(&pool.token_lock);
    WakeConditionVariable(&pool.token_free);
    t_lane_token = 0;
}

/* Caller holds the queue lock. A submitting thread may claim its own tail batch;
 * remove it without changing the order of other ready batches. */
static unsigned claim(Batch* batch)
{
    unsigned index = batch->next++;
    if (batch->next == batch->count) {
        Batch* previous = NULL;
        for (Batch* at = pool.head; at != batch; at = at->next_batch) previous = at;
        if (previous) previous->next_batch = batch->next_batch;
        else __atomic_store_n(&pool.head, batch->next_batch, __ATOMIC_RELEASE);
        if (pool.tail == batch) pool.tail = previous;
    }
    return index;
}

int spurs_job_pool_ranges_valid(const SpursPoolRange* ranges, unsigned range_count,
                                unsigned* total)
{
    if (!ranges || !range_count || range_count > 32) return 0;
    unsigned count = 0;
    for (unsigned n = 0; n < range_count; ++n) {
        const SpursPoolRange* r = &ranges[n];
        if (!r->count || !r->stride ||
            (uint64_t)r->first + (uint64_t)r->count * r->stride > 0x100000000ull ||
            r->first_index < 0 || r->count > 0x7fffffffu - (unsigned)r->first_index ||
            r->count > 0x7fffffffu - count) return 0;
        count += r->count;
    }
    *total = count;
    return 1;
}

/* Caller holds the queue lock; the batch is not queued. */
static void enqueue(Batch* batch)
{
    batch->next_batch = NULL;
    if (pool.tail) pool.tail->next_batch = batch;
    else __atomic_store_n(&pool.head, batch, __ATOMIC_RELEASE);
    pool.tail = batch;
}

/* Caller holds the queue lock and has just completed one job of batch. The owner
 * may return as soon as finished is set (and the lock is dropped), so nothing
 * here touches the batch after that store. */
static void complete(Batch* batch)
{
    if (--batch->remaining) return;
    if (batch->next_stage) {
        /* Every callback of this stage has returned: all workers that ran
         * one decremented remaining under this lock first. The batch is
         * fully claimed, so it is out of the queue; nothing else uses it. */
        queue_unlock();
        unsigned ranges = batch->next_stage(batch->context, batch->range_buf), count = 0;
        if (ranges && !spurs_job_pool_ranges_valid(batch->range_buf, ranges, &count))
            abort(); /* the continuation broke its contract */
        queue_lock();
        if (ranges) {
            const SpursPoolRange* r = batch->range_buf;
            batch->first = r->first; batch->stride = r->stride; batch->first_index = r->first_index;
            batch->ranges = r; batch->range_count = ranges;
            batch->count = batch->remaining = count; batch->next = 0;
            if (batch->queued_ns) batch->queued_ns = ps3_ft_now();
            enqueue(batch); /* at the tail: other chains keep their turn */
            queue_broadcast(&work_ready);
            return;
        }
    }
    if (batch->queued_ns) batch->finished_ns = ps3_ft_now();
    batch->finished = 1;
    --pool.active_batches;
    queue_broadcast(&done_ready);
}

static void execute(Batch* batch, unsigned index)
{
    for (unsigned n = 0; n < batch->range_count; ++n) {
        const SpursPoolRange* range = &batch->ranges[n];
        if (index < range->count) {
            batch->run(range->first + index * range->stride,
                       range->first_index + (int)index, range->stride, batch->chain);
            return;
        }
        index -= range->count;
    }
    abort(); /* claim() cannot produce an index outside validated ranges */
}

static unsigned logical_processors(void)
{
#ifdef _WIN32
    return (unsigned)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
#else
    const long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (unsigned)n : 1u;
#endif
}

/* A chain separated by SYNCs arrives as many short stages (Buzz's studio:
 * ~165 per frame, ~14 jobs each), so lanes go idle at every stage boundary.
 * Sleeping on the condition variable there costs an OS wake-up per lane per
 * stage, so an idle lane first polls for new work. SPURS_POOL_SPIN_US=n sets
 * the bound in us (0: sleep at once) and is used as given. Unset, it is 1000
 * with 12+ logical processors and off below: polling lanes occupy cores that
 * smaller CPUs need for the guest PPU, RSX and audio threads. */
static uint64_t spin_ticks(void)
{
    static uint64_t ticks = UINT64_MAX;
    if (ticks == UINT64_MAX) {
        const char* e = getenv("SPURS_POOL_SPIN_US");
        LARGE_INTEGER f; QueryPerformanceFrequency(&f);
        const unsigned cpus = logical_processors();
        const int automatic = !e || !*e;
        const long us = automatic ? (cpus >= 12 ? 1000 : 0) : atol(e);
        ticks = us > 0 && us <= 100000 ? (uint64_t)f.QuadPart * (uint64_t)us / 1000000u : 0;
        fprintf(stderr, "[job-pool] idle lanes poll %ld us before sleeping (%s, %u logical processors)\n",
                ticks ? us : 0L, automatic ? "automatic" : "SPURS_POOL_SPIN_US", cpus);
    }
    return ticks;
}

/* Lock-free hint only: the caller re-checks under the queue lock. */
static void spin_for_work(unsigned lane_bit)
{
    const uint64_t ticks = spin_ticks();
    if (!ticks) return;
    LARGE_INTEGER start, now;
    QueryPerformanceCounter(&start);
    for (;;) {
        for (int n = 0; n < 32; ++n) {
            if ((__atomic_load_n(&pool.head, __ATOMIC_ACQUIRE) &&
                 !(__atomic_load_n(&pool.borrowed_lanes, __ATOMIC_RELAXED) & lane_bit)) ||
                __atomic_load_n(&pool.stopping, __ATOMIC_RELAXED))
                return;
            YieldProcessor();
        }
        QueryPerformanceCounter(&now);
        if ((uint64_t)(now.QuadPart - start.QuadPart) >= ticks) return;
    }
}

/* Lane placement (SPURS_POOL_PIN: 1 on, 0 off; default on only for four
 * physical cores with two threads each, i.e. the Steam Deck). Lane n runs on
 * the first logical CPU of physical core n-1, so the geometry lanes never
 * share a core with each other and the other game threads float on the SMT
 * siblings. Deck, answer reveal (geometry bound): 27.3 vs 26.5 FPS; menu
 * unchanged. Helpers and non-Linux hosts are not pinned. */
#if defined(__linux__)
#include <sched.h>
static int pool_lane_cpu(unsigned lane)
{
    static int cpus[64], ncores = -1, enabled = -1;
    if (ncores < 0) {
        int logical = 0, n = 0;
        for (int c = 0; c < 64; ++c) {
            char path[96]; snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", c);
            FILE* f = fopen(path, "r"); if (!f) break;
            int first = -1; if (fscanf(f, "%d", &first) != 1) first = -1; fclose(f);
            ++logical;
            if (first == c && n < 64) cpus[n++] = c;     /* first thread of its core */
        }
        ncores = n;
        const char* e = getenv("SPURS_POOL_PIN");
        enabled = e && *e ? e[0] == '1' : (n == 4 && logical == 8);
        if (enabled) fprintf(stderr, "[job-pool] lanes pinned one per physical core (%d cores, %d logical)\n", n, logical);
    }
    if (!enabled || !lane || (int)lane > ncores) return -1;
    return cpus[lane - 1];
}
#endif

static DWORD WINAPI job_worker(LPVOID argument)
{
    const unsigned lane_bit = 1u << (unsigned)(uintptr_t)argument;
    in_worker = 1;
    t_lane_preferred = ((unsigned)(uintptr_t)argument - 1u) % pool.workers + 1u;
    spurs_job_set_spu_num(t_lane_preferred);
#if defined(__linux__)
    if ((unsigned)(uintptr_t)argument <= pool.workers) {
        const int cpu = pool_lane_cpu((unsigned)(uintptr_t)argument);
        if (cpu >= 0) { cpu_set_t set; CPU_ZERO(&set); CPU_SET(cpu, &set); sched_setaffinity(0, sizeof set, &set); }
    }
#endif
    for (;;) {
        spin_for_work(lane_bit);
        /* No queued work: do idle job-staging work first (spurs_job.c). */
        while (!__atomic_load_n(&pool.head, __ATOMIC_ACQUIRE) &&
               !__atomic_load_n(&pool.stopping, __ATOMIC_RELAXED) && spurs_job_idle_step()) {}
        queue_lock();
        while (!pool.stopping && (!pool.head || (pool.borrowed_lanes & lane_bit)))
            queue_wait(&work_ready);
        if (pool.stopping) {
            queue_unlock();
            spurs_job_release_thread_context();
            return 0;
        }
        Batch* batch = pool.head;
        unsigned index = claim(batch);
        pool.busy_lanes |= lane_bit;
        queue_unlock();

        if (!index && batch->queued_ns)
            ps3_ft_span(PS3_FT_POOL_READY, GetCurrentThreadId(), batch->chain,
                        batch->first, batch->queued_ns, ps3_ft_now());
        execute(batch, index);
        spurs_job_pool_lane_release();

        queue_lock();
        pool.busy_lanes &= ~lane_bit;
        complete(batch);
        queue_unlock();
    }
}

int spurs_job_pool_run(uint32_t instance, unsigned nspus, unsigned workers,
                       uint32_t first, unsigned count, uint32_t stride,
                       uint32_t chain, int first_index, spurs_pool_job_fn run)
{
    SpursPoolRange range = {first, stride, count, first_index};
    return spurs_job_pool_run_ranges(instance, nspus, workers, &range, 1, chain, run);
}

int spurs_job_pool_run_ranges(uint32_t instance, unsigned nspus, unsigned workers,
                              const SpursPoolRange* ranges, unsigned range_count,
                              uint32_t chain, spurs_pool_job_fn run)
{
    return spurs_job_pool_run_sequence(instance, nspus, workers, ranges, range_count,
                                       chain, run, NULL, NULL);
}

int spurs_job_pool_run_sequence(uint32_t instance, unsigned nspus, unsigned workers,
                                const SpursPoolRange* ranges, unsigned range_count,
                                uint32_t chain, spurs_pool_job_fn run,
                                spurs_pool_next_fn next, void* context)
{
    unsigned count = 0;
    if (in_worker || !run || !instance || !chain || !workers || workers > 5 ||
        nspus <= workers || !spurs_job_pool_ranges_valid(ranges, range_count, &count)) return 0;
    AcquireSRWLockExclusive(&pool.admission);
    if (!pool.initialized) {
        pool.initialized = 1;
        pool.instance = instance;
        const char* help = getenv("SPURS_POOL_CALLER_HELP");
        pool.caller_help = help && help[0] && help[0] != '0';
        (void)spin_ticks();   /* read once, before any lane polls */
        unsigned helpers = 0;
        { const char* e = getenv("SPURS_POOL_HELPERS");
          if (e && *e && !pool.caller_help) helpers = (unsigned)atoi(e);
          if (helpers > 3) helpers = 3; }
        pool.workers = workers;
        pool.thread_count = 0;
        for (unsigned n = 0; n < workers + helpers; ++n) {
            HANDLE thread = CreateThread(NULL, 1024 * 1024, job_worker,
                                          (LPVOID)(uintptr_t)(n + 1), 0, NULL);
            if (!thread) break;
            if (n < workers) ps3_set_thread_name(thread, "SPURS pool lane %u", n + 1);
            else ps3_set_thread_name(thread, "SPURS pool helper %u", n + 1 - workers);
            pool.threads[pool.thread_count++] = thread;
        }
        if (pool.thread_count < workers) pool.workers = pool.thread_count;
        pool.dynamic = pool.thread_count > pool.workers;
        fprintf(stderr, "[job-pool] instance=%08X workers=%u virtual-SPUs=1..%u (0 reserved) helpers=%u\n",
                instance, pool.workers, pool.workers, pool.thread_count - pool.workers);
    }
    if (pool.instance != instance || !pool.workers || pool.workers > workers ||
        pool.workers >= nspus) {
        ReleaseSRWLockExclusive(&pool.admission);
        return 0;
    }
    Batch batch = {ranges[0].first, ranges[0].stride, chain, count, 0, count,
                   ranges[0].first_index, run, NULL,
                   PS3_FT_ON() ? ps3_ft_now() : 0, 0, ranges, range_count, 0, NULL, NULL, {{0}}};
    /* A borrowing caller would have to run continuations itself; keep that
     * diagnostic mode on single stages. */
    if (next && !pool.caller_help) {
        memcpy(batch.range_buf, ranges, range_count * sizeof *ranges);
        batch.ranges = batch.range_buf;
        batch.next_stage = next;
        batch.context = context;
    }
    queue_lock();
    enqueue(&batch);
    ++pool.active_batches;
    /* Borrow an ID only while its dedicated worker is idle. The ID, not the
     * OS thread, owns Edge rings/RSX labels. Never add a fifth geometry lane
     * or use the service lane 0. A caller only executes its own chain. */
    unsigned lane = 0, saved_lane = 0;
    if (pool.caller_help) {
        for (unsigned n = 1; n <= pool.workers; ++n)
            if (!((pool.busy_lanes | pool.borrowed_lanes) & (1u << n))) { lane = n; break; }
        if (lane) {
            __atomic_store_n(&pool.borrowed_lanes, pool.borrowed_lanes | (1u << lane), __ATOMIC_RELAXED);
            saved_lane = spurs_job_get_spu_num();
            spurs_job_set_spu_num(lane);
            in_worker = 1;
        }
    }
    queue_broadcast(&work_ready);
    /* Admission protects initialization/enqueue only, not execution. Ready
     * lists from other chains can fill idle lanes while this list's last
     * job finishes. The caller's stack Batch lives until remaining is zero. */
    ReleaseSRWLockExclusive(&pool.admission);
    while (lane && batch.next < batch.count) {
        unsigned index = claim(&batch);
        queue_unlock();
        if (!index && batch.queued_ns)
            ps3_ft_span(PS3_FT_POOL_READY, GetCurrentThreadId(), batch.chain,
                        batch.first, batch.queued_ns, ps3_ft_now());
        execute(&batch, index);
        queue_lock();
        complete(&batch);
    }
    if (lane) {
        spurs_job_set_spu_num(saved_lane);
        in_worker = 0;
        __atomic_store_n(&pool.borrowed_lanes, pool.borrowed_lanes & ~(1u << lane), __ATOMIC_RELAXED);
        queue_broadcast(&work_ready);
    }
    while (!batch.finished)
        queue_wait(&done_ready);
    queue_unlock();
    if (batch.finished_ns)
        ps3_ft_span(PS3_FT_POOL_JOIN, GetCurrentThreadId(), batch.chain,
                    batch.first, batch.finished_ns, ps3_ft_now());
    return 1;
}

void spurs_job_pool_shutdown(void)
{
    AcquireSRWLockExclusive(&pool.admission);
    queue_lock();
    while (pool.active_batches)
        queue_wait(&done_ready);
    __atomic_store_n(&pool.stopping, 1, __ATOMIC_RELAXED);
    queue_broadcast(&work_ready);
    queue_unlock();
    for (unsigned n = 0; n < pool.thread_count; ++n) {
        WaitForSingleObject(pool.threads[n], INFINITE);
        CloseHandle(pool.threads[n]);
        pool.threads[n] = NULL;
    }
    pool.workers = 0;
    pool.thread_count = 0;
    pool.dynamic = 0;
    pool.instance = 0;
    pool.initialized = 0;
    __atomic_store_n(&pool.stopping, 0, __ATOMIC_RELAXED);
    ReleaseSRWLockExclusive(&pool.admission);
}
