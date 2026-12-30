/* PS3_VK_MDI: set 1 of the variant pipelines' layout (one descriptor set per live uniform arena), and the variant
 * shader modules and pipelines of a program. The recording thread never builds either: it copies the program's SPIR-V once,
 * asks a pipeline worker (vk_pipe_async.inc) and draws plain until the worker's variant is there. */

static int vk_mdi_resources_ready(void)
{
    if (s_mdi.resources) return s_mdi.resources > 0;
    s_mdi.resources = -1;
    VkPhysicalDeviceProperties properties;
    pvkGetPhysicalDeviceProperties(s_vk.phys, &properties);
    s_mdi.max_range = properties.limits.maxStorageBufferRange;
    s_mdi.max_draw_count = properties.limits.maxDrawIndirectCount;
    s_mdi.max_vertex_output_components = properties.limits.maxVertexOutputComponents;
    s_mdi.max_fragment_input_components = properties.limits.maxFragmentInputComponents;
    const VkDescriptorSetLayoutBinding bindings[2] = {
        { MDI_BINDING_ROWS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
        { MDI_BINDING_TABLE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL } };
    const VkDescriptorSetLayoutCreateInfo set_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                       .bindingCount = 2, .pBindings = bindings };
    if (pvkCreateDescriptorSetLayout(s_vk.device, &set_info, NULL, &s_mdi.set_layout) != VK_SUCCESS) return 0;
    const VkDescriptorSetLayout layouts[2] = { s_g.set_layout, s_mdi.set_layout };
    const VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                                     .setLayoutCount = 2, .pSetLayouts = layouts };
    if (pvkCreatePipelineLayout(s_vk.device, &layout_info, NULL, &s_mdi.pipe_layout) != VK_SUCCESS) return 0;
    const VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2u * VK_MDI_ARENA_SETS };
    const VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                                   .maxSets = VK_MDI_ARENA_SETS, .poolSizeCount = 1, .pPoolSizes = &pool_size };
    if (pvkCreateDescriptorPool(s_vk.device, &pool_info, NULL, &s_mdi.pool) != VK_SUCCESS) return 0;
    VkDescriptorSetLayout same_layout[VK_MDI_ARENA_SETS];
    VkDescriptorSet sets[VK_MDI_ARENA_SETS];
    for (u32 i = 0; i < VK_MDI_ARENA_SETS; i++) same_layout[i] = s_mdi.set_layout;
    const VkDescriptorSetAllocateInfo allocate = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                                   .descriptorPool = s_mdi.pool, .descriptorSetCount = VK_MDI_ARENA_SETS,
                                                   .pSetLayouts = same_layout };
    if (pvkAllocateDescriptorSets(s_vk.device, &allocate, sets) != VK_SUCCESS) return 0;
    for (u32 i = 0; i < VK_MDI_ARENA_SETS; i++) s_mdi.arena_sets[i].set = sets[i];
    s_mdi.resources = 1;
    return 1;
}

static VkPipelineLayout vk_mdi_pipeline_layout(void) { return s_mdi.pipe_layout; }

static enum vk_mdi_reason vk_mdi_arena_set(VkBuffer arena, VkDeviceSize size, VkDescriptorSet *set)
{
    if (size > s_mdi.max_range) return VK_MDI_R_ARENA_RANGE;
    u32 free_slot = VK_MDI_ARENA_SETS;
    for (u32 i = 0; i < VK_MDI_ARENA_SETS; i++) {
        if (s_mdi.arena_sets[i].buffer == arena && s_mdi.arena_sets[i].size == size) { *set = s_mdi.arena_sets[i].set; return VK_MDI_OK; }
        if (!s_mdi.arena_sets[i].buffer && free_slot == VK_MDI_ARENA_SETS) free_slot = i;
    }
    if (free_slot == VK_MDI_ARENA_SETS) return VK_MDI_R_ARENA_SETS;
    const VkDescriptorBufferInfo info = { arena, 0, size };
    VkWriteDescriptorSet writes[2];
    for (u32 binding = 0; binding < 2; binding++)
        writes[binding] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                                  .dstSet = s_mdi.arena_sets[free_slot].set, .dstBinding = binding,
                                                  .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                                  .pBufferInfo = &info };
    pvkUpdateDescriptorSets(s_vk.device, 2, writes, 0, NULL);
    s_mdi.arena_sets[free_slot].buffer = arena;
    s_mdi.arena_sets[free_slot].size = size;
    *set = s_mdi.arena_sets[free_slot].set;
    return VK_MDI_OK;
}

/* The arena buffer is being destroyed (its handle may come back for another buffer). */
static void vk_mdi_arena_gone(VkBuffer arena)
{
    for (u32 i = 0; i < VK_MDI_ARENA_SETS; i++)
        if (arena && s_mdi.arena_sets[i].buffer == arena) { s_mdi.arena_sets[i].buffer = VK_NULL_HANDLE; s_mdi.arena_sets[i].size = 0; }
}

static void vk_mdi_shutdown(void)
{
    if (!s_vk.device) return;
    if (s_mdi.pool) pvkDestroyDescriptorPool(s_vk.device, s_mdi.pool, NULL);
    if (s_mdi.pipe_layout) pvkDestroyPipelineLayout(s_vk.device, s_mdi.pipe_layout, NULL);
    if (s_mdi.set_layout) pvkDestroyDescriptorSetLayout(s_vk.device, s_mdi.set_layout, NULL);
    memset(&s_mdi.arena_sets, 0, sizeof s_mdi.arena_sets);
    s_mdi.pool = VK_NULL_HANDLE; s_mdi.pipe_layout = VK_NULL_HANDLE; s_mdi.set_layout = VK_NULL_HANDLE;
    s_mdi.max_draw_count = 0;
    s_mdi.resources = 0;
}

/* What the set a draw binds is made from (the memo's key in vk_eng_batch_set, without its generations): the same
 * signature under a different set handle means the handle alone changed. Only PS3_VK_MDI_DIAG reads it. */
static u64 vk_mdi_set_signature(void)
{
    static const u64 fnv_offset_basis = 0xCBF29CE484222325ull;
    u64 hash = fnv_offset_basis;
    const u32 header[4] = { s_e2.pipeline, s_e2.tex_mask, s_e2.vs_bytes, s_e2.ps_bytes };
    hash = vk_fnv1a64(header, sizeof header, hash);
    u32 sampler_mask = s_e2.tex_mask;
    if (s_e2.pipeline && s_e2.pipeline <= VK_ENG_MAX_PIPE)
        sampler_mask |= s_epipe[s_e2.pipeline - 1].cube_mask | s_epipe[s_e2.pipeline - 1].vol_mask;
    for (u32 pending = sampler_mask & ((1u << RSX_MAX_TEXTURES) - 1u); pending; pending &= pending - 1u) {
        const u32 unit = (u32)__builtin_ctz(pending);
        hash = vk_fnv1a64(&s_e2.tex[unit], sizeof s_e2.tex[unit], hash);
        hash = vk_fnv1a64(&s_e2.samp[unit], sizeof s_e2.samp[unit], hash);
    }
    return hash;
}

static enum vk_mdi_reason vk_mdi_reason_of_status(mdi_spirv_status status)
{
    switch (status) {
    case MDI_SPIRV_BAD_BLOCK: return VK_MDI_R_SPIRV_BLOCK;
    case MDI_SPIRV_BAD_ACCESS: return VK_MDI_R_SPIRV_ACCESS;
    case MDI_SPIRV_BUILTIN: return VK_MDI_R_SPIRV_BUILTIN;
    default: return VK_MDI_R_SPIRV_MODULE;
    }
}

static VkShaderModule vk_mdi_module_from(const u32 *words, size_t length)
{
    VkShaderModule module = VK_NULL_HANDLE;
    const VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                            .codeSize = length * sizeof *words, .pCode = words };
    return pvkCreateShaderModule(s_vk.device, &info, NULL, &module) == VK_SUCCESS ? module : VK_NULL_HANDLE;
}

static u32 *vk_mdi_copy_words(const u32 *words, size_t length)
{
    u32 *copy = malloc(length * sizeof *copy);
    if (copy) memcpy(copy, words, length * sizeof *copy);
    return copy;
}

static void vk_mdi_fail_modules(vk_mdi_variants *variants, enum vk_mdi_reason reason)
{
    variants->failure_reason = reason;
    __atomic_store_n(&variants->modules, -1, __ATOMIC_RELEASE);
}

static void vk_mdi_drop_copies(vk_mdi_variants *variants)
{
    free(variants->vertex_words);
    free(variants->fragment_words);
    variants->vertex_words = variants->fragment_words = NULL;
    variants->vertex_length = variants->fragment_length = 0;
}

/* VK_MDI_OK with the program's SPIR-V copied from the shader cache (the cache is the recording thread's; the worker that rewrites
 * the copies reads nothing else of it), or why not: VK_MDI_R_NO_SPIRV when the cache does not hold its vertex stage (yet). */
static enum vk_mdi_reason vk_mdi_copy_program_words(vk_mdi_variants *variants, const vk_eng_pipe *program)
{
    const vk_sc_mem_ent *vertex = (program->key_ok & 1) ? vk_sc_mem_get(program->key[0]) : NULL;
    const vk_sc_mem_ent *fragment = (program->key_ok & 2) ? vk_sc_mem_get(program->key[1]) : NULL;
    if (!vertex) return VK_MDI_R_NO_SPIRV;
    variants->vertex_words = vk_mdi_copy_words(vertex->w, vertex->n);
    variants->vertex_length = vertex->n;
    if (fragment) {
        variants->fragment_words = vk_mdi_copy_words(fragment->w, fragment->n);
        variants->fragment_length = fragment->n;
    }
    if (variants->vertex_words && (!fragment || variants->fragment_words)) return VK_MDI_OK;
    vk_mdi_drop_copies(variants);
    return VK_MDI_R_RESOURCES;
}

/* The variants record of a program. A program whose SPIR-V is not in the cache yet is failed for now (vk_mdi_spirv_retry_due says
 * when to look again). */
static vk_mdi_variants *vk_mdi_variants_new(vk_eng_pipe *program)
{
    vk_mdi_variants *variants = calloc(1, sizeof *variants);
    if (!variants) return NULL;
    variants->program = program;
    variants->spirv_attempts = 1;
    variants->spirv_epoch = s_mdi.epoch;
    const enum vk_mdi_reason reason = vk_mdi_copy_program_words(variants, program);
    if (reason) vk_mdi_fail_modules(variants, reason);
    return variants;
}

/* Another look for the SPIR-V of a program that had none. Recording thread; no worker has the record while it is failed. */
static void vk_mdi_spirv_retry(vk_mdi_variants *variants, const vk_eng_pipe *program)
{
    ++variants->spirv_attempts;
    variants->spirv_epoch = s_mdi.epoch;
    ++s_mdi.stats.reasons[VK_MDI_R_NO_SPIRV_RETRY];
    const enum vk_mdi_reason reason = vk_mdi_copy_program_words(variants, program);
    if (reason == VK_MDI_R_NO_SPIRV) return;
    if (reason) { vk_mdi_fail_modules(variants, reason); return; }
    variants->failure_reason = VK_MDI_OK;
    __atomic_store_n(&variants->modules, 0, __ATOMIC_RELEASE);
}

/* A pipeline worker, once per program: the rewrite of both stages and their shader modules. */
static void vk_mdi_build_modules(vk_mdi_variants *variants)
{
    const u32 *vertex_words = variants->vertex_words, *fragment_words = variants->fragment_words;
    uint32_t slot_location = mdi_spirv_location_end(vertex_words, variants->vertex_length, MDI_STORAGE_OUTPUT);
    if (fragment_words) {
        const uint32_t fragment_end = mdi_spirv_location_end(fragment_words, variants->fragment_length, MDI_STORAGE_INPUT);
        if (fragment_end > slot_location) slot_location = fragment_end;
        const u32 slot_components = (slot_location + 1u) * MDI_COMPONENTS_PER_LOCATION;
        if (slot_components > s_mdi.max_vertex_output_components || slot_components > s_mdi.max_fragment_input_components) {
            vk_mdi_fail_modules(variants, VK_MDI_R_INTERFACE_LIMIT);
            vk_mdi_note_variant(0);
            vk_mdi_drop_copies(variants);
            return;
        }
    }
    enum vk_mdi_fs_mode fs_mode = VK_MDI_FS_FIXED_WINDOW;
    u32 *rewritten_fragment = NULL, *rewritten_vertex = NULL;
    size_t rewritten_fragment_length = 0, rewritten_vertex_length = 0;
    if (fragment_words) {
        const mdi_spirv_request request = { .is_fragment = 1, .constants_binding = RSX_SPIRV_PSCONST_BINDING,
                                            .flat_location = slot_location };
        const mdi_spirv_status status = mdi_rewrite_spirv(fragment_words, variants->fragment_length, &request,
                                                          &rewritten_fragment, &rewritten_fragment_length);
        if (status == MDI_SPIRV_OK) fs_mode = VK_MDI_FS_INDEXED;
        else if (status == MDI_SPIRV_NO_BLOCK) fs_mode = VK_MDI_FS_NONE;
    }
    const mdi_spirv_request request = { .is_fragment = 0, .constants_binding = RSX_SPIRV_VPCONST_BINDING,
                                        .flat_location = slot_location, .carries_slot = fs_mode == VK_MDI_FS_INDEXED };
    const mdi_spirv_status status = mdi_rewrite_spirv(vertex_words, variants->vertex_length, &request,
                                                      &rewritten_vertex, &rewritten_vertex_length);
    int built = 0;
    enum vk_mdi_reason reason = vk_mdi_reason_of_status(status);
    if (status == MDI_SPIRV_OK) {
        variants->vs_module = vk_mdi_module_from(rewritten_vertex, rewritten_vertex_length);
        if (rewritten_fragment) variants->fs_module = vk_mdi_module_from(rewritten_fragment, rewritten_fragment_length);
        built = variants->vs_module && (!rewritten_fragment || variants->fs_module);
        reason = VK_MDI_R_VARIANT_FAILED;
    }
    free(rewritten_vertex);
    free(rewritten_fragment);
    vk_mdi_drop_copies(variants);
    variants->fs_mode = fs_mode;
    if (built) __atomic_store_n(&variants->modules, 1, __ATOMIC_RELEASE);
    else { vk_mdi_fail_modules(variants, reason); vk_mdi_note_variant(0); }
}

/* The variant of (topology, depth variant), built by a pipeline worker. */
static void vk_mdi_build_variant(vk_mdi_variants *variants, vk_eng_pipe *program, u32 topology, u32 depth_variant, int on_worker)
{
    if (!s_mdi.pipe_layout) return;
    if (!__atomic_load_n(&variants->modules, __ATOMIC_ACQUIRE)) vk_mdi_build_modules(variants);
    if (__atomic_load_n(&variants->modules, __ATOMIC_ACQUIRE) < 0 ||
        __atomic_load_n(&variants->pipelines[topology][depth_variant], __ATOMIC_ACQUIRE)) return;
    vk_ev_in in = { 0 };
    vk_ev_from(program, topology, depth_variant, 0, &in);
    if (!in.vs || !in.fs) return;
    in.vs = variants->vs_module;
    if (variants->fs_module) in.fs = variants->fs_module;
    in.layout = s_mdi.pipe_layout;
    VkPipeline pipeline = VK_NULL_HANDLE;
    const int built = vk_eng_variant_build(&in, &pipeline, on_worker) == VK_SUCCESS && pipeline;
    __atomic_store_n(&variants->pipelines[topology][depth_variant], built ? pipeline : VK_NULL_HANDLE, __ATOMIC_RELEASE);
    vk_mdi_note_variant(built);
}

/* A pipeline worker's build for a pair a draw asked for (vk_mdi_job_run). However it ends, the pair is marked tried. */
static void vk_mdi_worker_build(vk_eng_pipe *program, u32 topology, u32 depth_variant, int on_worker)
{
    vk_mdi_variants *variants = program->mdi;
    if (!variants || topology >= VK_ENG_TOPOLOGIES || depth_variant >= VK_MDI_DEPTH_VARIANTS) return;
    vk_mdi_build_variant(variants, program, topology, depth_variant, on_worker);
    __atomic_fetch_or(&variants->built, 1u << (VK_MDI_DEPTH_VARIANTS * topology + depth_variant), __ATOMIC_RELEASE);
}

/* The pipeline workers' queue of multi-draw jobs: one job per program, for whatever pairs it was asked. The workers (vk_pipe_async.inc)
 * serve it after the plain variants' own queue and the program's own job (vk_eng_pipe.pa_job) is not touched, so a plain variant
 * never waits for a multi-draw build. Under vk_pa_lock. */
static struct { vk_mdi_variants *head, *tail; } s_mdi_jobs;

static void vk_mdi_job_unlink_locked(vk_mdi_variants *job)
{
    if (job->job_prev) job->job_prev->job_next = job->job_next; else s_mdi_jobs.head = job->job_next;
    if (job->job_next) job->job_next->job_prev = job->job_prev; else s_mdi_jobs.tail = job->job_prev;
    job->job_prev = job->job_next = NULL;
}

/* A worker, holding the lock: the next job, marked running (NULL when none is waiting). */
static vk_mdi_variants *vk_mdi_job_take_locked(void)
{
    vk_mdi_variants *job = s_mdi_jobs.head;
    if (!job) return NULL;
    vk_mdi_job_unlink_locked(job);
    job->job_state = VK_MDI_JOB_RUNNING;
    return job;
}

/* A worker, without the lock: every pair asked of the job, including the ones asked while it ran. */
static void vk_mdi_job_run(vk_mdi_variants *job)
{
    for (;;) {
        vk_pa_lock();
        const u32 pending = job->job_want & ~__atomic_load_n(&job->built, __ATOMIC_ACQUIRE);
        if (!pending) {
            job->job_state = VK_MDI_JOB_IDLE;
            vk_pa_unlock();
            return;
        }
        vk_pa_unlock();
        const u32 pair = (u32)__builtin_ctz(pending);
        vk_mdi_worker_build(job->program, pair / VK_MDI_DEPTH_VARIANTS, pair % VK_MDI_DEPTH_VARIANTS, 1);
    }
}

/* The recording thread: the variant of (topology, depth variant) to a worker. Never builds here. */
static int vk_mdi_job_request(vk_mdi_variants *variants, u32 topology, u32 depth_variant)
{
    vk_pa_lock();
    variants->job_want |= 1u << (VK_MDI_DEPTH_VARIANTS * topology + depth_variant);
    if (variants->job_state == VK_MDI_JOB_IDLE) {
        variants->job_prev = s_mdi_jobs.tail;
        variants->job_next = NULL;
        if (s_mdi_jobs.tail) s_mdi_jobs.tail->job_next = variants; else s_mdi_jobs.head = variants;
        s_mdi_jobs.tail = variants;
        variants->job_state = VK_MDI_JOB_QUEUED;
        vk_pa_wake(0);
    }
    vk_pa_unlock();
    return 1;
}

/* Before the program's pipelines, modules or this record go: the job leaves the queue, no pair not yet started is built, and a
 * build in flight is waited for. */
static void vk_mdi_job_forget(vk_mdi_variants *variants)
{
    if (!variants) return;
    for (;;) {
        vk_pa_lock();
        if (variants->job_state == VK_MDI_JOB_QUEUED) {
            vk_mdi_job_unlink_locked(variants);
            variants->job_state = VK_MDI_JOB_IDLE;
        }
        variants->job_want = __atomic_load_n(&variants->built, __ATOMIC_ACQUIRE);
        const u32 state = variants->job_state;
        vk_pa_unlock();
        if (state == VK_MDI_JOB_IDLE) return;
        vk_pa_yield();
    }
}

/* Never blocks and never builds: OK with the variant of the draw's own pipeline, or why the draw goes plain (a variant a
 * worker is still making is VK_MDI_R_VARIANT_PENDING, asked for once). */
static enum vk_mdi_reason vk_mdi_variant_poll(vk_eng_pipe *program, u32 topology, VkPipeline original,
                                              VkPipeline *variant, u32 *fs_mode)
{
    if (!vk_mdi_resources_ready()) return VK_MDI_R_RESOURCES;
    if (topology >= VK_ENG_TOPOLOGIES) return VK_MDI_R_VARIANT_FAILED;
    if (!program->mdi) {
        program->mdi = vk_mdi_variants_new(program);
        if (!program->mdi) return VK_MDI_R_RESOURCES;
    }
    vk_mdi_variants *variants = program->mdi;
    if (__atomic_load_n(&variants->modules, __ATOMIC_ACQUIRE) < 0 && vk_mdi_spirv_retry_due(variants))
        vk_mdi_spirv_retry(variants, program);
    if (__atomic_load_n(&variants->modules, __ATOMIC_ACQUIRE) < 0) return variants->failure_reason;
    for (u32 depth_variant = 0; depth_variant < VK_MDI_DEPTH_VARIANTS; depth_variant++) {
        if (__atomic_load_n(&program->variant[topology][depth_variant], __ATOMIC_ACQUIRE) != original) continue;
        const u32 pair = 1u << (VK_MDI_DEPTH_VARIANTS * topology + depth_variant);
        if (__atomic_load_n(&variants->built, __ATOMIC_ACQUIRE) & pair) {
            *variant = __atomic_load_n(&variants->pipelines[topology][depth_variant], __ATOMIC_ACQUIRE);
            *fs_mode = variants->fs_mode;
            return *variant ? VK_MDI_OK : VK_MDI_R_VARIANT_FAILED;
        }
        if (!(variants->requested & pair)) {
            if (!vk_pa_request_mdi(program, topology, depth_variant)) return VK_MDI_R_NO_WORKER;
            variants->requested |= pair;
        }
        return VK_MDI_R_VARIANT_PENDING;
    }
    return VK_MDI_R_VARIANT_FAILED;
}

static void vk_mdi_release(vk_mdi_variants *variants)
{
    if (!variants) return;
    vk_mdi_job_forget(variants);
    for (u32 t = 0; t < VK_ENG_TOPOLOGIES; t++)
        for (u32 k = 0; k < VK_MDI_DEPTH_VARIANTS; k++)
            if (variants->pipelines[t][k]) pvkDestroyPipeline(s_vk.device, variants->pipelines[t][k], NULL);
    if (variants->vs_module) pvkDestroyShaderModule(s_vk.device, variants->vs_module, NULL);
    if (variants->fs_module) pvkDestroyShaderModule(s_vk.device, variants->fs_module, NULL);
    vk_mdi_drop_copies(variants);
    free(variants);
}
