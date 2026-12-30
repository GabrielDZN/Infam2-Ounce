#ifndef EDGE223_PREDEC_H
#define EDGE223_PREDEC_H

#include <stdint.h>
#include <string.h>
#include "spu_edge_gpu.h"

/* PS3_EDGE_PREDEC. A decoded mesh that is already resident in the GPU skinning store is named by the decoder's own
 * inputs: its parameters and the compressed records, compared byte for byte. Where the segment will be deferred to the
 * GPU anyway, the decode, the copy of its streams into the LS and the byte compare of the snapshot are skipped.
 *   0  off: the decoder and the snapshot run exactly as before.
 *   1  on: a hit leaves the decoded lanes out of the LS. Whatever reads them first gets them from the resident copy.
 *   2  check: the decoder runs as before; its streams are compared with what a hit would have supplied. */
enum { EDGE_PREDEC_OFF, EDGE_PREDEC_ON, EDGE_PREDEC_CHECK };
enum { EDGE_PREDEC_CAPTURE_BYTES = 12 * 1024, EDGE_PREDEC_MIN_VERTICES = 64, EDGE_PREDEC_MAX_VERTICES = 1024,
       EDGE_PREDEC_DESCRIPTOR_SKIN_OFFSET = 12, EDGE_PREDEC_QUAD = 16 };
enum { PDF_TEST_ORACLE, PDF_ADOPT_REFUSED, PDF_DEFER_DECLINED, PDF_SKIN_NOT_RUN, PDF_OTHER_KERNEL, PDF_BLEND_CPU, PDF_STATIC_STREAM,
       PDF_CULLED_WHOLE, PDF_FORMAT_KERNEL, PDF_N };
enum { PDD_NO_SKIN, PDD_DESCRIPTOR, PDD_BOUNDS, PDD_SKIN_NATIVE_OFF, PDD_VERTEX_COUNT, PDD_N };
static const char *const k_pdf_name[PDF_N] = { "replay oracle", "snapshot refused", "deferral declined", "skin not native",
                                               "other kernel", "blend shapes on the CPU", "static stream", "culled whole",
                                               "format kernel" };
static const char *const k_pdd_name[PDD_N] = { "no skin follows", "descriptor unaligned", "output range", "skin kernel off",
                                               "vertex count outside 64..1024" };

/* the decoded lanes the LS may not hold: where each stream goes and where the resident copy keeps it */
typedef struct {
    uint32_t outputs, live, count, U[SPU_EGPU_PREDEC_OUTPUTS], at[SPU_EGPU_PREDEC_OUTPUTS];
    uint8_t tail[SPU_EGPU_PREDEC_OUTPUTS][EDGE_PREDEC_QUAD];
} EdgePredecLanes;

/* what the decoder has just validated, for the lookup and the capture */
typedef struct {
    spu_egpu_predec_key key;
    uint32_t S, records, tangent_records, descriptor, U[SPU_EGPU_PREDEC_OUTPUTS];
} EdgePredecDecode;

/* A pending lazy decode belongs to the LS it was decoded in and to the store binding it was found in; either changing
 * (another job on this thread, a ring change) makes it unusable and it is discarded, never filled. */
typedef struct {
    int active, written;
    const uint8_t *ls;
    spu_egpu_predec_hit hit;
    EdgePredecLanes lanes;
    uint32_t S;
} EdgePredecPending;

typedef struct {
    int valid;
    uint64_t sequence;
    spu_egpu_predec_key key;
    uint32_t S, U[SPU_EGPU_PREDEC_OUTPUTS];
    uint8_t bytes[EDGE_PREDEC_CAPTURE_BYTES];
} EdgePredecCapture;

typedef struct { int valid; unsigned set, slot; uint32_t S; } EdgePredecCheck;

typedef struct {
    unsigned long long lookups, hits, absent, mismatch, busy, off, lazy_decodes, decode_bytes_not_copied,
        adopted, compare_bytes_not_read, publish_bytes_by_reference, abandoned, captured, capture_lost, noted,
        check_compares, check_mismatches, check_slot_agree, check_slot_disagree, check_take_missed,
        stale_pending, stale_item, stale_dropped_lazy, fill_verified, fill_verify_failed,
        declined[PDD_N], filled[PDF_N], filled_bytes, take_cycles, take_calls;
} EdgePredecStats;

#ifdef EDGE_PREDEC_TIMING
/* Replay measurement only: the cycles the deferral spends taking its snapshot, with and without a decoder hit */
#define PD_TAKE_BEGIN() const unsigned long long pd_take_start = __rdtsc()
#define PD_TAKE_END() do { PD_ADD(take_cycles, __rdtsc() - pd_take_start); PD_ADD(take_calls, 1); } while (0)
#else
#define PD_TAKE_BEGIN() ((void)0)
#define PD_TAKE_END() ((void)0)
#endif
enum { EDGE_PREDEC_FORCE_NONE, EDGE_PREDEC_FORCE_ADOPT_REFUSED, EDGE_PREDEC_FORCE_DEFER_DECLINED, EDGE_PREDEC_FORCE_SKIN_NOT_RUN,
       EDGE_PREDEC_FORCE_CPU_SKIN_AFTER_DEFER, EDGE_PREDEC_FORCE_STATIC_STREAM, EDGE_PREDEC_FORCE_FORMAT_KERNEL,
       EDGE_PREDEC_FORCE_OTHER_KERNEL };
static int g_predec_mode, g_predec_skin_native, g_predec_force;
static EdgePredecStats g_predec;
static _Thread_local EdgePredecPending t_predec;
static _Thread_local EdgePredecCapture t_predec_capture;
static _Thread_local EdgePredecCheck t_predec_check;
#define PD_ADD(field, n) spu_egpu_counter_add(&g_predec.field, (n))

static void edge_predec_configure(const char *text)
{
    g_predec_mode = !text ? EDGE_PREDEC_OFF : text[0] == '1' ? EDGE_PREDEC_ON : text[0] == '2' ? EDGE_PREDEC_CHECK : EDGE_PREDEC_OFF;
#ifdef EDGE_PREDEC_TEST_FILL
    const char *force = getenv("PS3_EDGE_PREDEC_TEST_FORCE");
    g_predec_force = force ? atoi(force) : EDGE_PREDEC_FORCE_NONE;
#endif
}

static void edge_predec_write_lanes(uint8_t *ls, const uint8_t *data, const EdgePredecLanes *lanes)
{
    for (uint32_t i = 0; i < lanes->outputs; i++) {
        uint8_t *const stream = ls + (lanes->U[i] & LSQ);
#if defined(EDGE_PREDEC_MUTATION) && EDGE_PREDEC_MUTATION == 1
        memcpy(stream, data + lanes->at[i] + EDGE_PREDEC_QUAD, (size_t)EDGE_PREDEC_QUAD * lanes->live);   /* negative control: one lane off */
#else
        memcpy(stream, data + lanes->at[i], (size_t)EDGE_PREDEC_QUAD * lanes->live);
#endif
        if (lanes->count > lanes->live) memcpy(stream + (size_t)EDGE_PREDEC_QUAD * lanes->live, lanes->tail[i], EDGE_PREDEC_QUAD);
    }
}

static int edge_predec_pending_is_current(const uint8_t *ls)
{
    const EdgePredecPending *const pending = &t_predec;
    return pending->active && pending->ls == ls && spu_egpu_predec_hit_current(&pending->hit);
}

/* A pending decode that is not this job's or this binding's: release what can be released, fill nothing */
static void edge_predec_discard_stale(void)
{
    EdgePredecPending *const pending = &t_predec;
    if (!pending->active) return;
    spu_egpu_predec_release(&pending->hit);
    pending->active = 0;
    PD_ADD(stale_pending, 1);
}

static void edge_predec_write_pending(uint8_t *ls, int why)
{
    EdgePredecPending *const pending = &t_predec;
    if (!pending->active || pending->written) return;
    if (!edge_predec_pending_is_current(ls)) { edge_predec_discard_stale(); return; }
#if defined(EDGE_PREDEC_MUTATION) && EDGE_PREDEC_MUTATION == 4
    if (why != PDF_TEST_ORACLE) {   /* negative control: a fill that writes nothing */ }
    else
#endif
    edge_predec_write_lanes(ls, pending->hit.data, &pending->lanes);
    pending->written = 1;
    PD_ADD(filled[why], 1);
    PD_ADD(filled_bytes, (unsigned long long)EDGE_PREDEC_QUAD * pending->lanes.live * pending->lanes.outputs);
}

static void edge_predec_fill_pending(uint8_t *ls, int why)
{
    EdgePredecPending *const pending = &t_predec;
    if (!pending->active) return;
    edge_predec_write_pending(ls, why);
    spu_egpu_predec_release(&pending->hit);
    pending->active = 0;
}

/* Only reached when the LS was never filled and no kernel saw the segment, which the driver's skin test rules out */
static void edge_predec_abandon(void)
{
    EdgePredecPending *const pending = &t_predec;
    if (!pending->active) return;
    spu_egpu_predec_release(&pending->hit);
    pending->active = 0;
    PD_ADD(abandoned, 1);
}

/* The decode is a candidate for a lookup or a capture; a decline is counted here, once, whichever mode asked */
static int edge_predec_admit(const EdgePredecDecode *decode)
{
    const uint32_t count = decode->key.count;
    if (count < EDGE_PREDEC_MIN_VERTICES || count > EDGE_PREDEC_MAX_VERTICES) { PD_ADD(declined[PDD_VERTEX_COUNT], 1); return 0; }
    for (uint32_t i = 0; i < 2u + decode->key.tangents; i++)
        if ((decode->U[i] & LSQ) + (uint64_t)EDGE_PREDEC_QUAD * count > SPU_LS_SIZE) { PD_ADD(declined[PDD_BOUNDS], 1); return 0; }
    return 1;
}

static void edge_predec_capture(const uint8_t *ls, const EdgePredecDecode *decode)
{
    EdgePredecCapture *const capture = &t_predec_capture;
    const uint32_t record_bytes = 9 * decode->key.count, tangent_bytes = decode->key.tangents ? 3 * decode->key.count : 0;
    memcpy(capture->bytes, ls + decode->records, record_bytes);
    if (tangent_bytes) memcpy(capture->bytes + record_bytes, ls + decode->tangent_records, tangent_bytes);
    capture->key = decode->key;
    capture->S = decode->S;
    memcpy(capture->U, decode->U, sizeof capture->U);
    capture->valid = 1;
    capture->sequence++;
    PD_ADD(captured, 1);
}

static void edge_predec_count_lookup(int result)
{
    PD_ADD(lookups, 1);
    switch (result) {
    case SPU_EGPU_PREDEC_HIT: PD_ADD(hits, 1); break;
    case SPU_EGPU_PREDEC_ABSENT: PD_ADD(absent, 1); break;
    case SPU_EGPU_PREDEC_MISMATCH: PD_ADD(mismatch, 1); break;
    case SPU_EGPU_PREDEC_BUSY: PD_ADD(busy, 1); break;
    default: PD_ADD(off, 1); break;
    }
}

/* Mode 1: leave the decoded lanes out when the segment's skin call follows and the store holds them.
 * The lane past the live vertices (an odd count) is a decoded value and the skin reads it as padding: write it. */
static int edge_predec_try_lazy(uint8_t *ls, const EdgePredecDecode *decode)
{
    EdgePredecPending *const pending = &t_predec;
    if (pending->active) edge_predec_abandon();
    t_predec_capture.valid = 0;
    if (!g_predec_skin_native) { PD_ADD(declined[PDD_SKIN_NATIVE_OFF], 1); return 0; }
    if (decode->descriptor & 15u) { PD_ADD(declined[PDD_DESCRIPTOR], 1); return 0; }
    if (!word_at(ls, decode->descriptor + EDGE_PREDEC_DESCRIPTOR_SKIN_OFFSET)) { PD_ADD(declined[PDD_NO_SKIN], 1); return 0; }
    const int result = spu_egpu_predec_lookup(&pending->hit, &decode->key, ls + decode->records,
                                              decode->key.tangents ? ls + decode->tangent_records : NULL);
    edge_predec_count_lookup(result);
    if (result != SPU_EGPU_PREDEC_HIT) return 0;
    EdgePredecLanes *const lanes = &pending->lanes;
    lanes->outputs = pending->hit.outputs;
    lanes->live = decode->key.live;
    lanes->count = decode->key.count;
    for (uint32_t i = 0; i < lanes->outputs; i++) {
        lanes->U[i] = decode->U[i];
        lanes->at[i] = pending->hit.at[i];
    }
    memcpy(lanes->tail, pending->hit.tail, sizeof lanes->tail);
    pending->S = decode->S;
    pending->ls = ls;
    pending->active = 1;
    pending->written = 0;
    if (lanes->count > lanes->live)
        for (uint32_t i = 0; i < lanes->outputs; i++)
            memcpy(ls + (lanes->U[i] & LSQ) + (size_t)EDGE_PREDEC_QUAD * lanes->live, lanes->tail[i], EDGE_PREDEC_QUAD);
    PD_ADD(lazy_decodes, 1);
    PD_ADD(decode_bytes_not_copied, (unsigned long long)EDGE_PREDEC_QUAD * lanes->count * lanes->outputs);
    return 1;
}

/* Mode 2: the decode has run. What a hit would have supplied must be what the decoder wrote. The lookup takes the set's flag for
 * one compare, as every snapshot take does: the streams it pins are replaced under that flag, so a compare without it would race. */
static void edge_predec_check(const uint8_t *ls, const EdgePredecDecode *decode)
{
    spu_egpu_predec_hit hit;
    t_predec_check.valid = 0;
    const int result = spu_egpu_predec_lookup(&hit, &decode->key, ls + decode->records,
                                              decode->key.tangents ? ls + decode->tangent_records : NULL);
    edge_predec_count_lookup(result);
    if (result != SPU_EGPU_PREDEC_HIT) return;
    int equal = 1;
    for (uint32_t i = 0; i < hit.outputs; i++) {
        const uint8_t *const stream = ls + (decode->U[i] & LSQ);
        equal &= !memcmp(stream, hit.data + hit.at[i], (size_t)EDGE_PREDEC_QUAD * decode->key.live);
        if (decode->key.count > decode->key.live)
            equal &= !memcmp(stream + (size_t)EDGE_PREDEC_QUAD * decode->key.live, hit.tail[i], EDGE_PREDEC_QUAD);
    }
    PD_ADD(check_compares, 1);
    if (!equal) PD_ADD(check_mismatches, 1);
    t_predec_check = (EdgePredecCheck){ 1, hit.set, hit.slot, decode->S };
    spu_egpu_predec_release(&hit);
}

#if defined(EDGE_PREDEC_TEST_POISON) || defined(EDGE_PREDEC_TEST_FILL)
/* Replay only: the lanes a lazy segment leaves out hold a pattern no real vertex has, in the LS and in its copy of the spans */
static void edge_predec_poison(uint8_t *ls, uint8_t *pre, const EdgePredecLanes *lanes)
{
    enum { POISON_BYTE = 0xA5 };
    for (uint32_t i = 0; i < lanes->outputs; i++) {
        memset(ls + (lanes->U[i] & LSQ), POISON_BYTE, (size_t)EDGE_PREDEC_QUAD * lanes->live);
        memset(pre + (lanes->U[i] & LSQ), POISON_BYTE, (size_t)EDGE_PREDEC_QUAD * lanes->live);
    }
}
#endif

#ifdef EDGE_PREDEC_TEST_FILL
/* Replay only. The lanes a lazy segment leaves out are poisoned in the real LS and its copy of the spans; the oracle's side LS and a
 * separate copy hold the real lanes, so every fill can be compared with what the decoder would have written. */
static int edge_predec_lanes_equal(const uint8_t *ls, const uint8_t *expected, const EdgePredecLanes *lanes)
{
    for (uint32_t i = 0; i < lanes->outputs; i++) {
        const uint32_t at = lanes->U[i] & LSQ;
        if (memcmp(ls + at, expected + at, (size_t)EDGE_PREDEC_QUAD * lanes->live)) return 0;
    }
    return 1;
}

static void edge_predec_count_verified(int equal, int why)
{
    if (equal) { PD_ADD(fill_verified, 1); return; }
    PD_ADD(fill_verify_failed, 1);
    fprintf(stderr, "[edge-predec] FILL MISMATCH (%s): the lanes written differ from the decoder's\n", k_pdf_name[why]);
    abort();
}
#endif

static void edge_predec_report(void)
{
    spu_egpu_counters_publish();
#ifdef EDGE_PREDEC_TIMING
    fprintf(stderr, "[edge-predec-timing] snapshot step: %llu calls, %llu cycles, %.1f cycles a call\n", g_predec.take_calls, g_predec.take_cycles,
            g_predec.take_calls ? (double)g_predec.take_cycles / g_predec.take_calls : 0.0);
#endif
    if (!g_predec_mode) return;
    spu_egpu_fold_stats();
    const spu_egpu_stats *const store = &g_spu_egpu_stats;
    const EdgePredecStats *const p = &g_predec;
#define STORE_STAT(field) __atomic_load_n(&store->field, __ATOMIC_RELAXED)
    fprintf(stderr, "[edge-predec] mode=%d lookups=%llu hits=%llu misses=%llu (absent=%llu mismatch=%llu busy=%llu off=%llu bad index=%llu)"
            " | decodes skipped=%llu (%llu bytes not copied) adopted=%llu refused=%llu (busy %llu; %llu bytes not compared)"
            " publish by reference=%llu bytes abandoned=%llu stale pending=%llu stale item=%llu stale lazy dropped=%llu"
            " captured=%llu lost=%llu noted=%llu attached=%llu attach_declined=%llu"
            " | check compares=%llu mismatches=%llu slot agree=%llu disagree=%llu take_missed=%llu"
            " | fill verified=%llu failed=%llu"
            " | materialized from the resident copy (%llu bytes):",
            g_predec_mode, p->lookups, p->hits, p->absent + p->mismatch + p->busy, p->absent, p->mismatch, p->busy, p->off,
            STORE_STAT(predec_bounds),
            p->lazy_decodes, p->decode_bytes_not_copied, STORE_STAT(predec_adopted), STORE_STAT(predec_adopt_refused),
            STORE_STAT(predec_adopt_busy), p->compare_bytes_not_read, p->publish_bytes_by_reference, p->abandoned, p->stale_pending,
            p->stale_item, p->stale_dropped_lazy, p->captured, p->capture_lost, p->noted,
            STORE_STAT(predec_attached), STORE_STAT(predec_attach_declined), p->check_compares, p->check_mismatches, p->check_slot_agree,
            p->check_slot_disagree, p->check_take_missed, p->fill_verified, p->fill_verify_failed, p->filled_bytes);
#undef STORE_STAT
    for (int i = 0; i < PDF_N; i++) fprintf(stderr, " %s=%llu;", k_pdf_name[i], p->filled[i]);
    fprintf(stderr, " | not attempted:");
    for (int i = 0; i < PDD_N; i++) fprintf(stderr, " %s=%llu;", k_pdd_name[i], p->declined[i]);
    fprintf(stderr, "\n");
}

#endif
