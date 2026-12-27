/* aud_pcm16.h: the big-endian PCM16 to float loop of relocmod_008eb580 (image 306), function 0x30, LS 0x168..0x1A0.
 * Included by aud_gain_native.c: the build compiles the audio natives through fixed stubs, so this needs no stub of its own.
 *
 * The loop, per pass: s = big-endian halfword at r7 (its second byte wraps inside the quadword, as rotqby does), one float
 * s * 2^-15 (exact for all 65,536 inputs, so independent of the rounding mode) written to the word at r6; r7 += r10, r6 += 4,
 * again while r8 > r6. Every pass but the last is done here with plain loads and stores in the same order (overlapping
 * buffers behave as before); the last pass runs the lifted statements, so every register the loop leaves is exact.
 * PS3_NATIVE_AUD_PCM16=0 turns it off. There is no check run; test: test/run_test_pcm16.sh. */
#ifndef AUD_PCM16_H
#define AUD_PCM16_H

#define AUD_PCM16_SHA "a0c7a66c3c0ed111"   /* the lifted loop with its tail and back edge; patch_lifted.py pcm16 checks it */
#define PCM16_IMAGE 306u          /* relocmod_008eb580 in relocmods_register.c */
#define PCM16_KEY 0x168u
#define PCM16_MAX_PASSES 0x10000u

static int s_pcm16_on = 1;
static AudLog s_pcm16_log;
static unsigned long long s_pcm16_calls, s_pcm16_samples;

static int aud_pcm16_hook(spu_context* ctx)
{
    if (__builtin_expect(!s_pcm16_on, 0) || SPU_LS_DBG_ON) return 0;
    const uint32_t first_in = ctx->gpr[7]._u32[0], first_out = ctx->gpr[6]._u32[0];
    const uint32_t end = ctx->gpr[8]._u32[0], step = ctx->gpr[10]._u32[0];
    uint32_t passes = 1;
    if (end > first_out + 4u) passes = (end - first_out - 1u) / 4u + 1u;
    if (__builtin_expect(passes > PCM16_MAX_PASSES || first_out >= SPU_LS_SIZE, 0)) return 0;

    uint8_t* const ls = SPU_LS_BASE(ctx);
    uint32_t in = first_in, out = first_out;
    for (uint32_t pass = 1; pass < passes; pass++) {
        const uint8_t* const quad = ls + (in & SPU_LS_MASK & ~15u);
        const uint32_t at = in & 15u;
        const int16_t sample = (int16_t)(uint16_t)((quad[at] << 8) | quad[(at + 1u) & 15u]);
        const float value = (float)sample * 0x1p-15f;
        uint32_t bits;
        memcpy(&bits, &value, sizeof bits);
        bits = __builtin_bswap32(bits);
        memcpy(ls + (out & SPU_LS_MASK & ~3u), &bits, sizeof bits);
        in += step;
        out += 4u;
    }
    for (int lane = 0; lane < 4; lane++) {
        ctx->gpr[7]._u32[lane] += (passes - 1u) * ctx->gpr[10]._u32[lane];
        ctx->gpr[6]._u32[lane] += (passes - 1u) * 4u;
    }
    ctx->gpr[53] = spu_ai(ctx->gpr[7], 14);
    ctx->gpr[52] = spu_ls_read128(ctx, ctx->gpr[7]._u32[0] + 0x0);
    ctx->gpr[7] = spu_a(ctx->gpr[7], ctx->gpr[10]);
    ctx->gpr[46] = spu_ls_read128(ctx, ctx->gpr[6]._u32[0] + 0x0);
    ctx->gpr[48] = spu_cwd(ctx->gpr[6], 0);
    ctx->gpr[51] = spu_rotqby(ctx->gpr[52], ctx->gpr[53]);
    ctx->gpr[50] = spu_xshw(ctx->gpr[51]);
    ctx->gpr[49] = spu_csflt(ctx->gpr[50], 155);
    ctx->gpr[47] = spu_fm_lean(ctx->gpr[49], ctx->gpr[9]);
    ctx->gpr[45] = spu_shufb(ctx->gpr[47], ctx->gpr[46], ctx->gpr[48]);
    spu_ls_write128(ctx, ctx->gpr[6]._u32[0] + 0x0, ctx->gpr[45]);
    ctx->gpr[6] = spu_ai(ctx->gpr[6], 4);
    ctx->gpr[44] = spu_clgt(ctx->gpr[8], ctx->gpr[6]);

    const unsigned long long calls = __atomic_add_fetch(&s_pcm16_calls, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_pcm16_samples, passes, __ATOMIC_RELAXED);
    if (__builtin_expect(aud_first_run(&s_pcm16_log), 0)) fprintf(stderr, "[aud-pcm16] first native run\n");
    if (aud_stats_due(&s_pcm16_log, calls))
        fprintf(stderr, "[aud-pcm16] %llu calls native, %llu samples\n", calls, __atomic_load_n(&s_pcm16_samples, __ATOMIC_RELAXED));
    return 1;
}

__attribute__((constructor)) static void aud_pcm16_register(void)
{
    s_pcm16_on = aud_mode_from_env("PCM16") != 0;
    spu_native_register((int)PCM16_IMAGE, PCM16_KEY, aud_pcm16_hook);
}
#endif
