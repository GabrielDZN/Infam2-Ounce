/* ppu_vmx_neon_selftest.h -- compares every NEON form of ppu_vmx_neon.h with the scalar helper of ppu_vmx.h it replaces
 * (main-hot2, 2026-11-27).  Plain C99 (and C++), header only, no allocation, no I/O except the stderr lines of a difference.
 *
 *   long ppu_vmx_neon_selftest(long rounds, long* lanes_checked);      returns the number of differing vectors
 *
 * Used twice: at every boot of the Switch build (switch/horizon/src/hz_vmx_selftest.c: the game does not start on a difference,
 * which is the check of the NEON forms on the real CPU and the real FPCR) and by the host test (tests/vmxneon, with a shim
 * arm_neon.h), where it is one of the things the mutants must break.
 *
 * What one round does: random operands drawn from the classes the NEON forms treat specially (signed zeros, denormals, infinities,
 * quiet and signalling NaNs with payloads, the values around +-2^31 and 2^32, ordinary numbers), VSCR[NJ] set and clear, VSCR[SAT]
 * set and clear for the saturating conversions, a random scale / shift count; the 16 result bytes, the VSCR word and the CR6 nibble
 * of the scalar and the NEON form must be equal, once with distinct operand buffers and once with the destination aliasing A.
 * Round 0 first runs every ordered pair of a list of special words (the same pairs in all four lane positions).
 */
#ifndef PPU_VMX_NEON_SELFTEST_H
#define PPU_VMX_NEON_SELFTEST_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "ppu_vmx.h"

#if defined(PPU_VMX_NEON)

static uint64_t vnst_seed = 0x9E3779B97F4A7C15ull;
static uint32_t vnst_next(void) {
    vnst_seed ^= vnst_seed << 13; vnst_seed ^= vnst_seed >> 7; vnst_seed ^= vnst_seed << 17;
    return (uint32_t)(vnst_seed >> 16);
}
static uint32_t vnst_operand(void) {
    const uint32_t r = vnst_next(), pick = vnst_next() % 32;
    const uint32_t sign = r & 0x80000000u, frac = r & 0x007FFFFFu;
    switch (pick) {
    case 0: return sign;
    case 1: return sign | frac;                                    /* denormal / zero */
    case 2: return sign | 0x7F800000u;                             /* infinity */
    case 3: return sign | 0x7FC00000u | frac;                      /* quiet NaN */
    case 4: return sign | 0x7F800000u | (frac | 1u) >> 1;          /* signalling NaN */
    case 5: return sign | 0x7F7FFFFFu;
    case 6: return sign | 0x00800000u | (frac & 0xFF);
    case 7: return sign | ((1u + vnst_next() % 40) << 23) | frac;
    case 8: return sign | ((200u + vnst_next() % 54) << 23) | frac;
    case 9: return sign | 0x4F000000u | (vnst_next() & 3);        /* around +-2^31 */
    case 10: return sign | 0x4F800000u | (vnst_next() & 3);       /* around 2^32 */
    case 11: return sign | (0x3F800000u + (vnst_next() & 7) - 4); /* around 1 */
    case 12: return vnst_next();                                   /* any bit pattern */
    case 13: return sign | ((126u + vnst_next() % 4) << 23) | (frac & 0x7F);
    default: return sign | ((120u + vnst_next() % 16) << 23) | frac;
    }
}
static uint32_t vnst_intoperand(void) {
    switch (vnst_next() % 8) {
    case 0: return 0; case 1: return 0x80000000u; case 2: return 0x7FFFFFFFu; case 3: return 0xFFFFFFFFu;
    case 4: return vnst_next() & 0xFFFFFFu; case 5: return vnst_next() & 0x1F; default: return vnst_next();
    }
}
static const uint32_t vnst_special[] = {
    0x00000000, 0x80000000, 0x00000001, 0x80000001, 0x007FFFFF, 0x807FFFFF, 0x00400000, 0x00800000, 0x80800000, 0x00800001,
    0x3F800000, 0xBF800000, 0x3F000000, 0xBF000000, 0x40000000, 0xC0000000, 0x3F7FFFFF, 0x3F800001, 0x40490FDB, 0x3EAAAAAB,
    0x7F7FFFFF, 0xFF7FFFFF, 0x7F000000, 0x7E800000, 0x7F800000, 0xFF800000, 0x7F800001, 0xFF800001, 0x7FBFFFFF, 0x7FC00000,
    0xFFC00000, 0x7FC00001, 0xFFC12345, 0x7FFFFFFF, 0xFFFFFFFF, 0x7F812345, 0xFFA00000, 0x4EFFFFFF, 0x4F000000, 0x4F000001,
    0xCEFFFFFF, 0xCF000000, 0xCF000001, 0x4F7FFFFF, 0x4F800000, 0x4F800001, 0xCF800000, 0x4B7FFFFF, 0x4B800000, 0x4B000000,
    0x34000000, 0x33800000, 0x1E800000, 0x20000000, 0x5F000000, 0x5E800000, 0x3FC00000, 0x3FB504F3, 0x2F800000, 0x30000000,
    0x00000002, 0x80000002, 0x00100000, 0x80100000, 0x01000000, 0x7B800000, 0x7C000000, 0x3F800002, 0x3F7FFFFE, 0x40800000,
    0x00000003, 0x00000004, 0x00000007, 0x00000008, 0x0000000F, 0x00000010, 0x0000001F, 0x00000020, 0x00000021, 0x0000003F,
    0x00000040, 0x00000080, 0x000000FF, 0x00000100, 0x0000FFFF, 0x00010000, 0x55555555, 0xAAAAAAAA, 0x12345678, 0xFEDCBA98,
    0x80000001, 0x7FFFFFFE, 0xFFFFFFFE, 0xFFFFFF00, 0x01010101, 0x80808080, 0x7F7F7F7F, 0x0F0F0F0F, 0xF0F0F0F0, 0x1FFFFFFF,
};
#define VNST_NSPECIAL ((int)(sizeof vnst_special / sizeof vnst_special[0]))

enum { VNST_BIN_F, VNST_UN_F, VNST_CMP_F, VNST_CVT, VNST_CTS, VNST_BIN_I, VNST_CMP_I, VNST_TRI_F };
typedef struct {
    const char* name; int kind;
    void (*bin)(void*, const void*, const void*, uint32_t);      void (*bin_n)(void*, const void*, const void*, uint32_t);
    void (*un)(void*, const void*, uint32_t);                    void (*un_n)(void*, const void*, uint32_t);
    uint32_t (*cmp)(void*, const void*, const void*, uint32_t);  uint32_t (*cmp_n)(void*, const void*, const void*, uint32_t);
    void (*cvt)(void*, const void*, unsigned);                   void (*cvt_n)(void*, const void*, unsigned);
    void (*cts)(void*, const void*, unsigned, uint32_t*);        void (*cts_n)(void*, const void*, unsigned, uint32_t*);
    void (*bini)(void*, const void*, const void*);               void (*bini_n)(void*, const void*, const void*);
    uint32_t (*cmpi)(void*, const void*, const void*);           uint32_t (*cmpi_n)(void*, const void*, const void*);
    void (*tri)(void*, const void*, const void*, const void*, uint32_t);   void (*tri_n)(void*, const void*, const void*, const void*, uint32_t);
} vnst_op;

/* the scalar forms: a parenthesised name is not a macro call, so these reach the scalar helpers of ppu_vmx.h */
#define VNST_SC_BIN(n) static void vnst_sc_##n(void* d, const void* a, const void* b, uint32_t v) { (vmx_##n)(d, a, b, v); }
#define VNST_SC_UN(n)  static void vnst_sc_##n(void* d, const void* b, uint32_t v) { (vmx_##n)(d, b, v); }
#define VNST_SC_CMP(n) static uint32_t vnst_sc_##n(void* d, const void* a, const void* b, uint32_t v) { return (vmx_##n)(d, a, b, v); }
#define VNST_SC_CVT(n) static void vnst_sc_##n(void* d, const void* b, unsigned u) { (vmx_##n)(d, b, u); }
#define VNST_SC_CTS(n) static void vnst_sc_##n(void* d, const void* b, unsigned u, uint32_t* v) { (vmx_##n)(d, b, u, v); }
#define VNST_SC_BINI(n) static void vnst_sc_##n(void* d, const void* a, const void* b) { (vmx_##n)(d, a, b); }
#define VNST_SC_CMPI(n) static uint32_t vnst_sc_##n(void* d, const void* a, const void* b) { return (vmx_##n)(d, a, b); }
VNST_SC_BIN(vaddfp) VNST_SC_BIN(vsubfp) VNST_SC_BIN(vmaxfp) VNST_SC_BIN(vminfp)
VNST_SC_UN(vrefp) VNST_SC_UN(vrsqrtefp)
VNST_SC_CMP(vcmpeqfp) VNST_SC_CMP(vcmpgefp) VNST_SC_CMP(vcmpgtfp)
VNST_SC_CVT(vcfux) VNST_SC_CVT(vcfsx)
VNST_SC_CTS(vctsxs) VNST_SC_CTS(vctuxs)
VNST_SC_BINI(vslw) VNST_SC_BINI(vsrw) VNST_SC_BINI(vsraw) VNST_SC_BINI(vslb) VNST_SC_BINI(vsrb) VNST_SC_BINI(vsrab)
VNST_SC_CMPI(vcmpequw) VNST_SC_CMPI(vcmpgtsw) VNST_SC_CMPI(vcmpgtuw)
/* vmaddfp: the scalar form of ppu_vmx.h.  vnmsubfp: that form as clang compiles it, -fmaf(x, z, -y) with the negation a sign-bit flip of a
 * stored result (a compiler that folds the negation into the fused op turns -(+0) into +0), so -(x*z - y) with x*z == y is -0. */
static void vnst_sc_vmaddfp(void* d, const void* a, const void* b, const void* c, uint32_t v) { vmx_vmaddfp_scalar(d, a, b, c, v); }
static void vnst_sc_vnmsubfp(void* d, const void* a_, const void* b_, const void* c_, uint32_t vscr) {
    const uint8_t* a = (const uint8_t*)a_; const uint8_t* b = (const uint8_t*)b_; const uint8_t* c = (const uint8_t*)c_; uint8_t r[16];
    for (int i = 0; i < 4; i++) {
        const float x = vmx_f(vmx_flush(vmx_w(a, i), vscr)), y = vmx_f(vmx_flush(vmx_w(b, i), vscr)), z = vmx_f(vmx_flush(vmx_w(c, i), vscr));
        volatile float t = fmaf(x, z, -y);
        vmx_sw(r, i, vmx_flush(vmx_fix(vmx_u(t) ^ 0x80000000u), vscr));
    }
    memcpy(d, r, 16);
}

#define VNST_E_BIN(n)  { #n, VNST_BIN_F, vnst_sc_##n, vmx_##n##_neon, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 , 0, 0 }
#define VNST_E_UN(n)   { #n, VNST_UN_F, 0, 0, vnst_sc_##n, vmx_##n##_neon, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 , 0, 0 }
#define VNST_E_CMP(n)  { #n, VNST_CMP_F, 0, 0, 0, 0, vnst_sc_##n, vmx_##n##_neon, 0, 0, 0, 0, 0, 0, 0, 0 , 0, 0 }
#define VNST_E_CVT(n)  { #n, VNST_CVT, 0, 0, 0, 0, 0, 0, vnst_sc_##n, vmx_##n##_neon, 0, 0, 0, 0, 0, 0 , 0, 0 }
#define VNST_E_CTS(n)  { #n, VNST_CTS, 0, 0, 0, 0, 0, 0, 0, 0, vnst_sc_##n, vmx_##n##_neon, 0, 0, 0, 0 , 0, 0 }
#define VNST_E_BINI(n) { #n, VNST_BIN_I, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, vnst_sc_##n, vmx_##n##_neon, 0, 0 , 0, 0 }
#define VNST_E_CMPI(n) { #n, VNST_CMP_I, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, vnst_sc_##n, vmx_##n##_neon , 0, 0 }
#define VNST_E_TRI(n)  { #n, VNST_TRI_F, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, vnst_sc_##n, vmx_##n##_nx }
static const vnst_op vnst_ops[] = {
#if (PPU_VMX_NEON_OPS) & 1
    VNST_E_BIN(vaddfp), VNST_E_BIN(vsubfp),
#endif
#if (PPU_VMX_NEON_OPS) & 2
    VNST_E_BIN(vmaxfp), VNST_E_BIN(vminfp),
#endif
#if (PPU_VMX_NEON_OPS) & 4
    VNST_E_UN(vrefp), VNST_E_UN(vrsqrtefp),
#endif
#if (PPU_VMX_NEON_OPS) & 8
    VNST_E_CMP(vcmpeqfp), VNST_E_CMP(vcmpgefp), VNST_E_CMP(vcmpgtfp),
#endif
#if (PPU_VMX_NEON_OPS) & 16
    VNST_E_CVT(vcfux), VNST_E_CVT(vcfsx),
#endif
#if (PPU_VMX_NEON_OPS) & 32
    VNST_E_CTS(vctsxs), VNST_E_CTS(vctuxs),
#endif
#if (PPU_VMX_NEON_OPS) & 64
    VNST_E_BINI(vslw), VNST_E_BINI(vsrw), VNST_E_BINI(vsraw), VNST_E_BINI(vslb), VNST_E_BINI(vsrb), VNST_E_BINI(vsrab),
#endif
#if (PPU_VMX_NEON_OPS) & 128
    VNST_E_CMPI(vcmpequw), VNST_E_CMPI(vcmpgtsw), VNST_E_CMPI(vcmpgtuw),
#endif
#if (PPU_VMX_NEON_OPS) & 256
    VNST_E_TRI(vmaddfp), VNST_E_TRI(vnmsubfp),
#endif
    { 0 }   /* terminator: keeps the table non-empty when every group is off */
};
#define VNST_NOPS ((int)(sizeof vnst_ops / sizeof vnst_ops[0]) - 1)

static long vnst_bad;
static void vnst_put(uint8_t* v, int lane, uint32_t w) { vmx_sw(v, lane, w); }
static void vnst_report(const char* op, const uint8_t* a, const uint8_t* b, const uint8_t* r1, const uint8_t* r2, uint32_t vs1, uint32_t vs2,
                        uint32_t cr1, uint32_t cr2, uint32_t vscr, unsigned imm, const char* what) {
    if (vnst_bad++ >= 12) return;
    fprintf(stderr, "[hz] vmx self-test: %s differs (%s) NJ %d SAT0 %d imm %u cr %X/%X vscr %08X/%08X\n", op, what, !!(vscr & VMX_NJ), (int)(vscr & 1), imm, cr1, cr2, vs1, vs2);
    for (int l = 0; l < 4; l++)
        if (memcmp(r1 + 4 * l, r2 + 4 * l, 4))
            fprintf(stderr, "[hz]   lane %d a=%08X b=%08X scalar=%08X neon=%08X\n", l, (unsigned)vmx_w(a, l), (unsigned)vmx_w(b, l), (unsigned)vmx_w(r1, l), (unsigned)vmx_w(r2, l));
}
/* one comparison of the two forms of one op on operands a, b */
static void vnst_run_one(const vnst_op* op, const uint8_t* a, const uint8_t* b, const uint8_t* c, uint32_t vscr0, unsigned imm) {
    uint8_t r1[16], r2[16], g[16];
    uint32_t vs1 = vscr0, vs2 = vscr0, cr1 = 0, cr2 = 0, crg = 0;
    memset(r1, 0xA5, 16); memset(r2, 0x5A, 16);
    memcpy(g, a, 16);
    switch (op->kind) {
    case VNST_BIN_F: op->bin(r1, a, b, vscr0); op->bin_n(r2, a, b, vscr0); op->bin_n(g, g, b, vscr0); break;
    case VNST_UN_F: op->un(r1, b, vscr0); op->un_n(r2, b, vscr0); memcpy(g, b, 16); op->un_n(g, g, vscr0); break;
    case VNST_CMP_F: cr1 = op->cmp(r1, a, b, vscr0); cr2 = op->cmp_n(r2, a, b, vscr0); crg = op->cmp_n(g, g, b, vscr0); break;
    case VNST_CVT: op->cvt(r1, b, imm); op->cvt_n(r2, b, imm); memcpy(g, b, 16); op->cvt_n(g, g, imm); break;
    case VNST_CTS: { uint32_t v = vscr0; op->cts(r1, b, imm, &vs1); op->cts_n(r2, b, imm, &vs2); memcpy(g, b, 16); op->cts_n(g, g, imm, &v); if (v != vs1) crg = 0xDEAD; break; }
    case VNST_BIN_I: op->bini(r1, a, b); op->bini_n(r2, a, b); op->bini_n(g, g, b); break;
    case VNST_CMP_I: cr1 = op->cmpi(r1, a, b); cr2 = op->cmpi_n(r2, a, b); crg = op->cmpi_n(g, g, b); break;
    case VNST_TRI_F: op->tri(r1, a, b, c, vscr0); op->tri_n(r2, a, b, c, vscr0); op->tri_n(g, g, b, c, vscr0); break;
    }
    if (memcmp(r1, r2, 16) || vs1 != vs2 || cr1 != cr2) vnst_report(op->name, a, b, r1, r2, vs1, vs2, cr1, cr2, vscr0, imm, "operands apart");
    else if (memcmp(r1, g, 16) || (op->kind == VNST_CTS ? crg == 0xDEAD : (op->kind == VNST_CMP_F || op->kind == VNST_CMP_I) ? crg != cr1 : 0))
        vnst_report(op->name, a, b, r1, g, vs1, vs2, cr1, crg, vscr0, imm, "destination aliases an operand");
}
static long vnst_checked;
static void vnst_op_round(const vnst_op* op, const uint8_t* a, const uint8_t* b, const uint8_t* c, uint32_t vscr_base, unsigned imm) {
    const int float_vscr = op->kind == VNST_BIN_F || op->kind == VNST_UN_F || op->kind == VNST_CMP_F || op->kind == VNST_TRI_F;
    for (int nj = 0; nj < (float_vscr ? 2 : 1); nj++)
        for (int sat = 0; sat < (op->kind == VNST_CTS ? 2 : 1); sat++) {
            vnst_run_one(op, a, b, c, vscr_base | (nj ? VMX_NJ : 0u) | (sat ? VMX_SAT : 0u), imm);
            vnst_checked += 4;
        }
}

/* ---- the forms with known facts: every combination of facts that is true for the operands, against the scalar form ---- */
#if ((PPU_VMX_NEON_OPS) & (256 | 8 | 4 | 1)) == (256 | 8 | 4 | 1)
#define VNST_HAS_CG 1
static unsigned vnst_facts(const uint8_t* v, uint32_t vscr) {
    unsigned f = VMXN_FL | VMXN_CN | VMXN_QN;
    for (int l = 0; l < 4; l++) {
        const uint32_t w = vmx_w(v, l);
        if (vmx_flush(w, vscr) != w) f &= ~VMXN_FL;
        if ((w & 0x7FFFFFFFu) > 0x7F800000u) {
            if (w != 0x7FC00000u) f &= ~VMXN_CN;
            if (!(w & 0x00400000u)) f &= ~VMXN_QN;
        }
    }
    return f;
}
#define VNST_SUBSETS(s, all) for (unsigned s = (all), s##_more = 1; s##_more; s##_more = s != 0, s = (s - 1) & (all))
typedef void (*vnst_tri_cg)(void*, const void*, const void*, const void*, uint32x4_t, unsigned, unsigned, unsigned);
typedef void (*vnst_bin_cg)(void*, const void*, const void*, uint32x4_t, unsigned, unsigned);
typedef void (*vnst_un_cg)(void*, const void*, uint32x4_t, unsigned);
typedef uint32_t (*vnst_cmp_cg)(void*, const void*, const void*, uint32x4_t, unsigned, unsigned);

static void vnst_cg_round(const uint8_t* a, const uint8_t* b, const uint8_t* c, uint32_t vscr) {
    static const struct { const char* name; void (*sc)(void*, const void*, const void*, const void*, uint32_t); vnst_tri_cg cg; } tri[] = {
        { "vmaddfp facts", vnst_sc_vmaddfp, vmx_vmaddfp_cg }, { "vnmsubfp facts", vnst_sc_vnmsubfp, vmx_vnmsubfp_cg } };
    static const struct { const char* name; void (*sc)(void*, const void*, const void*, uint32_t); vnst_bin_cg cg; } bin[] = {
        { "vaddfp facts", vnst_sc_vaddfp, vmx_vaddfp_cg }, { "vsubfp facts", vnst_sc_vsubfp, vmx_vsubfp_cg } };
    static const struct { const char* name; void (*sc)(void*, const void*, uint32_t); vnst_un_cg cg; } un[] = {
        { "vrefp facts", vnst_sc_vrefp, vmx_vrefp_cg }, { "vrsqrtefp facts", vnst_sc_vrsqrtefp, vmx_vrsqrtefp_cg } };
    static const struct { const char* name; uint32_t (*sc)(void*, const void*, const void*, uint32_t); vnst_cmp_cg cg; } cmp[] = {
        { "vcmpeqfp facts", vnst_sc_vcmpeqfp, vmx_vcmpeqfp_cg }, { "vcmpgefp facts", vnst_sc_vcmpgefp, vmx_vcmpgefp_cg },
        { "vcmpgtfp facts", vnst_sc_vcmpgtfp, vmx_vcmpgtfp_cg } };
    const uint32x4_t keep = vmxn_keep(vscr);
    const unsigned fa = vnst_facts(a, vscr), fb = vnst_facts(b, vscr), fc = vnst_facts(c, vscr);
    const unsigned arith = VMXN_FL | VMXN_CN;
    uint8_t want[16], got[16];
    for (int o = 0; o < 2; o++) {
        tri[o].sc(want, a, b, c, vscr);
        VNST_SUBSETS(x, fa & arith) VNST_SUBSETS(y, fb & arith) VNST_SUBSETS(z, fc & arith) {
            tri[o].cg(got, a, b, c, keep, x, y, z);
            vnst_checked++;
            if (memcmp(want, got, 16)) vnst_report(tri[o].name, a, b, want, got, x, y, z, 0, vscr, 0, "facts");
        }
        memcpy(got, a, 16);
        tri[o].cg(got, got, b, c, keep, fa, fb, fc);
        if (memcmp(want, got, 16)) vnst_report(tri[o].name, a, b, want, got, fa, fb, fc, 0, vscr, 0, "destination aliases an operand");
    }
    for (int o = 0; o < 2; o++) {
        bin[o].sc(want, a, b, vscr);
        VNST_SUBSETS(x, fa & arith) VNST_SUBSETS(y, fb & arith) {
            bin[o].cg(got, a, b, keep, x, y);
            vnst_checked++;
            if (memcmp(want, got, 16)) vnst_report(bin[o].name, a, b, want, got, x, y, 0, 0, vscr, 0, "facts");
        }
        memcpy(got, a, 16);
        bin[o].cg(got, got, b, keep, fa, fb);
        if (memcmp(want, got, 16)) vnst_report(bin[o].name, a, b, want, got, fa, fb, 0, 0, vscr, 0, "destination aliases an operand");
    }
    for (int o = 0; o < 2; o++) {
        un[o].sc(want, b, vscr);
        VNST_SUBSETS(y, fb & (VMXN_FL | VMXN_QN)) {
            un[o].cg(got, b, keep, y);
            vnst_checked++;
            if (memcmp(want, got, 16)) vnst_report(un[o].name, a, b, want, got, 0, y, 0, 0, vscr, 0, "facts");
        }
    }
    for (int o = 0; o < 3; o++) {
        const uint32_t cr = cmp[o].sc(want, a, b, vscr);
        VNST_SUBSETS(x, fa & VMXN_FL) VNST_SUBSETS(y, fb & VMXN_FL) {
            const uint32_t cr2 = cmp[o].cg(got, a, b, keep, x, y);
            vnst_checked++;
            if (cr != cr2 || memcmp(want, got, 16)) vnst_report(cmp[o].name, a, b, want, got, x, y, cr, cr2, vscr, 0, "facts");
        }
    }
}
#endif

static long ppu_vmx_neon_selftest(long rounds, long* lanes_checked) {
    uint8_t a[16], b[16], c[16];
    vnst_bad = 0; vnst_checked = 0;
    /* every ordered pair of the special words (each op, the pair in all four lane positions); the scale / count of the
     * conversions and shifts comes from the pair's index so that every value is met with several */
    for (int i = 0; i < VNST_NSPECIAL; i++)
        for (int j = 0; j < VNST_NSPECIAL; j++) {
            vnst_put(a, 0, vnst_special[i]); vnst_put(b, 0, vnst_special[j]);
            vnst_put(a, 1, vnst_special[j]); vnst_put(b, 1, vnst_special[i]);
            vnst_put(a, 2, vnst_special[i]); vnst_put(b, 2, vnst_special[i]);
            vnst_put(a, 3, vnst_special[j]); vnst_put(b, 3, vnst_special[j]);
            for (int l = 0; l < 4; l++) vnst_put(c, l, vnst_special[(i * 5 + j * 11 + l * 17) % VNST_NSPECIAL]);
            for (int o = 0; o < VNST_NOPS; o++)
                vnst_op_round(&vnst_ops[o], a, b, c, 0, (unsigned)(i * 7 + j * 3 + o) % 32u);
#ifdef VNST_HAS_CG
            vnst_cg_round(a, b, c, 0);
            vnst_cg_round(a, b, c, VMX_NJ);
#endif
        }
    for (long k = 0; k < rounds; k++) {
        for (int o = 0; o < VNST_NOPS; o++) {
            const vnst_op* op = &vnst_ops[o];
            const int ints = op->kind == VNST_BIN_I || op->kind == VNST_CMP_I || op->kind == VNST_CVT;
            for (int l = 0; l < 4; l++) {
                vnst_put(a, l, ints ? vnst_intoperand() : vnst_operand());
                vnst_put(b, l, ints ? (op->kind == VNST_BIN_I && vnst_next() % 3 == 0 ? (vnst_next() & 0xFF) * 0x01010101u : vnst_intoperand()) : vnst_operand());
            }
            for (int l = 0; l < 4; l++) vnst_put(c, l, vnst_next() % 8 == 0 ? vnst_operand() ^ 0x80000000u : vnst_operand());
            if ((k & 7) == 0) memcpy(b, a, 16);                       /* a*c + a: the cancellation shapes */
            vnst_op_round(op, a, b, c, 0, vnst_next() % 32u);
        }
#ifdef VNST_HAS_CG
        for (int l = 0; l < 4; l++) { vnst_put(a, l, vnst_operand()); vnst_put(b, l, vnst_operand()); vnst_put(c, l, vnst_operand()); }
        vnst_cg_round(a, b, c, 0);
        vnst_cg_round(a, b, c, VMX_NJ);
#endif
    }
    *lanes_checked = vnst_checked;
    return vnst_bad;
}
#else
static long ppu_vmx_neon_selftest(long rounds, long* lanes_checked) { (void)rounds; *lanes_checked = 0; return 0; }
#endif /* PPU_VMX_NEON */
#endif /* PPU_VMX_NEON_SELFTEST_H */
