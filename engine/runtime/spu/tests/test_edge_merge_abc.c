/* Host test of the three Edge stages running in one process: the append table (PS3_EDGE_PUB_APPEND), the identity proofs with their
 * batched counters (PS3_EDGE_RECORD) and the resident index lists (PS3_EDGE_IDX_GPU), each in modes 0, 1 and 2, every pairing of
 * the three (27). The table source is included so the test can see where a count sits before it is folded or published.
 *
 * For each pairing, on a pool of worker threads that lives for the whole run (the batched counters give each thread one table
 * for good, so a thread per pairing would run out of tables):
 *   - a count made through SPU_EGPU_ADD, EGPU_MESH_ADD or spu_egpu_counter_add sits where the modes say it sits (in the thread's own
 *     block in append mode, in the thread's batched table while the record stage is on, in the shared counter otherwise) and every
 *     one of them adds up to exactly the events counted once the report has folded and published;
 *   - items published, looked up and revoked from several threads are counted exactly, with the other two stages' modes set;
 *   - a resident index list and an Edge item over the same bytes are forgotten by their own store's revoke and by no other;
 *   - a new cache binding starts every count of the cache at zero, the per-thread ones and the batched ones too;
 *   - a frame turnover with batched counts pending loses nothing. */
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../spu_edge_gpu.c"

enum {
    RING_BYTES = 128u << 20,
    ALLOCATION_BYTES = 64u,
    WORKER_THREADS = 4,
    COUNT_EVENTS_PER_WORKER = 5000,
    NATIVE_PUTS_PER_EVENT = 3,
    SAVED_BYTES_PER_EVENT = 5,
    NATIVE_COUNTER_STEP = 2,
    ITEMS_PER_WORKER = 64,
    ITEM_NEED_BYTES = 256u,
    ITEM_STRIDE_BYTES = 512u,
    ITEM_PROBE_OFFSET = 100u,
    WORKER_SPAN_BYTES = 0x00100000u,
    ITEM_BASE_ADDRESS = 0x20000000u,
    LIST_ADDRESS = 0x30000000u,
    LIST_BYTES = 256u,
    LIST_INDEX_COUNT = 96u,
    LIST_ITEM_OVERLAP_BYTES = 64u,
    LIST_ITEM_NEED_BYTES = 512u,
    WATCHDOG_SECONDS = 240,
    MODE_COUNT = 3
};

static uint8_t* ring_storage;
static pthread_barrier_t start_barrier, finish_barrier;
static void (*current_job)(unsigned worker);
static pthread_t workers[WORKER_THREADS];
static unsigned long long s_native_counter;

static unsigned accepted_by_worker[WORKER_THREADS];
static unsigned finds_by_worker[WORKER_THREADS];
static unsigned found_by_worker[WORKER_THREADS];
static unsigned revoked_by_worker[WORKER_THREADS];

static void fail(const char* what, unsigned long long detail)
{
    fprintf(stderr, "FAIL: %s (%llu)\n", what, detail);
    abort();
}

static void expect(int condition, const char* what, unsigned long long detail)
{
    if (!condition) fail(what, detail);
}

static void watchdog(int signal_number) { (void)signal_number; fputs("FAIL: watchdog, a thread is stuck\n", stderr); abort(); }

static void* worker_main(void* worker_index)
{
    const unsigned worker = (unsigned)(uintptr_t)worker_index;
    for (;;) {
        pthread_barrier_wait(&start_barrier);
        if (!current_job) return NULL;
        current_job(worker);
        pthread_barrier_wait(&finish_barrier);
    }
}

static void start_workers(void)
{
    pthread_barrier_init(&start_barrier, NULL, WORKER_THREADS + 1);
    pthread_barrier_init(&finish_barrier, NULL, WORKER_THREADS + 1);
    for (unsigned i = 0; i < WORKER_THREADS; i++) pthread_create(&workers[i], NULL, worker_main, (void*)(uintptr_t)i);
}

static void run_on_workers(void (*job)(unsigned worker))
{
    current_job = job;
    pthread_barrier_wait(&start_barrier);
    pthread_barrier_wait(&finish_barrier);
}

static void stop_workers(void)
{
    current_job = NULL;
    pthread_barrier_wait(&start_barrier);
    for (unsigned i = 0; i < WORKER_THREADS; i++) pthread_join(workers[i], NULL);
}

typedef struct { int publish_mode, record_mode, index_mode; } stage_modes;

static void start_stages(stage_modes modes)
{
    const char publish_text[2] = { (char)('0' + modes.publish_mode), 0 };
    setenv("PS3RECOMP_EDGE_GPUSKIN", "1", 1);
    setenv("PS3_EDGE_RESIDENT", "1", 1);
    setenv("PS3_EDGE_PUB_APPEND", publish_text, 1);
    spu_egpu_set_ring(ring_storage, RING_BYTES);
    spu_egpu_record_configure(modes.record_mode, 0, 0, NULL);
    spu_eidx_configure(modes.index_mode, 0);
    memset(&g_spu_egpu_stats, 0, sizeof g_spu_egpu_stats);
    for (egpu_tslot* slot = s_tslots; slot; slot = slot->next) {
        memset(&slot->stats, 0, sizeof slot->stats);
        memset(&slot->stats_folded, 0, sizeof slot->stats_folded);
    }
    s_native_counter = 0;
    expect(spu_egpu_ready(), "the table did not come up", 0);
    expect(spu_egpu_publish_mode() == modes.publish_mode, "the publish mode is not the one asked for", (unsigned)spu_egpu_publish_mode());
    expect(spu_egpu_record_mode() == modes.record_mode, "the record mode is not the one asked for", (unsigned)spu_egpu_record_mode());
    expect(spu_eidx_mode() == modes.index_mode, "the index mode is not the one asked for", (unsigned)spu_eidx_mode());
    expect(s_upload.cache != NULL, "no mesh cache to count into", 0);
}

static void fold_and_publish_counts(void)
{
    spu_egpu_fold_stats();
    spu_egpu_counters_publish();
}

typedef enum { COUNT_SITS_IN_THREAD_BLOCK, COUNT_SITS_IN_BATCHED_TABLE, COUNT_SITS_IN_SHARED_COUNTER } count_site;

static count_site site_of_store_count(stage_modes modes)
{
    if (modes.publish_mode == SPU_EGPU_PUB_APPEND) return COUNT_SITS_IN_THREAD_BLOCK;
    return modes.record_mode != SPU_EGPU_RECORD_OFF ? COUNT_SITS_IN_BATCHED_TABLE : COUNT_SITS_IN_SHARED_COUNTER;
}

static count_site site_of_plain_count(stage_modes modes)
{
    return modes.record_mode != SPU_EGPU_RECORD_OFF ? COUNT_SITS_IN_BATCHED_TABLE : COUNT_SITS_IN_SHARED_COUNTER;
}

static void count_events_job(unsigned worker)
{
    (void)worker;
    for (unsigned i = 0; i < COUNT_EVENTS_PER_WORKER; i++) {
        SPU_EGPU_ADD(finds, 1);
        SPU_EGPU_ADD(native_puts, NATIVE_PUTS_PER_EVENT);
        EGPU_MESH_ADD(s_upload.cache, hits, 1);
        EGPU_MESH_ADD(s_upload.cache, saved, SAVED_BYTES_PER_EVENT);
        spu_egpu_counter_add(&s_native_counter, NATIVE_COUNTER_STEP);
    }
}

static void expect_count_before_report(count_site site, unsigned long long counted, unsigned long long events, const char* what)
{
    const unsigned long long visible_at_once = site == COUNT_SITS_IN_SHARED_COUNTER ? events : 0;
    expect(counted == visible_at_once, what, counted);
}

static void expect_counts_exact_after_report(const char* what)
{
    const unsigned long long events = (unsigned long long)WORKER_THREADS * COUNT_EVENTS_PER_WORKER;
    eg_mesh_counts total;
    egpu_mesh_counts_total(s_upload.cache, &total);
    expect(g_spu_egpu_stats.finds == events, what, g_spu_egpu_stats.finds);
    expect(g_spu_egpu_stats.native_puts == events * NATIVE_PUTS_PER_EVENT, what, g_spu_egpu_stats.native_puts);
    expect(total.hits == events, what, total.hits);
    expect(total.saved == events * SAVED_BYTES_PER_EVENT, what, total.saved);
    expect(s_native_counter == events * NATIVE_COUNTER_STEP, what, s_native_counter);
}

static void test_counts_sit_where_the_modes_say_and_add_up(stage_modes modes)
{
    const unsigned long long events = (unsigned long long)WORKER_THREADS * COUNT_EVENTS_PER_WORKER;
    const unsigned long long unbatched_before = spu_egpu_counters_unbatched_adds();
    run_on_workers(count_events_job);
    const count_site store_site = site_of_store_count(modes), plain_site = site_of_plain_count(modes);
    expect_count_before_report(store_site, g_spu_egpu_stats.finds, events, "a store count is not where the modes put it");
    expect_count_before_report(store_site, g_spu_egpu_stats.native_puts / NATIVE_PUTS_PER_EVENT, events, "a native count is not where the modes put it");
    expect_count_before_report(store_site, s_upload.cache->hits, events, "a mesh count is not where the modes put it");
    expect_count_before_report(plain_site, s_native_counter / NATIVE_COUNTER_STEP, events, "a plain count is not where the modes put it");
    if (modes.record_mode != SPU_EGPU_RECORD_OFF)
        expect(spu_egpu_counters_unbatched_adds() == unbatched_before, "a batched count fell back to a direct add", spu_egpu_counters_unbatched_adds());
    spu_egpu_report();
    expect_counts_exact_after_report("a count is not the events counted");
    spu_egpu_report();
    expect_counts_exact_after_report("a second report changed a count");
}

static void publish_and_look_up_job(unsigned worker)
{
    const uint32_t window = ITEM_BASE_ADDRESS + worker * WORKER_SPAN_BYTES;
    int was_accepted[ITEMS_PER_WORKER] = { 0 };
    unsigned accepted = 0, finds = 0, found = 0, revoked = 0;
    for (unsigned i = 0; i < ITEMS_PER_WORKER; i++) {
        uint32_t word_offset, generation;
        if (!spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation)) continue;
        spu_egpu_item item = { .ea0 = window + i * ITEM_STRIDE_BYTES, .need = ITEM_NEED_BYTES, .fmt = 1, .numv = ITEM_NEED_BYTES / 20u,
                               .hdr = word_offset, .gen = generation };
        if (spu_egpu_publish(&item)) { accepted++; was_accepted[i] = 1; }
    }
    for (unsigned i = 1; i < ITEMS_PER_WORKER; i += 2) {
        const uint32_t item_start = window + i * ITEM_STRIDE_BYTES;
        if (!was_accepted[i]) continue;
        spu_egpu_revoke_range(item_start, item_start + ITEM_NEED_BYTES, 0);
        revoked++;
    }
    for (unsigned i = 0; i < ITEMS_PER_WORKER; i++) {
        spu_egpu_item looked_up;
        const int hit = spu_egpu_find(window + i * ITEM_STRIDE_BYTES + ITEM_PROBE_OFFSET, &looked_up);
        finds++;
        found += hit;
        const int should_be_live = was_accepted[i] && (i % 2u == 0u);
        if (hit != should_be_live) fail("a lookup disagrees with what was published and revoked", window + i * ITEM_STRIDE_BYTES);
    }
    accepted_by_worker[worker] = accepted;
    finds_by_worker[worker] = finds;
    found_by_worker[worker] = found;
    revoked_by_worker[worker] = revoked;
}

static void test_items_from_several_threads_are_counted_exactly(void)
{
    fold_and_publish_counts();
    const spu_egpu_stats before = g_spu_egpu_stats;
    run_on_workers(publish_and_look_up_job);
    fold_and_publish_counts();
    unsigned long long accepted = 0, finds = 0, found = 0, revoked = 0;
    for (unsigned i = 0; i < WORKER_THREADS; i++) {
        accepted += accepted_by_worker[i];
        finds += finds_by_worker[i];
        found += found_by_worker[i];
        revoked += revoked_by_worker[i];
    }
    expect(accepted == (unsigned long long)WORKER_THREADS * ITEMS_PER_WORKER, "an item was refused in a table with room", accepted);
    expect(g_spu_egpu_stats.published - before.published == accepted, "the published count is not the items accepted", g_spu_egpu_stats.published);
    expect(g_spu_egpu_stats.finds - before.finds == finds, "the finds count is not the lookups made", g_spu_egpu_stats.finds);
    expect(g_spu_egpu_stats.found - before.found == found, "the found count is not the lookups that hit", g_spu_egpu_stats.found);
    expect(g_spu_egpu_stats.overwritten - before.overwritten == revoked, "the overwritten count is not the items revoked", g_spu_egpu_stats.overwritten);
}

static void test_a_frame_turnover_loses_no_pending_count(void)
{
    fold_and_publish_counts();
    const unsigned long long frames_before = g_spu_egpu_stats.frames, finds_before = g_spu_egpu_stats.finds;
    run_on_workers(count_events_job);
    for (uint32_t turn = 0; turn < s_nreg; turn++) spu_egpu_frame();
    fold_and_publish_counts();
    expect(g_spu_egpu_stats.frames == frames_before + s_nreg, "a frame turnover was not counted", g_spu_egpu_stats.frames);
    expect(g_spu_egpu_stats.finds == finds_before + (unsigned long long)WORKER_THREADS * COUNT_EVENTS_PER_WORKER,
           "a count pending at a turnover was lost", g_spu_egpu_stats.finds);
    spu_egpu_item looked_up;
    expect(!spu_egpu_find(ITEM_BASE_ADDRESS + ITEM_PROBE_OFFSET, &looked_up), "an item outlived the turnovers of every region", 0);
}

static void expect_slot_count(uint32_t lo, uint32_t hi, unsigned expected, const char* what)
{
    spu_eidx_view views[SPU_EIDX_MAX_VIEWS];
    const unsigned live = spu_eidx_overlaps(lo, hi, views, SPU_EIDX_MAX_VIEWS);
    for (unsigned i = 0; i < live; i++) spu_eidx_release(&views[i]);
    expect(live == expected, what, live);
}

static void test_an_index_list_and_an_item_are_forgotten_by_their_own_store_only(stage_modes modes)
{
    if (modes.index_mode == SPU_EIDX_OFF) return;
    uint8_t list_source[LIST_BYTES], stamp[SPU_EIDX_STAMP_BYTES], guest_bytes[LIST_BYTES];
    for (unsigned i = 0; i < LIST_BYTES; i++) list_source[i] = (uint8_t)(i * 7u + 1u);
    const int stamped = modes.index_mode == SPU_EIDX_ON;
    const uint32_t item_start = LIST_ADDRESS - LIST_ITEM_OVERLAP_BYTES;
    uint32_t word_offset, generation;
    spu_egpu_item item, looked_up;

    const uint32_t list_id = spu_eidx_publish(list_source, LIST_ADDRESS, LIST_BYTES, LIST_INDEX_COUNT, stamped, stamp);
    expect(list_id != 0, "a list was refused by a store with room", 0);
    expect(spu_eidx_any_live(), "a published list is not live", 0);
    expect(spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation) != NULL, "no ring room for the item", 0);
    item = (spu_egpu_item){ .ea0 = item_start, .need = LIST_ITEM_NEED_BYTES, .fmt = 1, .numv = LIST_ITEM_NEED_BYTES / 20u,
                            .hdr = word_offset, .gen = generation };
    expect(spu_egpu_publish(&item), "an item was refused by a table with room", 0);

    spu_egpu_revoke_range(LIST_ADDRESS, LIST_ADDRESS + LIST_BYTES, 0);
    expect(!spu_egpu_find(LIST_ADDRESS, &looked_up), "the item survived the revoke of its range", 0);
    expect_slot_count(LIST_ADDRESS, LIST_ADDRESS + LIST_BYTES, 1, "the table's revoke forgot an index list");

    expect(spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation) != NULL, "no ring room for the second item", 0);
    item.hdr = word_offset;
    item.gen = generation;
    expect(spu_egpu_publish(&item), "the second item was refused", 0);
    spu_eidx_revoke_range(LIST_ADDRESS, LIST_ADDRESS + LIST_BYTES);
    expect_slot_count(LIST_ADDRESS, LIST_ADDRESS + LIST_BYTES, 0, "the index store did not forget the list its range overlaps");
    expect(spu_egpu_find(LIST_ADDRESS, &looked_up), "the store's revoke forgot an item", 0);
    expect(!spu_eidx_any_live(), "a revoked list is still live", 0);

    const uint32_t second_list_id = spu_eidx_publish(list_source, LIST_ADDRESS, LIST_BYTES, LIST_INDEX_COUNT, stamped, stamp);
    expect(second_list_id != 0, "a second list was refused", 0);
    spu_eidx_view view;
    expect(spu_eidx_overlaps(LIST_ADDRESS, LIST_ADDRESS + LIST_BYTES, &view, 1) == 1, "the second list is not found by its range", 0);
    expect(view.stamped == stamped, "the list is stamped in one mode and not the other", (unsigned)view.stamped);
    memset(guest_bytes, 0, sizeof guest_bytes);
    expect(spu_eidx_materialize(&view, guest_bytes), "a live list could not be written out", 0);
    spu_eidx_release(&view);
    expect(!memcmp(guest_bytes, list_source, LIST_BYTES), "a written-out list is not the list that was stored", 0);
    expect(!spu_eidx_any_live(), "a written-out list is still live", 0);
    spu_egpu_revoke(item_start, item.seq);
}

static void test_a_new_cache_binding_starts_every_count_at_zero(stage_modes modes)
{
    run_on_workers(count_events_job);
    start_stages(modes);
    eg_mesh_counts fresh;
    egpu_mesh_counts_total(s_upload.cache, &fresh);
    expect(fresh.hits == 0 && fresh.saved == 0, "a new cache binding inherited a count", fresh.hits);
    run_on_workers(count_events_job);
    fold_and_publish_counts();
    expect_counts_exact_after_report("a count after a new binding is not the events counted since");
    fold_and_publish_counts();
}

static void test_one_pairing(stage_modes modes)
{
    start_stages(modes);
    test_counts_sit_where_the_modes_say_and_add_up(modes);
    test_items_from_several_threads_are_counted_exactly();
    test_an_index_list_and_an_item_are_forgotten_by_their_own_store_only(modes);
    test_a_frame_turnover_loses_no_pending_count();
    test_a_new_cache_binding_starts_every_count_at_zero(modes);
    fold_and_publish_counts();
}

int main(void)
{
    signal(SIGALRM, watchdog);
    alarm(WATCHDOG_SECONDS);
    ring_storage = calloc(1, RING_BYTES);
    expect(ring_storage != NULL, "no memory for the ring", 0);
    start_workers();
    unsigned pairings = 0;
    for (int publish_mode = 0; publish_mode < MODE_COUNT; publish_mode++)
        for (int record_mode = 0; record_mode < MODE_COUNT; record_mode++)
            for (int index_mode = 0; index_mode < MODE_COUNT; index_mode++) {
                test_one_pairing((stage_modes){ publish_mode, record_mode, index_mode });
                pairings++;
            }
    stop_workers();
    spu_egpu_report();
    printf("test_edge_merge_abc: %u pairings of publish, record and index modes passed\n", pairings);
    return 0;
}
