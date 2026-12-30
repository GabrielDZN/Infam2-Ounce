/* Host test of the five Edge stages running in one process: the append table (PS3_EDGE_PUB_APPEND), the identity proofs with their
 * batched counters (PS3_EDGE_RECORD), the resident index lists (PS3_EDGE_IDX_GPU), the native command block recorder
 * (PS3_EDGE_CMD_NATIVE) and the bone palette pool (PS3_EDGE_BONES_GPU), each in modes 0, 1 and 2, every combination of the five (243).
 * test_edge_merge_abc.c covers the first three stages against each other in depth; this test adds what the last two bring:
 *   - an allocation that is not published (the pool's generation mismatch) gives back the pin its allocation took, wherever that pin
 *     lives (the thread's slot in append mode, the region's counter otherwise), so the frame turnover that waits for pins ends;
 *   - the pool's lookups and inserts, from several threads at once while the frame turns over, take and give back their pin, return
 *     bytes that equal the piece asked for (a hit is verified against the cached copy), and leave no pin behind;
 *   - the pool forgets its runs when a new ring is bound and its cached copies when a region is reused;
 *   - the pool's own counters and the command recorder's per-thread counters add up exactly from several threads, next to the batched and
 *     per-thread counters of the other stages in the same threads;
 *   - the report names the pool when it is on and says nothing of it when it is off;
 *   - a worker takes the counter lock only when its batch table starts a new epoch, never while it adds in steady state, and the
 *     renderer's publish pass (the only other taker) stays short.
 * Workers live for the whole run (the batched counters give each thread one table for good). The table source is included so the test
 * can see its state. */
#define _GNU_SOURCE
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static _Thread_local unsigned long long t_counter_lock_acquisitions;
static void note_lock_taken(const pthread_mutex_t* mutex);
#define pthread_mutex_lock(mutex) (note_lock_taken(mutex), (pthread_mutex_lock)(mutex))
#include "../spu_edge_gpu.c"
#include "../spu_context.h"
#include "../spu_helpers.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../../../natives/spu/edge223_cmd.h"
#pragma GCC diagnostic pop
#undef pthread_mutex_lock

static void note_lock_taken(const pthread_mutex_t* mutex)
{
    if (mutex == &s_counter_lock) t_counter_lock_acquisitions++;
}

enum {
    RING_BYTES = 128u << 20,
    ALLOCATION_BYTES = 64u,
    WORKER_THREADS = 4,
    COUNT_EVENTS_PER_WORKER = 3000,
    ABANDONS_PER_WORKER = 400,
    POOL_ROUNDS_PER_WORKER = 600,
    POOL_RUN_COUNT = 24,
    POOL_MAX_MATRICES = 6,
    POOL_GUEST_BASE = 0x10000000u,   /* each worker, and the main thread as the last of them, has a window of POOL_GUEST_SPAN above it */
    POOL_GUEST_SPAN = 0x00100000u,
    POOL_GUEST_STRIDE = 0x1000u,
    POOL_TURNOVER_PAUSE_MICROSECONDS = 150,
    EXPONENT_ONE = 0x3F800000u,
    BONES_STAT_ROUNDS_PER_WORKER = 2000,
    COMMAND_CALLS_PER_WORKER = 1500,
    PUBLISH_PASSES = 300,
    WATCHDOG_SECONDS = 600,
    MODE_COUNT = 3,
    TURNOVER_ROUNDS_FOR_RETIRE = 8,
    REPORT_CAPTURE_BYTES = 1 << 20,
    NANOSECONDS_PER_SECOND = 1000000000
};

static uint8_t* ring_storage;
static pthread_barrier_t start_barrier, finish_barrier;
static void (*current_job)(unsigned worker);
static pthread_t workers[WORKER_THREADS];
static unsigned s_workers_finished;
static unsigned long long s_native_counter;
static unsigned long long lock_acquisitions_by_worker[WORKER_THREADS];
static unsigned long long pool_hits_by_worker[WORKER_THREADS], pool_inserts_by_worker[WORKER_THREADS], pool_refusals_by_worker[WORKER_THREADS];
static unsigned long long pool_generation_mismatches_by_worker[WORKER_THREADS], pool_verified_by_worker[WORKER_THREADS];

typedef struct { int publish_mode, record_mode, index_mode, command_mode, bones_mode; } stage_modes;
static stage_modes s_modes_under_test;

static void fail(const char* what, unsigned long long detail)
{
    fprintf(stderr, "FAIL: %s (%llu) with publish %d, record %d, index %d, command %d, bones %d\n", what, detail, s_modes_under_test.publish_mode,
            s_modes_under_test.record_mode, s_modes_under_test.index_mode, s_modes_under_test.command_mode, s_modes_under_test.bones_mode);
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
        __atomic_fetch_add(&s_workers_finished, 1u, __ATOMIC_ACQ_REL);
        pthread_barrier_wait(&finish_barrier);
    }
}

static void start_workers(void)
{
    pthread_barrier_init(&start_barrier, NULL, WORKER_THREADS + 1);
    pthread_barrier_init(&finish_barrier, NULL, WORKER_THREADS + 1);
    for (unsigned i = 0; i < WORKER_THREADS; i++) pthread_create(&workers[i], NULL, worker_main, (void*)(uintptr_t)i);
}

/* The calling thread plays the renderer: it runs `renderer_step` at least once and then again until every worker has finished the job. */
static void run_on_workers_while(void (*job)(unsigned worker), void (*renderer_step)(void))
{
    current_job = job;
    __atomic_store_n(&s_workers_finished, 0u, __ATOMIC_RELEASE);
    pthread_barrier_wait(&start_barrier);
    if (renderer_step)
        do renderer_step(); while (__atomic_load_n(&s_workers_finished, __ATOMIC_ACQUIRE) < WORKER_THREADS);
    pthread_barrier_wait(&finish_barrier);
}

static void run_on_workers(void (*job)(unsigned worker)) { run_on_workers_while(job, NULL); }

static void stop_workers(void)
{
    current_job = NULL;
    pthread_barrier_wait(&start_barrier);
    for (unsigned i = 0; i < WORKER_THREADS; i++) pthread_join(workers[i], NULL);
}

static void zero_every_counter(void)
{
    memset(&g_spu_egpu_stats, 0, sizeof g_spu_egpu_stats);
    for (egpu_tslot* slot = s_tslots; slot; slot = slot->next) {
        memset(&slot->stats, 0, sizeof slot->stats);
        memset(&slot->stats_folded, 0, sizeof slot->stats_folded);
    }
    memset(s_bones_stat, 0, sizeof s_bones_stat);
    memset(s_edge_cmd_stat, 0, sizeof s_edge_cmd_stat);
    s_native_counter = 0;
}

static void start_stages(stage_modes modes)
{
    const char publish_text[2] = { (char)('0' + modes.publish_mode), 0 };
    setenv("PS3RECOMP_EDGE_GPUSKIN", "1", 1);
    setenv("PS3_EDGE_RESIDENT", "1", 1);
    setenv("PS3_EDGE_PUB_APPEND", publish_text, 1);
    spu_egpu_set_ring(ring_storage, RING_BYTES);
    spu_egpu_record_configure(modes.record_mode, 0, 0, NULL);
    spu_eidx_configure(modes.index_mode, 0);
    spu_edge_bones_set_mode(modes.bones_mode);
    __atomic_store_n(&s_edge_cmd_mode, modes.command_mode, __ATOMIC_RELEASE);
    zero_every_counter();
    expect(spu_egpu_ready(), "the table did not come up", 0);
    expect(spu_egpu_publish_mode() == modes.publish_mode, "the publish mode is not the one asked for", (unsigned)spu_egpu_publish_mode());
    expect(spu_egpu_record_mode() == modes.record_mode, "the record mode is not the one asked for", (unsigned)spu_egpu_record_mode());
    expect(spu_eidx_mode() == modes.index_mode, "the index mode is not the one asked for", (unsigned)spu_eidx_mode());
    expect(s_upload.cache != NULL, "no mesh cache to count into", 0);
}

static unsigned long long pins_held_on_region(uint32_t region)
{
    return (unsigned long long)egpu_append_pinned(region) + __atomic_load_n(&s_reg[region].writers, __ATOMIC_SEQ_CST);
}

static void expect_no_pin_anywhere(const char* what)
{
    for (uint32_t region = 0; region < s_nreg; region++) {
        expect(__atomic_load_n(&s_reg[region].writers, __ATOMIC_SEQ_CST) == 0, what, region);
        expect(egpu_append_pinned(region) == 0, what, region);
    }
}

static void turn_every_region_over(void)
{
    for (uint32_t turn = 0; turn < s_nreg; turn++) spu_egpu_frame();
}

/* An allocation that is never published (the pool's generation mismatch, E's spu_edge_bones_abandon) takes its pin back. */
static void test_an_abandoned_allocation_gives_back_the_pin_it_took(stage_modes modes)
{
    uint32_t word_offset, generation;
    expect(spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation) != NULL, "no ring room for the allocation", 0);
    const uint32_t region = generation % s_nreg;
    expect(pins_held_on_region(region) == 1, "an allocation does not hold exactly one pin", pins_held_on_region(region));
    if (modes.publish_mode == SPU_EGPU_PUB_APPEND)
        expect(__atomic_load_n(&s_reg[region].writers, __ATOMIC_SEQ_CST) == 0 && egpu_append_pinned(region) == 1,
               "in append mode the pin is not the thread's slot", 0);
    else
        expect(__atomic_load_n(&s_reg[region].writers, __ATOMIC_SEQ_CST) == 1 && egpu_append_pinned(region) == 0,
               "outside append mode the pin is not the region's counter", 0);
    spu_edge_bones_abandon(generation);
    expect_no_pin_anywhere("an abandoned allocation left a pin");
    turn_every_region_over();
}

static void abandon_allocations_job(unsigned worker)
{
    (void)worker;
    for (unsigned i = 0; i < ABANDONS_PER_WORKER; i++) {
        uint32_t word_offset, generation;
        if (!spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation)) continue;
        spu_edge_bones_abandon(generation);
    }
}

static void test_abandoning_from_several_threads_leaves_no_pin_and_the_turnover_ends(void)
{
    run_on_workers(abandon_allocations_job);
    expect_no_pin_anywhere("threads abandoning allocations left a pin");
    turn_every_region_over();
}

typedef struct { uint8_t bytes[POOL_MAX_MATRICES * EDGE_BONES_MATRIX_BYTES]; uint32_t ea, size; } guest_run;
static guest_run guest_runs[WORKER_THREADS][POOL_RUN_COUNT];

static uint32_t random_state_of(unsigned worker, unsigned round, unsigned salt)
{
    uint32_t x = (worker + 1u) * 0x9E3779B1u ^ round * 0x85EBCA6Bu ^ salt * 0xC2B2AE35u;
    x ^= x >> 15; x *= 0x2C1B3C6Du; x ^= x >> 12; x *= 0x297A2D39u; x ^= x >> 15;
    return x;
}

static void fill_guest_run(guest_run* run, unsigned worker, unsigned index, unsigned version)
{
    run->ea = POOL_GUEST_BASE + worker * POOL_GUEST_SPAN + index * POOL_GUEST_STRIDE;
    run->size = EDGE_BONES_MATRIX_BYTES * (1u + random_state_of(worker, index, 1) % POOL_MAX_MATRICES);
    for (uint32_t offset = 0; offset < run->size; offset += 4) {
        const uint32_t word = EXPONENT_ONE | (random_state_of(worker, index * 1024u + offset, 2u + version) & 0xFFFFu);
        run->bytes[offset] = (uint8_t)(word >> 24); run->bytes[offset + 1] = (uint8_t)(word >> 16);
        run->bytes[offset + 2] = (uint8_t)(word >> 8); run->bytes[offset + 3] = (uint8_t)word;
    }
}

static void pool_round_trips_job(unsigned worker)
{
    unsigned long long hits = 0, inserts = 0, refusals = 0, mismatches = 0, verified = 0;
    for (unsigned i = 0; i < POOL_RUN_COUNT; i++) fill_guest_run(&guest_runs[worker][i], worker, i, 0);
    for (unsigned round = 0; round < POOL_ROUNDS_PER_WORKER; round++) {
        guest_run* const run = &guest_runs[worker][random_state_of(worker, round, 3) % POOL_RUN_COUNT];
        if (random_state_of(worker, round, 4) % 8 == 0) fill_guest_run(run, worker, (unsigned)(run - guest_runs[worker]), round + 1u);
        const spu_edge_bones_piece piece = { run->ea, run->size, run->bytes };
        spu_edge_bones_link link;
        spu_edge_bones_outcome outcome;
        const int linked = spu_edge_bones_link_pieces(&piece, 1, &link, &outcome);
        hits += outcome.hits;
        inserts += outcome.inserts;
        if (!linked) { refusals++; continue; }
        uint32_t word_offset, generation;
        if (!spu_egpu_alloc(ALLOCATION_BYTES, &word_offset, &generation)) { refusals++; continue; }
        if (generation != link.generation) {
            spu_edge_bones_abandon(generation);
            mismatches++;
            continue;
        }
        const int shadow_equals_piece = !memcmp(link.shadow[0], run->bytes, run->size);
        const int ring_equals_piece = !memcmp(s_upload.ring + 4ull * link.word_offset[0], run->bytes, run->size);
        if (!shadow_equals_piece || !ring_equals_piece || link.matrices[0] != run->size / EDGE_BONES_MATRIX_BYTES)
            fail("the pool returned bytes that are not the piece asked for", worker);
        verified++;
        spu_edge_bones_abandon(generation);
    }
    pool_hits_by_worker[worker] = hits;
    pool_inserts_by_worker[worker] = inserts;
    pool_refusals_by_worker[worker] = refusals;
    pool_generation_mismatches_by_worker[worker] = mismatches;
    pool_verified_by_worker[worker] = verified;
}

static void turn_one_region_over_after_a_pause(void)
{
    spu_egpu_frame();
    usleep(POOL_TURNOVER_PAUSE_MICROSECONDS);
}

static void test_pool_lookups_under_a_turning_ring_return_the_pieces_and_leave_no_pin(void)
{
    run_on_workers_while(pool_round_trips_job, turn_one_region_over_after_a_pause);
    expect_no_pin_anywhere("the pool left a pin");
    unsigned long long verified = 0, rounds = 0;
    for (unsigned i = 0; i < WORKER_THREADS; i++) {
        verified += pool_verified_by_worker[i];
        rounds += pool_hits_by_worker[i] + pool_inserts_by_worker[i] + pool_refusals_by_worker[i] + pool_generation_mismatches_by_worker[i];
    }
    expect(verified > 0, "no pool lookup survived the turnovers to be verified", rounds);
}

static void expect_arena_empty(uint32_t region, const char* what)
{
    expect(__atomic_load_n(&s_bones_arena_used[region], __ATOMIC_RELAXED) == 0, what, region);
}

typedef struct { unsigned hits, inserts, content_misses; } link_expectation;

static void expect_link(const spu_edge_bones_piece* piece, spu_edge_bones_link* link, link_expectation want, const char* what)
{
    spu_edge_bones_outcome outcome;
    const int linked = spu_edge_bones_link_pieces(piece, 1, link, &outcome);
    const unsigned long long detail = (unsigned long long)outcome.reason * 1000000ull + outcome.hits * 10000ull + outcome.inserts * 100ull + outcome.content_misses;
    expect(linked, what, detail);
    expect(outcome.hits == want.hits && outcome.inserts == want.inserts && outcome.content_misses >= want.content_misses, what, detail);
}

static void test_the_pool_forgets_at_a_new_ring_and_at_a_turnover(stage_modes modes)
{
    guest_run run;
    fill_guest_run(&run, WORKER_THREADS, 0, 0);
    const spu_edge_bones_piece piece = { run.ea, run.size, run.bytes };
    spu_edge_bones_link link;
    expect_link(&piece, &link, (link_expectation){ .inserts = 1 }, "the first lookup did not insert (reason, hits, inserts, content misses)");
    expect_link(&piece, &link, (link_expectation){ .hits = 1 }, "a second lookup of the same bytes did not hit (reason, hits, inserts, content misses)");
    const uint32_t region = link.generation % s_nreg;
    expect(!memcmp(link.shadow[0], run.bytes, run.size), "the cached copy is not the piece", 0);
    run.bytes[EDGE_BONES_MATRIX_BYTES / 2] ^= 1u;
    expect_link(&piece, &link, (link_expectation){ .inserts = 1, .content_misses = 1 }, "the same address with other bytes was not a miss that inserts");
    run.bytes[EDGE_BONES_MATRIX_BYTES / 2] ^= 1u;
    expect_no_pin_anywhere("a lookup left a pin");

    turn_every_region_over();
    expect_arena_empty(region, "a region turnover did not give back the pool's cached copies");
    expect_link(&piece, &link, (link_expectation){ .inserts = 1 }, "the pool kept a run across a turnover");

    expect_link(&piece, &link, (link_expectation){ .hits = 1 }, "the run was not found again before the new ring");
    spu_egpu_set_ring(ring_storage, RING_BYTES);
    expect_link(&piece, &link, (link_expectation){ .inserts = 1 }, "the pool kept a run across a new ring");
    expect_no_pin_anywhere("a lookup left a pin");
    start_stages(modes);
}

static void count_events_in_every_stage_job(unsigned worker)
{
    (void)worker;
    for (unsigned i = 0; i < COUNT_EVENTS_PER_WORKER; i++) {
        SPU_EGPU_ADD(finds, 1);
        EGPU_MESH_ADD(s_upload.cache, hits, 1);
        spu_egpu_counter_add(&s_native_counter, 1);
    }
    for (unsigned i = 0; i < BONES_STAT_ROUNDS_PER_WORKER; i++) {
        uint64_t delta[EDGE_BONES_STAT_COUNT] = { 0 };
        delta[EDGE_BONES_STAT_SEGMENTS] = 1;
        delta[EDGE_BONES_STAT_LINKED] = i & 1u;
        delta[EDGE_BONES_STAT_BYTES_REFERENCED] = 48;
        spu_edge_bones_stats_add(delta);
        spu_edge_bones_stat_one(EDGE_BONES_STAT_PIECE_HITS, 2);
    }
    edge_cmd_stat* const mine = edge_cmd_my_stat();
    for (unsigned i = 0; i < COMMAND_CALLS_PER_WORKER; i++) { EDGE_CMD_BUMP(mine->calls); EDGE_CMD_BUMP(mine->native); }
}

static unsigned long long command_slot_total(unsigned long long edge_cmd_stat_field_offset)
{
    unsigned long long total = 0;
    const int used = __atomic_load_n(&s_edge_cmd_slots_used, __ATOMIC_RELAXED);
    for (int slot = 0; slot < used && slot < (int)EDGE_CMD_SLOTS; slot++)
        total += *(const unsigned long long*)((const char*)&s_edge_cmd_stat[slot] + edge_cmd_stat_field_offset);
    return total;
}

static void test_every_stage_counts_exactly_from_several_threads(void)
{
    const unsigned long long events = (unsigned long long)WORKER_THREADS * COUNT_EVENTS_PER_WORKER;
    const unsigned long long rounds = (unsigned long long)WORKER_THREADS * BONES_STAT_ROUNDS_PER_WORKER;
    const unsigned long long command_calls = (unsigned long long)WORKER_THREADS * COMMAND_CALLS_PER_WORKER;
    const unsigned long long commands_before = command_slot_total(offsetof(edge_cmd_stat, calls));
    run_on_workers(count_events_in_every_stage_job);
    spu_egpu_fold_stats();
    spu_egpu_counters_publish();
    eg_mesh_counts total;
    egpu_mesh_counts_total(s_upload.cache, &total);
    expect(g_spu_egpu_stats.finds == events, "the table's count is not the events counted", g_spu_egpu_stats.finds);
    expect(total.hits == events, "the mesh cache's count is not the events counted", total.hits);
    expect(s_native_counter == events, "the plain counter is not the events counted", s_native_counter);
    expect(__atomic_load_n(&s_bones_stat[EDGE_BONES_STAT_SEGMENTS], __ATOMIC_RELAXED) == rounds, "the pool's segment count is not exact", s_bones_stat[EDGE_BONES_STAT_SEGMENTS]);
    expect(__atomic_load_n(&s_bones_stat[EDGE_BONES_STAT_LINKED], __ATOMIC_RELAXED) == rounds / 2, "the pool's linked count is not exact", s_bones_stat[EDGE_BONES_STAT_LINKED]);
    expect(__atomic_load_n(&s_bones_stat[EDGE_BONES_STAT_BYTES_REFERENCED], __ATOMIC_RELAXED) == 48 * rounds, "the pool's byte count is not exact", s_bones_stat[EDGE_BONES_STAT_BYTES_REFERENCED]);
    expect(__atomic_load_n(&s_bones_stat[EDGE_BONES_STAT_PIECE_HITS], __ATOMIC_RELAXED) == 2 * rounds, "the pool's single add is not exact", s_bones_stat[EDGE_BONES_STAT_PIECE_HITS]);
    expect(command_slot_total(offsetof(edge_cmd_stat, calls)) - commands_before == command_calls, "the command recorder's calls are not exact", command_slot_total(offsetof(edge_cmd_stat, calls)));
    expect(command_slot_total(offsetof(edge_cmd_stat, native)) >= command_calls, "the command recorder's native count is not exact", command_slot_total(offsetof(edge_cmd_stat, native)));
}

static void add_finds_job(unsigned worker)
{
    (void)worker;
    for (unsigned i = 0; i < COUNT_EVENTS_PER_WORKER; i++) SPU_EGPU_ADD(finds, 1);
}

static void note_lock_acquisitions_job(unsigned worker)
{
    const unsigned long long before = t_counter_lock_acquisitions;
    add_finds_job(worker);
    lock_acquisitions_by_worker[worker] = t_counter_lock_acquisitions - before;
}

static unsigned long long nanoseconds_now(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (unsigned long long)now.tv_sec * NANOSECONDS_PER_SECOND + (unsigned long long)now.tv_nsec;
}

static void publish_counts_step(void) { spu_egpu_counters_publish(); }

static unsigned long long s_publish_pass_nanoseconds;

/* The renderer's publish pass takes the counter lock; a worker takes it only when its table starts an epoch (its first batched add, and the
 * first one after the cache binding released the targets). A worker that has already added in this epoch never waits for the renderer. */
static void test_a_worker_adding_in_steady_state_never_takes_the_counter_lock(stage_modes modes)
{
    run_on_workers(add_finds_job);
    run_on_workers(note_lock_acquisitions_job);
    for (unsigned i = 0; i < WORKER_THREADS; i++)
        expect(lock_acquisitions_by_worker[i] == 0, "a worker took the counter lock while it added in steady state", lock_acquisitions_by_worker[i]);

    const unsigned long long renderer_before = t_counter_lock_acquisitions;
    run_on_workers_while(note_lock_acquisitions_job, publish_counts_step);
    expect(t_counter_lock_acquisitions > renderer_before, "the renderer's publish pass did not take the counter lock", 0);
    for (unsigned i = 0; i < WORKER_THREADS; i++)
        expect(lock_acquisitions_by_worker[i] == 0, "a worker took the counter lock while the renderer published", lock_acquisitions_by_worker[i]);

    const unsigned long long began = nanoseconds_now();
    for (unsigned i = 0; i < PUBLISH_PASSES; i++) spu_egpu_counters_publish();
    s_publish_pass_nanoseconds = (nanoseconds_now() - began) / PUBLISH_PASSES;

    spu_egpu_counters_release_targets();
    run_on_workers(note_lock_acquisitions_job);
    unsigned long long locks_for_a_new_epoch = 0;
    for (unsigned i = 0; i < WORKER_THREADS; i++) locks_for_a_new_epoch += lock_acquisitions_by_worker[i];
    const int adds_are_batched = modes.record_mode != SPU_EGPU_RECORD_OFF && modes.publish_mode != SPU_EGPU_PUB_APPEND;
    expect(locks_for_a_new_epoch == (adds_are_batched ? WORKER_THREADS : 0u), "the workers did not take the counter lock once each for a new epoch, or took it while their adds are not batched",
           locks_for_a_new_epoch);
}

static char* capture_report_text(void)
{
    static char text[REPORT_CAPTURE_BYTES];
    fflush(stderr);
    FILE* const capture = tmpfile();
    expect(capture != NULL, "no temporary file to capture the report", 0);
    const int saved = dup(STDERR_FILENO);
    dup2(fileno(capture), STDERR_FILENO);
    spu_egpu_report();
    fflush(stderr);
    dup2(saved, STDERR_FILENO);
    close(saved);
    rewind(capture);
    const size_t length = fread(text, 1, sizeof text - 1, capture);
    text[length] = 0;
    fclose(capture);
    return text;
}

static void test_the_report_names_the_pool_only_when_it_is_on(stage_modes modes)
{
    const char* const report = capture_report_text();
    const int names_pool = strstr(report, "[edge-bones]") != NULL;
    expect(names_pool == (modes.bones_mode != EDGE_BONES_OFF), "the report names the pool in the wrong modes", (unsigned)names_pool);
    if (modes.bones_mode == EDGE_BONES_CHECK) expect(strstr(report, "check_mismatch=0 ") != NULL, "a check run's report has a check mismatch or no field", 0);
}

static void test_one_combination(stage_modes modes)
{
    s_modes_under_test = modes;
    start_stages(modes);
    test_an_abandoned_allocation_gives_back_the_pin_it_took(modes);
    test_abandoning_from_several_threads_leaves_no_pin_and_the_turnover_ends();
    test_pool_lookups_under_a_turning_ring_return_the_pieces_and_leave_no_pin();
    test_the_pool_forgets_at_a_new_ring_and_at_a_turnover(modes);
    test_every_stage_counts_exactly_from_several_threads();
    test_a_worker_adding_in_steady_state_never_takes_the_counter_lock(modes);
    test_the_report_names_the_pool_only_when_it_is_on(modes);
}

int main(void)
{
    signal(SIGALRM, watchdog);
    alarm(WATCHDOG_SECONDS);
    ring_storage = calloc(1, RING_BYTES);
    expect(ring_storage != NULL, "no memory for the ring", 0);
    start_workers();
    unsigned combinations = 0;
    unsigned long long longest_publish_pass_nanoseconds = 0;
    for (int publish_mode = 0; publish_mode < MODE_COUNT; publish_mode++)
        for (int record_mode = 0; record_mode < MODE_COUNT; record_mode++)
            for (int index_mode = 0; index_mode < MODE_COUNT; index_mode++)
                for (int command_mode = 0; command_mode < MODE_COUNT; command_mode++)
                    for (int bones_mode = 0; bones_mode < MODE_COUNT; bones_mode++) {
                        test_one_combination((stage_modes){ publish_mode, record_mode, index_mode, command_mode, bones_mode });
                        if (s_publish_pass_nanoseconds > longest_publish_pass_nanoseconds) longest_publish_pass_nanoseconds = s_publish_pass_nanoseconds;
                        combinations++;
                    }
    stop_workers();
    printf("test_edge_merge_abcde: %u combinations of the publish, record, index, command and bones modes passed; longest publish pass with %d threads %llu ns\n",
           combinations, WORKER_THREADS, longest_publish_pass_nanoseconds);
    return 0;
}
