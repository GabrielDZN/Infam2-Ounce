/*
 * ps3recomp - (const-gpu, 2026-12-17) the vertex-shader constant windows, written by the GPU (PS3_VK_CONST_GPU=1; =2 verifies).
 *
 * Included once by rsx_vulkan_backend.c, after vk_edge_gpu.inc. Without the variable nothing here runs: s_vkcg.on stays 0, the
 * uniform arena keeps its usage, no window buffer exists, vk_cg_serve_window returns 0 at once and every submit is what it was.
 *
 * A batched draw's window in the uniform arena holds the vertex rows its program reads, the viewport tail and the fragment bytes.
 * In this mode the rows and the tail are not copied into the uniform arena. They are a record in a list (rsx_const_gpu.h): the
 * rows of the window that differ from the mirror go to a log, the record names the window's offset, rows and tail, and every 128
 * records a snapshot of the mirror starts a chunk. At the submit vk_cg_pre records one compute dispatch into the slot's own
 * command buffer, which goes first in the same vkQueueSubmit: workgroup c replays chunk c (const_replay.comp, embedded as
 * const_replay_spv.h) and writes each window's rows and tail into the WINDOW BUFFER, then a barrier makes the writes visible to
 * the vertex shader.
 *
 *  - The window buffer (s_batch.cgarena, parked per frame slot as the arenas are) has its own memory, the size of the uniform
 *    arena, and the arena's offsets: the window the uniform arena reserved at X lives at X in it. The CPU never writes it and maps
 *    it only to read (verify mode), so no page of it is both CPU-written and GPU-written. It is made and destroyed with the
 *    uniform arena (vk_batch_arena); a draw whose window it holds binds it as the vertex constant block (binding 0 of the set,
 *    vk_cg_batch_set); the fragment bytes stay CPU copies in the uniform arena (binding 1).
 *  - A window the list cannot take (full list, a layout the shader does not serve, no window buffer) is copied by the CPU into
 *    the uniform arena as before, the draw binds the arena as its vertex constant block, and the reason is counted (the [const-gpu]
 *    line). s_cm.vs_gpu remembers which buffer a reusable window is in.
 *  - Every CPU reader of a window's rows reads the engine's rows instead, or is off while s_vkcg.on: the byte-compare reuse of the
 *    last window (PS3RECOMP_VK_CONST_BYTE_REUSE) and the row compare of PS3RECOMP_VK_SPARSE_VERIFY are off (vk_byte_reuse_on,
 *    vk_previous_vs_rows_equal, vk_sparse_note); the shadow-instance join takes its packed rows from the engine's file and
 *    binds a set naming the uniform arena for the packed rows it writes (vk_shadow_instances.inc). A failed init leaves
 *    s_vkcg.on 0 and every one of these as in 246g.
 *  - Slot lifetime as the Edge slots: the slot's previous submission has completed when its buffers are written again (a flush
 *    waits for its own; a frame slot is waited for when it comes round).
 *  - A recorded list that is dropped (recording abandoned, arena destroyed, dispatch not recorded) also forgets the reusable
 *    windows (s_cm.vs_ok = 0), so no later draw binds a window nothing wrote.
 *  - PS3_VK_CONST_GPU=2: the CPU also keeps the rows and tail of every record as a reference. A GPU fill dispatch (the shader's
 *    second mode) first poisons the part of the window buffer the records write, and after the submit's fence every GPU-written
 *    byte is compared with the reference (first 16 mismatches logged).
 *  - The window buffer is capped (PS3_VK_CONST_GPU_WINDOW_MB, 32 MB a frame slot): the uniform arena may grow past it, and a window
 *    that does not lie wholly inside the buffer (with the vertex block's whole bound range) is copied by the CPU as before
 *    (counted as "window"). The GPU memory the mode takes stays bounded, so a refused growth of another arena is not its doing.
 *  - A slot whose list is still on the GPU takes no new window ("busy": the pending and submitted lists share one meta buffer).
 *    The shader bounds every read of the list by the counts it is given (log entries, span words) and every write by the buffer.
 *  - A dispatch that cannot be recorded (vk_cg_pre) is replayed by the CPU into the window buffer instead (rcg_replay_on_cpu), so
 *    the submit's draws still read the constants they were recorded with; a submit that fails after the dispatch was recorded
 *    drops the list (vk_cg_abort).
 *  - PS3_VK_CONST_GPU_DIAG=1|2 (read in vk_cg_init only; default 0, normal) tells a plumbing fault from a fault in the visibility of
 *    GPU-written memory. 1: as PS3_VK_CONST_GPU=1 (the same binding of the window buffer as the vertex block, the same offsets, the
 *    same sets and memo) except that the CPU writes each window's rows and tail into the window buffer through its mapping at the
 *    serve (rcg_window_write); no record, no dispatch. 2: the same CPU write, and the normal records and dispatch on top, which
 *    must write the bytes already there. A diagnostic forces the mode to 1 (no reference, no fill).
 */
#include "rsx_const_gpu.h"
#include "const_replay_spv.h"

_Static_assert(VK_FIF_MAX <= RCG_SLOTS, "one constant-window list per frame slot");

enum {
    VK_CG_RECORDS = 8192, VK_CG_SPAN_WORDS = 131072, VK_CG_LOG_ROWS = 131072,
    VK_CG_BINDINGS = 2, VK_CG_META_BINDING = 0, VK_CG_WINDOW_BINDING = 1,
    VK_CG_REPORT_FRAMES = 600,
    VK_CG_QUEUE_FAMILIES = 64,
    VK_CG_ENV_MAX = 1 << 24,
    VK_CG_FILL_GROUPS = 256,
    VK_CG_WINDOW_BUFFER_LOG_MAX = 16,
    VK_CG_WINDOW_MB_DEFAULT = 32,
    VK_CG_BYTES_PER_MB_SHIFT = 20
};


typedef struct {
    vk_buffer meta;               /* the list's regions, in rcg_layout order */
    VkCommandBuffer cb;
    VkDescriptorSet set;
    VkBuffer window_buffer;       /* the window buffer binding 1 names (VK_NULL_HANDLE: write it at the next dispatch) */
    VkDeviceSize window_range;
    u32 dispatches_in_cb;         /* the dispatches the command buffer carries (read by the thread that submits it) */
} vk_cg_slot;

static struct {
    int on;
    int diag;                     /* PS3_VK_CONST_GPU_DIAG, read once in vk_cg_init */
    VkDeviceSize window_cap_bytes;
    unsigned long long diag_windows;
    unsigned long long cbs_recorded, dispatches_recorded, dispatches_submitted, submits_with_dispatch[VK_CG_PATHS];
    rcg_layout layout;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout pl;
    VkPipeline pipe;
    VkDescriptorPool dpool;
    vk_cg_slot s[VK_FIF_MAX];
    unsigned long long frames, pre_failed, mismatches_logged, window_buffers_made, window_buffers_failed;
    rcg_host host;
} s_vkcg;

/* the window buffer: storage (the dispatch writes it) and uniform (the vertex shader reads it as its constant block) */
static VkBufferUsageFlags vk_cg_window_buffer_usage(void)
{
    return VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
}

static u32 vk_cg_env_u32(const char* name, u32 fallback)
{
    const char* e = getenv(name);
    if (!e || !*e) return fallback;
    const long v = strtol(e, NULL, 10);
    return v < 1 ? 1u : v > VK_CG_ENV_MAX ? (u32)VK_CG_ENV_MAX : (u32)v;
}

static int vk_cg_diag_from_env(void);       /* defined with the serve code below, which the window test compiles */
static const char* vk_cg_diag_name(int diag);

static void vk_cg_shutdown(void)
{
    if (!s_vk.device) return;
    s_vkcg.on = 0;
    for (u32 k = 0; k < VK_FIF_MAX; k++) {
        vk_cg_slot* S = &s_vkcg.s[k];
        vk_destroy_idle_buffer(&S->meta);
        S->cb = VK_NULL_HANDLE;         /* the command pool's: freed with it */
        S->set = VK_NULL_HANDLE;        /* the descriptor pool's */
        S->window_buffer = VK_NULL_HANDLE;
    }
    if (s_vkcg.dpool) pvkDestroyDescriptorPool(s_vk.device, s_vkcg.dpool, NULL);
    if (s_vkcg.pipe) pvkDestroyPipeline(s_vk.device, s_vkcg.pipe, NULL);
    if (s_vkcg.pl) pvkDestroyPipelineLayout(s_vk.device, s_vkcg.pl, NULL);
    if (s_vkcg.dsl) pvkDestroyDescriptorSetLayout(s_vk.device, s_vkcg.dsl, NULL);
    s_vkcg.dpool = VK_NULL_HANDLE; s_vkcg.pipe = VK_NULL_HANDLE; s_vkcg.pl = VK_NULL_HANDLE; s_vkcg.dsl = VK_NULL_HANDLE;
    rcg_host_release(&s_vkcg.host);
}

static int vk_cg_queue_can_compute(void)
{
    VkQueueFamilyProperties families[VK_CG_QUEUE_FAMILIES];
    u32 n = VK_CG_QUEUE_FAMILIES;
    pvkGetPhysicalDeviceQueueFamilyProperties(s_vk.phys, &n, families);
    return s_vk.queue_family < n && (families[s_vk.queue_family].queueFlags & VK_QUEUE_COMPUTE_BIT);
}

static void vk_cg_init(void)
{
    const int requested_mode = rcg_env_mode();
    if (!requested_mode) return;
    const int diag = vk_cg_diag_from_env();
    const int mode = diag ? RCG_MODE_ON : requested_mode;
    if (!vk_cg_queue_can_compute()) { VK_LOG("const-gpu: off -- the graphics queue family has no compute\n"); return; }
    VkPhysicalDeviceProperties pp;
    pvkGetPhysicalDeviceProperties(s_vk.phys, &pp);
    const u32 records = vk_cg_env_u32("PS3_VK_CONST_GPU_RECORDS", VK_CG_RECORDS);
    const u32 log_rows = vk_cg_env_u32("PS3_VK_CONST_GPU_LOG_ROWS", VK_CG_LOG_ROWS);
    if (!rcg_layout_make(&s_vkcg.layout, records, VK_CG_SPAN_WORDS, log_rows)) { VK_LOG("const-gpu: off -- bad list sizes\n"); return; }
    const VkDeviceSize meta_bytes = (VkDeviceSize)s_vkcg.layout.total_words * sizeof(u32);
    if (pp.limits.maxComputeWorkGroupSize[0] < RCG_WORKGROUP_THREADS || pp.limits.maxComputeSharedMemorySize < RCG_SHARED_BYTES ||
        pp.limits.maxPushConstantsSize < RCG_PUSH_WORDS * sizeof(u32) || pp.limits.maxStorageBufferRange < meta_bytes ||
        pp.limits.maxComputeWorkGroupCount[0] < s_vkcg.layout.snapshot_cap || pp.limits.maxComputeWorkGroupCount[0] < VK_CG_FILL_GROUPS) {
        VK_LOG("const-gpu: off -- the device's compute limits are below what the dispatch needs\n");
        return;
    }
    s_vkcg.host.mode = mode;
    s_vkcg.host.arena_limit = pp.limits.maxStorageBufferRange;
    s_vkcg.diag = diag;
    s_vkcg.window_cap_bytes = (VkDeviceSize)vk_cg_env_u32("PS3_VK_CONST_GPU_WINDOW_MB", VK_CG_WINDOW_MB_DEFAULT) << VK_CG_BYTES_PER_MB_SHIFT;

    VkDescriptorSetLayoutBinding b[VK_CG_BINDINGS];
    for (u32 i = 0; i < VK_CG_BINDINGS; i++)
        b[i] = (VkDescriptorSetLayoutBinding){ i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                            .bindingCount = VK_CG_BINDINGS, .pBindings = b };
    if (pvkCreateDescriptorSetLayout(s_vk.device, &dli, NULL, &s_vkcg.dsl) != VK_SUCCESS) goto fail;
    VkPushConstantRange pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, RCG_PUSH_WORDS * sizeof(u32) };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .setLayoutCount = 1, .pSetLayouts = &s_vkcg.dsl,
                                       .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr };
    if (pvkCreatePipelineLayout(s_vk.device, &pli, NULL, &s_vkcg.pl) != VK_SUCCESS) goto fail;
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = sizeof k_const_replay_spv, .pCode = k_const_replay_spv };
    VkShaderModule sm;
    if (pvkCreateShaderModule(s_vk.device, &smi, NULL, &sm) != VK_SUCCESS) goto fail;
    VkComputePipelineCreateInfo cpi = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .module = sm, .pName = "main" },
        .layout = s_vkcg.pl };
    const VkResult pr = pvkCreateComputePipelines(s_vk.device, VK_NULL_HANDLE, 1, &cpi, NULL, &s_vkcg.pipe);
    pvkDestroyShaderModule(s_vk.device, sm, NULL);
    if (pr != VK_SUCCESS) goto fail;
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_CG_BINDINGS * VK_FIF_MAX };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .maxSets = VK_FIF_MAX, .poolSizeCount = 1, .pPoolSizes = &ps };
    if (pvkCreateDescriptorPool(s_vk.device, &dpi, NULL, &s_vkcg.dpool) != VK_SUCCESS) goto fail;
    for (u32 k = 0; k < VK_FIF_MAX; k++) {
        vk_cg_slot* S = &s_vkcg.s[k];
        if (vk_create_host_buffer(&S->meta, meta_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) || !S->meta.coherent) goto fail;
        memset(S->meta.ptr, 0, (size_t)meta_bytes);
        rcg_list_attach(&s_vkcg.host.slot[k].pending, (u32*)S->meta.ptr, &s_vkcg.layout);
        rcg_list_attach(&s_vkcg.host.slot[k].submitted, (u32*)S->meta.ptr, &s_vkcg.layout);
        VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = s_vk.pool,
                                            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
        if (pvkAllocateCommandBuffers(s_vk.device, &cai, &S->cb) != VK_SUCCESS) goto fail;
        VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                            .descriptorPool = s_vkcg.dpool, .descriptorSetCount = 1, .pSetLayouts = &s_vkcg.dsl };
        if (pvkAllocateDescriptorSets(s_vk.device, &dai, &S->set) != VK_SUCCESS) goto fail;
        /* the window-buffer binding at the first dispatch (vk_cg_pre): the buffers come with the uniform arenas and may be remade */
        const VkDescriptorBufferInfo bi = { S->meta.buf, 0, VK_WHOLE_SIZE };
        const VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = S->set,
                                         .dstBinding = VK_CG_META_BINDING, .descriptorCount = 1,
                                         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi };
        pvkUpdateDescriptorSets(s_vk.device, 1, &w, 0, NULL);
    }
    s_vkcg.on = 1;
    VK_LOG("const-gpu: on (%s) -- vertex constant windows (rows and viewport tail) written by a compute dispatch into the window buffer "
           "(a STORAGE|UNIFORM host-coherent buffer at the uniform arena's offsets, up to %llu MB, one per frame slot, made with each uniform arena, "
           "written by the CPU only in a diagnostic; its size and memory flags are logged when it is made); %u records, %u log rows, %.1f MB of list a slot; "
           "diag=%d (%s)\n",
           mode == RCG_MODE_VERIFY ? "verify: the CPU keeps a reference and every window is compared" : "PS3_VK_CONST_GPU=1",
           (unsigned long long)(s_vkcg.window_cap_bytes >> VK_CG_BYTES_PER_MB_SHIFT),
           records, log_rows, (double)meta_bytes / (double)(1 << 20), diag, vk_cg_diag_name(diag));
    return;
fail:
    VK_LOG("const-gpu: off -- its setup failed\n");
    vk_cg_shutdown();
}

/* The uniform arena of the active frame slot was just made, `arena_size` bytes: its window buffer is made at the same offsets, up to
 * the cap (a window beyond it is copied by the CPU: the "window" fallback). A buffer that cannot be made leaves the slot with none,
 * and every window of it is copied into the uniform arena (counted as the "arena" fallback). */
static void vk_cg_make_window_buffer(VkDeviceSize arena_size)
{
    if (!s_vkcg.on) return;
    const VkDeviceSize size = arena_size < s_vkcg.window_cap_bytes ? arena_size : s_vkcg.window_cap_bytes;
    vk_buffer* window = &s_batch.cgarena;
    vk_destroy_buffer(window);
    if (vk_create_host_buffer(window, size, vk_cg_window_buffer_usage()) || !window->coherent) {
        vk_destroy_idle_buffer(window);
        if (s_vkcg.window_buffers_failed++ < VK_CG_WINDOW_BUFFER_LOG_MAX)
            VK_LOG("[const-gpu] window buffer of slot %u could not be made (%llu MB, host-coherent): its windows are copied by the CPU\n",
                   s_fif_cur, (unsigned long long)(size >> 20));
        return;
    }
    if (s_vkcg.window_buffers_made++ < VK_CG_WINDOW_BUFFER_LOG_MAX) {
        const VkMemoryPropertyFlags f = window->mem_flags;
        VK_LOG("[const-gpu] window buffer (the vertex constant windows the GPU writes, the uniform arena's layout) slot=%u size=%llu MB "
               "usage=0x%x memory flags=0x%x (%s%s%s%s) mapped for verify reads and diagnostic writes only\n",
               s_fif_cur, (unsigned long long)(size >> 20), (unsigned)window->usage, (unsigned)f,
               f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ? "device-local " : "", f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT ? "host-visible " : "",
               f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT ? "host-coherent " : "", f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? "host-cached" : "");
    }
}

/* the vertex constant block of a draw: the window buffer when its window was written by the dispatch, else the uniform arena
 * (the CPU-copied window); the fragment bytes are in the uniform arena either way. Out of line: vk_eng_batch_set stays inlined once. */
static __attribute__((noinline)) VkDescriptorSet vk_cg_batch_set(int vertex_window_is_gpu_written)
{
    return vk_eng_batch_set(vertex_window_is_gpu_written ? s_batch.cgarena.buf : s_batch.uarena.buf, s_batch.uarena.buf);
}

/* CG-SERVE-BEGIN: what vk_eng_cwin and the abandoned-recording path call (tests/test_vk_const_gpu_window.py compiles this text) */

/* The values of PS3_VK_CONST_GPU_DIAG (VK_CG_DIAG_OFF: the mode as it is). */
enum { VK_CG_DIAG_OFF = 0, VK_CG_DIAG_CPU_WRITE = 1, VK_CG_DIAG_CPU_WRITE_AND_DISPATCH = 2 };

static int vk_cg_diag_from_env(void)
{
    const char* e = getenv("PS3_VK_CONST_GPU_DIAG");
    if (e && e[0] == '1' && !e[1]) return VK_CG_DIAG_CPU_WRITE;
    if (e && e[0] == '2' && !e[1]) return VK_CG_DIAG_CPU_WRITE_AND_DISPATCH;
    return VK_CG_DIAG_OFF;
}

static const char* vk_cg_diag_name(int diag)
{
    return diag == VK_CG_DIAG_CPU_WRITE ? "the CPU writes the windows, no dispatch"
         : diag == VK_CG_DIAG_CPU_WRITE_AND_DISPATCH ? "the CPU writes the windows and the dispatch runs on top" : "off";
}

/* 1 while the compute pass writes the vertex constant windows (the gate of every other behaviour of this mode) */
static int vk_cg_active(void) { return s_vkcg.on; }

/* the bytes of the window buffer the dispatch can address */
static VkDeviceSize vk_cg_window_range(void)
{
    const VkDeviceSize range = s_batch.cgarena.size < s_vkcg.host.arena_limit ? s_batch.cgarena.size : s_vkcg.host.arena_limit;
    return range & ~(VkDeviceSize)3;
}

/* No later draw may reuse a window that was recorded and then lost. */
static void vk_cg_forget_windows(void)
{
    s_cm.vs_ok = 0;
}

static inline const rsx_constant_plan* vk_cg_sparse_plan(void)
{
#ifdef __SWITCH__
    return s_e2.vs_sparse.count ? &s_e2.vs_sparse : NULL;
#else
    return NULL;
#endif
}

/* PS3_VK_CONST_GPU_DIAG: the CPU writes the window into the window buffer itself, where the dispatch would. 1: that is all (the window
 * is the draw's as if recorded, nothing is recorded). 2: the window is also recorded, so that the dispatch writes it again. */
static int vk_cg_diag_serve(const rcg_window* w)
{
    rcg_host* host = &s_vkcg.host;
    if (!s_batch.cgarena.ptr) { host->count.fallbacks[RCG_NO_ARENA]++; return 0; }
    const rcg_outcome written = rcg_window_write((u8*)s_batch.cgarena.ptr, s_batch.cgarena.size, w);
    if (written != RCG_RECORDED) {
        if (written == RCG_EMPTY) host->count.empty_windows++;
        else host->count.fallbacks[written]++;
        return 0;
    }
    s_vkcg.diag_windows++;
    if (s_vkcg.diag == VK_CG_DIAG_CPU_WRITE) return 1;
    return rcg_host_serve(host, s_fif_cur, w) == RCG_RECORDED;
}

/* 1: the window's rows and tail are the compute pass's (the draw binds the window buffer); 0: the caller copies them into the uniform
 * arena (the draw binds that). `base`: the window's offset, the same in both buffers. */
static int vk_cg_serve_window(VkDeviceSize base)
{
    if (!s_vkcg.on) return 0;
    rcg_host* host = &s_vkcg.host;
    /* a dry run cannot take back a served window: every verify keeps the block with the CPU */
    if (s_fdb.verify || s_fdb.stream >= 2) { host->count.fallbacks[RCG_VERIFY_FASTDRAW]++; return 0; }
    if (!s_e2.vs_rows) { host->count.fallbacks[RCG_BAD_ROWS]++; return 0; }
    if (!s_batch.cgarena.buf) { host->count.fallbacks[RCG_NO_ARENA]++; return 0; }
    /* the draw binds the vertex block's whole range at this offset, which the window buffer (capped below the arena) must hold */
    if (base > s_batch.cgarena.size || s_e2.vs_bytes > s_batch.cgarena.size - base) { host->count.fallbacks[RCG_BAD_WINDOW]++; return 0; }
    const VkDeviceSize range = vk_cg_window_range();
    const rcg_window w = { s_e2.vs_rows, s_e2.vs_first, s_e2.vs_count, vk_cg_sparse_plan(),
                           s_e2.vs_tail, s_e2.vs_tail_off, s_e2.vs_tail_bytes,
                           base > UINT32_MAX ? UINT32_MAX : (u32)base, range > UINT32_MAX ? UINT32_MAX : (u32)range };
    if (s_vkcg.diag) return vk_cg_diag_serve(&w);
    return rcg_host_serve(host, s_fif_cur, &w) == RCG_RECORDED;
}

/* a draw that copies the whole constant file (no row range): no window to hand over */
static inline void vk_cg_note_unranged(void)
{
    if (s_vkcg.on) s_vkcg.host.count.fallbacks[RCG_UNRANGED]++;
}

/* The slot's recording was abandoned (vk_abort_recording): nothing of it will be submitted or waited for, and no later draw may bind
 * a window of it. */
static void vk_cg_abort(void)
{
    if (!s_vkcg.on) return;
    rcg_host_drop_pending(&s_vkcg.host, s_fif_cur);
    rcg_host_drop_submitted(&s_vkcg.host, s_fif_cur);
    vk_cg_forget_windows();
}

/* The slot's submitted list has no dispatch (it could not be recorded): the CPU writes the list's windows into the window buffer, so
 * the submit's draws read what they were recorded with. 0: it could not (no mapping), and the caller drops the list. The slot's
 * previous submission has completed, so nothing reads the buffer meanwhile. */
static int vk_cg_replay_on_cpu(const rcg_list* list)
{
    if (!s_batch.cgarena.ptr) return 0;
    rcg_replay_on_cpu(list, (u8*)s_batch.cgarena.ptr, vk_cg_window_range());
    s_vkcg.host.count.cpu_replays++;
    return 1;
}
/* CG-SERVE-END */

/* The frame slot's uniform arena was destroyed (vk_batch_arena, after its flush and the waits): windows still waiting for a submit
 * name memory that is gone, the window buffer goes with the arena, and binding 1 of the slot's set names the old buffer (a new buffer
 * may get its handle back). */
static void vk_cg_arena_gone(void)
{
    if (!s_vkcg.on) return;
    s_vkcg.s[s_fif_cur].window_buffer = VK_NULL_HANDLE;
    rcg_host_drop_pending(&s_vkcg.host, s_fif_cur);
    rcg_host_drop_submitted(&s_vkcg.host, s_fif_cur);   /* verify reads the mapping this destroys */
    vk_cg_forget_windows();
    vk_destroy_buffer(&s_batch.cgarena);
}

/* One dispatch of the pass, with the push constants it takes. */
static void vk_cg_record_dispatch(VkCommandBuffer cb, const u32 push[RCG_PUSH_WORDS], u32 groups, u32* dispatches_in_cb)
{
    (pvkCmdPushConstants)(cb, s_vkcg.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, RCG_PUSH_WORDS * sizeof(u32), push);
    (pvkCmdDispatch)(cb, groups, 1, 1);
    ++*dispatches_in_cb;
}

/* The frame slot's command buffer is about to be submitted: the windows recorded since the last submit are replayed into the
 * window buffer by a dispatch recorded into the slot's own command buffer, which goes first (VK_NULL_HANDLE: none). Recorded
 * through the raw entry points, as vk_eg_pre: nothing here belongs to the frame's command buffer. */
static VkCommandBuffer vk_cg_pre(void)
{
    if (!s_vkcg.on) return VK_NULL_HANDLE;
    const u32 slot = s_fif_cur;
    vk_cg_slot* S = &s_vkcg.s[slot];
    const vk_buffer* window = &s_batch.cgarena;
    if (!rcg_host_submit(&s_vkcg.host, slot, (const u8*)window->ptr, window->size)) return VK_NULL_HANDLE;
    const rcg_list* list = &s_vkcg.host.slot[slot].submitted;
    if (!window->buf || !(window->usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) goto failed;
    const VkDeviceSize range = vk_cg_window_range();
    if (S->window_buffer != window->buf || S->window_range != range) {
        const VkDescriptorBufferInfo bi = { window->buf, 0, range };
        const VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = S->set,
                                         .dstBinding = VK_CG_WINDOW_BINDING, .descriptorCount = 1,
                                         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi };
        pvkUpdateDescriptorSets(s_vk.device, 1, &w, 0, NULL);
        S->window_buffer = window->buf; S->window_range = range;
    }
    const VkCommandBufferBeginInfo cbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                           .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    u32 dispatches_in_cb = 0;
    if ((pvkResetCommandBuffer)(S->cb, 0) != VK_SUCCESS || (pvkBeginCommandBuffer)(S->cb, &cbi) != VK_SUCCESS) goto failed;
    (pvkCmdBindPipeline)(S->cb, VK_PIPELINE_BIND_POINT_COMPUTE, s_vkcg.pipe);
    (pvkCmdBindDescriptorSets)(S->cb, VK_PIPELINE_BIND_POINT_COMPUTE, s_vkcg.pl, 0, 1, &S->set, 0, NULL);
    if (s_vkcg.host.mode == RCG_MODE_VERIFY) {
        const u32 words = rcg_host_submitted_words(&s_vkcg.host, slot);
        u32 fill[RCG_PUSH_WORDS];
        rcg_fill_push_constants(fill, words < (u32)(range / 4) ? words : (u32)(range / 4));
        vk_cg_record_dispatch(S->cb, fill, VK_CG_FILL_GROUPS, &dispatches_in_cb);
        const VkMemoryBarrier poisoned = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                           .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT };
        (pvkCmdPipelineBarrier)(S->cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &poisoned, 0, NULL, 0, NULL);
    }
    u32 push[RCG_PUSH_WORDS];
    rcg_push_constants(push, list, &s_vkcg.layout);
    vk_cg_record_dispatch(S->cb, push, rcg_chunk_count(list), &dispatches_in_cb);
    {
        VkPipelineStageFlags readers = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        VkAccessFlags access = VK_ACCESS_UNIFORM_READ_BIT;
        if (s_vkcg.host.mode == RCG_MODE_VERIFY) { readers |= VK_PIPELINE_STAGE_HOST_BIT; access |= VK_ACCESS_HOST_READ_BIT; }
        const VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                     .dstAccessMask = access };
        (pvkCmdPipelineBarrier)(S->cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, readers, 0, 1, &mb, 0, NULL, 0, NULL);
    }
    if ((pvkEndCommandBuffer)(S->cb) != VK_SUCCESS) goto failed;
    __atomic_store_n(&S->dispatches_in_cb, dispatches_in_cb, __ATOMIC_RELAXED);
    s_vkcg.cbs_recorded++;
    s_vkcg.dispatches_recorded += dispatches_in_cb;
    return S->cb;
failed:
    {
        const int replayed = vk_cg_replay_on_cpu(list);
        if (!replayed) {
            rcg_host_drop_submitted(&s_vkcg.host, slot);
            vk_cg_forget_windows();
        }
        if (!s_vkcg.pre_failed++)
            VK_LOG("const-gpu: the dispatch could not be recorded (%s)\n",
                   replayed ? "the CPU wrote this submit's windows instead" : "the draws of this submit read vertex constants nothing wrote");
    }
    return VK_NULL_HANDLE;
}

static const char* const k_vk_cg_path_names[VK_CG_PATHS] = { "flush", "present", "present-async" };

/* The submit that carries `cg` (what vk_cg_pre returned for it) has been accepted by the queue, on `path`. May run on the recording
 * worker (the asynchronous present), hence the atomics. */
static void vk_cg_note_submitted(VkCommandBuffer cg, unsigned path)
{
    if (!cg || path >= VK_CG_PATHS) return;
    for (u32 k = 0; k < VK_FIF_MAX; k++) {
        if (s_vkcg.s[k].cb != cg) continue;
        const u32 dispatches = __atomic_load_n(&s_vkcg.s[k].dispatches_in_cb, __ATOMIC_RELAXED);
        __atomic_fetch_add(&s_vkcg.dispatches_submitted, dispatches, __ATOMIC_RELAXED);
        if (!__atomic_fetch_add(&s_vkcg.submits_with_dispatch[path], 1, __ATOMIC_RELAXED))
            VK_LOG("[const-gpu] the first submit that carries a dispatch, on the %s path: slot %u, %u dispatches\n", k_vk_cg_path_names[path], k, dispatches);
        return;
    }
}

static void vk_cg_log_mismatches(const rcg_verify_result* v)
{
    for (u32 i = 0; i < v->reported && s_vkcg.mismatches_logged < RCG_REPORT_MAX; i++, s_vkcg.mismatches_logged++) {
        const rcg_mismatch* m = &v->first[i];
        u32 want[4], got[4];
        memcpy(want, m->expected, sizeof want); memcpy(got, m->actual, sizeof got);
        VK_LOG("const-gpu VERIFY mismatch %llu: record %u %s %u window %u: expected %08x %08x %08x %08x got %08x %08x %08x %08x\n",
               s_vkcg.mismatches_logged + 1, m->record, m->row == RCG_TAIL_REPORT_ROW ? "tail, row" : "row",
               m->row == RCG_TAIL_REPORT_ROW ? 0u : m->row, m->window_offset,
               want[0], want[1], want[2], want[3], got[0], got[1], got[2], got[3]);
    }
}

/* The fence of the slot's last submit has been waited for (the flush's, the frame slot's turn, the synchronous present's): in
 * verify mode every window the dispatch wrote is compared with the CPU's rows. */
static void vk_cg_complete(void)
{
    if (!s_vkcg.on) return;
    rcg_verify_result v;
    const u32 windows = rcg_host_complete(&s_vkcg.host, s_fif_cur, &v);
    if (windows && v.bad_rows) vk_cg_log_mismatches(&v);
}

/* A new renderer frame: every VK_CG_REPORT_FRAMES, the [const-gpu] line. */
static void vk_cg_frame(void)
{
    if (!s_vkcg.on || ++s_vkcg.frames % VK_CG_REPORT_FRAMES) return;
    const rcg_counters* c = &s_vkcg.host.count;
    unsigned long long submits_with_dispatch[VK_CG_PATHS];
    for (u32 path = 0; path < VK_CG_PATHS; path++) submits_with_dispatch[path] = __atomic_load_n(&s_vkcg.submits_with_dispatch[path], __ATOMIC_RELAXED);
    char reasons[192];
    size_t n = 0;
    unsigned long long fallbacks = 0;
    reasons[0] = 0;
    for (u32 o = RCG_NO_RECORD_ROOM; o < RCG_OUTCOMES; o++) {
        fallbacks += c->fallbacks[o];
        if (c->fallbacks[o] && n < sizeof reasons)
            n += (size_t)snprintf(reasons + n, sizeof reasons - n, "%s%s=%llu", n ? "," : "", rcg_outcome_name((rcg_outcome)o), c->fallbacks[o]);
    }
    VK_LOG("[const-gpu] frame=%llu mode=%d records=%llu log_rows=%llu snapshots=%llu dispatches=%llu workgroups=%llu "
           "empty=%llu fallbacks=%llu (%s) dropped=%llu verified_windows=%llu verified_rows=%llu mismatched_windows=%llu mismatched_rows=%llu cpu_replays=%llu "
           "window_buffer_mb=%llu window_buffers_made=%llu window_buffers_failed=%llu pre_failed=%llu diag=%d diag_windows=%llu "
           "cbs_recorded=%llu dispatches_recorded=%llu submits_with_dispatch=%llu (flush=%llu present=%llu present_async=%llu) dispatches_submitted=%llu\n",
           s_vkcg.frames, s_vkcg.host.mode, c->records, c->log_rows, c->snapshots, c->dispatches, c->workgroups,
           c->empty_windows, fallbacks, reasons, c->dropped_records, c->verified_windows, c->verified_rows,
           c->mismatched_windows, c->mismatched_rows, c->cpu_replays,
           (unsigned long long)(s_batch.cgarena.size >> VK_CG_BYTES_PER_MB_SHIFT), s_vkcg.window_buffers_made, s_vkcg.window_buffers_failed,
           s_vkcg.pre_failed, s_vkcg.diag, s_vkcg.diag_windows, s_vkcg.cbs_recorded, s_vkcg.dispatches_recorded,
           submits_with_dispatch[VK_CG_PATH_FLUSH] + submits_with_dispatch[VK_CG_PATH_PRESENT] + submits_with_dispatch[VK_CG_PATH_PRESENT_ASYNC],
           submits_with_dispatch[VK_CG_PATH_FLUSH], submits_with_dispatch[VK_CG_PATH_PRESENT], submits_with_dispatch[VK_CG_PATH_PRESENT_ASYNC],
           (unsigned long long)__atomic_load_n(&s_vkcg.dispatches_submitted, __ATOMIC_RELAXED));
}
