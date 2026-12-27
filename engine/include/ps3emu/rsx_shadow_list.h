#ifndef PS3EMU_RSX_SHADOW_LIST_H
#define PS3EMU_RSX_SHADOW_LIST_H

#include <stdbool.h>
#include <stdint.h>

#include "ps3emu/rsx_job204_handoff.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    RSX_SHADOW_MAX_STREAMS = 4,
    RSX_SHADOW_MATRIX_WORDS = 16,
    RSX_SHADOW_MATRIX_ROW = 256,
    RSX_SHADOW_PRIMITIVE_TRIANGLES = 5,
    /* A field with this word offset was not set by the list: its value is the one in the register file at the CALL. */
    RSX_SHADOW_INHERITED = 0xFFFF,
};

/* One method header of a list, in the layout the job 204 hand-over records. Bit 0 of method_and_increment marks an incrementing header. */
typedef struct {
    uint16_t words, method_and_increment, count;
} rsx_shadow_span;

typedef enum {
    RSX_SHADOW_ACCEPTED,
    RSX_SHADOW_BAD_SPAN,
    RSX_SHADOW_UNKNOWN_METHOD,
    RSX_SHADOW_OTHER_MATRIX_LOAD,
    RSX_SHADOW_NO_MATRIX,
    RSX_SHADOW_NO_INDEX_BUFFER,
    RSX_SHADOW_BAD_BEGIN_END,
    RSX_SHADOW_BAD_INDEX_BATCH,
    RSX_SHADOW_TOO_MANY_STREAMS,
    RSX_SHADOW_TOO_MANY_OBJECTS,
    RSX_SHADOW_NO_DRAW,
    RSX_SHADOW_VERDICTS,
} rsx_shadow_verdict;

/* begin_span and end_span are span numbers. The other 16-bit fields except index_batches are offsets into the list's words,
 * or RSX_SHADOW_INHERITED. */
typedef struct {
    uint32_t index_count;
    uint16_t begin_span, end_span;
    uint16_t index_batches;
    uint16_t matrix;
    uint16_t vertex_format;
    uint16_t polygon_offset;
    uint16_t polygon_depth;
    uint16_t index_buffer;
    uint16_t stream[RSX_SHADOW_MAX_STREAMS];
} rsx_shadow_object;

typedef struct {
    /* Set by the caller before decoding. */
    rsx_shadow_object* objects;
    uint32_t capacity;
    /* Set by the decoder. The words and spans must outlive the list. */
    const uint32_t* words;
    const rsx_shadow_span* spans;
    uint32_t object_count;
    uint32_t stream_count;
    uint16_t stream_method[RSX_SHADOW_MAX_STREAMS];
    rsx_shadow_object final_state;
    rsx_shadow_verdict verdict;
} rsx_shadow_list;

/* The absolute values one object draws with. matrix_be points at 16 big-endian words (constant rows 256 to 259). */
typedef struct {
    const uint32_t* matrix_be;
    uint32_t vertex_format;
    uint32_t polygon_offset, polygon_factor, polygon_units;
    uint32_t stream[RSX_SHADOW_MAX_STREAMS];
    uint32_t index_address, index_format, index_count;
} rsx_shadow_draw;

/* What skipped begin, end and index-batch methods would have left behind. Those methods are events, so the caller stores these
 * directly instead of sending the methods through the burst consumer. */
typedef struct {
    uint32_t begin_end_register;
    uint32_t index_batch_register;
    uint32_t current_primitive;
    uint32_t in_begin_end;
    uint32_t pair_packets;
} rsx_shadow_events;

/* False: the list is not structured (out->verdict says why) and stays on the word path. */
bool rsx_shadow_list_decode(const uint32_t* be_words, uint32_t word_count, const rsx_shadow_span* spans, uint32_t span_count,
                            rsx_shadow_list* out);

/* `inherited` is the register file at the CALL, indexed by method >> 2. object < object_count. */
void rsx_shadow_list_resolve(const rsx_shadow_list* list, uint32_t object, const uint32_t* inherited, rsx_shadow_draw* out);

/* The objects from `first` up to but not including the returned index share the polygon offset flag, factor, units and
 * position format, so they can be drawn without a state change. A value the list did not set never joins one it did set.
 * Vertex and index buffers are not looked at: the drawing code splits further when those change. first < object_count. */
uint32_t rsx_shadow_list_group_end(const rsx_shadow_list* list, uint32_t first);

/* Sends the last value of every register the words set before the BEGIN of object `upto`. upto == object_count sends the whole
 * list, including the words after the last draw. Begin, end and index batches are never sent. */
void rsx_shadow_list_registers(const rsx_shadow_list* list, uint32_t upto, rsx_job204_burst burst);

/* The event state after the draws before object `upto`. False when upto is 0: no draw has happened. */
bool rsx_shadow_list_events(const rsx_shadow_list* list, uint32_t upto, rsx_shadow_events* out);

#ifdef __cplusplus
}
#endif

#endif
