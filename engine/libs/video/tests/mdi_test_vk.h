/* An offscreen Vulkan rig for the multi-draw GPU tests: one device with multiDrawIndirect and drawIndirectFirstInstance, a
 * 64x64 colour target with a depth attachment, host-visible arena / vertex / index / readback buffers, and set 0 of the engine's
 * layout (two dynamic uniform buffers over the arena: binding 0 the VS window, binding 1 the PS window). */
#pragma once
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

enum {
    MDI_RIG_IMAGE_SIZE = 64, MDI_RIG_VERTEX_STRIDE = 16, MDI_RIG_ARENA_BYTES = 1 << 20, MDI_RIG_WINDOW_ALIGN = 256,
    MDI_RIG_VS_WINDOW_BYTES = 514 * 16, MDI_RIG_PS_WINDOW_BYTES = 10 * 16, MDI_RIG_BUFFER_BYTES = 1 << 16
};

#define MDI_RIG_CHECK(call) do { const VkResult r_ = (call); if (r_ != VK_SUCCESS) { \
    fprintf(stderr, "%s:%d %s = %d\n", __FILE__, __LINE__, #call, (int)r_); exit(2); } } while (0)

enum { MDI_RIG_ALL_COLOUR_CHANNELS = 0xF, MDI_RIG_ATTACHMENTS = 2, MDI_RIG_CLEARED_DEPTH_NUMERATOR = 1 };

typedef struct { VkBuffer buffer; VkDeviceMemory memory; void *mapped; } mdi_rig_buffer;
typedef struct {
    int is_depth_tested, is_depth_written;
    VkCompareOp depth_compare;
    VkColorComponentFlags colour_channels;
} mdi_rig_pipeline_state;
typedef struct {
    VkDevice device; VkPhysicalDevice physical; VkQueue queue; VkCommandPool pool; VkCommandBuffer cmd;
    VkRenderPass render_pass; VkFramebuffer framebuffer; VkImage image; VkImageView view; VkDeviceMemory image_memory;
    VkFormat depth_format; VkImage depth_image; VkImageView depth_view; VkDeviceMemory depth_memory;
    mdi_rig_buffer arena, vertices, indices, readback;
    VkDescriptorSetLayout set0_layout; VkPipelineLayout layout1; VkDescriptorPool descriptor_pool; VkDescriptorSet set0;
    VkShaderModule modules[16]; unsigned module_count;
} mdi_rig;

static uint32_t mdi_rig_memory_type(mdi_rig *g, uint32_t bits, VkMemoryPropertyFlags wanted)
{
    VkPhysicalDeviceMemoryProperties properties;
    vkGetPhysicalDeviceMemoryProperties(g->physical, &properties);
    for (uint32_t i = 0; i < properties.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (properties.memoryTypes[i].propertyFlags & wanted) == wanted) return i;
    fprintf(stderr, "no memory type\n");
    exit(2);
}
static mdi_rig_buffer mdi_rig_make_buffer(mdi_rig *g, VkDeviceSize size, VkBufferUsageFlags usage)
{
    mdi_rig_buffer b;
    const VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage,
                                      .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    MDI_RIG_CHECK(vkCreateBuffer(g->device, &info, NULL, &b.buffer));
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(g->device, b.buffer, &requirements);
    const VkMemoryAllocateInfo allocate = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = requirements.size,
        .memoryTypeIndex = mdi_rig_memory_type(g, requirements.memoryTypeBits,
                                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    MDI_RIG_CHECK(vkAllocateMemory(g->device, &allocate, NULL, &b.memory));
    MDI_RIG_CHECK(vkBindBufferMemory(g->device, b.buffer, b.memory, 0));
    MDI_RIG_CHECK(vkMapMemory(g->device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped));
    memset(b.mapped, 0, (size_t)size);
    return b;
}
static VkShaderModule mdi_rig_make_module(mdi_rig *g, const uint32_t *words, size_t count)
{
    const VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = count * 4, .pCode = words };
    VkShaderModule module;
    MDI_RIG_CHECK(vkCreateShaderModule(g->device, &info, NULL, &module));
    assert(g->module_count < sizeof g->modules / sizeof *g->modules);
    g->modules[g->module_count++] = module;
    return module;
}
static VkPipeline mdi_rig_make_pipeline_with_state(mdi_rig *g, VkShaderModule vs, VkShaderModule fs, VkPipelineLayout layout,
                                                   mdi_rig_pipeline_state state)
{
    const VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main" } };
    const VkVertexInputBindingDescription binding = { 0, MDI_RIG_VERTEX_STRIDE, VK_VERTEX_INPUT_RATE_VERTEX };
    const VkVertexInputAttributeDescription attribute = { 0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0 };
    const VkPipelineVertexInputStateCreateInfo vertex_input = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &binding, .vertexAttributeDescriptionCount = 1,
        .pVertexAttributeDescriptions = &attribute };
    const VkPipelineInputAssemblyStateCreateInfo assembly = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    const VkViewport viewport = { 0, 0, MDI_RIG_IMAGE_SIZE, MDI_RIG_IMAGE_SIZE, 0, 1 };
    const VkRect2D scissor = { { 0, 0 }, { MDI_RIG_IMAGE_SIZE, MDI_RIG_IMAGE_SIZE } };
    const VkPipelineViewportStateCreateInfo viewport_state = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .pViewports = &viewport, .scissorCount = 1, .pScissors = &scissor };
    const VkPipelineRasterizationStateCreateInfo raster = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f };
    const VkPipelineMultisampleStateCreateInfo multisample = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    const VkPipelineColorBlendAttachmentState attachment = { .colorWriteMask = state.colour_channels };
    const VkPipelineDepthStencilStateCreateInfo depth_stencil = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = state.is_depth_tested, .depthWriteEnable = state.is_depth_written, .depthCompareOp = state.depth_compare,
        .maxDepthBounds = 1.0f };
    const VkPipelineColorBlendStateCreateInfo blend = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &attachment };
    const VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = stages,
        .pVertexInputState = &vertex_input, .pInputAssemblyState = &assembly, .pViewportState = &viewport_state, .pRasterizationState = &raster,
        .pMultisampleState = &multisample, .pDepthStencilState = &depth_stencil, .pColorBlendState = &blend, .layout = layout,
        .renderPass = g->render_pass };
    VkPipeline pipeline;
    MDI_RIG_CHECK(vkCreateGraphicsPipelines(g->device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline));
    return pipeline;
}
static VkPipeline mdi_rig_make_pipeline(mdi_rig *g, VkShaderModule vs, VkShaderModule fs, VkPipelineLayout layout)
{
    const mdi_rig_pipeline_state without_depth = { .depth_compare = VK_COMPARE_OP_ALWAYS, .colour_channels = MDI_RIG_ALL_COLOUR_CHANNELS };
    return mdi_rig_make_pipeline_with_state(g, vs, fs, layout, without_depth);
}

static void mdi_rig_begin_pass(mdi_rig *g)
{
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    MDI_RIG_CHECK(vkResetCommandBuffer(g->cmd, 0));
    MDI_RIG_CHECK(vkBeginCommandBuffer(g->cmd, &begin));
    VkClearValue clear[MDI_RIG_ATTACHMENTS] = { { .color = { { 0, 0, 0, 0 } } }, { .depthStencil = { (float)MDI_RIG_CLEARED_DEPTH_NUMERATOR, 0 } } };
    const VkRenderPassBeginInfo pass = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = g->render_pass,
        .framebuffer = g->framebuffer, .renderArea = { { 0, 0 }, { MDI_RIG_IMAGE_SIZE, MDI_RIG_IMAGE_SIZE } },
        .clearValueCount = MDI_RIG_ATTACHMENTS, .pClearValues = clear };
    vkCmdBeginRenderPass(g->cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
}
static void mdi_rig_end_pass_and_read(mdi_rig *g, uint8_t *pixels)
{
    vkCmdEndRenderPass(g->cmd);
    const VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
    vkCmdPipelineBarrier(g->cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
    const VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { MDI_RIG_IMAGE_SIZE, MDI_RIG_IMAGE_SIZE, 1 } };
    vkCmdCopyImageToBuffer(g->cmd, g->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g->readback.buffer, 1, &region);
    MDI_RIG_CHECK(vkEndCommandBuffer(g->cmd));
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &g->cmd };
    MDI_RIG_CHECK(vkQueueSubmit(g->queue, 1, &submit, VK_NULL_HANDLE));
    MDI_RIG_CHECK(vkQueueWaitIdle(g->queue));
    memcpy(pixels, g->readback.mapped, MDI_RIG_IMAGE_SIZE * MDI_RIG_IMAGE_SIZE * 4);
}

static unsigned mdi_rig_differing_pixels(const uint8_t *left, const uint8_t *right)
{
    unsigned count = 0;
    for (unsigned i = 0; i < MDI_RIG_IMAGE_SIZE * MDI_RIG_IMAGE_SIZE; i++)
        if (memcmp(left + i * 4, right + i * 4, 4)) count++;
    return count;
}
static unsigned mdi_rig_distinct_colours(const uint8_t *pixels)
{
    enum { REMEMBERED = 256 };
    uint32_t seen[REMEMBERED];
    unsigned count = 0;
    for (unsigned i = 0; i < MDI_RIG_IMAGE_SIZE * MDI_RIG_IMAGE_SIZE; i++) {
        uint32_t value;
        memcpy(&value, pixels + i * 4, 4);
        unsigned k = 0;
        while (k < count && seen[k] != value) k++;
        if (k == count && count < REMEMBERED) seen[count++] = value;
    }
    return count;
}

static VkFormat mdi_rig_pick_depth_format(VkPhysicalDevice physical)
{
    static const VkFormat candidates[] = { VK_FORMAT_D32_SFLOAT, VK_FORMAT_D16_UNORM };
    for (unsigned i = 0; i < sizeof candidates / sizeof *candidates; i++) {
        VkFormatProperties properties;
        vkGetPhysicalDeviceFormatProperties(physical, candidates[i], &properties);
        if (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) return candidates[i];
    }
    fprintf(stderr, "no depth format\n");
    exit(2);
}

/* 0 when the device lacks a feature or the 256-byte window alignment the tests lay their windows out at. */
static int mdi_rig_open(mdi_rig *g, VkPhysicalDevice physical)
{
    memset(g, 0, sizeof *g);
    g->physical = physical;
    VkPhysicalDeviceProperties properties;
    VkPhysicalDeviceFeatures features;
    vkGetPhysicalDeviceProperties(physical, &properties);
    vkGetPhysicalDeviceFeatures(physical, &features);
    if (!features.multiDrawIndirect || !features.drawIndirectFirstInstance) { printf("  skipped: lacks multiDrawIndirect or drawIndirectFirstInstance\n"); return 0; }
    if (properties.limits.minUniformBufferOffsetAlignment > MDI_RIG_WINDOW_ALIGN) { printf("  skipped: uniform offset alignment\n"); return 0; }
    uint32_t family_count = 0, family = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &family_count, NULL);
    VkQueueFamilyProperties families[16];
    if (family_count > 16) family_count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &family_count, families);
    while (family < family_count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) family++;
    assert(family < family_count);
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family,
                                                 .queueCount = 1, .pQueuePriorities = &priority };
    const VkPhysicalDeviceFeatures enabled = { .multiDrawIndirect = VK_TRUE, .drawIndirectFirstInstance = VK_TRUE };
    const VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
                                             .pQueueCreateInfos = &queue_info, .pEnabledFeatures = &enabled };
    MDI_RIG_CHECK(vkCreateDevice(physical, &device_info, NULL, &g->device));
    vkGetDeviceQueue(g->device, family, 0, &g->queue);
    const VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family };
    MDI_RIG_CHECK(vkCreateCommandPool(g->device, &pool_info, NULL, &g->pool));
    const VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g->pool,
                                                   .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    MDI_RIG_CHECK(vkAllocateCommandBuffers(g->device, &cmd_info, &g->cmd));

    const VkImageCreateInfo image_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { MDI_RIG_IMAGE_SIZE, MDI_RIG_IMAGE_SIZE, 1 }, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    MDI_RIG_CHECK(vkCreateImage(g->device, &image_info, NULL, &g->image));
    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(g->device, g->image, &requirements);
    const VkMemoryAllocateInfo allocate = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = requirements.size,
        .memoryTypeIndex = mdi_rig_memory_type(g, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    MDI_RIG_CHECK(vkAllocateMemory(g->device, &allocate, NULL, &g->image_memory));
    MDI_RIG_CHECK(vkBindImageMemory(g->device, g->image, g->image_memory, 0));
    const VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g->image, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    MDI_RIG_CHECK(vkCreateImageView(g->device, &view_info, NULL, &g->view));
    g->depth_format = mdi_rig_pick_depth_format(physical);
    const VkImageCreateInfo depth_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = g->depth_format, .extent = { MDI_RIG_IMAGE_SIZE, MDI_RIG_IMAGE_SIZE, 1 }, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    MDI_RIG_CHECK(vkCreateImage(g->device, &depth_info, NULL, &g->depth_image));
    vkGetImageMemoryRequirements(g->device, g->depth_image, &requirements);
    const VkMemoryAllocateInfo depth_allocate = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = requirements.size,
        .memoryTypeIndex = mdi_rig_memory_type(g, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    MDI_RIG_CHECK(vkAllocateMemory(g->device, &depth_allocate, NULL, &g->depth_memory));
    MDI_RIG_CHECK(vkBindImageMemory(g->device, g->depth_image, g->depth_memory, 0));
    const VkImageViewCreateInfo depth_view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g->depth_image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = g->depth_format, .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 } };
    MDI_RIG_CHECK(vkCreateImageView(g->device, &depth_view_info, NULL, &g->depth_view));
    const VkAttachmentDescription attachments[MDI_RIG_ATTACHMENTS] = {
        { .format = VK_FORMAT_R8G8B8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
          .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
          .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
          .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL },
        { .format = g->depth_format, .samples = VK_SAMPLE_COUNT_1_BIT,
          .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
          .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
          .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL } };
    const VkAttachmentReference reference = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL },
                                depth_reference = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    const VkSubpassDescription subpass = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1,
                                           .pColorAttachments = &reference, .pDepthStencilAttachment = &depth_reference };
    const VkRenderPassCreateInfo pass_info = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = MDI_RIG_ATTACHMENTS,
                                               .pAttachments = attachments, .subpassCount = 1, .pSubpasses = &subpass };
    MDI_RIG_CHECK(vkCreateRenderPass(g->device, &pass_info, NULL, &g->render_pass));
    const VkImageView views[MDI_RIG_ATTACHMENTS] = { g->view, g->depth_view };
    const VkFramebufferCreateInfo framebuffer_info = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = g->render_pass,
        .attachmentCount = MDI_RIG_ATTACHMENTS, .pAttachments = views, .width = MDI_RIG_IMAGE_SIZE, .height = MDI_RIG_IMAGE_SIZE, .layers = 1 };
    MDI_RIG_CHECK(vkCreateFramebuffer(g->device, &framebuffer_info, NULL, &g->framebuffer));

    g->arena = mdi_rig_make_buffer(g, MDI_RIG_ARENA_BYTES,
                                   VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    g->vertices = mdi_rig_make_buffer(g, MDI_RIG_BUFFER_BYTES, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    g->indices = mdi_rig_make_buffer(g, MDI_RIG_BUFFER_BYTES, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    g->readback = mdi_rig_make_buffer(g, MDI_RIG_IMAGE_SIZE * MDI_RIG_IMAGE_SIZE * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);

    const VkDescriptorSetLayoutBinding bindings[2] = {
        { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL } };
    const VkDescriptorSetLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = bindings };
    MDI_RIG_CHECK(vkCreateDescriptorSetLayout(g->device, &layout_info, NULL, &g->set0_layout));
    const VkPipelineLayoutCreateInfo pipeline_layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &g->set0_layout };
    MDI_RIG_CHECK(vkCreatePipelineLayout(g->device, &pipeline_layout_info, NULL, &g->layout1));
    const VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2 };
    const VkDescriptorPoolCreateInfo descriptor_pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
                                                              .poolSizeCount = 1, .pPoolSizes = &pool_size };
    MDI_RIG_CHECK(vkCreateDescriptorPool(g->device, &descriptor_pool_info, NULL, &g->descriptor_pool));
    const VkDescriptorSetAllocateInfo set_allocate = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g->descriptor_pool,
                                                       .descriptorSetCount = 1, .pSetLayouts = &g->set0_layout };
    MDI_RIG_CHECK(vkAllocateDescriptorSets(g->device, &set_allocate, &g->set0));
    const VkDescriptorBufferInfo vs_info = { g->arena.buffer, 0, MDI_RIG_VS_WINDOW_BYTES }, ps_info = { g->arena.buffer, 0, MDI_RIG_PS_WINDOW_BYTES };
    const VkWriteDescriptorSet writes[2] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g->set0, .dstBinding = 0, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, .pBufferInfo = &vs_info },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g->set0, .dstBinding = 1, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, .pBufferInfo = &ps_info } };
    vkUpdateDescriptorSets(g->device, 2, writes, 0, NULL);
    return 1;
}

static VkPhysicalDevice mdi_rig_enumerate(unsigned index, VkInstance instance, VkPhysicalDeviceProperties *properties, unsigned *count_out)
{
    uint32_t count = 0;
    MDI_RIG_CHECK(vkEnumeratePhysicalDevices(instance, &count, NULL));
    VkPhysicalDevice devices[8];
    if (count > 8) count = 8;
    MDI_RIG_CHECK(vkEnumeratePhysicalDevices(instance, &count, devices));
    *count_out = count;
    if (index >= count) return VK_NULL_HANDLE;
    vkGetPhysicalDeviceProperties(devices[index], properties);
    return devices[index];
}
static VkInstance mdi_rig_instance(void)
{
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_0 };
    const VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance instance;
    MDI_RIG_CHECK(vkCreateInstance(&instance_info, NULL, &instance));
    return instance;
}
