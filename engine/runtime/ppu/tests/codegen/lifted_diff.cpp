/* Differential harness for lifted functions: the same inputs go through the original text and through the rewritten text, and the
 * two print the same digest lines or the test fails. The digest holds everything the lifted code can observe: the register file
 * after each call, every access that left the inline range, every store-coherence callback, every call that leaves the file (a
 * stub), and the guest memory. A deterministic stream seeded by (function, call number) gives both runs the same inputs.
 * usage: lifted_diff [calls per function] [seed]    prints "<address> <digest>" per function. Built by run_tests.py. */
#define PPU_NO_INLINE_LOADS 1   /* this file DEFINES the out-of-line accessors (the lifted TU keeps the inline ones) */
#include "ppu_recomp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <sys/mman.h>
#include <unistd.h>
#include <signal.h>
#include <setjmp.h>
#include <sys/time.h>
#include <set>
#include <utility>

static const uint32_t MEMSZ = 0x00200000u;           /*  2 MB of guest memory; the inline range is [0x10000, MEMSZ - 7) */
static uint64_t g_h;                                   /* running digest */
static void mix(uint64_t v) { g_h ^= v + 0x9E3779B97F4A7C15ull + (g_h << 6) + (g_h >> 2); g_h *= 0xFF51AFD7ED558CCDull; g_h ^= g_h >> 29; }

/* ---- the runtime the lifted code links against ---- */
typedef void (*ppu_hook_body)(ppu_context*);
typedef void (*ppu_hook_fn)(ppu_context*, ppu_hook_body);
extern "C" {
uint8_t* vm_base;
int vm_inline_ok = 1;
uint32_t ppu_vm_size = 0;
uint32_t ppu_hle_inject_base = 0x20000000u;
ppu_mm_gate g_ppu_mm_gate;
static int s_armed = 1;                                /* reservations exist: the coherence slow path is live */
int* const g_spu_coh_armed = &s_armed;
static unsigned char s_bitmap[1u << 20];
unsigned char* const g_spu_coh_bitmap = s_bitmap;
unsigned char g_ppu_toc_ok[4096];
unsigned char g_ppu_st_pmap[1u << 20];
volatile uint8_t g_ppu_patch[256];
PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
PPU_THREAD_LOCAL ppu_context* g_active_ctx;

uint8_t vm_read8(uint64_t a) { const uint32_t ea = (uint32_t)a; mix(0x1100000000ull | ea); return ea < MEMSZ ? vm_base[ea] : (uint8_t)(ea * 31u); }
uint16_t vm_read16(uint64_t a) { const uint32_t ea = (uint32_t)a; mix(0x1200000000ull | ea);
    if ((uint64_t)ea + 2 <= MEMSZ) { uint16_t v; memcpy(&v, vm_base + ea, 2); return __builtin_bswap16(v); } return (uint16_t)(ea * 31u); }
uint32_t vm_read32(uint64_t a) { const uint32_t ea = (uint32_t)a; mix(0x1400000000ull | ea);
    if ((uint64_t)ea + 4 <= MEMSZ) { uint32_t v; memcpy(&v, vm_base + ea, 4); return __builtin_bswap32(v); } return ea * 31u; }
uint64_t vm_read64(uint64_t a) { const uint32_t ea = (uint32_t)a; mix(0x1800000000ull | ea);
    if ((uint64_t)ea + 8 <= MEMSZ) { uint64_t v; memcpy(&v, vm_base + ea, 8); return __builtin_bswap64(v); } return ea * 31u; }
void vm_write8(uint64_t a, uint8_t v) { const uint32_t ea = (uint32_t)a; mix(0x2100000000ull | ea); mix(v); if (ea < MEMSZ) vm_base[ea] = v; }
void vm_write16(uint64_t a, uint16_t v) { const uint32_t ea = (uint32_t)a; mix(0x2200000000ull | ea); mix(v);
    if ((uint64_t)ea + 2 <= MEMSZ) { uint16_t b = __builtin_bswap16(v); memcpy(vm_base + ea, &b, 2); } }
void vm_write32(uint64_t a, uint32_t v) { const uint32_t ea = (uint32_t)a; mix(0x2400000000ull | ea); mix(v);
    if ((uint64_t)ea + 4 <= MEMSZ) { uint32_t b = __builtin_bswap32(v); memcpy(vm_base + ea, &b, 4); } }
void vm_write64(uint64_t a, uint64_t v) { const uint32_t ea = (uint32_t)a; mix(0x2800000000ull | ea); mix(v);
    if ((uint64_t)ea + 8 <= MEMSZ) { uint64_t b = __builtin_bswap64(v); memcpy(vm_base + ea, &b, 8); } }
void ppu_store_coh_notify(uint32_t ea, uint32_t n) { mix(0x3000000000ull | ((uint64_t)n << 32) | ea); }
void ppu_store_pm_recheck(uint32_t ea, uint32_t n) { mix(0x3100000000ull | ((uint64_t)n << 32) | ea); }
void ppu_toc_write_hit(uint32_t ea, uint32_t n) { mix(0x3200000000ull | ((uint64_t)n << 32) | ea); }
int ppu_stwcx32(uint64_t, uint32_t, uint32_t) { return 1; }
int ppu_stdcx64(uint64_t, uint64_t, uint64_t) { return 1; }
void ppu_resv_line_note(uint64_t) {}
uint64_t ppu_timebase_now(void) { return 123456789ull; }
/* the compare mode's clock: every reading is past the next report, so each flush prints the counters */
unsigned long long ps3_qpc_us(void) { static unsigned long long t; return t += 11000000ull; }
int ppu_hook_register(uint32_t, ppu_hook_fn volatile*) { return 0; }
int ppu_patch_register(int) { return 0; }
void lv2_syscall(ppu_context* ctx) { mix(0x4000000000ull | (uint32_t)ctx->gpr[11]); ctx->gpr[3] = 0; }
void ps3_indirect_call(ppu_context* ctx) { mix(0x4100000000ull | (uint32_t)ctx->ctr); ctx->gpr[3] = (uint32_t)ctx->ctr * 2654435761u; }
void ps3_indirect_call_to(ppu_context* ctx, uint32_t t) { mix(0x4200000000ull | t); ctx->gpr[3] = t * 2654435761u; }
void ps3_hle_call(unsigned int nid, ppu_context* ctx) { mix(0x4300000000ull | nid); ctx->gpr[3] = nid; }
}
/* every lifted function outside the TU: generated stubs call this */
extern "C" void vd_stub_effect(ppu_context* ctx, uint32_t addr) {
    mix(0x5000000000ull | addr);
    for (int r = 3; r <= 10; r++) mix(ctx->gpr[r]);
    for (int v = 0; v < 8; v++) { uint64_t a, b; memcpy(&a, &ctx->vr[v], 8); memcpy(&b, (uint8_t*)&ctx->vr[v] + 8, 8); mix(a); mix(b); }
    ctx->gpr[3] = (ctx->gpr[3] * 0x9E3779B97F4A7C15ull) ^ addr;
}

/* ---- inputs ---- */
static uint64_t s_rng;
static uint64_t rnd(void) { s_rng ^= s_rng >> 12; s_rng ^= s_rng << 25; s_rng ^= s_rng >> 27; return s_rng * 0x2545F4914F6CDD1Dull; }
static uint32_t rnd32(void) { return (uint32_t)(rnd() >> 24); }
static uint32_t operand(void) {
    const uint32_t r = rnd32(), pick = rnd32() % 24;
    const uint32_t sign = r & 0x80000000u, frac = r & 0x007FFFFFu;
    switch (pick) {
    case 0: return sign;
    case 1: return sign | frac;
    case 2: return sign | 0x7F800000u;
    case 3: return sign | 0x7FC00000u | frac;
    case 4: return sign | 0x7F800000u | (frac | 1u) >> 1;
    case 5: return sign | 0x7F7FFFFFu;
    case 6: return sign | 0x00800000u | (frac & 0xFF);
    case 7: return sign | ((1u + rnd32() % 40) << 23) | frac;
    case 8: return sign | ((200u + rnd32() % 54) << 23) | frac;
    case 9: return sign | 0x4F000000u | (rnd32() & 3);
    case 10: return rnd32();
    default: return sign | ((120u + rnd32() % 16) << 23) | frac;   /* ordinary numbers dominate, as in game data */
    }
}
static uint32_t ptr16(void) { return (0x10000u + rnd32() % (MEMSZ - 0x30000u)) & ~15u; }
static void put_be32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint64_t memhash(void) {
    uint64_t h = 1469598103934665603ull; const uint64_t* p = (const uint64_t*)vm_base;
    for (uint32_t i = 0; i < MEMSZ / 8; i++) { h ^= p[i]; h *= 1099511628211ull; h ^= h >> 31; }
    return h;
}
static void fill_memory(void) {
    for (uint32_t ea = 0; ea < MEMSZ; ea += 4) {
        const uint32_t k = rnd32() % 100;
        put_be32(vm_base + ea, k < 35 ? ptr16() : k < 75 ? operand() : k < 90 ? rnd32() % 4096 : rnd32());
    }
}
/* the same pointers, with small numbers where the other image has operands: loops counted by a loaded word end */
static void fill_small_memory(void) {
    for (uint32_t ea = 0; ea < MEMSZ; ea += 4) {
        const uint32_t k = rnd32() % 100;
        put_be32(vm_base + ea, k < 30 ? ptr16() : k < 45 ? operand() : rnd32() % 4);
    }
}
static void setup_runtime(void) {
    /* the raw 16-byte vector accesses of the lifted code (vm_raw_ld16 / vm_raw_st16) are unchecked, as on the console, so the whole 32-bit
     * guest space exists here (untouched pages read as zero and cost nothing); only the first MEMSZ bytes are hashed, and every ACCESS
     * outside the inline range of the scalar accessors goes through the logging ones above */
    vm_base = (uint8_t*)mmap(0, (1ull << 32) + 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (vm_base == MAP_FAILED) { perror("mmap"); exit(2); }
    g_ppu_mm_gate.vb = vm_base; g_ppu_mm_gate.span = MEMSZ - 0x10007u; g_ppu_mm_gate.poll = ppu_hle_inject_base + 0x2008u;
    for (uint32_t pg = 0; pg < (1u << 20); pg++) g_ppu_st_pmap[pg] = ((pg * 2654435761u) >> 13) % 4 ? 1 : 0;   /* a quarter of the pages: the slow store path */
    for (uint32_t i = 0; i < (1u << 20); i++) s_bitmap[i] = ((i * 2246822519u) >> 11) % 16 == 0 ? (unsigned char)(0x10 << (i & 3)) : 0;   /* some lines look reserved */
}
static void random_ctx(ppu_context* c) {
    memset(c, 0, sizeof *c);
    for (int r = 0; r < 32; r++) {
        const uint32_t k = rnd32() % 10;
        c->gpr[r] = k < 4 ? ptr16() : k < 6 ? (ptr16() | (rnd32() & 12)) : k < 8 ? rnd32() % 0x1000 : rnd();
        c->fpr[r] = 0; { uint64_t b = rnd(); if (rnd32() % 2) { const uint32_t f = operand(); float x; memcpy(&x, &f, 4); double d = x; memcpy(&b, &d, 8); } memcpy(&c->fpr[r], &b, 8); }
    }
    c->gpr[1] = (MEMSZ - 0x20000u + (rnd32() % 0x8000u)) & ~15u;
    if (rnd32() % 3 == 0) c->gpr[1] = ((c->gpr[1] & ~0xFFFull) + ((rnd32() % 9) << 4)) - 0x40u;   /* frames across a page edge */
    c->gpr[2] = 0x009DB730u;                            /* the TOC the lifted code expects */
    for (int v = 0; v < 32; v++) for (int l = 0; l < 4; l++) put_be32((uint8_t*)&c->vr[v] + 4 * l, operand());
    c->cr = rnd32(); c->lr = rnd32() & ~3u; c->ctr = ptr16(); c->xer = rnd32() & 0xE0000000u; c->fpscr = 0;
    c->vscr = ((rnd32() & 1) ? 0x10000u : 0u) | ((rnd32() & 1) ? 1u : 0u);
}
static void digest_ctx(const ppu_context* c) {
    for (int i = 0; i < 32; i++) mix(c->gpr[i]);
    for (int i = 0; i < 32; i++) { uint64_t b; memcpy(&b, &c->fpr[i], 8); mix(b); }
    for (int i = 0; i < 32; i++) { uint64_t a, b; memcpy(&a, &c->vr[i], 8); memcpy(&b, (const uint8_t*)&c->vr[i] + 8, 8); mix(a); mix(b); }
    mix(c->cr); mix(c->lr); mix(c->ctr); mix(c->xer); mix(c->fpscr); mix(c->vscr);
}

#include "declarations.inc"
struct Entry { uint32_t addr; void (*fn)(ppu_context*); };
static const Entry kTable[] = {
#include "table.inc"
    {0, 0}
};

/* A call that runs past its time (a loop counted by a random word) is left with a jump. The first run lists those calls and the
 * second leaves the same ones out; memory is put back before every call, so a left-out call changes no later one. */
static const long kMicrosecondsPerCall = 100000, kPatience = 50;
static sigjmp_buf s_too_long;
static uint32_t g_current;
static void on_alarm(int) { siglongjmp(s_too_long, 1); }
static void call_timer(long us) {
    struct itimerval t;
    memset(&t, 0, sizeof t);
    t.it_value.tv_sec = us / 1000000; t.it_value.tv_usec = us % 1000000;
    setitimer(ITIMER_REAL, &t, 0);
}

int main(int argc, char** argv) {
    const long calls = argc > 1 ? atol(argv[1]) : 2000;
    const uint64_t seed = argc > 2 ? (uint64_t)atoll(argv[2]) : 1;
    const char* list = argc > 3 ? argv[3] : 0;
    const int replay = argc > 4;
    std::set<std::pair<uint32_t, long> > left_out;
    FILE* record = 0;
    if (list && replay) {
        FILE* in = fopen(list, "r");
        unsigned address; long it;
        while (in && fscanf(in, "%x %ld", &address, &it) == 2) left_out.insert(std::make_pair((uint32_t)address, it));
        if (in) fclose(in);
    } else if (list) record = fopen(list, "w");
    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_handler = on_alarm;
    sigaction(SIGALRM, &action, 0);
    setup_runtime();
    s_rng = 0x1234567ull ^ (seed * 0x9E3779B97F4A7C15ull); fill_memory();
    uint8_t* pristine[2] = { (uint8_t*)malloc(MEMSZ), (uint8_t*)malloc(MEMSZ) };
    memcpy(pristine[0], vm_base, MEMSZ);
    fill_small_memory();
    memcpy(pristine[1], vm_base, MEMSZ);
    for (const Entry* e = kTable; e->fn; e++) {
        g_h = 1469598103934665603ull ^ e->addr;
        g_current = e->addr;
        volatile long done = 0;
        for (volatile long it = 0; it < calls; it++) {
            if (left_out.count(std::make_pair(e->addr, (long)it))) continue;
            s_rng = (seed * 0xD6E8FEB86659FD93ull) ^ ((uint64_t)e->addr << 20) ^ (uint64_t)it ^ 0xA5A5A5A5ull; rnd(); rnd();
            ppu_context ctx; random_ctx(&ctx);
            memcpy(vm_base, pristine[it & 1], MEMSZ);
            madvise(vm_base + MEMSZ, (1ull << 32) + 65536 - MEMSZ, MADV_DONTNEED);
            g_trampoline_fn = 0; g_active_ctx = &ctx;
            const uint64_t before = g_h;
            if (sigsetjmp(s_too_long, 1)) {
                if (replay) { printf("%08X did not return in call %ld\n", e->addr, (long)it); return 3; }
                if (record) fprintf(record, "%08X %ld\n", e->addr, (long)it);
                g_h = before;
                continue;
            }
            call_timer(replay ? kMicrosecondsPerCall * kPatience : kMicrosecondsPerCall);
            e->fn(&ctx);
            call_timer(0);
            digest_ctx(&ctx);
            mix(memhash());
            done++;
        }
        printf("%08X %016llx %ld\n", e->addr, (unsigned long long)g_h, (long)done);
        fflush(stdout);
    }
    if (record) fclose(record);
    return 0;
}
