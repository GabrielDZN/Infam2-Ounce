/*
 * (tex249) PS3RECOMP_VK_TEXSTATS=1, the backend's side: how draws get their descriptor sets, and what a per-frame set
 * memo or a bindless texture table could save. This file holds the state and the hooks the early functions use
 * (T249D_*), included where s_esamp is declared; vk_tex249_draw.inc holds the draw-time accounting that needs the
 * pipeline and set-cache types, included just before vk_eng_batch_set. See rsx_tex249.h for the sampling rules; the
 * state is written by the thread that records draws (the recording worker under PS3RECOMP_VK_BT) and read at present,
 * once vk_tq_sync has drained it.
 *
 * Counters are exact; the timed steps cover 1 batched draw in 64.
 */
#ifndef PS3RECOMP_VK_TEX249_INC
#define PS3RECOMP_VK_TEX249_INC

#include "rsx_tex249.h"

enum {
    T249D_B_MEMO, T249D_B_RING, T249D_B_PSET, T249D_B_INFOS, T249D_B_SAMPLER, T249D_B_TABLE, T249D_B_ALLOC,
    T249D_B_WRITE, T249D_B_STORE, T249D_B_TOTAL, T249D_BUCKETS
};
enum {
    T249D_C_DRAWS_SET, T249D_C_DRAWS_FAST, T249D_C_DRAWS_UNBATCHED, T249D_C_TEXTURED, T249D_C_UNITS,
    T249D_C_TEX_DISTINCT, T249D_C_TUP_TEX_NEW, T249D_C_TUP_TEX_REPEAT, T249D_C_TUP_TS_NEW, T249D_C_TUP_TS_REPEAT,
    T249D_C_TUP_KEY_NEW, T249D_C_TUP_KEY_REPEAT, T249D_C_SAME_AS_PREVIOUS,
    T249D_C_OC_MEMO_LAST, T249D_C_OC_RING, T249D_C_OC_PSET, T249D_C_OC_TABLE, T249D_C_OC_WRITTEN, T249D_C_OC_FAILED,
    T249D_C_WRITE_CALLS, T249D_C_DESCRIPTORS, T249D_C_PSET_NEW, T249D_C_PSET_RECYCLED, T249D_C_PSET_NONE,
    T249D_C_BATCH_LEASED, T249D_C_BATCH_FRESH, T249D_C_SAMPLER_NEW, T249D_C_INFOS_CALLS,
    T249D_C_SEEN_OVERFLOW, T249D_COUNTERS
};
static const char* const s_t249d_bucket_names[] = {
    "memo_last", "memo_ring", "pset_find", "image_infos", "sampler", "set_table", "set_alloc", "set_write", "store",
    "total"
};
static const char* const s_t249d_counter_names[] = {
    "draws_set", "draws_fast", "draws_unbatched", "textured", "units", "tex_distinct", "tup_tex_new", "tup_tex_repeat",
    "tup_ts_new", "tup_ts_repeat", "tup_key_new", "tup_key_repeat", "same_as_prev", "oc_memo_last", "oc_ring",
    "oc_pset", "oc_table", "oc_written", "oc_failed", "write_calls", "descriptors", "pset_new", "pset_recycled",
    "pset_none", "batch_leased", "batch_fresh", "sampler_new", "infos_calls", "seen_overflow"
};
_Static_assert(sizeof s_t249d_bucket_names / sizeof s_t249d_bucket_names[0] == T249D_BUCKETS, "a bucket has no name, or a name no bucket");
_Static_assert(sizeof s_t249d_counter_names / sizeof s_t249d_counter_names[0] == T249D_COUNTERS, "a counter has no name, or a name no counter");
_Static_assert(T249D_BUCKETS <= TEX249_BUCKETS, "the backend's buckets must fit tex249_state's arrays");
_Static_assert(T249D_COUNTERS <= TEX249_COUNTERS, "the backend's counters must fit tex249_state's array");
#define T249D_INNER_MASK (1u << T249D_B_SAMPLER)
#define T249D_SEEN_LOG2_HANDLES 13u
#define T249D_SEEN_LOG2_TUPLES  15u

static struct {
    tex249_state st;
    tex249_seen  handles, tuple_tex, tuple_ts, tuple_key;
    uint64_t     lap_at, total_at, previous_ts;
    uint32_t     frame, frame_draws;
} s_t249d = { .st = TEX249_STATE_INIT };

#define T249D_ON() (__builtin_expect(s_t249d.st.on > 0, 0))
#define T249D_COUNT(c) do { if (T249D_ON()) s_t249d.st.count[(c)]++; } while (0)
#define T249D_COUNT_ADD(c, v) do { if (T249D_ON()) s_t249d.st.count[(c)] += (v); } while (0)

static void vk_t249d_init(void)
{
    tex249_init(&s_t249d.st, T249D_INNER_MASK);
    if (s_t249d.st.on <= 0) return;
    const int seen_ok = tex249_seen_init(&s_t249d.handles, T249D_SEEN_LOG2_HANDLES) &&
                        tex249_seen_init(&s_t249d.tuple_tex, T249D_SEEN_LOG2_TUPLES) &&
                        tex249_seen_init(&s_t249d.tuple_ts, T249D_SEEN_LOG2_TUPLES) &&
                        tex249_seen_init(&s_t249d.tuple_key, T249D_SEEN_LOG2_TUPLES);
    if (!seen_ok) {
        tex249_seen_free(&s_t249d.handles); tex249_seen_free(&s_t249d.tuple_tex);
        tex249_seen_free(&s_t249d.tuple_ts); tex249_seen_free(&s_t249d.tuple_key);
        s_t249d.st.on = 0;
        return;
    }
    fprintf(stderr, "[tex249d] PS3RECOMP_VK_TEXSTATS: descriptor-set accounting on, a line every %u frame(s), clock read ~%llu ns\n",
            s_t249d.st.report_frames, (unsigned long long)s_t249d.st.clock_ns);
}

/* A step of vk_eng_batch_set is over: its calls count always, its time on the sampled draws. */
static void vk_t249d_lap(unsigned bucket)
{
    tex249_state* s = &s_t249d.st;
    s->calls[bucket]++;
    if (s->timing) s_t249d.lap_at = tex249_lap(s, bucket, s_t249d.lap_at);
}

static void vk_t249d_done(unsigned outcome_counter)
{
    tex249_state* s = &s_t249d.st;
    s->count[outcome_counter]++;
    s->calls[T249D_B_TOTAL]++;
    if (s->timing) {
        s->ns[T249D_B_TOTAL] += TEX249_NOW() - s_t249d.total_at;
        s->n[T249D_B_TOTAL]++;
        s->timing = 0;
    }
}

#define T249D_LAP(bucket) do { if (T249D_ON()) vk_t249d_lap(bucket); } while (0)
#define T249D_EXIT(bucket, outcome_counter) \
    do { if (T249D_ON()) { vk_t249d_lap(bucket); vk_t249d_done(outcome_counter); } } while (0)
#define T249D_TIMED_SAMPLER(expr) TEX249_TIMED(s_t249d.st, T249D_B_SAMPLER, expr)
/* vk_eng_write_set is about to run: one vkUpdateDescriptorSets of two buffers, the views and the samplers. */
#define T249D_NOTE_SET_WRITTEN() \
    do { if (T249D_ON()) { s_t249d.st.count[T249D_C_WRITE_CALLS]++; \
                           s_t249d.st.count[T249D_C_DESCRIPTORS] += 2u + 2u * RSX_MAX_TEXTURES; } } while (0)
/* A draw that reached the backend without a set of its own to make: the fast token's, or the unbatched path's. */
#define T249D_NOTE_DRAW(counter) \
    do { if (T249D_ON()) { s_t249d.st.count[(counter)]++; s_t249d.frame_draws++; } } while (0)

#endif
