/* Host test of the resident index-list store (spu_edge_idx.inc): publish and stamp, overlap queries across pages, revocation by a
 * later PUT, materialization order, the pin that keeps a slot's bytes still, refusals, and a concurrency stress (publishers,
 * revokers and readers at once; every pinned slot must hold one publication's bytes whole).
 *
 * Build (host), from the tree root; add -fsanitize=thread or -fsanitize=address,undefined for the sanitizer runs:
 *   cc -std=gnu17 -O1 -g -Wall -Wextra -pthread engine/runtime/spu/tests/test_edge_idx.c -o t
 * Run: ./t   (exit 0 when every check passed). */
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../spu_edge_idx.h"
#include "../spu_edge_record.inc"
#include "../spu_edge_idx_payload.inc"
#include "../spu_edge_idx.inc"

enum {
    GUEST_BASE_EA = 0x40000000u,
    GUEST_WINDOW_BYTES = 0x200000,
    LIST_BYTES = 0x1c50,
    SMALL_LIST_BYTES = 0xe0,
    BIGGEST_LIST_BYTES = SPU_EIDX_MAX_PUT_BYTES,
    PAGE_BYTES = 4096,
    NONCE_BYTES = 4,
    PUBLISHER_THREADS = 4,
    READER_THREADS = 2,
    LANES_PER_PUBLISHER = 6,
    LANE_STRIDE = 0x8000,
    PUBLICATIONS_PER_PUBLISHER = 20000,
    READS_PER_READER = 40000,
    REVOKES = 30000,
    LCG_MULTIPLIER = 1664525,
    LCG_INCREMENT = 1013904223,
    UNTOUCHED = 0xEE,
};
#define CHECK(condition) do { if (!(condition)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, #condition); } } while (0)
static int g_failed;
static uint8_t g_guest[GUEST_WINDOW_BYTES];

static void fill_publication(uint8_t* bytes, uint32_t size, uint32_t nonce)
{
    memcpy(bytes, &nonce, NONCE_BYTES);
    for (uint32_t i = NONCE_BYTES; i < size; i++) bytes[i] = (uint8_t)(nonce * 131u + i);
}
static int publication_is_whole(const uint8_t* bytes, uint32_t size)
{
    uint32_t nonce;
    memcpy(&nonce, bytes, NONCE_BYTES);
    for (uint32_t i = NONCE_BYTES; i < size; i++)
        if (bytes[i] != (uint8_t)(nonce * 131u + i)) return 0;
    return 1;
}

static uint32_t publish_list(uint32_t ea, uint32_t size, uint32_t nonce, int stamped, uint8_t stamp[SPU_EIDX_STAMP_BYTES])
{
    uint8_t list[SPU_EIDX_MAX_PUT_BYTES];
    fill_publication(list, size, nonce);
    return spu_eidx_publish(list, ea, size, size / 2u - 4u, stamped, stamp);
}

static void test_published_list_is_found_by_its_stamp_and_by_overlap(void)
{
    spu_eidx_configure(SPU_EIDX_ON, 0);
    uint8_t stamp[SPU_EIDX_STAMP_BYTES];
    const uint32_t ea = GUEST_BASE_EA + 0x1230;
    const uint32_t id = publish_list(ea, LIST_BYTES, 7, 1, stamp);
    CHECK(id != 0 && spu_eidx_any_live());
    CHECK(spu_eidx_is_stamp(stamp));
    spu_eidx_view view;
    CHECK(spu_eidx_stamp_view(stamp, ea, &view));
    CHECK(view.id == id && view.ea == ea && view.size == LIST_BYTES && view.stamped && publication_is_whole(view.bytes, LIST_BYTES));
    spu_eidx_release(&view);
    CHECK(!spu_eidx_stamp_view(stamp, ea + 16, &view));
    spu_eidx_view found[SPU_EIDX_MAX_VIEWS];
    CHECK(spu_eidx_overlaps(ea + 0x100, ea + 0x110, found, SPU_EIDX_MAX_VIEWS) == 1 && found[0].id == id);
    spu_eidx_release(&found[0]);
    CHECK(spu_eidx_overlaps(ea + LIST_BYTES, ea + LIST_BYTES + 16, found, SPU_EIDX_MAX_VIEWS) == 0);
    CHECK(spu_eidx_overlaps(ea - 16, ea, found, SPU_EIDX_MAX_VIEWS) == 0);
    spu_eidx_revoke(id);
    CHECK(!spu_eidx_any_live());
}

static void test_a_later_put_that_touches_any_byte_revokes_the_slot(void)
{
    spu_eidx_configure(SPU_EIDX_ON, 0);
    uint8_t stamp[SPU_EIDX_STAMP_BYTES];
    const uint32_t ea = GUEST_BASE_EA + 0x4000 + 0xf00;
    const uint32_t id = publish_list(ea, LIST_BYTES, 1, 1, stamp);
    spu_eidx_view view;
    spu_eidx_revoke_range(ea + LIST_BYTES, ea + LIST_BYTES + 64);
    CHECK(spu_eidx_stamp_view(stamp, ea, &view));
    spu_eidx_release(&view);
    spu_eidx_revoke_range(ea - 64, ea);
    CHECK(spu_eidx_stamp_view(stamp, ea, &view));
    spu_eidx_release(&view);
    spu_eidx_revoke_range(ea + LIST_BYTES - 1, ea + LIST_BYTES + 1);
    CHECK(!spu_eidx_stamp_view(stamp, ea, &view));
    CHECK(!spu_eidx_any_live());
    (void)id;
}

static void test_a_list_across_several_pages_is_revoked_from_its_last_page(void)
{
    spu_eidx_configure(SPU_EIDX_ON, 0);
    uint8_t stamp[SPU_EIDX_STAMP_BYTES];
    const uint32_t ea = GUEST_BASE_EA + 0x10000 + PAGE_BYTES - 16;
    publish_list(ea, BIGGEST_LIST_BYTES, 3, 1, stamp);
    spu_eidx_view found[SPU_EIDX_MAX_VIEWS];
    CHECK(spu_eidx_overlaps(ea + 5 * PAGE_BYTES, ea + 5 * PAGE_BYTES + 16, found, SPU_EIDX_MAX_VIEWS) == 1);
    spu_eidx_release(&found[0]);
    spu_eidx_revoke_range(ea + BIGGEST_LIST_BYTES - 16, ea + BIGGEST_LIST_BYTES);
    CHECK(!spu_eidx_any_live());
}

static void test_overlaps_come_back_ascending_and_are_each_pinned(void)
{
    spu_eidx_configure(SPU_EIDX_ON, 0);
    uint8_t stamp[SPU_EIDX_STAMP_BYTES];
    const uint32_t base = GUEST_BASE_EA + 0x20000;
    const uint32_t ids[3] = { publish_list(base + 0x2000, SMALL_LIST_BYTES, 1, 1, stamp), publish_list(base, SMALL_LIST_BYTES, 2, 1, stamp),
                              publish_list(base + 0x1000, SMALL_LIST_BYTES, 3, 1, stamp) };
    spu_eidx_view found[SPU_EIDX_MAX_VIEWS];
    CHECK(spu_eidx_overlaps(base, base + 0x3000, found, SPU_EIDX_MAX_VIEWS) == 3);
    CHECK(found[0].ea == base && found[1].ea == base + 0x1000 && found[2].ea == base + 0x2000);
    CHECK(spu_eidx_overlaps(base, base + 0x3000, found + 3, 1) == 1);
    for (int i = 0; i < 4; i++) spu_eidx_release(&found[i]);
    for (int i = 0; i < 3; i++) spu_eidx_revoke(ids[i]);
    CHECK(!spu_eidx_any_live());
}

static void test_materialize_writes_the_whole_list_and_forgets_the_slot(void)
{
    spu_eidx_configure(SPU_EIDX_ON, 0);
    uint8_t stamp[SPU_EIDX_STAMP_BYTES];
    const uint32_t ea = GUEST_BASE_EA + 0x400;
    uint8_t expected[LIST_BYTES];
    fill_publication(expected, LIST_BYTES, 99);
    publish_list(ea, LIST_BYTES, 99, 1, stamp);
    memset(g_guest, UNTOUCHED, sizeof g_guest);
    memcpy(g_guest + 0x400, stamp, sizeof stamp);
    CHECK(spu_eidx_materialize_range(ea, ea + 16, g_guest - GUEST_BASE_EA) == 1);
    CHECK(!memcmp(g_guest + 0x400, expected, LIST_BYTES));
    CHECK(g_guest[0x400 + LIST_BYTES] == UNTOUCHED && !spu_eidx_any_live());
    CHECK(spu_eidx_materialize_range(ea, ea + 16, g_guest - GUEST_BASE_EA) == 0);
}

static void test_a_check_mode_slot_is_found_but_not_stamped_and_never_materialized(void)
{
    spu_eidx_configure(SPU_EIDX_CHECK, 0);
    uint8_t stamp[SPU_EIDX_STAMP_BYTES] = { 0 };
    const uint32_t ea = GUEST_BASE_EA + 0x800;
    publish_list(ea, LIST_BYTES, 5, 0, stamp);
    spu_eidx_view view;
    CHECK(spu_eidx_overlaps(ea, ea + 16, &view, 1) == 1 && !view.stamped);
    spu_eidx_release(&view);
    memset(g_guest, UNTOUCHED, sizeof g_guest);
    CHECK(spu_eidx_materialize_range(ea, ea + LIST_BYTES, g_guest - GUEST_BASE_EA) == 0);
    CHECK(g_guest[0x800] == UNTOUCHED);
    spu_eidx_revoke_range(ea, ea + 16);
    CHECK(!spu_eidx_any_live());
    spu_eidx_configure(SPU_EIDX_ON, 0);
}

static void test_a_pinned_slot_is_not_taken_back_and_a_released_one_is(void)
{
    spu_eidx_configure(SPU_EIDX_ON, 0);
    uint8_t stamp[SPU_EIDX_STAMP_BYTES];
    uint32_t ids[BIGGEST_LIST_BYTES / 2048 * 4];
    unsigned published = 0;
    uint32_t id;
    while ((id = publish_list(GUEST_BASE_EA + 0x100000 + published * 0x8000u, BIGGEST_LIST_BYTES, published + 1, 1, stamp)) != 0 &&
           published < sizeof ids / sizeof ids[0])
        ids[published++] = id;
    CHECK(published == k_idx_default_slots[IDX_CLASSES - 1]);
    spu_eidx_view view;
    CHECK(spu_eidx_stamp_view(stamp, GUEST_BASE_EA + 0x100000 + (published - 1) * 0x8000u, &view));
    for (unsigned i = 0; i < published; i++) spu_eidx_revoke(ids[i]);
    CHECK(publication_is_whole(view.bytes, BIGGEST_LIST_BYTES));
    unsigned retaken = 0;
    while (publish_list(GUEST_BASE_EA + 0x180000 + retaken * 0x8000u, BIGGEST_LIST_BYTES, 1000 + retaken, 1, stamp) && retaken < 64) retaken++;
    CHECK(retaken == published - 1);
    CHECK(publication_is_whole(view.bytes, BIGGEST_LIST_BYTES));
    spu_eidx_release(&view);
    spu_eidx_revoke_range(GUEST_BASE_EA, GUEST_BASE_EA + GUEST_WINDOW_BYTES * 4);
    CHECK(publish_list(GUEST_BASE_EA, BIGGEST_LIST_BYTES, 1, 1, stamp) != 0);
    spu_eidx_revoke_range(GUEST_BASE_EA, GUEST_BASE_EA + 0x10000);
}

static void test_a_slot_that_was_revoked_and_reused_is_not_found_by_its_old_stamp(void)
{
    spu_eidx_configure(SPU_EIDX_ON, 0);
    uint8_t first_stamp[SPU_EIDX_STAMP_BYTES], second_stamp[SPU_EIDX_STAMP_BYTES];
    const uint32_t ea = GUEST_BASE_EA + 0x3000;
    publish_list(ea, SMALL_LIST_BYTES, 1, 1, first_stamp);
    spu_eidx_revoke_range(ea, ea + 16);
    publish_list(ea, SMALL_LIST_BYTES, 2, 1, second_stamp);
    spu_eidx_view view;
    CHECK(!spu_eidx_stamp_view(first_stamp, ea, &view));
    CHECK(spu_eidx_stamp_view(second_stamp, ea, &view));
    spu_eidx_release(&view);
    spu_eidx_revoke_range(ea, ea + 16);
}

static void test_lists_the_store_cannot_hold_are_refused_with_their_reason(void)
{
    spu_eidx_configure(SPU_EIDX_ON, 0);
    uint8_t stamp[SPU_EIDX_STAMP_BYTES];
    spu_eidx_stats before, after;
    spu_eidx_stats_sum(&before);
    uint8_t list[SPU_EIDX_MAX_PUT_BYTES + 16] = { 0 };
    CHECK(spu_eidx_publish(list, GUEST_BASE_EA, SPU_EIDX_MIN_PUT_BYTES - 16, 4, 1, stamp) == 0);
    CHECK(spu_eidx_publish(list, GUEST_BASE_EA, SPU_EIDX_MAX_PUT_BYTES + 16, 4, 1, stamp) == 0);
    CHECK(spu_eidx_publish(list, GUEST_BASE_EA, 0x1c8, 4, 1, stamp) == 0);
    CHECK(spu_eidx_publish(list, GUEST_BASE_EA + 8, 0x1c0, 4, 1, stamp) == 0);
    CHECK(spu_eidx_publish(list, GUEST_BASE_EA, 0x1c0, 0x1c0, 1, stamp) == 0);
    CHECK(spu_eidx_publish(list, 0xfffffff0u, 0x1c0, 4, 1, stamp) == 0);
    spu_eidx_stats_sum(&after);
    CHECK(after.refused_size - before.refused_size == 4 && after.refused_align - before.refused_align == 2);
    CHECK(!spu_eidx_any_live());
}

static void test_every_size_class_holds_a_list_up_to_its_limit(void)
{
    spu_eidx_configure(SPU_EIDX_ON, 0);
    uint8_t stamp[SPU_EIDX_STAMP_BYTES];
    uint32_t ids[IDX_CLASSES];
    for (int c = 0; c < IDX_CLASSES; c++) {
        const uint32_t size = (uint32_t)IDX_SMALLEST_CLASS_BYTES << c;
        ids[c] = publish_list(GUEST_BASE_EA + 0x60000 + (uint32_t)c * 0x10000, size, 11 + (uint32_t)c, 1, stamp);
        CHECK(ids[c] != 0 && ((ids[c] >> IDX_CLASS_SHIFT) & ((1u << IDX_CLASS_BITS) - 1u)) == (uint32_t)c);
    }
    for (int c = 0; c < IDX_CLASSES; c++) spu_eidx_revoke(ids[c]);
    CHECK(!spu_eidx_any_live());
}

enum {
    HASH_TEST_MIN_INDICES = 6,
    HASH_TEST_MAX_INDICES = 70,
    HASH_TEST_FIRST_TRIANGLES = 2,
    HASH_TEST_LAST_TRIANGLES = 26,
    HASH_TEST_INDEX_BYTES = 2,
    HASH_TEST_TRIANGLE_INDICES = 3,
    HASH_TEST_DISTINCT_LISTS = 3000,
    HASH_TEST_DISTINCT_COUNT = 300,
    PUT_ALIGNMENT = 16,
    BITS_PER_BYTE = 8,
};

static void fill_pseudo_random_list(uint8_t* bytes, uint32_t size, uint32_t seed)
{
    uint32_t state = seed * 2654435761u + 1u;
    for (uint32_t i = 0; i < size; i++) {
        state = state * LCG_MULTIPLIER + LCG_INCREMENT;
        bytes[i] = (uint8_t)(state >> 24);
    }
}

/* the hash the store gives a list of `index_count` 16-bit indices: published as a PUT of the list rounded up to the PUT alignment */
static uint64_t stored_hash_of_list(const uint8_t* list, uint32_t index_count)
{
    uint32_t size = (index_count * HASH_TEST_INDEX_BYTES + PUT_ALIGNMENT - 1u) & ~(uint32_t)(PUT_ALIGNMENT - 1u);
    if (size < SPU_EIDX_MIN_PUT_BYTES) size = SPU_EIDX_MIN_PUT_BYTES;
    uint8_t stamp[SPU_EIDX_STAMP_BYTES];
    const uint32_t ea = GUEST_BASE_EA + 0x90000;
    const uint32_t id = spu_eidx_publish(list, ea, size, index_count, 0, stamp);
    spu_eidx_view view;
    uint64_t hash = 0;
    CHECK(id != 0 && spu_eidx_overlaps(ea, ea + PUT_ALIGNMENT, &view, 1) == 1);
    if (id) {
        hash = view.hash;
        spu_eidx_release(&view);
        spu_eidx_revoke(id);
    }
    return hash;
}

static void test_a_change_in_any_bit_of_a_list_changes_its_hash_for_every_count_modulo_four(void)
{
    spu_eidx_configure(SPU_EIDX_ON, 0);
    uint8_t list[SPU_EIDX_MAX_PUT_BYTES];
    for (uint32_t count = HASH_TEST_MIN_INDICES; count <= HASH_TEST_MAX_INDICES; count++) {
        fill_pseudo_random_list(list, SPU_EIDX_MAX_PUT_BYTES, count);
        const uint64_t original = stored_hash_of_list(list, count);
        unsigned unchanged_bits = 0;
        for (uint32_t byte = 0; byte < count * HASH_TEST_INDEX_BYTES; byte++)
            for (int bit = 0; bit < BITS_PER_BYTE; bit++) {
                list[byte] ^= (uint8_t)(1u << bit);
                unchanged_bits += stored_hash_of_list(list, count) == original;
                list[byte] ^= (uint8_t)(1u << bit);
            }
        CHECK(unchanged_bits == 0);
        if (unchanged_bits) printf("  count %u (count mod 4 = %u): %u bit flips left the hash unchanged\n", count, count % 4u, unchanged_bits);
    }
}

static void test_a_list_that_differs_only_in_its_last_triangle_has_another_hash(void)
{
    spu_eidx_configure(SPU_EIDX_ON, 0);
    uint8_t list[SPU_EIDX_MAX_PUT_BYTES], other[SPU_EIDX_MAX_PUT_BYTES];
    unsigned same_hash = 0;
    for (uint32_t triangles = HASH_TEST_FIRST_TRIANGLES; triangles <= HASH_TEST_LAST_TRIANGLES; triangles++) {
        const uint32_t count = triangles * HASH_TEST_TRIANGLE_INDICES, last_triangle_at = (count - HASH_TEST_TRIANGLE_INDICES) * HASH_TEST_INDEX_BYTES;
        fill_pseudo_random_list(list, SPU_EIDX_MAX_PUT_BYTES, triangles);
        memcpy(other, list, sizeof other);
        for (uint32_t i = 0; i < HASH_TEST_TRIANGLE_INDICES * HASH_TEST_INDEX_BYTES; i++) other[last_triangle_at + i] = (uint8_t)~list[last_triangle_at + i];
        same_hash += stored_hash_of_list(list, count) == stored_hash_of_list(other, count);
    }
    CHECK(same_hash == 0);
}

static void test_bytes_past_the_count_and_a_longer_count_of_zero_indices_are_told_apart(void)
{
    spu_eidx_configure(SPU_EIDX_ON, 0);
    uint8_t list[SPU_EIDX_MAX_PUT_BYTES];
    for (uint32_t count = HASH_TEST_MIN_INDICES; count <= HASH_TEST_MAX_INDICES; count++) {
        fill_pseudo_random_list(list, SPU_EIDX_MAX_PUT_BYTES, count);
        const uint32_t prefix_bytes = count * HASH_TEST_INDEX_BYTES;
        memset(list + prefix_bytes, 0, SPU_EIDX_MAX_PUT_BYTES - prefix_bytes);
        const uint64_t zero_padded = stored_hash_of_list(list, count);
        list[prefix_bytes + 1] = 0x5A;
        CHECK(stored_hash_of_list(list, count) == zero_padded);
        list[prefix_bytes + 1] = 0;
        CHECK(stored_hash_of_list(list, count + 1u) != zero_padded);
    }
}

static void test_lists_of_one_count_that_differ_anywhere_have_distinct_hashes(void)
{
    spu_eidx_configure(SPU_EIDX_ON, 0);
    static uint64_t hashes[HASH_TEST_DISTINCT_LISTS];
    uint8_t list[SPU_EIDX_MAX_PUT_BYTES];
    for (uint32_t n = 0; n < HASH_TEST_DISTINCT_LISTS; n++) {
        fill_pseudo_random_list(list, SPU_EIDX_MAX_PUT_BYTES, 1000u + n);
        hashes[n] = stored_hash_of_list(list, HASH_TEST_DISTINCT_COUNT);
    }
    unsigned equal_pairs = 0;
    for (uint32_t a = 0; a < HASH_TEST_DISTINCT_LISTS; a++)
        for (uint32_t b = a + 1; b < HASH_TEST_DISTINCT_LISTS; b++) equal_pairs += hashes[a] == hashes[b];
    CHECK(equal_pairs == 0);
}

typedef struct { unsigned index; unsigned wrong; } worker;

static void* publisher_thread(void* arg)
{
    worker* w = arg;
    uint32_t seed = 0x1234u + w->index * 7919u;
    uint8_t stamp[SPU_EIDX_STAMP_BYTES];
    for (unsigned n = 0; n < PUBLICATIONS_PER_PUBLISHER; n++) {
        seed = seed * LCG_MULTIPLIER + LCG_INCREMENT;
        const unsigned lane = w->index * LANES_PER_PUBLISHER + (seed >> 16) % LANES_PER_PUBLISHER;
        const uint32_t size = ((seed >> 8) % (BIGGEST_LIST_BYTES / 16) + 6) * 16u;
        const uint32_t ea = GUEST_BASE_EA + 0x300000 + lane * LANE_STRIDE;
        spu_eidx_revoke_range(ea, ea + LANE_STRIDE);
        const uint32_t id = publish_list(ea, size < BIGGEST_LIST_BYTES ? size : BIGGEST_LIST_BYTES, seed, 1, stamp);
        if (id) {
            spu_eidx_view view;
            if (spu_eidx_stamp_view(stamp, ea, &view)) {
                if (!publication_is_whole(view.bytes, view.size)) w->wrong++;
                spu_eidx_release(&view);
            }
        }
    }
    return NULL;
}

static void* revoker_thread(void* arg)
{
    worker* w = arg;
    uint32_t seed = 0xbeefu;
    for (unsigned n = 0; n < REVOKES; n++) {
        seed = seed * LCG_MULTIPLIER + LCG_INCREMENT;
        const unsigned lane = (seed >> 16) % (PUBLISHER_THREADS * LANES_PER_PUBLISHER);
        const uint32_t ea = GUEST_BASE_EA + 0x300000 + lane * LANE_STRIDE + ((seed >> 4) & 0x3ff0u);
        spu_eidx_revoke_range(ea, ea + 16);
    }
    (void)w;
    return NULL;
}

static void* reader_thread(void* arg)
{
    worker* w = arg;
    uint32_t seed = 0xfaceu + w->index;
    for (unsigned n = 0; n < READS_PER_READER; n++) {
        seed = seed * LCG_MULTIPLIER + LCG_INCREMENT;
        const unsigned lane = (seed >> 16) % (PUBLISHER_THREADS * LANES_PER_PUBLISHER);
        const uint32_t ea = GUEST_BASE_EA + 0x300000 + lane * LANE_STRIDE;
        spu_eidx_view views[SPU_EIDX_MAX_VIEWS];
        const unsigned found = spu_eidx_overlaps(ea, ea + LANE_STRIDE, views, SPU_EIDX_MAX_VIEWS);
        for (unsigned i = 0; i < found; i++) {
            if (!publication_is_whole(views[i].bytes, views[i].size) || views[i].ea < ea || views[i].ea >= ea + LANE_STRIDE) w->wrong++;
            spu_eidx_release(&views[i]);
        }
    }
    return NULL;
}

static void test_concurrent_publishers_revokers_and_readers_never_see_a_torn_list(void)
{
    spu_eidx_configure(SPU_EIDX_ON, 0);
    pthread_t threads[PUBLISHER_THREADS + READER_THREADS + 1];
    worker workers[PUBLISHER_THREADS + READER_THREADS + 1] = { { 0 } };
    unsigned t = 0;
    for (unsigned i = 0; i < PUBLISHER_THREADS; i++, t++) { workers[t].index = i; pthread_create(&threads[t], NULL, publisher_thread, &workers[t]); }
    for (unsigned i = 0; i < READER_THREADS; i++, t++) { workers[t].index = i; pthread_create(&threads[t], NULL, reader_thread, &workers[t]); }
    pthread_create(&threads[t], NULL, revoker_thread, &workers[t]);
    t++;
    unsigned wrong = 0;
    for (unsigned i = 0; i < t; i++) { pthread_join(threads[i], NULL); wrong += workers[i].wrong; }
    CHECK(wrong == 0);
    spu_eidx_revoke_range(GUEST_BASE_EA, GUEST_BASE_EA + 0x1000000);
    CHECK(!spu_eidx_any_live());
    spu_eidx_stats stats;
    spu_eidx_stats_sum(&stats);
    CHECK(stats.published > 0 && stats.revoked > 0);
    printf("concurrent: published %llu, revoked %llu, no slot %llu, no page room %llu\n", stats.published, stats.revoked, stats.refused_no_slot,
           stats.refused_no_page);
}

/* PS3_EDGE_IDX_SHARE: one payload, many slots */
enum {
    SHARE_TRIANGLES = 200,
    SHARE_INDICES = 3 * SHARE_TRIANGLES,
    SHARE_LIST_BYTES = 48 * ((SHARE_TRIANGLES + 7) >> 3),
    SHARE_PUT_BYTES = 2 * ((SHARE_INDICES + 7) & ~7),
    SHARE_RESULT_BYTES = SHARE_LIST_BYTES + 64,
    SHARE_FLAG_BYTES = 80,
    SHARE_KEY_BYTES = 176,
    SHARE_CHURN = 2000,
    SHARE_PUBLISHERS = 2,
    SHARE_PUBLICATIONS = 6000,
    SHARE_EVICTIONS = 600,
    SHARE_READS = 20000,
    SHARE_STREAM_EA = 0x2000,
    CAP_LISTS = 930,
    CAP_FRAMES = 6,
    CAP_TRIANGLES = 2000,
    CAP_LIST_BYTES = 12000,
    CAP_RESULT_BYTES = 15360,
    CAP_EA_STRIDE = 0x4000,
};

typedef struct {
    uint8_t packed[SHARE_KEY_BYTES];
    uint8_t result[SHARE_RESULT_BYTES];
} share_stream;

static void make_stream(share_stream* stream, uint32_t seed)
{
    for (unsigned i = 0; i < SHARE_KEY_BYTES; i++) stream->packed[i] = (uint8_t)((seed + 1u) * 37u + i * 11u + (seed >> 8));
    stream->packed[4] = 0;
    stream->packed[5] = SHARE_FLAG_BYTES;
    memcpy(stream->packed + 100, &seed, sizeof seed);
    for (unsigned i = 0; i < SHARE_RESULT_BYTES; i++) stream->result[i] = (uint8_t)(seed * 131u + i);
}

static spu_eidx_payload* store_stream(const share_stream* stream)
{
    return spu_eidx_payload_store(SHARE_TRIANGLES, stream->packed, SHARE_KEY_BYTES, stream->result, SHARE_LIST_BYTES, SHARE_RESULT_BYTES, 32);
}

static unsigned long long share_count(spu_eidx_share_counter which)
{
    spu_eidx_share_stats stats;
    spu_eidx_share_stats_sum(&stats);
    return stats.value[which];
}

static void share_begin(void)
{
    spu_eidx_configure(SPU_EIDX_ON, 0);
    spu_egpu_record_configure(SPU_EGPU_RECORD_OFF, 0, 0, NULL);
    spu_eidx_share_configure(SPU_EIDX_ON);
    spu_eidx_share_clear();
    spu_eidx_revoke_range(GUEST_BASE_EA, GUEST_BASE_EA + 0x1000000);
}

static void test_a_shared_list_is_published_without_a_copy_and_outlives_the_table(void)
{
    share_begin();
    share_stream stream;
    make_stream(&stream, 1);
    spu_eidx_payload* const p = store_stream(&stream);
    CHECK(p && p->count == SHARE_INDICES);
    if (!p) return;
    const uint32_t ea = GUEST_BASE_EA + 0x2000;
    uint8_t stamp[SPU_EIDX_STAMP_BYTES];
    CHECK(spu_eidx_publish_shared(p, ea, p->list_bytes + 16, 1, stamp) == 0);
    const uint32_t id = spu_eidx_publish_shared(p, ea, SHARE_PUT_BYTES, 1, stamp);
    CHECK(id != 0);
    spu_eidx_view view;
    CHECK(spu_eidx_stamp_view(stamp, ea, &view));
    CHECK(view.serial == p->serial && view.count == SHARE_INDICES && view.size == SHARE_PUT_BYTES && view.bytes == p->bytes &&
          view.hash == p->hash);
    spu_eidx_payload_release(p);
    spu_eidx_share_clear();
    CHECK(spu_eidx_share_table_bytes() == 0 && spu_eidx_share_slot_only_bytes() > 0);
    CHECK(!memcmp(view.bytes, stream.result, SHARE_PUT_BYTES));
    spu_eidx_revoke(id);
    CHECK(!memcmp(view.bytes, stream.result, SHARE_PUT_BYTES));
    spu_eidx_release(&view);
    CHECK(!spu_eidx_any_live());
}

static void test_dead_slots_give_their_payloads_back_and_serials_are_never_reused(void)
{
    share_begin();
    uint64_t serial_before = 0;
    share_stream stream;
    for (uint32_t i = 0; i < SHARE_CHURN; i++) {
        make_stream(&stream, i % 3u);
        spu_eidx_share_clear();
        spu_eidx_payload* const p = store_stream(&stream);
        CHECK(p && p->serial > serial_before);
        if (!p) return;
        serial_before = p->serial;
        uint8_t stamp[SPU_EIDX_STAMP_BYTES];
        const uint32_t id = spu_eidx_publish_shared(p, GUEST_BASE_EA + 0x3000, SHARE_PUT_BYTES, 1, stamp);
        CHECK(id != 0);
        spu_eidx_view view;
        CHECK(spu_eidx_stamp_view(stamp, GUEST_BASE_EA + 0x3000, &view) && !memcmp(view.bytes, stream.result, SHARE_PUT_BYTES));
        spu_eidx_release(&view);
        spu_eidx_payload_release(p);
        spu_eidx_revoke(id);
    }
    spu_eidx_share_clear();
    CHECK(spu_eidx_share_table_bytes() == 0);
    CHECK(spu_eidx_share_slot_only_bytes() <= 520ull * (sizeof(spu_eidx_payload) + SHARE_RESULT_BYTES + SHARE_KEY_BYTES));
    CHECK(share_count(SPU_EIS_C_FREED_WITH_REFERENCES) == 0);
}

/* a scene cut with every frame: each list is new, the last frame's lists are overwritten one by one and their slots die */
static void test_new_lists_every_frame_never_put_more_than_the_cap_on_the_heap(void)
{
    share_begin();
    static uint8_t result[CAP_RESULT_BYTES];
    share_stream stream;
    for (uint32_t frame = 0; frame < CAP_FRAMES; frame++) {
        unsigned over = 0, shared = 0;
        for (uint32_t i = 0; i < CAP_LISTS; i++) {
            make_stream(&stream, 1000u + frame * CAP_LISTS + i);
            spu_eidx_payload* const p = spu_eidx_payload_store(CAP_TRIANGLES, stream.packed, SHARE_KEY_BYTES, result, CAP_LIST_BYTES,
                                                               CAP_RESULT_BYTES, 32);
            over += spu_eidx_share_heap_bytes() > EIS_CAP_BYTES;
            if (!p) continue;
            const uint32_t ea = GUEST_BASE_EA + i * CAP_EA_STRIDE;
            uint8_t stamp[SPU_EIDX_STAMP_BYTES];
            spu_eidx_revoke_range(ea, ea + CAP_LIST_BYTES);
            shared += spu_eidx_publish_shared(p, ea, CAP_LIST_BYTES, 1, stamp) != 0;
            spu_eidx_payload_release(p);
        }
        CHECK(over == 0);
        CHECK(shared > CAP_LISTS / 4);
    }
    spu_eidx_revoke_range(GUEST_BASE_EA, GUEST_BASE_EA + CAP_LISTS * CAP_EA_STRIDE);
    spu_eidx_share_clear();
    CHECK(share_count(SPU_EIS_C_FREED_WITH_REFERENCES) == 0);
}

static uint8_t g_share_guest[0x8000];
static uint64_t g_share_version = 1;
static int share_arm(uint32_t ea, uint32_t bytes, uint64_t* stamp) { (void)ea; (void)bytes; *stamp += g_share_version; return 1; }
static const uint8_t* share_guest(uint32_t ea, uint32_t bytes) { (void)bytes; return g_share_guest + ea; }
static void share_distrust(uint32_t ea, uint32_t bytes) { (void)ea; (void)bytes; }
static const spu_egpu_record_tracker k_share_tracker = { share_arm, share_arm, share_guest, share_distrust };

static void test_the_index_stream_is_proved_by_its_stamp_and_a_changed_stream_is_not(void)
{
    share_begin();
    spu_egpu_record_configure(SPU_EGPU_RECORD_ON, 1u << 30, 64, &k_share_tracker);
    share_stream stream;
    make_stream(&stream, 7);
    memcpy(g_share_guest + SHARE_STREAM_EA, stream.packed, SHARE_KEY_BYTES);
    static uint8_t live[SHARE_KEY_BYTES];
    memcpy(live, stream.packed, SHARE_KEY_BYTES);
    spu_egpu_record_source source = { .index = { SHARE_STREAM_EA, SHARE_KEY_BYTES }, .index_live = live, .valid = 1 };
    spu_eidx_payload* const stored = store_stream(&stream);
    CHECK(stored != NULL);
    for (unsigned use = 0; use < 2; use++) {
        spu_egpu_record_set_source(&source);
        const unsigned long long proved = share_count(SPU_EIS_C_HITS_PROVED), compared = share_count(SPU_EIS_C_HITS_COMPARED);
        spu_eidx_payload* const found = spu_eidx_payload_find(SHARE_TRIANGLES, live, SHARE_KEY_BYTES);
        CHECK(found == stored);
        CHECK(share_count(SPU_EIS_C_HITS_PROVED) - proved == (use ? 1u : 0u));
        CHECK(share_count(SPU_EIS_C_HITS_COMPARED) - compared == (use ? 0u : 1u));
        if (found) spu_eidx_payload_release(found);
    }
    live[50] ^= 1;
    g_share_guest[SHARE_STREAM_EA + 50] ^= 1;
    g_share_version++;
    spu_egpu_record_set_source(&source);
    CHECK(spu_eidx_payload_find(SHARE_TRIANGLES, live, SHARE_KEY_BYTES) == NULL);
    if (stored) spu_eidx_payload_release(stored);
    spu_egpu_record_configure(SPU_EGPU_RECORD_OFF, 0, 0, NULL);
    spu_egpu_record_set_source(NULL);
}

typedef struct { const share_stream* stream; unsigned index, wrong; } share_worker;

static void* share_publisher_thread(void* arg)
{
    share_worker* const w = arg;
    uint8_t stamp[SPU_EIDX_STAMP_BYTES];
    for (unsigned n = 0; n < SHARE_PUBLICATIONS; n++) {
        spu_eidx_payload* p = spu_eidx_payload_find(SHARE_TRIANGLES, w->stream->packed, SHARE_KEY_BYTES);
        if (!p) p = store_stream(w->stream);
        if (!p) continue;
        const uint32_t ea = GUEST_BASE_EA + 0x10000 + (w->index * 4u + n % 4u) * 0x1000u;
        spu_eidx_revoke_range(ea, ea + SHARE_PUT_BYTES);
        const uint32_t id = spu_eidx_publish_shared(p, ea, SHARE_PUT_BYTES, 1, stamp);
        if (id) {
            spu_eidx_view view;
            if (spu_eidx_stamp_view(stamp, ea, &view)) {
                if (memcmp(view.bytes, w->stream->result, SHARE_PUT_BYTES)) w->wrong++;
                spu_eidx_release(&view);
            }
        }
        spu_eidx_payload_release(p);
    }
    return NULL;
}

static void* share_evictor_thread(void* arg)
{
    (void)arg;
    for (unsigned n = 0; n < SHARE_EVICTIONS; n++) {
        spu_eidx_share_clear();
        sched_yield();
    }
    return NULL;
}

static void* share_reader_thread(void* arg)
{
    share_worker* const w = arg;
    for (unsigned n = 0; n < SHARE_READS; n++) {
        const uint32_t ea = GUEST_BASE_EA + 0x10000 + (n % (SHARE_PUBLISHERS * 4u)) * 0x1000u;
        spu_eidx_view views[SPU_EIDX_MAX_VIEWS];
        const unsigned found = spu_eidx_overlaps(ea, ea + SHARE_PUT_BYTES, views, SPU_EIDX_MAX_VIEWS);
        for (unsigned i = 0; i < found; i++) {
            if (memcmp(views[i].bytes, w->stream->result, SHARE_PUT_BYTES)) w->wrong++;
            spu_eidx_release(&views[i]);
        }
    }
    return NULL;
}

static void test_publishers_of_one_payload_an_evictor_and_a_reader_agree(void)
{
    share_begin();
    static share_stream stream;
    make_stream(&stream, 3);
    pthread_t threads[SHARE_PUBLISHERS + 2];
    share_worker workers[SHARE_PUBLISHERS + 2];
    for (unsigned i = 0; i < SHARE_PUBLISHERS + 2; i++) workers[i] = (share_worker){ &stream, i, 0 };
    for (unsigned i = 0; i < SHARE_PUBLISHERS; i++) pthread_create(&threads[i], NULL, share_publisher_thread, &workers[i]);
    pthread_create(&threads[SHARE_PUBLISHERS], NULL, share_evictor_thread, NULL);
    pthread_create(&threads[SHARE_PUBLISHERS + 1], NULL, share_reader_thread, &workers[SHARE_PUBLISHERS + 1]);
    unsigned wrong = 0;
    for (unsigned i = 0; i < SHARE_PUBLISHERS + 2; i++) {
        pthread_join(threads[i], NULL);
        wrong += workers[i].wrong;
    }
    CHECK(wrong == 0);
    spu_eidx_revoke_range(GUEST_BASE_EA, GUEST_BASE_EA + 0x1000000);
    spu_eidx_share_clear();
    CHECK(share_count(SPU_EIS_C_FREED_WITH_REFERENCES) == 0);
}

int main(void)
{
    test_new_lists_every_frame_never_put_more_than_the_cap_on_the_heap();
    test_a_shared_list_is_published_without_a_copy_and_outlives_the_table();
    test_dead_slots_give_their_payloads_back_and_serials_are_never_reused();
    test_the_index_stream_is_proved_by_its_stamp_and_a_changed_stream_is_not();
    test_publishers_of_one_payload_an_evictor_and_a_reader_agree();
    test_published_list_is_found_by_its_stamp_and_by_overlap();
    test_a_later_put_that_touches_any_byte_revokes_the_slot();
    test_a_list_across_several_pages_is_revoked_from_its_last_page();
    test_overlaps_come_back_ascending_and_are_each_pinned();
    test_materialize_writes_the_whole_list_and_forgets_the_slot();
    test_a_check_mode_slot_is_found_but_not_stamped_and_never_materialized();
    test_a_pinned_slot_is_not_taken_back_and_a_released_one_is();
    test_a_slot_that_was_revoked_and_reused_is_not_found_by_its_old_stamp();
    test_lists_the_store_cannot_hold_are_refused_with_their_reason();
    test_every_size_class_holds_a_list_up_to_its_limit();
    test_a_change_in_any_bit_of_a_list_changes_its_hash_for_every_count_modulo_four();
    test_a_list_that_differs_only_in_its_last_triangle_has_another_hash();
    test_bytes_past_the_count_and_a_longer_count_of_zero_indices_are_told_apart();
    test_lists_of_one_count_that_differ_anywhere_have_distinct_hashes();
    test_concurrent_publishers_revokers_and_readers_never_see_a_torn_list();
    if (g_failed) { printf("%d check(s) FAILED\n", g_failed); return 1; }
    printf("test_edge_idx: ALL PASS\n");
    return 0;
}
