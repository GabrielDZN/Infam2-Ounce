/* PS3_EDGE_PUT_ELIDE: the window rules of natives/spu/edge223_elide.h (which bytes of an item's vertex PUT may stay out of guest memory, and
 * when none may), checked through the real copy of engine/runtime/spu/spu_dma.h: every case arms a PUT, copies it with spu_put_copy into a
 * guest buffer filled with a marker, and reads the hole off the buffer. Also the counters, check mode, the stale window and the report cadence.
 *
 * Build (host), from the tree root:
 *   cc -std=gnu11 -O1 -Wall -Wextra -D_GNU_SOURCE -I natives/spu -I engine/runtime/spu -I engine/include \
 *      switch/tests/test_edge_put_elide.c -o t -lpthread
 * Run: ./t   (exit 0 when every check passed). The warnings are those of spu_dma.h. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

uint8_t* vm_base;
uint8_t g_vm_page_bitmap[65536 / 8];
uint32_t g_barrier_sync_watch;
uint32_t g_spu_put_rsx_lo, g_spu_put_rsx_hi;
int g_spu_put_rsx_exact;
int (*g_spu_put_rsx_hook)(uint32_t ea, uint32_t size);

static unsigned long long g_fake_clock_ns;
static unsigned g_clock_reads;
static unsigned long long em_clock_ns(void)
{
    g_clock_reads++;
    return g_fake_clock_ns;
}

#include "spu_dma.h"
#include "edge223_elide.h"

enum { LS_BYTES = 0x40000, GUEST_BYTES = 0x2000, UNTOUCHED = 0xEE, GUEST_EA = 0x40000100u, ITEM = 0x1000 };

static uint8_t g_ls[LS_BYTES];
static uint8_t g_guest[GUEST_BYTES];
static int g_failed;

#define CHECK(condition) do { if (!(condition)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, #condition); } } while (0)

typedef struct { uint32_t hole_from, hole_to; int outside_matches_source; } put_result;

static void reset_state(int elideMode)
{
    for (unsigned i = 0; i < LS_BYTES; i++) g_ls[i] = (uint8_t)(i % 200 + 1);
    g_eg_elide = elideMode;
    g_eg_elide_due_ns = 0;
    memset(&t_ege_window, 0, sizeof t_ege_window);
    t_ege_polls = 0;
    g_ege_vertex_puts = g_ege_vertex_put_bytes = g_ege_armed = g_ege_elided = g_ege_elided_bytes = g_ege_would_elide = g_ege_would_elide_bytes = 0;
    memset(g_ege_kept, 0, sizeof g_ege_kept);
    g_spu_put_skip_hook = eg_put_skip;
}

static put_result copy_put_to_guest(uint32_t lo, uint32_t hi, uint32_t ea)
{
    const uint32_t size = hi - lo;
    put_result result = { 0, 0, 1 };
    memset(g_guest, UNTOUCHED, sizeof g_guest);
    spu_put_copy(ea, g_guest, g_ls + lo, size);
    for (uint32_t i = 0; i < size; i++) {
        if (g_guest[i] == UNTOUCHED) {
            if (result.hole_to == result.hole_from) result.hole_from = i;
            else if (i != result.hole_to) result.outside_matches_source = 0;
            result.hole_to = i + 1;
        } else if (g_guest[i] != g_ls[lo + i]) {
            result.outside_matches_source = 0;
        }
    }
    return result;
}

static int hole_is(put_result result, uint32_t from, uint32_t to)
{
    return result.outside_matches_source && result.hole_from == from && result.hole_to == to;
}
static int nothing_left_out(put_result result)
{
    return result.outside_matches_source && result.hole_from == 0 && result.hole_to == 0;
}

static void test_whole_put_of_an_aligned_item_leaves_out_everything_after_the_stamp(void)
{
    reset_state(EG_ELIDE_ON);
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x400, .lo = ITEM, .hi = ITEM + 0x400, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = 0 });
    CHECK(g_ege_armed == 1);
    CHECK(hole_is(copy_put_to_guest(ITEM, ITEM + 0x400, GUEST_EA), 0x10, 0x400));
    CHECK(g_ege_vertex_puts == 1 && g_ege_vertex_put_bytes == 0x400);
    CHECK(g_ege_elided == 1 && g_ege_elided_bytes == 0x3F0 && g_ege_would_elide == 0);
}

static void test_item_start_not_on_a_quad_keeps_the_bytes_up_to_the_quad_after_the_stamp(void)
{
    reset_state(EG_ELIDE_ON);
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM + 8, .item_need = 0x400, .lo = ITEM + 8, .hi = ITEM + 8 + 0x400, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = 0 });
    CHECK(hole_is(copy_put_to_guest(ITEM + 8, ITEM + 8 + 0x400, GUEST_EA), 0x18, 0x3F8));
    CHECK(g_ege_elided_bytes == 0x3E0);
}

static void test_second_put_starting_inside_a_quad_keeps_the_bytes_up_to_the_next_quad(void)
{
    reset_state(EG_ELIDE_ON);
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x400, .lo = ITEM + 0x108, .hi = ITEM + 0x308, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = 0 });
    CHECK(hole_is(copy_put_to_guest(ITEM + 0x108, ITEM + 0x308, GUEST_EA), 0x8, 0x1F8));
}

static void test_second_put_on_quads_inside_the_vertexes_is_left_out_whole(void)
{
    reset_state(EG_ELIDE_ON);
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x400, .lo = ITEM + 0x100, .hi = ITEM + 0x300, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = 0 });
    CHECK(hole_is(copy_put_to_guest(ITEM + 0x100, ITEM + 0x300, GUEST_EA), 0, 0x200));
    CHECK(g_ege_elided_bytes == 0x200);
}

static void test_put_running_past_the_vertexes_keeps_the_last_partial_quad_and_what_follows(void)
{
    reset_state(EG_ELIDE_ON);
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x3F4, .lo = ITEM, .hi = ITEM + 0x400, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = 0 });
    CHECK(hole_is(copy_put_to_guest(ITEM, ITEM + 0x400, GUEST_EA), 0x10, 0x3F0));
}

static void test_put_ending_inside_the_vertexes_keeps_the_bytes_after_the_last_whole_quad(void)
{
    reset_state(EG_ELIDE_ON);
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x400, .lo = ITEM, .hi = ITEM + 0x2F4, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = 0 });
    CHECK(hole_is(copy_put_to_guest(ITEM, ITEM + 0x2F4, GUEST_EA), 0x10, 0x2F0));
}

static void test_dead_range_of_64_bytes_is_left_out_and_one_of_48_is_not(void)
{
    reset_state(EG_ELIDE_ON);
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x50, .lo = ITEM, .hi = ITEM + 0x50, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = 0 });
    CHECK(hole_is(copy_put_to_guest(ITEM, ITEM + 0x50, GUEST_EA), 0x10, 0x50));
    CHECK(g_ege_armed == 1 && g_ege_kept[EG_KEPT_NO_DEAD_RANGE] == 0);

    reset_state(EG_ELIDE_ON);
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x4F, .lo = ITEM, .hi = ITEM + 0x4F, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = 0 });
    CHECK(nothing_left_out(copy_put_to_guest(ITEM, ITEM + 0x4F, GUEST_EA)));
    CHECK(g_ege_armed == 0 && g_ege_kept[EG_KEPT_NO_DEAD_RANGE] == 1);
}

static void test_put_inside_the_stamp_or_an_item_shorter_than_a_stamp_has_no_dead_range(void)
{
    reset_state(EG_ELIDE_ON);
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x400, .lo = ITEM, .hi = ITEM + 0x10, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = 0 });
    CHECK(nothing_left_out(copy_put_to_guest(ITEM, ITEM + 0x10, GUEST_EA)));
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 8, .lo = ITEM, .hi = ITEM + 8, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = 0 });
    CHECK(nothing_left_out(copy_put_to_guest(ITEM, ITEM + 8, GUEST_EA)));
    CHECK(g_ege_armed == 0 && g_ege_kept[EG_KEPT_NO_DEAD_RANGE] == 2);
}

static void test_unpublished_item_is_copied_whole_and_counted(void)
{
    reset_state(EG_ELIDE_ON);
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x400, .lo = ITEM, .hi = ITEM + 0x400, .ea = GUEST_EA,
                                  .published = 0, .test_mode = 0, .jobrec_mode = 0 });
    CHECK(nothing_left_out(copy_put_to_guest(ITEM, ITEM + 0x400, GUEST_EA)));
    CHECK(g_ege_armed == 0 && g_ege_kept[EG_KEPT_NOT_PUBLISHED] == 1 && g_ege_vertex_puts == 1);
}

static void test_recording_job_is_copied_whole_and_replaying_job_is_not(void)
{
    reset_state(EG_ELIDE_ON);
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x400, .lo = ITEM, .hi = ITEM + 0x400, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = SPU_JOBREC_RECORD });
    CHECK(nothing_left_out(copy_put_to_guest(ITEM, ITEM + 0x400, GUEST_EA)));
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x400, .lo = ITEM, .hi = ITEM + 0x400, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = SPU_JOBREC_RECORD | SPU_JOBREC_REPLAY });
    CHECK(nothing_left_out(copy_put_to_guest(ITEM, ITEM + 0x400, GUEST_EA)));
    CHECK(g_ege_armed == 0 && g_ege_kept[EG_KEPT_RECORDING] == 2);

    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x400, .lo = ITEM, .hi = ITEM + 0x400, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = SPU_JOBREC_REPLAY });
    CHECK(hole_is(copy_put_to_guest(ITEM, ITEM + 0x400, GUEST_EA), 0x10, 0x400));
}

static void test_test_mode_leaves_bytes_out_only_in_a_job_replay(void)
{
    reset_state(EG_ELIDE_ON);
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x400, .lo = ITEM, .hi = ITEM + 0x400, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 1, .jobrec_mode = 0 });
    CHECK(nothing_left_out(copy_put_to_guest(ITEM, ITEM + 0x400, GUEST_EA)));
    CHECK(g_ege_armed == 0 && g_ege_kept[EG_KEPT_TEST_OUTSIDE_REPLAY] == 1);

    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x400, .lo = ITEM, .hi = ITEM + 0x400, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 1, .jobrec_mode = SPU_JOBREC_REPLAY });
    CHECK(hole_is(copy_put_to_guest(ITEM, ITEM + 0x400, GUEST_EA), 0x10, 0x400));
    CHECK(g_ege_armed == 1 && g_ege_kept[EG_KEPT_TEST_OUTSIDE_REPLAY] == 1);

    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x400, .lo = ITEM, .hi = ITEM + 0x400, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = 0 });
    CHECK(hole_is(copy_put_to_guest(ITEM, ITEM + 0x400, GUEST_EA), 0x10, 0x400));
    CHECK(g_ege_armed == 2);
}

static void test_check_mode_copies_everything_and_counts_what_elision_would_skip(void)
{
    reset_state(EG_ELIDE_CHECK);
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x400, .lo = ITEM, .hi = ITEM + 0x400, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = 0 });
    CHECK(nothing_left_out(copy_put_to_guest(ITEM, ITEM + 0x400, GUEST_EA)));
    CHECK(g_ege_would_elide == 1 && g_ege_would_elide_bytes == 0x3F0);
    CHECK(g_ege_elided == 0 && g_ege_elided_bytes == 0);
    CHECK(nothing_left_out(copy_put_to_guest(ITEM, ITEM + 0x400, GUEST_EA)));
    CHECK(g_ege_would_elide == 1);
}

static void test_stale_window_is_dropped_counted_and_never_applied_to_a_later_copy(void)
{
    reset_state(EG_ELIDE_ON);
    eg_elide_drop_stale_window();
    CHECK(g_ege_kept[EG_KEPT_NOT_COPIED] == 0);
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x400, .lo = ITEM, .hi = ITEM + 0x400, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = 0 });
    eg_elide_drop_stale_window();
    CHECK(g_ege_kept[EG_KEPT_NOT_COPIED] == 1);
    CHECK(nothing_left_out(copy_put_to_guest(ITEM, ITEM + 0x400, GUEST_EA)));
    CHECK(g_ege_elided == 0);
    eg_elide_drop_stale_window();
    CHECK(g_ege_kept[EG_KEPT_NOT_COPIED] == 1);
}

static void test_window_belongs_to_the_armed_put_only_and_is_used_once(void)
{
    reset_state(EG_ELIDE_ON);
    eg_elide_arm(&(eg_elide_put){ .ls = g_ls, .item_start = ITEM, .item_need = 0x400, .lo = ITEM, .hi = ITEM + 0x400, .ea = GUEST_EA,
                                  .published = 1, .test_mode = 0, .jobrec_mode = 0 });
    CHECK(nothing_left_out(copy_put_to_guest(ITEM, ITEM + 0x400, GUEST_EA + 0x10)));
    CHECK(nothing_left_out(copy_put_to_guest(ITEM, ITEM + 0x3F0, GUEST_EA)));
    CHECK(nothing_left_out(copy_put_to_guest(ITEM + 0x10, ITEM + 0x410, GUEST_EA)));
    CHECK(g_ege_elided == 0);
    CHECK(hole_is(copy_put_to_guest(ITEM, ITEM + 0x400, GUEST_EA), 0x10, 0x400));
    CHECK(nothing_left_out(copy_put_to_guest(ITEM, ITEM + 0x400, GUEST_EA)));
    CHECK(g_ege_elided == 1);
}

static unsigned count_report_lines(FILE* log)
{
    char line[512];
    unsigned lines = 0;
    rewind(log);
    while (fgets(line, sizeof line, log)) lines += strncmp(line, "[edge-elide] mode ", 18) == 0;
    return lines;
}

static void test_report_comes_every_ten_seconds_polled_every_64th_vertex_put(void)
{
    FILE* const saved_stderr = stderr;
    FILE* const log = tmpfile();
    assert(log);
    stderr = log;
    reset_state(EG_ELIDE_ON);
    g_clock_reads = 0;
    g_fake_clock_ns = 1000;
    const eg_elide_put unpublished = { .ls = g_ls, .item_start = ITEM, .item_need = 0x400, .lo = ITEM, .hi = ITEM + 0x400, .ea = GUEST_EA,
                                       .published = 0, .test_mode = 0, .jobrec_mode = 0 };
    for (int i = 0; i < 63; i++) eg_elide_arm(&unpublished);
    CHECK(g_clock_reads == 0);
    eg_elide_arm(&unpublished);
    CHECK(g_clock_reads == 1 && count_report_lines(log) == 0);
    g_fake_clock_ns = 1000 + 9999999999ull;
    for (int i = 0; i < 64; i++) eg_elide_arm(&unpublished);
    CHECK(g_clock_reads == 2 && count_report_lines(log) == 0);
    g_fake_clock_ns = 1000 + 10000000000ull;
    for (int i = 0; i < 64; i++) eg_elide_arm(&unpublished);
    CHECK(g_clock_reads == 3 && count_report_lines(log) == 1);
    for (int i = 0; i < 64; i++) eg_elide_arm(&unpublished);
    CHECK(count_report_lines(log) == 1);
    eg_elide_report();
    CHECK(count_report_lines(log) == 2);
    stderr = saved_stderr;
    fclose(log);
}

int main(void)
{
    test_whole_put_of_an_aligned_item_leaves_out_everything_after_the_stamp();
    test_item_start_not_on_a_quad_keeps_the_bytes_up_to_the_quad_after_the_stamp();
    test_second_put_starting_inside_a_quad_keeps_the_bytes_up_to_the_next_quad();
    test_second_put_on_quads_inside_the_vertexes_is_left_out_whole();
    test_put_running_past_the_vertexes_keeps_the_last_partial_quad_and_what_follows();
    test_put_ending_inside_the_vertexes_keeps_the_bytes_after_the_last_whole_quad();
    test_dead_range_of_64_bytes_is_left_out_and_one_of_48_is_not();
    test_put_inside_the_stamp_or_an_item_shorter_than_a_stamp_has_no_dead_range();
    test_unpublished_item_is_copied_whole_and_counted();
    test_recording_job_is_copied_whole_and_replaying_job_is_not();
    test_test_mode_leaves_bytes_out_only_in_a_job_replay();
    test_check_mode_copies_everything_and_counts_what_elision_would_skip();
    test_stale_window_is_dropped_counted_and_never_applied_to_a_later_copy();
    test_window_belongs_to_the_armed_put_only_and_is_used_once();
    test_report_comes_every_ten_seconds_polled_every_64th_vertex_put();
    if (g_failed) { printf("%d check(s) FAILED\n", g_failed); return 1; }
    printf("test_edge_put_elide: ALL PASS\n");
    return 0;
}
