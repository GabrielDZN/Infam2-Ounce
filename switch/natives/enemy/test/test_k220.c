/* test_k220.c -- the generated natives of the ray query (220's 0x7470, 213's 0x10C88: job213_220_native.c + job220_k_7470.inc / job213_k_10C88.inc) against
 * the lifted function.
 *
 *   test_k220 cap <dir> <mutants per state> <seed> [maxfiles]   every <dir>/<image>_<addr>_*.cap (an entry state captured from a job replay by cap220.c): the
 *                                                state itself and <n> mutants of it (words of the local store the lifted function reads, of the DMA data it
 *                                                is served, of the register arguments), native vs lifted
 *   test_k220 aim <dir> ...                      the pointer arguments and read words aimed at the constant pool, native vs lifted
 *   test_k220 bench <dir> <passes> [maxfiles]    time of the lifted function and of the native over the captured states
 *   test_k220 check <dir> <maxfiles>             the native's own check run (PS3_NATIVE_J220_K=2) through j220k_entry on the states
 *   test_k220 pair <dir> <dmadir> <maxfiles>     the lifted function on the unmutated states: its DMA requests must be a contiguous run of the recording's GETs
 *
 * The runtime is a model (this file): channel writes log (channel, value) and a GET copies the bytes the recording served (<dmadir>/220_<n>.dma, matched by
 * effective address, in order; synthetic bytes where the recording has none), a tag wait completes at once, a drain logs its pc, the sort's comparison
 * callback is a deterministic function that also scribbles every volatile register (the lifted callee may). Compared after each call: r0, r1, r3, r80..r127,
 * the 256 KB local store, pc, the call-bracket state (host_depth, image_id, int_enable, mfc fields), the channel log, and the drain pcs
 * of every call except the inlined ones (their drains are not made). A native that declines must have changed nothing at all. x86-64 AVX2, MXCSR round-to-zero + flush-to-zero. */
#define _GNU_SOURCE
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <immintrin.h>
#include <signal.h>
#include <setjmp.h>
#include <sys/time.h>

#include "spu_context.h"
#include "spu_helpers.h"

/* ---------------------------------------------------------------- the runtime model */
static sigjmp_buf g_jb;
static volatile int g_armed;
static unsigned long g_deep;
static int g_reg_n;
int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*)) { (void)image_id; (void)addr; (void)fn; g_reg_n++; return 0; }
volatile int g_spu_direct = 1;
volatile int g_spu_const_bi = 1;      /* the constant-target indirect branches inside a lifted function are taken inline (what the title runs with) */
volatile int g_spu_jobrec_mode = 0;
uint8_t g_spu_stack_reset_hint[1024];
uint32_t g_spu_depth_max_pub = 1000;
int g_spu_drain_inline = 0, g_spu_fastch = 0, g_spu_rdch_inline = 0, g_spu_wrch_inline = 0;
int g_h_stop;
void spu_halt(void* c) { (void)c; fprintf(stderr, "spu_halt reached\n"); abort(); }
void spu_stop(void* c) { (void)c; fprintf(stderr, "spu_stop reached\n"); abort(); }
void spu_wrch_cmd_fast(spu_context* c, uint32_t v) { (void)c; (void)v; abort(); }
void spu_wrch_tagupd_fast(spu_context* c, uint32_t v) { (void)c; (void)v; abort(); }

uint32_t g_rl[16384];
int g_rl_n, g_rl_on;

typedef struct { uint32_t cmd, lsa, ea, size; const uint8_t* data; } Get;
static Get* g_gets; static int g_nget; static uint8_t* g_dmabuf;
static uint64_t g_oplog[1 << 16]; static int g_opn;
static uint32_t g_drlog[1 << 14]; static int g_drn;
static unsigned g_icn, g_getcur;
static uint32_t g_tagdone;
static int g_log_on = 1;

static uint8_t synth_byte(uint64_t ea) { uint64_t x = ea * 0x9E3779B97F4A7C15ull; x ^= x >> 29; x *= 0xBF58476D1CE4E5B9ull; return (uint8_t)(x >> 24); }
static void serve_get(spu_context* ctx, uint32_t lsa, uint32_t ea, uint32_t size)
{
    const Get* g = 0;
    for (int pass = 0; pass < 2 && !g; pass++)
        for (int i = pass ? 0 : (int)g_getcur; i < g_nget; i++)
            if ((g_gets[i].cmd & 0xF8) == 0x40 && ea >= g_gets[i].ea && (uint64_t)ea + size <= (uint64_t)g_gets[i].ea + g_gets[i].size) { g = &g_gets[i]; g_getcur = (unsigned)i + 1; break; }
    if (size > 0x4000) size = 0x4000;
    for (uint32_t i = 0; i < size; i++) ctx->ls[(lsa + i) & SPU_LS_MASK] = g ? g->data[ea - g->ea + i] : synth_byte((uint64_t)ea + i);
}
void (spu_wrch)(spu_context* ctx, uint32_t ch, u128 v)
{
    const uint32_t w = v._u32[0];
    if (g_log_on && g_opn < (1 << 16)) g_oplog[g_opn++] = ((uint64_t)ch << 32) | w;
    switch (ch) {
    case MFC_LSA: ctx->mfc_lsa = w; break;
    case MFC_EAH: ctx->mfc_eah = w; break;
    case MFC_EAL: ctx->mfc_eal = w; break;
    case MFC_Size: ctx->mfc_size = w; break;
    case MFC_TagID: ctx->mfc_tag = w; break;
    case MFC_Cmd:
        if ((w & 0xF8) == 0x40) { serve_get(ctx, ctx->mfc_lsa, ctx->mfc_eal, ctx->mfc_size); g_tagdone |= 1u << (ctx->mfc_tag & 31u); }
        break;
    case MFC_WrTagMask: ctx->mfc_tag_mask = w; break;
    case MFC_WrTagUpdate: ctx->mfc_tag_status = g_tagdone & ctx->mfc_tag_mask; break;
    default: break;
    }
}
u128 (spu_rdch)(spu_context* ctx, uint32_t ch)
{
    u128 r; memset(&r, 0, sizeof r);
    if (ch == MFC_RdTagStat) r._u32[0] = ctx->mfc_tag_status;
    if (g_log_on && g_opn < (1 << 16)) g_oplog[g_opn++] = ((uint64_t)(ch | 0x100) << 32) | r._u32[0];
    return r;
}
void (spu_drain_call)(spu_context* ctx, uint32_t pc)
{
    if (g_drn < (1 << 14)) g_drlog[g_drn++] = pc;
    if (ctx->host_depth > 150 && g_armed) { g_armed = 0; g_deep++; siglongjmp(g_jb, 1); }      /* a runaway recursion of the sort (the engine's depth guard halts the job): the case is abandoned */
}
/* the sort's comparison callback: a function of the two pointers' first words; every volatile register is scribbled (SPU ABI: r2, r3..r79 are the callee's) */
void spu_indirect_branch(spu_context* ctx)
{
    const uint32_t a = ctx->gpr[3]._u32[0] & SPU_LS_MASK & ~3u, b = ctx->gpr[4]._u32[0] & SPU_LS_MASK & ~3u;
    uint32_t wa = 0, wb = 0;
    for (int i = 0; i < 4; i++) { wa = (wa << 8) | ctx->ls[(a + i) & SPU_LS_MASK]; wb = (wb << 8) | ctx->ls[(b + i) & SPU_LS_MASK]; }
    const uint32_t res = wa > wb ? 1u : wa < wb ? 0xFFFFFFFFu : 0u;
    uint32_t h = 0x9E3779B9u * (ctx->pc + 7u) + ctx->gpr[3]._u32[0] * 40503u + ctx->gpr[4]._u32[0] * 2654435761u + ctx->gpr[0]._u32[0] + (uint32_t)(++g_icn & 0u);   /* (a function of the state alone: the check run calls it twice) */
    for (int r = 2; r < 80; r++) { h = h * 1664525u + 1013904223u; for (int k = 0; k < 4; k++) ctx->gpr[r]._u32[k] = h ^ (uint32_t)(k * 0x01010101u); }
    for (int k = 0; k < 4; k++) ctx->gpr[3]._u32[k] = res;
    ctx->pc = ctx->gpr[0]._u32[0];
}

int jobmod_8fd02a060da4_ef430_cull_twin(spu_context* c, uint32_t l) { (void)c; (void)l; abort(); }
int jobmod_cbb4b5c85d75_e59f8_cull_twin(spu_context* c, uint32_t l) { (void)c; (void)l; abort(); }
static unsigned long g_bails;
static int g_bail_nodes[256], g_bail_n;
static void bail_note(int node) { g_bails++; int i; for (i = 0; i < g_bail_n; i++) if (g_bail_nodes[i] == node) return; if (g_bail_n < 256) g_bail_nodes[g_bail_n++] = node; }
#define K_BAIL(node) bail_note(node)
/* HOSTILE=1: after a call-out's callee (the native) / after the call of the same callees by the lifted function (mkref220.py --hostile), a callee-saved register may be
 * rewritten (a callee that does not restore what it saves): the native must notice every fact that this breaks and go on exactly */
static unsigned g_hn; static int g_hostile = -1;
void k_hostile(spu_context* ctx, int id)
{
    if (g_hostile < 0) g_hostile = getenv("HOSTILE") != 0;
    if (!g_hostile || id == 0x91B8 || id == 0x123F8) return;             /* (the DMA wrapper is called ~70 times a job and no fact depends on it) */
    uint32_t h = 0x9E3779B9u * (++g_hn) + 0x7F4A7C15u; h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12;
    if (h % 5) return;
    /* only registers the callee's closure may write (the model of the generated code: a lifted callee changes nothing else): 0x5EE0's closure writes r0..r86; 0x55C0 reaches a game callback: any */
    static const int regs_leaf[8] = { 80, 81, 84, 86, 82, 72, 85, 83 }, regs_any[8] = { 80, 81, 84, 86, 110, 112, 72, 85 };
    const int r = (id == 0x55C0 || id == 0xEE80 ? regs_any : regs_leaf)[(h >> 8) & 7];
    for (int k = 0; k < 4; k++) ctx->gpr[r]._u32[k] ^= (h >> 16) % 3 == 0 ? 0x10u : (h >> 16) % 3 == 1 ? 0x100u : 0x00010203u;
}
#define K_PRE_NOTE_HOOK 1
static int g_pre_lines[64], g_pre_n;
void k_pre_note(int line) { int i; for (i = 0; i < g_pre_n; i++) if (g_pre_lines[i] == line) return; if (g_pre_n < 64) g_pre_lines[g_pre_n++] = line; }
#include "job213_220_native.c"

#include "calloutpcs.h"
extern void ref220_00007470(spu_context* ctx);
extern void ref213_00010C88(spu_context* ctx);
extern void ref220_000091B8(spu_context* ctx);
extern void ref220_00005EE0(spu_context* ctx);
extern void ref220_000055C0(spu_context* ctx);
extern void ref213_000123F8(spu_context* ctx);
extern void ref213_0000F7A0(spu_context* ctx);
extern void ref213_0000EE80(spu_context* ctx);
void jobmod_cbb4b5c85d75_e59f8_spu_func_00007470(spu_context* ctx) { ref220_00007470(ctx); }
void jobmod_cbb4b5c85d75_e59f8_spu_func_000091B8(spu_context* ctx) { ref220_000091B8(ctx); k_hostile(ctx, 0x91B8); }
void jobmod_cbb4b5c85d75_e59f8_spu_func_00005EE0(spu_context* ctx) { ref220_00005EE0(ctx); k_hostile(ctx, 0x5EE0); }
void jobmod_cbb4b5c85d75_e59f8_spu_func_000055C0(spu_context* ctx) { ref220_000055C0(ctx); k_hostile(ctx, 0x55C0); }
void jobmod_8fd02a060da4_ef430_spu_func_00010C88(spu_context* ctx) { ref213_00010C88(ctx); }
void jobmod_8fd02a060da4_ef430_spu_func_000123F8(spu_context* ctx) { ref213_000123F8(ctx); k_hostile(ctx, 0x123F8); }
void jobmod_8fd02a060da4_ef430_spu_func_0000F7A0(spu_context* ctx) { ref213_0000F7A0(ctx); k_hostile(ctx, 0xF7A0); }
void jobmod_8fd02a060da4_ef430_spu_func_0000EE80(spu_context* ctx) { ref213_0000EE80(ctx); k_hostile(ctx, 0xEE80); }

static int g_id = K_ID_220_7470;
static void (*g_ref)(spu_context*) = ref220_00007470;
static const char* g_pfx = "220_7470_";
static int g_is_inlined_pc(uint32_t pc)
{
    const uint32_t* t = g_id == K_ID_220_7470 ? k_inlined_pcs_220 : k_inlined_pcs_213;
    const int n = g_id == K_ID_220_7470 ? (int)K_NINLINEDPCS_220 : (int)K_NINLINEDPCS_213;
    for (int i = 0; i < n; i++) if (t[i] == pc) return 1;
    return 0;
}

static uint64_t rs = 0x2545F4914F6CDD1Dull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

static spu_context* alloc_ctx(void)
{
    spu_context* c = (spu_context*)aligned_alloc(64, (sizeof(spu_context) + 63) & ~63ull);
    if (!c) { fprintf(stderr, "out of memory\n"); exit(2); }
    memset(c, 0, sizeof *c);
    return c;
}
static void copy_ctx(spu_context* d, const spu_context* s) { memcpy(d, s, sizeof *d); d->ls = d->ls_store; }

static int load_cap(const char* path, spu_context* c, int* seq)
{
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    char mg[8]; uint32_t h[8];
    int ok = fread(mg, 1, 8, f) == 8 && !memcmp(mg, "J220CAP1", 8) && fread(h, 4, 8, f) == 8;
    if (ok) { memset(c, 0, sizeof *c); ok = fread(c->gpr, 16, 128, f) == 128 && fread(c->ls_store, 1, SPU_LS_SIZE, f) == SPU_LS_SIZE; }
    fclose(f);
    if (!ok) return 0;
    c->ls = c->ls_store;
    c->image_id = (int)h[1]; c->resident_ovl = (int)h[2]; c->pc = h[3]; c->host_depth = h[4]; c->int_enable = (int)h[5];
    if (seq) *seq = (int)h[6];
    return 1;
}
static char* g_dmadir;
static void load_dma(int seq)
{
    free(g_gets); free(g_dmabuf); g_gets = 0; g_dmabuf = 0; g_nget = 0;
    if (!g_dmadir) return;
    char p[600]; snprintf(p, sizeof p, "%s/220_%05d.dma", g_dmadir, seq);
    FILE* f = fopen(p, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END); const long n = ftell(f); fseek(f, 0, SEEK_SET);
    g_dmabuf = (uint8_t*)malloc((size_t)n + 16);
    if (fread(g_dmabuf, 1, (size_t)n, f) != (size_t)n) { fclose(f); return; }
    fclose(f);
    int cnt = 0; for (long o = 0; o + 16 <= n;) { uint32_t sz; memcpy(&sz, g_dmabuf + o + 12, 4); o += 16 + sz; cnt++; }
    g_gets = (Get*)calloc((size_t)cnt, sizeof(Get));
    long o = 0; int i = 0;
    while (o + 16 <= n && i < cnt) {
        uint32_t h[4]; memcpy(h, g_dmabuf + o, 16);
        g_gets[i] = (Get){ h[0], h[1], h[2], h[3], g_dmabuf + o + 16 };
        o += 16 + h[3]; i++;
    }
    g_nget = i;
}

static int cmp_str(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }
static char** list_caps(const char* dir, int* n, int maxn)
{
    char** v = NULL; int cnt = 0, cap = 0;
    DIR* d = opendir(dir);
    if (!d) { fprintf(stderr, "cannot open %s\n", dir); exit(2); }
    struct dirent* e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, g_pfx, strlen(g_pfx)) || !strstr(e->d_name, ".cap")) continue;
        if (cnt == cap) { cap = cap ? cap * 2 : 64; v = (char**)realloc(v, cap * sizeof(char*)); }
        char* p = (char*)malloc(strlen(dir) + strlen(e->d_name) + 2);
        sprintf(p, "%s/%s", dir, e->d_name);
        v[cnt++] = p;
    }
    closedir(d);
    qsort(v, cnt, sizeof(char*), cmp_str);
    if (maxn > 0 && cnt > maxn) cnt = maxn;
    *n = cnt;
    return v;
}

static int (*g_nat_fn)(spu_context*);
static void run_begin(void) { g_opn = 0; g_drn = 0; g_icn = 0; g_getcur = 0; g_tagdone = 0; g_hn = 0; }

static int same_abi(const spu_context* a, const spu_context* b, int* reg, int* lsd, uint32_t* lsfirst)
{
    *reg = -1;
    static int allregs = -1;
    if (allregs < 0) allregs = getenv("ABIREGS") == 0;           /* every register is compared (the memory-resident form leaves all 128 as the lifted code does); ABIREGS=1: only r0 r1 r3 r80..r127 (the promoted form) */
    for (int r = 0; r < 128 && *reg < 0; r++) if ((allregs || r < 2 || r == 3 || r >= 80) && memcmp(&a->gpr[r], &b->gpr[r], 16)) *reg = r;
    *lsd = 0; *lsfirst = 0;
    if (memcmp(a->ls_store, b->ls_store, SPU_LS_SIZE)) {
        *lsd = 1;
        for (uint32_t i = 0; i < SPU_LS_SIZE; i++) if (a->ls_store[i] != b->ls_store[i]) { *lsfirst = i; break; }
    }
    return *reg < 0 && !*lsd && a->pc == b->pc;
}
static int same_state(const spu_context* a, const spu_context* b)
{
    return a->host_depth == b->host_depth && a->image_id == b->image_id && a->int_enable == b->int_enable && a->mfc_lsa == b->mfc_lsa && a->mfc_eal == b->mfc_eal &&
           a->mfc_eah == b->mfc_eah && a->mfc_size == b->mfc_size && a->mfc_tag == b->mfc_tag && a->mfc_tag_mask == b->mfc_tag_mask && a->mfc_tag_status == b->mfc_tag_status;
}
static int unchanged(const spu_context* a, const spu_context* orig)
{
    return !memcmp(a->gpr, orig->gpr, sizeof a->gpr) && !memcmp(a->ls_store, orig->ls_store, SPU_LS_SIZE) && a->pc == orig->pc && same_state(a, orig);
}

static const uint32_t k_special[] = { 0x00000000, 0x80000000, 0x3F800000, 0xBF800000, 0x00000001, 0x007FFFFF, 0x80000001, 0x7F7FFFFF, 0xFF7FFFFF,
                                      0x7F800000, 0xFF800000, 0x7FFFFFFF, 0xFFFFFFFF, 0x7E800000, 0x01000000, 0x5B800000, 0x40000000, 0x3F000000,
                                      0x0000FFFF, 0xFFFF0000, 0x00000010, 0x00000100, 0x00000001, 0x00000002, 0x000003FF, 0x00000400 };
static uint32_t g_pool_lo, g_pool_hi;      /* the pool region the aimed words point at */
static uint32_t mutate_word(uint32_t w)
{
    switch (rnd() % 10) {
    case 0: return w ^ (1u << (rnd() & 31));
    case 1: return k_special[rnd() % (sizeof k_special / sizeof *k_special)];
    case 2: return w ^ (rnd() & 0xFFu);
    case 3: return (w & 0x80000000u) | (((w >> 23) + (rnd() % 5) - 2) & 0xFFu) << 23 | (w & 0x7FFFFFu);
    case 4: return w + (rnd() % 17) - 8;
    case 5: return rnd() ^ (rnd() << 16);
    case 7: case 8: return g_pool_lo + 16u * (rnd() % 24) - 48u + (rnd() & 12u);       /* an address in or next to the constant pool */
    case 9: return (w & 0xFFFFu) | (rnd() & 0x30000u);
    default: return w ^ 0x80000000u;
    }
}
static void put_be32(spu_context* c, uint32_t a, uint32_t v) { c->ls[a] = v >> 24; c->ls[a + 1] = v >> 16; c->ls[a + 2] = v >> 8; c->ls[a + 3] = v; }
static uint32_t get_be32(const spu_context* c, uint32_t a) { return ((uint32_t)c->ls[a] << 24) | (c->ls[a + 1] << 16) | (c->ls[a + 2] << 8) | c->ls[a + 3]; }

typedef struct { unsigned long cases, took, declined, differ, decl_changed, trunc; unsigned long kinds[8]; unsigned long long ops_native, ops_lifted; } Tally;

static int g_verbose;
/* a mutated state can ask for billions of iterations: a run (lifted or native) that takes more than 60 ms is abandoned and the case does not count */
static void on_alarm(int s) { (void)s; if (g_armed) { g_armed = 0; siglongjmp(g_jb, 1); } }
static void arm(int on)
{
    struct itimerval it; memset(&it, 0, sizeof it);
    static long us = -1;
    if (us < 0) { const char* e = getenv("CASE_MS"); us = (e && atoi(e) > 0 ? atoi(e) : 60) * 1000L; }       /* CASE_MS: the time a case may take, default 60 ms */
    if (on) { it.it_value.tv_sec = us / 1000000; it.it_value.tv_usec = us % 1000000; }
    g_armed = on;
    setitimer(ITIMER_REAL, &it, 0);
}
static unsigned long g_timeouts;
static void run_one2(const spu_context* orig, spu_context* a, spu_context* b, Tally* t, const char* tag, int kind);
static void run_one(const spu_context* orig, spu_context* a, spu_context* b, Tally* t, const char* tag, int kind)
{
    if (sigsetjmp(g_jb, 1)) { g_timeouts++; _mm_setcsr(0xE040u | 0x1F80u); return; }       /* (leaving a signal handler by longjmp leaves the default MXCSR: round to nearest) */
    signal(SIGALRM, on_alarm);
    arm(1);
    run_one2(orig, a, b, t, tag, kind);
    arm(0);
}
static void run_one2(const spu_context* orig, spu_context* a, spu_context* b, Tally* t, const char* tag, int kind)
{
    copy_ctx(a, orig); copy_ctx(b, orig);
    g_rl_on = 0;
    _mm_setcsr(0xE040u | 0x1F80u);
    run_begin(); g_ref(b);
    b->pc = b->gpr[0]._u32[0];
    const int ob = g_opn, db = g_drn;
    if (g_verbose) { fprintf(stderr, "%s: lifted run: %d channel ops, %d drains, r3 = %08X; drains:", tag, ob, db, b->gpr[3]._u32[0]); for (int i = 0; i < db && i < 40; i++) fprintf(stderr, " %X", g_drlog[i]); fprintf(stderr, "\n"); }
    static uint64_t lops[1 << 16]; static uint32_t ldr[1 << 14];
    memcpy(lops, g_oplog, sizeof(uint64_t) * (size_t)g_opn); memcpy(ldr, g_drlog, sizeof(uint32_t) * (size_t)g_drn);
    run_begin(); const int took = g_nat_fn(a);
    t->cases++; t->kinds[kind & 7]++;
    if (!took) {
        t->declined++;
        if (!unchanged(a, orig) || g_opn != 0 || g_drn != 0) { t->decl_changed++; if (t->decl_changed <= 5) fprintf(stderr, "%s: the native declined but changed the context (ops %d drains %d)\n", tag, g_opn, g_drn); }
        return;
    }
    t->took++;
    a->pc = a->gpr[0]._u32[0];
    int reg, lsd; uint32_t lf;
    int bad = !same_abi(a, b, &reg, &lsd, &lf) || !same_state(a, b);
    const int trunc = ob >= (1 << 16) || g_opn >= (1 << 16) || db >= (1 << 14) || g_drn >= (1 << 14);       /* (a log that hit its cap is not compared: only the final state is) */
    if (trunc) t->trunc++;
    int opd = !trunc && ((g_opn != ob) || memcmp(g_oplog, lops, sizeof(uint64_t) * (size_t)g_opn));
    /* the drains: the lifted run's drains at call-out sites, in order, are the native's drains */
    uint32_t fl[1 << 14]; int nf = 0;
    for (int i = 0; i < db; i++) if (!g_is_inlined_pc(ldr[i])) fl[nf++] = ldr[i];
    int drd = !trunc && ((nf != g_drn) || memcmp(fl, g_drlog, sizeof(uint32_t) * (size_t)g_drn));
    t->ops_native += (unsigned long long)g_opn; t->ops_lifted += (unsigned long long)ob;
    if (bad || opd || drd) {
        if (++t->differ <= 8) fprintf(stderr, "%s (kind %d): DIFFER: register r%d, local store %s (first byte 0x%05X: native %02X lifted %02X), pc %x/%x, call state %s, channel ops %s (%d/%d), drains (inlined calls excepted) %s (%d/%d)\n",
                                       tag, kind, reg, lsd ? "differs" : "same", lf, a->ls_store[lf], b->ls_store[lf], a->pc, b->pc, same_state(a, b) ? "same" : "differs",
                                       opd ? "DIFFER" : "same", g_opn, ob, drd ? "DIFFER" : "same", g_drn, nf);
    }
}

int main(int argc, char** argv)
{
    if (argc < 3) { fprintf(stderr, "usage: test_k220 cap|aim|bench|check|pair <dir> ...\n"); return 2; }
    const char* mode = argv[1]; const char* dir = argv[2];
    g_dmadir = getenv("DMADIR");
    g_verbose = getenv("TVERB") != 0;
    { const char* kn = getenv("KERNEL"); if (kn && !strcmp(kn, "213")) { g_id = K_ID_213_10C88; g_ref = ref213_00010C88; g_pfx = "213_10C88_"; } }
    g_pool_lo = g_id == K_ID_220_7470 ? 0x9E50u : 0x13880u; g_pool_hi = g_pool_lo + 0x100;
    j220_plane_configure();
    j220_plane_start();
    j220k_select_form();
    g_nat_fn = k_fn[g_id].native;
    _mm_setcsr(0xE040u | 0x1F80u);
    rs ^= (argc > 4 ? strtoull(argv[4], 0, 0) : 1) * 0x9E3779B97F4A7C15ull;
    spu_context* orig = alloc_ctx(); spu_context* a = alloc_ctx(); spu_context* b = alloc_ctx();
    int nf; char** files = list_caps(dir, &nf, argc > 5 ? atoi(argv[5]) : 0);
    if (!nf) { fprintf(stderr, "no %s*.cap files in %s\n", g_pfx, dir); return 2; }
    if (!strcmp(mode, "cap")) {
        const unsigned nmut = argc > 3 ? (unsigned)atoi(argv[3]) : 20;
        Tally t; memset(&t, 0, sizeof t);
        for (int i = 0; i < nf; i++) {
            int seq = 0;
            if (!load_cap(files[i], orig, &seq)) { fprintf(stderr, "bad capture %s\n", files[i]); return 2; }
            load_dma(seq);
            run_one(orig, a, b, &t, files[i], 0);
            if (!nmut) continue;
            /* the lines the lifted function reads in this state */
            copy_ctx(b, orig); g_rl_n = 0; g_rl_on = 1; run_begin();
            if (sigsetjmp(g_jb, 1)) { g_timeouts++; _mm_setcsr(0xE040u | 0x1F80u); }                /* (a hostile callee can make even the unmutated state run away: this run is protected like the others) */
            else { signal(SIGALRM, on_alarm); arm(1); g_ref(b); arm(0); }
            g_rl_on = 0;
            static uint32_t lines[16384]; int nl = 0;
            for (int k = 0; k < g_rl_n; k++) { int dup = 0; for (int j = 0; j < nl; j++) if (lines[j] == g_rl[k]) { dup = 1; break; } if (!dup && nl < 16384) lines[nl++] = g_rl[k]; }
            if (!nl) continue;
            const int ng = g_nget;
            for (unsigned m = 0; m < nmut; m++) {
                spu_context* mu = alloc_ctx(); copy_ctx(mu, orig);
                Get* gsave = 0; uint8_t* dsave = 0;
                int kind = 0;
                const int nch = 1 + rnd() % 4;
                for (int c = 0; c < nch; c++) {
                    if (ng && (rnd() % 3) == 0 && g_gets) {                          /* a word of the data a DMA of the recording serves */
                        Get* gg = &g_gets[rnd() % (unsigned)ng];
                        if (gg->size >= 4) {
                            if (!gsave) { gsave = (Get*)malloc((size_t)ng * sizeof(Get)); memcpy(gsave, g_gets, (size_t)ng * sizeof(Get)); }
                            if (!dsave) { size_t tot = 0; for (int q = 0; q < ng; q++) tot += g_gets[q].size; dsave = (uint8_t*)malloc(tot ? tot : 1); size_t o = 0;
                                          for (int q = 0; q < ng; q++) { memcpy(dsave + o, g_gets[q].data, g_gets[q].size); g_gets[q].data = dsave + o; o += g_gets[q].size; } }
                            uint8_t* p = (uint8_t*)gg->data + (rnd() % (gg->size / 4)) * 4;
                            const uint32_t w = ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3], nw = mutate_word(w);
                            p[0] = nw >> 24; p[1] = nw >> 16; p[2] = nw >> 8; p[3] = nw;
                            kind = 3;
                        }
                    } else {
                        const uint32_t ln = lines[rnd() % nl];
                        const uint32_t wa = ln + 4 * (rnd() & 3);
                        put_be32(mu, wa, mutate_word(get_be32(mu, wa)));
                        if (!kind) kind = 1;
                    }
                }
                if (rnd() % 6 == 0) {                                             /* a register argument too */
                    const int r = (rnd() % 6 == 0) ? 1 : 3 + (int)(rnd() % 8);        /* (the stack pointer too: the native assumes it is quadword aligned) */
                    mu->gpr[r]._u32[0] = mutate_word(mu->gpr[r]._u32[0]); kind = 2;
                }
                if (m % 8 == 7) {
                    /* a zero-sign storm: about half of the zero words of the lines the function reads become -0, a few a denormal */
                    for (int q = 0; q < nl; q++)
                        for (int wd = 0; wd < 4; wd++) {
                            const uint32_t wa = lines[q] + 4 * wd;
                            if (get_be32(mu, wa) == 0 && (rnd() & 1)) put_be32(mu, wa, (rnd() & 7) ? 0x80000000u : 0x00000001u);
                        }
                    kind = 4;
                }
                run_one(mu, a, b, &t, files[i], kind);
                free(mu);
                if (gsave) { memcpy(g_gets, gsave, (size_t)ng * sizeof(Get)); free(gsave); free(dsave); gsave = 0; dsave = 0; }
            }
        }
        printf("declines by reason: entry assumptions %llu, fpcr %llu; failing entry checks at .inc lines:", s_kst[g_id].declined[KD_PRE], s_kst[g_id].declined[KD_FPCR]);
        for (int i = 0; i < g_pre_n; i++) printf(" %d", g_pre_lines[i]);
        printf("\n");
        printf("(exits from the fast copy to the exact copy: %lu, at %d different checks: nodes", g_bails, g_bail_n);
        for (int i = 0; i < g_bail_n; i++) printf(" %d", g_bail_nodes[i]);
        printf(")\n");
        printf("(runs abandoned after 60 ms: %lu, abandoned for call depth over 150: %lu; runs whose channel / drain log hit its cap, compared by final state only: %lu)\n", g_timeouts, g_deep, t.trunc);
        printf("states %d, cases %lu (state itself + mutants: kinds plain/lines/regs/dma %lu/%lu/%lu/%lu, storm %lu), native took %lu, declined %lu (changed something: %lu), DIFFER %lu; "
               "channel ops compared: %llu native, %llu lifted\n", nf, t.cases, t.kinds[0], t.kinds[1], t.kinds[2], t.kinds[3], t.kinds[4], t.took, t.declined, t.decl_changed, t.differ,
               t.ops_native, t.ops_lifted);
        return t.differ || t.decl_changed || !t.took;
    }
    if (!strcmp(mode, "aim")) {
        /* pointers aimed at the constant pool: for each state, each base argument (r3 and r1: the bases the generated code range-checks at the entry) is set so that a
         * store at offset o from it lands on the pool, for every quadword offset o up to 1536; and words the function reads become pool addresses */
        Tally t; memset(&t, 0, sizeof t);
        for (int i = 0; i < nf; i++) {
            int seq = 0;
            if (!load_cap(files[i], orig, &seq)) return 2;
            load_dma(seq);
            static const int regs[2] = { 3, 1 };
            static spu_context* tmp; if (!tmp) tmp = alloc_ctx();
            for (int k = 0; k < 2; k++)
                for (uint32_t o = 0; o <= 1536; o += 16) {
                    copy_ctx(tmp, orig);
                    tmp->gpr[regs[k]]._u32[0] = regs[k] == 1 ? g_pool_lo + o : g_pool_lo - (o > 1040 ? 1040 : o);
                    run_one(tmp, a, b, &t, files[i], 3);
                }
        }
        printf("aim: %d states x 2 bases x 97 offsets = cases %lu, native took %lu, declined %lu (changed something: %lu), DIFFER %lu\n", nf, t.cases, t.took, t.declined, t.decl_changed, t.differ);
        return t.differ || t.decl_changed;
    }
    if (!strcmp(mode, "pair")) {
        int bad = 0;
        for (int i = 0; i < nf; i++) {
            int seq = 0;
            if (!load_cap(files[i], orig, &seq)) return 2;
            load_dma(seq);
            copy_ctx(b, orig); run_begin(); g_log_on = 1; g_ref(b);
            /* the GET requests of the run, in order: (lsa, ea, size) from the channel log; they must be a contiguous run of the recording's GETs */
            uint32_t req[256][3]; int nr = 0; uint32_t lsa = 0, eal = 0, sz = 0;
            for (int k = 0; k < g_opn && nr < 256; k++) {
                const uint32_t ch = (uint32_t)(g_oplog[k] >> 32), w = (uint32_t)g_oplog[k];
                if (ch == MFC_LSA) lsa = w; else if (ch == MFC_EAL) eal = w; else if (ch == MFC_Size) sz = w;
                else if (ch == MFC_Cmd && (w & 0xF8) == 0x40) { req[nr][0] = lsa; req[nr][1] = eal; req[nr][2] = sz; nr++; }
            }
            int found = -1;
            for (int s = 0; s + nr <= g_nget && found < 0; s++) {
                int ok = 1;
                for (int k = 0; k < nr && ok; k++) ok = (g_id == K_ID_213_10C88 || g_gets[s + k].lsa == req[k][0]) && g_gets[s + k].ea == req[k][1] && g_gets[s + k].size == req[k][2];   /* (213: its buffers have other local-store addresses) */
                if (ok) found = s;
            }
            printf("state %d (recording %d): %d GET requests by the lifted run, recording has %d GETs: %s\n", i, seq, nr, g_nget, found >= 0 ? "contiguous match" : "NO MATCH");
            if (found < 0) bad++;
        }
        return bad != 0;
    }
    if (!strcmp(mode, "bench")) {
        const int passes = argc > 3 ? atoi(argv[3]) : 5;
        spu_context** st = (spu_context**)calloc(nf, sizeof *st);
        for (int i = 0; i < nf; i++) { st[i] = alloc_ctx(); if (!load_cap(files[i], st[i], 0)) return 2; }
        double tl = 0, tn = 0; unsigned long n = 0, took = 0;
        g_log_on = 0;
        for (int p = 0; p < passes; p++) {
            for (int i = 0; i < nf; i++) {
                int seq = 0; load_cap(files[i], a, &seq);
                if (p == 0 || i == 0) load_dma(seq);
                load_dma(seq);
                copy_ctx(a, st[i]); run_begin(); double t0 = now_s(); g_ref(a); tl += now_s() - t0;
                copy_ctx(a, st[i]); run_begin(); t0 = now_s(); const int r = g_nat_fn(a); tn += now_s() - t0; took += r;
                n++;
            }
        }
        printf("calls %lu: lifted %.1f us, native %.1f us (took %lu), ratio %.2f\n", n, tl / n * 1e6, tn / n * 1e6, took, tl / tn);
        return 0;
    }
    if (!strcmp(mode, "run")) {
        /* test_k220 run <dir> native|lifted <passes>: every state once per pass with one implementation, nothing compared (the coverage counts of the dynamic estimate) */
        const int native = argc > 3 && !strcmp(argv[3], "native");
        const int passes = argc > 4 ? atoi(argv[4]) : 1;
        g_log_on = 0;
        unsigned long n = 0, took = 0;
        for (int p = 0; p < passes; p++)
            for (int i = 0; i < nf; i++) {
                int seq = 0;
                if (!load_cap(files[i], a, &seq)) return 2;
                load_dma(seq);
                run_begin();
                if (native) took += (unsigned long)g_nat_fn(a); else { g_ref(a); took++; }
                n++;
            }
        printf("run %s: %lu calls, %lu taken\n", native ? "native" : "lifted", n, took);
        return 0;
    }
    if (!strcmp(mode, "check")) {
        setenv("PS3_NATIVE_J220_K", getenv("PS3_NATIVE_J220_K_CHECK_EVERY") ? "1" : "2", 1);
        unsigned long ran = 0;
        for (int i = 0; i < nf; i++) {
            int seq = 0;
            if (!load_cap(files[i], orig, &seq)) return 2;
            load_dma(seq);
            copy_ctx(a, orig); run_begin();
            ran += (unsigned long)j220k_entry(a, g_id);
        }
        kstats(g_id);
        printf("check run: %d states, native took %lu, compared %llu, differ %llu\n", nf, ran, s_kst[g_id].cmp, s_kst[g_id].bad_all);
        return s_kst[g_id].bad_all != 0 || s_kst[g_id].cmp == 0;
    }
    return 2;
}
