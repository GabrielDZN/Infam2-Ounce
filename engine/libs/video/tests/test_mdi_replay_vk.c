/* The production grouping and resources (vk_mdi_groups.inc, vk_mdi_resources.inc, and the shadow instancer's flush hooks they
 * share) recording real Vulkan commands on every device: the same draw sequence is recorded with grouping off and on, over three
 * programs (both stages indexed, a fragment stage the rewriter refuses so the pixel window stays fixed, and a fragment stage
 * without constants) with an ineligible draw, other capacities and minimum group sizes, and the images must be identical.
 * The variants come from the production job queue (vk_mdi_job_*), which a stand-in pipeline worker drains between sequences: while
 * it has not run the draws go plain and nothing is built on the recording side; with no worker at all they go plain too.
 * Also checked: the queue and the wait before a program's release (a build in flight is waited for, a queued job is dropped), and
 * the looks for a program's SPIR-V that is not in the shader cache yet (every few frames, a few times).
 * Shadow-pass sequences (PS3_VK_MDI_SHADOW): draws into a shadow-routed depth object, the same mesh drawn again in runs, recorded plain,
 * through the shadow instancer alone, through the multi-draw groups alone and through both, with the switch off and on, from cold and
 * hot programs, over a vertex stage the instancer takes and one it refuses. Groups of 64, 128 and 256 draws, with and without a shadow
 * pass, and a device limit on draws per call below the group size, each against the plain recording.
 * Usage: test_mdi_replay_vk [device name substring]. Exit 0 when every device that has the two features passes. */
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <unistd.h>
#include "../vk_shadow_spirv.h"
#include "mdi_test_spv.h"
#include "mdi_test_constant_rows_spv.h"
#include "mdi_test_vk.h"

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
enum { VK_ENG_TOPOLOGIES = 5, VK_ENG_MAX_OBJ = 4 };
typedef struct { VkBuffer buf; VkDeviceSize size; void *ptr; int coherent; } vk_buffer;
typedef struct { VkShaderModule vs, fs; VkPipelineLayout layout; } vk_ev_in;
typedef struct vk_eng_pipe {
    struct vk_shadow_variants *shadow;
    struct vk_mdi_variants *mdi;
    u32 mdi_retry_epoch;
    u8 mdi_hint;
    VkPipeline variant[VK_ENG_TOPOLOGIES][4];
    u32 key_ok, key[2];
    u32 cube_mask, vol_mask;
    VkShaderModule vs, fs;
} vk_eng_pipe;
typedef struct { const u32 *w; size_t n; } vk_sc_mem_ent;

#define RSX_SPIRV_VPCONST_BINDING 0u
#define RSX_SPIRV_PSCONST_BINDING 1u
static struct { VkDevice device; VkPhysicalDevice phys; VkCommandBuffer cmd; } s_vk;
static struct { VkPipelineLayout pipe_layout; VkDescriptorSetLayout set_layout; } s_g;
static struct { int rp_open; vk_buffer uarena; VkDeviceSize ualign, ucur; u8 *shadow; } s_batch;
static struct { int verify; } s_fdb;
static struct { int on; } s_fdc;
static struct { int phase; } s_rtd;
static struct { unsigned depth; } s_eng_bound;
static struct { int route_shadow; } s_eobj[VK_ENG_MAX_OBJ];
enum { RSX_MAX_TEXTURES = 16, VK_ENG_MAX_PIPE = 8, RSX_CONSTANT_ROWS = 512 };
typedef struct { u8 bytes[8]; } rsx_be_sampler_desc;
static struct { u32 pipeline, tex_mask, vs_bytes, ps_bytes, tex[RSX_MAX_TEXTURES]; rsx_be_sampler_desc samp[RSX_MAX_TEXTURES]; int vs_ranged; const u8 *vs_rows; u32 vs_first, vs_count, vs_tail_off, vs_tail_bytes; u8 vs_tail[64]; } s_e2;
static vk_eng_pipe s_epipe[VK_ENG_MAX_PIPE];
static struct { u32 descriptor_offsets[2]; } s_ecs;
static u32 s_dset_gen, s_gp_ops[8];
static _Thread_local u32 vk_shadow_pending_count;
static int s_bt_on;
static _Thread_local int t_tq_worker;
static int grouping_on;

#define pvkGetPhysicalDeviceProperties vkGetPhysicalDeviceProperties
#define pvkCreateDescriptorSetLayout vkCreateDescriptorSetLayout
#define pvkCreatePipelineLayout vkCreatePipelineLayout
#define pvkCreateDescriptorPool vkCreateDescriptorPool
#define pvkAllocateDescriptorSets vkAllocateDescriptorSets
#define pvkUpdateDescriptorSets vkUpdateDescriptorSets
#define pvkDestroyDescriptorPool vkDestroyDescriptorPool
#define pvkDestroyPipelineLayout vkDestroyPipelineLayout
#define pvkDestroyDescriptorSetLayout vkDestroyDescriptorSetLayout
#define pvkCreateShaderModule vkCreateShaderModule
#define pvkDestroyShaderModule vkDestroyShaderModule
#define pvkDestroyPipeline vkDestroyPipeline
#define pvkCmdBindPipeline vkCmdBindPipeline
#define pvkCmdBindDescriptorSets vkCmdBindDescriptorSets
#define pvkCmdDrawIndexed counting_draw_indexed
#define pvkCmdDrawIndexedIndirect vkCmdDrawIndexedIndirect

static unsigned instanced_draw_calls, instances_in_instanced_draw_calls;
static void counting_draw_indexed(VkCommandBuffer cmd, u32 index_count, u32 instances, u32 first_index, int32_t vertex_offset, u32 first_instance)
{
    if (instances > 1) {
        ++instanced_draw_calls;
        instances_in_instanced_draw_calls += instances;
    }
    vkCmdDrawIndexed(cmd, index_count, instances, first_index, vertex_offset, first_instance);
}

static mdi_rig rig;
enum { KEY_VS = 100, KEY_PS = 101, KEY_PS_ODD = 102, KEY_PS_PLAIN = 103, KEY_LATE_VS = 104, KEY_CONSTANT_ROWS_VS = 105 };
static int late_spirv_in_the_cache;
static unsigned late_spirv_lookups;
static const vk_sc_mem_ent *vk_sc_mem_get(u32 key)
{
    static const vk_sc_mem_ent entries[] = {
        { k_mdi_test_vs_spv, sizeof k_mdi_test_vs_spv / 4 }, { k_mdi_test_ps_spv, sizeof k_mdi_test_ps_spv / 4 },
        { k_mdi_test_ps_odd_spv, sizeof k_mdi_test_ps_odd_spv / 4 }, { k_mdi_test_ps_plain_spv, sizeof k_mdi_test_ps_plain_spv / 4 } };
    static const vk_sc_mem_ent constant_rows_entry = { k_mdi_test_vs_constant_rows_spv, sizeof k_mdi_test_vs_constant_rows_spv / 4 };
    if (key == KEY_LATE_VS) {
        ++late_spirv_lookups;
        return late_spirv_in_the_cache ? &entries[0] : NULL;
    }
    if (key == KEY_CONSTANT_ROWS_VS) return &constant_rows_entry;
    return key >= KEY_VS && key <= KEY_PS_PLAIN ? &entries[key - KEY_VS] : NULL;
}
static void vk_ev_from(vk_eng_pipe *p, u32 topology, u32 k, int negative, vk_ev_in *in)
{
    (void)topology; (void)k; (void)negative;
    *in = (vk_ev_in){ p->vs, p->fs, VK_NULL_HANDLE };
}
static unsigned variants_built, instancer_variants_built;
static int build_gate_closed, build_entered;
static VkResult vk_eng_variant_build(vk_ev_in *in, VkPipeline *pipeline, int background)
{
    if (background) {
        __atomic_store_n(&build_entered, 1, __ATOMIC_RELEASE);
        while (__atomic_load_n(&build_gate_closed, __ATOMIC_ACQUIRE)) sched_yield();
    }
    *pipeline = mdi_rig_make_pipeline(&rig, in->vs, in->fs, in->layout ? in->layout : s_g.pipe_layout);
    __atomic_add_fetch(background ? &variants_built : &instancer_variants_built, 1u, __ATOMIC_RELAXED);
    return VK_SUCCESS;
}
static u64 vk_fnv1a64(const void *data, size_t size, u64 seed)
{
    const u8 *bytes = data;
    for (size_t i = 0; i < size; i++) seed = (seed ^ bytes[i]) * 0x100000001B3ull;
    return seed;
}
/* The pipeline workers' lock, as vk_pipe_async.inc has it. */
static pthread_mutex_t s_pa_mx = PTHREAD_MUTEX_INITIALIZER;
static void vk_pa_lock(void) { pthread_mutex_lock(&s_pa_mx); }
static void vk_pa_unlock(void) { pthread_mutex_unlock(&s_pa_mx); }
static void vk_pa_wake(int all) { (void)all; }
static void vk_pa_yield(void) { sched_yield(); }
static int vk_mdi_job_request(struct vk_mdi_variants *variants, u32 topology, u32 depth_variant);
static int worker_available;
static unsigned request_count;
static int vk_pa_request_mdi(vk_eng_pipe *program, u32 topology, u32 depth_variant)
{
    if (!worker_available) return 0;
    ++request_count;
    return vk_mdi_job_request(program->mdi, topology, depth_variant);
}
static inline int vk_mdi_on(void) { return grouping_on; }
/* PS3_VK_CONST_GPU is off in this harness: the instancer reads its rows from the arena, and no draw has a GPU vertex window. */
enum { NO_GPU_VERTEX_WINDOW = 0 };
static int vk_cg_active(void) { return 0; }
static VkDescriptorSet vk_cg_batch_set(int vs_gpu) { (void)vs_gpu; return VK_NULL_HANDLE; }

#include "../vk_shadow_instances.inc"
#include "../vk_mdi_groups.inc"
#include "../vk_mdi_resources.inc"

_Thread_local rsx_fifo_draw_scope *rsx_current_draw_scope;
static rsx_fifo_draw_scope draw_scope;

enum {
    DRAWS = 24, GRID_COLUMNS = 8, VS_WINDOW_SLOT = 34 * 256, PS_WINDOW_SLOT = 256, VERTICES_PER_DRAW = 4, INDICES_PER_DRAW = 6,
    INDEX_BASE = 64, PROGRAMS = 3, INELIGIBLE_MIDDLE_DRAW = 5, INELIGIBLE_LAST_DRAW = 23, FIXED_WINDOW_ODD_DRAW = 11, EXPECTED_GROUPS = 5, EXPECTED_DRAWS_IN_GROUPS = 21,
    SMALL_CAPACITY = 3, LONGEST_SEQUENCE = 2 * VK_MDI_CAP_MAX + 5, DEVICE_LIMIT_BELOW_THE_CAPACITY = 100, MINIMUM_GROUP_OF_TWO = 2
};
typedef struct { vk_eng_pipe program; VkPipeline pipe; u32 ps_bytes; enum vk_mdi_fs_mode expected_mode; } replay_program;
static replay_program programs[PROGRAMS], constant_row_programs[PROGRAMS];

/* What a recorded sequence is made of. The original 24 draws are each their own mesh; the shared-mesh sequence draws the same mesh
 * again in runs (what the shadow instancer joins) over the same three programs; the long run is one program's draws over the
 * windows of the first 24, as many as the capacities asked for need. */
typedef enum { SEQUENCE_ORIGINAL, SEQUENCE_SHARED_MESHES, SEQUENCE_LONG_RUN } sequence_kind;
typedef struct {
    sequence_kind kind;
    replay_program *programs;
    unsigned draws;
    int in_shadow_pass, multi_draw_takes_shadow_draws, instancer_enabled;
    unsigned initial_hint;
} sequence_setup;
static const sequence_setup original_sequence = { SEQUENCE_ORIGINAL, programs, DRAWS, 0, 0, 0, 0 };
static const sequence_setup *current_sequence = &original_sequence;
static const unsigned shared_mesh_of_draw[DRAWS] = { 0, 0, 0, 0, 1, 2, 3, 4, 5, 5, 5, 6, 7, 8, 9, 10, 11, 11, 11, 12, 13, 14, 15, 16 };
static struct { int valid; VkPipeline pipe; VkDescriptorSet set; u32 vs, ps; VkBuffer vb, ib; VkDeviceSize vo, io; } believed;

static unsigned program_of_draw(unsigned d) { return d < 8 ? 0 : d < 12 ? 1 : d < 16 ? 2 : 0; }
typedef struct { unsigned program, mesh; u32 vs, ps; int eligible; } draw_description;
static unsigned first_draw_of_mesh_run(unsigned d)
{
    unsigned first = d;
    while (first && program_of_draw(first - 1) == program_of_draw(d) && shared_mesh_of_draw[first - 1] == shared_mesh_of_draw[d]) first--;
    return first;
}
static u32 vs_window(unsigned d) { return d * VS_WINDOW_SLOT; }
static u32 ps_window(unsigned d)
{
    const unsigned program = program_of_draw(d);
    unsigned first = d;
    while (first && program_of_draw(first - 1) == program) first--;
    const int sharesFirstWindow = program == 1 && d != FIXED_WINDOW_ODD_DRAW;
    return DRAWS * VS_WINDOW_SLOT + (sharesFirstWindow ? first : d) * PS_WINDOW_SLOT;
}
static VkDeviceSize windows_end(void) { return DRAWS * VS_WINDOW_SLOT + DRAWS * PS_WINDOW_SLOT; }
static VkDeviceSize vertex_offset(unsigned d) { return (VkDeviceSize)d * VERTICES_PER_DRAW * MDI_RIG_VERTEX_STRIDE; }
static VkDeviceSize index_offset(unsigned d) { return INDEX_BASE + (VkDeviceSize)d * INDICES_PER_DRAW * sizeof(u32); }
static int draw_is_eligible(unsigned d) { return d != INELIGIBLE_MIDDLE_DRAW && d != INELIGIBLE_LAST_DRAW; }
static draw_description describe_draw(unsigned d)
{
    switch (current_sequence->kind) {
    case SEQUENCE_SHARED_MESHES:
        return (draw_description){ program_of_draw(d), shared_mesh_of_draw[d], vs_window(d), ps_window(first_draw_of_mesh_run(d)), draw_is_eligible(d) };
    case SEQUENCE_LONG_RUN:
        return (draw_description){ 0, d, vs_window(d % DRAWS), ps_window(d % DRAWS), 1 };
    case SEQUENCE_ORIGINAL:
        break;
    }
    return (draw_description){ program_of_draw(d), d, vs_window(d), ps_window(d), draw_is_eligible(d) };
}

static void write_row(u8 *window, unsigned row, float a, float b, float c, float d)
{
    const float v[4] = { a, b, c, d };
    memcpy(window + row * 16u, v, sizeof v);
}
static void fill_scene(void)
{
    u8 *arena = rig.arena.mapped;
    for (unsigned d = 0; d < DRAWS; d++) {
        const float column = (float)(d % GRID_COLUMNS), row = (float)(d / GRID_COLUMNS), id = (float)d / 32.0f;
        u8 *vs = arena + vs_window(d), *ps = arena + ps_window(d);
        write_row(vs, 0, 0.125f, 0.33f, 0, 0);
        write_row(vs, 1, column * 0.125f, row * 0.33f, 0, 0);
        write_row(vs, 2, id, 0.5f - id / 2, 0.125f, 0);
        write_row(vs, 3, 0.25f, id, 0.5f, 0);
        write_row(vs, 7, id / 2, 0.5f - id / 2, 0.25f, 0.5f);
        write_row(vs, 511, 0.5f - id / 2, id / 2, id, 0.25f);
        write_row(vs, 512, 2.0f, 2.0f, 0, 0);
        write_row(vs, 513, -1.0f + (float)(d % 3) * 0.03125f, -1.0f, 0, 0);
        write_row(ps, 2, id, 0.25f, 0.5f - id / 2, 0.5f);
        write_row(ps, 5, 0.5f - id / 2, id, 0.125f, 0.25f);
        write_row(ps, 8, 0.125f, 0.0625f * (float)(d % 4), id / 2, 0.5f);
        write_row(ps, 9, id, 0.5f - id / 2, 0.0625f, 0.25f);
    }
    float *vertices = rig.vertices.mapped;
    u32 *indices = (u32 *)((u8 *)rig.indices.mapped);
    static const float corner[VERTICES_PER_DRAW][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 1 } };
    static const u32 full_quad[INDICES_PER_DRAW] = { 0, 1, 2, 2, 1, 3 };
    static const u32 half_quad[INDICES_PER_DRAW] = { 0, 1, 2, 0, 1, 2 };
    (void)indices;
    for (unsigned d = 0; d < LONGEST_SEQUENCE; d++) {
        const float shrink = 1.0f - 0.0625f * (float)(d % 5);
        for (unsigned v = 0; v < VERTICES_PER_DRAW; v++) {
            float *vertex = vertices + (size_t)(d * VERTICES_PER_DRAW + v) * 4;
            vertex[0] = corner[v][0] * shrink; vertex[1] = corner[v][1] * shrink; vertex[2] = (float)(v & 1u); vertex[3] = 1.0f;
        }
        memcpy((u8 *)rig.indices.mapped + index_offset(d), d % 2 ? half_quad : full_quad, sizeof full_quad);
    }
}

static void order_pending_draws(void)
{
    if (vk_shadow_pending_count) vk_shadow_flush();
}

/* The draw body of rsx_vulkan_backend.c: pipeline bind, join, the binds a joined draw skips, then the draw. */
static void issue_draw(unsigned d)
{
    const draw_description description = describe_draw(d);
    replay_program *program = &current_sequence->programs[description.program];
    const VkDescriptorSet set = rig.set0;
    const VkBuffer vb = rig.vertices.buffer, ib = rig.indices.buffer;
    const VkDeviceSize vo = vertex_offset(description.mesh), io = index_offset(description.mesh);
    const u32 vs = description.vs, ps = description.ps, stride = MDI_RIG_VERTEX_STRIDE;
    const int eligible = description.eligible;
    s_e2.vs_bytes = MDI_RIG_VS_WINDOW_BYTES;
    s_e2.ps_bytes = program->ps_bytes;
    const int known = believed.valid;
    if (!known || believed.pipe != program->pipe) {
        if (vk_shadow_pending_count) vk_shadow_before_pipeline_bind(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS);
        vkCmdBindPipeline(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, program->pipe);
    }
    if (known && eligible &&
        (vk_shadow_join(&program->program, program->pipe, set, vb, vo, ib, io, INDICES_PER_DRAW, vs, ps) ||
         (grouping_on && vk_mdi_join(&program->program, program->pipe, set, vb, vo, ib, io, INDICES_PER_DRAW, stride, vs, ps))))
        return;
    vk_mdi_settle_group_before_binds();
    if (!known || believed.set != set || s_ecs.descriptor_offsets[0] != vs || s_ecs.descriptor_offsets[1] != ps) {
        if (vk_shadow_pending_count) vk_shadow_before_descriptor_bind(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_g.pipe_layout, 0, 1, 2);
        const u32 dynamic[2] = { vs, ps };
        vkCmdBindDescriptorSets(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_g.pipe_layout, 0, 1, &set, 2, dynamic);
        s_ecs.descriptor_offsets[0] = vs;
        s_ecs.descriptor_offsets[1] = ps;
    }
    if (!known || believed.vb != vb || believed.vo != vo) {
        order_pending_draws();
        vkCmdBindVertexBuffers(s_vk.cmd, 0, 1, &vb, &vo);
    }
    if (!known || believed.ib != ib || believed.io != io) {
        order_pending_draws();
        vkCmdBindIndexBuffer(s_vk.cmd, ib, io, VK_INDEX_TYPE_UINT32);
    }
    believed = (typeof(believed)){ 1, program->pipe, set, vs, ps, vb, ib, vo, io };
    if (!vk_mdi_draw(eligible && grouping_on, &program->program, 0, program->pipe, set, vb, vo, ib, io, INDICES_PER_DRAW, stride, vs, ps))
        vk_shadow_draw(eligible, &program->program, 0, program->pipe, set, vb, vo, ib, io, INDICES_PER_DRAW, vs, ps, NO_GPU_VERTEX_WINDOW);
}

static void record_sequence_as(const sequence_setup *setup, int grouped, u32 capacity, u32 minimum_group, uint8_t *pixels)
{
    current_sequence = setup;
    grouping_on = grouped;
    free(mdi_group.draws);
    mdi_group.draws = NULL;
    s_mdi.cap = capacity;
    s_mdi.min_group = minimum_group;
    s_mdi.takes_shadow_draws = setup->multi_draw_takes_shadow_draws;
    s_eobj[1].route_shadow = setup->in_shadow_pass;
    shadow_group.enabled = setup->instancer_enabled ? 1 : -1;
    instanced_draw_calls = instances_in_instanced_draw_calls = 0;
    ++s_mdi.epoch;
    memset(&s_mdi.stats, 0, sizeof s_mdi.stats);
    memset(&believed, 0, sizeof believed);
    for (unsigned i = 0; i < PROGRAMS; i++) { setup->programs[i].program.mdi_hint = (u8)setup->initial_hint; setup->programs[i].program.mdi_retry_epoch = 0; }
    vk_shadow_pending_count = 0;
    vk_mdi_flush_hook = NULL;
    draw_scope.finish = NULL;
    rsx_current_draw_scope = &draw_scope;
    s_batch.ucur = windows_end();
    ++s_dset_gen;
    mdi_rig_begin_pass(&rig);
    s_vk.cmd = rig.cmd;
    for (unsigned d = 0; d < setup->draws; d++) issue_draw(d);
    if (draw_scope.finish) draw_scope.finish();
    draw_scope.finish = NULL;
    assert(!vk_shadow_pending_count && !vk_mdi_flush_hook);
    mdi_rig_end_pass_and_read(&rig, pixels);
    s_eobj[1].route_shadow = 0;
    current_sequence = &original_sequence;
}
static void record_sequence(int grouped, u32 capacity, u32 minimum_group, uint8_t *pixels)
{
    record_sequence_as(&original_sequence, grouped, capacity, minimum_group, pixels);
}

/* What a pipeline worker does with the jobs the recording side queued (vk_pa_worker's loop, for this queue). */
static void drain_job_queue(void)
{
    for (;;) {
        vk_pa_lock();
        vk_mdi_variants *job = vk_mdi_job_take_locked();
        vk_pa_unlock();
        if (!job) break;
        vk_mdi_job_run(job);
    }
}
static void run_pipeline_worker(void)
{
    drain_job_queue();
    request_count = 0;
}

static void make_programs(replay_program *set, u32 vertex_key, const u32 *vertex_words, size_t vertex_length)
{
    const VkShaderModule vs = mdi_rig_make_module(&rig, vertex_words, vertex_length);
    const struct { u32 fragment_key; const u32 *words; size_t length; u32 ps_bytes; enum vk_mdi_fs_mode mode; } shapes[PROGRAMS] = {
        { KEY_PS, k_mdi_test_ps_spv, sizeof k_mdi_test_ps_spv / 4, MDI_RIG_PS_WINDOW_BYTES, VK_MDI_FS_INDEXED },
        { KEY_PS_ODD, k_mdi_test_ps_odd_spv, sizeof k_mdi_test_ps_odd_spv / 4, MDI_RIG_PS_WINDOW_BYTES, VK_MDI_FS_FIXED_WINDOW },
        { KEY_PS_PLAIN, k_mdi_test_ps_plain_spv, sizeof k_mdi_test_ps_plain_spv / 4, 0, VK_MDI_FS_NONE } };
    for (unsigned i = 0; i < PROGRAMS; i++) {
        memset(&set[i], 0, sizeof set[i]);
        set[i].program.vs = vs;
        set[i].program.fs = mdi_rig_make_module(&rig, shapes[i].words, shapes[i].length);
        set[i].program.key_ok = 3;
        set[i].program.key[0] = vertex_key;
        set[i].program.key[1] = shapes[i].fragment_key;
        set[i].pipe = mdi_rig_make_pipeline(&rig, vs, set[i].program.fs, rig.layout1);
        set[i].program.variant[0][0] = set[i].pipe;
        set[i].ps_bytes = shapes[i].ps_bytes;
        set[i].expected_mode = shapes[i].mode;
    }
}

static VkDeviceSize block_cursor_after(const u32 *group_sizes, unsigned groups)
{
    VkDeviceSize cursor = windows_end();
    for (unsigned g = 0; g < groups; g++)
        cursor = (cursor + MDI_RIG_WINDOW_ALIGN - 1) / MDI_RIG_WINDOW_ALIGN * MDI_RIG_WINDOW_ALIGN + vk_mdi_block_bytes(group_sizes[g]);
    return cursor;
}

static int expect_image(const char *label, const uint8_t *plain, const uint8_t *grouped)
{
    const int same = !memcmp(plain, grouped, MDI_RIG_IMAGE_SIZE * MDI_RIG_IMAGE_SIZE * 4);
    printf("  %-40s groups %llu draws in groups %llu largest %llu: %s\n", label, (unsigned long long)s_mdi.stats.groups,
           (unsigned long long)s_mdi.stats.draws_in_groups, (unsigned long long)s_mdi.stats.largest, same ? "identical" : "DIFFERENT");
    if (!same) printf("  %u pixels differ\n", mdi_rig_differing_pixels(plain, grouped));
    return same;
}
static int expect_counts(const char *label, u64 groups, u64 draws_in_groups)
{
    const int right = s_mdi.stats.groups == groups && s_mdi.stats.draws_in_groups == draws_in_groups;
    if (!right) printf("  %s: expected %llu groups with %llu draws\n", label, (unsigned long long)groups, (unsigned long long)draws_in_groups);
    return right;
}

static int check_interface_limit(void)
{
    int failed = 0;
    for (unsigned limit_components = 11; limit_components <= 12; limit_components++) {
        s_mdi.max_vertex_output_components = s_mdi.max_fragment_input_components = limit_components;
        vk_eng_pipe *program = &programs[0].program;
        vk_mdi_release(program->mdi);
        program->mdi = NULL;
        request_count = 0;
        VkPipeline variant = VK_NULL_HANDLE;
        u32 mode = 0;
        const unsigned built_before = variants_built;
        worker_available = 1;
        const enum vk_mdi_reason first = vk_mdi_variant_poll(program, 0, programs[0].pipe, &variant, &mode);
        run_pipeline_worker();
        const enum vk_mdi_reason second = vk_mdi_variant_poll(program, 0, programs[0].pipe, &variant, &mode);
        const int blocked = limit_components == 11;
        const int right = first == VK_MDI_R_VARIANT_PENDING && second == (blocked ? VK_MDI_R_INTERFACE_LIMIT : VK_MDI_OK) &&
                          (blocked ? !program->mdi->vs_module && variants_built == built_before : variant && variants_built == built_before + 1);
        printf("  interface of %u components: %s\n", limit_components, right ? "ok" : "WRONG");
        if (!right) failed = 1;
    }
    return failed;
}

enum { THREAD_WAIT_MILLISECONDS = 5000, BLOCKED_RELEASE_PROBE_MICROSECONDS = 50000, SECOND_TOPOLOGY = 1 };
static int release_returned;
static void *thread_drains_the_job_queue(void *unused) { (void)unused; drain_job_queue(); return NULL; }
static void *thread_releases_variants(void *variants)
{
    vk_mdi_release(variants);
    __atomic_store_n(&release_returned, 1, __ATOMIC_RELEASE);
    return NULL;
}
static int wait_until_a_build_is_running(void)
{
    for (unsigned waited = 0; waited < THREAD_WAIT_MILLISECONDS; waited++) {
        if (__atomic_load_n(&build_entered, __ATOMIC_ACQUIRE)) return 1;
        usleep(1000);
    }
    return 0;
}
static enum vk_mdi_reason poll_pair(vk_eng_pipe *program, u32 topology, const VkPipeline original)
{
    VkPipeline variant = VK_NULL_HANDLE;
    u32 mode = 0;
    return vk_mdi_variant_poll(program, topology, original, &variant, &mode);
}
static int expect_poll(const char *label, vk_eng_pipe *program, u32 topology, const VkPipeline original, enum vk_mdi_reason expected)
{
    const enum vk_mdi_reason got = poll_pair(program, topology, original);
    if (got != expected) printf("  %s: poll gave %d, expected %d\n", label, (int)got, (int)expected);
    return got == expected;
}
static int queue_is_empty(void)
{
    vk_pa_lock();
    vk_mdi_variants *job = vk_mdi_job_take_locked();
    vk_pa_unlock();
    return !job;
}

/* The queue the pipeline workers serve, and what a program's release does to it. */
static int check_job_queue(void)
{
    int failed = 0;
    vk_eng_pipe *program = &programs[0].program;
    const VkPipeline original = programs[0].pipe;
    program->variant[SECOND_TOPOLOGY][0] = original;
    vk_mdi_release(program->mdi);
    program->mdi = NULL;
    worker_available = 1;
    request_count = 0;

    /* Two pairs asked of one program make one job, and the worker builds both. */
    failed |= !expect_poll("first pair", program, 0, original, VK_MDI_R_VARIANT_PENDING);
    failed |= !expect_poll("second pair", program, SECOND_TOPOLOGY, original, VK_MDI_R_VARIANT_PENDING);
    vk_pa_lock();
    vk_mdi_variants *job = vk_mdi_job_take_locked(), *second_job = vk_mdi_job_take_locked();
    vk_pa_unlock();
    const int one_job = job == program->mdi && !second_job && job->job_state == VK_MDI_JOB_RUNNING;
    vk_mdi_job_run(job);
    const int built_both = job->job_state == VK_MDI_JOB_IDLE && queue_is_empty();
    failed |= !expect_poll("first pair built", program, 0, original, VK_MDI_OK);
    failed |= !expect_poll("second pair built", program, SECOND_TOPOLOGY, original, VK_MDI_OK);
    printf("  two pairs, one job: %s\n", one_job && built_both ? "ok" : "WRONG");
    failed |= !(one_job && built_both);

    /* A pair asked while the job runs is built by that run. */
    vk_mdi_release(program->mdi);
    program->mdi = NULL;
    variants_built = 0;
    build_entered = 0;
    build_gate_closed = 1;
    failed |= !expect_poll("first pair, running", program, 0, original, VK_MDI_R_VARIANT_PENDING);
    pthread_t worker;
    pthread_create(&worker, NULL, thread_drains_the_job_queue, NULL);
    const int started = wait_until_a_build_is_running();
    failed |= !expect_poll("second pair, running", program, SECOND_TOPOLOGY, original, VK_MDI_R_VARIANT_PENDING);
    const int not_requeued = queue_is_empty();
    __atomic_store_n(&build_gate_closed, 0, __ATOMIC_RELEASE);
    pthread_join(worker, NULL);
    const int both_by_one_run = started && not_requeued && variants_built == 2 && program->mdi->job_state == VK_MDI_JOB_IDLE;
    printf("  a pair asked while the job runs: %s\n", both_by_one_run ? "ok" : "WRONG");
    failed |= !both_by_one_run;

    /* A release drops a job that is still queued, without building anything. */
    vk_mdi_release(program->mdi);
    program->mdi = NULL;
    variants_built = 0;
    failed |= !expect_poll("queued", program, 0, original, VK_MDI_R_VARIANT_PENDING);
    vk_mdi_release(program->mdi);
    program->mdi = NULL;
    const int dropped = queue_is_empty() && !variants_built;
    printf("  release of a queued job: %s\n", dropped ? "ok" : "WRONG");
    failed |= !dropped;

    /* A release waits for the build in flight, and the pair not yet started is not built. */
    variants_built = 0;
    build_entered = 0;
    release_returned = 0;
    build_gate_closed = 1;
    failed |= !expect_poll("first pair, release", program, 0, original, VK_MDI_R_VARIANT_PENDING);
    failed |= !expect_poll("second pair, release", program, SECOND_TOPOLOGY, original, VK_MDI_R_VARIANT_PENDING);
    pthread_create(&worker, NULL, thread_drains_the_job_queue, NULL);
    const int running = wait_until_a_build_is_running();
    pthread_t releaser;
    pthread_create(&releaser, NULL, thread_releases_variants, program->mdi);
    usleep(BLOCKED_RELEASE_PROBE_MICROSECONDS);
    const int waited = running && !__atomic_load_n(&release_returned, __ATOMIC_ACQUIRE);
    __atomic_store_n(&build_gate_closed, 0, __ATOMIC_RELEASE);
    pthread_join(releaser, NULL);
    pthread_join(worker, NULL);
    program->mdi = NULL;
    const int right = waited && release_returned && variants_built == 1 && queue_is_empty();
    printf("  release while a build runs (waited %d, builds %u): %s\n", waited, variants_built, right ? "ok" : "WRONG");
    failed |= !right;
    program->variant[SECOND_TOPOLOGY][0] = VK_NULL_HANDLE;
    worker_available = 0;
    return failed;
}

/* A program whose SPIR-V is not in the shader cache is looked for again every few frames, a few times, and the looks are counted. */
static int check_spirv_lookups(void)
{
    int failed = 0;
    vk_eng_pipe *program = &programs[0].program;
    const VkPipeline original = programs[0].pipe;
    const u32 key = program->key[0];
    program->key[0] = KEY_LATE_VS;
    vk_mdi_release(program->mdi);
    program->mdi = NULL;
    worker_available = 1;
    request_count = 0;
    late_spirv_in_the_cache = 0;
    s_mdi.epoch = 1000;
    const u64 retries_before = s_mdi.stats.reasons[VK_MDI_R_NO_SPIRV_RETRY];
    const unsigned looks_before = late_spirv_lookups;
    failed |= !expect_poll("no spirv", program, 0, original, VK_MDI_R_NO_SPIRV);
    s_mdi.epoch += VK_MDI_SPIRV_RETRY_FRAMES - 1;
    failed |= !expect_poll("no spirv, too soon", program, 0, original, VK_MDI_R_NO_SPIRV);
    const int quiet_until_due = late_spirv_lookups == looks_before + 1 && s_mdi.stats.reasons[VK_MDI_R_NO_SPIRV_RETRY] == retries_before;
    s_mdi.epoch += 1;
    failed |= !expect_poll("no spirv, looked again", program, 0, original, VK_MDI_R_NO_SPIRV);
    const int looked_again = late_spirv_lookups == looks_before + 2 && s_mdi.stats.reasons[VK_MDI_R_NO_SPIRV_RETRY] == retries_before + 1;
    late_spirv_in_the_cache = 1;
    s_mdi.epoch += VK_MDI_SPIRV_RETRY_FRAMES - 1;
    failed |= !expect_poll("spirv arrived, too soon", program, 0, original, VK_MDI_R_NO_SPIRV);
    s_mdi.epoch += 1;
    failed |= !expect_poll("spirv arrived", program, 0, original, VK_MDI_R_VARIANT_PENDING);
    run_pipeline_worker();
    failed |= !expect_poll("spirv arrived, built", program, 0, original, VK_MDI_OK);
    const int counted = s_mdi.stats.reasons[VK_MDI_R_NO_SPIRV_RETRY] == retries_before + 2;
    printf("  spirv looked for again after %d frames: %s\n", (int)VK_MDI_SPIRV_RETRY_FRAMES,
           quiet_until_due && looked_again && counted ? "ok" : "WRONG");
    failed |= !(quiet_until_due && looked_again && counted);

    vk_mdi_release(program->mdi);
    program->mdi = NULL;
    late_spirv_in_the_cache = 0;
    const u64 retries_start = s_mdi.stats.reasons[VK_MDI_R_NO_SPIRV_RETRY];
    failed |= !expect_poll("never arrives", program, 0, original, VK_MDI_R_NO_SPIRV);
    for (unsigned frame = 0; frame < 4 * VK_MDI_SPIRV_ATTEMPTS; frame++) {
        s_mdi.epoch += VK_MDI_SPIRV_RETRY_FRAMES;
        failed |= !expect_poll("never arrives, again", program, 0, original, VK_MDI_R_NO_SPIRV);
    }
    late_spirv_in_the_cache = 1;
    s_mdi.epoch += VK_MDI_SPIRV_RETRY_FRAMES;
    failed |= !expect_poll("arrives too late", program, 0, original, VK_MDI_R_NO_SPIRV);
    const int bounded = s_mdi.stats.reasons[VK_MDI_R_NO_SPIRV_RETRY] == retries_start + VK_MDI_SPIRV_ATTEMPTS - 1;
    printf("  spirv looked for %d times and no more: %s\n", (int)VK_MDI_SPIRV_ATTEMPTS, bounded ? "ok" : "WRONG");
    failed |= !bounded;
    vk_mdi_release(program->mdi);
    program->mdi = NULL;
    program->key[0] = key;
    late_spirv_in_the_cache = 0;
    worker_available = 0;
    return failed;
}

enum { IMAGE_BYTES = MDI_RIG_IMAGE_SIZE * MDI_RIG_IMAGE_SIZE * 4 };

/* Asks for the variants of every program of a set (a sequence over hot programs forms a group in each), then lets the worker build them. */
static void build_variants_of_programs(replay_program *set)
{
    const sequence_setup every_program_hot = { SEQUENCE_ORIGINAL, set, DRAWS, 0, 0, 0, VK_MDI_HINT_MAX };
    uint8_t *discarded = malloc(IMAGE_BYTES);
    worker_available = 1;
    record_sequence_as(&every_program_hot, 1, VK_MDI_CAP_DEFAULT, MINIMUM_GROUP_OF_TWO, discarded);
    run_pipeline_worker();
    free(discarded);
}

typedef struct {
    const char *label;
    replay_program *programs;
    int grouped, switch_on, instancer_on;
    unsigned initial_hint;
} shadow_pass_case;

/* The shared-mesh sequence in a shadow pass, every way the instancer and the groups can split it, each against the plain recording. */
static int check_shadow_pass_sequences(void)
{
    int failed = 0;
    build_variants_of_programs(programs);
    build_variants_of_programs(constant_row_programs);
    uint8_t *plain_with_constant_rows = malloc(IMAGE_BYTES), *plain_with_dynamic_rows = malloc(IMAGE_BYTES), *recorded = malloc(IMAGE_BYTES);
    const sequence_setup plain_constant_rows = { SEQUENCE_SHARED_MESHES, constant_row_programs, DRAWS, 1, 0, 0, 0 };
    const sequence_setup plain_dynamic_rows = { SEQUENCE_SHARED_MESHES, programs, DRAWS, 1, 0, 0, 0 };
    record_sequence_as(&plain_constant_rows, 0, VK_MDI_CAP_DEFAULT, MINIMUM_GROUP_OF_TWO, plain_with_constant_rows);
    record_sequence_as(&plain_dynamic_rows, 0, VK_MDI_CAP_DEFAULT, MINIMUM_GROUP_OF_TWO, plain_with_dynamic_rows);
    printf("  shadow pass, plain draws recorded: %u colours\n", mdi_rig_distinct_colours(plain_with_constant_rows));
    const shadow_pass_case cases[] = {
        { "shadow: instancer only", constant_row_programs, 0, 0, 1, 0 },
        { "shadow: groups only, switch off", constant_row_programs, 1, 0, 0, VK_MDI_HINT_MAX },
        { "shadow: groups only, switch on", constant_row_programs, 1, 1, 0, VK_MDI_HINT_MAX },
        { "shadow: both, switch off, cold", constant_row_programs, 1, 0, 1, 0 },
        { "shadow: both, switch off, hot", constant_row_programs, 1, 0, 1, VK_MDI_HINT_MAX },
        { "shadow: both, switch on, cold", constant_row_programs, 1, 1, 1, 0 },
        { "shadow: both, switch on, hot", constant_row_programs, 1, 1, 1, VK_MDI_HINT_MAX },
        { "shadow: instancer refused, switch off", programs, 1, 0, 1, VK_MDI_HINT_MAX },
        { "shadow: instancer refused, switch on", programs, 1, 1, 1, VK_MDI_HINT_MAX },
    };
    for (unsigned c = 0; c < sizeof cases / sizeof *cases; c++) {
        const shadow_pass_case *run = &cases[c];
        const sequence_setup setup = { SEQUENCE_SHARED_MESHES, run->programs, DRAWS, 1, run->switch_on, run->instancer_on, run->initial_hint };
        record_sequence_as(&setup, run->grouped, VK_MDI_CAP_DEFAULT, MINIMUM_GROUP_OF_TWO, recorded);
        const int same_image = expect_image(run->label, run->programs == programs ? plain_with_dynamic_rows : plain_with_constant_rows, recorded);
        printf("    instanced draw calls %u (%u instances), shadow draws in groups %llu, left to the instancer %llu\n", instanced_draw_calls,
               instances_in_instanced_draw_calls, (unsigned long long)s_mdi.stats.shadow_draws_in_groups, (unsigned long long)s_mdi.stats.shadow_owned);
        int right = same_image && s_mdi.stats.shadow_draws_in_groups == s_mdi.stats.draws_in_groups;
        const int instancer_working = run->instancer_on && run->programs == constant_row_programs;
        if (!run->grouped) right = right && instanced_draw_calls > 0 && !s_mdi.stats.groups;
        if (run->grouped && !run->instancer_on) right = right && s_mdi.stats.groups > 0 && !instanced_draw_calls;
        if (run->grouped && instancer_working && !run->switch_on) right = right && !s_mdi.stats.groups && instanced_draw_calls > 0 && s_mdi.stats.shadow_owned > 0;
        if (run->grouped && instancer_working && run->switch_on) right = right && s_mdi.stats.groups > 0 && !s_mdi.stats.shadow_owned;
        if (run->grouped && instancer_working && run->switch_on && !run->initial_hint) right = right && instanced_draw_calls > 0;
        if (run->grouped && run->programs == programs && run->switch_on) right = right && s_mdi.stats.groups > 0;
        if (!right) { printf("  %s: WRONG\n", run->label); failed = 1; }
    }
    free(plain_with_constant_rows); free(plain_with_dynamic_rows); free(recorded);
    return failed;
}

/* Groups of 64, 128 and 256 draws, in a shadow pass and not, and a device that takes fewer draws per call than the group size. */
static int check_group_capacities(void)
{
    static const u32 capacities[] = { 64, 128, 256 };
    printf("  the device takes %u draws in one indirect call\n", s_mdi.max_draw_count);
    int failed = 0;
    if (s_mdi.max_draw_count && s_mdi.max_draw_count < VK_MDI_CAP_MAX) {
        printf("  below %d: the capacity cases are not run\n", (int)VK_MDI_CAP_MAX);
        return 0;
    }
    build_variants_of_programs(programs);
    uint8_t *plain = malloc(IMAGE_BYTES), *grouped = malloc(IMAGE_BYTES);
    for (unsigned in_shadow_pass = 0; in_shadow_pass < 2; in_shadow_pass++)
        for (unsigned c = 0; c < sizeof capacities / sizeof *capacities; c++) {
            const u32 capacity = capacities[c], draws = 2 * capacity + 5;
            const sequence_setup setup = { SEQUENCE_LONG_RUN, programs, draws, (int)in_shadow_pass, 1, 1, VK_MDI_HINT_MAX };
            char label[64];
            snprintf(label, sizeof label, "capacity %u, %u draws%s", capacity, draws, in_shadow_pass ? ", shadow pass" : "");
            record_sequence_as(&setup, 0, capacity, MINIMUM_GROUP_OF_TWO, plain);
            record_sequence_as(&setup, 1, capacity, MINIMUM_GROUP_OF_TWO, grouped);
            const int right = expect_image(label, plain, grouped) && expect_counts(label, 3, draws) && s_mdi.stats.largest == capacity &&
                              s_mdi.stats.flushes[VK_MDI_CAUSE_CAP] == 2 && s_mdi.stats.shadow_draws_in_groups == (in_shadow_pass ? draws : 0);
            if (!right) { printf("  %s: WRONG\n", label); failed = 1; }
        }
    const u32 device_limit = s_mdi.max_draw_count, long_run = 250;
    s_mdi.max_draw_count = DEVICE_LIMIT_BELOW_THE_CAPACITY;
    const sequence_setup clamped = { SEQUENCE_LONG_RUN, programs, long_run, 1, 1, 1, VK_MDI_HINT_MAX };
    record_sequence_as(&clamped, 0, VK_MDI_CAP_MAX, MINIMUM_GROUP_OF_TWO, plain);
    record_sequence_as(&clamped, 1, VK_MDI_CAP_MAX, MINIMUM_GROUP_OF_TWO, grouped);
    const int clamp_right = expect_image("device limit of 100 under capacity 256", plain, grouped) && expect_counts("device limit", 3, long_run) &&
                            s_mdi.stats.largest == DEVICE_LIMIT_BELOW_THE_CAPACITY && s_mdi.cap == DEVICE_LIMIT_BELOW_THE_CAPACITY;
    if (!clamp_right) { printf("  device limit of %d: WRONG\n", (int)DEVICE_LIMIT_BELOW_THE_CAPACITY); failed = 1; }
    s_mdi.max_draw_count = device_limit;
    free(plain); free(grouped);
    return failed;
}

static int run_device(VkPhysicalDevice physical)
{
    memset(&rig, 0, sizeof rig);
    if (!mdi_rig_open(&rig, physical)) return 0;
    s_vk.device = rig.device; s_vk.phys = physical;
    s_g.set_layout = rig.set0_layout; s_g.pipe_layout = rig.layout1;
    s_batch.rp_open = 1; s_batch.ualign = MDI_RIG_WINDOW_ALIGN;
    s_batch.uarena = (vk_buffer){ rig.arena.buffer, MDI_RIG_ARENA_BYTES, rig.arena.mapped, 1 };
    s_eng_bound.depth = 1;
    memset(&s_mdi, 0, sizeof s_mdi);
    variants_built = 0;
    request_count = 0;
    fill_scene();
    make_programs(programs, KEY_VS, k_mdi_test_vs_spv, sizeof k_mdi_test_vs_spv / 4);
    make_programs(constant_row_programs, KEY_CONSTANT_ROWS_VS, k_mdi_test_vs_constant_rows_spv, sizeof k_mdi_test_vs_constant_rows_spv / 4);
    int failed = 0;
    const size_t bytes = MDI_RIG_IMAGE_SIZE * MDI_RIG_IMAGE_SIZE * 4;
    uint8_t *plain = malloc(bytes), *grouped = malloc(bytes);
    record_sequence(0, VK_MDI_CAP_DEFAULT, 2, plain);
    printf("  plain draws recorded: %u colours\n", mdi_rig_distinct_colours(plain));

    worker_available = 0;
    record_sequence(1, VK_MDI_CAP_DEFAULT, 2, grouped);
    failed |= !expect_image("no worker", plain, grouped) || !expect_counts("no worker", 0, 0);
    if (!s_mdi.stats.reasons[VK_MDI_R_NO_WORKER]) { printf("  no worker was not counted\n"); failed = 1; }

    worker_available = 1;
    record_sequence(1, VK_MDI_CAP_DEFAULT, 2, grouped);
    failed |= !expect_image("variants pending", plain, grouped) || !expect_counts("variants pending", 0, 0);
    if (!s_mdi.stats.reasons[VK_MDI_R_VARIANT_PENDING] || request_count != PROGRAMS || variants_built) {
        printf("  pending: %llu refusals, %u requests, %u variants built on the recording side\n",
               (unsigned long long)s_mdi.stats.reasons[VK_MDI_R_VARIANT_PENDING], request_count, variants_built);
        failed = 1;
    }
    for (unsigned i = 0; i < PROGRAMS; i++)
        if (!programs[i].program.mdi || programs[i].program.mdi->modules != 0 || programs[i].program.mdi->vs_module) {
            printf("  program %u: modules were made before a worker ran\n", i);
            failed = 1;
        }
    run_pipeline_worker();

    const u32 pairs_and_runs_of_two[] = { 4, 2, 2, 3, 7 }, runs_of_three_or_more[] = { 4, 3, 7 };
    record_sequence(1, VK_MDI_CAP_DEFAULT, 2, grouped);
    failed |= !expect_image("minimum group 2", plain, grouped) || !expect_counts("minimum group 2", 5, 18);
    if (s_batch.ucur != block_cursor_after(pairs_and_runs_of_two, 5)) { printf("  blocks took %llu bytes of arena, not their draws' share\n", (unsigned long long)s_batch.ucur); failed = 1; }
    record_sequence(1, VK_MDI_CAP_DEFAULT, 3, grouped);
    failed |= !expect_image("minimum group 3", plain, grouped) || !expect_counts("minimum group 3", 3, 14);
    if (s_batch.ucur != block_cursor_after(runs_of_three_or_more, 3)) { printf("  blocks took %llu bytes of arena, not their draws' share\n", (unsigned long long)s_batch.ucur); failed = 1; }
    record_sequence(1, SMALL_CAPACITY, 2, grouped);
    failed |= !expect_image("capacity 3", plain, grouped);
    if (s_mdi.stats.largest > SMALL_CAPACITY) failed = 1;
    if (variants_built != PROGRAMS) { printf("  %u variants built, expected %d\n", variants_built, PROGRAMS); failed = 1; }

    for (unsigned i = 0; i < PROGRAMS; i++) {
        const vk_mdi_variants *variants = programs[i].program.mdi;
        const int right = variants && variants->modules == 1 && variants->fs_mode == programs[i].expected_mode;
        printf("  program %u fragment mode %d (expected %d): %s\n", i, variants ? (int)variants->fs_mode : -1, (int)programs[i].expected_mode, right ? "ok" : "WRONG");
        if (!right) failed = 1;
    }
    failed |= check_interface_limit();
    failed |= check_job_queue();
    failed |= check_spirv_lookups();
    failed |= check_shadow_pass_sequences();
    failed |= check_group_capacities();
    for (unsigned i = 0; i < PROGRAMS; i++) {
        vk_mdi_release(programs[i].program.mdi);
        vk_shadow_release(programs[i].program.shadow);
        vkDestroyPipeline(rig.device, programs[i].pipe, NULL);
        vk_mdi_release(constant_row_programs[i].program.mdi);
        vk_shadow_release(constant_row_programs[i].program.shadow);
        vkDestroyPipeline(rig.device, constant_row_programs[i].pipe, NULL);
    }
    free(plain); free(grouped);
    vk_mdi_shutdown();
    vkDeviceWaitIdle(rig.device);
    vkDestroyDevice(rig.device, NULL);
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
        const int before = failed;
        failed |= run_device(physical);
        if (failed == before) tested++;
    }
    printf(failed ? "MDI_REPLAY_FAIL\n" : tested ? "MDI_REPLAY_OK (%u devices)\n" : "MDI_REPLAY_NO_DEVICE\n", tested);
    return failed ? 1 : tested ? 0 : 3;
}
