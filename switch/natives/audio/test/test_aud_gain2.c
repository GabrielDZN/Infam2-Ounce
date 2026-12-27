/* test_aud_gain2.c -- replay test of the second gain curve copy (aud_gain_native.c, gen/aud_gain2_block.inc) against the lifted block of 0xD68.
 *
 * Same method as test_aud_gain.c, but the block moves quadwords: compared are the whole 256 KB store, word 0 of the registers the block writes, all four
 * words of every other register, pc and code_base.
 *
 *   test_aud_gain2 <cases> <seed> [mode]   mode 0 = replay + negative controls; 1 = the native's check run (PS3_NATIVE_AUD=2); 2 = benchmark */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>

#include "aud_gain_native.c"
#include "real_dispatch.h"

void relocmod_00905b00_spu_recomp_register(void);
extern int g_h_stop;
#define RD_LSA 0x10000u
#define RD_SPAN 0x1E80u
#define SET_NATIVE(m) rd_native_enable(m)

static uint64_t rs = 88172645463325252ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }
static int chance(int percent) { return (int)(rnd() % 100) < percent; }
static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float rfloat(float scale) { const float m = (float)(rnd() & 0xFFFFFF) / 16777216.0f; return (rnd() & 1 ? -m : m) * scale; }

/* the constants the module builds before the loop of this copy (lifted lines 1009..1044 of relocmod_00905b00): register -> word */
static const struct { int r; uint32_t w; } k_const[] = {
    { 30, 0x3F800000u }, { 32, 0x80000000u }, { 37, 0x3F3504F3u }, { 38, 0x3F800001u }, { 39, 0x3E990214u }, { 40, 0x3ECCAE10u }, { 41, 0x3F2AAABFu },
    { 42, 0x3EDE5BD8u }, { 48, 0x4300FFFFu }, { 49, 0xC2FC0000u }, { 50, 0x7FFFFFFFu }, { 51, 4u }, { 52, 0x3F200000u }, { 53, 0x3FA00000u }, { 54, 3u },
    { 55, 0x3FB8AA3Au }, { 56, 0x32A5705Fu }, { 57, 0x3FB8AA3Bu }, { 59, 0x80000000u }, { 60, 0x7F800000u }, { 61, 0x3F000000u }, { 62, 1u },
    { 63, 0x3E9A2097u }, { 64, 0x32A93728u }, { 65, 0x33A13EF3u }, { 72, 0x41A00000u }, { 75, 0x3F7FFFFFu }, { 76, 0x3F317217u }, { 77, 0xB9142E40u },
    { 78, 0x3AAE4F6Fu }, { 79, 0xBC08026Du }, { 80, 0x3D2AA0E5u }, { 84, 0xBE2AAA4Fu }, { 85, 0x3EFFFFFDu }, { 86, 0xBF800000u },
};
#define NCONST ((int)(sizeof k_const / sizeof k_const[0]))

static uint32_t special_word(void)
{
    switch (rnd() % 14) {
    case 0: return 0;
    case 1: return 0x80000000u;
    case 2: return 0x7F800000u | (rnd() & 0x807FFFFFu);            /* exponent 255: Inf / NaN on the host, a big number on the SPU */
    case 3: return 0x7F7FFFFFu - (rnd() & 7);
    case 4: return 0xFF7FFFFFu - (rnd() & 7);
    case 5: return rnd() & 0x007FFFFFu;                            /* denormal */
    case 6: return 0x80000000u | (rnd() & 0x007FFFFFu);
    case 7: return f2u(1.0f) + (rnd() & 3);
    case 8: return f2u(rfloat(1e30f));
    case 9: return f2u(rfloat(3e38f));
    case 10: return f2u(rfloat(1e-37f));
    case 11: return 0xFFFFFFFFu;
    case 12: return rnd();
    default: return f2u(rfloat(1e19f));
    }
}

static struct { int style; } g_case;

static void make_state(spu_context* ctx)
{
    memset(ctx, 0, sizeof *ctx);
    uint8_t* ls = ctx->ls_store;
    const int style = (int)(rnd() % 6);   /* 0..2 the module's constants and audio-range data; 3 constants perturbed; 4 data special; 5 everything random */
    for (uint32_t i = 0; i < SPU_LS_SIZE; i += 4) {
        const uint32_t v = style >= 4 ? (chance(50) ? special_word() : rnd()) : chance(80) ? f2u(rfloat(1.5f)) : rnd();
        const uint32_t b = __builtin_bswap32(v); memcpy(ls + i, &b, 4);
    }
    for (int i = 0; i < 128; i++) for (int k = 0; k < 4; k++) ctx->gpr[i]._u32[k] = chance(30) ? special_word() : rnd();
    for (int i = 0; i < NCONST; i++) {
        uint32_t w = k_const[i].w;
        if (style == 3 && chance(25)) w = chance(50) ? special_word() : f2u(rfloat(4.0f));
        if (style == 5) w = chance(50) ? special_word() : rnd();
        for (int k = 0; k < 4; k++) ctx->gpr[k_const[i].r]._u32[k] = w;
    }
    {
        static const uint64_t dk[] = { 0x3FE62E42FEFA39EFull, 0x3FF0000000000000ull, 0x4000000000000000ull, 0x3F50624DD2F1A9FCull, 0x41D0000000000000ull };
        uint64_t d0 = chance(80) ? dk[rnd() % 5] : ((uint64_t)rnd() << 32 | rnd());
        ctx->gpr[74]._u32[0] = ctx->gpr[74]._u32[2] = (uint32_t)(d0 >> 32); ctx->gpr[74]._u32[1] = ctx->gpr[74]._u32[3] = (uint32_t)d0;
    }
    if (style < 4) {                /* plausible addresses, smoothing coefficients, state and counters */
        ctx->gpr[1]._u32[0] = 0x3E000u; ctx->gpr[24]._u32[0] = 0x20000u + (rnd() % 64) * 16; ctx->gpr[25]._u32[0] = 0x28000u + (rnd() % 64) * 4;
        ctx->gpr[28]._u32[0] = (rnd() % 64) * 4; ctx->gpr[7]._u32[0] = rnd() % 64;
        for (int k = 67; k <= 68; k++) ctx->gpr[k]._u32[0] = f2u(fabsf(rfloat(1.0f)));
        ctx->gpr[58]._u32[0] = f2u(fabsf(rfloat(1.0f))); ctx->gpr[46]._u32[0] = f2u(fabsf(rfloat(1.0f))); ctx->gpr[45]._u32[0] = f2u(fabsf(rfloat(1.0f)));
        ctx->gpr[73]._u32[0] = f2u(rfloat(2.0f)); ctx->gpr[31]._u32[0] = f2u(-fabsf(rfloat(120.0f))); ctx->gpr[27]._u32[0] = rnd() % 12;
        ctx->gpr[36]._u32[0] = rnd() % 12;
        ctx->gpr[12]._u32[0] = f2u(fabsf(rfloat(8.0f))); ctx->gpr[26]._u32[0] = f2u(chance(10) ? 0.0f : fabsf(rfloat(1.0f)));
    }
    ctx->gpr[29]._u32[0] = chance(50) ? 0 : (rnd() % 4);        /* the tail of the chunk branches on it */
    ctx->code_base = RD_LSA;
    ctx->gpr[0]._u32[0] = RD_LSA + 0x5C0u;
    ctx->host_depth = 1;
    rd_kernel_ids(ctx, 100, 0);
    rd_make_resident(ctx, rd_pick_slot(rnd()), 318, RD_LSA, RD_SPAN, 0x905B00u);
    g_case.style = style;
}

static int run(spu_context* c, int native)
{
    SET_NATIVE(native); g_h_stop = 1; c->tramp_fn = 0;
    const unsigned ran = rd_native_ran();
    spu_lifted_fn f = rd_dispatch(c, RD_LSA + GAIN2_ENTRY);
    if (!f) { fprintf(stderr, "REAL_DISPATCH: no function for pc 0x%X\n", RD_LSA + GAIN2_ENTRY); abort(); }
    f(c);
    return rd_native_ran() != ran;
}

/* 1 when a and b agree on everything the native promises: every store, word 0 of the registers the block writes, all of every other register */
static int same_result(const spu_context* a, const spu_context* b, int* reg, int with_pc)
{
    static int in_w[128], init;
    if (!init) { for (int i = 0; i < AUD_GAIN2_NWRITTEN; i++) in_w[aud_gain2_written[i]] = 1; init = 1; }
    for (int r = 0; r < 128; r++) {
        if (in_w[r]) { if (a->gpr[r]._u32[0] != b->gpr[r]._u32[0]) { *reg = r; return 0; } }
        else if (memcmp(&a->gpr[r], &b->gpr[r], 16)) { *reg = r; return 0; }
    }
    if (memcmp(a->ls_store, b->ls_store, SPU_LS_SIZE)) { *reg = -2; return 0; }
    if (with_pc && (a->pc != b->pc || a->code_base != b->code_base)) { *reg = -3; return 0; }
    return 1;
}

static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

static void bench(unsigned long reps)
{
    spu_context* master = (spu_context*)aligned_alloc(64, (sizeof(spu_context) + 63) & ~63ull);
    spu_context* work = (spu_context*)aligned_alloc(64, (sizeof(spu_context) + 63) & ~63ull);
    for (int variant = 0; variant < 2; variant++) {       /* 0: every register a splat (the lifted fast path), 1: words 1..3 of the data registers hold exponent-255 words */
        do make_state(master); while (g_case.style > 2);
        master->gpr[29]._u32[0] = 0;
        for (int r = 2; r < 90; r++) { int is_const = 0; for (int i = 0; i < NCONST; i++) is_const |= k_const[i].r == r; if (r == 74 || is_const) continue;
            for (int k = 1; k < 4; k++) master->gpr[r]._u32[k] = variant == 0 ? master->gpr[r]._u32[0] : 0x7F800001u; }
        for (int r = 2; r < 90; r++) {                    /* audio-range data in every register that is neither a constant nor an address */
            int is_const = 0; for (int i = 0; i < NCONST; i++) is_const |= k_const[i].r == r;
            if (is_const || r == 74 || r == 24 || r == 25 || r == 28 || r == 7 || r == 29) continue;
            const uint32_t w = (r == 27 || r == 36) ? 3u : f2u(fabsf(rfloat(0.8f)) + 0.05f);
            for (int k = 0; k < 4; k++) master->gpr[r]._u32[k] = (variant == 0 || k == 0) ? w : 0x7F800001u;
        }
        for (uint32_t i = 0; i < SPU_LS_SIZE; i += 4) { const uint32_t b = __builtin_bswap32(f2u(rfloat(0.7f))); memcpy(master->ls_store + i, &b, 4); }
        double total[2] = { 0, 0 };
        for (int mode = 0; mode < 2; mode++) {
            double best = 1e30;
            for (int pass = 0; pass < 20; pass++) {
                memcpy(work, master, sizeof *work);
                SET_NATIVE(mode); g_h_stop = 1; work->tramp_fn = 0;
                spu_lifted_fn f = rd_dispatch(work, RD_LSA + GAIN2_ENTRY);
                const uint64_t t0 = now_ns();
                for (unsigned long r = 0; r < reps; r++) { work->gpr[31] = master->gpr[31]; work->gpr[27] = master->gpr[27]; work->gpr[26] = master->gpr[26]; work->tramp_fn = 0; f(work); }
                const double d = (double)(now_ns() - t0) / (double)reps;
                if (d < best) best = d;
            }
            total[mode] = best;
        }
        {
            u128 out[AUD_GAIN2_NWRITTEN];
            double best[2] = { 1e30, 1e30 };
            for (int what = 0; what < 2; what++)
                for (int pass = 0; pass < 20; pass++) {
                    memcpy(work, master, sizeof *work);
                    const uint64_t t0 = now_ns();
                    for (unsigned long r = 0; r < reps; r++) {
                        if (what == 0) { aud_gain2_block(work, out, NULL); __asm__ volatile("" : : "r"(out) : "memory"); }
                        else { aud_gain2_hook(work); __asm__ volatile("" : : : "memory"); }
                    }
                    const double d = (double)(now_ns() - t0) / (double)reps;
                    if (d < best[what]) best[what] = d;
                }
            printf("native block alone %.1f ns, hook alone %.1f ns\n", best[0], best[1]);
        }
        printf("block, %s: lifted %6.1f ns/pass | native %6.1f ns/pass | %.1fx\n", variant ? "exponent-255 words in lanes 1..3" : "splat registers", total[0], total[1], total[0] / total[1]);
    }
}

/* Negative controls through the real matcher: the same call with the image match broken (rd_break) must NOT run the native
 * (the engine's counter stays, its miss counter goes up) and must leave what the lifted chunk leaves. */
static int negative_controls(spu_context* orig, spu_context* ref, spu_context* t, unsigned want)
{
    unsigned done = 0, bad = 0;
    for (unsigned guard = 0; done < want && guard < want * 4; guard++) {
        make_state(orig);
        memcpy(ref, orig, sizeof *orig); memcpy(t, orig, sizeof *orig);
        if (!run(t, 1)) continue;
        done++;
        run(ref, 0);
        for (int v = 0; v < 3; v++) {
            memcpy(t, orig, sizeof *orig);
            SET_NATIVE(1); t->tramp_fn = 0; g_h_stop = 1;
            const unsigned ran0 = rd_native_ran(), miss0 = rd_native_misses(GAIN2_ENTRY);
            spu_lifted_fn f = rd_dispatch(t, RD_LSA + GAIN2_ENTRY);
            rd_break(t, v, 318);
            f(t);
            int reg = 0;
            const int same = same_result(t, ref, &reg, v != 0);          /* (a wrong code_base moves the pc the chunk's jumps publish) */
            if (rd_native_ran() != ran0 || rd_native_misses(GAIN2_ENTRY) == miss0 || !same) {
                if (bad++ < 5) fprintf(stderr, "NEGATIVE CONTROL FAILED (%s): native ran %u, misses +%u, result %s\n", rd_break_name[v],
                                       rd_native_ran() - ran0, rd_native_misses(GAIN2_ENTRY) - miss0, same ? "same" : "differs from the lifted one");
            }
        }
    }
    printf("negative controls (real matcher, broken image match): %u cases x 3 breaks, FAILED %u\n", done, bad);
    return bad != 0 || done < want / 2;
}


int main(int argc, char** argv)
{
    const unsigned long cases = argc > 1 ? strtoul(argv[1], 0, 0) : 10000;
    rs ^= (argc > 2 ? strtoull(argv[2], 0, 0) : 1) * 0x9E3779B97F4A7C15ull;
    const int mode = argc > 3 ? atoi(argv[3]) : 0;
    _mm_setcsr(0xE040u | 0x1F80u);
    g_spu_float_rz = 1;                                              /* as the runtime does: the double-precision steps switch to round-to-nearest */
    setenv("PS3_NATIVE_AUD_GAIN2", mode == 1 ? "2" : "1", 1);        /* the mode is read from the environment by the native itself */
    rd_register_module(318, relocmod_00905b00_spu_recomp_register);
    if (s_native_n != 6) { fprintf(stderr, "REGISTRATION: %d table entries, want 6\n", s_native_n); return 2; }
    rd_native_enable(1);
    if (mode == 2) { bench(cases); return 0; }
    spu_context* a = (spu_context*)aligned_alloc(64, (sizeof(spu_context) + 63) & ~63ull);
    spu_context* b = (spu_context*)aligned_alloc(64, (sizeof(spu_context) + 63) & ~63ull);
    unsigned long taken = 0, declined = 0, bad = 0, by_style[6] = { 0 };
    for (unsigned long c = 0; c < cases; c++) {
        make_state(a);
        memcpy(b, a, sizeof *a);
        const unsigned long long cb = s_st2.bad;
        run(a, 0);
        const int h = run(b, 1);
        if (h || mode == 1) { taken++; by_style[g_case.style]++; } else declined++;
        int reg = 0;
        if (!same_result(a, b, &reg, 1) || s_st2.bad != cb) {
            if (bad++ < 6) {
                fprintf(stderr, "case %lu DIFFER: reg %d, style %d, hook %d, check-bad %llu\n", c, reg, g_case.style, h, s_st2.bad - cb);
                if (reg >= 0) fprintf(stderr, "   r%d word0 lifted %08X native %08X\n", reg, a->gpr[reg]._u32[0], b->gpr[reg]._u32[0]);
            }
        }
    }
    printf("cases %lu: native took %lu, declined %lu, DIFFER %lu\n", cases, taken, declined, bad);
    printf("taken by style:");
    for (int i = 0; i < 6; i++) printf(" %lu", by_style[i]);
    printf("\nnative stats: calls %llu native %llu; declines: fpcr %llu", s_st2.calls, s_st2.native, s_st2.declined[DECL_FPCR]);
    if (mode == 1) printf("; check: compared %llu differ %llu", s_st2.cmp, s_st2.bad);
    printf("\nreal dispatch: native table entries %d, misses %u\n", s_native_n, rd_native_misses(GAIN2_ENTRY));
    if (taken == 0) { fprintf(stderr, "REAL_DISPATCH: the native never ran (taken 0 of %lu cases)\n", cases); bad++; }
    {
        const unsigned long long own = mode == 1 ? 0 : s_st2.native;
        if (mode == 0 && (rd_native_ran() != own || own == 0)) { fprintf(stderr, "REAL_DISPATCH: g_spu_native_ran %u, the native's own count %llu\n", rd_native_ran(), own); bad++; }
        if (mode == 0) printf("g_spu_native_ran %u == native's own %llu\n", rd_native_ran(), own);
        if (mode == 1 && (s_st2.cmp == 0 || !g_aud_gain2_check)) { fprintf(stderr, "check run: compared %llu, g_aud_gain2_check %d\n", s_st2.cmp, g_aud_gain2_check); bad++; }
    }
    if (cases >= 200 && mode == 0 && taken < cases * 9 / 10) { fprintf(stderr, "REAL_DISPATCH: the native ran in only %lu of %lu cases\n", taken, cases); bad++; }
    if (mode == 0 && negative_controls(a, b, (spu_context*)aligned_alloc(64, (sizeof(spu_context) + 63) & ~63ull), 300)) bad++;
    printf("%s\n", bad ? "RESULT: FAIL" : "RESULT: PASS");
    return bad ? 1 : 0;
}
