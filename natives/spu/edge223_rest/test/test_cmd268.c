/* test_cmd268.c -- the native command block recorder (natives/spu/edge223_cmd.h) against the lifted function 0x6A40 (and its callees 0x83C8, 0x8400,
 * 0x6528, through the reference copies of the module that test_k223 uses).
 *
 *   test_cmd268 <mode> <cases> <seed> [threads]
 *
 * Every case builds a random local store with the structures the call reads (the record with its format byte and attribute list, the ring
 * result quadword, the command stream state with its cursor, the stack) at random places, some of them aimed to overlap, runs the lifted
 * function on one copy and the recorder on the other, and compares the whole 256 KB local store, r0, r1 and r80..r86.
 *   mode 1: the recorder's native builder (PS3_EDGE_CMD_NATIVE=1) runs on the copy; a declined call must have changed nothing.
 *   mode 2: the check run (PS3_EDGE_CMD_NATIVE=2): the lifted function runs on the copy after the recorder predicted, and the recorder compares
 *           the result with its prediction (the count of differences it keeps must stay 0).
 *   mode 3 / 4: the same as 1 / 2 on <threads> threads at once (the concurrency test, run under ThreadSanitizer and AddressSanitizer): the lifted
 *           results are computed first on one thread; every thread then replays all cases through the recorder on its own copies, and a monitor
 *           thread reads the shared counters meanwhile. In mode 4 the "lifted result" between the recorder's two calls is the stored one.
 * A case whose lifted run halts, stops or branches to an address without a lifted function (a record with a custom stride function or builder
 * pointing nowhere, a format byte that the jump table does not cover) is skipped. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/time.h>
#include <unistd.h>

#include "spu_context.h"
#include "spu_helpers.h"
#include "edge223_cmd.h"

extern void ref_00006A40(spu_context* ctx);
extern void drain_run(spu_context* ctx, uint32_t return_pc);
extern void ch_reset(void);
extern int g_halted, g_badbr, g_stopped, g_dispn, g_badret;
uint32_t g_rl[16384];                          /* the reference copies log the local-store lines they read (the fuzzer of test_k223 uses it); unused here */
int g_rl_n, g_rl_on;

#define IMAGE_ID 223
#define CALL_RETURN_PC 0x5B18u
#define STATE_OFFSET_FROM_SP 0x20u
#define RING_OFFSET_FROM_SP 0x30u
#define STACK_REGION_BASE 0x3C000u
#define STACK_REGION_QUADS 256u
#define RECORD_REGION_BASE 0x20000u
#define RECORD_REGION_QUADS 0x800u
#define LIST_REGION_BASE 0x10000u
#define LIST_REGION_QUADS 0x800u
#define COMMAND_REGION_BASE 0x08000u
#define COMMAND_REGION_WORDS 0x2000u
#define MAX_LIST_ENTRIES_USED 9u
#define PERCENT 100u
#define TABLE_CORRUPTION_PERCENT 4u
#define EXIT_CODE_TIME_LIMIT_IN_THREADED_RUN 3
#define SPILL_REGION_BELOW_BYTES 0x90u
#define SPILL_REGION_QUADS 9u
#define PLACED_IN_SPILL_REGION_PERCENT 4u
#define TOP_OF_LOCAL_STORE 0x40000u
#define NEAR_TOP_QUADS 6u
#define UNALIGNED_PERCENT 3u
#define LIFTED_RUN_TIME_LIMIT_MICROSECONDS 20000
#define JUMP_TABLE_ADDRESS 0x6ACCu
#define STRIDE_TABLE_ADDRESS 0x83ECu
#define TABLE_ENTRIES 5u

static const uint32_t kJumpTableWords[TABLE_ENTRIES] = { 0x6DDC, 0x6CC4, 0x6C20, 0x6D3C, 0x6BF4 };
static const uint32_t kStrideTableWords[TABLE_ENTRIES] = { 0x844C, 0x8444, 0x843C, 0x843C, 0x8434 };

static const uint32_t kCustomFunctionTargets[] = { 0x83C8, 0x8400, 0x6528, 0x6AE0 };
static int s_adversarial_cases = 1;   /* off for the threaded runs: structures placed over each other, and real functions as custom targets, can send the lifted run into a loop that only the time limit ends, which a sanitizer runtime does not survive */

static uint64_t s_rng = 0x2545F4914F6CDD1Dull;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (uint32_t)(s_rng >> 16); }
static int percent(uint32_t p) { return rnd() % PERCENT < p; }

static spu_context* alloc_ctx(void)
{
    spu_context* c = (spu_context*)aligned_alloc(64, (sizeof(spu_context) + 63) & ~63ull);
    if (!c) { fprintf(stderr, "out of memory\n"); exit(2); }
    memset(c, 0, sizeof *c);
    c->ls = c->ls_store;
    return c;
}

static void put_word(spu_context* c, uint32_t address, uint32_t value) { edge_cmd_store_word(c->ls_store + (address & EDGE_CMD_LS_MASK), value); }

static uint32_t pick(uint32_t base, uint32_t quads) { return base + EDGE_CMD_QUAD_BYTES * (rnd() % quads); }

static u128 random_quad(void)
{
    u128 q;
    for (int i = 0; i < 4; i++) q._u32[i] = rnd() ^ (rnd() << 16);
    return q;
}

typedef struct {
    unsigned long long cases, skipped, native, declined, differ;
} totals;

static void build_case(spu_context* c, const uint8_t* noise)
{
    memcpy(c->ls_store, noise, SPU_LS_SIZE);
    for (uint32_t i = 0; i < TABLE_ENTRIES; i++) {
        put_word(c, JUMP_TABLE_ADDRESS + i * EDGE_CMD_WORD_BYTES, kJumpTableWords[i]);
        put_word(c, STRIDE_TABLE_ADDRESS + i * EDGE_CMD_WORD_BYTES, kStrideTableWords[i]);
    }
    const uint32_t sp = pick(STACK_REGION_BASE, STACK_REGION_QUADS) + (percent(UNALIGNED_PERCENT) ? EDGE_CMD_WORD_BYTES : 0u);
    const uint32_t spill_place = sp - SPILL_REGION_BELOW_BYTES + EDGE_CMD_QUAD_BYTES * (rnd() % SPILL_REGION_QUADS);
    const uint32_t state = percent(s_adversarial_cases ? PLACED_IN_SPILL_REGION_PERCENT : 0) ? spill_place : percent(95) ? sp + STATE_OFFSET_FROM_SP : pick(RECORD_REGION_BASE, RECORD_REGION_QUADS);
    const uint32_t ring = percent(s_adversarial_cases ? PLACED_IN_SPILL_REGION_PERCENT : 0) ? spill_place : percent(95) ? sp + RING_OFFSET_FROM_SP : pick(RECORD_REGION_BASE, RECORD_REGION_QUADS);
    const uint32_t record = percent(s_adversarial_cases ? PLACED_IN_SPILL_REGION_PERCENT : 0) ? spill_place : pick(RECORD_REGION_BASE, RECORD_REGION_QUADS);
    const uint32_t list = percent(s_adversarial_cases ? PLACED_IN_SPILL_REGION_PERCENT : 0) ? spill_place : percent(5) ? 0 : percent(20) ? pick(LIST_REGION_BASE, LIST_REGION_QUADS) + 4u * (rnd() % 4u) : pick(LIST_REGION_BASE, LIST_REGION_QUADS);
    uint32_t cursor = COMMAND_REGION_BASE + EDGE_CMD_WORD_BYTES * (rnd() % COMMAND_REGION_WORDS);
    if (percent(5)) cursor += 1u + rnd() % 3u;
    if (percent(3)) cursor = TOP_OF_LOCAL_STORE - EDGE_CMD_QUAD_BYTES * (1u + rnd() % NEAR_TOP_QUADS) + EDGE_CMD_WORD_BYTES * (rnd() % 4u);
    if (s_adversarial_cases && percent(10)) {
        const uint32_t aim[] = { sp - 0x40u, state, ring, record, list, sp, record + 0x80u, record + 0xA0u, JUMP_TABLE_ADDRESS, STRIDE_TABLE_ADDRESS };
        cursor = aim[rnd() % (sizeof aim / sizeof aim[0])] - 16u * (rnd() % 3u) + EDGE_CMD_WORD_BYTES * (rnd() % 4u);
    }
    const uint32_t format_byte = percent(12) ? rnd() % 5u : 5u + rnd() % 251u;
    c->ls_store[(record & EDGE_CMD_QUAD_MASK) + EDGE_CMD_RECORD_FORMAT_BYTE] = (uint8_t)format_byte;
    if (format_byte < TABLE_ENTRIES && percent(TABLE_CORRUPTION_PERCENT))
        put_word(c, JUMP_TABLE_ADDRESS + format_byte * EDGE_CMD_WORD_BYTES, kJumpTableWords[(format_byte + 1u + rnd() % (TABLE_ENTRIES - 1u)) % TABLE_ENTRIES]);
    if (format_byte < TABLE_ENTRIES && percent(TABLE_CORRUPTION_PERCENT))
        put_word(c, STRIDE_TABLE_ADDRESS + format_byte * EDGE_CMD_WORD_BYTES, kStrideTableWords[(format_byte + 1u + rnd() % (TABLE_ENTRIES - 1u)) % TABLE_ENTRIES]);
    const uint32_t custom_stride = percent(97) ? 0u : percent(50) && s_adversarial_cases ? kCustomFunctionTargets[rnd() % (sizeof kCustomFunctionTargets / sizeof kCustomFunctionTargets[0])] : (rnd() & ~3u) | 1u;
    const uint32_t custom_builder = percent(97) ? 0u : percent(50) && s_adversarial_cases ? kCustomFunctionTargets[rnd() % (sizeof kCustomFunctionTargets / sizeof kCustomFunctionTargets[0])] : (rnd() & ~3u) | 1u;
    put_word(c, (record + EDGE_CMD_RECORD_STRIDE_FUNCTION_QUAD) & EDGE_CMD_QUAD_MASK, custom_stride);
    put_word(c, ((record + EDGE_CMD_RECORD_STRIDE_FUNCTION_QUAD) & EDGE_CMD_QUAD_MASK) + 8u, custom_builder);
    put_word(c, ((record + EDGE_CMD_RECORD_LIST_QUAD) & EDGE_CMD_QUAD_MASK) + 12u, list);
    if (list) {
        static const uint8_t counts[] = { 0, 1, 1, 1, 2, 3, 3, 3, 4, 5, 9, 32, 33, 64, 255 };
        c->ls_store[(list & EDGE_CMD_QUAD_MASK) + EDGE_CMD_LIST_COUNT_BYTE] = counts[rnd() % sizeof counts];
        for (uint32_t i = 0; i < MAX_LIST_ENTRIES_USED; i++)
            c->ls_store[(list + i * EDGE_CMD_LIST_ENTRY_BYTES + EDGE_CMD_ENTRY_ATTRIBUTE_BYTE) & EDGE_CMD_LS_MASK] = (uint8_t)(rnd() % 32u);
    }
    put_word(c, (state & EDGE_CMD_QUAD_MASK) + EDGE_CMD_STATE_CURSOR_BYTE, cursor);
    const u128 link = { ._u32 = { CALL_RETURN_PC, rnd(), rnd(), rnd() } };
    c->gpr[0] = link;
    c->gpr[1] = random_quad(); c->gpr[1]._u32[0] = sp;
    c->gpr[3] = random_quad(); c->gpr[3]._u32[0] = record;
    c->gpr[4] = random_quad(); c->gpr[4]._u32[0] = state;
    c->gpr[5] = random_quad(); c->gpr[5]._u32[0] = ring;
    for (int r = EDGE_CMD_FIRST_SAVED_REGISTER; r < EDGE_CMD_FIRST_SAVED_REGISTER + (int)EDGE_CMD_SAVED_REGISTERS; r++) c->gpr[r] = random_quad();
    c->image_id = IMAGE_ID;
    c->host_depth = 1;
}

static edge_cmd_args capture_args(const spu_context* c)
{
    edge_cmd_args a = { c->gpr[0], c->gpr[1], c->gpr[3]._u32[0], c->gpr[4]._u32[0], c->gpr[5]._u32[0], { c->gpr[80], c->gpr[81], c->gpr[82], c->gpr[83], c->gpr[84], c->gpr[85], c->gpr[86] } };
    return a;
}

static sigjmp_buf s_time_limit_jump;
static unsigned long long s_runs_over_time_limit;
static uint32_t s_last_case_format_byte;

static void on_time_limit(int signal_number)
{
    (void)signal_number;
    if (!s_adversarial_cases) _exit(EXIT_CODE_TIME_LIMIT_IN_THREADED_RUN);
    siglongjmp(s_time_limit_jump, 1);
}

static void arm_time_limit(void)
{
    signal(SIGALRM, on_time_limit);
    const struct itimerval limit = { { 0, 0 }, { 0, LIFTED_RUN_TIME_LIMIT_MICROSECONDS } };
    setitimer(ITIMER_REAL, &limit, NULL);
}

static void disarm_time_limit(void)
{
    const struct itimerval off = { { 0, 0 }, { 0, 0 } };
    setitimer(ITIMER_REAL, &off, NULL);
}

static int run_lifted(spu_context* c)
{
    ch_reset();
    g_halted = g_badbr = g_stopped = 0; g_dispn = 0; g_badret = 0;
    if (sigsetjmp(s_time_limit_jump, 1)) { s_runs_over_time_limit++; return 0; }
    arm_time_limit();
    ref_00006A40(c);
    drain_run(c, CALL_RETURN_PC);
    disarm_time_limit();
    return !(g_halted || g_badbr || g_stopped || g_badret);
}

static void describe_case(const spu_context* c)
{
    const uint32_t record = c->gpr[3]._u32[0];
    const uint8_t* ls = c->ls_store;
    fprintf(stderr, "time limit: format %u, stride function 0x%X, builder 0x%X, list 0x%X, record 0x%X state 0x%X ring 0x%X sp 0x%X cursor 0x%X\n",
            edge_cmd_byte(ls, edge_cmd_quad_of(record) + EDGE_CMD_RECORD_FORMAT_BYTE), edge_cmd_word(ls, record + EDGE_CMD_RECORD_STRIDE_FUNCTION_QUAD, 0),
            edge_cmd_word(ls, record + EDGE_CMD_RECORD_STRIDE_FUNCTION_QUAD, 2), edge_cmd_word(ls, record + EDGE_CMD_RECORD_LIST_QUAD, 3), record, c->gpr[4]._u32[0],
            c->gpr[5]._u32[0], c->gpr[1]._u32[0], edge_cmd_word_at(ls, edge_cmd_quad_of(c->gpr[4]._u32[0]) + EDGE_CMD_STATE_CURSOR_BYTE));
}

static int abi_differs(const spu_context* a, const spu_context* b)
{
    if (memcmp(a->ls_store, b->ls_store, SPU_LS_SIZE)) return 1;
    if (memcmp(&a->gpr[0], &b->gpr[0], sizeof(u128)) || memcmp(&a->gpr[1], &b->gpr[1], sizeof(u128))) return 2;
    for (int r = EDGE_CMD_FIRST_SAVED_REGISTER; r < EDGE_CMD_FIRST_SAVED_REGISTER + (int)EDGE_CMD_SAVED_REGISTERS; r++)
        if (memcmp(&a->gpr[r], &b->gpr[r], sizeof(u128))) return 3;
    return 0;
}

#define STRESS_REPEATS 6u
#define STRESS_MAX_THREADS 16u

typedef struct {
    spu_context* start;
    spu_context* expected;
    int expect_native;
} stress_case;

typedef struct {
    const stress_case* cases;
    unsigned long long count;
    int check_mode;
    unsigned thread_index, thread_count;
    unsigned long long differ, native;
} stress_job;

static void* stress_thread(void* argument)
{
    stress_job* job = (stress_job*)argument;
    spu_context* work = alloc_ctx();
    for (unsigned repeat = 0; repeat < STRESS_REPEATS; repeat++)
        for (unsigned long long i = job->thread_index; i < job->count; i += job->thread_count) {
            const stress_case* c = &job->cases[i];
            memcpy(work, c->start, sizeof *work);
            work->ls = work->ls_store;
            const edge_cmd_args args = capture_args(work);
            const int took = edge_cmd_enter(work, &args);
            if (job->check_mode) {
                if (took) { job->differ++; continue; }
                memcpy(work->ls_store, c->expected->ls_store, SPU_LS_SIZE);
                memcpy(work->gpr, c->expected->gpr, sizeof work->gpr);
                edge_cmd_leave(work);
                continue;
            }
            if (took != c->expect_native) { job->differ++; continue; }
            if (took) { job->native++; if (abi_differs(work, c->expected)) job->differ++; }
            else if (abi_differs(work, c->start)) job->differ++;
        }
    free(work);
    return NULL;
}

static void* stress_monitor(void* argument)
{
    volatile int* stop = (volatile int*)argument;
    unsigned long long seen = 0;
    while (!__atomic_load_n(stop, __ATOMIC_ACQUIRE)) {
        edge_cmd_stat total;
        edge_cmd_total_stat(&total);
        seen += total.calls;
    }
    return (void*)(uintptr_t)(seen & 1u);
}

static int run_stress(int check_mode, unsigned long long cases, unsigned threads, const uint8_t* noise)
{
    s_adversarial_cases = 0;
    stress_case* list = (stress_case*)calloc(cases, sizeof *list);
    unsigned long long kept = 0;
    spu_context* scratch = alloc_ctx();
    int exit_status = 0;
    for (unsigned long long n = 0; n < cases; n++) {
        spu_context* start = alloc_ctx();
        spu_context* expected = alloc_ctx();
        build_case(start, noise);
        memcpy(expected, start, sizeof *expected);
        expected->ls = expected->ls_store;
        const unsigned long long over_before = s_runs_over_time_limit;
        if (!run_lifted(expected)) {
            if (s_runs_over_time_limit != over_before) describe_case(start);
            free(start); free(expected);
            continue;
        }
        memcpy(scratch, start, sizeof *scratch);
        scratch->ls = scratch->ls_store;
        const edge_cmd_args args = capture_args(scratch);
        const int took = edge_cmd_enter(scratch, &args);
        if (took && abi_differs(scratch, expected)) { fprintf(stderr, "case %llu: the recorder differs from the lifted run before the threads start\n", n); exit_status = 1; }
        list[kept].start = start; list[kept].expected = expected; list[kept].expect_native = took;
        kept++;
    }
    pthread_t workers[STRESS_MAX_THREADS], monitor;
    stress_job jobs[STRESS_MAX_THREADS];
    volatile int stop = 0;
    pthread_create(&monitor, NULL, stress_monitor, (void*)&stop);
    for (unsigned k = 0; k < threads; k++) {
        jobs[k] = (stress_job){ list, kept, check_mode, k, threads, 0, 0 };
        pthread_create(&workers[k], NULL, stress_thread, &jobs[k]);
    }
    unsigned long long differ = 0, native = 0;
    for (unsigned k = 0; k < threads; k++) { pthread_join(workers[k], NULL); differ += jobs[k].differ; native += jobs[k].native; }
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
    pthread_join(monitor, NULL);
    edge_cmd_stat total;
    edge_cmd_total_stat(&total);
    printf("test_cmd268 %s on %u threads: %llu cases kept of %llu, %u repeats, native %llu, counted calls %llu, checked %llu, check differences %llu, DIFFER %llu\n",
           check_mode ? "check mode" : "native mode", threads, kept, cases, STRESS_REPEATS, native, total.calls, total.checked, total.mismatched, differ + total.mismatched);
    for (unsigned long long i = 0; i < kept; i++) { free(list[i].start); free(list[i].expected); }
    free(list);
    free(scratch);
    return exit_status || differ + total.mismatched ? 1 : 0;
}

int main(int argc, char** argv)
{
    if (argc < 4) { fprintf(stderr, "usage: test_cmd268 <1|2> <cases> <seed>\n"); return 2; }
    const int mode = atoi(argv[1]);
    const unsigned threads = argc > 4 ? (unsigned)atoi(argv[4]) : 4u;
    const unsigned long long cases = strtoull(argv[2], NULL, 10);
    s_rng ^= strtoull(argv[3], NULL, 10) * 0x9E3779B97F4A7C15ull;
    setenv("PS3_EDGE_CMD_NATIVE", mode == 2 || mode == 4 ? "2" : "1", 1);
    uint8_t* noise = (uint8_t*)malloc(SPU_LS_SIZE);
    for (uint32_t i = 0; i < SPU_LS_SIZE; i++) noise[i] = (uint8_t)rnd();
    if (mode >= 3) {
        if (threads == 0 || threads > STRESS_MAX_THREADS) { fprintf(stderr, "threads must be 1..%u\n", STRESS_MAX_THREADS); return 2; }
        const int stress_status = run_stress(mode == 4, cases, threads, noise);
        free(noise);
        return stress_status;
    }
    spu_context* native = alloc_ctx();
    spu_context* lifted = alloc_ctx();
    spu_context* before = alloc_ctx();
    totals t;
    memset(&t, 0, sizeof t);
    for (unsigned long long n = 0; n < cases; n++) {
        build_case(native, noise);
        memcpy(lifted, native, sizeof *lifted);
        lifted->ls = lifted->ls_store;
        memcpy(before, native, sizeof *before);
        before->ls = before->ls_store;
        const edge_cmd_args args = capture_args(native);
        t.cases++;
        const unsigned long long over_before = s_runs_over_time_limit;
        if (!run_lifted(lifted)) { t.skipped++; if (s_runs_over_time_limit != over_before && s_runs_over_time_limit <= 6) describe_case(native); continue; }
        const int skip_native = edge_cmd_enter(native, &args);
        if (mode == 2) {
            run_lifted(native);
            edge_cmd_leave(native);
            if (abi_differs(native, lifted)) { t.differ++; fprintf(stderr, "case %llu: the lifted run differs from itself (check run)\n", n); }
            continue;
        }
        if (skip_native) {
            t.native++;
            const int why = abi_differs(native, lifted);
            if (why) { t.differ++; if (t.differ <= 8) fprintf(stderr, "case %llu: native differs from lifted (%s)\n", n, why == 1 ? "local store" : why == 2 ? "r0/r1" : "r80..r86"); }
        } else {
            t.declined++;
            if (abi_differs(native, before)) { t.differ++; fprintf(stderr, "case %llu: a declined call changed something\n", n); }
        }
    }
    edge_cmd_stat total;
    edge_cmd_total_stat(&total);
    const unsigned long long checked = total.checked, mismatched = total.mismatched;
    printf("test_cmd268 mode %d: cases %llu, skipped %llu (the lifted run halts, stops, branches nowhere or runs over its time limit: %llu of them), native took %llu, declined %llu, checked %llu, check differences %llu, DIFFER %llu\n",
           mode, t.cases, t.skipped, s_runs_over_time_limit, t.native, t.declined, checked, mismatched, t.differ + mismatched);
    free(native); free(lifted); free(before); free(noise);
    return t.differ + mismatched ? 1 : 0;
}
