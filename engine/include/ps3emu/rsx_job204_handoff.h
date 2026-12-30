#ifndef PS3EMU_RSX_JOB204_HANDOFF_H
#define PS3EMU_RSX_JOB204_HANDOFF_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    RSX_JOB204_BLOCK_BYTES = 4096,
    RSX_JOB204_MAX_BLOCKS = 8,
    RSX_JOB204_TRACE_COUNT = 64,
    RSX_JOB204_MAX_RECORD_BYTES = 32 * 1024,
};

typedef struct {
    uint32_t ea;
    uint32_t used;
    const void* bytes;
} rsx_job204_block;

typedef struct {
    uint32_t io, word;
} rsx_job204_trace;

typedef struct {
    uint32_t steps;
    uint32_t method_bytes;
    uint32_t last_ring_offset;
    rsx_job204_trace trace[RSX_JOB204_TRACE_COUNT];
} rsx_job204_replay;

typedef const void* (*rsx_job204_mirror)(void* memory, uint32_t io, uint32_t ea, uint32_t bytes);
typedef void (*rsx_job204_burst)(uint32_t method, int increment, const uint32_t* be_words, uint32_t count);
/* Shown each replayed header before its burst, with the words left in its block. NULL: no offers. */
typedef void (*rsx_job204_offer)(const uint32_t* be_words, uint32_t n_words, int handover);

/* One method header of a list. words is the offset of its first data word; bit 0 of method_and_increment marks an
 * incrementing header. */
typedef struct {
    uint16_t words, method_and_increment, count;
} rsx_job204_span;

/* A prepared list. words are big-endian, the used words of every block back to back. Everything it points at stays
 * unchanged and at the same address for as long as the callback that received the view runs; records keep their address
 * for the life of the list, so they may hold pointers into the view. */
typedef struct {
    const uint32_t* words;
    uint32_t word_count;
    const rsx_job204_span* spans;
    uint32_t span_count;
    uint32_t block_count;
    uint16_t block_end[RSX_JOB204_MAX_BLOCKS]; /* first word after each block */
    const void* records;                       /* 8-byte aligned; NULL when none were written */
    uint32_t record_bytes;
} rsx_job204_view;

/* Lets another module keep its own decoded records beside each list and draw from them. Only the hashed table calls it
 * (PS3_RSX_JOB204_TABLE=1). */
typedef struct {
    /* On the producing thread: an upper bound of the record bytes for this list; 0, or more than
     * RSX_JOB204_MAX_RECORD_BYTES, means no records. words and records are NULL in this view. */
    uint32_t (*record_bytes)(const rsx_job204_view* list);
    /* On the producing thread, after record_bytes: writes at most capacity bytes and returns how many; 0 means none. */
    uint32_t (*record)(const rsx_job204_view* list, void* records, uint32_t capacity);
    /* On the renderer thread, instead of the word replay, only for a CALL that passed every check. false: it sent
     * nothing and the whole list is replayed. true: it handled the whole list. */
    bool (*draw)(const rsx_job204_view* list, rsx_job204_burst burst, rsx_job204_offer offer);
} rsx_job204_consumer;

bool rsx_job204_enabled(void);
/* The consumer must outlive every registration and CALL. NULL removes it. */
void rsx_job204_set_consumer(const rsx_job204_consumer* consumer);
bool rsx_job204_register(const rsx_job204_block* blocks, uint32_t count, uint32_t io_delta);
/* Called before the game's job 204 drain publishes the FIFO CALL word. */
void rsx_job204_bind_call(uint32_t caller_ea, uint32_t first_block_ea, uint32_t target_io);
/* False leaves the FIFO and renderer unchanged, including in shadow mode. */
bool rsx_job204_call(uint32_t caller_ea, uint32_t io, uint32_t ea, uint32_t put, uint32_t budget,
                    rsx_job204_mirror mirror, void* memory, rsx_job204_burst burst,
                    rsx_job204_offer offer, rsx_job204_replay* replay);
/* Sends spans [first, first + count) of a list through the burst consumer, as the whole replay does. */
void rsx_job204_replay_spans(const rsx_job204_view* list, uint32_t first, uint32_t count, rsx_job204_burst burst,
                             rsx_job204_offer offer);
void rsx_job204_report(uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif
