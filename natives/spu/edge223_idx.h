/* PS3_EDGE_IDX_GPU (0 off, 1 on, 2 check): the SPU side of the resident index lists (engine/runtime/spu/spu_edge_idx.h).
 *
 * The index decoder (edge_idx_core) notes where it left the list; the job's next PUT from that address and of that size is the
 * list's PUT. At that PUT (eix_put, called by eg_put before the data moves) the list is stored in a slot and, in mode 1, the PUT
 * carries a 16-byte stamp in place of the list: the stamp is written over the list's first quad in the LS and the copy is told to
 * leave the rest out (the put-skip hook, chained behind the vertex elision's). The quad is put back at the thread's next PUT.
 * The store never trusts the decoder: it copies the bytes the PUT would have carried, so a list a trimming cull shortened after
 * decoding is stored as the PUT carries it; a PUT longer than the decoded list, or from another address, is left alone.
 *
 * Every PUT first forgets the slots it overlaps, so guest memory always holds either the PUT's own bytes or a stamp whose slot is
 * still live. A segment whose vertexes the CPU makes (not an Edge GPU item) is left alone: its PUT carries the whole list and no
 * slot is stored. Only a segment the GPU skins is stamped, since the renderer binds the resident list only beside an item.
 *
 * Replay (PS3_JOBREPLAY): nothing reaches guest memory, so nothing is stamped; the slot is stored, read back and compared with the
 * LS bytes the recording holds, and (mode 1) materialized into a scratch buffer and compared again. */
#ifndef EDGE223_IDX_H
#define EDGE223_IDX_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "spu_context.h"
#include "spu_edge_gpu.h"
#include "spu_jobrec.h"
#include "spu_host_put.h"

enum { EIX_INDICES_PER_TRIANGLE = 3, EIX_INDEX_BYTES = 2, EIX_INDEX_GROUP = 8, EIX_COUNTER_BLOCKS = 32 };
enum {
    EIX_C_NOTED, EIX_C_PUT_MATCHED, EIX_C_PUT_OTHER, EIX_C_NOT_ELIGIBLE, EIX_C_NOT_STORED, EIX_C_STAMPED, EIX_C_CHECK_STORED,
    EIX_C_WINDOW_USED, EIX_C_WINDOW_DROPPED, EIX_C_LS_RESTORED, EIX_C_LS_CHANGED, EIX_C_RT_OK, EIX_C_RT_BAD, EIX_C_HOST_WRITES, EIX_C_N
};
static const char* const k_eix_counter_name[EIX_C_N] = {
    "lists decoded", "list PUTs", "other first PUTs", "not eligible", "not stored", "stamped", "stored whole (check)",
    "windows used", "windows dropped", "LS quads restored", "LS quads changed meanwhile", "round trips equal", "round trips differ",
    "host writes checked"
};

static int g_eix_mode;
static spu_put_skip_fn g_eix_next_skip;
static unsigned long long g_eix_counters[EIX_COUNTER_BLOCKS][EIX_C_N];
static unsigned g_eix_counter_blocks;
static _Thread_local unsigned long long* t_eix_counters;

typedef struct { const uint8_t* ls; uint32_t base, bytes, count; int valid; } eix_note;
typedef struct { const void* source; uint32_t ea, size, id; int armed; } eix_window;
typedef struct { uint8_t* ls; uint32_t lsa; uint8_t original[SPU_EIDX_STAMP_BYTES], stamp[SPU_EIDX_STAMP_BYTES]; int pending; } eix_ls_quad;
static _Thread_local eix_note t_eix_note;
static _Thread_local eix_window t_eix_window;
static _Thread_local eix_ls_quad t_eix_quad;
static _Thread_local uint8_t t_eix_scratch[SPU_EIDX_MAX_PUT_BYTES];

static inline void eix_count(int counter)
{
    if (__builtin_expect(!t_eix_counters, 0)) {
        const unsigned block = __atomic_fetch_add(&g_eix_counter_blocks, 1u, __ATOMIC_RELAXED);
        t_eix_counters = g_eix_counters[block < EIX_COUNTER_BLOCKS ? block : EIX_COUNTER_BLOCKS - 1u];
    }
    __atomic_store_n(&t_eix_counters[counter], __atomic_load_n(&t_eix_counters[counter], __ATOMIC_RELAXED) + 1ull, __ATOMIC_RELAXED);
}

/* the bytes of a list PUT: the indices rounded up to a group of eight, two bytes each */
static inline uint32_t eix_put_bytes(uint32_t indices)
{
    return ((indices + EIX_INDEX_GROUP - 1u) & ~(EIX_INDEX_GROUP - 1u)) * EIX_INDEX_BYTES;
}

/* the decoder left `triangles` triangles at LS address `base` */
static inline void eix_note_decoded(const uint8_t* ls, uint32_t base, uint32_t triangles)
{
    if (__builtin_expect(!g_eix_mode, 1)) return;
    const uint32_t indices = triangles * EIX_INDICES_PER_TRIANGLE;
    t_eix_note = (eix_note){ ls, base, eix_put_bytes(indices), indices, 1 };
    eix_count(EIX_C_NOTED);
}

#include "edge223_idx_share.h"   /* PS3_EDGE_IDX_SHARE */

static void eix_restore_ls_quad(const uint8_t* ls)
{
    eix_ls_quad* quad = &t_eix_quad;
    if (!quad->pending) return;
    quad->pending = 0;
    if (quad->ls != ls) return;
    if (memcmp(quad->ls + quad->lsa, quad->stamp, SPU_EIDX_STAMP_BYTES)) { eix_count(EIX_C_LS_CHANGED); return; }
    memcpy(quad->ls + quad->lsa, quad->original, SPU_EIDX_STAMP_BYTES);
    eix_count(EIX_C_LS_RESTORED);
}

/* The copy never asked for the window (it runs later, from the restored LS, or went another way). Whatever reached guest memory is
 * either the stamp with a live slot or real bytes, so the slot is left to the next PUT over its range. */
static void eix_drop_stale_window(void)
{
    eix_window* window = &t_eix_window;
    if (!window->armed) return;
    window->armed = 0;
    eix_count(EIX_C_WINDOW_DROPPED);
    spu_eidx_note_window_dropped();
}

/* the copy of the PUT eix_put armed (same source, EA and size): everything after the stamp may stay out */
static int eix_put_skip(const void* source, uint32_t ea, uint32_t size, spu_put_skip* skip)
{
    eix_window* window = &t_eix_window;
    if (window->armed && window->source == source && window->ea == ea && window->size == size) {
        window->armed = 0;
        skip->skip_from = SPU_EIDX_STAMP_BYTES;
        skip->skip_to = size;
        eix_count(EIX_C_WINDOW_USED);
        return 1;
    }
    return g_eix_next_skip ? g_eix_next_skip(source, ea, size, skip) : 0;
}

/* a replayed PUT moves no bytes: the slot must still hold exactly what the recording's LS held, and give it back whole */
static void eix_round_trip(const uint8_t* source, uint32_t ea, uint32_t size, uint32_t count, uint32_t id)
{
    spu_eidx_view view;
    int equal = 0;
    if (spu_eidx_overlaps(ea, ea + size, &view, 1) == 1) {
        if (view.id == id && view.size == size && view.count == count) {
            equal = !memcmp(view.bytes, source, size);
            if (equal && g_eix_mode == SPU_EIDX_ON)
                equal = spu_eidx_materialize(&view, t_eix_scratch) && !memcmp(t_eix_scratch, source, size);
        }
        spu_eidx_release(&view);
    }
    spu_eidx_revoke(id);
    eix_count(equal ? EIX_C_RT_OK : EIX_C_RT_BAD);
}

/* the pending list's PUT. The bytes are written first whenever the PUT or the replay's compare reads them; a stamped PUT reads
 * only the stamp that is put over the first quad. Check mode compares the PUT's bytes and publishes a copy that names the payload. */
static uint32_t eix_publish_shared(uint8_t* ls, uint32_t lsa, uint32_t ea, uint32_t size, uint32_t count, int replay, int stamped,
                                   uint8_t stamp[SPU_EIDX_STAMP_BYTES])
{
    spu_eidx_payload* const p = t_eis.p;
    if (replay || !stamped) eis_fill_now(SPU_EIS_C_FILL_LIST_PUT);
    if (t_eis.check) {
        if (size > p->list_bytes || count != p->count || memcmp(ls + lsa, p->bytes, size))
            eis_differ("list PUT, bytes or count", lsa, ls + lsa, p->bytes, size > p->list_bytes ? p->list_bytes : size);
        return spu_eidx_publish_serial(ls + lsa, ea, size, count, stamped, stamp, p->serial);
    }
    const uint32_t id = spu_eidx_publish_shared(p, ea, size, stamped, stamp);
    if (id) {
        spu_eidx_share_count(SPU_EIS_C_PUBLISHED_SHARED, 1);
        return id;
    }
    eis_fill_now(SPU_EIS_C_FILL_LIST_PUT);
    spu_eidx_share_count(SPU_EIS_C_COPIED_NOT_STORED, 1);
    return spu_eidx_publish(ls + lsa, ea, size, count, stamped, stamp);
}

/* every PUT, before its data moves. `eligible`: the segment's vertexes are a published Edge GPU item's. */
static inline void eix_put(uint8_t* ls, uint32_t lsa, uint32_t ea, uint32_t size, int eligible)
{
    if (__builtin_expect(!g_eix_mode, 1)) return;
    eix_restore_ls_quad(ls);
    eix_drop_stale_window();
    if (spu_eidx_any_live()) spu_eidx_revoke_range(ea, ea + size);
    eix_note* note = &t_eix_note;
    const int shared = eis_claim_put(ls, lsa, size, note->ls, note->base, note->count, note->bytes, note->valid);
    if (!note->valid) return;
    note->valid = 0;
    if (note->ls != ls || lsa != note->base || size > note->bytes) { eix_count(EIX_C_PUT_OTHER); return; }
    eix_count(EIX_C_PUT_MATCHED);
    const uint32_t jobrec = (uint32_t)g_spu_jobrec_mode;
    const int replay = (jobrec & SPU_JOBREC_REPLAY) != 0;
    if ((jobrec & SPU_JOBREC_RECORD) || !(eligible || replay) || lsa + size > SPU_LS_SIZE) {
        if (shared) {
            eis_fill_now(SPU_EIS_C_FILL_LIST_PUT);
            spu_eidx_share_count((jobrec & SPU_JOBREC_RECORD) ? SPU_EIS_C_COPIED_OTHER : SPU_EIS_C_COPIED_NOT_ELIGIBLE, 1);
            t_eis.put_done = 1;
        }
        eix_count(EIX_C_NOT_ELIGIBLE);
        return;
    }
    const int stamped = g_eix_mode == SPU_EIDX_ON && !replay && spu_egpu_ready();
    uint8_t stamp[SPU_EIDX_STAMP_BYTES];
    const uint32_t put_indices = size / EIX_INDEX_BYTES;
    const uint32_t count = note->count < put_indices ? note->count : put_indices;
    const uint32_t id = shared ? eix_publish_shared(ls, lsa, ea, size, count, replay, stamped, stamp)
                               : spu_eidx_publish(ls + lsa, ea, size, count, stamped, stamp);
    if (shared) t_eis.put_done = 1;
    if (!id) { eix_count(EIX_C_NOT_STORED); return; }
    if (replay) { eix_round_trip(ls + lsa, ea, size, count, id); return; }
    if (!stamped) { eix_count(EIX_C_CHECK_STORED); return; }
    eix_ls_quad* quad = &t_eix_quad;
    quad->ls = ls; quad->lsa = lsa; quad->pending = 1;
    memcpy(quad->original, ls + lsa, SPU_EIDX_STAMP_BYTES);
    memcpy(quad->stamp, stamp, SPU_EIDX_STAMP_BYTES);
    memcpy(ls + lsa, stamp, SPU_EIDX_STAMP_BYTES);
    t_eix_window = (eix_window){ ls + lsa, ea, size, id, 1 };
    eix_count(EIX_C_STAMPED);
}

/* a host-side write into guest memory (the host publishers bypass the LS hook): counted while any slot is live */
static inline void eix_host_write(uint32_t ea, uint32_t size)
{
    if (__builtin_expect(!g_eix_mode, 1) || !spu_eidx_any_live()) return;
    spu_eidx_revoke_range(ea, ea + size);
    eix_count(EIX_C_HOST_WRITES);
}

static void eix_report(void)
{
    if (!g_eix_mode) return;
    unsigned long long total[EIX_C_N] = {0};
    for (unsigned b = 0; b < EIX_COUNTER_BLOCKS; b++)
        for (int c = 0; c < EIX_C_N; c++) total[c] += __atomic_load_n(&g_eix_counters[b][c], __ATOMIC_RELAXED);
    fprintf(stderr, "[edge-idx] PUT side, mode %d:", g_eix_mode);
    for (int c = 0; c < EIX_C_N; c++) fprintf(stderr, " %s %llu;", k_eix_counter_name[c], total[c]);
    fprintf(stderr, " round trips differing must be 0\n");
    spu_eidx_report();
    spu_eidx_share_report();
}

/* PS3_EDGE_IDX_GPU, read once when the Edge GPU path registers (`edge_gpu_mode` is its PS3RECOMP_EDGE_GPUSKIN: only 1 combines) */
static void eix_register(int edge_gpu_mode)
{
    const char* mode_text = getenv("PS3_EDGE_IDX_GPU");
    int mode = mode_text ? atoi(mode_text) : SPU_EIDX_OFF;
    if (mode < SPU_EIDX_OFF || mode >= SPU_EIDX_MODES) mode = SPU_EIDX_OFF;
    if (mode && edge_gpu_mode != 1) {
        fprintf(stderr, "[edge-idx] PS3_EDGE_IDX_GPU=%d needs PS3RECOMP_EDGE_GPUSKIN=1: off\n", mode);
        mode = SPU_EIDX_OFF;
    }
    if (!mode) return;
    const char* percent_text = getenv("PS3_EDGE_IDX_GPU_SLOTS");
    spu_eidx_configure(mode, percent_text ? (uint32_t)atoi(percent_text) : 0u);
    g_eix_mode = spu_eidx_mode();
    if (!g_eix_mode) { fprintf(stderr, "[edge-idx] PS3_EDGE_IDX_GPU=%d: the store could not be made: off\n", mode); return; }
    g_eix_next_skip = g_spu_put_skip_hook;
    g_spu_put_skip_hook = eix_put_skip;
    fprintf(stderr, "[edge-idx] PS3_EDGE_IDX_GPU=%d (%s)\n", g_eix_mode,
            g_eix_mode == SPU_EIDX_CHECK ? "check: every list PUT carries its bytes, the renderer compares its slot with them"
                                         : "index lists stay resident: the PUT carries a stamp, the renderer binds the resident list");
}

#endif
