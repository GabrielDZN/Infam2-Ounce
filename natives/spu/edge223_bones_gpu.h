/* edge223_bones_gpu.h (PS3_EDGE_BONES_GPU): the SPU side of the shared bone palette of the Edge job (image 223).
 *
 * The job fetches a segment's bone matrices from guest memory, one or two runs of 48-byte 3x4 matrices, and 0x5490 subtracts a
 * rest translation (three floats in the part's record) from the w word of each matrix row, in place. The deferred segment then
 * needs the palette on the GPU. Writing it per segment costs 5 KB of write-combined ring memory on average; the runs repeat
 * between segments of one skeleton, and the subtraction is cheap on the GPU.
 *
 *   PS3_EDGE_BONES_GPU
 *     0  off (default): no capture, no hooks of any cost, the ring items are as before.
 *     1  on: 0x5490's input palette is captured before the transform, the runs it came from are linked into a per-frame pool in
 *        the ring (spu_edge_bones.h) and an item carries a descriptor of the runs and the rest translation in place of the
 *        palette. The CPU keeps computing the transformed palette as before: everything that reads the LS is unchanged.
 *     2  check: items are published exactly as in mode 0. The same capture and linking run, and the palette the descriptor
 *        would give (this file's model of the GPU formula over the pool's bytes) is compared word for word with the palette
 *        0x5490 left in the LS. A difference is counted and the first few are printed.
 *
 * The formula the shader evaluates for the w word of each row is the SPU's fs(w, rest) where both operands are below 2^126 in
 * magnitude: denormal operands count as zero, the difference rounds toward zero, a denormal or zero result is +0. A palette
 * that leaves that range is not linked (the CPU's per-segment copy is used). */
#ifndef EDGE223_BONES_GPU_H
#define EDGE223_BONES_GPU_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "spu_edge_bones.h"
#include "edge223_weights.h"
#include "edge223_copy.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"

typedef struct {
    int linked;                 /* the pool holds the runs of the palette of this item (set at the deferral) */
    int active;                 /* this publication writes the descriptor (set at the publication) */
    uint32_t generation;        /* the ring region of the runs */
    uint32_t descriptor[EDGE_BONES_DESCRIPTOR_WORDS];
} EdgeBonesItem;

enum { EDGE_BONES_SAMPLE_MASK = 15, EDGE_BONES_FLUSH_EVERY = 64, EDGE_BONES_SAMPLED_MATRICES = 3, EDGE_BONES_REPORT_MISMATCHES = 4 };
enum { EDGE_BONES_INFLUENCES = 4, EDGE_BONES_SLOT_BYTES = 2, EDGE_BONES_MULTI_BYTES = EDGE_BONES_INFLUENCES * EDGE_BONES_SLOT_BYTES };   /* a vertex's [weight, index] pairs */
enum { EDGE_BONES_EXPONENT_MASK = 0x7F800000u, EDGE_BONES_SIGN = 0x80000000u, EDGE_BONES_MAGNITUDE = 0x7FFFFFFFu };

static int g_edge_bones_mode;
static spu_edge_get_log* (*edge_bones_get_log_fn)(void);

static inline uint32_t edge_bones_be32(const uint8_t* p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static inline void edge_bones_store_be32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static inline unsigned edge_bones_leading_bit(uint64_t v) { return 63u - (unsigned)__builtin_clzll(v); }

/* a - b of the SPU's single precision words in the range the pool admits; the same bits the shader's palette function makes */
static uint32_t edge_bones_subtract(uint32_t minuend, uint32_t subtrahend)
{
    const uint32_t a = (minuend & EDGE_BONES_EXPONENT_MASK) ? minuend : 0u;
    const uint32_t b = (subtrahend & EDGE_BONES_EXPONENT_MASK) ? (subtrahend ^ EDGE_BONES_SIGN) : 0u;
    if (!a) return b;
    if (!b) return a;
    const int equal_signs = !((a ^ b) & EDGE_BONES_SIGN);
    const uint32_t larger = (b & EDGE_BONES_MAGNITUDE) > (a & EDGE_BONES_MAGNITUDE) ? b : a;
    const uint32_t smaller = larger == a ? b : a;
    const int shift = (int)((larger >> 23) & 0xFF) - (int)((smaller >> 23) & 0xFF);
    uint64_t big = (uint64_t)((larger & 0x7FFFFFu) | 0x800000u) << 32;
    uint64_t small = (uint64_t)((smaller & 0x7FFFFFu) | 0x800000u) << 32;
    uint64_t lost = 0;
    if (shift >= 64) { lost = small != 0; small = 0; }
    else if (shift) { lost = (small & ((UINT64_C(1) << shift) - 1u)) != 0; small >>= shift; }
    int exponent = (int)((larger >> 23) & 0xFF);
    uint64_t magnitude;
    if (equal_signs) {
        magnitude = big + small;
        if (magnitude >> 56) { magnitude >>= 1; exponent++; }
        return (larger & EDGE_BONES_SIGN) | ((uint32_t)exponent << 23) | ((uint32_t)(magnitude >> 32) & 0x7FFFFFu);
    }
    magnitude = big - small - lost;
    if (!magnitude) return 0u;
    const unsigned top = edge_bones_leading_bit(magnitude);
    exponent -= 55 - (int)top;
    if (exponent <= 0) return 0u;
    const uint64_t mantissa = top >= 23u ? magnitude >> (top - 23u) : magnitude << (23u - top);
    return (larger & EDGE_BONES_SIGN) | ((uint32_t)exponent << 23) | ((uint32_t)mantissa & 0x7FFFFFu);
}

/* spu_rotqby(read128(quad_address), rotate)._u32[0] on a local store of 256 KB */
static inline uint32_t edge_bones_rotated_word(const uint8_t* ls, uint32_t quad_address, uint32_t rotate)
{
    const uint8_t* quad = ls + (quad_address & 0x3FFF0u);
    const unsigned r = rotate & 15u;
    const uint8_t word[4] = { quad[r], quad[(r + 1) & 15u], quad[(r + 2) & 15u], quad[(r + 3) & 15u] };
    return edge_bones_be32(word);
}

typedef struct { uint32_t palette, record, pose, matrices, rest[3]; } EdgeBonesGeometry;

/* what 0x5490 reads: the segment's descriptor (argument5) and the table of palette sizes (argument4). 0 = a layout the
 * transform's loops would not walk the way this model does */
static int edge_bones_geometry(const uint8_t* ls, uint32_t argument4, uint32_t argument5, EdgeBonesGeometry* g)
{
    g->palette = edge_bones_rotated_word(ls, argument5 + 12u, argument5 + 12u);
    g->record = edge_bones_rotated_word(ls, argument5 + 28u, argument5 + 28u);
    g->pose = edge_bones_rotated_word(ls, argument5 + 0x20u, argument5);
    const uint8_t* sizes = ls + ((argument4 + 0x30u) & 0x3FFF0u);
    const uint32_t bytes = ((uint32_t)sizes[6] << 8 | sizes[7]) + ((uint32_t)sizes[8] << 8 | sizes[9]);
    g->matrices = (uint32_t)(((uint64_t)bytes * 0xAAAAAAABull) >> 37);
    for (unsigned i = 0; i < 3; i++) {
        const uint32_t address = g->record + EDGE_BONES_REST_FIRST_OFFSET + 4u * i;
        g->rest[i] = edge_bones_rotated_word(ls, address, address);
    }
    return !(g->palette & 15u) && !(g->record & 3u) && (uint64_t)g->palette + EDGE_BONES_MATRIX_BYTES * (uint64_t)g->matrices <= 0x40000u;
}

typedef struct { uint32_t first, matrices, ea; } EdgeBonesPiece;
typedef struct {
    int valid;
    uint32_t palette, matrices, rest[3];
    unsigned piece_count;
    EdgeBonesPiece piece[EDGE_BONES_MAX_PIECES];
    uint8_t raw[EDGE_BONES_MAX_MATRICES * EDGE_BONES_MATRIX_BYTES];
} EdgeBonesCapture;
static _Thread_local EdgeBonesCapture t_edge_bones;
static _Thread_local uint64_t t_edge_bones_delta[EDGE_BONES_STAT_COUNT];
static _Thread_local unsigned t_edge_bones_pending;
static _Thread_local unsigned t_edge_bones_serial;
static _Thread_local unsigned t_edge_bones_mismatches_printed;

static inline void edge_bones_flush(void)
{
    spu_edge_bones_stats_add(t_edge_bones_delta);
    memset(t_edge_bones_delta, 0, sizeof t_edge_bones_delta);
    t_edge_bones_pending = 0;
}
static inline void edge_bones_count(unsigned stat, uint64_t amount) { t_edge_bones_delta[stat] += amount; }
static inline uint64_t edge_bones_now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* The pieces of the palette [palette, palette + 48 * matrices) of the LS by the thread's recent GETs, newest wins. */
static int edge_bones_resolve_pieces(const spu_edge_get_log* log, uint32_t palette, uint32_t matrices, EdgeBonesCapture* c)
{
    int8_t owner[EDGE_BONES_MAX_MATRICES];
    memset(owner, -1, matrices);
    uint32_t unresolved = matrices;
    const uint32_t newest = log->count, oldest = newest > SPU_EDGE_GET_LOG_ENTRIES ? newest - SPU_EDGE_GET_LOG_ENTRIES : 0u;
    for (uint32_t i = newest; i > oldest && unresolved; i--) {
        const spu_edge_get_record* r = &log->record[(i - 1u) % SPU_EDGE_GET_LOG_ENTRIES];
        const uint64_t lo = r->local_address, hi = lo + r->bytes;
        if (hi <= palette || lo >= palette + (uint64_t)EDGE_BONES_MATRIX_BYTES * matrices) continue;
        const uint32_t first = lo > palette ? (uint32_t)((lo - palette + EDGE_BONES_MATRIX_BYTES - 1u) / EDGE_BONES_MATRIX_BYTES) : 0u;
        const uint32_t end = hi - palette >= (uint64_t)EDGE_BONES_MATRIX_BYTES * matrices ? matrices
                                                                                       : (uint32_t)((hi - palette) / EDGE_BONES_MATRIX_BYTES);
        for (uint32_t m = first; m < end; m++)
            if (owner[m] < 0) { owner[m] = (int8_t)((i - 1u) % SPU_EDGE_GET_LOG_ENTRIES); unresolved--; }
    }
    if (unresolved) return 0;
    c->piece_count = 0;
    for (uint32_t m = 0; m < matrices; m++) {
        const spu_edge_get_record* r = &log->record[owner[m]];
        const uint32_t ea = r->effective_address + (palette + EDGE_BONES_MATRIX_BYTES * m - r->local_address);
        EdgeBonesPiece* last = c->piece_count ? &c->piece[c->piece_count - 1u] : NULL;
        if (last && last->ea + EDGE_BONES_MATRIX_BYTES * last->matrices == ea) { last->matrices++; continue; }
        if (c->piece_count == EDGE_BONES_MAX_PIECES || (ea & 15u)) return 0;
        c->piece[c->piece_count++] = (EdgeBonesPiece){ m, 1u, ea };
    }
    return 1;
}

/* before 0x5490: the palette as the job fetched it, its rest translation and the runs it came from. Mode 1 and 2 only. */
static void edge_bones_capture(spu_context* ctx, u128 argument4, u128 argument5)
{
    EdgeBonesCapture* c = &t_edge_bones;
    c->valid = 0;
    const uint8_t* ls = SPU_LS_BASE(ctx);
    EdgeBonesGeometry g;
    edge_bones_count(EDGE_BONES_STAT_SEGMENTS, 1);
    if (!edge_bones_geometry(ls, argument4._u32[0], argument5._u32[0], &g)) { edge_bones_count(EDGE_BONES_STAT_GEOMETRY, 1); return; }
    if (g.pose) { edge_bones_count(EDGE_BONES_STAT_POSE, 1); return; }
    if (!g.matrices) { edge_bones_count(EDGE_BONES_STAT_GEOMETRY, 1); return; }
    for (unsigned i = 0; i < 3; i++)
        if (((g.rest[i] >> 23) & 0xFFu) > EDGE_BONES_MAX_EXPONENT) { edge_bones_count(EDGE_BONES_STAT_EXPONENT, 1); return; }
    const uint32_t kept = g.matrices < EDGE_BONES_MAX_MATRICES ? g.matrices : EDGE_BONES_MAX_MATRICES;
    spu_edge_get_log* log = edge_bones_get_log_fn ? edge_bones_get_log_fn() : NULL;
    if (!log || !edge_bones_resolve_pieces(log, g.palette, kept, c)) { edge_bones_count(EDGE_BONES_STAT_PIECES, 1); return; }
    edge_copy_span(c->raw, ls + g.palette, (size_t)EDGE_BONES_MATRIX_BYTES * kept);
    c->palette = g.palette; c->matrices = kept;
    memcpy(c->rest, g.rest, sizeof c->rest);
    c->valid = 1;
}

/* the palette matrix the deferral finds, from the matrix the job fetched: the translation words minus the rest translation (0x5490),
 * the 3x3 part repacked so that out[row][column] = in[column][(column + row) % 3] (the skinning kernel's A, B and C) */
static void edge_bones_model_matrix(uint8_t out[EDGE_BONES_MATRIX_BYTES], const uint8_t in[EDGE_BONES_MATRIX_BYTES], const uint32_t rest[3])
{
    for (unsigned row = 0; row < EDGE_BONES_ROWS; row++) {
        for (unsigned column = 0; column < EDGE_BONES_ROWS; column++)
            memcpy(out + 4u * (EDGE_BONES_ROW_WORDS * row + column),
                   in + 4u * (EDGE_BONES_ROW_WORDS * column + (column + row) % EDGE_BONES_ROWS), 4);
        const unsigned translation = EDGE_BONES_ROW_WORDS * row + EDGE_BONES_TRANSLATION_WORD;
        edge_bones_store_be32(out + 4u * translation, edge_bones_subtract(edge_bones_be32(in + 4u * translation), rest[row]));
    }
}
static int edge_bones_matrix_matches(const uint8_t raw[EDGE_BONES_MATRIX_BYTES], const uint32_t rest[3], const uint8_t final_matrix[EDGE_BONES_MATRIX_BYTES])
{
    uint8_t model[EDGE_BONES_MATRIX_BYTES];
    edge_bones_model_matrix(model, raw, rest);
    return !memcmp(model, final_matrix, EDGE_BONES_MATRIX_BYTES);
}

/* the palette the shader gathers from a descriptor: `ring` holds the runs at the descriptor's word offsets (each is read once, as a block:
 * the ring is uncached memory) */
static void edge_bones_expand_palette(uint8_t* out, const uint8_t* ring, const uint32_t descriptor[EDGE_BONES_DESCRIPTOR_WORDS])
{
    const uint32_t rest[3] = { descriptor[5], descriptor[6], descriptor[7] };
    const uint32_t counts[2] = { descriptor[1], descriptor[3] }, offsets[2] = { descriptor[2], descriptor[4] };
    uint8_t run[EDGE_BONES_MAX_MATRICES * EDGE_BONES_MATRIX_BYTES];
    for (unsigned piece = 0; piece < 2; piece++) {
        memcpy(run, ring + 4ull * offsets[piece], (size_t)EDGE_BONES_MATRIX_BYTES * counts[piece]);
        for (uint32_t m = 0; m < counts[piece]; m++, out += EDGE_BONES_MATRIX_BYTES)
            edge_bones_model_matrix(out, run + (size_t)EDGE_BONES_MATRIX_BYTES * m, rest);
    }
}

/* the highest palette index plus one that any drawn vertex (below numv; the padding vertexes are never drawn) weighs: a matrix at or past it is never fetched */
static uint32_t edge_bones_reach(const uint8_t* bone_bytes, uint32_t drawn_vertices, int multi)
{
    uint32_t reach = 0;
    if (!multi) {
        for (uint32_t v = 0; v < drawn_vertices; v++) if (bone_bytes[v] + 1u > reach) reach = bone_bytes[v] + 1u;
        return reach;
    }
    return edge_weight_reach(bone_bytes, drawn_vertices);
}

/* the first differing word of two palettes, for the log */
static uint32_t edge_bones_first_difference(const uint8_t* a, const uint8_t* b)
{
    uint32_t at = 0;
    while (!memcmp(a + at, b + at, 4)) at += 4;
    return at;
}

/* three matrices of the model against the palette the job left: what a stale capture or a changed job would break first */
static int edge_bones_samples_match(const EdgeBonesCapture* c, const uint8_t* final_palette, uint32_t matrices)
{
    const uint32_t probe[EDGE_BONES_SAMPLED_MATRICES] = { 0u, matrices / 2u, matrices - 1u };
    for (unsigned i = 0; i < EDGE_BONES_SAMPLED_MATRICES; i++) {
        const uint8_t* actual = final_palette + (size_t)EDGE_BONES_MATRIX_BYTES * probe[i];
        if (edge_bones_matrix_matches(c->raw + (size_t)EDGE_BONES_MATRIX_BYTES * probe[i], c->rest, actual)) continue;
        edge_bones_count(EDGE_BONES_STAT_MISMATCH_PALETTE, 1);
        if (t_edge_bones_mismatches_printed++ < EDGE_BONES_REPORT_MISMATCHES) {
            uint8_t model[EDGE_BONES_MATRIX_BYTES];
            edge_bones_model_matrix(model, c->raw + (size_t)EDGE_BONES_MATRIX_BYTES * probe[i], c->rest);
            const uint32_t at = edge_bones_first_difference(model, actual);
            fprintf(stderr, "[edge-bones] palette matrix %u of %u differs from the model at word %u: model %08X, palette %08X\n",
                    probe[i], matrices, at / 4u, edge_bones_be32(model + at), edge_bones_be32(actual + at));
        }
        return 0;
    }
    return 1;
}

/* check mode: every matrix of the capture through the model, against the palette the job left */
static int edge_bones_capture_matches(const EdgeBonesCapture* c, const uint8_t* final_palette, uint32_t matrices)
{
    uint8_t model[EDGE_BONES_MAX_MATRICES * EDGE_BONES_MATRIX_BYTES];
    for (uint32_t m = 0; m < matrices; m++)
        edge_bones_model_matrix(model + (size_t)EDGE_BONES_MATRIX_BYTES * m, c->raw + (size_t)EDGE_BONES_MATRIX_BYTES * m, c->rest);
    edge_bones_count(EDGE_BONES_STAT_CHECKED, 1);
    if (!memcmp(model, final_palette, (size_t)EDGE_BONES_MATRIX_BYTES * matrices)) return 1;
    edge_bones_count(EDGE_BONES_STAT_CHECK_MISMATCH, 1);
    if (t_edge_bones_mismatches_printed++ < EDGE_BONES_REPORT_MISMATCHES) {
        const uint32_t at = edge_bones_first_difference(model, final_palette);
        fprintf(stderr, "[edge-bones] check: capture model differs from the palette at byte %u of %u matrices (rest %08X %08X %08X): model %08X, palette %08X\n",
                at, matrices, c->rest[0], c->rest[1], c->rest[2], edge_bones_be32(model + at), edge_bones_be32(final_palette + at));
    }
    return 0;
}

/* check mode: what the shader would gather, the pool's cached bytes of each run and the descriptor's rest translation, against the palette */
static void edge_bones_check_pool(const spu_edge_bones_link* link, unsigned count, const uint32_t rest[3], const uint8_t* final_palette, uint32_t matrices)
{
    uint8_t gathered[EDGE_BONES_MAX_MATRICES * EDGE_BONES_MATRIX_BYTES];
    uint8_t* out = gathered;
    for (unsigned i = 0; i < count; i++)
        for (uint32_t m = 0; m < link->matrices[i]; m++, out += EDGE_BONES_MATRIX_BYTES)
            edge_bones_model_matrix(out, link->shadow[i] + (size_t)EDGE_BONES_MATRIX_BYTES * m, rest);
    edge_bones_count(EDGE_BONES_STAT_POOL_CHECKED, 1);
    if (!memcmp(gathered, final_palette, (size_t)EDGE_BONES_MATRIX_BYTES * matrices)) return;
    edge_bones_count(EDGE_BONES_STAT_POOL_CHECK_MISMATCH, 1);
    if (t_edge_bones_mismatches_printed++ < EDGE_BONES_REPORT_MISMATCHES) {
        const uint32_t at = edge_bones_first_difference(gathered, final_palette);
        fprintf(stderr, "[edge-bones] check: pool palette differs at byte %u of %u matrices (pieces %u, rest %08X %08X %08X): descriptor model %08X, palette %08X\n",
                at, matrices, count, rest[0], rest[1], rest[2], edge_bones_be32(gathered + at), edge_bones_be32(final_palette + at));
    }
}

static unsigned edge_bones_refusal_stat(unsigned reason)
{
    switch (reason) {
    case EDGE_BONES_RANGE: return EDGE_BONES_STAT_EXPONENT;
    case EDGE_BONES_RING_FULL: return EDGE_BONES_STAT_REFUSED_FULL;
    case EDGE_BONES_TABLE_FULL: return EDGE_BONES_STAT_REFUSED_TABLE;
    case EDGE_BONES_BUSY: return EDGE_BONES_STAT_REFUSED_BUSY;
    default: return EDGE_BONES_STAT_REFUSED_NO_RING;
    }
}

/* the pieces of the capture that the first `matrices` matrices cover */
static unsigned edge_bones_pieces_of(const EdgeBonesCapture* c, uint32_t matrices, spu_edge_bones_piece pieces[EDGE_BONES_MAX_PIECES])
{
    unsigned count = 0;
    for (unsigned i = 0; i < c->piece_count && c->piece[i].first < matrices; i++) {
        const uint32_t take = c->piece[i].first + c->piece[i].matrices <= matrices ? c->piece[i].matrices : matrices - c->piece[i].first;
        pieces[count++] = (spu_edge_bones_piece){ c->piece[i].ea, EDGE_BONES_MATRIX_BYTES * take, c->raw + (size_t)EDGE_BONES_MATRIX_BYTES * c->piece[i].first };
    }
    return count;
}

/* at the deferral, with the palette (`final_palette`, `used` matrices) and the bone bytes the item carries: link the pool, remember the descriptor */
static void edge_bones_prepare_item(EdgeBonesItem* item, uint32_t palette_address, uint32_t used, const uint8_t* final_palette,
                                    const uint8_t* bone_bytes, uint32_t drawn_vertices, int multi)
{
    EdgeBonesCapture* c = &t_edge_bones;
    const int sampled = !(++t_edge_bones_serial & EDGE_BONES_SAMPLE_MASK);
    const uint64_t started = sampled ? edge_bones_now_ns() : 0;
    item->linked = 0; item->active = 0;
    const int valid = c->valid;
    c->valid = 0;
    if (!valid) { edge_bones_count(EDGE_BONES_STAT_NO_CAPTURE, 1); goto done; }
    if (c->palette != palette_address || !used || used > EDGE_BONES_MAX_MATRICES) { edge_bones_count(EDGE_BONES_STAT_RANGE, 1); goto done; }
    uint32_t matrices = used;
    if (used > c->matrices) {
        if (edge_bones_reach(bone_bytes, drawn_vertices, multi) > c->matrices) {
            edge_bones_count(EDGE_BONES_STAT_REACH, 1);
            goto done;
        }
        matrices = c->matrices;
        edge_bones_count(EDGE_BONES_STAT_TRUNCATED, 1);
    }
    if (g_edge_bones_mode == EDGE_BONES_CHECK ? !edge_bones_capture_matches(c, final_palette, matrices) : !edge_bones_samples_match(c, final_palette, matrices))
        goto done;
    {
        spu_edge_bones_piece pieces[EDGE_BONES_MAX_PIECES];
        const unsigned count = edge_bones_pieces_of(c, matrices, pieces);
        spu_edge_bones_link link;
        spu_edge_bones_outcome outcome;
        const int linked = spu_edge_bones_link_pieces(pieces, count, &link, &outcome);
        edge_bones_count(EDGE_BONES_STAT_PIECE_HITS, outcome.hits);
        edge_bones_count(EDGE_BONES_STAT_PIECE_INSERTS, outcome.inserts);
        edge_bones_count(EDGE_BONES_STAT_BYTES_INSERTED, outcome.bytes_inserted);
        edge_bones_count(EDGE_BONES_STAT_CONTENT_MISSES, outcome.content_misses);
        edge_bones_count(EDGE_BONES_STAT_SHADOW_MISMATCH, outcome.ring_mismatches);
        if (!linked) { edge_bones_count(edge_bones_refusal_stat(outcome.reason), 1); goto done; }
        memset(item->descriptor, 0, sizeof item->descriptor);
        item->descriptor[0] = EDGE_BONES_DESCRIPTOR_MAGIC;
        for (unsigned i = 0; i < count; i++) {
            item->descriptor[1 + 2 * i] = link.matrices[i];
            item->descriptor[2 + 2 * i] = link.word_offset[i];
        }
        memcpy(item->descriptor + 5, c->rest, sizeof c->rest);
        item->generation = link.generation;
        item->linked = 1;
        edge_bones_count(EDGE_BONES_STAT_LINKED, 1);
        edge_bones_count(EDGE_BONES_STAT_BYTES_REFERENCED, (uint64_t)EDGE_BONES_MATRIX_BYTES * matrices);
        if (g_edge_bones_mode == EDGE_BONES_CHECK) edge_bones_check_pool(&link, count, c->rest, final_palette, matrices);
    }
done:
    if (sampled) {
        edge_bones_count(EDGE_BONES_STAT_SAMPLED_NS, edge_bones_now_ns() - started);
        edge_bones_count(EDGE_BONES_STAT_SAMPLES, 1);
    }
    if (++t_edge_bones_pending >= EDGE_BONES_FLUSH_EVERY) edge_bones_flush();
}

static inline void edge_bones_count_published(uint32_t matrices)
{
    edge_bones_count(EDGE_BONES_STAT_DESCRIPTOR_ITEMS, 1);
    edge_bones_count(EDGE_BONES_STAT_BYTES_INLINE_AVOIDED, (uint64_t)EDGE_BONES_MATRIX_BYTES * matrices - EDGE_BONES_DESCRIPTOR_BYTES);
}

/* the publication of an item: the descriptor replaces the palette only in mode 1, for a pool entry of the region the item lands in */
static inline int edge_bones_item_usable(const EdgeBonesItem* item, uint32_t current_generation)
{
    return g_edge_bones_mode == EDGE_BONES_ON && item->linked && item->generation == current_generation;
}

static void edge_bones_register(spu_edge_get_log* (*get_log)(void), int image)
{
    const char* e = getenv("PS3_EDGE_BONES_GPU");
    g_edge_bones_mode = e ? atoi(e) : EDGE_BONES_OFF;
    if (g_edge_bones_mode < EDGE_BONES_OFF || g_edge_bones_mode > EDGE_BONES_CHECK) g_edge_bones_mode = EDGE_BONES_OFF;
    if (!g_edge_bones_mode) return;
    edge_bones_get_log_fn = get_log;
    spu_edge_bones_set_mode(g_edge_bones_mode);
    __atomic_store_n(&g_spu_edge_get_image, image, __ATOMIC_RELEASE);
    fprintf(stderr, "[edge-bones] PS3_EDGE_BONES_GPU=%d (%s): bone palette from a per-frame pool of guest matrix runs; needs PS3_EDGE_REST_LEAN=1 and "
                    "PS3RECOMP_EDGE_GPUSKIN=1\n", g_edge_bones_mode, g_edge_bones_mode == EDGE_BONES_CHECK ? "check, items unchanged" : "on");
}
#pragma GCC diagnostic pop
#endif
