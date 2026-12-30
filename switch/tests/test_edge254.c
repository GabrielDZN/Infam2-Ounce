/* Standalone test of the split timers of edge223_trace.h: spans, inner pairs, body time, thread CPU time, window reset and the report line.
 * The clocks are replaced by variables the test moves by hand, so every figure is exact.
 *   cc -std=gnu11 -O1 -Wall -Wextra -pthread -I../../natives/spu test_edge254.c -o test_edge254 && ./test_edge254 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NOINL __attribute__((noinline))
#define unlikely(x) __builtin_expect(!!(x), 0)

static uint64_t fake_wall_ns, fake_cpu_ns;
static int fake_cpu_present = 1;
static uint64_t em_clock_ns(void) { return fake_wall_ns; }
#define EDGE254_CPU_CLOCK() (fake_cpu_present ? fake_cpu_ns : 0)
#include "edge223_trace.h"

static void run_to_a_sampled_segment(void)
{
    do {
        edge241_begin();
        if (t_edge241.sampling) return;
        edge241_end();
    } while (1);
}

static void advance(uint64_t wall, uint64_t cpu)
{
    fake_wall_ns += wall;
    fake_cpu_ns += cpu;
}

static void check_spans_sum_to_the_segment(void)
{
    fake_wall_ns = 1000;
    fake_cpu_ns = 500;
    run_to_a_sampled_segment();
    const Edge241U64 started = fake_wall_ns;
    advance(10, 10);
    edge254_open();
    advance(40, 30);
    edge254_inner_begin();
    advance(25, 20);
    edge254_inner_end(EDGE254_BONES);
    advance(5, 5);
    edge254_close(EDGE254_BONES);
    advance(7, 7);
    edge254_open();
    advance(100, 60);
    edge254_close(EDGE254_DMA_COMMAND);
    advance(3, 3);
    edge241_end();

    const Edge254Total *t = &t_edge241.window.split;
    assert(t->slot[EDGE254_BONES].wall == 70 && t->slot[EDGE254_BONES].cpu == 55);
    assert(t->slot[EDGE254_BONES].inner == 25 && t->slot[EDGE254_BONES].calls == 1);
    assert(t->slot[EDGE254_DMA_COMMAND].wall == 100 && t->slot[EDGE254_DMA_COMMAND].cpu == 60);
    assert(t->slot[EDGE254_BLEND].calls == 0 && t->slot[EDGE254_BLEND].wall == 0);
    assert(t->body_wall == 10 + 7 + 3 && t->body_cpu == 10 + 7 + 3);
    assert(t->spans == 2 && t->inner_pairs == 1);
    assert(t->segment_cpu == 135 && t->slot[EDGE254_BONES].cpu + t->slot[EDGE254_DMA_COMMAND].cpu + t->body_cpu == 135);
    const Edge241U64 sum = t->body_wall + t->slot[EDGE254_BONES].wall + t->slot[EDGE254_DMA_COMMAND].wall;
    assert(sum == fake_wall_ns - started);
    assert(t_edge241.window.elapsed == fake_wall_ns - started);
}

static void check_cpu_clock_absent_leaves_cpu_zero(void)
{
    t_edge241.window = (Edge241Window){0};
    fake_cpu_present = 0;
    run_to_a_sampled_segment();
    advance(10, 10);
    edge254_open();
    advance(20, 20);
    edge254_close(EDGE254_BLEND);
    edge241_end();
    fake_cpu_present = 1;
    const Edge254Total *t = &t_edge241.window.split;
    assert(t->slot[EDGE254_BLEND].wall == 20 && t->slot[EDGE254_BLEND].cpu == 0);
    assert(t->segment_cpu == 0 && t->body_cpu == 0);
}

static void check_unsampled_segments_leave_the_split_alone(void)
{
    t_edge241.window = (Edge241Window){0};
    unsigned unsampled = 0;
    for (unsigned i = 0; i < EDGE241_GROUP; i++) {
        edge241_begin();
        if (!t_edge241.sampling) {
            assert(!K254_FLAG());
            unsampled++;
        }
        edge241_end();
    }
    assert(unsampled == EDGE241_GROUP - 1);
    assert(!t_edge241.window.split.spans && !t_edge241.window.split.body_wall);
}

static void check_report_line_and_window_reset(void)
{
    t_edge241.window = (Edge241Window){0};
    FILE *capture = tmpfile();
    assert(capture);
    fflush(stderr);
    const int saved = dup(2);
    assert(saved >= 0 && dup2(fileno(capture), 2) >= 0);
    for (unsigned i = 0; i < EDGE241_WINDOW; i++) {
        edge241_begin();
        if (t_edge241.sampling) {
            advance(2, 2);
            edge254_open();
            advance(9, 4);
            edge254_close(EDGE254_VERTEX_PUT);
        }
        edge241_end();
    }
    fflush(stderr);
    assert(dup2(saved, 2) >= 0);
    close(saved);

    char text[8192] = {0};
    rewind(capture);
    const size_t length = fread(text, 1, sizeof text - 1, capture);
    fclose(capture);
    assert(length > 0);
    assert(strstr(text, "[edge241] "));
    assert(strstr(text, "[edge254] "));
    assert(strstr(text, "samples=64 cpu=1 "));
    assert(strstr(text, " vertex_put_ns=576 vertex_put_cpu_ns=256 vertex_put_inner_ns=0 vertex_put_n=64"));
    assert(strstr(text, " sum_ns=") && strstr(text, " ovh_span_ns="));
    assert(!t_edge241.window.segments && !t_edge241.window.split.spans && !t_edge241.window.samples);
}

int main(void)
{
    g_edge241_enabled = 1;
    check_spans_sum_to_the_segment();
    check_cpu_clock_absent_leaves_cpu_zero();
    check_unsampled_segments_leave_the_split_alone();
    check_report_line_and_window_reset();
    puts("test_edge254: ok");
    return 0;
}
