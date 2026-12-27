#pragma once
#include "rsx_gpu_vertices.h"

/* Each bucket names a possible producer in this slot's host-written job
 * queue. Only a current queued job, never the hint, can supply an offset. */
enum {
    VK_EG_POSITION_STRIDE=16, VK_EG_POSITION_SPEC=0x30, VK_EG_HINTS=1024,
    VK_EG_QUEUE_WORDS=8, VK_EG_REUSE=1, VK_EG_COMPARE=2
};
_Static_assert(RSX_EDGE_JOBS<=UINT16_MAX, "one-based Edge index must fit");
_Static_assert(sizeof(rsx_be_edge_job)==15*sizeof(u32), "audit pure position eligibility on ABI changes");
_Static_assert(RSX_EDGE_JOB_WORDS==VK_EG_QUEUE_WORDS*RSX_EDGE_JOBS, "Edge job layout");
_Static_assert((VK_EG_HINTS & (VK_EG_HINTS-1))==0, "power of two hint slots");

typedef struct {
    u32 recent[VK_EG_HINTS];
} vk_eg_position_hints;

typedef struct {
    unsigned long long candidates, matches, checked, encoded, different, reused, rows, groups;
} vk_eg_reuse_stats;

static inline unsigned vk_eg_reuse_setting(const char* value)
{
    if (!value || !*value || value[1]) return 0;
    return *value=='1' ? VK_EG_REUSE : *value=='2' ? VK_EG_COMPARE : 0;
}

static inline int vk_eg_pure_position(const rsx_be_edge_job* job, u32 count,
                                      u64 offset, u64 bytes, u64 limit)
{
    return count && job->count==count && job->v0<=UINT32_MAX-count &&
           job->hdr!=RSX_GPU_RECORD && !job->row0 && job->spec[0]==VK_EG_POSITION_SPEC &&
           !(job->spec[1] | job->spec[2] | job->decode | job->interleave |
             job->source.word | job->source.epoch | job->aux.source.word |
             job->aux.source.epoch | job->aux.words | job->aux.slot) &&
           !(offset & (VK_EG_POSITION_STRIDE-1u)) &&
           bytes==(u64)count*VK_EG_POSITION_STRIDE && offset<=UINT32_MAX &&
           bytes<=UINT32_MAX-offset && offset+bytes<=limit;
}

static inline u32 vk_eg_position_hash(const rsx_be_edge_job* job)
{
    /* Aligned ring headers and first vertices often share their low bits. */
    u32 key=(job->hdr*0x9e3779b1u) ^ (job->v0*0x85ebca77u) ^ (job->count*0xc2b2ae3du);
    return key ^ (key>>16);
}

static inline u32 vk_eg_position_hint(u32 hash,u32 index)
{
    return (hash & ~(u32)UINT16_MAX) | (index+1u);
}

static inline void vk_eg_position_words(u32* out, const rsx_be_edge_job* job, u32 offset)
{
    out[0]=job->hdr;
    out[1]=job->v0;
    out[2]=job->count;
    out[3]=offset;
    out[4]=VK_EG_POSITION_STRIDE;
    out[5]=VK_EG_POSITION_SPEC;
    out[6]=out[7]=0;
}

static inline const u32* vk_eg_position_match(const rsx_be_edge_job* job, u32 hash, u32 hint,
                                               const u32* queued, u32 length, u32 before, u32 bytes)
{
    const u32 index=(hint & UINT16_MAX)-1u;
    if (((hint^hash)>>16) || index>=length || length>RSX_EDGE_JOBS) return NULL;
    const u32* w=queued+VK_EG_QUEUE_WORDS*index;
    if (w[0]!=job->hdr || w[1]!=job->v0 || w[2]!=job->count ||
        w[4]!=VK_EG_POSITION_STRIDE || w[5]!=VK_EG_POSITION_SPEC || w[6] || w[7] ||
        (w[3] & (VK_EG_POSITION_STRIDE-1u)) || w[3]>before || bytes>before-w[3]) return NULL;
    return w;
}
