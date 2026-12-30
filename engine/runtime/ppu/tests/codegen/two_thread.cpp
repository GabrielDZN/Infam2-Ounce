/* A second thread reserves lines of a stack page while a group of stores runs. The runtime's own reservation code is linked
 * (spu/spu_coherency.c) with the two store callbacks of ppu_loader.cpp (loader_stores.inc, copied from it by run_tests.py).
 * A reservation whose line is written by a store it did not see must be lost when the writer is done.
 *
 * usage: two_thread [rounds]   exit 0 = no missed loss */
#define PPU_NO_INLINE_LOADS 1   /* this file defines the out-of-line accessors */
#include "ppu_recomp.h"
#define PPU_MM_SNAP const ppu_mm _mm = ppu_mm_take(); (void)_mm;
#include "ppu_vmx.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <sys/mman.h>
#include <atomic>
#include <thread>
#define PPU_CG 1
#include "ppu_codegen.h"
#include "spu_coherency.h"

extern "C" {
uint8_t* vm_base;
int vm_inline_ok = 1;
uint32_t ppu_vm_size = 0;
uint32_t ppu_hle_inject_base = 0x20000000u;
ppu_mm_gate g_ppu_mm_gate;
unsigned char g_ppu_toc_ok[4096];
volatile uint8_t g_ppu_patch[256];
PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
PPU_THREAD_LOCAL ppu_context* g_active_ctx;
extern unsigned char* const g_spu_coh_bitmap;
void ps3_lim_full(void*, const char*, ...) {}
void ps3_lim_set(void*, long) {}
void spu_ch_wake(spu_context*) {}
void spu_ch_wake_sync(spu_context*) {}
void ppu_toc_write_hit(uint32_t, uint32_t) {}
void ppu_store_pm_recheck(uint32_t ea, uint32_t n);
/* the out-of-line accessors: a store, then the same re-check for a reserved line */
void vm_write8(uint64_t a, uint8_t v) { vm_base[(uint32_t)a] = v; ppu_store_pm_recheck((uint32_t)a, 1); }
void vm_write16(uint64_t a, uint16_t v) { v = __builtin_bswap16(v); memcpy(vm_base + (uint32_t)a, &v, 2); ppu_store_pm_recheck((uint32_t)a, 2); }
void vm_write32(uint64_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + (uint32_t)a, &v, 4); ppu_store_pm_recheck((uint32_t)a, 4); }
void vm_write64(uint64_t a, uint64_t v) { v = __builtin_bswap64(v); memcpy(vm_base + (uint32_t)a, &v, 8); ppu_store_pm_recheck((uint32_t)a, 8); }
}
#include "loader_stores.inc"

static const uint32_t MEMSZ = 0x01000000u;
static const uint32_t PAGE = 4096;
static const uint32_t STACK_PAGE = 0x00200000u;     /* the group's first page; the next one belongs to it when it crosses */
static const int STORES = 8;

struct Group { uint32_t lo, len; uint32_t offset[STORES]; };

static uint64_t s_rng = 0x9E3779B97F4A7C15ull;
static uint32_t next32(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (uint32_t)(s_rng >> 16); }

/* lines a step apart, so that each store has its own line */
static Group make_group(uint32_t lo)
{
    Group g;
    g.lo = lo;
    for (int i = 0; i < STORES; i++) g.offset[i] = (uint32_t)i * 192u;
    g.len = g.offset[STORES - 1] + 8u;
    return g;
}

/* the emitted shape: begin, the stores in their places, end. hook(i) runs after store i */
template <class Hook>
static void write_group(const Group& g, uint64_t value, Hook hook)
{
    PPU_MM_SNAP
    const uint32_t lo = g.lo;
    const int s = ppu_sr_begin(lo, g.len);
    uint16_t table[STORES];
    for (int i = 0; i < STORES; i++) {
        table[i] = (uint16_t)((g.offset[i] << 4) | 8u);
        ppu_sr_st64(&_mm, s, lo + g.offset[i], value);
        hook(i);
    }
    ppu_sr_end(s, lo, g.len, table, STORES);
}

static uint64_t guest_load(uint32_t ea) { uint64_t v; __atomic_load((uint64_t*)(vm_base + ea), &v, __ATOMIC_ACQUIRE); return __builtin_bswap64(v); }

static void reset_pages(void)
{
    g_ppu_st_pmap[STACK_PAGE >> 12] = 1;
    g_ppu_st_pmap[(STACK_PAGE >> 12) + 1] = 1;
    for (uint32_t ea = STACK_PAGE; ea < STACK_PAGE + 2 * PAGE; ea += 1024) __atomic_store_n(&g_spu_coh_bitmap[ea >> 10], (unsigned char)0, __ATOMIC_SEQ_CST);
}

/* A reservation taken between store `after` and the next one, or before the group when after = -1 */
static long reserve_at(const Group& g, int after, int target, uint64_t value)
{
    reset_pages();
    for (int i = 0; i < STORES; i++) vm_write64(g.lo + g.offset[i], 0);
    std::atomic<int> phase{0};
    long missed = 0;
    const uint32_t ea = g.lo + g.offset[target];
    std::thread reserver([&] {
        while (phase.load(std::memory_order_acquire) != 1) std::this_thread::yield();
        spu_coh_ppu_reserve(ea);
        const uint64_t seen = guest_load(ea);
        phase.store(2, std::memory_order_release);
        while (phase.load(std::memory_order_acquire) != 3) std::this_thread::yield();
        if (seen != value && spu_coh_ppu_holds(ea)) missed = 1;
        spu_coh_ppu_drop();
    });
    auto pause = [&] {
        phase.store(1, std::memory_order_release);
        while (phase.load(std::memory_order_acquire) != 2) std::this_thread::yield();
    };
    if (after < 0) pause();
    write_group(g, value, [&](int i) { if (i == after) pause(); });
    phase.store(3, std::memory_order_release);
    reserver.join();
    return missed;
}

/* both threads run freely; the reserver starts after a random number of spins */
static long race(long rounds, long* before_end)
{
    std::atomic<long> turn{0}, ready{0}, written{0};
    std::atomic<int> quit{0};
    Group g = make_group(STACK_PAGE + 64);
    uint32_t ea = 0;
    uint64_t value = 0;
    uint32_t spins = 0, writer_spins = 0;
    long missed = 0, stale = 0;
    std::thread reserver([&] {
        for (long r = 1;; r++) {
            while (turn.load(std::memory_order_acquire) != r) { if (quit.load()) return; }
            for (volatile uint32_t i = 0; i < spins; i++) {}
            spu_coh_ppu_reserve(ea);
            const uint64_t seen = guest_load(ea);
            ready.store(r, std::memory_order_release);
            while (written.load(std::memory_order_acquire) != r) {}
            if (seen != value) { stale++; if (spu_coh_ppu_holds(ea)) missed++; }
            spu_coh_ppu_drop();
            ready.store(-r, std::memory_order_release);
        }
    });
    for (long r = 1; r <= rounds; r++) {
        reset_pages();
        const int target = (int)(next32() % STORES);
        ea = g.lo + g.offset[target];
        value = 0x1111111100000000ull + (uint64_t)r;
        spins = next32() % 4000;
        writer_spins = next32() % 4000;
        vm_write64(ea, 0);
        turn.store(r, std::memory_order_release);
        for (volatile uint32_t i = 0; i < writer_spins; i++) {}
        write_group(g, value, [](int) {});
        written.store(r, std::memory_order_release);
        while (ready.load(std::memory_order_acquire) != -r) {}
    }
    quit.store(1);
    reserver.join();
    *before_end = stale;
    return missed;
}

int main(int argc, char** argv)
{
    const long rounds = argc > 1 ? atol(argv[1]) : 20000;
    vm_base = (uint8_t*)mmap(0, MEMSZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (vm_base == MAP_FAILED) { perror("mmap"); return 2; }
    g_ppu_mm_gate.vb = vm_base;
    g_ppu_mm_gate.span = MEMSZ - 0x10007u;
    g_ppu_mm_gate.poll = ppu_hle_inject_base + 0x2008u;

    long missed_fixed = 0, fixed = 0;
    const Group one_page = make_group(STACK_PAGE + 64);
    const Group crossing = make_group(STACK_PAGE + PAGE - 3 * 192 - 64);
    for (int after = -1; after < STORES; after++)
        for (int target = 0; target < STORES; target++, fixed += 2) {
            missed_fixed += reserve_at(one_page, after, target, 0x2222000000000001ull);
            missed_fixed += reserve_at(crossing, after, target, 0x2222000000000002ull);
        }
    long stale = 0;
    const long missed_race = race(rounds, &stale);
    printf("two threads: %ld fixed schedules, %ld missed; %ld free rounds (%ld with a stale snapshot), %ld missed\n",
           fixed, missed_fixed, rounds, stale, missed_race);
    return (missed_fixed || missed_race) ? 1 : 0;
}
