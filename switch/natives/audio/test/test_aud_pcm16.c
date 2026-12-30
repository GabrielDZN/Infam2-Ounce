/* test_aud_pcm16.c -- aud_pcm16.h against the lifted loop of relocmod_008eb580 at 0x168 (lifted_pcm16.inc is cut from the lifted
 * source by run_test_pcm16.sh). Compared: the whole local store and all 128 registers, after all 65,536 input halfwords and after
 * random alignments, strides, lengths, overlaps, addresses above the local store and random other register lanes.
 *   test_aud_pcm16 <random cases> <seed> [bench] */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <xmmintrin.h>

#include "spu_context.h"
#include "spu_helpers.h"
#include "aud_common.h"
int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*)) { (void)image_id; (void)addr; (void)fn; return 0; }
#include "aud_pcm16.h"
#include "lifted_pcm16.inc"

static uint64_t rs = 88172645463325252ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }

static spu_context A, B, S;
static unsigned long long differ, taken, cases;

static void one(const char* what)
{
    memcpy(&A, &S, sizeof A);
    memcpy(&B, &S, sizeof B);
    A.ls = A.ls_store;
    B.ls = B.ls_store;
    lifted_pcm16(&A);
    const int ran = aud_pcm16_hook(&B);
    cases++;
    taken += (unsigned long long)ran;
    if (!ran) lifted_pcm16(&B);
    int bad = -2;
    if (memcmp(A.ls, B.ls, SPU_LS_SIZE)) bad = -1;
    for (int r = 0; bad == -2 && r < 128; r++) if (memcmp(&A.gpr[r], &B.gpr[r], 16)) bad = r;
    if (bad != -2 && differ++ < 4)
        fprintf(stderr, "DIFFER %s case %llu: %s %d (in 0x%X out 0x%X end 0x%X step %u)\n", what, cases, bad < 0 ? "local store" : "register", bad,
                S.gpr[7]._u32[0], S.gpr[6]._u32[0], S.gpr[8]._u32[0], S.gpr[10]._u32[0]);
}

static void base_state(uint32_t in, uint32_t out, uint32_t samples, uint32_t step)
{
    for (int i = 0; i < 128; i++) for (int k = 0; k < 4; k++) S.gpr[i]._u32[k] = rnd();
    for (int k = 0; k < 4; k++) S.gpr[9]._u32[k] = 0x38000000u;
    S.gpr[7]._u32[0] = in;
    S.gpr[6]._u32[0] = out;
    S.gpr[8]._u32[0] = out + samples * 4u;
    S.gpr[10]._u32[0] = step;
}

static void fill_ls(void) { for (uint32_t i = 0; i < SPU_LS_SIZE; i += 4) { const uint32_t v = rnd(); memcpy(S.ls + i, &v, 4); } }

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e9 + (double)t.tv_nsec; }

int main(int argc, char** argv)
{
    const long n = argc > 1 ? atol(argv[1]) : 20000;
    rs ^= (uint64_t)(argc > 2 ? atol(argv[2]) : 1) * 0x9E3779B97F4A7C15ull;
    _MM_SET_ROUNDING_MODE(_MM_ROUND_TOWARD_ZERO);
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    g_spu_float_rz = 1;
    memset(&S, 0, sizeof S);
    S.ls = S.ls_store;

    if (argc > 3) {
        static const uint32_t length[] = { 36, 256 };
        for (int l = 0; l < 2; l++) {
            fill_ls();
            base_state(0x10000, 0x20000, length[l], 4);
            double best[2] = { 1e18, 1e18 };
            for (int rep = 0; rep < 20; rep++)
                for (int native = 0; native < 2; native++) {
                    const double t0 = now();
                    for (int i = 0; i < 4000; i++) {
                        S.gpr[7]._u32[0] = 0x10000; S.gpr[6]._u32[0] = 0x20000;
                        if (native) aud_pcm16_hook(&S); else lifted_pcm16(&S);
                        __asm__ volatile("" : : : "memory");
                    }
                    const double t = (now() - t0) / 4000.0;
                    if (t < best[native]) best[native] = t;
                }
            printf("bench %u samples: lifted %.1f ns, native %.1f ns (%.1fx)\n", length[l], best[0], best[1], best[0] / best[1]);
        }
        return 0;
    }

    for (uint32_t value = 0; value < 0x10000u; value += 4096u) {
        fill_ls();
        for (uint32_t i = 0; i < 4096; i++) { S.ls[0x10000 + 2 * i] = (uint8_t)((value + i) >> 8); S.ls[0x10001 + 2 * i] = (uint8_t)(value + i); }
        base_state(0x10000, 0x20000, 4096, 2);
        one("all inputs");
    }
    const unsigned long long exhaustive = differ;
    printf("all 65,536 inputs: %llu runs, %llu differ\n", cases, exhaustive);

    static const uint32_t steps[] = { 2, 4, 8, 12, 16 };
    fill_ls();
    for (long c = 0; c < n; c++) {
        if ((c & 63) == 0) fill_ls();
        const uint32_t step = rnd() % 4 ? steps[rnd() % 5] : rnd() % 64;
        const uint32_t samples = rnd() % 8 == 0 ? 1 + rnd() % 3 : 1 + rnd() % 600;
        const uint32_t in = rnd() % 8 == 0 ? rnd() : rnd() % SPU_LS_SIZE;
        uint32_t out = rnd() % SPU_LS_SIZE;
        if (rnd() % 4 == 0) out = (in + (rnd() % 256) - 128) & (SPU_LS_SIZE - 1);
        base_state(in, out, samples, step);
        if (rnd() % 8 == 0) S.gpr[8]._u32[0] = out + rnd() % 2400;       /* an end that is not a multiple of four */
        if (rnd() % 16 == 0) S.gpr[8]._u32[0] = out - rnd() % 64;        /* one pass */
        one("random");
    }
    printf("random: %llu runs in total, native took %llu, %llu differ\n", cases, taken, differ - exhaustive);
    return differ || taken * 10 < cases * 9 ? 1 : 0;
}
