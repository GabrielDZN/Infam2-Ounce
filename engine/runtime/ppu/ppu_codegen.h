/* ppu_codegen.h -- helpers of the lifted units rewritten by switch/scripts/ppu_codegen_post.py.
 * Include after ppu_recomp.h and ppu_vmx.h.
 *
 *   PPU_CG 1   the rewritten forms
 *   PPU_CG 2   compare: every rewritten statement keeps the result of the form it replaced and checks the new one against it
 *
 * Part A, grouped stack stores. A group is a straight line of code with three or more stores off r1. The page bytes of both
 * ends are tested once, the stores are plain, and after the last one the page bytes are read again. This is one signal fence
 * and one re-check for the group instead of one per store: the process barrier of a first reservation lands either before a
 * store (then it is also before the re-check, which sees the page byte) or after it (then the reservation's snapshot holds it).
 *
 * Part B, vector floats. The pass proves facts about vector locals and names the form of ppu_vmx_neon.h that skips the
 * clean-up those facts make unnecessary. Each form takes vmxn_keep(VSCR) as it is at that statement: the compiler reads
 * VSCR again only after something that may have changed it, and the caller's own branches stay as they were.
 */
#ifndef PPU_CODEGEN_H
#define PPU_CODEGEN_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifndef PPU_CG
#define PPU_CG 1
#endif
#ifndef PPU_CG_PARTS_STR
#define PPU_CG_PARTS_STR "?"
#endif

#define PPU_CG_FAULT_LINES 16
#define PPU_CG_REPORT_US 10000000ull
#define PPU_CG_FLUSH_EVERY 4096u
#define PPU_CG_GROUP_MAX 1024

inline int ppu_cg_said = 0;

static __attribute__((noinline, cold)) void ppu_cg_say(void)
{
    if (!__atomic_exchange_n(&ppu_cg_said, 1, __ATOMIC_RELAXED))
        fprintf(stderr, "[ppu-cg] mode %d, parts %s\n", PPU_CG, PPU_CG_PARTS_STR);
}
/* every rewritten function calls this at its entry */
static inline void ppu_cg_hello(void)
{
    if (__builtin_expect(!__atomic_load_n(&ppu_cg_said, __ATOMIC_RELAXED), 0)) ppu_cg_say();
}

#if PPU_CG == 2
extern "C" unsigned long long ps3_qpc_us(void);

inline uint64_t ppu_cg_vmx_checked = 0, ppu_cg_vmx_differ = 0, ppu_cg_st_checked = 0, ppu_cg_st_bad = 0;
inline uint64_t ppu_cg_next_report_us = 0;
inline uint32_t ppu_cg_fault_lines = 0;
inline thread_local uint32_t ppu_cg_tl_vmx = 0, ppu_cg_tl_st = 0;

static __attribute__((noinline, cold)) void ppu_cg_flush(void)
{
    __atomic_fetch_add(&ppu_cg_vmx_checked, (uint64_t)ppu_cg_tl_vmx, __ATOMIC_RELAXED);
    __atomic_fetch_add(&ppu_cg_st_checked, (uint64_t)ppu_cg_tl_st, __ATOMIC_RELAXED);
    ppu_cg_tl_vmx = 0;
    ppu_cg_tl_st = 0;
    const uint64_t now = ps3_qpc_us();
    uint64_t next = __atomic_load_n(&ppu_cg_next_report_us, __ATOMIC_RELAXED);
    if (now < next || !__atomic_compare_exchange_n(&ppu_cg_next_report_us, &next, now + PPU_CG_REPORT_US, 0,
                                                   __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        return;
    fprintf(stderr, "[ppu-cg] vmx checked %llu, differ %llu; stores checked %llu, bad %llu\n",
            (unsigned long long)__atomic_load_n(&ppu_cg_vmx_checked, __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&ppu_cg_vmx_differ, __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&ppu_cg_st_checked, __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&ppu_cg_st_bad, __ATOMIC_RELAXED));
}
static inline void ppu_cg_tick(uint32_t* counter)
{
    ++*counter;
    if (__builtin_expect(ppu_cg_tl_vmx + ppu_cg_tl_st >= PPU_CG_FLUSH_EVERY, 0)) ppu_cg_flush();
}
static inline int ppu_cg_may_print(void)
{
    return __atomic_fetch_add(&ppu_cg_fault_lines, 1u, __ATOMIC_RELAXED) < PPU_CG_FAULT_LINES;
}
static __attribute__((noinline, cold)) void ppu_cg_store_fault(const char* what, uint32_t ea, uint32_t expected)
{
    __atomic_fetch_add(&ppu_cg_st_bad, (uint64_t)1, __ATOMIC_RELAXED);
    if (ppu_cg_may_print()) fprintf(stderr, "[ppu-cg] store fault: %s at 0x%08X (expected 0x%08X)\n", what, ea, expected);
}
#endif

/* ---- part A -------------------------------------------------------------------------------------------------------- */
#if PPU_CG == 2
inline thread_local uint32_t ppu_cg_group_lo = 0, ppu_cg_group_len = 0, ppu_cg_group_n = 0;
inline thread_local uint32_t ppu_cg_group_ea[PPU_CG_GROUP_MAX];
#endif

static inline int ppu_sr_begin(uint32_t lo, uint32_t len)
{
#if PPU_CG == 2
    ppu_cg_group_lo = lo;
    ppu_cg_group_len = len;
    ppu_cg_group_n = 0;
#endif
    return vm_pm_fast(lo) && vm_pm_fast(lo + len - 1u);
}

#if PPU_CG == 2
static inline void ppu_cg_store_check(int s, uint32_t ea, uint32_t n)
{
    if (ppu_cg_group_n < PPU_CG_GROUP_MAX) ppu_cg_group_ea[ppu_cg_group_n] = ea;
    ppu_cg_group_n++;
    if (ea - ppu_cg_group_lo > ppu_cg_group_len - n)
        ppu_cg_store_fault("outside the group", ea, ppu_cg_group_lo);
    else if (s && !vm_pm_fast(ea))
        ppu_cg_store_fault("page lost the fast path inside a group", ea, ppu_cg_group_lo);
    ppu_cg_tick(&ppu_cg_tl_st);
}
#define PPU_SR_STORE(bits, type, swapped)                                                  \
static inline void ppu_sr_st##bits(const ppu_mm* m, int s, uint64_t a, type v)             \
{                                                                                          \
    ppu_cg_store_check(s, (uint32_t)a, bits / 8u);                                         \
    vm_write##bits##_mm(m, a, v);                                                          \
}
#else
/* the stores of a group that may not be plain are kept out of line, once per width, so that a grouped store costs the caller a
 * test and a store */
#define PPU_SR_STORE(bits, type, swapped)                                                  \
static __attribute__((noinline, cold)) void ppu_sr_careful##bits(ppu_mm m, uint64_t a, type v) \
{                                                                                          \
    vm_write##bits##_mm(&m, a, v);                                                         \
}                                                                                          \
static inline void ppu_sr_st##bits(const ppu_mm* m, int s, uint64_t a, type v)             \
{                                                                                          \
    if (__builtin_expect(s, 1)) { VM_MM_ST(type, m, (uint32_t)a, swapped); return; }       \
    ppu_sr_careful##bits(*m, a, v);                                                        \
}
#endif
PPU_SR_STORE(8, uint8_t, v)
PPU_SR_STORE(16, uint16_t, __builtin_bswap16(v))
PPU_SR_STORE(32, uint32_t, __builtin_bswap32(v))
PPU_SR_STORE(64, uint64_t, __builtin_bswap64(v))

/* offsets[i] = (offset of store i from lo) << 4 | its width in bytes, in program order */
static __attribute__((noinline, cold)) void ppu_sr_recheck(uint32_t lo, const uint16_t* offsets, int count)
{
    for (int i = 0; i < count; i++) ppu_store_pm_recheck(lo + (offsets[i] >> 4), offsets[i] & 15u);
}
static inline void ppu_sr_end(int s, uint32_t lo, uint32_t len, const uint16_t* offsets, int count)
{
#if PPU_CG == 2
    (void)s;
    (void)len;
    if (ppu_cg_group_n != (uint32_t)count) ppu_cg_store_fault("store count of a group", ppu_cg_group_n, (uint32_t)count);
    for (int i = 0; i < count && i < (int)ppu_cg_group_n && i < PPU_CG_GROUP_MAX; i++)
        if (ppu_cg_group_ea[i] != lo + (offsets[i] >> 4))
            ppu_cg_store_fault("offset table of a group", ppu_cg_group_ea[i], lo + (offsets[i] >> 4));
#else
    if (__builtin_expect(!s, 0)) return;
    __atomic_signal_fence(__ATOMIC_SEQ_CST);   /* store, then re-check: see spu_coh_reserve */
    if (__builtin_expect(!vm_pm_fast(lo) | !vm_pm_fast(lo + len - 1u), 0)) ppu_sr_recheck(lo, offsets, count);
#endif
}

/* ---- part B -------------------------------------------------------------------------------------------------------- */
#if defined(PPU_VMX_NEON) && ((PPU_VMX_NEON_OPS) & (256 | 8 | 4 | 1)) == (256 | 8 | 4 | 1)

#if PPU_CG == 2
static __attribute__((noinline, cold)) void ppu_cg_vmx_fault(const char* function, const char* op, const uint8_t* a,
                                                             const uint8_t* b, const uint8_t* c, const uint8_t* today,
                                                             const uint8_t* rewritten, uint32_t vscr)
{
    __atomic_fetch_add(&ppu_cg_vmx_differ, (uint64_t)1, __ATOMIC_RELAXED);
    if (!ppu_cg_may_print()) return;
    fprintf(stderr, "[ppu-cg] %s differs in %s, VSCR %08X\n", op, function, vscr);
    for (int l = 0; l < 4; l++)
        fprintf(stderr, "[ppu-cg]   lane %d a=%08X b=%08X c=%08X today=%08X new=%08X\n", l, (unsigned)vmx_w(a, l),
                (unsigned)vmx_w(b, l), (unsigned)vmx_w(c, l), (unsigned)vmx_w(today, l), (unsigned)vmx_w(rewritten, l));
}
static inline void ppu_cg_vmx_result(const char* function, const char* op, const uint8_t* a, const uint8_t* b, const uint8_t* c,
                                     const void* today, const uint8_t* rewritten, int cr_differs, uint32_t vscr)
{
    ppu_cg_tick(&ppu_cg_tl_vmx);
    if (__builtin_expect(memcmp(today, rewritten, 16) != 0 || cr_differs, 0))
        ppu_cg_vmx_fault(function, op, a, b, c, (const uint8_t*)today, rewritten, vscr);
}

#define PPU_CG_CMP3(op)                                                                                                      \
static inline void ppu_cg_cmp_##op(const char* fn, void* d, const void* a, const void* b, const void* c, uint32_t vscr,      \
                                   unsigned fa, unsigned fb, unsigned fc)                                   \
{                                                                                                                            \
    uint8_t x[16], y[16], z[16], n[16];                                                                                      \
    memcpy(x, a, 16); memcpy(y, b, 16); memcpy(z, c, 16);                                                                    \
    vmx_##op##_cg(n, x, y, z, vmxn_keep(vscr), fa, fb, fc);                                                                                \
    vmx_##op(d, a, b, c, vscr);                                                                                              \
    ppu_cg_vmx_result(fn, #op, x, y, z, d, n, 0, vscr);                                                                      \
}
#define PPU_CG_CMP2(op)                                                                                                      \
static inline void ppu_cg_cmp_##op(const char* fn, void* d, const void* a, const void* b, uint32_t vscr,                     \
                                   unsigned fa, unsigned fb)                                                                 \
{                                                                                                                            \
    uint8_t x[16], y[16], n[16];                                                                                             \
    memcpy(x, a, 16); memcpy(y, b, 16);                                                                                      \
    vmx_##op##_cg(n, x, y, vmxn_keep(vscr), fa, fb);                                                                                       \
    vmx_##op(d, a, b, vscr);                                                                                                 \
    ppu_cg_vmx_result(fn, #op, x, y, y, d, n, 0, vscr);                                                                      \
}
#define PPU_CG_CMP1(op)                                                                                                      \
static inline void ppu_cg_cmp_##op(const char* fn, void* d, const void* b, uint32_t vscr, unsigned fb)                       \
{                                                                                                                            \
    uint8_t y[16], n[16];                                                                                                    \
    memcpy(y, b, 16);                                                                                                        \
    vmx_##op##_cg(n, y, vmxn_keep(vscr), fb);                                                                                              \
    vmx_##op(d, b, vscr);                                                                                                    \
    ppu_cg_vmx_result(fn, #op, y, y, y, d, n, 0, vscr);                                                                      \
}
#define PPU_CG_CMPCR(op)                                                                                                     \
static inline uint32_t ppu_cg_cmp_##op(const char* fn, void* d, const void* a, const void* b, uint32_t vscr,                 \
                                       unsigned fa, unsigned fb)                                                             \
{                                                                                                                            \
    uint8_t x[16], y[16], n[16];                                                                                             \
    memcpy(x, a, 16); memcpy(y, b, 16);                                                                                      \
    const uint32_t cr_new = vmx_##op##_cg(n, x, y, vmxn_keep(vscr), fa, fb);                                                               \
    const uint32_t cr_today = vmx_##op(d, a, b, vscr);                                                                       \
    ppu_cg_vmx_result(fn, #op, x, y, y, d, n, cr_new != cr_today, vscr);                                                     \
    return cr_today;                                                                                                         \
}
PPU_CG_CMP3(vmaddfp)
PPU_CG_CMP3(vnmsubfp)
PPU_CG_CMP2(vaddfp)
PPU_CG_CMP2(vsubfp)
PPU_CG_CMP1(vrefp)
PPU_CG_CMP1(vrsqrtefp)
PPU_CG_CMPCR(vcmpeqfp)
PPU_CG_CMPCR(vcmpgefp)
PPU_CG_CMPCR(vcmpgtfp)

#define PPU_CG_3(op, d, a, b, c, v, fa, fb, fc) ppu_cg_cmp_##op(__func__, d, a, b, c, v, fa, fb, fc)
#define PPU_CG_2(op, d, a, b, v, fa, fb) ppu_cg_cmp_##op(__func__, d, a, b, v, fa, fb)
#define PPU_CG_1(op, d, b, v, fb) ppu_cg_cmp_##op(__func__, d, b, v, fb)
#else
#define PPU_CG_3(op, d, a, b, c, v, fa, fb, fc) vmx_##op##_cg(d, a, b, c, vmxn_keep(v), fa, fb, fc)
#define PPU_CG_2(op, d, a, b, v, fa, fb) vmx_##op##_cg(d, a, b, vmxn_keep(v), fa, fb)
#define PPU_CG_1(op, d, b, v, fb) vmx_##op##_cg(d, b, vmxn_keep(v), fb)
#endif

#else   /* no NEON forms: today's helpers */

#define PPU_CG_3(op, d, a, b, c, v, fa, fb, fc) vmx_##op(d, a, b, c, v)
#define PPU_CG_2(op, d, a, b, v, fa, fb) vmx_##op(d, a, b, v)
#define PPU_CG_1(op, d, b, v, fb) vmx_##op(d, b, v)
#endif

#define PPU_CG_VMADDFP(d, a, b, c, v, fa, fb, fc) PPU_CG_3(vmaddfp, d, a, b, c, v, fa, fb, fc)
#define PPU_CG_VNMSUBFP(d, a, b, c, v, fa, fb, fc) PPU_CG_3(vnmsubfp, d, a, b, c, v, fa, fb, fc)
#define PPU_CG_VADDFP(d, a, b, v, fa, fb) PPU_CG_2(vaddfp, d, a, b, v, fa, fb)
#define PPU_CG_VSUBFP(d, a, b, v, fa, fb) PPU_CG_2(vsubfp, d, a, b, v, fa, fb)
#define PPU_CG_VREFP(d, b, v, fb) PPU_CG_1(vrefp, d, b, v, fb)
#define PPU_CG_VRSQRTEFP(d, b, v, fb) PPU_CG_1(vrsqrtefp, d, b, v, fb)
#define PPU_CG_VCMPEQFP(d, a, b, v, fa, fb) PPU_CG_2(vcmpeqfp, d, a, b, v, fa, fb)
#define PPU_CG_VCMPGEFP(d, a, b, v, fa, fb) PPU_CG_2(vcmpgefp, d, a, b, v, fa, fb)
#define PPU_CG_VCMPGTFP(d, a, b, v, fa, fb) PPU_CG_2(vcmpgtfp, d, a, b, v, fa, fb)

#endif
