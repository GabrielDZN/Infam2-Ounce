/* spu_edge_gpu.h (edge-gpu P3, 2026-12-05): the table between the Edge Geometry native (natives/spu/edge223_native.c, an SPU
 * thread) and the renderer (rsx_draw_engine.c, rsx_vulkan_backend.c) for PS3RECOMP_EDGE_GPUSKIN=1: a skinned segment whose
 * skinning and vertex output the SPU deferred, published at its vertex PUT, found by the draw that reads its vertexes, whose
 * slots a compute dispatch then fills (edge_slots.comp) instead of the CPU fetch.
 *
 * The ring: one host-coherent storage buffer the backend makes (PS3RECOMP_EDGE_GPUSKIN_RING_MB, default 64), in regions by
 * renderer frame (spu_egpu_frame; PS3RECOMP_EDGE_GPUSKIN_REGIONS, default 4, 3..8): the SPU writes an item into the region of the
 * frame it runs in; a region is emptied when its frame comes round again. With R regions, the frame that empties a region waited
 * for the GPU work of the frame R - 2 back, so the GPU may take an item for R - 2 frames after its own and the CPU fallback (the
 * renderer thread) may read it for R - 1.
 *
 * The stamp: the 16 bytes the item's first PUT carries to guest memory in place of its first vertex. A draw takes the item only
 * while they are still there (whatever wrote the range since kills it); they also make every vertex-cache hash of the range new.
 * The rest of the item's guest bytes are whatever the SPU's LS held: a draw that reads any of them must either take the item or
 * have it materialized (the CPU model's bytes into guest memory) first. */
#ifndef SPU_EDGE_GPU_H
#define SPU_EDGE_GPU_H
#include <stdint.h>
#include "spu_edge_record.h"
#include "spu_edge_idx.h"   /* PS3_EDGE_IDX_GPU: resident index lists */
#ifdef __cplusplus
extern "C" {
#endif

typedef struct spu_egpu_item {
    uint32_t ea0;    /* guest address of the segment's first output vertex */
    uint32_t need;   /* the bytes its vertex PUTs carried: [ea0, ea0 + need) */
    uint32_t fmt;    /* 1: 20-byte vertexes (float3 + two X11Y11Z10 words), 2: 12-byte (float3) */
    uint32_t numv;   /* the vertexes a draw may use: index < numv */
    uint32_t hdr;    /* the item header's word offset in the ring (edge_slots.comp's layout) */
    uint32_t gen;    /* the renderer frame whose region holds it */
    uint64_t seq;    /* its stamp */
} spu_egpu_item;

#define SPU_EGPU_HDR_WORDS 32u
#define SPU_EGPU_MAX_REGIONS 8u

/* PS3RECOMP_EDGE_GPUSKIN=1 and the backend made the ring and the compute pipeline */
int spu_egpu_ready(void);
/* SPU side. Room for `bytes` in the current frame's region (a hint: the publish allocates); 1 = yes */
int spu_egpu_room(uint32_t bytes);
/* space for an item (header + inputs, `bytes`, a multiple of 16): its address and word offset; NULL = no room */
uint8_t* spu_egpu_alloc(uint32_t bytes, uint32_t* word_off, uint32_t* gen);
/* An accepted split upload has the same writer pin as spu_egpu_alloc.
 * The ordinary contiguous path owns declines, including cache contention. */
int spu_egpu_resident_enabled(void);

/* Decoded vertex streams that are already resident. The decoder's inputs name
 * them: the key is its parameters plus the live vertex count, and the compressed
 * records are compared byte for byte, so a hit proves the decoded bytes. */
enum { SPU_EGPU_PREDEC_OUTPUTS = 3 };
typedef struct {
    uint32_t count, tangents, shift, csr, offset[4], live;
} spu_egpu_predec_key;
enum { SPU_EGPU_PREDEC_OFF, SPU_EGPU_PREDEC_ABSENT, SPU_EGPU_PREDEC_MISMATCH, SPU_EGPU_PREDEC_BUSY, SPU_EGPU_PREDEC_HIT };
typedef struct {
    const uint8_t *data;      /* the pinned resident slot's streams; NULL = no hit */
    uint64_t binding;
    unsigned set, slot;
    uint32_t outputs;         /* 2 or 3 decoded streams */
    uint32_t field[SPU_EGPU_PREDEC_OUTPUTS];   /* the item header field (8..12) holding each decoded stream */
    uint32_t at[SPU_EGPU_PREDEC_OUTPUTS];      /* its byte offset inside data */
    uint8_t tail[SPU_EGPU_PREDEC_OUTPUTS][16]; /* the decoder's lane `live` of each stream (only read when count > live) */
} spu_egpu_predec_hit;
/* What a published item tells the store about its decoder: copies of the compressed inputs
 * (9 and 3 bytes a vertex) and, per decoded stream, its header field and lane `live`. */
typedef struct {
    spu_egpu_predec_key key;
    const uint8_t *records, *tangents;
    uint32_t outputs;
    uint32_t field[SPU_EGPU_PREDEC_OUTPUTS];
    const uint8_t *lane[SPU_EGPU_PREDEC_OUTPUTS];
} spu_egpu_predec_note;

/* An exact, read-only borrow of live streams in the resident CPU mirror.
 * The owner retains per-item palette and suffix bytes until release. */
typedef struct {
    const uint8_t *data;
    uint64_t binding;
    unsigned set, slot;
    uint32_t key;
    /* A miss can only exclude already rejected candidates for this job.
     * Zero revisions denote sets we could not examine. */
    uint32_t mask, live, rows, directions, attributes, bucket;
    uint64_t rejected[4]; /* two primary sets, two large-mesh overflow sets */
    const spu_egpu_predec_note *note; /* read by the store that publishes this item; the owner sets it */
} spu_egpu_snapshot;
int spu_egpu_predec_enabled(void);
/* 1 while the pinned streams belong to the cache binding that is live now; 0 once a ring change has replaced the cache */
int spu_egpu_predec_hit_current(const spu_egpu_predec_hit *);
int spu_egpu_snapshot_current(const spu_egpu_snapshot *);
int spu_egpu_predec_lookup(spu_egpu_predec_hit *, const spu_egpu_predec_key *, const uint8_t *records, const uint8_t *tangents);
void spu_egpu_predec_release(spu_egpu_predec_hit *);
/* Turn a pinned hit into the item's snapshot. Every stream the decoder did not make is compared with the
 * resident one; `fields` names the header field of each decoded stream. 0 = refused (the hit stays pinned). */
int spu_egpu_predec_adopt(spu_egpu_snapshot *, spu_egpu_predec_hit *, const uint32_t *, uint32_t,
                          const uint8_t *const [20], const uint32_t fields[SPU_EGPU_PREDEC_OUTPUTS]);
int spu_egpu_snapshot_take(spu_egpu_snapshot *, const uint32_t *, uint32_t, const uint8_t *const [20]);
int spu_egpu_snapshot_store(const spu_egpu_snapshot *, const uint32_t *, uint32_t, const uint8_t *const [20],
                            uint32_t *, uint32_t *);
void spu_egpu_snapshot_release(spu_egpu_snapshot *);
int spu_egpu_store_after_probe(const uint32_t *layout, uint32_t live,
                              const uint8_t *const inputs[20], uint32_t *word_off,
                              uint32_t *gen, const spu_egpu_snapshot *probe);
int spu_egpu_store_resident(const uint32_t *layout, uint32_t live,
                            const uint8_t *const inputs[20], uint32_t *word_off, uint32_t *gen);
void spu_egpu_unpack_resident(uint32_t *h, const uint8_t *ring, uint32_t base,
                             uint8_t *copy, uint32_t live);
/* A commit reads no clock but the PUT sampler's unless the thread attached a probe; cpu_clock is read at the lock boundaries only. */
typedef struct {
    uint64_t (*cpu_clock)(void);
    uint64_t wait_wall, wait_cpu, hold_wall, hold_cpu;
    uint64_t cells_wall, overwrite_wall, tag_wall, insert_wall, bounds_wall, invalidate_wall, after_wall;
    uint64_t commits, overwrites, overwrite_hits, cell_skips, staged;
} spu_egpu_commit_probe;
void spu_egpu_attach_commit_probe(spu_egpu_commit_probe* probe);
/* the item goes into the table (seq is assigned and returned in it); 0 = not published (its region is full or gone) */
int spu_egpu_publish(spu_egpu_item* it);
int spu_egpu_put_batch(void);
/* Revoke exactly this PUT even if publication fails. Consumes the writer pin. */
int spu_egpu_publish_put(spu_egpu_item* it, uint32_t lo, uint32_t hi);
void spu_egpu_upload_stats(unsigned pieces, unsigned copies);
void spu_egpu_stamp(uint64_t seq, uint8_t out[16]);
/* the item is found no more (its PUTs did not go where the first one said; or the renderer materialized it) */
void spu_egpu_revoke(uint32_t ea0, uint64_t seq);
/* a PUT of [lo, hi) to guest memory: every item whose output it overwrites is found no more (but the one of seq `keep`, the
 * item that PUT belongs to; 0 = none). The stamp alone would miss a later output that leaves the item's first quad alone. */
void spu_egpu_revoke_range(uint32_t lo, uint32_t hi, uint64_t keep);

/* renderer side. The newest item whose output [ea0, ea0 + need) holds `ea`, its region intact; 1 = found (stamp not checked) */
int spu_egpu_find(uint32_t ea, spu_egpu_item* out);
/* the same lookup for a measurement: no counter moves, so the [edge-gpu] finds stay the renderer's own */
int spu_egpu_peek(uint32_t ea, spu_egpu_item* out);
/* the GPU may take its slots this frame (its region outlives this frame's GPU work) */
int spu_egpu_gpu_ok(const spu_egpu_item* it);
/* the guest bytes at the item's ea0 still hold its stamp */
int spu_egpu_stamp_ok(const spu_egpu_item* it, const uint8_t* host_ea0);
/* a quick reject: [lo, hi) of every published item's output, over the frames an item is kept (0, 0 = none) */
void spu_egpu_bounds(uint32_t* lo, uint32_t* hi);
/* an item a draw cannot take its slots from: its output bytes go into guest memory (the CPU model, exact; the native registers
 * it) so the ordinary fetch reads them, and the item is revoked. 0 = no materializer. */
int spu_egpu_materialize(const spu_egpu_item* it, uint8_t* host_ea0);
void spu_egpu_set_materializer(void (*fn)(const spu_egpu_item* it, const uint8_t* ring, uint8_t* host_ea0));

/* backend side */
void spu_egpu_set_ring(uint8_t* ring, uint32_t bytes);   /* NULL = off */
uint8_t* spu_egpu_ring(void);
void spu_egpu_frame(void);                               /* a new renderer frame: after the wait for the frame R - 2 back */
uint32_t spu_egpu_gen(void);

/* How an item reaches the table (PS3_EDGE_PUB_APPEND, read when the ring is set):
 *   LOCKED  the table is one sorted array per frame region behind a mutex; every publish, revoke and lookup takes it (default).
 *   APPEND  a publish appends a record to a lock-free table (page buckets of per-region record arenas) with a release store; a
 *           revoke or a lookup walks the buckets its range can touch. No mutex, no shared read-modify-write beyond the stamp
 *           counter, the bucket head and the region's block cursor; counters and writer pins are per thread. The frame turnover
 *           waits for writer pins only, never for a lookup or a revoke (it retires the region's arena and hands out a clean one).
 *   CHECK   the locked table stays authoritative and the append table is kept beside it; every lookup, revoke and bounds query is
 *           answered by both and compared (a difference is logged and counted). For tests and replays. */
enum { SPU_EGPU_PUB_LOCKED = 0, SPU_EGPU_PUB_APPEND = 1, SPU_EGPU_PUB_CHECK = 2 };
int spu_egpu_publish_mode(void);
const char* spu_egpu_publish_mode_name(void);
/* The differences found so far between the two tables in CHECK mode (0 in every other mode). */
unsigned long long spu_egpu_check_mismatches(void);
/* APPEND mode counts per thread: this adds every thread's counts to g_spu_egpu_stats (call before reading it; idempotent). */
void spu_egpu_fold_stats(void);

/* counters (the native's report and the backend's) */
typedef struct {
    unsigned long long published, no_room, table_full, revoked, finds, found, stale_stamp, too_old, taken_slots, jobs,
        materialized, unfit, frames, lost, lag[4];
    unsigned long long blend_deferred, blend_published, blend_vertices, blend_bytes;
    unsigned long long blend_no_room, blend_materialized, blend_put_cpu;
    unsigned long long overwritten;   /* items a later PUT overwrote (spu_egpu_revoke_range) */
    unsigned long long predec_lookups, predec_hits, predec_absent, predec_mismatch, predec_busy, predec_bounds,
        predec_attached, predec_attach_declined, predec_adopted, predec_adopt_refused, predec_adopt_busy;
    /* the Edge native's per-item counts (natives/spu/edge223_gpu.h), kept here so APPEND mode counts them per thread:
     * its PUTs that carry vertexes, the binding PUT's kind (whole / head / late), and the items it published */
    unsigned long long native_puts, native_bind_whole, native_bind_head, native_bind_late, native_published;
} spu_egpu_stats;
extern spu_egpu_stats g_spu_egpu_stats;
/* In APPEND mode each thread owns a block of the counters (no shared read-modify-write per event); g_spu_egpu_stats is the sum
 * after spu_egpu_fold_stats. In the other modes SPU_EGPU_ADD is spu_egpu_counter_add on g_spu_egpu_stats (one relaxed atomic add,
 * or a per-thread batched add while PS3_EDGE_RECORD is on). */
extern int g_spu_egpu_thread_stats;
extern __thread spu_egpu_stats* t_spu_egpu_stats;
spu_egpu_stats* spu_egpu_thread_stats_register(void);
static inline spu_egpu_stats* spu_egpu_thread_stats(void)
{
    if (!__atomic_load_n(&g_spu_egpu_thread_stats, __ATOMIC_RELAXED)) return (spu_egpu_stats*)0;
    spu_egpu_stats* const own = t_spu_egpu_stats;
    return own ? own : spu_egpu_thread_stats_register();
}
#define SPU_EGPU_ADD(field, n)                                                                                 \
    do {                                                                                                       \
        spu_egpu_stats* const thread_block_ = spu_egpu_thread_stats();                                         \
        if (thread_block_) __atomic_store_n(&thread_block_->field, thread_block_->field + (n), __ATOMIC_RELAXED); \
        else SPU_EGPU_COUNT(&g_spu_egpu_stats.field, (n));                                                     \
    } while (0)
void spu_egpu_report(void);
/* Printed by spu_egpu_report after the store's own lines, so a native's counters ride the periodic report */
void spu_egpu_set_report_hook(void (*hook)(void));

#ifdef __cplusplus
}
#endif
#endif
