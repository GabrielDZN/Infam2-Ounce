/* (247g) PS3_VK_CONST_GPU: the shadow-instancing group in cg mode. A ranged window's viewport rows (the file's rows 512 and 513) are
 * in the engine's tail, not behind the 512 rows of the file; the group must pack them from the tail, never from past the file.
 * Runs the production vk_shadow_draw / vk_shadow_join against a fake command recorder (no Vulkan device). The row file is exactly
 * 8192 bytes on the heap so that a read past it trips the address sanitizer, and the uniform arena's windows hold a sentinel the
 * GPU path would overwrite, so a read of a window's own bytes shows up as the sentinel. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "../vk_shadow_spirv.h"

#ifndef SHADOW_INSTANCES_INC
#define SHADOW_INSTANCES_INC "../vk_shadow_instances.inc"
#endif

typedef uint8_t u8;
typedef uint32_t u32;
enum { VK_ENG_TOPOLOGIES = 5, VK_ENG_MAX_OBJ = 2, RSX_CONSTANT_ROWS = 512 };
typedef struct { VkBuffer buf; VkDeviceSize size; void* ptr; int coherent; } vk_buffer;
typedef struct { VkShaderModule vs; } vk_ev_in;
typedef struct { struct vk_shadow_variants* shadow; VkPipeline variant[5][4]; u32 key_ok, key[1]; } vk_eng_pipe;
typedef struct { const u32* w; size_t n; } vk_sc_mem_ent;

static struct { VkDevice device; VkCommandBuffer cmd; } s_vk;
static struct { VkPipelineLayout pipe_layout; } s_g;
static struct { int rp_open; vk_buffer uarena; VkDeviceSize ualign, ucur; u8* shadow; } s_batch;
static struct { int verify, stream; } s_fdb;
static struct { int on; } s_fdc;
static struct { int phase; } s_rtd;
static struct { unsigned depth; } s_eng_bound;
static struct { int route_shadow; } s_eobj[VK_ENG_MAX_OBJ];
static struct { u32 vs_bytes; int vs_ranged; const u8* vs_rows; u32 vs_first, vs_count, vs_tail_off, vs_tail_bytes; u8 vs_tail[64]; } s_e2;
static u32 s_dset_gen, s_gp_ops[8];

enum { MAX_RECORDED_DRAWS = 8, FAKE_HANDLE_BASE = 0x1000 };
static struct {
    unsigned draws;
    u32 instance_count[MAX_RECORDED_DRAWS];
    VkDescriptorSet set_at_draw[MAX_RECORDED_DRAWS];
    u32 packed_offset_at_draw[MAX_RECORDED_DRAWS];
    VkDescriptorSet bound_set;
    u32 bound_first_offset;
} recorded;

static void recorder_bind_pipeline(VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipeline pipeline)
{ (void)cmd; (void)point; (void)pipeline; }
static void recorder_bind_sets(VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipelineLayout layout, u32 first, u32 count,
                               const VkDescriptorSet* sets, u32 dynamic_count, const u32* dynamic_offsets)
{
    (void)cmd; (void)point; (void)layout; (void)first; (void)count; (void)dynamic_count;
    recorded.bound_set = sets[0];
    recorded.bound_first_offset = dynamic_offsets[0];
}
static void recorder_draw(VkCommandBuffer cmd, u32 indices, u32 instances, u32 first_index, int32_t vertex_offset, u32 first_instance)
{
    (void)cmd; (void)indices; (void)first_index; (void)vertex_offset; (void)first_instance;
    assert(recorded.draws < MAX_RECORDED_DRAWS);
    recorded.instance_count[recorded.draws] = instances;
    recorded.set_at_draw[recorded.draws] = recorded.bound_set;
    recorded.packed_offset_at_draw[recorded.draws] = recorded.bound_first_offset;
    recorded.draws++;
}
#define pvkCmdBindPipeline recorder_bind_pipeline
#define pvkCmdBindDescriptorSets recorder_bind_sets
#define pvkCmdDrawIndexed recorder_draw
#define pvkDestroyPipeline(device, pipeline, allocator) ((void)(device), (void)(pipeline), (void)(allocator))
#define pvkDestroyShaderModule(device, module, allocator) ((void)(device), (void)(module), (void)(allocator))
#define pvkCreateShaderModule(device, info, allocator, module) ((void)(device), (void)(info), (void)(allocator), (void)(module), VK_SUCCESS)

static VkPipeline fake_pipeline(unsigned index) { return (VkPipeline)(uintptr_t)(FAKE_HANDLE_BASE + index); }
static VkDescriptorSet fake_set(unsigned index) { return (VkDescriptorSet)(uintptr_t)(FAKE_HANDLE_BASE + index); }
enum { ORIGINAL_PIPELINE = 1, INSTANCED_PIPELINE = 2, DRAW_SET = 3, ARENA_SET = 4 };

static int cg_active_for_test;
static int vk_cg_active(void) { return cg_active_for_test; }
static VkDescriptorSet vk_cg_batch_set(int vs_gpu) { return vs_gpu ? fake_set(DRAW_SET) : fake_set(ARENA_SET); }

static vk_sc_mem_ent no_cached_spirv;
static const vk_sc_mem_ent* vk_sc_mem_get(u32 key) { (void)key; return &no_cached_spirv; }
static void vk_ev_from(vk_eng_pipe* p, u32 topology, u32 k, int negative, vk_ev_in* in)
{ (void)p; (void)topology; (void)k; (void)negative; in->vs = VK_NULL_HANDLE; }
static VkResult vk_eng_variant_build(vk_ev_in* in, VkPipeline* out, int background)
{ (void)in; (void)background; *out = fake_pipeline(INSTANCED_PIPELINE); return VK_SUCCESS; }

static _Thread_local u32 vk_shadow_pending_count;
#include SHADOW_INSTANCES_INC
_Thread_local rsx_fifo_draw_scope* rsx_current_draw_scope;
static rsx_fifo_draw_scope draw_scope;

enum {
    ARENA_BYTES = 1 << 17, ARENA_SENTINEL = 0xCD, WINDOW_STRIDE = 0x2400, FIRST_PACKED_AT = 0x10000, ARENA_ALIGN = 256,
    FILE_ROWS = RSX_CONSTANT_ROWS, ROW_BYTES = 16, FILE_BYTES = FILE_ROWS * ROW_BYTES, VIEWPORT_ROWS = 2,
    ENGINE_BYTES = (FILE_ROWS + VIEWPORT_ROWS) * ROW_BYTES, FULL_TAIL_BYTES = VIEWPORT_ROWS * ROW_BYTES, PS_OFFSET = 0x20,
    DRAWS_IN_GROUP = 3, LAYOUT_ROWS = 5, INDICES = 3
};
static const uint16_t layout_sources[LAYOUT_ROWS] = { 19, 23, 101, FILE_ROWS, FILE_ROWS + 1 };

typedef struct {
    const char* name;
    int cg;
    int ranged;
    u32 tail_bytes;
    u32 tail_offset;
    int expect_row_512_from_tail;
    int expect_row_513_from_tail;
} scenario;

static u8* file_rows_of_draw[DRAWS_IN_GROUP];
static u8 tail_of_draw[DRAWS_IN_GROUP][64];

static u8 row_byte(unsigned draw, unsigned row, unsigned byte) { return (u8)(1u + draw * 61u + row * 7u + byte * 3u); }
static u8 tail_byte(unsigned draw, unsigned index) { return (u8)(0x80u + draw * 17u + index); }

static void make_engine_state_for_draw(const scenario* sc, unsigned draw)
{
    free(file_rows_of_draw[draw]);
    file_rows_of_draw[draw] = malloc(FILE_BYTES);
    assert(file_rows_of_draw[draw]);
    for (unsigned row = 0; row < FILE_ROWS; row++)
        for (unsigned byte = 0; byte < ROW_BYTES; byte++) file_rows_of_draw[draw][row * ROW_BYTES + byte] = row_byte(draw, row, byte);
    for (unsigned i = 0; i < sizeof tail_of_draw[draw]; i++) tail_of_draw[draw][i] = tail_byte(draw, i);
    s_e2.vs_bytes = ENGINE_BYTES;
    s_e2.vs_ranged = sc->ranged;
    s_e2.vs_rows = file_rows_of_draw[draw];
    s_e2.vs_tail_off = sc->tail_offset;
    s_e2.vs_tail_bytes = sc->tail_bytes;
    memset(s_e2.vs_tail, 0, sizeof s_e2.vs_tail);
    memcpy(s_e2.vs_tail, tail_of_draw[draw], sc->tail_bytes);
    if (!sc->ranged) {
        memcpy(s_batch.shadow, file_rows_of_draw[draw], FILE_BYTES);
        for (unsigned i = 0; i < FULL_TAIL_BYTES; i++) s_batch.shadow[FILE_BYTES + i] = tail_of_draw[draw][i];
    }
}

static void write_window_as_the_copy_path_would(const scenario* sc, unsigned draw, u32 window_offset)
{
    u8* window = (u8*)s_batch.uarena.ptr + window_offset;
    memcpy(window, file_rows_of_draw[draw], FILE_BYTES);
    memcpy(window + sc->tail_offset, tail_of_draw[draw], sc->tail_bytes);
}

static void expected_row(const scenario* sc, unsigned draw, unsigned layout_index, u8 out[ROW_BYTES])
{
    const unsigned source = layout_sources[layout_index];
    if (source < FILE_ROWS) { memcpy(out, file_rows_of_draw[draw] + source * ROW_BYTES, ROW_BYTES); return; }
    const unsigned viewport = source - FILE_ROWS;
    const int in_tail = viewport == 0 ? sc->expect_row_512_from_tail : sc->expect_row_513_from_tail;
    if (in_tail) memcpy(out, tail_of_draw[draw] + viewport * ROW_BYTES, ROW_BYTES);
    else memset(out, 0, ROW_BYTES);
}

static void reset_group_state(void)
{
    memset(&recorded, 0, sizeof recorded);
    memset(s_gp_ops, 0, sizeof s_gp_ops);
    memset(s_batch.uarena.ptr, ARENA_SENTINEL, ARENA_BYTES);
    s_batch.ucur = FIRST_PACKED_AT;
    s_dset_gen++;
    draw_scope.finish = NULL;
    rsx_current_draw_scope = &draw_scope;
}

static void issue_draw(vk_eng_pipe* program, VkDescriptorSet set, u32 window_offset, int vs_gpu)
{
    const VkPipeline original = fake_pipeline(ORIGINAL_PIPELINE);
    const VkBuffer buffer = s_batch.uarena.buf;
    if (vk_shadow_join(program, original, set, buffer, 0, buffer, 0, INDICES, window_offset, PS_OFFSET)) return;
    const u32 offsets[2] = { window_offset, PS_OFFSET };
    vk_shadow_before_descriptor_bind(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_g.pipe_layout, 0, 1, 2);
    recorder_bind_sets(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_g.pipe_layout, 0, 1, &set, 2, offsets);
    vk_shadow_draw(1, program, 0, original, set, buffer, 0, buffer, 0, INDICES, window_offset, PS_OFFSET, vs_gpu);
}

static void run_scenario(const scenario* sc)
{
    printf("shadow cg join: %s\n", sc->name);
    cg_active_for_test = sc->cg;
    vk_eng_pipe program;
    memset(&program, 0, sizeof program);
    program.variant[0][0] = fake_pipeline(ORIGINAL_PIPELINE);
    program.shadow = calloc(1, sizeof *program.shadow);
    assert(program.shadow);
    program.shadow->layout.count = LAYOUT_ROWS;
    memcpy(program.shadow->layout.source, layout_sources, sizeof layout_sources);
    program.shadow->module = (VkShaderModule)(uintptr_t)(FAKE_HANDLE_BASE + 99);

    reset_group_state();
    const VkDescriptorSet draw_set = fake_set(DRAW_SET);
    for (unsigned draw = 0; draw < DRAWS_IN_GROUP; draw++) {
        const u32 window_offset = draw * WINDOW_STRIDE;
        make_engine_state_for_draw(sc, draw);
        if (!sc->cg) write_window_as_the_copy_path_would(sc, draw, window_offset);
        issue_draw(&program, draw_set, window_offset, sc->cg);
    }
    assert(recorded.draws == 0);
    assert(draw_scope.finish);
    draw_scope.finish();

    assert(recorded.draws == 1);
    assert(recorded.instance_count[0] == DRAWS_IN_GROUP);
    assert(recorded.packed_offset_at_draw[0] == FIRST_PACKED_AT);
    assert(recorded.set_at_draw[0] == (sc->cg ? fake_set(ARENA_SET) : draw_set));
    for (unsigned draw = 0; draw < DRAWS_IN_GROUP; draw++) {
        const u8* packed = (const u8*)s_batch.uarena.ptr + FIRST_PACKED_AT + draw * LAYOUT_ROWS * ROW_BYTES;
        for (unsigned index = 0; index < LAYOUT_ROWS; index++) {
            u8 expected[ROW_BYTES];
            expected_row(sc, draw, index, expected);
            if (memcmp(packed + index * ROW_BYTES, expected, ROW_BYTES)) {
                fprintf(stderr, "FAIL %s: instance %u row %u (source %u) differs\n", sc->name, draw, index, layout_sources[index]);
                exit(1);
            }
        }
    }
    free(program.shadow);
    rsx_current_draw_scope = NULL;
}

int main(void)
{
    s_batch.uarena.size = ARENA_BYTES;
    s_batch.uarena.ptr = malloc(ARENA_BYTES);
    s_batch.uarena.buf = (VkBuffer)(uintptr_t)(FAKE_HANDLE_BASE + 50);
    s_batch.uarena.coherent = 1;
    s_batch.ualign = ARENA_ALIGN;
    s_batch.shadow = calloc(1, ENGINE_BYTES);
    assert(s_batch.uarena.ptr && s_batch.shadow);
    s_vk.cmd = (VkCommandBuffer)(uintptr_t)(FAKE_HANDLE_BASE + 70);
    s_g.pipe_layout = (VkPipelineLayout)(uintptr_t)(FAKE_HANDLE_BASE + 71);
    s_batch.rp_open = 1;
    s_eng_bound.depth = 1;
    s_eobj[1].route_shadow = 1;

    const scenario scenarios[] = {
        { "cg off: the window in the arena holds the rows and the tail", 0, 1, FULL_TAIL_BYTES, FILE_BYTES, 1, 1 },
        { "cg on, ranged window, viewport rows in the tail", 1, 1, FULL_TAIL_BYTES, FILE_BYTES, 1, 1 },
        { "cg on, ranged window, one viewport row in the tail", 1, 1, ROW_BYTES, FILE_BYTES, 1, 0 },
        { "cg on, ranged window, no tail: the viewport rows are zero, nothing is read past the file", 1, 1, 0, ENGINE_BYTES, 0, 0 },
        { "cg on, unranged window: the viewport rows are the shadow's", 1, 0, FULL_TAIL_BYTES, FILE_BYTES, 1, 1 },
    };
    for (unsigned i = 0; i < sizeof scenarios / sizeof scenarios[0]; i++) run_scenario(&scenarios[i]);
    printf("ALL_PASS\n");
    return 0;
}
