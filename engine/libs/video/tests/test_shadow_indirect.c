/* Record through the production indexed-draw boundary. Decode mapped packets independently. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "rsx_draw_engine.h"

static const VkCommandBuffer target = (VkCommandBuffer)(uintptr_t)12;
static const VkBuffer arena = (VkBuffer)(uintptr_t)13;
static unsigned char bytes[2048];
static VkDrawIndexedIndirectCommand seen[64];
static unsigned api_calls, commands;

static void record_direct(VkCommandBuffer cmd, uint32_t count, uint32_t instances,
                          uint32_t first, int32_t vertex, uint32_t base)
{
    assert(cmd == target && commands < 64);
    ++api_calls;
    seen[commands++] = (VkDrawIndexedIndirectCommand){count, instances, first, vertex, base};
}

static void record_packet(VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset, uint32_t count, uint32_t stride)
{
    assert(cmd == target && buffer == arena && offset % 4 == 0 && count <= 64 && stride == 20);
    assert(offset <= sizeof bytes && count * stride <= sizeof bytes - offset);
    ++api_calls;
    memcpy(seen, bytes + offset, count * stride);
    commands += count;
}

#define pvkCmdDrawIndexed record_direct
#define pvkCmdDrawIndexedIndirect record_packet
#include "vk_shadow_indirect.h"
#include "vk_shadow_packets.inc"

static vk_sl_indirect configure(const char *setting, unsigned multi, unsigned first, unsigned limit)
{
    const VkPhysicalDeviceFeatures supported = { .multiDrawIndirect = multi, .drawIndirectFirstInstance = first };
    VkPhysicalDeviceFeatures requested = { .depthClamp = 1 };
    vk_sl_indirect result = vk_sl_indirect_configure(setting, &supported, limit, &requested);
    assert(requested.depthClamp);
    assert(requested.multiDrawIndirect == !!result.mode && requested.drawIndirectFirstInstance == !!result.mode);
    return result;
}

static void run(vk_sl_indirect state, unsigned n, VkDeviceSize cursor, VkDeviceSize size, int packet)
{
    rsx_be_shadow_draw source[64];
    unsigned instances = 0;
    for (unsigned i = 0; i < n; ++i) {
        source[i] = (rsx_be_shadow_draw){.index_count = 3 * (i+1), .first_index = 29 * (n-i),
            .vertex_offset = (int32_t)i * 37 - 11, .first_instance = instances, .instances = n < 32 ? 1+i%3 : 1};
        instances += source[i].instances;
    }
    const rsx_be_shadow_group group = { .draws = source, .draw_count = n, .instances = instances };
    memset(bytes, 0x7d, sizeof bytes);
    memset(seen, 0x6a, sizeof seen);
    commands = api_calls = 0;
    VkDeviceSize next = cursor;
    vk_sl_record_draws(&state, target, arena, bytes, size, &next, &group, 0, n);
    assert(commands == n && api_calls == (packet ? 1 : n));
    assert(next == cursor + (packet ? n * 20 : 0));
    assert(state.groups == (unsigned)packet && state.commands == (packet ? n : 0));
    assert(state.compared == (state.mode == 2 && packet ? n : 0) && !state.differ);
    assert(state.short_groups == (unsigned)(state.mode && n < 3));
    assert(state.limited == (unsigned)(state.mode && n > state.limit));
    assert(state.full == (unsigned)(state.mode && !packet && n >= 3 && n <= state.limit));
    for (size_t i = 0; i < sizeof bytes; ++i)
        if (!packet || i < cursor || i >= next) assert(bytes[i] == 0x7d);
    for (unsigned i = 0; i < n; ++i) {
        assert(seen[i].firstInstance == source[i].first_instance);
        assert(seen[i].indexCount == source[i].index_count);
        assert(seen[i].vertexOffset == source[i].vertex_offset);
        assert(seen[i].instanceCount == source[i].instances);
        assert(seen[i].firstIndex == source[i].first_index);
    }
    if (!packet) return;
    for (unsigned i = 0; i < n * 20; ++i) {
        bytes[cursor+i] ^= 0x40;
        assert(!vk_sl_indirect_matches(bytes+cursor, &group, 0, n));
        bytes[cursor+i] ^= 0x40;
    }
    if (state.mode == 2) {
        /* A gap in the planned instance indices must leave the arena available. */
        source[1].first_instance++;
        commands = api_calls = 0;
        next = cursor;
        vk_sl_record_draws(&state, target, arena, bytes, size, &next, &group, 0, n);
        assert(next == cursor && commands == n && api_calls == n);
        assert(state.compared == 2 * n && state.differ == 1 && state.groups == 1 && state.commands == n);
    }
}

static void check_range(void)
{
    rsx_be_shadow_draw source[6];
    for (unsigned i = 0; i < 6; ++i)
        source[i] = (rsx_be_shadow_draw){.index_count = 3, .instances = 2,
            .first_index = i*7, .vertex_offset = (int32_t)i*4, .first_instance = 2*i};
    rsx_be_shadow_group group = {.draws=source, .draw_count=6, .instances=12};
    vk_sl_indirect state = configure("2", 1, 1, 3);
    VkDeviceSize next = 28;
    commands = api_calls = 0;
    vk_sl_record_draws(&state, target, arena, bytes, 88, &next, &group, 1, 4);
    assert(next == 88 && api_calls == 1 && commands == 3 && seen[0].firstInstance == 2);
    assert(state.compared == 3 && !state.differ && state.groups == 1);
    assert(!vk_sl_indirect_matches(bytes+28, &group, 1, 1));
    assert(!vk_sl_indirect_matches(bytes+28, &group, 1, 7));
    source[0].instances = UINT32_MAX;
    assert(!vk_sl_indirect_matches(bytes+28, &group, 1, 4));
    source[0].instances = 2;
    source[4].first_instance++;
    assert(!vk_sl_indirect_matches(bytes+28, &group, 1, 4));
    source[4].first_instance--;
    vk_sl_record_draws(&state, target, arena, bytes, 88, &next, &group, 3, 6);
    assert(next == 88 && api_calls == 4 && commands == 6 && state.full == 1);
    assert(seen[3].firstInstance == 6 && seen[5].firstInstance == 10);
}

int main(void)
{
    check_range();
    const char *invalid[] = { NULL, "", "0", "11", "2x", "true", "-1", "3" };
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; ++i)
        run(configure(invalid[i], 1, 1, 64), 8, 24, sizeof bytes, 0);
    run(configure("1", 0, 1, 64), 8, 24, sizeof bytes, 0);
    run(configure("1", 1, 0, 64), 8, 24, sizeof bytes, 0);
    run(configure("1", 1, 1, 1), 8, 24, sizeof bytes, 0);
    run(configure("1", 1, 1, 4), 5, 24, sizeof bytes, 0);
    run(configure("1", 1, 1, 4), 4, 24, 104, 1);
    for (unsigned mode = 1; mode <= 2; ++mode) {
        const vk_sl_indirect state = configure(mode == 1 ? "1" : "2", 1, 1, UINT32_MAX);
        assert(state.mode == mode);
        for (unsigned n = 1; n <= 64; ++n) {
            run(state, n, 16, 16 + n*20, n >= 3);
            run(state, n, 16, 16 + n*20 - 1, 0);
        }
        run(state, 8, 27, sizeof bytes, 0);
        run(state, 8, 2048, 2047, 0);
        run(state, 8, UINT64_MAX - 3, UINT64_MAX, 0);
    }
    puts("PASS shadow packet features, ordered commands, cursor bounds and every byte mutation");
}
