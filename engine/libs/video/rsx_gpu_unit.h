/* Ordinary consecutive RSX vertex rows with inactive modulo dividers. */
#pragma once
#include "rsx_gpu_gather.h"

enum rsx_gpu_unit_result { RSX_UNIT_NONE, RSX_UNIT_RECORD, RSX_UNIT_ARRAY };

/* The compact CPU fetch ignores the modulo bit at frequency 0 or 1.
 * A selected bit also proves both regular packers declined before reserve. */
static inline u32 rsx_gpu_unit_fields(const rsx_vertex_fetch_plan* plan, u32 first, u32 count)
{
    if (!plan || !plan->divider_mask || plan->inline_data ||
        count<RSX_GPU_MIN_ROWS || count>RSX_GPU_MAX_ROWS || (u64)first+count>0x100000u ||
        plan->layout.count<2 || plan->layout.count>EDGE_DECODE_SLOTS ||
        plan->layout.stride!=plan->layout.count*EDGE_SLOT_BYTES) return 0;
    u32 used=0;
    for (u32 slot=0;slot<plan->layout.count;++slot) {
        const u32 a=plan->layout.attrs[slot];
        if (a>=RSX_DSP_NUM_VERTEX_ATTR || (used&(1u<<a))) return 0;
        const rsx_vertex_fetch_attr* f=&plan->attr[a];
        if (!f->desc.type || !f->desc.size || f->desc.frequency>1 || !f->stable_base ||
            f->stable_first!=first || f->stable_last!=first+count-1u ||
            !f->elem_size || f->stride<f->elem_size || f->stride>UINT8_MAX ||
            (uintptr_t)f->stable_base>UINTPTR_MAX-((count-1u)*f->stride+f->elem_size)) return 0;
        used|=1u<<a;
    }
    return used&plan->divider_mask;
}

static inline int rsx_gpu_unit_indices(const rsx_vertex_fetch_plan* plan, u32 fields,
        const rsx_vertex_ref* refs, int lazy, u32 lazy_base, u32 first, u32 count)
{
    /* A lazy range has only its first reference initialized. */
    for (u32 bits=fields;bits;bits&=bits-1u) {
        const u32 frequency=plan->attr[__builtin_ctz(bits)].desc.frequency;
        for (u32 i=0;i<count;++i) {
            const int implicit=lazy && i;
            const u32 vertex=implicit ? refs[0].vertex_id+i : refs[i].vertex_id;
            const u32 base=implicit ? lazy_base : refs[i].base_index;
            if (rsx_vertex_element_index(vertex,base,frequency,1)!=first+i) return 0;
        }
    }
    return 1;
}

/* Keep the descriptor copy out of the stack frame used by ordinary draws.
 * Only the existing packers own the layout proof, snapshot and reservation.
 * The CPU fallback always sees the unchanged input descriptors. */
static __attribute__((noinline)) enum rsx_gpu_unit_result rsx_gpu_pack_unit(
        const rsx_vertex_fetch_plan* plan, u32 first, u32 count, rsx_edge_reserve_fn reserve,
        void* user, rsx_be_edge_job* job, unsigned allowed)
{
    const u32 fields=rsx_gpu_unit_fields(plan,first,count);
    if (!fields || !job || !reserve) return RSX_UNIT_NONE;
    rsx_vertex_fetch_plan linear=*plan;
    linear.divider_mask&=~fields;
    if (rsx_gpu_pack_vertices(&linear,first,count,reserve,user,job)) return RSX_UNIT_RECORD;
    if (allowed && rsx_gpu_pack_arrays(&linear,first,count,reserve,user,job,allowed))
        return RSX_UNIT_ARRAY;
    return RSX_UNIT_NONE;
}
