#pragma once
#include <stdint.h>
#include <string.h>

/* Internal format after normal Edge admission. Only a dual-output pipeline
 * may receive a marked job. All offsets are bytes into the current arena. */
enum {
    VK_EG_DUAL_WORDS=8, VK_EG_DUAL_FLAG=1, VK_EG_DUAL_ALIGN=16,
    VK_EG_DUAL_MATERIAL_MAX=96, VK_EG_DUAL_POSITION=0x30, VK_EG_DUAL_SPEC_MASK=0xfff,
    VK_EG_DUAL_MERGE=1, VK_EG_DUAL_CHECK=2
};

typedef struct {
    unsigned long long candidates, pairs, checked, different, merged, rows, groups;
} vk_eg_dual_stats;

static inline unsigned vk_eg_dual_setting(const char* setting)
{
    if (!setting || !*setting || setting[1]) return 0;
    return *setting=='1' ? VK_EG_DUAL_MERGE : *setting=='2' ? VK_EG_DUAL_CHECK : 0;
}

static inline int vk_eg_dual_short(const uint32_t* row)
{
    return row[4]==VK_EG_DUAL_ALIGN && row[5]==VK_EG_DUAL_POSITION && !(row[6]|row[7]);
}

/* The caller supplies distinct jobs in arena reservation order. Keep the
 * earlier workgroups, whose first vertex and count match the second job.
 * The shader masks the low address flag and unpacks first/count before use. */
static inline int vk_eg_dual_encode(uint32_t* earlier,const uint32_t* later,uint64_t limit)
{
    if (earlier[0]!=later[0] || earlier[1]!=later[1] || earlier[2]!=later[2] ||
        earlier[0]==UINT32_MAX || earlier[1]>UINT16_MAX || !earlier[2] || earlier[2]>UINT16_MAX ||
        ((earlier[3]|later[3])&(VK_EG_DUAL_ALIGN-1u))) return 0;

    const int first_short=vk_eg_dual_short(earlier);
    const uint32_t* position=first_short ? earlier : later;
    const uint32_t* material=first_short ? later : earlier;
    const uint32_t stride=material[4]&255u;
    if ((!first_short && !vk_eg_dual_short(later)) ||
        stride<2u*VK_EG_DUAL_ALIGN || stride>VK_EG_DUAL_MATERIAL_MAX ||
        (stride&(VK_EG_DUAL_ALIGN-1u)) || (material[5]&VK_EG_DUAL_SPEC_MASK)!=VK_EG_DUAL_POSITION) return 0;

    const uint64_t count=earlier[2];
    const uint64_t end=later[3]+count*(later[4]&255u);
    if (earlier[3]+count*(earlier[4]&255u)>later[3] || end>limit || end>UINT32_MAX) return 0;
    const uint32_t offset=position[3];
    if (first_short) memcpy(earlier,material,VK_EG_DUAL_WORDS*sizeof(*earlier));
    earlier[1]|=offset<<16;
    earlier[2]|=offset&0xffff0000u;
    earlier[3]|=VK_EG_DUAL_FLAG;
    return 1;
}

/* Comparison mode reconstructs both original descriptors independently.
 * This proves the command representation, not the physical GPU result. */
static inline int vk_eg_dual_equivalent(const uint32_t* packed,const uint32_t* earlier,const uint32_t* later)
{
    if (!(packed[3]&VK_EG_DUAL_FLAG)) return 0;
    const uint32_t position[VK_EG_DUAL_WORDS]={
        packed[0], packed[1]&UINT16_MAX, packed[2]&UINT16_MAX,
        (packed[1]>>16)|(packed[2]&0xffff0000u), VK_EG_DUAL_ALIGN, VK_EG_DUAL_POSITION, 0, 0
    };
    const uint32_t material[VK_EG_DUAL_WORDS]={
        position[0],position[1],position[2],packed[3]&~(uint32_t)VK_EG_DUAL_FLAG,
        packed[4],packed[5],packed[6],packed[7]
    };
    const int short_first=earlier[4]==VK_EG_DUAL_ALIGN;
    return memcmp(short_first ? earlier : later,position,sizeof position)==0 &&
           memcmp(short_first ? later : earlier,material,sizeof material)==0;
}
