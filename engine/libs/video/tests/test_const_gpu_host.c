/* (247g) rcg_host_*: the host layer of PS3_VK_CONST_GPU that the window test does not reach on its own: dropped windows and dropped
 * submitted lists, lists lost in verify mode, the reference copy running out of room, windows the pass cannot address, the extent
 * the fill dispatch poisons, a window buffer the CPU never writes, and two frame slots that must not touch each other's list.
 * Every value that defines a scenario is in the test that uses it. */
#include "../rsx_const_gpu.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { ARENA_BYTES = 1u << 20, WINDOW_STRIDE = 8192, RECORD_CAP = 40000, SPAN_CAP = 64, LOG_CAP = 600000, POISON = 0xA5, MAX_WINDOWS = 9000 };

static u32 g_failures;
#define CHECK(cond, ...) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); g_failures++; } } while (0)

typedef struct { rcg_host host; rcg_layout layout; u32* meta[RCG_SLOTS]; } world;

static void world_open(world* w, int mode, u64 arena_limit)
{
    memset(w, 0, sizeof *w);
    CHECK(rcg_layout_make(&w->layout, RECORD_CAP, SPAN_CAP, LOG_CAP), "layout");
    for (u32 s = 0; s < RCG_SLOTS; s++) {
        w->meta[s] = (u32*)calloc(w->layout.total_words, sizeof(u32));
        rcg_list_attach(&w->host.slot[s].pending, w->meta[s], &w->layout);
        rcg_list_attach(&w->host.slot[s].submitted, w->meta[s], &w->layout);
    }
    w->host.mode = mode; w->host.arena_limit = arena_limit;
}

static void world_close(world* w)
{
    rcg_host_release(&w->host);
    for (u32 s = 0; s < RCG_SLOTS; s++) free(w->meta[s]);
}

static rcg_window dense_window(const u8* rows, u32 first, u32 count, u32 window_offset, u32 arena_range)
{
    const rcg_window w = { rows, first, count, NULL, NULL, 0, 0, window_offset, arena_range };
    return w;
}

static rcg_window window_with_tail(const u8* rows, u32 first, u32 count, const u8* tail, u32 tail_offset, u32 tail_bytes, u32 window_offset, u32 arena_range)
{
    const rcg_window w = { rows, first, count, NULL, tail, tail_offset, tail_bytes, window_offset, arena_range };
    return w;
}

static void simulate_fill_dispatch(u8* window_buffer, u32 words)
{
    for (u32 i = 0; i < words; i++) memcpy(window_buffer + i * 4u, &(const u32){ RCG_POISON_WORD }, 4);
}

static void simulate_replay_of_window(u8* window_buffer, const rcg_window* win)
{
    rcg_spans spans;
    if (rcg_window_spans(win, &spans) == RCG_RECORDED)
        for (u32 i = 0; i < spans.count; i++)
            memcpy(window_buffer + win->window_offset + (size_t)spans.span[i].first * RCG_ROW_BYTES,
                   win->rows + (size_t)spans.span[i].first * RCG_ROW_BYTES, (size_t)spans.span[i].count * RCG_ROW_BYTES);
    if (win->tail_bytes) memcpy(window_buffer + win->window_offset + win->tail_offset, win->tail, win->tail_bytes);
}

static void fill_rows(u8* rows, u32 seed)
{
    for (u32 i = 0; i < RCG_ROWS * RCG_ROW_BYTES; i++) rows[i] = (u8)(seed * 31u + i * 7u + (i >> 5));
}

static void test_dropped_windows_leave_the_next_list_correct(void)
{
    world w; u8 rows[RCG_ROWS * RCG_ROW_BYTES], arena[ARENA_BYTES], expected[ARENA_BYTES];
    world_open(&w, RCG_MODE_ON, ARENA_BYTES);
    memset(arena, POISON, sizeof arena); memset(expected, POISON, sizeof expected);
    fill_rows(rows, 1);
    for (u32 k = 0; k < 3; k++) {
        rows[(10 + k) * 16] ^= 0x11;
        const rcg_window win = dense_window(rows, 10, 20, k * WINDOW_STRIDE, ARENA_BYTES);
        CHECK(rcg_host_serve(&w.host, 0, &win) == RCG_RECORDED, "serve %u", k);
    }
    CHECK(w.host.slot[0].pending.record_count == 3, "three windows pending");
    rcg_host_drop_pending(&w.host, 0);
    CHECK(w.host.slot[0].pending.record_count == 0 && w.host.count.dropped_records == 3, "the three windows were dropped and counted");
    CHECK(rcg_host_submit(&w.host, 0, arena, ARENA_BYTES) == 0, "nothing to submit after a drop");
    rows[12 * 16 + 3] ^= 0x44;
    const rcg_window next = dense_window(rows, 10, 20, 5 * WINDOW_STRIDE, ARENA_BYTES);
    CHECK(rcg_host_serve(&w.host, 0, &next) == RCG_RECORDED, "serve after the drop");
    CHECK(w.host.slot[0].pending_extent_bytes == next.window_offset + 30 * RCG_ROW_BYTES, "the dropped windows' extent went with them");
    memcpy(expected + next.window_offset + 10 * RCG_ROW_BYTES, rows + 10 * RCG_ROW_BYTES, 20 * RCG_ROW_BYTES);
    CHECK(rcg_host_submit(&w.host, 0, arena, ARENA_BYTES) == 1, "one window submitted");
    const rcg_list* list = &w.host.slot[0].submitted;
    u32 state[RCG_SNAPSHOT_WORDS];
    memcpy(state, list->snapshots, sizeof state);
    for (u32 e = 0; e < list->log_count; e++) memcpy(state + list->log_rows[e] * RCG_ROW_WORDS, list->log_values + (size_t)e * RCG_ROW_WORDS, RCG_ROW_BYTES);
    CHECK(!memcmp((u8*)state + 10 * RCG_ROW_BYTES, rows + 10 * RCG_ROW_BYTES, 20 * RCG_ROW_BYTES), "the replay of the list after a drop gives the engine's rows");
    rcg_verify_result verdict;
    CHECK(rcg_host_complete(&w.host, 0, &verdict) == 1, "one window completed");
    for (u32 i = 0; i < ARENA_BYTES; i++) if (arena[i] != POISON) { CHECK(0, "the host wrote window buffer byte %u", i); break; }
    world_close(&w);
}

static void test_a_dropped_submitted_list_is_counted_and_never_completes(void)
{
    world w; u8 rows[RCG_ROWS * RCG_ROW_BYTES], arena[ARENA_BYTES];
    world_open(&w, RCG_MODE_ON, ARENA_BYTES);
    memset(arena, POISON, sizeof arena);
    fill_rows(rows, 7);
    for (u32 k = 0; k < 4; k++) {
        const rcg_window win = dense_window(rows, 0, 8, k * WINDOW_STRIDE, ARENA_BYTES);
        rcg_host_serve(&w.host, 1, &win);
    }
    CHECK(rcg_host_submit(&w.host, 1, arena, ARENA_BYTES) == 4, "four windows submitted");
    rcg_host_drop_submitted(&w.host, 1);
    CHECK(w.host.count.dropped_records == 4 && w.host.slot[1].submitted.record_count == 0, "the submitted list was dropped and counted");
    rcg_verify_result verdict;
    CHECK(rcg_host_complete(&w.host, 1, &verdict) == 0, "a dropped list is not completed");
    const rcg_window again = dense_window(rows, 0, 8, 0, ARENA_BYTES);
    CHECK(rcg_host_serve(&w.host, 1, &again) == RCG_RECORDED && w.host.slot[1].pending.log_count == 0,
          "the mirror kept the rows of the dropped windows (the caller forgets the windows the draws could reuse)");
    world_close(&w);
}

static void test_the_extent_covers_rows_and_tail_of_every_pending_window(void)
{
    enum { TAIL_OFFSET = 130 * 16, TAIL_BYTES = 48 };
    world w; u8 rows[RCG_ROWS * RCG_ROW_BYTES], arena[ARENA_BYTES], tail[TAIL_BYTES];
    world_open(&w, RCG_MODE_ON, ARENA_BYTES);
    memset(arena, POISON, sizeof arena);
    memset(tail, 0x77, sizeof tail);
    fill_rows(rows, 8);
    const rcg_window low = window_with_tail(rows, 100, 20, tail, TAIL_OFFSET, TAIL_BYTES, 4096, ARENA_BYTES);
    const rcg_window high = dense_window(rows, 0, 4, 3 * WINDOW_STRIDE, ARENA_BYTES);
    const rcg_window tail_only = window_with_tail(rows, 0, 0, tail, 64, 16, 8 * WINDOW_STRIDE, ARENA_BYTES);
    CHECK(rcg_host_serve(&w.host, 0, &low) == RCG_RECORDED, "low window");
    CHECK(w.host.slot[0].pending_extent_bytes == 4096 + TAIL_OFFSET + TAIL_BYTES, "the tail behind the rows sets the extent");
    CHECK(rcg_host_serve(&w.host, 0, &high) == RCG_RECORDED, "high window");
    CHECK(w.host.slot[0].pending_extent_bytes == 3 * WINDOW_STRIDE + 4 * RCG_ROW_BYTES, "a later window raises the extent");
    CHECK(rcg_host_serve(&w.host, 0, &tail_only) == RCG_RECORDED, "a tail alone is a record");
    CHECK(w.host.slot[0].pending_extent_bytes == 8 * WINDOW_STRIDE + 64 + 16, "the tail-only window's end is the extent");
    CHECK(rcg_host_submit(&w.host, 0, arena, ARENA_BYTES) == 3, "submit");
    CHECK(w.host.slot[0].pending_extent_bytes == 0 && w.host.slot[0].submitted_extent_bytes == 8 * WINDOW_STRIDE + 64 + 16, "the extent moves to the submitted list");
    CHECK(rcg_host_submitted_words(&w.host, 0) == (8 * WINDOW_STRIDE + 64 + 16) / 4, "the fill covers the extent in words");
    world_close(&w);
}

static void test_the_host_never_writes_the_window_buffer(void)
{
    enum { WINDOWS = 20 };
    world w; u8 rows[RCG_ROWS * RCG_ROW_BYTES], arena[ARENA_BYTES], tail[64];
    static const int modes[] = { RCG_MODE_ON, RCG_MODE_VERIFY };
    memset(tail, 0x5A, sizeof tail);
    for (unsigned m = 0; m < 2; m++) {
        world_open(&w, modes[m], ARENA_BYTES);
        memset(arena, POISON, sizeof arena);
        fill_rows(rows, 9);
        for (u32 k = 0; k < WINDOWS; k++) {
            rows[(k * 16 + 3) % sizeof rows] ^= 0x21;
            const rcg_window win = window_with_tail(rows, 4, 40, tail, 48 * 16, sizeof tail, k * WINDOW_STRIDE, ARENA_BYTES);
            CHECK(rcg_host_serve(&w.host, 0, &win) == RCG_RECORDED, "serve %u", k);
        }
        CHECK(rcg_host_submit(&w.host, 0, arena, ARENA_BYTES) == WINDOWS, "submit");
        rcg_verify_result verdict;
        rcg_host_complete(&w.host, 0, &verdict);
        for (u32 i = 0; i < ARENA_BYTES; i++) if (arena[i] != POISON) { CHECK(0, "mode %d: the host wrote window buffer byte %u", modes[m], i); break; }
        world_close(&w);
    }
}

static void test_verify_mode_finds_unwritten_wrong_and_tail_bytes_after_the_gpu_fill(void)
{
    enum { WINDOW_BASE = 2 * WINDOW_STRIDE, FIRST = 100, ROWS = 8, TAIL_OFFSET = 110 * 16, TAIL_BYTES = 32 };
    world w; u8 rows[RCG_ROWS * RCG_ROW_BYTES], arena[ARENA_BYTES], tail[TAIL_BYTES];
    world_open(&w, RCG_MODE_VERIFY, ARENA_BYTES);
    memset(arena, POISON, sizeof arena);
    memset(tail, 0x3C, sizeof tail);
    fill_rows(rows, 2);
    const rcg_window win = window_with_tail(rows, FIRST, ROWS, tail, TAIL_OFFSET, TAIL_BYTES, WINDOW_BASE, ARENA_BYTES);
    CHECK(rcg_host_serve(&w.host, 1, &win) == RCG_RECORDED, "serve");
    for (u32 i = 0; i < ARENA_BYTES; i++) if (arena[i] != POISON) { CHECK(0, "serve wrote window buffer byte %u: the poison is the GPU's to write", i); break; }
    CHECK(rcg_host_submit(&w.host, 1, arena, ARENA_BYTES) == 1, "submit");
    simulate_fill_dispatch(arena, rcg_host_submitted_words(&w.host, 1));
    CHECK(arena[WINDOW_BASE + FIRST * RCG_ROW_BYTES] == RCG_POISON_BYTE && arena[WINDOW_BASE + TAIL_OFFSET + TAIL_BYTES - 1] == RCG_POISON_BYTE,
          "the fill reaches the rows and the tail of the window");
    rcg_verify_result verdict;
    CHECK(rcg_host_complete(&w.host, 1, &verdict) == 1 && verdict.bad_rows == ROWS + 1 && verdict.bad_windows == 1,
          "a pass that wrote nothing is found, rows and tail: %llu bad rows", verdict.bad_rows);
    CHECK(verdict.reported == ROWS + 1 && verdict.first[0].row == FIRST && verdict.first[0].actual[0] == RCG_POISON_BYTE,
          "the first mismatch names row 100 holding the poison");
    CHECK(verdict.first[ROWS].row == RCG_TAIL_REPORT_ROW && verdict.first[ROWS].actual[0] == RCG_POISON_BYTE, "the tail is reported last, holding the poison");
    CHECK(w.host.count.mismatched_rows == ROWS + 1, "counted");

    CHECK(rcg_host_serve(&w.host, 1, &win) == RCG_RECORDED, "serve again");
    CHECK(rcg_host_submit(&w.host, 1, arena, ARENA_BYTES) == 1, "submit again");
    simulate_fill_dispatch(arena, rcg_host_submitted_words(&w.host, 1));
    simulate_replay_of_window(arena, &win);
    arena[WINDOW_BASE + 103 * RCG_ROW_BYTES + 9] ^= 1;
    CHECK(rcg_host_complete(&w.host, 1, &verdict) == 1 && verdict.bad_rows == 1 && verdict.first[0].row == 103, "one flipped bit in row 103 is the only mismatch");

    CHECK(rcg_host_serve(&w.host, 1, &win) == RCG_RECORDED, "serve a third time");
    CHECK(rcg_host_submit(&w.host, 1, arena, ARENA_BYTES) == 1, "submit a third time");
    simulate_fill_dispatch(arena, rcg_host_submitted_words(&w.host, 1));
    simulate_replay_of_window(arena, &win);
    arena[WINDOW_BASE + TAIL_OFFSET + 5] ^= 0x80;
    CHECK(rcg_host_complete(&w.host, 1, &verdict) == 1 && verdict.bad_rows == 1 && verdict.first[0].row == RCG_TAIL_REPORT_ROW,
          "one flipped bit in the tail is the only mismatch");
    world_close(&w);
}

static void test_a_recording_that_starts_before_the_last_list_was_completed_is_refused(void)
{
    const int modes[] = { RCG_MODE_ON, RCG_MODE_VERIFY };
    for (unsigned m = 0; m < 2; m++) {
        world w; u8 rows[RCG_ROWS * RCG_ROW_BYTES], arena[ARENA_BYTES];
        world_open(&w, modes[m], ARENA_BYTES);
        memset(arena, POISON, sizeof arena);
        fill_rows(rows, 3);
        const rcg_window win = dense_window(rows, 0, 4, 0, ARENA_BYTES);
        CHECK(rcg_host_serve(&w.host, 0, &win) == RCG_RECORDED, "mode %d: serve", modes[m]);
        CHECK(rcg_host_submit(&w.host, 0, arena, ARENA_BYTES) == 1, "mode %d: submit", modes[m]);
        CHECK(w.host.count.fallbacks[RCG_SLOT_BUSY] == 0, "mode %d: nothing refused yet", modes[m]);
        CHECK(rcg_host_serve(&w.host, 0, &win) == RCG_SLOT_BUSY, "mode %d: the uncompleted list's slot takes no window", modes[m]);
        CHECK(w.host.slot[0].submitted.record_count == 1 && w.host.slot[0].pending.record_count == 0, "mode %d: the list on the GPU is kept, nothing pends", modes[m]);
        CHECK(rcg_host_serve(&w.host, 1, &win) == RCG_RECORDED, "mode %d: the other slot is independent", modes[m]);
        CHECK(w.host.count.fallbacks[RCG_SLOT_BUSY] == 1, "mode %d: one refusal counted", modes[m]);
        rcg_verify_result verdict;
        CHECK(rcg_host_complete(&w.host, 0, &verdict) == 1, "mode %d: complete", modes[m]);
        CHECK(rcg_host_serve(&w.host, 0, &win) == RCG_RECORDED, "mode %d: after the completion the slot takes windows again", modes[m]);
        world_close(&w);
    }
}

static void test_the_reference_copy_has_a_limit_and_the_window_is_then_the_cpus(void)
{
    static u8 arena[(size_t)MAX_WINDOWS * WINDOW_STRIDE];
    world w; u8 rows[RCG_ROWS * RCG_ROW_BYTES];
    world_open(&w, RCG_MODE_VERIFY, sizeof arena);
    memset(arena, POISON, sizeof arena);
    fill_rows(rows, 4);
    u32 recorded = 0, refused = 0;
    for (u32 k = 0; k < MAX_WINDOWS; k++) {
        const rcg_window win = dense_window(rows, 0, RCG_ROWS, k * WINDOW_STRIDE, sizeof arena);
        const rcg_outcome out = rcg_host_serve(&w.host, 0, &win);
        recorded += out == RCG_RECORDED; refused += out == RCG_NO_REFERENCE_ROOM;
        if (out == RCG_NO_REFERENCE_ROOM) CHECK(arena[win.window_offset] == POISON, "a refused window's window buffer bytes are left alone");
        rows[(k * 16) % (RCG_ROWS * RCG_ROW_BYTES)] ^= 1;
    }
    CHECK(refused > 0 && recorded == RCG_REFERENCE_MAX_BYTES / (RCG_ROWS * RCG_ROW_BYTES), "%u windows recorded, %u refused (expected %u recorded)", recorded, refused, RCG_REFERENCE_MAX_BYTES / (RCG_ROWS * RCG_ROW_BYTES));
    CHECK(w.host.count.fallbacks[RCG_NO_REFERENCE_ROOM] == refused, "refusals counted");
    world_close(&w);
}

static void test_windows_the_pass_cannot_serve_are_refused_and_change_nothing(void)
{
    world w; u8 rows[RCG_ROWS * RCG_ROW_BYTES], arena[ARENA_BYTES];
    world_open(&w, RCG_MODE_ON, ARENA_BYTES);
    memset(arena, POISON, sizeof arena);
    fill_rows(rows, 5);
    u8 tail[64];
    memset(tail, 0x42, sizeof tail);
    const struct { const char* what; rcg_window win; rcg_outcome want; } cases[] = {
        { "offset not on a word", dense_window(rows, 0, 4, 6, ARENA_BYTES), RCG_BAD_WINDOW },
        { "rows end past the range", dense_window(rows, 0, 4, ARENA_BYTES - 32, ARENA_BYTES), RCG_BAD_WINDOW },
        { "first row beyond the file", dense_window(rows, RCG_ROWS + 1, 0, 0, ARENA_BYTES), RCG_BAD_ROWS },
        { "count beyond the file", dense_window(rows, 500, 13, 0, ARENA_BYTES), RCG_BAD_ROWS },
        { "no rows", dense_window(rows, 7, 0, 0, ARENA_BYTES), RCG_EMPTY },
        { "tail over the rows", window_with_tail(rows, 0, 4, tail, 32, 16, 0, ARENA_BYTES), RCG_BAD_TAIL },
        { "tail past the range", window_with_tail(rows, 0, 4, tail, 4096, 64, 0, 4096 + 32), RCG_BAD_WINDOW },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const rcg_outcome got = rcg_host_serve(&w.host, 0, &cases[i].win);
        CHECK(got == cases[i].want, "%s: outcome %s, wanted %s", cases[i].what, rcg_outcome_name(got), rcg_outcome_name(cases[i].want));
    }
    CHECK(w.host.slot[0].pending.record_count == 0 && w.host.slot[0].pending.log_count == 0, "no record, no log entry");
    for (u32 i = 0; i < 4096; i++) CHECK(arena[i] == POISON, "arena byte %u is untouched in mode 1", i);
    CHECK(w.host.count.fallbacks[RCG_BAD_WINDOW] == 3 && w.host.count.fallbacks[RCG_BAD_ROWS] == 2 && w.host.count.fallbacks[RCG_BAD_TAIL] == 1 &&
          w.host.count.empty_windows == 1, "counted by reason");
    CHECK(w.host.slot[0].pending_extent_bytes == 0, "refused windows leave no extent");
    const rcg_window ok = dense_window(rows, 0, 4, 0, ARENA_BYTES);
    CHECK(rcg_host_serve(&w.host, 0, &ok) == RCG_RECORDED && w.host.slot[0].pending.log_count == 4, "the mirror was untouched by the refusals: all four rows are new");
    world_close(&w);
}

static void test_two_frame_slots_keep_separate_lists(void)
{
    world w; u8 rows[RCG_ROWS * RCG_ROW_BYTES], arena[ARENA_BYTES];
    world_open(&w, RCG_MODE_ON, ARENA_BYTES);
    memset(arena, POISON, sizeof arena);
    fill_rows(rows, 6);
    const rcg_window a = dense_window(rows, 0, 4, 0, ARENA_BYTES), b = dense_window(rows, 8, 2, WINDOW_STRIDE, ARENA_BYTES);
    rcg_host_serve(&w.host, 0, &a);
    rcg_host_serve(&w.host, 1, &b);
    rcg_host_serve(&w.host, 0, &a);
    CHECK(w.host.slot[0].pending.record_count == 2 && w.host.slot[1].pending.record_count == 1, "records per slot");
    CHECK(rcg_host_submit(&w.host, 0, arena, ARENA_BYTES) == 2, "slot 0 submits its two");
    CHECK(w.host.slot[1].pending.record_count == 1 && w.host.slot[0].pending.record_count == 0, "slot 1's pending window is still pending");
    CHECK(w.host.slot[0].submitted.records != w.host.slot[1].submitted.records, "the slots' lists live in different meta buffers");
    rcg_verify_result verdict;
    CHECK(rcg_host_complete(&w.host, 1, &verdict) == 0, "slot 1 has no submitted list yet");
    CHECK(rcg_host_complete(&w.host, 0, &verdict) == 2, "slot 0 completes its two");
    world_close(&w);
}

int main(void)
{
    test_dropped_windows_leave_the_next_list_correct();
    test_a_dropped_submitted_list_is_counted_and_never_completes();
    test_the_extent_covers_rows_and_tail_of_every_pending_window();
    test_the_host_never_writes_the_window_buffer();
    test_verify_mode_finds_unwritten_wrong_and_tail_bytes_after_the_gpu_fill();
    test_a_recording_that_starts_before_the_last_list_was_completed_is_refused();
    test_the_reference_copy_has_a_limit_and_the_window_is_then_the_cpus();
    test_windows_the_pass_cannot_serve_are_refused_and_change_nothing();
    test_two_frame_slots_keep_separate_lists();
    if (g_failures) { fprintf(stderr, "test_const_gpu_host: %u FAILURES\n", g_failures); return 1; }
    puts("test_const_gpu_host: ALL PASS");
    return 0;
}
