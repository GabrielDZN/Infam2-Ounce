/* The multi-draw on every Vulkan device of the host: K draws with distinct constants, drawn once as plain draws (each with its
 * own dynamic offsets, vertex and index offsets) and once as one vkCmdDrawIndexedIndirect through the rewritten shaders of
 * vk_mdi_spirv.h with the table and commands of vk_mdi_block.h; the images must be identical. Three ways: both stages indexed,
 * vertex stage indexed with one shared PS window, and a fragment stage without constants. Mutated tables must change the image.
 * A depth scene follows: the plain draws with depth LESS and writes are the reference; a depth-only prepass of the plain draws then
 * the multi-draw with depth EQUAL and no depth writes must give the same image, which holds only when the rewritten vertex stage
 * computes bit-identical positions.
 * Usage: test_mdi_gpu_vk [device name substring]. Exit 0 when every device that has the two features passes. */
#include "../vk_mdi_block.h"
#include "../vk_mdi_spirv.h"
#include "mdi_test_spv.h"
#include "mdi_test_vk.h"

enum {
    DRAWS = 12, GRID_COLUMNS = 8, VS_WINDOW_STRIDE = 34 * 256, PS_WINDOW_STRIDE = 256, VERTICES_PER_SLOT = 6,
    FIRST_VERTEX_SLOT = 7, INDICES_PER_DRAW = 6, SLOT_LOCATION = 2, NO_DEVICE_EXIT = 3
};
typedef enum { MODE_BOTH, MODE_VERTEX_ONLY, MODE_NO_PS_CONSTANTS, MODE_COUNT } test_mode;
static const char *const mode_names[MODE_COUNT] = { "both", "vertex_only", "no_ps_constants" };
typedef enum { MUTATE_NONE, MUTATE_VS_ROW, MUTATE_PS_ROW, MUTATE_SWAP_GEOMETRY } mutation;
typedef enum { BIND_FIRST_DRAW, BIND_LOWEST_VERTICES } vertex_binding;

typedef struct {
    VkPipeline reference_less, prepass, plain_equal, mdi_equal, mdi_less;
} depth_pipelines;

typedef struct {
    mdi_rig rig;
    VkDescriptorSetLayout set1_layout; VkPipelineLayout layout2; VkDescriptorPool pool; VkDescriptorSet set1;
    VkPipeline plain_pipeline[MODE_COUNT], mdi_pipeline[MODE_COUNT];
    depth_pipelines depth[MODE_COUNT];
} gpu;

static VkDeviceSize vs_window(unsigned d) { return (VkDeviceSize)d * VS_WINDOW_STRIDE; }
static VkDeviceSize ps_window(unsigned d) { return (VkDeviceSize)DRAWS * VS_WINDOW_STRIDE + (VkDeviceSize)d * PS_WINDOW_STRIDE; }
static VkDeviceSize shared_ps_window(test_mode mode, unsigned d) { return mode == MODE_VERTEX_ONLY ? ps_window(0) : ps_window(d); }
static unsigned vertex_slot(unsigned d) { return FIRST_VERTEX_SLOT + (d * 7u + 5u) % DRAWS * VERTICES_PER_SLOT; }
static VkDeviceSize index_offset(unsigned d) { return 64u + (VkDeviceSize)(d * 5u % DRAWS) * 32u; }
static VkDeviceSize block_offset(void) { return (VkDeviceSize)DRAWS * (VS_WINDOW_STRIDE + PS_WINDOW_STRIDE) + 4096; }
static unsigned lowest_vertex_slot(void)
{
    unsigned lowest = vertex_slot(0);
    for (unsigned d = 1; d < DRAWS; d++) if (vertex_slot(d) < lowest) lowest = vertex_slot(d);
    return lowest;
}

static void write_row(uint8_t *window, unsigned row, float a, float b, float c, float d)
{
    const float v[4] = { a, b, c, d };
    memcpy(window + row * 16u, v, sizeof v);
}
static void fill_scene(gpu *g)
{
    uint8_t *arena = g->rig.arena.mapped;
    for (unsigned d = 0; d < DRAWS; d++) {
        const float column = (float)(d % GRID_COLUMNS), row = (float)(d / GRID_COLUMNS), id = (float)d / 16.0f;
        uint8_t *vs = arena + vs_window(d), *ps = arena + ps_window(d);
        write_row(vs, 0, 0.125f, 0.5f, 0, 0);
        write_row(vs, 1, column * 0.125f, row * 0.5f, 0, 0);
        write_row(vs, 2, id, 0.5f - id / 2, 0.125f, 0);
        write_row(vs, 3, 0.25f, id, 0.5f, 0);
        write_row(vs, 7, id / 2, 0.5f - id / 2, 0.25f, 0.5f);
        write_row(vs, 511, 0.5f - id / 2, id / 2, id, 0.25f);
        write_row(vs, 512, 2.0f, 2.0f, 0, 0);
        write_row(vs, 513, -1.0f + (float)(d % 3) * 0.03125f, -1.0f, 0, 0);
        write_row(ps, 2, id, 0.25f, 0.5f - id / 2, 0.5f);
        write_row(ps, 5, 0.5f - id / 2, id, 0.125f, 0.25f);
        write_row(ps, 8, 0.125f, 0.0625f * (float)(d % 4), id / 2, 0.5f);
    }
    float *vertices = g->rig.vertices.mapped;
    uint32_t *indices = g->rig.indices.mapped;
    static const float corner[4][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 1 } };
    static const uint32_t quad[INDICES_PER_DRAW] = { 0, 1, 2, 2, 1, 3 };
    for (unsigned d = 0; d < DRAWS; d++) {
        const float shrink = 1.0f - 0.0625f * (float)(d % 5);
        for (unsigned v = 0; v < 4; v++) {
            float *vertex = vertices + (size_t)(vertex_slot(d) + v) * 4;
            vertex[0] = corner[v][0] * shrink; vertex[1] = corner[v][1] * shrink; vertex[2] = (float)(v & 1u); vertex[3] = 1.0f;
        }
        memcpy((uint8_t *)indices + index_offset(d), quad, sizeof quad);
    }
}

static void record_plain_draws(gpu *g, test_mode mode, VkPipeline pipeline)
{
    vkCmdBindPipeline(g->rig.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    for (unsigned d = 0; d < DRAWS; d++) {
        const uint32_t offsets[2] = { (uint32_t)vs_window(d), (uint32_t)shared_ps_window(mode, d) };
        const VkDeviceSize vertex_bytes = (VkDeviceSize)vertex_slot(d) * MDI_RIG_VERTEX_STRIDE;
        vkCmdBindDescriptorSets(g->rig.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->rig.layout1, 0, 1, &g->rig.set0, 2, offsets);
        vkCmdBindVertexBuffers(g->rig.cmd, 0, 1, &g->rig.vertices.buffer, &vertex_bytes);
        vkCmdBindIndexBuffer(g->rig.cmd, g->rig.indices.buffer, index_offset(d), VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(g->rig.cmd, INDICES_PER_DRAW, 1, 0, 0, 0);
    }
}

static void record_multi_draw(gpu *g, test_mode mode, mutation mutate, vertex_binding binding, VkPipeline pipeline)
{
    const unsigned bound_slot = binding == BIND_LOWEST_VERTICES ? lowest_vertex_slot() : vertex_slot(0);
    vk_mdi_draw_rec draws[DRAWS];
    for (unsigned d = 0; d < DRAWS; d++)
        draws[d] = (vk_mdi_draw_rec){ INDICES_PER_DRAW, (uint32_t)((index_offset(d) - index_offset(0)) / 4),
            (int32_t)((int)vertex_slot(d) - (int)bound_slot), (uint32_t)(vs_window(d) / 16),
            (uint32_t)(shared_ps_window(mode, d) / 16) };
    if (mutate == MUTATE_VS_ROW) draws[3].vs_row = draws[4].vs_row;
    if (mutate == MUTATE_PS_ROW) draws[3].ps_row = draws[4].ps_row + 16;
    if (mutate == MUTATE_SWAP_GEOMETRY) {
        const vk_mdi_draw_rec first = draws[0];
        draws[0].index_count = draws[1].index_count; draws[0].first_index = draws[1].first_index; draws[0].vertex_offset = draws[1].vertex_offset;
        draws[1].index_count = first.index_count; draws[1].first_index = first.first_index; draws[1].vertex_offset = first.vertex_offset;
    }
    vk_mdi_write_block((uint8_t *)g->rig.arena.mapped + block_offset(), DRAWS, draws, DRAWS, vk_mdi_first_slot(block_offset()));
    const uint32_t offsets[2] = { (uint32_t)vs_window(0), (uint32_t)shared_ps_window(mode, 0) };
    const VkDeviceSize vertex_bytes = (VkDeviceSize)bound_slot * MDI_RIG_VERTEX_STRIDE;
    vkCmdBindPipeline(g->rig.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(g->rig.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->layout2, 0, 1, &g->rig.set0, 2, offsets);
    vkCmdBindDescriptorSets(g->rig.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->layout2, 1, 1, &g->set1, 0, NULL);
    vkCmdBindVertexBuffers(g->rig.cmd, 0, 1, &g->rig.vertices.buffer, &vertex_bytes);
    vkCmdBindIndexBuffer(g->rig.cmd, g->rig.indices.buffer, index_offset(0), VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexedIndirect(g->rig.cmd, g->rig.arena.buffer, vk_mdi_commands_offset(block_offset(), DRAWS), DRAWS, VK_MDI_COMMAND_BYTES);
}

static void render_plain(gpu *g, test_mode mode, uint8_t *pixels)
{
    mdi_rig_begin_pass(&g->rig);
    record_plain_draws(g, mode, g->plain_pipeline[mode]);
    mdi_rig_end_pass_and_read(&g->rig, pixels);
}

static void render_multi(gpu *g, test_mode mode, mutation mutate, vertex_binding binding, uint8_t *pixels)
{
    mdi_rig_begin_pass(&g->rig);
    record_multi_draw(g, mode, mutate, binding, g->mdi_pipeline[mode]);
    mdi_rig_end_pass_and_read(&g->rig, pixels);
}

static void render_depth_reference(gpu *g, test_mode mode, uint8_t *pixels)
{
    mdi_rig_begin_pass(&g->rig);
    record_plain_draws(g, mode, g->depth[mode].reference_less);
    mdi_rig_end_pass_and_read(&g->rig, pixels);
}

static void render_depth_prepass_then(gpu *g, test_mode mode, int is_multi_draw, mutation mutate, uint8_t *pixels)
{
    mdi_rig_begin_pass(&g->rig);
    record_plain_draws(g, mode, g->depth[mode].prepass);
    if (is_multi_draw) record_multi_draw(g, mode, mutate, BIND_LOWEST_VERTICES, g->depth[mode].mdi_equal);
    else record_plain_draws(g, mode, g->depth[mode].plain_equal);
    mdi_rig_end_pass_and_read(&g->rig, pixels);
}

static void render_depth_multi_alone(gpu *g, test_mode mode, uint8_t *pixels)
{
    mdi_rig_begin_pass(&g->rig);
    record_multi_draw(g, mode, MUTATE_NONE, BIND_LOWEST_VERTICES, g->depth[mode].mdi_less);
    mdi_rig_end_pass_and_read(&g->rig, pixels);
}

static VkShaderModule rewritten_module(mdi_rig *rig, const uint32_t *words, size_t length, int fragment, int carries_slot)
{
    const mdi_spirv_request request = { .is_fragment = fragment, .constants_binding = fragment ? 1 : 0,
                                        .flat_location = SLOT_LOCATION, .carries_slot = carries_slot };
    uint32_t *out = NULL;
    size_t out_length = 0;
    assert(mdi_rewrite_spirv(words, length, &request, &out, &out_length) == MDI_SPIRV_OK);
    VkShaderModule module = mdi_rig_make_module(rig, out, out_length);
    free(out);
    return module;
}

static void make_multi_draw_objects(gpu *g)
{
    const VkDescriptorSetLayoutBinding bindings[2] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL } };
    const VkDescriptorSetLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = bindings };
    MDI_RIG_CHECK(vkCreateDescriptorSetLayout(g->rig.device, &layout_info, NULL, &g->set1_layout));
    const VkDescriptorSetLayout both[2] = { g->rig.set0_layout, g->set1_layout };
    const VkPipelineLayoutCreateInfo pipeline_layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 2, .pSetLayouts = both };
    MDI_RIG_CHECK(vkCreatePipelineLayout(g->rig.device, &pipeline_layout_info, NULL, &g->layout2));
    const VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 };
    const VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &pool_size };
    MDI_RIG_CHECK(vkCreateDescriptorPool(g->rig.device, &pool_info, NULL, &g->pool));
    const VkDescriptorSetAllocateInfo allocate = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g->pool,
                                                   .descriptorSetCount = 1, .pSetLayouts = &g->set1_layout };
    MDI_RIG_CHECK(vkAllocateDescriptorSets(g->rig.device, &allocate, &g->set1));
    const VkDescriptorBufferInfo whole = { g->rig.arena.buffer, 0, MDI_RIG_ARENA_BYTES };
    VkWriteDescriptorSet writes[2];
    for (unsigned binding = 0; binding < 2; binding++)
        writes[binding] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g->set1, .dstBinding = binding,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &whole };
    vkUpdateDescriptorSets(g->rig.device, 2, writes, 0, NULL);

    mdi_rig *rig = &g->rig;
    const size_t vs_length = sizeof k_mdi_test_vs_spv / 4, ps_length = sizeof k_mdi_test_ps_spv / 4, plain_length = sizeof k_mdi_test_ps_plain_spv / 4;
    const VkShaderModule vs = mdi_rig_make_module(rig, k_mdi_test_vs_spv, vs_length), ps = mdi_rig_make_module(rig, k_mdi_test_ps_spv, ps_length),
                         plain = mdi_rig_make_module(rig, k_mdi_test_ps_plain_spv, plain_length);
    const VkShaderModule vs_slot = rewritten_module(rig, k_mdi_test_vs_spv, vs_length, 0, 1),
                         vs_without_slot = rewritten_module(rig, k_mdi_test_vs_spv, vs_length, 0, 0),
                         ps_slot = rewritten_module(rig, k_mdi_test_ps_spv, ps_length, 1, 1);
    g->plain_pipeline[MODE_BOTH] = mdi_rig_make_pipeline(rig, vs, ps, rig->layout1);
    g->mdi_pipeline[MODE_BOTH] = mdi_rig_make_pipeline(rig, vs_slot, ps_slot, g->layout2);
    g->plain_pipeline[MODE_VERTEX_ONLY] = g->plain_pipeline[MODE_BOTH];
    g->mdi_pipeline[MODE_VERTEX_ONLY] = mdi_rig_make_pipeline(rig, vs_without_slot, ps, g->layout2);
    g->plain_pipeline[MODE_NO_PS_CONSTANTS] = mdi_rig_make_pipeline(rig, vs, plain, rig->layout1);
    g->mdi_pipeline[MODE_NO_PS_CONSTANTS] = mdi_rig_make_pipeline(rig, vs_without_slot, plain, g->layout2);

    const size_t depth_length = sizeof k_mdi_test_vs_depth_spv / 4;
    const VkShaderModule depth_vs = mdi_rig_make_module(rig, k_mdi_test_vs_depth_spv, depth_length),
                         depth_vs_slot = rewritten_module(rig, k_mdi_test_vs_depth_spv, depth_length, 0, 1),
                         depth_vs_without_slot = rewritten_module(rig, k_mdi_test_vs_depth_spv, depth_length, 0, 0);
    static const struct { test_mode mode; int carries_slot; } depth_modes[] = { { MODE_BOTH, 1 }, { MODE_VERTEX_ONLY, 0 }, { MODE_NO_PS_CONSTANTS, 0 } };
    for (unsigned i = 0; i < sizeof depth_modes / sizeof *depth_modes; i++) {
        const test_mode mode = depth_modes[i].mode;
        const VkShaderModule fragment = mode == MODE_NO_PS_CONSTANTS ? plain : mode == MODE_BOTH ? ps_slot : ps,
                             plain_fragment = mode == MODE_NO_PS_CONSTANTS ? plain : ps;
        const VkShaderModule variant_vs = depth_modes[i].carries_slot ? depth_vs_slot : depth_vs_without_slot;
        const mdi_rig_pipeline_state less = { 1, 1, VK_COMPARE_OP_LESS, MDI_RIG_ALL_COLOUR_CHANNELS },
                                     depth_only = { 1, 1, VK_COMPARE_OP_LESS, 0 },
                                     equal = { 1, 0, VK_COMPARE_OP_EQUAL, MDI_RIG_ALL_COLOUR_CHANNELS };
        depth_pipelines *pipelines = &g->depth[mode];
        pipelines->reference_less = mdi_rig_make_pipeline_with_state(rig, depth_vs, plain_fragment, rig->layout1, less);
        pipelines->prepass = mdi_rig_make_pipeline_with_state(rig, depth_vs, plain_fragment, rig->layout1, depth_only);
        pipelines->plain_equal = mdi_rig_make_pipeline_with_state(rig, depth_vs, plain_fragment, rig->layout1, equal);
        pipelines->mdi_equal = mdi_rig_make_pipeline_with_state(rig, variant_vs, fragment, g->layout2, equal);
        pipelines->mdi_less = mdi_rig_make_pipeline_with_state(rig, variant_vs, fragment, g->layout2, less);
    }
}

static unsigned cleared_pixels(const uint8_t *pixels)
{
    unsigned count = 0;
    for (unsigned i = 0; i < MDI_RIG_IMAGE_SIZE * MDI_RIG_IMAGE_SIZE; i++)
        count += !pixels[i * 4] && !pixels[i * 4 + 1] && !pixels[i * 4 + 2] && !pixels[i * 4 + 3];
    return count;
}

static int check_depth_scene(gpu *g, test_mode mode, const uint8_t *without_depth)
{    const size_t bytes = MDI_RIG_IMAGE_SIZE * MDI_RIG_IMAGE_SIZE * 4;
    uint8_t *reference = malloc(bytes), *plain_equal = malloc(bytes), *multi_equal = malloc(bytes), *multi_less = malloc(bytes),
            *mutated = malloc(bytes);
    render_depth_reference(g, mode, reference);
    render_depth_prepass_then(g, mode, 0, MUTATE_NONE, plain_equal);
    render_depth_prepass_then(g, mode, 1, MUTATE_NONE, multi_equal);
    render_depth_multi_alone(g, mode, multi_less);
    render_depth_prepass_then(g, mode, 1, MUTATE_VS_ROW, mutated);
    const unsigned colours = mdi_rig_distinct_colours(reference);
    const unsigned plain_equal_differs = mdi_rig_differing_pixels(reference, plain_equal),
                   multi_equal_differs = mdi_rig_differing_pixels(reference, multi_equal),
                   multi_less_differs = mdi_rig_differing_pixels(reference, multi_less);
    const int mutation_changes = memcmp(reference, mutated, bytes) != 0;
    const unsigned occluded_by_depth = mdi_rig_differing_pixels(reference, without_depth);
    const int mutation_is_rejected_by_equal = cleared_pixels(mutated) > cleared_pixels(reference);
    printf("  %-16s depth: plain EQUAL after prepass %u, multi-draw EQUAL after prepass %u, multi-draw LESS alone %u pixels differ; "
           "depth reorders %u pixels; %u colours; mutated table changes the image: %s, EQUAL rejects pixels of it: %s\n", mode_names[mode],
           plain_equal_differs, multi_equal_differs, multi_less_differs, occluded_by_depth, colours, mutation_changes ? "yes" : "NO",
           mutation_is_rejected_by_equal ? "yes" : "NO");
    const int failed = plain_equal_differs || multi_equal_differs || multi_less_differs || colours < DRAWS || !mutation_changes ||
                       !occluded_by_depth || !mutation_is_rejected_by_equal;
    free(reference); free(plain_equal); free(multi_equal); free(multi_less); free(mutated);
    return failed;
}

static int run_device(VkPhysicalDevice physical)
{
    gpu g;
    memset(&g, 0, sizeof g);
    if (!mdi_rig_open(&g.rig, physical)) return 0;
    fill_scene(&g);
    make_multi_draw_objects(&g);
    int failed = 0;
    uint8_t *expected = malloc(MDI_RIG_IMAGE_SIZE * MDI_RIG_IMAGE_SIZE * 4), *actual = malloc(MDI_RIG_IMAGE_SIZE * MDI_RIG_IMAGE_SIZE * 4);
    for (int mode = 0; mode < MODE_COUNT; mode++) {
        render_plain(&g, (test_mode)mode, expected);
        render_multi(&g, (test_mode)mode, MUTATE_NONE, BIND_LOWEST_VERTICES, actual);
        const unsigned colours = mdi_rig_distinct_colours(expected);
        const int same = !memcmp(expected, actual, MDI_RIG_IMAGE_SIZE * MDI_RIG_IMAGE_SIZE * 4);
        printf("  %-16s plain vs multi-draw: %s (%u distinct colours)\n", mode_names[mode], same ? "identical" : "DIFFERENT", colours);
        if (!same || colours < DRAWS) { failed = 1; printf("  %u pixels differ\n", mdi_rig_differing_pixels(expected, actual)); }
        if (mode == MODE_BOTH) {
            render_multi(&g, MODE_BOTH, MUTATE_NONE, BIND_FIRST_DRAW, actual);
            printf("  both             informational, negative vertex offsets (the backend never issues them): %u pixels differ\n",
                   mdi_rig_differing_pixels(expected, actual));
        }
        failed |= check_depth_scene(&g, (test_mode)mode, expected);
        if (mode == MODE_NO_PS_CONSTANTS) continue;
        for (int m = MUTATE_VS_ROW; m <= MUTATE_SWAP_GEOMETRY; m++) {
            if (m == MUTATE_PS_ROW && mode == MODE_VERTEX_ONLY) continue;
            render_multi(&g, (test_mode)mode, (mutation)m, BIND_LOWEST_VERTICES, actual);
            const int differs = memcmp(expected, actual, MDI_RIG_IMAGE_SIZE * MDI_RIG_IMAGE_SIZE * 4) != 0;
            printf("  %-16s mutation %d changes the image: %s\n", mode_names[mode], m, differs ? "yes" : "NO");
            if (!differs) failed = 1;
        }
    }
    free(expected); free(actual);
    vkDeviceWaitIdle(g.rig.device);
    vkDestroyDevice(g.rig.device, NULL);
    return failed;
}

int main(int argc, char **argv)
{
    VkInstance instance = mdi_rig_instance();
    unsigned count = 0;
    VkPhysicalDeviceProperties properties;
    mdi_rig_enumerate(0, instance, &properties, &count);
    int failed = 0;
    unsigned tested = 0;
    for (unsigned i = 0; i < count; i++) {
        VkPhysicalDevice physical = mdi_rig_enumerate(i, instance, &properties, &count);
        if (argc > 1 && !strstr(properties.deviceName, argv[1])) continue;
        printf("device %u: %s\n", i, properties.deviceName);
        VkPhysicalDeviceFeatures features;
        vkGetPhysicalDeviceFeatures(physical, &features);
        if (!features.multiDrawIndirect || !features.drawIndirectFirstInstance) { printf("  skipped: lacks multiDrawIndirect or drawIndirectFirstInstance\n"); continue; }
        failed |= run_device(physical);
        tested++;
    }
    printf(failed ? "MDI_GPU_FAIL\n" : tested ? "MDI_GPU_OK (%u devices)\n" : "MDI_GPU_NO_DEVICE\n", tested);
    return failed ? 1 : tested ? 0 : NO_DEVICE_EXIT;
}
