#ifndef EDGE223_LEAN_H
#define EDGE223_LEAN_H

/* In-place forms of call outs of the generated driver of the Edge job's 0x5740 (edge223_rest/edge223_rest_k_5740.inc, K_LEAN 1): what the
 * lifted callee leaves in registers and in the local store, computed from the caller's registers without the round trip through the context
 * (stores of every live register, the callee's own register traffic, the drain, the reloads).
 *   edge_bones_5490   the bone palette transform: edge223_bones.h, the lifted statements themselves (gen/gen_bones254.py)
 *   edge_format_83C8  the vertex format stride switch: a jump table into four constant returns, and the no-callback case of 0x8400 */
#include "edge223_bones.h"

/* PS3_EDGE_BONES_GPU: the palette's capture before the transform (edge223_bones_gpu.h; the driver's build defines it) */
#ifndef EDGE_BONES_CAPTURE
#define EDGE_BONES_CAPTURE(ctx, argument4, argument5) ((void)0)
#endif

#ifdef EDGE254_VERIFY_BONES
/* A test build: every call runs the lifted function too, on a copy of the local store, and compares the registers the driver reloads and the whole store. */
#include <stdlib.h>
extern void jobmod_d0d15ec83992_ea2a0_spu_func_00005490(spu_context* ctx);
static unsigned long long s_bones_verify_calls, s_bones_verify_differ;
__attribute__((destructor)) static void edge_bones_verify_report(void)
{
    fprintf(stderr, "[edge254-verify] 0x5490: %llu calls compared against the lifted function, %llu differ\n", s_bones_verify_calls, s_bones_verify_differ);
}
static NOINL void edge_bones_5490_run(spu_context* ctx, u128 argument4, u128 argument5, EdgeBonesRegs* out)
{
    static _Thread_local uint8_t* before;
    static _Thread_local uint8_t* native_after;
    if (!before) { before = (uint8_t*)malloc(SPU_LS_SIZE); native_after = (uint8_t*)malloc(SPU_LS_SIZE); }
    uint8_t* const store = SPU_LS_BASE(ctx);
    memcpy(before, store, SPU_LS_SIZE);
    EDGE_BONES_CAPTURE(ctx, argument4, argument5);
    edge_bones_5490(ctx, argument4, argument5, out);
    memcpy(native_after, store, SPU_LS_SIZE);
    memcpy(store, before, SPU_LS_SIZE);
    u128 saved[128];
    memcpy(saved, ctx->gpr, sizeof saved);
    const uint32_t saved_pc = ctx->pc;
    void (*const saved_transfer)(spu_context*) = ctx->tramp_fn;
    const uint32_t saved_return_pc = ctx->drain_ret_pc;
    ctx->gpr[4] = argument4;
    ctx->gpr[5] = argument5;
    ctx->host_depth++;
    jobmod_d0d15ec83992_ea2a0_spu_func_00005490(ctx);
    ctx->host_depth--;
    const u128* const expected[9] = { &out->r10, &out->r12, &out->r13, &out->r14, &out->r15, &out->r16, &out->r17, &out->r18, &out->r19 };
    const int numbers[9] = { 10, 12, 13, 14, 15, 16, 17, 18, 19 };
    int differ = memcmp(store, native_after, SPU_LS_SIZE) != 0;
    for (int i = 0; i < 9; i++) differ |= memcmp(&ctx->gpr[numbers[i]], expected[i], sizeof(u128)) != 0;
    memcpy(ctx->gpr, saved, sizeof saved);
    ctx->pc = saved_pc;
    ctx->tramp_fn = saved_transfer;
    ctx->drain_ret_pc = saved_return_pc;
    __atomic_fetch_add(&s_bones_verify_calls, 1, __ATOMIC_RELAXED);
    if (differ && __atomic_fetch_add(&s_bones_verify_differ, 1, __ATOMIC_RELAXED) < 8)
        fprintf(stderr, "[edge254-verify] 0x5490 DIFFERS from the lifted function (r4 %08X r5 %08X)\n", argument4._u32[0], argument5._u32[0]);
}
#else
static inline void edge_bones_5490_run(spu_context* ctx, u128 argument4, u128 argument5, EdgeBonesRegs* out)
{
    EDGE_BONES_CAPTURE(ctx, argument4, argument5);
    edge_bones_5490(ctx, argument4, argument5, out);
}
#endif

enum {
    FORMAT_TABLE_BASE = 0x83EC, FORMAT_TABLE_ENTRIES = 5, FORMAT_CALLBACK_OFFSET = 0xA0, FORMAT_RECORD_OFFSET = 0x80,
    FORMAT_CASE_PC_ZERO = 0x8434, FORMAT_CASE_PC_24 = 0x843C, FORMAT_CASE_PC_20 = 0x8444, FORMAT_CASE_PC_12 = 0x844C
};

/* 1 when the in-place form produced the callee's r3 (and nothing else of the callee is visible to the driver: the callee writes no other register
 * the driver reloads, and no store), 0 when the lifted function must run: the jump table holds an address other than the four constant returns,
 * or the record holds a callback pointer that 0x8400 would branch to. A decline has read the local store only. */
static inline int edge_format_83C8(spu_context* ctx, u128 argument3, u128 argument4, u128* result3)
{
    const u128 scaled_index = spu_shli(argument4, 2);
    const u128 table_base = spu_ila(FORMAT_TABLE_BASE);
    const u128 beyond_table = spu_clgti(argument4, FORMAT_TABLE_ENTRIES - 1);
    const u128 entry_address = spu_a(scaled_index, table_base);
    if (beyond_table._u32[0] == 0) {
        const u128 entry_quad = spu_ls_read128(ctx, table_base._u32[0] + scaled_index._u32[0]);
        const u128 target = spu_rotqby(entry_quad, entry_address);
        switch (target._u32[0]) {
        case FORMAT_CASE_PC_ZERO: *result3 = spu_il(0); return 1;
        case FORMAT_CASE_PC_24: *result3 = spu_il(24); return 1;
        case FORMAT_CASE_PC_20: *result3 = spu_il(20); return 1;
        case FORMAT_CASE_PC_12: *result3 = spu_il(12); return 1;
        default: return 0;
        }
    }
    const u128 callback = spu_ls_read128(ctx, argument3._u32[0] + FORMAT_CALLBACK_OFFSET);
    if (callback._u32[0] != 0) return 0;
    const u128 record = spu_ls_read128(ctx, argument3._u32[0] + FORMAT_RECORD_OFFSET);
    const u128 pointer = spu_rotqbyi(record, 12);
    if (pointer._u32[0] == 0) { *result3 = spu_il(0); return 1; }
    const u128 one = spu_il(1);
    const u128 rotation = spu_ai(pointer, 14);
    const u128 quad = spu_ls_read128(ctx, pointer._u32[0] + one._u32[0]);
    *result3 = spu_andi(spu_rotqby(quad, rotation), 255);
    return 1;
}

#ifdef EDGE254_VERIFY_FORMAT
/* A test build: every call the in-place form answers runs the lifted function and its drain too, as the call out does, and compares r3; the registers,
 * the pending transfer and the depth ring of the context are put back after it. */
extern void jobmod_d0d15ec83992_ea2a0_spu_func_000083C8(spu_context* ctx);
static unsigned long long s_format_verify_calls, s_format_verify_declined, s_format_verify_differ, s_format_verify_through_table;
__attribute__((destructor)) static void edge_format_verify_report(void)
{
    fprintf(stderr, "[edge254-verify] 0x83C8: %llu calls answered in place and compared against the lifted function (%llu of them through the jump table), %llu declined (ran the call out), %llu differ\n",
            s_format_verify_calls, s_format_verify_through_table, s_format_verify_declined, s_format_verify_differ);
}
static NOINL int edge_format_83C8_run(spu_context* ctx, u128 link, u128 argument3, u128 argument4, u128* result3)
{
    if (!edge_format_83C8(ctx, argument3, argument4, result3)) { __atomic_fetch_add(&s_format_verify_declined, 1, __ATOMIC_RELAXED); return 0; }
    u128 saved[128];
    memcpy(saved, ctx->gpr, sizeof saved);
    uint32_t saved_ring[24];
    memcpy(saved_ring, ctx->depth_ring, sizeof saved_ring);
    const uint32_t saved_ring_count = ctx->depth_ring_n, saved_pc = ctx->pc, saved_return_pc = ctx->drain_ret_pc;
    void (*const saved_transfer)(spu_context*) = ctx->tramp_fn;
    const int32_t saved_image = (int32_t)ctx->image_id;
    ctx->gpr[0] = link;
    ctx->gpr[3] = argument3;
    ctx->gpr[4] = argument4;
    ctx->host_depth++;
    jobmod_d0d15ec83992_ea2a0_spu_func_000083C8(ctx);
    spu_drain_call(ctx, link._u32[0]);
    ctx->host_depth--;
    spu_img_restore(ctx, saved_image);
    const int differ = memcmp(&ctx->gpr[3], result3, sizeof(u128)) != 0;
    memcpy(ctx->gpr, saved, sizeof saved);
    memcpy(ctx->depth_ring, saved_ring, sizeof saved_ring);
    ctx->depth_ring_n = saved_ring_count; ctx->pc = saved_pc; ctx->drain_ret_pc = saved_return_pc; ctx->tramp_fn = saved_transfer;
    __atomic_fetch_add(&s_format_verify_calls, 1, __ATOMIC_RELAXED);
    if (argument4._u32[0] < FORMAT_TABLE_ENTRIES) __atomic_fetch_add(&s_format_verify_through_table, 1, __ATOMIC_RELAXED);
    if (differ && __atomic_fetch_add(&s_format_verify_differ, 1, __ATOMIC_RELAXED) < 8)
        fprintf(stderr, "[edge254-verify] 0x83C8 DIFFERS from the lifted function (r3 %08X r4 %08X)\n", argument3._u32[0], argument4._u32[0]);
    return 1;
}
#else
#define edge_format_83C8_run(ctx, link, argument3, argument4, result3) edge_format_83C8((ctx), (argument3), (argument4), (result3))
#endif
#endif
