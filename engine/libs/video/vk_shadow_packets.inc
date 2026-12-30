/* Include alongside the normal shadow recorder with its ordering and profiling wrappers. */
#if !defined(pvkCmdDrawIndexed) || !defined(pvkCmdDrawIndexedIndirect)
#error "Missing shadow draw command wrappers"
#endif
static inline void vk_sl_record_draws(vk_sl_indirect* state, VkCommandBuffer cmd, VkBuffer buffer, void* mapping,
                                      VkDeviceSize capacity, VkDeviceSize* cursor, const rsx_be_shadow_group* group,
                                      uint32_t first, uint32_t end)
{
    const uint32_t count = end - first;
    if (state->mode) {
        const VkDeviceSize at = *cursor;
        const VkDeviceSize bytes = (VkDeviceSize)count * sizeof(*group->draws);
        if (count < VK_SL_MIN_INDIRECT) {
            ++state->short_groups;
        } else if (count > state->limit) {
            ++state->limited;
        } else if ((at & 3u) || at > capacity || bytes > capacity - at) {
            ++state->full;
        } else {
            uint8_t* dst = (uint8_t*)mapping + at;
            memcpy(dst, group->draws + first, (size_t)bytes);
            int valid = 1;
            if (state->mode == 2) {
                state->compared += count;
                valid = vk_sl_indirect_matches(dst, group, first, end);
                if (!valid) ++state->differ;
            }
            if (valid) {
                *cursor = at + bytes;
                pvkCmdDrawIndexedIndirect(cmd, buffer, at, count, sizeof(VkDrawIndexedIndirectCommand));
                state->commands += count;
                ++state->groups;
                return;
            }
        }
    }
    for (uint32_t i = first; i < end; ++i) {
        const rsx_be_shadow_draw* draw = &group->draws[i];
        pvkCmdDrawIndexed(cmd, draw->index_count, draw->instances, draw->first_index, draw->vertex_offset,
                          draw->first_instance);
    }
}
