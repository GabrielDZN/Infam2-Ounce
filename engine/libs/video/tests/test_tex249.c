/*
 * Host proof of rsx_tex249.h and of the backend's accounting (vk_tex249.inc, vk_tex249_draw.inc): the sampling rate,
 * what the switch-off path leaves alone, exclusive timing, the per-frame seen sets, the line formats, and the
 * descriptor-set tuple counts, all on a fake clock and a stand-in for the backend's draw state.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t g_clock_ns;
static uint64_t g_clock_step_ns = 10;
static uint64_t fake_now(void) { g_clock_ns += g_clock_step_ns; return g_clock_ns; }
#define TEX249_NOW() fake_now()
#include "rsx_tex249.h"

typedef uint32_t u32;
typedef uint64_t u64;
typedef uint8_t u8;
typedef void* VkBuffer;
typedef void* VkDescriptorSet;
#define VK_NULL_HANDLE NULL
#define RSX_MAX_TEXTURES 16u
#define VK_ENG_MAX_PIPE 4u

typedef struct { u8 min_linear, mag_linear, mip_linear, mip_present, wrap_s, wrap_t, wrap_r, border; float min_lod, max_lod; } rsx_be_sampler_desc;
typedef struct { u32 cube_mask, vol_mask; } vk_eng_pipe;
typedef struct { u32 n_alloc; unsigned long long recycle, none; } vk_pset_slot;
typedef struct { unsigned long long fresh; } vk_batch_set_pool;

static vk_eng_pipe s_epipe[VK_ENG_MAX_PIPE];
static vk_batch_set_pool s_batch_sets[2];
static u32 s_fif_cur;
static struct {
    u32 pipeline, vs_bytes, ps_bytes, tex_mask, tex[RSX_MAX_TEXTURES];
    rsx_be_sampler_desc samp[RSX_MAX_TEXTURES];
} s_e2;

#include "vk_tex249.inc"
#include "vk_tex249_draw.inc"

static int expect_line(const tex249_line* line, const char* needle)
{
    if (strstr(line->text, needle)) return 1;
    fprintf(stderr, "missing \"%s\" in \"%s\"\n", needle, line->text);
    return 0;
}

static void test_sample_rate_is_one_in_sixty_four(void)
{
    tex249_state s = TEX249_STATE_INIT;
    unsigned hits = 0;
    const unsigned draws = 1u << 22;
    for (unsigned i = 0; i < draws; i++) hits += (unsigned)tex249_sample(&s);
    const double rate = (double)hits / (double)draws;
    assert(rate > 1.0 / 64.0 * 0.97 && rate < 1.0 / 64.0 * 1.03);
    tex249_state again = TEX249_STATE_INIT;
    unsigned again_hits = 0;
    for (unsigned i = 0; i < draws; i++) again_hits += (unsigned)tex249_sample(&again);
    assert(again_hits == hits);
}

static void test_off_leaves_state_and_evaluates_once(void)
{
    tex249_state s = TEX249_STATE_INIT;
    s.on = 0;
    s.timing = 1;
    const tex249_state before = s;
    int evaluations = 0;
    const int value = TEX249_TIMED(s, 3, (evaluations++, 42));
    const int bytes_value = TEX249_TIMED_BYTES(s, 4, 1000u, (evaluations++, 7));
    TEX249_OPEN(s, 5, t0);
    TEX249_CLOSE(s, 5, t0);
    TEX249_COUNT(s, 2);
    TEX249_COUNT_ADD(s, 2, 9u);
    assert(value == 42 && bytes_value == 7 && evaluations == 2);
    assert(!memcmp(&s, &before, sizeof s));
    s.on = -1;
    const tex249_state unread = s;
    (void)TEX249_TIMED(s, 3, (evaluations++, 1));
    assert(evaluations == 3 && !memcmp(&s, &unread, sizeof s));
}

static void test_on_counts_every_call_and_times_only_sampled(void)
{
    tex249_state s = TEX249_STATE_INIT;
    s.on = 1;
    s.timing = 0;
    int evaluations = 0;
    assert(TEX249_TIMED(s, 1, (evaluations++, 5)) == 5);
    assert(s.calls[1] == 1 && s.n[1] == 0 && s.ns[1] == 0 && evaluations == 1);
    s.timing = 1;
    g_clock_step_ns = 25;
    assert(TEX249_TIMED_BYTES(s, 1, 4096u, (evaluations++, 9)) == 9);
    assert(s.calls[1] == 2 && s.n[1] == 1 && s.ns[1] == 25 && s.bytes[1] == 4096u && evaluations == 2);
    TEX249_OPEN(s, 2, t0);
    TEX249_CLOSE(s, 2, t0);
    assert(s.calls[2] == 1 && s.n[2] == 1 && s.ns[2] == 25);
    TEX249_COUNT(s, 6);
    TEX249_COUNT_ADD(s, 6, 4u);
    assert(s.count[6] == 5);
    g_clock_step_ns = 10;
}

static void test_lookup_time_excludes_inner_buckets(void)
{
    enum { MEMO, PROBE, MISS, FAIL, HASH, UPLOAD, OTHER };
    tex249_state s = TEX249_STATE_INIT;
    s.on = 1;
    s.timing = 1;
    s.inner_mask = (1u << HASH) | (1u << UPLOAD);
    g_clock_step_ns = 100;
    uint64_t t0 = tex249_slot_begin(&s);
    s.outcome = TEX249_SLOT_MISS;
    (void)TEX249_TIMED(s, HASH, 0);
    (void)TEX249_TIMED(s, UPLOAD, 0);
    tex249_slot_end(&s, t0, MEMO, PROBE, MISS, FAIL);
    /* begin read t0 at 100; the two inner buckets read 200..300 and 400..500; slot_end read 600: lookup 500 - inner 200 */
    assert(s.ns[HASH] == 100 && s.ns[UPLOAD] == 100);
    assert(s.ns[MISS] == 300 && s.n[MISS] == 1 && s.calls[MISS] == 1);
    assert(s.ns[MEMO] == 0 && s.calls[MEMO] == 0 && s.ns[PROBE] == 0 && s.inner_ns == 0);
    t0 = tex249_slot_begin(&s);
    s.outcome = TEX249_SLOT_MEMO;
    tex249_slot_end(&s, t0, MEMO, PROBE, MISS, FAIL);
    assert(s.ns[MEMO] == 100 && s.calls[MEMO] == 1);
    t0 = tex249_slot_begin(&s);
    s.outcome = TEX249_SLOT_PROBE;
    tex249_slot_end(&s, t0, MEMO, PROBE, MISS, FAIL);
    assert(s.ns[PROBE] == 100 && s.calls[PROBE] == 1);
    t0 = tex249_slot_begin(&s);
    tex249_slot_end(&s, t0, MEMO, PROBE, MISS, FAIL);
    assert(s.ns[FAIL] == 100 && s.calls[FAIL] == 1 && s.calls[PROBE] == 1);
    s.timing = 0;
    t0 = tex249_slot_begin(&s);
    assert(t0 == 0);
    s.outcome = TEX249_SLOT_MEMO;
    tex249_slot_end(&s, t0, MEMO, PROBE, MISS, FAIL);
    assert(s.calls[MEMO] == 2 && s.n[MEMO] == 1 && s.ns[MEMO] == 100);
    g_clock_step_ns = 10;
}

static void test_lap_charges_time_since_the_last_lap(void)
{
    tex249_state s = TEX249_STATE_INIT;
    s.on = 1;
    s.inner_mask = 1u << 1;
    s.timing = 1;
    g_clock_step_ns = 40;
    uint64_t at = TEX249_NOW();
    s.inner_ns = 15;
    at = tex249_lap(&s, 0, at);
    assert(s.ns[0] == 25 && s.n[0] == 1 && s.inner_ns == 0);
    at = tex249_lap(&s, 2, at);
    assert(s.ns[2] == 40 && at == g_clock_ns);
    g_clock_step_ns = 10;
}

static void test_seen_set_is_per_frame_and_counts_overflow(void)
{
    tex249_seen seen;
    assert(tex249_seen_init(&seen, 4));
    assert(!tex249_seen_test_and_add(&seen, 0));
    assert(tex249_seen_test_and_add(&seen, 0));
    assert(!tex249_seen_test_and_add(&seen, 0x1234567800000000ull));
    assert(tex249_seen_test_and_add(&seen, 0x1234567800000000ull));
    tex249_seen_next_frame(&seen);
    assert(!tex249_seen_test_and_add(&seen, 0) && seen.used == 1);
    tex249_seen_next_frame(&seen);
    for (uint64_t key = 1; key <= 16; key++) assert(!tex249_seen_test_and_add(&seen, key));
    assert(seen.overflow == 0);
    assert(!tex249_seen_test_and_add(&seen, 1000) && seen.overflow == 1);
    assert(tex249_seen_test_and_add(&seen, 7) && seen.overflow == 1);
    tex249_seen_free(&seen);
    assert(!seen.entry);
    assert(!tex249_seen_test_and_add(&seen, 1));
}

static void test_mix_depends_on_values_and_order(void)
{
    assert(tex249_mix(1, 2) == tex249_mix(1, 2));
    assert(tex249_mix(1, 2) != tex249_mix(1, 3));
    assert(tex249_mix(tex249_mix(1, 2), 3) != tex249_mix(tex249_mix(1, 3), 2));
}

static void test_init_reads_the_environment(void)
{
    tex249_state s = TEX249_STATE_INIT;
    unsetenv("PS3RECOMP_VK_TEXSTATS");
    unsetenv("PS3RECOMP_VK_TEXSTATS_FRAMES");
    tex249_init(&s, 5u);
    assert(s.on == 0);
    setenv("PS3RECOMP_VK_TEXSTATS", "0", 1);
    tex249_init(&s, 5u);
    assert(s.on == 0);
    setenv("PS3RECOMP_VK_TEXSTATS", "1", 1);
    g_clock_step_ns = 7;
    tex249_init(&s, 5u);
    assert(s.on == 1 && s.report_frames == TEX249_DEFAULT_FRAMES && s.inner_mask == 5u && s.clock_ns == 7u);
    const struct { const char* text; uint32_t expected; } frames[] = {
        { "1", 1 }, { "600", 600 }, { "36000", 36000 }, { "36001", 36000 }, { "99999999999", 36000 },
        { "0", TEX249_DEFAULT_FRAMES }, { "-5", TEX249_DEFAULT_FRAMES }, { "abc", TEX249_DEFAULT_FRAMES }, { "", TEX249_DEFAULT_FRAMES },
    };
    for (unsigned i = 0; i < sizeof frames / sizeof frames[0]; i++) {
        setenv("PS3RECOMP_VK_TEXSTATS_FRAMES", frames[i].text, 1);
        tex249_init(&s, 0u);
        assert(s.report_frames == frames[i].expected);
    }
    unsetenv("PS3RECOMP_VK_TEXSTATS");
    unsetenv("PS3RECOMP_VK_TEXSTATS_FRAMES");
    g_clock_step_ns = 10;
}

static void test_report_lines(void)
{
    static const char* const names[] = { "alpha", "beta", "gamma" };
    tex249_state s = TEX249_STATE_INIT;
    s.window_frames = 10;
    s.clock_ns = 25;
    s.ns[0] = 3000; s.n[0] = 3; s.calls[0] = 30; s.bytes[0] = 5u * 1024u;
    s.ns[1] = 0; s.n[1] = 0; s.calls[1] = 8;
    s.calls[2] = 4;
    tex249_line line;
    tex249_format_timing(&line, &s, "tex249", 77, names, 3);
    assert(expect_line(&line, "[tex249] frame=77 win=10 clk=25ns names=alpha/beta/gamma"));
    assert(expect_line(&line, " us=3/0/0"));
    assert(expect_line(&line, " mean_ns=1000/0/0"));
    assert(expect_line(&line, " n=3/0/0"));
    assert(expect_line(&line, " calls=30/8/4"));
    assert(expect_line(&line, " kib=5/0/0"));
    s.count[0] = 25; s.count[1] = 24; s.count[2] = 0;
    tex249_format_counts(&line, &s, "tex249", "counts", 77, names, 3);
    assert(expect_line(&line, "[tex249] counts frame=77 win=10 names=alpha/beta/gamma v=25/24/0 per_frame=3/2/0"));
    s.window_frames = 0;
    assert(tex249_estimated_us_per_frame(&s, 0) == 0);
    tex249_format_counts(&line, &s, "tex249", "counts", 1, names, 3);
    assert(expect_line(&line, "per_frame=25/24/0"));
}

static void test_line_buffer_never_overruns(void)
{
    tex249_line line;
    line.used = 0;
    line.text[0] = '\0';
    char chunk[300];
    memset(chunk, 'x', sizeof chunk - 1);
    chunk[sizeof chunk - 1] = '\0';
    for (unsigned i = 0; i < 20; i++) tex249_addf(&line, "%s", chunk);
    assert(line.used < sizeof line.text && strlen(line.text) == line.used);
    assert(line.text[sizeof line.text - 1] == '\0');
}

static void reset_backend_state(void)
{
    tex249_seen_free(&s_t249d.handles); tex249_seen_free(&s_t249d.tuple_tex);
    tex249_seen_free(&s_t249d.tuple_ts); tex249_seen_free(&s_t249d.tuple_key);
    memset(&s_t249d, 0, sizeof s_t249d);
    s_t249d.st = (tex249_state)TEX249_STATE_INIT;
    memset(&s_e2, 0, sizeof s_e2);
    memset(s_epipe, 0, sizeof s_epipe);
    memset(s_batch_sets, 0, sizeof s_batch_sets);
    s_fif_cur = 0;
}

static void bind_draw(u32 pipeline, u32 mask, const u32* handles, u8 min_linear_of_each_unit)
{
    s_e2.pipeline = pipeline;
    s_e2.tex_mask = mask;
    s_e2.vs_bytes = 256;
    s_e2.ps_bytes = 64;
    memset(s_e2.tex, 0, sizeof s_e2.tex);
    memset(s_e2.samp, 0, sizeof s_e2.samp);
    for (u32 unit = 0, next = 0; unit < RSX_MAX_TEXTURES; unit++)
        if ((mask >> unit) & 1u) {
            s_e2.tex[unit] = handles[next++];
            s_e2.samp[unit].min_linear = min_linear_of_each_unit;
            s_e2.samp[unit].max_lod = 12.0f;
        }
}

static void begin_draw(VkBuffer uniform_buffer) { vk_t249d_begin(uniform_buffer, uniform_buffer); }
static void begin_draw_with_separate_vertex_buffer(VkBuffer vertex_buffer, VkBuffer uniform_buffer) { vk_t249d_begin(vertex_buffer, uniform_buffer); }

static void test_backend_tuple_counts_within_a_frame(void)
{
    reset_backend_state();
    setenv("PS3RECOMP_VK_TEXSTATS", "1", 1);
    setenv("PS3RECOMP_VK_TEXSTATS_FRAMES", "2", 1);
    vk_t249d_init();
    assert(s_t249d.st.on == 1);
    tex249_state* s = &s_t249d.st;
    int arena_a, arena_b;
    const u32 wall[] = { 11, 12 }, floor_pair[] = { 13, 12 }, lone[] = { 11 };
    bind_draw(1, 0x3u, wall, 1);        begin_draw(&arena_a);
    bind_draw(1, 0x3u, wall, 1);        begin_draw(&arena_a);       /* the same tuple straight after */
    bind_draw(1, 0x3u, floor_pair, 1);  begin_draw(&arena_a);       /* one new texture (13), 12 seen */
    bind_draw(1, 0x3u, wall, 1);        begin_draw(&arena_a);       /* an old tuple again, not the previous draw */
    bind_draw(1, 0x3u, wall, 0);        begin_draw(&arena_a);       /* the same textures, other sampler state */
    bind_draw(1, 0x3u, wall, 1);        begin_draw(&arena_b);       /* same tuples, other uniform buffer */
    int window_buffer;
    bind_draw(1, 0x3u, wall, 1);        begin_draw_with_separate_vertex_buffer(&window_buffer, &arena_a);   /* the vertex constants in a window buffer: a set of its own */
    bind_draw(1, 0x3u, wall, 1);        begin_draw_with_separate_vertex_buffer(&window_buffer, &arena_a);   /* the same window buffer again: the same set */
    bind_draw(1, 0x1u, lone, 1);        begin_draw(&arena_a);
    bind_draw(1, 0x0u, NULL, 1);        begin_draw(&arena_a);       /* untextured: no tuple at all */
    assert(s->count[T249D_C_DRAWS_SET] == 10 && s->count[T249D_C_TEXTURED] == 9);
    assert(s->count[T249D_C_UNITS] == 2 * 8 + 1);
    assert(s->count[T249D_C_TEX_DISTINCT] == 3);                    /* 11, 12, 13 */
    assert(s->count[T249D_C_TUP_TEX_NEW] == 3 && s->count[T249D_C_TUP_TEX_REPEAT] == 6);  /* {11,12} {13,12} {11} */
    assert(s->count[T249D_C_TUP_TS_NEW] == 4 && s->count[T249D_C_TUP_TS_REPEAT] == 5);    /* the unit-state change is one more tuple */
    assert(s->count[T249D_C_TUP_KEY_NEW] == 6 && s->count[T249D_C_TUP_KEY_REPEAT] == 3);  /* the other buffer is one more again, the window buffer one more */
    assert(s->count[T249D_C_SAME_AS_PREVIOUS] == 3);
    assert(s->calls[T249D_B_MEMO] == 0 && s_t249d.frame_draws == 10);
    vk_t249d_frame_end();
    assert(s_t249d.frame == 1 && s_t249d.frame_draws == 0 && s->window_frames == 1);
    bind_draw(1, 0x1u, lone, 1);        begin_draw(&arena_a);       /* the last draw of the frame before, again */
    assert(s->count[T249D_C_TUP_TEX_NEW] == 4 && s->count[T249D_C_TEX_DISTINCT] == 4);   /* a new frame forgets the old tuples */
    assert(s->count[T249D_C_SAME_AS_PREVIOUS] == 3);                                      /* and has no draw before its first */
    vk_t249d_frame_end();
    assert(s->window_frames == 0 && s->count[T249D_C_DRAWS_SET] == 0 && s_t249d.frame == 2);   /* the window printed and reset */
    vk_t249d_frame_end();
    assert(s_t249d.frame == 2 && s->window_frames == 0);            /* a present with no draws is no frame */
    tex249_seen_free(&s_t249d.handles); tex249_seen_free(&s_t249d.tuple_tex);
    tex249_seen_free(&s_t249d.tuple_ts); tex249_seen_free(&s_t249d.tuple_key);
}

static void test_backend_cube_masks_and_steps(void)
{
    reset_backend_state();
    setenv("PS3RECOMP_VK_TEXSTATS", "1", 1);
    setenv("PS3RECOMP_VK_TEXSTATS_FRAMES", "1", 1);
    vk_t249d_init();
    tex249_state* s = &s_t249d.st;
    int arena;
    const u32 pair[] = { 21, 22 };
    s_epipe[0].cube_mask = 0x4u;
    s_epipe[1].cube_mask = 0x0u;
    bind_draw(1, 0x3u, pair, 1);        begin_draw(&arena);
    bind_draw(2, 0x3u, pair, 1);        begin_draw(&arena);         /* pipeline 2 declares no cube: another set key */
    assert(s->count[T249D_C_TUP_TS_NEW] + s->count[T249D_C_TUP_TS_REPEAT] == 2);
    assert(s->count[T249D_C_TUP_KEY_NEW] == 2 && s->count[T249D_C_TUP_TEX_REPEAT] == 1);

    s_epipe[2].cube_mask = 0x1u;
    s_epipe[3].vol_mask = 0x1u;
    bind_draw(3, 0x3u, pair, 1);        begin_draw(&arena);
    bind_draw(4, 0x3u, pair, 1);        begin_draw(&arena);         /* unit 0 a cube for one pipeline, a volume for the other */
    assert(s->count[T249D_C_TUP_TS_NEW] == 2 && s->count[T249D_C_TUP_TS_REPEAT] == 2);   /* same unit states as pipeline 2 */
    assert(s->count[T249D_C_TUP_KEY_NEW] == 4 && s->count[T249D_C_TUP_KEY_REPEAT] == 0);

    bind_draw(1, 0x3u, pair, 1);
    s_e2.samp[2].min_linear = 1;
    begin_draw(&arena);                                              /* pipeline 1 samples unit 2 as a cube: its sampler counts */
    bind_draw(2, 0x3u, pair, 1);
    s_e2.samp[2].min_linear = 1;
    begin_draw(&arena);                                              /* pipeline 2 does not: the same unit 2 state is no change */
    assert(s->count[T249D_C_TUP_TS_NEW] == 3 && s->count[T249D_C_TUP_TS_REPEAT] == 3);

    s->timing = 1;
    s_t249d.total_at = s_t249d.lap_at = TEX249_NOW();
    g_clock_step_ns = 50;
    T249D_LAP(T249D_B_MEMO);
    T249D_LAP(T249D_B_RING);
    T249D_EXIT(T249D_B_PSET, T249D_C_OC_PSET);
    assert(s->calls[T249D_B_MEMO] == 1 && s->ns[T249D_B_MEMO] == 50 && s->ns[T249D_B_RING] == 50 && s->ns[T249D_B_PSET] == 50);
    assert(s->count[T249D_C_OC_PSET] == 1 && s->calls[T249D_B_TOTAL] == 1 && s->n[T249D_B_TOTAL] == 1 && s->timing == 0);
    assert(s->ns[T249D_B_TOTAL] == 200);
    T249D_LAP(T249D_B_TABLE);
    T249D_EXIT(T249D_B_STORE, T249D_C_OC_WRITTEN);
    assert(s->calls[T249D_B_TABLE] == 1 && s->n[T249D_B_TABLE] == 0 && s->calls[T249D_B_TOTAL] == 2 && s->n[T249D_B_TOTAL] == 1);
    assert(s->count[T249D_C_OC_WRITTEN] == 1);
    g_clock_step_ns = 10;

    s_batch_sets[0].fresh = 5;
    vk_pset_slot pset = { .n_alloc = 3, .recycle = 2, .none = 1 };
    vk_t249d_alloc_before(&pset);
    pset.n_alloc++;
    vk_t249d_alloc_after(&pset, 1, 1);
    assert(s->count[T249D_C_PSET_NEW] == 1 && s->count[T249D_C_PSET_RECYCLED] == 0 && s->count[T249D_C_BATCH_FRESH] == 0);
    vk_t249d_alloc_before(&pset);
    pset.none++;
    s_batch_sets[0].fresh++;
    vk_t249d_alloc_after(&pset, 0, 1);
    assert(s->count[T249D_C_PSET_NONE] == 1 && s->count[T249D_C_BATCH_FRESH] == 1 && s->count[T249D_C_BATCH_LEASED] == 0);
    vk_t249d_alloc_before(NULL);
    vk_t249d_alloc_after(NULL, 0, 1);
    assert(s->count[T249D_C_BATCH_LEASED] == 1);
    vk_t249d_alloc_before(NULL);
    vk_t249d_alloc_after(NULL, 0, 0);
    assert(s->count[T249D_C_BATCH_LEASED] == 1 && s->count[T249D_C_BATCH_FRESH] == 1);

    T249D_NOTE_DRAW(T249D_C_DRAWS_FAST);
    T249D_NOTE_DRAW(T249D_C_DRAWS_UNBATCHED);
    assert(s->count[T249D_C_DRAWS_FAST] == 1 && s->count[T249D_C_DRAWS_UNBATCHED] == 1);
    T249D_NOTE_SET_WRITTEN();
    T249D_NOTE_SET_WRITTEN();
    assert(s->count[T249D_C_WRITE_CALLS] == 2 && s->count[T249D_C_DESCRIPTORS] == 2 * 34);
    const u32 frame_draws_before = s_t249d.frame_draws;
    s->on = 0;
    T249D_NOTE_SET_WRITTEN();
    T249D_NOTE_DRAW(T249D_C_DRAWS_FAST);
    T249D_COUNT(T249D_C_SAMPLER_NEW);
    T249D_LAP(T249D_B_MEMO);
    T249D_EXIT(T249D_B_TOTAL, T249D_C_OC_TABLE);
    assert(s->count[T249D_C_DRAWS_FAST] == 1 && s->count[T249D_C_SAMPLER_NEW] == 0 && s->count[T249D_C_OC_TABLE] == 0);
    assert(s->count[T249D_C_WRITE_CALLS] == 2);
    assert(s_t249d.frame_draws == frame_draws_before && s->calls[T249D_B_MEMO] == 1);
    s->on = 1;
    tex249_seen_free(&s_t249d.handles); tex249_seen_free(&s_t249d.tuple_tex);
    tex249_seen_free(&s_t249d.tuple_ts); tex249_seen_free(&s_t249d.tuple_key);
}

static void test_backend_off_by_default(void)
{
    reset_backend_state();
    unsetenv("PS3RECOMP_VK_TEXSTATS");
    vk_t249d_init();
    assert(s_t249d.st.on == 0 && !s_t249d.handles.entry);
    const tex249_state before = s_t249d.st;
    T249D_COUNT(T249D_C_SAMPLER_NEW);
    T249D_LAP(T249D_B_MEMO);
    T249D_EXIT(T249D_B_TOTAL, T249D_C_OC_TABLE);
    vk_t249d_frame_end();
    assert(!memcmp(&before, &s_t249d.st, sizeof before));
}

int main(void)
{
    test_sample_rate_is_one_in_sixty_four();
    test_off_leaves_state_and_evaluates_once();
    test_on_counts_every_call_and_times_only_sampled();
    test_lookup_time_excludes_inner_buckets();
    test_lap_charges_time_since_the_last_lap();
    test_seen_set_is_per_frame_and_counts_overflow();
    test_mix_depends_on_values_and_order();
    test_init_reads_the_environment();
    test_report_lines();
    test_line_buffer_never_overruns();
    test_backend_tuple_counts_within_a_frame();
    test_backend_cube_masks_and_steps();
    test_backend_off_by_default();
    puts("tex249 tests passed");
    return 0;
}
