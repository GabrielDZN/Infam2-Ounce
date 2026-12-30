/* Host test of the Edge table's append mode (PS3_EDGE_PUB_APPEND=1) and its check mode (=2), which answers every question with both
 * tables and compares. The table source is included so the test can read the slots, the arenas and the counters.
 *
 * Deterministic cases (every value that defines a case is in its body or passed to the helpers):
 *   - a lookup holds anywhere inside an item and nowhere outside it, whatever page the item starts on, for items of a page,
 *     of two hundred kilobytes (the longest lookback) and of three hundred (the wide list);
 *   - a PUT revokes exactly the items it overlaps, keeps the item it names, and a refused publication still revokes;
 *   - a revoke by address and stamp number takes that item and no other;
 *   - bounds cover every published item and shrink to nothing when the regions turn over;
 *   - a full region refuses exactly the items beyond its capacity;
 *   - stamp numbers are unique and follow the order of the publications whichever thread publishes, so the newest of overlapping
 *     items wins, and the lookups that found two live items are counted (`ambiguous`);
 *   - counters kept per thread add up to the events, and the mesh cache's likewise.
 * Randomised: check mode against the locked table over a few hundred thousand operations, alone and from three threads.
 * Check mode and the frame turnover: threads supply items and overwrite them with PUTs while the frames turn over at random moments,
 * and the two tables must still answer alike (a region that closes between the two answers must not make them differ); a closing
 * region waits for the table lock in check mode and in no other mode.
 * Concurrent: publishers, a reader, a revoker and the frame turnover run together in append mode; every stamp number, counter
 * and pin must account for what the threads did.
 * Handoff (append mode, no mutex anywhere): an item published on one thread is found on another once a flag stored after the
 * commit is seen, and an item a third thread revoked is not found once its flag is seen. The flags are relaxed atomics, like the
 * guest bytes that tell the renderer to look; the ordering the table gives them is the one documented in spu_edge_append.inc.
 * Turnover: a walker held up inside the table does not hold up the frame turnover; its arena is not reused until it leaves.
 * Degradation: a thread that cannot get a slot neither aborts nor corrupts anything.
 * Fault injection: the check mode must notice an append table that has been damaged. */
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
    ALLOCATION_BYTES = 64u,
    PAGE_BYTES = 1u << APPEND_PAGE_SHIFT,
    ADDRESS_BASE = 0x20000000u,
    WATCHDOG_SECONDS = 240,
    PUBLISHER_THREADS = 3,
    STRESS_FRAMES = 300,
    STRESS_FRAME_GAP_MICROSECONDS = 1000,
    STRESS_SHORT_HOLD_MICROSECONDS = 20,
    STRESS_LONG_HOLD_MICROSECONDS = 6000,
    STRESS_LONG_HOLD_MASK = 0xff00u,
    STRESS_THREAD_SPAN = 0x00400000u,
    STRESS_ITEM_STRIDE = 0x1000u,
    STRESS_ITEMS_PER_WINDOW = STRESS_THREAD_SPAN / STRESS_ITEM_STRIDE,
    RANDOM_OPERATIONS = 250000,
    RANDOM_FRAME_EVERY = 1800,
    RANDOM_WINDOW_PAGES = 600,
    RANDOM_MAX_NEED = 40000,
    RANDOM_THREADS = 3,
    COUNTER_THREADS = 4,
    COUNTER_EVENTS = 20000,
    FULL_REGION_EXTRA_ITEMS = 100,
    MULTI_SEQUENCE_ITEMS = 700,
    TURN_THREADS = 3,
    TURN_ROUNDS = 300,
    TURN_START_STEP = 32u,
    TURN_START_VARIANTS = 7u,
    TURN_ITEM_NEED = 512u,
    TURN_PROBE_OFFSET = 200u,
    HANDOFF_ROUNDS = 3500,
    HANDOFF_LOCKSTEP_ROUNDS = 800,
    HANDOFF_BASE = 0x30000000u,
    HANDOFF_STRIDE = 0x1000u,
    HANDOFF_NEED_BASE = 64u,
    HANDOFF_NEED_STEP = 16u,
    HANDOFF_NEED_VARIANTS = 13u,
    HANDOFF_NOISE_OFFSET = 0x400u,
    HANDOFF_NOISE_NEED = 0x100u,
    HANDOFF_PROBE_OFFSET = 8u,
    HANDOFF_SPINS_BEFORE_YIELD = 64,
    HELD_WALKER_FRAMES_LIMIT_MS = 2000,
    LOG_CAPACITY = 8192,
    CLOSE_RACE_THREADS = 3,
    CLOSE_RACE_FRAMES = 3000,
    CLOSE_RACE_MAX_PAUSE_MICROSECONDS = 150,
    CLOSE_RACE_ZONES = 64,
    CLOSE_RACE_ZONE_BYTES = 0x4000u,
    CLOSE_RACE_ITEM_NEED = 64u,
    CLOSE_RACE_BASE = 0x40000000u,
    CLOSE_RACE_SINK_STRIDE = 0x100u,
    CLOSE_RACE_SUPPLY_CHOICES = 5,
    CLOSE_RACE_COMBINED_CHOICES = 3,
    CLOSE_RACE_CHOICES = 10,
    CLOSE_RACE_SEED = 31u,
    CLOSE_RACE_MIN_OVERWRITTEN = 1000,
    CLOSE_OBSERVE_MICROSECONDS = 100000,
    CLOSE_WAIT_LIMIT_MILLISECONDS = 2000
};
enum { HANDOFF_KEEP = 0, HANDOFF_REVOKE_ITEM = 1, HANDOFF_REVOKE_RANGE = 2, HANDOFF_KINDS = 3 };

static uint8_t* ring_storage;
static int s_expected_mode;

static void fail(const char* what, uint32_t detail)
{
    fprintf(stderr, "FAIL: %s (%u)\n", what, detail);
    abort();
}

static void expect(int condition, const char* what, uint32_t detail)
{
    if (!condition) fail(what, detail);
}

static void watchdog(int signal_number) { (void)signal_number; fputs("FAIL: watchdog, a thread is stuck\n", stderr); abort(); }

static void start_table(const char* append_setting, int expected_mode)
{
    setenv("PS3RECOMP_EDGE_GPUSKIN", "1", 1);
    setenv("PS3_EDGE_PUT_BATCH", "1", 1);
    setenv("PS3_EDGE_LIVE_CELLS", "1", 1);
    setenv("PS3_EDGE_READ_REUSE", "1", 1);
    setenv("PS3_EDGE_PAGE_FILTER", "1", 1);
    setenv("PS3_EDGE_PUB_FAST", "1", 1);
    if (append_setting) setenv("PS3_EDGE_PUB_APPEND", append_setting, 1);
    else unsetenv("PS3_EDGE_PUB_APPEND");
    spu_egpu_set_ring(ring_storage, RING_BYTES);
    memset(&g_spu_egpu_stats, 0, sizeof g_spu_egpu_stats);
    for (egpu_tslot* slot = s_tslots; slot; slot = slot->next) memset(&slot->stats_folded, 0, sizeof slot->stats_folded), memset(&slot->stats, 0, sizeof slot->stats);
    expect(spu_egpu_ready(), "the table did not come up", 0);
    expect(spu_egpu_publish_mode() == expected_mode, "the publish mode is not the one asked for", (uint32_t)spu_egpu_publish_mode());
    s_expected_mode = expected_mode;
}

/* An item of explicit output [ea0, ea0 + need). A nonzero put_hi publishes with the PUT range [put_lo, put_hi). */
static int publish_item(uint32_t ea0, uint32_t need, uint32_t put_lo, uint32_t put_hi, spu_egpu_item* published)
{
    uint32_t word_offset, generation;
    if (!spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation)) return 0;
    spu_egpu_item item = { .ea0 = ea0, .need = need, .fmt = 1, .numv = need / 20u, .hdr = word_offset, .gen = generation };
    const int accepted = put_hi > put_lo ? spu_egpu_publish_put(&item, put_lo, put_hi) : spu_egpu_publish(&item);
    if (published) *published = item;
    return accepted;
}

static void expect_found(uint32_t ea, uint64_t stamp, const char* what)
{
    spu_egpu_item found;
    expect(spu_egpu_find(ea, &found), what, ea);
    expect(found.seq == stamp, "a lookup found another item than the one expected", ea);
    expect(ea - found.ea0 < found.need, "a lookup returned an item that does not hold the address", ea);
}

static void expect_not_found(uint32_t ea, const char* what)
{
    spu_egpu_item found;
    expect(!spu_egpu_find(ea, &found), what, ea);
}

static void expect_clean_table(void)
{
    for (uint32_t region = 0; region < s_nreg; region++) {
        expect(!__atomic_load_n(&s_reg[region].writers, __ATOMIC_ACQUIRE), "a legacy writer pin was left", region);
        expect(!egpu_append_pinned(region), "a writer pin was not given back", region);
    }
    for (const egpu_tslot* slot = s_tslots; slot; slot = slot->next) expect(!(slot->op & 1u), "a walk was left open", 0);
    if (s_expected_mode == SPU_EGPU_PUB_CHECK)
        expect(spu_egpu_check_mismatches() == 0, "check mode found the two tables apart", (uint32_t)spu_egpu_check_mismatches());
}

static void turn_frames(unsigned count)
{
    for (unsigned i = 0; i < count; i++) spu_egpu_frame();
}

/* ------------------------------------------------------------------------------------------------ deterministic cases */

static void test_lookup_inside_and_outside_an_item(void)
{
    const uint32_t first_start = ADDRESS_BASE + 100u, first_need = 5000u;
    const uint32_t second_start = ADDRESS_BASE + 40u * PAGE_BYTES, second_need = 200000u;
    const uint32_t wide_start = ADDRESS_BASE + 300u * PAGE_BYTES + 12u, wide_need = 300000u;
    spu_egpu_item first, second, wide;
    expect(publish_item(first_start, first_need, 0, 0, &first), "publication refused", 1);
    expect(publish_item(second_start, second_need, 0, 0, &second), "publication refused", 2);
    expect(publish_item(wide_start, wide_need, 0, 0, &wide), "publication refused", 3);
    expect_found(first_start, first.seq, "the first byte of an item is not found");
    expect_found(first_start + first_need / 2u, first.seq, "the middle of an item is not found");
    expect_found(first_start + first_need - 1u, first.seq, "the last byte of an item is not found");
    expect_not_found(first_start - 1u, "the byte before an item is found");
    expect_not_found(first_start + first_need, "the byte after an item is found");
    expect_found(second_start + second_need - 1u, second.seq, "the last byte of a 200 KB item is not found");
    expect_found(second_start + 97u * PAGE_BYTES + 5u, second.seq, "a byte 97 pages into a 200 KB item is not found");
    expect_not_found(second_start + second_need, "the byte after a 200 KB item is found");
    expect_found(wide_start + wide_need - 1u, wide.seq, "the last byte of a wide item is not found");
    expect_found(wide_start + wide_need / 2u, wide.seq, "the middle of a wide item is not found");
    expect_not_found(wide_start - 1u, "the byte before a wide item is found");
    expect_not_found(wide_start + wide_need, "the byte after a wide item is found");
    expect_clean_table();
}

static void test_items_homed_in_the_same_bucket(void)
{
    const uint32_t bucket_reach_bytes = (uint32_t)APPEND_BUCKETS * PAGE_BYTES;
    const uint32_t near_start = ADDRESS_BASE + 7u * PAGE_BYTES + 64u, need = 1500u;
    const uint32_t aliased_start = near_start + bucket_reach_bytes;
    spu_egpu_item near_item, aliased_item;
    expect(publish_item(near_start, need, 0, 0, &near_item), "publication refused", 1);
    expect(publish_item(aliased_start, need, 0, 0, &aliased_item), "publication refused", 2);
    expect_found(near_start + 10u, near_item.seq, "an item sharing a bucket hides its neighbour");
    expect_found(aliased_start + 10u, aliased_item.seq, "an item sharing a bucket is hidden by its neighbour");
    expect_not_found(near_start + need + 1u, "a byte between two aliased items is found");
    spu_egpu_revoke_range(near_start, near_start + need, 0);
    expect_not_found(near_start + 10u, "a revoked item is found beside its aliased neighbour");
    expect_found(aliased_start + 10u, aliased_item.seq, "revoking an item took its aliased neighbour");
    expect_clean_table();
}

static void test_a_put_revokes_exactly_the_items_it_overlaps(void)
{
    const uint32_t need = 1000u, gap = 4096u;
    uint32_t start[6];
    spu_egpu_item items[6];
    for (unsigned i = 0; i < 6; i++) {
        start[i] = ADDRESS_BASE + (uint32_t)i * gap;
        expect(publish_item(start[i], need, 0, 0, &items[i]), "publication refused", i);
    }
    spu_egpu_revoke_range(start[0] + need, start[1], 0);
    expect_found(start[0] + 5u, items[0].seq, "a PUT that starts where an item ends revoked it");
    expect_found(start[1] + 5u, items[1].seq, "a PUT that ends where an item starts revoked it");
    spu_egpu_revoke_range(start[0] + need - 1u, start[0] + need, 0);
    expect_not_found(start[0] + 5u, "a PUT of the last byte of an item left it");
    spu_egpu_revoke_range(start[1] - 10u, start[1] + 1u, 0);
    expect_not_found(start[1] + 5u, "a PUT of the first byte of an item left it");
    spu_egpu_revoke_range(start[2] + 100u, start[2] + 200u, items[2].seq);
    expect_found(start[2] + 5u, items[2].seq, "a PUT revoked the item it belongs to");
    spu_egpu_revoke_range(start[2] + 100u, start[2] + 200u, items[2].seq + 1u);
    expect_not_found(start[2] + 5u, "a PUT left an item that is not the one it belongs to");
    spu_egpu_revoke_range(start[3] - 100u, start[5] + 100u, items[4].seq);
    expect_not_found(start[3] + 5u, "a PUT across three items left the first");
    expect_found(start[4] + 5u, items[4].seq, "a PUT across three items revoked the one it keeps");
    expect_not_found(start[5] + 5u, "a PUT across three items left the last");
    expect_clean_table();
}

static void test_a_combined_publication_revokes_what_its_put_overwrites(void)
{
    const uint32_t older_start = ADDRESS_BASE + 0x8000u, older_need = 3000u;
    spu_egpu_item older, newer;
    expect(publish_item(older_start, older_need, 0, 0, &older), "publication refused", 1);
    expect(publish_item(older_start + 2000u, 2000u, older_start + 2000u, older_start + 4000u, &newer), "publication refused", 2);
    expect_not_found(older_start + 10u, "an item its successor's PUT overwrote is found");
    expect_found(older_start + 2500u, newer.seq, "the successor is not found");
    spu_egpu_fold_stats();
    expect(g_spu_egpu_stats.overwritten == 1, "overwritten is not the number of items the PUT revoked", (uint32_t)g_spu_egpu_stats.overwritten);
    expect_clean_table();
}

static void test_a_refused_publication_still_revokes_its_range(void)
{
    const uint32_t victim_start = ADDRESS_BASE + 0x10000u, need = 800u;
    spu_egpu_item victim, refused;
    expect(publish_item(victim_start, need, 0, 0, &victim), "publication refused", 1);
    for (uint32_t used = 1; used < EGPU_CAP; used++) {
        spu_egpu_item filler;
        expect(publish_item(ADDRESS_BASE + 0x1000000u + used * 32u, 16u, 0, 0, &filler), "the region filled early", used);
    }
    expect(!publish_item(victim_start + 100u, need, victim_start, victim_start + need, &refused), "a full region accepted an item", 0);
    expect_not_found(victim_start + 5u, "a refused publication did not revoke the item its PUT overwrote");
    expect_not_found(victim_start + 150u, "a refused item is found");
    turn_frames(s_nreg);
    expect_clean_table();
}

static void test_a_revoke_by_address_and_stamp_takes_that_item(void)
{
    const uint32_t start = ADDRESS_BASE + 0x20000u;
    spu_egpu_item older, newer;
    expect(publish_item(start, 600u, 0, 0, &older), "publication refused", 1);
    expect(publish_item(start, 600u, 0, 0, &newer), "publication refused", 2);
    expect(newer.seq > older.seq, "a later item has a lower stamp number in one thread", 0);
    expect_found(start + 4u, newer.seq, "the newest of two overlapping items is not the one found");
    spu_egpu_revoke(start, newer.seq + 1000u);
    expect_found(start + 4u, newer.seq, "a revoke with the wrong stamp number took an item");
    spu_egpu_revoke(start + 16u, newer.seq);
    expect_found(start + 4u, newer.seq, "a revoke with the wrong address took an item");
    spu_egpu_revoke(start, newer.seq);
    expect_found(start + 4u, older.seq, "revoking the newest item did not uncover the older");
    spu_egpu_revoke(start, older.seq);
    expect_not_found(start + 4u, "an item is found after its revoke");
    expect_clean_table();
}

static void test_bounds_cover_the_items_and_the_turnover_empties_them(void)
{
    uint32_t low, high;
    spu_egpu_bounds(&low, &high);
    expect(low == 0 && high == 0, "bounds of an empty table are not empty", high);
    spu_egpu_item first, second;
    expect(publish_item(ADDRESS_BASE + 0x500u, 200u, 0, 0, &first), "publication refused", 1);
    spu_egpu_bounds(&low, &high);
    expect(low == ADDRESS_BASE + 0x500u && high == ADDRESS_BASE + 0x500u + 200u, "bounds of one item are not its range", high);
    turn_frames(1);
    expect(publish_item(ADDRESS_BASE + 0x9000u, 64u, 0, 0, &second), "publication refused", 2);
    spu_egpu_bounds(&low, &high);
    expect(low == ADDRESS_BASE + 0x500u && high == ADDRESS_BASE + 0x9000u + 64u, "bounds do not span the live frames", high);
    expect_found(ADDRESS_BASE + 0x510u, first.seq, "an item of the previous frame is not found");
    turn_frames(s_nreg - 1u);
    expect_not_found(ADDRESS_BASE + 0x510u, "an item of a retired region is found");
    spu_egpu_bounds(&low, &high);
    expect(low == ADDRESS_BASE + 0x9000u && high == ADDRESS_BASE + 0x9000u + 64u, "bounds still hold a retired frame", high);
    expect_found(ADDRESS_BASE + 0x9010u, second.seq, "an item of a live frame is lost");
    turn_frames(s_nreg);
    spu_egpu_bounds(&low, &high);
    expect(low == 0 && high == 0, "bounds are not empty after every region turned over", high);
    expect_clean_table();
}

static void test_a_full_region_refuses_exactly_the_overflow(void)
{
    unsigned accepted = 0, refused = 0;
    for (uint32_t i = 0; i < EGPU_CAP + FULL_REGION_EXTRA_ITEMS; i++) {
        spu_egpu_item item;
        if (publish_item(ADDRESS_BASE + i * 32u, 32u, 0, 0, &item)) accepted++;
        else refused++;
    }
    expect(accepted == EGPU_CAP, "a region did not take exactly its capacity", accepted);
    expect(refused == FULL_REGION_EXTRA_ITEMS, "a region did not refuse exactly the overflow", refused);
    spu_egpu_item found;
    expect(spu_egpu_find(ADDRESS_BASE + (EGPU_CAP - 1u) * 32u, &found), "the last accepted item is missing", 0);
    expect(!spu_egpu_find(ADDRESS_BASE + EGPU_CAP * 32u, &found), "a refused item is found", 0);
    spu_egpu_fold_stats();
    expect(g_spu_egpu_stats.published == EGPU_CAP, "published does not count the accepted items", (uint32_t)g_spu_egpu_stats.published);
    expect(g_spu_egpu_stats.table_full == FULL_REGION_EXTRA_ITEMS, "table_full does not count the refused items", (uint32_t)g_spu_egpu_stats.table_full);
    turn_frames(s_nreg);
    expect_clean_table();
}

static void test_a_range_across_every_bucket_revokes_every_item(void)
{
    const uint32_t item_count = 300u, spacing = 64u * PAGE_BYTES;
    spu_egpu_item items[300];
    for (uint32_t i = 0; i < item_count; i++) expect(publish_item(ADDRESS_BASE + i * spacing, 100u, 0, 0, &items[i]), "publication refused", i);
    spu_egpu_revoke_range(ADDRESS_BASE, ADDRESS_BASE + item_count * spacing, 0);
    for (uint32_t i = 0; i < item_count; i++) expect_not_found(ADDRESS_BASE + i * spacing + 5u, "an item survived a range across every bucket");
    spu_egpu_fold_stats();
    expect(g_spu_egpu_stats.overwritten == item_count, "the overwritten counter is not the number of items revoked", (uint32_t)g_spu_egpu_stats.overwritten);
    expect_clean_table();
}

static void test_stamp_numbers_are_unique_and_rise_in_one_thread(void)
{
    uint64_t previous = 0;
    for (uint32_t i = 0; i < MULTI_SEQUENCE_ITEMS; i++) {
        spu_egpu_item item;
        expect(publish_item(ADDRESS_BASE + i * 64u, 32u, 0, 0, &item), "publication refused", i);
        expect(item.seq > previous, "a stamp number did not rise", i);
        previous = item.seq;
    }
    turn_frames(s_nreg);
    expect_clean_table();
}

typedef struct { uint64_t seqs[900]; uint32_t count; uint32_t first_address; } SequenceRun;
static void* sequence_thread(void* raw)
{
    SequenceRun* run = raw;
    for (uint32_t i = 0; i < 900u; i++) {
        spu_egpu_item item;
        if (!publish_item(run->first_address + i * 64u, 32u, 0, 0, &item)) continue;
        run->seqs[run->count++] = item.seq;
    }
    return NULL;
}
static int compare_stamp_numbers(const void* a, const void* b)
{
    const uint64_t x = *(const uint64_t*)a, y = *(const uint64_t*)b;
    return x < y ? -1 : x > y;
}
static void test_stamp_numbers_are_unique_across_threads(void)
{
    enum { THREADS = 4 };
    static SequenceRun runs[THREADS];
    static uint64_t all[THREADS * 900];
    pthread_t threads[THREADS];
    memset(runs, 0, sizeof runs);
    for (unsigned i = 0; i < THREADS; i++) {
        runs[i].first_address = ADDRESS_BASE + (uint32_t)i * 0x100000u;
        pthread_create(&threads[i], NULL, sequence_thread, &runs[i]);
    }
    for (unsigned i = 0; i < THREADS; i++) pthread_join(threads[i], NULL);
    unsigned total = 0;
    for (unsigned i = 0; i < THREADS; i++)
        for (unsigned j = 0; j < runs[i].count; j++) all[total++] = runs[i].seqs[j];
    qsort(all, total, sizeof all[0], compare_stamp_numbers);
    expect(all[0] != 0, "a stamp number is zero", 0);
    for (unsigned i = 1; i < total; i++) expect(all[i] != all[i - 1], "two items share a stamp number", (uint32_t)all[i]);
    expect(total == THREADS * 900u, "a thread's publications were refused", total);
    turn_frames(s_nreg);
    expect_clean_table();
}

static void* counting_thread(void* unused)
{
    (void)unused;
    for (unsigned i = 0; i < COUNTER_EVENTS; i++) SPU_EGPU_ADD(finds, 1);
    return NULL;
}
static void test_counters_kept_per_thread_add_up(void)
{
    pthread_t threads[COUNTER_THREADS];
    for (unsigned i = 0; i < COUNTER_THREADS; i++) pthread_create(&threads[i], NULL, counting_thread, NULL);
    for (unsigned i = 0; i < COUNTER_THREADS; i++) pthread_join(threads[i], NULL);
    spu_egpu_fold_stats();
    expect(g_spu_egpu_stats.finds == (unsigned long long)COUNTER_THREADS * COUNTER_EVENTS, "folded counters are not the events counted", (uint32_t)g_spu_egpu_stats.finds);
    spu_egpu_fold_stats();
    expect(g_spu_egpu_stats.finds == (unsigned long long)COUNTER_THREADS * COUNTER_EVENTS, "a second fold changed the counters", (uint32_t)g_spu_egpu_stats.finds);
    SPU_EGPU_ADD(finds, 7);
    spu_egpu_fold_stats();
    expect(g_spu_egpu_stats.finds == (unsigned long long)COUNTER_THREADS * COUNTER_EVENTS + 7u, "a counter added after a fold is lost", 0);
}

static void* mesh_counting_thread(void* cache_raw)
{
    eg_mesh_cache* cache = cache_raw;
    for (unsigned i = 0; i < COUNTER_EVENTS; i++) {
        EGPU_MESH_ADD(cache, hits, 1);
        EGPU_MESH_ADD(cache, saved, 3);
    }
    return NULL;
}
static void test_mesh_counters_kept_per_thread_add_up(void)
{
    eg_mesh_cache* cache = calloc(1, sizeof *cache);
    expect(cache != NULL, "no memory for a mesh cache", 0);
    pthread_t threads[COUNTER_THREADS];
    for (unsigned i = 0; i < COUNTER_THREADS; i++) pthread_create(&threads[i], NULL, mesh_counting_thread, cache);
    for (unsigned i = 0; i < COUNTER_THREADS; i++) pthread_join(threads[i], NULL);
    eg_mesh_counts total;
    egpu_mesh_counts_total(cache, &total);
    expect(total.hits == (unsigned long long)COUNTER_THREADS * COUNTER_EVENTS, "mesh hits are not the events counted", (uint32_t)total.hits);
    expect(total.saved == 3ull * COUNTER_THREADS * COUNTER_EVENTS, "mesh saved bytes are not the events counted", (uint32_t)total.saved);
    if (s_expected_mode == SPU_EGPU_PUB_APPEND) expect(cache->hits == 0, "a private mesh count went to the shared cache", (uint32_t)cache->hits);
    else expect(cache->hits == total.hits, "a shared mesh count did not go to the cache", (uint32_t)cache->hits);
    free(cache);
}

static void test_the_switch_is_read_strictly(void)
{
    start_table(NULL, SPU_EGPU_PUB_LOCKED);
    start_table("0", SPU_EGPU_PUB_LOCKED);
    start_table("3", SPU_EGPU_PUB_LOCKED);
    start_table("true", SPU_EGPU_PUB_LOCKED);
    start_table("1", SPU_EGPU_PUB_APPEND);
    expect(!strcmp(spu_egpu_publish_mode_name(), "append"), "the mode has another name", 0);
    expect(g_spu_egpu_thread_stats, "append mode did not turn per-thread counting on", 0);
    start_table("2", SPU_EGPU_PUB_CHECK);
    expect(!strcmp(spu_egpu_publish_mode_name(), "check"), "the mode has another name", 0);
    expect(!g_spu_egpu_thread_stats, "check mode counts per thread", 0);
    start_table("0", SPU_EGPU_PUB_LOCKED);
    expect(!g_spu_egpu_thread_stats, "locked mode counts per thread", 0);
    expect(__atomic_load_n(&s_pub_fast, __ATOMIC_RELAXED) != 0, "the staged publication path was lost in locked mode", 0);
    start_table("1", SPU_EGPU_PUB_APPEND);
    expect(!__atomic_load_n(&s_pub_fast, __ATOMIC_RELAXED), "append mode left the staged publication path on", 0);
    expect(!__atomic_load_n(&s_page_filter, __ATOMIC_RELAXED) && !s_live_cells && !s_read_reuse, "append mode left a locked-table filter on", 0);
}

static void test_an_allocation_in_a_closed_region_gives_the_pin_back(void);
static void test_the_newest_of_overlapping_items_wins_whichever_thread_published_it(void);

static void run_deterministic_cases(const char* setting, int mode)
{
    void (*const cases[])(void) = {
        test_lookup_inside_and_outside_an_item, test_items_homed_in_the_same_bucket,
        test_a_put_revokes_exactly_the_items_it_overlaps, test_a_combined_publication_revokes_what_its_put_overwrites,
        test_a_refused_publication_still_revokes_its_range, test_a_revoke_by_address_and_stamp_takes_that_item,
        test_bounds_cover_the_items_and_the_turnover_empties_them, test_a_range_across_every_bucket_revokes_every_item,
        test_stamp_numbers_are_unique_and_rise_in_one_thread, test_stamp_numbers_are_unique_across_threads,
        test_counters_kept_per_thread_add_up, test_mesh_counters_kept_per_thread_add_up, test_a_full_region_refuses_exactly_the_overflow,
        test_an_allocation_in_a_closed_region_gives_the_pin_back,
        test_the_newest_of_overlapping_items_wins_whichever_thread_published_it
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        start_table(setting, mode);
        cases[i]();
    }
    printf("  deterministic cases, PS3_EDGE_PUB_APPEND=%s: %zu passed\n", setting ? setting : "unset", sizeof cases / sizeof cases[0]);
}

/* ------------------------------------------------------------------------------------------------ randomised, check mode */

typedef struct {
    uint32_t state;
    uint32_t thread_index, operations;
    uint32_t known_ea0[64], known_count;
    uint64_t known_seq[64];
} RandomRun;

static uint32_t next_random(uint32_t* state)
{
    *state = *state * 1664525u + 1013904223u;
    return *state >> 8;
}

static uint32_t random_address(RandomRun* run)
{
    return ADDRESS_BASE + (next_random(&run->state) % (RANDOM_WINDOW_PAGES * PAGE_BYTES));
}

static void run_one_random_operation(RandomRun* run)
{
    const uint32_t choice = next_random(&run->state) % 100u;
    uint32_t need = 16u * (1u + next_random(&run->state) % (RANDOM_MAX_NEED / 16u));
    if (next_random(&run->state) % 97u == 0) need = APPEND_WIDE_NEED + 16u * (next_random(&run->state) % 1000u);
    if (choice < 36) {
        spu_egpu_item item;
        const uint32_t ea0 = random_address(run);
        const int with_put = (int)(next_random(&run->state) & 1u);
        const uint32_t put_lo = with_put ? ea0 : 0u;
        const uint32_t put_hi = with_put ? ea0 + (need > 64u ? need / 2u + 16u : need) : 0u;
        if (run->known_count == 64) run->known_count = 0;
        if (publish_item(ea0, need, put_lo, put_hi, &item)) {
            run->known_ea0[run->known_count] = item.ea0;
            run->known_seq[run->known_count++] = item.seq;
        }
    } else if (choice < 56) {
        const uint32_t lo = random_address(run);
        spu_egpu_revoke_range(lo, lo + 1u + next_random(&run->state) % need, next_random(&run->state) % 3u ? 0u : 1u);
    } else if (choice < 64 && run->known_count) {
        const uint32_t which = next_random(&run->state) % run->known_count;
        spu_egpu_revoke(run->known_ea0[which], run->known_seq[which]);
    } else if (choice < 90) {
        spu_egpu_item found;
        spu_egpu_find(random_address(run), &found);
    } else if (choice < 96) {
        spu_egpu_item found;
        spu_egpu_peek(random_address(run), &found);
    } else {
        uint32_t low, high;
        spu_egpu_bounds(&low, &high);
    }
}

static void* random_thread(void* raw)
{
    RandomRun* run = raw;
    for (uint32_t i = 0; i < run->operations; i++) run_one_random_operation(run);
    return NULL;
}

static void test_check_mode_against_the_locked_table_alone(void)
{
    start_table("2", SPU_EGPU_PUB_CHECK);
    RandomRun run = { .state = 12345u, .thread_index = 0, .operations = 1 };
    for (uint32_t i = 0; i < RANDOM_OPERATIONS; i++) {
        run_one_random_operation(&run);
        if (i % RANDOM_FRAME_EVERY == RANDOM_FRAME_EVERY - 1) spu_egpu_frame();
    }
    expect(s_check_compares > RANDOM_OPERATIONS, "check mode compared too little", (uint32_t)s_check_compares);
    expect_clean_table();
    printf("  check mode, one thread: %u operations, %llu comparisons, %llu mismatches\n", RANDOM_OPERATIONS,
           (unsigned long long)s_check_compares, (unsigned long long)s_check_mismatches);
}

static void test_check_mode_fills_a_region_and_refuses_alike(void)
{
    start_table("2", SPU_EGPU_PUB_CHECK);
    RandomRun run = { .state = 777u, .thread_index = 0, .operations = 1 };
    unsigned refused = 0;
    for (uint32_t i = 0; i < EGPU_CAP + 1500u; i++) {
        spu_egpu_item item;
        const uint32_t ea0 = random_address(&run);
        if (!publish_item(ea0, 16u * (1u + next_random(&run.state) % 200u), ea0, ea0 + 64u, &item)) refused++;
    }
    expect(refused == 1500u, "check mode's region did not refuse exactly the overflow", refused);
    turn_frames(s_nreg);
    expect_clean_table();
}

static void test_check_mode_against_the_locked_table_from_threads(void)
{
    start_table("2", SPU_EGPU_PUB_CHECK);
    pthread_t threads[RANDOM_THREADS];
    RandomRun runs[RANDOM_THREADS];
    for (unsigned i = 0; i < RANDOM_THREADS; i++) {
        runs[i] = (RandomRun){ .state = 99u + 17u * i, .thread_index = i, .operations = RANDOM_OPERATIONS / 4u };
        pthread_create(&threads[i], NULL, random_thread, &runs[i]);
    }
    for (unsigned frame = 0; frame < 40; frame++) {
        usleep(2000);
        spu_egpu_frame();
    }
    for (unsigned i = 0; i < RANDOM_THREADS; i++) pthread_join(threads[i], NULL);
    expect_clean_table();
    printf("  check mode, %d threads: %llu comparisons, %llu mismatches\n", RANDOM_THREADS, (unsigned long long)s_check_compares,
           (unsigned long long)s_check_mismatches);
}

/* ------------------------------------------------------------------------------------------------ check mode and the turnover's close */

static _Atomic int close_race_stop;

static uint32_t close_race_zone_base(uint32_t zone) { return CLOSE_RACE_BASE + zone * CLOSE_RACE_ZONE_BYTES; }

/* Every thread supplies small items inside random zones, publishes items with a combined PUT over a whole zone (the item itself sits
 * outside every zone) and revokes whole zones, so the items the oldest region still holds are killed while the frames turn over. */
static void* close_race_thread(void* raw)
{
    RandomRun* const run = raw;
    const uint32_t sink = close_race_zone_base(CLOSE_RACE_ZONES) + run->thread_index * CLOSE_RACE_SINK_STRIDE;
    while (!atomic_load_explicit(&close_race_stop, memory_order_acquire)) {
        const uint32_t choice = next_random(&run->state) % CLOSE_RACE_CHOICES;
        const uint32_t zone_lo = close_race_zone_base(next_random(&run->state) % CLOSE_RACE_ZONES);
        const uint32_t zone_hi = zone_lo + CLOSE_RACE_ZONE_BYTES;
        if (choice < CLOSE_RACE_SUPPLY_CHOICES) {
            const uint32_t slots_in_zone = (CLOSE_RACE_ZONE_BYTES - CLOSE_RACE_ITEM_NEED) / 16u;
            publish_item(zone_lo + 16u * (next_random(&run->state) % slots_in_zone), CLOSE_RACE_ITEM_NEED, 0, 0, NULL);
        } else if (choice < CLOSE_RACE_SUPPLY_CHOICES + CLOSE_RACE_COMBINED_CHOICES) {
            publish_item(sink, CLOSE_RACE_ITEM_NEED, zone_lo, zone_hi, NULL);
        } else {
            spu_egpu_revoke_range(zone_lo, zone_hi, 0);
        }
    }
    return NULL;
}

static void test_check_mode_while_the_turnover_closes_regions(void)
{
    start_table("2", SPU_EGPU_PUB_CHECK);
    atomic_store(&close_race_stop, 0);
    pthread_t threads[CLOSE_RACE_THREADS];
    RandomRun runs[CLOSE_RACE_THREADS];
    for (unsigned i = 0; i < CLOSE_RACE_THREADS; i++) {
        runs[i] = (RandomRun){ .state = CLOSE_RACE_SEED + 13u * i, .thread_index = i };
        pthread_create(&threads[i], NULL, close_race_thread, &runs[i]);
    }
    uint32_t pause_state = CLOSE_RACE_SEED;
    for (unsigned frame = 0; frame < CLOSE_RACE_FRAMES; frame++) {
        usleep(next_random(&pause_state) % CLOSE_RACE_MAX_PAUSE_MICROSECONDS);
        spu_egpu_frame();
    }
    atomic_store_explicit(&close_race_stop, 1, memory_order_release);
    for (unsigned i = 0; i < CLOSE_RACE_THREADS; i++) pthread_join(threads[i], NULL);
    printf("  check mode with the turnover closing regions: %llu items overwritten, %llu comparisons, %llu mismatches\n",
           (unsigned long long)g_spu_egpu_stats.overwritten, (unsigned long long)s_check_compares, (unsigned long long)s_check_mismatches);
    fflush(stdout);
    expect(g_spu_egpu_stats.overwritten >= CLOSE_RACE_MIN_OVERWRITTEN, "the threads overwrote too few items to test anything",
           (uint32_t)g_spu_egpu_stats.overwritten);
    expect_clean_table();
}

static void* turnover_once_thread(void* raw)
{
    atomic_store((_Atomic int*)raw, 1);
    spu_egpu_frame();
    return NULL;
}

static uint32_t generation_of_region_for(uint32_t generation) { return __atomic_load_n(&s_reg[generation % s_nreg].gen, __ATOMIC_SEQ_CST); }

/* Check mode answers each question with both tables under one hold of the table lock, so the region a turnover closes must not
 * change while another thread holds that lock. The other modes close it at once: the turnover must not wait for the lock that
 * the publishers hold, and the frame must not wait for a worker. */
static void test_the_turnover_closes_its_region_under_the_table_lock_only_in_check_mode(const char* setting, int mode)
{
    start_table(setting, mode);
    turn_frames(s_nreg);
    const uint32_t next_generation = spu_egpu_gen() + 1u;
    const uint32_t generation_before = generation_of_region_for(next_generation);
    _Atomic int started = 0;
    pthread_t turner;
    pthread_mutex_lock(&s_mu);
    pthread_create(&turner, NULL, turnover_once_thread, &started);
    while (!atomic_load(&started)) sched_yield();
    if (mode == SPU_EGPU_PUB_CHECK) {
        usleep(CLOSE_OBSERVE_MICROSECONDS);
        expect(generation_of_region_for(next_generation) == generation_before, "check mode closed a region while the table lock was held", (uint32_t)mode);
    } else {
        for (unsigned waited = 0; generation_of_region_for(next_generation) == generation_before && waited < CLOSE_WAIT_LIMIT_MILLISECONDS; waited++)
            usleep(1000);
        expect(generation_of_region_for(next_generation) != generation_before, "the turnover waited for the table lock before closing its region", (uint32_t)mode);
    }
    pthread_mutex_unlock(&s_mu);
    pthread_join(turner, NULL);
    expect(generation_of_region_for(next_generation) == next_generation, "the turnover did not open its region again", (uint32_t)mode);
    expect(spu_egpu_gen() == next_generation, "the turnover did not advance the generation", (uint32_t)mode);
}

/* A damaged append table must be noticed: a record revoked behind the locked table's back shows up as a difference. */
static void test_check_mode_notices_a_damaged_append_table(void)
{
    start_table("2", SPU_EGPU_PUB_CHECK);
    spu_egpu_item item;
    expect(publish_item(ADDRESS_BASE + 0x400u, 500u, 0, 0, &item), "publication refused", 1);
    expect_found(ADDRESS_BASE + 0x410u, item.seq, "an item is not found");
    expect(spu_egpu_check_mismatches() == 0, "check mode found a difference in an undamaged table", 0);
    egpu_append_revoke_core(item.ea0, item.seq);
    spu_egpu_item found;
    expect(spu_egpu_find(ADDRESS_BASE + 0x410u, &found), "the locked table lost the item", 0);
    expect(spu_egpu_check_mismatches() > 0, "check mode did not notice a record revoked in the append table only", 0);
    egpu_append_region* const appended = s_app[spu_egpu_gen() % s_nreg];
    appended->extent = 0;
    uint32_t low, high;
    const unsigned long long before = spu_egpu_check_mismatches();
    spu_egpu_bounds(&low, &high);
    expect(spu_egpu_check_mismatches() > before, "check mode did not notice damaged bounds", 0);
    s_check_mismatches = 0;
    turn_frames(s_nreg);
}

/* ------------------------------------------------------------------------------------------------ concurrent, append mode */

typedef struct {
    uint32_t index;
    int strict;   /* nothing else revokes: a publisher must find its own item until the frames have turned over it */
    uint64_t finds, found, accepted, refused, alloc_failed;
} StressCounts;

static _Atomic int stress_stop;
static StressCounts stress_counts[PUBLISHER_THREADS + 2];

static uint32_t stress_need(uint32_t ea0) { return 16u + 16u * (((ea0 >> 4) * 2654435761u >> 20) % 250u); }
static uint32_t stress_format(uint32_t ea0) { return 1u + ((ea0 >> 12) & 1u); }
static uint32_t stress_window(uint32_t index) { return ADDRESS_BASE + index * STRESS_THREAD_SPAN; }

static void check_stress_item(const spu_egpu_item* item, uint32_t ea)
{
    expect(ea - item->ea0 < item->need, "a lookup returned an item that does not hold the address", ea);
    expect(item->need == stress_need(item->ea0) && item->fmt == stress_format(item->ea0), "a lookup returned a torn item", item->ea0);
    expect(item->seq != 0, "a found item has no stamp number", item->ea0);
}

static void* stress_publisher(void* raw)
{
    StressCounts* counts = raw;
    uint32_t state = 4242u + counts->index * 31u, cursor = 0;
    while (!atomic_load_explicit(&stress_stop, memory_order_acquire)) {
        state = state * 1664525u + 1013904223u;
        const uint32_t ea0 = stress_window(counts->index) + ((cursor++ + (state >> 28)) % STRESS_ITEMS_PER_WINDOW) * STRESS_ITEM_STRIDE;
        const uint32_t need = stress_need(ea0);
        uint32_t word_offset, generation;
        if (!spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation)) { counts->alloc_failed++; sched_yield(); continue; }
        if (state & 0x400u) usleep(STRESS_SHORT_HOLD_MICROSECONDS);
        if ((state & STRESS_LONG_HOLD_MASK) == 0) usleep(STRESS_LONG_HOLD_MICROSECONDS);
        spu_egpu_item item = { .ea0 = ea0, .need = need, .fmt = stress_format(ea0), .numv = need / 16u, .hdr = word_offset, .gen = generation };
        const int accepted = (state & 1u) ? spu_egpu_publish_put(&item, ea0, ea0 + need) : spu_egpu_publish(&item);
        if (!accepted) { counts->refused++; continue; }
        counts->accepted++;
        spu_egpu_item found;
        const uint32_t probe = ea0 + (state >> 8) % need;
        counts->finds++;
        if (spu_egpu_find(probe, &found)) {
            counts->found++;
            check_stress_item(&found, probe);
            if (counts->strict) expect(found.seq == item.seq, "a publisher found another item than the one it just published", ea0);
        } else if (counts->strict) {
            expect(spu_egpu_gen() - item.gen >= s_nreg - 1u, "an item was not found right after its publication", ea0);
        }
    }
    return NULL;
}

static void* stress_reader(void* raw)
{
    StressCounts* counts = raw;
    uint32_t state = 91u;
    while (!atomic_load_explicit(&stress_stop, memory_order_acquire)) {
        state = state * 1664525u + 1013904223u;
        const uint32_t ea = stress_window(0) + (state >> 8) % (PUBLISHER_THREADS * STRESS_THREAD_SPAN);
        spu_egpu_item found;
        counts->finds++;
        if (spu_egpu_find(ea, &found)) {
            counts->found++;
            check_stress_item(&found, ea);
        }
        uint32_t low, high;
        spu_egpu_bounds(&low, &high);
        expect(!high || low < high, "bounds are inverted", low);
    }
    return NULL;
}

static void* stress_revoker(void* raw)
{
    StressCounts* counts = raw;
    uint32_t state = 5u;
    while (!atomic_load_explicit(&stress_stop, memory_order_acquire)) {
        state = state * 1664525u + 1013904223u;
        const uint32_t lo = stress_window(0) + (state >> 8) % (PUBLISHER_THREADS * STRESS_THREAD_SPAN);
        spu_egpu_revoke_range(lo, lo + 1u + (state & 0x3fffu), 0);
        spu_egpu_item found;
        counts->finds++;
        if (spu_egpu_find(lo + 3u, &found)) {
            counts->found++;
            check_stress_item(&found, lo + 3u);
            spu_egpu_revoke(found.ea0, found.seq);
        }
    }
    return NULL;
}

static void test_publishers_readers_revokers_and_turnovers_together(int with_revoker)
{
    start_table("1", SPU_EGPU_PUB_APPEND);
    atomic_store(&stress_stop, 0);
    memset(stress_counts, 0, sizeof stress_counts);
    pthread_t publishers[PUBLISHER_THREADS], reader, revoker;
    for (unsigned i = 0; i < PUBLISHER_THREADS; i++) {
        stress_counts[i].index = i;
        stress_counts[i].strict = !with_revoker;
        pthread_create(&publishers[i], NULL, stress_publisher, &stress_counts[i]);
    }
    pthread_create(&reader, NULL, stress_reader, &stress_counts[PUBLISHER_THREADS]);
    if (with_revoker) pthread_create(&revoker, NULL, stress_revoker, &stress_counts[PUBLISHER_THREADS + 1]);
    for (unsigned frame = 0; frame < STRESS_FRAMES; frame++) {
        usleep(STRESS_FRAME_GAP_MICROSECONDS);
        spu_egpu_frame();
    }
    atomic_store_explicit(&stress_stop, 1, memory_order_release);
    for (unsigned i = 0; i < PUBLISHER_THREADS; i++) pthread_join(publishers[i], NULL);
    pthread_join(reader, NULL);
    if (with_revoker) pthread_join(revoker, NULL);
    expect_clean_table();
    unsigned long long accepted = 0, refused = 0, alloc_failed = 0, finds = 0, found = 0;
    for (unsigned i = 0; i < PUBLISHER_THREADS + 2; i++) {
        accepted += stress_counts[i].accepted;
        refused += stress_counts[i].refused;
        alloc_failed += stress_counts[i].alloc_failed;
        finds += stress_counts[i].finds;
        found += stress_counts[i].found;
    }
    spu_egpu_fold_stats();
    expect(g_spu_egpu_stats.published == accepted, "published is not the number of accepted publications", (uint32_t)g_spu_egpu_stats.published);
    expect(g_spu_egpu_stats.table_full == refused, "table_full is not the number of refused publications", (uint32_t)g_spu_egpu_stats.table_full);
    expect(g_spu_egpu_stats.no_room == alloc_failed, "no_room is not the number of failed allocations", (uint32_t)g_spu_egpu_stats.no_room);
    expect(g_spu_egpu_stats.finds == finds, "finds is not the number of lookups", (uint32_t)g_spu_egpu_stats.finds);
    expect(g_spu_egpu_stats.found == found, "found is not the number of lookups that found an item", (uint32_t)g_spu_egpu_stats.found);
    expect(g_spu_egpu_stats.frames == STRESS_FRAMES, "frames is not the number of turnovers", (uint32_t)g_spu_egpu_stats.frames);
    printf("  concurrent, append mode, %s: %llu publications (%llu refused, %llu allocations failed), %llu lookups (%llu found), %d frames,"
           " turnover waits %llu, arenas deferred %llu, starved %llu\n",
           with_revoker ? "with a revoker" : "publishers see their own items", accepted, refused, alloc_failed, finds, found, STRESS_FRAMES,
           s_turnover_waits, s_arena_deferrals, s_arena_starved);
}

/* An allocation that finds its region closed gives its pin back and counts no room. */
static void test_an_allocation_in_a_closed_region_gives_the_pin_back(void)
{
    const uint32_t generation = spu_egpu_gen(), region = generation % s_nreg;
    __atomic_store_n(&s_reg[region].gen, ~0u, __ATOMIC_SEQ_CST);
    uint32_t word_offset, allocated_generation;
    expect(spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &allocated_generation) == NULL, "an allocation in a closed region succeeded", 0);
    expect(!egpu_append_pinned(region), "a refused allocation kept its pin", region);
    spu_egpu_fold_stats();
    expect(g_spu_egpu_stats.no_room == 1, "a refused allocation did not count no room", (uint32_t)g_spu_egpu_stats.no_room);
    __atomic_store_n(&s_reg[region].gen, generation, __ATOMIC_SEQ_CST);
    expect(spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &allocated_generation) != NULL, "the reopened region refused an allocation", 0);
    spu_egpu_item item = { .ea0 = ADDRESS_BASE, .need = 16u, .fmt = 1, .numv = 1, .hdr = word_offset, .gen = allocated_generation };
    expect(spu_egpu_publish(&item), "the reopened region refused a publication", 0);
    expect_clean_table();
}

/* A writer that holds its pin across the turnovers: the turnover waits for it and the late commit finds its region closed. */
typedef struct { _Atomic int pinned; _Atomic int release; int accepted; spu_egpu_item item; } PinnedWriter;
static void* pinned_writer_thread(void* raw)
{
    PinnedWriter* writer = raw;
    uint32_t word_offset, generation;
    expect(spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation) != NULL, "no room for the pinned writer", 0);
    writer->item = (spu_egpu_item){ .ea0 = ADDRESS_BASE + 0x700u, .need = 400u, .fmt = 1, .numv = 20u, .hdr = word_offset, .gen = generation };
    atomic_store(&writer->pinned, 1);
    while (!atomic_load(&writer->release)) sched_yield();
    writer->accepted = spu_egpu_publish(&writer->item);
    return NULL;
}
static void* frame_thread(void* raw)
{
    (void)raw;
    for (uint32_t turn = 0; turn < s_nreg; turn++) spu_egpu_frame();
    return NULL;
}
static void test_a_pinned_writer_holds_the_turnover(void)
{
    start_table("1", SPU_EGPU_PUB_APPEND);
    const uint32_t generation_before = spu_egpu_gen();
    PinnedWriter writer = { 0 };
    pthread_t writer_id, frames_id;
    pthread_create(&writer_id, NULL, pinned_writer_thread, &writer);
    while (!atomic_load(&writer.pinned)) sched_yield();
    pthread_create(&frames_id, NULL, frame_thread, NULL);
    usleep(30000);
    expect(spu_egpu_gen() == generation_before + s_nreg - 1u, "the turnover did not stop at a writer that held a pin on the region it empties", spu_egpu_gen());
    atomic_store(&writer.release, 1);
    pthread_join(writer_id, NULL);
    pthread_join(frames_id, NULL);
    expect(spu_egpu_gen() == generation_before + s_nreg, "the turnover did not finish after the writer committed", spu_egpu_gen());
    expect(s_turnover_waits >= 1u && s_turnover_wait_ns > 0u, "the turnover did not count the wait for a pinned writer", (uint32_t)s_turnover_waits);
    expect(!writer.accepted, "a publication into a region that was emptied meanwhile was accepted", 0);
    expect_not_found(ADDRESS_BASE + 0x710u, "an item of a retired region is found");
    expect_clean_table();
}


/* ------------------------------------------------------------------------------------------------ the newest item wins */

/* Three threads publish, one after the other (each waits for the lookup of the round before to end), items that all hold one address.
 * Each is newer than the last in every sense a reader can know, so the lookup must return the one published last, whatever thread
 * published it and whatever block of stamp numbers that thread draws from. */
static _Atomic uint32_t turn_counter;
static uint64_t turn_stamps[TURN_ROUNDS];

static void* turn_publisher(void* raw)
{
    const uint32_t thread_index = (uint32_t)(uintptr_t)raw;
    for (uint32_t round = thread_index; round < TURN_ROUNDS; round += TURN_THREADS) {
        while (atomic_load_explicit(&turn_counter, memory_order_acquire) != 2u * round) sched_yield();
        spu_egpu_item item;
        const uint32_t ea0 = ADDRESS_BASE + (round % TURN_START_VARIANTS) * TURN_START_STEP;
        expect(publish_item(ea0, TURN_ITEM_NEED, 0, 0, &item), "publication refused", round);
        turn_stamps[round] = item.seq;
        atomic_store_explicit(&turn_counter, 2u * round + 1u, memory_order_release);
    }
    return NULL;
}

static void test_the_newest_of_overlapping_items_wins_whichever_thread_published_it(void)
{
    atomic_store(&turn_counter, 0);
    memset(turn_stamps, 0, sizeof turn_stamps);
    spu_egpu_item first_on_main;
    expect(publish_item(ADDRESS_BASE + 0x40000u, 64u, 0, 0, &first_on_main), "publication refused", 0);
    pthread_t publishers[TURN_THREADS];
    for (uintptr_t i = 0; i < TURN_THREADS; i++) pthread_create(&publishers[i], NULL, turn_publisher, (void*)i);
    const unsigned long long ambiguous_before = egpu_append_ambiguous_total();
    for (uint32_t round = 0; round < TURN_ROUNDS; round++) {
        while (atomic_load_explicit(&turn_counter, memory_order_acquire) != 2u * round + 1u) sched_yield();
        spu_egpu_item found;
        expect(spu_egpu_find(ADDRESS_BASE + TURN_PROBE_OFFSET, &found), "an address held by live items is not found", round);
        expect(found.seq == turn_stamps[round], "the lookup did not return the item published last", round);
        if (round) expect(turn_stamps[round] > turn_stamps[round - 1u], "an item published later has the lower stamp number", round);
        atomic_store_explicit(&turn_counter, 2u * round + 2u, memory_order_release);
    }
    for (unsigned i = 0; i < TURN_THREADS; i++) pthread_join(publishers[i], NULL);
    const unsigned long long ambiguous = egpu_append_ambiguous_total() - ambiguous_before;
    const unsigned long long expected = s_expected_mode == SPU_EGPU_PUB_LOCKED ? 0u : TURN_ROUNDS - 1u;
    expect(ambiguous == expected, "the lookups that found two live items are not counted exactly", (uint32_t)ambiguous);
    spu_egpu_item found;
    spu_egpu_revoke(ADDRESS_BASE + ((TURN_ROUNDS - 1u) % TURN_START_VARIANTS) * TURN_START_STEP, turn_stamps[TURN_ROUNDS - 1u]);
    expect(spu_egpu_find(ADDRESS_BASE + TURN_PROBE_OFFSET, &found) && found.seq == turn_stamps[TURN_ROUNDS - 2u],
           "revoking the newest item did not uncover the one before it", 0);
    turn_frames(s_nreg);
    expect_clean_table();
}

/* ------------------------------------------------------------------------------------------------ handoff between threads */

typedef struct {
    _Atomic uint64_t stamp;   /* the item's stamp number, stored after its commit: 0 until then */
    _Atomic int seen;         /* the finder found the item */
    _Atomic int killed;       /* the killer's call has returned */
} Handoff;
static Handoff handoffs[HANDOFF_ROUNDS];

static uint32_t handoff_address(uint32_t round) { return HANDOFF_BASE + round * HANDOFF_STRIDE; }
static uint32_t handoff_need(uint32_t round) { return HANDOFF_NEED_BASE + HANDOFF_NEED_STEP * (round % HANDOFF_NEED_VARIANTS); }
static int handoff_kind(uint32_t round) { return (int)(round % HANDOFF_KINDS); }

static void wait_for_flag(_Atomic int* flag)
{
    for (unsigned spins = 0; !atomic_load_explicit(flag, memory_order_relaxed); spins++)
        if (spins >= HANDOFF_SPINS_BEFORE_YIELD) sched_yield();
}

static void* handoff_publisher(void* unused)
{
    (void)unused;
    for (uint32_t round = 0; round < HANDOFF_ROUNDS; round++) {
        const uint32_t ea0 = handoff_address(round), need = handoff_need(round);
        const int with_put = (int)(round & 1u);
        spu_egpu_item item;
        expect(publish_item(ea0, need, with_put ? ea0 : 0u, with_put ? ea0 + need : 0u, &item), "publication refused", round);
        atomic_store_explicit(&handoffs[round].stamp, item.seq, memory_order_relaxed);
        if (round < HANDOFF_LOCKSTEP_ROUNDS) wait_for_flag(handoff_kind(round) == HANDOFF_KEEP ? &handoffs[round].seen : &handoffs[round].killed);
    }
    return NULL;
}

static void* handoff_finder(void* unused)
{
    (void)unused;
    for (uint32_t round = 0; round < HANDOFF_ROUNDS; round++) {
        Handoff* const handoff = &handoffs[round];
        uint64_t stamp;
        for (unsigned spins = 0; !(stamp = atomic_load_explicit(&handoff->stamp, memory_order_relaxed)); spins++)
            if (spins >= HANDOFF_SPINS_BEFORE_YIELD) sched_yield();
        const uint32_t ea0 = handoff_address(round), probe = ea0 + HANDOFF_PROBE_OFFSET;
        spu_egpu_item found;
        expect(spu_egpu_find(probe, &found), "an item is not found by another thread after the flag of its commit was seen", round);
        expect(found.seq == stamp && found.ea0 == ea0, "another thread found another item than the one published", round);
        atomic_store_explicit(&handoff->seen, 1, memory_order_relaxed);
        if (handoff_kind(round) == HANDOFF_KEEP) continue;
        wait_for_flag(&handoff->killed);
        expect(!spu_egpu_find(probe, &found), "an item is found by another thread after the flag of its revoke was seen", round);
        expect(!spu_egpu_find(ea0 + handoff_need(round) - 1u, &found), "the end of a revoked item is found after the flag of its revoke was seen", round);
    }
    return NULL;
}

static void* handoff_killer(void* unused)
{
    (void)unused;
    for (uint32_t round = 0; round < HANDOFF_ROUNDS; round++) {
        const int kind = handoff_kind(round);
        if (kind == HANDOFF_KEEP) continue;
        Handoff* const handoff = &handoffs[round];
        wait_for_flag(&handoff->seen);
        const uint32_t ea0 = handoff_address(round);
        if (kind == HANDOFF_REVOKE_ITEM) spu_egpu_revoke(ea0, atomic_load_explicit(&handoff->stamp, memory_order_relaxed));
        else spu_egpu_revoke_range(ea0 + 4u, ea0 + 12u, 0);
        atomic_store_explicit(&handoff->killed, 1, memory_order_relaxed);
    }
    return NULL;
}

/* Items of the same pages the handed-off items live in, but other bytes: the same bucket heads are pushed and walked meanwhile. */
static void* handoff_noise(void* unused)
{
    (void)unused;
    for (uint32_t round = 0; round < HANDOFF_ROUNDS; round++) {
        const uint32_t ea0 = handoff_address(round) + HANDOFF_NOISE_OFFSET;
        spu_egpu_item item, found;
        expect(publish_item(ea0, HANDOFF_NOISE_NEED, 0, 0, &item), "a noise publication was refused", round);
        expect(spu_egpu_find(ea0 + HANDOFF_PROBE_OFFSET, &found) && found.seq == item.seq, "a thread did not find the item it published", round);
    }
    return NULL;
}

static void test_items_cross_between_threads_with_their_flags_and_their_kills(void)
{
    start_table("1", SPU_EGPU_PUB_APPEND);
    memset(handoffs, 0, sizeof handoffs);
    pthread_t publisher, finder, killer, noise;
    pthread_create(&publisher, NULL, handoff_publisher, NULL);
    pthread_create(&finder, NULL, handoff_finder, NULL);
    pthread_create(&killer, NULL, handoff_killer, NULL);
    pthread_create(&noise, NULL, handoff_noise, NULL);
    pthread_join(publisher, NULL);
    pthread_join(finder, NULL);
    pthread_join(killer, NULL);
    pthread_join(noise, NULL);
    unsigned long long range_kills = 0;
    for (uint32_t round = 0; round < HANDOFF_ROUNDS; round++) {
        spu_egpu_item found;
        const int found_now = spu_egpu_find(handoff_address(round) + HANDOFF_PROBE_OFFSET, &found);
        expect(found_now == (handoff_kind(round) == HANDOFF_KEEP), "an item is in the wrong state at the end", round);
        if (handoff_kind(round) == HANDOFF_REVOKE_RANGE) range_kills++;
    }
    spu_egpu_fold_stats();
    expect(g_spu_egpu_stats.published == 2u * HANDOFF_ROUNDS, "published is not the number of publications", (uint32_t)g_spu_egpu_stats.published);
    expect(g_spu_egpu_stats.overwritten == range_kills, "overwritten is not the number of items a range revoke took", (uint32_t)g_spu_egpu_stats.overwritten);
    expect(egpu_append_ambiguous_total() == 0, "a lookup found two live items among items that do not overlap", (uint32_t)egpu_append_ambiguous_total());
    turn_frames(s_nreg);
    expect_clean_table();
}

/* ------------------------------------------------------------------------------------------------ turnover and walkers */

typedef struct { _Atomic int inside; _Atomic int leave; } HeldWalker;

static void* held_walker_thread(void* raw)
{
    HeldWalker* const walker = raw;
    egpu_tslot* const slot = egpu_tslot_get();
    expect(slot != NULL, "no slot for the walker", 0);
    egpu_append_enter(slot);
    atomic_store(&walker->inside, 1);
    while (!atomic_load(&walker->leave)) sched_yield();
    egpu_append_leave(slot);
    return NULL;
}

static uint64_t monotonic_milliseconds(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u;
}

/* The renderer's turnover never waits for a walker. A walker that is held inside the table keeps the arenas retired meanwhile
 * (they are not rewritten under it); when the spares are used up the region has none and refuses its publications, until the
 * walker leaves and a later turnover finds the arenas free. */
static void test_the_turnover_does_not_wait_for_a_walker_held_up_inside_the_table(void)
{
    start_table("1", SPU_EGPU_PUB_APPEND);
    spu_egpu_item before;
    const uint32_t before_address = ADDRESS_BASE + 0x400u;
    expect(publish_item(before_address, 300u, 0, 0, &before), "publication refused", 0);
    egpu_append_region* const retiring_arena = s_app[spu_egpu_gen() % s_nreg];
    expect(retiring_arena != NULL, "the region has no arena", 0);
    HeldWalker walker = { 0 };
    pthread_t walker_id;
    pthread_create(&walker_id, NULL, held_walker_thread, &walker);
    while (!atomic_load(&walker.inside)) sched_yield();
    const uint64_t began = monotonic_milliseconds();
    const unsigned frames_while_held = s_nreg + 1u;
    turn_frames(frames_while_held);
    expect(monotonic_milliseconds() - began < HELD_WALKER_FRAMES_LIMIT_MS, "the turnover was held up by a walker", 0);
    expect(s_arena_deferrals == frames_while_held, "each retired arena a walker was inside should be deferred", (uint32_t)s_arena_deferrals);
    expect(s_arena_starved == frames_while_held - APPEND_SPARE_ARENAS, "the regions that found no spare arena are not counted", (uint32_t)s_arena_starved);
    expect(s_arena_state[retiring_arena->pool_index] == APPEND_ARENA_DRAINING, "an arena a walker was inside is not kept back", 0);
    expect(retiring_arena->rec[0].item.ea0 == before_address && retiring_arena->extent != 0,
           "an arena a walker was inside was rewritten", 0);
    expect(!publish_item(ADDRESS_BASE + 0x9000u, 64u, 0, 0, NULL), "a region without an arena accepted a publication", 0);
    spu_egpu_item found;
    expect(!spu_egpu_find(before_address + 8u, &found), "an item of a retired region is found", 0);
    atomic_store(&walker.leave, 1);
    pthread_join(walker_id, NULL);
    turn_frames(1);
    spu_egpu_item after;
    expect(publish_item(ADDRESS_BASE + 0xa000u, 64u, 0, 0, &after), "a region did not get its arena back after the walker left", 0);
    expect_found(ADDRESS_BASE + 0xa008u, after.seq, "an item published after the arenas came back is not found");
    expect(s_arena_starved == frames_while_held - APPEND_SPARE_ARENAS, "a turnover after the walker left found no arena", (uint32_t)s_arena_starved);
    turn_frames(s_nreg);
    expect_clean_table();
}

/* ------------------------------------------------------------------------------------------------ no slot, no abort */

typedef struct { int alloc_refused, found, bounds_empty; } NoSlotResult;
static void* allocator_that_fails(size_t bytes) { (void)bytes; return NULL; }
static void* thread_without_a_slot(void* raw)
{
    NoSlotResult* const result = raw;
    uint32_t word_offset, generation;
    result->alloc_refused = spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation) == NULL;
    spu_egpu_item found;
    result->found = spu_egpu_find(ADDRESS_BASE + 0x48u, &found);
    spu_egpu_revoke_range(ADDRESS_BASE, ADDRESS_BASE + 0x100u, 0);
    spu_egpu_revoke(ADDRESS_BASE + 0x40u, 1);
    uint32_t low = 7u, high = 7u;
    spu_egpu_bounds(&low, &high);
    result->bounds_empty = !low && !high;
    SPU_EGPU_ADD(frames, 5);
    return NULL;
}

static void test_a_thread_that_gets_no_slot_degrades_instead_of_aborting(void)
{
    start_table("1", SPU_EGPU_PUB_APPEND);
    spu_egpu_item item;
    expect(publish_item(ADDRESS_BASE + 0x40u, 200u, 0, 0, &item), "publication refused", 0);
    spu_egpu_fold_stats();
    const unsigned long long frames_before = g_spu_egpu_stats.frames, no_room_before = g_spu_egpu_stats.no_room;
    void* (*const normal_allocator)(size_t) = s_tslot_allocator;
    s_tslot_allocator = allocator_that_fails;
    NoSlotResult result = { 0 };
    pthread_t thread;
    pthread_create(&thread, NULL, thread_without_a_slot, &result);
    pthread_join(thread, NULL);
    s_tslot_allocator = normal_allocator;
    expect(result.alloc_refused, "a thread without a slot was given an allocation", 0);
    expect(!result.found, "a thread without a slot found an item", 0);
    expect(result.bounds_empty, "a thread without a slot read bounds", 0);
    expect(g_spu_egpu_stats.frames == frames_before + 5u, "a thread without a slot lost its counts", (uint32_t)g_spu_egpu_stats.frames);
    expect(g_spu_egpu_stats.no_room == no_room_before + 1u, "a refused allocation was not counted", (uint32_t)g_spu_egpu_stats.no_room);
    expect_found(ADDRESS_BASE + 0x48u, item.seq, "a thread without a slot damaged the table");
    turn_frames(s_nreg);
    expect_clean_table();
}

/* ------------------------------------------------------------------------------------------------ log text */

static void capture_start_table_log(const char* append_setting, int expected_mode, char* log)
{
    fflush(stderr);
    FILE* const capture = tmpfile();
    expect(capture != NULL, "no temporary file for the log", 0);
    const int saved_stderr = dup(STDERR_FILENO);
    dup2(fileno(capture), STDERR_FILENO);
    start_table(append_setting, expected_mode);
    fflush(stderr);
    dup2(saved_stderr, STDERR_FILENO);
    close(saved_stderr);
    rewind(capture);
    const size_t length = fread(log, 1, LOG_CAPACITY - 1u, capture);
    log[length] = '\0';
    fclose(capture);
}

static void test_the_start_up_log_names_only_the_features_in_force(void)
{
    static char log[LOG_CAPACITY];
    const char* const staged_features[] = { "[edge-cells] enabled", "PS3_EDGE_PUB_FAST=1 stage_slots" };
    for (unsigned mode = 0; mode < 3; mode++) {
        const char* const setting[] = { "0", "1", "2" };
        capture_start_table_log(setting[mode], (int)mode, log);
        for (unsigned feature = 0; feature < 2; feature++)
            expect((strstr(log, staged_features[feature]) != NULL) == (mode == SPU_EGPU_PUB_LOCKED),
                   "the start-up log disagrees with the features in force", mode);
        expect((strstr(log, "PS3_EDGE_PUB_APPEND=") != NULL) == (mode != SPU_EGPU_PUB_LOCKED),
               "the start-up log does not say the staged features are off", mode);
    }
}

int main(void)
{
    signal(SIGALRM, watchdog);
    alarm(WATCHDOG_SECONDS);
    ring_storage = calloc(1, RING_BYTES);
    expect(ring_storage != NULL, "no memory for the ring", 0);
    test_the_switch_is_read_strictly();
    run_deterministic_cases("1", SPU_EGPU_PUB_APPEND);
    run_deterministic_cases("2", SPU_EGPU_PUB_CHECK);
    run_deterministic_cases("0", SPU_EGPU_PUB_LOCKED);
    test_check_mode_against_the_locked_table_alone();
    test_check_mode_fills_a_region_and_refuses_alike();
    test_check_mode_against_the_locked_table_from_threads();
    test_check_mode_while_the_turnover_closes_regions();
    test_the_turnover_closes_its_region_under_the_table_lock_only_in_check_mode("0", SPU_EGPU_PUB_LOCKED);
    test_the_turnover_closes_its_region_under_the_table_lock_only_in_check_mode("1", SPU_EGPU_PUB_APPEND);
    test_the_turnover_closes_its_region_under_the_table_lock_only_in_check_mode("2", SPU_EGPU_PUB_CHECK);
    test_check_mode_notices_a_damaged_append_table();
    test_publishers_readers_revokers_and_turnovers_together(0);
    test_publishers_readers_revokers_and_turnovers_together(1);
    test_a_pinned_writer_holds_the_turnover();
    test_items_cross_between_threads_with_their_flags_and_their_kills();
    test_the_turnover_does_not_wait_for_a_walker_held_up_inside_the_table();
    test_a_thread_that_gets_no_slot_degrades_instead_of_aborting();
    test_the_start_up_log_names_only_the_features_in_force();
    puts("test_edge_append: all passed");
    return 0;
}
