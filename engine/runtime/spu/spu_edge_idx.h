/* spu_edge_idx.h (PS3_EDGE_IDX_GPU): resident Edge index lists.
 *
 * An Edge segment's decoded index list reaches guest memory through one PUT into the job's output ring. With the switch on, the SPU
 * thread keeps its own copy of the list bytes here (ordinary cached memory, one slot per list) and the PUT carries a 16-byte stamp
 * in place of the list: the stamp names the slot, the rest of the list is not written. A reader of those guest bytes either claims
 * the slot (the renderer binds a resident list built from it and never reads the ring) or has it materialized (the slot's bytes
 * go into guest memory exactly as the PUT would have written them) before it reads anything past the stamp.
 *
 * A slot lives until a later PUT overwrites any part of its range (spu_eidx_revoke_range, called for every PUT) or until it is
 * materialized; its owner never takes a live slot back. Every guest-visible byte is therefore either the PUT's own or recoverable
 * from a live slot. When an owner has no free slot the PUT simply carries its bytes.
 *
 * Mode 1: the stamp replaces the list in guest memory. Mode 2 (check): the PUT still carries the real bytes, a slot is stored
 * all the same, and the renderer compares the slot with the bytes it reads (the mismatch count must stay 0). */
#ifndef SPU_EDGE_IDX_H
#define SPU_EDGE_IDX_H
#include <stdint.h>
#include "spu_edge_record.h"
#ifdef __cplusplus
extern "C" {
#endif

enum { SPU_EIDX_OFF = 0, SPU_EIDX_ON = 1, SPU_EIDX_CHECK = 2, SPU_EIDX_MODES };
enum { SPU_EIDX_STAMP_BYTES = 16, SPU_EIDX_MIN_PUT_BYTES = 80, SPU_EIDX_MAX_PUT_BYTES = 32768, SPU_EIDX_MAX_VIEWS = 4 };

/* What a reader sees of a live slot. `bytes` points into the owner's buffer: copy what you need, then ask spu_eidx_still_live. */
typedef struct {
    uint32_t id, ea, size, count;
    uint64_t hash;            /* of the first count * 2 bytes: the indices without the PUT's padding */
    int stamped;              /* 1: guest memory holds the stamp, not the list */
    const uint8_t* bytes;
    uint64_t serial;          /* of the shared payload the list is, 0 when the slot holds its own copy */
} spu_eidx_view;

/* PS3_EDGE_IDX_SHARE: one reference-counted copy of each decoded list, shared by every slot that publishes it */
typedef struct spu_eidx_payload {
    uint64_t serial;          /* never reused, never 0 */
    uint64_t hash;            /* of the first count * 2 bytes, as a slot's */
    uint32_t refs;            /* 1 while linked in the table, 1 per slot, 1 per pending note */
    uint32_t holders;         /* slot references, plus the top bit while linked */
    uint32_t triangles, count, key_bytes, list_bytes, result_bytes, nflag;
    spu_egpu_proof proof;     /* guarded by the set's busy flag */
    _Alignas(16) uint8_t bytes[];   /* result_bytes the decoder left at the stream (the list, list_bytes, then its scratch), then key_bytes of packed stream */
} spu_eidx_payload;

typedef enum {
    SPU_EIS_C_LOOKUPS, SPU_EIS_C_HITS_PROVED, SPU_EIS_C_HITS_COMPARED, SPU_EIS_C_MISSES, SPU_EIS_C_BUSY, SPU_EIS_C_GUARDS_DECLINED,
    SPU_EIS_C_CREATED, SPU_EIS_C_EVICTED, SPU_EIS_C_OVER_BUDGET, SPU_EIS_C_PUBLISHED_SHARED, SPU_EIS_C_COPIED_NOT_ELIGIBLE,
    SPU_EIS_C_COPIED_NOT_STORED, SPU_EIS_C_COPIED_OTHER, SPU_EIS_C_FILL_LIST_PUT, SPU_EIS_C_FILL_OTHER_PUT, SPU_EIS_C_FILL_KERNEL,
    SPU_EIS_C_FILL_CUSTOM_ENCODE, SPU_EIS_C_FILL_CULL_DECLINED, SPU_EIS_C_FILL_SEGMENT_END, SPU_EIS_C_FILL_CHECK_RUN,
    SPU_EIS_C_TAIL_MISMATCHES, SPU_EIS_C_CHECK_DIFFER, SPU_EIS_C_FREED_WITH_REFERENCES, SPU_EIS_C_DROPPED_AT_RUN_END, SPU_EIS_C_LATE_PUT_OVERLAPS, SPU_EIS_C_N
} spu_eidx_share_counter;
typedef struct { unsigned long long value[SPU_EIS_C_N]; } spu_eidx_share_stats;

typedef struct {
    unsigned long long offered, published, refused_size, refused_align, refused_no_owner, refused_no_slot, refused_no_page,
        revoke_calls, revoke_scans, revoked, materialized, materialize_lost, stamp_reads, stamp_stale, overlap_queries, windows_dropped;
} spu_eidx_stats;

/* before any publisher runs: the mode (0 off) and the slot memory as a percentage of the default (0 = 100) */
void spu_eidx_configure(int mode, uint32_t slot_percent);
int spu_eidx_mode(void);
/* 1 while any slot is live: a cheap reject for every PUT */
int spu_eidx_any_live(void);
void spu_eidx_stats_sum(spu_eidx_stats* out);
/* a stamped PUT armed a copy that leaves the list out, and no copy asked for it */
void spu_eidx_note_window_dropped(void);

/* publisher side. The PUT of `size` bytes from `source` to `ea` is about to run. 0 = not stored (the PUT carries its bytes).
 * Otherwise the slot id; when `stamped`, `stamp` receives the 16 bytes the PUT carries in place of the list. */
uint32_t spu_eidx_publish(const uint8_t* source, uint32_t ea, uint32_t size, uint32_t count, int stamped,
                          uint8_t stamp[SPU_EIDX_STAMP_BYTES]);
/* a PUT or a host write of [lo, hi) is about to land: every slot it overlaps is forgotten */
void spu_eidx_revoke_range(uint32_t lo, uint32_t hi);
void spu_eidx_revoke(uint32_t id);

/* reader side */
int spu_eidx_is_stamp(const uint8_t* head);
/* the 16 guest bytes at `ea` are a stamp of a live slot that starts at `ea`: 1 and its pinned view */
int spu_eidx_stamp_view(const uint8_t* head, uint32_t ea, spu_eidx_view* view);
/* the live slots that overlap [lo, hi), ascending by ea, pinned; the number found (at most `capacity`) */
unsigned spu_eidx_overlaps(uint32_t lo, uint32_t hi, spu_eidx_view* views, unsigned capacity);
/* every view the functions above return holds its slot's bytes still until released; the slot may be revoked meanwhile */
void spu_eidx_release(const spu_eidx_view* view);
/* 1 = the slot has not been revoked or materialized since the view was taken */
int spu_eidx_still_live(const spu_eidx_view* view);
/* the slot's bytes into guest memory (host_ea points at the slot's ea; the first quad goes last), then the slot is forgotten. 1 = written */
int spu_eidx_materialize(const spu_eidx_view* view, uint8_t* host_ea);
/* every stamped slot that overlaps [lo, hi) made real; guest_base is the host address of guest address 0. The number made real. */
unsigned spu_eidx_materialize_range(uint32_t lo, uint32_t hi, uint8_t* guest_base);
void spu_eidx_report(void);
/* spu_eidx_publish for a list that lives in a payload: the slot refers to it instead of copying. 0 = not stored (no slot, no page
 * room, or slots already hold too many bytes of unlinked payloads): the caller fills and publishes a copy. */
uint32_t spu_eidx_publish_shared(spu_eidx_payload* p, uint32_t ea, uint32_t size, int stamped, uint8_t stamp[SPU_EIDX_STAMP_BYTES]);
/* spu_eidx_publish whose slot names the payload its copy came from (check mode) */
uint32_t spu_eidx_publish_serial(const uint8_t* source, uint32_t ea, uint32_t size, uint32_t count, int stamped,
                                 uint8_t stamp[SPU_EIDX_STAMP_BYTES], uint64_t serial);

/* mode: SPU_EIDX_OFF, SPU_EIDX_ON or SPU_EIDX_CHECK */
void spu_eidx_share_configure(int mode);
int spu_eidx_share_mode(void);
/* `live` points at the packed stream in the local store and `live_limit` bytes from there are readable. A referenced payload of
 * that many triangles whose packed bytes are the stream's (by proof or compare), or NULL. */
spu_eidx_payload* spu_eidx_payload_find(uint32_t triangles, const uint8_t* live, uint32_t live_limit);
/* the same decision for a payload the caller already holds */
int spu_eidx_payload_verify(spu_eidx_payload* p, const uint8_t* live, uint32_t live_limit);
/* a new payload (or an equal one already linked), referenced; NULL when it cannot be kept. `result` is what the decoder left
 * where the stream was: the list (list_bytes of it) and behind it the scratch, which later PUTs can carry as padding. */
spu_eidx_payload* spu_eidx_payload_store(uint32_t triangles, const uint8_t* packed, uint32_t key_bytes, const uint8_t* result,
                                         uint32_t list_bytes, uint32_t result_bytes, uint32_t nflag);
void spu_eidx_payload_addref(spu_eidx_payload* p);
void spu_eidx_payload_release(spu_eidx_payload* p);
void spu_eidx_share_clear(void);
void spu_eidx_share_count(spu_eidx_share_counter which, unsigned long long amount);
void spu_eidx_share_stats_sum(spu_eidx_share_stats* out);
uint64_t spu_eidx_share_table_bytes(void);
/* bytes of every payload not yet freed: what the cap bounds */
uint64_t spu_eidx_share_heap_bytes(void);
uint64_t spu_eidx_share_slot_only_bytes(void);
void spu_eidx_share_report(void);

#ifdef __cplusplus
}
#endif
#endif
