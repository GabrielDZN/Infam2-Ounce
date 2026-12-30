/* test_bones_shader_vk.c -- the pooled bone palette of the Edge slots shader (engine/libs/video/edge_slots_spv.h) run on a Vulkan device.
 *
 *   test_bones_shader_vk [seed] [case-sets]        (defaults 1 / 6; exit 0 = no difference, 2 = no suitable device or a Vulkan failure)
 *
 * Every case builds two items over the same inputs in one ring: item A carries its palette as the CPU stores it today (the model
 * palette of edge223_bones_gpu.h, itself tested against the real bone transform 0x5490), item B the pool descriptor over the guest
 * matrix runs. Both are skinned by the shader and the position rows must be identical, bit for bit:
 *   skin       four weighted influences per vertex, random indices, random positions
 *   single     one influence per vertex
 *   probe      zero positions: the skinned position is the translation column of the palette matrix, so the shader's subtraction is
 *              compared with the model's, matrix by matrix, including zeros, denormals and operands that cancel
 *   clamp      indices past the pooled runs (padding vertexes) read the last matrix, as item A's index of the last matrix does
 * Only devices that report round-toward-zero and flush-to-zero for 32-bit floats take part, as the shader requires them. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>
#include <vulkan/vulkan.h>

#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_edge_bones.h"

#define NOINL __attribute__((noinline))
#include "edge223_bones.h"

int g_spu_edge_get_image;
void spu_edge_bones_stats_add(const uint64_t delta[EDGE_BONES_STAT_COUNT]) { (void)delta; }
void spu_edge_bones_set_mode(int mode) { (void)mode; }
void spu_edge_bones_abandon(uint32_t generation) { (void)generation; }
int spu_edge_bones_link_pieces(const spu_edge_bones_piece* pieces, unsigned count, spu_edge_bones_link* link, spu_edge_bones_outcome* outcome)
{
    (void)pieces; (void)count; memset(link, 0, sizeof *link); memset(outcome, 0, sizeof *outcome); return 0;
}
#include "edge223_bones_gpu.h"

#include "edge_slots_spv.h"

enum {
    RING_BYTES = 2u << 20,
    JOB_WORDS = 8, HEADER_WORDS = 32, GROUP_LANES = 64,
    ARENA_ROW_BYTES = 16, FLOAT_ONE = 0x3F800000u,
    SLOT_THREE_FLOATS_FROM_WORD_ZERO = (3u << 4) | 0u,
    FORMAT_SKINNED_POSITION = 2,
    MAX_JOBS = 64, MAX_VERTICES = 256,
    LUT_WORDS = 3072,
    RUN_GAP_WORDS = 64,
    POSITION_RANGE = 20000u, POSITION_DIVISOR = 97,
    DEFAULT_CASE_SETS = 6,
    NO_DEVICE_EXIT = 2
};

static uint64_t s_rng = 0x2545F4914F6CDD1Dull;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (uint32_t)(s_rng >> 16); }
static long s_failures;
#define EXPECT(condition, ...) do { if (!(condition)) { if (s_failures++ < 24) { fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } } while (0)
#define VK_CHECK(call) do { const VkResult result_ = (call); if (result_ != VK_SUCCESS) { fprintf(stderr, "%s:%d: %s returned %d\n", __FILE__, __LINE__, #call, (int)result_); exit(NO_DEVICE_EXIT); } } while (0)

static void put_be32(uint8_t* at, uint32_t word) { edge_bones_store_be32(at, word); }

static uint32_t translation_word(uint32_t rest)
{
    const uint32_t sign = (rnd() & 1u) << 31;
    switch (rnd() % 8) {
    case 0: return sign;
    case 1: return sign | (rnd() & 0x7FFFFFu);
    case 2: return rest;
    case 3: return (rest & 0x7F800000u) ? rest ^ (rnd() & 7u) : rest;
    case 4: return rest ^ 0x80000000u;
    case 5: return sign | ((1u + rnd() % EDGE_BONES_MAX_EXPONENT) << 23) | (rnd() & 0x7FFFFFu);
    default: return sign | (((rest >> 23 & 0xFFu) - 2u + rnd() % 5u) << 23 & 0x7F800000u) | (rnd() & 0x7FFFFFu);
    }
}

static uint32_t clamp_exponent(uint32_t word)
{
    return ((word >> 23) & 0xFFu) > EDGE_BONES_MAX_EXPONENT ? (word & ~0x7F800000u) | ((uint32_t)EDGE_BONES_MAX_EXPONENT << 23) : word;
}

static uint32_t rest_word(void)
{
    const uint32_t sign = (rnd() & 1u) << 31;
    switch (rnd() % 4) {
    case 0: return sign;
    case 1: return sign | (rnd() & 0x7FFFFFu);
    default: return sign | ((1u + rnd() % EDGE_BONES_MAX_EXPONENT) << 23) | (rnd() & 0x7FFFFFu);
    }
}

static void fill_run(uint8_t* run, uint32_t matrices, const uint32_t rest[3])
{
    for (uint32_t m = 0; m < matrices; m++)
        for (unsigned word = 0; word < EDGE_BONES_MATRIX_BYTES / 4; word++) {
            const unsigned row = word / EDGE_BONES_ROW_WORDS;
            const int is_translation = word % EDGE_BONES_ROW_WORDS == EDGE_BONES_TRANSLATION_WORD;
            put_be32(run + (size_t)EDGE_BONES_MATRIX_BYTES * m + 4u * word,
                     is_translation ? clamp_exponent(translation_word(rest[row])) : (rnd() & 0x80000000u) | (0x3E000000u + (rnd() & 0x01FFFFFFu)));
        }
}

typedef struct { VkBuffer buffer; VkDeviceMemory memory; void* mapped; VkDeviceSize bytes; } mapped_buffer;

typedef struct {
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue queue;
    uint32_t family, memory_type;
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout pipeline_layout;
    VkPipeline pipeline;
    VkCommandPool pool;
} context;

static mapped_buffer make_buffer(const context* c, VkDeviceSize bytes)
{
    mapped_buffer b = { .bytes = bytes };
    const VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bytes, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                      .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VK_CHECK(vkCreateBuffer(c->device, &info, NULL, &b.buffer));
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(c->device, b.buffer, &requirements);
    VkPhysicalDeviceMemoryProperties properties;
    vkGetPhysicalDeviceMemoryProperties(c->physical, &properties);
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < properties.memoryTypeCount && type == UINT32_MAX; i++)
        if ((requirements.memoryTypeBits >> i & 1u) && (properties.memoryTypes[i].propertyFlags & wanted) == wanted) type = i;
    if (type == UINT32_MAX) { fprintf(stderr, "no host visible coherent memory\n"); exit(NO_DEVICE_EXIT); }
    const VkMemoryAllocateInfo allocation = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = requirements.size, .memoryTypeIndex = type };
    VK_CHECK(vkAllocateMemory(c->device, &allocation, NULL, &b.memory));
    VK_CHECK(vkBindBufferMemory(c->device, b.buffer, b.memory, 0));
    VK_CHECK(vkMapMemory(c->device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped));
    memset(b.mapped, 0, bytes);
    return b;
}

static void destroy_buffer(const context* c, mapped_buffer* b)
{
    vkUnmapMemory(c->device, b->memory);
    vkDestroyBuffer(c->device, b->buffer, NULL);
    vkFreeMemory(c->device, b->memory, NULL);
}

typedef struct {
    uint8_t* ring;
    uint32_t ring_words_used;
    uint32_t jobs[MAX_JOBS * JOB_WORDS];
    uint32_t job_count;
    uint32_t arena_bytes;
    uint32_t vertices[MAX_JOBS];
} scene;

static uint32_t take_words(scene* s, uint32_t words) { const uint32_t at = s->ring_words_used; s->ring_words_used += words; return at; }

typedef enum { CASE_SKIN, CASE_SINGLE, CASE_PROBE, CASE_CLAMP } case_kind;

typedef struct { uint32_t item_a_job, item_b_job, vertices; case_kind kind; uint32_t count; uint32_t expected_translation[MAX_VERTICES][3]; } case_record;

static uint32_t add_item(scene* s, uint32_t multi, uint32_t vertices, uint32_t palette_word, uint32_t bone_byte, uint32_t position_word, uint32_t magic)
{
    const uint32_t header = take_words(s, HEADER_WORDS);
    uint32_t* h = (uint32_t*)(void*)(s->ring + 4ull * header);
    h[0] = FORMAT_SKINNED_POSITION; h[1] = multi; h[2] = vertices; h[3] = 0; h[4] = vertices; h[5] = vertices;
    h[6] = palette_word; h[7] = bone_byte; h[8] = position_word; h[EDGE_BONES_HEADER_WORD] = magic;
    const uint32_t job = s->job_count++;
    uint32_t* j = &s->jobs[JOB_WORDS * job];
    j[0] = header; j[1] = 0; j[2] = vertices; j[3] = s->arena_bytes; j[4] = ARENA_ROW_BYTES; j[5] = SLOT_THREE_FLOATS_FROM_WORD_ZERO;
    s->vertices[job] = vertices;
    s->arena_bytes += vertices * ARENA_ROW_BYTES;
    return job;
}

static void build_case(scene* s, case_record* record, case_kind kind, uint32_t vertices, uint32_t first_matrices, uint32_t second_matrices)
{
    const uint32_t count = first_matrices + second_matrices;
    const uint32_t rest[3] = { rest_word(), rest_word(), rest_word() };
    const uint32_t first_run = take_words(s, first_matrices * EDGE_BONES_MATRIX_BYTES / 4u);
    take_words(s, RUN_GAP_WORDS);
    const uint32_t second_run = take_words(s, second_matrices * EDGE_BONES_MATRIX_BYTES / 4u);
    fill_run(s->ring + 4ull * first_run, first_matrices, rest);
    fill_run(s->ring + 4ull * second_run, second_matrices, rest);

    const uint32_t descriptor_word = take_words(s, EDGE_BONES_DESCRIPTOR_WORDS);
    const uint32_t descriptor[EDGE_BONES_DESCRIPTOR_WORDS] = { EDGE_BONES_DESCRIPTOR_MAGIC, first_matrices, first_run, second_matrices, second_run,
                                                               rest[0], rest[1], rest[2] };
    memcpy(s->ring + 4ull * descriptor_word, descriptor, sizeof descriptor);
    const uint32_t palette_word = take_words(s, count * EDGE_BONES_MATRIX_BYTES / 4u);
    edge_bones_expand_palette(s->ring + 4ull * palette_word, s->ring, descriptor);

    const int multi = kind == CASE_SKIN;
    const uint32_t bone_words = (multi ? 8u : 1u) * vertices / 4u + 1u;
    const uint32_t pooled_bones = take_words(s, bone_words), stored_bones = kind == CASE_CLAMP ? take_words(s, bone_words) : pooled_bones;
    const uint32_t positions = take_words(s, 4u * vertices);
    uint8_t* const pooled = s->ring + 4ull * pooled_bones;
    uint8_t* const stored = s->ring + 4ull * stored_bones;
    for (uint32_t v = 0; v < vertices; v++) {
        if (multi) {
            for (unsigned influence = 0; influence < 4; influence++) {
                const uint32_t weight = influence == 0 ? 1u + rnd() % 255u : (rnd() & 1u ? rnd() % 256u : 0u);
                pooled[8u * v + 2u * influence] = (uint8_t)weight;
                pooled[8u * v + 2u * influence + 1u] = (uint8_t)(rnd() % count);
            }
        } else if (kind == CASE_PROBE) {
            pooled[v] = (uint8_t)(v % count);
        } else if (kind == CASE_CLAMP && (v & 1u)) {
            pooled[v] = (uint8_t)(EDGE_BONES_MAX_MATRICES - 1u);
            stored[v] = (uint8_t)(count - 1u);
        } else {
            pooled[v] = stored[v] = (uint8_t)(rnd() % count);
        }
        for (unsigned axis = 0; axis < 4; axis++) {
            const float value = kind == CASE_PROBE ? 0.0f : (float)((int)(rnd() % POSITION_RANGE) - (int)(POSITION_RANGE / 2u)) / POSITION_DIVISOR;
            uint32_t bits;
            memcpy(&bits, &value, sizeof bits);
            put_be32(s->ring + 4ull * (positions + 4u * v + axis), axis == 3 ? FLOAT_ONE : bits);
        }
    }
    if (multi) memcpy(stored, pooled, 8u * vertices);
    record->kind = kind;
    record->vertices = vertices;
    record->count = count;
    record->item_a_job = add_item(s, multi, vertices, palette_word, 4u * stored_bones, positions, 0u);
    record->item_b_job = add_item(s, multi, vertices, descriptor_word, 4u * pooled_bones, positions, EDGE_BONES_DESCRIPTOR_MAGIC);
    if (kind != CASE_PROBE) return;
    for (uint32_t v = 0; v < vertices; v++) {
        const uint8_t* matrix = s->ring + 4ull * palette_word + (size_t)EDGE_BONES_MATRIX_BYTES * (v % count);
        for (unsigned row = 0; row < 3; row++)
            record->expected_translation[v][row] = edge_bones_be32(matrix + 4u * (EDGE_BONES_ROW_WORDS * row + EDGE_BONES_TRANSLATION_WORD));
    }
}

static void check_case(const case_record* r, const scene* s, const uint32_t* arena, uint32_t case_number)
{
    const uint32_t* a = arena + s->jobs[JOB_WORDS * r->item_a_job + 3] / 4u;
    const uint32_t* b = arena + s->jobs[JOB_WORDS * r->item_b_job + 3] / 4u;
    uint32_t nonzero = 0;
    for (uint32_t v = 0; v < r->vertices; v++) {
        for (unsigned word = 0; word < 3; word++) {
            const uint32_t from_palette = a[4u * v + word], from_pool = b[4u * v + word];
            EXPECT(from_palette == from_pool, "case %u kind %d vertex %u word %u: the stored palette gives %08X, the pool %08X",
                   case_number, (int)r->kind, v, word, from_palette, from_pool);
            if (r->kind == CASE_PROBE)
                EXPECT(from_pool == r->expected_translation[v][word], "case %u probe vertex %u row %u: the model's translation %08X, the pool %08X",
                       case_number, v, word, r->expected_translation[v][word], from_pool);
            nonzero += from_pool != 0;
        }
        EXPECT(a[4u * v + 3] == FLOAT_ONE && b[4u * v + 3] == FLOAT_ONE, "case %u vertex %u: the fourth word is not 1.0", case_number, v);
    }
    EXPECT(nonzero >= r->vertices / 2u, "case %u: the outputs are almost all zero (%u words), the case proves nothing", case_number, nonzero);
}

static int create_context(context* c, VkInstance instance, VkPhysicalDevice physical)
{
    VkPhysicalDeviceVulkan12Properties p12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
    VkPhysicalDeviceProperties2 properties = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12 };
    vkGetPhysicalDeviceProperties2(physical, &properties);
    printf("device %s (%s): RTZ fp32 %d, flush-to-zero fp32 %d\n", properties.properties.deviceName, p12.driverName, (int)p12.shaderRoundingModeRTZFloat32,
           (int)p12.shaderDenormFlushToZeroFloat32);
    if (!p12.shaderRoundingModeRTZFloat32 || !p12.shaderDenormFlushToZeroFloat32) { printf("  skipped: the shader needs both\n"); return 0; }
    uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, NULL);
    VkQueueFamilyProperties family_properties[16];
    if (families > 16) families = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, family_properties);
    c->family = UINT32_MAX;
    for (uint32_t i = 0; i < families && c->family == UINT32_MAX; i++) if (family_properties[i].queueFlags & VK_QUEUE_COMPUTE_BIT) c->family = i;
    if (c->family == UINT32_MAX) return 0;
    c->physical = physical;
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = c->family, .queueCount = 1, .pQueuePriorities = &priority };
    const VkDeviceCreateInfo device = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue };
    VK_CHECK(vkCreateDevice(physical, &device, NULL, &c->device));
    vkGetDeviceQueue(c->device, c->family, 0, &c->queue);
    VkDescriptorSetLayoutBinding bindings[5];
    for (uint32_t i = 0; i < 5; i++)
        bindings[i] = (VkDescriptorSetLayoutBinding){ .binding = i, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
    const VkDescriptorSetLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 5, .pBindings = bindings };
    VK_CHECK(vkCreateDescriptorSetLayout(c->device, &layout, NULL, &c->set_layout));
    const VkPushConstantRange push = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = 8 };
    const VkPipelineLayoutCreateInfo pipeline_layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &c->set_layout,
                                                         .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
    VK_CHECK(vkCreatePipelineLayout(c->device, &pipeline_layout, NULL, &c->pipeline_layout));
    const VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof k_edge_slots_spv, .pCode = k_edge_slots_spv };
    VkShaderModule module;
    VK_CHECK(vkCreateShaderModule(c->device, &module_info, NULL, &module));
    const VkComputePipelineCreateInfo pipeline = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = c->pipeline_layout,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main" } };
    VK_CHECK(vkCreateComputePipelines(c->device, VK_NULL_HANDLE, 1, &pipeline, NULL, &c->pipeline));
    vkDestroyShaderModule(c->device, module, NULL);
    const VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = c->family };
    VK_CHECK(vkCreateCommandPool(c->device, &pool, NULL, &c->pool));
    return 1;
}

static void destroy_context(context* c)
{
    vkDestroyCommandPool(c->device, c->pool, NULL);
    vkDestroyPipeline(c->device, c->pipeline, NULL);
    vkDestroyPipelineLayout(c->device, c->pipeline_layout, NULL);
    vkDestroyDescriptorSetLayout(c->device, c->set_layout, NULL);
    vkDestroyDevice(c->device, NULL);
}

static void run_scene(const context* c, scene* s, uint32_t* arena_out, uint32_t arena_words)
{
    mapped_buffer ring = make_buffer(c, RING_BYTES), jobs = make_buffer(c, sizeof s->jobs), groups = make_buffer(c, 4u * MAX_JOBS * 2u * MAX_VERTICES),
                  arena = make_buffer(c, 4ull * arena_words), lut = make_buffer(c, 4u * LUT_WORDS);
    memcpy(ring.mapped, s->ring, RING_BYTES);
    memcpy(jobs.mapped, s->jobs, sizeof s->jobs);
    uint32_t* group = groups.mapped;
    uint32_t group_count = 0;
    for (uint32_t job = 0; job < s->job_count; job++)
        for (uint32_t first = 0; first < s->vertices[job]; first += GROUP_LANES) { group[2u * group_count] = job; group[2u * group_count + 1u] = first; group_count++; }

    const VkDescriptorPoolSize size = { .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 5 };
    const VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &size };
    VkDescriptorPool pool;
    VK_CHECK(vkCreateDescriptorPool(c->device, &pool_info, NULL, &pool));
    const VkDescriptorSetAllocateInfo set_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = pool, .descriptorSetCount = 1, .pSetLayouts = &c->set_layout };
    VkDescriptorSet set;
    VK_CHECK(vkAllocateDescriptorSets(c->device, &set_info, &set));
    mapped_buffer* const all[5] = { &ring, &jobs, &groups, &arena, &lut };
    VkDescriptorBufferInfo infos[5];
    VkWriteDescriptorSet writes[5];
    for (uint32_t i = 0; i < 5; i++) {
        infos[i] = (VkDescriptorBufferInfo){ .buffer = all[i]->buffer, .offset = 0, .range = VK_WHOLE_SIZE };
        writes[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = i, .descriptorCount = 1,
                                           .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &infos[i] };
    }
    vkUpdateDescriptorSets(c->device, 5, writes, 0, NULL);

    const VkCommandBufferAllocateInfo command_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = c->pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer command;
    VK_CHECK(vkAllocateCommandBuffers(c->device, &command_info, &command));
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VK_CHECK(vkBeginCommandBuffer(command, &begin));
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, c->pipeline);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, c->pipeline_layout, 0, 1, &set, 0, NULL);
    const uint32_t constants[2] = { 0, group_count };
    vkCmdPushConstants(command, c->pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof constants, constants);
    vkCmdDispatch(command, group_count, 1, 1);
    VK_CHECK(vkEndCommandBuffer(command));
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &command };
    VK_CHECK(vkQueueSubmit(c->queue, 1, &submit, VK_NULL_HANDLE));
    VK_CHECK(vkQueueWaitIdle(c->queue));
    memcpy(arena_out, arena.mapped, 4ull * arena_words);

    vkDestroyDescriptorPool(c->device, pool, NULL);
    for (uint32_t i = 0; i < 5; i++) destroy_buffer(c, all[i]);
}

static void run_device(const context* c, uint32_t case_sets)
{
    static const struct { case_kind kind; uint32_t vertices, first, second; } shapes[] = {
        { CASE_SKIN, 192, 20, 17 }, { CASE_SKIN, 256, 128, 128 }, { CASE_SKIN, 64, 1, 0 }, { CASE_SKIN, 130, 93, 0 },
        { CASE_SINGLE, 200, 49, 0 }, { CASE_SINGLE, 256, 37, 100 },
        { CASE_PROBE, 96, 96, 0 }, { CASE_PROBE, 120, 70, 50 }, { CASE_PROBE, 33, 33, 0 },
        { CASE_CLAMP, 128, 15, 9 }, { CASE_CLAMP, 70, 70, 0 }
    };
    const uint32_t shape_count = sizeof shapes / sizeof shapes[0];
    uint32_t cases_checked = 0;
    for (uint32_t set_number = 0; set_number < case_sets; set_number++) {
        scene* s = calloc(1, sizeof *s);
        s->ring = calloc(1, RING_BYTES);
        case_record records[MAX_JOBS];
        for (uint32_t i = 0; i < shape_count; i++)
            build_case(s, &records[i], shapes[i].kind, shapes[i].vertices, shapes[i].first, shapes[i].second);
        if (4ull * s->ring_words_used > RING_BYTES) { fprintf(stderr, "the scene does not fit the ring\n"); exit(1); }
        const uint32_t arena_words = s->arena_bytes / 4u;
        uint32_t* arena = calloc(arena_words, 4);
        run_scene(c, s, arena, arena_words);
        for (uint32_t i = 0; i < shape_count; i++) { check_case(&records[i], s, arena, cases_checked); cases_checked++; }
        free(arena);
        free(s->ring);
        free(s);
    }
    printf("  %u cases (%u shapes x %u sets): %ld failures\n", cases_checked, shape_count, case_sets, s_failures);
}

int main(int argc, char** argv)
{
    if (argc > 1) s_rng ^= (uint64_t)strtoull(argv[1], NULL, 0) * 0x9E3779B97F4A7C15ull;
    if (!s_rng) s_rng = 1;
    const uint32_t case_sets = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : DEFAULT_CASE_SETS;
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_2 };
    const VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance instance;
    VK_CHECK(vkCreateInstance(&instance_info, NULL, &instance));
    uint32_t count = 0;
    VK_CHECK(vkEnumeratePhysicalDevices(instance, &count, NULL));
    VkPhysicalDevice devices[16];
    if (count > 16) count = 16;
    VK_CHECK(vkEnumeratePhysicalDevices(instance, &count, devices));
    unsigned tested = 0;
    for (uint32_t i = 0; i < count; i++) {
        context c = { 0 };
        if (!create_context(&c, instance, devices[i])) continue;
        run_device(&c, case_sets);
        destroy_context(&c);
        tested++;
    }
    vkDestroyInstance(instance, NULL);
    if (!tested) { fprintf(stderr, "no Vulkan device with round-toward-zero and flush-to-zero fp32\n"); return NO_DEVICE_EXIT; }
    if (s_failures) { printf("FAILED: %ld differences\n", s_failures); return 1; }
    printf("PASS: %u device(s), no difference\n", tested);
    return 0;
}
