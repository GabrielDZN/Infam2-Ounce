/* PS3_EDGE_IDX_GPU, the SPU side (natives/spu/edge223_idx.h) through the real copy of engine/runtime/spu/spu_dma.h: a decoded list and its
 * PUT are stored in a slot, the PUT carries a stamp and leaves the rest of the list out of guest memory, the LS quad is put back, a
 * later PUT over the range revokes the slot, a PUT of anything else is left alone, and a job replay stores, compares and forgets.
 *
 * Build (host), from the tree root:
 *   cc -std=gnu11 -O1 -Wall -Wextra -D_GNU_SOURCE -I natives/spu -I engine/runtime/spu -I engine/include \
 *      switch/tests/test_edge_idx_hook.c engine/runtime/spu/spu_edge_gpu.c -o t -lpthread
 * Run: ./t   (exit 0 when every check passed). The warnings are those of spu_dma.h. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint8_t* vm_base;
uint8_t g_vm_page_bitmap[65536 / 8];
uint32_t g_barrier_sync_watch;
uint32_t g_spu_put_rsx_lo, g_spu_put_rsx_hi;
int g_spu_put_rsx_exact;
int (*g_spu_put_rsx_hook)(uint32_t ea, uint32_t size);
volatile int g_spu_jobrec_mode;

#include "spu_dma.h"
#include "edge223_idx.h"

enum {
    LS_BYTES = 0x40000, GUEST_BYTES = 0x8000, UNTOUCHED = 0xEE, GUEST_EA = 0x40001000u, LIST_LSA = 0x1c0c0, RING_BYTES = 1 << 20,
    TRIANGLES = 1206,
};
#define CHECK(condition) do { if (!(condition)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, #condition); } } while (0)

static uint8_t g_ls[LS_BYTES];
static uint8_t g_guest[GUEST_BYTES];
static uint8_t g_ring[RING_BYTES];
static int g_failed;
static unsigned g_next_hook_calls;

static unsigned long long counter(int which)
{
    unsigned long long total = 0;
    for (unsigned block = 0; block < EIX_COUNTER_BLOCKS; block++) total += g_eix_counters[block][which];
    return total;
}
static int next_hook(const void* source, uint32_t ea, uint32_t size, spu_put_skip* skip)
{
    (void)source; (void)ea; (void)size; (void)skip;
    g_next_hook_calls++;
    return 0;
}

static void reset_state(int mode, int jobrec_mode)
{
    for (unsigned i = 0; i < LS_BYTES; i++) g_ls[i] = (uint8_t)(i * 7 % 251 + 1);
    memset(g_guest, UNTOUCHED, sizeof g_guest);
    spu_eidx_revoke_range(GUEST_EA - 0x1000, GUEST_EA + GUEST_BYTES);
    spu_eidx_configure(mode, 0);
    g_eix_mode = spu_eidx_mode();
    g_spu_jobrec_mode = jobrec_mode;
    memset(g_eix_counters, 0, sizeof g_eix_counters);
    memset(&t_eix_note, 0, sizeof t_eix_note);
    memset(&t_eix_window, 0, sizeof t_eix_window);
    memset(&t_eix_quad, 0, sizeof t_eix_quad);
    g_eix_next_skip = next_hook;
    g_spu_put_skip_hook = eix_put_skip;
    g_next_hook_calls = 0;
    if (!spu_egpu_ready()) {
        setenv("PS3RECOMP_EDGE_GPUSKIN", "1", 1);
        spu_egpu_set_ring(g_ring, RING_BYTES);
    }
    assert(spu_egpu_ready());
}

static uint32_t put_bytes_of(uint32_t triangles) { return eix_put_bytes(triangles * EIX_INDICES_PER_TRIANGLE); }

/* the decoder's end and the job's PUT of the list: the hook first, then the copy the MFC does */
static void decode_and_put(uint32_t lsa, uint32_t triangles, uint32_t put_size, uint32_t ea, int eligible)
{
    eix_note_decoded(g_ls, lsa, triangles);
    eix_put(g_ls, lsa, ea, put_size, eligible);
    spu_put_copy(ea, g_guest + (ea - GUEST_EA), g_ls + lsa, put_size);
}

static void test_a_stamped_list_put_leaves_everything_after_the_stamp_out_of_guest_memory(void)
{
    reset_state(SPU_EIDX_ON, 0);
    const uint32_t size = put_bytes_of(TRIANGLES);
    uint8_t original[0x2000];
    memcpy(original, g_ls + LIST_LSA, size);
    decode_and_put(LIST_LSA, TRIANGLES, size, GUEST_EA, 1);
    CHECK(spu_eidx_is_stamp(g_guest));
    CHECK(g_guest[SPU_EIDX_STAMP_BYTES] == UNTOUCHED && g_guest[size - 1] == UNTOUCHED);
    spu_eidx_view view;
    CHECK(spu_eidx_stamp_view(g_guest, GUEST_EA, &view));
    CHECK(view.size == size && view.count == TRIANGLES * EIX_INDICES_PER_TRIANGLE && !memcmp(view.bytes, original, size));
    spu_eidx_release(&view);
    CHECK(counter(EIX_C_STAMPED) == 1 && counter(EIX_C_WINDOW_USED) == 1);
}

static void test_materializing_a_stamped_list_gives_guest_memory_the_bytes_the_put_would_have_written(void)
{
    reset_state(SPU_EIDX_ON, 0);
    const uint32_t size = put_bytes_of(TRIANGLES);
    uint8_t original[0x2000];
    memcpy(original, g_ls + LIST_LSA, size);
    decode_and_put(LIST_LSA, TRIANGLES, size, GUEST_EA, 1);
    CHECK(spu_eidx_materialize_range(GUEST_EA, GUEST_EA + 16, g_guest - GUEST_EA) == 1);
    CHECK(!memcmp(g_guest, original, size));
    CHECK(!spu_eidx_any_live());
}

static void test_the_ls_quad_comes_back_at_the_next_put_and_only_if_the_stamp_is_still_there(void)
{
    reset_state(SPU_EIDX_ON, 0);
    const uint32_t size = put_bytes_of(TRIANGLES);
    uint8_t original_head[SPU_EIDX_STAMP_BYTES];
    memcpy(original_head, g_ls + LIST_LSA, sizeof original_head);
    eix_note_decoded(g_ls, LIST_LSA, TRIANGLES);
    eix_put(g_ls, LIST_LSA, GUEST_EA, size, 1);
    CHECK(memcmp(g_ls + LIST_LSA, original_head, sizeof original_head) != 0);
    eix_put(g_ls, 0x100, GUEST_EA + 0x4000, 0x20, 1);
    CHECK(!memcmp(g_ls + LIST_LSA, original_head, sizeof original_head));
    CHECK(counter(EIX_C_LS_RESTORED) == 1 && counter(EIX_C_LS_CHANGED) == 0);

    reset_state(SPU_EIDX_ON, 0);
    eix_note_decoded(g_ls, LIST_LSA, TRIANGLES);
    eix_put(g_ls, LIST_LSA, GUEST_EA, size, 1);
    g_ls[LIST_LSA + 3] ^= 0x55;
    const uint8_t changed = g_ls[LIST_LSA + 3];
    eix_put(g_ls, 0x100, GUEST_EA + 0x4000, 0x20, 1);
    CHECK(g_ls[LIST_LSA + 3] == changed);
    CHECK(counter(EIX_C_LS_CHANGED) == 1);
}

static void test_check_mode_copies_the_whole_list_and_stores_a_slot_that_is_not_stamped(void)
{
    reset_state(SPU_EIDX_CHECK, 0);
    const uint32_t size = put_bytes_of(TRIANGLES);
    uint8_t original[0x2000];
    memcpy(original, g_ls + LIST_LSA, size);
    decode_and_put(LIST_LSA, TRIANGLES, size, GUEST_EA, 1);
    CHECK(!memcmp(g_guest, original, size));
    spu_eidx_view view;
    CHECK(spu_eidx_overlaps(GUEST_EA, GUEST_EA + size, &view, 1) == 1 && !view.stamped && !memcmp(view.bytes, original, size));
    spu_eidx_release(&view);
    CHECK(counter(EIX_C_CHECK_STORED) == 1 && counter(EIX_C_STAMPED) == 0);
}

static void test_a_later_put_over_the_range_revokes_the_slot_and_guest_memory_holds_that_puts_bytes(void)
{
    reset_state(SPU_EIDX_ON, 0);
    const uint32_t size = put_bytes_of(TRIANGLES);
    decode_and_put(LIST_LSA, TRIANGLES, size, GUEST_EA, 1);
    uint8_t stamp[SPU_EIDX_STAMP_BYTES];
    memcpy(stamp, g_guest, sizeof stamp);
    eix_put(g_ls, 0x100, GUEST_EA + 0x40, 0x20, 0);
    spu_put_copy(GUEST_EA + 0x40, g_guest + 0x40, g_ls + 0x100, 0x20);
    CHECK(!spu_eidx_any_live());
    spu_eidx_view view;
    CHECK(!spu_eidx_stamp_view(stamp, GUEST_EA, &view));
}

static void test_a_put_that_is_not_the_list_leaves_the_note_and_the_store_alone(void)
{
    reset_state(SPU_EIDX_ON, 0);
    const uint32_t size = put_bytes_of(TRIANGLES);
    eix_note_decoded(g_ls, LIST_LSA, TRIANGLES);
    eix_put(g_ls, LIST_LSA + 0x10, GUEST_EA, size, 1);
    CHECK(!spu_eidx_any_live() && counter(EIX_C_PUT_OTHER) == 1);
    eix_note_decoded(g_ls, LIST_LSA, TRIANGLES);
    eix_put(g_ls, LIST_LSA, GUEST_EA, size + 16, 1);
    CHECK(!spu_eidx_any_live() && counter(EIX_C_PUT_OTHER) == 2);
    eix_put(g_ls, LIST_LSA, GUEST_EA, size, 1);
    CHECK(!spu_eidx_any_live() && counter(EIX_C_PUT_MATCHED) == 0);
}

static void test_a_list_the_cull_shortened_is_stored_as_the_put_carries_it(void)
{
    reset_state(SPU_EIDX_ON, 0);
    const uint32_t shortened = (put_bytes_of(TRIANGLES) / 2) & ~(uint32_t)15;
    uint8_t original[0x2000];
    memcpy(original, g_ls + LIST_LSA, shortened);
    decode_and_put(LIST_LSA, TRIANGLES, shortened, GUEST_EA, 1);
    spu_eidx_view view;
    CHECK(spu_eidx_stamp_view(g_guest, GUEST_EA, &view));
    CHECK(view.size == shortened && !memcmp(view.bytes, original, shortened) && view.count * 2u <= shortened);
    spu_eidx_release(&view);
}

static void test_a_segment_the_gpu_does_not_skin_is_not_stamped_and_a_recording_job_is_not_stored(void)
{
    reset_state(SPU_EIDX_ON, 0);
    const uint32_t size = put_bytes_of(TRIANGLES);
    uint8_t original[0x2000];
    memcpy(original, g_ls + LIST_LSA, size);
    decode_and_put(LIST_LSA, TRIANGLES, size, GUEST_EA, 0);
    CHECK(!spu_eidx_any_live() && !memcmp(g_guest, original, size) && counter(EIX_C_NOT_ELIGIBLE) == 1);

    reset_state(SPU_EIDX_ON, SPU_JOBREC_RECORD);
    decode_and_put(LIST_LSA, TRIANGLES, size, GUEST_EA, 1);
    CHECK(!spu_eidx_any_live() && !memcmp(g_guest, original, size));
}

static void test_a_replayed_put_stores_compares_and_forgets_without_touching_the_ls(void)
{
    reset_state(SPU_EIDX_ON, SPU_JOBREC_REPLAY);
    const uint32_t size = put_bytes_of(TRIANGLES);
    uint8_t original[0x2000];
    memcpy(original, g_ls + LIST_LSA, size);
    eix_note_decoded(g_ls, LIST_LSA, TRIANGLES);
    eix_put(g_ls, LIST_LSA, GUEST_EA, size, 0);
    CHECK(!memcmp(g_ls + LIST_LSA, original, size));
    CHECK(counter(EIX_C_RT_OK) == 1 && counter(EIX_C_RT_BAD) == 0 && counter(EIX_C_STAMPED) == 0);
    CHECK(!spu_eidx_any_live() && t_eix_window.armed == 0);
}

static void test_a_window_nobody_copied_is_dropped_and_its_slot_stays_for_the_next_put_over_its_range(void)
{
    reset_state(SPU_EIDX_ON, 0);
    const uint32_t size = put_bytes_of(TRIANGLES);
    eix_note_decoded(g_ls, LIST_LSA, TRIANGLES);
    eix_put(g_ls, LIST_LSA, GUEST_EA, size, 1);
    CHECK(spu_eidx_any_live() && t_eix_window.armed);
    eix_put(g_ls, 0x100, GUEST_EA + 0x6000, 0x20, 1);
    CHECK(spu_eidx_any_live() && !t_eix_window.armed && counter(EIX_C_WINDOW_DROPPED) == 1);
    eix_put(g_ls, 0x100, GUEST_EA + 0x40, 0x20, 1);
    CHECK(!spu_eidx_any_live());
}

static void test_the_window_belongs_to_its_put_only_and_other_copies_go_to_the_previous_hook(void)
{
    reset_state(SPU_EIDX_ON, 0);
    const uint32_t size = put_bytes_of(TRIANGLES);
    eix_note_decoded(g_ls, LIST_LSA, TRIANGLES);
    eix_put(g_ls, LIST_LSA, GUEST_EA, size, 1);
    spu_put_skip skip;
    CHECK(!eix_put_skip(g_ls + LIST_LSA, GUEST_EA + 16, size, &skip) && g_next_hook_calls == 1);
    CHECK(!eix_put_skip(g_ls + LIST_LSA, GUEST_EA, size - 16, &skip) && g_next_hook_calls == 2);
    CHECK(eix_put_skip(g_ls + LIST_LSA, GUEST_EA, size, &skip) && skip.skip_from == SPU_EIDX_STAMP_BYTES && skip.skip_to == size);
    CHECK(!eix_put_skip(g_ls + LIST_LSA, GUEST_EA, size, &skip) && g_next_hook_calls == 3);
}

static void test_a_host_write_into_the_range_revokes_the_slot(void)
{
    reset_state(SPU_EIDX_ON, 0);
    const uint32_t size = put_bytes_of(TRIANGLES);
    decode_and_put(LIST_LSA, TRIANGLES, size, GUEST_EA, 1);
    eix_host_write(GUEST_EA + size, 64);
    CHECK(spu_eidx_any_live());
    eix_host_write(GUEST_EA + size - 4, 8);
    CHECK(!spu_eidx_any_live() && counter(EIX_C_HOST_WRITES) == 2);
}

static void test_a_list_too_small_to_be_worth_a_slot_is_copied_as_ever(void)
{
    reset_state(SPU_EIDX_ON, 0);
    const uint32_t size = put_bytes_of(1);
    uint8_t original[0x100];
    memcpy(original, g_ls + LIST_LSA, size);
    decode_and_put(LIST_LSA, 1, size, GUEST_EA, 1);
    CHECK(!spu_eidx_any_live() && !memcmp(g_guest, original, size) && counter(EIX_C_NOT_STORED) == 1);
}

static void test_off_mode_does_nothing_at_all(void)
{
    reset_state(SPU_EIDX_OFF, 0);
    const uint32_t size = put_bytes_of(TRIANGLES);
    uint8_t original[0x2000];
    memcpy(original, g_ls + LIST_LSA, size);
    decode_and_put(LIST_LSA, TRIANGLES, size, GUEST_EA, 1);
    CHECK(!spu_eidx_any_live() && !memcmp(g_guest, original, size) && counter(EIX_C_NOTED) == 0);
}

/* PS3_EDGE_IDX_SHARE: a segment whose list comes from a payload (edge223_idx_share.h) */
enum {
    SHARE_B = 0x20000, SHARE_S = 0x38000, SHARE_SP = 0x3F000, SHARE_TRIANGLES = 256, SHARE_VERTICES = 64, SHARE_FLAG_BYTES = 96,
    SHARE_VALUE_BITS = 4, SHARE_FLAGS_SET = 32, SHARE_LIST_BYTES = 48 * (SHARE_TRIANGLES / 8),
    SHARE_PACKED_BYTES = 184,
    SHARE_NEXT_JOB_BYTES = 1024, SHARE_NEXT_JOB_EA_OFFSET = 0x4000,
};

static IdxShape share_segment(uint32_t seed)
{
    uint8_t* const stream = g_ls + SHARE_B;
    for (unsigned i = 0; i < SHARE_PACKED_BYTES; i++) stream[i] = (uint8_t)(seed * 37u + i * 11u);
    const uint8_t header[8] = { 0, SHARE_VERTICES, 0, 0, 0, SHARE_FLAG_BYTES, SHARE_VALUE_BITS, 0 };
    memcpy(stream, header, sizeof header);
    memset(stream + sizeof header, 0, SHARE_FLAG_BYTES);
    memset(stream + sizeof header, 0xFF, SHARE_FLAGS_SET / 8);
    IdxShape shape = { .T = SHARE_TRIANGLES, .N0 = SHARE_VERTICES, .bias = 0, .L = SHARE_FLAG_BYTES, .c = SHARE_VALUE_BITS };
    CHECK(idx_shape_guards(&shape, SHARE_S, SHARE_B, SHARE_SP) == IDX_SHAPE_OK);
    CHECK(idx_shape_flag_guards(&shape, SHARE_B, SHARE_FLAGS_SET) == IDX_SHAPE_OK);
    CHECK(shape.END == SHARE_B + SHARE_LIST_BYTES);
    return shape;
}

/* what the decoder leaves at SHARE_B for this seed: the list, then its scratch */
static uint8_t decoded_byte(uint32_t seed, uint32_t at) { return (uint8_t)(seed * 91u + at * 5u + (at >> 8)); }

static void write_decoded(uint32_t seed, uint32_t bytes)
{
    for (uint32_t i = 0; i < bytes; i++) g_ls[SHARE_B + i] = decoded_byte(seed, i);
}

static int holds_decoded(const uint8_t* bytes, uint32_t seed, uint32_t from, uint32_t to)
{
    for (uint32_t i = from; i < to; i++)
        if (bytes[i - from] != decoded_byte(seed, i)) return 0;
    return 1;
}

static void share_start(int jobrec_mode)
{
    eis_drop();
    reset_state(SPU_EIDX_ON, jobrec_mode);
    spu_eidx_share_configure(SPU_EIDX_ON);
    spu_eidx_share_clear();
    g_eis_mode = SPU_EIDX_ON;
}

/* a first segment decodes the seed's stream and leaves a payload; the next one takes the list from it */
static IdxShape share_hit(uint32_t seed, uint32_t* stop)
{
    const IdxShape learned = share_segment(seed);
    eis_capture_packed(g_ls, &learned, SHARE_B, SHARE_FLAGS_SET);
    *stop = learned.CODES + 16 * learned.q3;
    write_decoded(seed, *stop - SHARE_B);
    eis_decoded(g_ls, &learned, SHARE_B, 1);
    CHECK(t_eis.p != NULL);
    eis_drop();
    memset(g_ls + SHARE_B, 0, *stop - SHARE_B);
    const IdxShape shape = share_segment(seed);
    CHECK(eis_try(g_ls, &shape, SHARE_S, SHARE_B) == 1);
    CHECK(t_eis.p != NULL && t_eis.list_absent);
    return shape;
}

static void test_a_shared_hit_writes_the_cursor_and_the_scratch_but_not_the_list(void)
{
    share_start(0);
    uint32_t stop;
    const IdxShape shape = share_hit(1, &stop);
    const uint8_t cursor[4] = { (uint8_t)(shape.END >> 24), (uint8_t)(shape.END >> 16), (uint8_t)(shape.END >> 8), (uint8_t)shape.END };
    CHECK(!memcmp(g_ls + SHARE_S + 0x58, cursor, sizeof cursor));
    CHECK(holds_decoded(g_ls + shape.END, 1, SHARE_LIST_BYTES, stop - SHARE_B));
    CHECK(!holds_decoded(g_ls + SHARE_B, 1, 0, SHARE_LIST_BYTES));
    eis_drop();
}

static void test_a_shared_hit_then_a_put_that_is_not_eligible_writes_the_list_first(void)
{
    share_start(0);
    uint32_t stop;
    share_hit(2, &stop);
    eix_put(g_ls, SHARE_B, GUEST_EA, SHARE_LIST_BYTES, 0);
    spu_put_copy(GUEST_EA, g_guest, g_ls + SHARE_B, SHARE_LIST_BYTES);
    CHECK(holds_decoded(g_ls + SHARE_B, 2, 0, SHARE_LIST_BYTES));
    CHECK(holds_decoded(g_guest, 2, 0, SHARE_LIST_BYTES));
    CHECK(!spu_eidx_any_live());
    eis_drop();
}

static void test_a_shared_hit_then_an_eligible_put_publishes_the_payload(void)
{
    share_start(0);
    uint32_t stop;
    share_hit(3, &stop);
    eix_put(g_ls, SHARE_B, GUEST_EA, SHARE_LIST_BYTES, 1);
    spu_put_copy(GUEST_EA, g_guest, g_ls + SHARE_B, SHARE_LIST_BYTES);
    CHECK(!holds_decoded(g_ls + SHARE_B + 16, 3, 16, SHARE_LIST_BYTES));
    spu_eidx_view view;
    CHECK(spu_eidx_stamp_view(g_guest, GUEST_EA, &view) && view.serial != 0 && holds_decoded(view.bytes, 3, 0, SHARE_LIST_BYTES));
    spu_eidx_release(&view);
    CHECK(spu_eidx_materialize_range(GUEST_EA, GUEST_EA + 16, g_guest - GUEST_EA) == 1);
    CHECK(holds_decoded(g_guest, 3, 0, SHARE_LIST_BYTES));
    eis_drop();
}

static void test_a_shared_hit_then_another_put_over_the_list_writes_the_list_first(void)
{
    share_start(0);
    uint32_t stop;
    share_hit(4, &stop);
    eix_put(g_ls, SHARE_B + 0x100, GUEST_EA + 0x4000, 0x20, 1);
    CHECK(holds_decoded(g_ls + SHARE_B, 4, 0, SHARE_LIST_BYTES));
    CHECK(!spu_eidx_any_live());
    eis_drop();
}

static void test_a_shared_hit_that_is_never_put_does_not_reach_into_the_next_segment(void)
{
    share_start(0);
    uint32_t stop;
    share_hit(5, &stop);
    eis_segment_boundary(g_ls);
    CHECK(t_eis.p == NULL);
    write_decoded(9, SHARE_LIST_BYTES);
    eix_note_decoded(g_ls, SHARE_B, SHARE_TRIANGLES);
    eix_put(g_ls, SHARE_B, GUEST_EA, SHARE_LIST_BYTES, 1);
    spu_put_copy(GUEST_EA, g_guest, g_ls + SHARE_B, SHARE_LIST_BYTES);
    spu_eidx_view view;
    CHECK(spu_eidx_stamp_view(g_guest, GUEST_EA, &view) && view.serial == 0 && view.bytes[0] == decoded_byte(9, 0) &&
          holds_decoded(view.bytes + 16, 9, 16, SHARE_LIST_BYTES));
    spu_eidx_release(&view);
    eis_drop();
}

static void test_a_replayed_segment_gets_the_list_it_never_put(void)
{
    share_start(SPU_JOBREC_REPLAY);
    uint32_t stop;
    share_hit(6, &stop);
    eis_segment_boundary(g_ls);
    CHECK(holds_decoded(g_ls + SHARE_B, 6, 0, SHARE_LIST_BYTES));
    share_start(0);
    g_eis_mode = 0;
}

static void test_the_next_jobs_put_after_a_stamped_list_put_carries_its_own_bytes(void)
{
    share_start(0);
    uint32_t stop;
    share_hit(7, &stop);
    eix_put(g_ls, SHARE_B, GUEST_EA, SHARE_LIST_BYTES, 1);
    spu_put_copy(GUEST_EA, g_guest, g_ls + SHARE_B, SHARE_LIST_BYTES);
    static uint8_t next_job[SHARE_NEXT_JOB_BYTES];
    for (unsigned i = 0; i < sizeof next_job; i++) next_job[i] = (uint8_t)(0x3Cu ^ i);
    memcpy(g_ls + SHARE_B, next_job, sizeof next_job);
    eix_put(g_ls, SHARE_B, GUEST_EA + SHARE_NEXT_JOB_EA_OFFSET, sizeof next_job, 0);
    CHECK(!memcmp(g_ls + SHARE_B, next_job, sizeof next_job));
    eis_drop();
}

static void test_the_next_jobs_put_after_a_segment_that_put_no_list_carries_its_own_bytes(void)
{
    share_start(0);
    uint32_t stop;
    share_hit(8, &stop);
    static uint8_t other_ls[LS_BYTES];
    eis_run_end(other_ls);
    CHECK(t_eis.p != NULL);
    eis_run_end(g_ls);
    CHECK(t_eis.p == NULL);
    static uint8_t next_job[SHARE_NEXT_JOB_BYTES];
    for (unsigned i = 0; i < sizeof next_job; i++) next_job[i] = (uint8_t)(0x5Au ^ i);
    memcpy(g_ls + SHARE_B, next_job, sizeof next_job);
    eix_put(g_ls, SHARE_B, GUEST_EA + SHARE_NEXT_JOB_EA_OFFSET, sizeof next_job, 0);
    CHECK(!memcmp(g_ls + SHARE_B, next_job, sizeof next_job));
}

static void test_a_put_of_part_of_a_shared_list_writes_the_whole_list_first(void)
{
    share_start(0);
    uint32_t stop;
    share_hit(9, &stop);
    eix_put(g_ls, SHARE_B, GUEST_EA, SHARE_LIST_BYTES / 2, 1);
    CHECK(holds_decoded(g_ls + SHARE_B + 16, 9, 16, SHARE_LIST_BYTES));
    eis_drop();
}

static unsigned long long share_differences(void)
{
    spu_eidx_share_stats stats;
    spu_eidx_share_stats_sum(&stats);
    return stats.value[SPU_EIS_C_CHECK_DIFFER];
}

static void test_check_mode_reports_a_scratch_byte_behind_the_list_that_differs(void)
{
    share_start(0);
    uint32_t stop;
    share_hit(10, &stop);
    eis_drop();
    g_eis_mode = SPU_EIDX_CHECK;
    const IdxShape shape = share_segment(10);
    CHECK(eis_try(g_ls, &shape, SHARE_S, SHARE_B) == 0);
    write_decoded(10, stop - SHARE_B);
    const unsigned long long before = share_differences();
    eis_decoded(g_ls, &shape, SHARE_B, 1);
    CHECK(share_differences() == before);
    CHECK(stop - SHARE_B > SHARE_LIST_BYTES);
    g_ls[stop - 1u] ^= 1;
    eis_decoded(g_ls, &shape, SHARE_B, 1);
    CHECK(share_differences() == before + 1u);
    eis_drop();
}

static unsigned long long share_late_puts(void)
{
    spu_eidx_share_stats stats;
    spu_eidx_share_stats_sum(&stats);
    return stats.value[SPU_EIS_C_LATE_PUT_OVERLAPS];
}

static void put_the_shared_list_twice(uint32_t seed, int jobrec_mode, int share_mode)
{
    share_start(0);
    uint32_t stop;
    share_hit(seed, &stop);
    if (share_mode == SPU_EIDX_CHECK) {
        eis_drop();
        g_eis_mode = SPU_EIDX_CHECK;
        const IdxShape shape = share_segment(seed);
        CHECK(eis_try(g_ls, &shape, SHARE_S, SHARE_B) == 0);
        write_decoded(seed, stop - SHARE_B);
        eis_decoded(g_ls, &shape, SHARE_B, 1);
        eix_note_decoded(g_ls, SHARE_B, SHARE_TRIANGLES);
    }
    g_spu_jobrec_mode = jobrec_mode;
    const unsigned long long before = share_late_puts();
    eix_put(g_ls, SHARE_B, GUEST_EA, SHARE_LIST_BYTES, 1);
    CHECK(share_late_puts() == before);
    eix_put(g_ls, SHARE_B, GUEST_EA + SHARE_NEXT_JOB_EA_OFFSET, SHARE_LIST_BYTES, 1);
    CHECK(share_late_puts() == before + 1u);
    eis_drop();
    g_spu_jobrec_mode = 0;
}

static void test_a_second_put_of_the_list_is_counted_live_in_replay_and_in_check_mode(void)
{
    put_the_shared_list_twice(11, 0, SPU_EIDX_ON);
    put_the_shared_list_twice(12, SPU_JOBREC_REPLAY, SPU_EIDX_ON);
    put_the_shared_list_twice(13, 0, SPU_EIDX_CHECK);
}

int main(void)
{
    test_a_second_put_of_the_list_is_counted_live_in_replay_and_in_check_mode();
    test_check_mode_reports_a_scratch_byte_behind_the_list_that_differs();
    test_the_next_jobs_put_after_a_stamped_list_put_carries_its_own_bytes();
    test_the_next_jobs_put_after_a_segment_that_put_no_list_carries_its_own_bytes();
    test_a_put_of_part_of_a_shared_list_writes_the_whole_list_first();
    test_a_shared_hit_writes_the_cursor_and_the_scratch_but_not_the_list();
    test_a_shared_hit_then_a_put_that_is_not_eligible_writes_the_list_first();
    test_a_shared_hit_then_an_eligible_put_publishes_the_payload();
    test_a_shared_hit_then_another_put_over_the_list_writes_the_list_first();
    test_a_shared_hit_that_is_never_put_does_not_reach_into_the_next_segment();
    test_a_replayed_segment_gets_the_list_it_never_put();
    test_a_stamped_list_put_leaves_everything_after_the_stamp_out_of_guest_memory();
    test_materializing_a_stamped_list_gives_guest_memory_the_bytes_the_put_would_have_written();
    test_the_ls_quad_comes_back_at_the_next_put_and_only_if_the_stamp_is_still_there();
    test_check_mode_copies_the_whole_list_and_stores_a_slot_that_is_not_stamped();
    test_a_later_put_over_the_range_revokes_the_slot_and_guest_memory_holds_that_puts_bytes();
    test_a_put_that_is_not_the_list_leaves_the_note_and_the_store_alone();
    test_a_list_the_cull_shortened_is_stored_as_the_put_carries_it();
    test_a_segment_the_gpu_does_not_skin_is_not_stamped_and_a_recording_job_is_not_stored();
    test_a_replayed_put_stores_compares_and_forgets_without_touching_the_ls();
    test_a_window_nobody_copied_is_dropped_and_its_slot_stays_for_the_next_put_over_its_range();
    test_the_window_belongs_to_its_put_only_and_other_copies_go_to_the_previous_hook();
    test_a_host_write_into_the_range_revokes_the_slot();
    test_a_list_too_small_to_be_worth_a_slot_is_copied_as_ever();
    test_off_mode_does_nothing_at_all();
    if (g_failed) { printf("%d check(s) FAILED\n", g_failed); return 1; }
    printf("test_edge_idx_hook: ALL PASS\n");
    return 0;
}
