/* PS3_EDGE_IDX_SHARE (0 off, 1 on, 2 check): one shared copy of each decoded index list (spu_edge_idx.h). Included by
 * edge223_idx.h after the note of a decoded list.
 *
 * A segment whose packed stream is that of a payload is not decoded: the job's output cursor and the decoder's scratch behind
 * the list are written (the job allocates output over the scratch and PUTs padding it never wrote), and the list's local store
 * range stays unwritten (dead: the one reader is the list's PUT, which a published slot serves). Whatever else would read the
 * range first gets it written by eis_fill. The pending state lasts from the index decode to the segment's end.
 *
 * Mode 2 decodes as ever, compares the decoded list with the payload, and publishes a copy that names the payload.
 * The invariant of mode 1: while list_absent is set, no code reads [B, END) of this local store before eis_fill. */
#ifndef EDGE223_IDX_SHARE_H
#define EDGE223_IDX_SHARE_H

#include "edge223_idx_shape.h"

enum { EIS_CAPTURE_BYTES = 20 * 1024, EIS_DIFF_LOG_LIMIT = 8 };

typedef struct {
    uint8_t* ls;
    uint32_t B, END;
    spu_eidx_payload* p;       /* holds one reference */
    uint8_t list_absent;       /* [B, END) was not written */
    uint8_t put_done;
    uint8_t check;
} eis_pending;
typedef struct { uint8_t* bytes; uint32_t key_bytes, result_bytes, nflag; int armed; } eis_capture;

static int g_eis_mode;
static unsigned g_eis_diff_logged;
static _Thread_local eis_pending t_eis;
static _Thread_local eis_capture t_eis_capture;

static void eis_fill_now(spu_eidx_share_counter reason)
{
    if (!t_eis.p || !t_eis.list_absent || t_eis.put_done) return;
#if !(defined(EDGE_IDX_SHARE_MUTATION) && EDGE_IDX_SHARE_MUTATION == 5)
    memcpy(t_eis.ls + t_eis.B, t_eis.p->bytes, t_eis.p->list_bytes);
#endif
    t_eis.list_absent = 0;
    spu_eidx_share_count(reason, 1);
}

static inline void eis_fill(const uint8_t* ls, spu_eidx_share_counter reason)
{
    if (__builtin_expect(t_eis.p != NULL, 0) && t_eis.ls == ls) eis_fill_now(reason);
}

static void eis_drop(void)
{
    t_eis_capture.armed = 0;
    if (!t_eis.p) return;
    spu_eidx_payload_release(t_eis.p);
    memset(&t_eis, 0, sizeof t_eis);
}

/* the run that owns this local store is over, or another job writes from it: the pending list is nobody's any more */
static void eis_run_end(const uint8_t* ls)
{
    if (!t_eis.p) { t_eis_capture.armed = 0; return; }
    if (t_eis.ls != ls) return;
    spu_eidx_share_count(SPU_EIS_C_DROPPED_AT_RUN_END, 1);
    eis_drop();
}

#ifdef EDGE_IDX_SHARE_TEST_POISON
static void eis_poison(uint8_t* ls, uint32_t lo, uint32_t hi)
{
    for (uint32_t a = lo; a < hi; a += 4) {
        const uint32_t word = (a ^ 0xA5A5A5A5u) * 2654435761u;
        memcpy(ls + a, &word, hi - a < 4 ? hi - a : 4);
    }
}
#endif

/* the job builds the next segment's DMA lists: nothing of the last segment is read any more. A replay also compares the whole
 * local store at the job's end, so it gets the list the segment never PUT; the poison build instead keeps the pattern there and
 * declares the range dead, so that a later PUT that carried stale bytes of the list would differ. */
static inline void eis_segment_boundary(const uint8_t* ls)
{
    if (__builtin_expect(!g_eis_mode, 1)) return;
#if defined(EDGE_IDX_SHARE_MUTATION) && EDGE_IDX_SHARE_MUTATION == 6
    (void)ls;
#else
    if (t_eis.ls == ls && ((uint32_t)g_spu_jobrec_mode & SPU_JOBREC_REPLAY)) {
#ifdef EDGE_IDX_SHARE_TEST_POISON
        if (t_eis.p && t_eis.list_absent) {
            eis_poison(t_eis.ls, t_eis.B, t_eis.END);
            spu_native_dead_ls(t_eis.B, t_eis.END);
        }
#else
        eis_fill_now(SPU_EIS_C_FILL_SEGMENT_END);
#endif
    }
    eis_drop();
#endif
}

/* The decoder's guards on the current header have passed and its module data is in place. 1 = the stage is done from a payload:
 * the output cursor is written and the list is noted. 0 = the decoder runs (in check mode, also with a payload pending). */
static int eis_try(uint8_t* ls, const IdxShape* shape, uint32_t S, uint32_t B)
{
    eis_drop();
    if ((uint32_t)g_spu_jobrec_mode & SPU_JOBREC_RECORD) return 0;
    spu_eidx_payload* const p = spu_eidx_payload_find(shape->T, ls + B, SPU_LS_SIZE - B);
    spu_egpu_record_forget_index();
    if (!p) return 0;
    uint32_t key_bytes, stop;
    if (idx_shape_flag_guards(shape, B, p->nflag) != IDX_SHAPE_OK || !idx_shape_cacheable(shape, B, p->nflag, &key_bytes, &stop) ||
        key_bytes != p->key_bytes || p->list_bytes != shape->END - B || p->result_bytes != stop - B) {
        spu_eidx_share_count(SPU_EIS_C_GUARDS_DECLINED, 1);
        spu_eidx_payload_release(p);
        return 0;
    }
    t_eis = (eis_pending){ .ls = ls, .B = B, .END = shape->END, .p = p };
    if (g_eis_mode == SPU_EIDX_CHECK) {
        t_eis.check = 1;
        return 0;
    }
    const uint32_t end = shape->END;
    const uint8_t cursor[4] = { (uint8_t)(end >> 24), (uint8_t)(end >> 16), (uint8_t)(end >> 8), (uint8_t)end };
    memcpy(ls + S + 0x58, cursor, sizeof cursor);
    memcpy(ls + end, p->bytes + p->list_bytes, p->result_bytes - p->list_bytes);
    t_eis.list_absent = 1;
    eix_note_decoded(ls, B, shape->T);
#ifdef EDGE_IDX_SHARE_TEST_POISON
    eis_poison(ls, B, end);
#endif
    return 1;
}

/* a miss: keep the packed bytes before the decoder expands over them */
static void eis_capture_packed(const uint8_t* ls, const IdxShape* shape, uint32_t B, uint32_t nflag)
{
    t_eis_capture.armed = 0;
    if (t_eis.p) return;
    uint32_t key_bytes, stop;
    if (!idx_shape_cacheable(shape, B, nflag, &key_bytes, &stop) || key_bytes + (stop - B) > EIS_CAPTURE_BYTES) return;
    if (!t_eis_capture.bytes && !(t_eis_capture.bytes = (uint8_t*)malloc(EIS_CAPTURE_BYTES))) return;
    memcpy(t_eis_capture.bytes, ls + B, key_bytes);
    t_eis_capture.key_bytes = key_bytes;
    t_eis_capture.result_bytes = stop - B;
    t_eis_capture.nflag = nflag;
    t_eis_capture.armed = 1;
}

static void eis_differ(const char* what, uint32_t ls_address, const uint8_t* got, const uint8_t* want, uint32_t bytes)
{
    spu_eidx_share_count(SPU_EIS_C_CHECK_DIFFER, 1);
    if (__atomic_fetch_add(&g_eis_diff_logged, 1u, __ATOMIC_RELAXED) >= EIS_DIFF_LOG_LIMIT) return;
    uint32_t at = 0;
    while (at + 4 < bytes && !memcmp(got + at, want + at, 4)) at += 4;
    uint32_t a, b;
    memcpy(&a, got + at, sizeof a);
    memcpy(&b, want + at, sizeof b);
    fprintf(stderr, "[edge-idx-share] check differs (%s): LS 0x%05X offset 0x%X: %08X, payload %08X\n", what, ls_address, at,
            __builtin_bswap32(a), __builtin_bswap32(b));
}

/* the decoder has written [B, END) */
static void eis_decoded(uint8_t* ls, const IdxShape* shape, uint32_t B, int complete)
{
    if (t_eis.p && t_eis.check) {
        if (memcmp(ls + B, t_eis.p->bytes, t_eis.p->result_bytes))
            eis_differ("decoded list and scratch", B, ls + B, t_eis.p->bytes, t_eis.p->result_bytes);
        return;
    }
    if (!t_eis_capture.armed) return;
    t_eis_capture.armed = 0;
    if (!complete) return;
    spu_eidx_payload* const p = spu_eidx_payload_store(shape->T, t_eis_capture.bytes, t_eis_capture.key_bytes, ls + B, shape->END - B,
                                                       t_eis_capture.result_bytes, t_eis_capture.nflag);
    if (!p) return;
    t_eis = (eis_pending){ .ls = ls, .B = B, .END = shape->END, .p = p, .check = g_eis_mode == SPU_EIDX_CHECK };
}

/* every PUT, before its data moves. 1 = this is the PUT of the whole pending list; any earlier PUT that reads the list's range
 * gets the list first. After the list's PUT the local store is never written again. */
static inline int eis_claim_put(const uint8_t* ls, uint32_t lsa, uint32_t size, const uint8_t* note_ls, uint32_t note_base,
                                uint32_t note_count, uint32_t note_bytes, int note_valid)
{
    if (__builtin_expect(!t_eis.p, 1) || t_eis.ls != ls) return 0;
    const int overlaps = lsa < t_eis.END && lsa + size > t_eis.B;
    if (t_eis.put_done) {
        if (overlaps) spu_eidx_share_count(SPU_EIS_C_LATE_PUT_OVERLAPS, 1);
        return 0;
    }
    if (note_valid && note_ls == ls && note_base == t_eis.B && lsa == t_eis.B && size == note_bytes &&
        note_count == 3u * t_eis.p->triangles)
        return 1;
    if (overlaps) eis_fill_now(SPU_EIS_C_FILL_OTHER_PUT);
    return 0;
}

static void eis_configure(int edge_idx_gpu_mode, int index_kernel_native, int memo_on)
{
    const char* const text = getenv("PS3_EDGE_IDX_SHARE");
    int mode = text ? atoi(text) : SPU_EIDX_OFF;
    if (mode < SPU_EIDX_OFF || mode >= SPU_EIDX_MODES) mode = SPU_EIDX_OFF;
    if (!mode) return;
    const char* missing = !edge_idx_gpu_mode ? "PS3_EDGE_IDX_GPU is off"
                          : !spu_egpu_record_mode() ? "PS3_EDGE_RECORD is off (no write stamps)"
                          : !index_kernel_native ? "the index kernel is not native (PS3_NATIVE_EDGE_IDX=1)"
                          : memo_on ? "PS3_EDGE_DEC_MEMO is on"
                          : NULL;
    if (!missing) {
        spu_eidx_share_configure(mode);
        if (!spu_eidx_share_mode()) missing = "the table could not be made";
    }
    if (missing) {
        fprintf(stderr, "[edge-idx-share] PS3_EDGE_IDX_SHARE=%d: %s: off\n", mode, missing);
        return;
    }
    g_eis_mode = mode;
    g_spu_run_end_hook = eis_run_end;
    fprintf(stderr, "[edge-idx-share] PS3_EDGE_IDX_SHARE=%d (%s); a list a cull rewrites is published as a copy\n", mode,
            mode == SPU_EIDX_CHECK ? "check: every list is decoded and compared with its payload, the PUT publishes a copy"
                                   : "one shared copy of each decoded index list");
}

#endif
