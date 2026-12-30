/* The production multi-draw grouping (vk_mdi_groups.inc, with the shadow instancer's flush hooks it shares) driven the way
 * the backend's draw body drives it, against a recorder that decodes every command it is given. A draw sequence with
 * breaks of every kind must come out of the recorder as the same draws in the same order, each with the pipeline, set,
 * vertex and index bindings, constant windows and index count it went in with. Usage: test_mdi_model [seeds] */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
#include "../vk_shadow_spirv.h"

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
enum { VK_ENG_TOPOLOGIES = 5, VK_ENG_MAX_OBJ = 4, RSX_CONSTANT_ROWS = 512 };
typedef struct { VkBuffer buf; VkDeviceSize size; void *ptr; int coherent; } vk_buffer;
typedef struct { VkShaderModule vs; VkPipeline original; } vk_ev_in;
typedef struct vk_eng_pipe {
    struct vk_shadow_variants *shadow;
    struct vk_mdi_variants *mdi;
    u32 mdi_retry_epoch;
    u8 mdi_hint;
    VkPipeline variant[VK_ENG_TOPOLOGIES][4];
    u32 key_ok, key[2];
} vk_eng_pipe;
typedef struct { const u32 *w; size_t n; } vk_sc_mem_ent;

static struct { VkDevice device; VkCommandBuffer cmd; } s_vk;
static struct { VkPipelineLayout pipe_layout; } s_g;
static struct { int rp_open; vk_buffer uarena; VkDeviceSize ualign, ucur; u8 *shadow; } s_batch;
static struct { int verify; } s_fdb;
static struct { int on; } s_fdc;
static struct { int phase; } s_rtd;
static struct { unsigned depth; } s_eng_bound;
static struct { int route_shadow; } s_eobj[VK_ENG_MAX_OBJ];
static struct { u32 vs_bytes, ps_bytes; int vs_ranged; const u8 *vs_rows; u32 vs_first, vs_count, vs_tail_off, vs_tail_bytes; u8 vs_tail[64]; } s_e2;
static struct { u32 descriptor_offsets[2]; } s_ecs;
static u32 s_dset_gen, s_gp_ops[8];
static _Thread_local u32 vk_shadow_pending_count;
static int s_bt_on;
static _Thread_local int t_tq_worker;
enum { MAX_THREAD_LOCAL_GROUP_BYTES = 512 };
static int model_mdi_on = 1;
static u64 model_signature;

#define pvkDestroyPipeline(...) ((void)0)
#define pvkDestroyShaderModule(...) ((void)0)
#define pvkCreateShaderModule(...) VK_ERROR_INITIALIZATION_FAILED
#define pvkCmdBindPipeline model_bind_pipeline
#define pvkCmdBindDescriptorSets model_bind_sets
#define pvkCmdDrawIndexed model_draw_indexed
#define pvkCmdDrawIndexedIndirect model_draw_indirect
static void model_bind_pipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline);
static void model_bind_sets(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, u32, u32, const VkDescriptorSet *, u32, const u32 *);
static void model_draw_indexed(VkCommandBuffer, u32, u32, u32, int32_t, u32);
static void model_draw_indirect(VkCommandBuffer, VkBuffer, VkDeviceSize, u32, u32);

enum { INSTANCER_BIAS = 0x180000 };
static int model_instancer_builds;
static const vk_sc_mem_ent *vk_sc_mem_get(u32 key) { (void)key; return NULL; }
static void vk_ev_from(vk_eng_pipe *p, u32 t, u32 k, int neg, vk_ev_in *in)
{
    (void)neg;
    in->vs = VK_NULL_HANDLE;
    in->original = p->variant[t][k];
}
static VkResult vk_eng_variant_build(vk_ev_in *in, VkPipeline *p, int bg)
{
    (void)bg;
    if (!model_instancer_builds) return VK_ERROR_INITIALIZATION_FAILED;
    *p = (VkPipeline)((uintptr_t)in->original + INSTANCER_BIAS);
    return VK_SUCCESS;
}
static inline int vk_mdi_on(void) { return model_mdi_on; }
static u64 vk_mdi_set_signature(void) { return model_signature; }
/* PS3_VK_CONST_GPU is off in this harness: the instancer reads its rows from the arena, and no draw has a GPU vertex window. */
enum { NO_GPU_VERTEX_WINDOW = 0 };
static int vk_cg_active(void) { return 0; }
static VkDescriptorSet vk_cg_batch_set(int vs_gpu) { (void)vs_gpu; return VK_NULL_HANDLE; }

#include "../vk_shadow_instances.inc"
#include "../vk_mdi_groups.inc"

_Thread_local rsx_fifo_draw_scope *rsx_current_draw_scope;
static rsx_fifo_draw_scope draw_scope;

enum { MODEL_ARENA_BYTES = 1 << 20, WINDOW_ALIGNMENT = 256, VS_WINDOW_BYTES = 514 * 16, SMALL_VS_WINDOW_BYTES = 4096,
       PS_WINDOW_BYTES = 144, PROGRAM_COUNT = 6, TWIN_OF_FIRST_PROGRAM = 5, SET_COUNT = 3, BUFFER_COUNT = 2, MAX_ITEMS = 1 << 16,
       ARENA_SET_BIAS = 0x40000, VARIANT_BIAS = 0x100000, FINGERPRINT_SALT = 0xA5000000u, LAYOUT_PLAIN = 0x10, LAYOUT_MULTI = 0x20,
       SHADOW_MODULE_HANDLE = 0x7000, INSTANCER_ROW_COUNT = 2, INSTANCER_TAIL_ROW = 513, REUSED_WINDOW_COUNT = 16 };

typedef enum { ITEM_DRAW, ITEM_BREAK } item_kind;
typedef struct {
    item_kind kind;
    u32 id;
    VkPipeline pipe;
    VkDescriptorSet set;
    u32 vs, ps;
    VkBuffer vb;
    VkDeviceSize vo;
    VkBuffer ib;
    VkDeviceSize io;
    u32 indices;
} item;

typedef struct {
    vk_eng_pipe program;
    VkPipeline pipe;
    u32 stride, fs_mode, vs_bytes, ps_bytes;
    enum vk_mdi_reason variant_failure;
    unsigned pending_polls;
} model_program;

static model_program programs[PROGRAM_COUNT];
static item *expected_items, *recorded_items;
static unsigned expected_count, recorded_count, recorded_plain_draws, recorded_multi_draws, recorded_multi_commands;
static unsigned recorded_instanced_draws, recorded_instanced_commands, draws_offered_to_the_multi_draw_path;
static int fail_arena_sets;

static struct {
    VkPipeline pipeline;
    VkDescriptorSet set0, set1;
    VkPipelineLayout set0_layout, set1_layout;
    u32 d0, d1;
    VkBuffer vb, ib;
    VkDeviceSize vb_offset, ib_offset;
} bound;

static struct { int valid; VkPipeline pipe; VkDescriptorSet set; u32 vs, ps; VkBuffer vb, ib; VkDeviceSize vo, io; } believed;

typedef struct { VkDeviceSize offset; u32 bytes; } allocated_window;
static allocated_window allocated_windows[MAX_ITEMS];
static unsigned allocated_window_count;
static VkDeviceSize reusable_vs[64], reusable_ps[64];
static u32 reusable_vs_bytes[64];
static u64 last_window_arena;
static u32 last_vs_bytes, last_ps_bytes;
static unsigned reusable_vs_count, reusable_ps_count;
static u32 next_break_id, next_command_buffer;
static u8 *arena_memory;
static u64 next_arena_handle;

static u64 random_state;
static u32 random_u32(void)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 7;
    random_state ^= random_state << 17;
    return (u32)(random_state >> 11);
}
static int chance(unsigned percent) { return random_u32() % 100u < percent; }

static VkPipeline original_of(VkPipeline pipeline)
{
    for (unsigned i = 0; i < PROGRAM_COUNT; i++) {
        if (programs[i].pipe == pipeline) return pipeline;
        if ((VkPipeline)((uintptr_t)programs[i].pipe + VARIANT_BIAS) == pipeline) return programs[i].pipe;
        if ((VkPipeline)((uintptr_t)programs[i].pipe + INSTANCER_BIAS) == pipeline) return programs[i].pipe;
    }
    return VK_NULL_HANDLE;
}
static int is_variant(VkPipeline pipeline) { return pipeline && original_of(pipeline) != pipeline; }
static int is_instancer_pipeline(VkPipeline pipeline)
{
    for (unsigned i = 0; i < PROGRAM_COUNT; i++)
        if ((VkPipeline)((uintptr_t)programs[i].pipe + INSTANCER_BIAS) == pipeline) return 1;
    return 0;
}
static model_program *program_of(VkPipeline pipeline)
{
    for (unsigned i = 0; i < PROGRAM_COUNT; i++)
        if (programs[i].pipe == original_of(pipeline)) return &programs[i];
    assert(!"unknown pipeline");
    return NULL;
}

static u32 fingerprint(VkDeviceSize window_offset) { return FINGERPRINT_SALT ^ (u32)window_offset; }
static void write_window_fingerprints(VkDeviceSize offset, u32 bytes)
{
    const u32 head = fingerprint(offset), tail = fingerprint(offset + bytes - VK_MDI_ROW_BYTES);
    memcpy(arena_memory + offset, &head, sizeof head);
    memcpy(arena_memory + offset + bytes - VK_MDI_ROW_BYTES, &tail, sizeof tail);
}
static void assert_window_intact(VkDeviceSize offset, u32 bytes)
{
    u32 head, tail;
    memcpy(&head, arena_memory + offset, sizeof head);
    memcpy(&tail, arena_memory + offset + bytes - VK_MDI_ROW_BYTES, sizeof tail);
    assert(head == fingerprint(offset));
    assert(tail == fingerprint(offset + bytes - VK_MDI_ROW_BYTES));
}

static void push_item(item *list, unsigned *count, item value)
{
    assert(*count < MAX_ITEMS);
    list[(*count)++] = value;
}

static unsigned graphics_pipeline_binds;
static void model_bind_pipeline(VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipeline pipeline)
{
    assert(cmd == s_vk.cmd);
    if (point != VK_PIPELINE_BIND_POINT_GRAPHICS) return;
    bound.pipeline = pipeline;
    ++graphics_pipeline_binds;
}
static void model_bind_sets(VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipelineLayout layout, u32 first, u32 count,
                            const VkDescriptorSet *sets, u32 dynamic_count, const u32 *dynamic)
{
    assert(cmd == s_vk.cmd && point == VK_PIPELINE_BIND_POINT_GRAPHICS && count == 1);
    if (first == 0) {
        assert(layout == s_g.pipe_layout && dynamic_count == 2);
        bound.set0 = sets[0]; bound.set0_layout = layout; bound.d0 = dynamic[0]; bound.d1 = dynamic[1];
    } else {
        assert(first == MDI_SET_FIRST_SET && layout == vk_mdi_pipeline_layout() && dynamic_count == 0);
        bound.set1 = sets[0]; bound.set1_layout = layout;
    }
}
/* The shadow instancer's draw: its instances are told apart by the window fingerprints the packed rows carry (rows 0 and 513). */
static void record_instanced_draw(u32 index_count, u32 instances, u32 first_index, int32_t vertex_offset)
{
    assert(!first_index && !vertex_offset && is_instancer_pipeline(bound.pipeline));
    const model_program *program = program_of(bound.pipeline);
    const u32 packed_offset = bound.d0, pixel_window = bound.d1;
    const size_t instance_bytes = (size_t)INSTANCER_ROW_COUNT * VK_MDI_ROW_BYTES;
    for (u32 i = 0; i < instances; i++) {
        const u8 *rows = arena_memory + packed_offset + (size_t)i * instance_bytes;
        u32 head, tail;
        memcpy(&head, rows, sizeof head);
        memcpy(&tail, rows + VK_MDI_ROW_BYTES, sizeof tail);
        const u32 window = head ^ FINGERPRINT_SALT;
        assert(tail == fingerprint(window + program->vs_bytes - VK_MDI_ROW_BYTES));
        push_item(recorded_items, &recorded_count,
                  (item){ ITEM_DRAW, 0, original_of(bound.pipeline), bound.set0, window, pixel_window, bound.vb, bound.vb_offset,
                          bound.ib, bound.ib_offset, index_count });
    }
    ++recorded_instanced_draws;
    recorded_instanced_commands += instances;
}
static void model_draw_indexed(VkCommandBuffer cmd, u32 index_count, u32 instances, u32 first_index, int32_t vertex_offset, u32 first_instance)
{
    assert(cmd == s_vk.cmd && instances >= 1 && !first_instance);
    if (instances > 1) {
        record_instanced_draw(index_count, instances, first_index, vertex_offset);
        return;
    }
    assert(!is_variant(bound.pipeline));
    assert(vertex_offset >= 0);
    const u32 stride = vertex_offset ? program_of(bound.pipeline)->stride : 0;
    push_item(recorded_items, &recorded_count, (item){ ITEM_DRAW, 0, bound.pipeline, bound.set0, bound.d0, bound.d1,
                                                        bound.vb, bound.vb_offset + (VkDeviceSize)vertex_offset * stride,
                                                        bound.ib, bound.ib_offset + (VkDeviceSize)first_index * sizeof(u32), index_count });
    ++recorded_plain_draws;
}
static void model_draw_indirect(VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset, u32 count, u32 stride)
{
    assert(cmd == s_vk.cmd && buffer == s_batch.uarena.buf && stride == VK_MDI_COMMAND_BYTES);
    assert(count >= 2 && count <= mdi_group.capacity && count >= s_mdi.min_group);
    assert(is_variant(bound.pipeline));
    assert(bound.set1 == (VkDescriptorSet)((uintptr_t)buffer + ARENA_SET_BIAS) && bound.set1_layout == vk_mdi_pipeline_layout());
    const model_program *program = program_of(bound.pipeline);
    const VkDeviceSize block = offset - (VkDeviceSize)count * VK_MDI_TABLE_ENTRY_BYTES;
    assert(block % VK_MDI_BLOCK_ALIGNMENT == 0 && block + vk_mdi_block_bytes(count) <= s_batch.uarena.size);
    assert(s_batch.ucur == block + vk_mdi_block_bytes(count));
    for (u32 i = 0; i < count; i++) {
        u32 command[5], entry[2];
        memcpy(command, arena_memory + offset + (VkDeviceSize)i * VK_MDI_COMMAND_BYTES, sizeof command);
        assert(command[1] == 1);
        assert(command[4] == vk_mdi_first_slot(block) + i);
        memcpy(entry, arena_memory + (VkDeviceSize)command[4] * VK_MDI_TABLE_ENTRY_BYTES, sizeof entry);
        const u32 vs = entry[0] * VK_MDI_ROW_BYTES;
        const u32 ps = program->fs_mode == VK_MDI_FS_FIXED_WINDOW ? bound.d1 : entry[1] * VK_MDI_ROW_BYTES;
        assert_window_intact(vs, program->vs_bytes);
        if (program->ps_bytes) assert_window_intact(ps, program->ps_bytes);
        push_item(recorded_items, &recorded_count,
                  (item){ ITEM_DRAW, 0, original_of(bound.pipeline), bound.set0, vs, ps, bound.vb,
                          bound.vb_offset + (VkDeviceSize)((int64_t)(int32_t)command[3] * program->stride), bound.ib,
                          bound.ib_offset + (VkDeviceSize)command[2] * sizeof(u32), command[0] });
    }
    ++recorded_multi_draws;
    recorded_multi_commands += count;
}

static int vk_mdi_resources_ready(void) { return 1; }
static VkPipelineLayout vk_mdi_pipeline_layout(void) { return (VkPipelineLayout)(uintptr_t)LAYOUT_MULTI; }
static enum vk_mdi_reason vk_mdi_arena_set(VkBuffer arena, VkDeviceSize size, VkDescriptorSet *set)
{
    (void)size;
    if (fail_arena_sets) return VK_MDI_R_ARENA_SETS;
    *set = (VkDescriptorSet)((uintptr_t)arena + ARENA_SET_BIAS);
    return VK_MDI_OK;
}
static enum vk_mdi_reason vk_mdi_variant_poll(vk_eng_pipe *program, u32 topology, VkPipeline original, VkPipeline *variant, u32 *fs_mode)
{
    (void)topology;
    model_program *model = (model_program *)program;
    assert(original == model->pipe);
    if (model->variant_failure) return model->variant_failure;
    if (model->pending_polls) { --model->pending_polls; return VK_MDI_R_VARIANT_PENDING; }
    *variant = (VkPipeline)((uintptr_t)original + VARIANT_BIAS);
    *fs_mode = model->fs_mode;
    return VK_MDI_OK;
}

static void new_arena(void)
{
    allocated_window_count = 0;
    free(arena_memory);
    arena_memory = calloc(1, MODEL_ARENA_BYTES);
    assert(arena_memory);
    s_batch.uarena = (vk_buffer){ (VkBuffer)(uintptr_t)(0x1000 + 0x10 * ++next_arena_handle), MODEL_ARENA_BYTES, arena_memory, 1 };
    s_batch.ucur = 0;
    reusable_vs_count = reusable_ps_count = 0;
}

static void model_order(void)
{
    if (vk_shadow_pending_count) vk_shadow_flush();
}
static void invalidate_belief(void) { believed.valid = 0; }

static void record_break(int invalidates)
{
    model_order();
    push_item(expected_items, &expected_count, (item){ .kind = ITEM_BREAK, .id = ++next_break_id });
    push_item(recorded_items, &recorded_count, (item){ .kind = ITEM_BREAK, .id = next_break_id });
    if (invalidates) invalidate_belief();
}

static void grow_arena(void)
{
    record_break(1);
    new_arena();
    s_vk.cmd = (VkCommandBuffer)(uintptr_t)(0x9000 + 0x10 * ++next_command_buffer);
    ++s_dset_gen;
    memset(&bound, 0, sizeof bound);
}

static void begin_scenario_with_minimum(u32 capacity, u32 minimum_group, unsigned initial_hint)
{
    s_mdi.cap = capacity;
    s_mdi.min_group = minimum_group;
    s_mdi.diag = 0;
    s_mdi.takes_shadow_draws = 0;
    s_mdi.max_draw_count = 0;
    s_mdi.epoch = 1;
    model_signature = 0;
    memset(&s_mdi.stats, 0, sizeof s_mdi.stats);
    free(mdi_group.draws);
    memset(&mdi_group, 0, sizeof mdi_group);
    for (unsigned i = 0; i < PROGRAM_COUNT; i++) {
        programs[i].program.mdi_hint = (u8)initial_hint;
        programs[i].program.mdi_retry_epoch = 0;
        programs[i].pending_polls = 0;
    }
    memset(&bound, 0, sizeof bound);
    memset(&believed, 0, sizeof believed);
    expected_count = recorded_count = recorded_plain_draws = recorded_multi_draws = recorded_multi_commands = 0;
    recorded_instanced_draws = recorded_instanced_commands = draws_offered_to_the_multi_draw_path = 0;
    model_instancer_builds = 0;
    shadow_group.enabled = 0;
    next_break_id = 0;
    vk_shadow_pending_count = 0;
    vk_mdi_flush_hook = NULL;
    vk_mdi_flush_cause = VK_MDI_CAUSE_COMMAND;
    fail_arena_sets = 0;
    graphics_pipeline_binds = 0;
    s_gp_ops[7] = 0;
    s_batch.rp_open = 1;
    s_batch.ualign = WINDOW_ALIGNMENT;
    s_eng_bound.depth = 1;
    s_eobj[1].route_shadow = 0;
    draw_scope.finish = NULL;
    rsx_current_draw_scope = &draw_scope;
    new_arena();
    s_vk.cmd = (VkCommandBuffer)(uintptr_t)(0x9000 + 0x10 * ++next_command_buffer);
    s_g.pipe_layout = (VkPipelineLayout)(uintptr_t)LAYOUT_PLAIN;
    ++s_dset_gen;
}
/* A scenario that wants every eligible draw deferred (the speculation the hint allows) and groups of two to be worth recording. */
static void begin_scenario(u32 capacity) { begin_scenario_with_minimum(capacity, 2, VK_MDI_HINT_MAX); }

static void end_drain_and_compare(const char *scenario)
{
    if (draw_scope.finish) draw_scope.finish();
    draw_scope.finish = NULL;
    assert(!vk_shadow_pending_count && !vk_mdi_flush_hook);
    if (expected_count != recorded_count) {
        fprintf(stderr, "%s: expected %u items, recorded %u\n", scenario, expected_count, recorded_count);
        abort();
    }
    for (unsigned i = 0; i < expected_count; i++) {
        const item *want = &expected_items[i], *got = &recorded_items[i];
        const int same = want->kind == got->kind && (want->kind == ITEM_BREAK ? want->id == got->id :
            want->pipe == got->pipe && want->set == got->set && want->vs == got->vs && want->ps == got->ps &&
            want->vb == got->vb && want->vo == got->vo && want->ib == got->ib && want->io == got->io && want->indices == got->indices);
        if (!same) {
            fprintf(stderr, "%s: item %u differs: want kind %d pipe %p set %p vs %u ps %u vb %p vo %llu ib %p io %llu n %u\n"
                    "   got kind %d pipe %p set %p vs %u ps %u vb %p vo %llu ib %p io %llu n %u\n", scenario, i,
                    want->kind, (void *)want->pipe, (void *)want->set, want->vs, want->ps, (void *)want->vb,
                    (unsigned long long)want->vo, (void *)want->ib, (unsigned long long)want->io, want->indices,
                    got->kind, (void *)got->pipe, (void *)got->set, got->vs, got->ps, (void *)got->vb,
                    (unsigned long long)got->vo, (void *)got->ib, (unsigned long long)got->io, got->indices);
            abort();
        }
    }
    for (unsigned w = 0; w < allocated_window_count; w++) assert_window_intact(allocated_windows[w].offset, allocated_windows[w].bytes);
    assert(s_batch.ucur <= s_batch.uarena.size);
    u64 flushed = 0;
    for (unsigned c = 0; c < VK_MDI_CAUSE_COUNT; c++) flushed += s_mdi.stats.flushes[c];
    assert(s_mdi.stats.groups == recorded_multi_draws && flushed == recorded_multi_draws);
    assert(s_mdi.stats.draws_in_groups == recorded_multi_commands);
    assert(s_mdi.stats.vulkan_draws >= recorded_multi_draws && s_mdi.stats.vulkan_draws <= recorded_plain_draws + recorded_multi_draws);
    assert(s_gp_ops[7] == recorded_plain_draws + recorded_multi_draws + recorded_instanced_draws);
    assert(s_mdi.stats.largest <= mdi_group.capacity);
    const u64 joined_the_instancer_group = recorded_instanced_commands - recorded_instanced_draws;
    assert(s_mdi.stats.considered + s_mdi.stats.joined + joined_the_instancer_group == draws_offered_to_the_multi_draw_path);
    assert(s_mdi.stats.not_eligible + s_mdi.stats.not_deferrable + s_mdi.stats.shadow_owned <= s_mdi.stats.considered);
    assert(s_mdi.stats.shadow_draws_in_groups <= s_mdi.stats.draws_in_groups);
}

typedef struct {
    unsigned program;
    VkDescriptorSet set;
    VkBuffer vb, ib;
    VkDeviceSize vo, io;
    u32 indices, vs, ps, stride;
    int eligible;
    u64 signature;
} draw_request;

static VkBuffer buffer_handle(unsigned n) { return (VkBuffer)(uintptr_t)(0x5000 + 0x10 * n); }
static VkDescriptorSet set_handle(unsigned n) { return (VkDescriptorSet)(uintptr_t)(0x6000 + 0x10 * n); }

static void assert_beliefs_match_recorder(void)
{
    if (!believed.valid) return;
    assert(original_of(bound.pipeline) == believed.pipe && bound.set0 == believed.set);
    assert(bound.d0 == s_ecs.descriptor_offsets[0] && bound.d1 == s_ecs.descriptor_offsets[1]);
    assert(bound.vb == believed.vb && bound.vb_offset == believed.vo && bound.ib == believed.ib && bound.ib_offset == believed.io);
}

static void bind_pipeline_like_backend(VkPipeline pipeline)
{
    if (vk_shadow_pending_count) vk_shadow_before_pipeline_bind(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS);
    (pvkCmdBindPipeline)(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
}
static void bind_descriptors_like_backend(VkDescriptorSet set, u32 vs, u32 ps)
{
    if (vk_shadow_pending_count) vk_shadow_before_descriptor_bind(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_g.pipe_layout, 0, 1, 2);
    const u32 dynamic[2] = { vs, ps };
    (pvkCmdBindDescriptorSets)(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_g.pipe_layout, 0, 1, &set, 2, dynamic);
    s_ecs.descriptor_offsets[0] = vs;
    s_ecs.descriptor_offsets[1] = ps;
}

/* The draw body of rsx_vulkan_backend.c: state binds, then the join, then the binds a joined draw skips, then the draw. */
static void issue_draw(const draw_request *draw)
{
    model_program *program = &programs[draw->program];
    s_e2.vs_bytes = program->vs_bytes;
    s_e2.ps_bytes = program->ps_bytes;
    model_signature = draw->signature;
    draws_offered_to_the_multi_draw_path += model_mdi_on;
    const int known = believed.valid;
    if (!known || believed.pipe != program->pipe) bind_pipeline_like_backend(program->pipe);
    if (known && draw->eligible &&
        (vk_shadow_join(&program->program, program->pipe, draw->set, draw->vb, draw->vo, draw->ib, draw->io, draw->indices,
                        draw->vs, draw->ps) ||
         (model_mdi_on && vk_mdi_join(&program->program, program->pipe, draw->set, draw->vb, draw->vo, draw->ib, draw->io,
                                      draw->indices, draw->stride, draw->vs, draw->ps)))) {
        push_item(expected_items, &expected_count,
                  (item){ ITEM_DRAW, 0, program->pipe, draw->set, draw->vs, draw->ps, draw->vb, draw->vo, draw->ib, draw->io, draw->indices });
        assert_beliefs_match_recorder();
        return;
    }
    vk_mdi_settle_group_before_binds();
    if (!known || believed.set != draw->set || s_ecs.descriptor_offsets[0] != draw->vs || s_ecs.descriptor_offsets[1] != draw->ps)
        bind_descriptors_like_backend(draw->set, draw->vs, draw->ps);
    if (!known || believed.vb != draw->vb || believed.vo != draw->vo) {
        model_order();
        bound.vb = draw->vb; bound.vb_offset = draw->vo;
    }
    if (!known || believed.ib != draw->ib || believed.io != draw->io) {
        model_order();
        bound.ib = draw->ib; bound.ib_offset = draw->io;
    }
    believed = (typeof(believed)){ 1, program->pipe, draw->set, draw->vs, draw->ps, draw->vb, draw->ib, draw->vo, draw->io };
    if (!vk_mdi_draw(draw->eligible && model_mdi_on, &program->program, 0, program->pipe, draw->set, draw->vb, draw->vo,
                     draw->ib, draw->io, draw->indices, draw->stride, draw->vs, draw->ps))
        vk_shadow_draw(draw->eligible, &program->program, 0, program->pipe, draw->set, draw->vb, draw->vo, draw->ib,
                       draw->io, draw->indices, draw->vs, draw->ps, NO_GPU_VERTEX_WINDOW);
    push_item(expected_items, &expected_count,
              (item){ ITEM_DRAW, 0, program->pipe, draw->set, draw->vs, draw->ps, draw->vb, draw->vo, draw->ib, draw->io, draw->indices });
    assert_beliefs_match_recorder();
}

static VkDeviceSize window_cursor_after_alignment(void)
{
    return (s_batch.ucur + s_batch.ualign - 1) / s_batch.ualign * s_batch.ualign;
}
static VkDeviceSize allocate_window(u32 bytes)
{
    const VkDeviceSize at = window_cursor_after_alignment();
    assert(at + bytes <= s_batch.uarena.size);
    s_batch.ucur = at + bytes;
    write_window_fingerprints(at, bytes);
    assert(allocated_window_count < MAX_ITEMS);
    allocated_windows[allocated_window_count++] = (allocated_window){ at, bytes };
    return at;
}
static void make_room_for_windows(const model_program *program)
{
    const VkDeviceSize needed = (VkDeviceSize)program->vs_bytes + program->ps_bytes + 2 * WINDOW_ALIGNMENT;
    if (window_cursor_after_alignment() + needed > s_batch.uarena.size) grow_arena();
}

/* Fresh windows for a draw of this program: what the backend's uniform arena hands out in order. */
static void allocate_fresh_windows(draw_request *draw)
{
    const model_program *program = &programs[draw->program];
    make_room_for_windows(program);
    draw->vs = (u32)allocate_window(program->vs_bytes);
    draw->ps = program->ps_bytes ? (u32)allocate_window(program->ps_bytes) : WINDOW_ALIGNMENT;
}

static draw_request scenario_draw(unsigned program, unsigned set, unsigned vb, u32 vertex_index, unsigned ib, u32 index_index)
{
    draw_request draw = { .program = program, .set = set_handle(set), .vb = buffer_handle(vb), .ib = buffer_handle(2 + ib),
                          .vo = 4096 + (VkDeviceSize)vertex_index * programs[program].stride,
                          .io = 1024 + (VkDeviceSize)index_index * sizeof(u32), .indices = 30 + vertex_index,
                          .stride = programs[program].stride, .eligible = 1 };
    allocate_fresh_windows(&draw);
    return draw;
}
static void scenario_run(unsigned program, unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        draw_request draw = scenario_draw(program, 0, 0, i * 3, 0, i * 6);
        issue_draw(&draw);
    }
}

/* Draws that differ only in geometry position, over windows the caller already owns (a run longer than the model's arena has room for). */
static draw_request scenario_draw_over_windows(const draw_request *windows, u32 position)
{
    draw_request draw = *windows;
    draw.vo = 4096 + (VkDeviceSize)position * 3 * draw.stride;
    draw.io = 1024 + (VkDeviceSize)position * 6 * sizeof(u32);
    draw.indices = 30 + position * 3;
    return draw;
}
static void scenario_run_over_reused_windows(unsigned program, unsigned count)
{
    draw_request windows[REUSED_WINDOW_COUNT];
    for (unsigned i = 0; i < REUSED_WINDOW_COUNT; i++) windows[i] = scenario_draw(program, 0, 0, 0, 0, 0);
    for (unsigned i = 0; i < count; i++) {
        draw_request draw = scenario_draw_over_windows(&windows[i % REUSED_WINDOW_COUNT], i);
        issue_draw(&draw);
    }
}
/* The same mesh again with other constants and the one pixel window: what the shadow instancer joins. */
static void scenario_instanceable_run(unsigned program, unsigned count)
{
    draw_request first = scenario_draw(program, 0, 0, 4, 0, 8);
    issue_draw(&first);
    for (unsigned i = 1; i < count; i++) {
        draw_request repeat = scenario_draw(program, 0, 0, 4, 0, 8);
        repeat.ps = first.ps;
        issue_draw(&repeat);
    }
}

static void enter_the_shadow_pass(int multi_draw_takes_shadow_draws)
{
    s_eobj[1].route_shadow = 1;
    shadow_group.enabled = 1;
    s_mdi.takes_shadow_draws = multi_draw_takes_shadow_draws;
}
/* The instancer's shadow module "builds" for this program, with the rows 0 and 513 of its window packed per instance. */
static void let_the_instancer_build_for_program(unsigned program)
{
    vk_shadow_variants *variants = calloc(1, sizeof *variants);
    assert(variants);
    variants->module = (VkShaderModule)(uintptr_t)SHADOW_MODULE_HANDLE;
    variants->layout.count = INSTANCER_ROW_COUNT;
    variants->layout.source[0] = 0;
    variants->layout.source[1] = INSTANCER_TAIL_ROW;
    programs[program].program.shadow = variants;
    programs[program].program.variant[0][0] = programs[program].pipe;
    model_instancer_builds = 1;
}
static void release_the_instancer_of_program(unsigned program)
{
    vk_shadow_release(programs[program].program.shadow);
    programs[program].program.shadow = NULL;
    programs[program].program.variant[0][0] = VK_NULL_HANDLE;
}

static void setup_programs(void)
{
    static const struct { u32 stride, fs_mode, vs_bytes, ps_bytes; enum vk_mdi_reason failure; } shapes[PROGRAM_COUNT] = {
        { 16, VK_MDI_FS_INDEXED, VS_WINDOW_BYTES, PS_WINDOW_BYTES, VK_MDI_OK },
        { 32, VK_MDI_FS_FIXED_WINDOW, VS_WINDOW_BYTES, PS_WINDOW_BYTES, VK_MDI_OK },
        { 24, VK_MDI_FS_NONE, SMALL_VS_WINDOW_BYTES, 0, VK_MDI_OK },
        { 16, VK_MDI_FS_INDEXED, VS_WINDOW_BYTES, PS_WINDOW_BYTES, VK_MDI_R_VARIANT_FAILED },
        { 12, VK_MDI_FS_INDEXED, VS_WINDOW_BYTES, PS_WINDOW_BYTES, VK_MDI_OK },
        { 16, VK_MDI_FS_INDEXED, VS_WINDOW_BYTES, PS_WINDOW_BYTES, VK_MDI_OK },
    };
    for (unsigned i = 0; i < PROGRAM_COUNT; i++) {
        memset(&programs[i], 0, sizeof programs[i]);
        programs[i].pipe = (VkPipeline)(uintptr_t)(0x2000 + 0x10 * i);
        programs[i].stride = shapes[i].stride; programs[i].fs_mode = shapes[i].fs_mode;
        programs[i].vs_bytes = shapes[i].vs_bytes; programs[i].ps_bytes = shapes[i].ps_bytes;
        programs[i].variant_failure = shapes[i].failure;
    }
    static vk_mdi_variants failed_modules;
    failed_modules.modules = -1;
    failed_modules.failure_reason = VK_MDI_R_SPIRV_ACCESS;
    programs[4].program.mdi = &failed_modules;
}

static void expect_groups(const char *scenario, unsigned multi_draws, unsigned plain_draws)
{
    end_drain_and_compare(scenario);
    if (recorded_multi_draws != multi_draws || recorded_plain_draws != plain_draws) {
        fprintf(stderr, "%s: %u multi-draws (want %u), %u plain draws (want %u)\n", scenario, recorded_multi_draws,
                multi_draws, recorded_plain_draws, plain_draws);
        abort();
    }
}

static void scenario_compatible_run_is_one_multi_draw(void)
{
    begin_scenario(64);
    scenario_run(0, 10);
    expect_groups("compatible run", 1, 0);
    assert(recorded_multi_commands == 10 && s_mdi.stats.flushes[VK_MDI_CAUSE_COMMAND] == 1 && s_mdi.stats.largest == 10);
}
static void scenario_capacity_splits_a_run(void)
{
    begin_scenario(4);
    scenario_run(0, 10);
    expect_groups("capacity", 3, 0);
    assert(recorded_multi_commands == 10 && s_mdi.stats.flushes[VK_MDI_CAUSE_CAP] == 2 && s_mdi.stats.largest == 4);
}
static void scenario_group_of_one_is_a_plain_draw(void)
{
    begin_scenario(64);
    scenario_run(0, 1);
    expect_groups("group of one", 0, 1);
}

typedef enum { DIFFERS_SET, DIFFERS_VERTEX_BUFFER, DIFFERS_INDEX_BUFFER, DIFFERS_PROGRAM, DIFFERS_PROGRAM_WITH_THE_SAME_SHAPE, DIFFERS_VERTEX_BACKWARDS,
               DIFFERS_VERTEX_MISALIGNED, DIFFERS_INDEX_BACKWARDS, DIFFERS_INDEX_MISALIGNED, DIFFERS_COUNT } difference;
static const char *const difference_names[DIFFERS_COUNT] = { "set", "vertex buffer", "index buffer", "program", "program of the same stride and sets", "vertex offset backwards",
    "vertex offset off the stride", "index offset backwards", "index offset off the index size" };

static void scenario_one_difference_starts_a_new_group(difference what)
{
    begin_scenario(64);
    draw_request first = scenario_draw(0, 0, 0, 4, 0, 8), second = scenario_draw(0, 0, 0, 7, 0, 16),
                 third = scenario_draw(0, 0, 0, 10, 0, 24), fourth = scenario_draw(0, 0, 0, 13, 0, 32);
    if (what == DIFFERS_SET) { third.set = fourth.set = set_handle(1); }
    if (what == DIFFERS_VERTEX_BUFFER) { third.vb = fourth.vb = buffer_handle(1); }
    if (what == DIFFERS_INDEX_BUFFER) { third.ib = fourth.ib = buffer_handle(3); }
    if (what == DIFFERS_PROGRAM) {
        third.program = fourth.program = 2;
        third.stride = fourth.stride = programs[2].stride;
        allocate_fresh_windows(&third);
        allocate_fresh_windows(&fourth);
    }
    if (what == DIFFERS_PROGRAM_WITH_THE_SAME_SHAPE) {
        third.program = fourth.program = TWIN_OF_FIRST_PROGRAM;
        allocate_fresh_windows(&third);
        allocate_fresh_windows(&fourth);
    }
    if (what == DIFFERS_VERTEX_BACKWARDS) { third.vo = first.vo - first.stride; fourth.vo = third.vo + 2 * (VkDeviceSize)first.stride; }
    if (what == DIFFERS_VERTEX_MISALIGNED) { third.vo = first.vo + 5 * (VkDeviceSize)first.stride + 4; fourth.vo = third.vo + first.stride; }
    if (what == DIFFERS_INDEX_BACKWARDS) { third.io = first.io - 4; fourth.io = third.io + 8; }
    if (what == DIFFERS_INDEX_MISALIGNED) { third.io = first.io + 66; fourth.io = third.io + 8; }
    issue_draw(&first); issue_draw(&second); issue_draw(&third); issue_draw(&fourth);
    expect_groups(difference_names[what], 2, 0);
    assert(recorded_multi_commands == 4);
}

static void scenario_fixed_window_needs_the_same_pixel_window(void)
{
    begin_scenario(64);
    draw_request first = scenario_draw(1, 0, 0, 4, 0, 8), second = scenario_draw(1, 0, 0, 7, 0, 16),
                 third = scenario_draw(1, 0, 0, 10, 0, 24), fourth = scenario_draw(1, 0, 0, 13, 0, 32);
    second.ps = first.ps;
    fourth.ps = third.ps;
    issue_draw(&first); issue_draw(&second); issue_draw(&third); issue_draw(&fourth);
    expect_groups("fixed pixel window", 2, 0);
    assert(s_mdi.stats.reasons[VK_MDI_R_PS_DIFFERS] == 1);
}
static void scenario_programs_without_a_variant_stay_plain(void)
{
    begin_scenario(64);
    scenario_run(3, 4);
    expect_groups("variant build failed", 0, 4);
    assert(s_mdi.stats.reasons[VK_MDI_R_VARIANT_FAILED] == 1);
    begin_scenario(64);
    scenario_run(4, 4);
    expect_groups("modules failed", 0, 4);
    assert(s_mdi.stats.reasons[VK_MDI_R_SPIRV_ACCESS] == 4);
    begin_scenario(64);
    fail_arena_sets = 1;
    scenario_run(0, 4);
    expect_groups("no arena set", 0, 4);
    assert(s_mdi.stats.reasons[VK_MDI_R_ARENA_SETS] == 1);
}
static void scenario_unaligned_window_stays_plain(void)
{
    begin_scenario(64);
    draw_request first = scenario_draw(0, 0, 0, 4, 0, 8), second = scenario_draw(0, 0, 0, 7, 0, 16),
                 third = scenario_draw(0, 0, 0, 10, 0, 24), fourth = scenario_draw(0, 0, 0, 13, 0, 32);
    third.vs += 8;
    issue_draw(&first); issue_draw(&second); issue_draw(&third); issue_draw(&fourth);
    expect_groups("unaligned window", 1, 2);
    assert(s_mdi.stats.reasons[VK_MDI_R_UNALIGNED] == 1);
}
static void scenario_window_past_the_arena_stays_plain(void)
{
    begin_scenario(64);
    draw_request first = scenario_draw(0, 0, 0, 4, 0, 8), second = scenario_draw(0, 0, 0, 7, 0, 16);
    second.vs = (u32)(s_batch.uarena.size - 4096);
    issue_draw(&first); issue_draw(&second);
    expect_groups("window past the arena", 0, 2);
    assert(s_mdi.stats.reasons[VK_MDI_R_WINDOW_RANGE] == 1);
}
static void scenario_full_arena_keeps_draws_plain(void)
{
    begin_scenario(64);
    draw_request first = scenario_draw(0, 0, 0, 4, 0, 8), second = scenario_draw(0, 0, 0, 7, 0, 16);
    issue_draw(&first);
    s_batch.ucur = s_batch.uarena.size - WINDOW_ALIGNMENT / 8;
    issue_draw(&second);
    expect_groups("no room for the table", 0, 2);
    assert(s_mdi.stats.reasons[VK_MDI_R_REPLAY_ARENA_SPACE] == 1);
}
static void scenario_ineligible_draw_splits_a_run(void)
{
    begin_scenario(64);
    draw_request run[5];
    for (unsigned i = 0; i < 5; i++) run[i] = scenario_draw(0, 0, 0, i * 3, 0, i * 6);
    run[2].eligible = 0;
    for (unsigned i = 0; i < 5; i++) issue_draw(&run[i]);
    expect_groups("ineligible draw", 2, 1);
}
static void scenario_every_command_flushes_the_group(void)
{
    begin_scenario(64);
    scenario_run(0, 3);
    record_break(0);
    scenario_run(0, 3);
    record_break(1);
    scenario_run(0, 3);
    expect_groups("command breaks", 3, 0);
    assert(recorded_multi_commands == 9 && s_mdi.stats.flushes[VK_MDI_CAUSE_COMMAND] == 3);
}
static void scenario_restore_is_skipped_only_before_a_pipeline_bind(void)
{
    begin_scenario(64);
    scenario_run(0, 3);
    record_break(0);
    assert(graphics_pipeline_binds == 3);
    draw_request next = scenario_draw(2, 0, 0, 4, 0, 8);
    issue_draw(&next);
    assert(graphics_pipeline_binds == 4);
    expect_groups("pipeline restore", 1, 1);
    assert(s_mdi.stats.flushes[VK_MDI_CAUSE_COMMAND] == 1);

    begin_scenario(64);
    scenario_run(0, 3);
    next = scenario_draw(2, 0, 0, 4, 0, 8);
    issue_draw(&next);
    assert(graphics_pipeline_binds == 3);
    expect_groups("pipeline bind replaces the restore", 1, 1);
    assert(s_mdi.stats.flushes[VK_MDI_CAUSE_PIPELINE_BIND] == 1);

    begin_scenario(64);
    scenario_run(0, 3);
    bind_descriptors_like_backend(set_handle(2), 512, 1024);
    assert(graphics_pipeline_binds == 3);
    expect_groups("descriptor bind restores the pipeline", 1, 0);
    assert(s_mdi.stats.flushes[VK_MDI_CAUSE_DESCRIPTOR_BIND] == 1);
}
static void scenario_arena_growth_flushes_first(void)
{
    begin_scenario(64);
    scenario_run(0, 3);
    grow_arena();
    scenario_run(0, 3);
    expect_groups("arena growth", 2, 0);
}
static void scenario_other_pipeline_binds_flush_the_group(void)
{
    begin_scenario(64);
    scenario_run(0, 3);
    vk_shadow_before_pipeline_bind(s_vk.cmd, VK_PIPELINE_BIND_POINT_COMPUTE);
    assert(!vk_shadow_pending_count && bound.pipeline == programs[0].pipe);
    (pvkCmdBindPipeline)(s_vk.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, (VkPipeline)(uintptr_t)0x7777);
    expect_groups("compute pipeline bind", 1, 0);
}
static void scenario_the_shadow_instancer_keeps_its_draws(void)
{
    begin_scenario(64);
    draw_request draw = scenario_draw(0, 0, 0, 4, 0, 8);
    s_eobj[1].route_shadow = 1;
    s_e2.vs_bytes = VK_SHADOW_VS_BYTES;
    shadow_group.enabled = 1;
    assert(!vk_mdi_draw(1, &programs[0].program, 0, programs[0].pipe, draw.set, draw.vb, draw.vo, draw.ib, draw.io,
                        draw.indices, draw.stride, draw.vs, draw.ps));
    assert(!vk_mdi_flush_hook && !vk_shadow_pending_count);
    shadow_group.enabled = -1;
    assert(vk_mdi_draw(1, &programs[0].program, 0, programs[0].pipe, draw.set, draw.vb, draw.vo, draw.ib, draw.io,
                       draw.indices, draw.stride, draw.vs, draw.ps));
    shadow_group.enabled = 0;
    s_eobj[1].route_shadow = 0;
    vk_shadow_flush();
    assert(!vk_shadow_pending_count && s_mdi.stats.vulkan_draws == 1 && recorded_plain_draws == 1);
    draw_scope.finish = NULL;
}
/* The shadow instancer holds the first draw. The repeat of it cannot join (its shadow module does not build) and is no longer the
 * instancer's to take, so the multi-draw group opens on the repeat; the instancer's pending draw must be recorded first. */
static void scenario_a_pending_shadow_group_is_recorded_before_a_multi_draw_group_opens(void)
{
    begin_scenario(64);
    s_eobj[1].route_shadow = 1;
    shadow_group.enabled = 1;
    draw_request first = scenario_draw(0, 0, 0, 0, 0, 0);
    draw_request repeat = first;
    draw_request second = scenario_draw(0, 0, 0, 3, 0, 6);
    issue_draw(&first);
    assert(vk_shadow_pending_count == 1 && !vk_mdi_flush_hook);
    issue_draw(&repeat);
    issue_draw(&second);
    s_eobj[1].route_shadow = 0;
    shadow_group.enabled = 0;
    expect_groups("pending shadow group", 1, 1);
    assert(recorded_multi_commands == 2 && s_mdi.stats.vulkan_draws == 1);
    vk_shadow_release(programs[0].program.shadow);
    programs[0].program.shadow = NULL;
}
/* The pending shadow group is flushed whether or not the draw that follows is one the multi-draw group takes. */
static void scenario_a_pending_shadow_group_is_recorded_before_any_following_draw(void)
{
    for (unsigned follower = 0; follower < 2; follower++) {
        begin_scenario(64);
        s_eobj[1].route_shadow = 1;
        shadow_group.enabled = 1;
        draw_request first = scenario_draw(0, 0, 0, 0, 0, 0);
        draw_request repeat = first;
        if (follower) repeat.eligible = 0;
        issue_draw(&first);
        assert(vk_shadow_pending_count == 1 && !vk_mdi_flush_hook);
        issue_draw(&repeat);
        s_eobj[1].route_shadow = 0;
        shadow_group.enabled = 0;
        expect_groups(follower ? "pending shadow group, ineligible follower" : "pending shadow group, eligible follower", 0, 2);
        vk_shadow_release(programs[0].program.shadow);
        programs[0].program.shadow = NULL;
    }
}
/* PS3RECOMP_VK_BT: a draw the engine's own thread records directly (its ring refused it) must not be held while later draws
 * record on the worker, or the group would reach the command buffer after them. */
static void scenario_nothing_is_held_on_the_engine_thread_while_the_worker_records(void)
{
    s_bt_on = 1;
    t_tq_worker = 0;
    begin_scenario(64);
    scenario_run(0, 4);
    expect_groups("engine thread, recording worker on", 0, 4);
    assert(s_mdi.stats.reasons[VK_MDI_R_NOT_ALLOWED] == 4);
    t_tq_worker = 1;
    begin_scenario(64);
    scenario_run(0, 4);
    expect_groups("the recording worker", 1, 0);
    s_bt_on = 0;
    t_tq_worker = 0;
    begin_scenario(64);
    scenario_run(0, 4);
    expect_groups("engine thread, recording worker off", 1, 0);
}
static void scenario_conditions_that_forbid_grouping(void)
{
    for (unsigned condition = 0; condition < 5; condition++) {
        begin_scenario(64);
        if (condition == 0) s_fdb.verify = 1;
        if (condition == 1) s_fdc.on = 1;
        if (condition == 2) s_rtd.phase = 1;
        if (condition == 3) s_batch.uarena.coherent = 0;
        if (condition == 4) model_mdi_on = 0;
        scenario_run(0, 4);
        expect_groups("grouping forbidden", 0, 4);
        s_fdb.verify = s_fdc.on = s_rtd.phase = 0;
        model_mdi_on = 1;
    }
}

static void scenario_cold_program_defers_only_on_a_repeat(void)
{
    begin_scenario_with_minimum(64, 2, 0);
    scenario_run(0, 5);
    expect_groups("cold program", 1, 1);
    assert(recorded_multi_commands == 4 && programs[0].program.mdi_hint == VK_MDI_HINT_MAX);
}
static void scenario_draws_that_never_repeat_cost_no_deferral(void)
{
    begin_scenario_with_minimum(64, 2, 0);
    for (unsigned i = 0; i < 8; i++) {
        draw_request draw = scenario_draw(0, i % 2, 0, i * 3, 0, i * 6);
        issue_draw(&draw);
        assert(!vk_mdi_flush_hook && !vk_shadow_pending_count);
    }
    expect_groups("no repeats", 0, 8);
    u64 refusals = 0;
    for (unsigned r = 0; r < VK_MDI_R_COUNT; r++) refusals += s_mdi.stats.reasons[r];
    assert(!s_mdi.stats.vulkan_draws && !s_mdi.stats.groups && !refusals && !programs[0].program.mdi_hint);
}
static void scenario_groups_below_the_minimum_are_recorded_plain(void)
{
    begin_scenario_with_minimum(64, 3, VK_MDI_HINT_MAX);
    scenario_run(0, 2);
    expect_groups("below the minimum", 0, 2);
    assert(s_mdi.stats.reasons[VK_MDI_R_REPLAY_BELOW_MIN] == 1 && programs[0].program.mdi_hint == VK_MDI_HINT_MAX - 1);
    assert(programs[0].program.mdi_retry_epoch == s_mdi.epoch && !s_mdi.stats.groups);
    begin_scenario_with_minimum(64, 3, VK_MDI_HINT_MAX);
    scenario_run(0, 3);
    expect_groups("at the minimum", 1, 0);
    assert(recorded_multi_commands == 3);
}
static void scenario_a_block_takes_only_the_draws_in_the_group(void)
{
    begin_scenario(64);
    scenario_run(0, 5);
    const VkDeviceSize before = (s_batch.ucur + WINDOW_ALIGNMENT - 1) / WINDOW_ALIGNMENT * WINDOW_ALIGNMENT;
    expect_groups("block size", 1, 0);
    assert(s_batch.ucur == before + vk_mdi_block_bytes(5) && vk_mdi_block_bytes(5) < vk_mdi_block_bytes(64));
}
static void scenario_a_pending_variant_keeps_draws_plain_for_the_frame(void)
{
    begin_scenario(64);
    programs[0].pending_polls = 1;
    scenario_run(0, 6);
    ++s_mdi.epoch;
    scenario_run(0, 6);
    expect_groups("variant pending", 1, 6);
    assert(s_mdi.stats.reasons[VK_MDI_R_VARIANT_PENDING] == 1 && recorded_multi_commands == 6);
}
static void scenario_an_arena_changed_before_the_flush_is_recorded_plain(void)
{
    begin_scenario(64);
    scenario_run(0, 3);
    u8 *kept = s_batch.uarena.ptr;
    s_batch.uarena.ptr = kept + VK_MDI_BLOCK_ALIGNMENT;
    draw_scope.finish();
    draw_scope.finish = NULL;
    s_batch.uarena.ptr = kept;
    expect_groups("arena pointer changed", 0, 3);
    assert(s_mdi.stats.reasons[VK_MDI_R_REPLAY_ARENA_CHANGED] == 1);
}
static void scenario_a_replayed_group_leaves_the_windows_the_next_draw_relies_on(void)
{
    begin_scenario_with_minimum(64, 3, VK_MDI_HINT_MAX);
    draw_request first = scenario_draw(0, 0, 0, 0, 0, 0), second = scenario_draw(0, 0, 0, 3, 0, 6), third = scenario_draw(0, 0, 0, 6, 0, 12);
    third.vs = first.vs;
    third.ps = first.ps;
    third.vo += 4;
    issue_draw(&first); issue_draw(&second); issue_draw(&third);
    expect_groups("windows after a replayed group", 0, 3);
    assert(s_mdi.stats.reasons[VK_MDI_R_REPLAY_BELOW_MIN] == 1 && s_mdi.stats.reasons[VK_MDI_R_BREAK_STRIDE] == 1);
}
static void scenario_set_handle_refusals_are_told_from_content_changes(void)
{
    begin_scenario(64);
    s_mdi.diag = 1;
    enum { SAME_CONTENT = 7, OTHER_CONTENT = 9 };
    draw_request draws[4];
    for (unsigned i = 0; i < 4; i++) draws[i] = scenario_draw(0, i < 2 ? 0 : i == 2 ? 1 : 2, 0, i * 3, 0, i * 6);
    draws[0].signature = draws[1].signature = draws[2].signature = SAME_CONTENT;
    draws[3].signature = OTHER_CONTENT;
    for (unsigned i = 0; i < 4; i++) issue_draw(&draws[i]);
    expect_groups("set refusals", 1, 2);
    assert(s_mdi.stats.reasons[VK_MDI_R_BREAK_SET] == 2);
    assert(s_mdi.stats.diag_set_refusals == 2 && s_mdi.stats.diag_set_refusals_same_content == 1);
}

/* A program refused for want of SPIR-V is held for a draw again once a few frames have passed, until it has been looked at enough times. */
static void scenario_a_program_without_spirv_is_looked_at_again_after_a_few_frames(void)
{
    static vk_mdi_variants waiting;
    static const struct { const char *label; u32 attempts, frames_later; unsigned multi_draws, plain_draws; } cases[] = {
        { "spirv, too soon to look again", 1, VK_MDI_SPIRV_RETRY_FRAMES - 1, 0, 4 },
        { "spirv, due to look again", 1, VK_MDI_SPIRV_RETRY_FRAMES, 1, 0 },
        { "spirv, looked at often enough", VK_MDI_SPIRV_ATTEMPTS, 1000, 0, 4 },
    };
    for (unsigned c = 0; c < sizeof cases / sizeof *cases; c++) {
        begin_scenario(64);
        waiting = (vk_mdi_variants){ .modules = -1, .failure_reason = VK_MDI_R_NO_SPIRV, .spirv_attempts = cases[c].attempts,
                                     .spirv_epoch = s_mdi.epoch };
        programs[0].program.mdi = &waiting;
        s_mdi.epoch += cases[c].frames_later;
        scenario_run(0, 4);
        expect_groups(cases[c].label, cases[c].multi_draws, cases[c].plain_draws);
        assert(s_mdi.stats.reasons[VK_MDI_R_NO_SPIRV] == (cases[c].multi_draws ? 0u : 4u));
        programs[0].program.mdi = NULL;
    }
}

/* The stats line tells a program refused for want of SPIR-V from the looks made for it afterwards. */
static void scenario_the_stats_line_counts_spirv_refusals_and_looks(void)
{
    begin_scenario(64);
    s_mdi.stats.reasons[VK_MDI_R_NO_SPIRV] = 3;
    s_mdi.stats.reasons[VK_MDI_R_NO_SPIRV_RETRY] = 2;
    FILE *capture = tmpfile();
    assert(capture);
    fflush(stderr);
    const int saved = dup(2);
    dup2(fileno(capture), 2);
    s_mdi.stats.frame = VK_MDI_STATS_FRAMES - 1;
    vk_mdi_frame();
    fflush(stderr);
    dup2(saved, 2);
    close(saved);
    char text[1024] = { 0 };
    rewind(capture);
    assert(fread(text, 1, sizeof text - 1, capture) > 0);
    fclose(capture);
    assert(strstr(text, "ineligible_by_reason=no_spirv=3,no_spirv_retry=2"));
}

enum { WORKER_COUNTS = 400000, STATS_LINE_BYTES = 4096 };
static int worker_finished;
static void *worker_counting_variants(void *unused)
{
    (void)unused;
    for (unsigned i = 0; i < WORKER_COUNTS; i++) vk_mdi_note_variant(i % 4 != 0);
    __atomic_store_n(&worker_finished, 1, __ATOMIC_RELEASE);
    return NULL;
}
/* The stats line resets its counters while a pipeline worker is still adding to the variant ones: no addition may be lost. */
static void scenario_the_stats_reset_loses_no_worker_count(void)
{
    begin_scenario(64);
    memset(&s_mdi.worker_stats, 0, sizeof s_mdi.worker_stats);
    FILE *capture = tmpfile();
    assert(capture);
    fflush(stderr);
    const int saved = dup(2);
    dup2(fileno(capture), 2);
    worker_finished = 0;
    pthread_t worker;
    assert(!pthread_create(&worker, NULL, worker_counting_variants, NULL));
    while (!__atomic_load_n(&worker_finished, __ATOMIC_ACQUIRE)) {
        s_mdi.stats.frame = VK_MDI_STATS_FRAMES - 1;
        vk_mdi_frame();
    }
    pthread_join(worker, NULL);
    s_mdi.stats.frame = VK_MDI_STATS_FRAMES - 1;
    vk_mdi_frame();
    fflush(stderr);
    dup2(saved, 2);
    close(saved);
    unsigned long long builds = 0, failures = 0;
    char line[STATS_LINE_BYTES];
    rewind(capture);
    while (fgets(line, sizeof line, capture)) {
        const char *built = strstr(line, " variant_builds="), *failed = strstr(line, " variant_failures=");
        assert(built && failed);
        builds += strtoull(built + strlen(" variant_builds="), NULL, 10);
        failures += strtoull(failed + strlen(" variant_failures="), NULL, 10);
    }
    fclose(capture);
    assert(builds == WORKER_COUNTS / 4 * 3 && failures == WORKER_COUNTS / 4);
    assert(!s_mdi.worker_stats.variant_builds && !s_mdi.worker_stats.variant_failures);
}

static void scenario_stats_line(void)
{
    begin_scenario(64);
    scenario_run(0, 5);
    expect_groups("stats", 1, 0);
    FILE *capture = tmpfile();
    assert(capture);
    fflush(stderr);
    const int saved = dup(2);
    dup2(fileno(capture), 2);
    s_mdi.stats.frame = VK_MDI_STATS_FRAMES - 1;
    vk_mdi_frame();
    fflush(stderr);
    dup2(saved, 2);
    close(saved);
    char text[1024] = { 0 };
    rewind(capture);
    assert(fread(text, 1, sizeof text - 1, capture) > 0);
    fclose(capture);
    assert(strstr(text, "[mdi] frame=600 groups=1 draws_in_groups=5 vulkan_draws=1 largest=5 flushes_by_reason=command=1,"));
    assert(strstr(text, "variant_builds=0 variant_failures=0 ineligible_by_reason=none"));
    assert(strstr(text, " considered=1 joined=4 not_eligible=0 not_deferrable=0 shadow_owned=0 shadow_draws_in_groups=0 cap=64 shadow=0\n"));
    assert(s_mdi.stats.frame == VK_MDI_STATS_FRAMES && !s_mdi.stats.groups);
}

typedef struct { FILE *file; int saved_descriptor; } stderr_capture;
static stderr_capture capture_stderr_begin(void)
{
    stderr_capture capture = { tmpfile(), 0 };
    assert(capture.file);
    fflush(stderr);
    capture.saved_descriptor = dup(2);
    dup2(fileno(capture.file), 2);
    return capture;
}
static void capture_stderr_end(stderr_capture capture, char *text, size_t text_bytes)
{
    fflush(stderr);
    dup2(capture.saved_descriptor, 2);
    close(capture.saved_descriptor);
    rewind(capture.file);
    text[fread(text, 1, text_bytes - 1, capture.file)] = 0;
    fclose(capture.file);
}
static unsigned count_occurrences(const char *text, const char *needle)
{
    unsigned found = 0;
    for (const char *at = strstr(text, needle); at; at = strstr(at + strlen(needle), needle)) ++found;
    return found;
}
enum { CAPTURED_TEXT_BYTES = 2048 };

static void scenario_the_instancer_keeps_shadow_draws_while_the_switch_is_off(void)
{
    begin_scenario(64);
    enter_the_shadow_pass(0);
    scenario_run(0, 6);
    expect_groups("shadow run, switch off", 0, 6);
    assert(s_mdi.stats.considered == 6 && s_mdi.stats.shadow_owned == 6 && !s_mdi.stats.joined);
    assert(!s_mdi.stats.not_deferrable && !s_mdi.stats.not_eligible && !s_mdi.stats.shadow_draws_in_groups);

    begin_scenario_with_minimum(64, 2, 0);
    enter_the_shadow_pass(0);
    scenario_run(0, 6);
    expect_groups("cold shadow run, switch off", 0, 6);
    assert(s_mdi.stats.not_deferrable == 1 && s_mdi.stats.shadow_owned == 5);
}
static void scenario_shadow_draws_form_a_group_when_the_switch_is_on(void)
{
    begin_scenario(64);
    enter_the_shadow_pass(1);
    scenario_run(0, 10);
    expect_groups("shadow run, switch on", 1, 0);
    assert(recorded_multi_commands == 10 && s_mdi.stats.shadow_draws_in_groups == 10 && !s_mdi.stats.shadow_owned);
    assert(s_mdi.stats.considered == 1 && s_mdi.stats.joined == 9);

    begin_scenario(64);
    scenario_run(0, 10);
    expect_groups("run outside the shadow pass", 1, 0);
    assert(recorded_multi_commands == 10 && !s_mdi.stats.shadow_draws_in_groups);
}
/* The same shadow-pass draws, in the same order, through the instancer alone and through the multi-draw group with the instancer behind it. */
static void issue_the_mixed_shadow_sequence(void)
{
    scenario_instanceable_run(0, 5);
    scenario_run(0, 6);
    record_break(0);
    scenario_instanceable_run(TWIN_OF_FIRST_PROGRAM, 4);
    scenario_run(0, 3);
    scenario_instanceable_run(TWIN_OF_FIRST_PROGRAM, 3);
}
static void scenario_instancer_and_multi_draw_share_a_shadow_run_in_order(void)
{
    begin_scenario_with_minimum(64, 2, 0);
    enter_the_shadow_pass(1);
    let_the_instancer_build_for_program(0);
    let_the_instancer_build_for_program(TWIN_OF_FIRST_PROGRAM);
    issue_the_mixed_shadow_sequence();
    expect_groups("shadow run shared, switch on", 2, 0);
    assert(recorded_multi_commands == 9 && recorded_instanced_draws == 3 && recorded_instanced_commands == 12);
    assert(s_mdi.stats.shadow_draws_in_groups == 9 && !s_mdi.stats.shadow_owned);
    assert(s_mdi.stats.considered == 5 && s_mdi.stats.joined == 7 && s_mdi.stats.not_deferrable == 3);
    assert(s_mdi.stats.flushes[VK_MDI_CAUSE_COMMAND] == 1 && s_mdi.stats.flushes[VK_MDI_CAUSE_PIPELINE_BIND] == 1);
    release_the_instancer_of_program(0);
    release_the_instancer_of_program(TWIN_OF_FIRST_PROGRAM);

    begin_scenario_with_minimum(64, 2, 0);
    enter_the_shadow_pass(0);
    let_the_instancer_build_for_program(0);
    let_the_instancer_build_for_program(TWIN_OF_FIRST_PROGRAM);
    issue_the_mixed_shadow_sequence();
    expect_groups("shadow run shared, switch off", 0, 9);
    assert(recorded_instanced_draws == 3 && recorded_instanced_commands == 12);
    assert(!s_mdi.stats.shadow_draws_in_groups && !s_mdi.stats.groups && s_mdi.stats.shadow_owned > 0);
    release_the_instancer_of_program(0);
    release_the_instancer_of_program(TWIN_OF_FIRST_PROGRAM);
}
/* What the multi-draw group refuses in a shadow pass goes back to the instancer. A program whose variant failed holds its first draw in a
 * group of one for the refusal to come, which is recorded plain; the draws after it are the instancer's. */
static void scenario_the_instancer_takes_the_shadow_draws_the_multi_draw_group_refuses(void)
{
    begin_scenario(64);
    enter_the_shadow_pass(1);
    const unsigned program_without_a_variant = 3;
    let_the_instancer_build_for_program(program_without_a_variant);
    scenario_instanceable_run(program_without_a_variant, 6);
    expect_groups("variant failed, instancer behind", 0, 1);
    assert(recorded_instanced_draws == 1 && recorded_instanced_commands == 5 && !s_mdi.stats.groups);
    assert(s_mdi.stats.reasons[VK_MDI_R_VARIANT_FAILED] == 1 && s_mdi.stats.not_deferrable == 1);
    release_the_instancer_of_program(program_without_a_variant);
}
/* A pending multi-draw group is recorded before the instancer holds a draw, and the instancer's before the group opens. */
static void scenario_neither_group_is_held_over_the_other(void)
{
    begin_scenario_with_minimum(64, 2, 0);
    programs[0].program.mdi_hint = VK_MDI_HINT_MAX;
    enter_the_shadow_pass(1);
    let_the_instancer_build_for_program(TWIN_OF_FIRST_PROGRAM);
    scenario_run(0, 4);
    assert(vk_mdi_flush_hook && vk_shadow_pending_count == 4);
    draw_request instanced_first = scenario_draw(TWIN_OF_FIRST_PROGRAM, 0, 0, 4, 0, 8);
    issue_draw(&instanced_first);
    assert(!vk_mdi_flush_hook && vk_shadow_pending_count == 1 && recorded_multi_draws == 1);
    draw_request instanced_second = scenario_draw(TWIN_OF_FIRST_PROGRAM, 0, 0, 4, 0, 8);
    instanced_second.ps = instanced_first.ps;
    issue_draw(&instanced_second);
    assert(!vk_mdi_flush_hook && vk_shadow_pending_count == 2);
    scenario_run(0, 3);
    assert(recorded_instanced_draws == 1 && vk_mdi_flush_hook && vk_shadow_pending_count == 3);
    expect_groups("neither group held over the other", 2, 0);
    assert(recorded_multi_commands == 7 && recorded_instanced_commands == 2);
    release_the_instancer_of_program(TWIN_OF_FIRST_PROGRAM);
}

static void scenario_groups_fill_to_the_capacity_with_and_without_a_shadow_pass(void)
{
    static const u32 capacities[] = { 64, 128, 256 };
    for (unsigned in_shadow_pass = 0; in_shadow_pass < 2; in_shadow_pass++)
        for (unsigned c = 0; c < sizeof capacities / sizeof *capacities; c++) {
            const u32 capacity = capacities[c], draws = 2 * capacity + 5;
            char label[64];
            snprintf(label, sizeof label, "capacity %u%s", capacity, in_shadow_pass ? ", shadow pass" : "");
            begin_scenario(capacity);
            if (in_shadow_pass) enter_the_shadow_pass(1);
            scenario_run_over_reused_windows(0, draws);
            expect_groups(label, 3, 0);
            assert(recorded_multi_commands == draws && s_mdi.stats.largest == capacity && s_mdi.stats.flushes[VK_MDI_CAUSE_CAP] == 2);
            assert(s_mdi.stats.reasons[VK_MDI_R_BREAK_CAP] == 2 && s_mdi.stats.shadow_draws_in_groups == (in_shadow_pass ? draws : 0));
        }
}
static void scenario_the_device_limit_on_draws_per_call_caps_the_group(void)
{
    begin_scenario(VK_MDI_CAP_MAX);
    s_mdi.max_draw_count = 100;
    char text[CAPTURED_TEXT_BYTES];
    stderr_capture capture = capture_stderr_begin();
    scenario_run_over_reused_windows(0, 250);
    capture_stderr_end(capture, text, sizeof text);
    expect_groups("device limit of 100", 3, 0);
    assert(s_mdi.stats.largest == 100 && s_mdi.cap == 100 && recorded_multi_commands == 250);
    assert(count_occurrences(text, "[mdi] the device takes 100 draws") == 1);

    begin_scenario(64);
    s_mdi.max_draw_count = 65535;
    capture = capture_stderr_begin();
    scenario_run_over_reused_windows(0, 100);
    capture_stderr_end(capture, text, sizeof text);
    expect_groups("device limit above the capacity", 2, 0);
    assert(s_mdi.stats.largest == 64 && !count_occurrences(text, "the device takes"));

    begin_scenario(64);
    s_mdi.max_draw_count = 1;
    scenario_run(0, 4);
    expect_groups("device takes one draw per call", 0, 4);
    assert(s_mdi.stats.reasons[VK_MDI_R_RESOURCES] == 1 && s_mdi.stats.not_deferrable == 3);
}
static void scenario_environment_sets_the_cap_and_the_shadow_switch(void)
{
    static const struct { const char *cap, *shadow; u32 expected_cap; int expected_shadow; unsigned cap_messages; } cases[] = {
        { NULL, NULL, 64, 0, 0 },     { "64", "1", 64, 1, 0 },      { "128", "1", 128, 1, 0 },    { "256", "0", 256, 0, 0 },
        { "257", NULL, 256, 0, 1 },   { "100000", NULL, 256, 0, 1 }, { "1", NULL, 64, 0, 1 },      { "abc", NULL, 64, 0, 1 },
        { "-5", NULL, 64, 0, 1 },     { NULL, "11", 64, 0, 0 },      { NULL, "yes", 64, 0, 0 },    { NULL, "", 64, 0, 0 },
    };
    for (unsigned c = 0; c < sizeof cases / sizeof *cases; c++) {
        cases[c].cap ? setenv("PS3_VK_MDI_CAP", cases[c].cap, 1) : unsetenv("PS3_VK_MDI_CAP");
        cases[c].shadow ? setenv("PS3_VK_MDI_SHADOW", cases[c].shadow, 1) : unsetenv("PS3_VK_MDI_SHADOW");
        char text[CAPTURED_TEXT_BYTES];
        stderr_capture capture = capture_stderr_begin();
        vk_mdi_read_environment();
        capture_stderr_end(capture, text, sizeof text);
        if (s_mdi.cap != cases[c].expected_cap || s_mdi.takes_shadow_draws != cases[c].expected_shadow ||
            count_occurrences(text, "[mdi] PS3_VK_MDI_CAP=") != cases[c].cap_messages) {
            fprintf(stderr, "environment case %u (cap %s, shadow %s): cap %u shadow %d, messages: %s\n", c, cases[c].cap ? cases[c].cap : "unset",
                    cases[c].shadow ? cases[c].shadow : "unset", s_mdi.cap, s_mdi.takes_shadow_draws, text);
            abort();
        }
    }
    unsetenv("PS3_VK_MDI_CAP");
    setenv("PS3_VK_MDI_SHADOW", "1", 1);
    begin_scenario(64);
    enter_the_shadow_pass(0);
    vk_mdi_read_environment();
    scenario_run(0, 6);
    expect_groups("shadow switch from the environment", 1, 0);
    assert(s_mdi.takes_shadow_draws == 1 && s_mdi.stats.shadow_draws_in_groups == 6);

    unsetenv("PS3_VK_MDI_SHADOW");
    setenv("PS3_VK_MDI_CAP", "300", 1);
    begin_scenario(64);
    char text[CAPTURED_TEXT_BYTES];
    stderr_capture capture = capture_stderr_begin();
    vk_mdi_read_environment();
    scenario_run_over_reused_windows(0, 300);
    capture_stderr_end(capture, text, sizeof text);
    expect_groups("capacity from the environment, clamped", 2, 0);
    assert(s_mdi.cap == VK_MDI_CAP_MAX && s_mdi.stats.largest == VK_MDI_CAP_MAX && recorded_multi_commands == 300);
    assert(count_occurrences(text, "[mdi] PS3_VK_MDI_CAP=300 is above the largest safe group: using 256") == 1);
    unsetenv("PS3_VK_MDI_CAP");
}
static void scenario_every_silent_exit_is_counted_and_a_disabled_path_counts_nothing(void)
{
    begin_scenario(64);
    draw_request run[3];
    for (unsigned i = 0; i < 3; i++) run[i] = scenario_draw(0, 0, 0, i * 3, 0, i * 6);
    run[1].eligible = 0;
    for (unsigned i = 0; i < 3; i++) issue_draw(&run[i]);
    expect_groups("ineligible exit", 0, 3);
    assert(s_mdi.stats.considered == 3 && s_mdi.stats.not_eligible == 1 && !s_mdi.stats.not_deferrable && !s_mdi.stats.joined);

    begin_scenario_with_minimum(64, 2, 0);
    for (unsigned i = 0; i < 4; i++) {
        draw_request draw = scenario_draw(0, i, 0, i * 3, 0, i * 6);
        issue_draw(&draw);
    }
    expect_groups("not deferrable exit", 0, 4);
    assert(s_mdi.stats.considered == 4 && s_mdi.stats.not_deferrable == 4 && !s_mdi.stats.not_eligible && !s_mdi.stats.shadow_owned);

    begin_scenario(64);
    model_mdi_on = 0;
    scenario_run(0, 4);
    model_mdi_on = 1;
    expect_groups("multi-draw path off", 0, 4);
    assert(!s_mdi.stats.considered && !s_mdi.stats.joined && !s_mdi.stats.not_eligible && !s_mdi.stats.not_deferrable &&
           !s_mdi.stats.shadow_owned && !s_mdi.stats.shadow_draws_in_groups);
}
static void scenario_the_stats_line_shows_the_shadow_switch_and_the_group_size(void)
{
    begin_scenario(128);
    enter_the_shadow_pass(1);
    scenario_run(0, 5);
    expect_groups("stats line, shadow", 1, 0);
    char text[CAPTURED_TEXT_BYTES];
    stderr_capture capture = capture_stderr_begin();
    s_mdi.stats.frame = VK_MDI_STATS_FRAMES - 1;
    vk_mdi_frame();
    capture_stderr_end(capture, text, sizeof text);
    assert(strstr(text, " considered=1 joined=4 not_eligible=0 not_deferrable=0 shadow_owned=0 shadow_draws_in_groups=5 cap=128 shadow=1\n"));
}

typedef enum { FUZZ_NO_SHADOW_PASS, FUZZ_SHADOW_PASS_MULTI_DRAW_TAKES, FUZZ_SHADOW_PASS_INSTANCER_KEEPS, FUZZ_MODE_COUNT } fuzz_mode;
static const char *const fuzz_mode_names[FUZZ_MODE_COUNT] = { "no shadow pass", "shadow pass, multi-draw takes", "shadow pass, instancer keeps" };
static int fuzz_in_shadow_pass;
enum { FUZZ_SAME_GEOMETRY_PERCENT = 35, FUZZ_SAME_PIXEL_WINDOW_PERCENT = 85 };

static void fuzz_draw(draw_request *current)
{
    draw_request draw = *current;
    const int same_geometry = fuzz_in_shadow_pass && chance(FUZZ_SAME_GEOMETRY_PERCENT);
    if (!same_geometry && chance(4)) draw.program = random_u32() % PROGRAM_COUNT;
    if (!same_geometry && chance(3)) draw.set = set_handle(random_u32() % SET_COUNT);
    if (!same_geometry && chance(3)) draw.vb = buffer_handle(random_u32() % BUFFER_COUNT);
    if (!same_geometry && chance(3)) draw.ib = buffer_handle(BUFFER_COUNT + random_u32() % BUFFER_COUNT);
    const u32 stride = programs[draw.program].stride;
    draw.stride = stride;
    if (!same_geometry) {
        const unsigned vertex_kind = random_u32() % 100u;
        if (vertex_kind < 70) draw.vo += (VkDeviceSize)stride * (random_u32() % 6u);
        else if (vertex_kind < 82) draw.vo += (VkDeviceSize)stride * (random_u32() % 6u) + 4;
        else if (vertex_kind < 90) draw.vo = draw.vo > (VkDeviceSize)stride * 40 ? draw.vo - (VkDeviceSize)stride * (1 + random_u32() % 20u) : draw.vo + stride;
        if (draw.vo > (1u << 24)) draw.vo = 4096;
        const unsigned index_kind = random_u32() % 100u;
        if (index_kind < 70) draw.io += 4u * (random_u32() % 9u);
        else if (index_kind < 78) draw.io += 4u * (random_u32() % 9u) + 2;
        else if (index_kind < 86) draw.io = draw.io > 400 ? draw.io - 4u * (1 + random_u32() % 50u) : draw.io + 4;
        if (draw.io > (1u << 24)) draw.io = 1024;
        draw.indices = 3 + random_u32() % 300u;
    }
    draw.eligible = !chance(8);
    const model_program *program = &programs[draw.program];
    make_room_for_windows(program);
    const int arena_unchanged = last_window_arena == next_arena_handle;
    const u32 previous_vs = draw.vs, previous_ps = draw.ps;
    const int can_repeat_vs = arena_unchanged && last_vs_bytes == program->vs_bytes;
    const int can_repeat_ps = arena_unchanged && last_ps_bytes == program->ps_bytes && program->ps_bytes;
    const unsigned vs_kind = random_u32() % 100u;
    u32 reusable[64];
    unsigned reusable_count = 0;
    for (unsigned i = 0; i < reusable_vs_count; i++)
        if (reusable_vs_bytes[i] == program->vs_bytes) reusable[reusable_count++] = (u32)reusable_vs[i];
    if (vs_kind < 70 || (!can_repeat_vs && !reusable_count)) draw.vs = (u32)allocate_window(program->vs_bytes);
    else if (vs_kind < 80 && can_repeat_vs) draw.vs = previous_vs;
    else if (vs_kind < 92 && reusable_count) draw.vs = reusable[random_u32() % reusable_count];
    else draw.vs = (u32)allocate_window(program->vs_bytes) + (fuzz_in_shadow_pass ? 0u : 8u);
    if (draw.vs % VK_MDI_ROW_BYTES == 0 && reusable_vs_count < 64) {
        reusable_vs_bytes[reusable_vs_count] = program->vs_bytes;
        reusable_vs[reusable_vs_count++] = draw.vs;
    }
    if (!program->ps_bytes) {
        draw.ps = (random_u32() % 64u) * WINDOW_ALIGNMENT;
    } else {
        const unsigned ps_kind = random_u32() % 100u;
        const int same_window_mode = program->fs_mode == VK_MDI_FS_FIXED_WINDOW;
        if (same_geometry && can_repeat_ps && chance(FUZZ_SAME_PIXEL_WINDOW_PERCENT)) draw.ps = previous_ps;
        else if (ps_kind < (same_window_mode ? 25u : 65u) || (!can_repeat_ps && !reusable_ps_count)) draw.ps = (u32)allocate_window(program->ps_bytes);
        else if (ps_kind < 85 && can_repeat_ps) draw.ps = previous_ps;
        else if (reusable_ps_count) draw.ps = (u32)reusable_ps[random_u32() % reusable_ps_count];
        else draw.ps = (u32)allocate_window(program->ps_bytes);
        if (reusable_ps_count < 64) reusable_ps[reusable_ps_count++] = draw.ps;
    }
    last_window_arena = next_arena_handle;
    last_vs_bytes = program->vs_bytes;
    last_ps_bytes = program->ps_bytes;
    *current = draw;
    issue_draw(&draw);
}

static void fuzz_break(void)
{
    switch (random_u32() % 8u) {
    case 0: record_break(0); break;
    case 1: record_break(1); break;
    case 2:
        vk_shadow_pending_count ? vk_shadow_before_pipeline_bind(s_vk.cmd, VK_PIPELINE_BIND_POINT_COMPUTE) : (void)0;
        (pvkCmdBindPipeline)(s_vk.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, (VkPipeline)(uintptr_t)0x7777);
        break;
    case 3: {
        const VkDescriptorSet set = set_handle(random_u32() % SET_COUNT);
        const u32 vs = (random_u32() % 32u) * WINDOW_ALIGNMENT, ps = (random_u32() % 32u) * WINDOW_ALIGNMENT;
        bind_descriptors_like_backend(set, vs, ps);
        if (believed.valid) believed.set = set;
        break;
    }
    case 4:
        if (believed.valid) {
            VkPipeline pipeline = programs[random_u32() % PROGRAM_COUNT].pipe;
            bind_pipeline_like_backend(pipeline);
            believed.pipe = pipeline;
        }
        break;
    case 5:
        if (chance(30)) grow_arena();
        else ++s_mdi.epoch;
        break;
    default:
        if (draw_scope.finish) draw_scope.finish();
        draw_scope.finish = NULL;
        break;
    }
    assert_beliefs_match_recorder();
}

static void fuzz_sequence(u64 seed, u32 capacity, fuzz_mode mode)
{
    random_state = (seed * FUZZ_MODE_COUNT + mode) * 0x9E3779B97F4A7C15ull + 1;
    static const u32 minimums[] = { 2, 3, 5 };
    u32 minimum = minimums[random_u32() % (sizeof minimums / sizeof *minimums)];
    if (minimum > capacity) minimum = capacity;
    begin_scenario_with_minimum(capacity, minimum, random_u32() % (VK_MDI_HINT_MAX + 1u));
    fuzz_in_shadow_pass = mode != FUZZ_NO_SHADOW_PASS;
    if (fuzz_in_shadow_pass) {
        enter_the_shadow_pass(mode == FUZZ_SHADOW_PASS_MULTI_DRAW_TAKES);
        for (unsigned i = 0; i < PROGRAM_COUNT; i++)
            if (programs[i].vs_bytes == VK_SHADOW_VS_BYTES) let_the_instancer_build_for_program(i);
    }
    for (unsigned i = 0; i < PROGRAM_COUNT; i++) programs[i].pending_polls = chance(30) ? random_u32() % 3u : 0u;
    draw_request current = { .program = 0, .set = set_handle(0), .vb = buffer_handle(0), .ib = buffer_handle(BUFFER_COUNT),
                             .vo = 4096, .io = 1024, .indices = 30, .stride = programs[0].stride, .eligible = 1 };
    allocate_fresh_windows(&current);
    reusable_vs_bytes[reusable_vs_count] = programs[0].vs_bytes;
    reusable_vs[reusable_vs_count++] = current.vs;
    last_window_arena = next_arena_handle;
    last_vs_bytes = programs[0].vs_bytes;
    last_ps_bytes = programs[0].ps_bytes;
    char label[64];
    snprintf(label, sizeof label, "fuzz seed %llu cap %u %s", (unsigned long long)seed, capacity, fuzz_mode_names[mode]);
    for (unsigned step = 0; step < 600; step++) {
        if (chance(80)) fuzz_draw(&current);
        else fuzz_break();
    }
    end_drain_and_compare(label);
    if (fuzz_in_shadow_pass)
        for (unsigned i = 0; i < PROGRAM_COUNT; i++) release_the_instancer_of_program(i);
    fuzz_in_shadow_pass = 0;
}

int main(int argc, char **argv)
{
    const unsigned seeds = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 10) : 200;
    expected_items = calloc(MAX_ITEMS, sizeof(item));
    recorded_items = calloc(MAX_ITEMS, sizeof(item));
    assert(expected_items && recorded_items);
    setup_programs();
    assert(sizeof mdi_group <= MAX_THREAD_LOCAL_GROUP_BYTES);
    scenario_compatible_run_is_one_multi_draw();
    scenario_capacity_splits_a_run();
    scenario_group_of_one_is_a_plain_draw();
    for (int what = 0; what < DIFFERS_COUNT; what++) scenario_one_difference_starts_a_new_group((difference)what);
    scenario_fixed_window_needs_the_same_pixel_window();
    scenario_programs_without_a_variant_stay_plain();
    scenario_unaligned_window_stays_plain();
    scenario_window_past_the_arena_stays_plain();
    scenario_full_arena_keeps_draws_plain();
    scenario_ineligible_draw_splits_a_run();
    scenario_every_command_flushes_the_group();
    scenario_restore_is_skipped_only_before_a_pipeline_bind();
    scenario_arena_growth_flushes_first();
    scenario_other_pipeline_binds_flush_the_group();
    scenario_the_shadow_instancer_keeps_its_draws();
    scenario_a_pending_shadow_group_is_recorded_before_a_multi_draw_group_opens();
    scenario_a_pending_shadow_group_is_recorded_before_any_following_draw();
    scenario_nothing_is_held_on_the_engine_thread_while_the_worker_records();
    scenario_a_program_without_spirv_is_looked_at_again_after_a_few_frames();
    scenario_conditions_that_forbid_grouping();
    scenario_cold_program_defers_only_on_a_repeat();
    scenario_draws_that_never_repeat_cost_no_deferral();
    scenario_groups_below_the_minimum_are_recorded_plain();
    scenario_a_block_takes_only_the_draws_in_the_group();
    scenario_a_pending_variant_keeps_draws_plain_for_the_frame();
    scenario_an_arena_changed_before_the_flush_is_recorded_plain();
    scenario_a_replayed_group_leaves_the_windows_the_next_draw_relies_on();
    scenario_set_handle_refusals_are_told_from_content_changes();
    scenario_stats_line();
    scenario_the_stats_line_counts_spirv_refusals_and_looks();
    scenario_the_stats_reset_loses_no_worker_count();
    scenario_the_instancer_keeps_shadow_draws_while_the_switch_is_off();
    scenario_shadow_draws_form_a_group_when_the_switch_is_on();
    scenario_instancer_and_multi_draw_share_a_shadow_run_in_order();
    scenario_the_instancer_takes_the_shadow_draws_the_multi_draw_group_refuses();
    scenario_neither_group_is_held_over_the_other();
    scenario_groups_fill_to_the_capacity_with_and_without_a_shadow_pass();
    scenario_the_device_limit_on_draws_per_call_caps_the_group();
    scenario_environment_sets_the_cap_and_the_shadow_switch();
    scenario_every_silent_exit_is_counted_and_a_disabled_path_counts_nothing();
    scenario_the_stats_line_shows_the_shadow_switch_and_the_group_size();
    static const u32 capacities[] = { 2, 3, 7, 64, 256 };
    u64 grouped = 0, multi = 0, instanced = 0, instanced_commands = 0, shadow_grouped[FUZZ_MODE_COUNT] = { 0 };
    for (unsigned seed = 1; seed <= seeds; seed++)
        for (unsigned c = 0; c < sizeof capacities / sizeof *capacities; c++)
            for (unsigned mode = 0; mode < FUZZ_MODE_COUNT; mode++) {
                fuzz_sequence(seed, capacities[c], (fuzz_mode)mode);
                grouped += recorded_multi_commands; multi += recorded_multi_draws;
                instanced += recorded_instanced_draws; instanced_commands += recorded_instanced_commands;
                shadow_grouped[mode] += s_mdi.stats.shadow_draws_in_groups;
            }
    printf("MDI_MODEL_OK seeds=%u multi_draws=%llu draws_in_multi_draws=%llu instanced_draws=%llu draws_in_instanced_draws=%llu\n", seeds,
           (unsigned long long)multi, (unsigned long long)grouped, (unsigned long long)instanced, (unsigned long long)instanced_commands);
    printf("shadow-pass draws in multi-draw groups: %s %llu, %s %llu, %s %llu\n", fuzz_mode_names[0], (unsigned long long)shadow_grouped[0],
           fuzz_mode_names[1], (unsigned long long)shadow_grouped[1], fuzz_mode_names[2], (unsigned long long)shadow_grouped[2]);
    return 0;
}
