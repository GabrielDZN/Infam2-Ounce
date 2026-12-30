/* The cost of a draw's bookkeeping, the way the backend's draw body runs it, against command stubs that only count: the join and
 * defer tests of the multi-draw grouping on top of the shadow instancer's. No GPU and no driver, so it shows what the host code
 * adds to a draw and how many commands a stream records, not what the driver saves.
 * Build it with -I<a tree's libs/video>: against this tree with grouping compiled in (-DBENCH_WITH_MDI=1), or against the tree
 * before it (-DBENCH_WITH_MDI=0, read only), and run the first with "off" or "on" for PS3_VK_MDI.
 * Usage: bench_mdi_draw [off|on] */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>

#include "vk_shadow_spirv.h"

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
enum { VK_ENG_TOPOLOGIES = 5, VK_ENG_MAX_OBJ = 4, RSX_CONSTANT_ROWS = 512 };
typedef struct { VkBuffer buf; VkDeviceSize size; void *ptr; int coherent; } vk_buffer;
typedef struct { VkShaderModule vs, fs; VkPipelineLayout layout; } vk_ev_in;
typedef struct vk_eng_pipe {
    struct vk_shadow_variants *shadow;
    struct vk_mdi_variants *mdi;
#if BENCH_WITH_MDI
    u32 mdi_retry_epoch;
    u8 mdi_hint;
#endif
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
static _Thread_local int t_tq_worker;
static int bench_mdi_on;
static u64 bench_commands;

enum { BENCH_ARENA_BYTES = 8 << 20, BENCH_WINDOW_ALIGN = 256, BENCH_VS_WINDOW_BYTES = 514 * 16, BENCH_PS_WINDOW_BYTES = 144,
       BENCH_VERTEX_STRIDE = 16, BENCH_INDICES = 30, BENCH_FRAME_DRAWS = 512, BENCH_FRAMES = 3000, BENCH_REPEATS = 7 };

static __attribute__((noinline)) void bench_command(void) { ++bench_commands; __asm__ volatile("" ::: "memory"); }
static __attribute__((noinline)) void bench_bind_pipeline(VkCommandBuffer c, VkPipelineBindPoint p, VkPipeline x) { (void)c; (void)p; (void)x; bench_command(); }
static __attribute__((noinline)) void bench_bind_sets(VkCommandBuffer c, VkPipelineBindPoint p, VkPipelineLayout l, u32 f, u32 n,
                                                      const VkDescriptorSet *s, u32 dn, const u32 *d)
{ (void)c; (void)p; (void)l; (void)f; (void)n; (void)s; (void)dn; (void)d; bench_command(); }
static __attribute__((noinline)) void bench_draw_indexed(VkCommandBuffer c, u32 a, u32 b, u32 d, int32_t e, u32 f)
{ (void)c; (void)a; (void)b; (void)d; (void)e; (void)f; bench_command(); }
static __attribute__((noinline)) void bench_draw_indirect(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, u32 n, u32 s)
{ (void)c; (void)b; (void)o; (void)n; (void)s; bench_command(); }

#define pvkDestroyPipeline(...) ((void)0)
#define pvkDestroyShaderModule(...) ((void)0)
#define pvkCreateShaderModule(...) VK_ERROR_INITIALIZATION_FAILED
#define pvkCmdBindPipeline bench_bind_pipeline
#define pvkCmdBindDescriptorSets bench_bind_sets
#define pvkCmdDrawIndexed bench_draw_indexed
#define pvkCmdDrawIndexedIndirect bench_draw_indirect

static const vk_sc_mem_ent *vk_sc_mem_get(u32 key) { (void)key; return NULL; }
static void vk_ev_from(vk_eng_pipe *p, u32 t, u32 k, int neg, vk_ev_in *in) { (void)p; (void)t; (void)k; (void)neg; memset(in, 0, sizeof *in); }
static VkResult vk_eng_variant_build(vk_ev_in *in, VkPipeline *p, int bg) { (void)in; (void)p; (void)bg; return VK_ERROR_INITIALIZATION_FAILED; }
#if BENCH_WITH_MDI
static inline int vk_mdi_on(void) { return bench_mdi_on; }
static u64 vk_mdi_set_signature(void) { return 0; }
#endif

/* PS3_VK_CONST_GPU is off in this harness: the instancer reads its rows from the arena, and no draw has a GPU vertex window. */
enum { NO_GPU_VERTEX_WINDOW = 0 };
static int vk_cg_active(void) { return 0; }
static VkDescriptorSet vk_cg_batch_set(int vs_gpu) { (void)vs_gpu; return VK_NULL_HANDLE; }

#include "vk_shadow_instances.inc"
#if BENCH_WITH_MDI
#include "vk_mdi_groups.inc"
#endif

_Thread_local rsx_fifo_draw_scope *rsx_current_draw_scope;
static rsx_fifo_draw_scope draw_scope;

#if BENCH_WITH_MDI
static int vk_mdi_resources_ready(void) { return 1; }
static VkPipelineLayout vk_mdi_pipeline_layout(void) { return (VkPipelineLayout)(uintptr_t)0x20; }
static enum vk_mdi_reason vk_mdi_arena_set(VkBuffer arena, VkDeviceSize size, VkDescriptorSet *set)
{
    (void)size;
    *set = (VkDescriptorSet)((uintptr_t)arena + 1);
    return VK_MDI_OK;
}
static enum vk_mdi_reason vk_mdi_variant_poll(vk_eng_pipe *program, u32 topology, VkPipeline original, VkPipeline *variant, u32 *fs_mode)
{
    (void)program; (void)topology;
    *variant = (VkPipeline)((uintptr_t)original + 1);
    *fs_mode = VK_MDI_FS_INDEXED;
    return VK_MDI_OK;
}
#endif

typedef struct {
    vk_eng_pipe *program;
    VkPipeline pipe;
    VkDescriptorSet set;
    VkBuffer vb, ib;
    VkDeviceSize vo, io;
    u32 indices, stride, vs, ps;
} bench_draw;

static struct { int known; VkPipeline pipe; VkDescriptorSet set; VkBuffer vb, ib; VkDeviceSize vo, io; } believed;

/* The draw body's tail: pipeline bind, the joins, the descriptor and buffer binds a join skips, and the draw itself. */
static inline void bench_issue(const bench_draw *d)
{
    const int known = believed.known;
    if (!known || believed.pipe != d->pipe) {
        if (vk_shadow_pending_count) vk_shadow_before_pipeline_bind(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS);
        pvkCmdBindPipeline(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, d->pipe);
    }
    if (known && (vk_shadow_join(d->program, d->pipe, d->set, d->vb, d->vo, d->ib, d->io, d->indices, d->vs, d->ps)
#if BENCH_WITH_MDI
                  || (bench_mdi_on && vk_mdi_join(d->program, d->pipe, d->set, d->vb, d->vo, d->ib, d->io, d->indices, d->stride, d->vs, d->ps))
#endif
                  ))
        return;
#if BENCH_WITH_MDI
    vk_mdi_settle_group_before_binds();
#endif
    if (!known || believed.set != d->set || s_ecs.descriptor_offsets[0] != d->vs || s_ecs.descriptor_offsets[1] != d->ps) {
        if (vk_shadow_pending_count) vk_shadow_before_descriptor_bind(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_g.pipe_layout, 0, 1, 2);
        const u32 dynamic[2] = { d->vs, d->ps };
        pvkCmdBindDescriptorSets(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_g.pipe_layout, 0, 1, &d->set, 2, dynamic);
        s_ecs.descriptor_offsets[0] = d->vs;
        s_ecs.descriptor_offsets[1] = d->ps;
    }
    if (!known || believed.vb != d->vb || believed.vo != d->vo) {
        if (vk_shadow_pending_count) vk_shadow_flush();
        bench_command();
    }
    if (!known || believed.ib != d->ib || believed.io != d->io) {
        if (vk_shadow_pending_count) vk_shadow_flush();
        bench_command();
    }
    believed.known = 1; believed.pipe = d->pipe; believed.set = d->set; believed.vb = d->vb; believed.ib = d->ib; believed.vo = d->vo; believed.io = d->io;
#if BENCH_WITH_MDI
    if (!vk_mdi_draw(bench_mdi_on, d->program, 0, d->pipe, d->set, d->vb, d->vo, d->ib, d->io, d->indices, d->stride, d->vs, d->ps))
#endif
        vk_shadow_draw(1, d->program, 0, d->pipe, d->set, d->vb, d->vo, d->ib, d->io, d->indices, d->vs, d->ps, NO_GPU_VERTEX_WINDOW);
}

typedef enum { PATTERN_ALTERNATING_PROGRAMS, PATTERN_NEW_SET_EACH_DRAW, PATTERN_RUNS_OF_FIVE, PATTERN_RUNS_OF_TWO, PATTERN_RUNS_OF_TWENTY, PATTERN_COUNT } pattern;
static const char *const pattern_names[PATTERN_COUNT] = {
    "ungrouped: programs alternate", "ungrouped: new set each draw", "grouped: runs of 5", "worst case: runs of 2", "grouped: runs of 20"
};
static const unsigned pattern_run_length[PATTERN_COUNT] = { 1, 1, 5, 2, 20 };

static vk_eng_pipe programs[2];
static const VkPipeline program_pipes[2] = { (VkPipeline)(uintptr_t)0x2000, (VkPipeline)(uintptr_t)0x2010 };
static u8 *arena_memory;

static void begin_frame(void)
{
    s_batch.ucur = 0;
    ++s_dset_gen;
    believed.known = 0;
    s_ecs.descriptor_offsets[0] = s_ecs.descriptor_offsets[1] = ~0u;
    vk_shadow_pending_count = 0;
    draw_scope.finish = NULL;
    rsx_current_draw_scope = &draw_scope;
}

static void end_frame(void)
{
    if (draw_scope.finish) draw_scope.finish();
    draw_scope.finish = NULL;
}

static void run_frame(pattern which, unsigned frame)
{
    begin_frame();
    const unsigned run_length = pattern_run_length[which];
    for (unsigned i = 0; i < BENCH_FRAME_DRAWS; i++) {
        const unsigned run = i / run_length, within = i % run_length;
        const unsigned program_index = which == PATTERN_ALTERNATING_PROGRAMS ? i & 1u : 0u;
        const VkDeviceSize vs = (s_batch.ucur + BENCH_WINDOW_ALIGN - 1) / BENCH_WINDOW_ALIGN * BENCH_WINDOW_ALIGN;
        const VkDeviceSize ps = vs + BENCH_VS_WINDOW_BYTES + (BENCH_WINDOW_ALIGN - BENCH_VS_WINDOW_BYTES % BENCH_WINDOW_ALIGN) % BENCH_WINDOW_ALIGN;
        s_batch.ucur = ps + BENCH_PS_WINDOW_BYTES;
        const unsigned set_index = which == PATTERN_NEW_SET_EACH_DRAW ? (i & 1u) : (run & 1u);
        const bench_draw draw = {
            .program = &programs[program_index], .pipe = program_pipes[program_index],
            .set = (VkDescriptorSet)(uintptr_t)(0x6000 + 0x10 * set_index),
            .vb = (VkBuffer)(uintptr_t)0x5000, .ib = (VkBuffer)(uintptr_t)0x5010,
            .vo = 4096 + (VkDeviceSize)(which == PATTERN_NEW_SET_EACH_DRAW || which == PATTERN_ALTERNATING_PROGRAMS ? i : within) * 48u + (VkDeviceSize)run * 4096u,
            .io = 1024 + (VkDeviceSize)(which == PATTERN_NEW_SET_EACH_DRAW || which == PATTERN_ALTERNATING_PROGRAMS ? i : within) * 24u + (VkDeviceSize)run * 2048u,
            .indices = BENCH_INDICES, .stride = BENCH_VERTEX_STRIDE, .vs = (u32)vs, .ps = (u32)ps };
        bench_issue(&draw);
    }
    end_frame();
    (void)frame;
}

static double seconds_now(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
}

static int compare_doubles(const void *left, const void *right)
{
    const double a = *(const double *)left, b = *(const double *)right;
    return (a > b) - (a < b);
}

int main(int argc, char **argv)
{
    bench_mdi_on = argc > 1 && !strcmp(argv[1], "on");
    arena_memory = calloc(1, BENCH_ARENA_BYTES);
    assert(arena_memory);
    s_batch.rp_open = 1;
    s_batch.ualign = BENCH_WINDOW_ALIGN;
    s_batch.uarena = (vk_buffer){ (VkBuffer)(uintptr_t)0x1000, BENCH_ARENA_BYTES, arena_memory, 1 };
    s_vk.cmd = (VkCommandBuffer)(uintptr_t)0x10;
    s_g.pipe_layout = (VkPipelineLayout)(uintptr_t)0x30;
    s_e2.vs_bytes = BENCH_VS_WINDOW_BYTES;
    s_e2.ps_bytes = BENCH_PS_WINDOW_BYTES;
#if BENCH_WITH_MDI
    s_mdi.cap = VK_MDI_CAP_DEFAULT;
    s_mdi.min_group = VK_MDI_MIN_GROUP_DEFAULT;
    s_mdi.epoch = 1;
#endif
    for (unsigned p = 0; p < PATTERN_COUNT; p++) {
        double samples[BENCH_REPEATS];
        u64 commands = 0, groups = 0;
        for (unsigned repeat = 0; repeat < BENCH_REPEATS; repeat++) {
            memset(programs, 0, sizeof programs);
#if BENCH_WITH_MDI
            memset(&s_mdi.stats, 0, sizeof s_mdi.stats);
            ++s_mdi.epoch;
#endif
            bench_commands = 0;
            const double start = seconds_now();
            for (unsigned frame = 0; frame < BENCH_FRAMES; frame++) run_frame((pattern)p, frame);
            samples[repeat] = (seconds_now() - start) * 1e9 / ((double)BENCH_FRAMES * BENCH_FRAME_DRAWS);
            commands = bench_commands;
#if BENCH_WITH_MDI
            groups = s_mdi.stats.groups;
#endif
        }
        qsort(samples, BENCH_REPEATS, sizeof samples[0], compare_doubles);
        printf("%-32s %7.1f ns/draw (best %.1f)  %.3f commands/draw  %llu groups per run\n", pattern_names[p], samples[BENCH_REPEATS / 2],
               samples[0], (double)commands / ((double)BENCH_FRAMES * BENCH_FRAME_DRAWS), (unsigned long long)groups);
    }
    free(arena_memory);
    return 0;
}
