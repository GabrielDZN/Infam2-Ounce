/*
 * ps3recomp - (rnd1) PS3RECOMP_ENG_DELTA: the delta draw engine must hand the
 * backend exactly what the whole way hands it.
 *
 * One deterministic stream of frames -- material changes, runs of draws that
 * change only their transform constants, the same mesh drawn again, a
 * fragment program patched in guest memory, vertex bytes rewritten, clears,
 * a target switch, depth bounds, the shader control and user clip registers,
 * identical re-writes -- through the engine against a backend that logs every
 * call that changes or reads GPU state (pure queries such as surface_view and
 * vbuf_prefetch are not logged: the delta path legitimately skips them).
 * (fastdraw) The binds and sets are not logged as calls: they only change the
 * state the backend holds, and each draw logs that whole state with its own
 * arguments -- PS3RECOMP_ENG_FASTDRAW leaves out the binds that would send
 * what the backend holds already, so a call log would differ while what every
 * draw draws with is the same. Creates, uploads, releases, snapshots, clears,
 * presents and readbacks are still logged as calls.
 *
 * Run it three times with the same arguments, under PS3RECOMP_ENG_DELTA=0,
 * =1, and =1 with PS3RECOMP_ENG_DELTA_VERIFY=1 (and PS3RECOMP_ENG_DELTA_STATS=1
 * for the counters): the three logs must be byte-identical, and the verify
 * run must print no [delta-verify] line. Usage: test_rsx_draw_delta <log>.
 */
#include "ps3emu/ps3_ftrace.h"
#include "ps3emu/ps3_settings.h"
#include "ps3emu/ps3_toggles.h"
#include "rsx_draw_engine.h"
#include "rsx_primitives.h"
#include "rsx_test_programs.h"

#include <stdarg.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

/* ---- guest memory ------------------------------------------------------- */
#define GUEST_BYTES     (16u << 20)
#define GUEST_LOCAL_EA  (8u << 20)

u8* vm_base;
u32 ppu_vm_size;
volatile u32 g_gcm_xlate_gen = 1;

u32 cellGcmResolveLocated(int local, u32 offset) { return local ? GUEST_LOCAL_EA + offset : offset; }
u32 cellGcmResolveIO(u32 offset) { return offset < GUEST_LOCAL_EA ? offset : 0; }

/* ---- the recording backend --------------------------------------------- */
static char* s_log;
static size_t s_len, s_cap;
static u32 s_next = 1;
static int s_bench;   /* DELTA_BENCH=<frames>: no log, that many frames (timing only) */
static int s_steady;   /* DELTA_STEADY=1 (with DELTA_BENCH): no random events, only repeated draws with new constants (timing only) */
static int s_pair_stress;   /* DELTA_PAIR_STRESS=1: the meshes' vertex and index bytes change, and change back, between repeated draws */

static void logf_(const char* fmt, ...)
{
    if (s_bench) return;
    if (s_cap - s_len < 512) {
        s_cap = s_cap ? s_cap * 2 : (1u << 20);
        s_log = (char*)realloc(s_log, s_cap);
        if (!s_log) { printf("[FAIL] out of memory\n"); exit(2); }
    }
    va_list ap;
    va_start(ap, fmt);
    const int k = vsnprintf(s_log + s_len, s_cap - s_len, fmt, ap);
    va_end(ap);
    if (k > 0) s_len += (size_t)k;
}
static u64 h64(const void* p, size_t n)
{
    const u8* b = (const u8*)p;
    u64 h = 1469598103934665603ull;
    for (size_t i = 0; b && i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}
static u32 fbits(float f) { u32 u; memcpy(&u, &f, 4); return u; }

/* the arguments (hashes) are only computed when logging */
#define LOGF(...) do { if (!s_bench) logf_(__VA_ARGS__); } while (0)

static int  r_init(void* u, u32 w, u32 h) { (void)u; LOGF("init %u %u\n", w, h); return 0; }
static void r_shutdown(void* u) { (void)u; }
static void r_submit(void* u, u32 reason) { (void)u; LOGF("submit %u\n", reason); }
/* DELTA_TEXINCR_RECYCLE=1: a released handle is handed out again to the next texture, as a backend's object table does.
 * =2: a hostile table, whose handles come from a pool of four, so that a handle seen again says nothing about the texture. */
#define HOSTILE_HANDLE_BASE  0x7000u
#define HOSTILE_HANDLE_COUNT 4u
static int s_recycle_handles;
static u32 s_free_handles[512];
static u32 s_free_handle_count;
static u32 s_hostile_handle_counter;
static u32 texture_handle_new(void)
{
    if (s_recycle_handles == 2) return HOSTILE_HANDLE_BASE + s_hostile_handle_counter++ % HOSTILE_HANDLE_COUNT;
    if (s_recycle_handles && s_free_handle_count) return s_free_handles[--s_free_handle_count];
    return s_next++;
}
/* DELTA_TEXINCR_UPLOAD_FAIL=1: every fifth texture the engine asks for is refused, as a backend out of memory refuses it */
#define UPLOAD_FAILURE_PERIOD 5u
static int s_upload_failures;
static u32 s_texture_create_calls;
static u32  r_tex_create(void* u, rsx_be_format f, u32 w, u32 h, u32 mips, u32 faces, u32 remap, u32 rf)
{ (void)u;
  if (s_upload_failures && ++s_texture_create_calls % UPLOAD_FAILURE_PERIOD == 0) { LOGF("tex_create refused %ux%u\n", w, h); return 0; }
  const u32 hd = texture_handle_new(); LOGF("tex_create h%u fmt %d %ux%u mips %u faces %u remap %X rf %X\n", hd, (int)f, w, h, mips, faces, remap, rf); return hd; }
static void r_tex_upload(void* u, u32 t, u32 face, u32 mip, u32 w, u32 h, const void* src, u32 row, u32 rows)
{ (void)u; LOGF("tex_upload h%u %u/%u %ux%u %016llX\n", t, face, mip, w, h, (unsigned long long)h64(src, (size_t)row * rows)); }
static void r_release(void* u, u32 hd)
{
    (void)u;
    LOGF("release h%u\n", hd);
    if (s_recycle_handles == 1 && s_free_handle_count < sizeof s_free_handles / sizeof s_free_handles[0]) s_free_handles[s_free_handle_count++] = hd;
}
static u32  r_color_create(void* u, rsx_be_format f, u32 w, u32 h, const void* seed, u32 row)
{ (void)u; const u32 hd = s_next++; LOGF("color_create h%u fmt %d %ux%u seed %d\n", hd, (int)f, w, h, seed != NULL); (void)row; return hd; }
/* a pure query: a stable view per (surface, remap, format), not logged */
static struct { u32 s, r, f, v; } s_views[256];
static u32 r_surface_view(void* u, u32 s, u32 remap, u32 f)
{
    (void)u;
    for (u32 i = 0; i < 256; i++) if (s_views[i].v && s_views[i].s == s && s_views[i].r == remap && s_views[i].f == f) return s_views[i].v;
    for (u32 i = 0; i < 256; i++) if (!s_views[i].v) { s_views[i].s = s; s_views[i].r = remap; s_views[i].f = f; s_views[i].v = s_next++;
                                                        LOGF("view_create h%u of h%u\n", s_views[i].v, s); return s_views[i].v; }
    return 0;
}
static u32  r_depth_create(void* u, u32 w, u32 h) { (void)u; const u32 hd = s_next++; LOGF("depth_create h%u %ux%u\n", hd, w, h); return hd; }
static u32  r_depth_snapshot(void* u, u32 d, u32 w, u32 h) { (void)u; const u32 hd = s_next++; LOGF("depth_snapshot h%u of h%u %ux%u\n", hd, d, w, h); return hd; }
static u32  r_color_snapshot(void* u, u32 s) { (void)u; const u32 hd = s_next++; LOGF("color_snapshot h%u of h%u\n", hd, s); return hd; }
static u32  r_depth_rgba8(void* u, u32 d, u32 w, u32 h) { (void)u; const u32 hd = s_next++; LOGF("depth_rgba8 h%u of h%u %ux%u\n", hd, d, w, h); return hd; }
static u32  r_pipeline_create(void* u, const char* vs, const char* ps, const rsx_be_render_state* rs,
                              const rsx_vertex_layout_plan* layout, u32 stride, rsx_be_format f, u32 count)
{
    (void)u;
    const u32 hd = s_next++;
    LOGF("pipeline_create h%u vs %016llX ps %016llX rs %016llX mask %X stride %u fmt %d targets %u\n", hd,
          (unsigned long long)h64(vs, strlen(vs)), (unsigned long long)h64(ps, strlen(ps)),
          (unsigned long long)h64(rs, sizeof *rs), layout->mask, stride, (int)f, count);
    return hd;
}
/* (fastdraw) what the backend holds, as its binds and sets left it (the
 * Vulkan backend's rules: a unit not in the mask holds no texture; a sampler
 * is kept only for a unit in the mask), logged whole with each draw */
static struct {
    u32 tgt[RSX_BE_MAX_COLOR_TARGETS], ntgt, depth, pipe, gen;
    int ranged; u32 vs_first, vs_count, vs_total, vs_n; u64 vs_h, vs_tail;
    u32 ps_n; u64 ps_h;
    u32 tmask, tex[RSX_BE_MAX_TEXTURES]; u64 samp[RSX_BE_MAX_TEXTURES];
    u32 vmask, vtex[RSX_BE_MAX_VERTEX_TEXTURES]; u64 vsamp[RSX_BE_MAX_VERTEX_TEXTURES];
    u32 vp[4], sc[4], sref, bias[2]; int clamp, hud; u32 hud_w;
} s_st;
static void r_bind_targets(void* u, const u32* s, u32 n, u32 d)
{
    (void)u;
    if (n > RSX_BE_MAX_COLOR_TARGETS) n = RSX_BE_MAX_COLOR_TARGETS;
    for (u32 i = 0; i < RSX_BE_MAX_COLOR_TARGETS; i++) s_st.tgt[i] = (i < n && s) ? s[i] : 0u;
    s_st.ntgt = n; s_st.depth = d;
}
/* A real blocking interval under the recorder makes overlap/subtraction observable. */
static u64 *s_record_wait;
static void r_set_wait_counter(void* u, u64* counter)
{
    (void)u;
    assert((s_record_wait == NULL) != (counter == NULL));
    s_record_wait = counter;
}
static void r_test_wait(void)
{
    if (!s_record_wait) return;
    const u64 start = ps3_ft_now();
    while (ps3_ft_now() - start < 100000u) {}
    *s_record_wait += ps3_ft_now() - start;
}
static void r_bind_pipeline(void* u, u32 p) { (void)u; s_st.pipe = p; }
static void r_bind_vs(void* u, const void* d, u32 n) { (void)u; s_st.ranged = 0; s_st.vs_n = n; s_st.vs_h = s_bench ? 0 : h64(d, n); }
static void r_bind_ps(void* u, const void* d, u32 n) { r_test_wait(); (void)u; s_st.ps_n = n; s_st.ps_h = s_bench ? 0 : h64(d, n); }
static void r_bind_vs_range(void* u, const void* rows, u32 first, u32 count, const void* tail, u32 tb, u32 total)
{
    (void)u;
    s_st.ranged = 1; s_st.vs_first = first; s_st.vs_count = count; s_st.vs_total = total;
    if (s_bench) return;   /* timing only: the hashes are what the log compares */
    s_st.vs_h = h64((const u8*)rows + (size_t)first * 16u, (size_t)count * 16u); s_st.vs_tail = h64(tail, tb);
}
static void r_vs_gen(void* u, u32 gen) { (void)u; s_st.gen = gen; }
static int s_shadow_mode;   /* DELTA_SHADOW_STREAM: the shadow stream's programs, not the sparse test's */
#ifdef __SWITCH__
static u32 s_sparse_binds;
static void r_bind_vs_sparse(void* u, const void* rows, u32 first, u32 count,
                             const void* tail, u32 tb, u32 total, const rsx_constant_plan* plan)
{
    assert(rsx_constant_plan_valid(plan, first, count));
    if (!s_shadow_mode) {
    assert(plan->count == 2 && plan->rows == 5);
    assert(plan->spans[0].first == 256 && plan->spans[0].count == 4);
    assert(plan->spans[1].first == 467 && plan->spans[1].count == 1);
    }
    s_sparse_binds++;
    /* This recorder compares logical bindings; the Vulkan fixture tests copies. */
    r_bind_vs_range(u, rows, first, count, tail, tb, total);
}
#endif
static void r_bind_textures(void* u, const u32* t, const rsx_be_sampler_desc* s, u32 mask)
{
    (void)u;
    for (u32 i = 0; i < RSX_BE_MAX_TEXTURES; i++) {
        const int on = (mask >> i) & 1u;
        s_st.tex[i] = on ? t[i] : 0u;
        if (on && s && !s_bench) s_st.samp[i] = h64(&s[i], sizeof s[i]);
    }
    s_st.tmask = mask;
}
static void r_bind_vtextures(void* u, const u32* t, const rsx_be_sampler_desc* s, u32 mask)
{
    (void)u;
    for (u32 i = 0; i < RSX_BE_MAX_VERTEX_TEXTURES; i++) {
        const int on = (mask >> i) & 1u;
        s_st.vtex[i] = (on && t) ? t[i] : 0u;
        if (on && s && !s_bench) s_st.vsamp[i] = h64(&s[i], sizeof s[i]);
    }
    s_st.vmask = mask;
}
static void r_viewport(void* u, float x, float y, float w, float h)
{ (void)u; s_st.vp[0] = fbits(x); s_st.vp[1] = fbits(y); s_st.vp[2] = fbits(w); s_st.vp[3] = fbits(h); }
static void r_scissor(void* u, u32 x, u32 y, u32 w, u32 h) { (void)u; s_st.sc[0] = x; s_st.sc[1] = y; s_st.sc[2] = w; s_st.sc[3] = h; }
static void r_stencil(void* u, u32 r) { (void)u; s_st.sref = r; }
static void r_bias(void* u, float c, float s) { (void)u; s_st.bias[0] = fbits(c); s_st.bias[1] = fbits(s); }
static void r_clamp(void* u, int c) { (void)u; s_st.clamp = c; }
static void r_hud(void* u, int hud, u32 w) { (void)u; if (hud < 3) { s_st.hud = hud; s_st.hud_w = w; } else LOGF("hud %d %u\n", hud, w); }
/* the state a draw draws with */
static void log_state(void)
{
    if (s_bench) return;
    LOGF("  with targets %u:", s_st.ntgt);
    for (u32 i = 0; i < s_st.ntgt; i++) LOGF(" h%u", s_st.tgt[i]);
    LOGF(" z h%u pipeline h%u", s_st.depth, s_st.pipe);
    if (s_st.ranged) LOGF(" vs_range gen %u %u+%u %016llX tail %016llX total %u", s_st.gen, s_st.vs_first, s_st.vs_count,
                          (unsigned long long)s_st.vs_h, (unsigned long long)s_st.vs_tail, s_st.vs_total);
    else LOGF(" vs_consts %u %016llX", s_st.vs_n, (unsigned long long)s_st.vs_h);
    LOGF(" ps %u %016llX textures %X:", s_st.ps_n, (unsigned long long)s_st.ps_h, s_st.tmask);
    for (u32 i = 0; i < RSX_BE_MAX_TEXTURES; i++) if (s_st.tmask >> i & 1u) LOGF(" %u=h%u/%016llX", i, s_st.tex[i], (unsigned long long)s_st.samp[i]);
    LOGF(" vtextures %X:", s_st.vmask);
    for (u32 i = 0; i < RSX_BE_MAX_VERTEX_TEXTURES; i++) if (s_st.vmask >> i & 1u) LOGF(" %u=h%u/%016llX", i, s_st.vtex[i], (unsigned long long)s_st.vsamp[i]);
    LOGF(" viewport %08X %08X %08X %08X scissor %u %u %u %u stencil %u bias %08X %08X clamp %d hud %d %u\n",
         s_st.vp[0], s_st.vp[1], s_st.vp[2], s_st.vp[3], s_st.sc[0], s_st.sc[1], s_st.sc[2], s_st.sc[3], s_st.sref,
         s_st.bias[0], s_st.bias[1], s_st.clamp, s_st.hud, s_st.hud_w);
}
static void r_draw(void* u, rsx_topology t, const void* v, u32 nv, u32 stride, const u32* idx, u32 ni)
{ (void)u; LOGF("draw %d %u x %u %016llX idx %u %016llX\n", (int)t, nv, stride, (unsigned long long)h64(v, (size_t)nv * stride),
                 ni, (unsigned long long)h64(idx, (size_t)ni * 4u)); log_state(); }
static u32 r_vbuf_create(void* u, const void* d, u32 n)
{
    (void)u;
    if (getenv("DELTA_VBUF_FAIL")) {
        LOGF("vbuf_create_failed %u %016llX\n", n, (unsigned long long)h64(d, n));
        return 0;
    }
    const u32 hd = s_next++;
    LOGF("vbuf_create h%u %u %016llX\n", hd, n, (unsigned long long)h64(d, n));
    return hd;
}
static void r_draw_vbuf(void* u, rsx_topology t, u32 vb, u32 nv, u32 stride, const u32* idx, u32 ni)
{ (void)u; LOGF("draw_vbuf %d h%u %u x %u idx %u %016llX\n", (int)t, vb, nv, stride, ni, (unsigned long long)h64(idx, (size_t)ni * 4u)); log_state(); }
static void r_draw_vbuf_ib(void* u, rsx_topology t, u32 vb, u32 nv, u32 stride, u32 ib, u32 ni)
{ (void)u; LOGF("draw_vbuf_ib %d h%u %u x %u ib h%u %u\n", (int)t, vb, nv, stride, ib, ni); log_state(); }
static void r_draw_vertices_ib(void* u, rsx_topology t, const void* v, u32 nv, u32 stride, u32 ib, u32 ni)
{ (void)u; LOGF("draw_vertices_ib %d %016llX %u x %u ib h%u %u\n", (int)t, (unsigned long long)h64(v, (size_t)nv * stride), nv, stride, ib, ni); log_state(); }
/* (PS3_FD_STREAM) the same draws, logged the same; counted so a run shows the short tail was taken */
static u32 s_again, s_again_ib;
static void r_draw_again(void* u, rsx_topology t, const void* v, u32 nv, u32 stride, const u32* idx, u32 ni)
{ s_again++; r_draw(u, t, v, nv, stride, idx, ni); }
static void r_draw_vertices_ib_again(void* u, rsx_topology t, const void* v, u32 nv, u32 stride, u32 ib, u32 ni)
{ s_again_ib++; r_draw_vertices_ib(u, t, v, nv, stride, ib, ni); }
static void r_prefetch(void* u, u32 vb) { (void)u; (void)vb; }
static void r_clear_color(void* u, u32 s, const float c[4]) { (void)u; LOGF("clear_color h%u %08X %08X %08X %08X\n", s, fbits(c[0]), fbits(c[1]), fbits(c[2]), fbits(c[3])); }
static void r_clear_ds(void* u, u32 d, u32 f, float z, u8 s) { (void)u; LOGF("clear_ds h%u %u %08X %u\n", d, f, fbits(z), s); }
/* the GPU light and SSAO passes (PS3RECOMP_ENG_GPU_LIGHT / _GPU_SSAO): each run makes new outputs, logged.
 * DELTA_TEXINCR_FX_FAIL=1: every third call of each declines (returns 0), as a pass does that has no inputs yet */
#define EFFECT_DECLINE_PERIOD 3u
static int s_effect_declines;
static int effect_declines(u32* calls) { return s_effect_declines && ++*calls % EFFECT_DECLINE_PERIOD == 0; }
static u32  r_light_pass(void* u, u32 normals, u32 depth, u32 w, u32 h, const void* params, u32 param_bytes, u32* spec_out)
{
    (void)u; (void)params; (void)param_bytes;
    static u32 calls;
    if (effect_declines(&calls)) { LOGF("light_pass declined\n"); return 0; }
    const u32 diffuse = s_next++;
    *spec_out = s_next++;
    LOGF("light_pass h%u h%u of h%u h%u %ux%u\n", diffuse, *spec_out, normals, depth, w, h);
    return diffuse;
}
static u32  r_ssao_pass(void* u, u32 depth, u32 normals, const void* consts, u32 const_bytes, u32 full_w, u32 full_h, u32 half_w, u32 half_h)
{
    (void)u; (void)consts;
    static u32 calls;
    if (effect_declines(&calls)) { LOGF("ssao_pass declined\n"); return 0; }
    const u32 occlusion = s_next++;
    LOGF("ssao_pass h%u of h%u h%u bytes %u %ux%u half %ux%u\n", occlusion, depth, normals, const_bytes, full_w, full_h, half_w, half_h);
    return occlusion;
}
static u32  r_ssao_half_depth(void* u)
{
    (void)u;
    static u32 calls;
    if (effect_declines(&calls)) { LOGF("ssao_half_depth declined\n"); return 0; }
    const u32 hd = s_next++;
    LOGF("ssao_half_depth h%u\n", hd);
    return hd;
}
static void r_present(void* u, u32 s) { (void)u; LOGF("present h%u\n", s); }
static void r_readback(void* u, u32 s, u32 x, u32 y, u32 w, u32 h, void* out, u32 pitch)
{ (void)u; LOGF("readback h%u %u %u %u %u\n", s, x, y, w, h); if (out) for (u32 r = 0; r < h; r++) memset((u8*)out + (size_t)r * pitch, 0x40, (size_t)w * 4u); }

static int r_image_save(void* user, const char* path, const u8* rgba, u32 w, u32 h, u32 row_bytes)
{
    (void)user;
    const char* name = strrchr(path, '/');
    name = name ? name + 1 : path;
    LOGF("image_save %s %u %u %016llX\n", name, w, h,
         (unsigned long long)h64(rgba, (size_t)row_bytes * h));
    return 1;
}

static const rsx_draw_backend g_rec = {
    .set_wait_counter = r_set_wait_counter,
    .init = r_init, .shutdown = r_shutdown, .submit_and_wait = r_submit,
    .image_save = r_image_save,
    .texture_create = r_tex_create, .texture_upload = r_tex_upload, .texture_release = r_release,
    .color_target_create = r_color_create, .color_target_release = r_release, .surface_view = r_surface_view,
    .depth_target_create = r_depth_create, .depth_target_release = r_release, .depth_snapshot = r_depth_snapshot,
    .color_snapshot = r_color_snapshot, .depth_snapshot_rgba8 = r_depth_rgba8,
    .pipeline_create = r_pipeline_create, .pipeline_release = r_release,
    .bind_targets = r_bind_targets, .bind_pipeline = r_bind_pipeline, .bind_vs_constants = r_bind_vs,
    .bind_ps_constants = r_bind_ps, .bind_textures = r_bind_textures, .bind_vertex_textures = r_bind_vtextures,
    .set_viewport = r_viewport, .set_scissor = r_scissor, .set_stencil_ref = r_stencil, .draw = r_draw,
    .clear_color = r_clear_color, .clear_depth_stencil = r_clear_ds, .present = r_present, .readback = r_readback,
    .bind_vs_constants_range = r_bind_vs_range,
#ifdef __SWITCH__
    .bind_vs_constants_sparse = r_bind_vs_sparse,
#endif
    .vbuf_create = r_vbuf_create, .vbuf_release = r_release, .draw_vbuf = r_draw_vbuf,
    .set_hud = r_hud, .set_depth_bias = r_bias, .set_depth_clamp = r_clamp,
    .draw_vbuf_ib = r_draw_vbuf_ib, .vbuf_prefetch = r_prefetch, .vs_constants_gen = r_vs_gen,
    .draw_vbuf_ib_again = r_draw_vbuf_ib,   /* (fastdraw) the same draw: logged the same */
    .draw_vertices_ib = r_draw_vertices_ib,
    .draw_again = r_draw_again, .draw_vertices_ib_again = r_draw_vertices_ib_again,
    .light_pass = r_light_pass, .ssao_pass = r_ssao_pass, .ssao_half_depth = r_ssao_half_depth,
};

/* ---- the stream ----------------------------------------------------------- */
static void m(u32 method, u32 arg) { rsx_draw_engine_method(method, arg); }
static u32 s_rng = 0x12345678u;
static u32 rnd(u32 n) { s_rng = s_rng * 1664525u + 1013904223u; return (s_rng >> 8) % n; }

#define VTX_MAIN   0x00010000u     /* float4 position x 96, then float4 colour x 96 */
#define IDX_MAIN   0x00030000u     /* u16 indices */
#define TEX0_MAIN  0x00040000u
#define TEX1_MAIN  0x00041000u
#define FP_A_LOCAL 0x00001000u
#define FP_B_LOCAL 0x00001100u
#define FP_C_LOCAL 0x00001200u
#define RT_A_LOCAL 0x00040000u
#define RT_B_LOCAL 0x000C0000u
#define ZETA_LOCAL 0x00100000u
#define NVERT 96u

static void put_be32(u8* p, u32 w) { p[0] = (u8)(w >> 24); p[1] = (u8)(w >> 16); p[2] = (u8)(w >> 8); p[3] = (u8)w; }
static u32 f2u(float f) { u32 u; memcpy(&u, &f, 4); return u; }

static void upload_vp(u32 slot, const u8* words, u32 instrs)
{
    m(0x1E9C, slot);                                   /* TRANSFORM_PROGRAM_LOAD */
    for (u32 i = 0; i < instrs * 4u; i++) { u32 w; memcpy(&w, words + i * 4u, 4); m(0x0B80 + (i & 3u) * 4u, w); }
}
static void bind_tex(u32 unit, u32 offset, u32 wh)
{
    const u32 b = 0x1A00 + unit * 0x20;
    m(b + 0x00, offset);
    m(b + 0x04, 2u | (2u << 4) | ((0x85u | 0x20u) << 8) | (1u << 16));   /* main, 2D, A8R8G8B8 linear, 1 level */
    m(b + 0x08, 0x00030303u);
    m(b + 0x0C, 0x80000000u);
    m(b + 0x10, 0xAAE4u);
    m(b + 0x14, (2u << 24) | (2u << 16));              /* linear filters */
    m(b + 0x18, (wh << 16) | wh);
    m(0x1840 + unit * 4u, wh * 4u);                    /* pitch */
}
static void unbind_tex(u32 unit) { m(0x1A0C + unit * 0x20, 0); }
static void constants(u32 base, u32 rows)
{
    m(0x1EFC, base);
    for (u32 r = 0; r < rows; r++)
        for (u32 c = 0; c < 4; c++) m(0x1F00 + (r * 4u + c) * 4u, f2u((float)(rnd(1000)) / 500.0f - 1.0f));
}
static void draw_mesh(u32 prim, u32 first, u32 count)
{
    m(0x1808, prim);
    m(0x1824, first | ((count - 1u) << 24));
    m(0x1808, 0);
}
static void draw_arrays(u32 prim, u32 first, u32 count)
{
    m(0x1808, prim);
    m(0x1814, first | ((count - 1u) << 24));
    m(0x1808, 0);
}
static void surface(u32 color_offset)
{
    m(0x0194, 0xFEED0000u); m(0x0198, 0xFEED0000u);   /* colour A, zeta: local */
    m(0x0200, 256u << 16); m(0x0204, 256u << 16);
    m(0x0208, 5u | (2u << 5) | (1u << 8));             /* A8R8G8B8, Z24S8, linear */
    m(0x020C, 1024u); m(0x022C, 1024u);
    m(0x0210, color_offset); m(0x0214, ZETA_LOCAL);
    m(0x0220, 1u);
    m(0x0A00, 256u << 16); m(0x0A04, 256u << 16);
    m(0x0A20, f2u(128.0f)); m(0x0A24, f2u(128.0f)); m(0x0A28, f2u(0.5f)); m(0x0A2C, 0);
    m(0x0A30, f2u(128.0f)); m(0x0A34, f2u(-128.0f)); m(0x0A38, f2u(0.5f)); m(0x0A3C, 0);
}
static void material(u32 k)
{
    static const u32 fps[5] = { FP_A_LOCAL | 1u, FP_B_LOCAL | 1u, FP_B_LOCAL | 1u, FP_C_LOCAL | 1u, FP_A_LOCAL | 1u };
    m(0x08E4, fps[k % 5u]);
    if (k % 5u == 1u) bind_tex(0, TEX0_MAIN, 4);
    else if (k % 5u == 2u) bind_tex(0, TEX1_MAIN, 8);
    else if (k % 5u == 3u) { bind_tex(1, TEX0_MAIN, 4); bind_tex(0, TEX1_MAIN, 8); }
    else unbind_tex(0);
    m(0x0310, k & 1u);                                 /* blend enable */
    m(0x0314, 0x03020302u); m(0x0318, 0x03030303u);    /* src alpha / one minus src alpha */
    m(0x0A6C, 0x0203u);                                /* depth func LEQUAL */
    m(0x0A74, 1u); m(0x0A70, (k & 2u) ? 0u : 1u);      /* depth test, write */
}

#ifdef RSX_TEST_ENGINE_PROBES
extern unsigned rsx_test_index_bounds_calls(void);
extern u32 rsx_test_index_capacity(void);
extern int rsx_test_refs_remapped(void);
extern u32 rsx_test_remap_capacity(void);
extern unsigned long long rsx_test_index_cache_bytes(void);
/* (shadow-path) only a tree with the successor hints defines it (test_sparse_uploads.py appends it to the probed engine) */
extern void rsx_test_poison_succ_hints(void) __attribute__((weak));
#endif

static const u8 quad2[12] = { 0, 1, 2, 2, 1, 3, 4, 5, 6, 6, 5, 7 };
static u8 vpa[32], vpb[16];   /* the two transform programs (slot 0 and slot 16), kept for the stream's re-uploads */

static void setup_common_scene(void)
{
    /* programs: VP_A at slot 0 reads v0 and v3; VP_B at slot 16 reads v0 */
    rsx_test_vp_mov_out(vpa + 0, 0, RSX_TEST_VP_SWZ_IDENT, 0, 0);
    rsx_test_vp_mov_out(vpa + 16, 3, RSX_TEST_VP_SWZ_IDENT, 1, 1);
    rsx_test_vp_mov_out(vpb, 0, RSX_TEST_VP_SWZ_IDENT, 0, 1);
    upload_vp(0, vpa, 2);
    upload_vp(16, vpb, 1);
    m(0x1EA0, 0);
    rsx_test_fp_mov_r0_col0(vm_base + GUEST_LOCAL_EA + FP_A_LOCAL, RSX_TEST_FP_SWZ_IDENT);
    rsx_test_fp_tex_r0_tc0(vm_base + GUEST_LOCAL_EA + FP_B_LOCAL, 0);
    rsx_test_fp_tex_r0_tc0(vm_base + GUEST_LOCAL_EA + FP_C_LOCAL, 1);

    /* vertex arrays: attr 0 position, attr 3 colour (float4) */
    for (u32 i = 0; i < NVERT; i++)
        for (u32 c = 0; c < 4; c++) {
            put_be32(vm_base + VTX_MAIN + i * 16u + c * 4u, f2u((float)((i * 7u + c * 3u) % 17u) / 8.0f - 1.0f));
            put_be32(vm_base + VTX_MAIN + NVERT * 16u + i * 16u + c * 4u, f2u((float)((i + c) % 5u) / 4.0f));
        }
    /* six meshes of four triangles, each over its own run of eight vertices
     * (a dense range: what the index cache and the vertex cache keep) */
    for (u32 i = 0; i < 72u; i++) { const u32 v = (i / 12u) * 8u + quad2[i % 12u]; vm_base[IDX_MAIN + i * 2u] = (u8)(v >> 8); vm_base[IDX_MAIN + i * 2u + 1u] = (u8)v; }
    for (u32 i = 0; i < 4096u; i++) { vm_base[TEX0_MAIN + i] = (u8)(i * 13u); vm_base[TEX1_MAIN + i] = (u8)(i * 7u + 1u); }
    m(0x1740 + 0 * 4u, 2u | (4u << 4) | (16u << 8));
    m(0x1740 + 3 * 4u, 2u | (4u << 4) | (16u << 8));
    m(0x1680 + 0 * 4u, 0x80000000u | VTX_MAIN);
    m(0x1680 + 3 * 4u, 0x80000000u | (VTX_MAIN + NVERT * 16u));
    m(0x181C, IDX_MAIN);
    m(0x1820, 1u | (1u << 4));                          /* main, u16 */
    surface(RT_A_LOCAL);
}

static void run(void)
{
    rsx_draw_engine_set_backend(&g_rec);
    if (rsx_draw_engine_init(1280, 720) != 0) { printf("[FAIL] engine init\n"); exit(2); }

    setup_common_scene();
    if (getenv("DELTA_SHADOW_FIXTURE")) {
        material(0);
        m(0x0214, 0x0F2F0000u);
        m(0x0220, 0);
        for (u32 i = 0; i < 12; ++i) draw_mesh(RSX_PRIMITIVE_TRIANGLES, 0, 12);
        m(0x0A70, 0);
        draw_mesh(RSX_PRIMITIVE_TRIANGLES, 0, 12);
        m(0x0A70, 1); m(0x0220, 1);
        draw_mesh(RSX_PRIMITIVE_TRIANGLES, 0, 12);
        surface(RT_A_LOCAL);
        rsx_draw_engine_present();
        assert(!s_record_wait);
    }

    /* Repeated, single-base divided draws exercise index/vertex cache hits;
     * the payload rewrite then forces the cached vertices to be rebuilt. */
    material(0);
    draw_mesh(RSX_PRIMITIVE_TRIANGLES, 0, 12);
#ifdef RSX_TEST_ENGINE_PROBES
    assert(rsx_test_refs_remapped());
    const char* direct = getenv("PS3RECOMP_ENG_DIRECT_TRI_INDICES");
    if (direct && !strcmp(direct, "0")) assert(rsx_test_index_capacity() > 0);
    else assert(rsx_test_index_capacity() == 0);
#endif
    /* Grow and shrink remaps, truncate incomplete triangles, then make the
     * same index stream resident across frames. */
    const u32 triangle_counts[] = {27, 72, 9, 11, 72, 72, 72, 72, 72, 72};
    for (u32 i = 0; i < sizeof triangle_counts / sizeof triangle_counts[0]; ++i) {
        draw_mesh(RSX_PRIMITIVE_TRIANGLES, 0, triangle_counts[i]);
        rsx_draw_engine_present();
    }
#ifdef RSX_TEST_ENGINE_PROBES
    assert(rsx_test_remap_capacity() >= 72);
    if (getenv("DELTA_VBUF_FAIL")) assert(rsx_test_index_cache_bytes() == 0);
    else assert(rsx_test_index_cache_bytes() > 0);
    if (!(direct && !strcmp(direct, "0"))) assert(rsx_test_index_capacity() == 0);
#endif
    for (u32 frequency = 2; frequency <= 7; frequency += 5) {
        m(0x1740, 2u | (4u << 4) | (16u << 8) | (frequency << 16));
        m(0x1740 + 3 * 4u, 2u | (4u << 4) | (16u << 8) | (frequency << 16));
        m(0x1FC0, 1u);
        for (u32 repeat = 0; repeat < 12; ++repeat) {
            if (repeat == 8) vm_base[VTX_MAIN + 3] ^= 1u;
            draw_mesh(RSX_PRIMITIVE_TRIANGLES, 0, 12);
        }
    }
    m(0x1740, 2u | (4u << 4) | (16u << 8));
    m(0x1740 + 3 * 4u, 2u | (4u << 4) | (16u << 8));
    m(0x1FC0, 0u);

    const u32 frames = s_bench ? (u32)s_bench : 24u;
    for (u32 frame = 0; frame < frames; frame++) {
        if (frame % 4u == 0u) m(0x1D94, 0xF3u);         /* clear colour + depth + stencil */
        for (u32 d = 0; d < 48u; d++) {
            if (d % 8u == 0u) material(d / 8u + (frame & 1u));
            /* events */
            const u32 e = s_steady ? 99u : rnd(100);
            if (e < 6) material(d / 8u + (frame & 1u));                 /* the same values again */
            else if (e < 9) m(0x0334, rnd(4));                          /* stencil ref */
            else if (e < 11) { m(0x08C0, (rnd(128) << 16) | rnd(64)); m(0x08C4, (rnd(128) << 16) | rnd(64)); }
            else if (e < 12) {                                          /* patch FP_A in memory */
                rsx_test_fp_mov_r0_col0(vm_base + GUEST_LOCAL_EA + FP_A_LOCAL,
                                        rnd(2) ? RSX_TEST_FP_SWZ_IDENT : RSX_TEST_FP_SWZ(2, 1, 0, 3));
            } else if (e < 13) {                                        /* rewrite some vertex bytes */
                const u32 v = rnd(NVERT);
                put_be32(vm_base + VTX_MAIN + v * 16u, f2u((float)rnd(100) / 50.0f - 1.0f));
            } else if (e < 14) m(0x1D94, 0x01u);                        /* clear depth */
            else if (e < 15) m(0x1EA0, rnd(2) ? 16u : 0u);              /* the other transform program */
            else if (e < 16) m(0x1478, rnd(2) ? 0x2u : 0u);             /* user clip plane 0 */
            else if (e < 17) m(0x1D60, rnd(2) ? 0x40u : 0u);            /* shader control */
            else if (e < 18) { m(0x0380, 1u); m(0x0384, f2u(0.1f)); m(0x0388, f2u(0.9f)); }   /* depth bounds */
            else if (e < 20) m(0x0380, 0u);
            else if (e < 21) surface(rnd(2) ? RT_B_LOCAL : RT_A_LOCAL); /* another target */
            else if (e < 22) m(0x0A6C, rnd(2) ? 0x0201u : 0x0203u);     /* depth func */
            else if (e < 23) m(0x1680, 0x80000000u | (VTX_MAIN + rnd(2) * 64u));   /* vertex array moved */
            else if (e < 24) { m(0x1808, RSX_PRIMITIVE_TRIANGLES); m(0x1808, 0); } /* an empty pair */
            else if (e < 25) {                                          /* rewrite index bytes (same or other) */
                const u32 i = rnd(72);
                const u32 v = rnd(2) ? (i / 12u) * 8u + quad2[i % 12u] : (i / 12u) * 8u + rnd(8);
                vm_base[IDX_MAIN + i * 2u] = (u8)(v >> 8); vm_base[IDX_MAIN + i * 2u + 1u] = (u8)v;
            } else if (e < 26) vm_base[TEX0_MAIN + rnd(64)] ^= 0x5A;    /* texture bytes */
            else if (e < 27) {                                          /* unit 2 on the zeta (colour read of depth) */
                bind_tex(2, ZETA_LOCAL, 256); m(0x1A04 + 2 * 0x20, 1u | (2u << 4) | ((0x85u | 0x20u) << 8) | (1u << 16));
            } else if (e < 28) {                                        /* unit 0 on target B (a render-to-texture read) */
                bind_tex(0, RT_B_LOCAL, 256); m(0x1A04, 1u | (2u << 4) | ((0x85u | 0x20u) << 8) | (1u << 16));
            } else if (e < 29) {                                        /* unit 0 on the target being drawn */
                bind_tex(0, RT_A_LOCAL, 256); m(0x1A04, 1u | (2u << 4) | ((0x85u | 0x20u) << 8) | (1u << 16));
            } else if (e < 30) upload_vp(16, rnd(2) ? vpb : vpa, 1);    /* re-upload (same or other words) */
            else if (e < 31) m(0x08E4, rnd(2) ? 0u : (FP_C_LOCAL | 1u));   /* no program / another */
            else if (e < 32) {                                          /* MRT A+B, or A alone */
                m(0x018C, 0xFEED0000u); m(0x0218, RT_B_LOCAL); m(0x021C, 1024u); m(0x0220, rnd(2) ? 0x13u : 1u);
            } else if (e < 33) unbind_tex(2);
            else if (e < 34) m(0x1A00 + 0x20 * 5u, rnd(1024));          /* an unread unit's register */
            else if (e < 35) m(0x1FEC, rnd(2));                         /* shader packer */
            else if (e < 38) {   /* (minimap2) an instanced draw, as inFAMOUS 2's 0x0018358C sends one: per
                                  * instance BASE_INDEX = 4k and the template's indices, BASE_INDEX 0 before END;
                                  * attr 0 the template (MODULO 4), attr 3 the instances (DIVIDE 4) */
                const u32 n = 1u + rnd(3), mesh0 = rnd(6) * 12u;
                m(0x1740 + 0 * 4u, 2u | (4u << 4) | (16u << 8) | (4u << 16));
                m(0x1740 + 3 * 4u, 2u | (4u << 4) | (16u << 8) | (4u << 16));
                m(0x1FC0, 1u);
                m(0x1808, RSX_PRIMITIVE_TRIANGLES);
                for (u32 k = 0; k < n; k++) { m(0x173C, 4u * k); m(0x1824, mesh0 | (5u << 24)); }
                m(0x173C, 0); m(0x1808, 0);
                m(0x1740 + 0 * 4u, 2u | (4u << 4) | (16u << 8));
                m(0x1740 + 3 * 4u, 2u | (4u << 4) | (16u << 8));
                m(0x1FC0, 0u);
            }
            if (s_pair_stress) {   /* (pair memo) bytes the memo's proof reads change under repeated draws */
                const u32 s = rnd(24);
                if (s == 0) put_be32(vm_base + VTX_MAIN + rnd(NVERT) * 16u + rnd(4) * 4u, f2u((float)rnd(100) / 50.0f - 1.0f));
                else if (s == 1) put_be32(vm_base + VTX_MAIN + NVERT * 16u + rnd(NVERT) * 16u + rnd(4) * 4u, f2u((float)rnd(100) / 40.0f));
                else if (s == 2) {   /* an index moves inside its mesh's run of vertices */
                    const u32 i = rnd(72), v = (i / 12u) * 8u + rnd(8);
                    vm_base[IDX_MAIN + i * 2u] = (u8)(v >> 8); vm_base[IDX_MAIN + i * 2u + 1u] = (u8)v;
                } else if (s == 3) {   /* every index back as first written: the hash is the earlier one again */
                    for (u32 i = 0; i < 72u; i++) {
                        const u32 v = (i / 12u) * 8u + quad2[i % 12u];
                        vm_base[IDX_MAIN + i * 2u] = (u8)(v >> 8); vm_base[IDX_MAIN + i * 2u + 1u] = (u8)v;
                    }
                } else if (s == 4) {   /* every vertex back as first written */
                    for (u32 i = 0; i < NVERT; i++)
                        for (u32 c = 0; c < 4; c++) {
                            put_be32(vm_base + VTX_MAIN + i * 16u + c * 4u, f2u((float)((i * 7u + c * 3u) % 17u) / 8.0f - 1.0f));
                            put_be32(vm_base + VTX_MAIN + NVERT * 16u + i * 16u + c * 4u, f2u((float)((i + c) % 5u) / 4.0f));
                        }
                }
            }
            /* the draw: constants every draw, a mesh per pair of draws (repeats) */
            constants(rnd(4) * 4u, 4);
            const u32 mesh = (d / 2u) % 6u;
            if (d % 11u == 5u) draw_arrays(RSX_PRIMITIVE_TRIANGLE_STRIP, (mesh * 7u) % 60u, 8);
            else draw_mesh(RSX_PRIMITIVE_TRIANGLES, mesh * 12u, 12);
        }
        rsx_draw_engine_present();
    }
#ifdef __SWITCH__
    u8 sparse_vp[80];
    for (u32 i = 0; i < 5; i++) {
        u8* p = sparse_vp + i * 16u;
        rsx_test_vp_mov_out(p, 0, RSX_TEST_VP_SWZ_IDENT, 0, i == 4);
        u32 d1, d2;
        memcpy(&d1, p + 4, 4); memcpy(&d2, p + 8, 4);
        d1 = (d1 & ~(0x3FFu << 12)) | ((i == 4 ? 467u : 256u + i) << 12);
        d2 = (d2 & ~(3u << 23)) | (3u << 23);
        memcpy(p + 4, &d1, 4); memcpy(p + 8, &d2, 4);
    }
    upload_vp(48, sparse_vp, 5); m(0x1EA0, 48); surface(RT_A_LOCAL); material(0);
    for (u32 i = 0; i < 64; i++) {
        constants(256, 4); constants(467, 1);
        draw_mesh(RSX_PRIMITIVE_TRIANGLES, 0, 12);
    }
    const char* sparse = getenv("PS3RECOMP_VK_SPARSE_CONSTANTS");
    if (sparse && *sparse == '1') assert(s_sparse_binds > 0);
#endif
#ifdef RSX_TEST_ENGINE_PROBES
    const char* bounds_mode = getenv("PS3RECOMP_ENG_INDEX_BOUNDS");
    if (bounds_mode && !strcmp(bounds_mode, "0")) assert(rsx_test_index_bounds_calls() == 0);
    else assert(rsx_test_index_bounds_calls() > 0);
#endif
    rsx_draw_engine_shutdown();
}

/* ---- (texincr) DELTA_TEXINCR_STREAM=<frames>: texture units that change between binds ----
 * Six texture units over 100 guest textures (more than the smallest texture cache holds), three targets, two depth buffers and plain guest bytes at the targets'
 * addresses, drawn through programs that read different sets of units. Before each draw one random thing happens: one
 * field of one unit's register words changes (each of the sixteen fields), a unit is pointed at a target, a depth buffer
 * or an effect address, the render target or zeta changes, a guest texture's bytes are rewritten, a switch flips, a frame
 * ends. DELTA_TEXINCR_FX=1 adds the GPU light and SSAO inputs (run under PS3RECOMP_ENG_GPU_LIGHT=700000:740000
 * PS3RECOMP_ENG_GPU_SSAO=180000); DELTA_TEXINCR_RECYCLE=1 makes the backend hand a released handle out again.
 * The logs of PS3RECOMP_ENG_TEX_INCR=0, =1 and =2 must be byte-identical.
 * Also: a unit is sometimes given the registers of another unit, with another mip count (the entry both bind then follows
 * whichever bound last) or exactly (the second of the two is then served what the first resolved to); DELTA_TEXINCR_POOL=<n>
 * (6 to 100) keeps the offset field to the first n textures, and DELTA_TEXINCR_NARROW changes only the offset, wrap, mip count
 * and enabled fields, so that units meet on the same registers; DELTA_TEXINCR_MODS_DIR=<dir> adds
 * texture-pack reloads in a present that returns before the frame ends; DELTA_TEXINCR_SAME_DRAW=1 (under PS3RECOMP_ENG_TEXCACHE=64)
 * opens with one draw in which a unit's miss evicts the texture a later unit has a memo entry for; DELTA_TEXINCR_WRAP_AT=<frame>
 * sets the memo's epoch two short of wrapping, and DELTA_TEXINCR_WRAP_EVERY=<n> sets it to the last value (the next environment change
 * wraps it) in that frame and every n-th after it, so that the table is cleared again and again while the epoch counts from 1 anew. Each frame's end logs the texture cache's entries, bytes, use serial and a digest of
 * every entry's recency and accounting, so that the logs compare them too (the engine must be built with -DPS3RECOMP_TEXINCR_MODEL
 * for that and for the epoch). */
#define TI_UNITS                6u
#define TI_TEXTURES             100u
#define TI_TEX_MAIN             0x00200000u
#define TI_TEX_STRIDE           0x2000u
#define TI_FX_DIFFUSE           0x00700000u
#define TI_FX_SPECULAR          0x00740000u
#define TI_FX_OCCLUSION_LOCAL   0x00180000u
#define TI_PLAIN_ZETA_LOCAL     0x001C0000u
#define TI_PLAIN_COLOR_LOCAL    0x00240000u
#define TI_FP_FOUR_UNITS_LOCAL  0x1300u
#define TI_FP_THREE_UNITS_LOCAL 0x1400u
#define TI_LOCATION_LOCAL       1u
#define TI_LOCATION_MAIN        2u
#define TI_FORMAT_LINEAR_BGRA   0xA5u
#define TI_FORMAT_LINEAR_BYTE   0xA1u
#define TI_FORMAT_SWIZZLED_BGRA 0x85u
#define TI_FORMAT_SWIZZLED_BYTE 0x81u
#define TI_FORMAT_DEPTH24       0x90u
#define TI_FORMAT_ALT_COLOR     0x9Eu
#define TI_FORMAT_FLOAT32       0xBCu
#define TI_TARGET_SIZE          256u
#define TI_HALF_SIZES           3u
#define TI_ENABLE_BIT           0x80000000u
#define TI_FIELDS               17u
#define TI_ZETA_POOL_LOCAL      0x00300000u
#define TI_ZETA_POOL_STRIDE     0x2000u
#define TI_ZETA_POOL_COUNT      80u
#define TI_HALF_DEPTH_TEXTURES  4u
#define TI_COLOR_POOL_LOCAL     0x00400000u
#define TI_COLOR_POOL_STRIDE    0x2000u
#define TI_COLOR_POOL_COUNT     56u
#define TI_MIN_DRAWS_PER_FRAME  40u
#define TI_EXTRA_DRAWS_PER_FRAME 40u
#define TI_SHARE_EVENT_BELOW     74u
#define TI_MODS_EVENT_BELOW      76u
#define TI_MIP_COUNTS            2u
#define TI_CACHE_ENTRIES         64u
#define TI_MISSING_UNIT          0u
#define TI_EVICTED_UNIT          3u
#define TI_BLANK_PRESENT_LOCAL   0x00500000u
#define TI_IMPLAUSIBLE_CLIP      0xFFFFu
#define TI_EPOCH_BEFORE_WRAP     0xFFFFFFFEu
#define TI_EPOCH_AT_WRAP         0xFFFFFFFFu

typedef struct {
    u32 enabled, offset, location, cubemap, dimension, format, mipmaps, wrap, control, remap, filter;
    u32 width, height, border, pitch, depth;
} ti_unit;

typedef struct {
    u32 field_changes[TI_FIELDS], pointed_at_target, pointed_at_effect, surface_changes, scribbles, program_changes, switches,
        extra_presents, ssao_changes, light_sequences, draws, frames, enabled_unit_draws, surface_visits, ssao_flips,
        shared_textures, aliased_units, mods_reloads, same_draw_evictions, epoch_wraps;
} ti_event_counts;

extern unsigned long long rsx_draw_engine_tex_cache_digest(unsigned long long* bytes, unsigned long long* use_serial,
                                                           unsigned* entries) __attribute__((weak));
extern void rsx_draw_engine_texincr_set_epoch(unsigned epoch) __attribute__((weak));

static const u32 k_ti_sizes[] = { 4, 8, 16 };
static const u32 k_ti_color_formats[] = { TI_FORMAT_LINEAR_BGRA, TI_FORMAT_LINEAR_BYTE, TI_FORMAT_SWIZZLED_BGRA, TI_FORMAT_SWIZZLED_BYTE };
static const u32 k_ti_target_formats[] = { TI_FORMAT_LINEAR_BGRA, TI_FORMAT_SWIZZLED_BGRA, TI_FORMAT_DEPTH24, TI_FORMAT_ALT_COLOR, TI_FORMAT_FLOAT32 };
static const u32 k_ti_wraps[] = { 0x00030303u, 0x00010101u, 0x00020202u, 0x00040404u, 0x00030201u };
static const u32 k_ti_filters[] = { (2u << 24) | (2u << 16), (1u << 24) | (1u << 16), (2u << 24) | (5u << 16), (2u << 24) | (3u << 16) };
static const u32 k_ti_borders[] = { 0u, 0xFF000000u, 0xFFFFFFFFu, 0x80402010u };
static const u32 k_ti_remaps[] = { 0xAAE4u, 0x55E4u, 0xAAC6u };
static const u32 k_ti_controls[] = { 0u, 3u << 19, 5u << 7, (2u << 19) | (9u << 7), 7u << 7 };
static const u32 k_ti_target_addresses[] = { RT_A_LOCAL, RT_B_LOCAL, ZETA_LOCAL, TI_PLAIN_ZETA_LOCAL, TI_PLAIN_COLOR_LOCAL, TI_FX_OCCLUSION_LOCAL };
static const u32 k_ti_color_targets[] = { RT_A_LOCAL, RT_B_LOCAL, TI_PLAIN_COLOR_LOCAL };
static const u32 k_ti_zetas[] = { ZETA_LOCAL, TI_PLAIN_ZETA_LOCAL };
static const u32 k_ti_half_widths[TI_HALF_SIZES] = { 40, 32, 0 };
static const u32 k_ti_half_heights[TI_HALF_SIZES] = { 24, 16, 0 };
static const int k_ti_toggles[] = { PS3T_ENG_CUBE_GUEST, PS3T_ENG_CUBE_GUEST, PS3T_ENG_SHADOW_CMP, PS3T_ENG_SHADOW_D24, PS3T_ENG_TEXREG_ONCE,
                                    PS3T_ENG_DEPTH_BOUNDS, PS3T_ENG_FBFETCH, PS3T_ENG_TEXHASH_FULL, PS3T_ENG_ZTEX_CROP };

#define TI_PICK(array) ((array)[rnd((u32)(sizeof(array) / sizeof((array)[0])))])

static u32 ti_bytes_per_texel(u32 format) { return (format & 0x9Fu) == 0x81u ? 1u : 4u; }

static void ti_emit_unit(u32 index, const ti_unit* unit)
{
    const u32 base = 0x1A00 + index * 0x20;
    m(base + 0x00, unit->offset);
    m(base + 0x04, unit->location | (unit->cubemap << 2) | (unit->dimension << 4) | (unit->format << 8) | (unit->mipmaps << 16));
    m(base + 0x08, unit->wrap);
    m(base + 0x0C, (unit->enabled ? TI_ENABLE_BIT : 0u) | unit->control);
    m(base + 0x10, unit->remap);
    m(base + 0x14, unit->filter);
    m(base + 0x18, (unit->width << 16) | unit->height);
    m(base + 0x1C, unit->border);
    m(0x1840 + index * 4u, unit->pitch | (unit->depth << 20));
}

static void ti_set_square_size(ti_unit* unit, u32 size)
{
    unit->width = unit->height = size;
    unit->pitch = size * ti_bytes_per_texel(unit->format);
}

static ti_unit ti_default_unit(u32 index)
{
    ti_unit unit = { .enabled = 1, .offset = TI_TEX_MAIN + index * TI_TEX_STRIDE, .location = TI_LOCATION_MAIN, .dimension = 2,
                     .format = TI_FORMAT_LINEAR_BGRA, .mipmaps = 1, .wrap = k_ti_wraps[0], .remap = k_ti_remaps[0],
                     .filter = k_ti_filters[0], .depth = 1 };
    ti_set_square_size(&unit, 8);
    return unit;
}

static u32 s_ti_texture_pool = TI_TEXTURES;   /* DELTA_TEXINCR_POOL: the guest textures a unit's offset field is changed to */
static int s_ti_narrow_fields;                /* DELTA_TEXINCR_NARROW: only the offset, wrap, mip count and enabled fields change */
static const u32 k_ti_narrow_fields[] = { 0, 0, 0, 6, 11, 15 };

static void ti_change_one_field(ti_unit* unit, ti_event_counts* counts)
{
    const u32 field = s_ti_narrow_fields ? TI_PICK(k_ti_narrow_fields) : rnd(TI_FIELDS);
    counts->field_changes[field]++;
    switch (field) {
    case 0: unit->location = TI_LOCATION_MAIN; unit->offset = TI_TEX_MAIN + rnd(s_ti_texture_pool) * TI_TEX_STRIDE; break;
    case 1: unit->location = unit->location == TI_LOCATION_MAIN ? TI_LOCATION_LOCAL : TI_LOCATION_MAIN; break;
    case 2: unit->format = TI_PICK(k_ti_color_formats); ti_set_square_size(unit, unit->width); break;
    case 3: ti_set_square_size(unit, TI_PICK(k_ti_sizes)); break;
    case 4: unit->height = TI_PICK(k_ti_sizes); break;
    case 5: unit->pitch = unit->width * ti_bytes_per_texel(unit->format) + 64u * rnd(3); break;
    case 6: unit->wrap = TI_PICK(k_ti_wraps); break;
    case 7: unit->filter = TI_PICK(k_ti_filters); break;
    case 8: unit->control = TI_PICK(k_ti_controls); break;
    case 9: unit->remap = TI_PICK(k_ti_remaps); break;
    case 10: unit->border = TI_PICK(k_ti_borders); break;
    case 11: unit->mipmaps = 1u + rnd(2); break;
    case 12: unit->dimension = 2u + rnd(2); break;
    case 13: unit->depth = 1u + rnd(2); break;
    case 14: unit->cubemap ^= 1u; break;
    case 15: unit->enabled ^= 1u; break;
    default: unit->width = TI_PICK(k_ti_sizes); break;
    }
}

static u32 ti_zeta_pool_address(u32 index) { return TI_ZETA_POOL_LOCAL + index * TI_ZETA_POOL_STRIDE; }

static int ti_is_zeta_address(u32 offset)
{
    const u32 pool_end = ti_zeta_pool_address(TI_ZETA_POOL_COUNT);
    return offset == ZETA_LOCAL || offset == TI_PLAIN_ZETA_LOCAL || (offset >= TI_ZETA_POOL_LOCAL && offset < pool_end);
}

/* Half the time the address a unit already samples, so that a depth buffer is made (or made again) where a unit has just been resolved as a plain texture. */
static u32 ti_pick_zeta(const ti_unit* units)
{
    if (rnd(2)) {
        const ti_unit* unit = &units[rnd(TI_UNITS)];
        if (unit->location == TI_LOCATION_LOCAL && ti_is_zeta_address(unit->offset)) return unit->offset;
    }
    return rnd(3) == 0 ? TI_PICK(k_ti_zetas) : ti_zeta_pool_address(rnd(TI_ZETA_POOL_COUNT));
}

static void ti_point_at_target(ti_unit* unit)
{
    unit->location = TI_LOCATION_LOCAL;
    const int at_zeta_pool = rnd(2);
    unit->offset = at_zeta_pool ? ti_zeta_pool_address(rnd(TI_ZETA_POOL_COUNT)) : TI_PICK(k_ti_target_addresses);
    unit->format = at_zeta_pool && rnd(2) ? TI_FORMAT_DEPTH24 : TI_PICK(k_ti_target_formats);
    unit->cubemap = rnd(4) == 0;
    unit->dimension = 2;
    unit->mipmaps = 1;
    unit->depth = 1;
    ti_set_square_size(unit, rnd(2) ? TI_TARGET_SIZE : 8u);
}

static void ti_point_at_half_depth(ti_unit* unit, u32 width, u32 height)
{
    unit->enabled = 1;
    unit->cubemap = 0;
    unit->dimension = 2;
    unit->mipmaps = 1;
    unit->depth = 1;
    unit->location = TI_LOCATION_MAIN;
    unit->offset = TI_TEX_MAIN + rnd(TI_HALF_DEPTH_TEXTURES) * TI_TEX_STRIDE;
    unit->format = TI_FORMAT_FLOAT32;
    unit->width = width;
    unit->height = height;
    unit->pitch = rnd(4) ? width * 4u : 0u;
}

static void ti_point_at_plain_color(ti_unit* unit, u32 offset)
{
    unit->enabled = 1;
    unit->cubemap = 0;
    unit->dimension = 2;
    unit->mipmaps = 1;
    unit->depth = 1;
    unit->location = TI_LOCATION_LOCAL;
    unit->offset = offset;
    unit->format = TI_FORMAT_LINEAR_BGRA;
    ti_set_square_size(unit, 8);
}

static void ti_point_at_effect(ti_unit* unit, u32 half_width, u32 half_height)
{
    unit->cubemap = 0;
    unit->dimension = 2;
    unit->mipmaps = 1;
    unit->depth = 1;
    unit->location = TI_LOCATION_MAIN;
    switch (rnd(3)) {
    case 0: unit->offset = TI_FX_DIFFUSE; unit->format = TI_FORMAT_LINEAR_BGRA; ti_set_square_size(unit, 8); break;
    case 1: unit->offset = TI_FX_SPECULAR; unit->format = TI_FORMAT_LINEAR_BGRA; ti_set_square_size(unit, 8); break;
    default: ti_point_at_half_depth(unit, half_width ? half_width : 8u, half_height ? half_height : 8u); break;
    }
}

static void ti_draw_once(u32 draw_index)
{
    constants(rnd(4) * 4u, 4);
    draw_mesh(RSX_PRIMITIVE_TRIANGLES, ((draw_index / 2u) % 6u) * 12u, 12);
}

static void ti_toggle_switch(int id)
{
    const int value = !g_ps3_toggles.value[id];
    g_ps3_toggles.value[id] = value;
    for (u32 slot = 0; slot < PS3_TOGGLE_WATCHERS; slot++)
        if (g_ps3_toggles.watch[id][slot]) g_ps3_toggles.watch[id][slot](id, value);
}

static void ti_scribble_guest_bytes(void)
{
    u8* bytes = rnd(4) ? vm_base + TI_TEX_MAIN + rnd(TI_TEXTURES) * TI_TEX_STRIDE
              : rnd(2) ? vm_base + GUEST_LOCAL_EA + TI_PLAIN_ZETA_LOCAL : vm_base + GUEST_LOCAL_EA + TI_PLAIN_COLOR_LOCAL;
    bytes[rnd(256)] ^= (u8)(1u + rnd(255));
}

static void ti_fill_guest_textures(void)
{
    for (u32 texture = 0; texture < TI_TEXTURES; texture++)
        for (u32 i = 0; i < TI_TEX_STRIDE; i++) vm_base[TI_TEX_MAIN + texture * TI_TEX_STRIDE + i] = (u8)(i * 13u + texture * 37u + (i >> 8));
    for (u32 i = 0; i < TI_TEX_STRIDE; i++) {
        vm_base[TI_FX_DIFFUSE + i] = (u8)(i * 5u + 1u);
        vm_base[TI_FX_SPECULAR + i] = (u8)(i * 11u + 2u);
        vm_base[GUEST_LOCAL_EA + TI_PLAIN_ZETA_LOCAL + i] = (u8)(i * 3u + 3u);
        vm_base[GUEST_LOCAL_EA + TI_PLAIN_COLOR_LOCAL + i] = (u8)(i * 7u + 4u);
        vm_base[GUEST_LOCAL_EA + TI_FX_OCCLUSION_LOCAL + i] = (u8)(i * 9u + 5u);
    }
}

static void ti_write_fragment_program_units(u32 local_offset, const u32* units, u32 count)
{
    for (u32 i = 0; i < count; i++)
        rsx_test_fp_instr(vm_base + GUEST_LOCAL_EA + local_offset + i * 16u,
                          RSX_TEST_FP_OPC(RSX_TEST_FP_OP_TEX) | RSX_TEST_FP_MASK_XYZW | RSX_TEST_FP_INSRC_TC0 |
                              RSX_TEST_FP_TEXU(units[i]) | (i + 1u == count ? RSX_TEST_FP_END : 0u),
                          RSX_TEST_FP_SRC_INPUT | RSX_TEST_FP_SWZ_IDENT);
}

static void ti_set_surface(u32 color_offset, u32 zeta_offset)
{
    surface(color_offset);
    m(0x0214, zeta_offset);
}

static void ti_light_sequence(u32 color_offset, u32 zeta_offset)
{
    rsx_draw_engine_write_back_to(1, color_offset, 1024, 0, TI_FX_DIFFUSE);
    rsx_draw_engine_write_back_to(1, zeta_offset, 1024, 0, TI_FX_SPECULAR);
}

static void ti_set_ssao_dimensions(u32 width_index, u32 height_index)
{
    static const u8 consts[16] = { 1 };
    rsx_draw_engine_gpu_ssao_data(consts, sizeof consts, 1280, 720, k_ti_half_widths[width_index], k_ti_half_heights[height_index]);
}

static void ti_set_ssao_size(u32 size_index) { ti_set_ssao_dimensions(size_index, size_index); }

/* The texture cache as the engine keeps it: the log carries it, so that three modes that agree on every call agree on this too. */
static void ti_note_cache_state(int to_stdout)
{
    if (!rsx_draw_engine_tex_cache_digest) return;
    unsigned long long bytes = 0, use_serial = 0;
    unsigned entries = 0;
    const unsigned long long digest = rsx_draw_engine_tex_cache_digest(&bytes, &use_serial, &entries);
    if (to_stdout) printf("texincr cache: entries=%u bytes=%llu uses=%llu digest=%016llX\n", entries, bytes, use_serial, digest);
    else LOGF("texture cache entries %u bytes %llu uses %llu digest %016llX\n", entries, bytes, use_serial, digest);
}

static void ti_present(void)
{
    rsx_draw_engine_present();
    ti_note_cache_state(0);
}

/* Unit `copy` gets the registers of unit `source` with another mip count: one cache entry bound by two units that disagree on its levels. */
static void ti_share_texture_with_other_mip_count(ti_unit* units, u32 source)
{
    const u32 copy = (source + 1u + rnd(TI_UNITS - 1u)) % TI_UNITS;
    units[source].enabled = 1;
    units[copy] = units[source];
    units[copy].mipmaps = units[source].mipmaps % TI_MIP_COUNTS + 1u;
    ti_emit_unit(source, &units[source]);
    ti_emit_unit(copy, &units[copy]);
}

/* Unit `copy` gets exactly the registers of unit `source`: two units that resolve to the same thing, the second of them a hit of the
 * first's result in a draw that binds both. */
static void ti_alias_unit(ti_unit* units, u32 source)
{
    const u32 copy = (source + 1u + rnd(TI_UNITS - 1u)) % TI_UNITS;
    units[source].enabled = 1;
    units[copy] = units[source];
    ti_emit_unit(source, &units[source]);
    ti_emit_unit(copy, &units[copy]);
}

/* A present at which no colour target resolves (a surface of an implausible size where none was made): it runs the texture-pack
 * reload, then returns before the frame counter moves. The surface registers are the caller's to set again. */
static void ti_present_that_ends_no_frame(void)
{
    surface(TI_BLANK_PRESENT_LOCAL);
    m(0x0200, TI_IMPLAUSIBLE_CLIP << 16);
    m(0x0204, TI_IMPLAUSIBLE_CLIP << 16);
    rsx_draw_engine_present();
}

/* The texture dump starts and stops in two such presents with no draw between: the first marks every cached texture changed (its next
 * bind hashes it again and uploads it again), the second leaves the dump off so that the next draws may reuse. The frame is the same. */
static void ti_reload_texture_packs_within_a_frame(const char* dump_directory)
{
    ps3_setting_apply("PS3_MODS_DUMP", dump_directory);
    ti_present_that_ends_no_frame();
    ps3_setting_apply("PS3_MODS_DUMP", "0");
    ti_present_that_ends_no_frame();
}

static void ti_set_enabled(ti_unit* units, u32 index, u32 enabled)
{
    units[index].enabled = enabled;
    ti_emit_unit(index, &units[index]);
}

static void ti_bind_guest_texture(ti_unit* units, u32 index, u32 texture)
{
    units[index].offset = TI_TEX_MAIN + texture * TI_TEX_STRIDE;
    ti_emit_unit(index, &units[index]);
}

/* The unit TI_EVICTED_UNIT has a memo entry for texture 99, which is the least recently used of the cache's 64 entries and so the next
 * victim, and the draw ends with TI_MISSING_UNIT binding a texture that is not cached: its miss evicts that entry first, and the
 * later unit's memo entry points at it. Nothing between the entry and that draw may change the environment: the 63 other textures are
 * bound again by the other unit alone, and each of those binds is a hit. Needs PS3RECOMP_ENG_TEXCACHE=64 and an empty cache. */
static void ti_evict_what_a_later_unit_has_a_memo_entry_for(ti_unit* units)
{
    unsigned entries = 0;
    unsigned long long bytes = 0;
    rsx_draw_engine_tex_stats(&entries, &bytes);
    if (entries) { printf("[FAIL] the same-draw eviction needs an empty texture cache, found %u entries\n", entries); exit(2); }
    const u32 evicted_texture = TI_TEXTURES - 1u, others = TI_CACHE_ENTRIES - 1u;
    u32 draw = 0;
    for (u32 i = 0; i < TI_UNITS; i++) ti_set_enabled(units, i, i == TI_EVICTED_UNIT);
    ti_bind_guest_texture(units, TI_EVICTED_UNIT, evicted_texture);
    ti_draw_once(draw++);
    ti_set_enabled(units, TI_EVICTED_UNIT, 0);
    ti_set_enabled(units, TI_MISSING_UNIT, 1);
    for (u32 texture = 0; texture < others; texture++) { ti_bind_guest_texture(units, TI_MISSING_UNIT, texture); ti_draw_once(draw++); }
    ti_set_enabled(units, TI_EVICTED_UNIT, 1);
    ti_draw_once(draw++);   /* the memo entry is made */
    ti_draw_once(draw++);   /* and served: the cache is as it stays */
    ti_set_enabled(units, TI_EVICTED_UNIT, 0);
    for (u32 texture = 0; texture < others; texture++) { ti_bind_guest_texture(units, TI_MISSING_UNIT, texture); ti_draw_once(draw++); }
    ti_bind_guest_texture(units, TI_MISSING_UNIT, others);
    ti_set_enabled(units, TI_EVICTED_UNIT, 1);
    ti_draw_once(draw++);
    for (u32 i = 0; i < TI_UNITS; i++) { units[i] = ti_default_unit(i); ti_emit_unit(i, &units[i]); }
}

static void run_texincr(u32 frames)
{
    static const u32 four_units[4] = { 0, 1, 2, 3 }, three_units[3] = { 2, 4, 5 };
    const int effects_on = getenv("DELTA_TEXINCR_FX") != NULL;
    const char* recycle_mode = getenv("DELTA_TEXINCR_RECYCLE");
    s_recycle_handles = recycle_mode ? atoi(recycle_mode) : 0;
    s_effect_declines = getenv("DELTA_TEXINCR_FX_FAIL") != NULL;
    s_upload_failures = getenv("DELTA_TEXINCR_UPLOAD_FAIL") != NULL;
    rsx_draw_engine_set_backend(&g_rec);
    if (rsx_draw_engine_init(1280, 720) != 0) { printf("[FAIL] engine init\n"); exit(2); }
    setup_common_scene();
    ti_fill_guest_textures();
    ti_write_fragment_program_units(TI_FP_FOUR_UNITS_LOCAL, four_units, 4);
    ti_write_fragment_program_units(TI_FP_THREE_UNITS_LOCAL, three_units, 3);
    const u32 programs[5] = { FP_B_LOCAL, FP_C_LOCAL, TI_FP_FOUR_UNITS_LOCAL, TI_FP_THREE_UNITS_LOCAL, FP_A_LOCAL };
    material(0);
    m(0x08E4, TI_FP_FOUR_UNITS_LOCAL | 1u);
    ti_unit units[TI_UNITS];
    for (u32 i = 0; i < TI_UNITS; i++) { units[i] = ti_default_unit(i); ti_emit_unit(i, &units[i]); }
    u32 color_target = RT_A_LOCAL, zeta = ZETA_LOCAL, ssao_size = 0;
    ti_set_surface(color_target, zeta);
    if (effects_on) {
        static const u8 frame_block[0xA0];
        rsx_draw_engine_gpu_light_data(frame_block, NULL, 0);
        ti_set_ssao_size(ssao_size);
    }
    ti_event_counts counts = { { 0 } };
    u32 fresh_color_addresses_used = 0;
    const char* const mods_directory = getenv("DELTA_TEXINCR_MODS_DIR");
    const char* const pool_text = getenv("DELTA_TEXINCR_POOL");
    if (pool_text && atoi(pool_text) >= (int)TI_UNITS && atoi(pool_text) <= (int)TI_TEXTURES) s_ti_texture_pool = (u32)atoi(pool_text);
    s_ti_narrow_fields = getenv("DELTA_TEXINCR_NARROW") != NULL;
    const char* const wrap_text = getenv("DELTA_TEXINCR_WRAP_AT");
    const u32 wrap_frame = wrap_text ? (u32)atoi(wrap_text) : ~0u;
    const char* const wrap_every_text = getenv("DELTA_TEXINCR_WRAP_EVERY");
    const u32 wrap_every = wrap_every_text ? (u32)atoi(wrap_every_text) : 0u;
    if (getenv("DELTA_TEXINCR_SAME_DRAW")) { ti_evict_what_a_later_unit_has_a_memo_entry_for(units); counts.same_draw_evictions++; }
    for (u32 frame = 0; frame < frames; frame++) {
        const int wraps_now = frame == wrap_frame || (wrap_every && frame > wrap_frame && (frame - wrap_frame) % wrap_every == 0);
        if (wraps_now && rsx_draw_engine_texincr_set_epoch) {
            rsx_draw_engine_texincr_set_epoch(wrap_every ? TI_EPOCH_AT_WRAP : TI_EPOCH_BEFORE_WRAP);
            counts.epoch_wraps++;
        }
        const u32 draws = TI_MIN_DRAWS_PER_FRAME + rnd(TI_EXTRA_DRAWS_PER_FRAME);
        for (u32 d = 0; d < draws; d++) {
            const u32 e = rnd(100);
            const u32 index = rnd(TI_UNITS);
            if (e < 32) { ti_change_one_field(&units[index], &counts); ti_emit_unit(index, &units[index]); }
            else if (e < 34) { ti_scribble_guest_bytes(); counts.scribbles++; }
            else if (e < 40) {
                color_target = TI_PICK(k_ti_color_targets); zeta = ti_pick_zeta(units);
                ti_set_surface(color_target, zeta); counts.surface_changes++;
            }
            else if (e < 46) { ti_point_at_target(&units[index]); ti_emit_unit(index, &units[index]); counts.pointed_at_target++; }
            else if (e < 49) { m(0x08E4, TI_PICK(programs) | 1u); counts.program_changes++; }
            else if (e < 51) { ti_toggle_switch(TI_PICK(k_ti_toggles)); counts.switches++; }
            else if (e < 53) { ti_present(); counts.extra_presents++; }
            else if (e < 58) {
                const u32 shown_size = rnd(2) ? ssao_size : rnd(TI_HALF_SIZES);
                ti_point_at_effect(&units[index], k_ti_half_widths[shown_size], k_ti_half_heights[shown_size]);
                ti_emit_unit(index, &units[index]); counts.pointed_at_effect++;
            }
            else if (effects_on && e < 63) { ssao_size = rnd(TI_HALF_SIZES); ti_set_ssao_size(ssao_size); counts.ssao_changes++; }
            else if (effects_on && e < 66) { ti_light_sequence(color_target, zeta); counts.light_sequences++; }
            else if (e < 68) ti_emit_unit(index, &units[index]);
            else if (e < 70) {
                const u32 fresh_color = TI_COLOR_POOL_LOCAL + (fresh_color_addresses_used < TI_COLOR_POOL_COUNT ? fresh_color_addresses_used++ : rnd(TI_COLOR_POOL_COUNT)) * TI_COLOR_POOL_STRIDE;
                ti_point_at_plain_color(&units[index], fresh_color);
                ti_emit_unit(index, &units[index]);
                /* the first draw makes the texture, which changes the texture table; the second resolves the unit as a plain texture in a settled environment */
                ti_draw_once(d); ti_draw_once(d); counts.draws += 2;
                ti_set_surface(fresh_color, zeta);
                ti_draw_once(d); counts.draws++;
                ti_set_surface(color_target, zeta);
                counts.surface_visits++;
            }
            else if (effects_on && e < 72) {
                /* The size the unit asks for differs from the passes' size in the width alone or in the height alone, then the passes change to it */
                const u32 wanted_width = rnd(TI_HALF_SIZES - 1u), wanted_height = rnd(TI_HALF_SIZES - 1u);
                const int differs_in_width = rnd(2);
                const u32 other_width = differs_in_width ? (wanted_width + 1u + rnd(TI_HALF_SIZES - 1u)) % TI_HALF_SIZES : wanted_width;
                const u32 other_height = differs_in_width ? wanted_height : (wanted_height + 1u + rnd(TI_HALF_SIZES - 1u)) % TI_HALF_SIZES;
                ti_set_ssao_dimensions(other_width, other_height);
                ti_point_at_half_depth(&units[index], k_ti_half_widths[wanted_width], k_ti_half_heights[wanted_height]);
                ti_emit_unit(index, &units[index]);
                ti_draw_once(d); ti_draw_once(d); counts.draws += 2;
                ssao_size = wanted_width;
                ti_set_ssao_dimensions(wanted_width, wanted_height);
                counts.ssao_flips++;
            }
            else if (e < TI_SHARE_EVENT_BELOW) {
                if (rnd(2)) { ti_share_texture_with_other_mip_count(units, index); counts.shared_textures++; }
                else { ti_alias_unit(units, index); counts.aliased_units++; }
            }
            else if (mods_directory && e < TI_MODS_EVENT_BELOW) {
                ti_reload_texture_packs_within_a_frame(mods_directory);
                ti_set_surface(color_target, zeta);
                counts.mods_reloads++;
            }
            for (u32 i = 0; i < TI_UNITS; i++) counts.enabled_unit_draws += units[i].enabled;
            constants(rnd(4) * 4u, 4);
            draw_mesh(RSX_PRIMITIVE_TRIANGLES, ((d / 2u) % 6u) * 12u, 12);
            counts.draws++;
        }
        ti_present();
        counts.frames++;
    }
    printf("texincr events: draws=%u enabled_unit_draws=%u frames=%u surface=%u target=%u effect=%u scribble=%u program=%u switch=%u present=%u ssao=%u light=%u visits=%u flips=%u shared=%u aliased=%u mods=%u same_draw=%u wraps=%u fields=",
           counts.draws, counts.enabled_unit_draws, counts.frames, counts.surface_changes, counts.pointed_at_target, counts.pointed_at_effect, counts.scribbles,
           counts.program_changes, counts.switches, counts.extra_presents, counts.ssao_changes, counts.light_sequences, counts.surface_visits,
           counts.ssao_flips, counts.shared_textures, counts.aliased_units, counts.mods_reloads, counts.same_draw_evictions, counts.epoch_wraps);
    for (u32 field = 0; field < TI_FIELDS; field++) printf("%s%u", field ? "," : "", counts.field_changes[field]);
    printf("\n");
    ti_note_cache_state(1);
    rsx_draw_engine_shutdown();
}

/* ---- (texincr) DELTA_TEXINCR_BENCH=<frames>: the shape of the real texture bind, for timing only ----
 * What the 1,526-frame Eglantine run measured per bind: ~3.4 units, ~1 of them changing from the draw before. Here three units
 * stay enabled and a fourth is on in two frames of five; every draw points one unit at another of 24 guest textures. 900 draws a
 * frame, no log. tests/bench_tex_incr_engine.c wraps the engine to time the bind stage (g_bench_bind_ticks, in TSC ticks).
 * DELTA_TEXINCR_BENCH_KEYS=<n> (up to TI_BENCH_MAX_KEYS) makes it the other shape the run measured: every enabled unit is pointed at
 * one of n guest textures at every draw, so that a unit hardly ever binds what it bound last, while a frame's ~3,000 binds hold only
 * about n different registers (n = 600 reuses ~80 percent of them, as the run's 671 first touches of 3,275 units did). The n textures
 * are made first, so that no texture is made in the timed frames. */
#define TI_BENCH_UNITS            4u
#define TI_BENCH_DRAWS_PER_FRAME  900u
#define TI_BENCH_TEXTURES         24u
#define TI_BENCH_FOURTH_ON_OF     5u
#define TI_BENCH_FOURTH_ON_FRAMES 2u
#define TI_BENCH_WARMUP_FRAMES    2u
#define TI_BENCH_MAX_KEYS         700u
#define TI_BENCH_KEY_BYTES        256u
#define TI_BENCH_CALIBRATION_NS   50000000ull
#define TI_NANOSECONDS            1000000000ull
extern unsigned long long g_bench_bind_ticks __attribute__((weak));

static u64 ti_wall_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (u64)now.tv_sec * TI_NANOSECONDS + (u64)now.tv_nsec;
}

static double ti_ticks_per_ns(void)
{
#if defined(__x86_64__)
    const u64 start_ns = ti_wall_ns(), start_ticks = __builtin_ia32_rdtsc();
    while (ti_wall_ns() - start_ns < TI_BENCH_CALIBRATION_NS) {}
    return (double)(__builtin_ia32_rdtsc() - start_ticks) / (double)(ti_wall_ns() - start_ns);
#else
    return 1.0;
#endif
}

static void run_texincr_bench(u32 frames)
{
    static const u32 four_units[4] = { 0, 1, 2, 3 };
    rsx_draw_engine_set_backend(&g_rec);
    if (rsx_draw_engine_init(1280, 720) != 0) { printf("[FAIL] engine init\n"); exit(2); }
    setup_common_scene();
    ti_fill_guest_textures();
    ti_write_fragment_program_units(TI_FP_FOUR_UNITS_LOCAL, four_units, 4);
    material(0);
    m(0x08E4, TI_FP_FOUR_UNITS_LOCAL | 1u);
    ti_unit units[TI_BENCH_UNITS];
    for (u32 i = 0; i < TI_BENCH_UNITS; i++) { units[i] = ti_default_unit(i); ti_emit_unit(i, &units[i]); }
    ti_set_surface(RT_A_LOCAL, ZETA_LOCAL);
    const char* keys_text = getenv("DELTA_TEXINCR_BENCH_KEYS");
    const u32 keys = keys_text && atoi(keys_text) > 0 ? ((u32)atoi(keys_text) < TI_BENCH_MAX_KEYS ? (u32)atoi(keys_text) : TI_BENCH_MAX_KEYS) : 0u;
    for (u32 key = 0; key < keys; key++) memset(vm_base + TI_TEX_MAIN + key * TI_TEX_STRIDE, (int)(0x20u + key), TI_BENCH_KEY_BYTES);
    for (u32 key = 0; key < keys; key++) {
        units[0].offset = TI_TEX_MAIN + key * TI_TEX_STRIDE;
        m(0x1A00, units[0].offset);
        draw_mesh(RSX_PRIMITIVE_TRIANGLES, 0, 12);
    }
    const double ticks_per_ns = ti_ticks_per_ns();
    u64 timed_draws = 0, timed_ns = 0, bind_ticks_before = 0, bind_ticks = 0;
    for (u32 frame = 0; frame < frames + TI_BENCH_WARMUP_FRAMES; frame++) {
        units[3].enabled = (frame % TI_BENCH_FOURTH_ON_OF) < TI_BENCH_FOURTH_ON_FRAMES;
        ti_emit_unit(3, &units[3]);
        const int timed = frame >= TI_BENCH_WARMUP_FRAMES;
        if (timed && &g_bench_bind_ticks) bind_ticks_before = g_bench_bind_ticks;
        const u64 start = ti_wall_ns();
        for (u32 d = 0; d < TI_BENCH_DRAWS_PER_FRAME; d++) {
            if (keys) {
                for (u32 index = 0; index < TI_BENCH_UNITS; index++) {
                    if (!units[index].enabled) continue;
                    units[index].offset = TI_TEX_MAIN + rnd(keys) * TI_TEX_STRIDE;
                    m(0x1A00 + index * 0x20, units[index].offset);
                }
            } else {
                const u32 index = rnd(TI_BENCH_UNITS);
                units[index].offset = TI_TEX_MAIN + rnd(TI_BENCH_TEXTURES) * TI_TEX_STRIDE;
                m(0x1A00 + index * 0x20, units[index].offset);
            }
            constants(rnd(4) * 4u, 4);
            draw_mesh(RSX_PRIMITIVE_TRIANGLES, ((d / 2u) % 6u) * 12u, 12);
        }
        if (timed) {
            timed_ns += ti_wall_ns() - start;
            timed_draws += TI_BENCH_DRAWS_PER_FRAME;
            if (&g_bench_bind_ticks) bind_ticks += g_bench_bind_ticks - bind_ticks_before;
        }
        rsx_draw_engine_present();
    }
    const char* mode = getenv("PS3RECOMP_ENG_TEX_INCR");
    printf("bench texincr: mode=%s draws=%llu wall_ns_per_draw=%.1f bind_ns_per_draw=%.1f\n", mode ? mode : "0",
           (unsigned long long)timed_draws, (double)timed_ns / (double)timed_draws, (double)bind_ticks / ticks_per_ns / (double)timed_draws);
    rsx_draw_engine_shutdown();
}

/* ---- (shadow-path) profiling aid: -DDELTA_SAMPLER (x86-64 Linux, -D_GNU_SOURCE -no-pie -fno-omit-frame-pointer) ----
 * perf is not available to this user, so a SIGPROF sampler records the interrupted PC and a frame-pointer
 * walk of the callers; DELTA_SAMPLER_OUT=<file> gets the raw samples (tools/sampler_report.py reads them).
 * Sampling starts at the shadow stream's frame DELTA_SAMPLER_AFTER (the caches warm by then). */
#ifdef DELTA_SAMPLER
#include <signal.h>
#include <sys/time.h>
#include <ucontext.h>
#define SAMP_DEPTH 12
#define SAMP_MAX   (1u << 20)
static u64 (*s_samp)[SAMP_DEPTH];
static u32 s_samp_n;
static void samp_handler(int sig, siginfo_t* si, void* ucv)
{
    (void)sig; (void)si;
    const ucontext_t* uc = (const ucontext_t*)ucv;
    if (s_samp_n >= SAMP_MAX) return;
    u64* s = s_samp[s_samp_n++];
    const u64 rsp = (u64)uc->uc_mcontext.gregs[REG_RSP];
    u64 fp = (u64)uc->uc_mcontext.gregs[REG_RBP];
    u32 k = 0;
    s[k++] = (u64)uc->uc_mcontext.gregs[REG_RIP];
    s[k++] = *(const u64*)rsp;   /* a leaf without a frame (libc): the return address, if the PC is not in a framed function */
    while (k < SAMP_DEPTH && fp > rsp && fp < rsp + (64u << 10) && !(fp & 7u)) {
        const u64* f = (const u64*)fp;
        s[k++] = f[1];
        if (f[0] <= fp) break;
        fp = f[0];
    }
    while (k < SAMP_DEPTH) s[k++] = 0;
}
static void samp_start(void)
{
    s_samp = (u64 (*)[SAMP_DEPTH])calloc(SAMP_MAX, sizeof *s_samp);
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = samp_handler; sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &sa, NULL);
    struct itimerval it = { { 0, 1000 }, { 0, 1000 } };
    setitimer(ITIMER_PROF, &it, NULL);
}
static void samp_stop(void)
{
    struct itimerval it = { { 0, 0 }, { 0, 0 } };
    setitimer(ITIMER_PROF, &it, NULL);
    const char* out = getenv("DELTA_SAMPLER_OUT");
    if (!out || !s_samp) return;
    FILE* f = fopen(out, "wb");
    if (!f) return;
    const u32 n = s_samp_n;
    fwrite(&n, 4, 1, f);
    fwrite(s_samp, sizeof *s_samp, n, f);
    fclose(f);
}
#else
static void samp_start(void) {}
static void samp_stop(void) {}
#endif

/* ---- (shadow-path) DELTA_SHADOW_STREAM=<frames>: city-like sun-shadow passes ----
 * A frame draws ~1,500 casters into a depth-only zeta (0x0F2F0000, no colour
 * target, colour mask 0) in three passes (cascades), then a main pass over a
 * share of the same meshes. Casters are static meshes in guest memory (a
 * float3 position in a 32-byte interleaved vertex, u16 triangle lists of up to
 * three 256-index batches) drawn through two transform programs (opaque:
 * v0 + c256..259; cutout: v0, v8 + c256..259 + c467, a texture-and-discard
 * fragment program), one transform burst (c256..259) and the mesh's own vertex
 * and index offsets per draw, so a draw changes only those; about 17 % of the
 * draws repeat the draw before. DELTA_SHADOW_DYNAMIC=<percent> adds meshes that
 * move to a new address every frame (skinned characters: never cached).
 * With DELTA_BENCH=1 nothing is logged (timing only). */
#define SH_VTX_BASE   0x00100000u
#define SH_DYN_BASE   0x00580000u
#define SH_IDX_BASE   0x00600000u
#define SH_STRIDE     32u
#define SH_MESHES     384u
#define SH_DYN_MESHES 64u
#define SH_ZETA       0x0F2F0000u
#define SH_FP_OPAQUE  FP_A_LOCAL
#define SH_FP_CUTOUT  FP_B_LOCAL
#define SH_FP_MAIN    FP_C_LOCAL
typedef struct { u32 voff, ioff, nv, nidx; int cutout; } sh_mesh;
static sh_mesh s_shm[SH_MESHES + SH_DYN_MESHES];
static u32 s_sh_dyn_pct;
static u32 s_sh_dyn_frame;
static u32 s_sh_scale = 100;

static void sh_put_vertices(u32 off, u32 nv, u32 seed)
{
    for (u32 i = 0; i < nv; i++) {
        float f[8];
        for (u32 c = 0; c < 8; c++) f[c] = (float)((i * 7u + c * 5u + seed * 13u) % 61u) / 30.0f - 1.0f;
        for (u32 c = 0; c < 8; c++) put_be32(vm_base + off + i * SH_STRIDE + c * 4u, f2u(f[c]));
    }
}
static void sh_build(void)
{
    static const u32 sizes[] = { 24, 48, 96, 160, 256, 256 };
    u32 vcur = SH_VTX_BASE, icur = SH_IDX_BASE;
    for (u32 k = 0; k < SH_MESHES + SH_DYN_MESHES; k++) {
        sh_mesh* sm = &s_shm[k];
        const int dyn = k >= SH_MESHES;
        sm->nv = dyn ? 64u : sizes[rnd(6)] * s_sh_scale / 100u;   /* DELTA_SHADOW_SCALE: meshes at that percent of their size */
        if (sm->nv < 8u) sm->nv = 8u;
        sm->nidx = sm->nv * 3u > 765u ? 765u : sm->nv * 3u;
        sm->cutout = (rnd(100) < 38) ? 1 : 0;
        if (!dyn) { sm->voff = vcur; vcur += sm->nv * SH_STRIDE; sh_put_vertices(sm->voff, sm->nv, k); }
        else sm->voff = SH_DYN_BASE + (k - SH_MESHES) * 64u * SH_STRIDE;
        sm->ioff = icur; icur += (sm->nidx * 2u + 15u) & ~15u;
        for (u32 i = 0; i < sm->nidx; i++) {
            u32 v = (i * 5u + i / 3u) % sm->nv;
            if (i == 0) v = 0;
            if (i == sm->nidx - 1u) v = sm->nv - 1u;
            vm_base[sm->ioff + i * 2u] = (u8)(v >> 8); vm_base[sm->ioff + i * 2u + 1u] = (u8)v;
        }
    }
    assert(vcur < SH_DYN_BASE && icur < GUEST_LOCAL_EA);
}
static void sh_dyn_frame(void)   /* characters: new vertex bytes at a new address every frame */
{
    s_sh_dyn_frame++;
    for (u32 k = SH_MESHES; k < SH_MESHES + SH_DYN_MESHES; k++) {
        sh_mesh* sm = &s_shm[k];
        sm->voff = SH_DYN_BASE + (k - SH_MESHES) * 64u * SH_STRIDE + ((s_sh_dyn_frame & 1u) ? 64u * 64u * SH_STRIDE : 0u);
        sh_put_vertices(sm->voff, sm->nv, k + s_sh_dyn_frame * 31u);
    }
}
static void sh_state(u32 cutout)
{
    m(0x08E4, (cutout ? SH_FP_CUTOUT : SH_FP_OPAQUE) | 1u);
    if (cutout) bind_tex(0, TEX0_MAIN, 4); else unbind_tex(0);
    m(0x1EA0, cutout ? 32u : 16u);
    m(0x0310, 0u); m(0x0324, 0u);
    m(0x0A6C, 0x0201u); m(0x0A74, 1u); m(0x0A70, 1u);
    m(0x183C, 1u); m(0x1830, 0x0404u);
}
/* a method header's data words as the FIFO walker hands them over: guest (big-endian) byte order */
static void mbw(u32 method, int incr, const u32* w, u32 n)
{
    u32 t[80];
    assert(n <= 80u);
    for (u32 i = 0; i < n; i++) t[i] = __builtin_bswap32(w[i]);
    rsx_draw_engine_burst(method, incr, t, n);
}
static void sh_constants(u32 base, u32 rows)
{
    u32 w[16];
    mbw(0x1EFC, 0, &base, 1);
    for (u32 i = 0; i < rows * 4u; i++) w[i] = f2u((float)(rnd(1000)) / 500.0f - 1.0f);
    mbw(0x1F00, 1, w, rows * 4u);
}
static int s_sh_poison;   /* DELTA_SHADOW_POISON (a build with RSX_TEST_ENGINE_PROBES): the engine's successor hints are wild */
static int s_sh_cold;     /* DELTA_SHADOW_COLD (x86 only): the bytes of the draw after next are flushed from the caches */
static void sh_flush(const sh_mesh* sm)
{
#if defined(__x86_64__) || defined(__i386__)
    for (u32 o = 0; o < sm->nv * SH_STRIDE; o += 64u) __builtin_ia32_clflush(vm_base + sm->voff + o);
    for (u32 o = 0; o < sm->nidx * 2u; o += 64u) __builtin_ia32_clflush(vm_base + sm->ioff + o);
    __builtin_ia32_mfence();
#else
    (void)sm;
#endif
}
static void sh_draw_mesh(const sh_mesh* sm)
{
    u32 w[4];
#ifdef RSX_TEST_ENGINE_PROBES
    static u32 draws;
    if (s_sh_poison && rsx_test_poison_succ_hints && (++draws & 63u) == 0) rsx_test_poison_succ_hints();
#endif
    w[0] = 0x80000000u | sm->voff; mbw(0x1680, 1, w, 1);
    w[0] = sm->ioff;               mbw(0x181C, 1, w, 1);
    sh_constants(256, 4);
    if (sm->cutout) sh_constants(467, 1);
    w[0] = RSX_PRIMITIVE_TRIANGLES; mbw(0x1808, 0, w, 1);
    u32 nb = 0;
    for (u32 first = 0; first < sm->nidx; first += 256u) {
        const u32 n = sm->nidx - first > 256u ? 256u : sm->nidx - first;
        w[nb++] = first | ((n - 1u) << 24);
    }
    mbw(0x1824, 0, w, nb);
    w[0] = 0; mbw(0x1808, 0, w, 1);
}
static void run_shadow(u32 frames)
{
    rsx_draw_engine_set_backend(&g_rec);
    if (rsx_draw_engine_init(1280, 720) != 0) { printf("[FAIL] engine init\n"); exit(2); }
    sh_build();
    /* v0 position; v8 uv (cutout). Opaque (slot 16): MOV o1,v0 + MOV o0,c256..c259 row per instruction;
     * cutout (slot 32): the same plus MOV o2,v8 and c467 */
    u8 vo[5 * 16], vc[7 * 16];
    rsx_test_vp_mov_out(vo + 0, 0, RSX_TEST_VP_SWZ_IDENT, 1, 0);
    for (u32 i = 0; i < 4; i++) {
        u8* p = vo + (1u + i) * 16u;
        rsx_test_vp_mov_out(p, 0, RSX_TEST_VP_SWZ_IDENT, 0, i == 3);
        u32 d1, d2; memcpy(&d1, p + 4, 4); memcpy(&d2, p + 8, 4);
        d1 = (d1 & ~(0x3FFu << 12)) | ((256u + i) << 12);
        d2 = (d2 & ~(3u << 23)) | (3u << 23);
        memcpy(p + 4, &d1, 4); memcpy(p + 8, &d2, 4);
    }
    rsx_test_vp_mov_out(vc + 0, 0, RSX_TEST_VP_SWZ_IDENT, 1, 0);
    rsx_test_vp_mov_out(vc + 16, 8, RSX_TEST_VP_SWZ_IDENT, 3, 0);
    for (u32 i = 0; i < 5; i++) {
        u8* p = vc + (2u + i) * 16u;
        rsx_test_vp_mov_out(p, 0, RSX_TEST_VP_SWZ_IDENT, 0, i == 4);
        u32 d1, d2; memcpy(&d1, p + 4, 4); memcpy(&d2, p + 8, 4);
        d1 = (d1 & ~(0x3FFu << 12)) | ((i == 4 ? 467u : 256u + i) << 12);
        d2 = (d2 & ~(3u << 23)) | (3u << 23);
        memcpy(p + 4, &d1, 4); memcpy(p + 8, &d2, 4);
    }
    upload_vp(16, vo, 5);
    upload_vp(32, vc, 7);
    m(0x1EA0, 16);
    rsx_test_fp_mov_r0_col0(vm_base + GUEST_LOCAL_EA + FP_A_LOCAL, RSX_TEST_FP_SWZ_IDENT);
    rsx_test_fp_tex_r0_tc0(vm_base + GUEST_LOCAL_EA + FP_B_LOCAL, 0);
    rsx_test_fp_tex_r0_tc0(vm_base + GUEST_LOCAL_EA + FP_C_LOCAL, 0);
    for (u32 i = 0; i < 4096u; i++) { vm_base[TEX0_MAIN + i] = (u8)(i * 13u); vm_base[TEX1_MAIN + i] = (u8)(i * 7u + 1u); }
    /* position (attr 0, float3) and uv (attr 8, float2 at byte 12), both from the same 32-byte vertex */
    m(0x1740 + 0 * 4u, 2u | (3u << 4) | (SH_STRIDE << 8));
    m(0x1740 + 8 * 4u, 2u | (2u << 4) | (SH_STRIDE << 8));
    m(0x1680 + 8 * 4u, 0x80000000u | (SH_VTX_BASE + 12u));
    m(0x1820, 1u | (1u << 4));                          /* main, u16 */
    surface(RT_A_LOCAL);
    static u32 order[2048];
    const u32 N = 1500u;
    const char* sa = getenv("DELTA_SAMPLER_AFTER");
    const u32 sample_after = sa ? (u32)atoi(sa) : ~0u;
    for (u32 frame = 0; frame < frames; frame++) {
        if (frame == sample_after) samp_start();
        if (s_sh_dyn_pct) sh_dyn_frame();
        /* the frame's caster list: ~17 % repeat the draw before, s_sh_dyn_pct percent are characters,
         * opaque casters first, then the cutout ones (the game sorts a pass by pipeline) */
        u32 n = 0, prev = 0;
        for (int phase = 0; phase < 2; phase++) {
            u32 m0 = 0;
            for (u32 i = 0; i < N && m0 < N; i++) {
                u32 id;
                if (i && rnd(100) < 17) id = prev;
                else if (rnd(100) < s_sh_dyn_pct) id = SH_MESHES + rnd(SH_DYN_MESHES);
                else id = rnd(SH_MESHES);
                prev = id; m0++;
                if (s_shm[id].cutout == phase && n < 2048u) order[n++] = id;
            }
        }
        static const u32 keep[3] = { 62, 82, 100 };
        for (u32 pass = 0; pass < 3; pass++) {
            m(0x0214, SH_ZETA); m(0x0220, 0);
            /* each cascade has its own viewport: the surface part is taken whole at every pass (the viewport tail
             * of the transform constants is made again), not only at the first */
            m(0x0A20, f2u(128.0f - 8.0f * (float)pass)); m(0x0A24, f2u(128.0f - 4.0f * (float)pass));
            m(0x0A30, f2u(128.0f - 8.0f * (float)pass)); m(0x0A34, f2u(-128.0f + 4.0f * (float)pass));
            m(0x1D94, 0x03u);                           /* clear depth + stencil */
            int cur = -1;
            static u32 pl[2048];   /* the pass's draws: the casters its cascade keeps */
            u32 pn = 0;
            for (u32 i = 0; i < n; i++) if (rnd(100) < keep[pass]) pl[pn++] = order[i];
            for (u32 i = 0; i < pn; i++) {
                const sh_mesh* sm = &s_shm[pl[i]];
                if (cur != sm->cutout) { cur = sm->cutout; sh_state((u32)cur); }
                /* DELTA_SHADOW_COLD: the next draw's bytes are out of every cache when it comes, as they are on the
                 * console where a frame streams 24 MB of guest bytes through a 2 MB L2 */
                if (s_sh_cold && i + 1u < pn) sh_flush(&s_shm[pl[i + 1u]]);
                sh_draw_mesh(sm);
            }
        }
        /* the main pass: colour target again, the opaque meshes with the main fragment program */
        surface(RT_A_LOCAL);
        m(0x08E4, SH_FP_MAIN | 1u); bind_tex(0, TEX1_MAIN, 8);
        m(0x0310, 0u); m(0x0324, 0x01010101u);
        m(0x0A6C, 0x0203u); m(0x0A74, 1u); m(0x0A70, 1u);
        m(0x1EA0, 32);
        for (u32 i = 0; i < n; i += 3u) sh_draw_mesh(&s_shm[order[i]]);
        rsx_draw_engine_present();
    }
    samp_stop();
    rsx_draw_engine_shutdown();
}

int main(int argc, char** argv)
{
    if (argc < 2) { printf("usage: test_rsx_draw_delta <log file> [seed]\n"); return 2; }
    if (argc > 2) s_rng = (u32)strtoul(argv[2], NULL, 0);
    { const char* b = getenv("DELTA_BENCH"); s_bench = b ? atoi(b) : 0; }
    { const char* b = getenv("DELTA_PAIR_STRESS"); s_pair_stress = b && *b && *b != '0'; }
    { const char* b = getenv("DELTA_STEADY"); s_steady = b && *b && *b != '0'; }
#ifdef _WIN32
    vm_base = (u8*)VirtualAlloc(NULL, GUEST_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    vm_base = (u8*)calloc(1, GUEST_BYTES);
#endif
    if (!vm_base) { printf("[FAIL] guest memory\n"); return 2; }
    ppu_vm_size = GUEST_BYTES;
    const char* shadow_stream = getenv("DELTA_SHADOW_STREAM");
    const char* texincr_stream = getenv("DELTA_TEXINCR_STREAM");
    const char* texincr_bench = getenv("DELTA_TEXINCR_BENCH");
    if (texincr_bench && *texincr_bench && *texincr_bench != '0') {
        s_bench = 1;   /* no log: timing only */
        s_shadow_mode = 1;
        run_texincr_bench((u32)atoi(texincr_bench));
    } else
    if (texincr_stream && *texincr_stream && *texincr_stream != '0') {
        s_shadow_mode = 1;   /* the texture-cache counters and the sparse binds of the main stream are not this one's */
        run_texincr((u32)atoi(texincr_stream));
    } else
    if (shadow_stream && *shadow_stream && *shadow_stream != '0') {
        { const char* d = getenv("DELTA_SHADOW_DYNAMIC"); s_sh_dyn_pct = d ? (u32)atoi(d) : 0u; }
        { const char* d = getenv("DELTA_SHADOW_SCALE"); if (d && atoi(d) > 0) s_sh_scale = (u32)atoi(d); }
        s_sh_poison = getenv("DELTA_SHADOW_POISON") != NULL;
        s_sh_cold = getenv("DELTA_SHADOW_COLD") != NULL;
        s_shadow_mode = 1;
        run_shadow((u32)atoi(shadow_stream));
    } else
    run();
    const char* texture_timing = getenv("PS3RECOMP_ENG_TEX_TIMING");
    if (s_shadow_mode) {
        /* the shadow stream only checks that the engine ran it */
    } else if (texture_timing && !strcmp(texture_timing, "0")) {
        assert(g_rsx_tstat.n == 0 && g_rsx_tstat.ns == 0 && g_rsx_tstat.worst_ns == 0);
        assert(g_rsx_hattr.tex_new == 0 && g_rsx_hattr.tex_reup == 0);
        assert(g_rsx_hattr.tex_bytes == 0 && g_rsx_hattr.tex_ns == 0 && g_rsx_hattr.hash_ns == 0);
    } else {
        assert(g_rsx_tstat.n > 0 && g_rsx_hattr.tex_new > 0);
    }
    FILE* f = fopen(argv[1], "wb");
    if (!f) { printf("[FAIL] cannot write %s\n", argv[1]); return 2; }
    fwrite(s_log, 1, s_len, f);
    fclose(f);
    u32 lines = 0; for (size_t i = 0; i < s_len; i++) lines += s_log[i] == '\n';
    fprintf(stderr, "[test] draw_again %u, draw_vertices_ib_again %u\n", s_again, s_again_ib);
    printf("%u backend calls, log %016llX -> %s\n", lines, (unsigned long long)h64(s_log, s_len), argv[1]);
    return 0;
}
