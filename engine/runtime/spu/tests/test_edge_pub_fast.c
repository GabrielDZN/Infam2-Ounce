/* Host test of the Edge registry's publish path, PS3_EDGE_PUB_FAST=0 and 1: several publisher threads, a reader, a thread that revokes
 * ranges, a thread that holds the table lock for a while at a time (so publishers have to stage), and the frame turnover.
 * Checked while they run:
 *   - an item a publisher has finished publishing is found by every later lookup, newest stamp first, whole and with its own fields;
 *   - a range revoked after publication is not found again, whether the item had reached the table or still sat in a staging slot;
 *   - the bounds the renderer reads cover every published item;
 *   - a full region refuses exactly the items beyond its capacity and gives back every writer pin;
 *   - frame turnover waits for staged items, and nothing is left staged or pinned at the end.
 * The registry source is included so the test can hold its lock and read its counters. */
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../spu_edge_gpu.c"

enum {
    RING_BYTES = 128u << 20,
    PUBLISHER_THREADS = 3,
    ITEMS_PER_PUBLISHER = 1000,
    ROUNDS_PER_ITEM = 2,
    ITEM_SLOTS = PUBLISHER_THREADS * ITEMS_PER_PUBLISHER,
    OUTPUT_BASE = 0x20000000u,
    OUTPUT_STRIDE = 0x1000u,
    OUTPUT_UNIT = 16u,
    OUTPUT_UNITS_MAX = 12u,
    ALLOCATION_BYTES = 64u,
    REVOKE_EVERY_NTH_ITEM = 7,
    STALL_MICROSECONDS = 300,
    STALL_GAP_MICROSECONDS = 50,
    FRAME_COUNT = 200,
    FRAME_GAP_MICROSECONDS = 1500,
    FRAME_SLOTS_PER_PUBLISHER = 1024,
    FRAME_ITEM_SLOTS = PUBLISHER_THREADS * FRAME_SLOTS_PER_PUBLISHER,
    WATCHDOG_SECONDS = 120,
    FULL_REGION_EXTRA_ITEMS = 100,
    REGION_FRAMES_MARGIN = 2,
    SETTLE_MICROSECONDS = 3000,
    SLOT_UNDER_REWRITE = 5
};

static uint32_t output_start(uint32_t slot) { return OUTPUT_BASE + slot * OUTPUT_STRIDE; }
static uint32_t output_bytes(uint32_t slot) { return OUTPUT_UNIT * (1u + slot % OUTPUT_UNITS_MAX); }
static uint32_t output_vertices(uint32_t slot) { return 7u + (slot * 2654435761u >> 24); }
static uint32_t output_format(uint32_t slot) { return 1u + slot % 2u; }

static _Atomic uint64_t newest_stamp[ITEM_SLOTS];
static _Atomic int revoked_slot[ITEM_SLOTS];
static _Atomic int rounds_done[ITEM_SLOTS];
static _Atomic int publishers_running;
static _Atomic int stop_background;
static _Atomic uint64_t reader_checks;

static void fail(const char* what, uint32_t slot)
{
    fprintf(stderr, "FAIL: %s (item slot %u)\n", what, slot);
    abort();
}

static void watchdog(int sig) { (void)sig; fputs("FAIL: watchdog, a thread is stuck\n", stderr); abort(); }

static void check_item_is_whole(const spu_egpu_item* found, uint32_t slot)
{
    if (found->ea0 != output_start(slot) || found->need != output_bytes(slot) || found->fmt != output_format(slot) ||
        found->numv != output_vertices(slot))
        fail("an item found by a lookup is not the item that was published", slot);
}

static int publish_item(uint32_t slot, int with_put_range, spu_egpu_item* published)
{
    uint32_t word_offset, generation;
    if (!spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation)) return 0;
    spu_egpu_item item = { .ea0 = output_start(slot), .need = output_bytes(slot), .fmt = output_format(slot),
                           .numv = output_vertices(slot), .hdr = word_offset, .gen = generation };
    const int accepted = with_put_range ? spu_egpu_publish_put(&item, item.ea0, item.ea0 + item.need) : spu_egpu_publish(&item);
    if (accepted) *published = item;
    return accepted;
}

typedef struct { uint32_t first_slot; } PublisherArgs;

static void* publisher_main(void* raw)
{
    const PublisherArgs* args = raw;
    for (int round = 0; round < ROUNDS_PER_ITEM; round++) {
        for (uint32_t i = 0; i < ITEMS_PER_PUBLISHER; i++) {
            const uint32_t slot = args->first_slot + i;
            spu_egpu_item published;
            if (!publish_item(slot, (int)((i + (uint32_t)round) & 1u), &published)) fail("a publication into an empty region was refused", slot);
            spu_egpu_item found;
            if (!spu_egpu_find(published.ea0, &found) || found.seq < published.seq)
                fail("the publisher's own lookup missed its published item", slot);
            check_item_is_whole(&found, slot);
            atomic_store_explicit(&newest_stamp[slot], published.seq, memory_order_release);
            atomic_store_explicit(&rounds_done[slot], round + 1, memory_order_release);
        }
    }
    atomic_fetch_sub(&publishers_running, 1);
    return NULL;
}

static void* reader_main(void* unused)
{
    (void)unused;
    uint32_t cursor = 1;
    while (atomic_load(&publishers_running) > 0) {
        cursor = cursor * 1664525u + 1013904223u;
        const uint32_t slot = (cursor >> 8) % ITEM_SLOTS;
        const uint64_t wanted = atomic_load_explicit(&newest_stamp[slot], memory_order_acquire);
        if (!wanted) continue;
        const uint32_t offset = (cursor >> 4) % output_bytes(slot);
        spu_egpu_item found;
        const int is_found = spu_egpu_find(output_start(slot) + offset, &found);
        atomic_fetch_add(&reader_checks, 1);
        if (atomic_load_explicit(&revoked_slot[slot], memory_order_acquire)) continue;
        if (!is_found) fail("a lookup missed an item published before it started", slot);
        if (found.seq < wanted) fail("a lookup returned an older item than the newest published", slot);
        check_item_is_whole(&found, slot);
        uint32_t bounds_lo, bounds_hi;
        spu_egpu_bounds(&bounds_lo, &bounds_hi);
        if (bounds_lo > found.ea0 || bounds_hi < found.ea0 + found.need) fail("the renderer's bounds do not cover a published item", slot);
    }
    return NULL;
}

static void* revoker_main(void* unused)
{
    (void)unused;
    uint32_t cursor = 7;
    while (atomic_load(&publishers_running) > 0) {
        cursor = cursor * 1664525u + 1013904223u;
        const uint32_t slot = (cursor >> 8) % ITEM_SLOTS;
        if (slot % REVOKE_EVERY_NTH_ITEM) continue;
        if (atomic_load_explicit(&rounds_done[slot], memory_order_acquire) != ROUNDS_PER_ITEM) continue;
        if (atomic_exchange(&revoked_slot[slot], 1)) continue;
        spu_egpu_revoke_range(output_start(slot), output_start(slot) + output_bytes(slot), 0);
        spu_egpu_item found;
        if (spu_egpu_find(output_start(slot), &found)) fail("a range still finds an item after it was revoked", slot);
        sched_yield();
    }
    return NULL;
}

static void* staller_main(void* unused)
{
    (void)unused;
    while (!atomic_load(&stop_background)) {
        pthread_mutex_lock(&s_mu);
        usleep(STALL_MICROSECONDS);
        pthread_mutex_unlock(&s_mu);
        usleep(STALL_GAP_MICROSECONDS);
    }
    return NULL;
}

static void set_registry_environment(int pub_fast, int registry_index)
{
    setenv("PS3RECOMP_EDGE_GPUSKIN", "1", 1);
    setenv("PS3_EDGE_LIVE_CELLS", "1", 1);
    setenv("PS3_EDGE_READ_REUSE", "1", 1);
    setenv("PS3_EDGE_PAGE_FILTER", "1", 1);
    setenv("PS3_EDGE_PUT_BATCH", "1", 1);
    setenv("PS3_EDGE_REGISTRY_INDEX", registry_index ? "1" : "0", 1);
    setenv("PS3_EDGE_PUB_FAST", pub_fast ? "1" : "0", 1);
    setenv("PS3_EDGE_PUB_APPEND", "0", 1);
}

static uint8_t* ring_storage;

static void reset_registry(int pub_fast, int registry_index)
{
    set_registry_environment(pub_fast, registry_index);
    spu_egpu_set_ring(ring_storage, RING_BYTES);
    memset(&g_spu_egpu_stats, 0, sizeof g_spu_egpu_stats);
    if (!spu_egpu_ready()) fail("the registry did not come up", 0);
}

static void assert_nothing_pending(void)
{
    egpu_lock();
    egpu_unlock();
    if (__atomic_load_n(&s_stage_ready, __ATOMIC_ACQUIRE) || __atomic_load_n(&s_stage_claimed, __ATOMIC_ACQUIRE))
        fail("an item is still staged after a thread took the lock", 0);
    for (uint32_t r = 0; r < s_nreg; r++)
        if (__atomic_load_n(&s_reg[r].writers, __ATOMIC_ACQUIRE)) fail("a writer pin was not given back", r);
}

static void final_lookup_of_every_item(uint32_t slots, int check_revoked)
{
    for (uint32_t slot = 0; slot < slots; slot++) {
        spu_egpu_item found;
        const int is_found = spu_egpu_find(output_start(slot), &found);
        if (atomic_load(&revoked_slot[slot]) && check_revoked) continue;
        if (!is_found) fail("an item is missing at the end", slot);
        if (found.seq != atomic_load(&newest_stamp[slot])) fail("the newest item of a slot is not the one found at the end", slot);
        check_item_is_whole(&found, slot);
    }
}

static void run_publishers_with_background(int pub_fast, int registry_index, int stall_the_lock)
{
    reset_registry(pub_fast, registry_index);
    memset(newest_stamp, 0, sizeof newest_stamp);
    memset(revoked_slot, 0, sizeof revoked_slot);
    memset(rounds_done, 0, sizeof rounds_done);
    atomic_store(&stop_background, 0);
    atomic_store(&publishers_running, PUBLISHER_THREADS);
    pthread_t publishers[PUBLISHER_THREADS], reader, revoker, staller;
    PublisherArgs args[PUBLISHER_THREADS];
    for (int i = 0; i < PUBLISHER_THREADS; i++) {
        args[i].first_slot = (uint32_t)i * ITEMS_PER_PUBLISHER;
        pthread_create(&publishers[i], NULL, publisher_main, &args[i]);
    }
    pthread_create(&reader, NULL, reader_main, NULL);
    pthread_create(&revoker, NULL, revoker_main, NULL);
    if (stall_the_lock) pthread_create(&staller, NULL, staller_main, NULL);
    for (int i = 0; i < PUBLISHER_THREADS; i++) pthread_join(publishers[i], NULL);
    pthread_join(reader, NULL);
    pthread_join(revoker, NULL);
    atomic_store(&stop_background, 1);
    if (stall_the_lock) pthread_join(staller, NULL);
    assert_nothing_pending();
    final_lookup_of_every_item(ITEM_SLOTS, 1);
    const uint64_t published = g_spu_egpu_stats.published;
    const uint64_t expected = (uint64_t)ITEM_SLOTS * ROUNDS_PER_ITEM;
    if (published != expected) fail("the published counter is not the number of accepted publications", (uint32_t)published);
    const uint32_t region = spu_egpu_gen() % s_nreg;
    if (s_reg[region].n != expected || (pub_fast && s_reg[region].reserved != expected)) fail("the region's count is not the number of publications", region);
    printf("  pub_fast=%d registry_index=%d stall=%d: %llu publications, %llu staged, %llu direct, %llu stage_full, %llu reader checks\n",
           pub_fast, registry_index, stall_the_lock, (unsigned long long)expected, (unsigned long long)s_pub_stats.staged,
           (unsigned long long)s_pub_stats.direct, (unsigned long long)s_pub_stats.stage_full, (unsigned long long)atomic_load(&reader_checks));
    if (pub_fast && stall_the_lock && !s_pub_stats.staged) fail("no publication was staged although the lock was held for long stretches", 0);
    if (!pub_fast && (s_pub_stats.staged || s_pub_stats.direct)) fail("the default path used the staging counters", 0);
}

static void test_full_region_refuses_exactly_the_overflow(int pub_fast, int hold_lock)
{
    assert(pub_fast || !hold_lock);
    reset_registry(pub_fast, 0);
    uint64_t accepted = 0, refused = 0;
    if (hold_lock) pthread_mutex_lock(&s_mu);
    const uint32_t attempts = EGPU_CAP + FULL_REGION_EXTRA_ITEMS;
    for (uint32_t i = 0; i < attempts; i++) {
        uint32_t word_offset, generation;
        if (!spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation)) fail("the ring ran out of room in the full-region test", i);
        spu_egpu_item item = { .ea0 = OUTPUT_BASE + i * OUTPUT_UNIT, .need = OUTPUT_UNIT, .fmt = 1, .numv = 1, .hdr = word_offset, .gen = generation };
        if (spu_egpu_publish(&item)) accepted++; else refused++;
        if (hold_lock && (i + 1) % STAGE_SLOTS == 0) {
            egpu_unlock();
            pthread_mutex_lock(&s_mu);
        }
    }
    if (hold_lock) egpu_unlock();
    assert_nothing_pending();
    const uint32_t region = spu_egpu_gen() % s_nreg;
    if (accepted != EGPU_CAP || refused != FULL_REGION_EXTRA_ITEMS) fail("a full region did not refuse exactly the overflow", (uint32_t)accepted);
    if (s_reg[region].n != EGPU_CAP) fail("the full region holds a different number of items than its capacity", s_reg[region].n);
    spu_egpu_item found;
    if (!spu_egpu_find(OUTPUT_BASE, &found) || !spu_egpu_find(OUTPUT_BASE + (EGPU_CAP - 1u) * OUTPUT_UNIT, &found))
        fail("an accepted item of the full region is not found", 0);
    if (spu_egpu_find(OUTPUT_BASE + EGPU_CAP * OUTPUT_UNIT, &found)) fail("a refused item is found", 0);
    uint32_t refused_offset, refused_generation;
    if (!spu_egpu_alloc(ALLOCATION_BYTES, &refused_offset, &refused_generation)) fail("no room for the refused publication", 0);
    spu_egpu_item overwriting = { .ea0 = OUTPUT_BASE, .need = OUTPUT_UNIT, .fmt = 1, .numv = 1, .hdr = refused_offset, .gen = refused_generation };
    if (spu_egpu_publish_put(&overwriting, OUTPUT_BASE, OUTPUT_BASE + OUTPUT_UNIT)) fail("a full region accepted an item", 0);
    if (spu_egpu_find(OUTPUT_BASE, &found)) fail("a refused publication did not revoke the item its PUT overwrote", 0);
    printf("  pub_fast=%d hold_lock=%d: %llu accepted, %llu refused, %llu staged\n", pub_fast, hold_lock, (unsigned long long)accepted,
           (unsigned long long)refused, (unsigned long long)s_pub_stats.staged);
    if (hold_lock && !s_pub_stats.staged) fail("nothing was staged although the thread held the lock", 0);
}

static _Atomic uint64_t frame_stamp[FRAME_ITEM_SLOTS];
static _Atomic uint32_t frame_generation[FRAME_ITEM_SLOTS];
static _Atomic uint64_t frame_checks, frame_publications, frame_refusals;

static void* frame_publisher_main(void* raw)
{
    const PublisherArgs* args = raw;
    uint32_t next = 0;
    while (atomic_load(&publishers_running) > 0) {
        const uint32_t slot = args->first_slot + next++ % FRAME_SLOTS_PER_PUBLISHER;
        uint32_t word_offset, generation;
        if (!spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation)) { sched_yield(); continue; }
        spu_egpu_item item = { .ea0 = output_start(slot), .need = output_bytes(slot), .fmt = output_format(slot), .numv = output_vertices(slot),
                               .hdr = word_offset, .gen = generation };
        /* A refused publication still revokes the range its PUT overwrote, so the slot is not checked from here until it is stamped again. */
        atomic_store_explicit(&frame_stamp[slot], 0, memory_order_release);
        if (!spu_egpu_publish_put(&item, item.ea0, item.ea0 + item.need)) { atomic_fetch_add(&frame_refusals, 1); continue; }
        atomic_fetch_add(&frame_publications, 1);
        atomic_store_explicit(&frame_generation[slot], item.gen, memory_order_relaxed);
        atomic_store_explicit(&frame_stamp[slot], item.seq, memory_order_release);
        spu_egpu_item found;
        const uint32_t generation_before = spu_egpu_gen();
        const int found_now = spu_egpu_find(item.ea0, &found);
        if (generation_before - item.gen + REGION_FRAMES_MARGIN < s_nreg && spu_egpu_gen() - item.gen + REGION_FRAMES_MARGIN < s_nreg &&
            (!found_now || found.seq < item.seq))
            fail("a published item was not found within its frame", slot);
        atomic_fetch_add(&frame_checks, 1);
    }
    return NULL;
}

static void* frame_reader_main(void* unused)
{
    (void)unused;
    uint32_t cursor = 3;
    while (atomic_load(&publishers_running) > 0) {
        cursor = cursor * 1664525u + 1013904223u;
        const uint32_t slot = (cursor >> 8) % FRAME_ITEM_SLOTS;
        const uint64_t wanted = atomic_load_explicit(&frame_stamp[slot], memory_order_acquire);
        if (!wanted) continue;
        const uint32_t generation = atomic_load_explicit(&frame_generation[slot], memory_order_relaxed);
        spu_egpu_item found;
        const uint32_t generation_before = spu_egpu_gen();
        const int is_found = spu_egpu_find(output_start(slot), &found);
        const uint32_t generation_after = spu_egpu_gen();
        if (generation_before - generation + REGION_FRAMES_MARGIN >= s_nreg || generation_after - generation + REGION_FRAMES_MARGIN >= s_nreg) continue;
        if (atomic_load_explicit(&frame_stamp[slot], memory_order_acquire) != wanted) continue;
        if (!is_found || found.seq < wanted) fail("the reader missed an item of a live frame", slot);
        check_item_is_whole(&found, slot);
        atomic_fetch_add(&frame_checks, 1);
    }
    return NULL;
}

static void test_frame_turnover_with_publishers(int pub_fast, int stall_the_lock)
{
    reset_registry(pub_fast, 1);
    memset(frame_stamp, 0, sizeof frame_stamp);
    atomic_store(&stop_background, 0);
    atomic_store(&publishers_running, PUBLISHER_THREADS);
    atomic_store(&frame_checks, 0);
    atomic_store(&frame_publications, 0);
    atomic_store(&frame_refusals, 0);
    pthread_t publishers[PUBLISHER_THREADS], reader, staller;
    PublisherArgs args[PUBLISHER_THREADS];
    for (int i = 0; i < PUBLISHER_THREADS; i++) {
        args[i].first_slot = (uint32_t)i * FRAME_SLOTS_PER_PUBLISHER;
        pthread_create(&publishers[i], NULL, frame_publisher_main, &args[i]);
    }
    pthread_create(&reader, NULL, frame_reader_main, NULL);
    if (stall_the_lock) pthread_create(&staller, NULL, staller_main, NULL);
    for (int frame = 0; frame < FRAME_COUNT; frame++) {
        usleep(FRAME_GAP_MICROSECONDS);
        spu_egpu_frame();
    }
    atomic_store(&publishers_running, 0);
    for (int i = 0; i < PUBLISHER_THREADS; i++) pthread_join(publishers[i], NULL);
    pthread_join(reader, NULL);
    atomic_store(&stop_background, 1);
    if (stall_the_lock) pthread_join(staller, NULL);
    assert_nothing_pending();
    printf("  pub_fast=%d stall=%d: %d frames, %llu publications (%llu refused: a thread was held up past its frame), %llu staged, %llu checks\n",
           pub_fast, stall_the_lock, FRAME_COUNT, (unsigned long long)atomic_load(&frame_publications),
           (unsigned long long)atomic_load(&frame_refusals), (unsigned long long)s_pub_stats.staged, (unsigned long long)atomic_load(&frame_checks));
    if (!atomic_load(&frame_publications)) fail("nothing was published during the frame test", 0);
}

static void test_a_staged_item_is_visible_to_every_reader_before_it_reaches_the_table(void)
{
    reset_registry(1, 0);
    pthread_mutex_lock(&s_mu);
    pthread_t publisher;
    PublisherArgs args = { .first_slot = 0 };
    uint32_t word_offset, generation;
    spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation);
    spu_egpu_item item = { .ea0 = output_start(0), .need = output_bytes(0), .fmt = output_format(0), .numv = output_vertices(0),
                           .hdr = word_offset, .gen = generation };
    (void)publisher; (void)args;
    const int accepted = spu_egpu_publish_put(&item, item.ea0, item.ea0 + item.need);
    if (!accepted) fail("a staged publication was refused", 0);
    if (!s_pub_stats.staged || s_reg[generation % s_nreg].n != 0) fail("the item was not staged while the lock was held", 0);
    uint32_t bounds_lo, bounds_hi;
    spu_egpu_bounds(&bounds_lo, &bounds_hi);
    if (bounds_lo > item.ea0 || bounds_hi < item.ea0 + item.need) fail("bounds taken while an item is staged do not cover it", 0);
    if (!egpu_stage_touches(item.ea0, (uint64_t)item.ea0 + 1u) || egpu_stage_touches(item.ea0 + OUTPUT_STRIDE, item.ea0 + 2u * OUTPUT_STRIDE))
        fail("the staging scan does not say what a staged item overlaps", 0);
    pthread_mutex_unlock(&s_mu);
    spu_egpu_item found;
    if (!spu_egpu_find(item.ea0, &found) || found.seq != item.seq) fail("a lookup after the lock was released missed the staged item", 0);
    assert_nothing_pending();
    printf("  one staged item: bounds and scans cover it while the lock is held, a lookup finds it after\n");
}

static void test_frame_turnover_drains_a_staged_item_of_the_region_it_closes(void)
{
    reset_registry(1, 0);
    uint32_t word_offset, generation;
    if (!spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation)) fail("no room for the pinned writer", 0);
    spu_egpu_item item = { .ea0 = output_start(0), .need = output_bytes(0), .fmt = output_format(0), .numv = output_vertices(0),
                           .hdr = word_offset, .gen = generation };
    for (uint32_t turn = 1; turn < s_nreg; turn++) spu_egpu_frame();
    pthread_mutex_lock(&s_mu);
    if (!spu_egpu_publish_put(&item, item.ea0, item.ea0 + item.need)) fail("a publication into the oldest live region was refused", 0);
    pthread_mutex_unlock(&s_mu);
    if (!s_pub_stats.staged) fail("the item was not staged", 0);
    if (__atomic_load_n(&s_reg[generation % s_nreg].writers, __ATOMIC_ACQUIRE) != 1u) fail("a staged item does not hold its writer pin", 0);
    spu_egpu_frame();
    assert_nothing_pending();
    spu_egpu_item found;
    if (spu_egpu_find(item.ea0, &found)) fail("an item of a retired region is found", 0);
    printf("  frame turnover applied the staged item of the region it closed, and nothing is pinned or staged after\n");
}

typedef struct { uint32_t lo, hi; } RevokeArguments;

static void* revoke_range_main(void* raw)
{
    const RevokeArguments* range = raw;
    spu_egpu_revoke_range(range->lo, range->hi, 0);
    return NULL;
}

static void test_a_revoke_of_a_staged_range_waits_for_the_item_and_kills_it(void)
{
    reset_registry(1, 0);
    uint32_t word_offset, generation;
    spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation);
    spu_egpu_item item = { .ea0 = output_start(0), .need = output_bytes(0), .fmt = output_format(0), .numv = output_vertices(0),
                           .hdr = word_offset, .gen = generation };
    pthread_mutex_lock(&s_mu);
    if (!spu_egpu_publish_put(&item, item.ea0, item.ea0 + item.need) || !s_pub_stats.staged) fail("the item was not staged", 0);
    RevokeArguments range = { item.ea0, item.ea0 + item.need };
    pthread_t revoker;
    pthread_create(&revoker, NULL, revoke_range_main, &range);
    usleep(SETTLE_MICROSECONDS);
    pthread_mutex_unlock(&s_mu);
    pthread_join(revoker, NULL);
    assert_nothing_pending();
    spu_egpu_item found;
    if (spu_egpu_find(item.ea0, &found)) fail("a revoke of a staged item's range left the item", 0);
    printf("  a revoke of a staged item's range kills the item\n");
}

static _Atomic int cache_phase;
static _Atomic uint64_t cache_reader_second_seq;

static void* cache_reader_main(void* raw)
{
    const uint32_t ea = *(const uint32_t*)raw;
    spu_egpu_item found;
    if (!spu_egpu_find(ea, &found)) fail("the first lookup missed the item", 0);
    atomic_store(&cache_phase, 1);
    while (atomic_load(&cache_phase) < 2) sched_yield();
    if (!spu_egpu_find(ea, &found)) fail("the second lookup missed the staged item", 0);
    atomic_store(&cache_reader_second_seq, found.seq);
    return NULL;
}

static void test_a_cached_lookup_is_not_reused_after_a_publication_is_staged(void)
{
    reset_registry(1, 0);
    uint32_t word_offset, generation;
    spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation);
    spu_egpu_item first = { .ea0 = output_start(0), .need = output_bytes(0), .fmt = output_format(0), .numv = output_vertices(0),
                            .hdr = word_offset, .gen = generation };
    if (!spu_egpu_publish(&first)) fail("the first publication was refused", 0);
    atomic_store(&cache_phase, 0);
    atomic_store(&cache_reader_second_seq, 0);
    uint32_t lookup_address = first.ea0;
    pthread_t reader;
    pthread_create(&reader, NULL, cache_reader_main, &lookup_address);
    while (atomic_load(&cache_phase) < 1) sched_yield();
    spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation);
    spu_egpu_item second = first;
    second.hdr = word_offset;
    second.gen = generation;
    pthread_mutex_lock(&s_mu);
    if (!spu_egpu_publish_put(&second, second.ea0, second.ea0 + second.need) || !s_pub_stats.staged) fail("the second item was not staged", 0);
    atomic_store(&cache_phase, 2);
    usleep(SETTLE_MICROSECONDS);
    pthread_mutex_unlock(&s_mu);
    pthread_join(reader, NULL);
    if (atomic_load(&cache_reader_second_seq) != second.seq) fail("a lookup answered from a copy made before the staged item was published", 0);
    assert_nothing_pending();
    printf("  a lookup made after an item was staged does not answer from the copy made before it\n");
}

static void test_the_scans_fall_back_to_the_lock_while_a_slot_is_being_rewritten(void)
{
    reset_registry(1, 0);
    egpu_stage_slot* slot = &s_stage[SLOT_UNDER_REWRITE];
    __atomic_store_n(&slot->version, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_or(&s_stage_ready, UINT64_C(1) << SLOT_UNDER_REWRITE, __ATOMIC_RELEASE);
    uint32_t widened_lo = ~0u, widened_hi = 0;
    if (!egpu_stage_touches(OUTPUT_BASE, OUTPUT_BASE + OUTPUT_UNIT)) fail("a scan took a slot under rewrite for a slot that overlaps nothing", 0);
    if (egpu_stage_widen(&widened_lo, &widened_hi)) fail("a bounds scan trusted a slot under rewrite", 0);
    __atomic_store_n(&slot->version, 0u, __ATOMIC_RELAXED);
    __atomic_fetch_and(&s_stage_ready, ~(UINT64_C(1) << SLOT_UNDER_REWRITE), __ATOMIC_RELEASE);
    printf("  scans give up on a slot being rewritten\n");
}

static void test_a_publication_without_a_reserved_slot_is_refused_and_never_enters_the_table(void)
{
    reset_registry(1, 0);
    for (int combined = 0; combined <= 1; combined++) {
        uint32_t word_offset, generation;
        spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation);
        egpu_region* region = &s_reg[generation % s_nreg];
        __atomic_store_n(&region->reserved, EGPU_CAP, __ATOMIC_RELAXED);
        spu_egpu_item item = { .ea0 = output_start(combined), .need = output_bytes(combined), .fmt = output_format(combined),
                               .numv = output_vertices(combined), .hdr = word_offset, .gen = generation };
        const int accepted = combined ? spu_egpu_publish_put(&item, item.ea0, item.ea0 + item.need) : spu_egpu_publish(&item);
        if (accepted) fail("a publication that holds no reserved slot was accepted", (uint32_t)combined);
        if (region->n) fail("a publication that holds no reserved slot reached the table", (uint32_t)combined);
        if (item.seq) fail("a refused publication was stamped", (uint32_t)combined);
        spu_egpu_item found;
        if (spu_egpu_find(item.ea0, &found)) fail("a refused publication is found", (uint32_t)combined);
        assert_nothing_pending();
        __atomic_store_n(&region->reserved, 0u, __ATOMIC_RELAXED);
    }
    printf("  a publication with no reserved slot is refused, with or without a PUT range\n");
}

int main(void)
{
    signal(SIGALRM, watchdog);
    alarm(WATCHDOG_SECONDS);
    ring_storage = calloc(RING_BYTES, 1);
    assert(ring_storage);
    printf("a staged item is visible before it is in the table\n");
    test_a_staged_item_is_visible_to_every_reader_before_it_reaches_the_table();
    test_a_revoke_of_a_staged_range_waits_for_the_item_and_kills_it();
    test_a_cached_lookup_is_not_reused_after_a_publication_is_staged();
    test_the_scans_fall_back_to_the_lock_while_a_slot_is_being_rewritten();
    test_a_publication_without_a_reserved_slot_is_refused_and_never_enters_the_table();
    printf("a full region\n");
    test_full_region_refuses_exactly_the_overflow(0, 0);
    test_full_region_refuses_exactly_the_overflow(1, 0);
    test_full_region_refuses_exactly_the_overflow(1, 1);
    printf("publishers, a reader and a revoker\n");
    for (int registry_index = 0; registry_index < 2; registry_index++) {
        run_publishers_with_background(0, registry_index, 1);
        run_publishers_with_background(1, registry_index, 0);
        run_publishers_with_background(1, registry_index, 1);
    }
    printf("frame turnover under publishers\n");
    test_frame_turnover_drains_a_staged_item_of_the_region_it_closes();
    test_frame_turnover_with_publishers(0, 1);
    test_frame_turnover_with_publishers(1, 0);
    test_frame_turnover_with_publishers(1, 1);
    printf("test_edge_pub_fast: ALL PASS\n");
    free(ring_storage);
    return 0;
}
