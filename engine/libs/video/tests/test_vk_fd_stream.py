#!/usr/bin/env python3
"""PS3_FD_STREAM's backend VERIFY on the host, no GPU.

The backend's own binds, token check, stream record, command catchers and
vk_fds_verify are cut out of rsx_vulkan_backend.c and compiled against stubs.
The whole body is a stand-in that records what a body would; it can be told to
record one offset or byte differently. So this proves the check is reached and
can fail, not that the real body agrees with the record.

    python3 test_vk_fd_stream.py          (cc and the Vulkan headers)
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

VIDEO = Path(__file__).resolve().parent.parent


def function(text, name):
    match = re.search(r"^static [^;{]*?\b%s\([^;{]*\{" % name, text, re.M)
    assert match, name
    return text[match.start():text.index("\n}\n", match.start()) + 3]


def struct_of(text, closing):
    end = text.index(closing) + len(closing)
    return text[text.rindex("\nstatic struct {", 0, end) + 1:end] + "\n"


def cut(backend):
    line = lambda start: re.search(r"^%s.*$" % re.escape(start), backend, re.M).group(0) + "\n"
    catchers = backend.index("typedef struct { u64 op;")
    capture = backend[catchers:backend.index("static void vk_fd_record(u32 vb, u32 vertex_count,", catchers)]
    verify = backend[backend.index("/* What a stream record leaves beside vk_fdstate"):
                     backend.index("/* 1: the fast record (or its check) took the draw */")]
    # the group flush is Switch code; the stand-in flush below must run here too
    stream_try = re.sub(r"#ifdef __SWITCH__\n([^\n]*vk_shadow_flush\(\);[^\n]*\n)#endif\n", r"\1", function(backend, "vk_fds_try"))
    verify = re.sub(r"#ifdef __SWITCH__\n([^\n]*vk_shadow_flush\(\);[^\n]*\n)#endif\n", r"\1", verify)
    return {
        "@SWITCHES@": line("static u32 s_vk_bind_epoch;") + line("static struct { int on, verify, two, stream; } s_fdb")
                      + line("#define VK_FD_BUMP"),
        "@TOKEN@": struct_of(backend, "} s_fdt;") + struct_of(backend, "} s_fdc;"),
        "@BINDS@": function(backend, "vk_eng_bind_targets") + function(backend, "vk_eng_bind_textures"),
        "@CHECK@": function(backend, "vk_eng_ub") + function(backend, "vk_fd_check"),
        "@CAPTURE@": capture,
        "@RECORD@": function(backend, "vk_fd_join_or_draw") + function(backend, "vk_fds_record") + verify
                    + stream_try,
    }


HARNESS = r"""
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8; typedef uint32_t u32; typedef uint64_t u64;
typedef u32 rsx_topology;
typedef struct { u32 a; } rsx_be_sampler_desc;
#define RSX_BE_MAX_COLOR_TARGETS 4
#define RSX_BE_MAX_TEXTURES 16
#define T249D_NOTE_DRAW(x) ((void)0)
#define VK_BST(k) ((void)0)
#define VK_OCCL_ARMED() 0
enum { VK_ENG_DEPTH = 1 };
#define BYTES 65536u

typedef struct { VkBuffer buf; VkDeviceSize size; void* ptr; } vk_buffer;
typedef struct { u32 entries; } vk_index_stage_cache;
static struct {
    VkDeviceSize vcur, icur, ucur, ualign; u64 merged, draws;
    vk_buffer varena, iarena, uarena, cgarena; int rp_open, recording; VkFramebuffer rp_fb; VkRenderPass rp_rp;
    u32 rp_w, rp_h, shadow_size; vk_index_stage_cache index_stage;
} s_batch;
static struct {
    VkBuffer vb, ib; VkDeviceSize vo, io; VkPipeline pipe; int valid; VkDescriptorSet set; u32 dyn[2];
} s_ecs;
static struct { u32 windows; } s_cm;
static struct { u32 nrt, rt[RSX_BE_MAX_COLOR_TARGETS], depth; } s_eng_bound;
static struct {
    u32 pipeline, vs_ranged, vs_bytes, ps_bytes, vs_first, tex_mask, tex[RSX_BE_MAX_TEXTURES];
    rsx_be_sampler_desc samp[RSX_BE_MAX_TEXTURES]; float bias_const, bias_slope;
} s_e2;
static struct { u32 ps_off; } s_g = { 256 };
static struct { u32 npend, take, dropped; } s_vkeg;
static struct { VkCommandBuffer cmd; VkPhysicalDevice phys; } s_vk;
static struct { int on; u64 t_rec, t_be; } s_mg;
static struct { u32 used; } s_batch_sets[2];
static struct { int phase; } s_rtd;
static u32 s_fif_cur, s_dset_gen = 7, s_eobj_gen = 9;
u64 g_eng_fds_be[10];
#define VK_BATCH_SETS 64u
static void (*pvkGetPhysicalDeviceProperties)(VkPhysicalDevice, VkPhysicalDeviceProperties*);
#define PFN(n) static PFN_##n p##n;
PFN(vkCmdBindDescriptorSets) PFN(vkCmdBindVertexBuffers) PFN(vkCmdBindIndexBuffer) PFN(vkCmdDrawIndexed) PFN(vkCmdDraw)
PFN(vkCmdBindPipeline) PFN(vkCmdSetViewport) PFN(vkCmdSetScissor) PFN(vkCmdSetStencilReference) PFN(vkCmdSetDepthBias)
PFN(vkCmdPipelineBarrier) PFN(vkCmdBeginRenderPass) PFN(vkCmdEndRenderPass) PFN(vkCmdWriteTimestamp) PFN(vkCmdPushConstants)
static void VKAPI_PTR no_bds(VkCommandBuffer c, VkPipelineBindPoint b, VkPipelineLayout l, uint32_t f, uint32_t n,
                             const VkDescriptorSet* s, uint32_t nd, const uint32_t* d) { (void)c;(void)b;(void)l;(void)f;(void)n;(void)s;(void)nd;(void)d; }
static void VKAPI_PTR no_bvb(VkCommandBuffer c, uint32_t f, uint32_t n, const VkBuffer* b, const VkDeviceSize* o) { (void)c;(void)f;(void)n;(void)b;(void)o; }
static void VKAPI_PTR no_bib(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkIndexType t) { (void)c;(void)b;(void)o;(void)t; }
static void VKAPI_PTR no_di(VkCommandBuffer c, uint32_t n, uint32_t i, uint32_t f, int32_t v, uint32_t fi) { (void)c;(void)n;(void)i;(void)f;(void)v;(void)fi; }

#define H(t, v) ((t)(uintptr_t)(v))
static void vk_staging_copy(void* d, const void* s, size_t n) { memcpy(d, s, n); }
static int vk_vb_get(u32 h, VkDeviceSize n, VkBuffer* b, VkDeviceSize* o) { (void)n; *b = H(VkBuffer, 0x400 + h); *o = 64; return 1; }
static void vk_stage_batched_vertices(const void* v, VkDeviceSize voff, u32 count, u32 stride, VkDeviceSize n)
{ (void)count; (void)stride; vk_staging_copy((u8*)s_batch.varena.ptr + voff, v, (size_t)n); }
static int g_submits, g_const_gpu;
static int vk_cg_active(void) { return g_const_gpu; }
static int vk_batch_reserve(VkDeviceSize v, VkDeviceSize i, VkDeviceSize u, VkDeviceSize* vo, VkDeviceSize* io, VkDeviceSize* uo)
{
    *vo = (s_batch.vcur + 15u) & ~(VkDeviceSize)15u; *io = (s_batch.icur + 3u) & ~(VkDeviceSize)3u;
    *uo = (s_batch.ucur + 255u) & ~(VkDeviceSize)255u;
    if (*uo + u > s_batch.uarena.size) { g_submits++; *uo = 0; }
    s_batch.vcur = *vo + v; s_batch.icur = *io + i; s_batch.ucur = *uo + u;
    return 0;
}
static u8 g_constants[768];
static int vk_eng_cwin(VkDeviceSize uoff, VkDeviceSize lead, VkDeviceSize ub, u32 epoch0, VkDeviceSize ucur0,
                       VkDeviceSize* ubase, VkDeviceSize* ps_dyn, int* vs_gpu)
{
    (void)epoch0; (void)ucur0;
    memcpy((u8*)s_batch.uarena.ptr + uoff, g_constants, (size_t)(ub - lead));
    *ubase = uoff - lead; *ps_dyn = uoff - lead + s_g.ps_off; *vs_gpu = 0; s_cm.windows++;
    return 0;
}
static VkDescriptorSet vk_cg_batch_set(int gpu) { return H(VkDescriptorSet, gpu ? 0x600 : 0x500); }
static int vk_postfx_aniso(void) { return 0; }
static void vk_eng_bind_descriptor_set(int known, int reuse, VkDescriptorSet set, const u32 dyn[2], VkDescriptorSet input)
{
    (void)known; (void)reuse; (void)input;
    if (s_ecs.set != set || s_ecs.dyn[0] != dyn[0] || s_ecs.dyn[1] != dyn[1])
        pvkCmdBindDescriptorSets(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, H(VkPipelineLayout, 1), 0, 1, &set, 2, dyn);
    s_ecs.set = set; s_ecs.dyn[0] = dyn[0]; s_ecs.dyn[1] = dyn[1];
}
static int vk_descriptor_reuse_on(void) { return 1; }
typedef struct { const void* program; u32 pipeline_id, width, height, color_targets, depth_object; int has_depth;
    const void* host_vertices; const u32* host_indices; VkBuffer persistent_indices; VkDeviceSize persistent_index_offset;
    u32 vertex_count, stride, element_count; } vk_occl_draw_desc;
typedef struct { int unused; } vk_eng_pipe;
static vk_eng_pipe s_epipe[4];
static void* vk_eng_get(u32 h, int kind) { (void)h; (void)kind; return NULL; }
static int vk_occl_draw_begin(const vk_occl_draw_desc* d) { (void)d; return -1; }
static void vk_occl_draw_end(int q) { (void)q; }
static u64 vk_mg_tsc(void) { return 0; }
static int vk_mg_on(void) { return 0; }
typedef struct { VkPipeline pipe; VkViewport vp; VkRect2D sc; u32 sref, d0, d1, stride; int bias, idx; float bc, bs;
    VkDescriptorSet set; VkBuffer vb, ib; VkDeviceSize vo; } vk_mg_draw;
static void vk_mg_note(const vk_mg_draw* d, int a, int b, int c) { (void)d; (void)a; (void)b; (void)c; }

@SWITCHES@
@TOKEN@
@BINDS@
@CHECK@
@CAPTURE@
/* an open group left by earlier draws: recording it takes uniform arena bytes */
static VkDeviceSize g_group_bytes;
static int g_group_swallowed;
static void vk_shadow_flush(void)
{
    if (!g_group_bytes) return;
    if (t_fdcap && !s_fdcap.fwd) g_group_swallowed++;
    s_batch.ucur += g_group_bytes; g_group_bytes = 0;
    pvkCmdDrawIndexed(s_vk.cmd, 3, 1, 0, 0, 0);
}
static void vk_fds_record(const void* vertices, u32 vertex_count, u32 stride, const u32* indices, u32 ib, u32 index_count,
                          VkDeviceSize ub, VkDeviceSize lead);

/* the whole body's stand-in; g_break: what it records unlike the fast record */
enum { AGREE, INDEX_OFFSET, CONSTANT_OFFSET, INDEX_BYTE, VERTEX_OFFSET, BREAKS };
static int g_break, g_body_runs;
static void vk_eng_draw_ex(rsx_topology topology, const void* vertices, VkBuffer pvb, VkDeviceSize pvo, u32 vertex_count,
                           u32 stride, const u32* indices, VkBuffer pib, VkDeviceSize pio, u32 index_count)
{
    (void)topology; (void)pvb; (void)pvo;
    VkDeviceSize voff, ioff, uoff, ubase, ps_dyn, ub, lead; int gpu;
    g_body_runs++;
    vk_eng_ub(&ub, &lead);
    vk_batch_reserve((VkDeviceSize)vertex_count * stride, indices ? index_count * 4u : 0, ub - lead, &voff, &ioff, &uoff);
    vk_stage_batched_vertices(vertices, voff, vertex_count, stride, (VkDeviceSize)vertex_count * stride);
    if (indices) vk_staging_copy((u8*)s_batch.iarena.ptr + ioff, indices, index_count * 4u);
    if (indices && g_break == INDEX_BYTE) ((u8*)s_batch.iarena.ptr)[ioff]++;
    vk_eng_cwin(uoff, lead, ub, 0, 0, &ubase, &ps_dyn, &gpu);
    s_batch.merged++;
    const VkBuffer vbuf = s_batch.varena.buf, ibuf = indices ? s_batch.iarena.buf : pib;
    const VkDeviceSize io = indices ? ioff : pio;
    const VkDeviceSize vbound = voff + (g_break == VERTEX_OFFSET ? 16u : 0u), ibound = io + (g_break == INDEX_OFFSET ? 4u : 0u);
    const u32 dyn[2] = { (u32)ubase + (g_break == CONSTANT_OFFSET ? 256u : 0u), (u32)ps_dyn };
    vk_eng_bind_descriptor_set(1, 1, s_fdt.set, dyn, VK_NULL_HANDLE);
    if (s_ecs.vb != vbuf || s_ecs.vo != vbound) pvkCmdBindVertexBuffers(s_vk.cmd, 0, 1, &vbuf, &vbound);
    if (s_ecs.ib != ibuf || s_ecs.io != ibound) pvkCmdBindIndexBuffer(s_vk.cmd, ibuf, ibound, VK_INDEX_TYPE_UINT32);
    s_ecs.vb = vbuf; s_ecs.vo = vbound; s_ecs.ib = ibuf; s_ecs.io = ibound;
    pvkCmdDrawIndexed(s_vk.cmd, index_count, 1, 0, 0, 0);
    s_batch.draws++;
    s_fdc.drawn = 1; s_fdc.cont = 1; s_fdc.known = 1; s_fdc.pipe = s_fdt.pipe; s_fdc.set = s_fdt.set;
    s_fdc.vp = s_fdt.vp; s_fdc.sc = s_fdt.sc; s_fdc.sref = s_fdt.sref; s_fdc.vb = vbuf; s_fdc.vo = vbound;
    s_fdc.ib = ibuf; s_fdc.io = ibound; s_fdc.icount = index_count;
}

@RECORD@

static int failures;
#define CHECK(c, what) do { if (!(c)) { failures++; printf("[FAIL] %s\n", what); } } while (0)

static const u32 k_targets[1] = { 3 }, k_textures[RSX_BE_MAX_TEXTURES] = { 5 };
static const rsx_be_sampler_desc k_samplers[RSX_BE_MAX_TEXTURES] = { { 1 } };

/* a draw left a token; in VERIFY the whole tail then binds the same things again
 * (the short tail of mode 1 binds nothing) */
static void token_then_binds(void)
{
    vk_eng_bind_targets(NULL, k_targets, 1, 2);
    vk_eng_bind_textures(NULL, k_textures, k_samplers, 1);
    s_fdt.valid = 1; s_fdt.epoch = s_vk_bind_epoch; s_fdt.pid = 1; s_fdt.topology = 4; s_fdt.stride = 16;
    s_fdt.dset_gen = s_dset_gen; s_fdt.eobj_gen = s_eobj_gen; s_fdt.vs_bytes = 512; s_fdt.ps_bytes = 64;
    s_fdt.sref = 1; s_fdt.pipe = H(VkPipeline, 0x100); s_fdt.rp = H(VkRenderPass, 0x200); s_fdt.fb = H(VkFramebuffer, 0x300);
    s_fdt.set = H(VkDescriptorSet, 0x500); s_fdt.ubuf = s_batch.uarena.buf; s_fdt.cgbuf = s_batch.cgarena.buf;
    s_ecs.valid = 1; s_ecs.pipe = s_fdt.pipe;
    if (s_fdb.stream < 2) return;
    vk_eng_bind_targets(NULL, k_targets, 1, 2);
    vk_eng_bind_textures(NULL, k_textures, k_samplers, 1);
}

static void draw(int mode, int how, int resident)
{
    static u8 vertices[64 * 16]; static u32 indices[96];
    for (u32 i = 0; i < sizeof vertices; i++) vertices[i] = (u8)i;
    for (u32 i = 0; i < 96; i++) indices[i] = i % 64;
    s_fdb.on = 1; s_fdb.stream = mode; g_break = how;
    token_then_binds();
    const int took = vk_fds_try(NULL, 4, vertices, 64, 16, resident ? NULL : indices, resident ? 7u : 0u, 96);
    CHECK(took == 1, "the token did not hold after binding the same things");
}

int main(void)
{
    static u8 va[BYTES], ia[BYTES], ua[BYTES];
    s_batch.varena = (vk_buffer){ H(VkBuffer, 1), BYTES, va };
    s_batch.iarena = (vk_buffer){ H(VkBuffer, 2), BYTES, ia };
    s_batch.uarena = (vk_buffer){ H(VkBuffer, 3), BYTES, ua };
    s_batch.ualign = 256; s_batch.shadow_size = 4096; s_batch.rp_open = s_batch.recording = 1;
    s_batch.rp_fb = H(VkFramebuffer, 0x300); s_batch.rp_rp = H(VkRenderPass, 0x200);
    s_e2.pipeline = 1; s_e2.vs_ranged = 1; s_e2.vs_bytes = 512; s_e2.ps_bytes = 64;
    for (u32 i = 0; i < sizeof g_constants; i++) g_constants[i] = (u8)(i * 7);
    pvkCmdBindDescriptorSets = no_bds; pvkCmdBindVertexBuffers = no_bvb;
    pvkCmdBindIndexBuffer = no_bib; pvkCmdDrawIndexed = no_di;

    for (int resident = 0; resident < 2; resident++) {
        draw(2, AGREE, resident);
        CHECK(g_eng_fds_be[8] == 1u + (u64)resident, "mode 2 did not reach the backend check");
        CHECK(g_eng_fds_be[7] == 0, "an agreeing body was reported");
    }
    CHECK(g_body_runs == 2, "the whole body did not record each checked draw");
    u64 diffs = 0;
    for (int how = INDEX_OFFSET; how < BREAKS; how++) {
        draw(2, how, 0);
        CHECK(g_eng_fds_be[7] == ++diffs, "a wrong recording went unreported");
    }
    const u64 checked = g_eng_fds_be[8];
    draw(1, AGREE, 0);
    CHECK(g_eng_fds_be[0] == 1 && g_eng_fds_be[8] == checked && g_body_runs == 2 + BREAKS - 1,
          "mode 1 records by itself");
    s_mg.on = 1;
    draw(2, AGREE, 0);
    CHECK(g_eng_fds_be[8] == checked, "a draw without a dry run counts as checked");

    /* the token still ends when a bind changes something */
    s_fdb.stream = 2;
    token_then_binds();
    const u32 other[RSX_BE_MAX_TEXTURES] = { 6 };
    vk_eng_bind_textures(NULL, other, k_samplers, 1);
    VkDeviceSize ub, lead;
    CHECK(vk_fd_check(4, 16, 1024, 384, &ub, &lead) == 2, "a changed texture left the token");

    /* a nearly full uniform arena: the group flush takes the room the draw needs */
    s_mg.on = 0;
    static u8 vertices[64 * 16]; static u32 indices[96];
    s_batch.ucur = 0;
    s_fdb.stream = 2; token_then_binds();
    s_batch.ucur = BYTES - 512; g_group_bytes = 512;
    u64 full = g_eng_fds_be[6], seen = g_eng_fds_be[8];
    g_submits = 0;
    CHECK(!vk_fds_try(NULL, 4, vertices, 64, 16, indices, 0, 96), "nearly full arena: the draw was taken");
    CHECK(g_eng_fds_be[6] == full + 1 && g_eng_fds_be[8] == seen, "nearly full arena: not refused for room");
    CHECK(g_submits == 0, "nearly full arena: the dry run submitted");
    CHECK(g_group_swallowed == 0, "nearly full arena: the group was recorded into the catchers");

    /* GPU constants: mode 1 leaves the draw to the whole body, mode 2 still checks it */
    g_const_gpu = 1;
    s_batch.ucur = 0;
    s_fdb.stream = 1; token_then_binds();
    const u64 records = g_eng_fds_be[0], refused = g_eng_fds_be[9];
    CHECK(!vk_fds_try(NULL, 4, vertices, 64, 16, indices, 0, 96), "GPU constants: mode 1 took the streamed short tail");
    CHECK(g_eng_fds_be[0] == records && g_eng_fds_be[9] == refused + 1, "GPU constants: not counted as their own refusal");
    s_fdb.stream = 2; token_then_binds();
    seen = g_eng_fds_be[8];
    CHECK(vk_fds_try(NULL, 4, vertices, 64, 16, indices, 0, 96) && g_eng_fds_be[8] == seen + 1, "GPU constants: mode 2 not checked");
    printf(failures ? "%d failure(s)\n" : "vk_fd_stream: all checks passed\n", failures);
    return failures != 0;
}
"""


def main():
    backend = (VIDEO / "rsx_vulkan_backend.c").read_text()
    source = HARNESS
    for marker, text in cut(backend).items():
        source = source.replace(marker, text)
    with tempfile.TemporaryDirectory() as temp:
        c, binary = Path(temp) / "harness.c", Path(temp) / "harness"
        c.write_text(source)
        built = subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-w", "-Werror=implicit-function-declaration",
                                "-fsanitize=address,undefined", str(c), "-o", str(binary)], capture_output=True, text=True)
        if built.returncode:
            print(built.stderr[-4000:])
            return 1
        ran = subprocess.run([str(binary)], capture_output=True, text=True)
        print(ran.stdout, end="")
        print("\n".join(ran.stderr.splitlines()[-12:]))
        return ran.returncode


if __name__ == "__main__":
    sys.exit(main())
