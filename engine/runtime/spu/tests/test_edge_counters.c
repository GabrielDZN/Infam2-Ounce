/* SPU_EGPU_COUNT: a call site's remembered slot serves only the counter and table epoch it was bound to; the resident working-set
 * figure counts exactly the slots used in the last four generations and says when a set was held.
 *
 * Build and run (host), from engine/runtime/spu/tests:
 *   cc -std=gnu11 -O2 -mavx2 -pthread -I../../../include -I../../platform -I../../ppu -I../../memory -I../../../libs/video \
 *      test_edge_counters.c -o t -lm && ./t */
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include "../spu_edge_gpu.c"

enum { THREADS = 6, ROUNDS = 200000, COUNTERS = 3, RING_BYTES = 128u << 20 };

static unsigned long long s_counters[COUNTERS];

static void add_one(unsigned which) { SPU_EGPU_COUNT(&s_counters[which], 1); }

static void *adder(void *unused)
{
    (void)unused;
    for (unsigned i = 0; i < ROUNDS; i++) add_one(i % COUNTERS);
    return NULL;
}

static void check(int ok, const char *what)
{
    if (ok) return;
    printf("test_edge_counters: FAIL %s\n", what);
    exit(1);
}

int main(void)
{
    spu_egpu_record_configure(SPU_EGPU_RECORD_ON, 0, 0, NULL);
    pthread_t thread[THREADS];
    for (unsigned t = 0; t < THREADS; t++) pthread_create(&thread[t], NULL, adder, NULL);
    for (unsigned t = 0; t < THREADS; t++) pthread_join(thread[t], NULL);
    spu_egpu_counters_publish();
    for (unsigned c = 0; c < COUNTERS; c++)
        check(s_counters[c] == (unsigned long long)THREADS * ((ROUNDS + COUNTERS - 1 - c) / COUNTERS),
              "one call site with a changing counter");

    static unsigned long long first, second;
    spu_egpu_counter_site site = {0};
    spu_egpu_counter_add_at(&site, &first, 5);
    spu_egpu_counters_release_targets();
    spu_egpu_counter_add_batched(&second, 7);
    spu_egpu_counter_add_at(&site, &first, 5);
    spu_egpu_counter_add_at(&site, &first, 5);
    spu_egpu_counters_publish();
    check(first == 15, "count after a new epoch");
    check(second == 7, "another counter after a new epoch");

    setenv("PS3RECOMP_EDGE_GPUSKIN", "1", 1);
    setenv("PS3_EDGE_RESIDENT", "1", 1);
    setenv("PS3_EDGE_PACKED", "1", 1);
    setenv("PS3_EDGE_DENSE", "1", 1);
    setenv("PS3_EDGE_PRESSURE", "1", 1);
    uint8_t *ring = calloc(RING_BYTES, 1);
    spu_egpu_set_ring(ring, RING_BYTES);
    eg_mesh_cache *cache = s_upload.cache;
    check(cache != NULL, "resident cache");
    check(s_pressure == 1, "pressure mode is still on with the larger cache");
    check(cache->set_count == 64 && cache->start == RING_BYTES - (16u << 20), "64 sets, 16 MiB at the ring's end");
    const uint32_t gen = 100;
    const unsigned ages[] = {0, 3, 4, 50};
    for (unsigned i = 0; i < 4; i++)
        cache->sets[i].slots[0] = (eg_mesh){ .count = 1, .blocks = (uint8_t)(i + 1), .last_gen = gen - ages[i] };
    unsigned skipped = 9;
    check(eg_mesh_working_set(cache, gen, &skipped) == 3u * MESH_DENSE_BLOCK && skipped == 0, "ages 0 and 3 counted, 4 and 50 not");
    cache->sets[1].busy = 1;
    check(eg_mesh_working_set(cache, gen, &skipped) == MESH_DENSE_BLOCK && skipped == 1, "a held set is skipped and said so");
    check(cache->sets[1].busy == 1, "a held set stays held");
    cache->sets[1].busy = 0;
    printf("test_edge_counters: ALL PASS\n");
    return 0;
}
