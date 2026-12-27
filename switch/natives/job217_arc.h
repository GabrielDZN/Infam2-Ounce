/* job217_arc.h -- what the hand-written kernels of job 217 share: the SPU operations on values that are known to be in range, the reciprocal and
 * reciprocal square root of one lane, and the random number generator held in registers for a loop.
 *
 * When a plain host operation is the SPU operation. With FPCR round-toward-zero + flush-to-zero the host and the SPU give the same bits for
 * add, subtract, multiply and fused multiply-add when no operand is an infinity or NaN pattern and the result is below the largest finite number:
 * both truncate, both read denormals as zero and flush tiny results. Only the sign of a zero may differ. So the proof a kernel has to give is an
 * upper bound on the magnitudes, and it has to flush a zero wherever its sign bit can be seen. */
#ifndef JOB217_ARC_H
#define JOB217_ARC_H

typedef float arc_v4 __attribute__((vector_size(16)));

/* The barrier keeps the compiler from fusing a multiply into a following add (the SPU rounds those twice) and from folding constants in the
 * default rounding mode. */
#if defined(__aarch64__)
#define ARC_OPAQUE(x) __asm__("" : "+w"(x))
#else
#define ARC_OPAQUE(x) __asm__("" : "+x"(x))
#endif

K_AI float arc_add(float a, float b) { float r = a + b; ARC_OPAQUE(r); return r; }
K_AI float arc_sub(float a, float b) { float r = a - b; ARC_OPAQUE(r); return r; }
K_AI float arc_mul(float a, float b) { float r = a * b; ARC_OPAQUE(r); return r; }
K_AI float arc_madd(float a, float b, float c) { float r = __builtin_fmaf(a, b, c); ARC_OPAQUE(r); return r; }     /* a * b + c, fused */
K_AI float arc_nmsub(float a, float b, float c) { return arc_madd(-a, b, c); }                                     /* c - a * b, fused */

K_AI arc_v4 arc_vsplat(float a) { return (arc_v4){ a, a, a, a }; }
K_AI arc_v4 arc_vsub(arc_v4 a, arc_v4 b) { arc_v4 r = a - b; ARC_OPAQUE(r); return r; }
K_AI arc_v4 arc_vmul(arc_v4 a, arc_v4 b) { arc_v4 r = a * b; ARC_OPAQUE(r); return r; }
K_AI arc_v4 arc_vmadd(arc_v4 a, arc_v4 b, arc_v4 c)
{
#if defined(__aarch64__)
    arc_v4 r = (arc_v4)vfmaq_f32((float32x4_t)c, (float32x4_t)a, (float32x4_t)b);
#elif defined(__FMA__)
    arc_v4 r = (arc_v4)_mm_fmadd_ps((__m128)a, (__m128)b, (__m128)c);
#else
    arc_v4 r = { __builtin_fmaf(a[0], b[0], c[0]), __builtin_fmaf(a[1], b[1], c[1]), __builtin_fmaf(a[2], b[2], c[2]), __builtin_fmaf(a[3], b[3], c[3]) };
#endif
    ARC_OPAQUE(r);
    return r;
}

K_AI arc_v4 arc_vfrom(u128 a) { arc_v4 r; __builtin_memcpy(&r, &a, 16); return r; }
K_AI u128 arc_vto(arc_v4 a) { u128 r; __builtin_memcpy(&r, &a, 16); return r; }
K_AI u128 arc_flush(u128 a) { return K_FL(a, 0u, 0u, 0u, 0u); }
K_AI uint32_t arc_bits(float a) { uint32_t r; __builtin_memcpy(&r, &a, 4); return r; }
K_AI float arc_float(uint32_t a) { float r; __builtin_memcpy(&r, &a, 4); return r; }

/* |lane| <= limit in every lane of a and b; an infinity or NaN pattern is above any finite limit */
K_AI int arc_both_within(u128 a, u128 b, float limit)
{
#if defined(__aarch64__)
    const uint32x4_t magnitude = vdupq_n_u32(0x7FFFFFFFu);
    return vmaxvq_u32(vmaxq_u32(vandq_u32(vld1q_u32(a._u32), magnitude), vandq_u32(vld1q_u32(b._u32), magnitude))) <= arc_bits(limit);
#else
    uint32_t over = 0;
    for (int i = 0; i < 4; i++) over |= ((a._u32[i] & 0x7FFFFFFFu) > arc_bits(limit)) | ((b._u32[i] & 0x7FFFFFFFu) > arc_bits(limit));
    return !over;
#endif
}
K_AI int arc_within(float a, float limit) { return (arc_bits(a) & 0x7FFFFFFFu) <= arc_bits(limit); }

/* frest + fi on one lane, for a normal x whose exponent field is 1..252 (the estimate then has a non-zero exponent); frsqest + fi for a positive
 * normal x. The interpolation never borrows (k_fi_estimate, job217_fast.h). */
K_AI float arc_interpolate(uint32_t x, uint32_t estimate)
{
    const uint32_t high = (estimate << 9) & 0xFFF80000u;
    const uint32_t fraction = (high - (estimate & 0x3FFu) * (x & 0x7FFFFu)) >> 9;
    return arc_float((estimate & 0xFF800000u) | fraction);
}
K_AI float arc_reciprocal_estimate(float value)
{
    const uint32_t x = arc_bits(value);
    const uint32_t exponent = 253u - ((x >> 23) & 0xFFu);
    return arc_interpolate(x, (x & 0x80000000u) | (exponent << 23) | (spu_frest_fraction_lut[(x >> 18) & 0x1Fu] & 0x7FFFFFu));
}
K_AI float arc_rsqrt_estimate(float value)
{
    const uint32_t x = arc_bits(value);
    const uint32_t exponent = 190u - ((((x >> 23) & 0xFFu) + 1u) >> 1);
    return arc_interpolate(x, (exponent << 23) | (spu_frsqest_fraction_lut[(x >> 18) & 0x3Fu] & 0x7FFFFFu));
}
/* estimate and one Newton step, as the job writes them */
K_AI float arc_reciprocal(float x)
{
    const float y = arc_reciprocal_estimate(x);
    return arc_madd(arc_nmsub(y, x, 1.0f), y, y);
}
K_AI float arc_rsqrt(float x)
{
    const float y = arc_rsqrt_estimate(x);
    return arc_madd(arc_nmsub(x, arc_mul(y, y), 1.0f), arc_mul(y, 0.5f), y);
}
/* x*x + y*y + z*z in the job's order, from lanes 0..2 of two vectors */
K_AI float arc_dot3(arc_v4 a, arc_v4 b) { return arc_add(arc_add(arc_mul(a[0], b[0]), arc_mul(a[1], b[1])), arc_mul(a[2], b[2])); }

/* ---- the generator of 0x9A78 (j217_model, job217_native.c) for a run of draws after its table has been filled ----
 * The table stays in the store, where each draw exchanges one word; the state quad and the last-output quad are written by arc_rng_end. Nothing
 * else may read or write 0x9E50..0x9FFF between begin and end. */
#define ARC_RNG_STATE 0x9E50u
#define ARC_RNG_LAST  0x9F70u
#define ARC_RNG_TABLE 0x9F80u
#define ARC_RNG_NO_DRAW 32u
typedef struct { kv4 state; uint8_t* table; uint32_t last, slot; } arc_rng;

K_AI arc_rng arc_rng_begin(spu_context* ctx)
{
    arc_rng g;
    g.state = K_V(spu_ls_read128(ctx, ARC_RNG_STATE));
    g.table = SPU_LS_BASE(ctx) + ARC_RNG_TABLE;
    g.last = spu_ls_read128(ctx, ARC_RNG_LAST)._u32[0];
    g.slot = ARC_RNG_NO_DRAW;
    return g;
}
K_AI uint32_t arc_rng_next(arc_rng* g)
{
    const uint32_t slot = g->last & 31u;
    uint32_t stored;
    __builtin_memcpy(&stored, g->table + 4u * slot, 4);
    g->state = g->state * LCG_A + LCG_C;
    const uint32_t replacement = __builtin_bswap32(g->state[0]);
    __builtin_memcpy(g->table + 4u * slot, &replacement, 4);
    g->last = __builtin_bswap32(stored);
    g->slot = slot;
    return g->last & 0x3FFFFFFFu;
}
/* writes what the draws left behind; without a draw since begin the store already holds it */
K_AI void arc_rng_end(spu_context* ctx, const arc_rng* g)
{
    if (g->slot == ARC_RNG_NO_DRAW) return;
    const uint32_t word = g->slot & 3u;
    u128 quad = spu_ls_read128(ctx, ARC_RNG_TABLE + 4u * (g->slot - word)), rotated;
    quad._u32[word] = g->last;                               /* the quad as it was before the last draw's exchange */
    for (uint32_t i = 0; i < 4; i++) rotated._u32[i] = quad._u32[(i + word) & 3u];
    spu_ls_write128(ctx, ARC_RNG_STATE, K_U(g->state));
    spu_ls_write128(ctx, ARC_RNG_LAST, rotated);
}

typedef struct { uint32_t lo, hi; } arc_span;                /* bytes [lo, hi) of the store */
K_AI int arc_apart(arc_span a, arc_span b) { return a.hi <= b.lo || b.hi <= a.lo; }

#endif /* JOB217_ARC_H */
