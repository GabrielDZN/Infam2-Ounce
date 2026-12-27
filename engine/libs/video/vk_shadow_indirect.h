/* The engine already batches resident shadow casters by pipeline and bindings.
 * Submit their indexed records without invoking the general multi-draw shader
 * path. The current frame's coherent arena owns the commands through its fence. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "rsx_draw_engine.h"

enum { VK_SL_MIN_INDIRECT = 3 };

typedef struct {
    uint32_t mode, limit, frames;
    uint64_t groups, commands, short_groups, limited, full, compared, differ;
} vk_sl_indirect;

static inline vk_sl_indirect vk_sl_indirect_configure(const char* setting, const VkPhysicalDeviceFeatures* supported,
                                                      uint32_t limit, VkPhysicalDeviceFeatures* requested)
{
    if (!setting || (*setting != '1' && *setting != '2') || setting[1] ||
        !supported->multiDrawIndirect || !supported->drawIndirectFirstInstance || limit < VK_SL_MIN_INDIRECT)
        return (vk_sl_indirect){0};
    requested->multiDrawIndirect = VK_TRUE;
    requested->drawIndirectFirstInstance = VK_TRUE;
    return (vk_sl_indirect){.mode = (uint32_t)(*setting - '0'), .limit = limit};
}

/* The backend-independent draw fields can be copied straight into the arena only
 * with the same layout as the device's indexed-indirect command format. */
_Static_assert(sizeof(rsx_be_shadow_draw) == sizeof(VkDrawIndexedIndirectCommand), "shadow command stride");
#define VK_SL_FIELD(field, vk_field) \
    _Static_assert(offsetof(rsx_be_shadow_draw, field) == offsetof(VkDrawIndexedIndirectCommand, vk_field), \
                   "shadow command field " #field)
VK_SL_FIELD(index_count, indexCount);
VK_SL_FIELD(instances, instanceCount);
VK_SL_FIELD(first_index, firstIndex);
VK_SL_FIELD(vertex_offset, vertexOffset);
VK_SL_FIELD(first_instance, firstInstance);
#undef VK_SL_FIELD

/* Each range keeps instance indices relative to the whole uniform window.
 * Validation reads only this range's packet bytes before its submission. */
static inline int vk_sl_indirect_matches(const uint8_t* bytes, const rsx_be_shadow_group* group,
                                        uint32_t first, uint32_t end)
{
    if (first >= end || end > group->draw_count) return 0;
    uint32_t next = 0;
    if (first) {
        const rsx_be_shadow_draw* prev = &group->draws[first-1];
        if (prev->first_instance >= group->instances || prev->instances > group->instances - prev->first_instance) return 0;
        next = prev->first_instance + prev->instances;
    }
    for (uint32_t i = first; i < end; ++i) {
        const rsx_be_shadow_draw* draw = &group->draws[i];
        VkDrawIndexedIndirectCommand packet;
        /* Require actual mapped reads even if the compiler sees the preceding copy. */
        const volatile unsigned char* stored = bytes + (i-first) * sizeof packet;
        for (size_t j = 0; j < sizeof packet; ++j) ((unsigned char*)&packet)[j] = stored[j];
        if (packet.indexCount != draw->index_count || packet.instanceCount != draw->instances ||
            packet.firstIndex != draw->first_index || packet.vertexOffset != draw->vertex_offset ||
            packet.firstInstance != draw->first_instance || packet.firstInstance != next ||
            !packet.instanceCount || packet.instanceCount > group->instances - next) return 0;
        next += packet.instanceCount;
    }
    return next == (end == group->draw_count ? group->instances : group->draws[end].first_instance);
}
