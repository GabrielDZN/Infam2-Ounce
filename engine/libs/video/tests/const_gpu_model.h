/* (247g) PS3_VK_CONST_GPU test support: the reference replay, a C port of const_replay.comp (replay and fill modes), and a scenario
 * runner that checks the window buffer the GPU path writes against the 246g copy path's bytes for the same windows, byte for byte
 * (a window the host did not record leaves its bytes untouched). Included by test_const_gpu.c and test_const_gpu_vk.c. */
#ifndef CONST_GPU_MODEL_H
#define CONST_GPU_MODEL_H
#include "../rsx_const_gpu.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { ARENA_BYTES = 8u << 20, WINDOW_ALIGN = 256, TAIL_AND_PS_BYTES = 512, POISON = 0xA5 };

typedef struct { u32 state; } rng_t;
static u32 rnd(rng_t* r) { r->state = r->state * 1664525u + 1013904223u; return r->state >> 8; }
static u32 rnd_below(rng_t* r, u32 n) { return n ? rnd(r) % n : 0; }

/* ---- the reference replay: snapshot, then the log in order, then the windows (no parallelism) -------------------------------- */
static void model_store_bytes(u8* window, u32 window_bytes, u64 at, const void* source, u32 bytes)
{
    for (u32 i = 0; i < bytes; i += 4)
        if (at + i + 4 <= window_bytes) memcpy(window + at + i, (const u8*)source + i, 4);
}

static void model_replay(const rcg_list* list, u8* arena, u32 arena_bytes)
{
    u32 state[RCG_SNAPSHOT_WORDS];
    for (u32 chunk = 0; chunk < rcg_chunk_count(list); chunk++) {
        memcpy(state, list->snapshots + (size_t)chunk * RCG_SNAPSHOT_WORDS, sizeof state);
        const u32 first = chunk * RCG_CHUNK_RECORDS;
        u32 end = first + RCG_CHUNK_RECORDS;
        if (end > list->record_count) end = list->record_count;
        u32 applied = first ? list->records[(size_t)(first - 1) * RCG_RECORD_WORDS] : 0;
        for (u32 r = first; r < end; r++) {
            const u32 log_end = list->records[(size_t)r * RCG_RECORD_WORDS];
            for (u32 e = applied; e < log_end; e++)
                memcpy(state + (size_t)list->log_rows[e] * RCG_ROW_WORDS, list->log_values + (size_t)e * RCG_ROW_WORDS, RCG_ROW_BYTES);
            applied = log_end;
            rsx_constant_span spans[RSX_CONSTANT_MAX_SPANS];
            const u32 n = rcg_record_spans(list, r, spans);
            const u32* record = list->records + (size_t)r * RCG_RECORD_WORDS;
            const u32 base = record[1];
            for (u32 s = 0; s < n; s++)
                model_store_bytes(arena, arena_bytes, (u64)base + (size_t)spans[s].first * RCG_ROW_BYTES,
                                  state + (size_t)spans[s].first * RCG_ROW_WORDS, spans[s].count * RCG_ROW_BYTES);
            model_store_bytes(arena, arena_bytes, (u64)base + record[4] * 4u, list->tails + (size_t)r * RCG_TAIL_WORDS_MAX, record[5] * 4u);
        }
    }
}

/* ---- const_replay.comp, line by line: 128 logical threads, phases between barriers, a random thread order inside a phase ------ */
static void port_shuffle(rng_t* r, u32* order)
{
    for (u32 i = 0; i < RCG_WORKGROUP_THREADS; i++) order[i] = i;
    for (u32 i = RCG_WORKGROUP_THREADS - 1; i > 0; i--) { const u32 j = rnd_below(r, i + 1); const u32 t = order[i]; order[i] = order[j]; order[j] = t; }
}

static void port_store_word(u32* arena_words, u32 arena_word_count, u32 index, u32 value)
{
    if (index < arena_word_count) arena_words[index] = value;
}

/* const_replay.comp's read_log_end: a record's log position never passes the entries the list holds (the push constant). */
static u32 port_clamp_log_end(const rcg_list* list, u32 log_end) { return log_end < list->log_count ? log_end : list->log_count; }

static void port_workgroup(const rcg_list* list, u32 workgroup, u32* arena_words, u32 arena_word_count, rng_t* rng)
{
    enum { THREADS = RCG_WORKGROUP_THREADS, CHUNK = RCG_CHUNK_RECORDS, ROWS = RCG_ROWS, ROW_WORDS = RCG_ROW_WORDS };
    u32 state[RCG_SNAPSHOT_WORDS], order[THREADS];
    const u32 first_record = workgroup * CHUNK;
    u32 end_record = first_record + CHUNK;
    if (end_record > list->record_count) end_record = list->record_count;
    const u32* snapshot = list->snapshots + (size_t)workgroup * RCG_SNAPSHOT_WORDS;

    port_shuffle(rng, order);
    for (u32 t = 0; t < THREADS; t++)
        for (u32 i = order[t]; i < RCG_SNAPSHOT_WORDS; i += THREADS) state[i] = snapshot[i];
    /* barrier */
    u32 applied = first_record == 0 ? 0 : port_clamp_log_end(list, list->records[(size_t)(first_record - 1) * RCG_RECORD_WORDS]);
    for (u32 r = first_record; r < end_record; r++) {
        const u32* record = list->records + (size_t)r * RCG_RECORD_WORDS;
        const u32 log_end = port_clamp_log_end(list, record[0]), window_word = record[1] >> 2, ref = record[2];
        const u32 span_count = record[3] < RCG_SPANS_MAX ? record[3] : RCG_SPANS_MAX;
        port_shuffle(rng, order);
        for (u32 t = 0; t < THREADS; t++)
            for (u32 entry = applied + order[t]; entry < log_end; entry += THREADS) {
                const u32 row = list->log_rows[entry] & (ROWS - 1u);
                for (u32 k = 0; k < ROW_WORDS; k++) state[row * ROW_WORDS + k] = list->log_values[(size_t)entry * ROW_WORDS + k];
            }
        applied = log_end;
        /* barrier */
        rsx_constant_span spans[RSX_CONSTANT_MAX_SPANS];
        u32 n = 0;
        if (span_count == 0) { spans[0].first = ref & RCG_SPAN_FIRST_MASK; spans[0].count = ref >> RCG_SPAN_COUNT_SHIFT; n = 1; }
        else for (; n < span_count; n++) {
            const u32 word = ref + n < list->span_count ? list->spans[ref + n] : 0u;
            spans[n].first = word & RCG_SPAN_FIRST_MASK; spans[n].count = word >> RCG_SPAN_COUNT_SHIFT;
        }
        for (u32 s = 0; s < n; s++) {
            const u32 first = spans[s].first < ROWS ? spans[s].first : ROWS;
            const u32 rows = spans[s].count < ROWS - first ? spans[s].count : ROWS - first;
            const u32 at = first * ROW_WORDS, words = rows * ROW_WORDS;
            port_shuffle(rng, order);
            for (u32 t = 0; t < THREADS; t++)
                for (u32 i = order[t]; i < words; i += THREADS) port_store_word(arena_words, arena_word_count, window_word + at + i, state[at + i]);
        }
        const u32 tail_word = record[4], tail_words = record[5] < RCG_TAIL_WORDS_MAX ? record[5] : RCG_TAIL_WORDS_MAX;
        const u32* tail_pool = list->tails + (size_t)r * RCG_TAIL_WORDS_MAX;
        port_shuffle(rng, order);
        for (u32 t = 0; t < THREADS; t++)
            for (u32 i = order[t]; i < tail_words; i += THREADS) port_store_word(arena_words, arena_word_count, window_word + tail_word + i, tail_pool[i]);
        /* barrier */
    }
}

static void port_replay(const rcg_list* list, u8* arena, u32 arena_bytes, u32 seed)
{
    rng_t rng = { seed | 1u };
    for (u32 g = 0; g < rcg_chunk_count(list); g++) port_workgroup(list, g, (u32*)(void*)arena, arena_bytes / 4u, &rng);
}

/* The fill mode of the shader: every thread of every workgroup strides over the first min(fill_words, length) words. */
static void port_fill(u8* arena, u32 arena_bytes, u32 fill_words, u32 workgroups)
{
    u32* words = (u32*)(void*)arena;
    const u32 stride = workgroups * RCG_WORKGROUP_THREADS, limit = fill_words < arena_bytes / 4u ? fill_words : arena_bytes / 4u;
    for (u32 group = 0; group < workgroups; group++)
        for (u32 thread = 0; thread < RCG_WORKGROUP_THREADS; thread++)
            for (u32 i = group * RCG_WORKGROUP_THREADS + thread; i < limit; i += stride) words[i] = RCG_POISON_WORD;
}

/* The shader writes a record's log entries without ordering them, which is right only while no row repeats inside one record. */
static int model_log_rows_unique_per_record(const rcg_list* list)
{
    u32 previous_end = 0;
    for (u32 r = 0; r < list->record_count; r++) {
        const u32 end = list->records[(size_t)r * RCG_RECORD_WORDS];
        u8 seen[RCG_ROWS] = { 0 };
        for (u32 e = previous_end; e < end; e++)
            if (seen[list->log_rows[e]]++) return 0;
        previous_end = end;
    }
    return 1;
}

/* ---- replay back ends the scenario runner can compare ------------------------------------------------------------------------ */
typedef void (*replay_fn)(void* context, const rcg_list* list, const rcg_layout* layout, const u32* meta, u8* arena, u32 arena_bytes);
typedef struct { const char* name; replay_fn run; void* context; } replay_backend;

static void backend_model(void* c, const rcg_list* l, const rcg_layout* y, const u32* m, u8* a, u32 n)
{ (void)c; (void)y; (void)m; model_replay(l, a, n); }
static void backend_port(void* c, const rcg_list* l, const rcg_layout* y, const u32* m, u8* a, u32 n)
{ (void)y; (void)m; port_replay(l, a, n, (u32)(uintptr_t)c); }
static void backend_cpu_replay(void* c, const rcg_list* l, const rcg_layout* y, const u32* m, u8* a, u32 n)
{ (void)c; (void)y; (void)m; rcg_replay_on_cpu(l, a, n); }

/* ---- the scenarios ------------------------------------------------------------------------------------------------------------ */
typedef struct {
    const char* name;
    u32 seed, windows;
    u32 flush_min, flush_max;          /* windows per submit */
    u32 record_cap, span_cap, log_cap;
    u32 max_changed_rows;              /* rows rewritten between two windows */
    u32 sparse_percent, empty_percent, small_percent;
    u32 range_cut_percent;             /* windows whose arena range is cut short (fallback: BAD_WINDOW) */
    u32 tail_percent;                  /* windows with a viewport tail */
    u32 bad_tail_percent;              /* of those, tails the host refuses (fallback: BAD_TAIL) */
} scenario;

typedef struct {
    unsigned long long windows, outcomes[RCG_OUTCOMES], submits, rows_logged, snapshots, max_records, verify_rows;
} scenario_stats;

static void poison_arena(u8* a) { memset(a, POISON, ARENA_BYTES); }

/* What the 246g copy path writes for a window: its rows, then its tail. */
static void write_window_bytes(u8* buffer, const rcg_window* w)
{
    rcg_spans spans;
    const rcg_outcome shape = rcg_window_spans(w, &spans);
    if (shape == RCG_BAD_ROWS) return;
    if (shape == RCG_RECORDED)
        for (u32 s = 0; s < spans.count; s++)
            memcpy(buffer + w->window_offset + (size_t)spans.span[s].first * RCG_ROW_BYTES,
                   w->rows + (size_t)spans.span[s].first * RCG_ROW_BYTES, (size_t)spans.span[s].count * RCG_ROW_BYTES);
    if (w->tail_bytes) memcpy(buffer + w->window_offset + w->tail_offset, w->tail, w->tail_bytes);
}

enum { TAIL_SLOT_BYTES = RCG_TAIL_WORDS_MAX * 4, TAIL_OVERSIZED_BYTES = TAIL_SLOT_BYTES + 16, TAIL_UNALIGNED_BYTES = 6, TAIL_UNALIGNED_SHIFT = 2 };

static void choose_tail(rng_t* rng, const scenario* sc, u32 rows_end_bytes, u8 tail[TAIL_OVERSIZED_BYTES], u32* offset, u32* bytes)
{
    static const u32 sizes[] = { 16, 32, 48, 64 };
    *bytes = 0;
    *offset = rows_end_bytes;
    if (rnd_below(rng, 100) >= sc->tail_percent) return;
    *bytes = sizes[rnd_below(rng, 4)];
    *offset = rows_end_bytes + 16u * rnd_below(rng, 4);
    for (u32 i = 0; i < TAIL_OVERSIZED_BYTES; i++) tail[i] = (u8)rnd(rng);
    if (rnd_below(rng, 100) >= sc->bad_tail_percent) return;
    switch (rnd_below(rng, 4)) {
    case 0: *bytes = TAIL_UNALIGNED_BYTES; break;
    case 1: *offset += TAIL_UNALIGNED_SHIFT; break;
    case 2: *bytes = TAIL_OVERSIZED_BYTES; break;
    default: if (rows_end_bytes >= 16) *offset = rows_end_bytes - 16; break;
    }
}

static void mutate_rows(rng_t* rng, u8* rows, u32 max_changed)
{
    static const u32 special[] = { 0x7FC12345u, 0x80000000u, 0x7F800000u, 0xFF800000u, 0u, 0x00000001u };
    u32 n = rnd_below(rng, 8) == 0 ? rnd_below(rng, max_changed + 1) : rnd_below(rng, (max_changed < 24 ? max_changed : 24) + 1);
    if (rnd_below(rng, 40) == 0) n = RCG_ROWS * 2;                       /* a whole new file, rows hit twice */
    for (u32 k = 0; k < n; k++) {
        const u32 row = rnd_below(rng, RCG_ROWS);
        u32 word[4];
        memcpy(word, rows + (size_t)row * RCG_ROW_BYTES, sizeof word);
        if (rnd_below(rng, 4) == 0) for (u32 i = 0; i < 4; i++) word[i] = special[rnd_below(rng, 6)];
        else word[rnd_below(rng, 4)] = rnd(rng) * 2654435761u;
        memcpy(rows + (size_t)row * RCG_ROW_BYTES, word, sizeof word);
    }
}

static void build_random_plan(rng_t* rng, rsx_constant_plan* plan, u32* first, u32* count)
{
    memset(plan, 0, sizeof *plan);
    const u32 spans = 2 + rnd_below(rng, RSX_CONSTANT_MAX_SPANS - 1);
    u32 row = rnd_below(rng, RCG_ROWS / 2);
    *first = row;
    for (u32 s = 0; s < spans; s++) {
        const u32 length = 1 + rnd_below(rng, 24), gap = s ? 1 + rnd_below(rng, 40) : 0;
        if (row + gap + length > RCG_ROWS) break;
        row += gap;
        plan->spans[plan->count++] = (rsx_constant_span){ row, length };
        plan->rows += length;
        row += length;
    }
    *count = row - *first;
    if (plan->count < 2) { memset(plan, 0, sizeof *plan); *count = 1 + rnd_below(rng, 8); }
}

static void choose_window(rng_t* rng, const scenario* sc, u32* first, u32* count, rsx_constant_plan* plan, const u8* rows)
{
    (void)rows;
    memset(plan, 0, sizeof *plan);
    if (rnd_below(rng, 100) < sc->sparse_percent) {
        build_random_plan(rng, plan, first, count);
        assert(!plan->count || rsx_constant_plan_valid(plan, *first, *count));
        if (plan->count) return;
    }
    *first = rnd_below(rng, RCG_ROWS);
    const u32 room = RCG_ROWS - *first;
    *count = rnd_below(rng, 100) < sc->small_percent ? 1 + rnd_below(rng, 12 < room ? 12 : room) : 1 + rnd_below(rng, room);
    if (rnd_below(rng, 100) < sc->empty_percent) *count = 0;
}

static int run_scenario(const scenario* sc, const replay_backend* backends, unsigned nbackends, scenario_stats* stats, int verbose)
{
    rng_t rng = { sc->seed };
    rcg_layout layout;
    assert(rcg_layout_make(&layout, sc->record_cap, sc->span_cap, sc->log_cap));
    u32* meta = (u32*)calloc(layout.total_words, sizeof *meta);
    u8* expected = (u8*)aligned_alloc(16, ARENA_BYTES);      /* the copy path's bytes for the windows the host recorded */
    u8* pristine = (u8*)aligned_alloc(16, ARENA_BYTES);      /* the window buffer before the submit: poison, which only the replay may change */
    u8* replayed = (u8*)aligned_alloc(16, ARENA_BYTES);
    u8* written_by_cpu = (u8*)aligned_alloc(16, ARENA_BYTES);   /* rcg_window_write's bytes for the windows the host recorded */
    u8* refused_sink = (u8*)aligned_alloc(16, ARENA_BYTES);     /* where rcg_window_write is asked about the windows the host did not record */
    size_t ref_cap = 1u << 16;
    u8* ref = (u8*)malloc(ref_cap);
    rcg_mirror* mirror = (rcg_mirror*)calloc(1, sizeof *mirror);
    u8* rows = (u8*)aligned_alloc(16, RCG_ROWS * RCG_ROW_BYTES);
    assert(meta && expected && pristine && replayed && written_by_cpu && refused_sink && ref && mirror && rows);
    rcg_list list;
    rcg_list_attach(&list, meta, &layout);
    for (u32 i = 0; i < RCG_ROWS * RCG_ROW_BYTES; i++) rows[i] = (u8)rnd(&rng);
    if (rnd_below(&rng, 2)) for (u32 i = 0; i < RCG_ROWS * RCG_ROW_BYTES; i++) mirror->rows[i] = (u8)rnd(&rng);   /* an arbitrary mirror */
    poison_arena(expected); poison_arena(pristine); poison_arena(written_by_cpu); poison_arena(refused_sink);

    u32 cursor = 0, until_flush = sc->flush_min + rnd_below(&rng, sc->flush_max - sc->flush_min + 1);
    size_t ref_used = 0;
    int failures = 0;
    for (u32 n = 0; n <= sc->windows; n++) {
        const int last = n == sc->windows;
        u32 first = 0, count = 0, tail_offset = 0, tail_bytes = 0;
        u8 tail[TAIL_OVERSIZED_BYTES] = { 0 };
        rsx_constant_plan plan = { 0 };
        if (!last) {
            mutate_rows(&rng, rows, sc->max_changed_rows);
            choose_window(&rng, sc, &first, &count, &plan, rows);
            choose_tail(&rng, sc, (first + count) * RCG_ROW_BYTES, tail, &tail_offset, &tail_bytes);
            cursor = (cursor + WINDOW_ALIGN - 1u) / WINDOW_ALIGN * WINDOW_ALIGN;
            const u32 reserve = (first + count) * RCG_ROW_BYTES + TAIL_AND_PS_BYTES;
            if (cursor + reserve > ARENA_BYTES) until_flush = 0;
        }
        if (until_flush == 0 || last) {
            if (list.record_count > stats->max_records) stats->max_records = list.record_count;
            if (!model_log_rows_unique_per_record(&list)) { fprintf(stderr, "FAIL %s seed %u: a row repeats inside one record's log slice\n", sc->name, sc->seed); failures++; }
            for (unsigned b = 0; b < nbackends; b++) {
                memcpy(replayed, pristine, ARENA_BYTES);
                backends[b].run(backends[b].context, &list, &layout, meta, replayed, ARENA_BYTES);
                if (memcmp(replayed, expected, ARENA_BYTES)) {
                    u32 at = 0;
                    while (replayed[at] == expected[at]) at++;
                    fprintf(stderr, "FAIL %s seed %u: backend %s differs from the copy path at byte %u (record count %u)\n",
                            sc->name, sc->seed, backends[b].name, at, list.record_count);
                    failures++;
                }
                rcg_verify_result v;
                memset(&v, 0, sizeof v);
                rcg_verify(&v, &list, replayed, ARENA_BYTES, ref, ref_used);
                stats->verify_rows += v.rows;
                if (v.bad_rows || v.windows != list.record_count) {
                    fprintf(stderr, "FAIL %s seed %u: verify of backend %s reports %llu bad rows\n", sc->name, sc->seed, backends[b].name, v.bad_rows);
                    failures++;
                }
            }
            if (memcmp(written_by_cpu, expected, ARENA_BYTES)) {
                u32 at = 0;
                while (written_by_cpu[at] == expected[at]) at++;
                fprintf(stderr, "FAIL %s seed %u: rcg_window_write differs from the copy path at byte %u\n", sc->name, sc->seed, at);
                failures++;
            }
            stats->submits++; stats->snapshots += list.snapshot_count;
            rcg_list_reset(&list); ref_used = 0; cursor = 0;
            poison_arena(expected); poison_arena(written_by_cpu);
            until_flush = sc->flush_min + rnd_below(&rng, sc->flush_max - sc->flush_min + 1);
            if (last) break;
        }
        until_flush--;
        rcg_window w = { rows, first, count, count ? (plan.count ? &plan : NULL) : NULL, tail, tail_offset, tail_bytes, cursor, ARENA_BYTES };
        if (rnd_below(&rng, 100) < sc->range_cut_percent) w.arena_range = cursor + (first + count) * RCG_ROW_BYTES - 1u;
        const u32 before_count = list.record_count;
        u32 logged = 0;
        const rcg_outcome out = rcg_record_window(mirror, &list, &w, &logged);
        stats->windows++; stats->outcomes[out]++; stats->rows_logged += logged;
        const int fits_the_list_or_not_for_room = out != RCG_NO_RECORD_ROOM && out != RCG_NO_LOG_ROOM && out != RCG_NO_SNAPSHOT_ROOM && out != RCG_NO_SPAN_ROOM;
        const rcg_outcome written = rcg_window_write(out == RCG_RECORDED ? written_by_cpu : refused_sink, ARENA_BYTES, &w);
        const rcg_outcome expected_written = fits_the_list_or_not_for_room ? out : RCG_RECORDED;
        if (written != expected_written) {
            fprintf(stderr, "FAIL %s seed %u: the host says %s, rcg_window_write says %s\n", sc->name, sc->seed, rcg_outcome_name(out), rcg_outcome_name(written));
            failures++;
        }
        if (out == RCG_RECORDED) {
            assert(list.record_count == before_count + 1);
            const size_t reference_bytes = (size_t)w.count * RCG_ROW_BYTES + w.tail_bytes;
            if (ref_used + reference_bytes > ref_cap) { ref_cap = ref_cap * 2 + reference_bytes; ref = (u8*)realloc(ref, ref_cap); assert(ref); }
            ref_used += rcg_window_reference_copy(ref + ref_used, &w);
            write_window_bytes(expected, &w);                       /* the 246g copy path's bytes, which the replay must reproduce */
        } else {
            assert(list.record_count == before_count);              /* a fallback window is the CPU's: nothing of it reaches the window buffer */
        }
        cursor += (first + count) * RCG_ROW_BYTES + TAIL_AND_PS_BYTES;
    }
    if (verbose) printf("  %-28s seed %-6u windows %llu submits %llu max records/submit %llu\n", sc->name, sc->seed, stats->windows, stats->submits, stats->max_records);
    free(meta); free(expected); free(pristine); free(replayed); free(written_by_cpu); free(refused_sink); free(ref); free(mirror); free(rows);
    return failures;
}
#endif
