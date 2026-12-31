/*
 * ps3recomp - (light-tiles, 2026-12-21) PS3_VK_LIGHT_TILES: the GPU light pass over a per-tile list of lights.
 *
 * The full-screen light pass (vk_eng_light_pass) runs every pixel over every light of the frame (up to 512), and a light
 * adds to a pixel only where att * ndl > 0 -- att is 0 from the light's outer radius on. This bins the lights into 16 x 16
 * pixel tiles first (light_tiles.comp: compute dispatches in the same batch, right before the light pass) and the light
 * shader loops over its tile's list (kVkLightTiledFS: the same text but the loop's head). Same arithmetic in the same
 * order on every term that was added before; the lights left out added nothing.
 *
 *  - Values (read once): unset or 0 = the full loop as before, nothing here is created or recorded; 1 = tiled; 2 = check:
 *    the tiled pass renders into private images, the full loop into the engine's targets as before, and a compute pass
 *    (light_tiles_check.comp) counts the pixels where the two differ in either target. The engine always gets the full
 *    loop's result in mode 2. 3 = mode 2 with the culling dropping the last light of every non-empty list: the check must
 *    then count mismatches (proof that a count of 0 in mode 2 means something). The counters are read after the batch's
 *    fence (vk_lt_collect, as vk_hiz_collect): no wait.
 *  - Exactness: light_tiles.comp says why a light is kept or left out; every doubt keeps the light, a tile with a doubt
 *    (or more than VK_LT_LIST_CAP lights) takes every light in the full loop's order (count > VK_LT_LIST_CAP).
 *  - [light-tiles] every VK_LT_REPORT_EVERY light passes: tiles, average and maximum lights per tile, tiles on the full
 *    loop, the full loop's light count, and in mode 2 the compared and the mismatched pixels (must stay 0).
 *  - Per frame slot: one device-local buffer (the lights' spheres, the counters of each pass of the batch, then the tile
 *    lists, grown when the target grows) and one host-coherent buffer of the counters read back, one entry per light pass
 *    of the batch (the pass ring of vk_pass_ring). The descriptor sets are per slot and ring entry. Nothing is allocated per
 *    frame.
 *  - Refused (the full loop runs): PS3RECOMP_VK_BATCH=0 (the counters are read when the batch completes),
 *    a shader, pipeline, buffer or descriptor that could not be made (logged once).
 *  - With PS3RECOMP_VK_THREADED=1 the pass is recorded like the other passes: every vkCmd* here has a thunk
 *    (vk_threaded_rec.h), so the dispatches keep their place in the ring, and the counters are read after the fence of a
 *    submit that drained it. With PS3RECOMP_VK_BT=1 the engine's light_pass drains first and runs on the engine's thread.
 */
#define VK_LT_TILE_SHIFT   4                       /* light_tiles.comp kTilePx = 1 << this */
#define VK_LT_LIST_STRIDE  256                     /* words of one tile's list: the count, then the indices */
#define VK_LT_LIST_CAP     255                     /* lights a list can hold; a larger count means every light */
#include "vk_light_tiles_spv.h"

enum {
    VK_LT_TILE_PX = 1 << VK_LT_TILE_SHIFT,
    VK_LT_MAX_LIGHTS = RSX_GPU_LIGHT_MAX,
    VK_LT_SPHERE_BYTES = VK_LT_MAX_LIGHTS * 16,     /* a vec4 a light, at offset 0 of the device buffer */
    VK_LT_STAT_BYTES = 256,                         /* a counters entry: the offset alignment of a storage buffer range */
    VK_LT_STATS_OFFSET = VK_LT_SPHERE_BYTES,        /* the device buffer's counters, one entry per ring place */
    VK_LT_LISTS_OFFSET = VK_LT_STATS_OFFSET + VK_PASS_RING * VK_LT_STAT_BYTES,
    VK_LT_STAT_BUFFER_BYTES = VK_PASS_RING * VK_LT_STAT_BYTES,
    VK_LT_PUSH_WORDS = 5,                           /* light_tiles.comp's block; the light shader's is the first four */
    VK_LT_REPORT_EVERY = 600,
    VK_LT_CHECK_GROUP_EDGE = 8,                     /* local_size of light_tiles_check.comp */
    VK_LT_CULL_GROUP_EDGE = 8,                      /* local_size of light_tiles.comp: one invocation a tile, 64 a group */
    VK_LT_BINDINGS = 7,
    VK_LT_CHECK_BINDINGS = 5,
    VK_LT_CHECK_IMAGES = 4
};
#define VK_LT_PUSH_STAGES (VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT)
/* the counters entry's words: the GPU's (light_tiles.comp, light_tiles_check.comp), then the host's */
enum {
    VK_LT_STAT_LISTED_TILES = 0, VK_LT_STAT_LIST_SUM = 1, VK_LT_STAT_LIST_MAX = 2, VK_LT_STAT_OVERFLOW_TILES = 3,
    VK_LT_STAT_UNBOUNDED_TILES = 4, VK_LT_STAT_EMPTY_TILES = 5,
    VK_LT_STAT_MISMATCH_DIFFUSE = 6, VK_LT_STAT_MISMATCH_SPECULAR = 7,
    VK_LT_STAT_SKY_TILES = 8, VK_LT_STAT_DEPTH_PIXELS = 9, VK_LT_STAT_FULL_LIT_PIXELS = 10, VK_LT_STAT_TILED_LIT_PIXELS = 11,
    VK_LT_STAT_GPU_WORDS = 16,
    VK_LT_STAT_LIGHTS = 16, VK_LT_STAT_TILES = 17, VK_LT_STAT_PIXELS = 18
};
/* the push constant block's first word: which dispatch of light_tiles.comp (its kStage*); the light shader ignores it */
enum { VK_LT_STAGE_SPHERES = 0, VK_LT_STAGE_TILES = 1, VK_LT_STAGE_PUBLISH = 2, VK_LT_STAGE_LIGHT = 3 };
/* the block's last word (light_tiles.comp's kFlag*) */
enum { VK_LT_FLAGS_NONE = 0, VK_LT_FLAG_DROP_LAST_LIGHT = 1 };
enum { VK_LT_MODE_OFF = 0, VK_LT_MODE_TILED = 1, VK_LT_MODE_CHECK = 2, VK_LT_MODE_CHECK_WITH_DROPPED_LIGHT = 3 };
_Static_assert(VK_LT_STAT_MISMATCH_DIFFUSE == 6 && VK_LT_STAT_MISMATCH_SPECULAR == 7 && VK_LT_STAT_FULL_LIT_PIXELS == 10 &&
               VK_LT_STAT_TILED_LIT_PIXELS == 11, "light_tiles_check.comp's counter words");
_Static_assert(VK_LT_STAT_LISTED_TILES == 0 && VK_LT_STAT_EMPTY_TILES == 5 && VK_LT_STAT_SKY_TILES == 8 &&
               VK_LT_STAT_DEPTH_PIXELS == 9 && VK_LT_STAT_GPU_WORDS == 16, "light_tiles.comp's counter words");
_Static_assert((VK_LT_STAT_PIXELS + 1) * sizeof(u32) <= VK_LT_STAT_BYTES, "a counters entry holds the GPU's and the host's words");
_Static_assert(VK_LT_LIST_STRIDE == VK_LT_LIST_CAP + 1 && VK_LT_TILE_PX == 16, "light_tiles.comp's list and tile sizes");
_Static_assert(VK_LT_MAX_LIGHTS == 512, "light_tiles.comp's light count");
_Static_assert(VK_LT_CULL_GROUP_EDGE * VK_LT_CULL_GROUP_EDGE == 64, "light_tiles.comp's kGroupSize");
_Static_assert(VK_LT_FLAG_DROP_LAST_LIGHT == 1 && VK_LT_STAGE_PUBLISH == 2, "light_tiles.comp's flags and stages");
_Static_assert(VK_LT_LISTS_OFFSET % 256 == 0, "storage buffer ranges start at the offset alignment");

static const char kVkLightTiledFS[] = VK_LIGHT_TILED_GLSL(VK_LIGHT_QDEF_FLOOR);
static const char kVkLightTiledDitherFS[] = VK_LIGHT_TILED_GLSL(VK_LIGHT_QDEF_DITHER);

typedef struct vk_lt_slot {
    vk_buffer gpu;                           /* the spheres, the counters, then the tile lists (device-local) */
    vk_buffer host;                          /* the counters read back (host-coherent) */
    VkDeviceSize list_bytes;                 /* what the gpu buffer holds from VK_LT_LISTS_OFFSET on */
    u32 recorded;                            /* counters entries of the slot's open batch */
    VkDescriptorSet set[VK_PASS_RING];       /* the light pass's: lights, normals, depth, lists, counters, spheres, readback */
    VkDescriptorSet check_set[VK_PASS_RING]; /* the check's: the four outputs, counters */
} vk_lt_slot;

typedef struct vk_lt_totals {
    unsigned long long passes, tiles, listed, list_sum, effective_sum, overflow, unbounded, empty, lights, pixels,
                       mismatch_diffuse, mismatch_specular, sky_tiles, depth_pixels, full_lit_pixels, tiled_lit_pixels;
    u32 list_max;
} vk_lt_totals;

static struct {
    int mode;                                /* -1 unread, else VK_LT_MODE_* */
    int ready, failed, refusal_said;
    VkDescriptorSetLayout set_layout, check_layout;
    VkPipelineLayout pipe_layout, check_pipe_layout;
    VkPipeline cull_pipe, check_pipe, light_pipe[2];   /* [1]: the dithered byte step */
    VkDescriptorPool pool;
    vk_lt_slot slot[VK_FIF_MAX];
    vk_image check_img[2];                   /* mode 2: the tiled pass's diffuse and specular */
    VkFramebuffer check_fb;
    u32 check_w, check_h;
    vk_lt_totals window, lifetime;
    u32 window_first_frame;
} s_lt = { .mode = -1 };

static int vk_lt_mode(void)
{
    if (__builtin_expect(s_lt.mode < 0, 0)) {
        const char* e = getenv("PS3_VK_LIGHT_TILES");
        const int digit = (e && e[0] && !e[1]) ? e[0] - '0' : VK_LT_MODE_OFF;
        s_lt.mode = (digit >= VK_LT_MODE_TILED && digit <= VK_LT_MODE_CHECK_WITH_DROPPED_LIGHT) ? digit : VK_LT_MODE_OFF;
        static const char* const kDescriptions[] = { "", "tiled light pass", "check: tiled and full loop compared on the GPU",
                                                     "check with the last light of every list dropped: mismatches expected" };
        if (s_lt.mode) VK_LOG("engine: [light-tiles] PS3_VK_LIGHT_TILES=%d (%s)\n", s_lt.mode, kDescriptions[s_lt.mode]);
    }
    return s_lt.mode;
}

static int vk_lt_checks(void)
{
    return vk_lt_mode() >= VK_LT_MODE_CHECK;
}

static void vk_lt_release_objects(void)
{
    for (u32 k = 0; k < VK_FIF_MAX; k++) {
        vk_destroy_idle_buffer(&s_lt.slot[k].gpu);
        vk_destroy_idle_buffer(&s_lt.slot[k].host);
    }
    if (s_lt.pool) pvkDestroyDescriptorPool(s_vk.device, s_lt.pool, NULL);
    for (u32 k = 0; k < 2; k++) if (s_lt.light_pipe[k]) pvkDestroyPipeline(s_vk.device, s_lt.light_pipe[k], NULL);
    if (s_lt.cull_pipe) pvkDestroyPipeline(s_vk.device, s_lt.cull_pipe, NULL);
    if (s_lt.check_pipe) pvkDestroyPipeline(s_vk.device, s_lt.check_pipe, NULL);
    if (s_lt.pipe_layout) pvkDestroyPipelineLayout(s_vk.device, s_lt.pipe_layout, NULL);
    if (s_lt.check_pipe_layout) pvkDestroyPipelineLayout(s_vk.device, s_lt.check_pipe_layout, NULL);
    if (s_lt.set_layout) pvkDestroyDescriptorSetLayout(s_vk.device, s_lt.set_layout, NULL);
    if (s_lt.check_layout) pvkDestroyDescriptorSetLayout(s_vk.device, s_lt.check_layout, NULL);
}

static int vk_lt_refuse(const char* why)
{
    if (!s_lt.refusal_said) { s_lt.refusal_said = 1; VK_LOG("engine: [light-tiles] off, the full loop runs: %s\n", why); }
    return 0;
}

static int vk_lt_fail(const char* why)
{
    s_lt.failed = 1;
    return vk_lt_refuse(why);
}

static VkPipeline vk_lt_compute_pipeline(const unsigned int* spv, size_t bytes, VkPipelineLayout layout)
{
    const VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                                   .codeSize = bytes, .pCode = spv };
    VkShaderModule module;
    if (pvkCreateShaderModule(s_vk.device, &module_info, NULL, &module) != VK_SUCCESS) return VK_NULL_HANDLE;
    const VkComputePipelineCreateInfo pipe_info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .module = module, .pName = "main" },
        .layout = layout };
    VkPipeline pipe = VK_NULL_HANDLE;
    const VkResult result = pvkCreateComputePipelines(s_vk.device, VK_NULL_HANDLE, 1, &pipe_info, NULL, &pipe);
    pvkDestroyShaderModule(s_vk.device, module, NULL);
    return result == VK_SUCCESS ? pipe : VK_NULL_HANDLE;
}

/* Layouts, pipelines of the compute passes, the pool and every set. The light shader's pipelines come with the first pass. */
static int vk_lt_create_objects(void)
{
    const VkShaderStageFlags compute = VK_SHADER_STAGE_COMPUTE_BIT, fragment = VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorSetLayoutBinding bindings[VK_LT_BINDINGS] = {
        { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, compute | fragment, NULL },
        { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fragment, NULL },
        { 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, compute | fragment, NULL },
        { 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, compute | fragment, NULL },
        { 4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, compute, NULL },
        { 5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, compute, NULL },
        { 6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, compute, NULL } };
    const VkDescriptorSetLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                          .bindingCount = VK_LT_BINDINGS, .pBindings = bindings };
    if (pvkCreateDescriptorSetLayout(s_vk.device, &layout_info, NULL, &s_lt.set_layout) != VK_SUCCESS)
        return vk_lt_fail("the descriptor set layout could not be created");
    VkDescriptorSetLayoutBinding check_bindings[VK_LT_CHECK_BINDINGS];
    for (u32 k = 0; k < VK_LT_CHECK_IMAGES; k++)
        check_bindings[k] = (VkDescriptorSetLayoutBinding){ k, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, compute, NULL };
    check_bindings[VK_LT_CHECK_IMAGES] = (VkDescriptorSetLayoutBinding){ VK_LT_CHECK_IMAGES, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                                                         1, compute, NULL };
    const VkDescriptorSetLayoutCreateInfo check_layout_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                                .bindingCount = VK_LT_CHECK_BINDINGS, .pBindings = check_bindings };
    if (pvkCreateDescriptorSetLayout(s_vk.device, &check_layout_info, NULL, &s_lt.check_layout) != VK_SUCCESS)
        return vk_lt_fail("the check's descriptor set layout could not be created");
    const VkPushConstantRange push = { VK_LT_PUSH_STAGES, 0, VK_LT_PUSH_WORDS * sizeof(u32) };
    const VkPipelineLayoutCreateInfo pipe_layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                                          .setLayoutCount = 1, .pSetLayouts = &s_lt.set_layout,
                                                          .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
    if (pvkCreatePipelineLayout(s_vk.device, &pipe_layout_info, NULL, &s_lt.pipe_layout) != VK_SUCCESS)
        return vk_lt_fail("the pipeline layout could not be created");
    const VkPushConstantRange check_push = { compute, 0, 2u * sizeof(u32) };
    const VkPipelineLayoutCreateInfo check_pipe_layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                                                .setLayoutCount = 1, .pSetLayouts = &s_lt.check_layout,
                                                                .pushConstantRangeCount = 1, .pPushConstantRanges = &check_push };
    if (pvkCreatePipelineLayout(s_vk.device, &check_pipe_layout_info, NULL, &s_lt.check_pipe_layout) != VK_SUCCESS)
        return vk_lt_fail("the check's pipeline layout could not be created");
    if (!(s_lt.cull_pipe = vk_lt_compute_pipeline(k_light_tiles_spv, sizeof k_light_tiles_spv, s_lt.pipe_layout)))
        return vk_lt_fail("the culling pipeline could not be created");
    if (vk_lt_checks() &&
        !(s_lt.check_pipe = vk_lt_compute_pipeline(k_light_tiles_check_spv, sizeof k_light_tiles_check_spv, s_lt.check_pipe_layout)))
        return vk_lt_fail("the check pipeline could not be created");
    const u32 sets = VK_FIF_MAX * VK_PASS_RING;
    const VkDescriptorPoolSize pool_sizes[3] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, sets },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, sets * (2u + VK_LT_CHECK_IMAGES) },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, sets * (4u + 1u) } };
    const VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                                   .maxSets = 2u * sets, .poolSizeCount = 3, .pPoolSizes = pool_sizes };
    if (pvkCreateDescriptorPool(s_vk.device, &pool_info, NULL, &s_lt.pool) != VK_SUCCESS)
        return vk_lt_fail("the descriptor pool could not be created");
    for (u32 k = 0; k < VK_FIF_MAX; k++) {
        vk_lt_slot* const slot = &s_lt.slot[k];
        for (u32 r = 0; r < VK_PASS_RING; r++) {
            const VkDescriptorSetAllocateInfo light_set = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                                            .descriptorPool = s_lt.pool, .descriptorSetCount = 1,
                                                            .pSetLayouts = &s_lt.set_layout };
            const VkDescriptorSetAllocateInfo check_set = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                                            .descriptorPool = s_lt.pool, .descriptorSetCount = 1,
                                                            .pSetLayouts = &s_lt.check_layout };
            if (pvkAllocateDescriptorSets(s_vk.device, &light_set, &slot->set[r]) != VK_SUCCESS ||
                pvkAllocateDescriptorSets(s_vk.device, &check_set, &slot->check_set[r]) != VK_SUCCESS)
                return vk_lt_fail("a descriptor set could not be allocated");
        }
        if (vk_create_host_buffer(&slot->host, VK_LT_STAT_BUFFER_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) || !slot->host.coherent)
            return vk_lt_fail("the readback buffer could not be created in host-coherent memory");
        memset(slot->host.ptr, 0, (size_t)slot->host.size);
    }
    s_lt.ready = 1;
    return 1;
}

static VkWriteDescriptorSet vk_lt_buffer_write(VkDescriptorSet set, u32 binding, const VkDescriptorBufferInfo* info,
                                               VkDescriptorType type)
{
    return (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = binding,
                                   .descriptorCount = 1, .descriptorType = type, .pBufferInfo = info };
}

/* The slot's device buffer holds the lists of `tiles` tiles; made (or grown, behind a flush: the open batch may have recorded
 * a pass that reads the old one) here, never while recording a pass. Its bindings of every set are written with it. */
static int vk_lt_ensure_lists(vk_lt_slot* slot, u32 tiles)
{
    const VkDeviceSize need = (VkDeviceSize)tiles * VK_LT_LIST_STRIDE * sizeof(u32);
    if (slot->gpu.buf && slot->list_bytes >= need) return 1;
    if (slot->gpu.buf) {
        if (s_batch.recording) vk_batch_flush();
        vk_destroy_idle_buffer(&slot->gpu);
    }
    slot->list_bytes = 0;
    if (vk_create_device_buffer(&slot->gpu, VK_LT_LISTS_OFFSET + need, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))
        return vk_lt_fail("the tile list buffer could not be created in device-local memory");
    slot->list_bytes = need;
    const VkDescriptorBufferInfo spheres = { slot->gpu.buf, 0, VK_LT_SPHERE_BYTES };
    const VkDescriptorBufferInfo lists = { slot->gpu.buf, VK_LT_LISTS_OFFSET, need };
    for (u32 r = 0; r < VK_PASS_RING; r++) {
        const VkDescriptorBufferInfo counters = { slot->gpu.buf, VK_LT_STATS_OFFSET + (VkDeviceSize)r * VK_LT_STAT_BYTES,
                                                  VK_LT_STAT_BYTES };
        const VkDescriptorBufferInfo readback = { slot->host.buf, (VkDeviceSize)r * VK_LT_STAT_BYTES, VK_LT_STAT_BYTES };
        const VkWriteDescriptorSet writes[5] = {
            vk_lt_buffer_write(slot->set[r], 3, &lists, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER),
            vk_lt_buffer_write(slot->set[r], 4, &counters, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER),
            vk_lt_buffer_write(slot->set[r], 5, &spheres, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER),
            vk_lt_buffer_write(slot->set[r], 6, &readback, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER),
            vk_lt_buffer_write(slot->check_set[r], VK_LT_CHECK_IMAGES, &counters, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) };
        pvkUpdateDescriptorSets(s_vk.device, 5, writes, 0, NULL);
    }
    return 1;
}

static int vk_lt_ensure_light_pipeline(int dithered, VkRenderPass rp)
{
    if (s_lt.light_pipe[dithered]) return 1;
    const char* const what = dithered ? "GPU light (tiled, dither)" : "GPU light (tiled)";
    VkShaderModule fs = vk_pass_module(dithered ? kVkLightTiledDitherFS : kVkLightTiledFS, RSX_SHADER_STAGE_FRAGMENT, what);
    if (!fs) return vk_lt_fail("the tiled light shader could not be built");
    const VkResult result = vk_fullscreen_pipeline(s_lp.vs, fs, s_lt.pipe_layout, rp, 2, &s_lt.light_pipe[dithered]);
    pvkDestroyShaderModule(s_vk.device, fs, NULL);
    if (result != VK_SUCCESS) { s_lt.light_pipe[dithered] = VK_NULL_HANDLE; return vk_lt_fail("the tiled light pipeline could not be built"); }
    return 1;
}

static void vk_lt_drop_check(void)
{
    if (s_lt.check_fb) { vk_batch_flush(); vk_fif_wait_other(); pvkDestroyFramebuffer(s_vk.device, s_lt.check_fb, NULL); }
    s_lt.check_fb = VK_NULL_HANDLE;
    for (u32 k = 0; k < 2; k++) vk_destroy_image(&s_lt.check_img[k]);
    s_lt.check_w = s_lt.check_h = 0;
}

/* Mode 2: the images the tiled pass renders into, at the engine's targets' size. */
static int vk_lt_ensure_check_targets(VkRenderPass rp, u32 w, u32 h)
{
    if (s_lt.check_fb && s_lt.check_w == w && s_lt.check_h == h) return 1;
    vk_lt_drop_check();
    for (u32 k = 0; k < 2; k++)
        if (vk_pass_image(&s_lt.check_img[k], VK_FORMAT_R8G8B8A8_UNORM, w, h)) { vk_lt_drop_check(); return vk_lt_fail("the check images could not be made"); }
    const VkImageView views[2] = { s_lt.check_img[0].view, s_lt.check_img[1].view };
    if (!(s_lt.check_fb = vk_pass_framebuffer(rp, views, 2, w, h))) { vk_lt_drop_check(); return vk_lt_fail("the check framebuffer could not be made"); }
    s_lt.check_w = w; s_lt.check_h = h;
    return 1;
}

/* Everything a tiled pass needs that can allocate, flush or fail, before any of the pass is recorded. 1: vk_lt_record will
 * take the pass; 0: the caller records the full loop. */
static int vk_lt_prepare(int dithered, VkRenderPass rp, u32 w, u32 h)
{
    if (s_lt.failed) return 0;
    if (!vk_batch_on()) return vk_lt_refuse("PS3RECOMP_VK_BATCH=0: the counters are read when the batch completes");
    if (!s_lt.ready && !vk_lt_create_objects()) return 0;
    if (!vk_lt_ensure_light_pipeline(dithered, rp)) return 0;
    const u32 tiles = ((w + VK_LT_TILE_PX - 1u) >> VK_LT_TILE_SHIFT) * ((h + VK_LT_TILE_PX - 1u) >> VK_LT_TILE_SHIFT);
    if (!vk_lt_ensure_lists(&s_lt.slot[s_fif_cur], tiles)) return 0;
    if (vk_lt_checks() && !vk_lt_ensure_check_targets(rp, w, h)) return 0;
    return 1;
}

typedef struct vk_lt_pass {
    u32 ring;                                /* the pass's place in the batch (the light pass ring) */
    int dithered;
    const vk_buffer* lights;                 /* the pass's uniform buffer, filled */
    VkImageView normals, depth;
    VkRenderPass rp;
    VkFramebuffer fb;                        /* the engine's two targets, and their views */
    VkImageView out_view[2];
    VkPipeline full_pipe;                    /* the full loop's pipeline and set (mode 2 records it too) */
    VkDescriptorSet full_set;
    u32 w, h;
} vk_lt_pass;

static void vk_lt_write_light_set(VkDescriptorSet set, const vk_buffer* lights, VkImageView normals, VkImageView depth)
{
    const VkDescriptorBufferInfo buffer_info = { lights->buf, 0, lights->size };
    const VkDescriptorImageInfo normals_info = { s_vk.sampler, normals ? normals : s_vk.dummy.view, VK_IMAGE_LAYOUT_GENERAL };
    const VkDescriptorImageInfo depth_info = { s_vk.sampler, depth ? depth : s_vk.dummy.view, VK_IMAGE_LAYOUT_GENERAL };
    const VkWriteDescriptorSet writes[3] = {
        vk_lt_buffer_write(set, 0, &buffer_info, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER),
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &normals_info },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 2, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &depth_info } };
    pvkUpdateDescriptorSets(s_vk.device, 3, writes, 0, NULL);
}

static void vk_lt_write_check_set(VkDescriptorSet set, const VkImageView views[VK_LT_CHECK_IMAGES])
{
    VkDescriptorImageInfo infos[VK_LT_CHECK_IMAGES];
    VkWriteDescriptorSet writes[VK_LT_CHECK_IMAGES];
    for (u32 k = 0; k < VK_LT_CHECK_IMAGES; k++) {
        infos[k] = (VkDescriptorImageInfo){ s_vk.sampler, views[k], VK_IMAGE_LAYOUT_GENERAL };
        writes[k] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = k,
                                            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                            .pImageInfo = &infos[k] };
    }
    pvkUpdateDescriptorSets(s_vk.device, VK_LT_CHECK_IMAGES, writes, 0, NULL);
}

static void vk_lt_dispatch_stage(u32 stage, u32 w, u32 h, u32 tiles_x, u32 groups_x, u32 groups_y)
{
    const u32 flags = vk_lt_mode() == VK_LT_MODE_CHECK_WITH_DROPPED_LIGHT ? VK_LT_FLAG_DROP_LAST_LIGHT : VK_LT_FLAGS_NONE;
    const u32 push[VK_LT_PUSH_WORDS] = { stage, w, h, tiles_x, flags };
    pvkCmdPushConstants(s_vk.cmd, s_lt.pipe_layout, VK_LT_PUSH_STAGES, 0, sizeof push, push);
    pvkCmdDispatch(s_vk.cmd, groups_x, groups_y, 1);
}

static void vk_lt_bind_cull(VkDescriptorSet set)
{
    pvkCmdBindPipeline(s_vk.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s_lt.cull_pipe);
    pvkCmdBindDescriptorSets(s_vk.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s_lt.pipe_layout, 0, 1, &set, 0, NULL);
}

/* The two dispatches that bin the lights: their spheres (and the counters set to 0), then every tile's list (one invocation
 * a tile, VK_LT_CULL_GROUP_EDGE ^ 2 tiles a group). */
static void vk_lt_record_cull(VkDescriptorSet set, u32 w, u32 h, u32 tiles_x, u32 tiles_y)
{
    vk_barrier_all();
    vk_gprof_stamp(GP_BGAP, w, h);
    vk_lt_bind_cull(set);
    vk_lt_dispatch_stage(VK_LT_STAGE_SPHERES, w, h, tiles_x, 1, 1);
    vk_barrier_all();
    vk_lt_dispatch_stage(VK_LT_STAGE_TILES, w, h, tiles_x, (tiles_x + VK_LT_CULL_GROUP_EDGE - 1u) / VK_LT_CULL_GROUP_EDGE,
                         (tiles_y + VK_LT_CULL_GROUP_EDGE - 1u) / VK_LT_CULL_GROUP_EDGE);
    vk_gprof_stamp(GP_LTILE, w, h);
}

/* Mode 2: the pixels where the tiled outputs (views 0, 1) and the full loop's (2, 3) differ, counted into the counters. */
static void vk_lt_record_check(VkDescriptorSet set, u32 w, u32 h)
{
    vk_barrier_all();
    pvkCmdBindPipeline(s_vk.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s_lt.check_pipe);
    pvkCmdBindDescriptorSets(s_vk.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s_lt.check_pipe_layout, 0, 1, &set, 0, NULL);
    const u32 size[2] = { w, h };
    pvkCmdPushConstants(s_vk.cmd, s_lt.check_pipe_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof size, size);
    pvkCmdDispatch(s_vk.cmd, (w + VK_LT_CHECK_GROUP_EDGE - 1u) / VK_LT_CHECK_GROUP_EDGE,
                   (h + VK_LT_CHECK_GROUP_EDGE - 1u) / VK_LT_CHECK_GROUP_EDGE, 1);
}

/* The counters into the entry the host reads after the batch's fence. */
static void vk_lt_record_publish(VkDescriptorSet set, u32 w, u32 h, u32 tiles_x)
{
    vk_barrier_all();
    vk_lt_bind_cull(set);
    vk_lt_dispatch_stage(VK_LT_STAGE_PUBLISH, w, h, tiles_x, 1, 1);
    const VkMemoryBarrier to_host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                      .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    pvkCmdPipelineBarrier(s_vk.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &to_host, 0, NULL, 0, NULL);
}

static void vk_lt_write_host_words(u32* entry, const vk_lt_pass* pass, u32 tiles)
{
    const rsx_gpu_light_params* const params = (const rsx_gpu_light_params*)pass->lights->ptr;
    const float count = params->count;
    memset(entry, 0, VK_LT_STAT_BYTES);
    entry[VK_LT_STAT_LIGHTS] = count > 0.0f ? (count < (float)VK_LT_MAX_LIGHTS ? (u32)count : (u32)VK_LT_MAX_LIGHTS) : 0u;
    entry[VK_LT_STAT_TILES] = tiles;
    entry[VK_LT_STAT_PIXELS] = pass->w * pass->h;
}

/* Record a prepared pass: 0 = recorded, -1 = the command buffer could not be opened (nothing of the pass is in it). */
static int vk_lt_record(const vk_lt_pass* pass)
{
    vk_lt_slot* const slot = &s_lt.slot[s_fif_cur];
    const u32 tiles_x = (pass->w + VK_LT_TILE_PX - 1u) >> VK_LT_TILE_SHIFT, tiles_y = (pass->h + VK_LT_TILE_PX - 1u) >> VK_LT_TILE_SHIFT;
    const VkDescriptorSet set = slot->set[pass->ring];
    const int check = vk_lt_checks();
    if (vk_begin()) return -1;
    vk_lt_write_host_words((u32*)((u8*)slot->host.ptr + (size_t)pass->ring * VK_LT_STAT_BYTES), pass, tiles_x * tiles_y);
    vk_lt_write_light_set(set, pass->lights, pass->normals, pass->depth);
    vk_lt_record_cull(set, pass->w, pass->h, tiles_x, tiles_y);
    const u32 light_push[VK_LT_PUSH_WORDS] = { VK_LT_STAGE_LIGHT, pass->w, pass->h, tiles_x, VK_LT_FLAGS_NONE };
    const vk_pass_push push = { light_push, sizeof light_push, VK_LT_PUSH_STAGES };
    vk_pass_record_with(s_lt.pipe_layout, &push, GP_LIGHT, pass->rp, check ? s_lt.check_fb : pass->fb,
                        s_lt.light_pipe[pass->dithered], set, pass->w, pass->h);
    if (check) {
        vk_pass_write_set(pass->full_set, pass->lights, pass->normals, pass->depth, VK_NULL_HANDLE);
        vk_pass_record_with(s_lp.pipe_layout, NULL, GP_LIGHT, pass->rp, pass->fb, pass->full_pipe, pass->full_set, pass->w, pass->h);
        const VkImageView views[VK_LT_CHECK_IMAGES] = { s_lt.check_img[0].view, s_lt.check_img[1].view,
                                                        pass->out_view[0], pass->out_view[1] };
        vk_lt_write_check_set(slot->check_set[pass->ring], views);
        vk_lt_record_check(slot->check_set[pass->ring], pass->w, pass->h);
    }
    vk_lt_record_publish(set, pass->w, pass->h, tiles_x);
    if (slot->recorded < pass->ring + 1u) slot->recorded = pass->ring + 1u;
    return 0;
}

static void vk_lt_report(void)
{
    const vk_lt_totals* const w = &s_lt.window;
    const double tiles = (double)(w->tiles ? w->tiles : 1u);
    VK_LOG("engine: [light-tiles] mode=%d passes=%llu frames=%u tiles=%llu avg_lights_per_tile=%.2f max_lights_per_tile=%u "
           "effective_avg=%.2f overflow_tiles=%llu unbounded_tiles=%llu empty_tiles=%llu sky_tiles=%llu depth_px=%llu "
           "full_loop_lights=%.1f compared_px=%llu lit_px_full=%llu lit_px_tiled=%llu mismatched_px=%llu (diffuse %llu specular %llu) "
           "total_mismatched_px=%llu\n",
           s_lt.mode, w->passes, (unsigned)(s_vk.presented - s_lt.window_first_frame), w->tiles,
           (double)w->list_sum / (double)(w->listed ? w->listed : 1u), (unsigned)w->list_max,
           (double)w->effective_sum / tiles, w->overflow, w->unbounded, w->empty, w->sky_tiles, w->depth_pixels,
           (double)w->lights / (double)(w->passes ? w->passes : 1u),
           vk_lt_checks() ? w->pixels : 0ull, w->full_lit_pixels, w->tiled_lit_pixels, w->mismatch_diffuse + w->mismatch_specular, w->mismatch_diffuse, w->mismatch_specular,
           s_lt.lifetime.mismatch_diffuse + s_lt.lifetime.mismatch_specular);
    memset(&s_lt.window, 0, sizeof s_lt.window);
    s_lt.window_first_frame = s_vk.presented;
}

static void vk_lt_fold(vk_lt_totals* t, const u32* entry)
{
    const unsigned long long tiles = entry[VK_LT_STAT_TILES], listed = entry[VK_LT_STAT_LISTED_TILES];
    t->passes++;
    t->tiles += tiles;
    t->listed += listed;
    t->list_sum += entry[VK_LT_STAT_LIST_SUM];
    t->effective_sum += entry[VK_LT_STAT_LIST_SUM] + (tiles - listed) * entry[VK_LT_STAT_LIGHTS];
    if (entry[VK_LT_STAT_LIST_MAX] > t->list_max) t->list_max = entry[VK_LT_STAT_LIST_MAX];
    t->overflow += entry[VK_LT_STAT_OVERFLOW_TILES];
    t->unbounded += entry[VK_LT_STAT_UNBOUNDED_TILES];
    t->empty += entry[VK_LT_STAT_EMPTY_TILES];
    t->lights += entry[VK_LT_STAT_LIGHTS];
    t->pixels += entry[VK_LT_STAT_PIXELS];
    t->mismatch_diffuse += entry[VK_LT_STAT_MISMATCH_DIFFUSE];
    t->mismatch_specular += entry[VK_LT_STAT_MISMATCH_SPECULAR];
    t->sky_tiles += entry[VK_LT_STAT_SKY_TILES];
    t->depth_pixels += entry[VK_LT_STAT_DEPTH_PIXELS];
    t->full_lit_pixels += entry[VK_LT_STAT_FULL_LIT_PIXELS];
    t->tiled_lit_pixels += entry[VK_LT_STAT_TILED_LIT_PIXELS];
}

/* vk_batch_completed: the fence of slot s_fif_cur has been waited for. */
static __attribute__((noinline)) void vk_lt_collect(void)
{
    if (!s_lt.ready) return;
    vk_lt_slot* const slot = &s_lt.slot[s_fif_cur];
    for (u32 e = 0; e < slot->recorded; e++) {
        const u32* const entry = (const u32*)((const u8*)slot->host.ptr + (size_t)e * VK_LT_STAT_BYTES);
        vk_lt_fold(&s_lt.window, entry);
        vk_lt_fold(&s_lt.lifetime, entry);
        if (s_lt.window.passes >= VK_LT_REPORT_EVERY) vk_lt_report();
    }
    slot->recorded = 0;
}

/* The present's submit failed: the batch of slot s_fif_cur never runs. */
static __attribute__((noinline)) void vk_lt_abort(void)
{
    if (s_lt.ready) s_lt.slot[s_fif_cur].recorded = 0;
}

/* The device is idle (rsx_vulkan_backend_shutdown). */
static __attribute__((noinline)) void vk_lt_shutdown(void)
{
    if (s_lt.ready && s_lt.window.passes) vk_lt_report();
    if (s_lt.check_fb) pvkDestroyFramebuffer(s_vk.device, s_lt.check_fb, NULL);
    for (u32 k = 0; k < 2; k++) vk_destroy_image(&s_lt.check_img[k]);
    vk_lt_release_objects();
    memset(&s_lt, 0, sizeof s_lt);
    s_lt.mode = -1;
}
