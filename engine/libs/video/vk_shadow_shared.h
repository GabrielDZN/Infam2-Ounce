/* Per-device controls and statistics for structured shadow uniforms. */
#pragma once
#include <stdint.h>
#include <string.h>

typedef struct {
    uint32_t mode, frames;
    uint64_t groups, instances, saved, fallback, compared, differ;
} vk_sl_shared;

static inline vk_sl_shared vk_sl_shared_configure(const char* setting)
{
    if (!setting || (strcmp(setting, "1") && strcmp(setting, "2"))) return (vk_sl_shared){0};
    return (vk_sl_shared){.mode = (uint32_t)(*setting - '0')};
}
