/* PS3_VK_MDI: neighbouring indexed draws that differ only in constant windows and vertex/index start become one
 * vkCmdDrawIndexedIndirect. Groups flush through the shadow instancer's hooks, so no command can come between a group's draws. */
#include "vk_mdi_block.h"
#include "vk_mdi_spirv.h"

enum {
    VK_MDI_CAP_DEFAULT = 64, VK_MDI_CAP_MIN = 2, VK_MDI_CAP_MAX = 256, VK_MDI_MIN_GROUP_DEFAULT = 3,
    VK_MDI_ARENA_SETS = 4, VK_MDI_STATS_FRAMES = 600, VK_MDI_HINT_MAX = 3, VK_MDI_HINT_DEFERS = 2,
    VK_MDI_DEPTH_VARIANTS = 4,
    VK_MDI_SPIRV_RETRY_FRAMES = 4, VK_MDI_SPIRV_ATTEMPTS = 5
};

enum vk_mdi_reason {
    VK_MDI_OK = 0,
    VK_MDI_R_NOT_ALLOWED, VK_MDI_R_UNALIGNED, VK_MDI_R_WINDOW_RANGE,
    VK_MDI_R_NO_SPIRV, VK_MDI_R_NO_SPIRV_RETRY, VK_MDI_R_SPIRV_MODULE, VK_MDI_R_SPIRV_BLOCK, VK_MDI_R_SPIRV_ACCESS, VK_MDI_R_SPIRV_BUILTIN, VK_MDI_R_INTERFACE_LIMIT,
    VK_MDI_R_VARIANT_FAILED, VK_MDI_R_VARIANT_PENDING, VK_MDI_R_NO_WORKER, VK_MDI_R_RESOURCES,
    VK_MDI_R_ARENA_RANGE, VK_MDI_R_ARENA_SETS, VK_MDI_R_PS_DIFFERS,
    VK_MDI_R_BREAK_CONTEXT, VK_MDI_R_BREAK_PIPELINE, VK_MDI_R_BREAK_SET,
    VK_MDI_R_BREAK_VERTEX_BUFFER, VK_MDI_R_BREAK_STRIDE, VK_MDI_R_BREAK_VERTEX_ORDER, VK_MDI_R_BREAK_INDEX_BUFFER,
    VK_MDI_R_BREAK_INDEX_ORDER, VK_MDI_R_BREAK_CAP,
    VK_MDI_R_REPLAY_BELOW_MIN, VK_MDI_R_REPLAY_ARENA_SPACE, VK_MDI_R_REPLAY_ARENA_CHANGED,
    VK_MDI_R_COUNT
};
static const char *const vk_mdi_reason_names[VK_MDI_R_COUNT] = {
    "ok", "not_allowed", "unaligned_window", "window_range", "no_spirv", "no_spirv_retry", "spirv_module", "spirv_block", "spirv_access",
    "spirv_builtin", "interface_limit", "variant_failed", "variant_pending", "no_worker", "resources", "arena_range", "arena_sets",
    "ps_window_differs", "break_context", "break_pipeline", "break_set", "break_vertex_buffer", "break_stride",
    "break_vertex_order", "break_index_buffer", "break_index_order", "break_cap",
    "replay_below_min", "replay_arena_space", "replay_arena_changed"
};
static const char *const vk_mdi_cause_names[VK_MDI_CAUSE_COUNT] = {
    "command", "pipeline_bind", "descriptor_bind", "next_draw", "cap"
};

enum vk_mdi_fs_mode { VK_MDI_FS_NONE, VK_MDI_FS_INDEXED, VK_MDI_FS_FIXED_WINDOW };
enum vk_mdi_job_state { VK_MDI_JOB_IDLE, VK_MDI_JOB_QUEUED, VK_MDI_JOB_RUNNING };

typedef struct vk_mdi_variants {
    VkShaderModule vs_module, fs_module;
    VkPipeline pipelines[VK_ENG_TOPOLOGIES][VK_MDI_DEPTH_VARIANTS];
    u32 *vertex_words, *fragment_words;   /* the program's SPIR-V, copied on the recording thread for the worker that rewrites it */
    size_t vertex_length, fragment_length;
    volatile u32 fs_mode;                 /* the worker's, valid once a pipeline of it is done */
    volatile int modules;                 /* 0 not built, 1 ready, -1 failed (failure_reason) */
    volatile u32 failure_reason;
    u32 requested;                        /* recording thread: the (topology, depth variant) pairs asked of a worker */
    volatile u32 built;                   /* workers: the pairs they have tried (a pair is bit VK_MDI_DEPTH_VARIANTS * topology + depth variant) */
    /* A worker's job for this program, kept apart from the program's own (vk_eng_pipe.pa_job) so that no plain variant waits for it.
     * All under the pipeline workers' lock (vk_pa_lock). */
    struct vk_mdi_variants *job_prev, *job_next;
    vk_eng_pipe *program;
    u32 job_state, job_want;              /* VK_MDI_JOB_*; the pairs asked of the job */
    u32 spirv_attempts, spirv_epoch;      /* recording thread: looks for the program's SPIR-V so far, and the frame of the last */
} vk_mdi_variants;

static struct {
    int diag;
    int takes_shadow_draws; /* PS3_VK_MDI_SHADOW=1: shadow-pass draws are grouped here, and the instancer keeps the ones this refuses */
    u32 cap, min_group;
    int resources;          /* 0 not tried, 1 ready, -1 failed */
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout pipe_layout;
    VkDescriptorPool pool;
    VkDeviceSize max_range;
    u32 max_draw_count;     /* the device's maxDrawIndirectCount; 0 until the resources have read it */
    u32 max_vertex_output_components, max_fragment_input_components;
    struct { VkBuffer buffer; VkDeviceSize size; VkDescriptorSet set; } arena_sets[VK_MDI_ARENA_SETS];
    struct {
        u64 frame, groups, draws_in_groups, vulkan_draws, largest;
        u64 flushes[VK_MDI_CAUSE_COUNT], reasons[VK_MDI_R_COUNT];
        u64 diag_set_refusals, diag_set_refusals_same_content;
        u64 considered, joined, not_eligible, not_deferrable, shadow_owned, shadow_draws_in_groups;
    } stats;
    struct { u64 variant_builds, variant_failures; } worker_stats;   /* the pipeline workers add to these, atomically; the stats line takes back what it printed */
    volatile u32 epoch;     /* frames so far: a program refused its variant is not tried again within one */
} s_mdi;

/* The last eligible draw's context (a held group's when one is open) and the held draws; draws[] is allocated by the first
 * group a thread opens, so the per-thread block stays small. */
static _Thread_local struct {
    vk_mdi_draw_rec *draws;
    vk_eng_pipe *program;
    VkPipeline original, variant;
    VkCommandBuffer cmd;
    VkDescriptorSet set, arena_set;
    VkBuffer vertex_buffer, index_buffer, uniforms;
    VkDeviceSize vertex_offset, index_offset;
    u8 *uniform_pointer;
    u64 set_signature;
    u32 topology, stride, generation, capacity, fs_mode, first_ps_window;
    int in_shadow_pass;     /* the group's draws go into the shadow map: the pass cannot change inside a group */
} mdi_group;

/* resources and variants (vk_mdi_resources.inc; the model test stands in for them) */
static int vk_mdi_resources_ready(void);
static enum vk_mdi_reason vk_mdi_variant_poll(vk_eng_pipe *program, u32 topology, VkPipeline original,
                                              VkPipeline *variant, u32 *fs_mode);
static enum vk_mdi_reason vk_mdi_arena_set(VkBuffer arena, VkDeviceSize size, VkDescriptorSet *set);
static VkPipelineLayout vk_mdi_pipeline_layout(void);
static u64 vk_mdi_set_signature(void);

static void vk_mdi_note_variant(int built);
/* Called once, at device setup, before any thread records a draw: no draw path reads the environment. */
static void vk_mdi_read_environment(void)
{
    const char *cap_text = getenv("PS3_VK_MDI_CAP"), *min_text = getenv("PS3_VK_MDI_MIN"), *diag_text = getenv("PS3_VK_MDI_DIAG"),
               *shadow_text = getenv("PS3_VK_MDI_SHADOW");
    long cap = cap_text ? strtol(cap_text, NULL, 10) : VK_MDI_CAP_DEFAULT;
    /* A block is 28 bytes a draw (7,168 at 256), in an arena that was already refused when it is over maxStorageBufferRange, and a draw's
     * table slot is its block's offset over 8 plus its place: a cap changes none of that. What bounds it is the device's drawCount limit. */
    if (cap > VK_MDI_CAP_MAX) {
        fprintf(stderr, "[mdi] PS3_VK_MDI_CAP=%s is above the largest safe group: using %d\n", cap_text, VK_MDI_CAP_MAX);
        cap = VK_MDI_CAP_MAX;
    } else if (cap < VK_MDI_CAP_MIN) {
        if (cap_text) fprintf(stderr, "[mdi] PS3_VK_MDI_CAP=%s is not a group size from %d to %d: using %d\n",
                              cap_text, VK_MDI_CAP_MIN, VK_MDI_CAP_MAX, VK_MDI_CAP_DEFAULT);
        cap = VK_MDI_CAP_DEFAULT;
    }
    long minimum = min_text ? strtol(min_text, NULL, 10) : VK_MDI_MIN_GROUP_DEFAULT;
    if (minimum < VK_MDI_CAP_MIN || minimum > cap) minimum = VK_MDI_MIN_GROUP_DEFAULT < cap ? VK_MDI_MIN_GROUP_DEFAULT : cap;
    s_mdi.cap = (u32)cap;
    s_mdi.min_group = (u32)minimum;
    s_mdi.diag = diag_text && diag_text[0] == '1';
    s_mdi.takes_shadow_draws = shadow_text && shadow_text[0] == '1' && !shadow_text[1];
}

static int vk_mdi_refuse(enum vk_mdi_reason reason)
{
    ++s_mdi.stats.reasons[reason];
    return 0;
}

/* A program without SPIR-V in the shader cache may only be waiting for it: the pipeline workers' translations reach the cache at the
 * next present. It is looked at again after a few frames, a few times; after that the refusal stands. */
static int vk_mdi_spirv_retry_due(const vk_mdi_variants *variants)
{
    return variants->failure_reason == VK_MDI_R_NO_SPIRV && variants->spirv_attempts < VK_MDI_SPIRV_ATTEMPTS &&
           s_mdi.epoch - variants->spirv_epoch >= VK_MDI_SPIRV_RETRY_FRAMES;
}

/* A join refused for a different set handle: with the set's contents (what vk_mdi_set_signature names) the same as the group's,
 * only the handle changed and the refusal was needless. */
static void vk_mdi_note_set_refusal(u64 signature)
{
    ++s_mdi.stats.diag_set_refusals;
    if (signature == mdi_group.set_signature) ++s_mdi.stats.diag_set_refusals_same_content;
}

/* PS3RECOMP_VK_BT's flag (vk_threaded_be.h defines it, after this file; a second tentative definition is the same object). */
static int s_bt_on;

static int vk_mdi_allowed(void)
{
    /* With the draws on the recording worker, a fallback draw the engine's own thread records directly would hold a group in that
     * thread's state while later draws record on the worker: the group would reach the command buffer after them. */
    if (s_bt_on && !t_tq_worker) return 0;
    if (!s_batch.rp_open || s_fdb.verify || s_fdc.on || s_rtd.phase == 1 || !s_batch.uarena.coherent) return 0;
    return rsx_finish_in_current_drain(vk_shadow_flush);
}

static int vk_mdi_in_shadow_pass(void)
{
    return s_eng_bound.depth && s_eng_bound.depth < VK_ENG_MAX_OBJ && s_eobj[s_eng_bound.depth].route_shadow;
}

/* vk_shadow_draw's own start condition, without its effects. */
static int vk_mdi_instancer_could_take_draw(const vk_eng_pipe *program)
{
    return vk_mdi_in_shadow_pass() && s_e2.vs_bytes == VK_SHADOW_VS_BYTES && shadow_group.enabled >= 0 &&
           !(program->shadow && !program->shadow->module);
}

/* Draws the shadow instancer could take keep going to it. With PS3_VK_MDI_SHADOW=1 a group is tried first and the instancer gets the draws
 * the group does not take (a first draw that is not deferred, one a refusal sends back). A group that ends below the minimum is recorded plain. */
static int vk_mdi_shadow_owns_draw(const vk_eng_pipe *program)
{
    return !s_mdi.takes_shadow_draws && vk_mdi_instancer_could_take_draw(program);
}

static int vk_mdi_windows_in_range(VkDeviceSize vs, VkDeviceSize ps)
{
    const VkDeviceSize arena_size = s_batch.uarena.size;
    return vs + s_e2.vs_bytes <= arena_size && ps + (s_e2.ps_bytes ? s_e2.ps_bytes : VK_MDI_ROW_BYTES) <= arena_size;
}

/* The held draws as plain draws: the first is already bound; the others take their own constant windows and start offsets. */
static void vk_mdi_record_plain(VkCommandBuffer cmd, u32 count)
{
    const vk_mdi_draw_rec *draws = mdi_group.draws;
    u32 bound[2] = { draws[0].vs_row * VK_MDI_ROW_BYTES, draws[0].ps_row * VK_MDI_ROW_BYTES };
    (pvkCmdDrawIndexed)(cmd, draws[0].index_count, 1, 0, 0, 0);
    for (u32 i = 1; i < count; i++) {
        const u32 windows[2] = { draws[i].vs_row * VK_MDI_ROW_BYTES, draws[i].ps_row * VK_MDI_ROW_BYTES };
        if (windows[0] != bound[0] || windows[1] != bound[1]) {
            (pvkCmdBindDescriptorSets)(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_g.pipe_layout, 0, 1, &mdi_group.set, 2, windows);
            bound[0] = windows[0]; bound[1] = windows[1];
        }
        (pvkCmdDrawIndexed)(cmd, draws[i].index_count, 1, draws[i].first_index, draws[i].vertex_offset, 0);
    }
    s_ecs.descriptor_offsets[0] = bound[0];
    s_ecs.descriptor_offsets[1] = bound[1];
}

/* 0, or why the block could not be made (the caller then records the draws plain). */
static enum vk_mdi_reason vk_mdi_record_multi(VkCommandBuffer cmd, u32 count, int replaced)
{
    if (s_batch.uarena.buf != mdi_group.uniforms || (u8 *)s_batch.uarena.ptr != mdi_group.uniform_pointer ||
        s_dset_gen != mdi_group.generation)
        return VK_MDI_R_REPLAY_ARENA_CHANGED;
    const VkDeviceSize at = (s_batch.ucur + s_batch.ualign - 1u) / s_batch.ualign * s_batch.ualign;
    const VkDeviceSize bytes = vk_mdi_block_bytes(count);
    if (at % VK_MDI_BLOCK_ALIGNMENT || at > s_batch.uarena.size || bytes > s_batch.uarena.size - at)
        return VK_MDI_R_REPLAY_ARENA_SPACE;
    s_batch.ucur = at + bytes;
    vk_mdi_write_block(mdi_group.uniform_pointer + at, count, mdi_group.draws, count, vk_mdi_first_slot(at));
    (pvkCmdBindPipeline)(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mdi_group.variant);
    (pvkCmdBindDescriptorSets)(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_mdi_pipeline_layout(),
                               MDI_SET_FIRST_SET, 1, &mdi_group.arena_set, 0, NULL);
    (pvkCmdDrawIndexedIndirect)(cmd, mdi_group.uniforms, vk_mdi_commands_offset(at, count), count, VK_MDI_COMMAND_BYTES);
    /* A following pipeline bind makes the restore unnecessary (the hook says so); any other command may rely on it. */
    if (replaced != VK_SHADOW_PIPELINE_REPLACED)
        (pvkCmdBindPipeline)(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mdi_group.original);
    return VK_MDI_OK;
}

static void vk_mdi_flush_group(int replaced)
{
    const u32 count = vk_shadow_pending_count;
    const u32 cause = vk_mdi_flush_cause;
    vk_shadow_pending_count = 0;
    vk_mdi_flush_hook = NULL;
    vk_mdi_flush_cause = VK_MDI_CAUSE_COMMAND;
    if (!count) return;
    VkCommandBuffer cmd = mdi_group.cmd;
    vk_eng_pipe *program = mdi_group.program;
    enum vk_mdi_reason replay_reason = VK_MDI_R_REPLAY_BELOW_MIN;
    if (count >= s_mdi.min_group) {
        program->mdi_hint = VK_MDI_HINT_MAX;
        replay_reason = vk_mdi_record_multi(cmd, count, replaced);
    } else {
        if (program->mdi_hint) --program->mdi_hint;
        program->mdi_retry_epoch = s_mdi.epoch;
    }
    if (replay_reason) {
        vk_mdi_record_plain(cmd, count);
        s_gp_ops[7] += count;
        s_mdi.stats.vulkan_draws += count;
        if (count > 1 || replay_reason != VK_MDI_R_REPLAY_BELOW_MIN) ++s_mdi.stats.reasons[replay_reason];
        return;
    }
    ++s_gp_ops[7];
    ++s_mdi.stats.vulkan_draws;
    ++s_mdi.stats.groups;
    s_mdi.stats.draws_in_groups += count;
    if (mdi_group.in_shadow_pass) s_mdi.stats.shadow_draws_in_groups += count;
    if (count > s_mdi.stats.largest) s_mdi.stats.largest = count;
    ++s_mdi.stats.flushes[cause < VK_MDI_CAUSE_COUNT ? cause : VK_MDI_CAUSE_COMMAND];
}

/* maxDrawIndirectCount is at least 65,535 where multiDrawIndirect is on, so this holds a group back only on a driver that reports less.
 * Reads the limit the resources saw, so it runs once a group has its variant. */
static enum vk_mdi_reason vk_mdi_fit_capacity_to_device(void)
{
    const u32 limit = s_mdi.max_draw_count;
    if (!limit || mdi_group.capacity <= limit) return VK_MDI_OK;
    if (limit < VK_MDI_CAP_MIN) return VK_MDI_R_RESOURCES;
    fprintf(stderr, "[mdi] the device takes %u draws in one indirect call: groups of at most %u, not %u\n", limit, limit, mdi_group.capacity);
    s_mdi.cap = mdi_group.capacity = limit;
    if (s_mdi.min_group > limit) s_mdi.min_group = limit;
    return VK_MDI_OK;
}

/* 1: the draw is held with the group's others and its binds are skipped. 0: refused, and the caller records it as any draw. */
static int vk_mdi_join(vk_eng_pipe *program, VkPipeline pipe, VkDescriptorSet set, VkBuffer vb, VkDeviceSize vo,
                       VkBuffer ib, VkDeviceSize io, u32 indices, u32 stride, VkDeviceSize vs, VkDeviceSize ps)
{
    if (!vk_mdi_flush_hook) return 0;
    if (set != mdi_group.set) {
        if (__builtin_expect(s_mdi.diag != 0, 0)) vk_mdi_note_set_refusal(vk_mdi_set_signature());
        return vk_mdi_refuse(VK_MDI_R_BREAK_SET);
    }
    if (program != mdi_group.program || pipe != mdi_group.original) return vk_mdi_refuse(VK_MDI_R_BREAK_PIPELINE);
    if (vb != mdi_group.vertex_buffer) return vk_mdi_refuse(VK_MDI_R_BREAK_VERTEX_BUFFER);
    if (ib != mdi_group.index_buffer) return vk_mdi_refuse(VK_MDI_R_BREAK_INDEX_BUFFER);
    if (s_vk.cmd != mdi_group.cmd || s_dset_gen != mdi_group.generation || s_batch.uarena.buf != mdi_group.uniforms)
        return vk_mdi_refuse(VK_MDI_R_BREAK_CONTEXT);
    const int64_t vertex_delta = (int64_t)vo - (int64_t)mdi_group.vertex_offset;
    if (!stride || stride != mdi_group.stride || vertex_delta % (int64_t)stride) return vk_mdi_refuse(VK_MDI_R_BREAK_STRIDE);
    const int64_t first_vertex = vertex_delta / (int64_t)stride;
    /* A negative vertex offset makes a negative vertex index for the group's first vertices, and Intel, NVIDIA and llvmpipe all fetch wrong data then. */
    if (first_vertex < 0 || first_vertex > INT32_MAX) return vk_mdi_refuse(VK_MDI_R_BREAK_VERTEX_ORDER);
    if (io < mdi_group.index_offset || (io - mdi_group.index_offset) % sizeof(u32) ||
        (io - mdi_group.index_offset) / sizeof(u32) > UINT32_MAX)
        return vk_mdi_refuse(VK_MDI_R_BREAK_INDEX_ORDER);
    /* A refused join always reaches vk_mdi_draw, which counts these for the draw. */
    if (s_fdb.verify || s_fdc.on || s_rtd.phase == 1 || (vs | ps) % VK_MDI_ROW_BYTES || !vk_mdi_windows_in_range(vs, ps)) return 0;
    const u32 count = vk_shadow_pending_count;
    if (count >= mdi_group.capacity) {
        vk_mdi_flush_cause = VK_MDI_CAUSE_CAP;
        vk_shadow_flush();
        return vk_mdi_refuse(VK_MDI_R_BREAK_CAP);
    }
    if (count == 1) {
        enum vk_mdi_reason reason = vk_mdi_variant_poll(program, mdi_group.topology, pipe, &mdi_group.variant, &mdi_group.fs_mode);
        if (!reason) reason = vk_mdi_arena_set(s_batch.uarena.buf, s_batch.uarena.size, &mdi_group.arena_set);
        if (!reason) reason = vk_mdi_fit_capacity_to_device();
        if (reason) {
            program->mdi_hint = 0;
            program->mdi_retry_epoch = s_mdi.epoch;
            return vk_mdi_refuse(reason);
        }
    }
    if (mdi_group.fs_mode == VK_MDI_FS_FIXED_WINDOW && ps != mdi_group.first_ps_window)
        return vk_mdi_refuse(VK_MDI_R_PS_DIFFERS);
    mdi_group.draws[count] = (vk_mdi_draw_rec){ indices, (u32)((io - mdi_group.index_offset) / sizeof(u32)),
                                                (int32_t)first_vertex, (u32)(vs / VK_MDI_ROW_BYTES),
                                                (u32)(ps / VK_MDI_ROW_BYTES) };
    ++vk_shadow_pending_count;
    ++s_mdi.stats.joined;
    return 1;
}

/* The backend skips a bind that matches the state the group's first draw left, so a draw the join refused must see the state the
 * group's replay leaves: a group still held is recorded before this draw's descriptor decision, not after it. */
static void vk_mdi_settle_group_before_binds(void)
{
    if (!vk_mdi_flush_hook) return;
    vk_mdi_flush_cause = VK_MDI_CAUSE_NEXT_DRAW;
    vk_shadow_flush();
    vk_mdi_flush_cause = VK_MDI_CAUSE_COMMAND;
}

/* A draw the join did not take, after its binds. 1: it is held as the first of a group (the group before it, if any, is
 * recorded first) because it repeats the draw before it or its program has run in groups; 0: the caller records it plain. */
static int vk_mdi_draw(int eligible, vk_eng_pipe *program, u32 topology, VkPipeline pipe, VkDescriptorSet set,
                       VkBuffer vb, VkDeviceSize vo, VkBuffer ib, VkDeviceSize io, u32 indices, u32 stride,
                       VkDeviceSize vs, VkDeviceSize ps)
{
    if (!eligible) {
        if (vk_mdi_on()) { ++s_mdi.stats.considered; ++s_mdi.stats.not_eligible; }
        return 0;
    }
    ++s_mdi.stats.considered;
    const int repeats = program == mdi_group.program && pipe == mdi_group.original && set == mdi_group.set &&
                        vb == mdi_group.vertex_buffer && ib == mdi_group.index_buffer && stride == mdi_group.stride &&
                        s_vk.cmd == mdi_group.cmd && s_dset_gen == mdi_group.generation && s_batch.uarena.buf == mdi_group.uniforms;
    /* A group the shadow instancer holds has the count and no hook; opening ours over it would drop its draw. */
    if (vk_shadow_pending_count) {
        vk_mdi_flush_cause = VK_MDI_CAUSE_NEXT_DRAW;
        vk_shadow_flush();
        vk_mdi_flush_cause = VK_MDI_CAUSE_COMMAND;
    }
    if (__builtin_expect(s_mdi.diag != 0, 0)) mdi_group.set_signature = vk_mdi_set_signature();
    mdi_group.program = program; mdi_group.original = pipe; mdi_group.set = set;
    mdi_group.vertex_buffer = vb; mdi_group.index_buffer = ib; mdi_group.stride = stride;
    mdi_group.cmd = s_vk.cmd; mdi_group.generation = s_dset_gen; mdi_group.uniforms = s_batch.uarena.buf;
    const int deferrable = (repeats && program->mdi_retry_epoch != s_mdi.epoch) || program->mdi_hint >= VK_MDI_HINT_DEFERS;
    if (!deferrable) {
        ++s_mdi.stats.not_deferrable;
        return 0;
    }
    if (vk_mdi_shadow_owns_draw(program)) {
        ++s_mdi.stats.shadow_owned;
        return 0;
    }
    if (program->mdi && __atomic_load_n(&program->mdi->modules, __ATOMIC_ACQUIRE) < 0 && !vk_mdi_spirv_retry_due(program->mdi)) {
        vk_mdi_refuse((enum vk_mdi_reason)program->mdi->failure_reason);
        return 0;
    }
    if (!vk_mdi_allowed()) {
        vk_mdi_refuse(VK_MDI_R_NOT_ALLOWED);
        return 0;
    }
    if ((vs | ps) % VK_MDI_ROW_BYTES) {
        vk_mdi_refuse(VK_MDI_R_UNALIGNED);
        return 0;
    }
    if (!vk_mdi_windows_in_range(vs, ps)) {
        vk_mdi_refuse(VK_MDI_R_WINDOW_RANGE);
        return 0;
    }
    if (!mdi_group.draws) mdi_group.draws = malloc((size_t)s_mdi.cap * sizeof *mdi_group.draws);
    if (!mdi_group.draws) {
        vk_mdi_refuse(VK_MDI_R_RESOURCES);
        return 0;
    }
    mdi_group.topology = topology; mdi_group.vertex_offset = vo; mdi_group.index_offset = io;
    mdi_group.uniform_pointer = (u8 *)s_batch.uarena.ptr;
    mdi_group.capacity = s_mdi.cap; mdi_group.variant = VK_NULL_HANDLE;
    mdi_group.in_shadow_pass = vk_mdi_in_shadow_pass();
    mdi_group.fs_mode = VK_MDI_FS_INDEXED; mdi_group.first_ps_window = (u32)ps;
    mdi_group.draws[0] = (vk_mdi_draw_rec){ indices, 0, 0, (u32)(vs / VK_MDI_ROW_BYTES), (u32)(ps / VK_MDI_ROW_BYTES) };
    shadow_group.cmd = s_vk.cmd;
    vk_mdi_flush_hook = vk_mdi_flush_group;
    vk_shadow_pending_count = 1;
    return 1;
}

static void vk_mdi_note_variant(int built)
{
    __atomic_add_fetch(built ? &s_mdi.worker_stats.variant_builds : &s_mdi.worker_stats.variant_failures, 1ull, __ATOMIC_RELAXED);
}

static void vk_mdi_frame(void)
{
    if (!vk_mdi_on()) return;
    s_mdi.epoch++;
    if (++s_mdi.stats.frame % VK_MDI_STATS_FRAMES) return;
    char flushes[160], reasons[768], diag[160];
    int fl = 0, rs = 0;
    for (unsigned c = 0; c < VK_MDI_CAUSE_COUNT && fl < (int)sizeof flushes - 40; c++)
        fl += snprintf(flushes + fl, sizeof flushes - (size_t)fl, "%s%s=%llu", c ? "," : "", vk_mdi_cause_names[c],
                       (unsigned long long)s_mdi.stats.flushes[c]);
    reasons[0] = 0;
    for (unsigned r = 1; r < VK_MDI_R_COUNT && rs < (int)sizeof reasons - 48; r++)
        if (s_mdi.stats.reasons[r])
            rs += snprintf(reasons + rs, sizeof reasons - (size_t)rs, "%s%s=%llu", rs ? "," : "", vk_mdi_reason_names[r],
                           (unsigned long long)s_mdi.stats.reasons[r]);
    diag[0] = 0;
    if (s_mdi.diag)
        snprintf(diag, sizeof diag, " break_set_diag=%llu break_set_same_content=%llu",
                 (unsigned long long)s_mdi.stats.diag_set_refusals,
                 (unsigned long long)s_mdi.stats.diag_set_refusals_same_content);
    const u64 variant_builds = __atomic_load_n(&s_mdi.worker_stats.variant_builds, __ATOMIC_RELAXED);
    const u64 variant_failures = __atomic_load_n(&s_mdi.worker_stats.variant_failures, __ATOMIC_RELAXED);
    fprintf(stderr, "[mdi] frame=%llu groups=%llu draws_in_groups=%llu vulkan_draws=%llu largest=%llu"
            " flushes_by_reason=%s variant_builds=%llu variant_failures=%llu ineligible_by_reason=%s%s"
            " considered=%llu joined=%llu not_eligible=%llu not_deferrable=%llu shadow_owned=%llu shadow_draws_in_groups=%llu cap=%u shadow=%d\n",
            (unsigned long long)s_mdi.stats.frame, (unsigned long long)s_mdi.stats.groups,
            (unsigned long long)s_mdi.stats.draws_in_groups, (unsigned long long)s_mdi.stats.vulkan_draws,
            (unsigned long long)s_mdi.stats.largest, flushes, (unsigned long long)variant_builds,
            (unsigned long long)variant_failures, reasons[0] ? reasons : "none", diag,
            (unsigned long long)s_mdi.stats.considered, (unsigned long long)s_mdi.stats.joined,
            (unsigned long long)s_mdi.stats.not_eligible,
            (unsigned long long)s_mdi.stats.not_deferrable, (unsigned long long)s_mdi.stats.shadow_owned,
            (unsigned long long)s_mdi.stats.shadow_draws_in_groups, s_mdi.cap, s_mdi.takes_shadow_draws);
    __atomic_fetch_sub(&s_mdi.worker_stats.variant_builds, variant_builds, __ATOMIC_RELAXED);
    __atomic_fetch_sub(&s_mdi.worker_stats.variant_failures, variant_failures, __ATOMIC_RELAXED);
    const u64 frame = s_mdi.stats.frame;
    memset(&s_mdi.stats, 0, sizeof s_mdi.stats);
    s_mdi.stats.frame = frame;
}
