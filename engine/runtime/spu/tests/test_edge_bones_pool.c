/* Host test of the per-frame bone matrix pool behind PS3_EDGE_BONES_GPU (spu_edge_bones.inc).
 * Single thread, one fact each:
 *   - a first piece is written to the ring and cached, a repeat of its bytes is a hit that points at the same ring words;
 *   - a piece inside a held run is a hit at the matching word offset of that run;
 *   - the same address with other bytes is a content miss: a second run is inserted and both runs keep serving their own bytes;
 *   - a translation exponent the shader cannot subtract exactly, an unaligned address, a size that is no whole matrix count and an
 *     empty piece are refused without taking ring or cache room;
 *   - more pieces than the descriptor holds and an absent ring refuse the link;
 *   - a full cache arena, a full ring region and a full shard table each refuse, return the writer pin and never run over;
 *   - a frame turnover forgets the runs of the region it reuses and gives its cache back;
 *   - in pressure mode (a 128 MB ring shared as one pool of spans) a run takes its room from the region's span, next to the items and
 *     without touching the region's byte counter; it lands inside the span window, is padded past the physical end of the ring like an
 *     item, and a span without room refuses and takes nothing.
 * Several threads, plus a thread that turns the frames over, in both ring modes: every hit and every insert is checked against the bytes
 * asked for, in the ring (read by another thread than the one that wrote it) and in the cache, and no two runs of one region overlap,
 * nor does a run overlap an item allocated in the same frame.
 * The ring source is included so the test can read the pool's tables and the ring regions. */
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../spu_edge_gpu.c"

enum {
    RING_BYTES = 64u << 20,
    ARENA_KB = 256,
    ARENA_BYTES = ARENA_KB * 1024,
    WORDS_PER_MATRIX = EDGE_BONES_MATRIX_BYTES / 4,
    SKELETON_BASE = 0x10000000u,
    SKELETON_STRIDE = 0x100000u,
    SKELETONS = 24,
    MATRICES_PER_SKELETON = 192,
    WORKER_THREADS = 4,
    OPERATIONS_PER_WORKER = 40000,
    LONGEST_SHORT_RUN_MATRICES = 40,
    ONE_IN_N_LONG_RUNS = 16,
    FRAME_GAP_MICROSECONDS = 300,
    WATCHDOG_SECONDS = 180,
    SHARD_SPAN_BYTES = 1u << BONES_SHARD_SHIFT,
    RANDOM_MULTIPLIER = 1664525u,
    RANDOM_INCREMENT = 1013904223u,
    EXPONENT_FIRST = 100,
    EXPONENT_SPREAD = EDGE_BONES_MAX_EXPONENT - EXPONENT_FIRST + 1,
    EXPONENT_TOO_LARGE = EDGE_BONES_MAX_EXPONENT + 1,
    SINGLE_THREAD_BASE = 0x20000000u,
    RESERVED_ALLOCATION_BYTES = 16,
    LOG_ENTRIES_PER_WORKER = 20000,
    PRESSURE_FRAME_ITEM_BYTES = 20u << 20,
    PRESSURE_TAIL_LEFT_BYTES = 64,
    TAIL_CROSSING_RUN_MATRICES = 4,
    SPAN_REMAINDER_MATRICES = 5,
    SPAN_REFUSED_RUN_MATRICES = SPAN_REMAINDER_MATRICES + 1,
    PRESSURE_FRAME_ATTEMPTS = 16
};

static void fail(const char* what)
{
    fprintf(stderr, "FAIL: %s\n", what);
    abort();
}
static void watchdog(int sig) { (void)sig; fputs("FAIL: watchdog, a thread is stuck\n", stderr); abort(); }

static uint32_t next_random(uint32_t* state) { return *state = *state * RANDOM_MULTIPLIER + RANDOM_INCREMENT; }

static void store_be32(uint8_t* at, uint32_t word)
{
    at[0] = (uint8_t)(word >> 24); at[1] = (uint8_t)(word >> 16); at[2] = (uint8_t)(word >> 8); at[3] = (uint8_t)word;
}

/* matrices whose translation words have an exponent the pool accepts; `seed` names the content */
static void fill_matrices(uint8_t* out, uint32_t matrices, uint32_t seed)
{
    uint32_t state = seed * 2654435761u + 1u;
    for (uint32_t m = 0; m < matrices; m++)
        for (uint32_t word = 0; word < WORDS_PER_MATRIX; word++) {
            uint32_t value = next_random(&state);
            if (word % EDGE_BONES_ROW_WORDS == EDGE_BONES_TRANSLATION_WORD)
                value = (value & 0x807FFFFFu) | ((EXPONENT_FIRST + (next_random(&state) >> 8) % EXPONENT_SPREAD) << 23);
            store_be32(out + 4u * (WORDS_PER_MATRIX * m + word), value);
        }
}

static void pin_and_check_run(const spu_edge_bones_link* link, unsigned piece, const uint8_t* wanted, uint32_t bytes, const char* what)
{
    const uint8_t* ring = s_upload.ring + 4ull * link->word_offset[piece];
    if (memcmp(ring, wanted, bytes)) fail(what);
    if (memcmp(link->shadow[piece], wanted, bytes)) fail("the cached copy of a linked run differs from the bytes asked for");
}

static uint8_t* ring_storage;
static uint8_t* pressure_ring_storage;

static void start_ring_in_region_mode(void)
{
    unsetenv("PS3_EDGE_PRESSURE");
    unsetenv("PS3_EDGE_RESIDENT");
    setenv("PS3RECOMP_EDGE_GPUSKIN", "1", 1);
    setenv("PS3_EDGE_BONES_POOL_KB", "256", 1);
    spu_egpu_set_ring(ring_storage, RING_BYTES);
    if (!spu_egpu_ready()) fail("the ring did not come up");
    if (s_pressure) fail("pressure mode came up on a ring that is too small for it");
    spu_edge_bones_set_mode(EDGE_BONES_CHECK);
}

static void start_ring_in_pressure_mode(void)
{
    setenv("PS3RECOMP_EDGE_GPUSKIN", "1", 1);
    setenv("PS3_EDGE_BONES_POOL_KB", "256", 1);
    setenv("PS3_EDGE_RESIDENT", "1", 1);
    setenv("PS3_EDGE_PRESSURE", "1", 1);
    spu_egpu_set_ring(pressure_ring_storage, MESH_MIN_RING);
    if (!spu_egpu_ready()) fail("the pressure ring did not come up");
    if (!s_pressure) fail("pressure mode did not come up");
    spu_edge_bones_set_mode(EDGE_BONES_CHECK);
}

static void start_ring(void) { start_ring_in_region_mode(); }

static void assert_no_pins(void)
{
    for (uint32_t region = 0; region < s_nreg; region++)
        if (__atomic_load_n(&s_reg[region].writers, __ATOMIC_SEQ_CST)) fail("a writer pin was not given back");
}

static int link_one(uint32_t ea, const uint8_t* data, uint32_t bytes, spu_edge_bones_link* link, spu_edge_bones_outcome* outcome)
{
    const spu_edge_bones_piece piece = { ea, bytes, data };
    return spu_edge_bones_link_pieces(&piece, 1, link, outcome);
}

static void test_a_repeat_is_a_hit_and_a_contained_piece_points_inside_the_run(void)
{
    start_ring();
    uint8_t data[EDGE_BONES_MATRIX_BYTES * 8];
    fill_matrices(data, 8, 1);
    spu_edge_bones_link first, again, inside;
    spu_edge_bones_outcome first_outcome, again_outcome, inside_outcome;
    if (!link_one(SINGLE_THREAD_BASE, data, sizeof data, &first, &first_outcome)) fail("the first piece was refused");
    if (first_outcome.inserts != 1 || first_outcome.hits || first_outcome.bytes_inserted != sizeof data) fail("the first piece was not inserted once");
    pin_and_check_run(&first, 0, data, sizeof data, "the ring does not hold the inserted run");
    if (first.matrices[0] != 8 || first.generation != spu_egpu_gen()) fail("the link does not name the run's matrices and generation");
    if (!link_one(SINGLE_THREAD_BASE, data, sizeof data, &again, &again_outcome)) fail("a repeat was refused");
    if (again_outcome.hits != 1 || again_outcome.inserts || again.word_offset[0] != first.word_offset[0] || again.shadow[0] != first.shadow[0])
        fail("a repeat is not a hit at the same run");
    const uint32_t skipped = 3;
    if (!link_one(SINGLE_THREAD_BASE + EDGE_BONES_MATRIX_BYTES * skipped, data + EDGE_BONES_MATRIX_BYTES * skipped,
                  EDGE_BONES_MATRIX_BYTES * 4, &inside, &inside_outcome)) fail("a contained piece was refused");
    if (inside_outcome.hits != 1 || inside_outcome.inserts) fail("a contained piece is not a hit");
    if (inside.word_offset[0] != first.word_offset[0] + skipped * WORDS_PER_MATRIX ||
        inside.shadow[0] != first.shadow[0] + EDGE_BONES_MATRIX_BYTES * skipped)
        fail("a contained piece does not point inside the run");
    pin_and_check_run(&inside, 0, data + EDGE_BONES_MATRIX_BYTES * skipped, EDGE_BONES_MATRIX_BYTES * 4, "the ring does not hold the contained piece");
    assert_no_pins();
    printf("  a repeat is a hit, a contained piece points inside the run\n");
}

static void test_other_bytes_at_a_held_address_make_a_second_run_and_both_keep_serving(void)
{
    start_ring();
    uint8_t before[EDGE_BONES_MATRIX_BYTES * 4], after[EDGE_BONES_MATRIX_BYTES * 4];
    fill_matrices(before, 4, 10);
    fill_matrices(after, 4, 11);
    spu_edge_bones_link a, b, a_again, b_again;
    spu_edge_bones_outcome oa, ob, oa2, ob2;
    if (!link_one(SINGLE_THREAD_BASE, before, sizeof before, &a, &oa)) fail("the first bytes were refused");
    if (!link_one(SINGLE_THREAD_BASE, after, sizeof after, &b, &ob)) fail("the changed bytes were refused");
    if (ob.content_misses != 1 || ob.inserts != 1 || ob.hits) fail("changed bytes at a held address are not one content miss and one insert");
    if (a.word_offset[0] == b.word_offset[0]) fail("two different byte strings share a ring offset");
    if (!link_one(SINGLE_THREAD_BASE, before, sizeof before, &a_again, &oa2) || oa2.hits != 1 || a_again.word_offset[0] != a.word_offset[0])
        fail("the first run stopped serving its bytes");
    if (!link_one(SINGLE_THREAD_BASE, after, sizeof after, &b_again, &ob2) || ob2.hits != 1 || b_again.word_offset[0] != b.word_offset[0])
        fail("the second run does not serve its bytes");
    pin_and_check_run(&a_again, 0, before, sizeof before, "the first run's ring bytes changed");
    pin_and_check_run(&b_again, 0, after, sizeof after, "the second run's ring bytes are wrong");
    assert_no_pins();
    printf("  other bytes at a held address make a second run, both keep serving\n");
}

static void test_refusals_take_no_room(void)
{
    start_ring();
    const uint32_t generation = spu_egpu_gen(), region = generation % s_nreg;
    const uint32_t ring_used = __atomic_load_n(&s_reg[region].used, __ATOMIC_RELAXED);
    const uint32_t arena_used = __atomic_load_n(&s_bones_arena_used[region], __ATOMIC_RELAXED);
    uint8_t data[EDGE_BONES_MATRIX_BYTES * 4];
    fill_matrices(data, 4, 20);
    spu_edge_bones_link link;
    spu_edge_bones_outcome outcome;

    uint8_t bad_exponent[EDGE_BONES_MATRIX_BYTES * 4];
    memcpy(bad_exponent, data, sizeof data);
    const uint32_t translation_at = EDGE_BONES_MATRIX_BYTES * 2 + 4u * (EDGE_BONES_ROW_WORDS * 1 + EDGE_BONES_TRANSLATION_WORD);
    store_be32(bad_exponent + translation_at, (uint32_t)EXPONENT_TOO_LARGE << 23);
    if (link_one(SINGLE_THREAD_BASE, bad_exponent, sizeof bad_exponent, &link, &outcome) || outcome.reason != EDGE_BONES_RANGE)
        fail("a translation exponent past the exact range was linked");
    if (link_one(SINGLE_THREAD_BASE + 8u, data, sizeof data, &link, &outcome) || outcome.reason != EDGE_BONES_RANGE) fail("an unaligned address was linked");
    if (link_one(SINGLE_THREAD_BASE, data, sizeof data - 4u, &link, &outcome) || outcome.reason != EDGE_BONES_RANGE) fail("a size that is no matrix count was linked");
    if (link_one(SINGLE_THREAD_BASE, data, 0, &link, &outcome) || outcome.reason != EDGE_BONES_RANGE) fail("an empty piece was linked");
    static uint8_t too_long[(EDGE_BONES_MAX_MATRICES + 1) * EDGE_BONES_MATRIX_BYTES];
    fill_matrices(too_long, EDGE_BONES_MAX_MATRICES + 1, 21);
    if (link_one(SINGLE_THREAD_BASE, too_long, sizeof too_long, &link, &outcome) || outcome.reason != EDGE_BONES_RANGE) fail("a run past the matrix limit was linked");
    if (__atomic_load_n(&s_reg[region].used, __ATOMIC_RELAXED) != ring_used || __atomic_load_n(&s_bones_arena_used[region], __ATOMIC_RELAXED) != arena_used)
        fail("a refused piece took ring or cache room");

    const spu_edge_bones_piece three[3] = { { SINGLE_THREAD_BASE, sizeof data, data }, { SINGLE_THREAD_BASE + 0x10000u, sizeof data, data },
                                            { SINGLE_THREAD_BASE + 0x20000u, sizeof data, data } };
    if (spu_edge_bones_link_pieces(three, 3, &link, &outcome) || outcome.reason != EDGE_BONES_NO_RING) fail("three pieces were linked");
    if (spu_edge_bones_link_pieces(three, 0, &link, &outcome) || outcome.reason != EDGE_BONES_NO_RING) fail("no pieces were linked");
    assert_no_pins();
    printf("  exponent, alignment, size and piece count refuse without taking room\n");
}

static void test_two_pieces_link_into_one_frame(void)
{
    start_ring();
    uint8_t first_run[EDGE_BONES_MATRIX_BYTES * 5], second_run[EDGE_BONES_MATRIX_BYTES * 3];
    fill_matrices(first_run, 5, 30);
    fill_matrices(second_run, 3, 31);
    const spu_edge_bones_piece pieces[2] = { { SINGLE_THREAD_BASE, sizeof first_run, first_run },
                                             { SINGLE_THREAD_BASE + 0x40000u, sizeof second_run, second_run } };
    spu_edge_bones_link link;
    spu_edge_bones_outcome outcome;
    if (!spu_edge_bones_link_pieces(pieces, 2, &link, &outcome) || outcome.inserts != 2) fail("two pieces were not inserted");
    if (link.matrices[0] != 5 || link.matrices[1] != 3) fail("the link does not count both runs");
    pin_and_check_run(&link, 0, first_run, sizeof first_run, "run 0 is not in the ring");
    pin_and_check_run(&link, 1, second_run, sizeof second_run, "run 1 is not in the ring");
    assert_no_pins();
    printf("  two pieces link into one frame\n");
}

static void test_a_full_arena_a_full_region_and_a_full_shard_refuse_and_give_the_pin_back(void)
{
    start_ring();
    spu_edge_bones_link link;
    spu_edge_bones_outcome outcome;
    static uint8_t data[EDGE_BONES_MAX_MATRICES * EDGE_BONES_MATRIX_BYTES];
    fill_matrices(data, EDGE_BONES_MAX_MATRICES, 40);
    const uint32_t region = spu_egpu_gen() % s_nreg;

    uint32_t linked = 0;
    for (uint32_t i = 0; i < 4 * ARENA_BYTES / sizeof data; i++) {
        data[0] ^= (uint8_t)(i + 1);
        if (!link_one(SINGLE_THREAD_BASE + i * 0x4000u, data, sizeof data, &link, &outcome)) {
            if (outcome.reason != EDGE_BONES_RING_FULL) fail("a full cache arena refused for another reason");
            break;
        }
        linked++;
    }
    if (!linked || linked * sizeof data > ARENA_BYTES) fail("the cache arena took more than its size");
    if (__atomic_load_n(&s_bones_arena_used[region], __ATOMIC_RELAXED) > s_bones_arena_bytes) fail("the cache arena counter ran over the arena");
    assert_no_pins();

    spu_egpu_frame();
    uint32_t word_offset, generation;
    const uint32_t next_region = spu_egpu_gen() % s_nreg;
    if (__atomic_load_n(&s_bones_arena_used[next_region], __ATOMIC_RELAXED)) fail("a region about to be used still holds cached copies");
    const uint32_t leave = 1024;
    if (!spu_egpu_alloc(s_region - leave, &word_offset, &generation)) fail("the region could not be filled for the test");
    spu_edge_bones_abandon(generation);
    const uint32_t ring_used = __atomic_load_n(&s_reg[next_region].used, __ATOMIC_RELAXED);
    if (link_one(SINGLE_THREAD_BASE, data, sizeof data, &link, &outcome) || outcome.reason != EDGE_BONES_RING_FULL) fail("a full ring region did not refuse");
    if (__atomic_load_n(&s_reg[next_region].used, __ATOMIC_RELAXED) != ring_used) fail("a refused insert moved the region's cursor");
    assert_no_pins();

    spu_egpu_frame();
    uint32_t refused_for_table = 0;
    static uint8_t one_matrix[EDGE_BONES_MATRIX_BYTES];
    for (uint32_t i = 0; i < 4 * BONES_SHARD_RUNS; i++) {
        fill_matrices(one_matrix, 1, 1000 + i);
        if (!link_one(SINGLE_THREAD_BASE + i * EDGE_BONES_MATRIX_BYTES, one_matrix, sizeof one_matrix, &link, &outcome)) {
            if (outcome.reason != EDGE_BONES_TABLE_FULL) fail("a full shard refused for another reason");
            refused_for_table++;
        }
    }
    if (refused_for_table != 3 * BONES_SHARD_RUNS) fail("a full shard did not refuse exactly the overflow");
    assert_no_pins();
    printf("  a full arena, region and shard refuse, never run over, and give the pin back\n");
}

static void test_a_frame_turnover_forgets_runs_and_gives_the_cache_back(void)
{
    start_ring();
    uint8_t data[EDGE_BONES_MATRIX_BYTES * 2];
    fill_matrices(data, 2, 50);
    spu_edge_bones_link link, relinked;
    spu_edge_bones_outcome outcome, second_outcome;
    if (!link_one(SINGLE_THREAD_BASE, data, sizeof data, &link, &outcome) || outcome.inserts != 1) fail("the run was not inserted");
    spu_egpu_frame();
    if (!link_one(SINGLE_THREAD_BASE, data, sizeof data, &relinked, &second_outcome)) fail("the run was refused in the next frame");
    if (second_outcome.hits || second_outcome.inserts != 1 || relinked.generation == link.generation)
        fail("a run of an earlier frame was found in the next frame");
    for (uint32_t turn = 1; turn < s_nreg; turn++) spu_egpu_frame();
    const uint32_t region = spu_egpu_gen() % s_nreg;
    if (__atomic_load_n(&s_bones_arena_used[region], __ATOMIC_RELAXED)) fail("the cache of a reused region was not given back");
    assert_no_pins();
    printf("  a frame turnover forgets the runs of the region it reuses and gives its cache back\n");
}

static uint32_t distance_from_window_start(uint32_t ring_byte, uint32_t window_start)
{
    return ring_byte >= window_start ? ring_byte - window_start : ring_byte + PRESSURE_SPAN - window_start;
}

static void assert_run_lies_in_span_window(const egpu_region* region, const spu_edge_bones_link* link, uint32_t bytes, const char* what)
{
    const uint64_t window = __atomic_load_n(&region->span.window, __ATOMIC_RELAXED);
    const uint32_t at = 4u * link->word_offset[0];
    if ((uint64_t)at + bytes > PRESSURE_SPAN) fail("a run crosses the physical end of the ring");
    if ((uint64_t)distance_from_window_start(at, (uint32_t)window) + bytes > (window >> 32)) fail(what);
}

static uint32_t span_payload_bytes(const egpu_region* region) { return (uint32_t)__atomic_load_n(&region->span.cursor, __ATOMIC_RELAXED); }
static uint32_t span_padding_bytes(const egpu_region* region) { return (uint32_t)(__atomic_load_n(&region->span.cursor, __ATOMIC_RELAXED) >> 32); }

static void test_pressure_a_run_takes_its_room_from_the_span_beside_the_items(void)
{
    start_ring_in_pressure_mode();
    uint8_t data[EDGE_BONES_MATRIX_BYTES * 8];
    fill_matrices(data, 8, 70);
    egpu_region* const region = &s_reg[spu_egpu_gen() % s_nreg];
    const uint32_t payload_before = span_payload_bytes(region);
    spu_edge_bones_link first, again, refused;
    spu_edge_bones_outcome first_outcome, again_outcome, refused_outcome;
    if (!link_one(SINGLE_THREAD_BASE, data, sizeof data, &first, &first_outcome)) fail("the first piece was refused in pressure mode");
    if (first_outcome.inserts != 1 || first_outcome.hits) fail("the first piece was not inserted once in pressure mode");
    assert_run_lies_in_span_window(region, &first, sizeof data, "a run lies outside the span window");
    if (span_payload_bytes(region) - payload_before != sizeof data) fail("the span's cursor did not move by the run's size");
    if (__atomic_load_n(&region->used, __ATOMIC_RELAXED)) fail("an insert wrote the region's byte counter, which only a sealed span sets");
    pin_and_check_run(&first, 0, data, sizeof data, "the ring does not hold the run inserted in pressure mode");
    if (!link_one(SINGLE_THREAD_BASE, data, sizeof data, &again, &again_outcome) || again_outcome.hits != 1 || again.word_offset[0] != first.word_offset[0])
        fail("a repeat is not a hit at the same run in pressure mode");
    if (span_payload_bytes(region) - payload_before != sizeof data) fail("a hit took span room");

    uint8_t bad_exponent[sizeof data];
    memcpy(bad_exponent, data, sizeof data);
    store_be32(bad_exponent + 4u * EDGE_BONES_TRANSLATION_WORD, (uint32_t)EXPONENT_TOO_LARGE << 23);
    if (link_one(SINGLE_THREAD_BASE + 0x1000u, bad_exponent, sizeof bad_exponent, &refused, &refused_outcome) || refused_outcome.reason != EDGE_BONES_RANGE)
        fail("a translation exponent past the exact range was linked in pressure mode");
    if (span_payload_bytes(region) - payload_before != sizeof data) fail("a refused piece took span room");

    uint32_t item_words, item_generation;
    if (!spu_egpu_alloc(RESERVED_ALLOCATION_BYTES, &item_words, &item_generation)) fail("an item could not be allocated beside the run");
    spu_edge_bones_abandon(item_generation);
    const uint32_t item_at = 4u * item_words, run_at = 4u * first.word_offset[0];
    if (item_generation != first.generation || (run_at < item_at + RESERVED_ALLOCATION_BYTES && item_at < run_at + sizeof data))
        fail("an item and a run of one frame overlap in the span");
    assert_no_pins();
    printf("  pressure: a run takes span room beside the items, a hit and a refusal take none\n");
}

static void test_pressure_a_run_that_would_cross_the_end_of_the_ring_starts_at_the_ring_start(void)
{
    start_ring_in_pressure_mode();
    uint8_t data[EDGE_BONES_MATRIX_BYTES * TAIL_CROSSING_RUN_MATRICES], next_data[sizeof data];
    fill_matrices(data, TAIL_CROSSING_RUN_MATRICES, 71);
    fill_matrices(next_data, TAIL_CROSSING_RUN_MATRICES, 72);
    for (unsigned attempt = 0; attempt < PRESSURE_FRAME_ATTEMPTS; attempt++) {
        egpu_region* const region = &s_reg[spu_egpu_gen() % s_nreg];
        const uint64_t window = __atomic_load_n(&region->span.window, __ATOMIC_RELAXED);
        const uint32_t room_to_ring_end = PRESSURE_SPAN - (uint32_t)window;
        uint32_t item_words, item_generation;
        const int tail_is_reachable = room_to_ring_end > PRESSURE_TAIL_LEFT_BYTES && room_to_ring_end - PRESSURE_TAIL_LEFT_BYTES <= (window >> 32);
        const uint32_t item_bytes = tail_is_reachable ? room_to_ring_end - PRESSURE_TAIL_LEFT_BYTES : PRESSURE_FRAME_ITEM_BYTES;
        if (!spu_egpu_alloc(item_bytes, &item_words, &item_generation)) fail("an item filling the span up to the ring's end was refused");
        spu_edge_bones_abandon(item_generation);
        if (!tail_is_reachable) { spu_egpu_frame(); continue; }

        spu_edge_bones_link first, second;
        spu_edge_bones_outcome first_outcome, second_outcome;
        if (!link_one(SINGLE_THREAD_BASE, data, sizeof data, &first, &first_outcome)) fail("a run past the ring's end was refused");
        if (first.word_offset[0] != 0) fail("a run that would cross the end of the ring does not start at the ring's start");
        if (span_padding_bytes(region) != PRESSURE_TAIL_LEFT_BYTES) fail("the tail the run skipped was not charged to the span once");
        assert_run_lies_in_span_window(region, &first, sizeof data, "the wrapped run lies outside the span window");
        pin_and_check_run(&first, 0, data, sizeof data, "the ring does not hold the wrapped run");
        if (!link_one(SINGLE_THREAD_BASE + 0x1000u, next_data, sizeof next_data, &second, &second_outcome) || 4u * second.word_offset[0] != sizeof data)
            fail("the run after a wrapped run does not follow it");
        assert_run_lies_in_span_window(region, &second, sizeof next_data, "the run after the wrapped run lies outside the span window");
        assert_no_pins();
        printf("  pressure: a run that would cross the end of the ring starts at the ring start and the skipped tail is charged once\n");
        return;
    }
    fail("the end of the ring was never reached");
}

static void test_pressure_a_full_span_refuses_exactly_what_does_not_fit_and_takes_nothing(void)
{
    start_ring_in_pressure_mode();
    egpu_region* const region = &s_reg[spu_egpu_gen() % s_nreg];
    const uint32_t capacity = (uint32_t)(__atomic_load_n(&region->span.window, __ATOMIC_RELAXED) >> 32);
    const uint32_t remainder_bytes = SPAN_REMAINDER_MATRICES * EDGE_BONES_MATRIX_BYTES;
    uint32_t item_words, item_generation;
    if (!spu_egpu_alloc(capacity - remainder_bytes, &item_words, &item_generation)) fail("the span could not be filled for the test");
    spu_edge_bones_abandon(item_generation);
    static uint8_t data[EDGE_BONES_MATRIX_BYTES * SPAN_REFUSED_RUN_MATRICES];
    fill_matrices(data, SPAN_REFUSED_RUN_MATRICES, 73);
    spu_edge_bones_link link;
    spu_edge_bones_outcome outcome;
    const uint64_t cursor_before = __atomic_load_n(&region->span.cursor, __ATOMIC_RELAXED);
    if (link_one(SINGLE_THREAD_BASE, data, sizeof data, &link, &outcome) || outcome.reason != EDGE_BONES_RING_FULL) fail("a run longer than the span's room did not refuse");
    if (__atomic_load_n(&region->span.cursor, __ATOMIC_RELAXED) != cursor_before) fail("a refused run moved the span's cursor");
    assert_no_pins();
    if (!link_one(SINGLE_THREAD_BASE + 0x1000u, data, remainder_bytes, &link, &outcome)) fail("a run that fits the span's room exactly was refused");
    if (span_payload_bytes(region) + span_padding_bytes(region) != capacity) fail("the exact fit did not use the span's last byte");
    if (link_one(SINGLE_THREAD_BASE + 0x2000u, data, EDGE_BONES_MATRIX_BYTES, &link, &outcome) || outcome.reason != EDGE_BONES_RING_FULL)
        fail("a run into a full span did not refuse");
    assert_no_pins();
    printf("  pressure: a run that fits the span exactly links, one more refuses, a refusal takes nothing and gives the pin back\n");
}

typedef struct { uint32_t generation, ring_word, bytes; const uint8_t* shadow; } insert_record;
typedef struct { insert_record* log; uint32_t logged; uint32_t seed; uint64_t operations, linked, hits, inserts, checked; } worker_state;

static _Atomic uint32_t skeleton_version[SKELETONS];
static _Atomic int workers_running;

static _Atomic uint32_t frame_turnovers;

static void* turnover_main(void* unused)
{
    (void)unused;
    while (atomic_load(&workers_running) > 0) {
        for (uint32_t k = 0; k < SKELETONS; k++) atomic_fetch_add(&skeleton_version[k], 1u);
        spu_egpu_frame();
        atomic_fetch_add(&frame_turnovers, 1u);
        usleep(FRAME_GAP_MICROSECONDS);
    }
    return NULL;
}

static void check_linked_piece_under_a_pin(const spu_edge_bones_link* link, const uint8_t* data, uint32_t bytes, worker_state* w)
{
    uint32_t word_offset, generation;
    uint8_t* const pinned = spu_egpu_alloc(RESERVED_ALLOCATION_BYTES, &word_offset, &generation);
    if (!pinned) return;
    if (generation == link->generation) {
        pin_and_check_run(link, 0, data, bytes, "the ring bytes of a linked piece differ from the bytes asked for");
        const uint32_t run_at = 4u * link->word_offset[0], item_at = 4u * word_offset;
        if (run_at < item_at + RESERVED_ALLOCATION_BYTES && item_at < run_at + bytes) fail("an item allocated in the frame of a linked run overlaps the run");
        if (s_pressure) assert_run_lies_in_span_window(&s_reg[generation % s_nreg], link, bytes, "a linked run lies outside the span window of its frame");
        w->checked++;
    }
    spu_edge_bones_abandon(generation);
}

static void* worker_main(void* raw)
{
    worker_state* w = raw;
    uint8_t data[MATRICES_PER_SKELETON * EDGE_BONES_MATRIX_BYTES];
    for (uint32_t op = 0; op < OPERATIONS_PER_WORKER; op++) {
        const uint32_t skeleton = (next_random(&w->seed) >> 8) % SKELETONS;
        const uint32_t longest = (next_random(&w->seed) >> 8) % ONE_IN_N_LONG_RUNS ? LONGEST_SHORT_RUN_MATRICES : MATRICES_PER_SKELETON;
        const uint32_t first = (next_random(&w->seed) >> 8) % MATRICES_PER_SKELETON;
        uint32_t count = 1u + (next_random(&w->seed) >> 8) % longest;
        if (count > MATRICES_PER_SKELETON - first) count = MATRICES_PER_SKELETON - first;
        const uint32_t version = atomic_load(&skeleton_version[skeleton]);
        for (uint32_t m = 0; m < count; m++) fill_matrices(data + (size_t)EDGE_BONES_MATRIX_BYTES * m, 1, ((skeleton * MATRICES_PER_SKELETON + first + m) << 12) + version);
        const uint32_t bytes = count * EDGE_BONES_MATRIX_BYTES;
        spu_edge_bones_link link;
        spu_edge_bones_outcome outcome;
        w->operations++;
        if (!link_one(SKELETON_BASE + skeleton * SKELETON_STRIDE + first * EDGE_BONES_MATRIX_BYTES, data, bytes, &link, &outcome)) continue;
        w->linked++;
        w->hits += outcome.hits;
        w->inserts += outcome.inserts;
        if (link.matrices[0] != count) fail("a link counts other matrices than the piece");
        const uint32_t region = link.generation % s_nreg;
        const uint32_t region_first_word = region * s_region / 4, region_end_word = (region + 1) * s_region / 4;
        if (!s_pressure && (link.word_offset[0] < region_first_word || link.word_offset[0] + bytes / 4 > region_end_word)) fail("a linked run lies outside its region");
        check_linked_piece_under_a_pin(&link, data, bytes, w);
        if (outcome.inserts && w->logged < LOG_ENTRIES_PER_WORKER)
            w->log[w->logged++] = (insert_record){ link.generation, link.word_offset[0], bytes, link.shadow[0] };
    }
    atomic_fetch_sub(&workers_running, 1);
    return NULL;
}

static int records_overlap(const insert_record* a, const insert_record* b)
{
    if (a->generation != b->generation) return 0;
    const int rings_overlap = a->ring_word < b->ring_word + b->bytes / 4 && b->ring_word < a->ring_word + a->bytes / 4;
    const int caches_overlap = a->shadow < b->shadow + b->bytes && b->shadow < a->shadow + a->bytes;
    return rings_overlap || caches_overlap;
}

static void test_threads_and_frame_turnovers_keep_every_linked_run_exact_and_apart(void (*start_ring_in_mode)(void), const char* ring_mode)
{
    start_ring_in_mode();
    spu_edge_bones_set_mode(EDGE_BONES_CHECK);
    atomic_store(&frame_turnovers, 0u);
    static worker_state workers[WORKER_THREADS];
    pthread_t threads[WORKER_THREADS], turner;
    atomic_store(&workers_running, WORKER_THREADS);
    for (int i = 0; i < WORKER_THREADS; i++) {
        workers[i] = (worker_state){ .log = calloc(LOG_ENTRIES_PER_WORKER, sizeof(insert_record)), .seed = 77u + 1000u * (uint32_t)i };
        assert(workers[i].log);
        pthread_create(&threads[i], NULL, worker_main, &workers[i]);
    }
    pthread_create(&turner, NULL, turnover_main, NULL);
    for (int i = 0; i < WORKER_THREADS; i++) pthread_join(threads[i], NULL);
    pthread_join(turner, NULL);
    uint64_t operations = 0, linked = 0, hits = 0, inserts = 0, checked = 0, compared_pairs = 0;
    for (int i = 0; i < WORKER_THREADS; i++) {
        operations += workers[i].operations; linked += workers[i].linked; hits += workers[i].hits; inserts += workers[i].inserts; checked += workers[i].checked;
        for (int j = i; j < WORKER_THREADS; j++)
            for (uint32_t a = 0; a < workers[i].logged; a++)
                for (uint32_t b = i == j ? a + 1 : 0; b < workers[j].logged; b++) {
                    compared_pairs++;
                    if (records_overlap(&workers[i].log[a], &workers[j].log[b])) fail("two runs of one frame overlap in the ring or the cache");
                }
    }
    assert_no_pins();
    if (!hits || !inserts || !checked) fail("the stress run did not reach hits, inserts and checks");
    if (__atomic_load_n(&s_bones_stat[EDGE_BONES_STAT_SHADOW_MISMATCH], __ATOMIC_RELAXED)) fail("a cached copy differs from the ring bytes just written");
    printf("  %s: %d threads and %u frame turnovers: %llu operations, %llu linked (%llu hits, %llu inserts), %llu ring and cache comparisons, %llu run pairs apart\n",
           ring_mode, WORKER_THREADS, (unsigned)atomic_load(&frame_turnovers), (unsigned long long)operations, (unsigned long long)linked, (unsigned long long)hits,
           (unsigned long long)inserts, (unsigned long long)checked, (unsigned long long)compared_pairs);
    for (int i = 0; i < WORKER_THREADS; i++) free(workers[i].log);
}

static void test_an_absent_ring_refuses_every_link(void)
{
    spu_egpu_set_ring(NULL, 0);
    uint8_t data[EDGE_BONES_MATRIX_BYTES];
    fill_matrices(data, 1, 60);
    spu_edge_bones_link link;
    spu_edge_bones_outcome outcome;
    if (link_one(SINGLE_THREAD_BASE, data, sizeof data, &link, &outcome) || outcome.reason != EDGE_BONES_NO_RING) fail("a link was made without a ring");
    printf("  an absent ring refuses every link\n");
}

int main(void)
{
    signal(SIGALRM, watchdog);
    alarm(WATCHDOG_SECONDS);
    ring_storage = calloc(RING_BYTES, 1);
    pressure_ring_storage = calloc(MESH_MIN_RING, 1);
    assert(ring_storage && pressure_ring_storage);
    printf("single thread\n");
    test_a_repeat_is_a_hit_and_a_contained_piece_points_inside_the_run();
    test_other_bytes_at_a_held_address_make_a_second_run_and_both_keep_serving();
    test_refusals_take_no_room();
    test_two_pieces_link_into_one_frame();
    test_a_full_arena_a_full_region_and_a_full_shard_refuse_and_give_the_pin_back();
    test_a_frame_turnover_forgets_runs_and_gives_the_cache_back();
    printf("pressure mode\n");
    test_pressure_a_run_takes_its_room_from_the_span_beside_the_items();
    test_pressure_a_run_that_would_cross_the_end_of_the_ring_starts_at_the_ring_start();
    test_pressure_a_full_span_refuses_exactly_what_does_not_fit_and_takes_nothing();
    printf("several threads\n");
    test_threads_and_frame_turnovers_keep_every_linked_run_exact_and_apart(start_ring_in_region_mode, "region mode");
    test_threads_and_frame_turnovers_keep_every_linked_run_exact_and_apart(start_ring_in_pressure_mode, "pressure mode");
    test_an_absent_ring_refuses_every_link();
    printf("test_edge_bones_pool: ALL PASS\n");
    free(ring_storage);
    free(pressure_ring_storage);
    return 0;
}
