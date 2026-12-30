/* Feed the real shadow-list backend a ready pipeline and resident geometry. Compare
 * both recording modes with single-object draws, including a depth EQUAL pass. */
#include "mdi_test_vk.h"
#include "rsx_draw_engine.h"
#include "vk_shadow_spirv.h"

static u32 direct_calls, indirect_calls;
static u32 pipelines, descriptors, vb_binds, ib_binds;
static void draw_single(VkCommandBuffer cmd, u32 count, u32 instances, u32 first, s32 vertex, u32 base)
{
    ++direct_calls;
    vkCmdDrawIndexed(cmd, count, instances, first, vertex, base);
}
static void draw_packet(VkCommandBuffer cmd, VkBuffer buf, VkDeviceSize offset, u32 count, u32 stride)
{
    ++indirect_calls;
    vkCmdDrawIndexedIndirect(cmd, buf, offset, count, stride);
}
#define pvkCmdDrawIndexed draw_single
#define pvkCmdDrawIndexedIndirect draw_packet
#define pvkCmdBindDescriptorSets(...) (++descriptors, vkCmdBindDescriptorSets(__VA_ARGS__))
#define pvkCmdBindPipeline(...) (++pipelines, vkCmdBindPipeline(__VA_ARGS__))
#define pvkCmdBindVertexBuffers(...) (++vb_binds, vkCmdBindVertexBuffers(__VA_ARGS__))
#define pvkCmdBindIndexBuffer(...) (++ib_binds, vkCmdBindIndexBuffer(__VA_ARGS__))
#include "vk_shadow_indirect.h"
#include "vk_shadow_packets.inc"
#include "vk_shadow_shared.h"
#include "vk_shadow_rebind.h"

enum { VK_SHADOW_VS_BYTES = MDI_RIG_VS_WINDOW_BYTES, VS_STRIDE = 34 * 256, N = 64,
       PS_OFFSET = N * VS_STRIDE, PACK_START = PS_OFFSET + 256, PIXELS = MDI_RIG_IMAGE_SIZE * MDI_RIG_IMAGE_SIZE * 4 };

typedef struct { u32 a, b; } vk_sc_key;
typedef struct { const u32 *w; size_t n; } vk_sc_mem_ent;
typedef struct { shadow_rows layout; } shadow_data;
typedef struct {
    int sblend, fbf_in, fbf_mask, key_ok;
    vk_sc_key key[1];
    shadow_data *shadow;
} vk_eng_pipe;
static shadow_data variant, shared;
static vk_eng_pipe s_epipe[1] = {{ .key_ok = 1, .shadow = &variant }};
static vk_sc_mem_ent cached;
static const vk_sc_mem_ent *vk_sc_mem_get(vk_sc_key key) { (void)key; return &cached; }
static struct {
    VkCommandBuffer cmd;
    vk_sl_indirect shadow_indirect;
    vk_sl_shared shadow_shared;
    vk_sl_rebind shadow_rebind;
} s_vk;
static struct { int on, verify; } s_fdb = { 1, 0 };
static struct { u32 pid, vs_gpu, vs_bytes; VkPipeline pipe; VkDescriptorSet set; } s_fdt;
static struct { u32 descriptor_valid, descriptor_generation, descriptor_offsets[2]; VkCommandBuffer descriptor_cmd;
                VkDescriptorSet descriptor_set; VkBuffer vb, ib; } s_ecs;
static struct { VkDeviceSize ucur, ualign; u32 merged, draws;
                struct { VkDeviceSize size; VkBuffer buf; void *ptr; } uarena; } s_batch;
static struct { struct { VkBuffer buf; } chunk[5]; struct { u32 chunk; } ent[2]; u32 nchunks; } s_vb;
static struct { VkPipelineLayout pipe_layout; } s_g;
static struct { float bias_const, bias_slope; } s_e2;
static u32 s_dset_gen;
static VkPipeline instanced, shared_pipeline;
static u8 engine_constants[VK_SHADOW_VS_BYTES];
static const void *vk_shadow_engine_row(u32 r) { return engine_constants + 16 * r; }
static int vk_cg_active(void) { return 0; }
static int query_active;
static int vk_sl_occlusion_armed(void) { return query_active; }
static int vk_mdi_on(void) { return 0; }
static int vk_shadow_allowed(void) { return 1; }
static void vk_shadow_flush(void) {}
static int vk_fd_check(rsx_topology t, u32 stride, VkDeviceSize x, VkDeviceSize y, VkDeviceSize *a, VkDeviceSize *b)
{
    (void)x; (void)y; (void)a; (void)b;
    return t != RSX_TOPOLOGY_TRIANGLES || stride != MDI_RIG_VERTEX_STRIDE;
}
static VkPipeline vk_shadow_variant(vk_eng_pipe *p, unsigned topo, VkPipeline original)
{
    assert(p == s_epipe && topo == RSX_TOPOLOGY_TRIANGLES - 1 && original == s_fdt.pipe);
    return instanced;
}
static VkPipeline vk_shadow_shared_variant(vk_eng_pipe *p, unsigned topo, VkPipeline original, const shadow_rows **out)
{
    assert(p == s_epipe && topo == RSX_TOPOLOGY_TRIANGLES - 1 && original == s_fdt.pipe);
    if (shared_pipeline) *out = &shared.layout;
    return shared_pipeline;
}
static int vk_vb_get(u32 i, u32 bytes, VkBuffer *buf, VkDeviceSize *off)
{
    (void)i; (void)bytes; (void)buf; (void)off;
    abort(); /* The fixture supplies the resolved placements. */
}
#include "vk_shadow_list.inc"

static void check_shader_guards(void)
{
    /* A direct draw always starts with DrawIndex=0. An indirect group does not. */
    const u32 draw_id[] = {0,0,0,0,0, (4u<<16)|71u, 3, 11, 4426};
    const u32 vertex_id[] = {0,0,0,0,0, (5u<<16)|72u, 3, 0, 11, 42};
    const u32 truncated[] = {0,0,0,0,0, (4u<<16)|71u, 3, 11};
    const vk_sc_mem_ent bad[] = {{draw_id, 9}, {vertex_id, 10}, {truncated, 8}};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
        cached = bad[i];
        ++s_epipe[0].key[0].a;
        s_vk.shadow_indirect.mode = 0;
        assert(!!vk_sl_reads_draw_index(s_epipe) == (i != 0));
        s_vk.shadow_indirect.mode = 1;
        assert(vk_sl_reads_draw_index(s_epipe));
    }
    s_vk.shadow_indirect.mode = 0;
    ++s_epipe[0].key[0].a;
}

static void check_packing(void)
{
    u32 matrices[64][16];
    const u32* inputs[64];
    for (unsigned i = 0; i < sizeof engine_constants; ++i) engine_constants[i] = (u8)(i * 13 + i / 27);
    for (unsigned i = 0; i < 64; ++i) {
        inputs[i] = matrices[i];
        for (unsigned w = 0; w < 16; ++w) matrices[i][w] = 0x7f800012u ^ (i * 177u + w * 16777619u);
    }
    u8 bytes[16 * (60 + 4 * 64) + 32];
    for (unsigned common = 1; common <= 60; ++common) {
        shadow_rows ordinary = {.count = common + 4};
        shadow_rows combined = {.count = common + 4};
        for (unsigned j = 0; j < common; ++j) {
            combined.source[j] = j == 0 ? 513 : j == 1 ? 512 : j;
            ordinary.source[j ? j+4 : 0] = combined.source[j];
        }
        for (unsigned j = 0; j < 4; ++j) {
            combined.source[common+j] = 256+j;
            ordinary.source[j+1] = 259-j;
        }
        for (unsigned n = 1; n <= 64; ++n) {
            const rsx_be_shadow_group group = {.instances = n, .matrices = inputs};
            const unsigned size = 16 * (common + n * 4);
            memset(bytes, 0x9d, sizeof bytes);
            u8* out = bytes + 16;
            vk_sl_pack_shared(out, &combined, &group);
            assert(vk_sl_check_shared(out, &ordinary, &group));
            for (unsigned i = 0; i < 16; ++i) assert(bytes[i] == 0x9d && out[size+i] == 0x9d);
            for (unsigned r = 0; r < common; ++r)
                assert(!memcmp(out+16*r, engine_constants+16*combined.source[r], 16));
            for (unsigned m = 0; m < n; ++m) for (unsigned w = 0; w < 16; ++w) {
                u32 actual;
                memcpy(&actual, out + 16*common + 64*m + 4*w, 4);
                assert(actual == __builtin_bswap32(matrices[m][w]));
            }
            if (n == 8 && (common == 1 || common == 60)) {
                for (unsigned j = 0; j < size; ++j) {
                    out[j] ^= 0x40;
                    assert(!vk_sl_check_shared(out, &ordinary, &group));
                    out[j] ^= 0x40;
                }
            }
        }
    }
}

static u32 *read_words(const char *file, size_t *count)
{
    FILE *f = fopen(file, "rb");
    assert(f && !fseek(f, 0, SEEK_END));
    const long bytes = ftell(f);
    assert(bytes > 0 && bytes % 4 == 0);
    rewind(f);
    u32 *data = malloc(bytes);
    assert(data && fread(data, 1, bytes, f) == (size_t)bytes);
    fclose(f);
    *count = bytes / 4;
    return data;
}

typedef struct {
    rsx_be_shadow_group group;
    rsx_be_shadow_draw draws[N];
    u32 matrices[N][16];
    const u32 *pointers[N];
} scene;

static void prepare(mdi_rig *g, scene *s, unsigned commands, unsigned copies)
{
    assert(commands * copies <= N);
    s->group = (rsx_be_shadow_group){.topology = RSX_TOPOLOGY_TRIANGLES, .stride = MDI_RIG_VERTEX_STRIDE,
        .index_buffer = 1, .vertex_buffer = 0, .matrices = s->pointers, .draws = s->draws,
        .instances = commands * copies, .draw_count = commands};
    for (unsigned i = 0; i < commands; i++) {
        unsigned vertex = 4 * (1 + (i*37) % N), first = 8 * (N-i);
        unsigned count = (i & 1) ? 6 : 3;
        float z = (float)i / (N * 2);
        const float xy[4][4] = {{0,0,z,0}, {1,0,z,0}, {1,1,z,0}, {0,1,z,0}};
        const u32 idx[6] = {0,1,2,2,3,0};
        memcpy((float *)g->vertices.mapped + 4*vertex, xy, sizeof xy);
        memcpy((u32 *)g->indices.mapped + first, idx, sizeof idx);
        s->draws[i] = (rsx_be_shadow_draw){.index_count=count, .vertex_offset=(s32)vertex, .first_index=first,
                                          .instances=copies, .first_instance=i*copies};
    }
    for (unsigned i = 0; i < s->group.instances; ++i) {
        float *row = (float *)((u8 *)g->arena.mapped + VS_STRIDE*i);
        row[19*4] = row[19*4+1] = .1875f;
        row[512*4] = row[512*4+1] = 1.0f;
        row[513*4] = row[513*4+1] = .03125f;
        row[256*4] = -.99f + (i%8)*.25f;
        row[256*4+1] = -.99f + (i/8)*.25f;
        row[257*4] = (i+1.f)/65.f;
        row[257*4+1] = .5f;
        row[258*4] = .25f;
        row[259*4] = .1f + i*.01f;
        for (u32 j=0; j<16; j++) {
            u32 word;
            memcpy(&word, row + 256*4+j, 4);
            s->matrices[i][j] = __builtin_bswap32(word);
        }
        s->pointers[i] = s->matrices[i];
    }
    memcpy(engine_constants, g->arena.mapped, sizeof engine_constants);
    ((float *)((u8 *)g->arena.mapped + PS_OFFSET))[1] = .125f;
}

static void plain(mdi_rig *g, const scene *s, VkPipeline pipeline)
{
    const VkDeviceSize zero = 0;
    vkCmdBindPipeline(g->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindVertexBuffers(g->cmd, 0, 1, &g->vertices.buffer, &zero);
    vkCmdBindIndexBuffer(g->cmd, g->indices.buffer, 0, VK_INDEX_TYPE_UINT32);
    for (u32 c = 0; c < s->group.draw_count; ++c) {
        const rsx_be_shadow_draw *d = &s->draws[c];
        for (u32 i = 0; i < d->instances; ++i) {
            const u32 offsets[2] = {(d->first_instance+i)*VS_STRIDE, PS_OFFSET};
            vkCmdBindDescriptorSets(g->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->layout1, 0, 1, &g->set0, 2, offsets);
            vkCmdDrawIndexed(g->cmd, d->index_count, 1, d->first_index, d->vertex_offset, 0);
        }
    }
}

static void setup_group(mdi_rig *g, const char *mode, VkPipeline pipeline)
{
    VkPhysicalDeviceFeatures available, requested = {0};
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceFeatures(g->physical, &available);
    vkGetPhysicalDeviceProperties(g->physical, &props);
    s_vk.shadow_indirect = vk_sl_indirect_configure(mode, &available, props.limits.maxDrawIndirectCount, &requested);
    s_vk.cmd = g->cmd;
    s_g.pipe_layout = g->layout1;
    s_fdt.set = g->set0;
    s_fdt.pid = 1;
    s_fdt.vs_bytes = VK_SHADOW_VS_BYTES;
    s_ecs.descriptor_valid = 1;
    s_ecs.descriptor_cmd = g->cmd;
    s_ecs.descriptor_set = g->set0;
    s_ecs.descriptor_offsets[1] = PS_OFFSET;
    s_vb.chunk[0].buf = g->vertices.buffer;
    s_vb.chunk[1].buf = g->indices.buffer;
    s_vb.nchunks = 2;
    s_batch.uarena.size = MDI_RIG_ARENA_BYTES;
    s_batch.uarena.buf = g->arena.buffer;
    s_batch.uarena.ptr = g->arena.mapped;
    s_batch.ualign = MDI_RIG_WINDOW_ALIGN;
    s_batch.ucur = PACK_START;
    s_batch.draws = s_batch.merged = 0;
    instanced = pipeline;
    direct_calls = indirect_calls = 0;
    pipelines = descriptors = vb_binds = ib_binds = 0;
}

static void grouped(mdi_rig *g, const scene *s, const char *mode, VkPipeline pipeline)
{
    setup_group(g, mode, pipeline);
    if (s_vk.shadow_shared.mode && shared_pipeline && s->group.instances == 64) {
        const unsigned saved = variant.layout.count;
        variant.layout.count = shared.layout.count = 64;
        assert(s_vk_shadow_ops.room(NULL, s->group.topology, s->group.stride) == 64);
        shared.layout.count = 3;
        assert(s_vk_shadow_ops.room(NULL, s->group.topology, s->group.stride) == 8);
        variant.layout.count = shared.layout.count = saved;
    }
    rsx_be_shadow_group invalid = s->group;
    invalid.draw_count = 0;
    assert(!s_vk_shadow_ops.group(NULL, &invalid));
    invalid.draw_count = invalid.instances + 1;
    assert(!s_vk_shadow_ops.group(NULL, &invalid));
    query_active = 1;
    assert(!s_vk_shadow_ops.group(NULL, &s->group));
    query_active = 0;
    ++s_dset_gen;
    assert(!s_vk_shadow_ops.group(NULL, &s->group));
    --s_dset_gen;
    assert(!direct_calls && !indirect_calls && s_batch.ucur == PACK_START && !s_batch.draws && !s_batch.merged);
    assert(s_vk_shadow_ops.group(NULL, &s->group));
    int packet = mode[0] != '0' && s->group.draw_count >= 3;
    assert(indirect_calls == (unsigned)packet && direct_calls == (packet ? 0u : s->group.draw_count));
    assert(pipelines == 2 && descriptors == 2 && vb_binds == 1 && ib_binds == 1);
    assert(s_batch.draws == s->group.instances && s_batch.merged == s->group.instances);
    assert(!s_vk.shadow_indirect.differ);
    assert(s_vk.shadow_indirect.compared == (packet && mode[0] == '2' ? s->group.draw_count : 0));
    const unsigned packed = s_vk.shadow_shared.mode && shared_pipeline;
    const unsigned rows = variant.layout.count;
    const unsigned saved = packed ? (rows - 4) * (s->group.instances - 1) : 0;
    assert(s_vk.shadow_shared.groups == packed && s_vk.shadow_shared.saved == saved);
    assert(s_vk.shadow_shared.instances == (packed ? s->group.instances : 0));
    assert(s_vk.shadow_shared.fallback == (unsigned)(s_vk.shadow_shared.mode && !shared_pipeline));
    assert(s_vk.shadow_shared.compared == (unsigned)(packed && s_vk.shadow_shared.mode == 2));
    assert(!s_vk.shadow_shared.differ);
    assert(s_batch.ucur == PACK_START + 16 * (rows * s->group.instances - saved)
            + (packet ? s->group.draw_count * 20 : 0));
}

static void drop_buffer(mdi_rig *g, mdi_rig_buffer *b)
{
    vkUnmapMemory(g->device, b->memory);
    vkDestroyBuffer(g->device, b->buffer, NULL);
    vkFreeMemory(g->device, b->memory, NULL);
}

static void close_rig(mdi_rig *g)
{
    vkDestroyCommandPool(g->device, g->pool, NULL);
    vkDestroyDescriptorPool(g->device, g->descriptor_pool, NULL);
    vkDestroyPipelineLayout(g->device, g->layout1, NULL);
    vkDestroyDescriptorSetLayout(g->device, g->set0_layout, NULL);
    while (g->module_count) vkDestroyShaderModule(g->device, g->modules[--g->module_count], NULL);
    vkDestroyFramebuffer(g->device, g->framebuffer, NULL);
    vkDestroyRenderPass(g->device, g->render_pass, NULL);
    vkDestroyImageView(g->device, g->view, NULL);
    vkDestroyImageView(g->device, g->depth_view, NULL);
    vkDestroyImage(g->device, g->image, NULL);
    vkDestroyImage(g->device, g->depth_image, NULL);
    vkFreeMemory(g->device, g->image_memory, NULL);
    vkFreeMemory(g->device, g->depth_memory, NULL);
    drop_buffer(g, &g->indices);
    drop_buffer(g, &g->vertices);
    drop_buffer(g, &g->arena);
    drop_buffer(g, &g->readback);
    vkDestroyDevice(g->device, NULL);
}

#include "shadow_rebind_fixture.inc"

void check_shadow_variants(mdi_rig *g, VkShaderModule fs, VkPipeline original, const u32 *words, size_t count);
static void exercise(mdi_rig *g, const u32 *packed, size_t length, const u32 *frag, size_t fn)
{
    VkShaderModule orig = mdi_rig_make_module(g, cached.w, cached.n);
    VkShaderModule vs = mdi_rig_make_module(g, packed, length);
    size_t sc;
    u32 *words = shadow_shared_spirv(cached.w, cached.n, &shared.layout, &sc);
    assert(words && sc && shared.layout.count == variant.layout.count);
    VkShaderModule list_vs = mdi_rig_make_module(g, words, sc);
    free(words);
    VkShaderModule fs = mdi_rig_make_module(g, frag, fn);
    mdi_rig_pipeline_state less = {1,1,VK_COMPARE_OP_LESS,15}, depth = {1,1,VK_COMPARE_OP_LESS,0},
                           equal = {1,0,VK_COMPARE_OP_EQUAL,15};
    s_fdt.pipe = mdi_rig_make_pipeline_with_state(g, orig, fs, g->layout1, less);
    check_shadow_variants(g, fs, s_fdt.pipe, cached.w, cached.n);
    VkPipeline prepass = mdi_rig_make_pipeline_with_state(g, orig, fs, g->layout1, depth);
    VkPipeline colours = mdi_rig_make_pipeline_with_state(g, vs, fs, g->layout1, less);
    VkPipeline compare = mdi_rig_make_pipeline_with_state(g, vs, fs, g->layout1, equal);
    VkPipeline list_colours = mdi_rig_make_pipeline_with_state(g, list_vs, fs, g->layout1, less);
    VkPipeline list_compare = mdi_rig_make_pipeline_with_state(g, list_vs, fs, g->layout1, equal);
    const unsigned sizes[][2] = {{1,1}, {2,3}, {3,2}, {7,4}, {31,2}, {64,1}};
    u8 expected[PIXELS], actual[PIXELS];
    scene s = {0};
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        prepare(g, &s, sizes[i][0], sizes[i][1]);
        mdi_rig_begin_pass(g);
        plain(g, &s, s_fdt.pipe);
        mdi_rig_end_pass_and_read(g, expected);
        assert(mdi_rig_distinct_colours(expected) >= s.group.instances + 1);
        for (const char *mode = "012"; *mode; ++mode) {
            const char flag[2] = { *mode, 0 };
            for (unsigned pack = 0; pack <= 3; ++pack) for (int z = 0; z < 2; ++z) {
                s_vk.shadow_shared = (vk_sl_shared){ .mode = pack == 3 ? 1 : pack };
                shared_pipeline = pack == 3 ? VK_NULL_HANDLE : z ? list_compare : list_colours;
                mdi_rig_begin_pass(g);
                if (z) plain(g, &s, prepass);
                grouped(g, &s, flag, z ? compare : colours);
                mdi_rig_end_pass_and_read(g, actual);
                assert(!mdi_rig_differing_pixels(expected, actual));
            }
        }
        if (sizes[i][0] >= 3) {
            /* A wrong shared slot must be rejected before issuing any command. */
            shared_pipeline = list_colours;
            s_vk.shadow_shared = (vk_sl_shared){ .mode = 2 };
            const uint16_t old = shared.layout.source[0];
            shared.layout.source[0] = shared.layout.source[1];
            mdi_rig_begin_pass(g);
            s_batch.ucur = PACK_START;
            s_batch.draws = s_batch.merged = direct_calls = indirect_calls = 0;
            assert(!s_vk_shadow_ops.group(NULL, &s.group));
            assert(s_vk.shadow_shared.compared == 1 && s_vk.shadow_shared.differ == 1 && !s_vk.shadow_shared.groups);
            assert(!direct_calls && !indirect_calls && s_batch.ucur == PACK_START && !s_batch.draws && !s_batch.merged);
            plain(g, &s, s_fdt.pipe);
            mdi_rig_end_pass_and_read(g, actual);
            assert(!mdi_rig_differing_pixels(expected, actual));
            s_vk.shadow_shared = (vk_sl_shared){ .mode = 1 };
            mdi_rig_begin_pass(g);
            grouped(g, &s, "1", colours);
            mdi_rig_end_pass_and_read(g, actual);
            assert(mdi_rig_differing_pixels(expected, actual));
            shared.layout.source[0] = old;
            s_vk.shadow_shared = (vk_sl_shared){ .mode = 1 };
            s.draws[1].first_instance = 0;
            mdi_rig_begin_pass(g);
            grouped(g, &s, "1", colours);
            mdi_rig_end_pass_and_read(g, actual);
            assert(mdi_rig_differing_pixels(expected, actual));
        }
    }
    check_rebinds(g, prepass, colours, compare, list_colours, list_compare);
    shared_pipeline = VK_NULL_HANDLE;
    s_vk.shadow_shared = (vk_sl_shared){0};
    vkDestroyPipeline(g->device, list_colours, NULL);
    vkDestroyPipeline(g->device, list_compare, NULL);
    vkDestroyPipeline(g->device, compare, NULL);
    vkDestroyPipeline(g->device, colours, NULL);
    vkDestroyPipeline(g->device, prepass, NULL);
    vkDestroyPipeline(g->device, s_fdt.pipe, NULL);
}

int main(int argc, char **argv)
{
    assert(argc == 4);
    const char *invalid[] = { NULL, "", "0", "11", "2x", "true", "-1", "3" };
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        assert(!vk_sl_shared_configure(invalid[i]).mode);
        assert(!vk_sl_rebind_configure(invalid[i]).enabled);
    }
    assert(!vk_sl_rebind_configure("2").enabled && vk_sl_rebind_configure("1").enabled);
    assert(vk_sl_shared_configure("1").mode == 1 && vk_sl_shared_configure("2").mode == 2);
    check_shader_guards();
    check_packing();
    size_t fn, packed_length;
    u32 *orig = read_words(argv[1], &cached.n), *frag = read_words(argv[2], &fn);
    cached.w = orig;
    u32 *packed = shadow_instance_spirv(cached.w, cached.n, &variant.layout, &packed_length);
    assert(packed && variant.layout.count && variant.layout.count <= 8);
    FILE *out = fopen(argv[3], "wb");
    assert(out && fwrite(packed, 4, packed_length, out) == packed_length && !fclose(out));
    VkInstance instance = mdi_rig_instance();
    unsigned ran = 0;
    for (unsigned i = 0;; i++) {
        VkPhysicalDeviceProperties props;
        unsigned total;
        VkPhysicalDevice physical = mdi_rig_enumerate(i, instance, &props, &total);
        if (!physical) break;
        mdi_rig rig;
        if (!mdi_rig_open(&rig, physical)) continue;
        exercise(&rig, packed, packed_length, frag, fn);
        printf("PASS %s: 163 colour and depth checks, ordered ties, binding transitions and validation fallbacks\n", props.deviceName);
        close_rig(&rig);
        ran++;
    }
    vkDestroyInstance(instance, NULL);
    free(orig); free(frag); free(packed);
    return ran ? 0 : 3;
}
