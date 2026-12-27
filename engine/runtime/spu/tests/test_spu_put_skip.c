/* spu_put_copy (spu_dma.h) with g_spu_put_skip_hook set: the one PUT the hook armed leaves out the bytes it names and stores the rest
 * top-down (high part first, the start last); every other PUT, and a window the PUT cannot carry, is copied whole.
 *
 * Build (host): cc -std=gnu11 -O1 -Wall -Wextra -D_GNU_SOURCE -I.. -I../../../include test_spu_put_skip.c -o t -lpthread
 * Run: ./t   (exit 0 when every check passed). No guest memory is needed: spu_put_copy is given host buffers. */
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

#include "../spu_dma.h"

enum { PUT_BYTES = 256, UNTOUCHED = 0xEE, MAX_HOOK_CALLS = 8, GUEST_EA = 0x40000100u, RSX_EA = 0xC0000100u };

typedef struct { const void* source; uint32_t ea, size; } hook_call;
static hook_call g_calls[MAX_HOOK_CALLS];
static unsigned g_call_count;
static int g_hook_answer;
static spu_put_skip g_hook_window;
static const void* g_armed_source;
static uint32_t g_armed_ea, g_armed_size;

static int armed_put_hook(const void* source, uint32_t ea, uint32_t size, spu_put_skip* skip)
{
    assert(g_call_count < MAX_HOOK_CALLS);
    g_calls[g_call_count++] = (hook_call){ source, ea, size };
    if (!g_hook_answer || source != g_armed_source || ea != g_armed_ea || size != g_armed_size) return 0;
    *skip = g_hook_window;
    return 1;
}

static uint8_t g_source[PUT_BYTES];
static uint8_t g_guest[PUT_BYTES];
static int g_failed;

#define CHECK(condition) do { if (!(condition)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, #condition); } } while (0)

static void start_case(int hookAnswer, uint32_t skipFrom, uint32_t skipTo)
{
    for (unsigned i = 0; i < PUT_BYTES; i++) g_source[i] = (uint8_t)(i + 1);
    memset(g_guest, UNTOUCHED, sizeof g_guest);
    g_call_count = 0;
    g_hook_answer = hookAnswer;
    g_hook_window = (spu_put_skip){ skipFrom, skipTo };
    g_armed_source = g_source;
    g_armed_ea = GUEST_EA;
    g_armed_size = PUT_BYTES;
    g_spu_put_rsx_lo = g_spu_put_rsx_hi = 0;
    g_spu_put_rsx_exact = 0;
    g_spu_put_skip_hook = armed_put_hook;
}

static int range_is_untouched(uint32_t from, uint32_t to)
{
    for (uint32_t i = from; i < to; i++) if (g_guest[i] != UNTOUCHED) return 0;
    return 1;
}
static int range_equals_source(uint32_t from, uint32_t to)
{
    return !memcmp(g_guest + from, g_source + from, to - from);
}

static void test_armed_put_leaves_the_window_untouched_and_copies_both_ends(void)
{
    start_case(1, 64, 192);
    spu_put_copy(GUEST_EA, g_guest, g_source, PUT_BYTES);
    CHECK(range_equals_source(0, 64));
    CHECK(range_is_untouched(64, 192));
    CHECK(range_equals_source(192, PUT_BYTES));
}

static void test_armed_put_stores_the_high_part_first_and_the_start_last(void)
{
    start_case(1, 64, 192);
    spu_put_copy(GUEST_EA, g_guest, g_source, PUT_BYTES);
    CHECK(g_call_count == 3);
    CHECK(g_calls[0].ea == GUEST_EA && g_calls[0].size == PUT_BYTES && g_calls[0].source == g_source);
    CHECK(g_calls[1].ea == GUEST_EA + 192 && g_calls[1].size == PUT_BYTES - 192 && g_calls[1].source == g_source + 192);
    CHECK(g_calls[2].ea == GUEST_EA && g_calls[2].size == 64 && g_calls[2].source == g_source);
}

static void test_window_from_the_start_copies_only_the_high_part(void)
{
    start_case(1, 0, 192);
    spu_put_copy(GUEST_EA, g_guest, g_source, PUT_BYTES);
    CHECK(range_is_untouched(0, 192));
    CHECK(range_equals_source(192, PUT_BYTES));
    CHECK(g_call_count == 2);
}

static void test_window_to_the_end_copies_only_the_start(void)
{
    start_case(1, 16, PUT_BYTES);
    spu_put_copy(GUEST_EA, g_guest, g_source, PUT_BYTES);
    CHECK(range_equals_source(0, 16));
    CHECK(range_is_untouched(16, PUT_BYTES));
    CHECK(g_call_count == 2);
}

static void test_hook_answering_no_copies_the_whole_put(void)
{
    start_case(0, 64, 192);
    spu_put_copy(GUEST_EA, g_guest, g_source, PUT_BYTES);
    CHECK(range_equals_source(0, PUT_BYTES));
    CHECK(g_call_count == 1);
}

static void test_a_put_the_hook_did_not_arm_is_copied_whole(void)
{
    start_case(1, 64, 192);
    spu_put_copy(GUEST_EA + 16, g_guest, g_source, PUT_BYTES - 16);
    CHECK(range_equals_source(0, PUT_BYTES - 16));
    CHECK(g_call_count == 1);
    CHECK(range_is_untouched(PUT_BYTES - 16, PUT_BYTES));
}

static void test_a_window_the_put_cannot_carry_is_copied_whole(void)
{
    start_case(1, 192, 64);
    spu_put_copy(GUEST_EA, g_guest, g_source, PUT_BYTES);
    CHECK(range_equals_source(0, PUT_BYTES));
    start_case(1, 64, 64);
    spu_put_copy(GUEST_EA, g_guest, g_source, PUT_BYTES);
    CHECK(range_equals_source(0, PUT_BYTES));
    CHECK(g_call_count == 1);
    start_case(1, 64, PUT_BYTES + 1);
    spu_put_copy(GUEST_EA, g_guest, g_source, PUT_BYTES);
    CHECK(range_equals_source(0, PUT_BYTES));
}

static void test_put_into_rsx_memory_keeps_the_window_untouched_too(void)
{
    start_case(1, 64, 192);
    g_armed_ea = RSX_EA;
    g_spu_put_rsx_lo = 0xC0000000u;
    g_spu_put_rsx_hi = 0xD0000000u;
    g_spu_put_rsx_exact = 1;
    spu_put_copy(RSX_EA, g_guest, g_source, PUT_BYTES);
    CHECK(range_equals_source(0, 64));
    CHECK(range_is_untouched(64, 192));
    CHECK(range_equals_source(192, PUT_BYTES));
    CHECK(g_call_count == 3);
}

static void test_without_a_hook_the_put_is_copied_whole_and_nothing_is_asked(void)
{
    start_case(1, 64, 192);
    g_spu_put_skip_hook = 0;
    spu_put_copy(GUEST_EA, g_guest, g_source, PUT_BYTES);
    CHECK(range_equals_source(0, PUT_BYTES));
    CHECK(g_call_count == 0);
}

int main(void)
{
    test_armed_put_leaves_the_window_untouched_and_copies_both_ends();
    test_armed_put_stores_the_high_part_first_and_the_start_last();
    test_window_from_the_start_copies_only_the_high_part();
    test_window_to_the_end_copies_only_the_start();
    test_hook_answering_no_copies_the_whole_put();
    test_a_put_the_hook_did_not_arm_is_copied_whole();
    test_a_window_the_put_cannot_carry_is_copied_whole();
    test_put_into_rsx_memory_keeps_the_window_untouched_too();
    test_without_a_hook_the_put_is_copied_whole_and_nothing_is_asked();
    if (g_failed) { printf("%d check(s) FAILED\n", g_failed); return 1; }
    printf("test_spu_put_skip: ALL PASS\n");
    return 0;
}
