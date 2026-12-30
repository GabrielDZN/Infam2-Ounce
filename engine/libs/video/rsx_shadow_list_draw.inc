/*
 * PS3_SHADOW_LIST, engine half (0 off, 1 on, 2 compare): the proof that a
 * remembered mesh still holds, the hooks of rsx_shadow_list_plan.inc and the
 * job 204 list consumer. Included by rsx_draw_engine.c after rsx_draw_fast.inc.
 */
#include "ps3emu/rsx_shadow_list.h"

typedef struct {
    eng_ic_entry* ic;
    u64 ic_key, ic_content;
    u64 vc_key, vc_content;
    const u8* index_run;
    const u8* span[2];
    u32 span_bytes[2];
    u32 index_bytes, ibuf, vbuf, vc_index, vertices, indices, translation;
    u8 spans;
} shadow_proof;

#include "rsx_shadow_list_plan.inc"
#include "rsx_shadow_packet.inc"

enum {
    SL_OFF = 0,
    SL_ON = 1,
    SL_COMPARE = 2,
    SL_MIN_OBJECTS = 4,
    SL_REPORT_MS = 10000,
    SL_REG_VERTEX_DATA_BASE = 0x1738,
    SL_REG_DIVIDER_OPERATION = 0x1FC0,
    SL_REG_STREAM_OFFSET = 0x1680,
    SL_REG_STREAM_FORMAT = 0x1740,
    SL_REG_STREAM_CURRENT = 0x1C00,
    SL_REG_BEGIN_END = 0x1808,
    SL_REG_INDEX_BATCH = 0x1824,
    SL_REG_CONSTANT_ID = 0x1EFC,
    SL_REG_CONSTANT_LOAD = 0x1F00,
};

typedef struct {
    u32 object_count, stream_count;
    u16 stream_method[RSX_SHADOW_MAX_STREAMS];
    rsx_shadow_object final_state;
} shadow_record;

_Static_assert(sizeof(rsx_shadow_span) == sizeof(rsx_job204_span), "the decoder reads the hand-over's spans");

typedef struct {
    const rsx_job204_view* view;
    const rsx_shadow_list* list;
    rsx_job204_offer offer;
    u64 layout;
    int layout_valid;
    u32 batched;
} shadow_call;

static struct {
    int mode;
    bool two_way;
} s_sl_config = {.mode = -1};
static shadow_mesh_table s_sl_meshes;
static struct {
    u64 offered, structured, taken, not_usable, batched, instanced, groups, missed, no_room, bailed;
    u64 checked, different, not_predicted, alternate;
    u64 verdict[RSX_SHADOW_VERDICTS];
    u64 field[RSX_BE_SHADOW_DIFF_FIELDS + 2];
} s_sln;

/* The word path writes such a slot's list into guest memory before it reads it (eng_ix_begin). */
static int sl_in_edge_slot(const u8* run, u32 bytes)
{
    if (!vm_base || !spu_eidx_any_live()) return 0;
    const u32 ea = (u32)(run - vm_base);
    spu_eidx_view view;
    if (!spu_eidx_overlaps(ea, ea + bytes, &view, 1)) return 0;
    spu_eidx_release(&view);
    return 1;
}

/* Today's per-draw checks (eng_ic_probe, dc_fetch, eng_pair_try) on the remembered entries. */
static int eng_shadow_mesh_proven(const shadow_proof* p, u32 stride)
{
    if (!eng_ic_on() || !eng_vc_on() || eng_pair_mode() != 2 || rsx_wt_mode() != 0 ||
        p->translation != __atomic_load_n(&g_gcm_xlate_gen, __ATOMIC_ACQUIRE)) return 0;
    eng_ic_entry* e = p->ic;
    eng_vc_entry* ve = &s_vc[p->vc_index];
    if (e->key != p->ic_key || !e->ibuf || e->ibuf != p->ibuf || e->content != p->ic_content || e->unhashed || !e->seen ||
        e->skip_until > g.frames || e->span != p->vertices || e->n_draw != p->indices) return 0;
    if (ve->key != p->vc_key || !ve->vbuf || ve->vbuf != p->vbuf || ve->unhashed || ve->skip_until > g.frames ||
        ve->n != p->vertices || ve->stride != stride || ve->content != p->vc_content) return 0;
    if (eng_egpu_on()) {
        u32 lo, hi;
        spu_egpu_bounds(&lo, &hi);
        for (u32 k = 0; hi > lo && vm_base && k < p->spans; k++) {
            const u64 first = (u64)(p->span[k] - vm_base);
            if (first < hi && first + p->span_bytes[k] > lo) return 0;
        }
    }
    if (sl_in_edge_slot(p->index_run, p->index_bytes)) return 0;
    /* The entries' own proofs cover these bytes: same keys, and the IO mapping was compared above. */
    const u32 epoch = eng_he_epoch();
    const int index_proven = epoch && e->proof == epoch && e->proof_xgen == p->translation;
    eng_he_count(epoch, index_proven, p->index_bytes);
    if (!eng_he_skips(index_proven)) {
        const u64 content = eng_hash_span(p->index_run, p->index_bytes, RSX_INDEX_HASH_SEED, ENG_STAMP_INDEX);
        if (epoch) {
            eng_he_judge(index_proven, p->index_run, p->index_bytes, p->ic_content, content);
            e->proof = content == p->ic_content ? epoch : 0;
            e->proof_xgen = p->translation;
        }
        if (content != p->ic_content) return 0;
    }
    const int vertices_proven = epoch && ve->proof == epoch;
    u64 span_bytes = 0;
    for (u32 k = 0; k < p->spans; k++) span_bytes += p->span_bytes[k];
    eng_he_count(epoch, vertices_proven, span_bytes);
    if (!eng_he_skips(vertices_proven)) {
        u64 content = RSX_VERTEX_HASH_SEED;
        for (u32 k = 0; k < p->spans; k++)
            content = eng_hash_span(p->span[k], p->span_bytes[k], content, ENG_STAMP_PAIR);
        if (epoch) {
            eng_he_judge(vertices_proven, p->span[0], span_bytes, p->vc_content, content);
            ve->proof = content == p->vc_content ? epoch : 0;
        }
        if (content != p->vc_content) return 0;
    }
    e->last_frame = g.frames;
    ve->last_frame = g.frames;
    return 1;
}

static int sl_place(const shadow_proof* p, u32 stride, rsx_be_shadow_mesh* out)
{
    return g.be->shadow->place(g.be->user, p->vbuf, p->vertices * stride, p->ibuf, p->indices * 4u, stride, out);
}

static bool sl_proven(void* context, const rsx_shadow_draw* draw, const shadow_mesh* mesh)
{
    (void)context;
    (void)draw;
    rsx_be_shadow_mesh at;
    return eng_shadow_mesh_proven(&mesh->proof, mesh->stride) && sl_place(&mesh->proof, mesh->stride, &at) &&
           at.vertex_buffer + 1u == mesh->vertex_buffer && at.index_buffer + 1u == mesh->index_buffer &&
           at.vertex_offset == mesh->vertex_offset && at.first_index == mesh->first_index;
}

/* Right after a word path draw: s_ic_cur, dc.vce (or s_dl_pv, when it took the last draw's vertices) and the pair way describe it. */
static bool sl_learn(void* context, const rsx_shadow_draw* draw, shadow_mesh* mesh)
{
    (void)context;
    eng_ic_entry* e = s_ic_cur;
    eng_vc_entry* ve = dc.vce ? (eng_vc_entry*)dc.vce : s_dl_pv;
    const u32 stride = dc.layout.stride;
    if (!s_ic_hit || !dc.vbuf_hit || !dc.vbuf || !e || !ve || ve->vbuf != dc.vbuf || !stride || s_eg.touch || s_eg.n ||
        dc.n_arr || dc.inl || dc.n_idx != 1u || eng_pair_mode() != 2 || rsx_wt_mode() != 0 || !eng_ic_on() || !eng_vc_on())
        return false;
    if (dc.idx[0].count != draw->index_count || dc.n_verts != e->span || ve->n != e->span || ve->stride != stride ||
        !e->ibuf || e->content != s_ic_cur_content || e->n_draw != draw->index_count - draw->index_count % 3u)
        return false;
    const u32 way = e->pair.mru;
    if (way >= ENG_PAIR_WAYS || !e->pair.sig[way] || e->pair.vidx[way] != (u16)(ve - s_vc) ||
        e->pair.vkey[way] != ve->key || e->pair.n[way] > 2u ||
        e->pair.sig[way] != eng_pair_sig(&dc.layout, eng_idx_base(), e)) return false;
    rsx_dsp_index_array ia;
    rsx_dsp_get_index_array(&g.rsx, &ia);
    const u32 size = ia.is_u32 ? 4u : 2u;
    const u32 bytes = dc.idx[0].count * size;
    const u8* run = eng_guest_ptr(NULL, ia.location ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL,
                                  ia.offset + dc.idx[0].first * size, bytes);
    if (!run) return false;
    shadow_proof* p = &mesh->proof;
    *p = (shadow_proof){
        .ic = e, .ic_key = e->key, .ic_content = e->content, .vc_key = ve->key, .vc_content = ve->content,
        .index_run = run, .index_bytes = bytes, .ibuf = e->ibuf, .vbuf = ve->vbuf, .vc_index = (u32)(ve - s_vc),
        .vertices = e->span, .indices = e->n_draw, .translation = e->pair.xgen[way], .spans = e->pair.n[way],
    };
    for (u32 k = 0; k < p->spans; k++) {
        p->span[k] = e->pair.host[way][k];
        p->span_bytes[k] = e->pair.len[way][k];
    }
    rsx_be_shadow_mesh at;
    if (!eng_shadow_mesh_proven(p, stride) || !sl_place(p, stride, &at)) return false;
    mesh->vertex_buffer = at.vertex_buffer + 1u;
    mesh->index_buffer = at.index_buffer + 1u;
    mesh->stride = stride;
    mesh->first_index = at.first_index;
    mesh->index_count = e->n_draw;
    mesh->vertex_offset = at.vertex_offset;
    return true;
}

/* Everything the mesh search reads that the list does not set, and which key word holds each stream the list does set. */
static u64 sl_layout(void* context)
{
    shadow_call* call = context;
    if (call->layout_valid) return call->layout;
    const u32* R = g.rsx.regs;
    u64 h = eng_vc_mix(0x6C62272E07BB0142ull, ((u64)dc.layout.mask << 32) | dc.layout.stride);
    h = eng_vc_mix(h, ((u64)R[SL_REG_VERTEX_DATA_BASE >> 2] << 32) | R[SL_REG_DIVIDER_OPERATION >> 2]);
    h = eng_vc_mix(h, ((u64)rsx_dsp_vertex_data_base_index(&g.rsx) << 32) | rsx_dsp_restart_index(&g.rsx));
    rsx_dsp_index_array ia;
    rsx_dsp_get_index_array(&g.rsx, &ia);
    h = eng_vc_mix(h, (u64)rsx_dsp_restart_index_enabled(&g.rsx, ia.is_u32));
    for (u32 slot = 0; slot < dc.layout.count; slot++) {
        const u32 a = dc.layout.attrs[slot] & 15u;
        const u32 offset_method = SL_REG_STREAM_OFFSET + 4u * a;
        u32 key_word = 0;
        for (u32 k = 0; k < call->list->stream_count; k++)
            if (call->list->stream_method[k] == offset_method) key_word = k + 1u;
        const u32* current = &R[(SL_REG_STREAM_CURRENT >> 2) + 4u * a];
        h = eng_vc_mix(h, ((u64)key_word << 40) | ((u64)a << 32) | (key_word ? 0u : R[offset_method >> 2]));
        h = eng_vc_mix(h, a ? R[(SL_REG_STREAM_FORMAT >> 2) + a] : 0u);
        h = eng_vc_mix(h, ((u64)current[0] << 32) | current[1]);
        h = eng_vc_mix(h, ((u64)current[2] << 32) | current[3]);
    }
    call->layout = h;
    call->layout_valid = 1;
    return h;
}

/* The state fd_draw would reuse and send nothing for, in the shadow map. */
static bool sl_reusable(void* context)
{
    shadow_call* call = context;
    call->layout_valid = 0;
    return s_fd_on > 0 && !s_fd_verify && s_rr_on <= 0 && s_replay_capture_enabled != 1 && s_dl_on > 0 && s_dl.valid &&
           s_dl.ev == s_dl_ev && s_dl.frame == g.frames && s_dl.surf_ok && s_dl.tex_ok &&
           !s_dl.acc && eng_is_shadow_caster(&g.rsx) && !(s_wide_box && s_hud_after) &&
           !(g.be->set_hud && s_hud_n != 0) && !g.vpc_full && dc.layout.stride &&
           __atomic_load_n(&s_fd_skipfp, __ATOMIC_RELAXED) <= 1 &&
           __atomic_load_n(&s_poly_offset, __ATOMIC_RELAXED) == s_dl.dyn_poly &&
           __atomic_load_n(&s_depth_clamp, __ATOMIC_RELAXED) == s_dl.dyn_clamp;
}

static u32 sl_room(void* context)
{
    (void)context;
    return g.be->shadow->room(g.be->user, RSX_TOPOLOGY_TRIANGLES, dc.layout.stride);
}

static bool sl_group(void* context, const rsx_shadow_draw* state, const uint32_t* const* matrices,
                     const shadow_command* commands, uint32_t command_count)
{
    (void)state;
    shadow_call* call = context;
    shadow_packet storage;
    const rsx_be_shadow_group group = shadow_make_group(&storage, matrices, commands, command_count);
    if (!group.draw_count || !g.be->shadow->group(g.be->user, &group)) return false;
    const u32 instances = group.instances;
    /* The engine's own effects of each draw, as fd_draw leaves them. */
    for (u32 i = 0; i < instances; i++) {
        if (++s_draw_serial == 0) s_draw_serial = 1;
        for (u32 b = 0; b < s_dl.nbumps; b++) g.surfaces[s_dl.bumps[b]].stamp = ++s_surf_clock;
        if (!s_dl.pipe_fixed) g.guest_draws++;
        fd_depth_written();
    }
    call->batched += instances;
    return true;
}

static void sl_replay(void* context, uint32_t first, uint32_t count)
{
    shadow_call* call = context;
    if (!count) return;
    rsx_job204_replay_spans(call->view, first, count, rsx_draw_engine_burst, call->offer);
    call->layout_valid = 0;
}

static void sl_events(void* context, const rsx_shadow_events* events)
{
    (void)context;
    g.rsx.regs[SL_REG_BEGIN_END >> 2] = events->begin_end_register;
    g.rsx.regs[SL_REG_INDEX_BATCH >> 2] = events->index_batch_register;
    g.rsx.current_primitive = events->current_primitive;
    g.rsx.in_begin_end = (int)events->in_begin_end;
    g.rsx.pair_packets = events->pair_packets;
}

static void sl_report(void)
{
    extern unsigned long long ps3_ms_now(void);
    static unsigned long long last;
    const unsigned long long now = ps3_ms_now();
    if (!last) last = now;
    if (now - last < SL_REPORT_MS) return;
    last = now;
    static const char* const field[] = { "vertex-buffer", "vertex-offset", "index-buffer", "first-index", "index-count",
        "stride", "pipeline", "depth-bias", "matrix-rows", "other-rows", "not-recorded", "registers", "events" };
    char line[1600];
    int n = snprintf(line, sizeof line, "[shadow-list] lists offered %llu structured %llu taken %llu not-usable %llu;"
                     " objects batched %llu instanced %llu groups %llu; word path: miss %llu no-room %llu bailed %llu;"
                     " declined by verdict:",
                     (unsigned long long)s_sln.offered,
                     (unsigned long long)__atomic_exchange_n(&s_sln.structured, 0, __ATOMIC_RELAXED),
                     (unsigned long long)s_sln.taken, (unsigned long long)s_sln.not_usable,
                     (unsigned long long)s_sln.batched, (unsigned long long)s_sln.instanced,
                     (unsigned long long)s_sln.groups, (unsigned long long)s_sln.missed,
                     (unsigned long long)s_sln.no_room, (unsigned long long)s_sln.bailed);
    for (u32 i = 1; i < RSX_SHADOW_VERDICTS && n > 0 && n < (int)sizeof line - 64; i++) {
        const u64 v = __atomic_exchange_n(&s_sln.verdict[i], 0, __ATOMIC_RELAXED);
        if (v) n += snprintf(line + n, sizeof line - (size_t)n, " %u=%llu", i, (unsigned long long)v);
    }
    if (s_sl_config.mode == SL_COMPARE && n > 0 && n < (int)sizeof line - 400) {
        n += snprintf(line + n, sizeof line - (size_t)n, "; compare: checked %llu different %llu not-predicted %llu",
                      (unsigned long long)s_sln.checked, (unsigned long long)s_sln.different,
                      (unsigned long long)s_sln.not_predicted);
        for (u32 i = 0; i < sizeof field / sizeof field[0] && n > 0 && n < (int)sizeof line - 64; i++)
            if (s_sln.field[i]) n += snprintf(line + n, sizeof line - (size_t)n, " %s=%llu", field[i],
                                              (unsigned long long)s_sln.field[i]);
    }
    if (n > 0 && n < (int)sizeof line - 1) { line[n++] = '\n'; line[n] = 0; }
    rsx_log_line(line, n, (int)sizeof line);
    if (s_sl_config.two_way) {
        n = snprintf(line, sizeof line, "[shadow-mesh] mode=%d alternate=%llu total=%llu\n", s_sl_config.mode,
                     (unsigned long long)s_sln.alternate,
                     (unsigned long long)(s_sl_config.mode == SL_COMPARE ? s_sln.checked : s_sln.batched));
        rsx_log_line(line, n, (int)sizeof line);
        s_sln.alternate = 0;
    }
    s_sln.offered = s_sln.taken = s_sln.not_usable = s_sln.batched = s_sln.instanced = s_sln.groups = 0;
    s_sln.missed = s_sln.no_room = s_sln.bailed = s_sln.checked = s_sln.different = s_sln.not_predicted = 0;
    memset(s_sln.field, 0, sizeof s_sln.field);
}

/* ---- compare: today's path draws everything ---- */

static struct {
    u32 regs[RSX_DSP_NUM_REGS];
    u32 rows[4][4];
} s_sl_expected;

static void sl_expected_burst(uint32_t method, int increment, const uint32_t* be_words, uint32_t count)
{
    for (u32 i = 0; i < count; i++) {
        const u32 value = __builtin_bswap32(be_words[i]);
        if (method == SL_REG_CONSTANT_ID) {
            if (!i) s_sl_expected.regs[method >> 2] = value;
            else {
                s_sl_expected.rows[(i - 1u) / 4u][(i - 1u) % 4u] = value;
                s_sl_expected.regs[(SL_REG_CONSTANT_LOAD >> 2) + i - 1u] = value;
            }
        } else {
            s_sl_expected.regs[(method + (increment ? 4u * i : 0u)) >> 2] = value;
        }
    }
}

static void sl_compare_list(shadow_call* call, const shadow_draw_hooks* hooks)
{
    const rsx_shadow_list* list = call->list;
    const u32 count = list->object_count;
    memcpy(s_sl_expected.regs, g.rsx.regs, sizeof s_sl_expected.regs);
    u32 done = list->objects[0].end_span + 1u;
    sl_replay(call, 0, done);
    if (!sl_reusable(call)) {
        sl_replay(call, done, call->view->span_count - done);
        s_sln.bailed++;
        return;
    }
    rsx_shadow_draw previous;
    rsx_shadow_list_resolve(list, 0, g.rsx.regs, &previous);
    shadow_mesh_learn(&s_sl_meshes, hooks, &previous);
    for (u32 k = 1; k < count; k++) {
        rsx_shadow_draw draw;
        rsx_shadow_list_resolve(list, k, s_sl_expected.regs, &draw);
        const shadow_match match = sl_reusable(call) && shadow_same_state(&draw, &previous)
            ? shadow_mesh_find(&s_sl_meshes, hooks, &draw, NULL) : (shadow_match){0};
        const shadow_mesh* mesh = match.mesh;
        const int predicted = mesh && g.be->shadow->watch(g.be->user, RSX_TOPOLOGY_TRIANGLES, mesh->stride);
        rsx_be_shadow_mesh at = {0};
        u32 index_count = 0, stride = 0;
        if (predicted) {
            at = (rsx_be_shadow_mesh){ .vertex_buffer = mesh->vertex_buffer - 1u,
                .index_buffer = mesh->index_buffer - 1u, .vertex_offset = mesh->vertex_offset,
                .first_index = mesh->first_index };
            index_count = mesh->index_count;
            stride = mesh->stride;
        }
        const u32 end = list->objects[k].end_span + 1u;
        sl_replay(call, done, end - done);
        done = end;
        if (predicted) {
            const u32 diff = g.be->shadow->compare(g.be->user, &at, index_count, stride, draw.matrix_be);
            s_sln.alternate += match.from_alternate;
            s_sln.checked++;
            s_sln.different += diff != 0;
            for (u32 f = 0; f < RSX_BE_SHADOW_DIFF_FIELDS; f++) s_sln.field[f] += (diff >> f) & 1u;
        } else {
            s_sln.not_predicted++;
        }
        previous = draw;
        if (sl_reusable(call)) shadow_mesh_learn(&s_sl_meshes, hooks, &draw);
    }
    sl_replay(call, done, call->view->span_count - done);
    rsx_shadow_list_registers(list, count, sl_expected_burst);
    int differ = 0;
    for (u32 i = 0; i < RSX_DSP_NUM_REGS; i++)
        if (i != SL_REG_BEGIN_END >> 2 && i != SL_REG_INDEX_BATCH >> 2 && i != SL_REG_CONSTANT_ID >> 2 &&
            (i < SL_REG_CONSTANT_LOAD >> 2 || i >= (SL_REG_CONSTANT_LOAD >> 2) + 32u))
            differ |= g.rsx.regs[i] != s_sl_expected.regs[i];
    differ |= memcmp(g.rsx.constants[RSX_SHADOW_MATRIX_ROW], s_sl_expected.rows, sizeof s_sl_expected.rows) != 0;
    s_sln.field[RSX_BE_SHADOW_DIFF_FIELDS] += differ;
    rsx_shadow_events events;
    if (rsx_shadow_list_events(list, count, &events))
        s_sln.field[RSX_BE_SHADOW_DIFF_FIELDS + 1] +=
            g.rsx.regs[SL_REG_BEGIN_END >> 2] != events.begin_end_register ||
            g.rsx.regs[SL_REG_INDEX_BATCH >> 2] != events.index_batch_register ||
            g.rsx.current_primitive != events.current_primitive || g.rsx.pair_packets != events.pair_packets;
}

/* ---- the consumer ---- */

static uint32_t sl_record_bytes(const rsx_job204_view* view)
{
    const u64 bytes = sizeof(shadow_record) + (u64)(view->span_count / 3u) * sizeof(rsx_shadow_object);
    return bytes > RSX_JOB204_MAX_RECORD_BYTES ? RSX_JOB204_MAX_RECORD_BYTES : (uint32_t)bytes;
}

static uint32_t sl_record(const rsx_job204_view* view, void* records, uint32_t capacity)
{
    if (capacity < sizeof(shadow_record) + sizeof(rsx_shadow_object)) return 0;
    shadow_record* record = records;
    rsx_shadow_list list = {
        .objects = (rsx_shadow_object*)(record + 1),
        .capacity = (uint32_t)((capacity - sizeof *record) / sizeof(rsx_shadow_object)),
    };
    if (!rsx_shadow_list_decode(view->words, view->word_count, (const rsx_shadow_span*)view->spans, view->span_count,
                                &list)) {
        __atomic_add_fetch(&s_sln.verdict[list.verdict], 1, __ATOMIC_RELAXED);
        return 0;
    }
    if (list.object_count < SL_MIN_OBJECTS) return 0;
    record->object_count = list.object_count;
    record->stream_count = list.stream_count;
    memcpy(record->stream_method, list.stream_method, sizeof record->stream_method);
    record->final_state = list.final_state;
    __atomic_add_fetch(&s_sln.structured, 1, __ATOMIC_RELAXED);
    return (uint32_t)(sizeof *record + list.object_count * sizeof(rsx_shadow_object));
}

static bool sl_draw(const rsx_job204_view* view, rsx_job204_burst burst, rsx_job204_offer offer)
{
    const shadow_record* record = view->records;
    sl_report();
    if (!record) return false;
    s_sln.offered++;
    if (eng_paused()) {
        s_sln.not_usable++;
        return false;
    }
    /* Another burst consumer is the split renderer; no shadow table is the threaded backend. */
    const char* why = burst != rsx_draw_engine_burst ? "split renderer" : !g.ready ? "engine not ready"
                    : !g.be->shadow ? "backend without grouped draws" : s_rr_on > 0 ? "replay check"
                    : s_fd_on == 0 || s_fd_verify ? "fast draw off or verifying" : NULL;
    if (why) {
        static int said;
        if (!said++) fprintf(stderr, "[shadow-list] not used: %s\n", why);
        s_sln.not_usable++;
        return false;
    }
    rsx_shadow_list list = {
        .objects = (rsx_shadow_object*)(record + 1), .capacity = record->object_count,
        .words = view->words, .spans = (const rsx_shadow_span*)view->spans,
        .object_count = record->object_count, .stream_count = record->stream_count,
        .final_state = record->final_state, .verdict = RSX_SHADOW_ACCEPTED,
    };
    memcpy(list.stream_method, record->stream_method, sizeof list.stream_method);
    shadow_call call = { .view = view, .list = &list, .offer = offer };
    const shadow_draw_hooks hooks = {
        .context = &call, .registers = g.rsx.regs, .burst = rsx_draw_engine_burst, .replay = sl_replay,
        .events = sl_events, .reusable = sl_reusable, .layout = sl_layout, .proven = sl_proven, .learn = sl_learn,
        .room = sl_room, .group = sl_group, .two_way = s_sl_config.two_way,
        .can_rebind = s_sl_config.mode == SL_ON && g.be->shadow->can_rebind && g.be->shadow->can_rebind(g.be->user),
    };
    s_sln.taken++;
    if (s_sl_config.mode == SL_COMPARE) {
        sl_compare_list(&call, &hooks);
        return true;
    }
    shadow_draw_counters counters = {0};
    shadow_list_draw(&list, view->span_count, &s_sl_meshes, &hooks, &counters);
    s_sln.batched += counters.batched;
    s_sln.alternate += counters.alternate;
    s_sln.instanced += counters.instanced;
    s_sln.groups += counters.groups;
    s_sln.missed += counters.missed;
    s_sln.no_room += counters.no_room;
    s_sln.bailed += counters.bailed;
    /* The skipped draws left the delta engine's snapshot older than the registers: no vertex or index reuse from it. */
    if (call.batched) s_dl.acc |= DLG_VTX | DLG_IDX;
    return true;
}

const rsx_job204_consumer* rsx_draw_engine_shadow_list_consumer(void)
{
    static const rsx_job204_consumer consumer = { .record_bytes = sl_record_bytes, .record = sl_record, .draw = sl_draw };
    if (s_sl_config.mode < 0) {
        const char* wanted = getenv("PS3_SHADOW_LIST");
        const char* table = getenv("PS3_RSX_JOB204_TABLE");
        const int mode = wanted ? atoi(wanted) : SL_OFF;
        s_sl_config.mode = mode == SL_ON || mode == SL_COMPARE ? mode : SL_OFF;
        if (s_sl_config.mode && !(table && !strcmp(table, "1"))) {
            fprintf(stderr, "[shadow-list] off: needs PS3_RSX_JOB204_TABLE=1\n");
            s_sl_config.mode = SL_OFF;
        } else if (s_sl_config.mode) {
            const char* mesh = getenv("PS3_SHADOW_MESH");
            s_sl_config.two_way = mesh && !strcmp(mesh, "1");
            fprintf(stderr, "[shadow-list] %s\n", s_sl_config.mode == SL_COMPARE ? "compare: today's path draws" : "on");
        }
    }
    return s_sl_config.mode ? &consumer : NULL;
}
