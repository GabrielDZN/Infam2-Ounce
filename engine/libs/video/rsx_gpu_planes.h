#pragma once
#include "rsx_gpu_vertices.h"

/* In an ordinary RSX_GPU_RECORD only 24 offset bits can be used. Planes
 * use the high bit and two bits per field for the original lane count
 * minus one. Their v0 is the total snapshot length in words. */
#define RSX_GPU_PLANE_BIT UINT32_C(0x80000000)
enum { RSX_GPU_ARRAY_MIN_ROWS=64 };

static inline int rsx_gpu_is_planar(const rsx_be_edge_job* j)
{
    return j->hdr==RSX_GPU_RECORD && (j->interleave & RSX_GPU_PLANE_BIT)!=0;
}

static inline u32 rsx_gpu_record_words(const rsx_be_edge_job* j)
{
    return rsx_gpu_is_planar(j) ? j->v0 : j->v0*j->count;
}

/* Original field widths before lane padding. Keep in sync with planes.glsl. */
static inline u32 rsx_gpu_plane_width(u32 tag,u32 lanes)
{
    switch (tag) {
    case 1: case 5: case 9: return lanes<=2 ? 2*lanes : 0;
    case 2: case 7: case 10: return lanes>=3 ? 2*lanes : 0;
    case 3: case 8: return lanes;
    case 4: return lanes==1 ? 4 : 0;
    case 11: return lanes<=2 ? 4*lanes : 0;
    case 12: return lanes==3 ? 12 : 0;
    case 13: return lanes==4 ? 16 : 0;
    default: return 0;
    }
}

static inline u32 rsx_gpu_plane_stride(const rsx_be_edge_job* j)
{
    if (!rsx_gpu_is_planar(j) || j->count<RSX_GPU_ARRAY_MIN_ROWS || j->count>RSX_GPU_MAX_ROWS ||
        j->row0 || j->spec[0] || j->spec[1] || j->spec[2] ||
        j->aux.source.word || j->aux.source.epoch || j->aux.words || j->aux.slot ||
        (j->decode>>24)) return 0;
    u32 sizes=j->interleave & ~RSX_GPU_PLANE_BIT, words=0, fields=0;
    for (u32 tags=j->decode;tags;tags>>=4,sizes>>=2) {
        const u32 width=rsx_gpu_plane_width(tags & 15u,1u+(sizes & 3u));
        if (!width) return 0;
        words+=(j->count*width+3u)/4u;
        ++fields;
    }
    return fields>=2 && !sizes && words==j->v0 ? fields*EDGE_SLOT_BYTES : 0;
}
