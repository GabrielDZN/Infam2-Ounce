#pragma once
#include "rsx_gpu_planes.h"
#include "rsx_vertex_formats.h"

/* One workgroup of mixed data amortizes the extra plan and job submission.
 * The existing single memcpy path remains first, including for floats. */
static inline int rsx_gpu_gather_candidate(const rsx_vertex_fetch_plan* plan, u32 count)
{
    if (count<RSX_GPU_ARRAY_MIN_ROWS || count>RSX_GPU_MAX_ROWS ||
        plan->layout.count<2 || plan->layout.count>EDGE_DECODE_SLOTS) return 0;
    for (u32 slot=0;slot<plan->layout.count;++slot) {
        const u32 attr=plan->layout.attrs[slot];
        if (attr>=RSX_DSP_NUM_VERTEX_ATTR) return 0;
        if (plan->attr[attr].desc.type!=RSX_VTX_TYPE_FLOAT) return 1;
    }
    return 0;
}

/* A split vertex array can use the existing whole-record compute job. Its
 * offsets count words, so short fields need exact big-endian lane defaults.
 * These are raw bytes, not CPU-decoded values. */
typedef struct {
    const rsx_vertex_fetch_attr* field;
    u32 offset, bytes;
    u8 padding[4];
} rsx_gpu_column;

static inline u32 rsx_gpu_column_format(rsx_gpu_column* c)
{
    const rsx_vertex_fetch_attr* f=c->field;
    const u32 type=f->desc.type, size=f->desc.size;
    if (!size || size>4 || f->elem_size!=rsx_vertex_attrib_size(type,size)) return 0;
    u32 lanes=size;
    switch (type) {
    case RSX_VTX_TYPE_FLOAT:
        if (size==1) lanes=2;
        break;
    case RSX_VTX_TYPE_UNORM8:
    case RSX_VTX_TYPE_UINT8:
        lanes=4;
        if (size<4) c->padding[3-size]=type==RSX_VTX_TYPE_UNORM8 ? 255 : 1;
        break;
    case RSX_VTX_TYPE_HALF:
    case RSX_VTX_TYPE_SINT16:
    case RSX_VTX_TYPE_SNORM16:
        lanes=(size+1u)&~1u;
        if (size==3) {
            /* The fourth lane is 1.0, encoded as half, signed, or normalized. */
            const u32 one=type==RSX_VTX_TYPE_HALF ? 0x3c00u :
                          type==RSX_VTX_TYPE_SNORM16 ? 0x7fffu : 1u;
            c->padding[0]=(u8)(one>>8);
            c->padding[1]=(u8)one;
        }
        break;
    case RSX_VTX_TYPE_CMP32:
        if (size!=1) return 0;
        break;
    default: return 0;
    }
    c->bytes=rsx_vertex_attrib_size(type,lanes);
    return rsx_edge_format(type,lanes,c->bytes);
}

/* Keep the copy widths constant in the inner loops. The last element can end
 * at the end of the validated mapping even when rows have trailing padding. */
static inline void rsx_gpu_copy_column(const rsx_gpu_column* c, u8* dst, u32 pitch, u32 n)
{
    const rsx_vertex_fetch_attr* f=c->field;
    const u8* src=f->stable_base;
    const u32 stride=f->stride;
    dst+=c->offset;
    switch (f->elem_size) {
    case 1:
        for (u32 i=0;i<n;++i) {
            dst[i*pitch]=src[i*stride];
            memcpy(dst+i*pitch+1,c->padding,3);
        }
        break;
    case 2:
        for (u32 i=0;i<n;++i) {
            memcpy(dst+i*pitch,src+i*stride,2);
            memcpy(dst+i*pitch+2,c->padding,2);
        }
        break;
    case 3:
        for (u32 i=0;i<n;++i) {
            memcpy(dst+i*pitch,src+i*stride,3);
            dst[i*pitch+3]=c->padding[0];
        }
        break;
    case 4:
        if (c->bytes==4) {
            for (u32 i=0;i<n;++i) memcpy(dst+i*pitch,src+i*stride,4);
        } else {
            for (u32 i=0;i<n;++i) {
                memcpy(dst+i*pitch,src+i*stride,4);
                memset(dst+i*pitch+4,0,4);
            }
        }
        break;
    case 6:
        for (u32 i=0;i<n;++i) {
            memcpy(dst+i*pitch,src+i*stride,6);
            memcpy(dst+i*pitch+6,c->padding,2);
        }
        break;
    case 8:
        for (u32 i=0;i<n;++i) memcpy(dst+i*pitch,src+i*stride,8);
        break;
    case 12:
        for (u32 i=0;i<n;++i) memcpy(dst+i*pitch,src+i*stride,12);
        break;
    case 16:
        for (u32 i=0;i<n;++i) memcpy(dst+i*pitch,src+i*stride,16);
        break;
    }
}

enum { RSX_GPU_ARRAYS_GATHER=1, RSX_GPU_ARRAYS_PLANES=2 };

/* Preserve the bounded source snapshot while moving the per-row gather
 * and missing-lane defaults into the shader for contiguous input arrays. */
static inline int rsx_gpu_pack_planes(const rsx_gpu_column* columns,u32 fields,
        rsx_be_edge_job candidate, rsx_edge_reserve_fn reserve, void* user, rsx_be_edge_job* job)
{
    candidate.interleave=RSX_GPU_PLANE_BIT;
    candidate.v0=0;
    for (u32 i=0;i<fields;++i) {
        const rsx_vertex_fetch_attr* f=columns[i].field;
        candidate.interleave|=(f->desc.size-1u)<<(2u*i);
        candidate.v0+=(candidate.count*f->elem_size+3u)/4u;
    }
    if (rsx_gpu_plane_stride(&candidate)!=fields*EDGE_SLOT_BYTES) return 0;
    u8* dst=reserve(user,candidate.v0,&candidate.source);
    if (!dst) return 0;
    for (u32 i=0;i<fields;++i) {
        const rsx_vertex_fetch_attr* f=columns[i].field;
        const u32 bytes=candidate.count*f->elem_size;
        const u32 padding=(0u-bytes)&3u;
        memcpy(dst,f->stable_base,bytes);
        if (padding) memset(dst+bytes,0,padding);
        dst+=bytes+padding;
    }
    *job=candidate;
    return 1;
}

static inline int rsx_gpu_pack_arrays(const rsx_vertex_fetch_plan* plan,
        u32 first, u32 count, rsx_edge_reserve_fn reserve, void* user,
        rsx_be_edge_job* job, unsigned allowed)
{
    if (!plan || !reserve || !job || plan->inline_data ||
        count<RSX_GPU_MIN_ROWS || count>RSX_GPU_MAX_ROWS ||
        (u64)first+count>0x100000u) return 0;
    const u32 n=plan->layout.count;
    if (n<2 || n>EDGE_DECODE_SLOTS || plan->layout.stride!=n*EDGE_SLOT_BYTES) return 0;
    rsx_gpu_column columns[EDGE_DECODE_SLOTS];
    rsx_be_edge_job candidate={.hdr=RSX_GPU_RECORD,.count=count};
    u32 used=0;
    int dense=(allowed & RSX_GPU_ARRAYS_PLANES) && count>=RSX_GPU_ARRAY_MIN_ROWS;
    for (u32 slot=0;slot<n;++slot) {
        const u32 attr=plan->layout.attrs[slot];
        if (attr>=RSX_DSP_NUM_VERTEX_ATTR || ((used|plan->divider_mask)>>attr&1u)) return 0;
        used|=1u<<attr;
        const rsx_vertex_fetch_attr* f=&plan->attr[attr];
        if (!f->stable_base || f->desc.frequency>1 || f->stable_first!=first ||
            f->stable_last!=first+count-1u || !f->elem_size || f->stride<f->elem_size ||
            f->stride>UINT8_MAX || (uintptr_t)f->stable_base>UINTPTR_MAX-
                ((count-1u)*f->stride+f->elem_size)) return 0;
        columns[slot]=(rsx_gpu_column){.field=f,.offset=candidate.v0*4u};
        const u32 tag=rsx_gpu_column_format(&columns[slot]);
        const u32 words=columns[slot].bytes/4u;
        if (!tag) return 0;
        if (f->stride!=f->elem_size) dense=0;
        candidate.decode|=tag<<(4u*slot);
        if (candidate.v0<16u) candidate.interleave|=candidate.v0<<(4u*slot);
        candidate.v0+=words;
    }
    if (dense) return rsx_gpu_pack_planes(columns,n,candidate,reserve,user,job);
    if (!(allowed & RSX_GPU_ARRAYS_GATHER) ||
        rsx_gpu_vertex_stride(&candidate)!=plan->layout.stride) return 0;
    u8* dst=reserve(user,count*candidate.v0,&candidate.source);
    if (!dst) return 0;
    for (u32 slot=0;slot<n;++slot)
        rsx_gpu_copy_column(&columns[slot],dst,candidate.v0*4u,count);
    *job=candidate;
    return 1;
}

static inline int rsx_gpu_pack_streams(const rsx_vertex_fetch_plan* plan,
        u32 first, u32 count, rsx_edge_reserve_fn reserve, void* user, rsx_be_edge_job* job)
{
    return rsx_gpu_pack_arrays(plan,first,count,reserve,user,job,RSX_GPU_ARRAYS_GATHER);
}
