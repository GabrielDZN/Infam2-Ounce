/* Per-device controls and statistics for ordered shadow buffer changes. */
#pragma once
#include <stdint.h>
#include <string.h>

typedef struct {
    uint32_t enabled, frames;
    uint64_t groups, ranges, same_vertex, same_index;
} vk_sl_rebind;

static inline vk_sl_rebind vk_sl_rebind_configure(const char* setting)
{
    return (vk_sl_rebind){.enabled = setting && !strcmp(setting, "1")};
}
