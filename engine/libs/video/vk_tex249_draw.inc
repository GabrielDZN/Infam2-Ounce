/*
 * (tex249) PS3RECOMP_VK_TEXSTATS=1: the draw-time accounting of the descriptor sets. Included just before
 * vk_eng_batch_set, after vk_dset_persist.inc (it reads the persistent cache's slot). State and hooks: vk_tex249.inc.
 *
 * Per frame it answers: how many textures did the batched draws bind, how many different texture tuples were there, how
 * many times did a draw bring back a tuple already seen this frame (the hits a per-frame tuple-to-set memo would get),
 * and how many sets did the draws really allocate and write. A tuple is the units' texture handles; the second form adds
 * the sampler states of the units the set is written for; the third is the whole set key (buffer, block sizes, masks).
 */
#ifndef PS3RECOMP_VK_TEX249_DRAW_INC
#define PS3RECOMP_VK_TEX249_DRAW_INC

#define T249D_HASH_SEED 0x9E3779B97F4A7C15ull

static inline uint64_t vk_t249d_hash_bytes(uint64_t hash, const void* data, size_t bytes)
{
    const unsigned char* cursor = (const unsigned char*)data;
    for (; bytes >= sizeof(uint64_t); bytes -= sizeof(uint64_t), cursor += sizeof(uint64_t)) {
        uint64_t word;
        memcpy(&word, cursor, sizeof word);
        hash = tex249_mix(hash, word);
    }
    uint64_t tail = 0;
    memcpy(&tail, cursor, bytes);
    return tex249_mix(hash, tail);
}

static inline void vk_t249d_count_tuple(tex249_seen* seen, uint64_t tuple, unsigned counter_new, unsigned counter_repeat)
{
    s_t249d.st.count[tex249_seen_test_and_add(seen, tuple) ? counter_repeat : counter_new]++;
}

/* A batched draw is about to ask for its set. Everything here is outside the timed steps. The vertex block's buffer is the
 * uniform arena unless the vertex window was written by the GPU (PS3_VK_CONST_GPU); only then does it enter the set key. */
static __attribute__((noinline)) void vk_t249d_begin(VkBuffer vbuffer, VkBuffer ubuffer)
{
    tex249_state* s = &s_t249d.st;
    const u32 unit_mask = s_e2.tex_mask & ((1u << RSX_MAX_TEXTURES) - 1u);
    u32 sampler_mask = unit_mask, cube_mask = 0, volume_mask = 0;
    if (s_e2.pipeline && s_e2.pipeline <= VK_ENG_MAX_PIPE) {
        const vk_eng_pipe* pipeline = &s_epipe[s_e2.pipeline - 1];
        cube_mask = pipeline->cube_mask;
        volume_mask = pipeline->vol_mask;
        sampler_mask |= cube_mask | volume_mask;
    }
    s->count[T249D_C_DRAWS_SET]++;
    s_t249d.frame_draws++;
    if (unit_mask) {
        s->count[T249D_C_TEXTURED]++;
        s->count[T249D_C_UNITS] += (u64)__builtin_popcount(unit_mask);
        uint64_t texture_tuple = tex249_mix(T249D_HASH_SEED, unit_mask);
        for (u32 pending = unit_mask; pending; pending &= pending - 1u) {
            const u32 unit = (u32)__builtin_ctz(pending), handle = s_e2.tex[unit];
            texture_tuple = tex249_mix(texture_tuple, ((uint64_t)unit << 32) | handle);
            if (handle && !tex249_seen_test_and_add(&s_t249d.handles, handle)) s->count[T249D_C_TEX_DISTINCT]++;
        }
        uint64_t sampler_tuple = tex249_mix(texture_tuple, sampler_mask);
        for (u32 pending = sampler_mask; pending; pending &= pending - 1u)
            sampler_tuple = vk_t249d_hash_bytes(sampler_tuple, &s_e2.samp[(u32)__builtin_ctz(pending)],
                                                sizeof s_e2.samp[0]);
        uint64_t set_key = tex249_mix(sampler_tuple, (uint64_t)(uintptr_t)ubuffer);
        if (vbuffer != ubuffer) set_key = tex249_mix(set_key, (uint64_t)(uintptr_t)vbuffer);
        set_key = tex249_mix(set_key, ((uint64_t)(s_e2.vs_bytes ? s_e2.vs_bytes : 16u) << 32) |
                                      (s_e2.ps_bytes ? s_e2.ps_bytes : 16u));
        set_key = tex249_mix(set_key, ((uint64_t)cube_mask << 32) | volume_mask);
        vk_t249d_count_tuple(&s_t249d.tuple_tex, texture_tuple, T249D_C_TUP_TEX_NEW, T249D_C_TUP_TEX_REPEAT);
        vk_t249d_count_tuple(&s_t249d.tuple_ts, sampler_tuple, T249D_C_TUP_TS_NEW, T249D_C_TUP_TS_REPEAT);
        vk_t249d_count_tuple(&s_t249d.tuple_key, set_key, T249D_C_TUP_KEY_NEW, T249D_C_TUP_KEY_REPEAT);
        if (sampler_tuple == s_t249d.previous_ts) s->count[T249D_C_SAME_AS_PREVIOUS]++;
        s_t249d.previous_ts = sampler_tuple;
    }
    s->inner_ns = 0;
    s->timing = tex249_sample(s);
    if (s->timing) s_t249d.total_at = s_t249d.lap_at = TEX249_NOW();
}

typedef struct {
    unsigned long long pset_new, pset_recycled, pset_none, batch_fresh;
} vk_t249d_alloc_snapshot;
static vk_t249d_alloc_snapshot s_t249d_alloc;

static void vk_t249d_alloc_before(const vk_pset_slot* pset_slot)
{
    s_t249d_alloc.pset_new = pset_slot ? pset_slot->n_alloc : 0u;
    s_t249d_alloc.pset_recycled = pset_slot ? pset_slot->recycle : 0u;
    s_t249d_alloc.pset_none = pset_slot ? pset_slot->none : 0u;
    s_t249d_alloc.batch_fresh = s_batch_sets[s_fif_cur].fresh;
}

/* The set came from the persistent cache (`from_pset`) or the batch pool; which way, and whether a vkAllocateDescriptorSets ran. */
static void vk_t249d_alloc_after(const vk_pset_slot* pset_slot, int from_pset, int got_set)
{
    tex249_state* s = &s_t249d.st;
    if (pset_slot) {
        s->count[T249D_C_PSET_NEW] += pset_slot->n_alloc - s_t249d_alloc.pset_new;
        s->count[T249D_C_PSET_RECYCLED] += pset_slot->recycle - s_t249d_alloc.pset_recycled;
        s->count[T249D_C_PSET_NONE] += pset_slot->none - s_t249d_alloc.pset_none;
    }
    if (from_pset || !got_set) return;
    const unsigned long long fresh = s_batch_sets[s_fif_cur].fresh - s_t249d_alloc.batch_fresh;
    s->count[T249D_C_BATCH_FRESH] += fresh;
    s->count[T249D_C_BATCH_LEASED] += fresh ? 0u : 1u;
}

/* RSX frame boundary as the backend sees it, from rsx_vulkan_backend_present (the recorder is idle): the window's
 * lines every PS3RECOMP_VK_TEXSTATS_FRAMES frames that had draws. */
static void vk_t249d_frame_end(void)
{
    tex249_state* s = &s_t249d.st;
    if (s->on <= 0 || !s_t249d.frame_draws) return;
    s_t249d.frame_draws = 0;
    s->count[T249D_C_SEEN_OVERFLOW] += s_t249d.handles.overflow + s_t249d.tuple_tex.overflow +
                                       s_t249d.tuple_ts.overflow + s_t249d.tuple_key.overflow;
    s_t249d.handles.overflow = s_t249d.tuple_tex.overflow = s_t249d.tuple_ts.overflow = s_t249d.tuple_key.overflow = 0;
    tex249_seen_next_frame(&s_t249d.handles);
    tex249_seen_next_frame(&s_t249d.tuple_tex);
    tex249_seen_next_frame(&s_t249d.tuple_ts);
    tex249_seen_next_frame(&s_t249d.tuple_key);
    s_t249d.previous_ts = 0;
    s_t249d.frame++;
    if (++s->window_frames < s->report_frames) return;
    tex249_line line;
    tex249_format_timing(&line, s, "tex249d", s_t249d.frame, s_t249d_bucket_names, T249D_BUCKETS);
    fprintf(stderr, "%s\n", line.text);
    tex249_format_counts(&line, s, "tex249d", "counts", s_t249d.frame, s_t249d_counter_names, T249D_COUNTERS);
    fprintf(stderr, "%s\n", line.text);
    tex249_reset_window(s);
}

#endif
