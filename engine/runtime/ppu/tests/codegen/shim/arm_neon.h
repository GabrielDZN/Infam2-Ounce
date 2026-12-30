/* arm_neon.h for the host tests of the rewritten forms: only the intrinsics ppu_vmx.h / ppu_vmx_neon.h use, lane by lane. Unlike a
 * plain lane-by-lane copy, the float operations follow the AArch64 NaN rules with FPCR.DN = 0 (FPProcessNaNs): a signalling operand
 * wins over a quiet one, an earlier operand over a later one, the NaN is returned quieted, and a generated NaN is 0x7FC00000. The
 * forms that skip a NaN clean-up can only be checked against these rules. Built with -DPPU_VMX_NEON_FORCE. */
#ifndef SHIM_ARM_NEON_H
#define SHIM_ARM_NEON_H
#include <stdint.h>
#include <string.h>
#include <math.h>

typedef struct { uint8_t v[16]; } uint8x16_t;
typedef struct { int8_t v[16]; } int8x16_t;
typedef struct { uint32_t v[4]; } uint32x4_t;
typedef struct { int32_t v[4]; } int32x4_t;
typedef struct { float v[4]; } float32x4_t;

#define SHIM_INL static inline

SHIM_INL uint8x16_t vld1q_u8(const uint8_t* p) { uint8x16_t r; memcpy(r.v, p, 16); return r; }
SHIM_INL void vst1q_u8(uint8_t* p, uint8x16_t x) { memcpy(p, x.v, 16); }
SHIM_INL uint8x16_t vrev32q_u8(uint8x16_t x) {
    uint8x16_t r;
    for (int w = 0; w < 4; w++) for (int b = 0; b < 4; b++) r.v[4 * w + b] = x.v[4 * w + 3 - b];
    return r;
}

#define SHIM_CAST(NAME, TO, FROM) SHIM_INL TO NAME(FROM x) { TO r; memcpy(&r, &x, 16); return r; }
SHIM_CAST(vreinterpretq_u32_u8, uint32x4_t, uint8x16_t)
SHIM_CAST(vreinterpretq_u8_u32, uint8x16_t, uint32x4_t)
SHIM_CAST(vreinterpretq_f32_u32, float32x4_t, uint32x4_t)
SHIM_CAST(vreinterpretq_u32_f32, uint32x4_t, float32x4_t)
SHIM_CAST(vreinterpretq_s32_u32, int32x4_t, uint32x4_t)
SHIM_CAST(vreinterpretq_u32_s32, uint32x4_t, int32x4_t)
SHIM_CAST(vreinterpretq_s8_u8, int8x16_t, uint8x16_t)
SHIM_CAST(vreinterpretq_u8_s8, uint8x16_t, int8x16_t)

SHIM_INL uint32x4_t vdupq_n_u32(uint32_t x) { uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = x; return r; }
SHIM_INL float32x4_t vdupq_n_f32(float x) { float32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = x; return r; }
SHIM_INL uint8x16_t vdupq_n_u8(uint8_t x) { uint8x16_t r; for (int i = 0; i < 16; i++) r.v[i] = x; return r; }

SHIM_INL uint32x4_t vandq_u32(uint32x4_t a, uint32x4_t b) { uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = a.v[i] & b.v[i]; return r; }
SHIM_INL uint32x4_t vorrq_u32(uint32x4_t a, uint32x4_t b) { uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = a.v[i] | b.v[i]; return r; }
SHIM_INL uint8x16_t vandq_u8(uint8x16_t a, uint8x16_t b) { uint8x16_t r; for (int i = 0; i < 16; i++) r.v[i] = a.v[i] & b.v[i]; return r; }
/* BSL: bits of a where the mask is 1, bits of b where it is 0 */
SHIM_INL uint32x4_t vmvnq_u32(uint32x4_t a) { uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = ~a.v[i]; return r; }
SHIM_INL uint32x4_t vbslq_u32(uint32x4_t m, uint32x4_t a, uint32x4_t b) {
    uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = (m.v[i] & a.v[i]) | (~m.v[i] & b.v[i]); return r;
}

#define SHIM_CMP_U(NAME, T, OP) SHIM_INL uint32x4_t NAME(T a, T b) { uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = (a.v[i] OP b.v[i]) ? 0xFFFFFFFFu : 0u; return r; }
SHIM_CMP_U(vceqq_u32, uint32x4_t, ==)
SHIM_CMP_U(vcgtq_u32, uint32x4_t, >)
SHIM_CMP_U(vcgtq_s32, int32x4_t, >)
SHIM_CMP_U(vceqq_f32, float32x4_t, ==)   /* an unordered compare (a NaN lane) is false, as FCMEQ / FCMGT / FCMGE / FCMLT give */
SHIM_CMP_U(vcgtq_f32, float32x4_t, >)
SHIM_CMP_U(vcgeq_f32, float32x4_t, >=)
SHIM_CMP_U(vcltq_f32, float32x4_t, <)
SHIM_CMP_U(vcleq_f32, float32x4_t, <=)
SHIM_CMP_U(vcgeq_u32, uint32x4_t, >=)
/* CMTST: all ones where (a & b) != 0 */
SHIM_INL uint32x4_t vtstq_u32(uint32x4_t a, uint32x4_t b) { uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = (a.v[i] & b.v[i]) ? 0xFFFFFFFFu : 0u; return r; }
SHIM_INL uint32x4_t vceqzq_f32(float32x4_t a) { uint32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = (a.v[i] == 0.0f) ? 0xFFFFFFFFu : 0u; return r; }

SHIM_INL uint32_t shim_bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
SHIM_INL float shim_float(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
SHIM_INL int shim_is_nan(uint32_t u) { return (u & 0x7FFFFFFFu) > 0x7F800000u; }
SHIM_INL int shim_is_snan(uint32_t u) { return shim_is_nan(u) && !(u & 0x00400000u); }
SHIM_INL float shim_default_nan(float r) { return shim_is_nan(shim_bits(r)) ? shim_float(0x7FC00000u) : r; }
/* the NaN the operands give, in operand order; 0 = no operand is a NaN */
SHIM_INL int shim_process_nans(const uint32_t* operands, int n, float* result) {
    for (int i = 0; i < n; i++) if (shim_is_snan(operands[i])) { *result = shim_float(operands[i] | 0x00400000u); return 1; }
    for (int i = 0; i < n; i++) if (shim_is_nan(operands[i])) { *result = shim_float(operands[i]); return 1; }
    return 0;
}
#define SHIM_FBIN(NAME, EXPR) SHIM_INL float32x4_t NAME(float32x4_t a, float32x4_t b) { float32x4_t r; for (int i = 0; i < 4; i++) { \
    const uint32_t op[2] = { shim_bits(a.v[i]), shim_bits(b.v[i]) }; if (!shim_process_nans(op, 2, &r.v[i])) r.v[i] = shim_default_nan(EXPR); } return r; }
SHIM_FBIN(vaddq_f32, a.v[i] + b.v[i])
SHIM_FBIN(vsubq_f32, a.v[i] - b.v[i])
SHIM_FBIN(vmulq_f32, a.v[i] * b.v[i])
SHIM_FBIN(vdivq_f32, a.v[i] / b.v[i])
SHIM_INL float32x4_t vsqrtq_f32(float32x4_t a) { float32x4_t r; for (int i = 0; i < 4; i++) {
    const uint32_t op[1] = { shim_bits(a.v[i]) }; if (!shim_process_nans(op, 1, &r.v[i])) r.v[i] = shim_default_nan(sqrtf(a.v[i])); } return r; }
/* FMLA: a + b*c with one rounding; operand order addend, b, c; a quiet NaN addend with infinity times zero gives the default NaN */
SHIM_INL float32x4_t vfmaq_f32(float32x4_t a, float32x4_t b, float32x4_t c) {
    float32x4_t r;
    for (int i = 0; i < 4; i++) {
        const uint32_t op[3] = { shim_bits(a.v[i]), shim_bits(b.v[i]), shim_bits(c.v[i]) };
        const int inf_times_zero = (isinf(b.v[i]) && c.v[i] == 0.0f) || (isinf(c.v[i]) && b.v[i] == 0.0f);
        if (inf_times_zero && shim_is_nan(op[0]) && !shim_is_snan(op[0])) r.v[i] = shim_float(0x7FC00000u);
        else if (!shim_process_nans(op, 3, &r.v[i])) r.v[i] = shim_default_nan(fmaf(b.v[i], c.v[i], a.v[i]));
    }
    return r;
}
SHIM_INL float32x4_t vnegq_f32(float32x4_t a) {
    float32x4_t r; for (int i = 0; i < 4; i++) { uint32_t u; memcpy(&u, &a.v[i], 4); u ^= 0x80000000u; memcpy(&r.v[i], &u, 4); } return r;
}
SHIM_INL int32x4_t vnegq_s32(int32x4_t a) { int32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = (int32_t)(0u - (uint32_t)a.v[i]); return r; }
SHIM_INL int8x16_t vnegq_s8(int8x16_t a) { int8x16_t r; for (int i = 0; i < 16; i++) r.v[i] = (int8_t)(0u - (uint8_t)a.v[i]); return r; }

SHIM_INL float32x4_t vcvtq_f32_u32(uint32x4_t a) { float32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = (float)a.v[i]; return r; }
SHIM_INL float32x4_t vcvtq_f32_s32(int32x4_t a) { float32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = (float)a.v[i]; return r; }
/* FCVTZS / FCVTZU: round toward zero, saturate, NaN -> 0 */
SHIM_INL int32x4_t vcvtq_s32_f32(float32x4_t a) {
    int32x4_t r;
    for (int i = 0; i < 4; i++) {
        const float f = a.v[i];
        r.v[i] = (f != f) ? 0 : (f <= -2147483648.0f) ? INT32_MIN : (f >= 2147483648.0f) ? INT32_MAX : (int32_t)f;
    }
    return r;
}
SHIM_INL uint32x4_t vcvtq_u32_f32(float32x4_t a) {
    uint32x4_t r;
    for (int i = 0; i < 4; i++) {
        const float f = a.v[i];
        r.v[i] = (f != f) ? 0u : (f <= 0.0f) ? 0u : (f >= 4294967296.0f) ? 0xFFFFFFFFu : (uint32_t)f;
    }
    return r;
}

SHIM_INL uint32_t vminvq_u32(uint32x4_t a) { uint32_t m = a.v[0]; for (int i = 1; i < 4; i++) if (a.v[i] < m) m = a.v[i]; return m; }
SHIM_INL uint32_t vmaxvq_u32(uint32x4_t a) { uint32_t m = a.v[0]; for (int i = 1; i < 4; i++) if (a.v[i] > m) m = a.v[i]; return m; }

/* USHL / SSHL: the shift is the low byte of the matching element of b as a signed number; positive shifts left, negative right
 * (logical for U, arithmetic for S); a count of the element width or more gives 0 (U, or S going left) or the sign (S going right) */
SHIM_INL uint32x4_t vshlq_u32(uint32x4_t a, int32x4_t b) {
    uint32x4_t r;
    for (int i = 0; i < 4; i++) {
        const int s = (int8_t)(uint8_t)b.v[i];
        r.v[i] = s >= 0 ? (s >= 32 ? 0u : a.v[i] << s) : (-s >= 32 ? 0u : a.v[i] >> -s);
    }
    return r;
}
SHIM_INL int32x4_t vshlq_s32(int32x4_t a, int32x4_t b) {
    int32x4_t r;
    for (int i = 0; i < 4; i++) {
        const int s = (int8_t)(uint8_t)b.v[i];
        r.v[i] = s >= 0 ? (s >= 32 ? 0 : (int32_t)((uint32_t)a.v[i] << s)) : (-s >= 32 ? (a.v[i] < 0 ? -1 : 0) : a.v[i] >> -s);
    }
    return r;
}
SHIM_INL uint8x16_t vshlq_u8(uint8x16_t a, int8x16_t b) {
    uint8x16_t r;
    for (int i = 0; i < 16; i++) {
        const int s = b.v[i];
        r.v[i] = s >= 0 ? (s >= 8 ? 0 : (uint8_t)(a.v[i] << s)) : (-s >= 8 ? 0 : (uint8_t)(a.v[i] >> -s));
    }
    return r;
}
SHIM_INL int8x16_t vshlq_s8(int8x16_t a, int8x16_t b) {
    int8x16_t r;
    for (int i = 0; i < 16; i++) {
        const int s = b.v[i];
        r.v[i] = s >= 0 ? (s >= 8 ? 0 : (int8_t)((uint8_t)a.v[i] << s)) : (-s >= 8 ? (a.v[i] < 0 ? -1 : 0) : (int8_t)(a.v[i] >> -s));
    }
    return r;
}
#define vshrq_n_s32(a, n) shim_vshrq_n_s32((a), (n))
SHIM_INL int32x4_t shim_vshrq_n_s32(int32x4_t a, int n) { int32x4_t r; for (int i = 0; i < 4; i++) r.v[i] = a.v[i] >> n; return r; }

#endif
