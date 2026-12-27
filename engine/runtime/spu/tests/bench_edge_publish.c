/* Micro-benchmark of the Edge table's publish path: threads publish items the way the Edge native does at a vertex PUT (a
 * revoke of the PUT range, then a combined commit with the same range) and the cost per item is printed for the locked table
 * (PS3_EDGE_PUB_APPEND=0, with the console's prefilters) and the append table (=1).
 *
 *   bench_edge_publish <threads> <items per thread> [revoke_ratio]
 *
 * A host's cache coherence is much cheaper than the console's, so the figures say how much work the paths do, not what the
 * console will measure; the count of shared read-modify-write operations per item is the figure to carry over. The ring upload is
 * not part of the measurement (the allocation is 64 bytes), so the numbers are the table bookkeeping alone. A separate thread
 * turns the frames, as the renderer does. */
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../spu_edge_gpu.c"

enum {
    RING_BYTES = 128u << 20,
    ALLOCATION_BYTES = 64u,
    THREAD_SPAN = 0x01000000u,
    ADDRESS_BASE = 0x20000000u,
    ITEM_STRIDE = 0x2000u,
    ITEM_NEED = 5000u,
    FRAME_TICK_MICROSECONDS = 150,
    MAX_THREADS = 8
};

typedef struct {
    unsigned index, items;
    int revoke_first;
    uint64_t cpu_ns, wall_ns;
    _Atomic int* start_gate;
} Worker;

static uint64_t clock_ns(clockid_t clock)
{
    struct timespec ts;
    clock_gettime(clock, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static _Atomic int frames_stop;

static void* frame_main(void* unused)
{
    (void)unused;
    while (!atomic_load_explicit(&frames_stop, memory_order_acquire)) {
        usleep(FRAME_TICK_MICROSECONDS);
        spu_egpu_frame();
    }
    return NULL;
}

static void* worker_main(void* raw)
{
    Worker* worker = raw;
    while (!atomic_load_explicit(worker->start_gate, memory_order_acquire)) sched_yield();
    const uint64_t wall_before = clock_ns(CLOCK_MONOTONIC), cpu_before = clock_ns(CLOCK_THREAD_CPUTIME_ID);
    const uint32_t window = ADDRESS_BASE + worker->index * THREAD_SPAN;
    for (unsigned i = 0; i < worker->items; i++) {
        const uint32_t ea0 = window + (i % (THREAD_SPAN / ITEM_STRIDE)) * ITEM_STRIDE;
        if (worker->revoke_first) spu_egpu_revoke_range(ea0, ea0 + ITEM_NEED, 0);
        uint32_t word_offset, generation;
        if (!spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation)) continue;
        spu_egpu_item item = { .ea0 = ea0, .need = ITEM_NEED, .fmt = 1, .numv = ITEM_NEED / 20u, .hdr = word_offset, .gen = generation };
        spu_egpu_publish_put(&item, ea0, ea0 + ITEM_NEED);
    }
    worker->wall_ns = clock_ns(CLOCK_MONOTONIC) - wall_before;
    worker->cpu_ns = clock_ns(CLOCK_THREAD_CPUTIME_ID) - cpu_before;
    return NULL;
}

static void run(const char* append_setting, unsigned threads, unsigned items, int revoke_first, uint8_t* ring)
{
    setenv("PS3RECOMP_EDGE_GPUSKIN", "1", 1);
    setenv("PS3_EDGE_PUT_BATCH", "1", 1);
    setenv("PS3_EDGE_PAGE_FILTER", "1", 1);
    setenv("PS3_EDGE_READ_REUSE", "1", 1);
    setenv("PS3_EDGE_LIVE_CELLS", "1", 1);
    setenv("PS3_EDGE_REGISTRY_INDEX", "1", 1);
    setenv("PS3_EDGE_PUB_APPEND", append_setting, 1);
    fflush(stderr);
    spu_egpu_set_ring(ring, RING_BYTES);
    _Atomic int gate = 0;
    pthread_t ids[MAX_THREADS];
    Worker workers[MAX_THREADS];
    for (unsigned i = 0; i < threads; i++) {
        workers[i] = (Worker){ .index = i, .items = items, .revoke_first = revoke_first, .start_gate = &gate };
        pthread_create(&ids[i], NULL, worker_main, &workers[i]);
    }
    atomic_store(&frames_stop, 0);
    pthread_t frame_thread;
    pthread_create(&frame_thread, NULL, frame_main, NULL);
    atomic_store_explicit(&gate, 1, memory_order_release);
    uint64_t cpu = 0, wall = 0;
    for (unsigned i = 0; i < threads; i++) {
        pthread_join(ids[i], NULL);
        cpu += workers[i].cpu_ns;
        wall += workers[i].wall_ns;
    }
    atomic_store_explicit(&frames_stop, 1, memory_order_release);
    pthread_join(frame_thread, NULL);
    spu_egpu_fold_stats();
    const double total_items = (double)threads * items;
    printf("%-8s threads=%u items/thread=%u revoke_first=%d: %7.0f ns cpu per item, %7.0f ns wall per item (published %llu, table_full %llu)\n",
           spu_egpu_publish_mode_name(), threads, items, revoke_first, cpu / total_items, wall / total_items,
           (unsigned long long)g_spu_egpu_stats.published, (unsigned long long)g_spu_egpu_stats.table_full);
    memset(&g_spu_egpu_stats, 0, sizeof g_spu_egpu_stats);
}

int main(int argc, char** argv)
{
    const unsigned threads = argc > 1 ? (unsigned)atoi(argv[1]) : 4u;
    const unsigned items = argc > 2 ? (unsigned)atoi(argv[2]) : 100000u;
    const int revoke_first = argc > 3 ? atoi(argv[3]) : 1;
    if (threads == 0 || threads > MAX_THREADS) return 2;
    uint8_t* ring = calloc(1, RING_BYTES);
    if (!ring) return 2;
    for (int repeat = 0; repeat < 3; repeat++) {
        run("0", threads, items, revoke_first, ring);
        run("1", threads, items, revoke_first, ring);
    }
    return 0;
}
