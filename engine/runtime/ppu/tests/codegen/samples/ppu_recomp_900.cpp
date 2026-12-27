/* Sample functions in the shape of the lifted text, one trap each, for the differential test and the planted faults.
 * func_00F0000C is not a function of this unit: the harness gives it a body that flips VSCR[NJ]. */
#include "ppu_recomp.h"
#include "ppu_vmx.h"   /* exact VMX semantics (runtime/ppu/ppu_vmx.h) */
#define PPU_MM_SNAP const ppu_mm _mm = ppu_mm_take(); (void)_mm;
static inline uint32_t ppu_vbswap32(uint32_t x) { return __builtin_bswap32(x); }
static inline void ppu_vstu4(void* v, const uint32_t in[4]) {
    uint8_t* p = (uint8_t*)v;
    for (int i = 0; i < 4; i++) { uint32_t b = ppu_vbswap32(in[i]); memcpy(p + i*4, &b, 4); }
}
#define vm_write8(a, v) vm_write8_mm(&_mm, a, v)
#define vm_read64(a) vm_read64_mm(&_mm, a)
#define vm_read32(a) vm_read32_mm(&_mm, a)
#define vm_write16(a, v) vm_write16_mm(&_mm, a, v)
#define vm_write32(a, v) vm_write32_mm(&_mm, a, v)
#define vm_write64(a, v) vm_write64_mm(&_mm, a, v)

void func_00F0000C(ppu_context* ctx);

void func_00900000(ppu_context* ctx) {
        PPU_MM_SNAP
        ppu_vr v1 = ctx->vr[1]; ppu_vr v2 = ctx->vr[2]; ppu_vr v3 = ctx->vr[3]; ppu_vr v4 = ctx->vr[4];
        vmx_vrefp(&v3, &v1, ctx->vscr);
        vmx_vmaddfp(&v4, &v3, &v3, &v3, ctx->vscr);
        vmx_vrsqrtefp(&v3, &v2, ctx->vscr);
        vmx_vmaddfp(&v2, &v3, &v3, &v3, ctx->vscr);
        vmx_vaddfp(&v1, &v4, &v2, ctx->vscr);
        ctx->vr[1] = v1; ctx->vr[2] = v2; ctx->vr[3] = v3; ctx->vr[4] = v4; return;
}

void func_00900004(ppu_context* ctx) {
        PPU_MM_SNAP
        ppu_vr v1 = ctx->vr[1]; ppu_vr v2 = ctx->vr[2]; ppu_vr v3 = ctx->vr[3]; ppu_vr v4 = ctx->vr[4]; ppu_vr v5 = ctx->vr[5];
        vmx_vrefp(&v3, &v1, ctx->vscr);
        vmx_vrefp(&v4, &v2, ctx->vscr);
        vmx_vaddfp(&v5, &v3, &v4, ctx->vscr);
        vmx_vsubfp(&v1, &v3, &v4, ctx->vscr);
        vmx_vcfsx(&v2, &v5, 3);
        vmx_vcfux(&v3, &v5, 0);
        vmx_vaddfp(&v4, &v2, &v3, ctx->vscr);
        ctx->vr[1] = v1; ctx->vr[2] = v2; ctx->vr[3] = v3; ctx->vr[4] = v4; ctx->vr[5] = v5; return;
}

void func_00900008(ppu_context* ctx) {
        PPU_MM_SNAP
        ppu_vr v1 = ctx->vr[1]; ppu_vr v2 = ctx->vr[2]; ppu_vr v3 = ctx->vr[3]; ppu_vr v4 = ctx->vr[4]; ppu_vr v5 = ctx->vr[5];
        vmx_vmaddfp(&v1, &v2, &v3, &v4, ctx->vscr);
        vmx_vaddfp(&v5, &v1, &v1, ctx->vscr);
        func_00F0000C(ctx);
        vmx_vaddfp(&v2, &v1, &v1, ctx->vscr);
        vmx_vmaddfp(&v3, &v1, &v1, &v1, ctx->vscr);
        vmx_vsubfp(&v4, &v5, &v1, ctx->vscr);
        ctx->vr[1] = v1; ctx->vr[2] = v2; ctx->vr[3] = v3; ctx->vr[4] = v4; ctx->vr[5] = v5; return;
}

void func_00900010(ppu_context* ctx) {
        PPU_MM_SNAP
        ppu_vr v1 = ctx->vr[1]; ppu_vr v2 = ctx->vr[2]; ppu_vr v3 = ctx->vr[3]; ppu_vr v4 = ctx->vr[4]; ppu_vr v5 = ctx->vr[5]; ppu_vr v6 = ctx->vr[6];
        vmx_vmaddfp(&v1, &v1, &v2, &v3, ctx->vscr);
        { uint8_t tmp[32]; memcpy(tmp, &v1, 16); memcpy(tmp+16, &v1, 16); memcpy(&v4, tmp + 2, 16); }
        vmx_vaddfp(&v5, &v4, &v4, ctx->vscr);
        { uint8_t tmp[32]; memcpy(tmp, &v1, 16); memcpy(tmp+16, &v1, 16); memcpy(&v4, tmp + 4, 16); }
        vmx_vaddfp(&v6, &v4, &v4, ctx->vscr);
        ctx->vr[1] = v1; ctx->vr[4] = v4; ctx->vr[5] = v5; ctx->vr[6] = v6; return;
}

void func_00900014(ppu_context* ctx) {
        PPU_MM_SNAP
        ppu_vr v1 = ctx->vr[1]; ppu_vr v2 = ctx->vr[2]; ppu_vr v3 = ctx->vr[3]; ppu_vr v4 = ctx->vr[4]; uint32_t cr7 = ctx->cr & 0xFu;
        if ((((cr7 >> 1) & 1))) goto loc_00900014;
        vmx_vmaddfp(&v1, &v2, &v3, &v4, ctx->vscr);
loc_00900014:
        vmx_vaddfp(&v2, &v1, &v1, ctx->vscr);
        vmx_vmaddfp(&v3, &v1, &v1, &v1, ctx->vscr);
        ctx->vr[1] = v1; ctx->vr[2] = v2; ctx->vr[3] = v3; return;
}

void func_00900018(ppu_context* ctx) {
        PPU_MM_SNAP
        uint64_t r1 = ctx->gpr[1]; uint64_t r3 = ctx->gpr[3]; uint64_t r4 = ctx->gpr[4]; uint64_t r5 = ctx->gpr[5];
        vm_write64(r1 + -0x20, r3);
        r5 = vm_read64(r1 + -0x20);
        vm_write64(r1 + -0x18, r5);
        vm_write32(r1 + -0x10, r4);
        vm_write16(r1 + -0xC, r4);
        vm_write8(r1 + -0xA, r3);
        vm_write64(r1 + -0x8, r5);
        ctx->gpr[5] = r5; return;
}

void func_0090001C(ppu_context* ctx) {
        PPU_MM_SNAP
        uint64_t r0 = ctx->gpr[0]; uint64_t r1 = ctx->gpr[1]; uint64_t r3 = ctx->gpr[3]; uint64_t r30 = ctx->gpr[30]; uint64_t r31 = ctx->gpr[31];
        vm_write64(r1 + -0x10, r31);
        vm_write64(r1 + -0x90, r1); r1 += -0x90;
        vm_write64(r1 + 0x70, r30);
        vm_write32(r1 + 0x30, r3);
        r1 = r1 + (int64_t)(0x40);
        vm_write64(r1 + 8, r3);
        r0 = vm_read64(r1 + 0x30);
        vm_write64(r1 + 0x10, r0);
        r1 = r1 + (int64_t)(0x50);
        vm_write64(r1 + -0x8, r3);
        ctx->gpr[0] = r0; ctx->gpr[1] = r1; return;
}

void func_00900020(ppu_context* ctx) {
        PPU_MM_SNAP
        uint64_t r1 = ctx->gpr[1]; uint64_t r3 = ctx->gpr[3]; uint64_t r4 = ctx->gpr[4]; uint64_t r5 = ctx->gpr[5];
        vm_write64(r1 + -0x800, r3);
        vm_write64(r1 + -0x400, r4);
        vm_write64(r1 + 0x0, r5);
        vm_write64(r1 + 0x7F0, r3);
        ctx->gpr[5] = vm_read64(r1 + -0x800); return;
}

void func_00900024(ppu_context* ctx) {
        PPU_MM_SNAP
        ppu_vr v1 = ctx->vr[1]; ppu_vr v2 = ctx->vr[2]; ppu_vr v3 = ctx->vr[3]; ppu_vr v4 = ctx->vr[4]; ppu_vr v5 = ctx->vr[5]; ppu_vr v6 = ctx->vr[6]; ppu_vr v7 = ctx->vr[7]; uint32_t cr6 = (ctx->cr >> 4) & 0xFu;
        { uint32_t v[4]; for(int i=0;i<4;i++) v[i]=(uint32_t)(int32_t)0; ppu_vstu4(&v7,v); }
        { uint32_t _c6 = vmx_vcmpgtfp(&v3, &v1, &v2, ctx->vscr); cr6 = _c6; }
        vmx_vmaddfp(&v4, &v1, &v2, &v7, ctx->vscr);
        { uint64_t* d=(uint64_t*)&v5; uint64_t* a=(uint64_t*)&v4; uint64_t* b=(uint64_t*)&v3; for(int i=0;i<2;i++) d[i]=a[i]&b[i]; }
        vmx_vaddfp(&v6, &v5, &v7, ctx->vscr);
        { uint64_t* d=(uint64_t*)&v5; uint64_t* a=(uint64_t*)&v4; uint64_t* b=(uint64_t*)&v6; uint64_t* c=(uint64_t*)&v3; d[0]=(a[0]&~c[0])|(b[0]&c[0]); d[1]=(a[1]&~c[1])|(b[1]&c[1]); }
        vmx_vnmsubfp(&v1, &v5, &v6, &v4, ctx->vscr);
        { uint32_t* d=(uint32_t*)&v2; uint32_t* a=(uint32_t*)&v1; uint32_t* b=(uint32_t*)&v6; uint32_t t[4]; t[0]=a[0]; t[1]=b[0]; t[2]=a[1]; t[3]=b[1]; memcpy(d, t, 16); }
        vmx_vcmpgefp(&v3, &v2, &v5, ctx->vscr);
        { uint64_t* d=(uint64_t*)&v5; uint64_t* a=(uint64_t*)&v2; uint64_t* b=(uint64_t*)&v3; d[0]=a[0]&~b[0]; d[1]=a[1]&~b[1]; }
        vmx_vcmpeqfp(&v6, &v5, &v1, ctx->vscr);
        { uint32_t* d = (uint32_t*)&v7; uint32_t val = ((uint32_t*)&v5)[1]; d[0] = d[1] = d[2] = d[3] = val; }
        vmx_vrsqrtefp(&v4, &v7, ctx->vscr);
        ctx->vr[1] = v1; ctx->vr[2] = v2; ctx->vr[3] = v3; ctx->vr[4] = v4; ctx->vr[5] = v5; ctx->vr[6] = v6; ctx->vr[7] = v7; ctx->cr = (ctx->cr & ~0xF0u) | (cr6 << 4); return;
}
