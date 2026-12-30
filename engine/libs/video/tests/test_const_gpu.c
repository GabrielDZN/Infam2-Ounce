/* (247g) PS3_VK_CONST_GPU host tests: the record/log/snapshot format, the CPU model of the replay, a C port of const_replay.comp
 * (threads in random order between barriers, with the fill mode and the buffer-length bound), and the PS3_VK_CONST_GPU=2 verify
 * compare. */
#include "const_gpu_model.h"

static int g_failures;
#define CHECK(cond, ...) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); g_failures++; } } while (0)

static void run_group(const char* name, scenario base, const u32* seeds, unsigned nseeds, const replay_backend* backends, unsigned nbackends)
{
    scenario_stats total;
    memset(&total, 0, sizeof total);
    for (unsigned i = 0; i < nseeds; i++) {
        scenario sc = base;
        sc.seed = seeds[i];
        g_failures += run_scenario(&sc, backends, nbackends, &total, 0);
    }
    printf("  %-34s windows %-7llu submits %-5llu recorded %-7llu empty %-5llu fallback %-6llu rows logged %-8llu snapshots %-5llu max records %llu\n",
           name, total.windows, total.submits, total.outcomes[RCG_RECORDED], total.outcomes[RCG_EMPTY],
           total.windows - total.outcomes[RCG_RECORDED] - total.outcomes[RCG_EMPTY], total.rows_logged, total.snapshots, total.max_records);
    for (unsigned o = 0; o < RCG_OUTCOMES; o++)
        if (o != RCG_RECORDED && o != RCG_EMPTY && total.outcomes[o]) printf("      fallback %-10s %llu\n", rcg_outcome_name((rcg_outcome)o), total.outcomes[o]);
}

static void test_layout(void)
{
    rcg_layout l;
    CHECK(!rcg_layout_make(&l, 0, 16, 16), "zero records accepted");
    CHECK(!rcg_layout_make(&l, 16, 0, 16), "zero spans accepted");
    CHECK(!rcg_layout_make(&l, 16, 16, 0), "zero log accepted");
    CHECK(!rcg_layout_make(&l, (1u << 20) + 1, 16, 16), "huge record capacity accepted");
    CHECK(rcg_layout_make(&l, 129, 33, 17), "small layout refused");
    CHECK(l.snapshot_cap == 2, "129 records need 2 snapshots, got %u", l.snapshot_cap);
    CHECK(l.tails_base == 129 * RCG_RECORD_WORDS, "the tail pool follows the records");
    CHECK(l.spans_base == l.tails_base + 129 * RCG_TAIL_WORDS_MAX, "spans follow the tail pool");
    CHECK(l.snapshots_base % 4 == 0 && l.log_values_base % 4 == 0, "snapshot and value regions stay 16-byte aligned");
    CHECK(l.log_rows_base >= l.snapshots_base + 2 * RCG_SNAPSHOT_WORDS, "log rows overlap the snapshots");
    CHECK(l.total_words >= l.log_values_base + 17 * RCG_ROW_WORDS, "log values overflow the buffer");
    CHECK(RCG_SHARED_BYTES == 8192, "shared memory budget changed: %d", (int)RCG_SHARED_BYTES);
    CHECK(rcg_layout_make(&l, 32768, 131072, 262144), "production layout refused");
    printf("  production layout: %u words (%.2f MB), %u snapshots\n", l.total_words, l.total_words * 4.0 / 1048576.0, l.snapshot_cap);
}

typedef struct { rcg_layout layout; u32* meta; rcg_list list; rcg_mirror mirror; u8 rows[RCG_ROWS * RCG_ROW_BYTES]; } fixture;

static void fixture_open(fixture* f, u32 records, u32 spans, u32 log)
{
    memset(f, 0, sizeof *f);
    assert(rcg_layout_make(&f->layout, records, spans, log));
    f->meta = (u32*)calloc(f->layout.total_words, sizeof(u32));
    rcg_list_attach(&f->list, f->meta, &f->layout);
    for (u32 i = 0; i < sizeof f->rows; i++) f->rows[i] = (u8)(i * 7u + 1u);
    memcpy(f->mirror.rows, f->rows, sizeof f->rows);
}
static void fixture_close(fixture* f) { free(f->meta); }

static rcg_outcome record_with_tail(fixture* f, u32 first, u32 count, const rsx_constant_plan* plan, const u8* tail, u32 tail_offset,
                                    u32 tail_bytes, u32 base, u32 range, u32* logged)
{
    rcg_window w = { f->rows, first, count, plan, tail, tail_offset, tail_bytes, base, range };
    return rcg_record_window(&f->mirror, &f->list, &w, logged);
}

static rcg_outcome record(fixture* f, u32 first, u32 count, const rsx_constant_plan* plan, u32 base, u32 range, u32* logged)
{
    return record_with_tail(f, first, count, plan, NULL, 0, 0, base, range, logged);
}

static void touch_row(fixture* f, u32 row, u8 value) { f->rows[(size_t)row * RCG_ROW_BYTES + 3] = value; }

static void test_record_format(void)
{
    fixture f;
    u32 logged = 99;
    fixture_open(&f, 8, 16, 32);
    CHECK(record(&f, 10, 4, NULL, 4096, 1u << 20, &logged) == RCG_RECORDED && logged == 0, "unchanged rows must not be logged");
    CHECK(f.list.record_count == 1 && f.list.snapshot_count == 1 && f.list.log_count == 0, "first record takes a snapshot, no log");
    CHECK(!memcmp(f.list.snapshots, f.mirror.rows, sizeof f.mirror.rows), "snapshot must equal the mirror");
    touch_row(&f, 11, 0xEE);
    touch_row(&f, 13, 0xEF);
    touch_row(&f, 200, 0xAA);
    CHECK(record(&f, 10, 4, NULL, 8192, 1u << 20, &logged) == RCG_RECORDED && logged == 2, "two rows changed in the window, logged %u", logged);
    CHECK(f.list.log_rows[0] == 11 && f.list.log_rows[1] == 13, "log lists row indexes in ascending order");
    CHECK(f.list.log_values[0 * 4] == *(u32*)(f.rows + 11 * 16), "log carries the row value");
    CHECK(f.mirror.rows[200 * 16 + 3] != 0xAA, "a row outside the window must not enter the mirror");
    CHECK(f.list.records[1 * RCG_RECORD_WORDS + 0] == 2 && f.list.records[1 * RCG_RECORD_WORDS + 1] == 8192, "record carries log end and window offset");
    CHECK(f.list.records[1 * RCG_RECORD_WORDS + 2] == (10u | (4u << 16)) && f.list.records[1 * RCG_RECORD_WORDS + 3] == 0, "dense record holds first|count<<16");
    CHECK(f.list.records[1 * RCG_RECORD_WORDS + 4] == 0 && f.list.records[1 * RCG_RECORD_WORDS + 5] == 0, "a window without a tail records no tail words");

    rsx_constant_plan plan = { .count = 2, .rows = 3, .spans = { { 20, 1 }, { 30, 2 } } };
    touch_row(&f, 31, 0x55);
    CHECK(record(&f, 20, 20, &plan, 12288, 1u << 20, &logged) == RCG_RECORDED && logged == 0 + 1 + (f.mirror.rows[20 * 16 + 3] != f.rows[20 * 16 + 3]), "sparse window logs only the plan's rows (%u)", logged);
    rsx_constant_span back[RSX_CONSTANT_MAX_SPANS];
    CHECK(rcg_record_spans(&f.list, 2, back) == 2 && back[0].first == 20 && back[0].count == 1 && back[1].first == 30 && back[1].count == 2, "sparse spans decode");
    CHECK(f.list.span_count == 2, "sparse spans stored once");

    CHECK(record(&f, 0, 0, NULL, 0, 1u << 20, &logged) == RCG_EMPTY, "no rows: nothing to record");
    CHECK(record(&f, 500, 13, NULL, 0, 1u << 20, &logged) == RCG_BAD_ROWS, "rows past 512");
    CHECK(record(&f, 513, 0, NULL, 0, 1u << 20, &logged) == RCG_BAD_ROWS, "first past 512");
    rsx_constant_plan bad = { .count = 1, .rows = 2, .spans = { { 5, 2 } } };
    CHECK(record(&f, 10, 4, &bad, 0, 1u << 20, &logged) == RCG_BAD_ROWS, "a plan outside the interval");
    CHECK(record(&f, 10, 4, NULL, 6, 1u << 20, &logged) == RCG_BAD_WINDOW, "window offset must be word aligned");
    CHECK(record(&f, 10, 4, NULL, 1000, 1000 + 14 * 16 - 4, &logged) == RCG_BAD_WINDOW, "window past the bound arena range");
    CHECK(record(&f, 10, 4, NULL, 1000, 1000 + 14 * 16, &logged) == RCG_RECORDED, "window ending exactly at the range fits");
    CHECK(f.list.record_count == 4, "failed records must not count (have %u)", f.list.record_count);
    fixture_close(&f);
}

static void test_tail_records(void)
{
    enum { WINDOW_BASE = 4096, RANGE = 1u << 20, TAIL_OFFSET = 14 * 16, TAIL_BYTES = 32 };
    fixture f;
    u32 logged;
    u8 tail[TAIL_SLOT_BYTES + 16];
    for (u32 i = 0; i < sizeof tail; i++) tail[i] = (u8)(0x40 + i);
    fixture_open(&f, 8, 16, 64);

    CHECK(record_with_tail(&f, 10, 4, NULL, tail, TAIL_OFFSET, TAIL_BYTES, WINDOW_BASE, RANGE, &logged) == RCG_RECORDED, "a tail behind the rows is recorded");
    const u32* record_words = f.list.records;
    CHECK(record_words[4] == TAIL_OFFSET / 4 && record_words[5] == TAIL_BYTES / 4, "the record holds the tail's word offset and word count");
    CHECK(!memcmp(f.list.tails, tail, TAIL_BYTES), "the tail's bytes are in the record's slot of the tail pool");

    CHECK(record_with_tail(&f, 10, 4, NULL, tail, 14 * 16, TAIL_SLOT_BYTES, WINDOW_BASE * 2, RANGE, &logged) == RCG_RECORDED, "a full 64 B tail is recorded");
    CHECK(!memcmp(f.list.tails + RCG_TAIL_WORDS_MAX, tail, TAIL_SLOT_BYTES), "the second record's tail is in the second slot");

    CHECK(record_with_tail(&f, 0, 0, NULL, tail, 32, TAIL_BYTES, WINDOW_BASE * 3, RANGE, &logged) == RCG_RECORDED,
          "no rows and a tail: the tail alone is recorded");
    rsx_constant_span back[RSX_CONSTANT_MAX_SPANS];
    CHECK(rcg_record_spans(&f.list, 2, back) == 1 && back[0].count == 0, "a tail-only record covers no rows");
    CHECK(record_with_tail(&f, 0, 0, NULL, NULL, 0, 0, WINDOW_BASE * 4, RANGE, &logged) == RCG_EMPTY, "no rows and no tail stays empty");
    CHECK(f.list.record_count == 3, "an empty window records nothing");

    const u32 count_before = f.list.record_count, log_before = f.list.log_count;
    const rcg_mirror mirror_before = f.mirror;
    touch_row(&f, 11, 0x66);
    struct { const char* name; u32 offset, bytes; const u8* tail; rcg_outcome want; } refused[] = {
        { "tail not word aligned in size", TAIL_OFFSET, 6, tail, RCG_BAD_TAIL },
        { "tail not word aligned in offset", TAIL_OFFSET + 2, 16, tail, RCG_BAD_TAIL },
        { "tail longer than its slot", TAIL_OFFSET, TAIL_SLOT_BYTES + 16, tail, RCG_BAD_TAIL },
        { "tail over the last row", 13 * 16, 16, tail, RCG_BAD_TAIL },
        { "tail pointer missing", TAIL_OFFSET, 16, NULL, RCG_BAD_TAIL },
        { "tail past the bound range", 4000, 64, tail, RCG_BAD_WINDOW },
    };
    for (unsigned i = 0; i < sizeof refused / sizeof refused[0]; i++) {
        const u32 range = refused[i].want == RCG_BAD_WINDOW ? WINDOW_BASE + 4000 + 32 : RANGE;
        CHECK(record_with_tail(&f, 10, 4, NULL, refused[i].tail, refused[i].offset, refused[i].bytes, WINDOW_BASE, range, &logged) == refused[i].want,
              "%s", refused[i].name);
    }
    CHECK(f.list.record_count == count_before && f.list.log_count == log_before && !memcmp(&mirror_before, &f.mirror, sizeof mirror_before),
          "a refused tail changes neither the list nor the mirror");
    CHECK(record_with_tail(&f, 10, 4, NULL, tail, 14 * 16, 16, WINDOW_BASE, WINDOW_BASE + 14 * 16 + 16, &logged) == RCG_RECORDED,
          "a tail ending exactly at the bound range fits");
    fixture_close(&f);
}

static void test_no_room_changes_nothing(void)
{
    struct { const char* name; u32 records, spans, log; rcg_outcome want; int sparse; } cases[] = {
        { "record list full", 1, 16, 64, RCG_NO_RECORD_ROOM, 0 },
        { "log full", 8, 16, 3, RCG_NO_LOG_ROOM, 0 },
        { "span list full", 8, 1, 64, RCG_NO_SPAN_ROOM, 1 },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        fixture f;
        u32 logged;
        fixture_open(&f, cases[i].records, cases[i].spans, cases[i].log);
        rsx_constant_plan plan = { .count = 2, .rows = 4, .spans = { { 40, 2 }, { 50, 2 } } };
        for (u32 r = 40; r < 60; r++) touch_row(&f, r, 0x77);
        if (cases[i].want == RCG_NO_RECORD_ROOM) CHECK(record(&f, 1, 1, NULL, 0, 1u << 20, &logged) == RCG_RECORDED, "%s: setup", cases[i].name);
        rcg_mirror before = f.mirror;
        const u32 count_before = f.list.record_count, log_before = f.list.log_count, snaps = f.list.snapshot_count, spans = f.list.span_count;
        const rcg_outcome got = cases[i].sparse ? record(&f, 40, 12, &plan, 0, 1u << 20, &logged) : record(&f, 40, 12, NULL, 0, 1u << 20, &logged);
        CHECK(got == cases[i].want, "%s: got %s", cases[i].name, rcg_outcome_name(got));
        CHECK(!memcmp(&before, &f.mirror, sizeof before), "%s: the mirror changed on a refused window", cases[i].name);
        CHECK(f.list.record_count == count_before && f.list.log_count == log_before && f.list.snapshot_count == snaps && f.list.span_count == spans,
              "%s: the list changed on a refused window", cases[i].name);
        fixture_close(&f);
    }
    fixture f;
    u32 logged;
    fixture_open(&f, 129, 16, 4096);
    for (u32 n = 0; n < 128; n++) CHECK(record(&f, 0, 1, NULL, 0, 1u << 20, &logged) == RCG_RECORDED, "fill");
    f.list.snapshot_cap = 1;
    rcg_mirror before = f.mirror;
    touch_row(&f, 0, 0x99);
    CHECK(record(&f, 0, 1, NULL, 0, 1u << 20, &logged) == RCG_NO_SNAPSHOT_ROOM, "the 129th record needs a second snapshot");
    CHECK(!memcmp(&before, &f.mirror, sizeof before) && f.list.record_count == 128 && f.list.snapshot_count == 1, "snapshot refusal changes nothing");
    fixture_close(&f);
}

static void test_snapshot_spacing(void)
{
    fixture f;
    u32 logged;
    fixture_open(&f, 300, 16, 4096);
    for (u32 n = 0; n < 300; n++) {
        touch_row(&f, n % 7, (u8)n);
        CHECK(record(&f, 0, 8, NULL, 0, 1u << 20, &logged) == RCG_RECORDED, "record %u", n);
        const u32 want = n / RCG_CHUNK_RECORDS + 1;
        CHECK(f.list.snapshot_count == want, "after record %u there must be %u snapshots, got %u", n, want, f.list.snapshot_count);
    }
    CHECK(rcg_chunk_count(&f.list) == 3, "300 records = 3 chunks");
    u32 push[RCG_PUSH_WORDS];
    rcg_push_constants(push, &f.list, &f.layout);
    CHECK(push[0] == 300 && push[1] == f.layout.records_base && push[2] == f.layout.tails_base && push[3] == f.layout.spans_base &&
          push[4] == f.layout.snapshots_base && push[5] == f.layout.log_rows_base && push[6] == f.layout.log_values_base && push[RCG_PUSH_FILL_WORDS] == 0,
          "push constants: replay mode names every region and no fill words");
    CHECK(push[RCG_PUSH_LOG_COUNT] == f.list.log_count && push[RCG_PUSH_SPAN_WORDS] == f.list.span_count,
          "push constants carry the log entries (%u) and the span words (%u) the list holds", push[RCG_PUSH_LOG_COUNT], push[RCG_PUSH_SPAN_WORDS]);
    u32 fill[RCG_PUSH_WORDS];
    rcg_fill_push_constants(fill, 1234);
    CHECK(fill[RCG_PUSH_FILL_WORDS] == 1234 && fill[0] == 0 && fill[1] == 0 && fill[RCG_PUSH_LOG_COUNT] == 0 && fill[RCG_PUSH_SPAN_WORDS] == 0,
          "fill push constants carry the word count and no records");
    fixture_close(&f);
}

static void test_verify_finds_corruption(void)
{
    enum { WINDOWS = 20, WINDOW_ROWS = 24, FIRST_ROW = 3, STRIDE = 8192, TAIL_AT = (FIRST_ROW + WINDOW_ROWS) * RCG_ROW_BYTES + 32 };
    fixture g;
    u32 logged;
    u8 reference[WINDOWS * (WINDOW_ROWS * RCG_ROW_BYTES + TAIL_SLOT_BYTES)];
    u32 reference_bytes = 0;
    fixture_open(&g, 64, 64, 1024);
    u8* arena = (u8*)calloc(1, ARENA_BYTES);
    for (u32 n = 0; n < WINDOWS; n++) {
        touch_row(&g, FIRST_ROW + n, (u8)(n + 1));
        u8 tail[TAIL_SLOT_BYTES];
        for (u32 i = 0; i < sizeof tail; i++) tail[i] = (u8)(n * 31u + i);
        rcg_window w = { g.rows, FIRST_ROW, WINDOW_ROWS, NULL, tail, TAIL_AT, sizeof tail, n * STRIDE, ARENA_BYTES };
        CHECK(record_with_tail(&g, FIRST_ROW, WINDOW_ROWS, NULL, tail, TAIL_AT, sizeof tail, n * STRIDE, ARENA_BYTES, &logged) == RCG_RECORDED, "record %u", n);
        reference_bytes += rcg_window_reference_copy(reference + reference_bytes, &w);
        write_window_bytes(arena, &w);
    }
    rcg_verify_result clean;
    memset(&clean, 0, sizeof clean);
    rcg_verify(&clean, &g.list, arena, ARENA_BYTES, reference, reference_bytes);
    CHECK(clean.windows == WINDOWS && clean.rows == WINDOWS * (WINDOW_ROWS + 1) && clean.bad_rows == 0 && clean.reported == 0,
          "a clean arena must verify, the tail counting as one row of its window (bad %llu, rows %llu)", clean.bad_rows, clean.rows);

    arena[3 * STRIDE + TAIL_AT + 17] ^= 0x08;
    rcg_verify_result tail_dirty;
    memset(&tail_dirty, 0, sizeof tail_dirty);
    rcg_verify(&tail_dirty, &g.list, arena, ARENA_BYTES, reference, reference_bytes);
    CHECK(tail_dirty.bad_rows == 1 && tail_dirty.bad_windows == 1 && tail_dirty.first[0].record == 3 && tail_dirty.first[0].row == RCG_TAIL_REPORT_ROW &&
          tail_dirty.first[0].window_offset == 3 * STRIDE, "a corrupted tail is found and reported as the tail (row %u)", tail_dirty.first[0].row);
    arena[3 * STRIDE + TAIL_AT + 17] ^= 0x08;

    arena[5 * STRIDE + (FIRST_ROW + 5) * RCG_ROW_BYTES + 9] ^= 0x40;
    arena[11 * STRIDE + FIRST_ROW * RCG_ROW_BYTES] ^= 0x01;
    rcg_verify_result dirty;
    memset(&dirty, 0, sizeof dirty);
    rcg_verify(&dirty, &g.list, arena, ARENA_BYTES, reference, reference_bytes);
    CHECK(dirty.bad_rows == 2 && dirty.bad_windows == 2 && dirty.reported == 2, "two corrupted rows (got %llu rows, %llu windows)", dirty.bad_rows, dirty.bad_windows);
    CHECK(dirty.first[0].record == 5 && dirty.first[0].row == FIRST_ROW + 5 && dirty.first[0].window_offset == 5 * STRIDE,
          "first mismatch located: record %u row %u", dirty.first[0].record, dirty.first[0].row);
    CHECK(dirty.first[0].actual[9] != dirty.first[0].expected[9], "a mismatch carries both values");
    CHECK(dirty.first[1].record == 11 && dirty.first[1].row == FIRST_ROW, "second mismatch located");

    for (u32 n = 0; n < WINDOWS; n++) {
        arena[n * STRIDE + (FIRST_ROW + 7) * RCG_ROW_BYTES + 1] ^= 0xFF;
        arena[n * STRIDE + (FIRST_ROW + 8) * RCG_ROW_BYTES + 1] ^= 0xFF;
    }
    rcg_verify_result many;
    memset(&many, 0, sizeof many);
    rcg_verify(&many, &g.list, arena, ARENA_BYTES, reference, reference_bytes);
    CHECK(many.bad_rows == 2 * WINDOWS + 2 && many.reported == RCG_REPORT_MAX, "reports are capped at %d but every row is counted (%llu, %u)", RCG_REPORT_MAX, many.bad_rows, many.reported);

    rcg_verify_result short_reference;
    memset(&short_reference, 0, sizeof short_reference);
    rcg_verify(&short_reference, &g.list, arena, ARENA_BYTES, reference, reference_bytes - RCG_ROW_BYTES);
    CHECK(short_reference.bad_rows > 0, "a reference shorter than the records must not verify");
    rcg_verify_result small_arena;
    memset(&small_arena, 0, sizeof small_arena);
    rcg_verify(&small_arena, &g.list, arena, STRIDE * 4, reference, reference_bytes);
    CHECK(small_arena.bad_rows > 0, "records beyond the arena must not verify");
    free(arena);
    fixture_close(&g);
}

static void test_port_orders_records(void)
{
    /* The same row changes between two records of one chunk: each window must see the value of its own time, whatever order threads run in. */
    fixture f;
    u32 logged;
    fixture_open(&f, 4, 8, 64);
    CHECK(record(&f, 0, 1, NULL, 0, 4096, &logged) == RCG_RECORDED, "first");
    touch_row(&f, 5, 0x11);
    CHECK(record(&f, 4, 4, NULL, 4096, 8192, &logged) == RCG_RECORDED && logged == 1, "second");
    touch_row(&f, 5, 0x22);
    CHECK(record(&f, 4, 4, NULL, 8192, 12288, &logged) == RCG_RECORDED && logged == 1, "third");
    u8 arena[16384];
    for (u32 seed = 1; seed <= 64; seed++) {
        memset(arena, 0, sizeof arena);
        port_replay(&f.list, arena, sizeof arena, seed);
        CHECK(arena[4096 + 5 * 16 + 3] == 0x11 && arena[8192 + 5 * 16 + 3] == 0x22, "row 5 seen as 0x%02x then 0x%02x (seed %u)", arena[4096 + 5 * 16 + 3], arena[8192 + 5 * 16 + 3], seed);
    }
    fixture_close(&f);
}

static void test_bounds_skip_writes_past_the_buffer(void)
{
    enum { WINDOW_BASE = 4096, ROWS_WRITTEN_IN_BUFFER = 8, BUFFER_BYTES = WINDOW_BASE + ROWS_WRITTEN_IN_BUFFER * RCG_ROW_BYTES, GUARD_BYTES = 8192,
           FIRST_ROW = 0, WINDOW_ROWS = 32 };
    fixture f;
    u32 logged;
    u8 tail[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
    fixture_open(&f, 4, 8, 64);
    for (u32 r = 0; r < 64; r++) touch_row(&f, r, (u8)(r + 1));
    CHECK(record_with_tail(&f, FIRST_ROW, WINDOW_ROWS, NULL, tail, WINDOW_ROWS * 16, sizeof tail, WINDOW_BASE, 1u << 20, &logged) == RCG_RECORDED,
          "setup: a window the host believes fits");
    static u8 reference[2][BUFFER_BYTES + GUARD_BYTES];
    memset(reference, 0xC3, sizeof reference);
    model_replay(&f.list, reference[0], BUFFER_BYTES);
    port_replay(&f.list, reference[1], BUFFER_BYTES, 3);
    for (int backend = 0; backend < 2; backend++) {
        const char* name = backend ? "port" : "model";
        for (u32 i = BUFFER_BYTES; i < sizeof reference[0]; i++)
            if (reference[backend][i] != 0xC3) { CHECK(0, "%s wrote byte %u past the buffer's length", name, i); break; }
        CHECK(!memcmp(reference[backend] + WINDOW_BASE, f.rows, ROWS_WRITTEN_IN_BUFFER * RCG_ROW_BYTES), "%s: the rows inside the buffer are written", name);
    }
    CHECK(!memcmp(reference[0], reference[1], sizeof reference[0]), "model and port agree on a window cut by the buffer's end");
    fixture_close(&f);
}

/* A list whose records name more than it holds (corrupt meta): the dispatch must still end, read inside the list and write inside the
 * buffer. The log values are the last words of the list's allocation, so an unbounded read leaves the allocation and the address
 * sanitizer sees it; the buffer's guard bytes and the first record's window show that nothing else was disturbed. */
static void test_corrupt_list_is_bounded(void)
{
    enum { WINDOW_BYTES = 4096, BUFFER_BYTES = 4 * WINDOW_BYTES, GUARD_BYTES = 4096, GUARD = 0xC3, HUGE_COUNT = 0xFFFFFFF0u, HUGE_SPANS = 0xFFFFu,
           HUGE_REF = 0x7FFFFFF0u, SPAN_WORD_COUNT = 2, FIRST_WINDOW_ROWS = 8, CORRUPT_KINDS = 4, CORRUPT_RECORD = 1, OUTPUTS = 3 };
    for (u32 victim_kind = 0; victim_kind < CORRUPT_KINDS; victim_kind++) {
        fixture f;
        u32 logged;
        fixture_open(&f, 4, 8, 16);
        rsx_constant_plan plan = { .count = 2, .rows = 3, .spans = { { 20, 1 }, { 30, 2 } } };
        for (u32 r = 0; r < 64; r++) touch_row(&f, r, (u8)(r + 1));
        CHECK(record(&f, 0, FIRST_WINDOW_ROWS, NULL, 0, BUFFER_BYTES, &logged) == RCG_RECORDED, "setup: first window");
        touch_row(&f, 21, 0x5A);
        CHECK(record(&f, 20, 12, &plan, WINDOW_BYTES, BUFFER_BYTES, &logged) == RCG_RECORDED && f.list.span_count == SPAN_WORD_COUNT, "setup: sparse window");
        CHECK(record(&f, 40, 4, NULL, 2 * WINDOW_BYTES, BUFFER_BYTES, &logged) == RCG_RECORDED, "setup: third window");
        u32* victim = f.list.records + (size_t)RCG_RECORD_WORDS * CORRUPT_RECORD;
        const char* name = "";
        switch (victim_kind) {
        case 0: victim[0] = HUGE_COUNT; name = "a log position past the log"; break;
        case 1: victim[3] = HUGE_SPANS; name = "a span count past 8"; break;
        case 2: victim[2] = HUGE_REF; name = "a span reference past the span words"; break;
        default: victim[1] = HUGE_COUNT; victim[4] = HUGE_COUNT; victim[5] = HUGE_COUNT; name = "a window and tail offset past the buffer"; break;
        }
        static u8 outputs[OUTPUTS][BUFFER_BYTES + GUARD_BYTES];
        memset(outputs, GUARD, sizeof outputs);
        port_replay(&f.list, outputs[0], BUFFER_BYTES, 11);
        port_replay(&f.list, outputs[1], BUFFER_BYTES, 12);
        rcg_replay_on_cpu(&f.list, outputs[2], BUFFER_BYTES);
        for (u32 out = 0; out < OUTPUTS; out++) {
            for (u32 i = BUFFER_BYTES; i < sizeof outputs[0]; i++)
                if (outputs[out][i] != GUARD) { CHECK(0, "%s, output %u: wrote byte %u past the buffer", name, out, i); break; }
            CHECK(!memcmp(outputs[out], f.rows, FIRST_WINDOW_ROWS * RCG_ROW_BYTES), "%s, output %u: the first window's rows are what they were recorded with", name, out);
        }
        CHECK(!memcmp(outputs[0], outputs[1], sizeof outputs[0]), "%s: two thread orders of the port agree", name);
        CHECK(!memcmp(outputs[1], outputs[2], sizeof outputs[0]), "%s: the port and the CPU replay agree", name);
        fixture_close(&f);
    }
}

static void test_window_write_matches_the_copy_path(void)
{
    enum { WINDOW_BASE = 512, BUFFER_BYTES = 1u << 16, TAIL_AT = 20 * 16, TAIL_LEN = 32, UNTOUCHED = 0xC3 };
    fixture f;
    u8 tail[TAIL_LEN];
    for (u32 i = 0; i < sizeof tail; i++) tail[i] = (u8)(0x90 + i);
    fixture_open(&f, 4, 8, 16);
    static u8 written[BUFFER_BYTES], copied[BUFFER_BYTES];
    rsx_constant_plan plan = { .count = 2, .rows = 3, .spans = { { 4, 1 }, { 10, 2 } } };
    struct { const char* name; rcg_window w; rcg_outcome want; } cases[] = {
        { "dense rows", { f.rows, 3, 9, NULL, NULL, 0, 0, WINDOW_BASE, BUFFER_BYTES }, RCG_RECORDED },
        { "dense rows and a tail", { f.rows, 3, 9, NULL, tail, TAIL_AT, TAIL_LEN, WINDOW_BASE, BUFFER_BYTES }, RCG_RECORDED },
        { "sparse rows and a tail", { f.rows, 4, 8, &plan, tail, TAIL_AT, TAIL_LEN, WINDOW_BASE, BUFFER_BYTES }, RCG_RECORDED },
        { "a tail alone", { f.rows, 0, 0, NULL, tail, TAIL_AT, TAIL_LEN, WINDOW_BASE, BUFFER_BYTES }, RCG_RECORDED },
        { "no rows and no tail", { f.rows, 0, 0, NULL, NULL, 0, 0, WINDOW_BASE, BUFFER_BYTES }, RCG_EMPTY },
        { "rows past 512", { f.rows, 500, 20, NULL, NULL, 0, 0, WINDOW_BASE, BUFFER_BYTES }, RCG_BAD_ROWS },
        { "a tail over the rows", { f.rows, 3, 30, NULL, tail, TAIL_AT, TAIL_LEN, WINDOW_BASE, BUFFER_BYTES }, RCG_BAD_TAIL },
        { "a window past the range", { f.rows, 3, 9, NULL, NULL, 0, 0, WINDOW_BASE, WINDOW_BASE + 12 * 16 - 4 }, RCG_BAD_WINDOW },
        { "a window past the buffer", { f.rows, 3, 9, NULL, NULL, 0, 0, BUFFER_BYTES - 16, BUFFER_BYTES }, RCG_BAD_WINDOW },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        memset(written, UNTOUCHED, sizeof written); memset(copied, UNTOUCHED, sizeof copied);
        const rcg_outcome got = rcg_window_write(written, BUFFER_BYTES, &cases[i].w);
        CHECK(got == cases[i].want, "%s: rcg_window_write says %s, want %s", cases[i].name, rcg_outcome_name(got), rcg_outcome_name(cases[i].want));
        if (cases[i].want == RCG_RECORDED) {
            write_window_bytes(copied, &cases[i].w);
            CHECK(!memcmp(written, copied, sizeof written), "%s: the written bytes differ from the copy path's", cases[i].name);
        } else {
            for (u32 b = 0; b < sizeof written; b++)
                if (written[b] != UNTOUCHED) { CHECK(0, "%s: a refused window wrote byte %u", cases[i].name, b); break; }
        }
    }
    fixture_close(&f);
}

static void test_a_slot_with_a_list_in_flight_takes_no_window(void)
{
    enum { WINDOW_BASE = 256, RANGE = 1u << 16 };
    fixture f;
    static rcg_host host;
    memset(&host, 0, sizeof host);
    host.mode = RCG_MODE_ON;
    fixture_open(&f, 8, 8, 32);
    for (u32 slot = 0; slot < RCG_SLOTS; slot++) {
        rcg_list_attach(&host.slot[slot].pending, f.meta, &f.layout);
        rcg_list_attach(&host.slot[slot].submitted, f.meta, &f.layout);
    }
    rcg_window w = { f.rows, 0, 4, NULL, NULL, 0, 0, WINDOW_BASE, RANGE };
    CHECK(rcg_host_serve(&host, 0, &w) == RCG_RECORDED, "an idle slot takes a window");
    CHECK(rcg_host_submit(&host, 0, NULL, RANGE) == 1, "the window is submitted");
    const u32 log_before = host.slot[0].submitted.log_count, records_before = host.slot[0].submitted.record_count;
    CHECK(rcg_host_serve(&host, 0, &w) == RCG_SLOT_BUSY, "while its list is on the GPU a slot takes no window (the lists share one meta buffer)");
    CHECK(host.slot[0].pending.record_count == 0 && host.slot[0].submitted.record_count == records_before && host.slot[0].submitted.log_count == log_before,
          "a refused window changes neither list");
    CHECK(host.count.fallbacks[RCG_SLOT_BUSY] == 1, "the refusal is counted");
    rcg_verify_result verdict;
    CHECK(rcg_host_complete(&host, 0, &verdict) == 1, "the fence's completion clears the list");
    CHECK(rcg_host_serve(&host, 0, &w) == RCG_RECORDED, "after the completion the slot takes windows again");
    host.mode = RCG_MODE_VERIFY;
    rcg_host_submit(&host, 0, NULL, RANGE);
    CHECK(rcg_host_serve(&host, 0, &w) == RCG_SLOT_BUSY, "verify mode refuses a busy slot too");
    CHECK(host.slot[0].submitted.record_count == 1, "and loses no list");
    rcg_host_release(&host);
    fixture_close(&f);
}

static void test_fill_poisons_only_the_asked_words(void)
{
    enum { BUFFER_BYTES = 4096, FILL_WORDS = 700, GROUPS = 3 };
    u8 buffer[BUFFER_BYTES + 64];
    memset(buffer, 0x11, sizeof buffer);
    port_fill(buffer, BUFFER_BYTES, FILL_WORDS, GROUPS);
    for (u32 i = 0; i < sizeof buffer; i++) {
        const u8 expected = i < FILL_WORDS * 4 ? RCG_POISON_BYTE : 0x11;
        if (buffer[i] != expected) { CHECK(0, "fill: byte %u is 0x%02x, want 0x%02x", i, buffer[i], expected); break; }
    }
    memset(buffer, 0x11, sizeof buffer);
    port_fill(buffer, BUFFER_BYTES, 1u << 20, GROUPS);
    for (u32 i = 0; i < sizeof buffer; i++) {
        const u8 expected = i < BUFFER_BYTES ? RCG_POISON_BYTE : 0x11;
        if (buffer[i] != expected) { CHECK(0, "fill past the length: byte %u is 0x%02x, want 0x%02x", i, buffer[i], expected); break; }
    }
}

static void test_extent_covers_rows_and_tail(void)
{
    enum { WINDOW_BASE = 1024, TAIL_AT = 64 * 16 + 16, TAIL_LEN = 32 };
    fixture f;
    u8 tail[TAIL_LEN] = { 0 };
    fixture_open(&f, 4, 8, 256);
    rcg_window w = { f.rows, 8, 24, NULL, tail, TAIL_AT, TAIL_LEN, WINDOW_BASE, 1u << 20 };
    rcg_spans spans;
    CHECK(rcg_window_spans(&w, &spans) == RCG_RECORDED && rcg_spans_end_bytes(&spans) == 32 * 16, "rows end at the last covered row");
    CHECK(rcg_window_extent_bytes(&w, &spans) == TAIL_AT + TAIL_LEN, "the extent is the tail's end when it lies behind the rows");
    w.tail_bytes = 0;
    CHECK(rcg_window_extent_bytes(&w, &spans) == 32 * 16, "without a tail the extent is the rows' end");
    fixture_close(&f);
}

int main(void)
{
    static const u32 seeds[] = { 1, 2, 3, 5, 8, 13, 21, 34, 55, 89, 144, 233, 377, 610, 987, 1597, 2584, 4181, 6765, 10946 };
    const unsigned nseeds = sizeof seeds / sizeof seeds[0];
    replay_backend backends[] = {
        { "model", backend_model, NULL },
        { "port", backend_port, (void*)(uintptr_t)7 },
        { "port-b", backend_port, (void*)(uintptr_t)90210 },
        { "cpu replay", backend_cpu_replay, NULL },
    };
    const unsigned nbackends = sizeof backends / sizeof backends[0];

    printf("const gpu: format\n");
    test_layout();
    test_record_format();
    test_tail_records();
    test_extent_covers_rows_and_tail();
    test_no_room_changes_nothing();
    test_snapshot_spacing();
    test_verify_finds_corruption();
    test_port_orders_records();
    test_bounds_skip_writes_past_the_buffer();
    test_corrupt_list_is_bounded();
    test_window_write_matches_the_copy_path();
    test_a_slot_with_a_list_in_flight_takes_no_window();
    test_fill_poisons_only_the_asked_words();

    printf("const gpu: replay against the copy path\n");
    const scenario production = { "production", 0, 1500, 20, 400, 32768, 131072, 262144, 24, 20, 3, 25, 0, 70, 0 };
    run_group("dense+sparse, flushes every 20-400", production, seeds, nseeds, backends, nbackends);

    scenario heavy = production;
    heavy.max_changed_rows = 512; heavy.sparse_percent = 5;
    run_group("heavy row churn", heavy, seeds, 8, backends, nbackends);

    scenario sparse = production;
    sparse.sparse_percent = 90; sparse.small_percent = 0;
    run_group("mostly sparse plans", sparse, seeds, 8, backends, nbackends);

    scenario tiny = production;
    tiny.windows = 600; tiny.flush_min = 1; tiny.flush_max = 5;
    run_group("flush every 1-5 windows", tiny, seeds, nseeds, backends, nbackends);

    scenario empties = production;
    empties.empty_percent = 60;
    run_group("60 percent empty windows", empties, seeds, 8, backends, nbackends);

    static const u32 edges[] = { 1, 2, 127, 128, 129, 255, 256, 257, 383, 384, 385, 512, 1000 };
    for (unsigned i = 0; i < sizeof edges / sizeof edges[0]; i++) {
        char name[64];
        scenario edge = production;
        edge.windows = edges[i]; edge.flush_min = edge.flush_max = 100000; edge.empty_percent = 0; edge.range_cut_percent = 0;
        snprintf(name, sizeof name, "one submit of exactly %u windows", edges[i]);
        run_group(name, edge, seeds, 6, backends, nbackends);
    }

    scenario small_record = production;
    small_record.record_cap = 150; small_record.flush_min = small_record.flush_max = 100000; small_record.windows = 700;
    run_group("record list of 150 (no room)", small_record, seeds, 6, backends, nbackends);

    scenario small_log = production;
    small_log.log_cap = 300; small_log.flush_min = 150; small_log.flush_max = 400;
    run_group("log of 300 rows (no room)", small_log, seeds, 6, backends, nbackends);

    scenario small_spans = production;
    small_spans.span_cap = 20; small_spans.sparse_percent = 80;
    run_group("span list of 20 words (no room)", small_spans, seeds, 6, backends, nbackends);

    scenario cut = production;
    cut.range_cut_percent = 30;
    run_group("30 percent of windows past the range", cut, seeds, 6, backends, nbackends);

    scenario no_tails = production;
    no_tails.tail_percent = 0;
    run_group("no viewport tails", no_tails, seeds, 6, backends, nbackends);

    scenario every_tail = production;
    every_tail.tail_percent = 100; every_tail.empty_percent = 40;
    run_group("a tail on every window, 40 percent no rows", every_tail, seeds, 6, backends, nbackends);

    scenario bad_tails = production;
    bad_tails.tail_percent = 100; bad_tails.bad_tail_percent = 40;
    scenario_stats refused;
    memset(&refused, 0, sizeof refused);
    for (unsigned i = 0; i < 6; i++) { scenario sc = bad_tails; sc.seed = seeds[i]; g_failures += run_scenario(&sc, backends, nbackends, &refused, 0); }
    CHECK(refused.outcomes[RCG_BAD_TAIL] > 1000, "40 percent bad tails must be refused as BAD_TAIL (got %llu)", refused.outcomes[RCG_BAD_TAIL]);
    printf("  %-34s windows %-7llu refused tails %llu, recorded %llu\n", "40 percent refused tails", refused.windows, refused.outcomes[RCG_BAD_TAIL], refused.outcomes[RCG_RECORDED]);

    if (g_failures) { fprintf(stderr, "test_const_gpu: %d FAILURES\n", g_failures); return 1; }
    printf("test_const_gpu: ALL PASS\n");
    return 0;
}
