/* The RZ wrappers' NEON extended-range fallback (spu__ext_fa/fm/fma, SPU_EXT_FLOAT_NEON in spu_helpers.h) against the
 * exact integer lanes (spu__fa_lane, spu__fm_lane, spu__fma_lane), arm64. Run from engine/runtime/spu/tests:
 *
 *   a64cc -O2 -ffp-contract=off -march=armv8-a -I .. -I ../../../include test_spu_ext_float_neon.c -o t -lm && a64run ./t
 *
 * Under FPCR round toward zero + flush to zero: both the whole spu__arz_* ops and the fallbacks must match every
 * lane. Negative control: `./t nearest` runs the same cases in the default rounding mode and must report mismatches. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "spu_context.h"
#include "spu_helpers.h"

#define VECTORS 3000000u

static uint64_t s_state = 0x9E3779B97F4A7C15ull;
static uint32_t next_random(void)
{
    s_state ^= s_state << 13;
    s_state ^= s_state >> 7;
    s_state ^= s_state << 17;
    return (uint32_t)(s_state >> 16);
}

static uint32_t next_single(const uint32_t* previous)
{
    static const uint32_t specials[] = { 0x00000000u, 0x80000000u, 0x00000001u, 0x807FFFFFu, 0x00800000u, 0x80800000u,
        0x3F800000u, 0xBF800000u, 0x3F800001u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x7F800000u, 0xFF800000u, 0x7FC00000u,
        0x7FB50000u, 0x7F350000u, 0x7FFFF800u, 0x7FFFFFFEu, 0x7FFFFFFFu, 0xFFFFFFFFu, 0x00FFFFFFu, 0x34000000u };
    const uint32_t r = next_random(), pick = r & 7u;
    if (pick == 0) return specials[(r >> 3) % (sizeof specials / sizeof *specials)];
    if (pick == 1 && previous) return *previous ^ (r & 0x80000007u);
    if (pick == 2) return (r & 0x807FFFFFu) | ((1u + (r >> 24) % 8u) << 23);
    if (pick == 3) return (r & 0x807FFFFFu) | ((255u - (r >> 24) % 3u) << 23);
    if (pick == 4) return (r & 0x807FFFFFu) | ((96u + (r >> 24) % 64u) << 23);
    return next_random();
}

int main(int argc, char** argv)
{
    const int is_negative_control = argc > 1 && !strcmp(argv[1], "nearest");
    if (!is_negative_control) spu__fpcr_set(spu__fpcr_get() | SPU_FPCR_RZFZ);
    uint64_t mismatches = 0, lanes = 0;
    static const char* const names[] = { "fa", "fs", "fm", "fma", "fms", "fnms" };
    uint64_t per_op[6] = { 0 };
    for (uint32_t n = 0; n < VECTORS; n++) {
        u128 a, b, c;
        for (int i = 0; i < 4; i++) {
            a._u32[i] = next_single(NULL);
            b._u32[i] = next_single(&a._u32[i]);
            c._u32[i] = next_single(&b._u32[i]);
        }
        const uint32x4_t xa = vld1q_u32(a._u32), xb = vld1q_u32(b._u32), xc = vld1q_u32(c._u32);
        const u128 got[6][2] = {
            { spu__arz_fa(a, b, 0), spu__nv_u128(spu__ext_fa(xa, xb, 0)) },
            { spu__arz_fa(a, b, 0x80000000u), spu__nv_u128(spu__ext_fa(xa, xb, 0x80000000u)) },
            { spu__arz_fm(a, b), spu__nv_u128(spu__ext_fm(xa, xb)) },
            { spu__arz_fma(a, b, c, 0, 0), spu__nv_u128(spu__ext_fma(xa, xb, xc, 0, 0)) },
            { spu__arz_fma(a, b, c, 0, 0x80000000u), spu__nv_u128(spu__ext_fma(xa, xb, xc, 0, 0x80000000u)) },
            { spu__arz_fma(a, b, c, 0x80000000u, 0), spu__nv_u128(spu__ext_fma(xa, xb, xc, 0x80000000u, 0)) },
        };
        for (int i = 0; i < 4; i++) {
            const uint32_t x = a._u32[i], y = b._u32[i], z = c._u32[i];
            const uint32_t want[6] = { spu__fa_lane(x, y), spu__fa_lane(x, y ^ 0x80000000u), spu__fm_lane(x, y),
                spu__fma_lane(x, y, z, 0, 0), spu__fma_lane(x, y, z, 0, 0x80000000u), spu__fma_lane(x, y, z, 0x80000000u, 0) };
            for (int op = 0; op < 6; op++)
                for (int form = 0; form < 2; form++, lanes++)
                    if (got[op][form]._u32[i] != want[op]) {
                        if (!is_negative_control && mismatches < 10)
                            printf("%s %s x=%08X y=%08X z=%08X got=%08X want=%08X\n", names[op], form ? "extended" : "op",
                                   x, y, z, got[op][form]._u32[i], want[op]);
                        mismatches++;
                        per_op[op]++;
                    }
        }
    }
    printf("%s: %llu lane results, %llu mismatches (fa %llu fs %llu fm %llu fma %llu fms %llu fnms %llu)\n",
           is_negative_control ? "negative control (round to nearest)" : "RZ+FZ", (unsigned long long)lanes,
           (unsigned long long)mismatches, (unsigned long long)per_op[0], (unsigned long long)per_op[1],
           (unsigned long long)per_op[2], (unsigned long long)per_op[3], (unsigned long long)per_op[4],
           (unsigned long long)per_op[5]);
    return mismatches ? 1 : 0;
}
