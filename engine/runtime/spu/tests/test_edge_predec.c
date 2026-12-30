/* Host test of the resident decoder-input table (spu_egpu_predec_*): a hit needs the decoder's whole key and every
 * compressed byte, an adoption needs every stream the decoder did not make to equal the resident one, a refused
 * adoption leaves the hit pinned for the caller to release, and a hit from before a ring change is no longer current.
 * Build with spu_edge_gpu.c; no other module is needed. */
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../spu_edge_gpu.h"

/* what the decoder's own translation unit supplies to the predec header */
#define SPU_LS_SIZE (256 * 1024)
#define LSQ 0x3FFF0u
static inline uint32_t word_at(const uint8_t *ls, uint32_t addr)
{
    const uint8_t *q = ls + (addr & LSQ);
    const unsigned s = addr & 15;
    return (uint32_t)q[s] << 24 | q[(s + 1) & 15] << 16 | q[(s + 2) & 15] << 8 | q[(s + 3) & 15];
}
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../../../natives/spu/edge223_predec.h"
#pragma GCC diagnostic pop

enum {
    RING_BYTES = 128u << 20,
    LIVE_VERTICES = 96,
    ROW_COUNT = LIVE_VERTICES,
    PALETTE_BYTES = 64,
    HEADER_BYTES = SPU_EGPU_HDR_WORDS * 4,
    HEADER_FLAG_MULTI_INFLUENCE = 1,
    HEADER_WORD_FLAGS = 1, HEADER_WORD_ROWS = 2, HEADER_WORD_DIRECTIONS = 3, HEADER_WORD_ATTRIBUTES = 5,
    HEADER_WORD_PALETTE_SIZE = 6, HEADER_WORD_PALETTE_END = 7, HEADER_WORD_FIRST_STREAM = 8,
    HEADER_WORD_TOTAL_BYTES = 28, HEADER_WORD_COMPACT_END = 29,
    FIELD_INFLUENCES = 7, FIELD_POSITIONS = 8, FIELD_NORMALS = 9, FIELD_BLEND_SOURCE = 12,
    FIELD_SLOTS = 20,
    RECORD_BYTES_PER_VERTEX = 9,
    QUAD_BYTES = 16,
    INFLUENCE_BYTES_PER_ROW = 8,
    UNSAMPLED_RECORD_BYTE = 10,
    FIRST_FRAME_FILL = 0x5a,
    CONCURRENT_MESHES = 3000,
    CONCURRENT_LOOKUP_THREADS = 3,
    CONCURRENT_SEED_STRIDE = 7,
    CONCURRENT_SEED_BASE = 1000,
    PINNED_HITS_PER_THREAD = 4,
    ADOPT_EVERY_NTH_HIT = 2,
    STALE_HIT_SEED = 5555,

    LOOKUP_SEQUENCE_MULTIPLIER = 1664525u,
    LOOKUP_SEQUENCE_INCREMENT = 1013904223u
};

static const spu_egpu_predec_key k_key = {
    .count = LIVE_VERTICES, .tangents = 0, .shift = 5, .csr = 0x1f80, .offset = {4, 7, 9, 0}, .live = LIVE_VERTICES
};

typedef struct {
    uint8_t palette[PALETTE_BYTES];
    uint8_t influences[ROW_COUNT * INFLUENCE_BYTES_PER_ROW];
    uint8_t positions[ROW_COUNT * QUAD_BYTES];
    uint8_t normals[ROW_COUNT * QUAD_BYTES];
    uint8_t blend_source[ROW_COUNT * QUAD_BYTES];
    uint8_t records[RECORD_BYTES_PER_VERTEX * LIVE_VERTICES];
} Scenario;

static void fill_pattern(uint8_t *bytes, size_t length, uint32_t seed)
{
    for (size_t i = 0; i < length; i++) {
        seed = seed * 1664525u + 1013904223u;
        bytes[i] = (uint8_t)(seed >> 24);
    }
}

static void fill_scenario(Scenario *s, uint32_t seed)
{
    fill_pattern(s->palette, sizeof s->palette, seed + 1);
    fill_pattern(s->influences, sizeof s->influences, seed + 2);
    fill_pattern(s->positions, sizeof s->positions, seed + 3);
    fill_pattern(s->normals, sizeof s->normals, seed + 4);
    fill_pattern(s->blend_source, sizeof s->blend_source, seed + 5);
    fill_pattern(s->records, sizeof s->records, seed + 6);
}

static void describe_layout(const Scenario *s, uint32_t header[SPU_EGPU_HDR_WORDS], const uint8_t *parts[FIELD_SLOTS])
{
    memset(header, 0, HEADER_BYTES);
    memset(parts, 0, FIELD_SLOTS * sizeof *parts);
    const uint32_t palette_end = HEADER_BYTES + PALETTE_BYTES;
    header[HEADER_WORD_FLAGS] = HEADER_FLAG_MULTI_INFLUENCE;
    header[HEADER_WORD_ROWS] = ROW_COUNT;
    header[HEADER_WORD_DIRECTIONS] = ROW_COUNT;
    header[HEADER_WORD_ATTRIBUTES] = LIVE_VERTICES;
    header[HEADER_WORD_PALETTE_SIZE] = SPU_EGPU_HDR_WORDS;
    header[HEADER_WORD_PALETTE_END] = palette_end;
    parts[6] = s->palette;
    parts[FIELD_INFLUENCES] = s->influences;
    uint32_t end = palette_end + INFLUENCE_BYTES_PER_ROW * ROW_COUNT;
    const struct { unsigned field; const uint8_t *bytes; } streams[] = {
        {FIELD_POSITIONS, s->positions}, {FIELD_NORMALS, s->normals}, {FIELD_BLEND_SOURCE, s->blend_source}
    };
    for (unsigned i = 0; i < sizeof streams / sizeof streams[0]; i++) {
        header[streams[i].field] = end / 4;
        parts[streams[i].field] = streams[i].bytes;
        end += QUAD_BYTES * ROW_COUNT;
    }
    header[HEADER_WORD_TOTAL_BYTES] = end;
}

static spu_egpu_predec_note note_for(const Scenario *s)
{
    return (spu_egpu_predec_note){
        .key = k_key, .records = s->records, .tangents = NULL, .outputs = 2,
        .field = {FIELD_POSITIONS, FIELD_BLEND_SOURCE, 0}, .lane = {NULL, NULL, NULL}
    };
}

static int try_insert_resident_mesh_with_note(const Scenario *s, const spu_egpu_predec_note *note)
{
    uint32_t header[SPU_EGPU_HDR_WORDS], word_offset = 0, generation = 0;
    const uint8_t *parts[FIELD_SLOTS];
    describe_layout(s, header, parts);
    spu_egpu_snapshot probe;
    memset(&probe, 0, sizeof probe);
    if (spu_egpu_snapshot_take(&probe, header, LIVE_VERTICES, parts)) {
        spu_egpu_snapshot_release(&probe);
        return 0;
    }
    probe.note = note;
    return spu_egpu_store_after_probe(header, LIVE_VERTICES, parts, &word_offset, &generation, &probe);
}

static int try_insert_resident_mesh(const Scenario *s)
{
    const spu_egpu_predec_note note = note_for(s);
    return try_insert_resident_mesh_with_note(s, &note);
}

static void insert_resident_mesh(const Scenario *s)
{
    assert(try_insert_resident_mesh(s));
}

static int lookup(spu_egpu_predec_hit *hit, const spu_egpu_predec_key *key, const Scenario *s)
{
    memset(hit, 0, sizeof *hit);
    return spu_egpu_predec_lookup(hit, key, s->records, NULL);
}

static void test_exact_key_and_records_hit_and_name_the_resident_streams(const Scenario *s)
{
    spu_egpu_predec_hit hit;
    assert(lookup(&hit, &k_key, s) == SPU_EGPU_PREDEC_HIT);
    assert(hit.data && hit.outputs == 2);
    assert(hit.field[0] == FIELD_POSITIONS && hit.field[1] == FIELD_BLEND_SOURCE);
    assert(!memcmp(hit.data + hit.at[0], s->positions, sizeof s->positions));
    assert(!memcmp(hit.data + hit.at[1], s->blend_source, sizeof s->blend_source));
    spu_egpu_predec_release(&hit);
    assert(!hit.data);
}

static void test_changed_key_word_does_not_hit(const Scenario *s)
{
    spu_egpu_predec_hit hit;
    spu_egpu_predec_key key = k_key;
    key.shift++;
    assert(lookup(&hit, &key, s) != SPU_EGPU_PREDEC_HIT && !hit.data);
    key = k_key;
    key.offset[2]++;
    assert(lookup(&hit, &key, s) != SPU_EGPU_PREDEC_HIT && !hit.data);
    key = k_key;
    key.live--;
    assert(lookup(&hit, &key, s) != SPU_EGPU_PREDEC_HIT && !hit.data);
}

static void test_changed_record_byte_outside_the_hash_sample_does_not_hit(const Scenario *s)
{
    Scenario changed = *s;
    changed.records[UNSAMPLED_RECORD_BYTE]++;
    spu_egpu_predec_hit hit;
    assert(lookup(&hit, &k_key, &changed) == SPU_EGPU_PREDEC_MISMATCH && !hit.data);
}

static void test_adoption_needs_every_other_stream_to_equal_the_resident_one(const Scenario *s)
{
    uint32_t header[SPU_EGPU_HDR_WORDS];
    const uint8_t *parts[FIELD_SLOTS];
    const uint32_t decoded_fields[SPU_EGPU_PREDEC_OUTPUTS] = {FIELD_POSITIONS, FIELD_BLEND_SOURCE, 0};
    spu_egpu_predec_hit hit;
    spu_egpu_snapshot snapshot;

    describe_layout(s, header, parts);
    memset(&snapshot, 0, sizeof snapshot);
    assert(lookup(&hit, &k_key, s) == SPU_EGPU_PREDEC_HIT);
    assert(spu_egpu_predec_adopt(&snapshot, &hit, header, LIVE_VERTICES, parts, decoded_fields));
    assert(snapshot.data && !hit.data);
    spu_egpu_snapshot_release(&snapshot);

    Scenario other_normals = *s;
    other_normals.normals[QUAD_BYTES * (LIVE_VERTICES - 1) + 3] ^= 1;
    describe_layout(&other_normals, header, parts);
    memset(&snapshot, 0, sizeof snapshot);
    assert(lookup(&hit, &k_key, s) == SPU_EGPU_PREDEC_HIT);
    assert(!spu_egpu_predec_adopt(&snapshot, &hit, header, LIVE_VERTICES, parts, decoded_fields));
    assert(!snapshot.data && hit.data);
    spu_egpu_predec_release(&hit);

    Scenario other_influences = *s;
    other_influences.influences[0] ^= 1;
    describe_layout(&other_influences, header, parts);
    assert(lookup(&hit, &k_key, s) == SPU_EGPU_PREDEC_HIT);
    assert(!spu_egpu_predec_adopt(&snapshot, &hit, header, LIVE_VERTICES, parts, decoded_fields));
    spu_egpu_predec_release(&hit);
}

static void test_adoption_refuses_a_decoded_field_the_entry_did_not_record(const Scenario *s)
{
    uint32_t header[SPU_EGPU_HDR_WORDS];
    const uint8_t *parts[FIELD_SLOTS];
    const uint32_t wrong_fields[SPU_EGPU_PREDEC_OUTPUTS] = {FIELD_POSITIONS, FIELD_NORMALS, 0};
    spu_egpu_predec_hit hit;
    spu_egpu_snapshot snapshot;
    describe_layout(s, header, parts);
    memset(&snapshot, 0, sizeof snapshot);
    assert(lookup(&hit, &k_key, s) == SPU_EGPU_PREDEC_HIT);
    assert(!spu_egpu_predec_adopt(&snapshot, &hit, header, LIVE_VERTICES, parts, wrong_fields));
    spu_egpu_predec_release(&hit);
}

enum {
    FAKE_GUEST_BYTES = 8u << 20,
    FAKE_PAGE_SHIFT = 12,
    RECORD_EA = 0x4000,
    WEIGHTS_EA = 0x8000,
    UNWATCHED_BYTE = 100,
    NEVER_AUDIT = 1u << 30,
    AUDIT_EVERY_DECISION = 1,
    TRUST_FOREVER = 1u << 30,
    STRESS_GUEST_BASE = 0x10000,
    STRESS_GUEST_STRIDE = 0x800,
    STRESS_WEIGHTS_OFFSET = 0x400,
    STRESS_AUDIT_PERIOD = 8,
    STRESS_TRUST_USES = 16
};

static uint8_t g_fake_guest[FAKE_GUEST_BYTES];
static uint64_t g_fake_version[FAKE_GUEST_BYTES >> FAKE_PAGE_SHIFT];
static int g_record_stress;

static int fake_arm(uint32_t ea, uint32_t bytes, uint64_t *stamp)
{
    uint64_t total = 0;
    for (uint32_t page = ea >> FAKE_PAGE_SHIFT; page <= (ea + bytes - 1) >> FAKE_PAGE_SHIFT; page++) {
        uint64_t version = __atomic_load_n(&g_fake_version[page], __ATOMIC_ACQUIRE);
        if (version == UINT64_MAX) return 0;
        if (!version) {
            uint64_t unarmed = 0;
            __atomic_compare_exchange_n(&g_fake_version[page], &unarmed, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
            version = __atomic_load_n(&g_fake_version[page], __ATOMIC_ACQUIRE);
        }
        total += version;
    }
    *stamp += total;
    return 1;
}

static int fake_query(uint32_t ea, uint32_t bytes, uint64_t *stamp)
{
    uint64_t total = 0;
    for (uint32_t page = ea >> FAKE_PAGE_SHIFT; page <= (ea + bytes - 1) >> FAKE_PAGE_SHIFT; page++) {
        const uint64_t version = __atomic_load_n(&g_fake_version[page], __ATOMIC_ACQUIRE);
        if (!version || version == UINT64_MAX) return 0;
        total += version;
    }
    *stamp += total;
    return 1;
}

static const uint8_t *fake_guest(uint32_t ea, uint32_t bytes)
{
    return (uint64_t)ea + bytes <= FAKE_GUEST_BYTES ? g_fake_guest + ea : NULL;
}

static void fake_distrust(uint32_t ea, uint32_t bytes)
{
    for (uint32_t page = ea >> FAKE_PAGE_SHIFT; page <= (ea + bytes - 1) >> FAKE_PAGE_SHIFT; page++)
        __atomic_store_n(&g_fake_version[page], UINT64_MAX, __ATOMIC_RELEASE);
}

static void fake_note_write(uint32_t ea, uint32_t bytes)
{
    for (uint32_t page = ea >> FAKE_PAGE_SHIFT; page <= (ea + bytes - 1) >> FAKE_PAGE_SHIFT; page++) {
        uint64_t version = __atomic_load_n(&g_fake_version[page], __ATOMIC_RELAXED);
        while (version && version != UINT64_MAX &&
               !__atomic_compare_exchange_n(&g_fake_version[page], &version, version + 1, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
    }
}

static const spu_egpu_record_tracker k_fake_tracker = { fake_arm, fake_query, fake_guest, fake_distrust };

static void name_the_guest_origin(const Scenario *s, uint32_t records_ea, uint32_t weights_ea)
{
    spu_egpu_record_source source;
    memset(&source, 0, sizeof source);
    source.records = (spu_egpu_record_range){ records_ea, sizeof s->records };
    source.records_live = s->records;
    source.weights = (spu_egpu_record_range){ weights_ea, sizeof s->influences };
    source.weights_live = s->influences;
    source.valid = 1;
    spu_egpu_record_set_source(&source);
}

static void put_the_scenario_in_the_guest(const Scenario *s, uint32_t records_ea, uint32_t weights_ea)
{
    memcpy(g_fake_guest + records_ea, s->records, sizeof s->records);
    memcpy(g_fake_guest + weights_ea, s->influences, sizeof s->influences);
}

static void name_the_guest_origin_of_mesh(const Scenario *s, uint32_t mesh)
{
    const uint32_t records_ea = STRESS_GUEST_BASE + mesh * STRESS_GUEST_STRIDE;
    name_the_guest_origin(s, records_ea, records_ea + STRESS_WEIGHTS_OFFSET);
}

static spu_egpu_record_stats record_stats(void)
{
    spu_egpu_record_stats stats;
    spu_egpu_record_stats_snapshot(&stats);
    return stats;
}

static void configure_record(int mode, unsigned audit_period, unsigned trust_uses)
{
    spu_egpu_record_configure(mode, audit_period, trust_uses, &k_fake_tracker);
}

static uint32_t seed_of_mesh(uint32_t mesh)
{
    return CONCURRENT_SEED_BASE + mesh * CONCURRENT_SEED_STRIDE;
}

typedef struct {
    unsigned inserted_meshes;
    int inserting_done;
} InsertProgress;

typedef struct {
    unsigned thread_index;
    const InsertProgress *progress;
    unsigned verified_hits, adopted_hits;
} LookerState;

static void *insert_many_meshes(void *argument)
{
    InsertProgress *progress = argument;
    Scenario *scenario = malloc(sizeof *scenario);
    assert(scenario);
    for (uint32_t mesh = 0; mesh < CONCURRENT_MESHES; mesh++) {
        fill_scenario(scenario, seed_of_mesh(mesh));
        (void)try_insert_resident_mesh(scenario);
        __atomic_store_n(&progress->inserted_meshes, mesh + 1, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&progress->inserting_done, 1, __ATOMIC_RELEASE);
    free(scenario);
    return NULL;
}

static void verify_and_release_pinned_hit(spu_egpu_predec_hit *hit, uint32_t mesh)
{
    Scenario expected;
    fill_scenario(&expected, seed_of_mesh(mesh));
    assert(!memcmp(hit->data + hit->at[0], expected.positions, sizeof expected.positions));
    assert(!memcmp(hit->data + hit->at[1], expected.blend_source, sizeof expected.blend_source));
    spu_egpu_predec_release(hit);
}

static const uint32_t k_decoded_fields[SPU_EGPU_PREDEC_OUTPUTS] = {FIELD_POSITIONS, FIELD_BLEND_SOURCE, 0};

/* an adoption races the ring owner's stores to the same set: it adopts, or refuses and leaves the hit pinned; either way
 * what it holds is the mesh the decoder named */
static int adopt_and_verify_or_keep_pinned(spu_egpu_predec_hit *hit, const Scenario *scenario, uint32_t mesh)
{
    uint32_t header[SPU_EGPU_HDR_WORDS];
    const uint8_t *parts[FIELD_SLOTS];
    spu_egpu_snapshot snapshot;
    memset(&snapshot, 0, sizeof snapshot);
    describe_layout(scenario, header, parts);
    const uint32_t positions_at = hit->at[0], blend_source_at = hit->at[1];
    if (!spu_egpu_predec_adopt(&snapshot, hit, header, LIVE_VERTICES, parts, k_decoded_fields)) return 0;
    Scenario expected;
    fill_scenario(&expected, seed_of_mesh(mesh));
    assert(!hit->data && snapshot.data);
    assert(!memcmp(snapshot.data + positions_at, expected.positions, sizeof expected.positions));
    assert(!memcmp(snapshot.data + blend_source_at, expected.blend_source, sizeof expected.blend_source));
    spu_egpu_snapshot_release(&snapshot);
    return 1;
}

static void *look_up_while_inserting(void *argument)
{
    LookerState *state = argument;
    spu_egpu_predec_hit pinned[PINNED_HITS_PER_THREAD];
    uint32_t pinned_mesh[PINNED_HITS_PER_THREAD] = {0};
    memset(pinned, 0, sizeof pinned);
    uint32_t sequence = state->thread_index;
    unsigned next_slot = 0;
    Scenario *scenario = malloc(sizeof *scenario);
    assert(scenario);
    while (!__atomic_load_n(&state->progress->inserting_done, __ATOMIC_ACQUIRE)) {
        const unsigned inserted = __atomic_load_n(&state->progress->inserted_meshes, __ATOMIC_ACQUIRE);
        if (!inserted) continue;
        sequence = sequence * LOOKUP_SEQUENCE_MULTIPLIER + LOOKUP_SEQUENCE_INCREMENT;
        const uint32_t mesh = (sequence >> 8) % inserted;
        fill_scenario(scenario, seed_of_mesh(mesh));
        spu_egpu_predec_hit hit;
        if (g_record_stress) name_the_guest_origin_of_mesh(scenario, mesh);
        if (lookup(&hit, &k_key, scenario) != SPU_EGPU_PREDEC_HIT) continue;
        if (state->verified_hits % ADOPT_EVERY_NTH_HIT == 0) {
            state->verified_hits++;
            if (adopt_and_verify_or_keep_pinned(&hit, scenario, mesh)) { state->adopted_hits++; continue; }
        } else state->verified_hits++;
        if (pinned[next_slot].data) verify_and_release_pinned_hit(&pinned[next_slot], pinned_mesh[next_slot]);
        pinned[next_slot] = hit;
        pinned_mesh[next_slot] = mesh;
        next_slot = (next_slot + 1) % PINNED_HITS_PER_THREAD;
    }
    for (unsigned i = 0; i < PINNED_HITS_PER_THREAD; i++)
        if (pinned[i].data) verify_and_release_pinned_hit(&pinned[i], pinned_mesh[i]);
    free(scenario);
    return NULL;
}

static void test_pinned_hits_stay_exact_while_other_meshes_replace_slots(void)
{
    InsertProgress progress = {0};
    LookerState lookers[CONCURRENT_LOOKUP_THREADS];
    pthread_t inserter_thread, looker_threads[CONCURRENT_LOOKUP_THREADS];
    for (unsigned i = 0; i < CONCURRENT_LOOKUP_THREADS; i++) {
        lookers[i] = (LookerState){.thread_index = i + 1, .progress = &progress};
        assert(!pthread_create(&looker_threads[i], NULL, look_up_while_inserting, &lookers[i]));
    }
    assert(!pthread_create(&inserter_thread, NULL, insert_many_meshes, &progress));
    assert(!pthread_join(inserter_thread, NULL));
    unsigned verified = 0;
    for (unsigned i = 0; i < CONCURRENT_LOOKUP_THREADS; i++) {
        assert(!pthread_join(looker_threads[i], NULL));
        verified += lookers[i].verified_hits;
    }
    assert(verified > 0);
}

enum { RECORD_TEST_SEED = 8000, RECORD_TEST_EA_STRIDE = 0x4000 };

static uint32_t records_ea_of_test(unsigned test) { return RECORD_EA + test * RECORD_TEST_EA_STRIDE; }
static uint32_t weights_ea_of_test(unsigned test) { return WEIGHTS_EA + test * RECORD_TEST_EA_STRIDE; }

/* a new resident mesh whose guest bytes are in place, the engine configured, and the segment naming its origin */
static Scenario *start_record_test(unsigned test, int mode, unsigned audit_period, unsigned trust_uses)
{
    Scenario *s = malloc(sizeof *s);
    assert(s);
    fill_scenario(s, RECORD_TEST_SEED + test);
    insert_resident_mesh(s);
    put_the_scenario_in_the_guest(s, records_ea_of_test(test), weights_ea_of_test(test));
    configure_record(mode, audit_period, trust_uses);
    name_the_guest_origin(s, records_ea_of_test(test), weights_ea_of_test(test));
    return s;
}

static int lookup_and_release(const Scenario *s)
{
    spu_egpu_predec_hit hit;
    const int result = lookup(&hit, &k_key, s);
    if (result == SPU_EGPU_PREDEC_HIT) spu_egpu_predec_release(&hit);
    return result;
}

enum {
    BATCH_COUNTERS = 300,   /* more than a thread's table has slots for, so some adds must go to the counter directly */
    BATCH_THREADS = 4,
    BATCH_ROUNDS = 400,
    BATCH_FEW_ADDS = 5,
    BATCH_ADD_AMOUNT = 3,
    BATCH_PUBLISHES_DURING_ADDS = 200,
    BATCH_MORE_THREADS_THAN_TABLES = 40
};
static unsigned long long g_batch_counters[BATCH_COUNTERS];
static const unsigned long long k_batch_total_per_thread = (unsigned long long)BATCH_ROUNDS * BATCH_ADD_AMOUNT;

static void *add_to_every_batch_counter(void *argument)
{
    (void)argument;
    for (unsigned round = 0; round < BATCH_ROUNDS; round++)
        for (unsigned i = 0; i < BATCH_COUNTERS; i++) spu_egpu_counter_add(&g_batch_counters[i], BATCH_ADD_AMOUNT);
    return NULL;
}

static void assert_every_batch_counter_equals(unsigned long long expected)
{
    for (unsigned i = 0; i < BATCH_COUNTERS; i++) assert(g_batch_counters[i] == expected);
}

static void test_batched_counters_stay_private_until_published(void)
{
    memset(g_batch_counters, 0, sizeof g_batch_counters);
    configure_record(SPU_EGPU_RECORD_ON, 0, 0);
    for (unsigned i = 0; i < BATCH_FEW_ADDS; i++) spu_egpu_counter_add(&g_batch_counters[0], BATCH_ADD_AMOUNT);
    assert(g_batch_counters[0] == 0);
    spu_egpu_counters_publish();
    assert(g_batch_counters[0] == (unsigned long long)BATCH_FEW_ADDS * BATCH_ADD_AMOUNT);
    spu_egpu_counters_publish();
    assert(g_batch_counters[0] == (unsigned long long)BATCH_FEW_ADDS * BATCH_ADD_AMOUNT);
    configure_record(SPU_EGPU_RECORD_OFF, 0, 0);
}

static void test_counters_are_visible_at_once_when_record_is_off(void)
{
    memset(g_batch_counters, 0, sizeof g_batch_counters);
    configure_record(SPU_EGPU_RECORD_OFF, 0, 0);
    spu_egpu_counter_add(&g_batch_counters[0], BATCH_ADD_AMOUNT);
    assert(g_batch_counters[0] == BATCH_ADD_AMOUNT);
}

static void test_switching_record_off_publishes_what_the_thread_still_held(void)
{
    memset(g_batch_counters, 0, sizeof g_batch_counters);
    configure_record(SPU_EGPU_RECORD_ON, 0, 0);
    spu_egpu_counter_add(&g_batch_counters[0], BATCH_ADD_AMOUNT);
    assert(g_batch_counters[0] == 0);
    configure_record(SPU_EGPU_RECORD_OFF, 0, 0);
    assert(g_batch_counters[0] == BATCH_ADD_AMOUNT);
}

static void test_batched_counters_are_exact_after_the_threads_exit_and_it_publishes(void)
{
    memset(g_batch_counters, 0, sizeof g_batch_counters);
    configure_record(SPU_EGPU_RECORD_ON, 0, 0);
    const unsigned long long direct_before = spu_egpu_counters_unbatched_adds();
    pthread_t threads[BATCH_THREADS];
    for (unsigned i = 0; i < BATCH_THREADS; i++) assert(!pthread_create(&threads[i], NULL, add_to_every_batch_counter, NULL));
    for (unsigned i = 0; i < BATCH_THREADS; i++) assert(!pthread_join(threads[i], NULL));
    spu_egpu_counters_publish();
    assert_every_batch_counter_equals(BATCH_THREADS * k_batch_total_per_thread);
    assert(spu_egpu_counters_unbatched_adds() > direct_before);
    configure_record(SPU_EGPU_RECORD_OFF, 0, 0);
}

static void *publish_while_threads_add(void *argument)
{
    (void)argument;
    for (unsigned i = 0; i < BATCH_PUBLISHES_DURING_ADDS; i++) {
        spu_egpu_counters_publish();
        sched_yield();
    }
    return NULL;
}

static void test_publishing_while_threads_add_neither_loses_nor_repeats_a_sum(void)
{
    memset(g_batch_counters, 0, sizeof g_batch_counters);
    configure_record(SPU_EGPU_RECORD_ON, 0, 0);
    pthread_t adders[BATCH_THREADS], publisher;
    for (unsigned i = 0; i < BATCH_THREADS; i++) assert(!pthread_create(&adders[i], NULL, add_to_every_batch_counter, NULL));
    assert(!pthread_create(&publisher, NULL, publish_while_threads_add, NULL));
    for (unsigned i = 0; i < BATCH_THREADS; i++) assert(!pthread_join(adders[i], NULL));
    assert(!pthread_join(publisher, NULL));
    spu_egpu_counters_publish();
    assert_every_batch_counter_equals(BATCH_THREADS * k_batch_total_per_thread);
    configure_record(SPU_EGPU_RECORD_OFF, 0, 0);
}

static void test_releasing_targets_publishes_them_and_a_new_block_at_the_same_address_starts_from_zero(void)
{
    enum { BLOCK_COUNTERS = 4 };
    unsigned long long *const old_block = calloc(BLOCK_COUNTERS, sizeof *old_block);
    assert(old_block);
    configure_record(SPU_EGPU_RECORD_ON, 0, 0);
    for (unsigned i = 0; i < BLOCK_COUNTERS; i++) spu_egpu_counter_add(&old_block[i], BATCH_ADD_AMOUNT + i);
    spu_egpu_counters_release_targets();
    for (unsigned i = 0; i < BLOCK_COUNTERS; i++) assert(old_block[i] == BATCH_ADD_AMOUNT + i);
    free(old_block);

    unsigned long long *const new_block = calloc(BLOCK_COUNTERS, sizeof *new_block);
    assert(new_block);
    spu_egpu_counter_add(&new_block[0], 1);
    spu_egpu_counters_publish();
    assert(new_block[0] == 1);
    for (unsigned i = 1; i < BLOCK_COUNTERS; i++) assert(new_block[i] == 0);
    free(new_block);
    configure_record(SPU_EGPU_RECORD_OFF, 0, 0);
}

static void *add_once_to_the_first_batch_counter(void *argument)
{
    (void)argument;
    spu_egpu_counter_add(&g_batch_counters[0], BATCH_ADD_AMOUNT);
    return NULL;
}

static void test_threads_beyond_the_tables_still_count_exactly(void)
{
    memset(g_batch_counters, 0, sizeof g_batch_counters);
    configure_record(SPU_EGPU_RECORD_ON, 0, 0);
    for (unsigned i = 0; i < BATCH_MORE_THREADS_THAN_TABLES; i++) {
        pthread_t thread;
        assert(!pthread_create(&thread, NULL, add_once_to_the_first_batch_counter, NULL));
        assert(!pthread_join(thread, NULL));
    }
    spu_egpu_counters_publish();
    assert(g_batch_counters[0] == (unsigned long long)BATCH_MORE_THREADS_THAN_TABLES * BATCH_ADD_AMOUNT);
    configure_record(SPU_EGPU_RECORD_OFF, 0, 0);
}

static void test_record_on_proves_the_records_it_compared_before_and_does_not_read_them(void)
{
    const unsigned test = 1;
    Scenario *s = start_record_test(test, SPU_EGPU_RECORD_ON, NEVER_AUDIT, TRUST_FOREVER);
    assert(lookup_and_release(s) == SPU_EGPU_PREDEC_HIT);
    spu_egpu_record_stats stats = record_stats();
    const unsigned records = SPU_EGPU_RECORD_STREAM_RECORDS;
    assert(stats.decisions[records] == 1 && stats.armed[records] == 1 && stats.same[records] == 0 && stats.compared[records] == 1);
    assert(lookup_and_release(s) == SPU_EGPU_PREDEC_HIT);
    assert(lookup_and_release(s) == SPU_EGPU_PREDEC_HIT);
    stats = record_stats();
    assert(stats.same[records] == 2 && stats.skipped_bytes[records] == 2 * sizeof s->records && stats.compared[records] == 1);
    assert(stats.verdicts[records][SPU_EGPU_PROOF_SAME] == 2 && stats.missed_writes[records] == 0);
    free(s);
}

static void test_record_on_accepts_an_unnoted_change_between_the_sentinel_windows_until_the_audit_looks(void)
{
    const unsigned test = 2;
    Scenario *s = start_record_test(test, SPU_EGPU_RECORD_ON, NEVER_AUDIT, TRUST_FOREVER);
    assert(lookup_and_release(s) == SPU_EGPU_PREDEC_HIT);
    assert(lookup_and_release(s) == SPU_EGPU_PREDEC_HIT);
    Scenario *changed = malloc(sizeof *changed);
    assert(changed);
    *changed = *s;
    changed->records[UNWATCHED_BYTE] ^= 1;
    name_the_guest_origin(changed, records_ea_of_test(test), weights_ea_of_test(test));
    assert(lookup_and_release(changed) == SPU_EGPU_PREDEC_HIT);
    configure_record(SPU_EGPU_RECORD_ON, AUDIT_EVERY_DECISION, TRUST_FOREVER);
    name_the_guest_origin(changed, records_ea_of_test(test), weights_ea_of_test(test));
    assert(lookup_and_release(changed) == SPU_EGPU_PREDEC_MISMATCH);
    spu_egpu_record_stats stats = record_stats();
    assert(stats.missed_writes[SPU_EGPU_RECORD_STREAM_RECORDS] == 1);
    uint64_t stamp = 0;
    assert(!fake_query(records_ea_of_test(test), sizeof s->records, &stamp));
    name_the_guest_origin(s, records_ea_of_test(test), weights_ea_of_test(test));
    assert(lookup_and_release(s) == SPU_EGPU_PREDEC_HIT);
    stats = record_stats();
    assert(stats.verdicts[SPU_EGPU_RECORD_STREAM_RECORDS][SPU_EGPU_PROOF_GAVE_UP] == 1);
    assert(stats.armed[SPU_EGPU_RECORD_STREAM_RECORDS] == 0);
    free(changed);
    free(s);
}

static void test_record_on_compares_again_after_a_noted_write_and_rejects_the_changed_bytes(void)
{
    const unsigned test = 3;
    Scenario *s = start_record_test(test, SPU_EGPU_RECORD_ON, NEVER_AUDIT, TRUST_FOREVER);
    assert(lookup_and_release(s) == SPU_EGPU_PREDEC_HIT);
    assert(lookup_and_release(s) == SPU_EGPU_PREDEC_HIT);
    Scenario *changed = malloc(sizeof *changed);
    assert(changed);
    *changed = *s;
    changed->records[UNWATCHED_BYTE] ^= 1;
    fake_note_write(records_ea_of_test(test) + UNWATCHED_BYTE, 1);
    name_the_guest_origin(changed, records_ea_of_test(test), weights_ea_of_test(test));
    assert(lookup_and_release(changed) == SPU_EGPU_PREDEC_MISMATCH);
    const spu_egpu_record_stats stats = record_stats();
    assert(stats.verdicts[SPU_EGPU_RECORD_STREAM_RECORDS][SPU_EGPU_PROOF_STAMP_MOVED] == 1);
    assert(stats.missed_writes[SPU_EGPU_RECORD_STREAM_RECORDS] == 0);
    free(changed);
    free(s);
}

static void test_record_on_catches_a_change_inside_a_sentinel_window_and_stops_trusting_the_pages(void)
{
    const unsigned test = 10;
    Scenario *s = start_record_test(test, SPU_EGPU_RECORD_ON, NEVER_AUDIT, TRUST_FOREVER);
    assert(lookup_and_release(s) == SPU_EGPU_PREDEC_HIT);
    assert(lookup_and_release(s) == SPU_EGPU_PREDEC_HIT);
    Scenario *changed = malloc(sizeof *changed);
    assert(changed);
    *changed = *s;
    assert((unsigned)UNSAMPLED_RECORD_BYTE < (unsigned)SPU_EGPU_RECORD_SENTINEL_BYTES);
    changed->records[UNSAMPLED_RECORD_BYTE] ^= 1;
    name_the_guest_origin(changed, records_ea_of_test(test), weights_ea_of_test(test));
    assert(lookup_and_release(changed) == SPU_EGPU_PREDEC_MISMATCH);
    const spu_egpu_record_stats stats = record_stats();
    assert(stats.verdicts[SPU_EGPU_RECORD_STREAM_RECORDS][SPU_EGPU_PROOF_SENTINEL_DIFFERS] == 1);
    uint64_t stamp = 0;
    assert(!fake_query(records_ea_of_test(test), sizeof s->records, &stamp));
    free(changed);
    free(s);
}

static void test_record_on_does_not_prove_a_stream_that_came_from_another_guest_address(void)
{
    const unsigned test = 11;
    Scenario *s = start_record_test(test, SPU_EGPU_RECORD_ON, NEVER_AUDIT, TRUST_FOREVER);
    assert(lookup_and_release(s) == SPU_EGPU_PREDEC_HIT);
    assert(lookup_and_release(s) == SPU_EGPU_PREDEC_HIT);
    const unsigned records = SPU_EGPU_RECORD_STREAM_RECORDS;
    const unsigned long long proved_before = record_stats().same[records];
    const unsigned long long compared_before = record_stats().compared[records];
    const uint32_t other_records_ea = records_ea_of_test(test) + RECORD_TEST_EA_STRIDE / 2;
    memcpy(g_fake_guest + other_records_ea, s->records, sizeof s->records);
    name_the_guest_origin(s, other_records_ea, weights_ea_of_test(test));
    assert(lookup_and_release(s) == SPU_EGPU_PREDEC_HIT);
    const spu_egpu_record_stats stats = record_stats();
    assert(stats.same[records] == proved_before && stats.compared[records] == compared_before + 1);
    assert(stats.verdicts[records][SPU_EGPU_PROOF_OTHER_RANGE] == 1);
    free(s);
}

static void test_record_check_reads_every_stream_and_counts_what_the_proof_would_have_got_wrong(void)
{
    const unsigned test = 4;
    Scenario *s = start_record_test(test, SPU_EGPU_RECORD_CHECK, NEVER_AUDIT, TRUST_FOREVER);
    const unsigned records = SPU_EGPU_RECORD_STREAM_RECORDS;
    for (unsigned i = 0; i < 3; i++) assert(lookup_and_release(s) == SPU_EGPU_PREDEC_HIT);
    spu_egpu_record_stats stats = record_stats();
    assert(stats.compared[records] == 3 && stats.skipped_bytes[records] == 0 && stats.agreed[records] == 2 && stats.same[records] == 2);
    Scenario *changed = malloc(sizeof *changed);
    assert(changed);
    *changed = *s;
    changed->records[UNWATCHED_BYTE] ^= 1;
    name_the_guest_origin(changed, records_ea_of_test(test), weights_ea_of_test(test));
    assert(lookup_and_release(changed) == SPU_EGPU_PREDEC_MISMATCH);
    stats = record_stats();
    assert(stats.compared[records] == 4 && stats.missed_writes[records] == 1);
    free(changed);
    free(s);
}

static void test_record_off_does_not_move_a_counter(void)
{
    const unsigned test = 5;
    Scenario *s = start_record_test(test, SPU_EGPU_RECORD_OFF, 0, 0);
    for (unsigned i = 0; i < 3; i++) assert(lookup_and_release(s) == SPU_EGPU_PREDEC_HIT);
    const spu_egpu_record_stats stats = record_stats();
    for (unsigned k = 0; k < SPU_EGPU_RECORD_STREAMS; k++) assert(!stats.decisions[k] && !stats.compared[k] && !stats.same[k]);
    free(s);
}

static void test_a_segment_that_names_no_origin_for_the_stream_is_compared_as_before(void)
{
    const unsigned test = 6;
    Scenario *s = start_record_test(test, SPU_EGPU_RECORD_ON, NEVER_AUDIT, TRUST_FOREVER);
    spu_egpu_record_set_source(NULL);
    assert(lookup_and_release(s) == SPU_EGPU_PREDEC_HIT);
    Scenario *other_buffer = malloc(sizeof *other_buffer);
    assert(other_buffer);
    *other_buffer = *s;
    name_the_guest_origin(s, records_ea_of_test(test), weights_ea_of_test(test));
    assert(lookup_and_release(other_buffer) == SPU_EGPU_PREDEC_HIT);
    const spu_egpu_record_stats stats = record_stats();
    assert(stats.no_source[SPU_EGPU_RECORD_STREAM_RECORDS] == 2 && stats.compared[SPU_EGPU_RECORD_STREAM_RECORDS] == 2);
    assert(stats.armed[SPU_EGPU_RECORD_STREAM_RECORDS] == 0);
    free(other_buffer);
    free(s);
}

static int adopt_the_hit_of(const Scenario *s, uint32_t header[SPU_EGPU_HDR_WORDS])
{
    const uint8_t *parts[FIELD_SLOTS];
    spu_egpu_predec_hit hit;
    spu_egpu_snapshot snapshot;
    memset(&snapshot, 0, sizeof snapshot);
    describe_layout(s, header, parts);
    assert(lookup(&hit, &k_key, s) == SPU_EGPU_PREDEC_HIT);
    const int adopted = spu_egpu_predec_adopt(&snapshot, &hit, header, LIVE_VERTICES, parts, k_decoded_fields);
    if (adopted) spu_egpu_snapshot_release(&snapshot);
    else spu_egpu_predec_release(&hit);
    return adopted;
}

static void test_record_on_adopts_with_a_proof_of_the_influences_and_refuses_when_the_audit_finds_them_changed(void)
{
    const unsigned test = 7;
    Scenario *s = start_record_test(test, SPU_EGPU_RECORD_ON, NEVER_AUDIT, TRUST_FOREVER);
    uint32_t header[SPU_EGPU_HDR_WORDS];
    const unsigned weights = SPU_EGPU_RECORD_STREAM_WEIGHTS;
    assert(adopt_the_hit_of(s, header));
    assert(adopt_the_hit_of(s, header));
    spu_egpu_record_stats stats = record_stats();
    assert(stats.armed[weights] == 1 && stats.same[weights] == 1 && stats.skipped_bytes[weights] == sizeof s->influences);
    Scenario *changed = malloc(sizeof *changed);
    assert(changed);
    *changed = *s;
    changed->influences[UNWATCHED_BYTE] ^= 1;
    name_the_guest_origin(changed, records_ea_of_test(test), weights_ea_of_test(test));
    assert(adopt_the_hit_of(changed, header));
    configure_record(SPU_EGPU_RECORD_ON, AUDIT_EVERY_DECISION, TRUST_FOREVER);
    name_the_guest_origin(changed, records_ea_of_test(test), weights_ea_of_test(test));
    assert(!adopt_the_hit_of(changed, header));
    stats = record_stats();
    assert(stats.missed_writes[weights] == 1);
    free(changed);
    free(s);
}

static void test_a_replaced_mesh_does_not_inherit_the_proof_of_the_mesh_it_replaced(void)
{
    const unsigned test = 8;
    Scenario *s = start_record_test(test, SPU_EGPU_RECORD_ON, NEVER_AUDIT, TRUST_FOREVER);
    uint32_t header[SPU_EGPU_HDR_WORDS];
    assert(adopt_the_hit_of(s, header));
    assert(adopt_the_hit_of(s, header));
    assert(record_stats().same[SPU_EGPU_RECORD_STREAM_WEIGHTS] == 1);
    Scenario *other = malloc(sizeof *other);
    assert(other);
    fill_scenario(other, RECORD_TEST_SEED + 1000 + test);
    insert_resident_mesh(other);
    put_the_scenario_in_the_guest(other, records_ea_of_test(test), weights_ea_of_test(test));
    fake_note_write(records_ea_of_test(test), sizeof other->records);
    fake_note_write(weights_ea_of_test(test), sizeof other->influences);
    name_the_guest_origin(other, records_ea_of_test(test), weights_ea_of_test(test));
    assert(adopt_the_hit_of(other, header));
    assert(adopt_the_hit_of(other, header));
    const spu_egpu_record_stats stats = record_stats();
    assert(stats.missed_writes[SPU_EGPU_RECORD_STREAM_WEIGHTS] == 0 && stats.same[SPU_EGPU_RECORD_STREAM_WEIGHTS] == 2);
    free(other);
    free(s);
}

enum { SHARED_PROOF_READERS = 3, SHARED_PROOF_LOOKUPS = 30000, SHARED_PROOF_WRITES = 4000, SHARED_PROOF_WRITE_OFFSET = 2000 };

typedef struct {
    const Scenario *scenario;
    unsigned test;
    unsigned long long hits;
} SharedProofReader;

static void *look_up_one_shared_mesh(void *argument)
{
    SharedProofReader *reader = argument;
    name_the_guest_origin(reader->scenario, records_ea_of_test(reader->test), weights_ea_of_test(reader->test));
    for (unsigned i = 0; i < SHARED_PROOF_LOOKUPS; i++) {
        const int result = lookup_and_release(reader->scenario);
        assert(result == SPU_EGPU_PREDEC_HIT || result == SPU_EGPU_PREDEC_BUSY);
        reader->hits += result == SPU_EGPU_PREDEC_HIT;
    }
    spu_egpu_record_stats ignored;
    spu_egpu_record_stats_snapshot(&ignored);
    return NULL;
}

static void *note_writes_on_the_pages_of_the_shared_mesh(void *argument)
{
    const unsigned test = *(const unsigned *)argument;
    for (unsigned i = 0; i < SHARED_PROOF_WRITES; i++) {
        fake_note_write(records_ea_of_test(test) + SHARED_PROOF_WRITE_OFFSET, 4);
        sched_yield();
    }
    return NULL;
}

static void test_readers_of_one_entry_and_a_writer_noting_its_pages_lose_no_decision_and_miss_no_write(void)
{
    unsigned test = 9;
    Scenario *s = start_record_test(test, SPU_EGPU_RECORD_ON, STRESS_AUDIT_PERIOD, STRESS_TRUST_USES);
    SharedProofReader readers[SHARED_PROOF_READERS];
    pthread_t reader_threads[SHARED_PROOF_READERS], writer_thread;
    for (unsigned i = 0; i < SHARED_PROOF_READERS; i++) {
        readers[i] = (SharedProofReader){ .scenario = s, .test = test };
        assert(!pthread_create(&reader_threads[i], NULL, look_up_one_shared_mesh, &readers[i]));
    }
    assert(!pthread_create(&writer_thread, NULL, note_writes_on_the_pages_of_the_shared_mesh, &test));
    unsigned long long hits = 0;
    for (unsigned i = 0; i < SHARED_PROOF_READERS; i++) {
        assert(!pthread_join(reader_threads[i], NULL));
        hits += readers[i].hits;
    }
    assert(!pthread_join(writer_thread, NULL));
    const spu_egpu_record_stats stats = record_stats();
    assert(stats.decisions[SPU_EGPU_RECORD_STREAM_RECORDS] == hits);
    assert(stats.missed_writes[SPU_EGPU_RECORD_STREAM_RECORDS] == 0);
    free(s);
}

static void fill_the_guest_with_every_stress_mesh(void)
{
    Scenario *scenario = malloc(sizeof *scenario);
    assert(scenario);
    for (uint32_t mesh = 0; mesh < CONCURRENT_MESHES; mesh++) {
        fill_scenario(scenario, seed_of_mesh(mesh));
        const uint32_t records_ea = STRESS_GUEST_BASE + mesh * STRESS_GUEST_STRIDE;
        put_the_scenario_in_the_guest(scenario, records_ea, records_ea + STRESS_WEIGHTS_OFFSET);
    }
    free(scenario);
}

static void test_proofs_stay_sound_while_other_meshes_replace_slots_and_writes_are_noted(void)
{
    fill_the_guest_with_every_stress_mesh();
    configure_record(SPU_EGPU_RECORD_ON, STRESS_AUDIT_PERIOD, STRESS_TRUST_USES);
    g_record_stress = 1;
    test_pinned_hits_stay_exact_while_other_meshes_replace_slots();
    g_record_stress = 0;
    const spu_egpu_record_stats stats = record_stats();
    printf("record stress: records %llu decisions, %llu proved, %llu compared; weights %llu decisions, %llu proved\n",
           stats.decisions[SPU_EGPU_RECORD_STREAM_RECORDS], stats.same[SPU_EGPU_RECORD_STREAM_RECORDS],
           stats.compared[SPU_EGPU_RECORD_STREAM_RECORDS], stats.decisions[SPU_EGPU_RECORD_STREAM_WEIGHTS],
           stats.same[SPU_EGPU_RECORD_STREAM_WEIGHTS]);
    assert(stats.decisions[SPU_EGPU_RECORD_STREAM_RECORDS] > 0);
    for (unsigned k = 0; k < SPU_EGPU_RECORD_STREAMS; k++) {
        assert(!stats.missed_writes[k] && !stats.verdicts[k][SPU_EGPU_PROOF_SENTINEL_DIFFERS]);
        unsigned long long verdicts = 0;
        for (unsigned v = 0; v < SPU_EGPU_PROOF_VERDICTS; v++) verdicts += stats.verdicts[k][v];
        assert(verdicts + stats.no_source[k] <= stats.decisions[k]);
    }
    configure_record(SPU_EGPU_RECORD_OFF, 0, 0);
}

static void test_a_hit_from_before_a_ring_change_is_not_current_and_cannot_be_adopted(uint8_t *ring)
{
    uint32_t header[SPU_EGPU_HDR_WORDS];
    const uint8_t *parts[FIELD_SLOTS];
    spu_egpu_predec_hit hit;
    spu_egpu_snapshot snapshot;
    Scenario fresh_mesh;
    const Scenario *s = &fresh_mesh;
    fill_scenario(&fresh_mesh, STALE_HIT_SEED);
    describe_layout(s, header, parts);
    memset(&snapshot, 0, sizeof snapshot);
    spu_egpu_set_ring(ring, RING_BYTES);
    insert_resident_mesh(s);
    assert(lookup(&hit, &k_key, s) == SPU_EGPU_PREDEC_HIT);
    assert(spu_egpu_predec_hit_current(&hit));
    spu_egpu_set_ring(ring, RING_BYTES);
    assert(!spu_egpu_predec_hit_current(&hit) && hit.data);
    assert(!spu_egpu_predec_adopt(&snapshot, &hit, header, LIVE_VERTICES, parts, k_decoded_fields));
    assert(!snapshot.data && hit.data);
    spu_egpu_predec_release(&hit);
    assert(!hit.data);
    snapshot = (spu_egpu_snapshot){.data = ring, .binding = 0};
    assert(!spu_egpu_snapshot_current(&snapshot));
}


/* ---- the decoder side: a lazy decode leaves its lanes out of the LS, and every reader that comes first gets them back ---- */
enum {
    NATIVE_LS_BYTES = SPU_LS_SIZE,
    NATIVE_RECORDS_AT = 0x1000,
    NATIVE_DESCRIPTOR_AT = 0x8000,
    NATIVE_SEGMENT_CONTEXT = 0x3000,
    NATIVE_POSITIONS_AT = 0x10000,
    NATIVE_BLEND_SOURCE_AT = 0x14000,
    NATIVE_UNSEEN_LANE_BYTE = 0xCC,
    NATIVE_ODD_COUNT = LIVE_VERTICES + 1,
    NATIVE_TOO_FEW_VERTICES = EDGE_PREDEC_MIN_VERTICES - 1,
    NATIVE_TOO_MANY_VERTICES = EDGE_PREDEC_MAX_VERTICES + 1,
    NATIVE_ODD_SCENARIO_SEED = 77,
    NATIVE_TAIL_SEED = 91
};

static void reset_native_state(void)
{
    memset(&g_predec, 0, sizeof g_predec);
    memset(&t_predec, 0, sizeof t_predec);
    memset(&t_predec_capture, 0, sizeof t_predec_capture);
    g_predec_skin_native = 1;
    g_predec_force = EDGE_PREDEC_FORCE_NONE;
}

static EdgePredecDecode decode_of(const spu_egpu_predec_key *key)
{
    return (EdgePredecDecode){
        .key = *key, .S = NATIVE_SEGMENT_CONTEXT, .records = NATIVE_RECORDS_AT, .tangent_records = 0,
        .descriptor = NATIVE_DESCRIPTOR_AT, .U = {NATIVE_POSITIONS_AT, NATIVE_BLEND_SOURCE_AT, 0}
    };
}

static void prepare_ls_before_the_decode(uint8_t *ls, const uint8_t *records, size_t record_bytes, int skin_follows)
{
    memset(ls, NATIVE_UNSEEN_LANE_BYTE, NATIVE_LS_BYTES);
    memcpy(ls + NATIVE_RECORDS_AT, records, record_bytes);
    memset(ls + NATIVE_DESCRIPTOR_AT, 0, 2 * QUAD_BYTES);
    if (skin_follows) ls[NATIVE_DESCRIPTOR_AT + EDGE_PREDEC_DESCRIPTOR_SKIN_OFFSET + 3] = 1;
}

static int lanes_were_left_out(const uint8_t *ls, uint32_t live)
{
    for (uint32_t i = 0; i < QUAD_BYTES * live; i++)
        if (ls[NATIVE_POSITIONS_AT + i] != NATIVE_UNSEEN_LANE_BYTE || ls[NATIVE_BLEND_SOURCE_AT + i] != NATIVE_UNSEEN_LANE_BYTE) return 0;
    return 1;
}

static int lanes_equal_the_cpu_decode(const uint8_t *ls, const Scenario *cpu_decode)
{
    return !memcmp(ls + NATIVE_POSITIONS_AT, cpu_decode->positions, sizeof cpu_decode->positions) &&
           !memcmp(ls + NATIVE_BLEND_SOURCE_AT, cpu_decode->blend_source, sizeof cpu_decode->blend_source);
}

static void test_a_lazy_decode_leaves_the_lanes_out_and_each_reader_fills_them_from_the_resident_copy(uint8_t *ls, const Scenario *s)
{
    const int readers[] = {PDF_ADOPT_REFUSED, PDF_DEFER_DECLINED, PDF_SKIN_NOT_RUN, PDF_OTHER_KERNEL};
    for (unsigned r = 0; r < sizeof readers / sizeof readers[0]; r++) {
        reset_native_state();
        prepare_ls_before_the_decode(ls, s->records, sizeof s->records, 1);
        const EdgePredecDecode decode = decode_of(&k_key);
        assert(edge_predec_try_lazy(ls, &decode));
        assert(t_predec.active && t_predec.ls == ls && lanes_were_left_out(ls, LIVE_VERTICES));
        edge_predec_fill_pending(ls, readers[r]);
        assert(!t_predec.active && !t_predec.hit.data);
        assert(lanes_equal_the_cpu_decode(ls, s));
        for (int why = 0; why < PDF_N; why++) assert(g_predec.filled[why] == (why == readers[r]));
        assert(g_predec.lazy_decodes == 1);
    }
}

static void test_the_oracle_write_then_a_later_fill_writes_once(uint8_t *ls, const Scenario *s)
{
    reset_native_state();
    prepare_ls_before_the_decode(ls, s->records, sizeof s->records, 1);
    const EdgePredecDecode decode = decode_of(&k_key);
    assert(edge_predec_try_lazy(ls, &decode));
    edge_predec_write_pending(ls, PDF_TEST_ORACLE);
    assert(lanes_equal_the_cpu_decode(ls, s));
    memset(ls + NATIVE_POSITIONS_AT, NATIVE_UNSEEN_LANE_BYTE, QUAD_BYTES * LIVE_VERTICES);
    edge_predec_fill_pending(ls, PDF_DEFER_DECLINED);
    assert(g_predec.filled[PDF_TEST_ORACLE] == 1 && g_predec.filled[PDF_DEFER_DECLINED] == 0);
    assert(!t_predec.active && !t_predec.hit.data);
}

static void test_an_odd_count_carries_the_tail_lane_the_decoder_wrote_past_the_live_vertices(uint8_t *ls)
{
    Scenario cpu_decode;
    uint8_t records[RECORD_BYTES_PER_VERTEX * NATIVE_ODD_COUNT], tail_positions[QUAD_BYTES], tail_blend_source[QUAD_BYTES];
    fill_scenario(&cpu_decode, NATIVE_ODD_SCENARIO_SEED);
    fill_pattern(records, sizeof records, NATIVE_ODD_SCENARIO_SEED + 7);
    fill_pattern(tail_positions, sizeof tail_positions, NATIVE_TAIL_SEED);
    fill_pattern(tail_blend_source, sizeof tail_blend_source, NATIVE_TAIL_SEED + 1);
    spu_egpu_predec_key key = k_key;
    key.count = NATIVE_ODD_COUNT;
    spu_egpu_predec_note note = {
        .key = key, .records = records, .tangents = NULL, .outputs = 2,
        .field = {FIELD_POSITIONS, FIELD_BLEND_SOURCE, 0}, .lane = {tail_positions, tail_blend_source, NULL}
    };
    assert(try_insert_resident_mesh_with_note(&cpu_decode, &note));

    reset_native_state();
    prepare_ls_before_the_decode(ls, records, sizeof records, 1);
    const EdgePredecDecode decode = decode_of(&key);
    assert(edge_predec_try_lazy(ls, &decode));
    const uint32_t tail_at = QUAD_BYTES * LIVE_VERTICES;
    assert(!memcmp(ls + NATIVE_POSITIONS_AT + tail_at, tail_positions, QUAD_BYTES));
    assert(!memcmp(ls + NATIVE_BLEND_SOURCE_AT + tail_at, tail_blend_source, QUAD_BYTES));
    assert(lanes_were_left_out(ls, LIVE_VERTICES));
    edge_predec_fill_pending(ls, PDF_OTHER_KERNEL);
    assert(lanes_equal_the_cpu_decode(ls, &cpu_decode));
    assert(!memcmp(ls + NATIVE_POSITIONS_AT + tail_at, tail_positions, QUAD_BYTES));
    assert(!memcmp(ls + NATIVE_BLEND_SOURCE_AT + tail_at, tail_blend_source, QUAD_BYTES));
}

static void test_a_pending_decode_of_another_ls_is_discarded_and_nothing_is_written(uint8_t *ls, uint8_t *other_ls, const Scenario *s)
{
    reset_native_state();
    prepare_ls_before_the_decode(ls, s->records, sizeof s->records, 1);
    prepare_ls_before_the_decode(other_ls, s->records, sizeof s->records, 1);
    const EdgePredecDecode decode = decode_of(&k_key);
    assert(edge_predec_try_lazy(ls, &decode));
    assert(edge_predec_pending_is_current(ls) && !edge_predec_pending_is_current(other_ls));
    edge_predec_fill_pending(other_ls, PDF_OTHER_KERNEL);
    assert(lanes_were_left_out(other_ls, LIVE_VERTICES) && lanes_were_left_out(ls, LIVE_VERTICES));
    assert(!t_predec.active && g_predec.stale_pending == 1);
    for (int why = 0; why < PDF_N; why++) assert(g_predec.filled[why] == 0);
}

static void test_the_next_decode_abandons_a_pending_one(uint8_t *ls, const Scenario *s)
{
    reset_native_state();
    prepare_ls_before_the_decode(ls, s->records, sizeof s->records, 1);
    const EdgePredecDecode decode = decode_of(&k_key);
    assert(edge_predec_try_lazy(ls, &decode));
    edge_predec_abandon();
    assert(!t_predec.active && !t_predec.hit.data && g_predec.abandoned == 1);
    assert(lanes_were_left_out(ls, LIVE_VERTICES));
}

static void test_declines_are_counted_by_reason(uint8_t *ls, const Scenario *s)
{
    reset_native_state();
    prepare_ls_before_the_decode(ls, s->records, sizeof s->records, 1);
    spu_egpu_predec_key key = k_key;
    key.count = NATIVE_TOO_FEW_VERTICES;
    EdgePredecDecode decode = decode_of(&key);
    assert(!edge_predec_admit(&decode) && g_predec.declined[PDD_VERTEX_COUNT] == 1);
    key.count = NATIVE_TOO_MANY_VERTICES;
    decode = decode_of(&key);
    assert(!edge_predec_admit(&decode) && g_predec.declined[PDD_VERTEX_COUNT] == 2);
    decode = decode_of(&k_key);
    decode.U[1] = NATIVE_LS_BYTES - QUAD_BYTES;
    assert(!edge_predec_admit(&decode) && g_predec.declined[PDD_BOUNDS] == 1);
    decode = decode_of(&k_key);
    assert(edge_predec_admit(&decode));

    g_predec_skin_native = 0;
    assert(!edge_predec_try_lazy(ls, &decode) && g_predec.declined[PDD_SKIN_NATIVE_OFF] == 1);
    g_predec_skin_native = 1;
    decode.descriptor = NATIVE_DESCRIPTOR_AT + 4;
    assert(!edge_predec_try_lazy(ls, &decode) && g_predec.declined[PDD_DESCRIPTOR] == 1);
    decode.descriptor = NATIVE_DESCRIPTOR_AT;
    ls[NATIVE_DESCRIPTOR_AT + EDGE_PREDEC_DESCRIPTOR_SKIN_OFFSET + 3] = 0;
    assert(!edge_predec_try_lazy(ls, &decode) && g_predec.declined[PDD_NO_SKIN] == 1);
    assert(!t_predec.active && g_predec.lazy_decodes == 0);
}

static void test_a_pending_decode_from_before_a_ring_change_is_discarded_and_nothing_is_written(uint8_t *ls, uint8_t *ring, const Scenario *s)
{
    reset_native_state();
    (void)try_insert_resident_mesh(s);
    prepare_ls_before_the_decode(ls, s->records, sizeof s->records, 1);
    const EdgePredecDecode decode = decode_of(&k_key);
    assert(edge_predec_try_lazy(ls, &decode));
    spu_egpu_set_ring(ring, RING_BYTES);
    assert(!edge_predec_pending_is_current(ls));
    edge_predec_fill_pending(ls, PDF_OTHER_KERNEL);
    assert(lanes_were_left_out(ls, LIVE_VERTICES) && !t_predec.active && g_predec.stale_pending == 1);
    for (int why = 0; why < PDF_N; why++) assert(g_predec.filled[why] == 0);
}

static unsigned report_hook_calls;
static void count_a_report_hook_call(void) { report_hook_calls++; }

static void test_the_report_hook_runs_every_sixty_frames_and_stops_when_it_is_removed(void)
{
    enum { FRAMES_BETWEEN_HOOK_CALLS = 60, HOOK_PERIODS = 3 };
    spu_egpu_set_report_hook(count_a_report_hook_call);
    for (unsigned frame = 0; frame < FRAMES_BETWEEN_HOOK_CALLS * HOOK_PERIODS; frame++) spu_egpu_frame();
    assert(report_hook_calls == HOOK_PERIODS);
    for (unsigned frame = 0; frame < FRAMES_BETWEEN_HOOK_CALLS - 1; frame++) spu_egpu_frame();
    assert(report_hook_calls == HOOK_PERIODS);
    spu_egpu_frame();
    assert(report_hook_calls == HOOK_PERIODS + 1);
    spu_egpu_set_report_hook(NULL);
    for (unsigned frame = 0; frame < FRAMES_BETWEEN_HOOK_CALLS * HOOK_PERIODS; frame++) spu_egpu_frame();
    assert(report_hook_calls == HOOK_PERIODS + 1);
}

static void test_counters_follow_the_calls(void)
{
    spu_egpu_fold_stats();
    assert(g_spu_egpu_stats.predec_attached == 1);
    assert(g_spu_egpu_stats.predec_adopted == 1);
    assert(g_spu_egpu_stats.predec_adopt_refused == 3);
    assert(g_spu_egpu_stats.predec_hits == g_spu_egpu_stats.predec_lookups - g_spu_egpu_stats.predec_absent -
                                           g_spu_egpu_stats.predec_mismatch - g_spu_egpu_stats.predec_busy);
}

int main(void)
{
    setenv("PS3RECOMP_EDGE_GPUSKIN", "1", 1);
    setenv("PS3_EDGE_RESIDENT", "1", 1);
    setenv("PS3_EDGE_PACKED", "1", 1);
    setenv("PS3_EDGE_DENSE", "1", 1);
    uint8_t *ring = calloc(1, RING_BYTES);
    assert(ring);
    spu_egpu_set_ring(ring, RING_BYTES);
    assert(spu_egpu_ready() && spu_egpu_resident_enabled() && spu_egpu_predec_enabled());
    test_the_report_hook_runs_every_sixty_frames_and_stops_when_it_is_removed();

    Scenario *scenario = malloc(sizeof *scenario);
    assert(scenario);
    fill_scenario(scenario, FIRST_FRAME_FILL);
    insert_resident_mesh(scenario);

    test_exact_key_and_records_hit_and_name_the_resident_streams(scenario);
    test_changed_key_word_does_not_hit(scenario);
    test_changed_record_byte_outside_the_hash_sample_does_not_hit(scenario);
    test_adoption_needs_every_other_stream_to_equal_the_resident_one(scenario);
    test_adoption_refuses_a_decoded_field_the_entry_did_not_record(scenario);
    test_counters_follow_the_calls();

    uint8_t *ls = malloc(NATIVE_LS_BYTES), *other_ls = malloc(NATIVE_LS_BYTES);
    assert(ls && other_ls);
    test_a_lazy_decode_leaves_the_lanes_out_and_each_reader_fills_them_from_the_resident_copy(ls, scenario);
    test_the_oracle_write_then_a_later_fill_writes_once(ls, scenario);
    test_an_odd_count_carries_the_tail_lane_the_decoder_wrote_past_the_live_vertices(ls);
    test_a_pending_decode_of_another_ls_is_discarded_and_nothing_is_written(ls, other_ls, scenario);
    test_the_next_decode_abandons_a_pending_one(ls, scenario);
    test_declines_are_counted_by_reason(ls, scenario);

    test_batched_counters_stay_private_until_published();
    test_counters_are_visible_at_once_when_record_is_off();
    test_switching_record_off_publishes_what_the_thread_still_held();
    test_releasing_targets_publishes_them_and_a_new_block_at_the_same_address_starts_from_zero();
    test_batched_counters_are_exact_after_the_threads_exit_and_it_publishes();
    test_publishing_while_threads_add_neither_loses_nor_repeats_a_sum();
    test_threads_beyond_the_tables_still_count_exactly();
    test_record_on_proves_the_records_it_compared_before_and_does_not_read_them();
    test_record_on_accepts_an_unnoted_change_between_the_sentinel_windows_until_the_audit_looks();
    test_record_on_compares_again_after_a_noted_write_and_rejects_the_changed_bytes();
    test_record_on_catches_a_change_inside_a_sentinel_window_and_stops_trusting_the_pages();
    test_record_on_does_not_prove_a_stream_that_came_from_another_guest_address();
    test_record_check_reads_every_stream_and_counts_what_the_proof_would_have_got_wrong();
    test_record_off_does_not_move_a_counter();
    test_a_segment_that_names_no_origin_for_the_stream_is_compared_as_before();
    test_record_on_adopts_with_a_proof_of_the_influences_and_refuses_when_the_audit_finds_them_changed();
    test_a_replaced_mesh_does_not_inherit_the_proof_of_the_mesh_it_replaced();
    test_readers_of_one_entry_and_a_writer_noting_its_pages_lose_no_decision_and_miss_no_write();
    test_proofs_stay_sound_while_other_meshes_replace_slots_and_writes_are_noted();
    test_pinned_hits_stay_exact_while_other_meshes_replace_slots();
    test_a_hit_from_before_a_ring_change_is_not_current_and_cannot_be_adopted(ring);
    test_a_pending_decode_from_before_a_ring_change_is_discarded_and_nothing_is_written(ls, ring, scenario);
    free(ls);
    free(other_ls);

    spu_egpu_set_ring(NULL, 0);
    free(scenario);
    free(ring);
    puts("test_edge_predec: ALL PASS");
    return 0;
}
