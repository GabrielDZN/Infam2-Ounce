/* A multi-draw's memory in the uniform arena: capacity {VS row, PS row} table entries, then capacity indirect commands.
 * Draw i has firstInstance = first slot + i, so the shaders' gl_InstanceIndex is its table slot. */
#pragma once
#include <stdint.h>
#include <string.h>

typedef struct {
    uint32_t index_count, first_index;
    int32_t  vertex_offset;
    uint32_t vs_row, ps_row;
} vk_mdi_draw_rec;

enum {
    VK_MDI_COMMAND_BYTES = 20,        /* sizeof(VkDrawIndexedIndirectCommand) */
    VK_MDI_TABLE_ENTRY_BYTES = 8,
    VK_MDI_ROW_BYTES = 16,
    VK_MDI_BLOCK_ALIGNMENT = 16
};

static inline size_t vk_mdi_block_bytes(uint32_t capacity)
{
    const size_t raw = (size_t)capacity * (VK_MDI_TABLE_ENTRY_BYTES + VK_MDI_COMMAND_BYTES);
    return (raw + VK_MDI_BLOCK_ALIGNMENT - 1u) / VK_MDI_BLOCK_ALIGNMENT * VK_MDI_BLOCK_ALIGNMENT;
}
static inline uint64_t vk_mdi_commands_offset(uint64_t block_offset, uint32_t capacity)
{
    return block_offset + (uint64_t)capacity * VK_MDI_TABLE_ENTRY_BYTES;
}
static inline uint32_t vk_mdi_first_slot(uint64_t block_offset)
{
    return (uint32_t)(block_offset / VK_MDI_TABLE_ENTRY_BYTES);
}
static inline void vk_mdi_write_block(uint8_t *block, uint32_t capacity, const vk_mdi_draw_rec *draws, uint32_t count,
                                      uint32_t first_slot)
{
    uint8_t *commands = block + (size_t)capacity * VK_MDI_TABLE_ENTRY_BYTES;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t entry[2] = { draws[i].vs_row, draws[i].ps_row };
        const uint32_t command[5] = { draws[i].index_count, 1u, draws[i].first_index,
                                      (uint32_t)draws[i].vertex_offset, first_slot + i };
        memcpy(block + (size_t)i * VK_MDI_TABLE_ENTRY_BYTES, entry, sizeof entry);
        memcpy(commands + (size_t)i * VK_MDI_COMMAND_BYTES, command, sizeof command);
    }
}
