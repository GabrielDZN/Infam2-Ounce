#ifndef PS3RECOMP_RSX_CONST_GPU_H
#define PS3RECOMP_RSX_CONST_GPU_H
/*
 * (247g) PS3_VK_CONST_GPU: the vertex-shader constant windows written by the GPU.
 *
 * Host side of the scheme, free of Vulkan so a host test can run it:
 *
 *  - The mirror: a CPU copy of the 512 vertex constant rows, as the window records last saw them. A window miss compares the
 *    rows its program reads with the mirror and appends the rows that differ (row index + 16 B value) to the log, then updates
 *    the mirror. The mirror is the only state the diff needs; the FIFO decode is not involved.
 *  - The list: what one submit's compute pass consumes. A record {log_end, window base, rows (dense first|count<<16, or the index
 *    of the first of span_count sparse span words), tail offset and length} stands for one window; the window's viewport tail
 *    (up to 64 B) sits beside the record in a fixed slot of the tail pool; every RCG_CHUNK_RECORDS records a snapshot of the
 *    whole mirror, taken before the record's own diff, gives one workgroup its starting state.
 *  - const_replay.comp: workgroup c loads snapshot c, walks records [c * CHUNK, ...) in order, applies the log entries between
 *    the previous record's log_end and its own, and writes the window's rows and its tail to the window buffer (the VS constant
 *    window buffer, a copy of the uniform arena's layout that the CPU never writes). One record's slice of the log holds
 *    each row at most once (a window diffs each of its rows once), so the shader needs no ordering among those entries.
 *    A second mode of the same shader (fill_words != 0) writes a poison pattern over the start of the buffer (verify mode).
 *    The shader trusts nothing it reads from the list: a record's log position is clamped to the log's entry count, its span
 *    count to RCG_SPANS_MAX, a span word read past the span words is zero, and every store is bounded by the buffer's length
 *    (the counts travel in the push constants). rcg_replay_on_cpu does the same walk on the CPU (a dispatch that could not be
 *    recorded), and rcg_window_write writes one window's bytes at once (the PS3_VK_CONST_GPU_DIAG diagnostic).
 *  - One meta buffer holds both a slot's pending and its submitted list, so a slot whose submitted list is still on the GPU takes
 *    no window (RCG_SLOT_BUSY).
 *
 * The replay of the list therefore equals, for every row a window covers, the mirror at the time the window was recorded, which is
 * the engine's row value the CPU copy would have written. A window that does not fit (a full list, a bad layout) changes nothing
 * in the mirror or the list and is not served: the caller copies it into the uniform arena and binds that.
 */
#include "ps3emu/ps3types.h"
#include "rsx_constant_plan.h"
#include <stdlib.h>
#include <string.h>

enum {
    RCG_ROWS = RSX_CONSTANT_ROWS,
    RCG_ROW_WORDS = 4,
    RCG_ROW_BYTES = 16,
    RCG_SNAPSHOT_WORDS = RCG_ROWS * RCG_ROW_WORDS,
    RCG_CHUNK_RECORDS = 128,        /* = CHUNK in const_replay.comp */
    RCG_RECORD_WORDS = 8,
    RCG_TAIL_WORDS_MAX = 16,        /* the viewport tail's slot: 64 B, as the engine's vs_tail */
    RCG_SPAN_COUNT_SHIFT = 16,
    RCG_SPAN_FIRST_MASK = 0xFFFFu,
    RCG_WORKGROUP_THREADS = 128,    /* = local_size_x in const_replay.comp */
    RCG_SHARED_BYTES = RCG_SNAPSHOT_WORDS * 4,   /* the state of the 512 rows */
    RCG_PUSH_WORDS = 10,
    RCG_PUSH_FILL_WORDS = 7,        /* the poison fill's length; 0 selects the replay */
    RCG_PUSH_LOG_COUNT = 8,         /* the log entries the list holds: no record may name more */
    RCG_PUSH_SPAN_WORDS = 9,        /* the span words the list holds: no record may name a span past them */
    RCG_SPANS_MAX = RSX_CONSTANT_MAX_SPANS,
    RCG_REPORT_MAX = 16,
    RCG_DIFF_BLOCK_ROWS = 4         /* rows compared with one test while a window is mostly unchanged */
};

/* Why a window was not given to the GPU (rcg_outcome > 0), counted per reason. */
typedef enum {
    RCG_RECORDED = 0,
    RCG_EMPTY,              /* no rows to write: nothing to do on either path (not a fallback) */
    RCG_NO_RECORD_ROOM,
    RCG_NO_LOG_ROOM,
    RCG_NO_SNAPSHOT_ROOM,
    RCG_NO_SPAN_ROOM,
    RCG_BAD_ROWS,           /* rows or plan outside the 512-row file */
    RCG_BAD_WINDOW,         /* window offset not word-aligned or beyond the bound window buffer range */
    RCG_BAD_TAIL,           /* tail not word-aligned, longer than its slot, or overlapping the rows */
    RCG_NO_ARENA,           /* the window buffer does not exist, was not made with storage usage, or the pass is not running */
    RCG_UNRANGED,           /* a draw whose program indexes the file freely: the whole file is copied */
    RCG_VERIFY_FASTDRAW,    /* PS3RECOMP_ENG_FASTDRAW_VERIFY runs the window code twice */
    RCG_NO_REFERENCE_ROOM,  /* PS3_VK_CONST_GPU=2: the reference copy of the submit's rows cannot grow */
    RCG_SLOT_BUSY,          /* the slot's previous list is still on the GPU (the pending and submitted lists share one meta buffer) */
    RCG_OUTCOMES
} rcg_outcome;

static inline const char* rcg_outcome_name(rcg_outcome o)
{
    static const char* const names[RCG_OUTCOMES] = { "recorded", "empty", "record", "log", "snapshot", "span",
                                                     "rows", "window", "tail", "arena", "unranged", "fastdraw-verify", "reference", "busy" };
    return o < RCG_OUTCOMES ? names[o] : "?";
}

/* The meta buffer's regions, in 32-bit words. */
typedef struct {
    u32 record_cap, span_cap, snapshot_cap, log_cap;
    u32 records_base, tails_base, spans_base, snapshots_base, log_rows_base, log_values_base, total_words;
} rcg_layout;

static inline u32 rcg_align4(u32 words) { return (words + 3u) & ~3u; }

/* 0: the capacities do not fit (or are zero). */
static inline int rcg_layout_make(rcg_layout* l, u32 record_cap, u32 span_cap, u32 log_cap)
{
    memset(l, 0, sizeof *l);
    if (!record_cap || !span_cap || !log_cap || record_cap > (1u << 20) || span_cap > (1u << 24) || log_cap > (1u << 24))
        return 0;
    l->record_cap = record_cap; l->span_cap = span_cap; l->log_cap = log_cap;
    l->snapshot_cap = (record_cap + RCG_CHUNK_RECORDS - 1u) / RCG_CHUNK_RECORDS;
    l->records_base = 0;
    l->tails_base = l->records_base + record_cap * RCG_RECORD_WORDS;
    l->spans_base = l->tails_base + record_cap * RCG_TAIL_WORDS_MAX;
    l->snapshots_base = rcg_align4(l->spans_base + span_cap);
    l->log_rows_base = l->snapshots_base + l->snapshot_cap * RCG_SNAPSHOT_WORDS;
    l->log_values_base = rcg_align4(l->log_rows_base + log_cap);
    l->total_words = l->log_values_base + log_cap * RCG_ROW_WORDS;
    return 1;
}

/* One submit's windows. The pointers address the mapped meta buffer (the GPU reads the same words). */
typedef struct {
    u32* records; u32* tails; u32* spans; u32* snapshots; u32* log_rows; u32* log_values;
    u32 record_cap, span_cap, snapshot_cap, log_cap;
    u32 record_count, span_count, snapshot_count, log_count;
} rcg_list;

static inline void rcg_list_attach(rcg_list* list, u32* meta, const rcg_layout* l)
{
    memset(list, 0, sizeof *list);
    list->records = meta + l->records_base; list->tails = meta + l->tails_base; list->spans = meta + l->spans_base;
    list->snapshots = meta + l->snapshots_base;
    list->log_rows = meta + l->log_rows_base; list->log_values = meta + l->log_values_base;
    list->record_cap = l->record_cap; list->span_cap = l->span_cap;
    list->snapshot_cap = l->snapshot_cap; list->log_cap = l->log_cap;
}

static inline void rcg_list_reset(rcg_list* list)
{
    list->record_count = list->span_count = list->snapshot_count = list->log_count = 0;
}

typedef struct { u8 rows[RCG_ROWS * RCG_ROW_BYTES]; } rcg_mirror;

/* What a window is: the engine's rows, the interval the program reads, the sparse plan inside it (or NULL), the viewport tail
 * and where the window starts in the window buffer (the offset the uniform arena gave it). */
typedef struct {
    const u8* rows;                 /* the 512-row file; row r at rows + 16 * r */
    u32 first, count;
    const rsx_constant_plan* plan;
    const u8* tail;                 /* tail_bytes bytes, written at window_offset + tail_offset */
    u32 tail_offset, tail_bytes;
    u32 window_offset;              /* bytes; row r lands at window_offset + 16 * r */
    u32 arena_range;                /* bytes of the window buffer the compute pass can write */
} rcg_window;

typedef struct { rsx_constant_span span[RSX_CONSTANT_MAX_SPANS]; u32 count, rows; } rcg_spans;

/* The spans a window covers: the plan's when it holds, else the dense interval (RCG_EMPTY: an interval of no rows, kept as a
 * span of none so that a tail alone can still be recorded). */
static inline rcg_outcome rcg_window_spans(const rcg_window* w, rcg_spans* out)
{
    out->count = out->rows = 0;
    if (w->first > RCG_ROWS || w->count > RCG_ROWS - w->first) return RCG_BAD_ROWS;
    if (w->plan && w->plan->count) {
        if (!rsx_constant_plan_valid(w->plan, w->first, w->count)) return RCG_BAD_ROWS;
        for (u32 i = 0; i < w->plan->count; i++) out->span[i] = w->plan->spans[i];
        out->count = w->plan->count; out->rows = w->plan->rows;
        return RCG_RECORDED;
    }
    out->span[0] = (rsx_constant_span){ w->first, w->count };
    out->count = 1; out->rows = w->count;
    return w->count ? RCG_RECORDED : RCG_EMPTY;
}

static inline u32 rcg_span_word(rsx_constant_span s) { return s.first | (s.count << RCG_SPAN_COUNT_SHIFT); }

/* The byte just past the last row the spans cover, from the window's start. */
static inline u32 rcg_spans_end_bytes(const rcg_spans* s)
{
    u32 last_end = 0;
    for (u32 i = 0; i < s->count; i++) {
        const u32 end = s->span[i].first + s->span[i].count;
        if (s->span[i].count && end > last_end) last_end = end;
    }
    return last_end * RCG_ROW_BYTES;
}

static inline int rcg_tail_valid(const rcg_window* w, const rcg_spans* s)
{
    if (!w->tail_bytes) return 1;
    return w->tail && !(w->tail_offset & 3u) && !(w->tail_bytes & 3u) && w->tail_bytes <= RCG_TAIL_WORDS_MAX * 4u &&
           w->tail_offset >= rcg_spans_end_bytes(s);
}

/* How far into the window buffer the pass writes for this window (its rows and its tail), from the window's start. */
static inline u64 rcg_window_extent_bytes(const rcg_window* w, const rcg_spans* s)
{
    u64 extent = rcg_spans_end_bytes(s);
    if (w->tail_bytes && (u64)w->tail_offset + w->tail_bytes > extent) extent = (u64)w->tail_offset + w->tail_bytes;
    return extent;
}

/* A window must start on a word and end inside the range the pass is bound to. */
static inline int rcg_window_fits_arena(const rcg_window* w, const rcg_spans* s)
{
    if (w->window_offset & 3u) return 0;
    return (u64)w->window_offset + rcg_window_extent_bytes(w, s) <= (u64)w->arena_range;
}

static inline int rcg_row_equal(const u8* a, const u8* b)
{
    u64 x[RCG_ROW_BYTES / 8], y[RCG_ROW_BYTES / 8];
    memcpy(x, a, sizeof x); memcpy(y, b, sizeof y);
    return !((x[0] ^ y[0]) | (x[1] ^ y[1]));
}

/* RCG_DIFF_BLOCK_ROWS rows at once (fixed size, so the compiler loads them as vectors). */
static inline int rcg_block_equal(const u8* a, const u8* b)
{
    enum { WORDS = RCG_DIFF_BLOCK_ROWS * RCG_ROW_BYTES / 8 };
    u64 x[WORDS], y[WORDS], difference = 0;
    memcpy(x, a, sizeof x); memcpy(y, b, sizeof y);
    for (u32 i = 0; i < WORDS; i++) difference |= x[i] ^ y[i];
    return difference == 0;
}

/* Record one window. The mirror, the list and the log change only when RCG_RECORDED is returned.
 * *new_rows: how many rows the diff logged (the log's growth). */
static inline rcg_outcome rcg_record_window(rcg_mirror* mirror, rcg_list* list, const rcg_window* w, u32* new_rows)
{
    rcg_spans spans;
    *new_rows = 0;
    const rcg_outcome shape = rcg_window_spans(w, &spans);
    if (shape != RCG_RECORDED && !(shape == RCG_EMPTY && w->tail_bytes)) return shape;
    if (!rcg_tail_valid(w, &spans)) return RCG_BAD_TAIL;
    if (!rcg_window_fits_arena(w, &spans)) return RCG_BAD_WINDOW;
    const int sparse = w->plan && w->plan->count;
    const int needs_snapshot = list->record_count % RCG_CHUNK_RECORDS == 0;
    if (list->record_count >= list->record_cap) return RCG_NO_RECORD_ROOM;
    if (needs_snapshot && list->snapshot_count >= list->snapshot_cap) return RCG_NO_SNAPSHOT_ROOM;
    if (sparse && (u64)list->span_count + spans.count > list->span_cap) return RCG_NO_SPAN_ROOM;
    if ((u64)list->log_count + spans.rows > list->log_cap) return RCG_NO_LOG_ROOM;

    if (needs_snapshot)
        memcpy(list->snapshots + (size_t)list->snapshot_count++ * RCG_SNAPSHOT_WORDS, mirror->rows, sizeof mirror->rows);
    u32 logged = list->log_count;
    for (u32 s = 0; s < spans.count; s++) {
        const u32 end = spans.span[s].first + spans.span[s].count;
        for (u32 r = spans.span[s].first; r < end;) {
            const u32 block = end - r < RCG_DIFF_BLOCK_ROWS ? end - r : RCG_DIFF_BLOCK_ROWS;
            const u8* source = w->rows + (size_t)r * RCG_ROW_BYTES;
            u8* held = mirror->rows + (size_t)r * RCG_ROW_BYTES;
            if (block < RCG_DIFF_BLOCK_ROWS || !rcg_block_equal(source, held)) {
                for (u32 k = 0; k < block; k++, source += RCG_ROW_BYTES, held += RCG_ROW_BYTES) {
                    if (rcg_row_equal(source, held)) continue;
                    list->log_rows[logged] = r + k;
                    memcpy(list->log_values + (size_t)logged * RCG_ROW_WORDS, source, RCG_ROW_BYTES);
                    memcpy(held, source, RCG_ROW_BYTES);
                    logged++;
                }
            }
            r += block;
        }
    }
    u32* record = list->records + (size_t)list->record_count * RCG_RECORD_WORDS;
    record[0] = logged;
    record[1] = w->window_offset;
    record[4] = w->tail_offset >> 2; record[5] = w->tail_bytes >> 2; record[6] = record[7] = 0;
    if (w->tail_bytes) memcpy(list->tails + (size_t)list->record_count * RCG_TAIL_WORDS_MAX, w->tail, w->tail_bytes);
    if (sparse) {
        record[2] = list->span_count; record[3] = spans.count;
        for (u32 s = 0; s < spans.count; s++) list->spans[list->span_count++] = rcg_span_word(spans.span[s]);
    } else {
        record[2] = rcg_span_word(spans.span[0]); record[3] = 0;
    }
    *new_rows = logged - list->log_count;
    list->log_count = logged;
    list->record_count++;
    return RCG_RECORDED;
}

/* Decode a record's spans (the inverse of the record format). */
static inline u32 rcg_record_spans(const rcg_list* list, u32 record_index, rsx_constant_span out[RSX_CONSTANT_MAX_SPANS])
{
    const u32* r = list->records + (size_t)record_index * RCG_RECORD_WORDS;
    if (!r[3]) {
        out[0] = (rsx_constant_span){ r[2] & RCG_SPAN_FIRST_MASK, r[2] >> RCG_SPAN_COUNT_SHIFT };
        return 1;
    }
    for (u32 i = 0; i < r[3]; i++) {
        const u32 word = list->spans[r[2] + i];
        out[i] = (rsx_constant_span){ word & RCG_SPAN_FIRST_MASK, word >> RCG_SPAN_COUNT_SHIFT };
    }
    return r[3];
}

/* The words the compute pass takes as push constants (the replay: fill_words 0). */
static inline void rcg_push_constants(u32 out[RCG_PUSH_WORDS], const rcg_list* list, const rcg_layout* l)
{
    out[0] = list->record_count; out[1] = l->records_base; out[2] = l->tails_base; out[3] = l->spans_base;
    out[4] = l->snapshots_base; out[5] = l->log_rows_base; out[6] = l->log_values_base; out[RCG_PUSH_FILL_WORDS] = 0;
    out[RCG_PUSH_LOG_COUNT] = list->log_count; out[RCG_PUSH_SPAN_WORDS] = list->span_count;
}

/* The push constants of the fill dispatch (verify mode): the poison word over the first `words` words of the window buffer. */
static inline void rcg_fill_push_constants(u32 out[RCG_PUSH_WORDS], u32 words)
{
    memset(out, 0, RCG_PUSH_WORDS * sizeof out[0]);
    out[RCG_PUSH_FILL_WORDS] = words;
}

static inline u32 rcg_chunk_count(const rcg_list* list)
{
    return (list->record_count + RCG_CHUNK_RECORDS - 1u) / RCG_CHUNK_RECORDS;
}

/* The CPU's reference copy of a window, in span order, then the tail (what PS3_VK_CONST_GPU=2 compares the GPU's bytes with). */
static inline u32 rcg_window_reference_copy(u8* dst, const rcg_window* w)
{
    rcg_spans spans;
    const rcg_outcome shape = rcg_window_spans(w, &spans);
    if (shape != RCG_RECORDED && shape != RCG_EMPTY) return 0;
    u32 bytes = 0;
    for (u32 s = 0; s < spans.count; s++) {
        const u32 n = spans.span[s].count * RCG_ROW_BYTES;
        memcpy(dst + bytes, w->rows + (size_t)spans.span[s].first * RCG_ROW_BYTES, n);
        bytes += n;
    }
    if (w->tail_bytes) { memcpy(dst + bytes, w->tail, w->tail_bytes); bytes += w->tail_bytes; }
    return bytes;
}

/* A window written by the CPU where the compute pass would write it: its rows (by span, at window_offset + 16 * row), then its tail,
 * into `buffer` of `buffer_bytes`. RCG_RECORDED: written. RCG_EMPTY: no rows and no tail, nothing to write. Anything else: a window
 * the list would not take either, and nothing is written. The diagnostic mode PS3_VK_CONST_GPU_DIAG uses it in place of the dispatch. */
static inline rcg_outcome rcg_window_write(u8* buffer, u64 buffer_bytes, const rcg_window* w)
{
    rcg_spans spans;
    const rcg_outcome shape = rcg_window_spans(w, &spans);
    if (shape == RCG_EMPTY && !w->tail_bytes) return RCG_EMPTY;
    if (shape != RCG_RECORDED && shape != RCG_EMPTY) return shape;
    if (!rcg_tail_valid(w, &spans)) return RCG_BAD_TAIL;
    if (!rcg_window_fits_arena(w, &spans) || (u64)w->window_offset + rcg_window_extent_bytes(w, &spans) > buffer_bytes) return RCG_BAD_WINDOW;
    u8* window = buffer + w->window_offset;
    for (u32 s = 0; s < spans.count; s++)
        memcpy(window + (size_t)spans.span[s].first * RCG_ROW_BYTES, w->rows + (size_t)spans.span[s].first * RCG_ROW_BYTES,
               (size_t)spans.span[s].count * RCG_ROW_BYTES);
    if (w->tail_bytes) memcpy(window + w->tail_offset, w->tail, w->tail_bytes);
    return RCG_RECORDED;
}

/* The compute pass's work on the CPU: the list replayed into `buffer` of `buffer_bytes`, chunk by chunk, with the bounds the shader
 * keeps (a log position past the log, a span past the span words, a store past the buffer change nothing). vk_cg_pre uses it when
 * the dispatch could not be recorded, so that the submit's draws still read the constants they were recorded with. */
static inline void rcg_replay_on_cpu(const rcg_list* list, u8* buffer, u64 buffer_bytes)
{
    u32 state[RCG_SNAPSHOT_WORDS];
    for (u32 chunk = 0; chunk < rcg_chunk_count(list); chunk++) {
        memcpy(state, list->snapshots + (size_t)chunk * RCG_SNAPSHOT_WORDS, sizeof state);
        const u32 first = chunk * RCG_CHUNK_RECORDS;
        const u32 end = first + RCG_CHUNK_RECORDS < list->record_count ? first + RCG_CHUNK_RECORDS : list->record_count;
        u32 applied = first ? list->records[(size_t)(first - 1) * RCG_RECORD_WORDS] : 0;
        if (applied > list->log_count) applied = list->log_count;
        for (u32 r = first; r < end; r++) {
            const u32* record = list->records + (size_t)r * RCG_RECORD_WORDS;
            const u32 log_end = record[0] < list->log_count ? record[0] : list->log_count;
            for (u32 e = applied; e < log_end; e++)
                memcpy(state + (size_t)(list->log_rows[e] & (RCG_ROWS - 1u)) * RCG_ROW_WORDS, list->log_values + (size_t)e * RCG_ROW_WORDS, RCG_ROW_BYTES);
            applied = log_end;
            const u32 span_count = record[3] < RCG_SPANS_MAX ? record[3] : RCG_SPANS_MAX;
            for (u32 s = 0; s < (span_count ? span_count : 1u); s++) {
                const u32 index = record[2] + s;
                const u32 word = !span_count ? record[2] : index < list->span_count ? list->spans[index] : 0u;
                const u32 named_first = word & RCG_SPAN_FIRST_MASK, named_rows = word >> RCG_SPAN_COUNT_SHIFT;
                const u32 span_first = named_first < RCG_ROWS ? named_first : RCG_ROWS;
                const u32 span_rows = named_rows < RCG_ROWS - span_first ? named_rows : RCG_ROWS - span_first;
                const u64 at = (u64)(record[1] & ~3u) + (u64)span_first * RCG_ROW_BYTES;
                for (u32 w = 0; w < span_rows * RCG_ROW_WORDS; w++) {
                    const u64 where = at + (u64)w * 4u;
                    if (where + 4u <= buffer_bytes) memcpy(buffer + where, state + (size_t)span_first * RCG_ROW_WORDS + w, 4u);
                }
            }
            const u32 tail_words = record[5] < RCG_TAIL_WORDS_MAX ? record[5] : RCG_TAIL_WORDS_MAX;
            for (u32 w = 0; w < tail_words; w++) {
                const u64 where = (u64)(record[1] & ~3u) + (u64)record[4] * 4u + (u64)w * 4u;
                if (where + 4u <= buffer_bytes) memcpy(buffer + where, list->tails + (size_t)r * RCG_TAIL_WORDS_MAX + w, 4u);
            }
        }
    }
}

typedef struct { u32 record, row, window_offset; u8 expected[RCG_ROW_BYTES], actual[RCG_ROW_BYTES]; } rcg_mismatch;
typedef struct {
    unsigned long long windows, rows, bad_rows, bad_windows;
    u32 reported;
    rcg_mismatch first[RCG_REPORT_MAX];
} rcg_verify_result;

enum { RCG_TAIL_REPORT_ROW = 0xFFFFFFFFu };   /* the row field of a mismatch in a window's tail */

/* After the submit's fence: every row and tail of every record in `list` as the window buffer holds it, against the reference copy
 * (each record's rows in span order, then its tail, as rcg_window_reference_copy wrote them). Bytes beyond the buffer or the
 * reference count as mismatches. The tail counts as one row of its window in the totals. */
static inline void rcg_verify(rcg_verify_result* out, const rcg_list* list, const u8* arena, u64 arena_bytes,
                              const u8* ref, u64 ref_bytes)
{
    u64 at = 0;
    for (u32 i = 0; i < list->record_count; i++) {
        rsx_constant_span spans[RSX_CONSTANT_MAX_SPANS];
        const u32 n = rcg_record_spans(list, i, spans);
        const u32* record = list->records + (size_t)i * RCG_RECORD_WORDS;
        const u32 base = record[1];
        const u32 tail_offset = record[4] * 4u, tail_bytes = record[5] * 4u;
        int bad_window = 0;
        out->windows++;
        for (u32 s = 0; s < n; s++) {
            for (u32 k = 0; k < spans[s].count; k++, at += RCG_ROW_BYTES) {
                const u32 row = spans[s].first + k;
                const u64 where = (u64)base + (u64)row * RCG_ROW_BYTES;
                const int reachable = where + RCG_ROW_BYTES <= arena_bytes && at + RCG_ROW_BYTES <= ref_bytes;
                out->rows++;
                if (reachable && !memcmp(arena + where, ref + at, RCG_ROW_BYTES)) continue;
                out->bad_rows++; bad_window = 1;
                if (out->reported < RCG_REPORT_MAX) {
                    rcg_mismatch* m = &out->first[out->reported++];
                    m->record = i; m->row = row; m->window_offset = base;
                    memset(m->expected, 0, sizeof m->expected); memset(m->actual, 0, sizeof m->actual);
                    if (at + RCG_ROW_BYTES <= ref_bytes) memcpy(m->expected, ref + at, RCG_ROW_BYTES);
                    if (where + RCG_ROW_BYTES <= arena_bytes) memcpy(m->actual, arena + where, RCG_ROW_BYTES);
                }
            }
        }
        if (tail_bytes) {
            const u64 where = (u64)base + tail_offset;
            const int reachable = where + tail_bytes <= arena_bytes && at + tail_bytes <= ref_bytes;
            out->rows++;
            if (!reachable || memcmp(arena + where, ref + at, tail_bytes)) {
                out->bad_rows++; bad_window = 1;
                if (out->reported < RCG_REPORT_MAX) {
                    rcg_mismatch* m = &out->first[out->reported++];
                    m->record = i; m->row = RCG_TAIL_REPORT_ROW; m->window_offset = base;
                    memset(m->expected, 0, sizeof m->expected); memset(m->actual, 0, sizeof m->actual);
                    if (at < ref_bytes) memcpy(m->expected, ref + at, ref_bytes - at < RCG_ROW_BYTES ? ref_bytes - at : RCG_ROW_BYTES);
                    if (where < arena_bytes) memcpy(m->actual, arena + where, arena_bytes - where < RCG_ROW_BYTES ? arena_bytes - where : RCG_ROW_BYTES);
                }
            }
            at += tail_bytes;
        }
        out->bad_windows += bad_window;
    }
}

/* ---- the host side of the whole scheme: what vk_const_gpu.inc drives from the renderer ------------------------------------- */

enum {
    RCG_SLOTS = 2,                                      /* >= VK_FIF_MAX, checked where the two meet */
    RCG_MODE_OFF = 0, RCG_MODE_ON = 1, RCG_MODE_VERIFY = 2,
    RCG_REFERENCE_FIRST_BYTES = 1u << 16,
    RCG_REFERENCE_MAX_BYTES = 64u << 20,
    RCG_POISON_BYTE = 0xDE,
    RCG_POISON_WORD = 0xDEDEDEDEu
};

typedef struct {
    rcg_list pending;                   /* windows recorded since the slot's last submit */
    rcg_list submitted;                 /* the list the slot's last submit carries, until its fence has been waited for */
    u8* reference;                      /* PS3_VK_CONST_GPU=2: the CPU's rows and tail of every pending record, one after another */
    size_t reference_capacity, reference_used, submitted_reference_bytes;
    u64 pending_extent_bytes, submitted_extent_bytes;   /* how far into the window buffer the pending / submitted records write */
    const u8* submitted_arena;          /* the window buffer's mapping (verify mode reads it after the fence; the CPU never writes it) */
    u64 submitted_arena_bytes;
} rcg_slot;

typedef struct {
    unsigned long long records, log_rows, snapshots, dispatches, workgroups, empty_windows, dropped_records,
                       verified_lists, verified_windows, verified_rows, mismatched_windows, mismatched_rows, cpu_replays;
    unsigned long long fallbacks[RCG_OUTCOMES];
} rcg_counters;

typedef struct {
    int mode;
    u64 arena_limit;                    /* the most of the window buffer the compute pass can address */
    rcg_mirror mirror;
    rcg_slot slot[RCG_SLOTS];
    rcg_counters count;
} rcg_host;

/* PS3_VK_CONST_GPU: unset or 0 = off (the 246g copy path), 1 = on, 2 = on, with the CPU keeping a reference copy that every
 * GPU-written window is compared with after the submit's fence. Anything else is off. */
static inline int rcg_env_mode(void)
{
    static int mode = -1;
    if (mode < 0) {
        const char* e = getenv("PS3_VK_CONST_GPU");
        mode = e && e[0] == '1' && !e[1] ? RCG_MODE_ON : e && e[0] == '2' && !e[1] ? RCG_MODE_VERIFY : RCG_MODE_OFF;
    }
    return mode;
}

static inline void rcg_host_release(rcg_host* h)
{
    for (u32 s = 0; s < RCG_SLOTS; s++) { free(h->slot[s].reference); h->slot[s].reference = NULL; }
}

static inline void rcg_host_reset_slot_lists(rcg_host* h, u32 slot_index)
{
    rcg_slot* s = &h->slot[slot_index];
    rcg_list_reset(&s->pending);
    s->reference_used = 0;
    s->pending_extent_bytes = 0;
}

/* Windows recorded and not yet given to a submit (an arena destroyed, a recording abandoned, a dispatch that could not be recorded):
 * their rows never reach the window buffer. The caller must also forget every window the draws could still reuse. */
static inline void rcg_host_drop_pending(rcg_host* h, u32 slot_index)
{
    h->count.dropped_records += h->slot[slot_index].pending.record_count;
    rcg_host_reset_slot_lists(h, slot_index);
}

static inline int rcg_host_reserve_reference(rcg_slot* s, size_t bytes)
{
    const size_t need = s->reference_used + bytes;
    if (need <= s->reference_capacity) return 1;
    if (need > RCG_REFERENCE_MAX_BYTES) return 0;
    size_t capacity = s->reference_capacity ? s->reference_capacity : RCG_REFERENCE_FIRST_BYTES;
    while (capacity < need) capacity *= 2;
    u8* grown = (u8*)realloc(s->reference, capacity);
    if (!grown) return 0;
    s->reference = grown; s->reference_capacity = capacity;
    return 1;
}

/* A window miss: the rows and tail it covers go to the list, or (anything but RCG_RECORDED and RCG_EMPTY) the caller copies them
 * into the uniform arena and binds that. In verify mode the CPU's own bytes also go to the reference; the poison the comparison
 * needs is written by the GPU (the fill dispatch over rcg_host_extent), never by the CPU. */
static inline rcg_outcome rcg_host_serve(rcg_host* h, u32 slot_index, const rcg_window* w)
{
    rcg_slot* s = &h->slot[slot_index];
    if (s->submitted.record_count) { h->count.fallbacks[RCG_SLOT_BUSY]++; return RCG_SLOT_BUSY; }
    if (h->mode == RCG_MODE_VERIFY) {
        if (!rcg_host_reserve_reference(s, (size_t)w->count * RCG_ROW_BYTES + w->tail_bytes)) { h->count.fallbacks[RCG_NO_REFERENCE_ROOM]++; return RCG_NO_REFERENCE_ROOM; }
    }
    u32 logged = 0;
    const rcg_outcome out = rcg_record_window(&h->mirror, &s->pending, w, &logged);
    if (out == RCG_EMPTY) { h->count.empty_windows++; return out; }
    if (out != RCG_RECORDED) { h->count.fallbacks[out]++; return out; }
    h->count.records++;
    h->count.log_rows += logged;
    rcg_spans spans;
    rcg_window_spans(w, &spans);
    const u64 extent = (u64)w->window_offset + rcg_window_extent_bytes(w, &spans);
    if (extent > s->pending_extent_bytes) s->pending_extent_bytes = extent;
    if (h->mode == RCG_MODE_VERIFY) s->reference_used += rcg_window_reference_copy(s->reference + s->reference_used, w);
    return out;
}

/* The slot's command buffer is about to be submitted: the pending windows become the list the compute pass replays. 0: none. */
static inline u32 rcg_host_submit(rcg_host* h, u32 slot_index, const u8* arena, u64 arena_bytes)
{
    rcg_slot* s = &h->slot[slot_index];
    const u32 records = s->pending.record_count;
    if (!records) return 0;
    s->submitted = s->pending;
    s->submitted_reference_bytes = s->reference_used;
    s->submitted_extent_bytes = s->pending_extent_bytes;
    s->submitted_arena = arena; s->submitted_arena_bytes = arena_bytes;
    h->count.snapshots += s->pending.snapshot_count;
    h->count.dispatches++;
    h->count.workgroups += rcg_chunk_count(&s->pending);
    rcg_host_reset_slot_lists(h, slot_index);
    return records;
}

/* Verify mode: the words from the start of the window buffer that the submitted records write (what the fill dispatch poisons). */
static inline u32 rcg_host_submitted_words(const rcg_host* h, u32 slot_index)
{
    return (u32)((h->slot[slot_index].submitted_extent_bytes + 3u) / 4u);
}

/* The slot's submitted list will never be replayed (its dispatch could not be recorded, its recording was abandoned): its windows
 * are lost. The caller must also forget every window the draws could still reuse. */
static inline void rcg_host_drop_submitted(rcg_host* h, u32 slot_index)
{
    rcg_slot* s = &h->slot[slot_index];
    h->count.dropped_records += s->submitted.record_count;
    s->submitted.record_count = 0;
}

/* The fence of the slot's last submit has been waited for: in verify mode, every window the pass wrote is compared with the CPU's
 * rows. Returns the number of windows the list held. */
static inline u32 rcg_host_complete(rcg_host* h, u32 slot_index, rcg_verify_result* result)
{
    rcg_slot* s = &h->slot[slot_index];
    const u32 windows = s->submitted.record_count;
    memset(result, 0, sizeof *result);
    if (!windows) return 0;
    if (h->mode == RCG_MODE_VERIFY) {
        rcg_verify(result, &s->submitted, s->submitted_arena, s->submitted_arena_bytes, s->reference, s->submitted_reference_bytes);
        h->count.verified_lists++;
        h->count.verified_windows += result->windows; h->count.verified_rows += result->rows;
        h->count.mismatched_windows += result->bad_windows; h->count.mismatched_rows += result->bad_rows;
    }
    s->submitted.record_count = 0;
    return windows;
}
#endif
