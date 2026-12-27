/* aud_dec_loops.h -- the hot float loops of aud_decf_3650, by hand (PS3_NATIVE_AUD_DEC_LOOPS, a bit mask; 0 = the generated statements only):
 * bit 0 (1): 0x36C0 0x3738 0x37C8, one complex value per pass        bit 1 (2): 0x3948 0x39B8
 * bit 2 (4): 0x3E90 0x3F68                                           bit 3 (8): 0x4068
 * Each function runs before its loop's label and does every pass but the last, then moves the loop-carried registers forward; the generated
 * statements do the last pass, so every register they set ends as the lifted code leaves it. A pass whose float verdict fails (the same test as
 * the speculative run: a result not below FLT_MAX in magnitude) stores nothing and is left, with all later ones, to the generated statements.
 * Loads and stores of a pass keep the lifted order; where the lifted code loads a twiddle after a store, a pass whose addresses meet is left too.
 * Results that only feed a later operation are not turned from -0 into +0: the sign of a zero operand can only change the sign of a zero result,
 * and every stored result is flushed. Operation order, fused multiply-adds and the rounding mode (checked by the caller) are the lifted ones. */
#ifndef AUD_DEC_LOOPS_H
#define AUD_DEC_LOOPS_H

#define AUD_LOOP_PAIRS 1u
#define AUD_LOOP_BUTTERFLY 2u
#define AUD_LOOP_RADIX8 4u
#define AUD_LOOP_LAST 8u
#define AUD_LOOP_ALL 15u
#define AUD_LOOP_GROUPS 4
#define AUD_QUAD_MASK (SPU_LS_MASK & ~15u)
#define AUD_LIMIT 0x7F7FFFFFu

static unsigned s_loops;
static _Thread_local unsigned long long t_loop_passes[AUD_LOOP_GROUPS], t_loop_bails[AUD_LOOP_GROUPS];

#if defined(__aarch64__)
typedef float32x4_t audq;
typedef float32x2_t audp;
typedef uint32x4_t audq_mag;
typedef uint32x2_t audp_mag;
#define AUD_INL static inline __attribute__((always_inline))
AUD_INL audq audq_load(const uint8_t* ls, uint32_t a) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(ls + (a & AUD_QUAD_MASK)))); }
AUD_INL void audq_store(uint8_t* ls, uint32_t a, audq v)
{
    const uint32x4_t x = vreinterpretq_u32_f32(v);
    vst1q_u8(ls + (a & AUD_QUAD_MASK), vrev32q_u8(vreinterpretq_u8_u32(vandq_u32(x, vtstq_u32(x, vdupq_n_u32(0x7F800000u))))));
}
AUD_INL audq audq_reg(const u128* r) { return vreinterpretq_f32_u32(vld1q_u32(r->_u32)); }
AUD_INL audq audq_mul(audq a, audq b) { return vmulq_f32(a, b); }
AUD_INL audq audq_add(audq a, audq b) { return vaddq_f32(a, b); }
AUD_INL audq audq_sub(audq a, audq b) { return vsubq_f32(a, b); }
AUD_INL audq audq_fma(audq a, audq b, audq c) { return vfmaq_f32(c, a, b); }
AUD_INL audq audq_fms(audq a, audq b, audq c) { return vfmaq_f32(vnegq_f32(c), a, b); }
AUD_INL audq audq_flip(audq a, uint32_t s0, uint32_t s1, uint32_t s2, uint32_t s3)
{
    const uint32_t m[4] = { s0, s1, s2, s3 };
    return vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(a), vld1q_u32(m)));
}
AUD_INL audq_mag audq_mag_zero(void) { return vdupq_n_u32(0); }
AUD_INL audq_mag audq_mag_add(audq_mag m, audq v) { return vmaxq_u32(m, vreinterpretq_u32_f32(vabsq_f32(v))); }
AUD_INL int audq_mag_ok(audq_mag m) { return vmaxvq_u32(m) < AUD_LIMIT; }
AUD_INL audp audp_load(const uint8_t* ls, uint32_t a0, uint32_t a1)
{
    uint32x2_t v = vdup_n_u32(0);
    v = vld1_lane_u32((const uint32_t*)(const void*)(ls + (a0 & SPU_LS_MASK)), v, 0);
    v = vld1_lane_u32((const uint32_t*)(const void*)(ls + (a1 & SPU_LS_MASK)), v, 1);
    return vreinterpret_f32_u8(vrev32_u8(vreinterpret_u8_u32(v)));
}
AUD_INL void audp_store(uint8_t* ls, uint32_t a0, uint32_t a1, audp v)
{
    const uint32x2_t x = vreinterpret_u32_f32(v);
    const uint32x2_t b = vreinterpret_u32_u8(vrev32_u8(vreinterpret_u8_u32(vand_u32(x, vtst_u32(x, vdup_n_u32(0x7F800000u))))));
    vst1_lane_u32((uint32_t*)(void*)(ls + (a0 & SPU_LS_MASK)), b, 0);
    vst1_lane_u32((uint32_t*)(void*)(ls + (a1 & SPU_LS_MASK)), b, 1);
}
AUD_INL audp audp_low_twice(audp a) { return vdup_lane_f32(a, 0); }
AUD_INL audp audp_high_twice(audp a) { return vdup_lane_f32(a, 1); }
AUD_INL audp audp_swap(audp a) { return vrev64_f32(a); }
AUD_INL audp audp_mul(audp a, audp b) { return vmul_f32(a, b); }
AUD_INL audp audp_fma(audp a, audp b, audp c) { return vfma_f32(c, a, b); }
AUD_INL audp audp_neg_second(audp a) { return vreinterpret_f32_u32(veor_u32(vreinterpret_u32_f32(a), vcreate_u32(0x8000000000000000ull))); }
AUD_INL audp_mag audp_mag_zero(void) { return vdup_n_u32(0); }
AUD_INL audp_mag audp_mag_add(audp_mag m, audp v) { return vmax_u32(m, vreinterpret_u32_f32(vabs_f32(v))); }
AUD_INL int audp_mag_ok(audp_mag m) { return vmaxv_u32(m) < AUD_LIMIT; }
#else
typedef __m128 audq;
typedef __m128 audp;
typedef __m128i audq_mag;
typedef __m128i audp_mag;
#define AUD_INL static inline __attribute__((always_inline))
AUD_INL __m128i aud_bswap4(__m128i v) { return _mm_shuffle_epi8(v, _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)); }
AUD_INL __m128i aud_flushv(__m128i x) { return _mm_andnot_si128(_mm_cmpeq_epi32(_mm_and_si128(x, _mm_set1_epi32(0x7F800000)), _mm_setzero_si128()), x); }
AUD_INL audq audq_load(const uint8_t* ls, uint32_t a) { return _mm_castsi128_ps(aud_bswap4(_mm_loadu_si128((const __m128i*)(const void*)(ls + (a & AUD_QUAD_MASK))))); }
AUD_INL void audq_store(uint8_t* ls, uint32_t a, audq v) { _mm_storeu_si128((__m128i*)(void*)(ls + (a & AUD_QUAD_MASK)), aud_bswap4(aud_flushv(_mm_castps_si128(v)))); }
AUD_INL audq audq_reg(const u128* r) { return _mm_castsi128_ps(_mm_loadu_si128((const __m128i*)(const void*)r->_u32)); }
AUD_INL audq audq_mul(audq a, audq b) { return _mm_mul_ps(a, b); }
AUD_INL audq audq_add(audq a, audq b) { return _mm_add_ps(a, b); }
AUD_INL audq audq_sub(audq a, audq b) { return _mm_sub_ps(a, b); }
AUD_INL audq audq_fma(audq a, audq b, audq c) { return _mm_fmadd_ps(a, b, c); }
AUD_INL audq audq_fms(audq a, audq b, audq c) { return _mm_fmsub_ps(a, b, c); }
AUD_INL audq audq_flip(audq a, uint32_t s0, uint32_t s1, uint32_t s2, uint32_t s3)
{
    return _mm_xor_ps(a, _mm_castsi128_ps(_mm_setr_epi32((int)s0, (int)s1, (int)s2, (int)s3)));
}
AUD_INL audq_mag audq_mag_zero(void) { return _mm_setzero_si128(); }
AUD_INL audq_mag audq_mag_add(audq_mag m, audq v) { return _mm_max_epu32(m, _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7FFFFFFF))); }
AUD_INL int audq_mag_ok(audq_mag m) { return _mm_testz_si128(_mm_cmpgt_epi32(m, _mm_set1_epi32((int)AUD_LIMIT - 1)), _mm_set1_epi32(-1)); }
AUD_INL audp audp_load(const uint8_t* ls, uint32_t a0, uint32_t a1)
{
    uint32_t w0, w1;
    memcpy(&w0, ls + (a0 & SPU_LS_MASK), 4);
    memcpy(&w1, ls + (a1 & SPU_LS_MASK), 4);
    return _mm_castsi128_ps(aud_bswap4(_mm_setr_epi32((int)w0, (int)w1, 0, 0)));
}
AUD_INL void audp_store(uint8_t* ls, uint32_t a0, uint32_t a1, audp v)
{
    const __m128i b = aud_bswap4(aud_flushv(_mm_castps_si128(v)));
    const uint32_t w0 = (uint32_t)_mm_cvtsi128_si32(b), w1 = (uint32_t)_mm_extract_epi32(b, 1);
    memcpy(ls + (a0 & SPU_LS_MASK), &w0, 4);
    memcpy(ls + (a1 & SPU_LS_MASK), &w1, 4);
}
AUD_INL audp audp_low_twice(audp a) { return _mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 2, 0, 0)); }
AUD_INL audp audp_high_twice(audp a) { return _mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 2, 1, 1)); }
AUD_INL audp audp_swap(audp a) { return _mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 2, 0, 1)); }
AUD_INL audp audp_mul(audp a, audp b) { return _mm_mul_ps(a, b); }
AUD_INL audp audp_fma(audp a, audp b, audp c) { return _mm_fmadd_ps(a, b, c); }
AUD_INL audp audp_neg_second(audp a) { return _mm_xor_ps(a, _mm_castsi128_ps(_mm_setr_epi32(0, (int)0x80000000u, 0, 0))); }
AUD_INL audp_mag audp_mag_zero(void) { return _mm_setzero_si128(); }
AUD_INL audp_mag audp_mag_add(audp_mag m, audp v) { return audq_mag_add(m, v); }
AUD_INL int audp_mag_ok(audp_mag m) { return audq_mag_ok(m); }
#endif

#define AUDQ_PICK(a, b, i0, i1, i2, i3) __builtin_shufflevector((a), (b), (i0), (i1), (i2), (i3))

AUD_INL void aud_advance(u128* reg, const u128* stride, uint32_t passes)
{
    for (int lane = 0; lane < 4; lane++) reg->_u32[lane] += passes * stride->_u32[lane];
}
AUD_INL void aud_advance_by(u128* reg, uint32_t stride, uint32_t passes)
{
    for (int lane = 0; lane < 4; lane++) reg->_u32[lane] += passes * stride;
}
AUD_INL int aud_loop_on(unsigned group_bit) { return __builtin_expect((s_loops & group_bit) != 0, 0) && !SPU_LS_DBG_ON; }
AUD_INL void aud_loop_count(int group, uint32_t passes, int bailed)
{
    t_loop_passes[group] += passes;
    t_loop_bails[group] += (unsigned)bailed;
}

/* x = { x0, x8 }, t = { t0, t1 }: p = x * t[multiply], r = x * t[the other] + { p1, -p0 } */
AUD_INL audp aud_pair(audp x, audp t, int multiply, audp_mag* mag)
{
    const audp p = audp_mul(x, multiply ? audp_high_twice(t) : audp_low_twice(t));
    const audp r = audp_fma(x, multiply ? audp_low_twice(t) : audp_high_twice(t), audp_neg_second(audp_swap(p)));
    *mag = audp_mag_add(audp_mag_add(*mag, p), r);
    return r;
}

/* loc_000036C0 (data r14 falling, twiddle r15, last pass when r14 - 16 < r22) and loc_00003738 (r14, twiddle r15 stepping r56, end r32):
 * the same pass with the two twiddle words exchanged */
AUD_INL void aud_loop_pair_falling(spu_context* ctx, u128* R, int stride_reg, int end_reg, int multiply)
{
    if (!aud_loop_on(AUD_LOOP_PAIRS)) return;
    uint32_t data = R[14]._u32[0], tw = R[15]._u32[0];
    const uint32_t stride = R[stride_reg]._u32[0], end = R[end_reg]._u32[0];
    if ((data | tw | stride) & 3u) return;
    uint8_t* const ls = SPU_LS_BASE(ctx);
    uint32_t passes = 0;
    int bailed = 0;
    while (end <= data - 16u) {
        const audp x = audp_load(ls, data, data + 8u), t = audp_load(ls, tw, tw + 4u);
        audp_mag mag = audp_mag_zero();
        const audp r = aud_pair(x, t, multiply, &mag);
        if (__builtin_expect(!audp_mag_ok(mag), 0)) { bailed = 1; break; }
        audp_store(ls, data, data + 8u, r);
        data -= 16u;
        tw += stride;
        passes++;
    }
    aud_advance_by(&R[14], 0u - 16u, passes);
    aud_advance(&R[15], &R[stride_reg], passes);
    aud_loop_count(0, passes, bailed);
}
AUD_INL void aud_dec_loop_36C0(spu_context* ctx, u128* R) { aud_loop_pair_falling(ctx, R, 37, 22, 1); }
AUD_INL void aud_dec_loop_3738(spu_context* ctx, u128* R) { aud_loop_pair_falling(ctx, R, 56, 32, 0); }

/* loc_000037C8: a value at r19 (rising) and one at r18 (falling), twiddles at r21 and r20 */
AUD_INL void aud_dec_loop_37C8(spu_context* ctx, u128* R)
{
    if (!aud_loop_on(AUD_LOOP_PAIRS)) return;
    uint32_t low = R[19]._u32[0], high = R[18]._u32[0], tw_low = R[21]._u32[0], tw_high = R[20]._u32[0];
    const uint32_t stride = R[37]._u32[0], end = R[22]._u32[0];
    if ((low | high | tw_low | tw_high | stride) & 3u) return;
    uint8_t* const ls = SPU_LS_BASE(ctx);
    uint32_t passes = 0;
    int bailed = 0;
    while (end <= high - 16u) {
        const uint32_t h0 = high & SPU_LS_MASK, h1 = (high + 8u) & SPU_LS_MASK, u0 = tw_high & SPU_LS_MASK, u1 = (tw_high + 4u) & SPU_LS_MASK;
        if (__builtin_expect(h0 == u0 || h0 == u1 || h1 == u0 || h1 == u1, 0)) { bailed = 1; break; }
        const audp a = audp_load(ls, low, low + 8u), t = audp_load(ls, tw_low, tw_low + 4u);
        const audp b = audp_load(ls, high, high + 8u), u = audp_load(ls, tw_high, tw_high + 4u);
        audp_mag mag = audp_mag_zero();
        const audp first = aud_pair(a, t, 0, &mag), second = aud_pair(b, u, 1, &mag);
        if (__builtin_expect(!audp_mag_ok(mag), 0)) { bailed = 1; break; }
        audp_store(ls, high + 8u, high, first);
        audp_store(ls, low + 8u, low, second);
        low += 16u;
        high -= 16u;
        tw_low += stride;
        tw_high += stride;
        passes++;
    }
    aud_advance_by(&R[18], 0u - 16u, passes);
    aud_advance_by(&R[19], 16u, passes);
    aud_advance(&R[20], &R[37], passes);
    aud_advance(&R[21], &R[37], passes);
    aud_loop_count(0, passes, bailed);
}

/* loc_00003948 (second = 0) and loc_000039B8 (second = 1): quadwords at r9 and r8, both falling, one twiddle quadword at r12 */
AUD_INL void aud_loop_butterfly(spu_context* ctx, u128* R, int second)
{
    if (!aud_loop_on(AUD_LOOP_BUTTERFLY)) return;
    uint32_t at_a = R[9]._u32[0], at_b = R[8]._u32[0], tw = R[12]._u32[0], count = R[10]._u32[0];
    const int stride_reg = second ? 13 : 11;
    const uint32_t stride = R[stride_reg]._u32[0], half = R[11]._u32[0], end = R[second ? 35 : 23]._u32[0];
    const audq sign = audq_reg(&R[second ? 25 : 26]);
    uint8_t* const ls = SPU_LS_BASE(ctx);
    uint32_t passes = 0;
    int bailed = 0;
    while (second ? count + stride + half > end : end > count) {
        if (__builtin_expect(((tw ^ at_a) & AUD_QUAD_MASK) == 0, 0)) { bailed = 1; break; }
        const audq a = audq_load(ls, at_a), b = audq_load(ls, at_b), w = audq_load(ls, tw);
        const audq even = AUDQ_PICK(a, b, 0, 4, 2, 6), odd = AUDQ_PICK(a, b, 1, 5, 3, 7);
        const audq sum = audq_add(even, odd), diff = audq_sub(even, odd);
        const audq turned = second ? audq_flip(AUDQ_PICK(diff, diff, 0, 2, 1, 3), 0, 0, 0, 0x80000000u)
                                   : audq_flip(AUDQ_PICK(diff, diff, 0, 2, 1, 3), 0, 0x80000000u, 0x80000000u, 0x80000000u);
        const audq left = second ? AUDQ_PICK(turned, turned, 1, 2, 0, 3) : AUDQ_PICK(turned, turned, 0, 3, 1, 2);
        const audq right = second ? AUDQ_PICK(turned, turned, 0, 3, 1, 2) : AUDQ_PICK(turned, turned, 1, 2, 0, 3);
        const audq first_product = audq_mul(left, AUDQ_PICK(w, w, 1, 1, 1, 1));
        const audq second_product = audq_mul(right, AUDQ_PICK(w, w, 0, 0, 0, 0));
        const audq out = audq_fma(first_product, sign, second_product);
        audq_mag mag = audq_mag_add(audq_mag_add(audq_mag_zero(), sum), diff);
        mag = audq_mag_add(audq_mag_add(audq_mag_add(mag, first_product), second_product), out);
        if (__builtin_expect(!audq_mag_ok(mag), 0)) { bailed = 1; break; }
        audq_store(ls, at_a, sum);
        audq_store(ls, at_b, out);
        at_a -= 16u;
        at_b -= 16u;
        tw += stride;
        count += stride;
        passes++;
    }
    aud_advance_by(&R[9], 0u - 16u, passes);
    aud_advance_by(&R[8], 0u - 16u, passes);
    aud_advance(&R[12], &R[stride_reg], passes);
    aud_advance(&R[10], &R[stride_reg], passes);
    aud_loop_count(1, passes, bailed);
}
AUD_INL void aud_dec_loop_3948(spu_context* ctx, u128* R) { aud_loop_butterfly(ctx, R, 0); }
AUD_INL void aud_dec_loop_39B8(spu_context* ctx, u128* R) { aud_loop_butterfly(ctx, R, 1); }

/* the 17-operation pass of loc_00003E90 / loc_00003F68: two data quadwords, two twiddle selections, the constant quadwords r21, r26, r29 */
AUD_INL void aud_radix8(audq a, audq b, audq m_one, audq m_two, audq k, audq l, audq scale, audq* out_a, audq* out_b, audq_mag* mag)
{
    const audq e8 = audq_fma(AUDQ_PICK(a, b, 6, 1, 4, 3), k, AUDQ_PICK(a, b, 0, 7, 2, 5));
    const audq e68 = audq_fma(AUDQ_PICK(a, b, 1, 6, 3, 4), l, AUDQ_PICK(a, b, 7, 0, 5, 2));
    const audq e62 = audq_fma(AUDQ_PICK(a, b, 4, 3, 6, 1), k, AUDQ_PICK(a, b, 2, 5, 0, 7));
    const audq e60 = audq_fma(AUDQ_PICK(a, b, 3, 4, 1, 6), l, AUDQ_PICK(a, b, 5, 2, 7, 0));
    const audq e54 = audq_fma(AUDQ_PICK(b, b, 1, 0, 3, 2), k, AUDQ_PICK(a, a, 3, 2, 1, 0));
    const audq e50 = audq_fma(AUDQ_PICK(b, b, 3, 2, 1, 0), k, AUDQ_PICK(a, a, 1, 0, 3, 2));
    const audq x = audq_mul(e8, m_one);
    const audq y = audq_mul(e68, m_two);
    const audq u = audq_mul(e62, AUDQ_PICK(m_one, m_one, 2, 3, 0, 1));
    const audq v = audq_mul(e60, AUDQ_PICK(m_two, m_two, 2, 3, 0, 1));
    const audq e51 = audq_fma(y, k, x);
    const audq e49 = audq_mul(e54, k);
    const audq e48 = audq_fma(v, k, u);
    const audq e47 = audq_add(e50, e51);
    const audq e15 = audq_fma(e48, l, e49);
    *out_a = audq_mul(e47, scale);
    *out_b = audq_mul(e15, scale);
    audq_mag m = audq_mag_add(audq_mag_add(audq_mag_add(*mag, e8), e68), e62);
    m = audq_mag_add(audq_mag_add(audq_mag_add(m, e60), e54), e50);
    m = audq_mag_add(audq_mag_add(audq_mag_add(m, x), y), u);
    m = audq_mag_add(audq_mag_add(audq_mag_add(m, v), e51), e49);
    m = audq_mag_add(audq_mag_add(audq_mag_add(m, e48), e47), e15);
    *mag = audq_mag_add(audq_mag_add(m, *out_a), *out_b);
}

AUD_INL void aud_dec_loop_3E90(spu_context* ctx, u128* R)
{
    if (!aud_loop_on(AUD_LOOP_RADIX8)) return;
    uint32_t low = R[20]._u32[0], high = R[19]._u32[0], tw_one = R[25]._u32[0], tw_two = R[23]._u32[0], count = R[22]._u32[0];
    const uint32_t stride = R[24]._u32[0], end = R[30]._u32[0];
    const audq k = audq_reg(&R[21]), l = audq_reg(&R[26]), scale = audq_reg(&R[29]);
    uint8_t* const ls = SPU_LS_BASE(ctx);
    uint32_t passes = 0;
    int bailed = 0;
    while (end > count) {
        const audq a = audq_load(ls, low), b = audq_load(ls, high - 16u), p = audq_load(ls, tw_one), s = audq_load(ls, tw_two);
        audq out_a, out_b;
        audq_mag mag = audq_mag_zero();
        aud_radix8(a, b, AUDQ_PICK(p, s, 1, 1, 5, 5), AUDQ_PICK(p, s, 0, 0, 4, 4), k, l, scale, &out_a, &out_b, &mag);
        if (__builtin_expect(!audq_mag_ok(mag), 0)) { bailed = 1; break; }
        audq_store(ls, low, out_a);
        audq_store(ls, high - 16u, out_b);
        low += 16u;
        high -= 16u;
        tw_one += stride;
        tw_two += stride;
        count += stride;
        passes++;
    }
    aud_advance_by(&R[19], 0u - 16u, passes);
    aud_advance_by(&R[20], 16u, passes);
    aud_advance(&R[22], &R[24], passes);
    aud_advance(&R[25], &R[24], passes);
    aud_advance(&R[23], &R[24], passes);
    aud_loop_count(2, passes, bailed);
}

AUD_INL void aud_dec_loop_3F68(spu_context* ctx, u128* R)
{
    if (!aud_loop_on(AUD_LOOP_RADIX8)) return;
    uint32_t low = R[20]._u32[0], high = R[19]._u32[0], offset = R[17]._u32[0];
    const uint32_t stride = R[18]._u32[0], base = R[25]._u32[0], one = R[56]._u32[0], two = R[22]._u32[0];
    const audq k = audq_reg(&R[21]), l = audq_reg(&R[26]), scale = audq_reg(&R[29]);
    uint8_t* const ls = SPU_LS_BASE(ctx);
    uint32_t passes = 0;
    int bailed = 0;
    while (high - 16u > low + 16u) {
        const uint32_t tw = base + offset;
        const audq a = audq_load(ls, low), b = audq_load(ls, high - 16u), p = audq_load(ls, one + tw), s = audq_load(ls, two + tw);
        audq out_a, out_b;
        audq_mag mag = audq_mag_zero();
        aud_radix8(a, b, AUDQ_PICK(p, s, 0, 0, 4, 4), AUDQ_PICK(p, s, 1, 1, 5, 5), k, l, scale, &out_a, &out_b, &mag);
        if (__builtin_expect(!audq_mag_ok(mag), 0)) { bailed = 1; break; }
        audq_store(ls, low, out_a);
        audq_store(ls, high - 16u, out_b);
        low += 16u;
        high -= 16u;
        offset += stride;
        passes++;
    }
    aud_advance_by(&R[19], 0u - 16u, passes);
    aud_advance_by(&R[20], 16u, passes);
    aud_advance(&R[17], &R[18], passes);
    aud_loop_count(2, passes, bailed);
}

/* loc_00004068: data at r32 up to r44, two twiddle quadwords at r7 + r8 and r10 + r7 + r8 */
AUD_INL void aud_dec_loop_4068(spu_context* ctx, u128* R)
{
    if (!aud_loop_on(AUD_LOOP_LAST)) return;
    uint32_t data = R[32]._u32[0], offset = R[7]._u32[0];
    const uint32_t stride = R[9]._u32[0], base = R[8]._u32[0], gap = R[10]._u32[0], end = R[44]._u32[0];
    const audq k = audq_reg(&R[21]);
    uint8_t* const ls = SPU_LS_BASE(ctx);
    uint32_t passes = 0;
    int bailed = 0;
    while (end > data + 16u) {
        const audq x = audq_load(ls, data), p = audq_load(ls, offset + base), s = audq_load(ls, gap + offset + base);
        const audq scaled = audq_mul(x, k);
        const audq crossed = audq_mul(AUDQ_PICK(x, x, 1, 0, 3, 2), AUDQ_PICK(p, s, 1, 1, 5, 5));
        const audq out = audq_fms(scaled, AUDQ_PICK(p, s, 0, 0, 4, 4), crossed);
        const audq_mag mag = audq_mag_add(audq_mag_add(audq_mag_add(audq_mag_zero(), scaled), crossed), out);
        if (__builtin_expect(!audq_mag_ok(mag), 0)) { bailed = 1; break; }
        audq_store(ls, data, out);
        data += 16u;
        offset += stride;
        passes++;
    }
    aud_advance_by(&R[32], 16u, passes);
    aud_advance(&R[7], &R[9], passes);
    aud_loop_count(3, passes, bailed);
}

static unsigned aud_loops_from_env(void)
{
    const char* e = getenv("PS3_NATIVE_AUD_DEC_LOOPS");
    return e && e[0] ? (unsigned)strtoul(e, 0, 0) & AUD_LOOP_ALL : 0u;
}
#endif
