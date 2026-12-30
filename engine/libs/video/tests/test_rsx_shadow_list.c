#include "ps3emu/rsx_shadow_list.h"
#include "rsx_dispatch.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    REGISTERS = 0x2000 / 4,
    MAX_OBJECTS = 1024,
    CONSTANT_ROWS = 468,
    IO_BASE = 0x100000,
    MAX_WORDS = RSX_JOB204_MAX_BLOCKS * RSX_JOB204_BLOCK_BYTES / 4,
    MAX_SPANS = MAX_WORDS / 2,
    CALLER_EA = 0x1000,
    WARMUP_CALLS = 512,
    CORRUPT_SPAN_ROUNDS = 60000,
    CORRUPT_BYTE_ROUNDS = 20000,
};

static int failures;
#define CHECK(condition, ...)                                     \
    do {                                                          \
        if (!(condition)) {                                       \
            if (failures < 20) {                                  \
                fprintf(stderr, "FAIL line %d: ", __LINE__);      \
                fprintf(stderr, __VA_ARGS__);                     \
                fputc('\n', stderr);                              \
            }                                                     \
            ++failures;                                           \
        }                                                         \
    } while (0)

/* ---- reference: a plain word interpreter, independent of the decoder and of the hand-over's method spans ---- */

typedef struct {
    uint32_t regs[REGISTERS];
    uint32_t constants[CONSTANT_ROWS][4];
} machine;

typedef struct {
    machine before_begin;
    uint32_t matrix[16], format, offset, factor, units, stream[16], index_address, index_format, index_count;
} reference_draw;

typedef struct {
    reference_draw draws[MAX_OBJECTS];
    uint32_t draw_count;
    machine end;
} reference;

typedef struct {
    uint32_t ea, used;
    uint8_t bytes[RSX_JOB204_BLOCK_BYTES];
} test_block;

typedef struct {
    uint32_t block_count, delta;
    test_block blocks[RSX_JOB204_MAX_BLOCKS];
} test_list;

static void reference_write(machine* m, uint32_t method, uint32_t value)
{
    m->regs[method >> 2] = value;
    if (method >= 0x1F00 && method < 0x1F80) {
        const uint32_t word = (method - 0x1F00) >> 2;
        const uint32_t row = m->regs[0x1EFC >> 2] + word / 4;
        if (row < CONSTANT_ROWS) m->constants[row][word & 3] = value;
    }
}

static void reference_capture(reference_draw* d, const machine* m, uint32_t indices)
{
    memcpy(d->matrix, m->constants[256], sizeof d->matrix);
    d->format = m->regs[0x1740 >> 2];
    d->offset = m->regs[0x0A68 >> 2];
    d->factor = m->regs[0x0A78 >> 2];
    d->units = m->regs[0x0A7C >> 2];
    memcpy(d->stream, &m->regs[0x1680 >> 2], sizeof d->stream);
    d->index_address = m->regs[0x181C >> 2];
    d->index_format = m->regs[0x1820 >> 2];
    d->index_count = indices;
}

static void reference_run(const test_list* list, const machine* start, reference* out)
{
    static machine m;
    m = *start;
    out->draw_count = 0;
    uint32_t indices = 0;
    for (uint32_t k = 0; k < list->block_count; ++k) {
        for (uint32_t pos = 0; pos < list->blocks[k].used / 4; ++pos) {
            uint32_t header;
            memcpy(&header, list->blocks[k].bytes + 4 * pos, 4);
            header = __builtin_bswap32(header);
            if (header == 0x00020000u || (header >> 29) == 1) break;
            const uint32_t count = (header >> 18) & 0x7FF;
            const bool fixed = header >> 29 == 2;
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t value;
                memcpy(&value, list->blocks[k].bytes + 4 * ++pos, 4);
                value = __builtin_bswap32(value);
                const uint32_t method = (header & 0x1FFC) + (fixed ? 0 : 4 * i);
                const bool room = out->draw_count < MAX_OBJECTS;
                if (method == 0x1808 && value && room) {
                    out->draws[out->draw_count].before_begin = m;
                    indices = 0;
                }
                reference_write(&m, method, value);
                if (method == 0x1824) indices += (value >> 24) + 1;
                if (method == 0x1808 && !value && room) reference_capture(&out->draws[out->draw_count++], &m, indices);
            }
        }
    }
    out->end = m;
}

/* ---- the engine's dispatcher with a sink that counts events ---- */

static rsx_dispatch word_path, list_path;
static rsx_dispatch* burst_target;
static uint32_t begins, ends, index_calls, other_calls;

static void on_begin(void* u, const rsx_dispatch* r, u32 p) { (void)u; (void)r; (void)p; ++begins; }
static void on_end(void* u, const rsx_dispatch* r) { (void)u; (void)r; ++ends; }
static void on_index(void* u, const rsx_dispatch* r, u32 f, u32 c) { (void)u; (void)r; (void)f; (void)c; ++index_calls; }
static void on_arrays(void* u, const rsx_dispatch* r, u32 f, u32 c) { (void)u; (void)r; (void)f; (void)c; ++other_calls; }

static void dispatch_burst(uint32_t method, int increment, const uint32_t* be_words, uint32_t count)
{
    rsx_dispatch_burst(burst_target, method, increment, be_words, count);
}

static void start_dispatcher(rsx_dispatch* r, const machine* start)
{
    const rsx_dispatch_sink counting = {.begin = on_begin, .end = on_end, .draw_index_array = on_index, .draw_arrays = on_arrays};
    rsx_dispatch_init(r, &counting);
    memcpy(r->regs, start->regs, sizeof start->regs);
    memcpy(r->constants, start->constants, sizeof start->constants);
}

static void replay_spans(rsx_dispatch* r, const rsx_shadow_list* list, uint32_t first, uint32_t last)
{
    burst_target = r;
    for (uint32_t i = first; i <= last; ++i) {
        const rsx_shadow_span* s = &list->spans[i];
        dispatch_burst(s->method_and_increment & ~1u, s->method_and_increment & 1u, list->words + s->words, s->count);
    }
}

static void forget_events(void)
{
    begins = ends = index_calls = other_calls = 0;
}

static uint32_t fired_events(void)
{
    return begins + ends + index_calls + other_calls;
}

static bool is_event_register(uint32_t index)
{
    return index == 0x1808 >> 2 || index == 0x1824 >> 2;
}

static void check_registers(const uint32_t* got, const uint32_t* want, bool events_too, const char* where, uint32_t at)
{
    for (uint32_t i = 0; i < REGISTERS; ++i)
        if ((events_too || !is_event_register(i)) && got[i] != want[i]) {
            CHECK(false, "%s %u: register 0x%04X is 0x%08X, want 0x%08X", where, at, i * 4, got[i], want[i]);
            return;
        }
}

static void fill_start(machine* m, uint32_t seed)
{
    memset(m, 0, sizeof *m);
    if (!seed) return;
    for (uint32_t i = 0; i < REGISTERS; ++i) m->regs[i] = (seed = seed * 1664525u + 1013904223u);
    for (uint32_t i = 0; i < CONSTANT_ROWS * 4; ++i) (&m->constants[0][0])[i] = (seed = seed * 1664525u + 1013904223u);
}

/* ---- one list, through the real hand-over decode, against both interpreters ---- */

static rsx_shadow_object objects[MAX_OBJECTS];
static rsx_shadow_list decoded;
static uint32_t decoded_span_count;
static uint32_t polygon_offset_draws;

/* The words and spans are what the hand-over replays through its burst consumer, so the test does not depend on how it
 * stores a list. */
static uint32_t captured_words[MAX_WORDS];
static rsx_shadow_span captured_spans[MAX_SPANS];
static uint32_t captured_word_count;

static void capture_burst(uint32_t method, int increment, const uint32_t* be_words, uint32_t count)
{
    assert(captured_word_count + count <= MAX_WORDS && decoded_span_count < MAX_SPANS);
    memcpy(captured_words + captured_word_count, be_words, 4 * count);
    captured_spans[decoded_span_count++] =
        (rsx_shadow_span){(uint16_t)captured_word_count, (uint16_t)(method | (increment != 0)), (uint16_t)count};
    captured_word_count += count;
}

static const void* mirror_block(void* memory, uint32_t io, uint32_t ea, uint32_t bytes)
{
    (void)io;
    (void)bytes;
    const test_list* list = memory;
    for (uint32_t k = 0; k < list->block_count; ++k)
        if (list->blocks[k].ea == ea) return list->blocks[k].bytes;
    return NULL;
}

/* False: the hand-over itself did not take the list. */
static bool capture_list(const test_list* list)
{
    static uint32_t calls_needed = WARMUP_CALLS;
    rsx_job204_block blocks[RSX_JOB204_MAX_BLOCKS];
    for (uint32_t k = 0; k < list->block_count; ++k)
        blocks[k] = (rsx_job204_block){list->blocks[k].ea, list->blocks[k].used, list->blocks[k].bytes};
    captured_word_count = decoded_span_count = 0;
    if (!rsx_job204_register(blocks, list->block_count, list->delta)) return false;
    const uint32_t ea = blocks[0].ea, io = ea + list->delta;
    rsx_job204_bind_call(CALLER_EA, ea, io);
    static rsx_job204_replay replay;
    bool replayed = false;
    for (uint32_t i = 0; i < calls_needed && !replayed; ++i)
        replayed = rsx_job204_call(CALLER_EA, io, ea, 0, UINT32_MAX, mirror_block, (void*)list, capture_burst, NULL, &replay);
    calls_needed = 1;
    assert(replayed);
    return true;
}

static bool decode_list(const test_list* list, uint32_t capacity)
{
    const bool taken = capture_list(list);
    assert(taken);
    decoded.objects = objects;
    decoded.capacity = capacity;
    return rsx_shadow_list_decode(captured_words, captured_word_count, captured_spans, decoded_span_count, &decoded);
}

static void verify_resolved(uint32_t i, const reference_draw* r, const machine* start, uint32_t seed)
{
    rsx_shadow_draw d;
    rsx_shadow_list_resolve(&decoded, i, start->regs, &d);
    for (uint32_t w = 0; w < 16; ++w)
        CHECK(__builtin_bswap32(d.matrix_be[w]) == r->matrix[w], "draw %u matrix word %u", i, w);
    CHECK(d.vertex_format == r->format, "draw %u format 0x%X want 0x%X", i, d.vertex_format, r->format);
    CHECK(d.polygon_offset == r->offset, "draw %u offset flag %u want %u", i, d.polygon_offset, r->offset);
    CHECK(d.polygon_factor == r->factor && d.polygon_units == r->units, "draw %u offset factor or units", i);
    for (uint32_t k = 0; k < decoded.stream_count; ++k)
        CHECK(d.stream[k] == r->stream[(decoded.stream_method[k] - 0x1680) / 4], "draw %u stream %u", i, k);
    CHECK(d.index_address == r->index_address && d.index_format == r->index_format, "draw %u index buffer", i);
    CHECK(d.index_count == r->index_count, "draw %u index count %u want %u", i, d.index_count, r->index_count);
    if (seed == 0 && d.polygon_offset == 1) ++polygon_offset_draws;
}

/* The state before the BEGIN, then the fallback path for this one object. */
static void verify_fallback(uint32_t i, const reference_draw* r, const machine* start)
{
    start_dispatcher(&list_path, start);
    forget_events();
    burst_target = &list_path;
    rsx_shadow_list_registers(&decoded, i, dispatch_burst);
    CHECK(!fired_events(), "upto %u fired events %u/%u/%u", i, begins, ends, index_calls);
    check_registers(list_path.regs, r->before_begin.regs, false, "before object", i);
    CHECK(!memcmp(list_path.constants, r->before_begin.constants, sizeof r->before_begin.constants),
          "constants before object %u", i);
    replay_spans(&list_path, &decoded, decoded.objects[i].begin_span, decoded.objects[i].end_span);
    CHECK(begins == 1 && ends == 1, "fallback draw %u: %u begins %u ends", i, begins, ends);
    CHECK(!memcmp(list_path.constants[256], r->matrix, sizeof r->matrix), "fallback draw %u matrix", i);
    CHECK(list_path.regs[0x181C >> 2] == r->index_address, "fallback draw %u index address", i);
}

/* Word path: every span. List path: first draw unchanged, then the registers and the event state. */
static void verify_end_state(const machine* start, const reference* want, uint32_t seed)
{
    start_dispatcher(&word_path, start);
    replay_spans(&word_path, &decoded, 0, decoded_span_count - 1);
    start_dispatcher(&list_path, start);
    replay_spans(&list_path, &decoded, 0, decoded.objects[0].end_span);
    forget_events();
    burst_target = &list_path;
    rsx_shadow_list_registers(&decoded, decoded.object_count, dispatch_burst);
    CHECK(!fired_events(), "final registers fired events %u/%u/%u", begins, ends, index_calls);
    rsx_shadow_events events = {0};
    CHECK(rsx_shadow_list_events(&decoded, decoded.object_count, &events), "no events");
    list_path.regs[0x1808 >> 2] = events.begin_end_register;
    list_path.regs[0x1824 >> 2] = events.index_batch_register;
    list_path.current_primitive = events.current_primitive;
    list_path.in_begin_end = (int)events.in_begin_end;
    list_path.pair_packets = events.pair_packets;
    check_registers(list_path.regs, word_path.regs, true, "end of list, seed", seed);
    check_registers(list_path.regs, want->end.regs, true, "end of list against reference, seed", seed);
    CHECK(!memcmp(list_path.constants, word_path.constants, sizeof word_path.constants), "final constants");
    CHECK(list_path.in_begin_end == word_path.in_begin_end && list_path.current_primitive == word_path.current_primitive &&
              list_path.pair_packets == word_path.pair_packets && list_path.inline_len == word_path.inline_len &&
              list_path.imm_n == word_path.imm_n && list_path.imm_mask == word_path.imm_mask,
          "dispatcher fields differ (pair_packets %u want %u)", list_path.pair_packets, word_path.pair_packets);
}

static bool same_raster_state(const reference_draw* a, const reference_draw* b)
{
    return a->offset == b->offset && a->factor == b->factor && a->units == b->units && a->format == b->format;
}

/* With a random starting register file an inherited value differs from any set one, so the group ends are exact there. */
static void verify_groups(const reference* want, bool exact)
{
    uint32_t first = 0;
    while (first < decoded.object_count) {
        const uint32_t end = rsx_shadow_list_group_end(&decoded, first);
        CHECK(end > first && end <= decoded.object_count, "group from %u ends at %u", first, end);
        if (end <= first || end > decoded.object_count) return;
        for (uint32_t i = first + 1; i < end; ++i)
            CHECK(same_raster_state(&want->draws[first], &want->draws[i]), "group from %u holds other state at %u", first, i);
        if (exact && end < decoded.object_count)
            CHECK(!same_raster_state(&want->draws[first], &want->draws[end]), "group from %u ends early at %u", first, end);
        first = end;
    }
}

static void verify_from(const test_list* list, uint32_t seed)
{
    static machine start;
    static reference want;
    fill_start(&start, seed);
    reference_run(list, &start, &want);
    CHECK(decoded.object_count == want.draw_count, "objects %u, draws %u", decoded.object_count, want.draw_count);
    if (decoded.object_count != want.draw_count) return;
    for (uint32_t i = 0; i < want.draw_count; ++i) {
        verify_resolved(i, &want.draws[i], &start, seed);
        verify_fallback(i, &want.draws[i], &start);
    }
    verify_end_state(&start, &want, seed);
    verify_groups(&want, seed != 0);
}

static void verify(const test_list* list)
{
    verify_from(list, 0);
    verify_from(list, 0x9E3779B9u);
}

/* ---- synthetic lists ---- */

static test_list built;

static void begin_list(void)
{
    static uint32_t next_ea = 0x200000;
    memset(&built, 0, sizeof built);
    built.block_count = 1;
    built.delta = IO_BASE - next_ea;
    built.blocks[0].ea = next_ea;
    next_ea += 8 * RSX_JOB204_BLOCK_BYTES;
}

static void put(uint32_t value)
{
    test_block* b = &built.blocks[built.block_count - 1];
    const uint32_t be = __builtin_bswap32(value);
    memcpy(b->bytes + b->used, &be, 4);
    b->used += 4;
}

static void method1(uint32_t method, uint32_t value)
{
    put(1u << 18 | method);
    put(value);
}

static void method2(uint32_t method, uint32_t first, uint32_t second)
{
    put(2u << 18 | method);
    put(first);
    put(second);
}

static void matrix(uint32_t row, uint32_t tag)
{
    put(17u << 18 | 0x1EFC);
    put(row);
    for (uint32_t i = 0; i < 16; ++i) put(tag + i);
}

static void offset_on(void)
{
    method1(0x0A68, 1);
    method2(0x0A78, 0x3F800000, 0x44FA0000);
}

static void draw_primitive(uint32_t primitive, uint32_t address, uint32_t indices)
{
    method2(0x181C, address, 0x10);
    method1(0x1808, primitive);
    const uint32_t words = (indices + 255) >> 8;
    put(0x40000000u | words << 18 | 0x1824);
    for (uint32_t i = 0; i < indices / 256; ++i) put(0xFF000000u + 256 * i);
    if (indices & 255) put((((indices & 255) - 1) << 24) | (indices & ~255u));
    method1(0x1808, 0);
}

static void draw(uint32_t address, uint32_t indices)
{
    draw_primitive(RSX_SHADOW_PRIMITIVE_TRIANGLES, address, indices);
}

static void finish_list(void)
{
    put(0x00020000u);
}

/* Inherited format and offset, offset switched on and off, an empty item, a stream change, several index batches, a second block
 * and the trailing words. The recordings contain no empty item and may contain no list with inherited state. */
static void build_rich_list(void)
{
    begin_list();
    matrix(256, 0x1000);
    method1(0x1680, 0x111000);
    draw(0x5000, 6);
    matrix(256, 0x2000);
    offset_on();
    draw(0x5100, 771);
    method1(0x0A68, 0);
    method1(0x1740, 0x0631);
    method1(0x1680, 0x222000);
    method1(0x168C, 0x333000);
    draw(0x5200, 256);
    matrix(256, 0x3000);
    method1(0x1680, 0x444000);
    method1(0x1740, 0x0633);
    put(0);
    put(0);
    const uint32_t next = built.blocks[0].ea + 3 * RSX_JOB204_BLOCK_BYTES;
    put(0x20000000u | (next + built.delta));
    built.blocks[built.block_count++].ea = next;
    offset_on();
    draw(0x5300, 3);
    method1(0x0A68, 0);
    method1(0x1740, 0x0C32);
    finish_list();
}

static void expect_verdict(rsx_shadow_verdict want, uint32_t capacity, const char* name)
{
    finish_list();
    const bool ok = decode_list(&built, capacity);
    CHECK(decoded.verdict == want && ok == (want == RSX_SHADOW_ACCEPTED), "%s: verdict %d want %d", name, decoded.verdict, want);
    CHECK(ok || !decoded.object_count, "%s: declined list keeps objects", name);
}

static void expect_method_declined(uint32_t method, const char* name)
{
    begin_list();
    matrix(256, 1);
    method1(method, 1);
    draw(0x10, 3);
    expect_verdict(RSX_SHADOW_UNKNOWN_METHOD, MAX_OBJECTS, name);
}

static void declined_lists(void)
{
    expect_method_declined(0x1D94, "clear");
    expect_method_declined(0x183C, "cull enable");
    expect_method_declined(0x1744, "other attribute format");
    expect_method_declined(0x1814, "array batch");

    begin_list(); matrix(200, 1); draw(0x10, 3);
    expect_verdict(RSX_SHADOW_OTHER_MATRIX_LOAD, MAX_OBJECTS, "row 200");
    begin_list(); draw(0x10, 3);
    expect_verdict(RSX_SHADOW_NO_MATRIX, MAX_OBJECTS, "no matrix");
    begin_list(); matrix(256, 1); method1(0x1808, 5); put(0x40040000u | 0x1824); put(0x02000000u); method1(0x1808, 0);
    expect_verdict(RSX_SHADOW_NO_INDEX_BUFFER, MAX_OBJECTS, "no index buffer");
    begin_list(); matrix(256, 1); draw_primitive(4, 0x10, 3);
    expect_verdict(RSX_SHADOW_BAD_BEGIN_END, MAX_OBJECTS, "lines");
    begin_list(); matrix(256, 1); method1(0x1808, 5); method1(0x1808, 5);
    expect_verdict(RSX_SHADOW_BAD_BEGIN_END, MAX_OBJECTS, "nested begin");
    begin_list(); matrix(256, 1); method1(0x1808, 0);
    expect_verdict(RSX_SHADOW_BAD_BEGIN_END, MAX_OBJECTS, "end without begin");
    begin_list(); matrix(256, 1); draw(0x10, 3); method1(0x1808, 5);
    expect_verdict(RSX_SHADOW_BAD_BEGIN_END, MAX_OBJECTS, "unterminated");
    begin_list(); matrix(256, 1); method1(0x1808, 5); method1(0x0A68, 1);
    expect_verdict(RSX_SHADOW_BAD_BEGIN_END, MAX_OBJECTS, "state inside a draw");
    begin_list(); matrix(256, 1); method2(0x181C, 0x10, 0x10); method1(0x1808, 5);
    put(0x40080000u | 0x1824); put(0x02000000u); put(0x02000004u); method1(0x1808, 0);
    expect_verdict(RSX_SHADOW_BAD_INDEX_BATCH, MAX_OBJECTS, "gap between batches");
    begin_list(); matrix(256, 1); method2(0x181C, 0x10, 0x10); method1(0x1808, 5);
    put(0x40040000u | 0x1824); put(0x02000003u); method1(0x1808, 0);
    expect_verdict(RSX_SHADOW_BAD_INDEX_BATCH, MAX_OBJECTS, "range not from 0");
    begin_list(); matrix(256, 1);
    for (uint32_t a = 0; a < 5; ++a) method1(0x1680 + 4 * a, a);
    draw(0x10, 3);
    expect_verdict(RSX_SHADOW_TOO_MANY_STREAMS, MAX_OBJECTS, "five streams");
    begin_list(); matrix(256, 1);
    for (uint32_t a = 0; a < 4; ++a) method1(0x1680 + 4 * a, a);
    draw(0x10, 3);
    expect_verdict(RSX_SHADOW_ACCEPTED, MAX_OBJECTS, "four streams");
    begin_list(); matrix(256, 1); draw(0x10, 3); draw(0x20, 3);
    expect_verdict(RSX_SHADOW_TOO_MANY_OBJECTS, 1, "capacity");
    begin_list(); matrix(256, 1); draw(0x10, 3); draw(0x20, 3);
    expect_verdict(RSX_SHADOW_ACCEPTED, 2, "exact capacity");
    begin_list(); matrix(256, 1);
    expect_verdict(RSX_SHADOW_NO_DRAW, MAX_OBJECTS, "no draw");
}

static void synthetic_tests(void)
{
    build_rich_list();
    const bool rich = decode_list(&built, MAX_OBJECTS);
    CHECK(rich && decoded.object_count == 4, "rich list: verdict %d, %u objects", decoded.verdict, decoded.object_count);
    if (rich) verify(&built);
    rsx_shadow_events events;
    CHECK(!rsx_shadow_list_events(&decoded, 0, &events), "events before the first draw");

    declined_lists();

    const rsx_shadow_span outside = {.words = 10, .method_and_increment = 0x1741, .count = 2};
    const uint32_t words[11] = {0};
    CHECK(!rsx_shadow_list_decode(words, 11, &outside, 1, &decoded) && decoded.verdict == RSX_SHADOW_BAD_SPAN,
          "span past the words");
}

/* ---- truncated and corrupt input ---- */

typedef struct {
    uint32_t draws, indices;
    bool bad;
} replay_check;

static replay_check checking;

static void check_begin(void* u, const rsx_dispatch* r, u32 p) { (void)u; (void)r; (void)p; checking.indices = 0; }
static void check_index(void* u, const rsx_dispatch* r, u32 first, u32 count)
{
    (void)u;
    (void)r;
    checking.bad |= first != checking.indices;
    checking.indices += count;
}
static void check_end(void* u, const rsx_dispatch* r)
{
    (void)u;
    static machine start;
    const uint32_t i = checking.draws++;
    if (i >= decoded.object_count) return;
    rsx_shadow_draw d;
    rsx_shadow_list_resolve(&decoded, i, start.regs, &d);
    checking.bad |= d.index_count != checking.indices || d.vertex_format != r->regs[0x1740 >> 2] ||
                    d.polygon_offset != r->regs[0x0A68 >> 2] || d.polygon_factor != r->regs[0x0A78 >> 2] ||
                    d.polygon_units != r->regs[0x0A7C >> 2] || d.index_address != r->regs[0x181C >> 2] ||
                    d.index_format != r->regs[0x1820 >> 2];
    for (uint32_t w = 0; w < 16; ++w)
        checking.bad |= __builtin_bswap32(d.matrix_be[w]) != r->constants[256 + w / 4][w & 3];
    for (uint32_t k = 0; k < decoded.stream_count; ++k)
        checking.bad |= d.stream[k] != r->regs[decoded.stream_method[k] >> 2];
}

/* Decodes exactly sized copies, so the sanitizer sees any read past either end. An accepted list must agree with the engine's
 * dispatcher run over the same spans, both started from a zero register file. */
static bool decode_damaged(const uint32_t* words, uint32_t word_count, const rsx_shadow_span* spans, uint32_t span_count,
                           uint32_t round)
{
    uint32_t* w = malloc(4 * word_count + !word_count);
    rsx_shadow_span* s = malloc(span_count * sizeof *s + !span_count);
    memcpy(w, words, 4 * word_count);
    memcpy(s, spans, span_count * sizeof *s);
    decoded.objects = objects;
    decoded.capacity = MAX_OBJECTS;
    const bool ok = rsx_shadow_list_decode(w, word_count, s, span_count, &decoded);
    CHECK(ok == (decoded.verdict == RSX_SHADOW_ACCEPTED) && (ok || !decoded.object_count), "damaged %u: verdict", round);
    if (ok) {
        const rsx_dispatch_sink sink = {.begin = check_begin, .end = check_end, .draw_index_array = check_index};
        rsx_dispatch_init(&word_path, &sink);
        memset(word_path.regs, 0, sizeof word_path.regs);
        checking = (replay_check){0};
        replay_spans(&word_path, &decoded, 0, span_count - 1);
        CHECK(checking.draws == decoded.object_count && !checking.bad, "damaged %u: accepted list differs (%u draws, %u objects)",
              round, checking.draws, decoded.object_count);
        static machine zero;
        start_dispatcher(&list_path, &zero);
        forget_events();
        burst_target = &list_path;
        rsx_shadow_list_registers(&decoded, decoded.object_count, dispatch_burst);
        CHECK(!fired_events(), "damaged %u: registers fired events", round);
        check_registers(list_path.regs, word_path.regs, false, "damaged", round);
        rsx_shadow_events events = {0};
        CHECK(rsx_shadow_list_events(&decoded, decoded.object_count, &events) &&
                  events.index_batch_register == word_path.regs[0x1824 >> 2] && events.pair_packets == word_path.pair_packets,
              "damaged %u: event state", round);
    }
    free(w);
    free(s);
    return ok;
}

static uint32_t random_state = 0x2545F491u;

static uint32_t random_below(uint32_t limit)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state % limit;
}

static void damaged_spans(void)
{
    static uint32_t words[MAX_WORDS], damaged_words[MAX_WORDS];
    static rsx_shadow_span spans[MAX_SPANS], damaged[MAX_SPANS];
    build_rich_list();
    const bool taken = capture_list(&built);
    assert(taken);
    const uint32_t word_count = captured_word_count, span_count = decoded_span_count;
    memcpy(words, captured_words, 4 * word_count);
    memcpy(spans, captured_spans, span_count * sizeof *spans);

    for (uint32_t n = 0; n < word_count; ++n)
        CHECK(!decode_damaged(words, n, spans, span_count, n), "%u of %u words accepted", n, word_count);
    uint32_t accepted_prefixes = 0;
    for (uint32_t n = 0; n <= span_count; ++n) accepted_prefixes += decode_damaged(words, word_count, spans, n, n);
    CHECK(accepted_prefixes > 1 && accepted_prefixes < span_count, "%u span prefixes accepted", accepted_prefixes);

    uint32_t accepted = 0;
    for (uint32_t round = 0; round < CORRUPT_SPAN_ROUNDS; ++round) {
        memcpy(damaged_words, words, 4 * word_count);
        memcpy(damaged, spans, span_count * sizeof *spans);
        for (uint32_t change = random_below(3) + 1; change; --change) {
            const uint32_t i = random_below(span_count);
            switch (random_below(6)) {
            case 0: damaged_words[random_below(word_count)] ^= 1u << random_below(32); break;
            case 1: damaged[i].count = (uint16_t)random_below(24); break;
            case 2: damaged[i].words = (uint16_t)random_below(word_count + 8); break;
            case 3: damaged[i].method_and_increment ^= (uint16_t)(1u << random_below(13)); break;
            case 4: damaged[i] = spans[random_below(span_count)]; break;
            default: damaged_words[random_below(word_count)] = damaged_words[random_below(word_count)]; break;
            }
        }
        accepted += decode_damaged(damaged_words, word_count, damaged, span_count, round);
    }
    printf("damaged spans: %u rounds, %u still structured, %u span prefixes structured\n", CORRUPT_SPAN_ROUNDS, accepted,
           accepted_prefixes);
}

/* Damaged and shortened guest words, through the real hand-over and against the plain word interpreter. */
static void damaged_bytes(void)
{
    static test_list original, damaged;
    build_rich_list();
    original = built;
    uint32_t taken = 0, accepted = 0;
    for (uint32_t round = 0; round < CORRUPT_BYTE_ROUNDS; ++round) {
        damaged = original;
        test_block* b = &damaged.blocks[random_below(damaged.block_count)];
        if (random_below(4) == 0) {
            b->used = 4 * random_below(b->used / 4 + 1);
        } else {
            const uint32_t at = random_below(b->used);
            b->bytes[at] ^= (uint8_t)(1u << random_below(8));
        }
        if (!capture_list(&damaged)) continue;
        ++taken;
        decoded.objects = objects;
        decoded.capacity = MAX_OBJECTS;
        if (!rsx_shadow_list_decode(captured_words, captured_word_count, captured_spans, decoded_span_count, &decoded)) continue;
        ++accepted;
        verify(&damaged);
    }
    CHECK(taken && accepted, "no damaged list got through");
    printf("damaged bytes: %u rounds, %u taken by the hand-over, %u structured\n", CORRUPT_BYTE_ROUNDS, taken, accepted);
}

/* ---- recorded lists ---- */

static bool read_u32(FILE* f, uint32_t* out)
{
    return fread(out, 4, 1, f) == 1;
}

static void read_list(FILE* f, uint32_t block_count, test_list* list)
{
    memset(list, 0, sizeof *list);
    list->block_count = block_count;
    bool ok = read_u32(f, &list->delta);
    assert(ok && list->block_count <= RSX_JOB204_MAX_BLOCKS);
    for (uint32_t k = 0; k < list->block_count; ++k) {
        test_block* b = &list->blocks[k];
        ok = read_u32(f, &b->ea) && read_u32(f, &b->used) && b->used <= sizeof b->bytes && fread(b->bytes, 1, b->used, f) == b->used;
        assert(ok);
    }
}

typedef struct {
    uint32_t lists, other_lists, accepted_lists;
    uint32_t draws, pattern_draws, accepted_draws, offset_draws;
    uint32_t inherited_format_draws, inherited_offset_draws;
    uint32_t verdicts[RSX_SHADOW_VERDICTS];
    uint32_t other_methods[REGISTERS];
} totals;

static bool is_pattern_method(uint32_t method)
{
    return method == 0x0A68 || method == 0x0A78 || (method >= 0x1680 && method <= 0x16BC) || method == 0x1740 ||
           method == 0x1808 || method == 0x181C || method == 0x1824 || method == 0x1EFC;
}

/* A list with any method outside the shadow pattern (material state) is expected to stay on the word path. */
static bool holds_other_methods(totals* t)
{
    static bool seen[REGISTERS];
    bool found = false;
    memset(seen, 0, sizeof seen);
    for (uint32_t i = 0; i < decoded_span_count; ++i) {
        const uint32_t method = decoded.spans[i].method_and_increment & ~1u;
        if (!is_pattern_method(method) && !seen[method >> 2]) {
            seen[method >> 2] = found = true;
            ++t->other_methods[method >> 2];
        }
    }
    return found;
}

static void count_recorded_list(totals* t, const test_list* list)
{
    static machine zero;
    static reference want;
    reference_run(list, &zero, &want);
    ++t->lists;
    t->draws += want.draw_count;
    for (uint32_t i = 0; i < want.draw_count; ++i) t->offset_draws += want.draws[i].offset == 1;
    const bool ok = decode_list(list, MAX_OBJECTS);
    ++t->verdicts[decoded.verdict];
    if (holds_other_methods(t)) {
        ++t->other_lists;
        CHECK(!ok, "list %u with other methods was accepted", t->lists);
        return;
    }
    t->pattern_draws += want.draw_count;
    CHECK(ok, "pattern list %u declined: verdict %d", t->lists, decoded.verdict);
    if (!ok) return;
    ++t->accepted_lists;
    t->accepted_draws += decoded.object_count;
    for (uint32_t i = 0; i < decoded.object_count; ++i) {
        t->inherited_format_draws += objects[i].vertex_format == RSX_SHADOW_INHERITED;
        t->inherited_offset_draws += objects[i].polygon_offset == RSX_SHADOW_INHERITED;
    }
    verify(list);
}

static void recorded_tests(const char* path)
{
    static test_list list;
    static totals t;
    FILE* f = fopen(path, "rb");
    assert(f);
    polygon_offset_draws = 0;
    uint32_t block_count;
    while (read_u32(f, &block_count)) {
        read_list(f, block_count, &list);
        count_recorded_list(&t, &list);
    }
    fclose(f);
    printf("recorded shadow lists %u, draws %u, polygon offset draws %u\n", t.lists, t.draws, t.offset_draws);
    printf("lists with other methods %u, draws in them %u\n", t.other_lists, t.draws - t.pattern_draws);
    printf("accepted lists %u, draws %u of %u in pattern lists, polygon offset draws %u\n", t.accepted_lists, t.accepted_draws,
           t.pattern_draws, polygon_offset_draws);
    printf("accepted draws with inherited format %u, inherited offset flag %u\n", t.inherited_format_draws,
           t.inherited_offset_draws);
    printf("other methods (method:lists):");
    for (uint32_t i = 0; i < REGISTERS; ++i)
        if (t.other_methods[i]) printf(" %04X:%u", i * 4, t.other_methods[i]);
    printf("\nverdicts:");
    for (uint32_t v = 0; v < RSX_SHADOW_VERDICTS; ++v) printf(" %u=%u", v, t.verdicts[v]);
    printf("\n");
    CHECK(t.accepted_draws * 10 >= t.pattern_draws * 9 && t.accepted_draws, "fewer than 90%% of the draws decode");
}

int main(int argc, char** argv)
{
    setenv("PS3_RSX_JOB204_HANDOFF", "1", 1);
    synthetic_tests();
    damaged_spans();
    damaged_bytes();
    if (argc > 1) recorded_tests(argv[1]);
    else printf("no recorded lists given: synthetic lists only\n");
    printf("%s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
    return failures != 0;
}
