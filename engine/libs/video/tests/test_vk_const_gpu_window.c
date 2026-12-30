/* (247g) PS3_VK_CONST_GPU at the window level: the production vk_eng_cwin, vk_cg_serve_window and vk_cg_abort (the .py extracts them
 * from the sources) against the 246g copy path.
 *
 * One randomized draw stream runs up to three times. The reference pass has the GPU path off: every miss copies its rows and tail
 * into the uniform arena, and the arena at each submit is the reference. The failed-init pass has the mode requested but not active
 * (s_vkcg.on 0, as after a failed vk_cg_init): it must behave exactly like the reference. The GPU pass has the mode active: every
 * miss records its window, and at each submit the compute pass is replayed (the reference model and the C port of const_replay.comp)
 * into the WINDOW BUFFER, a second buffer with the uniform arena's offsets which the test keeps read-only for the CPU (mprotect), so
 * a CPU write into it kills the run. A draw's vertex constant block is the window buffer when vk_eng_cwin says its window is the
 * GPU's, else the uniform arena. Checked per submit:
 *   - every draw's rows and tail, read from the buffer its binding names, equal the copy path's bytes;
 *   - the uniform arena equals the copy path's arena except where a GPU window lives, which the CPU left untouched;
 *   - the window buffer holds the GPU windows' rows and tail and nothing else (verify mode: the fill dispatch's poison where the
 *     records write, whatever the extent the host announced);
 *   - the offsets every draw gets equal the copy path's, memo hits and misses alike.
 * The stream also covers dense and sparse windows, empty windows, tails alone, changing tails and PS bytes, mid-frame flushes,
 * frame-slot flips with a completion that comes a frame later, lists with no room, a window buffer range the pass cannot address, no
 * window buffer at all, and abandoned recordings (vk_cg_abort), after which no window of the recording may be reused. Mode 2 (verify)
 * must find no bad row, and must find the one row the test corrupts.
 *
 * Further passes of the first variant: PS3_VK_CONST_GPU_DIAG=1 and =2 (the CPU writes each window into the window buffer at the
 * serve, which the test then leaves writable; =1 records nothing, =2 records too and the replay must write the same bytes on top),
 * and a pass in which every third submit has its dispatch "fail to record" and vk_cg_replay_on_cpu writes the windows instead.
 * The window buffer may also be smaller than the uniform arena (the cap): a window not wholly inside it is the CPU's. */
#include "rsx_constant_plan.h"
#include "vk_staging_copy.h"
#include "rsx_const_gpu.h"
#include "const_gpu_model.h"
#include <sys/mman.h>
#include <time.h>

typedef u64 VkDeviceSize;
typedef uintptr_t VkBuffer;
enum {
    VS_BYTES = 8224, PS_OFFSET = 8448, PS_BYTES = 272, DRAW_BYTES = PS_OFFSET + PS_BYTES, TAIL_BYTES = 32,
    TEST_ARENA_BYTES = 1u << 20, EVENTS = 4000, MAX_SUBMITS = 600, ROW_FILE_BYTES = RCG_ROWS * RCG_ROW_BYTES,
    FRAME_SLOTS = 2, CPU_REPLAY_EVERY = 3, SMALL_WINDOW_BUFFER_BYTES = 128u << 10, FLUSH_PERCENT = 3, PRESENT_PERCENT = 2, ABORT_PERCENT = 2, MUTATE_PERCENT = 40, TAIL_PERCENT = 8, PS_PERCENT = 10,
    REBIND_PERCENT = 45, SPARSE_PERCENT = 40, EMPTY_PERCENT = 6, FASTDRAW_VERIFY_PERCENT = 3, CORRUPT_AT_SUBMIT = 2, TAIL_PRESENCE_PERCENT = 12,
    WINDOW_BACKGROUND = 0x5C, UNARENA_HANDLE = 1000, WINDOW_HANDLE = 2000, FILL_GROUPS = 256, MAX_RANGES = RSX_CONSTANT_MAX_SPANS + 1
};
#define VK_LOG(...) fprintf(stderr, __VA_ARGS__)

static int batch_on = 1;
static struct {
    struct { void* ptr; VkDeviceSize size; VkBuffer buf; } uarena, cgarena;
    VkDeviceSize ucur; u8* shadow;
} s_batch;
static struct { int on; VkDeviceSize ps_off; struct { void* ptr; size_t size; } ubo; } s_g;
static struct {
    int vs_ranged, vs_gen_ok;
    const u8* vs_rows;
    u32 vs_gen, vs_first, vs_count, vs_bytes, vs_tail_off, vs_tail_bytes, warned;
    u8 vs_tail[64]; u32 ps_ver, ps_bytes;
#ifdef __SWITCH__
    rsx_constant_plan vs_sparse;
#endif
} s_e2;
static u32 s_dset_gen = 1;
static struct { int on, diag; unsigned long long diag_windows; rcg_host host; } s_vkcg;
static struct { int verify, stream; } s_fdb;
static u32 s_fif_cur;
static int vk_batch_on(void) { return batch_on; }
static u8* vk_batch_shadow(void) { return s_batch.shadow; }
static int vk_cg_active(void);
static int vk_cg_serve_window(VkDeviceSize base);
#include "vk_sparse_fixture.inc"
#include "vk_cg_serve_fixture.inc"

typedef struct { const char* name; u32 record_cap, span_cap, log_cap; u64 arena_limit; int has_window_buffer; rcg_outcome expected_fallback; u32 window_buffer_bytes; } variant;

typedef enum { PASS_COPY_PATH, PASS_FAILED_INIT, PASS_GPU } pass_kind;

static u8 s_arena[FRAME_SLOTS][TEST_ARENA_BYTES], s_shadow[PS_OFFSET + PS_BYTES], s_shared[PS_OFFSET + PS_BYTES];
static u8* s_window[FRAME_SLOTS];
static u8 s_rows[ROW_FILE_BYTES], s_tail[TAIL_BYTES], s_fragment[PS_BYTES];
static u32 s_tail_bytes = TAIL_BYTES;
static u32* s_meta[RCG_SLOTS];
static rng_t g_rng;
static u32 g_failures;

typedef struct { u8* bytes; size_t size; } reference_arena;
static reference_arena s_reference[MAX_SUBMITS];
static u32 s_reference_count;
static VkDeviceSize s_draw_base[EVENTS], s_draw_ps[EVENTS];
static u32 s_draw_count;

typedef struct { u32 offset, bytes; } byte_range;
typedef struct {
    VkDeviceSize base;
    int vs_gpu, hit, abandoned;
    u32 range_count;
    byte_range range[MAX_RANGES];
} draw_record;
static draw_record s_recording[EVENTS];
static u32 s_recording_count;

typedef struct { unsigned long long vs_hit, vs_miss, ps_hit, ps_miss, sparse_checks, sparse_diffs; } pass_stats;
static pass_stats s_stats[3];

#define CHECK(cond, ...) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); g_failures++; } } while (0)

typedef struct {
    const variant* v;
    pass_kind kind;
    int mode;
    u32 slot, generation, submits, corruptions;
    VkDeviceSize cursor, high_water;
    u32 completion_due[FRAME_SLOTS], records_due[FRAME_SLOTS], corrupted_slot[FRAME_SLOTS];
    int diag, replay_on_cpu;
    u32 cpu_replayed;
} pass_state;

static u32 s_replay_seed;
static int g_window_cpu_writes_allowed;     /* a diagnostic pass: the CPU is meant to write the window buffer */

static void set_window_access(u32 slot, int writable)
{
    if (g_window_cpu_writes_allowed) writable = 1;
    if (mprotect(s_window[slot], TEST_ARENA_BYTES, writable ? PROT_READ | PROT_WRITE : PROT_READ)) { perror("mprotect"); exit(2); }
}

static void complete_slot(pass_state* st, u32 slot)
{
    if (st->kind != PASS_GPU || !st->completion_due[slot]) return;
    rcg_verify_result verdict;
    const u32 completed = rcg_host_complete(&s_vkcg.host, slot, &verdict);
    CHECK(completed == st->records_due[slot], "slot %u: completed %u windows, submitted %u", slot, completed, st->records_due[slot]);
    if (st->mode == RCG_MODE_VERIFY) {
        if (st->corrupted_slot[slot]) CHECK(verdict.bad_windows == 1 && verdict.bad_rows >= 1, "the corrupted row was not found (%llu bad windows, %llu bad rows)", verdict.bad_windows, verdict.bad_rows);
        else CHECK(verdict.bad_rows == 0 && verdict.windows == completed, "verify found %llu bad rows in %llu of %u windows", verdict.bad_rows, verdict.windows, completed);
    }
    st->completion_due[slot] = st->records_due[slot] = st->corrupted_slot[slot] = 0;
}

static void point_batch_at_slot(const pass_state* st, u32 slot)
{
    s_fif_cur = slot;
    s_batch.uarena.ptr = s_arena[slot]; s_batch.uarena.size = TEST_ARENA_BYTES; s_batch.uarena.buf = UNARENA_HANDLE + slot;
    if (st->kind == PASS_GPU && st->v->has_window_buffer) {
        s_batch.cgarena.ptr = s_window[slot]; s_batch.cgarena.size = st->v->window_buffer_bytes ? st->v->window_buffer_bytes : TEST_ARENA_BYTES;
        s_batch.cgarena.buf = WINDOW_HANDLE + slot;
    } else {
        s_batch.cgarena.ptr = NULL; s_batch.cgarena.size = 0; s_batch.cgarena.buf = 0;
    }
}

static void start_recording_into(pass_state* st, u32 slot)
{
    complete_slot(st, slot);
    memset(s_arena[slot], POISON, TEST_ARENA_BYTES);
    if (st->kind == PASS_GPU) {
        set_window_access(slot, 1);
        memset(s_window[slot], WINDOW_BACKGROUND, TEST_ARENA_BYTES);
        set_window_access(slot, 0);
    }
    st->slot = slot;
    point_batch_at_slot(st, slot);
    st->cursor = st->high_water = 0;
    s_recording_count = 0;
    ++s_dset_gen;
}

static void corrupt_one_row_of_a_recorded_window(pass_state* st, u32 slot)
{
    const rcg_list* list = &s_vkcg.host.slot[slot].submitted;
    for (u32 r = 0; r < list->record_count; r++) {
        rsx_constant_span spans[RSX_CONSTANT_MAX_SPANS];
        rcg_record_spans(list, r, spans);
        if (!spans[0].count) continue;
        set_window_access(slot, 1);
        s_window[slot][list->records[(size_t)r * RCG_RECORD_WORDS + 1] + (size_t)spans[0].first * RCG_ROW_BYTES + 5u] ^= 0x40;
        set_window_access(slot, 0);
        st->corrupted_slot[slot] = 1;
        st->corruptions++;
        return;
    }
}

/* the bytes of each range, from the buffer the draw's binding 0 names, against the copy path's arena */
static void check_draws_read_the_copy_paths_bytes(const pass_state* st, const reference_arena* expected, u32 slot)
{
    for (u32 i = 0; i < s_recording_count; i++) {
        const draw_record* d = &s_recording[i];
        if (d->abandoned) continue;
        const u8* vertex_block_buffer = d->vs_gpu ? s_window[slot] : s_arena[slot];
        for (u32 k = 0; k < d->range_count; k++) {
            const size_t at = (size_t)d->base + d->range[k].offset;
            if (at + d->range[k].bytes > expected->size) { CHECK(0, "draw range past the reference arena"); continue; }
            if (memcmp(vertex_block_buffer + at, expected->bytes + at, d->range[k].bytes))
                CHECK(0, "submit %u: draw %u (window %llu, %s buffer, %s) reads other rows or tail than the copy path wrote at +%u", st->submits, i,
                      (unsigned long long)d->base, d->vs_gpu ? "window" : "arena", d->hit ? "hit" : "miss", d->range[k].offset);
        }
    }
}

/* fill_ran: the poison dispatch ran (verify mode, and not a CPU replay). cpu_wrote_at_serve: a diagnostic pass, whose CPU wrote every window the
 * serve took into the window buffer, an abandoned recording's included. */
static void build_expected_buffers(const reference_arena* expected, u8* arena_out, u8* window_out, u64* extent_bytes,
                                   int fill_ran, int cpu_wrote_at_serve)
{
    memcpy(arena_out, expected->bytes, expected->size);
    memset(window_out, WINDOW_BACKGROUND, TEST_ARENA_BYTES);
    *extent_bytes = 0;
    for (u32 i = 0; i < s_recording_count; i++) {
        const draw_record* d = &s_recording[i];
        if (!d->vs_gpu || d->hit) continue;
        for (u32 k = 0; k < d->range_count; k++) {
            const size_t at = (size_t)d->base + d->range[k].offset;
            memset(arena_out + at, POISON, d->range[k].bytes);
        }
    }
    u64 extent = 0;
    for (u32 i = 0; i < s_recording_count; i++)
        if (s_recording[i].vs_gpu && !s_recording[i].hit && !s_recording[i].abandoned)
            for (u32 k = 0; k < s_recording[i].range_count; k++) {
                const u64 end = s_recording[i].base + s_recording[i].range[k].offset + s_recording[i].range[k].bytes;
                if (end > extent) extent = end;
            }
    *extent_bytes = extent;
    if (fill_ran) memset(window_out, RCG_POISON_BYTE, (size_t)((extent + 3u) / 4u * 4u));
    for (u32 i = 0; i < s_recording_count; i++) {
        const draw_record* d = &s_recording[i];
        if (!d->vs_gpu || d->hit || (d->abandoned && !cpu_wrote_at_serve)) continue;
        for (u32 k = 0; k < d->range_count; k++) {
            const size_t at = (size_t)d->base + d->range[k].offset;
            memcpy(window_out + at, expected->bytes + at, d->range[k].bytes);
        }
    }
}

static void simulate_the_dispatches(const pass_state* st, u32 slot, const rcg_list* list, int replay_on_cpu)
{
    static u8 by_model[TEST_ARENA_BYTES], by_port[TEST_ARENA_BYTES];
    set_window_access(slot, 1);
    if (replay_on_cpu) {
        CHECK(vk_cg_replay_on_cpu(list) == 1, "submit %u: the CPU replay found no window buffer", st->submits);
        set_window_access(slot, 0);
        return;
    }
    if (st->mode == RCG_MODE_VERIFY) {
        const u32 words = rcg_host_submitted_words(&s_vkcg.host, slot), range_words = (u32)(vk_cg_window_range() / 4u);
        port_fill(s_window[slot], (u32)vk_cg_window_range(), words < range_words ? words : range_words, FILL_GROUPS);
    }
    CHECK(model_log_rows_unique_per_record(list), "a record logs a row twice");
    memcpy(by_model, s_window[slot], TEST_ARENA_BYTES); model_replay(list, by_model, (u32)vk_cg_window_range());
    memcpy(by_port, s_window[slot], TEST_ARENA_BYTES); port_replay(list, by_port, (u32)vk_cg_window_range(), 77u + s_replay_seed++);
    CHECK(!memcmp(by_model, by_port, TEST_ARENA_BYTES), "submit %u: the port of the shader differs from the model", st->submits);
    memcpy(s_window[slot], by_model, TEST_ARENA_BYTES);
    set_window_access(slot, 0);
}

static void submit_slot(pass_state* st)
{
    const u32 slot = st->slot;
    const size_t used = (size_t)st->high_water;
    if (st->kind != PASS_GPU) {
        CHECK(st->kind != PASS_COPY_PATH || s_reference_count < MAX_SUBMITS, "too many submits");
        if (st->kind == PASS_COPY_PATH) {
            reference_arena* r = &s_reference[s_reference_count++];
            r->size = used; r->bytes = (u8*)malloc(used ? used : 1);
            memcpy(r->bytes, s_arena[slot], used);
        } else if (st->submits < s_reference_count) {
            const reference_arena* expected = &s_reference[st->submits];
            CHECK(expected->size == used && !memcmp(expected->bytes, s_arena[slot], used), "submit %u: the failed-init pass's arena differs from the copy path's", st->submits);
        }
        st->submits++;
        return;
    }
    rcg_host* host = &s_vkcg.host;
    const u32 records = rcg_host_submit(host, slot, (const u8*)s_batch.cgarena.ptr, s_batch.cgarena.size);
    const int replay_on_cpu = records && st->replay_on_cpu && st->submits % CPU_REPLAY_EVERY == CPU_REPLAY_EVERY - 1u;
    if (replay_on_cpu) st->cpu_replayed++;
    if (records) simulate_the_dispatches(st, slot, &host->slot[slot].submitted, replay_on_cpu);
    CHECK(st->submits < s_reference_count, "submit %u has no reference", st->submits);
    if (st->submits < s_reference_count) {
        const reference_arena* expected = &s_reference[st->submits];
        CHECK(expected->size == used, "submit %u: the passes used %zu and %zu bytes of the arena", st->submits, expected->size, used);
        check_draws_read_the_copy_paths_bytes(st, expected, slot);
        static u8 expected_arena[TEST_ARENA_BYTES], expected_window[TEST_ARENA_BYTES];
        u64 extent = 0;
        build_expected_buffers(expected, expected_arena, expected_window, &extent, st->mode == RCG_MODE_VERIFY && !replay_on_cpu, st->diag != 0);
        CHECK(!records || rcg_host_submitted_words(host, slot) == (extent + 3u) / 4u, "submit %u: the host announced %u words for records that write %llu bytes",
              st->submits, rcg_host_submitted_words(host, slot), (unsigned long long)extent);
        if (expected->size == used && memcmp(expected_arena, s_arena[slot], used)) {
            size_t at = 0;
            while (expected_arena[at] == s_arena[slot][at]) at++;
            CHECK(0, "submit %u (%u windows): the CPU's arena differs from the copy path's outside the GPU windows at byte %zu (the CPU wrote a GPU window, or missed a copy)", st->submits, records, at);
        }
        if (memcmp(expected_window, s_window[slot], TEST_ARENA_BYTES)) {
            size_t at = 0;
            while (expected_window[at] == s_window[slot][at]) at++;
            CHECK(0, "submit %u (%u windows): the window buffer differs from the GPU windows' bytes at byte %zu", st->submits, records, at);
        }
    }
    if (st->mode == RCG_MODE_VERIFY && records && st->submits >= CORRUPT_AT_SUBMIT && !st->corruptions) corrupt_one_row_of_a_recorded_window(st, slot);
    st->completion_due[slot] = 1; st->records_due[slot] = records;
    st->submits++;
}

static void flush_same_slot(pass_state* st)
{
    submit_slot(st);
    complete_slot(st, st->slot);
    start_recording_into(st, st->slot);
}

static void present_and_flip(pass_state* st)
{
    submit_slot(st);
    start_recording_into(st, (st->slot + 1u) % FRAME_SLOTS);
}

/* vk_abort_recording: the windows of the recording will never be submitted; the arena and the draws' offsets go on as they were. */
static void abandon_recording(pass_state* st)
{
    if (st->kind == PASS_GPU) vk_cg_abort();
    else s_cm.vs_ok = 0;                                  /* the copy path's reference for what an abandoned recording does to the memo */
    for (u32 i = 0; i < s_recording_count; i++) s_recording[i].abandoned = 1;
    if (st->kind == PASS_GPU) {
        CHECK(s_cm.vs_ok == 0, "vk_cg_abort left a reusable vertex window behind");
        CHECK(s_vkcg.host.slot[st->slot].pending.record_count == 0 && s_vkcg.host.slot[st->slot].submitted.record_count == 0, "vk_cg_abort left windows in the lists");
        st->completion_due[st->slot] = st->records_due[st->slot] = 0;
    }
}

static void bind_window(pass_state* st, u32 first, u32 count, const rsx_constant_plan* plan)
{
    vk_eng_vs_constants_gen(NULL, st->generation);
#ifdef __SWITCH__
    if (plan) { vk_eng_bind_vs_constants_sparse(NULL, s_rows, first, count, s_tail, s_tail_bytes, VS_BYTES, plan); return; }
#else
    (void)plan;
#endif
    vk_eng_bind_vs_constants_range(NULL, s_rows, first, count, s_tail, s_tail_bytes, VS_BYTES);
}

typedef struct { u32 first, count; rsx_constant_plan plan; int sparse; } engine_window;

static void choose_engine_window(engine_window* w)
{
    memset(w, 0, sizeof *w);
#ifdef __SWITCH__
    if (rnd_below(&g_rng, 100) < SPARSE_PERCENT) {
        build_random_plan(&g_rng, &w->plan, &w->first, &w->count);
        if (w->plan.count) { w->sparse = 1; return; }
    }
#endif
    w->first = rnd_below(&g_rng, RCG_ROWS);
    const u32 room = RCG_ROWS - w->first;
    w->count = rnd_below(&g_rng, 3) ? 1 + rnd_below(&g_rng, room < 16 ? room : 16) : 1 + rnd_below(&g_rng, room);
    if (rnd_below(&g_rng, 100) < EMPTY_PERCENT) w->count = 0;
}

/* the bytes of the window the draw reads: its rows (the plan's spans, else the interval) and the viewport tail */
static void note_ranges_the_draw_reads(draw_record* d, const engine_window* w)
{
    d->range_count = 0;
    if (w->sparse) {
        for (u32 i = 0; i < w->plan.count; i++)
            d->range[d->range_count++] = (byte_range){ w->plan.spans[i].first * RCG_ROW_BYTES, w->plan.spans[i].count * RCG_ROW_BYTES };
    } else if (w->count) {
        d->range[d->range_count++] = (byte_range){ w->first * RCG_ROW_BYTES, w->count * RCG_ROW_BYTES };
    }
    if (s_e2.vs_tail_bytes) d->range[d->range_count++] = (byte_range){ s_e2.vs_tail_off, s_e2.vs_tail_bytes };
}

static void run_pass(const variant* v, pass_kind kind, int mode, u32 seed, int diag, int replay_on_cpu)
{
    memset(&s_cm, 0, sizeof s_cm); memset(&s_e2, 0, sizeof s_e2); memset(&s_batch, 0, sizeof s_batch);
    memset(&s_vkcg, 0, sizeof s_vkcg); memset(&s_fdb, 0, sizeof s_fdb);
#ifdef __SWITCH__
    s_sparse.checks = s_sparse.diffs = 0;
#endif
    s_dset_gen = 1; s_replay_seed = 0;
    memset(s_shadow, 0x6B, sizeof s_shadow);
    s_batch.shadow = s_shadow; s_g.on = 1; s_g.ps_off = PS_OFFSET; s_g.ubo.ptr = s_shared; s_g.ubo.size = sizeof s_shadow;
    s_e2.ps_ver = 1;
    if (kind != PASS_COPY_PATH) s_vkcg.host.mode = mode;     /* the mode was asked for: init either succeeded or failed after setting it */
    if (kind == PASS_GPU) {
        rcg_layout layout;
        const int made = rcg_layout_make(&layout, v->record_cap, v->span_cap, v->log_cap);
        CHECK(made, "layout for %s", v->name);
        for (u32 k = 0; k < RCG_SLOTS; k++) {
            free(s_meta[k]);
            s_meta[k] = (u32*)calloc(layout.total_words, sizeof(u32));
            rcg_list_attach(&s_vkcg.host.slot[k].pending, s_meta[k], &layout);
            rcg_list_attach(&s_vkcg.host.slot[k].submitted, s_meta[k], &layout);
        }
        s_vkcg.host.arena_limit = v->arena_limit; s_vkcg.on = 1; s_vkcg.diag = diag;
    }
    g_window_cpu_writes_allowed = kind == PASS_GPU && diag != 0;
    pass_state st = { v, kind, mode, 0, 1, 0, 0, 0, 0, { 0 }, { 0 }, { 0 }, diag, replay_on_cpu, 0 };
    g_rng.state = seed;
    for (u32 i = 0; i < sizeof s_rows; i++) s_rows[i] = (u8)rnd(&g_rng);
    memset(s_tail, 0x42, sizeof s_tail);
    s_tail_bytes = TAIL_BYTES;
    memset(s_fragment, 0x17, sizeof s_fragment);
    vk_eng_bind_ps_constants(NULL, s_fragment, sizeof s_fragment);
    start_recording_into(&st, 0);
    engine_window window;
    choose_engine_window(&window);
    s_draw_count = 0;
    u32 gpu_draws = 0, copied_draws = 0, tail_only_windows = 0;
    for (u32 event = 0; event < EVENTS; event++) {
        const u32 pick = rnd_below(&g_rng, 100);
        if (pick < FLUSH_PERCENT) { flush_same_slot(&st); continue; }
        if (pick < FLUSH_PERCENT + PRESENT_PERCENT) { present_and_flip(&st); continue; }
        if (pick < FLUSH_PERCENT + PRESENT_PERCENT + ABORT_PERCENT) { abandon_recording(&st); continue; }
        if (rnd_below(&g_rng, 100) < MUTATE_PERCENT) { mutate_rows(&g_rng, s_rows, 40); ++st.generation; }
        if (rnd_below(&g_rng, 100) < TAIL_PERCENT) s_tail[rnd_below(&g_rng, TAIL_BYTES)] ^= (u8)(1 + rnd_below(&g_rng, 255));
        if (rnd_below(&g_rng, 100) < TAIL_PRESENCE_PERCENT) s_tail_bytes = s_tail_bytes ? 0 : TAIL_BYTES;
        if (rnd_below(&g_rng, 100) < PS_PERCENT) { s_fragment[rnd_below(&g_rng, PS_BYTES)] ^= (u8)(1 + rnd_below(&g_rng, 255)); vk_eng_bind_ps_constants(NULL, s_fragment, sizeof s_fragment); }
        if (rnd_below(&g_rng, 100) < REBIND_PERCENT) choose_engine_window(&window);
        s_fdb.verify = rnd_below(&g_rng, 100) < FASTDRAW_VERIFY_PERCENT;
        bind_window(&st, window.first, window.count, window.sparse ? &window.plan : NULL);
        CHECK(s_e2.vs_ranged == 2, "the engine rejected a window (%u + %u)", window.first, window.count);
        if (s_e2.vs_ranged != 2) continue;
        const VkDeviceSize lead = (VkDeviceSize)s_e2.vs_first * 16u / 256u * 256u;
        const VkDeviceSize before = (st.cursor + 255u) / 256u * 256u;
        if (before + DRAW_BYTES > TEST_ARENA_BYTES) { flush_same_slot(&st); --event; continue; }
        const VkDeviceSize uoff = before + lead, cursor_before = st.cursor;
        VkDeviceSize base = 0, ps = 0;
        int vs_gpu = -1;
        s_batch.ucur = before + DRAW_BYTES;
        const unsigned long long hits_before = s_cm.vs_hit;
        const int refused = vk_eng_cwin(uoff, lead, DRAW_BYTES, s_dset_gen, cursor_before, &base, &ps, &vs_gpu);
        const int hit = s_cm.vs_hit != hits_before;
        s_fdb.verify = 0;
        CHECK(!refused, "cwin refused a draw that had room");
        CHECK(vs_gpu == 0 || vs_gpu == 1, "cwin did not say which buffer holds the vertex window");
        if (kind != PASS_GPU) CHECK(vs_gpu == 0, "a pass without the GPU path bound the window buffer");
        else if (vs_gpu) {
            CHECK(s_batch.cgarena.buf != 0, "a window of the GPU was handed out with no window buffer");
            CHECK(base + s_e2.vs_bytes <= s_batch.cgarena.size, "a window of the GPU at %llu, bound over %u bytes, lies past the window buffer (%llu bytes)",
                  (unsigned long long)base, s_e2.vs_bytes, (unsigned long long)s_batch.cgarena.size);
        }
        gpu_draws += vs_gpu == 1; copied_draws += vs_gpu == 0;
        tail_only_windows += vs_gpu == 1 && !hit && window.count == 0 && s_e2.vs_tail_bytes;
        st.cursor = s_batch.ucur;
        if (before + DRAW_BYTES > st.high_water) st.high_water = before + DRAW_BYTES;
        if (kind == PASS_COPY_PATH) { s_draw_base[s_draw_count] = base; s_draw_ps[s_draw_count] = ps; }
        else CHECK(s_draw_count < EVENTS && s_draw_base[s_draw_count] == base && s_draw_ps[s_draw_count] == ps, "draw %u: the windows differ between the paths", s_draw_count);
        s_draw_count++;
        draw_record* d = &s_recording[s_recording_count++];
        d->base = base; d->vs_gpu = vs_gpu == 1; d->hit = hit; d->abandoned = 0;
        note_ranges_the_draw_reads(d, &window);
    }
    flush_same_slot(&st);
    for (u32 slot = 0; slot < FRAME_SLOTS; slot++) complete_slot(&st, slot);
    if (kind == PASS_GPU && mode == RCG_MODE_VERIFY) {
        CHECK(st.corruptions == (v->has_window_buffer ? 1u : 0u), "%s: the test corrupted %u rows", v->name, st.corruptions);
        CHECK(s_vkcg.host.count.mismatched_windows == st.corruptions, "%s: verify counted %llu bad windows for %u corruptions", v->name, s_vkcg.host.count.mismatched_windows, st.corruptions);
        CHECK(s_vkcg.host.count.fallbacks[RCG_SLOT_BUSY] == 0, "%s: %llu windows met a busy slot", v->name, s_vkcg.host.count.fallbacks[RCG_SLOT_BUSY]);
    }
    if (kind == PASS_GPU) {
        if (v->has_window_buffer && diag != VK_CG_DIAG_CPU_WRITE) CHECK(s_vkcg.host.count.dropped_records > 0, "%s: the abandoned recordings dropped no window", v->name);
        if (v->has_window_buffer && diag) CHECK(s_vkcg.diag_windows > 0, "%s: diagnostic %d wrote no window", v->name, diag);
        if (v->has_window_buffer && diag == VK_CG_DIAG_CPU_WRITE)
            CHECK(s_vkcg.host.count.records == 0 && s_vkcg.host.count.dispatches == 0, "%s: diagnostic 1 recorded %llu windows and %llu dispatches", v->name, s_vkcg.host.count.records, s_vkcg.host.count.dispatches);
        if (v->has_window_buffer && replay_on_cpu) {
            CHECK(st.cpu_replayed > 0, "%s: no submit was replayed by the CPU", v->name);
            CHECK(s_vkcg.host.count.cpu_replays == st.cpu_replayed, "%s: %llu CPU replays counted for %u", v->name, s_vkcg.host.count.cpu_replays, st.cpu_replayed);
        }
        if (v->has_window_buffer) CHECK(gpu_draws > 0, "%s: no draw bound the window buffer", v->name);
        if (v->has_window_buffer) CHECK(tail_only_windows > 0, "%s: no window with a tail and no rows was recorded", v->name);
        else CHECK(gpu_draws == 0 && copied_draws > 0, "%s: with no window buffer every draw copies into the uniform arena (%u GPU draws)", v->name, gpu_draws);
    }
    s_stats[kind] = (pass_stats){ s_cm.vs_hit, s_cm.vs_miss, s_cm.ps_hit, s_cm.ps_miss, 0, 0 };
#ifdef __SWITCH__
    s_stats[kind].sparse_checks = s_sparse.checks; s_stats[kind].sparse_diffs = s_sparse.diffs;
#endif
    rcg_host_release(&s_vkcg.host);
}

static void print_outcomes(const variant* v, int mode)
{
    const rcg_counters* c = &s_vkcg.host.count;
    printf("  %-20s mode %d: records %-5llu log rows %-7llu empty %-4llu dispatches %-4llu workgroups %-4llu dropped %-4llu verified %llu/%llu", v->name, mode,
           c->records, c->log_rows, c->empty_windows, c->dispatches, c->workgroups, c->dropped_records, c->verified_windows, c->mismatched_windows);
    for (unsigned o = RCG_NO_RECORD_ROOM; o < RCG_OUTCOMES; o++) if (c->fallbacks[o]) printf(" %s=%llu", rcg_outcome_name((rcg_outcome)o), c->fallbacks[o]);
    printf("\n");
}

static void check_diag_environment(void)
{
    static const struct { const char* value; int want; } cases[] = {
        { "1", VK_CG_DIAG_CPU_WRITE }, { "2", VK_CG_DIAG_CPU_WRITE_AND_DISPATCH }, { "0", VK_CG_DIAG_OFF }, { "", VK_CG_DIAG_OFF },
        { "3", VK_CG_DIAG_OFF }, { "12", VK_CG_DIAG_OFF }, { "1x", VK_CG_DIAG_OFF }, { "-1", VK_CG_DIAG_OFF },
    };
    unsetenv("PS3_VK_CONST_GPU_DIAG");
    CHECK(vk_cg_diag_from_env() == VK_CG_DIAG_OFF, "an unset diagnostic is off");
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        setenv("PS3_VK_CONST_GPU_DIAG", cases[i].value, 1);
        CHECK(vk_cg_diag_from_env() == cases[i].want, "PS3_VK_CONST_GPU_DIAG='%s' reads as %d, want %d", cases[i].value, vk_cg_diag_from_env(), cases[i].want);
    }
    unsetenv("PS3_VK_CONST_GPU_DIAG");
}

static void check_cpu_replay_needs_a_mapping(void)
{
    rcg_list empty;
    memset(&empty, 0, sizeof empty);
    memset(&s_batch.cgarena, 0, sizeof s_batch.cgarena);
    s_vkcg.host.count.cpu_replays = 0;
    CHECK(vk_cg_replay_on_cpu(&empty) == 0 && s_vkcg.host.count.cpu_replays == 0, "with no window buffer the CPU cannot replay a list");
}

/* Every behaviour of the mode is gated on the active flag: with it down (a failed init leaves the mode requested, host.mode set and
 * rcg_env_mode() at 1 or 2) the byte-compare reuse and the previous-rows compare are the 246g code, with it up they are off. */
static void check_gates_follow_the_active_flag(int mode)
{
    memset(&s_vkcg, 0, sizeof s_vkcg);
    s_vkcg.host.mode = mode;
    CHECK(rcg_env_mode() == mode, "the environment gives mode %d", rcg_env_mode());
    check_diag_environment();
    CHECK(vk_cg_active() == 0, "a failed init must read as inactive");
#ifdef __SWITCH__
    s_constant_byte_reuse = 1;
    CHECK(vk_byte_reuse_on() == 1, "with the mode requested but not active the byte-compare reuse stays on (as 246g)");
    CHECK(vk_ps_byte_reuse_on() == 1, "the fragment bytes' compare is on with the mode inactive");
    s_vkcg.on = 1;
    CHECK(vk_byte_reuse_on() == 0, "with the mode active the vertex byte-compare reuse is off");
    CHECK(vk_ps_byte_reuse_on() == 1, "with the mode active the fragment bytes' compare stays on (they are CPU copies in the uniform arena)");
    s_constant_byte_reuse = 0;
    CHECK(vk_ps_byte_reuse_on() == 0, "the fragment bytes' compare follows PS3RECOMP_VK_CONST_BYTE_REUSE");
#endif
    s_vkcg.on = 1;
    CHECK(vk_cg_active() == 1, "an initialised mode reads as active");
    s_vkcg.on = 0;
    s_vkcg.host.count.fallbacks[RCG_UNRANGED] = 0;
    vk_cg_note_unranged();
    CHECK(s_vkcg.host.count.fallbacks[RCG_UNRANGED] == 0, "an inactive mode counts nothing");
    s_vkcg.on = 1;
    vk_cg_note_unranged();
    CHECK(s_vkcg.host.count.fallbacks[RCG_UNRANGED] == 1, "an active mode counts the unranged draw");
    check_cpu_replay_needs_a_mapping();
    s_vkcg.host.count.fallbacks[RCG_UNRANGED] = 0;
    s_vkcg.on = 0;
    s_cm.vs_ok = 1;
    vk_cg_abort();
    CHECK(s_cm.vs_ok == 1, "an inactive mode leaves the memo alone on an abort");
    s_vkcg.on = 1;
    vk_cg_abort();
    CHECK(s_cm.vs_ok == 0, "an active mode forgets the reusable windows on an abort");
    s_vkcg.on = 0;
}

/* The diagnostics and the CPU replay, on the stream of the first variant (its copy path's reference is still there). */
static void run_the_extra_passes(const variant* vt, int mode, u32 seed, u32 draws)
{
    static const struct { const char* name; int mode, diag, replay_on_cpu; } passes[] = {
        { "diag 1: the CPU writes, no dispatch", RCG_MODE_ON, VK_CG_DIAG_CPU_WRITE, 0 },
        { "diag 2: the CPU writes, dispatch on top", RCG_MODE_ON, VK_CG_DIAG_CPU_WRITE_AND_DISPATCH, 0 },
        { "every third dispatch replayed by the CPU", -1, VK_CG_DIAG_OFF, 1 },
    };
    for (unsigned i = 0; i < sizeof passes / sizeof passes[0]; i++) {
        const int pass_mode = passes[i].mode < 0 ? mode : passes[i].mode;
        run_pass(vt, PASS_GPU, pass_mode, seed, passes[i].diag, passes[i].replay_on_cpu);
        CHECK(draws == s_draw_count, "%s: %u draws on the copy path, %u in the pass", passes[i].name, draws, s_draw_count);
        const rcg_counters* c = &s_vkcg.host.count;
        if (passes[i].diag == VK_CG_DIAG_CPU_WRITE) CHECK(c->records == 0 && c->dispatches == 0 && s_vkcg.diag_windows > 200, "%s: %llu records, %llu windows written", passes[i].name, c->records, s_vkcg.diag_windows);
        else CHECK(c->records > 200 && c->dispatches > 0, "%s: nothing was recorded", passes[i].name);
        printf("  %-20s %s: records %llu dispatches %llu diag windows %llu cpu replays %llu\n", vt->name, passes[i].name, c->records, c->dispatches, s_vkcg.diag_windows, c->cpu_replays);
    }
}

int main(int argc, char** argv)
{
    if (argc != 3) { fprintf(stderr, "usage: %s <1|2> <seed>\n", argv[0]); return 2; }
    const int mode = atoi(argv[1]);
    const u32 seed = (u32)strtoul(argv[2], NULL, 10);
    if (setenv("PS3_VK_CONST_GPU", argv[1], 1) || setenv("PS3RECOMP_VK_CONST_REUSE", "1", 1) || setenv("PS3RECOMP_VK_SPARSE_VERIFY", "1", 1)) return 2;
    for (u32 k = 0; k < FRAME_SLOTS; k++) {
        s_window[k] = (u8*)mmap(NULL, TEST_ARENA_BYTES, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (s_window[k] == MAP_FAILED) { perror("mmap"); return 2; }
    }
    check_gates_follow_the_active_flag(mode);
#ifdef __SWITCH__
    const rcg_outcome SPAN_FALLBACK = RCG_NO_SPAN_ROOM;
#else
    const rcg_outcome SPAN_FALLBACK = RCG_OUTCOMES;     /* sparse plans exist only in the Switch build: no span is ever recorded */
#endif
    const variant variants[] = {
        { "production lists", 32768, 131072, 524288, 1ull << 30, 1, RCG_RECORDED, 0 },
        { "tiny record list", 40, 131072, 524288, 1ull << 30, 1, RCG_NO_RECORD_ROOM, 0 },
        { "tiny log", 32768, 131072, 700, 1ull << 30, 1, RCG_NO_LOG_ROOM, 0 },
        { "tiny span list", 32768, 12, 524288, 1ull << 30, 1, SPAN_FALLBACK, 0 },
        { "window range 100 KB", 32768, 131072, 524288, 100000u, 1, RCG_BAD_WINDOW, 0 },
        { "no window buffer", 32768, 131072, 524288, 1ull << 30, 0, RCG_NO_ARENA, 0 },
        { "window buffer 128 KB", 32768, 131072, 524288, 1ull << 30, 1, RCG_BAD_WINDOW, SMALL_WINDOW_BUFFER_BYTES },
    };
    for (unsigned i = 0; i < sizeof variants / sizeof variants[0]; i++) {
        const variant* vt = &variants[i];
        s_reference_count = 0;
        run_pass(vt, PASS_COPY_PATH, 0, seed + i, 0, 0);
        const u32 draws = s_draw_count, submits = s_reference_count;
#ifdef __SWITCH__
        CHECK(s_stats[PASS_COPY_PATH].sparse_checks > 0 && s_stats[PASS_COPY_PATH].sparse_diffs == 0, "%s: sparse VERIFY on the copy path: %llu checks, %llu differences", vt->name,
              s_stats[PASS_COPY_PATH].sparse_checks, s_stats[PASS_COPY_PATH].sparse_diffs);
#endif
        run_pass(vt, PASS_FAILED_INIT, mode, seed + i, 0, 0);
        CHECK(draws == s_draw_count, "%s: %u draws on the copy path, %u with the mode requested but not active", vt->name, draws, s_draw_count);
        CHECK(!memcmp(&s_stats[PASS_COPY_PATH], &s_stats[PASS_FAILED_INIT], sizeof s_stats[0]),
              "%s: a requested-but-inactive mode changed the memo or the sparse verify counters (hits %llu/%llu, sparse checks %llu/%llu)", vt->name,
              s_stats[PASS_COPY_PATH].vs_hit, s_stats[PASS_FAILED_INIT].vs_hit, s_stats[PASS_COPY_PATH].sparse_checks, s_stats[PASS_FAILED_INIT].sparse_checks);
        run_pass(vt, PASS_GPU, mode, seed + i, 0, 0);
        CHECK(draws == s_draw_count, "%s: %u draws on the copy path, %u on the GPU path", vt->name, draws, s_draw_count);
        const rcg_counters* c = &s_vkcg.host.count;
        if (vt->has_window_buffer) CHECK(c->records > 0 && c->dispatches > 0, "%s: nothing was recorded", vt->name);
        else CHECK(c->records == 0 && c->dispatches == 0, "%s: a window was recorded with no window buffer", vt->name);
        if (vt->expected_fallback == RCG_OUTCOMES) CHECK(c->records > 200, "%s: the stream is too thin to mean anything", vt->name);
        else if (vt->expected_fallback != RCG_RECORDED) CHECK(c->fallbacks[vt->expected_fallback] > 0, "%s: the fallback %s never happened", vt->name, rcg_outcome_name(vt->expected_fallback));
        else CHECK(c->records > 200 && c->empty_windows > 0 && c->fallbacks[RCG_VERIFY_FASTDRAW] > 0, "%s: the stream is too thin to mean anything (%llu records, %llu empty)",
                   vt->name, c->records, c->empty_windows);
        printf("  %-20s %u draws, %u submits compared\n", vt->name, draws, submits);
        print_outcomes(vt, mode);
        if (i == 0) run_the_extra_passes(vt, mode, seed + i, draws);
        for (u32 k = 0; k < s_reference_count; k++) free(s_reference[k].bytes);
    }
    for (u32 k = 0; k < RCG_SLOTS; k++) free(s_meta[k]);
    if (g_failures) { fprintf(stderr, "test_vk_const_gpu_window: %u FAILURES\n", g_failures); return 1; }
    puts("test_vk_const_gpu_window: ALL PASS");
    return 0;
}
