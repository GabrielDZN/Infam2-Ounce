/* PS3_EDGE_NATIVE_JOB, the claim loop (spu_edge_mesh.h is the contract). Included by edge223_native.c after edge223_check.h.
 *
 * The lifted job start and job end stay. Where the lifted loop asks for its next record (0x5428) this code answers: it claims records,
 * emits their segments in list order and returns to the lifted loop only with a record it cannot take, one at a time, or when the list
 * is empty or the job must stop. The lifted loop then does that one segment, and the store learns from it. The records behind it wait
 * for the next call, so the guest ring holds the segments in the order of their records.
 *
 * The including file supplies edge_native_check_register, edge_cull_trim_off, eix_host_write and edge254_native_cpu_ns. */
#ifndef EDGE223_LOOP_H
#define EDGE223_LOOP_H
#include <sched.h>
#include <stdint.h>
#include <string.h>
#include "spu_context.h"
#include "spu_jobrec.h"
#include "spu_edge_mesh.h"

#ifndef EDGE_NATIVE_LOOP_MUTATION
#define EDGE_NATIVE_LOOP_MUTATION 0     /* test only: plants one bug */
#endif
#define EDGE_LOOP_MUTATED(n) (EDGE_NATIVE_LOOP_MUTATION == (n))
#if EDGE_NATIVE_LOOP_MUTATION == 1
#include <unistd.h>
#endif
#ifndef EDGE_LOOP_DECREMENTER
#define EDGE_LOOP_DECREMENTER(ctx) (spu_rdch((ctx), SPU_RdDec)._u32[0])
#endif

extern uint8_t* vm_base;
extern void (*g_spu_put_hook)(uint32_t ea, uint32_t size);
int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*));

enum {
    EDGE_LOOP_CLAIM_ENTRY = 0x5428, EDGE_LOOP_START_ENTRY = 0x5FD0, EDGE_LOOP_END_ENTRY = 0x61D8,
    EDGE_LOOP_ATOMIC_LS = 0x80, EDGE_LOOP_LINE_BYTES = 128,
    EDGE_LOOP_KERNEL_LS = 0xF6B0, EDGE_LOOP_KERNEL_MASK = 0x3FFF0,
    EDGE_LOOP_LINE_CURSOR = 0x0C, EDGE_LOOP_LINE_LABEL = 0x14,
    EDGE_LOOP_COUNT_TOTAL = 2, EDGE_LOOP_COUNT_NEXT = 4, EDGE_LOOP_COUNT_LIST = 0x0C,
    EDGE_LOOP_PARAM_COUNTER = 4, EDGE_LOOP_PARAM_STOP = 8, EDGE_LOOP_PARAM_LIMIT = 0x0C,
    EDGE_LOOP_ROW_BYTES = 16,
    EDGE_LOOP_SKIP_COUNT_SHIFT = 18,
    EDGE_LOOP_CPU_SAMPLE_MASK = 15
};
#define EDGE_LOOP_LABEL_BASE 0x20000000u

/* the commands the job puts first when the guest ring starts over */
static const uint32_t k_edge_loop_wrap_words[SPU_EMESH_WRAP_WORDS] = { 0x00041710u, 0, 0x00041714u, 0, 0x00041714u, 0, 0x00041714u, 0 };

typedef uint32_t EdgeLoopRow __attribute__((vector_size(EDGE_LOOP_ROW_BYTES)));

typedef struct {
    const spu_context* ctx;         /* the job this thread runs natively; NULL = none */
    int set_up, mode;
    uint32_t batch, check_period;
    uint32_t param_ls, record_ls, ring_line_ea, counter_ea, stop_ea, limit;
    uint32_t start, io_start, end, cursor, label_ea;
    uint8_t claimed[SPU_EMESH_MAX_BATCH][SPU_EMESH_RECORD_BYTES];
    unsigned claimed_count, claimed_next;           /* records [claimed_next, claimed_count) wait */
    int segment_pending, dry_built;
    uint32_t dry_serial;
    spu_emesh_dry dry;
    uint32_t native_segments, lifted_segments;
    int cpu_sampled;
    uint64_t cpu_start;
} EdgeLoop;

static _Thread_local EdgeLoop t_edge_loop;
static _Thread_local uint32_t t_edge_loop_jobs, t_edge_loop_candidates;

/* the header's fences; ThreadSanitizer only warns that it does not model them */
#pragma GCC diagnostic push
#ifndef __clang__
#pragma GCC diagnostic ignored "-Wpragmas"
#pragma GCC diagnostic ignored "-Wtsan"
#endif
static inline void edge_loop_fence_acquire(void) { __atomic_thread_fence(__ATOMIC_ACQUIRE); }
static inline void edge_loop_fence_release(void) { __atomic_thread_fence(__ATOMIC_RELEASE); }
#pragma GCC diagnostic pop

static inline uint32_t edge_loop_be32(const uint8_t* p) { return spu_emesh_be32(p); }
static inline uint32_t edge_loop_be16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
static inline void edge_loop_store_be32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline void edge_loop_set_register(spu_context* ctx, unsigned reg, uint32_t value)
{
    for (unsigned lane = 0; lane < 4; lane++) ctx->gpr[reg]._u32[lane] = value;
}

static void edge_loop_ring_load(EdgeLoop* s)
{
    const uint8_t* line = vm_base + s->ring_line_ea;
    s->start = edge_loop_be32(line);
    s->io_start = edge_loop_be32(line + 4);
    s->end = edge_loop_be32(line + 8);
    s->cursor = edge_loop_be32(line + EDGE_LOOP_LINE_CURSOR);
    s->label_ea = edge_loop_be32(line + EDGE_LOOP_LINE_LABEL);
}

static void edge_loop_ring_store(spu_context* ctx, EdgeLoop* s)
{
    if (edge_loop_be32(vm_base + s->ring_line_ea + EDGE_LOOP_LINE_CURSOR) == s->cursor) return;
    ctx->mfc_lsa = EDGE_LOOP_ATOMIC_LS;
    ctx->mfc_eal = s->ring_line_ea;
    do {
        spu_mfc_atomic_raw(ctx, MFC_GETLLAR_CMD);
        edge_loop_store_be32(ctx->ls + EDGE_LOOP_ATOMIC_LS + EDGE_LOOP_LINE_CURSOR, s->cursor);
        spu_mfc_atomic_raw(ctx, MFC_PUTLLC_CMD);
        spu_emesh_count(SPU_EMESH_C_ATOMICS, 1);
    } while (ctx->atomic_stat);
}

static uint32_t edge_loop_room(const EdgeLoop* s)
{
    const uint32_t label = __builtin_bswap32(__atomic_load_n((const uint32_t*)(vm_base + s->label_ea), __ATOMIC_ACQUIRE));
    if (label > s->cursor) return label - s->cursor;
    const uint32_t tail = s->end - s->cursor, head = label - s->start;
    return head > tail ? head : tail;
}

static int edge_loop_set_up(const spu_context* ctx, EdgeLoop* s)
{
    const uint8_t* ls = ctx->ls;
    s->param_ls = ctx->gpr[3]._u32[0] & SPU_LS_MASK & ~15u;
    const uint8_t* param = ls + s->param_ls;
    const uint32_t ring_control = edge_loop_be32(param);
    s->counter_ea = edge_loop_be32(param + EDGE_LOOP_PARAM_COUNTER);
    s->stop_ea = edge_loop_be32(param + EDGE_LOOP_PARAM_STOP);
    s->limit = edge_loop_be32(param + EDGE_LOOP_PARAM_LIMIT);
    const uint32_t kernel = edge_loop_be32(ls + EDGE_LOOP_KERNEL_LS);
    const uint32_t spu = edge_loop_be32(ls + (kernel & EDGE_LOOP_KERNEL_MASK));
    s->ring_line_ea = ring_control + EDGE_LOOP_LINE_BYTES + EDGE_LOOP_LINE_BYTES * spu;
    if ((s->counter_ea & (EDGE_LOOP_LINE_BYTES - 1)) || (s->ring_line_ea & (EDGE_LOOP_LINE_BYTES - 1)) || (s->stop_ea & 3)) return 0;
    if (!spu_native_ea_ok(s->ring_line_ea, EDGE_LOOP_LINE_BYTES) || !spu_native_ea_ok(s->counter_ea, EDGE_LOOP_LINE_BYTES) ||
        !spu_native_ea_ok(s->stop_ea, 4))
        return 0;
    edge_loop_ring_load(s);
    if ((s->label_ea & 3) || !spu_native_ea_ok(s->label_ea, 4)) return 0;
    s->set_up = 1;
    return 1;
}

/* One GETLLAR/PUTLLC for up to `want` records. Only records whose meshes are known are batched; an unknown first one is claimed alone.
 * Returns the count and copies the records out; 0 = the list is empty, nothing was written. */
static unsigned edge_loop_take(spu_context* ctx, const EdgeLoop* s, unsigned want, uint8_t records[SPU_EMESH_MAX_BATCH][SPU_EMESH_RECORD_BYTES])
{
    ctx->mfc_lsa = EDGE_LOOP_ATOMIC_LS;
    ctx->mfc_eal = s->counter_ea;
    for (;;) {
        spu_mfc_atomic_raw(ctx, MFC_GETLLAR_CMD);
        uint8_t* line = ctx->ls + EDGE_LOOP_ATOMIC_LS;
        const uint32_t total = edge_loop_be16(line + EDGE_LOOP_COUNT_TOTAL), next = edge_loop_be16(line + EDGE_LOOP_COUNT_NEXT);
        const uint32_t list = edge_loop_be32(line + EDGE_LOOP_COUNT_LIST);
        uint32_t available = total > next ? total - next : 0;
        if (available > want) available = want;
        if (!available) return 0;
        uint32_t known = 0;
        for (; known < available; known++) {
            const uint32_t ea = list + SPU_EMESH_RECORD_BYTES * (next + known);
            if (!spu_native_ea_ok(ea, SPU_EMESH_RECORD_BYTES)) break;
            const spu_emesh_key key = spu_emesh_key_of(vm_base + ea);
            if (!spu_emesh_known(&key)) break;
        }
        const uint32_t count = known ? known : 1;
        line[EDGE_LOOP_COUNT_NEXT] = (uint8_t)((next + count) >> 8);
        line[EDGE_LOOP_COUNT_NEXT + 1] = (uint8_t)(next + count);
        spu_mfc_atomic_raw(ctx, MFC_PUTLLC_CMD);
        spu_emesh_count(SPU_EMESH_C_ATOMICS, 1);
        if (ctx->atomic_stat) continue;
        edge_loop_fence_acquire();
        for (uint32_t i = 0; i < count; i++)
            memcpy(records[i], vm_base + list + SPU_EMESH_RECORD_BYTES * (next + i), SPU_EMESH_RECORD_BYTES);
        return count;
    }
}

/* Ascending, each byte once: `to` is uncached. 0 = a row's translation (its w word) is outside the range the shader is exact in. */
static inline int edge_loop_copy_pose(uint8_t* to, const uint8_t* from, uint32_t bytes)
{
    int fits = 1;
    for (uint32_t at = 0; at < bytes; at += EDGE_LOOP_ROW_BYTES) {
        EdgeLoopRow row;
        memcpy(&row, from + at, sizeof row);
        memcpy(__builtin_assume_aligned(to + at, EDGE_LOOP_ROW_BYTES), &row, sizeof row);
        fits &= ((__builtin_bswap32(row[EDGE_BONES_TRANSLATION_WORD]) >> 23) & 0xFFu) <= EDGE_BONES_MAX_EXPONENT;
    }
    return fits;
}

static uint32_t edge_loop_patched_hole(const EdgeLoop* s, const spu_emesh_entry* entry, uint32_t cursor, int wrapped,
                                       uint32_t hole[SPU_EMESH_HOLE_WORDS])
{
    uint32_t words = entry->hole_words;
    memcpy(hole, entry->hole, 4u * words);
    for (uint32_t i = 0; i < entry->patches; i++) {
        const spu_emesh_patch* patch = &entry->patch[i];
        uint32_t value = 0;
        switch (patch->kind) {
        case SPU_EMESH_PATCH_OFFSET: value = s->io_start + (cursor - s->start) + patch->delta; break;
        case SPU_EMESH_PATCH_CURSOR: value = cursor + patch->delta; break;
        case SPU_EMESH_PATCH_LABEL:
            if (EDGE_LOOP_MUTATED(7)) continue;
            value = s->label_ea - EDGE_LOOP_LABEL_BASE;
            break;
        default: continue;
        }
        hole[patch->word] = __builtin_bswap32(value);
    }
    if (!wrapped) return words;
    memmove(hole + SPU_EMESH_WRAP_WORDS, hole, 4u * words);
    for (unsigned i = 0; i < SPU_EMESH_WRAP_WORDS; i++) hole[i] = __builtin_bswap32(k_edge_loop_wrap_words[i]);
    words += SPU_EMESH_WRAP_WORDS;
    if (!EDGE_LOOP_MUTATED(6))
        hole[words - 1] = __builtin_bswap32(__builtin_bswap32(hole[words - 1]) - ((uint32_t)SPU_EMESH_WRAP_WORDS << EDGE_LOOP_SKIP_COUNT_SHIFT));
    return words;
}

static void edge_loop_note_write(uint32_t ea, uint32_t bytes)
{
    if (g_spu_put_hook) g_spu_put_hook(ea, bytes);
}

/* One segment from its record with the referenced `entry`. dry == NULL delivers it: GPU item, both stamps, hole, cursor. Otherwise only
 * the GPU item is made and *dry says what would have been written. */
static spu_emesh_verdict edge_loop_emit(EdgeLoop* s, spu_emesh_entry* entry, const uint8_t* record, spu_emesh_dry* dry)
{
    const uint32_t pose_ea = edge_loop_be32(record + SPU_EMESH_REC_POSE);
    if (edge_loop_be32(record + SPU_EMESH_REC_OPTIONAL) || !pose_ea) return SPU_EMESH_OPTIONAL;

    const uint32_t rest_ea = edge_loop_be32(record + SPU_EMESH_REC_CONSTANTS) + EDGE_BONES_REST_FIRST_OFFSET;
    uint32_t rest[3];
    if (!spu_native_ea_ok(rest_ea, sizeof rest)) return SPU_EMESH_MEMORY;
    for (unsigned i = 0; i < 3; i++) {
        rest[i] = edge_loop_be32(vm_base + rest_ea + 4u * i);
        if (((rest[i] >> 23) & 0xFFu) > EDGE_BONES_MAX_EXPONENT) return SPU_EMESH_REST_EXPONENT;
    }
    const uint32_t hole_ea = edge_loop_be32(record + SPU_EMESH_REC_HOLE);
    if ((hole_ea & 3) || !spu_native_ea_ok(hole_ea, 4 * SPU_EMESH_HOLE_WORDS)) return SPU_EMESH_MEMORY;
    for (unsigned piece = 0; piece < SPU_EMESH_POSE_PIECES; piece++)
        if (entry->pose_bytes[piece] && !spu_native_ea_ok(pose_ea + entry->pose_offset[piece], entry->pose_bytes[piece]))
            return SPU_EMESH_MEMORY;

    if (entry->ring_bytes >= SPU_EMESH_SEGMENT_RING_BYTES) return SPU_EMESH_NOT_LEARNABLE;
    uint32_t cursor = s->cursor;
    const int wrapped = s->end - cursor < entry->ring_bytes;
    if (wrapped) {
        if (entry->hole_skip < SPU_EMESH_WRAP_WORDS || entry->hole_words + SPU_EMESH_WRAP_WORDS > SPU_EMESH_HOLE_WORDS)
            return SPU_EMESH_WRAP;
        cursor = s->start;
    }
    if (!spu_native_ea_ok(cursor, entry->ring_bytes)) return SPU_EMESH_MEMORY;

    const uint32_t item_bytes = SPU_EMESH_ITEM_BYTES + entry->pose_bytes[0] + entry->pose_bytes[1];
    uint32_t item_word, generation;
    uint8_t* const item = spu_egpu_alloc(item_bytes, &item_word, &generation);
    if (!item) return SPU_EMESH_NO_GPU_ROOM;

    uint32_t head[SPU_EMESH_ITEM_BYTES / 4];
    memcpy(head, entry->item, sizeof entry->item);
    head[6] = item_word + SPU_EGPU_HDR_WORDS;
    uint32_t* const descriptor = head + SPU_EGPU_HDR_WORDS;
    descriptor[0] = EDGE_BONES_DESCRIPTOR_MAGIC;
    descriptor[1] = entry->pose_bytes[0] / EDGE_BONES_MATRIX_BYTES;
    descriptor[2] = item_word + SPU_EMESH_ITEM_BYTES / 4;
    descriptor[3] = entry->pose_bytes[1] / EDGE_BONES_MATRIX_BYTES;
    descriptor[4] = descriptor[2] + entry->pose_bytes[0] / 4;
    memcpy(descriptor + 5, rest, sizeof rest);
    for (uint32_t at = 0; at < SPU_EMESH_ITEM_BYTES; at += EDGE_LOOP_ROW_BYTES)
        memcpy(__builtin_assume_aligned(item + at, EDGE_LOOP_ROW_BYTES), (const uint8_t*)head + at, EDGE_LOOP_ROW_BYTES);
    int fits = edge_loop_copy_pose(item + SPU_EMESH_ITEM_BYTES, vm_base + pose_ea + entry->pose_offset[0], entry->pose_bytes[0]);
    if (entry->pose_bytes[1]) {
        const int second = edge_loop_copy_pose(item + SPU_EMESH_ITEM_BYTES + entry->pose_bytes[0],
                                               vm_base + pose_ea + entry->pose_offset[1], entry->pose_bytes[1]);
        if (!EDGE_LOOP_MUTATED(10)) fits &= second;
    }
    spu_edge_bones_abandon(generation);
    if (!fits) return SPU_EMESH_POSE_EXPONENT;

    const uint32_t vertex_ea = cursor + entry->vertex_delta, index_ea = cursor + entry->index_delta;
    uint32_t hole[SPU_EMESH_HOLE_WORDS];
    const uint32_t words = edge_loop_patched_hole(s, entry, cursor, wrapped, hole);
    if (dry) {
        dry->entry = entry;
        memcpy(dry->record, record, SPU_EMESH_RECORD_BYTES);
        dry->item_word = item_word;
        dry->generation = generation;
        dry->hole_words = words;
        memcpy(dry->hole, hole, 4u * words);
        dry->wrapped = (uint32_t)wrapped;
        dry->cursor_before = s->cursor;
        dry->cursor_after = cursor + entry->ring_bytes;
        dry->vertex_ea = vertex_ea;
        dry->index_ea = index_ea;
        spu_emesh_mark_used(entry, generation);
        return SPU_EMESH_OK;
    }

    const spu_emesh_stamp vertex_stamp = spu_emesh_vertex_stamp(vertex_ea, item_word, generation, entry->slot, entry->serial);
    const spu_emesh_stamp index_stamp = spu_emesh_index_stamp(index_ea, entry->slot, entry->index_count, entry->serial);
    memcpy(vm_base + vertex_ea, &vertex_stamp, sizeof vertex_stamp);
    memcpy(vm_base + index_ea, &index_stamp, sizeof index_stamp);
    edge_loop_note_write(cursor, entry->ring_bytes);
    eix_host_write(cursor, entry->ring_bytes);
    spu_emesh_mark_used(entry, generation);
    /* the command reader waits on word 0, a jump to itself: it goes in last */
    edge_loop_fence_release();
#if EDGE_NATIVE_LOOP_MUTATION == 1
    __atomic_store_n((uint32_t*)(vm_base + hole_ea), hole[0], __ATOMIC_RELEASE);
    usleep(2000);
    memcpy(vm_base + hole_ea + 4, hole + 1, 4u * (words - 1));
#else
    memcpy(vm_base + hole_ea + 4, hole + 1, 4u * (words - 1));
    __atomic_store_n((uint32_t*)(vm_base + hole_ea), hole[0], __ATOMIC_RELEASE);
#endif
    edge_loop_note_write(hole_ea, 4u * words);

    s->cursor = cursor + entry->ring_bytes;
    s->native_segments++;
    spu_emesh_count(SPU_EMESH_C_NATIVE, 1);
    spu_emesh_count(SPU_EMESH_C_ITEM_BYTES, item_bytes);
    if (wrapped) spu_emesh_count(SPU_EMESH_C_WRAPS, 1);
    return SPU_EMESH_OK;
}

/* acquire and current together: the referenced entry, or NULL and the reason */
static spu_emesh_entry* edge_loop_entry(const uint8_t* record, spu_emesh_verdict* why)
{
    const spu_emesh_key key = spu_emesh_key_of(record);
    spu_emesh_entry* entry = spu_emesh_acquire(&key, why);
    if (!entry) return NULL;
    *why = spu_emesh_current(entry);
    if (*why == SPU_EMESH_OK) return entry;
    spu_emesh_release(entry);
    return NULL;
}

static void edge_loop_store_limit(spu_context* ctx, const EdgeLoop* s, uint32_t limit)
{
    edge_loop_store_be32(ctx->ls + s->param_ls + EDGE_LOOP_PARAM_LIMIT, limit);
}

/* `beside`: a referenced entry whose native result is to be built for the comparison, or NULL */
static int edge_loop_hand_over(spu_context* ctx, EdgeLoop* s, const uint8_t* record, spu_emesh_verdict refusal, spu_emesh_entry* beside)
{
    if (!EDGE_LOOP_MUTATED(8)) edge_loop_ring_store(ctx, s);
    memcpy(ctx->ls + s->record_ls, record, SPU_EMESH_RECORD_BYTES);

    if (beside) {
        const spu_emesh_verdict why = edge_loop_emit(s, beside, record, &s->dry);
        if (why == SPU_EMESH_OK) {
            s->dry_built = 1;
            s->dry_serial = beside->serial;
        }
        /* no reference across the lifted segment: a job that halts in it would never give it back */
        spu_emesh_release(beside);
        if (refusal == SPU_EMESH_OK) refusal = why;
    }

    /* the lifted loop may stop on time after this segment: no time limit while another record waits behind it */
    edge_loop_store_limit(ctx, s, s->claimed_next < s->claimed_count && !EDGE_LOOP_MUTATED(4) ? 0 : s->limit);

    spu_emesh_handover handover;
    memcpy(handover.record, record, SPU_EMESH_RECORD_BYTES);
    handover.ring_start = s->start;
    handover.ring_io_start = s->io_start;
    handover.ring_end = s->end;
    handover.cursor_before = s->cursor;
    spu_emesh_learn_open(&handover);

    s->segment_pending = 1;
    s->lifted_segments++;
    spu_emesh_count(SPU_EMESH_C_LIFTED, 1);
    if (refusal != SPU_EMESH_OK) spu_emesh_count(SPU_EMESH_C_REFUSED + refusal, 1);
    edge_loop_set_register(ctx, 84, edge_loop_room(s));
    edge_loop_set_register(ctx, 3, 1);
    return 1;
}

/* A claimed record's turn: 1 = emitted natively. Otherwise *why, and in *beside the entry to compare with, if any. */
static int edge_loop_try_native(EdgeLoop* s, const uint8_t* record, spu_emesh_verdict* why, spu_emesh_entry** beside)
{
    *beside = NULL;
    *why = SPU_EMESH_OK;
    spu_emesh_entry* entry = edge_loop_entry(record, why);
    if (!entry) return 0;
    const int checking = s->mode == SPU_EMESH_CHECK;
    const int due = (checking && s->check_period <= 1) || (s->check_period && ++t_edge_loop_candidates % s->check_period == 0);
    if (checking || due) {
        if (!checking) *why = SPU_EMESH_SAMPLED;
        if (due) *beside = entry;
        else spu_emesh_release(entry);
        return 0;
    }
    *why = edge_loop_emit(s, entry, record, NULL);
    if (!EDGE_LOOP_MUTATED(11) || *why == SPU_EMESH_OK) spu_emesh_release(entry);
    return *why == SPU_EMESH_OK;
}

#if EDGE_NATIVE_LOOP_MUTATION == 12
static void edge_loop_emit_behind(EdgeLoop* s)
{
    unsigned kept = s->claimed_next;
    for (unsigned i = s->claimed_next; i < s->claimed_count; i++) {
        spu_emesh_verdict why;
        spu_emesh_entry* beside;
        if (edge_loop_try_native(s, s->claimed[i], &why, &beside)) continue;
        if (beside) spu_emesh_release(beside);
        memmove(s->claimed[kept++], s->claimed[i], SPU_EMESH_RECORD_BYTES);
    }
    s->claimed_count = kept;
}
#endif

/* Takes the waiting records in list order. 1 = one was handed over (the ones behind it wait), 0 = all were emitted. */
static int edge_loop_emit_claimed(spu_context* ctx, EdgeLoop* s)
{
    while (s->claimed_next < s->claimed_count) {
        const uint8_t* record = s->claimed[s->claimed_next++];
        spu_emesh_verdict why;
        spu_emesh_entry* beside;
        if (edge_loop_try_native(s, record, &why, &beside)) continue;
#if EDGE_NATIVE_LOOP_MUTATION == 12
        uint8_t handed[SPU_EMESH_RECORD_BYTES];
        memcpy(handed, record, sizeof handed);
        record = handed;
        edge_loop_emit_behind(s);
#endif
        return edge_loop_hand_over(ctx, s, record, why, beside);
    }
    edge_loop_store_limit(ctx, s, s->limit);
    return 0;
}

static void edge_loop_finish_pending(EdgeLoop* s)
{
    if (!s->segment_pending) return;
    s->segment_pending = 0;
    edge_loop_ring_load(s);
    if (s->dry_built) {
        if (spu_emesh_retake(s->dry.entry, s->dry_serial)) {
            spu_emesh_compare(&s->dry, s->cursor);
            spu_emesh_release(s->dry.entry);
        }
        s->dry_built = 0;
    }
    spu_emesh_learn_close(s->cursor);
}

static int edge_loop_no_record(spu_context* ctx, EdgeLoop* s, spu_emesh_counter how)
{
    edge_loop_ring_store(ctx, s);
    if (how != SPU_EMESH_C_STOP_LIST && !EDGE_LOOP_MUTATED(3)) spu_native_atomic_add32(ctx, s->stop_ea, 1);
    spu_emesh_count(how, 1);
    edge_loop_set_register(ctx, 3, 0);
    return 1;
}

/* 0x5428(r3 parameter block, r4 record destination) */
static int edge_loop_claim(spu_context* ctx)
{
    EdgeLoop* s = &t_edge_loop;
    if (s->ctx != ctx) return 0;
    if (!s->set_up && !edge_loop_set_up(ctx, s)) {
        s->ctx = NULL;
        return 0;
    }
    s->record_ls = ctx->gpr[4]._u32[0] & SPU_LS_MASK & ~15u;
    edge_loop_finish_pending(s);

    /* the lifted loop has just tested the time, unless records were waiting: then it had no limit */
    for (int emitted_a_batch = 0;;) {
        if (s->claimed_next < s->claimed_count) {
            if (edge_loop_emit_claimed(ctx, s)) return 1;
            emitted_a_batch = 1;
        }
        const uint32_t room = edge_loop_room(s);
        if (emitted_a_batch && s->limit && !EDGE_LOOP_MUTATED(2)) {
            const uint32_t elapsed = ~EDGE_LOOP_DECREMENTER(ctx) - ctx->gpr[96]._u32[0];
            if (elapsed >= s->limit) return edge_loop_no_record(ctx, s, SPU_EMESH_C_STOP_TIME);
        }
        uint32_t want = room / SPU_EMESH_SEGMENT_RING_BYTES;
        if (want > s->batch || EDGE_LOOP_MUTATED(9)) want = s->batch;
        if (s->mode == SPU_EMESH_CHECK && want > 1) want = 1;
        if (!want) return edge_loop_no_record(ctx, s, SPU_EMESH_C_STOP_RING);

        s->claimed_next = 0;
        s->claimed_count = edge_loop_take(ctx, s, want, s->claimed);
        if (!s->claimed_count) return edge_loop_no_record(ctx, s, SPU_EMESH_C_STOP_LIST);
    }
}

static void edge_loop_count_job(const EdgeLoop* s)
{
    const uint32_t segments = s->native_segments + s->lifted_segments;
    if (!segments) return;
    spu_emesh_count(SPU_EMESH_C_JOBS, 1);
    if (!s->cpu_sampled) return;
    const uint64_t ns = edge254_native_cpu_ns() - s->cpu_start;
    spu_emesh_count(s->lifted_segments ? SPU_EMESH_C_CPU_MIXED_NS : SPU_EMESH_C_CPU_NS, ns);
    spu_emesh_count(s->lifted_segments ? SPU_EMESH_C_CPU_MIXED_SEGMENTS : SPU_EMESH_C_CPU_SEGMENTS, segments);
}

/* 0x61D8: 1 = enter the loop again */
static int edge_loop_job_end(spu_context* ctx)
{
    EdgeLoop* s = &t_edge_loop;
    if (s->ctx != ctx) return 0;
    edge_loop_finish_pending(s);
    if (s->claimed_next < s->claimed_count && !EDGE_LOOP_MUTATED(5)) {
        spu_emesh_count(SPU_EMESH_C_RESUMED, 1);
        uint32_t room;
        while ((room = edge_loop_room(s)) < SPU_EMESH_SEGMENT_RING_BYTES && !__atomic_load_n(&ctx->stop_request, __ATOMIC_RELAXED))
            sched_yield();
        if (room >= SPU_EMESH_SEGMENT_RING_BYTES) {
            edge_loop_set_register(ctx, 84, room);
            return 1;
        }
    }
    edge_loop_count_job(s);
    s->ctx = NULL;
    return 0;
}

/* 0x5FD0: resets the thread's job state and always lets the lifted start run */
static int edge_loop_job_start(spu_context* ctx)
{
    EdgeLoop* s = &t_edge_loop;
    /* a job that halted never reached its end */
    spu_emesh_learn_drop();
    memset(s, 0, sizeof *s);
    spu_emesh_audit_step();
    if (!spu_emesh_active() || !edge_cull_trim_off()) return 0;
    const spu_emesh_settings* settings = spu_emesh_get_settings();
    s->ctx = ctx;
    s->mode = settings->mode;
    s->check_period = settings->check_period;
    s->batch = settings->batch < 1 ? 1 : settings->batch > SPU_EMESH_MAX_BATCH ? SPU_EMESH_MAX_BATCH : settings->batch;
    s->cpu_sampled = (t_edge_loop_jobs++ & EDGE_LOOP_CPU_SAMPLE_MASK) == 0;
    if (s->cpu_sampled) s->cpu_start = edge254_native_cpu_ns();
    return 0;
}

static void edge_loop_register(int image_id)
{
    edge_native_check_register();
    if (spu_emesh_configure_from_env() == SPU_EMESH_OFF) return;
    int reset_and_resume = spu_native_register(image_id, EDGE_LOOP_START_ENTRY, edge_loop_job_start) == 0;
    reset_and_resume &= spu_native_register(image_id, EDGE_LOOP_END_ENTRY, edge_loop_job_end) == 0;
    /* without both, a claim could leave a record unfinished */
    if (reset_and_resume) spu_native_register(image_id, EDGE_LOOP_CLAIM_ENTRY, edge_loop_claim);
}
#endif
