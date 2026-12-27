#pragma once
#include "rsx_draw_engine.h"
#include "rsx_edge_decode.h"

/* A ring header is a bounded word address. UINT32_MAX instead selects a
 * single record job. Normally v0 is pitch in words, with a nibble per
 * offset. Flagged planar records use the total size (rsx_gpu_planes.h).
 * All reads use the current frame's snapshot, never a deferred guest pointer. */
#define RSX_GPU_RECORD UINT32_MAX
enum { RSX_GPU_MIN_ROWS=16, RSX_GPU_MAX_ROWS=8192, RSX_GPU_FRAME_WORDS=1u<<18 };

static inline u32 rsx_gpu_vertex_stride(const rsx_be_edge_job* j)
{
    static const u8 widths[16]={0,1,2,1,1,1,0,2,1,1,2,2,3,4,0,0};
    if (j->hdr!=RSX_GPU_RECORD || !j->v0 || j->v0>16 ||
        j->count<RSX_GPU_MIN_ROWS || j->count>RSX_GPU_MAX_ROWS ||
        j->row0 || j->spec[0] || j->spec[1] || j->spec[2] ||
        j->aux.source.word || j->aux.source.epoch || j->aux.words || j->aux.slot ||
        (j->decode>>24)) return 0;
    u32 offsets=j->interleave, covered=0, slots=0;
    for (u32 tags=j->decode;tags;tags>>=4,offsets>>=4) {
        const u32 width=widths[tags&15u], offset=offsets&15u;
        if (!width || offset+width>j->v0) return 0;
        const u32 mask=((1u<<width)-1u)<<offset;
        if (covered&mask) return 0;
        covered|=mask;
        ++slots;
    }
    /* Reject sparse layouts where copying unused fields outweighs expansion. */
    if (slots<2 || offsets || !(covered&1u) || __builtin_popcount(covered)+2u<j->v0) return 0;
    return slots*EDGE_SLOT_BYTES;
}

static inline int rsx_gpu_pack_vertices(const rsx_vertex_fetch_plan* plan,
        u32 first, u32 count, rsx_edge_reserve_fn reserve, void* user, rsx_be_edge_job* job)
{
    const u32 n=plan->layout.count;
    if (!reserve || plan->inline_data || n<2 || n>EDGE_DECODE_SLOTS ||
        plan->layout.stride!=n*EDGE_SLOT_BYTES || count<RSX_GPU_MIN_ROWS ||
        count>RSX_GPU_MAX_ROWS || (u64)first+count>0x100000u) return 0;
    const rsx_vertex_fetch_attr* fields[EDGE_DECODE_SLOTS];
    const rsx_vertex_fetch_attr* origin=NULL;
    rsx_be_edge_job candidate={.hdr=RSX_GPU_RECORD,.count=count};
    for (u32 slot=0;slot<n;slot++) {
        const u32 a=plan->layout.attrs[slot];
        if (a>=RSX_DSP_NUM_VERTEX_ATTR || ((plan->divider_mask>>a)&1u)) return 0;
        const rsx_vertex_fetch_attr* f=&plan->attr[a];
        if (!f->stable_base || f->desc.frequency>1 || f->stable_first!=first ||
            f->stable_last!=first+count-1u || !f->stride || f->stride>64 ||
            (f->stride&3u) || (origin && origin->stride!=f->stride)) return 0;
        const u32 tag=rsx_edge_format(f->desc.type,f->desc.size,f->elem_size);
        if (!tag || (f->elem_size&3u)) return 0;
        fields[slot]=f;
        candidate.decode|=tag<<(4u*slot);
        if (!origin || f->desc.offset<origin->desc.offset) origin=f;
    }
    candidate.v0=origin->stride/4u;
    const uintptr_t base=(uintptr_t)origin->stable_base;
    if (UINTPTR_MAX-base<count*origin->stride) return 0;
    for (u32 slot=0;slot<n;slot++) {
        const rsx_vertex_fetch_attr* f=fields[slot];
        const u32 delta=f->desc.offset-origin->desc.offset;
        if (f->desc.location!=origin->desc.location || delta>=origin->stride ||
            (delta&3u) || base+delta!=(uintptr_t)f->stable_base) return 0;
        candidate.interleave|=(delta/4u)<<(4u*slot);
    }
    if (rsx_gpu_vertex_stride(&candidate)!=plan->layout.stride) return 0;
    const u32 words=count*candidate.v0;
    u8* dst=reserve(user,words,&candidate.source);
    if (!dst) return 0;
    rsx_copy_record_span(dst,words*4u,count,fields,(1u<<n)-1u,origin);
    *job=candidate;
    return 1;
}
