/* The renderer's resident Edge index lists (rsx_edge_idx_list.h): the references and occurrence map an entry gives are those the direct
 * decoder gives for the same bytes, for every base index; a match needs every byte; sparse lists, byte budget, eviction and the GPU
 * buffer's lifetime. Build and run through test_edge_idx_list.py. */
#include "rsx_edge_idx_list.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

enum {
    MAX_COUNT = RSX_EDGE_IDX_MAX_INDICES,
    FRAME = 7,
    LCG_MULTIPLIER = 1664525,
    LCG_INCREMENT = 1013904223,
    GPU_HANDLE_BASE = 100,
    SMALL_BUDGET_ENTRIES = 3,
};
static u32 g_random = 12345;
static u32 next_random(void) { return g_random = g_random * LCG_MULTIPLIER + LCG_INCREMENT; }

static unsigned g_created, g_released;
static u32 g_last_created_bytes;
static u32 create_buffer(void* user, const void* data, u32 bytes)
{
    (void)user; (void)data;
    g_last_created_bytes = bytes;
    return GPU_HANDLE_BASE + ++g_created;
}
static u32 create_nothing(void* user, const void* data, u32 bytes)
{
    (void)user; (void)data; (void)bytes;
    return 0;
}
static void release_buffer(void* user, u32 handle)
{
    (void)user; (void)handle;
    g_released++;
}

static void store_list(u8* bytes, const u16* indices, u32 count)
{
    for (u32 i = 0; i < count; i++) {
        const u16 big_endian = __builtin_bswap16(indices[i]);
        memcpy(bytes + 2u * i, &big_endian, 2);
    }
}

static void make_dense_list(u16* indices, u32 count, u32 lowest, u32 span)
{
    for (u32 i = 0; i < count; i++) indices[i] = (u16)(lowest + (i < span ? i : next_random() % span));
}

static rsx_edge_idx_table* new_table(u64 byte_limit)
{
    rsx_edge_idx_table* table = calloc(1, sizeof *table);
    assert(table);
    table->bytes_limit = byte_limit;
    table->ibuf_limit = 1u << 20;
    table->release_ibuf = release_buffer;
    return table;
}

static void check_same_as_direct_decoder(rsx_edge_idx_table* table, const u8* bytes, u32 count, u32 hash_seed)
{
    static rsx_vertex_ref scratch[MAX_COUNT], expected_refs[MAX_COUNT], refs[MAX_COUNT];
    static u32 expected_map[MAX_COUNT];
    rsx_vertex_remap expected_remap = { .occurrence_to_unique = expected_map, .occurrence_capacity = MAX_COUNT };
    static const u32 bases[] = { 0, 47, 0x2000, 0xFFFFF };
    rsx_edge_idx_entry* entry = rsx_edge_idx_find(table, hash_seed, bytes, count, 0, FRAME);
    if (!entry) entry = rsx_edge_idx_build(table, hash_seed, bytes, count, FRAME, scratch);
    for (unsigned k = 0; k < sizeof bases / sizeof bases[0]; k++) {
        rsx_vertex_ref_bounds expected_bounds, bounds;
        u32 expected_lazy, lazy;
        const u32 expected_span = rsx_decode_direct_remap_impl(bytes, expected_refs, count, 0, bases[k], &expected_remap, &expected_bounds, &expected_lazy);
        if (!expected_span) { assert(!entry); return; }
        assert(entry);
        const u32 span = rsx_edge_idx_refs(entry, bases[k], refs, &bounds, &lazy);
        assert(span == expected_span && lazy == expected_lazy && !memcmp(&bounds, &expected_bounds, sizeof bounds));
        assert(!memcmp(refs, expected_refs, sizeof(*refs) * (lazy ? 1u : span)));
        assert(!memcmp(entry->map, expected_map, count * sizeof(u32)));
    }
}

static void test_references_and_map_equal_the_direct_decoders_for_every_base_and_size(void)
{
    rsx_edge_idx_table* table = new_table(64ull << 20);
    static u16 indices[MAX_COUNT];
    static u8 bytes[MAX_COUNT * 2];
    static const u32 counts[] = { RSX_EDGE_IDX_MIN_INDICES, 9, 96, 97, 3072, 3618, 5673, MAX_COUNT };
    for (unsigned c = 0; c < sizeof counts / sizeof counts[0]; c++) {
        const u32 count = counts[c];
        for (u32 lowest = 0; lowest <= 0xF000; lowest += 0x3C00) {
            const u32 span = count < 3000 ? count : 3000;
            make_dense_list(indices, count, lowest, span);
            store_list(bytes, indices, count);
            check_same_as_direct_decoder(table, bytes, count, lowest * 31u + count);
        }
    }
    rsx_edge_idx_clear(table);
    free(table);
}

static void test_a_sparse_or_one_index_list_has_no_entry_and_is_counted(void)
{
    rsx_edge_idx_table* table = new_table(64ull << 20);
    static u16 indices[64];
    static u8 bytes[128];
    static rsx_vertex_ref scratch[64];
    for (u32 i = 0; i < 64; i++) indices[i] = (u16)(i * 100);
    store_list(bytes, indices, 64);
    check_same_as_direct_decoder(table, bytes, 64, 1);
    assert(rsx_edge_idx_build(table, 1, bytes, 64, FRAME, scratch) == NULL && table->declined_shape >= 1 && table->bytes_used == 0);
    assert(rsx_edge_idx_build(table, 1, bytes, RSX_EDGE_IDX_MIN_INDICES - 1, FRAME, scratch) == NULL);
    assert(rsx_edge_idx_build(table, 1, bytes, MAX_COUNT + 1, FRAME, scratch) == NULL);
    rsx_edge_idx_clear(table);
    free(table);
}

static void test_a_list_is_found_only_when_key_and_bytes_both_equal_and_a_key_that_finds_other_bytes_is_dropped(void)
{
    rsx_edge_idx_table* table = new_table(64ull << 20);
    static u16 indices[200];
    static u8 bytes[400];
    static rsx_vertex_ref scratch[200];
    make_dense_list(indices, 200, 50, 120);
    store_list(bytes, indices, 200);
    assert(rsx_edge_idx_build(table, 77, bytes, 200, FRAME, scratch));
    assert(rsx_edge_idx_find(table, 77, bytes, 200, 0, FRAME));
    assert(!rsx_edge_idx_find(table, 78, bytes, 200, 0, FRAME));
    assert(!rsx_edge_idx_find(table, 77, bytes, 198, 0, FRAME));
    assert(table->collisions == 0 && table->compares == 1 && table->hits == 1 && table->lookups == 3);
    bytes[37] ^= 1;
    assert(rsx_edge_idx_probe(table, 77, 200, FRAME) != NULL);
    assert(!rsx_edge_idx_find(table, 77, bytes, 200, 0, FRAME));
    assert(table->collisions == 1 && table->compares == 2 && table->bytes_used == 0);
    bytes[37] ^= 1;
    assert(rsx_edge_idx_probe(table, 77, 200, FRAME) == NULL && !rsx_edge_idx_find(table, 77, bytes, 200, 0, FRAME));
    assert(rsx_edge_idx_build(table, 77, bytes, 200, FRAME, scratch));
    assert(rsx_edge_idx_find(table, 77, bytes, 200, 0, FRAME));
    rsx_edge_idx_clear(table);
    free(table);
}

static void test_a_difference_in_any_byte_of_the_list_under_one_key_is_never_taken_for_the_stored_list(void)
{
    rsx_edge_idx_table* table = new_table(64ull << 20);
    static u16 indices[MAX_COUNT];
    static u8 bytes[MAX_COUNT * 2];
    static rsx_vertex_ref scratch[MAX_COUNT];
    for (u32 count = RSX_EDGE_IDX_MIN_INDICES; count <= RSX_EDGE_IDX_MIN_INDICES + 9; count++) {
        make_dense_list(indices, count, 100, count);
        store_list(bytes, indices, count);
        for (u32 byte = 0; byte < count * 2u; byte++) {
            assert(rsx_edge_idx_build(table, 5, bytes, count, FRAME, scratch));
            bytes[byte] ^= 0x80;
            assert(!rsx_edge_idx_find(table, 5, bytes, count, 0, FRAME));
            bytes[byte] ^= 0x80;
            assert(!rsx_edge_idx_find(table, 5, bytes, count, 0, FRAME) && table->bytes_used == 0);
        }
    }
    rsx_edge_idx_clear(table);
    free(table);
}

static void test_the_byte_budget_evicts_the_oldest_way_and_declines_what_cannot_fit(void)
{
    rsx_edge_idx_table* table = new_table(rsx_edge_idx_entry_bytes(100) * SMALL_BUDGET_ENTRIES);
    static u16 indices[100];
    static u8 bytes[200];
    static rsx_vertex_ref scratch[100];
    make_dense_list(indices, 100, 10, 90);
    store_list(bytes, indices, 100);
    u64 hashes[SMALL_BUDGET_ENTRIES + 2];
    unsigned built = 0;
    for (u32 n = 0; n < SMALL_BUDGET_ENTRIES + 2; n++) {
        hashes[n] = 0x1000 + n * (RSX_EDGE_IDX_SETS + 1);
        rsx_edge_idx_entry* e = rsx_edge_idx_build(table, hashes[n], bytes, 100, FRAME + n, scratch);
        built += e != NULL;
        assert(table->bytes_used <= table->bytes_limit);
    }
    assert(built >= SMALL_BUDGET_ENTRIES && table->declined_budget + table->built >= SMALL_BUDGET_ENTRIES + 2);
    static rsx_vertex_ref big_scratch[MAX_COUNT];
    static u8 big_bytes[MAX_COUNT * 2];
    static u16 big_indices[MAX_COUNT];
    make_dense_list(big_indices, MAX_COUNT, 0, MAX_COUNT);
    store_list(big_bytes, big_indices, MAX_COUNT);
    const u64 declined = table->declined_budget;
    assert(!rsx_edge_idx_build(table, 5, big_bytes, MAX_COUNT, FRAME, big_scratch) && table->declined_budget == declined + 1);
    rsx_edge_idx_clear(table);
    assert(table->bytes_used == 0);
    free(table);
}

static void test_a_freed_block_is_reused_and_stale_lists_in_other_sets_make_room(void)
{
    rsx_edge_idx_table* table = new_table(rsx_edge_idx_entry_bytes(100) * SMALL_BUDGET_ENTRIES);
    static u16 indices[1000];
    static u8 bytes[2000];
    static rsx_vertex_ref scratch[1000];
    make_dense_list(indices, 1000, 10, 90);
    store_list(bytes, indices, 1000);
    rsx_edge_idx_entry* e = rsx_edge_idx_build(table, 1, bytes, 100, FRAME, scratch);
    assert(e);
    const u32* const block = e->map;
    rsx_edge_idx_free_entry(table, e);
    assert(table->bytes_used == 0 && table->pooled_bytes == rsx_edge_idx_entry_bytes(100));
    e = rsx_edge_idx_build(table, 2, bytes, 200, FRAME, scratch);
    assert(e && e->map == block && table->pooled_bytes == 0);
    for (u64 hash = 3; hash < 5; hash++) assert(rsx_edge_idx_build(table, hash, bytes, 100, FRAME, scratch));
    assert(table->bytes_used == table->bytes_limit);
    for (unsigned n = 0; n < RSX_EDGE_IDX_SETS * RSX_EDGE_IDX_WAYS / RSX_EDGE_IDX_SWEEP_PER_BUILD; n++)   /* a whole sweep: nothing is stale yet */
        assert(!rsx_edge_idx_build(table, 100, bytes, 100, FRAME + RSX_EDGE_IDX_STALE_FRAMES, scratch));
    table->sweep = 0;
    unsigned builds = 0;
    while (!rsx_edge_idx_build(table, 100, bytes, 100, FRAME + RSX_EDGE_IDX_STALE_FRAMES + 1, scratch))
        assert(++builds <= RSX_EDGE_IDX_SETS * RSX_EDGE_IDX_WAYS / RSX_EDGE_IDX_SWEEP_PER_BUILD);
    assert(table->evicted == 1 && table->bytes_used + table->pooled_bytes <= table->bytes_limit);
    assert(rsx_edge_idx_build(table, 101, bytes, 1000, FRAME + RSX_EDGE_IDX_STALE_FRAMES + 1, scratch) == NULL);
    assert(table->bytes_used + table->pooled_bytes <= table->bytes_limit);
    rsx_edge_idx_clear(table);
    assert(table->bytes_used == 0 && table->pooled_bytes == 0);
    free(table);
}

static void test_a_gpu_buffer_is_made_at_the_second_use_once_and_released_with_the_entry(void)
{
    g_created = g_released = 0;
    rsx_edge_idx_table* table = new_table(64ull << 20);
    static u16 indices[300];
    static u8 bytes[600];
    static rsx_vertex_ref scratch[300];
    make_dense_list(indices, 300, 5, 250);
    store_list(bytes, indices, 300);
    rsx_edge_idx_entry* e = rsx_edge_idx_build(table, 9, bytes, 300, FRAME, scratch);
    assert(e);
    assert(rsx_edge_idx_use(table, e, 2, create_buffer) == 0 && g_created == 0);
    const u32 handle = rsx_edge_idx_use(table, e, 2, create_buffer);
    assert(handle && g_created == 1 && g_last_created_bytes == 300u * 4u && table->ibuf_bytes == 1200);
    assert(rsx_edge_idx_use(table, e, 2, create_buffer) == handle && g_created == 1);
    assert(rsx_edge_idx_use(table, e, 2, NULL) == handle);
    rsx_edge_idx_clear(table);
    assert(g_released == 1 && table->ibuf_bytes == 0);
    free(table);
}

static void test_a_gpu_buffer_over_its_budget_is_not_made_and_a_failed_creation_is_not_retried(void)
{
    g_created = g_released = 0;
    rsx_edge_idx_table* table = new_table(64ull << 20);
    table->ibuf_limit = 1000;
    static u16 indices[300];
    static u8 bytes[600];
    static rsx_vertex_ref scratch[300];
    make_dense_list(indices, 300, 5, 250);
    store_list(bytes, indices, 300);
    rsx_edge_idx_entry* e = rsx_edge_idx_build(table, 9, bytes, 300, FRAME, scratch);
    assert(e);
    for (int i = 0; i < 4; i++) assert(rsx_edge_idx_use(table, e, 2, create_buffer) == 0);
    assert(g_created == 0);
    table->ibuf_limit = 1u << 20;
    assert(rsx_edge_idx_use(table, e, 2, create_nothing) == 0 && e->ibuf_failed);
    assert(rsx_edge_idx_use(table, e, 2, create_buffer) == 0 && g_created == 0 && table->ibuf_bytes == 0);
    rsx_edge_idx_clear(table);
    free(table);
}

static void test_an_equal_serial_is_taken_without_reading_the_bytes_and_serial_0_always_compares(void)
{
    rsx_edge_idx_table* table = new_table(64ull << 20);
    static u16 indices[300];
    static u8 bytes[600], other[600];
    static rsx_vertex_ref scratch[300];
    make_dense_list(indices, 300, 5, 250);
    store_list(bytes, indices, 300);
    memcpy(other, bytes, sizeof other);
    other[599] ^= 1;
    rsx_edge_idx_entry* e = rsx_edge_idx_build(table, 11, bytes, 300, FRAME, scratch);
    assert(e && e->serial == 0);
    assert(rsx_edge_idx_find(table, 11, bytes, 300, 41, FRAME) == e && table->compares == 1 && e->serial == 41);
    assert(rsx_edge_idx_find(table, 11, other, 300, 41, FRAME) == e && table->compares == 1 && table->serial_hits == 1);
    table->check_serials = 1;
    assert(rsx_edge_idx_find(table, 11, bytes, 300, 41, FRAME) == e && table->compares == 2 && table->serial_differs == 0);
    assert(!rsx_edge_idx_find(table, 11, other, 300, 41, FRAME) && table->serial_differs == 1);
    table->check_serials = 0;
    e = rsx_edge_idx_build(table, 11, bytes, 300, FRAME, scratch);
    assert(e && rsx_edge_idx_find(table, 11, bytes, 300, 0, FRAME) == e && e->serial == 0);
    assert(!rsx_edge_idx_find(table, 11, other, 300, 0, FRAME) && table->serial_hits == 1);
    e = rsx_edge_idx_build(table, 11, bytes, 300, FRAME, scratch);
    assert(e && rsx_edge_idx_find(table, 11, bytes, 300, 42, FRAME) == e);
    assert(!rsx_edge_idx_find(table, 11, other, 300, 43, FRAME) && table->serial_differs == 1);
    rsx_edge_idx_clear(table);
    free(table);
}

static void build_one(rsx_edge_idx_table* table, u64 hash, u32 frame)
{
    static u16 indices[100];
    static u8 bytes[200];
    static rsx_vertex_ref scratch[100];
    make_dense_list(indices, 100, 10, 90);
    store_list(bytes, indices, 100);
    assert(rsx_edge_idx_build(table, hash, bytes, 100, frame, scratch));
}

static void test_a_list_unused_for_the_idle_time_goes_back_to_the_heap_a_few_entries_a_frame(void)
{
    rsx_edge_idx_table* table = new_table(64ull << 20);
    const u32 lap = RSX_EDGE_IDX_SETS * RSX_EDGE_IDX_WAYS / RSX_EDGE_IDX_AGE_PER_FRAME;
    build_one(table, 1, FRAME);
    for (u32 frame = 1; frame <= lap; frame++) rsx_edge_idx_probe(table, 2, 100, frame);
    assert(table->aged == 0 && table->bytes_used == rsx_edge_idx_entry_bytes(100));
    u32 frame = FRAME + RSX_EDGE_IDX_IDLE_FRAMES + 1;
    for (u32 n = 0; n < lap; n++, frame++) {
        rsx_edge_idx_probe(table, 2, 100, frame);
        rsx_edge_idx_probe(table, 2, 100, frame);
    }
    assert(table->aged == 1 && table->bytes_used == 0 && table->pooled_bytes == 0);
    assert(table->age_cursor == 2u * lap * RSX_EDGE_IDX_AGE_PER_FRAME);
    rsx_edge_idx_clear(table);
    free(table);
}

static void test_a_sweep_that_finds_nothing_stops_after_one_lap_until_the_next_frame(void)
{
    rsx_edge_idx_table* table = new_table(rsx_edge_idx_entry_bytes(100));
    static u8 bytes[200];
    static rsx_vertex_ref scratch[100];
    build_one(table, 1, FRAME);
    for (unsigned n = 0; n < 100; n++) assert(!rsx_edge_idx_build(table, 2, bytes, 100, FRAME, scratch));
    assert(table->sweep_scanned == RSX_EDGE_IDX_SETS * RSX_EDGE_IDX_WAYS);
    assert(!rsx_edge_idx_build(table, 2, bytes, 100, FRAME + 1, scratch));
    assert(table->sweep_scanned == RSX_EDGE_IDX_SETS * RSX_EDGE_IDX_WAYS + RSX_EDGE_IDX_SWEEP_PER_BUILD);
    rsx_edge_idx_clear(table);
    free(table);
}

static void test_gpu_buffer_blocks_ever_taken_stay_inside_the_budget_and_a_freed_one_is_reused(void)
{
    g_created = g_released = 0;
    rsx_edge_idx_table* table = new_table(64ull << 20);
    static u16 indices[1000];
    static u8 bytes[2000];
    static rsx_vertex_ref scratch[1000];
    make_dense_list(indices, 1000, 5, 250);
    store_list(bytes, indices, 1000);
    assert(rsx_edge_idx_gpu_class_bytes(rsx_edge_idx_gpu_class_of(256)) == 256);
    assert(rsx_edge_idx_gpu_class_bytes(rsx_edge_idx_gpu_class_of(1200)) == 1280);
    assert(rsx_edge_idx_gpu_class_of(RSX_EDGE_IDX_MAX_INDICES * 4u) == RSX_EDGE_IDX_GPU_CLASSES - 1);
    table->ibuf_limit = 1280 * 2;
    rsx_edge_idx_entry* e[3];
    for (u32 n = 0; n < 3; n++) {
        e[n] = rsx_edge_idx_build(table, n + 1, bytes, 300, FRAME, scratch);
        assert(e[n]);
        const u32 handle = rsx_edge_idx_use(table, e[n], 1, create_buffer);
        assert((handle != 0) == (n < 2));
    }
    assert(table->ibuf_reserved == 2560 && table->ibuf_bytes == 2400);
    rsx_edge_idx_free_entry(table, e[0]);
    assert(rsx_edge_idx_use(table, e[2], 1, create_buffer) && table->ibuf_reserved == 2560);
    rsx_edge_idx_free_entry(table, e[1]);
    rsx_edge_idx_entry* other = rsx_edge_idx_build(table, 9, bytes, 200, FRAME, scratch);
    assert(other && !rsx_edge_idx_use(table, other, 1, create_buffer) && table->ibuf_reserved == 2560);
    rsx_edge_idx_clear(table);
    free(table);
}

int main(void)
{
    test_an_equal_serial_is_taken_without_reading_the_bytes_and_serial_0_always_compares();
    test_references_and_map_equal_the_direct_decoders_for_every_base_and_size();
    test_a_sparse_or_one_index_list_has_no_entry_and_is_counted();
    test_a_list_is_found_only_when_key_and_bytes_both_equal_and_a_key_that_finds_other_bytes_is_dropped();
    test_a_difference_in_any_byte_of_the_list_under_one_key_is_never_taken_for_the_stored_list();
    test_the_byte_budget_evicts_the_oldest_way_and_declines_what_cannot_fit();
    test_a_freed_block_is_reused_and_stale_lists_in_other_sets_make_room();
    test_a_gpu_buffer_is_made_at_the_second_use_once_and_released_with_the_entry();
    test_a_gpu_buffer_over_its_budget_is_not_made_and_a_failed_creation_is_not_retried();
    test_a_list_unused_for_the_idle_time_goes_back_to_the_heap_a_few_entries_a_frame();
    test_a_sweep_that_finds_nothing_stops_after_one_lap_until_the_next_frame();
    test_gpu_buffer_blocks_ever_taken_stay_inside_the_budget_and_a_freed_one_is_reused();
    printf("test_edge_idx_list: ALL PASS\n");
    return 0;
}
