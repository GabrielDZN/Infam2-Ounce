#include "ps3emu/rsx_shadow_list.h"

enum {
    METHOD_POLYGON_OFFSET_FILL = 0x0A68,
    METHOD_POLYGON_OFFSET_FACTOR = 0x0A78,
    METHOD_STREAM_OFFSET_FIRST = 0x1680,
    METHOD_STREAM_OFFSET_LAST = 0x16BC,
    METHOD_POSITION_FORMAT = 0x1740,
    METHOD_BEGIN_END = 0x1808,
    METHOD_INDEX_ADDRESS = 0x181C,
    METHOD_INDEX_BATCH = 0x1824,
    METHOD_CONSTANT_ID = 0x1EFC,
    MATRIX_LOAD_WORDS = 1 + RSX_SHADOW_MATRIX_WORDS,
    INDEX_BATCH_FIRST_MASK = 0xFFFFFF,
    INDEX_BATCH_COUNT_SHIFT = 24,
};

typedef struct {
    rsx_shadow_object state;
    uint32_t next_index;
    bool drawing;
} decoder;

static uint32_t word_at(const uint32_t* be_words, uint32_t offset)
{
    return __builtin_bswap32(be_words[offset]);
}

static rsx_shadow_object nothing_set(void)
{
    rsx_shadow_object object = {
        .matrix = RSX_SHADOW_INHERITED,
        .vertex_format = RSX_SHADOW_INHERITED,
        .polygon_offset = RSX_SHADOW_INHERITED,
        .polygon_depth = RSX_SHADOW_INHERITED,
        .index_buffer = RSX_SHADOW_INHERITED,
    };
    for (uint32_t k = 0; k < RSX_SHADOW_MAX_STREAMS; ++k) object.stream[k] = RSX_SHADOW_INHERITED;
    return object;
}

static rsx_shadow_verdict begin_or_end(decoder* d, rsx_shadow_list* list, uint32_t primitive, uint32_t span)
{
    if (primitive) {
        if (d->drawing || primitive != RSX_SHADOW_PRIMITIVE_TRIANGLES) return RSX_SHADOW_BAD_BEGIN_END;
        d->drawing = true;
        d->next_index = 0;
        d->state.index_batches = 0;
        d->state.begin_span = (uint16_t)span;
        return RSX_SHADOW_ACCEPTED;
    }
    if (!d->drawing || !d->state.index_batches) return RSX_SHADOW_BAD_BEGIN_END;
    if (d->state.matrix == RSX_SHADOW_INHERITED) return RSX_SHADOW_NO_MATRIX;
    if (d->state.index_buffer == RSX_SHADOW_INHERITED) return RSX_SHADOW_NO_INDEX_BUFFER;
    if (list->object_count == list->capacity) return RSX_SHADOW_TOO_MANY_OBJECTS;
    d->drawing = false;
    d->state.end_span = (uint16_t)span;
    d->state.index_count = d->next_index;
    list->objects[list->object_count++] = d->state;
    return RSX_SHADOW_ACCEPTED;
}

static rsx_shadow_verdict index_batches(decoder* d, const uint32_t* be_words, const rsx_shadow_span* span)
{
    for (uint32_t i = 0; i < span->count; ++i) {
        const uint32_t batch = word_at(be_words, span->words + i);
        if ((batch & INDEX_BATCH_FIRST_MASK) != d->next_index) return RSX_SHADOW_BAD_INDEX_BATCH;
        d->next_index += (batch >> INDEX_BATCH_COUNT_SHIFT) + 1u;
        d->state.index_batches++;
    }
    return RSX_SHADOW_ACCEPTED;
}

static rsx_shadow_verdict set_stream(decoder* d, rsx_shadow_list* list, uint32_t method, uint16_t word)
{
    uint32_t k = 0;
    while (k < list->stream_count && list->stream_method[k] != method) ++k;
    if (k == list->stream_count) {
        if (k == RSX_SHADOW_MAX_STREAMS) return RSX_SHADOW_TOO_MANY_STREAMS;
        list->stream_method[list->stream_count++] = (uint16_t)method;
    }
    d->state.stream[k] = word;
    return RSX_SHADOW_ACCEPTED;
}

static rsx_shadow_verdict set_register(decoder* d, rsx_shadow_list* list, uint32_t method, const rsx_shadow_span* span)
{
    if (method == METHOD_CONSTANT_ID) {
        if (span->count != MATRIX_LOAD_WORDS || word_at(list->words, span->words) != RSX_SHADOW_MATRIX_ROW)
            return RSX_SHADOW_OTHER_MATRIX_LOAD;
        d->state.matrix = (uint16_t)(span->words + 1u);
        return RSX_SHADOW_ACCEPTED;
    }
    if (method == METHOD_POSITION_FORMAT && span->count == 1) {
        d->state.vertex_format = span->words;
    } else if (method == METHOD_POLYGON_OFFSET_FILL && span->count == 1) {
        d->state.polygon_offset = span->words;
    } else if (method == METHOD_POLYGON_OFFSET_FACTOR && span->count == 2) {
        d->state.polygon_depth = span->words;
    } else if (method == METHOD_INDEX_ADDRESS && span->count == 2) {
        d->state.index_buffer = span->words;
    } else if (method >= METHOD_STREAM_OFFSET_FIRST && method <= METHOD_STREAM_OFFSET_LAST && span->count == 1) {
        return set_stream(d, list, method, span->words);
    } else {
        return RSX_SHADOW_UNKNOWN_METHOD;
    }
    return RSX_SHADOW_ACCEPTED;
}

static rsx_shadow_verdict decode_span(decoder* d, rsx_shadow_list* list, uint32_t word_count, uint32_t span_index)
{
    const rsx_shadow_span* span = &list->spans[span_index];
    if (!span->count || (span->method_and_increment & 2u) || (uint32_t)span->words + span->count > word_count)
        return RSX_SHADOW_BAD_SPAN;
    const uint32_t method = span->method_and_increment & ~1u;
    const bool incrementing = span->method_and_increment & 1u;
    if (method == METHOD_INDEX_BATCH) {
        if (incrementing || !d->drawing) return RSX_SHADOW_BAD_INDEX_BATCH;
        return index_batches(d, list->words, span);
    }
    if (!incrementing) return RSX_SHADOW_UNKNOWN_METHOD;
    if (method == METHOD_BEGIN_END) {
        if (span->count != 1) return RSX_SHADOW_BAD_BEGIN_END;
        return begin_or_end(d, list, word_at(list->words, span->words), span_index);
    }
    if (d->drawing) return RSX_SHADOW_BAD_BEGIN_END;
    return set_register(d, list, method, span);
}

bool rsx_shadow_list_decode(const uint32_t* be_words, uint32_t word_count, const rsx_shadow_span* spans, uint32_t span_count,
                            rsx_shadow_list* out)
{
    out->words = be_words;
    out->spans = spans;
    out->object_count = 0;
    out->stream_count = 0;
    decoder d = {.state = nothing_set()};
    rsx_shadow_verdict verdict = RSX_SHADOW_ACCEPTED;
    if (word_count > RSX_SHADOW_INHERITED || span_count > RSX_SHADOW_INHERITED) verdict = RSX_SHADOW_BAD_SPAN;
    for (uint32_t i = 0; i < span_count && verdict == RSX_SHADOW_ACCEPTED; ++i)
        verdict = decode_span(&d, out, word_count, i);
    if (verdict == RSX_SHADOW_ACCEPTED && d.drawing) verdict = RSX_SHADOW_BAD_BEGIN_END;
    if (verdict == RSX_SHADOW_ACCEPTED && !out->object_count) verdict = RSX_SHADOW_NO_DRAW;
    out->final_state = d.state;
    out->verdict = verdict;
    if (verdict != RSX_SHADOW_ACCEPTED) out->object_count = 0;
    return verdict == RSX_SHADOW_ACCEPTED;
}

static uint32_t set_or_inherited(const rsx_shadow_list* list, uint16_t word, uint32_t word_in_method, const uint32_t* inherited,
                                 uint32_t method)
{
    return word == RSX_SHADOW_INHERITED ? inherited[(method >> 2) + word_in_method] : word_at(list->words, word + word_in_method);
}

void rsx_shadow_list_resolve(const rsx_shadow_list* list, uint32_t object, const uint32_t* inherited, rsx_shadow_draw* out)
{
    const rsx_shadow_object* from = &list->objects[object];
    out->matrix_be = list->words + from->matrix;
    out->vertex_format = set_or_inherited(list, from->vertex_format, 0, inherited, METHOD_POSITION_FORMAT);
    out->polygon_offset = set_or_inherited(list, from->polygon_offset, 0, inherited, METHOD_POLYGON_OFFSET_FILL);
    out->polygon_factor = set_or_inherited(list, from->polygon_depth, 0, inherited, METHOD_POLYGON_OFFSET_FACTOR);
    out->polygon_units = set_or_inherited(list, from->polygon_depth, 1, inherited, METHOD_POLYGON_OFFSET_FACTOR);
    for (uint32_t k = 0; k < RSX_SHADOW_MAX_STREAMS; ++k)
        out->stream[k] = k < list->stream_count
                             ? set_or_inherited(list, from->stream[k], 0, inherited, list->stream_method[k])
                             : 0;
    out->index_address = set_or_inherited(list, from->index_buffer, 0, inherited, METHOD_INDEX_ADDRESS);
    out->index_format = set_or_inherited(list, from->index_buffer, 1, inherited, METHOD_INDEX_ADDRESS);
    out->index_count = from->index_count;
}

static bool same_value(const rsx_shadow_list* list, uint16_t a, uint16_t b, uint32_t words)
{
    if (a == b) return true;
    if (a == RSX_SHADOW_INHERITED || b == RSX_SHADOW_INHERITED) return false;
    for (uint32_t i = 0; i < words; ++i)
        if (list->words[a + i] != list->words[b + i]) return false;
    return true;
}

uint32_t rsx_shadow_list_group_end(const rsx_shadow_list* list, uint32_t first)
{
    const rsx_shadow_object* head = &list->objects[first];
    uint32_t end = first + 1u;
    while (end < list->object_count && same_value(list, head->polygon_offset, list->objects[end].polygon_offset, 1) &&
           same_value(list, head->polygon_depth, list->objects[end].polygon_depth, 2) &&
           same_value(list, head->vertex_format, list->objects[end].vertex_format, 1))
        ++end;
    return end;
}

static void send_method(const rsx_shadow_list* list, uint16_t word, uint32_t method, uint32_t count, rsx_job204_burst burst)
{
    if (word != RSX_SHADOW_INHERITED) burst(method, 1, list->words + word, count);
}

void rsx_shadow_list_registers(const rsx_shadow_list* list, uint32_t upto, rsx_job204_burst burst)
{
    const rsx_shadow_object* state = upto < list->object_count ? &list->objects[upto] : &list->final_state;
    if (state->matrix != RSX_SHADOW_INHERITED)
        burst(METHOD_CONSTANT_ID, 1, list->words + state->matrix - 1, MATRIX_LOAD_WORDS);
    send_method(list, state->polygon_offset, METHOD_POLYGON_OFFSET_FILL, 1, burst);
    send_method(list, state->polygon_depth, METHOD_POLYGON_OFFSET_FACTOR, 2, burst);
    send_method(list, state->vertex_format, METHOD_POSITION_FORMAT, 1, burst);
    for (uint32_t k = 0; k < list->stream_count; ++k) send_method(list, state->stream[k], list->stream_method[k], 1, burst);
    send_method(list, state->index_buffer, METHOD_INDEX_ADDRESS, 2, burst);
}

bool rsx_shadow_list_events(const rsx_shadow_list* list, uint32_t upto, rsx_shadow_events* out)
{
    if (!upto || upto > list->object_count) return false;
    const rsx_shadow_object* last = &list->objects[upto - 1];
    const rsx_shadow_span* batch = &list->spans[last->end_span - 1];
    *out = (rsx_shadow_events){
        .begin_end_register = 0,
        .index_batch_register = word_at(list->words, batch->words + batch->count - 1u),
        .current_primitive = RSX_SHADOW_PRIMITIVE_TRIANGLES,
        .in_begin_end = 0,
        .pair_packets = last->index_batches,
    };
    return true;
}
