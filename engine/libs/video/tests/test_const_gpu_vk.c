/* (247g) Runs the production SPIR-V (const_replay_spv.h) on every host Vulkan device and compares the windows it writes (rows and
 * tails) with the 246g copy path, through the scenario runner of const_gpu_model.h; also runs its fill mode and its buffer-length
 * bound (a descriptor range shorter than the records' extents), and a list whose records name more than it holds (the shader's reads
 * are bounded by the counts in its push constants, so the result must be the CPU replay's). Exit status 77 = no Vulkan device (the
 * caller reports a skip). */
#include "const_gpu_model.h"
#include "../const_replay_spv.h"
#include <vulkan/vulkan.h>

enum { EXIT_NO_DEVICE = 77, MAX_DEVICES = 8, REPEATS_PER_REPLAY = 2 };

typedef struct {
    VkBuffer buffer; VkDeviceMemory memory; void* mapped; VkDeviceSize size;
} host_buffer;

typedef struct {
    VkDevice device; VkQueue queue; VkCommandPool pool; VkCommandBuffer cmd; VkFence fence;
    VkShaderModule module; VkDescriptorSetLayout set_layout; VkPipelineLayout layout; VkPipeline pipeline;
    VkDescriptorPool descriptor_pool; VkDescriptorSet set;
    host_buffer meta, arena;
    VkPhysicalDeviceMemoryProperties memory_properties;
    unsigned long long dispatches;
} vk_env;

#define VK_OK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) { fprintf(stderr, "%s:%d %s = %d\n", __FILE__, __LINE__, #call, (int)r_); exit(2); } } while (0)

static void make_host_buffer(vk_env* e, host_buffer* b, VkDeviceSize size)
{
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    VK_OK(vkCreateBuffer(e->device, &bi, NULL, &b->buffer));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(e->device, b->buffer, &req);
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < e->memory_properties.memoryTypeCount; i++)
        if ((req.memoryTypeBits & (1u << i)) && (e->memory_properties.memoryTypes[i].propertyFlags & want) == want) { type = i; break; }
    if (type == UINT32_MAX) { fprintf(stderr, "no host coherent memory type\n"); exit(2); }
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, type };
    VK_OK(vkAllocateMemory(e->device, &ai, NULL, &b->memory));
    VK_OK(vkBindBufferMemory(e->device, b->buffer, b->memory, 0));
    VK_OK(vkMapMemory(e->device, b->memory, 0, VK_WHOLE_SIZE, 0, &b->mapped));
    b->size = size;
}

static int open_device(vk_env* e, VkPhysicalDevice phys)
{
    VkQueueFamilyProperties families[16];
    uint32_t nfamilies = 16, family = UINT32_MAX;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &nfamilies, families);
    for (uint32_t i = 0; i < nfamilies; i++) if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { family = i; break; }
    if (family == UINT32_MAX) return 0;
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(phys, &props);
    if (props.limits.maxComputeWorkGroupSize[0] < RCG_WORKGROUP_THREADS || props.limits.maxComputeSharedMemorySize < RCG_SHARED_BYTES ||
        props.limits.maxPushConstantsSize < RCG_PUSH_WORDS * 4) return 0;
    vkGetPhysicalDeviceMemoryProperties(phys, &e->memory_properties);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, family, 1, &priority };
    VkDeviceCreateInfo di = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qi, 0, NULL, 0, NULL, NULL };
    VK_OK(vkCreateDevice(phys, &di, NULL, &e->device));
    vkGetDeviceQueue(e->device, family, 0, &e->queue);
    VkCommandPoolCreateInfo pi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family };
    VK_OK(vkCreateCommandPool(e->device, &pi, NULL, &e->pool));
    VkCommandBufferAllocateInfo ci = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, e->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VK_OK(vkAllocateCommandBuffers(e->device, &ci, &e->cmd));
    VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0 };
    VK_OK(vkCreateFence(e->device, &fi, NULL, &e->fence));

    VkShaderModuleCreateInfo si = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof k_const_replay_spv, k_const_replay_spv };
    VK_OK(vkCreateShaderModule(e->device, &si, NULL, &e->module));
    VkDescriptorSetLayoutBinding bindings[2] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    VkDescriptorSetLayoutCreateInfo li = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2, bindings };
    VK_OK(vkCreateDescriptorSetLayout(e->device, &li, NULL, &e->set_layout));
    VkPushConstantRange range = { VK_SHADER_STAGE_COMPUTE_BIT, 0, RCG_PUSH_WORDS * 4 };
    VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &e->set_layout, 1, &range };
    VK_OK(vkCreatePipelineLayout(e->device, &pli, NULL, &e->layout));
    VkComputePipelineCreateInfo pci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, e->module, "main", NULL },
        e->layout, VK_NULL_HANDLE, 0 };
    VK_OK(vkCreateComputePipelines(e->device, VK_NULL_HANDLE, 1, &pci, NULL, &e->pipeline));

    rcg_layout production;
    assert(rcg_layout_make(&production, 32768, 131072, 262144));
    make_host_buffer(e, &e->meta, (VkDeviceSize)production.total_words * 4);
    make_host_buffer(e, &e->arena, ARENA_BYTES);
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 };
    VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 1, &ps };
    VK_OK(vkCreateDescriptorPool(e->device, &dpi, NULL, &e->descriptor_pool));
    VkDescriptorSetAllocateInfo dai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, e->descriptor_pool, 1, &e->set_layout };
    VK_OK(vkAllocateDescriptorSets(e->device, &dai, &e->set));
    VkDescriptorBufferInfo infos[2] = { { e->meta.buffer, 0, VK_WHOLE_SIZE }, { e->arena.buffer, 0, VK_WHOLE_SIZE } };
    VkWriteDescriptorSet writes[2] = {
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, e->set, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &infos[0], NULL },
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, e->set, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &infos[1], NULL },
    };
    vkUpdateDescriptorSets(e->device, 2, writes, 0, NULL);
    return 1;
}

static void close_device(vk_env* e)
{
    vkDeviceWaitIdle(e->device);
    vkDestroyDescriptorPool(e->device, e->descriptor_pool, NULL);
    vkDestroyBuffer(e->device, e->meta.buffer, NULL); vkFreeMemory(e->device, e->meta.memory, NULL);
    vkDestroyBuffer(e->device, e->arena.buffer, NULL); vkFreeMemory(e->device, e->arena.memory, NULL);
    vkDestroyPipeline(e->device, e->pipeline, NULL); vkDestroyPipelineLayout(e->device, e->layout, NULL);
    vkDestroyDescriptorSetLayout(e->device, e->set_layout, NULL); vkDestroyShaderModule(e->device, e->module, NULL);
    vkDestroyFence(e->device, e->fence, NULL); vkDestroyCommandPool(e->device, e->pool, NULL);
    vkDestroyDevice(e->device, NULL);
}

static void dispatch_and_wait(vk_env* e, const u32 push[RCG_PUSH_WORDS], u32 groups)
{
    VK_OK(vkResetCommandBuffer(e->cmd, 0));
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    VK_OK(vkBeginCommandBuffer(e->cmd, &bi));
    vkCmdBindPipeline(e->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, e->pipeline);
    vkCmdBindDescriptorSets(e->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, e->layout, 0, 1, &e->set, 0, NULL);
    vkCmdPushConstants(e->cmd, e->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, RCG_PUSH_WORDS * 4, push);
    vkCmdDispatch(e->cmd, groups, 1, 1);
    VK_OK(vkEndCommandBuffer(e->cmd));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &e->cmd, 0, NULL };
    VK_OK(vkQueueSubmit(e->queue, 1, &si, e->fence));
    VK_OK(vkWaitForFences(e->device, 1, &e->fence, VK_TRUE, UINT64_MAX));
    VK_OK(vkResetFences(e->device, 1, &e->fence));
    e->dispatches++;
}

static void bind_window_range(vk_env* e, VkDeviceSize range)
{
    VkDescriptorBufferInfo info = { e->arena.buffer, 0, range };
    VkWriteDescriptorSet write = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, e->set, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &info, NULL };
    vkUpdateDescriptorSets(e->device, 1, &write, 0, NULL);
}

static void backend_spirv(void* context, const rcg_list* list, const rcg_layout* layout, const u32* meta, u8* arena, u32 arena_bytes)
{
    vk_env* e = (vk_env*)context;
    if (!list->record_count) return;
    u32 push[RCG_PUSH_WORDS];
    rcg_push_constants(push, list, layout);
    memcpy(e->meta.mapped, meta, (size_t)layout->total_words * 4);
    u8* original = (u8*)malloc(arena_bytes);
    memcpy(original, arena, arena_bytes);
    for (int repeat = 0; repeat < REPEATS_PER_REPLAY; repeat++) {
        memcpy(e->arena.mapped, original, arena_bytes);
        dispatch_and_wait(e, push, rcg_chunk_count(list));
        if (repeat == 0) memcpy(arena, e->arena.mapped, arena_bytes);
        else if (memcmp(arena, e->arena.mapped, arena_bytes)) { fprintf(stderr, "FAIL: two dispatches of one list differ\n"); exit(1); }
    }
    free(original);
}

static int test_bound_and_fill(vk_env* e)
{
    enum { WINDOW_BASE = 4096, ROWS_IN_BUFFER = 8, BOUND_BYTES = WINDOW_BASE + ROWS_IN_BUFFER * RCG_ROW_BYTES, WINDOW_ROWS = 32, GUARD_FILL = 0xC3,
           FILL_WORDS = 3000, FILL_GROUPS = 7 };
    int failures = 0;
    rcg_layout layout;
    assert(rcg_layout_make(&layout, 8, 16, 256));
    u32* meta = (u32*)calloc(layout.total_words, sizeof(u32));
    rcg_list list;
    rcg_list_attach(&list, meta, &layout);
    rcg_mirror mirror;
    memset(&mirror, 0, sizeof mirror);
    u8 rows[RCG_ROWS * RCG_ROW_BYTES], tail[16];
    for (u32 i = 0; i < sizeof rows; i++) rows[i] = (u8)(i * 13u + 5u);
    for (u32 i = 0; i < sizeof tail; i++) tail[i] = (u8)(0xE0 + i);
    rcg_window w = { rows, 0, WINDOW_ROWS, NULL, tail, WINDOW_ROWS * RCG_ROW_BYTES, sizeof tail, WINDOW_BASE, ARENA_BYTES };
    u32 logged;
    assert(rcg_record_window(&mirror, &list, &w, &logged) == RCG_RECORDED);
    memcpy(e->meta.mapped, meta, (size_t)layout.total_words * 4);

    u8* expected = (u8*)malloc(ARENA_BYTES);
    memset(e->arena.mapped, GUARD_FILL, ARENA_BYTES);
    memset(expected, GUARD_FILL, ARENA_BYTES);
    model_replay(&list, expected, BOUND_BYTES);
    u32 push[RCG_PUSH_WORDS];
    rcg_push_constants(push, &list, &layout);
    bind_window_range(e, BOUND_BYTES);
    dispatch_and_wait(e, push, rcg_chunk_count(&list));
    if (memcmp(e->arena.mapped, expected, ARENA_BYTES)) {
        fprintf(stderr, "FAIL: a descriptor range of %u B did not bound the replay's writes\n", (unsigned)BOUND_BYTES);
        failures++;
    }

    memset(e->arena.mapped, GUARD_FILL, ARENA_BYTES);
    memset(expected, GUARD_FILL, ARENA_BYTES);
    port_fill(expected, ARENA_BYTES, FILL_WORDS, FILL_GROUPS);
    rcg_fill_push_constants(push, FILL_WORDS);
    bind_window_range(e, VK_WHOLE_SIZE);
    dispatch_and_wait(e, push, FILL_GROUPS);
    if (memcmp(e->arena.mapped, expected, ARENA_BYTES)) {
        fprintf(stderr, "FAIL: the fill mode did not poison exactly the first %u words\n", (unsigned)FILL_WORDS);
        failures++;
    }

    memset(e->arena.mapped, GUARD_FILL, ARENA_BYTES);
    memset(expected, GUARD_FILL, ARENA_BYTES);
    port_fill(expected, BOUND_BYTES, 1u << 24, FILL_GROUPS);
    rcg_fill_push_constants(push, 1u << 24);
    bind_window_range(e, BOUND_BYTES);
    dispatch_and_wait(e, push, FILL_GROUPS);
    if (memcmp(e->arena.mapped, expected, ARENA_BYTES)) {
        fprintf(stderr, "FAIL: the fill mode wrote past a bound descriptor range\n");
        failures++;
    }
    bind_window_range(e, VK_WHOLE_SIZE);
    free(expected); free(meta);
    return failures;
}

/* The meta words of a record, corrupted four ways; the list's own counts (in the push constants) stay true. */
static int test_corrupt_list_is_bounded_on_the_device(vk_env* e)
{
    enum { WINDOW_BYTES = 4096, BUFFER_BYTES = 4 * WINDOW_BYTES, GUARD_FILL = 0xC3, HUGE_COUNT = 0xFFFFFFF0u, HUGE_SPANS = 0xFFFFu, HUGE_REF = 0x7FFFFFF0u,
           FIRST_WINDOW_ROWS = 8, SPARSE_WINDOW_FIRST_ROW = 20, SPARSE_WINDOW_ROWS = 12, THIRD_WINDOW_FIRST_ROW = 40, THIRD_WINDOW_ROWS = 4,
           CORRUPT_KINDS = 4, CORRUPT_RECORD = 1, EXPECTED_SPAN_WORDS = 2 };
    int failures = 0;
    u8* expected = (u8*)malloc(ARENA_BYTES);
    for (u32 kind = 0; kind < CORRUPT_KINDS; kind++) {
        rcg_layout layout;
        assert(rcg_layout_make(&layout, 8, 16, 256));
        u32* meta = (u32*)calloc(layout.total_words, sizeof(u32));
        rcg_list list;
        rcg_list_attach(&list, meta, &layout);
        rcg_mirror* mirror = (rcg_mirror*)calloc(1, sizeof *mirror);
        u8 rows[RCG_ROWS * RCG_ROW_BYTES];
        for (u32 i = 0; i < sizeof rows; i++) rows[i] = (u8)(i * 13u + 5u);
        rsx_constant_plan plan = { .count = 2, .rows = 3, .spans = { { 20, 1 }, { 30, 2 } } };
        u32 logged;
        rcg_window first = { rows, 0, FIRST_WINDOW_ROWS, NULL, NULL, 0, 0, 0, BUFFER_BYTES };
        assert(rcg_record_window(mirror, &list, &first, &logged) == RCG_RECORDED);
        rows[21 * RCG_ROW_BYTES] ^= 0x5A;
        rcg_window sparse = { rows, SPARSE_WINDOW_FIRST_ROW, SPARSE_WINDOW_ROWS, &plan, NULL, 0, 0, WINDOW_BYTES, BUFFER_BYTES };
        assert(rcg_record_window(mirror, &list, &sparse, &logged) == RCG_RECORDED && list.span_count == EXPECTED_SPAN_WORDS);
        rcg_window third = { rows, THIRD_WINDOW_FIRST_ROW, THIRD_WINDOW_ROWS, NULL, NULL, 0, 0, 2 * WINDOW_BYTES, BUFFER_BYTES };
        assert(rcg_record_window(mirror, &list, &third, &logged) == RCG_RECORDED);
        u32* victim = list.records + (size_t)RCG_RECORD_WORDS * CORRUPT_RECORD;
        const char* name = "";
        switch (kind) {
        case 0: victim[0] = HUGE_COUNT; name = "a log position past the log"; break;
        case 1: victim[3] = HUGE_SPANS; name = "a span count past 8"; break;
        case 2: victim[2] = HUGE_REF; name = "a span reference past the span words"; break;
        default: victim[1] = HUGE_COUNT; victim[4] = HUGE_COUNT; victim[5] = HUGE_COUNT; name = "a window and tail offset past the buffer"; break;
        }
        memset(expected, GUARD_FILL, ARENA_BYTES);
        rcg_replay_on_cpu(&list, expected, BUFFER_BYTES);
        memcpy(e->meta.mapped, meta, (size_t)layout.total_words * 4);
        memset(e->arena.mapped, GUARD_FILL, ARENA_BYTES);
        u32 push[RCG_PUSH_WORDS];
        rcg_push_constants(push, &list, &layout);
        bind_window_range(e, BUFFER_BYTES);
        dispatch_and_wait(e, push, rcg_chunk_count(&list));
        if (memcmp(e->arena.mapped, expected, ARENA_BYTES)) {
            fprintf(stderr, "FAIL: %s: the shader's bytes differ from the CPU replay's\n", name);
            failures++;
        }
        free(mirror); free(meta);
    }
    bind_window_range(e, VK_WHOLE_SIZE);
    free(expected);
    return failures;
}

int main(void)
{
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "const-gpu-test", 1, "none", 1, VK_API_VERSION_1_0 };
    VkInstanceCreateInfo ii = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    VkInstance instance;
    if (vkCreateInstance(&ii, NULL, &instance) != VK_SUCCESS) { printf("no Vulkan instance\n"); return EXIT_NO_DEVICE; }
    uint32_t ndevices = MAX_DEVICES;
    VkPhysicalDevice devices[MAX_DEVICES];
    vkEnumeratePhysicalDevices(instance, &ndevices, devices);

    static const u32 seeds[] = { 1, 2, 3, 5, 8, 13 };
    int failures = 0, ran = 0;
    for (uint32_t d = 0; d < ndevices; d++) {
        vk_env env;
        memset(&env, 0, sizeof env);
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(devices[d], &props);
        if (!open_device(&env, devices[d])) { printf("  %s: unusable, skipped\n", props.deviceName); continue; }
        const replay_backend backends[] = { { "spirv", backend_spirv, &env } };
        scenario base = { "production", 0, 800, 20, 400, 32768, 131072, 262144, 24, 20, 3, 25, 0, 70, 0 };
        struct { const char* name; scenario sc; } groups[7];
        int n = 0;
        groups[n].name = "dense+sparse"; groups[n++].sc = base;
        scenario heavy = base; heavy.max_changed_rows = 512; heavy.sparse_percent = 5; groups[n].name = "heavy churn"; groups[n++].sc = heavy;
        scenario sparse = base; sparse.sparse_percent = 90; sparse.small_percent = 0; groups[n].name = "mostly sparse"; groups[n++].sc = sparse;
        scenario tiny = base; tiny.windows = 300; tiny.flush_min = 1; tiny.flush_max = 5; groups[n].name = "flush every 1-5"; groups[n++].sc = tiny;
        scenario edge = base; edge.windows = 129; edge.flush_min = edge.flush_max = 100000; edge.empty_percent = 0; groups[n].name = "129 records, 2 chunks"; groups[n++].sc = edge;
        scenario edge2 = base; edge2.windows = 385; edge2.flush_min = edge2.flush_max = 100000; edge2.empty_percent = 0; groups[n].name = "385 records, 4 chunks"; groups[n++].sc = edge2;
        scenario bad_tails = base; bad_tails.tail_percent = 100; bad_tails.bad_tail_percent = 30; bad_tails.windows = 400;
        groups[n].name = "refused tails"; groups[n++].sc = bad_tails;
        scenario_stats total;
        memset(&total, 0, sizeof total);
        const int device_failures_before = failures;
        failures += test_bound_and_fill(&env);
        failures += test_corrupt_list_is_bounded_on_the_device(&env);
        for (int g = 0; g < n; g++)
            for (unsigned s = 0; s < sizeof seeds / sizeof seeds[0]; s++) {
                scenario sc = groups[g].sc;
                sc.seed = seeds[s] + 100u * g;
                failures += run_scenario(&sc, backends, 1, &total, 0);
            }
        printf("  %-38s windows %llu recorded %llu submits %llu dispatches %llu rows logged %llu -> %s\n", props.deviceName, total.windows,
               total.outcomes[RCG_RECORDED], total.submits, env.dispatches, total.rows_logged, failures > device_failures_before ? "FAIL" : "match");
        ran++;
        close_device(&env);
    }
    vkDestroyInstance(instance, NULL);
    if (!ran) { printf("no usable Vulkan device\n"); return EXIT_NO_DEVICE; }
    if (failures) { fprintf(stderr, "test_const_gpu_vk: %d FAILURES\n", failures); return 1; }
    printf("test_const_gpu_vk: ALL PASS (%d devices)\n", ran);
    return 0;
}
