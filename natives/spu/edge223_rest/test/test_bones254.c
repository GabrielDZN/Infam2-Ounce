/* test_bones254.c -- the native twin of the lifted bone palette transform (0x5490, natives/spu/edge223_bones.h) against the lifted function.
 *
 *   test_bones254 caps <dir> <mutants per state> <seed> [maxfiles]
 *       every <dir>/5490_*.cap (an entry state captured from a job replay): the state itself, <n> mutants of it (words of the store lines the lifted
 *       function reads: bit flips, special floats, perturbed floats, random words; the argument registers), and <n> float storms (every word of the
 *       store lines read set to a special float -- zero, negative zero, denormals, one, FLT_MAX, the SPU's extended-range exponent 255, what the host
 *       calls Inf and NaN -- or a random word)
 *   test_bones254 bench <dir> <passes>
 *       time stamp counter cycles of the lifted function and of the native over the recorded states (the best of <passes> for each state, the store copied
 *       outside the timed call; the call out's own register stores, drain and reloads are not in either figure)
 *   test_bones254 random <count> <seed>
 *       states built from nothing: a palette of <n> matrices, the pointer chain the function follows, the two constant tables; every float drawn from
 *       the special values or random bits, or (half of the cases) only ordinary floats, which keeps the speculative float runs of the function accepted
 *
 * Compared after each call: the whole 256 KB local store and r10, r12 .. r19 (what the driver reloads). The lifted function runs with and without its
 * speculative float runs (g_spu_spec_cap 64 and 0), the native likewise; all four results must be the same. Exit status 0 only if no case differs. */
#define _GNU_SOURCE
#include <dirent.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <immintrin.h>
#include <time.h>
#include <x86intrin.h>

#include "spu_context.h"
#include "spu_helpers.h"

#define NOINL __attribute__((noinline))
#include "edge223_bones.h"

extern void ref_00005490(spu_context* ctx);
uint32_t g_rl[16384];
int g_rl_n, g_rl_on;

static uint64_t rs = 0x2545F4914F6CDD1Dull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }

enum { CASE_TIME_LIMIT_US = 300000, MAX_BONES_IN_RANDOM_STATE = 200, PALETTE_BASE = 0x4000, POSE_BASE = 0x6000, TABLE_BASE = 0x7000, RECORD_BASE = 0x7100 };

static const uint32_t k_special[] = { 0x00000000, 0x80000000, 0x3F800000, 0xBF800000, 0x00000001, 0x007FFFFF, 0x80000001, 0x7F7FFFFF, 0xFF7FFFFF,
                                      0x7F800000, 0xFF800000, 0x7FFFFFFF, 0xFFFFFFFF, 0x7E800000, 0x01000000, 0x5B800000, 0x40000000, 0x3F000000,
                                      0x3A360B60, 0x38D1B717, 0x0000FFFF, 0xFFFF0000, 0x00800000, 0x807FFFFF, 0x7FC00000, 0x7F800001, 0x00400000 };
enum { SPECIAL_COUNT = sizeof k_special / sizeof *k_special };

static int s_only_ordinary_floats;

static uint32_t draw_ordinary_float_word(void)
{
    const uint32_t exponent = 118 + rnd() % 20;
    return (rnd() & 0x80000000u) | (exponent << 23) | (rnd() & 0x7FFFFFu);
}
static uint32_t draw_float_word(void)
{
    if (s_only_ordinary_floats) return draw_ordinary_float_word();
    switch (rnd() % 6) {
    case 0: case 1: return k_special[rnd() % SPECIAL_COUNT];
    case 2: return rnd() ^ (rnd() << 16);
    case 3: return 0x3F800000u + ((rnd() % 0x200000u) << 2) - 0x100000u;
    case 4: return (rnd() & 0x80000000u) | ((rnd() % 40u + 110u) << 23) | (rnd() & 0x7FFFFFu);
    default: return k_special[rnd() % SPECIAL_COUNT] ^ (1u << (rnd() & 31));
    }
}
static uint32_t mutate_word(uint32_t w)
{
    switch (rnd() % 7) {
    case 0: return w ^ (1u << (rnd() & 31));
    case 1: return k_special[rnd() % SPECIAL_COUNT];
    case 2: return w ^ (rnd() & 0xFFu);
    case 3: return (w & 0x80000000u) | (((w >> 23) + (rnd() % 5) - 2) & 0xFFu) << 23 | (w & 0x7FFFFFu);
    case 4: return w + (rnd() % 17) - 8;
    case 5: return rnd() ^ (rnd() << 16);
    default: return w ^ 0x80000000u;
    }
}
static void put_be32(spu_context* c, uint32_t a, uint32_t v) { c->ls_store[a & SPU_LS_MASK] = v >> 24; c->ls_store[(a + 1) & SPU_LS_MASK] = v >> 16; c->ls_store[(a + 2) & SPU_LS_MASK] = v >> 8; c->ls_store[(a + 3) & SPU_LS_MASK] = v; }
static uint32_t get_be32(const spu_context* c, uint32_t a) { return ((uint32_t)c->ls_store[a & SPU_LS_MASK] << 24) | (c->ls_store[(a + 1) & SPU_LS_MASK] << 16) | (c->ls_store[(a + 2) & SPU_LS_MASK] << 8) | c->ls_store[(a + 3) & SPU_LS_MASK]; }

static spu_context* alloc_ctx(void)
{
    spu_context* c = (spu_context*)aligned_alloc(64, (sizeof(spu_context) + 63) & ~63ull);
    if (!c) { fprintf(stderr, "out of memory\n"); exit(2); }
    memset(c, 0, sizeof *c);
    return c;
}
static void copy_ctx(spu_context* d, const spu_context* s) { memcpy(d, s, sizeof *d); d->ls = d->ls_store; }

static int load_cap(const char* path, spu_context* c)
{
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    char mg[8]; uint32_t h[8], e[3] = { 0, 0, 0 };
    int ok = fread(mg, 1, 8, f) == 8 && !memcmp(mg, "E223CAP1", 8) && fread(h, 4, 8, f) == 8;
    if (ok) { memset(c, 0, sizeof *c); ok = fread(c->gpr, 16, 128, f) == 128 && fread(c->ls_store, 1, SPU_LS_SIZE, f) == SPU_LS_SIZE && fread(e, 4, 3, f) == 3; }
    fclose(f);
    if (!ok) return 0;
    c->ls = c->ls_store;
    c->image_id = (int)h[1]; c->pc = h[3]; c->host_depth = 1;
    return 1;
}

static sigjmp_buf s_timeout;
static void on_alarm(int sig) { (void)sig; siglongjmp(s_timeout, 1); }
static void arm_timer(int on)
{
    struct itimerval t = { { 0, 0 }, { 0, on ? CASE_TIME_LIMIT_US : 0 } };
    setitimer(ITIMER_REAL, &t, NULL);
}

typedef struct { unsigned long cases, differ, timeouts, ref_spec_mismatch, native_spec_mismatch, stores_written, rows_transformed, native_runs_exact_pass; } Tally;

typedef struct { uint8_t* store; u128 r[9]; } Outcome;
static const int k_out_regs[9] = { 10, 12, 13, 14, 15, 16, 17, 18, 19 };

static int run_lifted(const spu_context* orig, int spec_cap, Outcome* out, spu_context* scratch)
{
    copy_ctx(scratch, orig);
    scratch->host_depth = 1;
    g_spu_spec_cap = spec_cap;
    if (sigsetjmp(s_timeout, 1)) { arm_timer(0); return 0; }
    arm_timer(1);
    ref_00005490(scratch);
    arm_timer(0);
    for (int i = 0; i < 9; i++) out->r[i] = scratch->gpr[k_out_regs[i]];
    out->store = scratch->ls_store;
    return 1;
}
static int run_native(const spu_context* orig, int spec_cap, Outcome* out, spu_context* scratch)
{
    copy_ctx(scratch, orig);
    g_spu_spec_cap = spec_cap;
    memset(edge_bones_spec_fail, 0, sizeof edge_bones_spec_fail);
    EdgeBonesRegs regs;
    edge_bones_5490(scratch, scratch->gpr[4], scratch->gpr[5], &regs);
    const u128* p[9] = { &regs.r10, &regs.r12, &regs.r13, &regs.r14, &regs.r15, &regs.r16, &regs.r17, &regs.r18, &regs.r19 };
    for (int i = 0; i < 9; i++) out->r[i] = *p[i];
    out->store = scratch->ls_store;
    return edge_bones_spec_fail[10] || edge_bones_spec_fail[11];
}
static int same_outcome(const Outcome* a, const Outcome* b, int* reg, uint32_t* first)
{
    *reg = -1; *first = 0;
    for (int i = 0; i < 9; i++) if (memcmp(&a->r[i], &b->r[i], 16)) { *reg = k_out_regs[i]; break; }
    int store_same = !memcmp(a->store, b->store, SPU_LS_SIZE);
    if (!store_same) for (uint32_t i = 0; i < SPU_LS_SIZE; i++) if (a->store[i] != b->store[i]) { *first = i; break; }
    return *reg < 0 && store_same;
}

static spu_context *s_lifted_a, *s_lifted_b, *s_native_a, *s_native_b;
static int check_case(const spu_context* state, Tally* t, const char* what)
{
    t->cases++;
    Outcome lifted_lean, lifted_spec, native_lean, native_spec;
    if (!run_lifted(state, 0, &lifted_lean, s_lifted_a)) { t->timeouts++; return 1; }
    if (!run_lifted(state, 64, &lifted_spec, s_lifted_b)) { t->timeouts++; return 1; }
    if (memcmp(lifted_lean.store, state->ls_store, SPU_LS_SIZE)) t->stores_written++;
    if (lifted_lean.r[6]._u32[0] != state->gpr[17]._u32[0] || lifted_lean.r[7]._u32[0] != state->gpr[18]._u32[0]) t->rows_transformed++;
    run_native(state, 0, &native_lean, s_native_a);
    if (run_native(state, 64, &native_spec, s_native_b)) t->native_runs_exact_pass++;
    int reg; uint32_t first;
    if (!same_outcome(&lifted_lean, &lifted_spec, &reg, &first)) {
        t->ref_spec_mismatch++;
        fprintf(stderr, "%s: the lifted function differs between its speculative and its lean run (register r%d, store byte 0x%05X)\n", what, reg, first);
    }
    const Outcome* natives[2] = { &native_lean, &native_spec };
    for (int k = 0; k < 2; k++) {
        if (same_outcome(&lifted_lean, natives[k], &reg, &first)) continue;
        t->differ++;
        if (t->differ <= 12)
            fprintf(stderr, "%s: native (%s) DIFFERS from the lifted function: register r%d, first store byte 0x%05X (lifted %02X native %02X)\n", what,
                    k ? "speculative" : "lean", reg, first, lifted_lean.store[first], natives[k]->store[first]);
        return 0;
    }
    return 1;
}

static void mutate_state(spu_context* c, const spu_context* orig, int storm)
{
    copy_ctx(c, orig);
    static uint32_t lines[16384];
    int nl = 0;
    spu_context* probe = alloc_ctx();
    copy_ctx(probe, orig);
    probe->host_depth = 1;
    g_spu_spec_cap = 0;
    g_rl_n = 0; g_rl_on = 1;
    if (!sigsetjmp(s_timeout, 1)) { arm_timer(1); ref_00005490(probe); arm_timer(0); }
    else arm_timer(0);
    g_rl_on = 0;
    for (int k = 0; k < g_rl_n; k++) {
        int dup = 0;
        for (int j = 0; j < nl; j++) if (lines[j] == g_rl[k]) { dup = 1; break; }
        if (!dup && nl < 16384) lines[nl++] = g_rl[k];
    }
    free(probe);
    if (!nl) return;
    if (storm) {
        const int span = 1 + rnd() % 40;
        for (int q = 0; q < nl; q++) {
            if (rnd() % 100 < 15) continue;
            for (int w = 0; w < 4; w++) if (rnd() % 2 && (rnd() % 100 < 90 || span > 20)) put_be32(c, lines[q] + 4 * w, draw_float_word());
        }
    } else {
        const int n = 1 + rnd() % 6;
        for (int m = 0; m < n; m++) {
            const uint32_t a = lines[rnd() % nl] + 4 * (rnd() % 4);
            put_be32(c, a, mutate_word(get_be32(c, a)));
        }
    }
    if (rnd() % 8 == 0) c->gpr[4]._u32[0] += 16 * (rnd() % 5) - 32;
    if (rnd() % 8 == 0) c->gpr[5]._u32[0] += 16 * (rnd() % 5) - 32;
}

static void build_random_state(spu_context* c, int bones)
{
    memset(c, 0, sizeof *c);
    c->ls = c->ls_store;
    c->host_depth = 1;
    for (uint32_t a = 0; a < SPU_LS_SIZE; a += 4) put_be32(c, a, rnd());
    const uint32_t base = 0x2000 + 16 * (rnd() % 64);
    const uint32_t constants = 0x3000 + 16 * (rnd() % 16);
    const uint32_t record = 0x3800 + 16 * (rnd() % 16);
    const uint32_t total = (uint32_t)bones * 48 + rnd() % 48;          /* r4 + 0x36 and r4 + 0x38: two halfword sizes, the matrix count is their sum / 48 */
    const uint32_t first_size = total ? rnd() % (total + 1) : 0;
    c->gpr[4]._u32[0] = record;
    put_be32(c, record + 0x34, ((rnd() & 0xFFFFu) << 16) | first_size);
    put_be32(c, record + 0x38, ((total - first_size) << 16) | (rnd() & 0xFFFFu));
    c->gpr[5]._u32[0] = base;                                          /* r5 + 28: the pointer to the constants; r5 + 12: the palette */
    put_be32(c, base + 28, constants);
    put_be32(c, base + 12, PALETTE_BASE);
    for (int i = 0; i < 12; i++) put_be32(c, constants + 112 + 4 * i, draw_float_word());
    put_be32(c, base + 0x20, POSE_BASE);
    for (int i = 0; i < 12; i++) put_be32(c, POSE_BASE + 4 * i, draw_float_word());
    for (int i = 0; i < bones * 12; i++) put_be32(c, PALETTE_BASE + 4 * i, draw_float_word());
    for (uint32_t i = 0; i < 12; i++) put_be32(c, 0xE7B0 + 4 * i, draw_float_word());
    put_be32(c, 0xE800, 0); put_be32(c, 0xE804, 0); put_be32(c, 0xE808, 0); put_be32(c, 0xE80C, rnd() % 2 ? 0x3F800000u : draw_float_word());
    put_be32(c, 0xE7B0, 0x00010203); put_be32(c, 0xE7B4, 0x10111213); put_be32(c, 0xE7B8, 0x04050607); put_be32(c, 0xE7BC, 0x14151617);
    put_be32(c, 0xE7C0, 0x08090A0B); put_be32(c, 0xE7C4, 0x18191A1B); put_be32(c, 0xE7C8, 0x0C0D0E0F); put_be32(c, 0xE7CC, 0x1C1D1E1F);
}

static int cmp_str(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }

int main(int argc, char** argv)
{
    if (argc < 4) { fprintf(stderr, "usage: %s caps <dir> <mutants> <seed> [maxfiles] | random <count> <seed>\n", argv[0]); return 2; }
    signal(SIGALRM, on_alarm);
    s_lifted_a = alloc_ctx(); s_lifted_b = alloc_ctx(); s_native_a = alloc_ctx(); s_native_b = alloc_ctx();
    spu_context* state = alloc_ctx();
    spu_context* mutant = alloc_ctx();
    Tally tally = {0};
    if (!strcmp(argv[1], "caps")) {
        const char* dir = argv[2];
        const int mutants = atoi(argv[3]);
        rs ^= (uint64_t)strtoull(argv[4], NULL, 0) * 0x9E3779B97F4A7C15ull;
        const int maxfiles = argc > 5 ? atoi(argv[5]) : 0;
        DIR* d = opendir(dir);
        if (!d) { fprintf(stderr, "cannot open %s\n", dir); return 2; }
        char** names = NULL; int count = 0, capacity = 0;
        for (struct dirent* e; (e = readdir(d));) {
            if (strncmp(e->d_name, "5490_", 5) || !strstr(e->d_name, ".cap")) continue;
            if (count == capacity) { capacity = capacity ? capacity * 2 : 64; names = (char**)realloc(names, capacity * sizeof(char*)); }
            names[count] = (char*)malloc(strlen(dir) + strlen(e->d_name) + 2);
            sprintf(names[count++], "%s/%s", dir, e->d_name);
        }
        closedir(d);
        qsort(names, count, sizeof(char*), cmp_str);
        if (maxfiles > 0 && count > maxfiles) count = maxfiles;
        for (int i = 0; i < count; i++) {
            if (!load_cap(names[i], state)) { fprintf(stderr, "unreadable %s\n", names[i]); return 2; }
            check_case(state, &tally, names[i]);
            for (int m = 0; m < mutants; m++) {
                mutate_state(mutant, state, 0);
                check_case(mutant, &tally, "mutant");
                mutate_state(mutant, state, 1);
                check_case(mutant, &tally, "storm");
            }
        }
    } else if (!strcmp(argv[1], "bench")) {
        const int passes = atoi(argv[3]);
        DIR* d = opendir(argv[2]);
        if (!d) { fprintf(stderr, "cannot open %s\n", argv[2]); return 2; }
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        const unsigned long long c0 = __rdtsc();
        double lifted_total = 0, native_total = 0;
        int states = 0;
        g_spu_spec_cap = 64;
        for (struct dirent* e; (e = readdir(d));) {
            if (strncmp(e->d_name, "5490_", 5) || !strstr(e->d_name, ".cap")) continue;
            char path[4096];
            snprintf(path, sizeof path, "%s/%s", argv[2], e->d_name);
            if (!load_cap(path, state)) continue;
            unsigned long long best_lifted = ~0ull, best_native = ~0ull;
            for (int pass = 0; pass < passes; pass++) {
                copy_ctx(s_lifted_a, state);
                s_lifted_a->host_depth = 1;
                unsigned long long a = __rdtsc();
                ref_00005490(s_lifted_a);
                unsigned long long b = __rdtsc();
                if (b - a < best_lifted) best_lifted = b - a;
                copy_ctx(s_native_a, state);
                EdgeBonesRegs regs;
                a = __rdtsc();
                edge_bones_5490(s_native_a, s_native_a->gpr[4], s_native_a->gpr[5], &regs);
                b = __rdtsc();
                if (b - a < best_native) best_native = b - a;
                __asm__ volatile("" : : "r"(&regs) : "memory");
            }
            lifted_total += (double)best_lifted;
            native_total += (double)best_native;
            states++;
        }
        closedir(d);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        const unsigned long long c1 = __rdtsc();
        const double seconds = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) * 1e-9;
        printf("test_bones254 bench: %d states, best of %d passes, per call: lifted %.0f cycles, native %.0f cycles (saved %.0f); time stamp counter %.3f GHz\n",
               states, passes, lifted_total / states, native_total / states, (lifted_total - native_total) / states, (double)(c1 - c0) / seconds * 1e-9);
        return 0;
    } else if (!strcmp(argv[1], "random")) {
        const int cases = atoi(argv[2]);
        rs ^= (uint64_t)strtoull(argv[3], NULL, 0) * 0x9E3779B97F4A7C15ull;
        for (int i = 0; i < cases; i++) {
            s_only_ordinary_floats = rnd() % 2;
            build_random_state(state, rnd() % 3 ? 1 + (int)(rnd() % MAX_BONES_IN_RANDOM_STATE) : (int)(rnd() % 3));
            check_case(state, &tally, "random");
        }
    } else {
        fprintf(stderr, "unknown mode %s\n", argv[1]);
        return 2;
    }
    printf("test_bones254 %s: %lu cases (%lu wrote the store, %lu moved the row registers, %lu of the speculative native runs fell back to the exact pass), %lu differ, %lu timed out (skipped), lifted speculative-vs-lean mismatches %lu\n",
           argv[1], tally.cases, tally.stores_written, tally.rows_transformed, tally.native_runs_exact_pass, tally.differ, tally.timeouts, tally.ref_spec_mismatch);
    return tally.differ || tally.ref_spec_mismatch ? 1 : 0;
}
