/* aud_dec_native.c -- inFAMOUS 2 (BCES01143): the audio decoder's IMDCT / FFT function 0x3650 of relocmod_008f7300 (image 314), natively.
 * Switch build only (switch/natives/audio/); written for this port, not derived from another project.
 *
 * Where it is. Function 0x3650 of relocmod_008f7300 is the biggest single hot spot of the audio SPURS thread: 9.6% of its samples in the hz-0.133
 * run 97 (43% of the module's, 6.5-12.7% of its busy samples). It is a radix-2/4/8 FFT with a bit-reversal pass, run on a buffer of r3 floats at
 * r4: about a dozen loops, each pass of which is a handful of quadword loads, byte shuffles (shufb with constant patterns from the module's data at
 * 0x5870..0x5B00), float operations on whole quadwords and read-modify-write stores. The lifted code pays ~230 AArch64 instructions for a pass whose
 * arithmetic is a few vector operations: every register lives in ctx->gpr[], and every shufb decodes its control bytes again.
 *
 * What it is. A WHOLE-FUNCTION native, one hook at the function's head (patch_lifted.py dec): `if (spu_native_entry(ctx, 0x3650u)) { SPU_RET(ctx); }`.
 * Its body is gen/aud_dec_3650.inc, made by funcgen.py from the lifted function: the same statements, text for text, with the registers in locals,
 * the constant shuffles turned into lane permutations, and every register the function assigns stored back at its exits (the lifted code's own
 * values in ALL 128 registers; see funcgen.py for the three mechanical changes and why none can change a result). The float operations are the
 * engine's own (spu_fa_spec .. with the same verdict and the same exact lean path the lifted code takes). The digest of the lifted function's text
 * (AUD_DEC_FN_SHA) is checked by patch_lifted.py, so a different lift stops the lift step instead of running a stale model.
 *
 * What it declines (before anything is written; the lifted function then runs): the module's constants are not in the local store where the lift
 * says they are (the shuffle patterns the generator folded: AUD_DEC_K, compared at every call); the data buffer overlaps them (the function could
 * change them); a FPCR other than round-toward-zero + flush-to-zero.
 *
 * PS3_NATIVE_AUD_DEC_LOOPS: a bit mask (default 0) that runs the hot float loops by hand, see aud_dec_loops.h.
 *
 * PS3_NATIVE_AUD / PS3_NATIVE_AUD_DEC: 1 (default) on, 0 off, 2 a check run: the native runs on a copy of the whole context (all registers and the
 * local store), the lifted function runs on the real one, and the exit hooks (key 0x3651, before each SPU_RET, only called when g_aud_dec_check is
 * set) compare ALL 128 registers and the whole 256 KB store. A stats line every 10 s per thread and a line at the first native run.
 * PS3_SPU_NATIVE=0 turns every native off. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "spu_context.h"
#include "spu_helpers.h"
#include "aud_common.h"
#include "aud_float.h"

int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*));

#define DEC_IMAGE 314u               /* relocmod_008f7300 in relocmods_register.c (lift_post.py checks it) */
#define DEC_KEY 0x3650u              /* the function's address; +1 = the check run's exit hook (not a code address) */

/* ---- what the generated function uses: lane permutations of two vectors (SHUFW), the vector view of a register ---------------------- */
typedef uint32_t v4u __attribute__((vector_size(16)));
static inline v4u v_of(u128 x) { v4u v; memcpy(&v, &x, 16); return v; }
static inline u128 u_of(v4u v) { u128 x; memcpy(&x, &v, 16); return x; }
#define SHUFW(a, b, i0, i1, i2, i3) u_of(__builtin_shufflevector(v_of(a), v_of(b), (i0), (i1), (i2), (i3)))   /* lanes 0..3 = a, 4..7 = b */

/* ---- the bit-reversal loop at loc_00003D48 ------------------------------------------------------------------------------------------
 * Pass i: rev = T[i & 15] << 8 | T[(i >> 4) & 15] << 4 | T[i >> 8] (T = the bytes at r14), a = r32 + ((rev >> r39) << 2), b = r9 - 8;
 * if b > a, the first eight bytes at a and at b change places, each written back as a 16-byte unaligned store (a first, then b);
 * r9 = b, again while b > r32. Every pass before the last one that swaps is done here with plain loads and stores; the generated
 * statements then run from that pass on, with the two loop-carried registers (r9, r16) moved forward, so every register the
 * function leaves is still the lifted code's. PS3_NATIVE_AUD_DEC_BITREV=0 turns this shortcut off. */
#define BITREV_MAX_PASSES 0x10000u
static int s_bitrev = 1;
static _Thread_local unsigned long long t_bitrev_passes;

static inline void ls_load16(const uint8_t* ls, uint32_t lsa, uint8_t out[16])
{
    lsa &= SPU_LS_MASK;
    if (__builtin_expect(lsa <= SPU_LS_SIZE - 16u, 1)) memcpy(out, ls + lsa, 16);
    else for (uint32_t i = 0; i < 16; i++) out[i] = ls[(lsa + i) & SPU_LS_MASK];
}
static inline void ls_store16(uint8_t* ls, uint32_t lsa, const uint8_t in[16])
{
    lsa &= SPU_LS_MASK;
    if (__builtin_expect(lsa <= SPU_LS_SIZE - 16u, 1)) memcpy(ls + lsa, in, 16);
    else for (uint32_t i = 0; i < 16; i++) ls[(lsa + i) & SPU_LS_MASK] = in[i];
}

static void aud_dec_bitrev_ahead(spu_context* ctx, u128* R)
{
    const uint32_t end = R[32]._u32[0], top = R[9]._u32[0], first = R[16]._u32[0], table = R[14]._u32[0], shift = R[39]._u32[0] & 63u;
    if (__builtin_expect(!s_bitrev, 0) || SPU_LS_DBG_ON || end < 8u || top <= end || top - end > 8u * BITREV_MAX_PASSES) return;
    const uint32_t passes = (top - end + 7u) / 8u;
    uint8_t* const ls = SPU_LS_BASE(ctx);
#define BITREV_AT(i) (end + ((shift > 31u ? 0u : (((uint32_t)ls[(table + ((i) & 15u)) & SPU_LS_MASK] << 8 | (uint32_t)ls[(table + (((i) & 240u) >> 4)) & SPU_LS_MASK] << 4 \
                                                  | (uint32_t)ls[(table + (uint32_t)((int32_t)(i) >> 8)) & SPU_LS_MASK]) >> shift)) << 2))
    uint32_t stop = passes - 1u;
    while (stop && !(top - 8u * (stop + 1u) > BITREV_AT(first + stop))) stop--;
    for (uint32_t pass = 0; pass < stop; pass++) {
        const uint32_t a = BITREV_AT(first + pass), b = top - 8u * (pass + 1u);
        if (b > a) {
            uint8_t at_a[16], at_b[16], tmp[8];
            ls_load16(ls, a, at_a);
            ls_load16(ls, b, at_b);
            memcpy(tmp, at_a, 8);
            memcpy(at_a, at_b, 8);
            memcpy(at_b, tmp, 8);
            ls_store16(ls, a, at_a);
            ls_store16(ls, b, at_b);
        }
    }
#undef BITREV_AT
    for (int lane = 0; lane < 4; lane++) { R[9]._u32[lane] -= 8u * stop; R[16]._u32[lane] += stop; }
    t_bitrev_passes += stop;
}

#include "aud_dec_loops.h"
#include "gen/aud_dec_3650.inc"

enum { DECL_PAT = 0, DECL_OVERLAP, DECL_FPCR, DECL_N };
typedef struct { unsigned long long calls, native, declined[DECL_N], cmp, bad; } Stat;
static _Thread_local Stat t_st;                   /* per thread: the audio SPURS thread runs this; no shared counter is written per call */
static int s_mode = -1;
static AudLog s_log;
int g_aud_dec_check;                              /* 1 in the check run: the exit hooks are only called then */

static void stats(void)
{
    fprintf(stderr, "[aud-dec] 10s stats (this thread): %llu calls: native %llu, declined %llu (constants %llu, buffer overlap %llu, fpcr %llu)", t_st.calls, t_st.native,
            t_st.calls - t_st.native, t_st.declined[DECL_PAT], t_st.declined[DECL_OVERLAP], t_st.declined[DECL_FPCR]);
    if (s_mode == 2) fprintf(stderr, ", check: compared %llu, differ %llu", t_st.cmp, t_st.bad);
    fprintf(stderr, ", bit-reversal passes run ahead %llu", t_bitrev_passes);
    if (s_loops) {
        fprintf(stderr, ", hand loops 0x%X passes/left to the statements:", s_loops);
        for (int g = 0; g < AUD_LOOP_GROUPS; g++) fprintf(stderr, " %llu/%llu", t_loop_passes[g], t_loop_bails[g]);
    }
    fputc('\n', stderr);
}

static int dec_mode(void)
{
    int m = __atomic_load_n(&s_mode, __ATOMIC_ACQUIRE);
    if (__builtin_expect(m < 0, 0)) {
        m = aud_mode_from_env("DEC");
        s_bitrev = aud_mode_from_env("DEC_BITREV") != 0;
        s_loops = aud_loops_from_env();
        int unset = -1;
        __atomic_store_n(&g_aud_dec_check, m == 2, __ATOMIC_RELEASE);
        if (__atomic_compare_exchange_n(&s_mode, &unset, m, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            fprintf(stderr, "[aud-dec] native IMDCT/FFT, whole function (image %u at 0x%X, %d shuffle constants checked per call, lift digest %s): %s\n", DEC_IMAGE, DEC_KEY,
                    AUD_DEC_NK, AUD_DEC_FN_SHA, m == 2 ? "check run against the lifted function" : m ? "on" : "off");
            if (m && s_loops) fprintf(stderr, "[aud-dec] hand-written float loops: PS3_NATIVE_AUD_DEC_LOOPS 0x%X\n", s_loops);
        }
    }
    return m;
}

/* the constants the generator folded must be in the store where the lift reads them, and the data buffer must not reach them */
static int constants_ok(const spu_context* ctx)
{
    uint32_t diff = 0;
    for (int k = 0; k < AUD_DEC_NK; k++) {
        const u128 q = spu_ls_read128(ctx, ctx->code_base + AUD_DEC_K[k].off);
        diff |= (q._u32[0] ^ AUD_DEC_K[k].w[0]) | (q._u32[1] ^ AUD_DEC_K[k].w[1]) | (q._u32[2] ^ AUD_DEC_K[k].w[2]) | (q._u32[3] ^ AUD_DEC_K[k].w[3]);
    }
    return diff == 0;
}
static int buffer_clear(const spu_context* ctx)
{
    /* the function works on r3 floats at r4 (+ a few words of slack); the constants and the twiddle table are at code_base + 0x5800 .. 0x7100 */
    const uint32_t n = ctx->gpr[3]._u32[0], b = ctx->gpr[4]._u32[0];
    if (n > 0x4000u || b > SPU_LS_SIZE) return 0;
    const uint64_t lo = (uint64_t)b, hi = (uint64_t)b + 4ull * n + 0x400ull;
    const uint64_t clo = (uint64_t)ctx->code_base + 0x5800ull, chi = (uint64_t)ctx->code_base + 0x7100ull;
    return hi <= clo || lo >= chi;
}

typedef struct { int valid; spu_context* ctx; } Shadow;
static _Thread_local Shadow t_sh;

int aud_dec_hook(spu_context* ctx)
{
    const int m = dec_mode();
    if (!m) return 0;
    t_st.calls++;
    if (aud_stats_due(&s_log, t_st.calls)) stats();
    if (m == 2 && t_sh.valid) return 0;                        /* (a check run is pending: the lifted function has not reached its exit yet) */
    if (!aud_fp_ok()) { t_st.declined[DECL_FPCR]++; return 0; }
    if (!constants_ok(ctx)) { t_st.declined[DECL_PAT]++; return 0; }
    if (!buffer_clear(ctx)) { t_st.declined[DECL_OVERLAP]++; return 0; }
    if (m == 2) {                                              /* run on a copy of the whole context; the exit hook compares */
        if (!t_sh.ctx && !(t_sh.ctx = (spu_context*)aligned_alloc(64, (sizeof(spu_context) + 63) & ~(size_t)63))) return 0;
        memcpy(t_sh.ctx, ctx, sizeof(spu_context));
        aud_decf_3650(t_sh.ctx);
        t_sh.valid = 1;
        return 0;
    }
    const uint32_t n = ctx->gpr[3]._u32[0], buf = ctx->gpr[4]._u32[0];          /* (the function overwrites r3 / r4) */
    aud_decf_3650(ctx);
    t_st.native++;
    if (aud_first_run(&s_log)) fprintf(stderr, "[aud-dec] first native run: whole function 0x3650 (r3 0x%X, buffer at LS 0x%X)\n", n, buf);
    return 1;
}

int aud_dec_exit(spu_context* ctx)
{
    if (dec_mode() != 2 || !t_sh.valid) return 0;
    t_sh.valid = 0;
    int bad_reg = -1;
    for (int r = 0; r < 128; r++)
        if (memcmp(&ctx->gpr[r], &t_sh.ctx->gpr[r], 16)) { bad_reg = r; break; }
    const int ls_bad = memcmp(SPU_LS_BASE(ctx), SPU_LS_BASE(t_sh.ctx), SPU_LS_SIZE) != 0;
    t_st.cmp++;
    if (t_st.cmp == 1) fprintf(stderr, "[aud-dec] first check run: native and lifted function compared (all 128 registers, whole local store)\n");
    if (bad_reg >= 0 || ls_bad) {
        const unsigned long long nb = ++t_st.bad;
        if (nb <= 12) fprintf(stderr, "[aud-dec] check DIFFER #%llu: register %d %s, local store %s\n", nb, bad_reg, bad_reg >= 0 ? "differs" : "same", ls_bad ? "differs" : "same");
    }
    return 0;
}

__attribute__((constructor)) static void aud_dec_register(void)
{
    spu_native_register((int)DEC_IMAGE, DEC_KEY, aud_dec_hook);
    spu_native_register((int)DEC_IMAGE, DEC_KEY + 1u, aud_dec_exit);
}
