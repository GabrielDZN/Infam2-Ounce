/*
 * PS3_SHADOW_LIST, backend half: draws one prepared group of shadow casters
 * with the program's instanced vertex shader. Included by the Switch backend
 * after vk_shadow_instances.inc and the multi-draw files.
 */
static int vk_fd_check(rsx_topology topology, u32 stride, VkDeviceSize vbytes, VkDeviceSize ibytes,
                       VkDeviceSize* ub_out, VkDeviceSize* lead_out);

static int vk_sl_occlusion_armed(void);

enum {
    VK_SL_MAX_INSTANCES = 64,
    VK_SL_ROWS_IN_BLOCK = 512,
    VK_SL_ROW_BYTES = 16,
    VK_SL_MATRIX_ROW = SHADOW_MATRIX_FIRST,
    VK_SL_MATRIX_ROWS = SHADOW_MATRIX_ROWS,
    VK_SL_DECORATE = 71,
    VK_SL_MEMBER_DECORATE = 72,
    VK_SL_BUILTIN = 11,
    VK_SL_BUILTIN_VERTEX_INDEX = 42,
    VK_SL_BUILTIN_BASE_VERTEX = 4424,
    VK_SL_BUILTIN_DRAW_INDEX = 4426,
};

/* What the last recorded engine draw bound, kept while compare mode watches. */
static struct {
    int watching, recorded;
    VkPipeline pipe, expected_pipe;
    VkBuffer vb, ib;
    VkDeviceSize vo, io, uniforms;
    u32 index_count, stride;
    float bias_const, bias_slope;
    u8 expected_rows[64 * VK_SL_ROW_BYTES];
} s_vk_sl;

static void vk_sl_note(VkPipeline pipe, VkBuffer vb, VkDeviceSize vo, VkBuffer ib, VkDeviceSize io,
                       u32 index_count, u32 stride, VkDeviceSize uniforms)
{
    s_vk_sl.recorded = 1;
    s_vk_sl.pipe = pipe;
    s_vk_sl.vb = vb; s_vk_sl.vo = vo; s_vk_sl.ib = ib; s_vk_sl.io = io;
    s_vk_sl.index_count = index_count; s_vk_sl.stride = stride; s_vk_sl.uniforms = uniforms;
}

/* A shared binding changes the vertex base. A multi-draw also advances DrawIndex. */
static int vk_sl_reads_draw_index(const vk_eng_pipe* p)
{
    static const vk_eng_pipe* seen;
    static vk_sc_key seen_key;
    static int answer, seen_indirect;
    const int indirect = s_vk.shadow_indirect.mode != 0;
    if (!(p->key_ok & 1)) return 1;
    if (p == seen && indirect == seen_indirect && p->key[0].a == seen_key.a && p->key[0].b == seen_key.b) return answer;
    const vk_sc_mem_ent* entry = vk_sc_mem_get(p->key[0]);
    if (!entry || entry->n <= 5) return 1;
    int reads = 0;
    for (size_t i = 5; i < entry->n;) {
        const u32 words = entry->w[i] >> 16, op = entry->w[i] & 0xFFFFu;
        if (!words || words > entry->n - i) return 1;
        if (op == VK_SL_DECORATE || op == VK_SL_MEMBER_DECORATE) {
            const u32 d = op == VK_SL_DECORATE ? 2 : 3;
            if (words <= d) return 1;
            if (entry->w[i + d] == VK_SL_BUILTIN) {
                if (words <= d + 1) return 1;
                const u32 id = entry->w[i + d + 1];
                if (id == VK_SL_BUILTIN_VERTEX_INDEX || id == VK_SL_BUILTIN_BASE_VERTEX ||
                    (indirect && id == VK_SL_BUILTIN_DRAW_INDEX)) { reads = 1; break; }
            }
        }
        i += words;
    }
    seen = p; seen_key = p->key[0]; seen_indirect = indirect; answer = reads;
    return reads;
}

/* The bound token's program, its instanced pipeline and how many objects one group may hold; 0: use today's path. */
static u32 vk_sl_ready(u32 topology, u32 stride, vk_eng_pipe** program, VkPipeline* instanced,
                       const shadow_rows** shared)
{
    VkDeviceSize ub, lead;
    if (s_fdb.on <= 0 || s_fdb.verify || vk_cg_active() || vk_sl_occlusion_armed() || vk_mdi_on()) return 0;
    if (vk_fd_check((rsx_topology)topology, stride, 0, 0, &ub, &lead) || !vk_shadow_allowed()) return 0;
    if (!s_fdt.pid || s_fdt.vs_gpu || s_fdt.vs_bytes != VK_SHADOW_VS_BYTES) return 0;
    if (!s_ecs.descriptor_valid || s_ecs.descriptor_generation != s_dset_gen || s_ecs.descriptor_cmd != s_vk.cmd ||
        s_ecs.descriptor_set != s_fdt.set) return 0;
    vk_eng_pipe* p = &s_epipe[s_fdt.pid - 1u];
    if (p->sblend || p->fbf_in || p->fbf_mask || vk_sl_reads_draw_index(p)) return 0;
    VkPipeline alternative = VK_NULL_HANDLE;
    if (shared) {
        *shared = NULL;
        if (s_vk.shadow_shared.mode) {
            alternative = vk_shadow_shared_variant(p, topology - 1u, s_fdt.pipe, shared);
            if (!alternative || !*shared || !p->shadow || (*shared)->count <= VK_SL_MATRIX_ROWS ||
                (*shared)->count > 64 || (*shared)->count != p->shadow->layout.count) {
                alternative = VK_NULL_HANDLE;
                *shared = NULL;
            }
        }
    }
    if (!alternative) alternative = vk_shadow_variant(p, topology - 1u, s_fdt.pipe);
    if (!alternative || !p->shadow || !p->shadow->layout.count) return 0;
    u32 capacity = VK_SL_ROWS_IN_BLOCK / p->shadow->layout.count;
    if (shared && *shared) {
        const u32 fixed = (*shared)->count - VK_SL_MATRIX_ROWS;
        capacity = (VK_SL_ROWS_IN_BLOCK - fixed) / VK_SL_MATRIX_ROWS;
    }
    if (capacity > VK_SL_MAX_INSTANCES) capacity = VK_SL_MAX_INSTANCES;
    const VkDeviceSize at = (s_batch.ucur + s_batch.ualign - 1u) & ~(s_batch.ualign - 1u);
    if (at > UINT32_MAX || at + VK_SHADOW_VS_BYTES > s_batch.uarena.size) return 0;
    if (program) *program = p;
    if (instanced) *instanced = alternative;
    return capacity;
}

static u32 vk_sl_room(void* user, rsx_topology topology, u32 stride)
{
    (void)user;
    const shadow_rows* shared;
    return vk_sl_ready((u32)topology, stride, NULL, NULL, &shared);
}

static int vk_sl_place(void* user, u32 vbuf, u32 vertex_bytes, u32 ibuf, u32 index_bytes, u32 stride,
                       rsx_be_shadow_mesh* out)
{
    (void)user;
    VkBuffer vb, ib;
    VkDeviceSize vo, io;
    if (!stride || !vk_vb_get(vbuf, vertex_bytes, &vb, &vo) || !vk_vb_get(ibuf, index_bytes, &ib, &io)) return 0;
    if (vo % stride || vo / stride > INT32_MAX || io % sizeof(u32) || io / sizeof(u32) > UINT32_MAX) return 0;
    out->vertex_buffer = s_vb.ent[vbuf].chunk;
    out->index_buffer = s_vb.ent[ibuf].chunk;
    out->vertex_offset = (s32)(vo / stride);
    out->first_index = (u32)(io / sizeof(u32));
    return 1;
}

static void vk_sl_rows(u8* out, const shadow_rows* layout, const u32* matrix_be)
{
    for (u32 r = 0; r < layout->count; r++) {
        const u32 row = layout->source[r];
        u8* to = out + VK_SL_ROW_BYTES * r;
        if (row >= VK_SL_MATRIX_ROW && row < VK_SL_MATRIX_ROW + VK_SL_MATRIX_ROWS) {
            u32 words[4];
            for (u32 w = 0; w < 4; w++) words[w] = __builtin_bswap32(matrix_be[4u * (row - VK_SL_MATRIX_ROW) + w]);
            memcpy(to, words, sizeof words);
        } else {
            memcpy(to, vk_shadow_engine_row(row), VK_SL_ROW_BYTES);
        }
    }
}

/* Only the structured planner guarantees that every other shader-visible
 * register stays fixed for the entire group. The matrices are contiguous. */
static void vk_sl_pack_shared(u8* out, const shadow_rows* layout, const rsx_be_shadow_group* group)
{
    const u32 common = layout->count - VK_SL_MATRIX_ROWS;
    for (u32 r = 0; r < common; ++r) {
        memcpy(out, vk_shadow_engine_row(layout->source[r]), VK_SL_ROW_BYTES);
        out += VK_SL_ROW_BYTES;
    }
    for (u32 i = 0; i < group->instances; ++i) {
        u32 matrix[4 * VK_SL_MATRIX_ROWS];
        const u32* in = group->matrices[i];
        for (u32 w = 0; w < 4 * VK_SL_MATRIX_ROWS; ++w) matrix[w] = __builtin_bswap32(in[w]);
        memcpy(out, matrix, sizeof matrix);
        out += sizeof matrix;
    }
}

/* Validation uses the ordinary layout and an independent mapping for the
 * shader's address. Nothing has been recorded or committed to the cursor. */
static int vk_sl_check_shared(const u8* out, const shadow_rows* original, const rsx_be_shadow_group* group)
{
    const u32 common = original->count - VK_SL_MATRIX_ROWS;
    u8 expected[64 * VK_SL_ROW_BYTES];
    for (u32 i = 0; i < group->instances; ++i) {
        vk_sl_rows(expected, original, group->matrices[i]);
        u32 fixed = 0;
        for (u32 r = 0; r < original->count; ++r) {
            const u32 row = original->source[r];
            const u32 slot = (row >= VK_SL_MATRIX_ROW && row < VK_SL_MATRIX_ROW + VK_SL_MATRIX_ROWS)
                ? common + i * VK_SL_MATRIX_ROWS + row - VK_SL_MATRIX_ROW : fixed++;
            if (memcmp(out + slot * VK_SL_ROW_BYTES, expected + r * VK_SL_ROW_BYTES, VK_SL_ROW_BYTES)) return 0;
        }
    }
    return 1;
}

static int vk_sl_can_rebind(void* user)
{
    (void)user;
    return s_vk.shadow_rebind.enabled != 0;
}

static int vk_sl_live_chunks(u32 vertex, u32 index)
{
    return vertex < s_vb.nchunks && index < s_vb.nchunks &&
           s_vb.chunk[vertex].buf && s_vb.chunk[index].buf;
}

/* A rejection must happen before the first draw so the planner can safely
 * replay the original words. Chunks were proven against the resident meshes. */
static int vk_sl_valid_changes(const rsx_be_shadow_group* group)
{
    if (!s_vk.shadow_rebind.enabled || !group->changes || group->change_count >= group->draw_count) return 0;
    u32 start = 0;
    for (u32 i = 0; i < group->change_count; ++i) {
        const rsx_be_shadow_binding* change = &group->changes[i];
        if (change->first_draw <= start || change->first_draw >= group->draw_count ||
            !vk_sl_live_chunks(change->vertex_buffer, change->index_buffer)) return 0;
        start = change->first_draw;
    }
    return 1;
}

static void vk_sl_record_ranges(const rsx_be_shadow_group* group)
{
    const VkDeviceSize zero = 0;
    u32 first = 0, vertex = group->vertex_buffer, index = group->index_buffer;
    pvkCmdBindVertexBuffers(s_vk.cmd, 0, 1, &s_vb.chunk[vertex].buf, &zero);
    pvkCmdBindIndexBuffer(s_vk.cmd, s_vb.chunk[index].buf, 0, VK_INDEX_TYPE_UINT32);
    vk_sl_rebind* rebind = &s_vk.shadow_rebind;
    for (u32 i = 0; i < group->change_count; ++i) {
        const rsx_be_shadow_binding* change = &group->changes[i];
        vk_sl_record_draws(&s_vk.shadow_indirect, s_vk.cmd, s_batch.uarena.buf, s_batch.uarena.ptr,
                           s_batch.uarena.size, &s_batch.ucur, group, first, change->first_draw);
        first = change->first_draw;
        if (change->vertex_buffer != vertex) {
            vertex = change->vertex_buffer;
            pvkCmdBindVertexBuffers(s_vk.cmd, 0, 1, &s_vb.chunk[vertex].buf, &zero);
        } else ++rebind->same_vertex;
        if (change->index_buffer != index) {
            index = change->index_buffer;
            pvkCmdBindIndexBuffer(s_vk.cmd, s_vb.chunk[index].buf, 0, VK_INDEX_TYPE_UINT32);
        } else ++rebind->same_index;
    }
    vk_sl_record_draws(&s_vk.shadow_indirect, s_vk.cmd, s_batch.uarena.buf, s_batch.uarena.ptr,
                       s_batch.uarena.size, &s_batch.ucur, group, first, group->draw_count);
    if (group->change_count) {
        ++rebind->groups;
        rebind->ranges += 1 + group->change_count;
    }
}

static int vk_sl_group(void* user, const rsx_be_shadow_group* group)
{
    (void)user;
    vk_shadow_flush();
    vk_eng_pipe* p;
    VkPipeline instanced;
    const shadow_rows* shared;
    const u32 capacity = vk_sl_ready((u32)group->topology, group->stride, &p, &instanced, &shared);
    if (!capacity || !group->draw_count || group->draw_count > group->instances || group->instances > capacity ||
        !group->draws || !group->matrices) return 0;
    if (!vk_sl_live_chunks(group->vertex_buffer, group->index_buffer)) return 0;
    if (group->change_count && !vk_sl_valid_changes(group)) return 0;
    const shadow_rows* layout = &p->shadow->layout;
    const VkDeviceSize at = (s_batch.ucur + s_batch.ualign - 1u) & ~(s_batch.ualign - 1u);
    vk_sl_shared* state = &s_vk.shadow_shared;
    u8* out = (u8*)s_batch.uarena.ptr + at;
    if (shared) {
        const u32 common = shared->count - VK_SL_MATRIX_ROWS;
        vk_sl_pack_shared(out, shared, group);
        if (state->mode == 2) {
            ++state->compared;
            if (!vk_sl_check_shared(out, layout, group)) {
                ++state->differ;
                return 0;
            }
        }
        s_batch.ucur = at + (common + group->instances * VK_SL_MATRIX_ROWS) * VK_SL_ROW_BYTES;
        ++state->groups;
        state->instances += group->instances;
        state->saved += common * (group->instances - 1);
    } else {
        if (state->mode) ++state->fallback;
        const VkDeviceSize block = (VkDeviceSize)layout->count * VK_SL_ROW_BYTES;
        s_batch.ucur = at + block * group->instances;
        for (u32 i = 0; i < group->instances; i++)
            vk_sl_rows(out + block * i, layout, group->matrices[i]);
    }

    const u32 offsets[2] = { (u32)at, s_ecs.descriptor_offsets[1] };
    pvkCmdBindPipeline(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, instanced);
    pvkCmdBindDescriptorSets(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_g.pipe_layout, 0, 1, &s_fdt.set, 2, offsets);
    vk_sl_record_ranges(group);
    /* The token and the state filter describe the ordinary pipeline and set; the buffers are bound again by the next draw. */
    pvkCmdBindPipeline(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_fdt.pipe);
    pvkCmdBindDescriptorSets(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_g.pipe_layout, 0, 1, &s_fdt.set, 2,
                             s_ecs.descriptor_offsets);
    s_ecs.vb = VK_NULL_HANDLE; s_ecs.ib = VK_NULL_HANDLE;
    s_batch.merged += group->instances;
    s_batch.draws += group->instances;
    return 1;
}

/* Compare mode: remembers what the instanced path would use for the next draw. */
static int vk_sl_watch(void* user, rsx_topology topology, u32 stride)
{
    (void)user;
    vk_eng_pipe* p;
    s_vk_sl.watching = s_vk_sl.recorded = 0;
    if (!vk_sl_ready((u32)topology, stride, &p, NULL, NULL)) return 0;
    s_vk_sl.expected_pipe = s_fdt.pipe;
    s_vk_sl.bias_const = s_e2.bias_const; s_vk_sl.bias_slope = s_e2.bias_slope;
    for (u32 r = 0; r < p->shadow->layout.count; r++)
        memcpy(s_vk_sl.expected_rows + VK_SL_ROW_BYTES * r, vk_shadow_engine_row(p->shadow->layout.source[r]),
               VK_SL_ROW_BYTES);
    s_vk_sl.watching = 1;
    return 1;
}

/* RSX_BE_SHADOW_DIFF_* for every field of the watched draw that differs from the prediction. */
static u32 vk_sl_compare(void* user, const rsx_be_shadow_mesh* mesh, u32 index_count, u32 stride, const u32* matrix_be)
{
    (void)user;
    const int watched = s_vk_sl.watching && s_vk_sl.recorded && s_fdt.pid;
    s_vk_sl.watching = 0;
    if (!watched) return RSX_BE_SHADOW_DIFF_NOT_RECORDED;
    u32 diff = 0;
    if (s_vk_sl.vb != s_vb.chunk[mesh->vertex_buffer].buf) diff |= RSX_BE_SHADOW_DIFF_VERTEX_BUFFER;
    if (s_vk_sl.vo != (VkDeviceSize)mesh->vertex_offset * stride) diff |= RSX_BE_SHADOW_DIFF_VERTEX_OFFSET;
    if (s_vk_sl.ib != s_vb.chunk[mesh->index_buffer].buf) diff |= RSX_BE_SHADOW_DIFF_INDEX_BUFFER;
    if (s_vk_sl.io != (VkDeviceSize)mesh->first_index * sizeof(u32)) diff |= RSX_BE_SHADOW_DIFF_FIRST_INDEX;
    if (s_vk_sl.index_count != index_count) diff |= RSX_BE_SHADOW_DIFF_INDEX_COUNT;
    if (s_vk_sl.stride != stride) diff |= RSX_BE_SHADOW_DIFF_STRIDE;
    if (s_vk_sl.pipe != s_vk_sl.expected_pipe) diff |= RSX_BE_SHADOW_DIFF_PIPELINE;
    if (s_vk_sl.bias_const != s_e2.bias_const || s_vk_sl.bias_slope != s_e2.bias_slope) diff |= RSX_BE_SHADOW_DIFF_BIAS;
    const vk_eng_pipe* p = &s_epipe[s_fdt.pid - 1u];
    if (!p->shadow) return diff | RSX_BE_SHADOW_DIFF_NOT_RECORDED;
    const u8* drawn = (const u8*)s_batch.uarena.ptr + s_vk_sl.uniforms;
    for (u32 r = 0; r < p->shadow->layout.count; r++) {
        const u32 row = p->shadow->layout.source[r];
        const u8* actual = drawn + VK_SL_ROW_BYTES * row;
        if (row >= VK_SL_MATRIX_ROW && row < VK_SL_MATRIX_ROW + VK_SL_MATRIX_ROWS) {
            u32 words[4];
            for (u32 w = 0; w < 4; w++) words[w] = __builtin_bswap32(matrix_be[4u * (row - VK_SL_MATRIX_ROW) + w]);
            if (memcmp(actual, words, sizeof words)) diff |= RSX_BE_SHADOW_DIFF_MATRIX_ROWS;
        } else if (memcmp(actual, s_vk_sl.expected_rows + VK_SL_ROW_BYTES * r, VK_SL_ROW_BYTES)) {
            diff |= RSX_BE_SHADOW_DIFF_OTHER_ROWS;
        }
    }
    return diff;
}

static const rsx_be_shadow_ops s_vk_shadow_ops = {
    .room = vk_sl_room, .place = vk_sl_place, .group = vk_sl_group, .watch = vk_sl_watch, .compare = vk_sl_compare,
    .can_rebind = vk_sl_can_rebind,
};
