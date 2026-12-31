/* The x86 vector names of natives/main, on the console: SIMDe's versions (natives/spu/simde-0.8.2, MIT) under their plain names. */
#ifndef INF2_SWITCH_X86_H
#define INF2_SWITCH_X86_H
#define SIMDE_ENABLE_NATIVE_ALIASES
#include "simde/x86/avx2.h"
#include "simde/x86/fma.h"
#include <stdint.h>
#ifndef __FMA__
#define __FMA__ 1   /* (after SIMDe's own look at it) the fused multiply-adds the PS3 has: the code's exact path */
#endif
#ifndef _MM_FROUND_NO_EXC
#define _MM_FROUND_NO_EXC SIMDE_MM_FROUND_NO_EXC
#endif
/* SIMDe rounds the scalar ones twice (a product, then a sum): fused here, as the PS3's fmadds / fnmsubs and the x86 build are
 * (2026-12-30: 10 of the rows differed in the last bits from the PC build because of it). */
static inline __m128 inf2_fmadd_ss(__m128 a, __m128 b, __m128 c) { return vsetq_lane_f32(__builtin_fmaf(vgetq_lane_f32(a, 0), vgetq_lane_f32(b, 0), vgetq_lane_f32(c, 0)), a, 0); }
static inline __m128 inf2_fnmadd_ss(__m128 a, __m128 b, __m128 c) { return vsetq_lane_f32(__builtin_fmaf(-vgetq_lane_f32(a, 0), vgetq_lane_f32(b, 0), vgetq_lane_f32(c, 0)), a, 0); }
static inline __m128 inf2_fmsub_ss(__m128 a, __m128 b, __m128 c) { return vsetq_lane_f32(__builtin_fmaf(vgetq_lane_f32(a, 0), vgetq_lane_f32(b, 0), -vgetq_lane_f32(c, 0)), a, 0); }
static inline __m128d inf2_fmadd_sd(__m128d a, __m128d b, __m128d c) { return vsetq_lane_f64(__builtin_fma(vgetq_lane_f64(a, 0), vgetq_lane_f64(b, 0), vgetq_lane_f64(c, 0)), a, 0); }
static inline __m128d inf2_fnmadd_sd(__m128d a, __m128d b, __m128d c) { return vsetq_lane_f64(__builtin_fma(-vgetq_lane_f64(a, 0), vgetq_lane_f64(b, 0), vgetq_lane_f64(c, 0)), a, 0); }
#undef _mm_fmadd_ss
#undef _mm_fnmadd_ss
#undef _mm_fmadd_sd
#undef _mm_fnmadd_sd
#undef _mm_fmsub_ss
#define _mm_fmsub_ss inf2_fmsub_ss
#define _mm_fmadd_ss inf2_fmadd_ss
#define _mm_fnmadd_ss inf2_fnmadd_ss
#define _mm_fmadd_sd inf2_fmadd_sd
#define _mm_fnmadd_sd inf2_fnmadd_sd
/* Ticks as on the PCs this code was measured on (about 3.5 GHz): the 19.2 MHz system counter times 182. Not cntvct_el0, which
 * hangs on Horizon (switch/tools/check_sysregs.py). */
#ifndef __SWITCH__
#ifdef __cplusplus
extern "C"
#endif
uint64_t inf2_test_ticks(void);
#endif
static inline uint64_t inf2_ticks(void)
{
    uint64_t v;
#ifdef __SWITCH__
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(v));
#else
    v = inf2_test_ticks();   /* a Linux test build */
#endif
    return v * 182u;
}
#define __rdtsc inf2_ticks
#endif
