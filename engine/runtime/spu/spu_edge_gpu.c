/* spu_edge_gpu.c (edge-gpu P3, 2026-12-05): see spu_edge_gpu.h. */
#include "spu_edge_gpu.h"
#include "spu_edge_bones.h"
#include "spu_edge_mesh.h"
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

spu_egpu_stats g_spu_egpu_stats;

/* A region: the items of one renderer frame, ordered by ea0 directly or through order[].
 * Its gen is the frame it holds, an invalid tag while it is being emptied. Writers (an SPU thread between its alloc and
 * its publish) are counted so the frame that empties a region waits for them. */
#define EGPU_CAP 8192u
_Static_assert(EGPU_CAP <= UINT16_MAX, "registry slot width");
/* With the 128 MiB binding the four live frames share 112 MiB after
 * residency. Keep a floor for consecutive busy frames. */
enum {
    PRESSURE_FRAMES = 4,
    PRESSURE_SPAN = 112u << 20,
    PRESSURE_FLOOR = 24u << 20,
    PRESSURE_PEAK = PRESSURE_SPAN - (PRESSURE_FRAMES-1u)*PRESSURE_FLOOR
};
_Static_assert((PRESSURE_SPAN - PRESSURE_PEAK) / (PRESSURE_FRAMES-1u) == PRESSURE_FLOOR,
               "with no static area the split is the plain one");
typedef struct {
    uint64_t window; /* capacity:base, immutable during the frame */
    uint64_t cursor; /* skipped tail:payload, UINT64_MAX after seal */
} egpu_span;
typedef struct {
    uint32_t gen, n, maxneed, lo, hi;
    uint32_t used;     /* ring bytes allocated */
    uint32_t writers;
    uint32_t reserved; /* slots promised to publishers, a staged item included (PS3_EDGE_PUB_FAST) */
    uint32_t live;     /* active ranges in the optional cell filter */
    egpu_span span;
    spu_egpu_item it[EGPU_CAP];
    uint16_t order[EGPU_CAP];
    uint32_t shifted;  /* nonzero iff order[] is active. At most CAP*(CAP-1)/2 */
} egpu_region;
#include "spu_edge_live_cells.h"
static egpu_region s_reg[SPU_EGPU_MAX_REGIONS];
static uint32_t s_nreg = 4;
#include "spu_edge_resident.h"
static eg_upload_storage s_upload;
static uint32_t s_region;   /* ring bytes a region */
static int s_pressure;
/* the shared span of pressure mode: what the mesh store's static area, at its end, leaves of PRESSURE_SPAN */
static uint32_t s_span = PRESSURE_SPAN, s_floor = PRESSURE_FLOOR, s_peak = PRESSURE_PEAK;
static uint32_t s_egpu_static_at;   /* where the static area starts; 0 = the span was not split */
static struct {
    unsigned long long extra_jobs, extra_bytes, wrap_bytes, short_frames, short_hints, short_rejects;
} s_pressure_stats;
static uint32_t s_demand_peak;  /* renderer owner, retired regions since last report */
enum { EGPU_HOOK_REPORT_FRAMES = 60 };
static void (*s_report_hook)(void);
void spu_egpu_set_report_hook(void (*hook)(void)) { __atomic_store_n(&s_report_hook, hook, __ATOMIC_RELEASE); }
static uint32_t s_gen;      /* the renderer's frame */
/* Alone on its cache line: in APPEND mode every publication takes its stamp number from here. */
static struct { _Alignas(64) uint64_t value; } s_seq;
static int s_ready;
static uint32_t s_any_lo = ~0u, s_any_hi;   /* every intact region's items lie in [lo, hi) (spu_egpu_revoke_range's quick test) */
static void (*s_mat)(const spu_egpu_item*, const uint8_t*, uint8_t*);
static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
static int s_pub_fast;
enum { STAGE_SLOTS = 64 };
_Static_assert(STAGE_SLOTS == 64, "one bit a slot in a 64-bit mask");
typedef struct {
    spu_egpu_item item;
    uint32_t put_lo, put_hi;          /* read by the drainer only; 0 0 = no PUT range */
    uint32_t version;                 /* odd while a publisher writes the bounds below */
    uint32_t hull_lo, hull_hi;        /* the item's output and the PUT's range together; empty = 0 0 */
    uint32_t item_lo, item_hi;        /* the item's output; empty = 0 0 */
} egpu_stage_slot;
_Static_assert(sizeof(egpu_stage_slot) == 64, "a slot is one cache line");
static _Alignas(64) egpu_stage_slot s_stage[STAGE_SLOTS];
static uint64_t s_stage_claimed, s_stage_ready;
static struct {
    uint64_t direct, staged, stage_full, drained, unreadable, reserve_full;
} s_pub_stats;

static int s_put_batch;
static int s_registry_index;
static uint64_t s_indexed_regions, s_indexed_shifts;
/* Readers only reuse a private copy. Under s_mu, a mutation invalidates
 * every copy before unlock. Frame rotation marks the epoch odd before
 * retiring a region outside s_mu and keeps it odd until bounds are ready. */
static _Atomic int s_read_reuse;
static uint64_t s_read_epoch, s_packed_bounds, s_reused_reads;
static _Thread_local struct {
    uint64_t epoch;
    uint32_t first, end;
    spu_egpu_item item;
} t_read;

static void egpu_invalidate_reads(void)
{
    if (s_read_reuse) __atomic_fetch_add(&s_read_epoch, 2u, __ATOMIC_RELEASE);
}

static void egpu_share_bounds(uint32_t lo, uint32_t hi)
{
    const uint64_t pair = hi ? ((uint64_t)hi << 32) | lo : 0;
    __atomic_store_n(&s_packed_bounds, pair, __ATOMIC_RELEASE);
}
/* One-sided filter. Two guest addresses hashing to the same bucket can
 * only extend its lifetime. Never clear a page when retiring a region.
 * The table lock serializes publishers and frame rotation. Tag with the
 * current frame, since a writer pinned in an older region may finish late. */
enum { PAGE_SHIFT=11, PAGE_BUCKETS=65536, PAGE_MAX_SPAN=128 };
static uint32_t s_page_gen[PAGE_BUCKETS], s_page_wide;
static int s_page_filter;
static uint64_t s_page_find_skips, s_page_revoke_skips;
static void egpu_tag_pages(uint32_t ea, uint32_t bytes)
{
    const uint32_t first=ea>>PAGE_SHIFT;
    const uint32_t last=(ea+bytes-1u)>>PAGE_SHIFT;
    if (!bytes || last<first || last-first>=PAGE_MAX_SPAN) {
        __atomic_store_n(&s_page_wide,s_gen,__ATOMIC_RELEASE);
        return;
    }
    for (uint32_t page=first;page<=last;page++) {
        uint32_t *tag=&s_page_gen[page%PAGE_BUCKETS];
        if (__atomic_load_n(tag,__ATOMIC_RELAXED)!=s_gen)
            __atomic_store_n(tag,s_gen,__ATOMIC_RELEASE);
    }
}
static inline int egpu_tag_live(uint32_t gen,const uint32_t *tag)
{
    const uint32_t age=gen-__atomic_load_n(tag,__ATOMIC_ACQUIRE);
    return age<s_nreg || age>INT32_MAX;
}
/* Inclusive last byte. Unknown coverage always takes the locked path. */
static inline int egpu_gap(uint32_t ea,uint32_t end)
{
    const uint32_t gen=__atomic_load_n(&s_gen,__ATOMIC_ACQUIRE);
    const uint32_t first=ea>>PAGE_SHIFT,last=end>>PAGE_SHIFT;
    if (end<ea || last-first>=PAGE_MAX_SPAN || egpu_tag_live(gen,&s_page_wide)) return 0;
    for (uint32_t page=first;page<=last;page++)
        if (egpu_tag_live(gen,&s_page_gen[page%PAGE_BUCKETS])) return 0;
    return gen==__atomic_load_n(&s_gen,__ATOMIC_ACQUIRE);
}
static struct {
    uint64_t combined, separate, copies_saved, samples, wait_ns, hold_ns, hits;
    uint64_t split_commits, split_wait_ns, split_hold_ns, split_cells_ns, split_overwrite_ns, split_tag_ns, split_insert_ns,
        split_bounds_ns, split_invalidate_ns, split_after_ns;
} s_put_stats;
static _Thread_local spu_egpu_commit_probe* t_commit_probe;
void spu_egpu_attach_commit_probe(spu_egpu_commit_probe* probe) { t_commit_probe = probe; }
#define EGPU_LAP(probe, mark, field) \
    do { if (__builtin_expect(!!(probe), 0)) { const uint64_t now_ = egpu_ns(); (probe)->field += now_ - (mark); (mark) = now_; } } while (0)

int spu_egpu_put_batch(void) { return __atomic_load_n(&s_put_batch, __ATOMIC_ACQUIRE); }
void spu_egpu_upload_stats(unsigned pieces, unsigned copies)
{
    __atomic_fetch_add(&s_put_stats.copies_saved, pieces - copies, __ATOMIC_RELAXED);
}
static uint64_t egpu_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts)) return 0;
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}
static _Thread_local unsigned s_put_calls;
enum { PUT_SAMPLE_PERIOD = 128 };
static uint64_t egpu_put_start(void)
{
    return ++s_put_calls % PUT_SAMPLE_PERIOD == 0 ? egpu_ns() : 0;
}
static void egpu_put_sample(uint64_t start, uint64_t locked, unsigned long long hits)
{
    const uint64_t end = egpu_ns();
    if (locked < start || end < locked) return;
    __atomic_fetch_add(&s_put_stats.samples, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_put_stats.wait_ns, locked - start, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_put_stats.hold_ns, end - locked, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_put_stats.hits, !!hits, __ATOMIC_RELAXED);
}
static void egpu_put_split_record(const spu_egpu_commit_probe* split)
{
    __atomic_fetch_add(&s_put_stats.split_commits, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_put_stats.split_wait_ns, split->wait_wall, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_put_stats.split_hold_ns, split->hold_wall, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_put_stats.split_cells_ns, split->cells_wall, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_put_stats.split_overwrite_ns, split->overwrite_wall, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_put_stats.split_tag_ns, split->tag_wall, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_put_stats.split_insert_ns, split->insert_wall, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_put_stats.split_bounds_ns, split->bounds_wall, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_put_stats.split_invalidate_ns, split->invalidate_wall, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_put_stats.split_after_ns, split->after_wall, __ATOMIC_RELAXED);
}

#include "spu_edge_append.inc"

int spu_egpu_ready(void) { return __atomic_load_n(&s_ready, __ATOMIC_ACQUIRE); }
uint8_t* spu_egpu_ring(void) { return s_upload.ring; }
int spu_egpu_resident_enabled(void) { return spu_egpu_ready() && s_upload.cache!=NULL; }
uint32_t spu_egpu_gen(void) { return __atomic_load_n(&s_gen, __ATOMIC_ACQUIRE); }
int spu_egpu_gpu_ok(const spu_egpu_item* it) { return spu_egpu_gen() - it->gen <= s_nreg - 2u; }

/* Takes the mesh store's static area out of the end of the shared span and sizes the regions' floor and peak to what is left.
 * Only while no SPU thread runs: at a new ring, or when the store is configured after it. */
static void egpu_apply_split(void)
{
    uint32_t at = 0, bytes = 0;
    if (!s_pressure || !spu_egpu_static_area(&at, &bytes)) bytes = 0;
    s_span = PRESSURE_SPAN - bytes;
    s_floor = ((s_span - PRESSURE_PEAK) / (PRESSURE_FRAMES-1u)) & ~15u;
    s_peak = s_span - (PRESSURE_FRAMES-1u)*s_floor;
    s_egpu_static_at = bytes ? at : 0u;
    if (!s_pressure) return;
    s_region = (s_span / s_nreg) & ~15u;
    for (uint32_t i = 0; i < SPU_EGPU_MAX_REGIONS; i++) s_reg[i].span.window = (uint64_t)s_peak << 32;
}

void spu_egpu_set_ring(uint8_t* ring, uint32_t bytes)
{
    const char* cells = getenv("PS3_EDGE_LIVE_CELLS");
    const int enable_cells = cells && !strcmp(cells,"1");
    s_live_cells = 0;
    const char* reuse = getenv("PS3_EDGE_READ_REUSE");
    s_read_reuse = 0;
    __atomic_fetch_add(&s_read_epoch, 2u, __ATOMIC_RELEASE);
    const char* batch = getenv("PS3_EDGE_PUT_BATCH");
    const char* pages = getenv("PS3_EDGE_PAGE_FILTER");
    __atomic_store_n(&s_page_filter,ring && pages && !strcmp(pages,"1"),__ATOMIC_RELEASE);
    __atomic_store_n(&s_put_batch, ring && batch && !strcmp(batch, "1"), __ATOMIC_RELEASE);
    const char* e = getenv("PS3RECOMP_EDGE_GPUSKIN");
    const char* pub_fast = getenv("PS3_EDGE_PUB_FAST");
    __atomic_store_n(&s_pub_fast, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&s_ready, 0, __ATOMIC_RELEASE);
    spu_edge_bones_reset();
    /* vk_eg_shutdown keeps the mapping alive for outstanding workers. Its
     * comparison storage and ring pointer must live equally long. Its workers may still be between an allocation and its
     * commit, so shutting down leaves the publish mode alone: each of them must finish the way it began. A new ring (ring
     * not NULL) is configured with quiescent workers. */
    if (!ring) return;
    if (__atomic_load_n(&g_spu_egpu_thread_stats, __ATOMIC_ACQUIRE)) spu_egpu_fold_stats();
    __atomic_store_n(&g_spu_egpu_thread_stats, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&s_append, SPU_EGPU_PUB_LOCKED, __ATOMIC_RELEASE);
    if (!e || e[0] != '1') return;
    const char* index = getenv("PS3_EDGE_REGISTRY_INDEX");
    s_registry_index = index && !strcmp(index, "1");
    if (s_registry_index)
        fprintf(stderr, "[edge-registry] PS3_EDGE_REGISTRY_INDEX=1 slot_bytes=%zu table_bytes=%zu\n",
                sizeof s_reg[0].order[0], sizeof s_reg[0].order * SPU_EGPU_MAX_REGIONS);
    const char* r = getenv("PS3RECOMP_EDGE_GPUSKIN_REGIONS");
    s_nreg = r ? (uint32_t)atoi(r) : 4u;
    if (s_nreg < 3u) s_nreg = 3u;
    if (s_nreg > SPU_EGPU_MAX_REGIONS) s_nreg = SPU_EGPU_MAX_REGIONS;
    s_demand_peak = 0;
    eg_mesh_reset(&s_upload,ring,bytes);
    egpu_mesh_counts_reset();
    s_region = ((s_upload.cache ? s_upload.cache->start : bytes) / s_nreg) & ~15u;
    const char *pressure = getenv("PS3_EDGE_PRESSURE");
    s_pressure = pressure && !strcmp(pressure,"1") && s_nreg == PRESSURE_FRAMES &&
                 bytes == MESH_MIN_RING && s_upload.cache && s_upload.cache->start == PRESSURE_SPAN;
    memset(&s_pressure_stats,0,sizeof s_pressure_stats);
    spu_emesh_reset();
    egpu_apply_split();
    if (s_pressure)
        fprintf(stderr,"[edge-pressure] enabled pool=%u floor=%u peak=%u\n", s_span,s_floor,s_peak);
    {
        uint32_t static_at, static_bytes;
        if (spu_emesh_get_settings()->mode && !spu_egpu_static_area(&static_at, &static_bytes))
            fprintf(stderr, "[edge-native] off: the static area needs the %u MB ring in %d regions with PS3_EDGE_PRESSURE=1\n",
                    MESH_MIN_RING >> 20, PRESSURE_FRAMES);
    }
    const int publish_mode = egpu_append_configure(getenv("PS3_EDGE_PUB_APPEND"));
    const int has_locked_table = publish_mode == SPU_EGPU_PUB_LOCKED;
    if (!has_locked_table)
        fprintf(stderr, "[edge-pub] PS3_EDGE_PUB_APPEND=%d: staged publishes, the page and cell filters and cached reads are off\n",
                publish_mode);
    if (enable_cells && has_locked_table) {
        memset(s_cell_words, 0, sizeof s_cell_words);
        s_cell_wide = 0;
        fprintf(stderr, "[edge-cells] enabled cell_bytes=%u table_bytes=%zu\n",
                1u << CELL_SHIFT, sizeof s_cell_words);
    }
    if (reuse && !strcmp(reuse, "1") && has_locked_table) {
        __atomic_store_n(&s_any_lo, ~0u, __ATOMIC_RELEASE);
        __atomic_store_n(&s_any_hi, 0u, __ATOMIC_RELEASE);
        egpu_share_bounds(0,0);
        s_read_reuse = 1;
    }
    for (uint32_t i = 0; i < SPU_EGPU_MAX_REGIONS; i++) {
        s_reg[i].gen = i == s_gen % s_nreg ? s_gen : ~0u;
        s_reg[i].span.window = (uint64_t)s_peak << 32;
        s_reg[i].span.cursor = i == s_gen % s_nreg ? 0 : UINT64_MAX;
        s_reg[i].live = 0;
        s_reg[i].reserved = 0;
        s_reg[i].shifted = 0;
        s_reg[i].n = s_reg[i].maxneed = s_reg[i].lo = s_reg[i].hi = s_reg[i].used = 0;
    }
    s_live_cells = enable_cells && has_locked_table;
    __atomic_store_n(&s_stage_claimed, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_stage_ready, 0, __ATOMIC_RELAXED);
    memset(&s_pub_stats, 0, sizeof s_pub_stats);
    if (pub_fast && !strcmp(pub_fast, "1") && has_locked_table) {
        __atomic_store_n(&s_pub_fast, 1, __ATOMIC_RELEASE);
        fprintf(stderr, "[edge-pub] PS3_EDGE_PUB_FAST=1 stage_slots=%u\n", (unsigned)STAGE_SLOTS);
    }
    if (!has_locked_table) {
        /* The append table has no mutex to guard staged items, filters or cached reads with, and CHECK compares under the mutex. */
        __atomic_store_n(&s_page_filter, 0, __ATOMIC_RELEASE);
        egpu_append_reset_all();
        __atomic_store_n(&s_check_compares, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&s_check_mismatches, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&s_check_logged, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&g_spu_egpu_thread_stats, publish_mode == SPU_EGPU_PUB_APPEND, __ATOMIC_RELEASE);
        __atomic_store_n(&s_append, publish_mode, __ATOMIC_RELEASE);
    }
    fprintf(stderr, "[edge-pub] publish mode: %s\n", spu_egpu_publish_mode_name());
    __atomic_store_n(&s_ready, 1, __ATOMIC_RELEASE);
    fprintf(stderr, "[edge-gpu] ring ready: %u MB in %u regions (the GPU takes an item for %u frames, the CPU for %u)\n",
            bytes >> 20, s_nreg, s_nreg - 2u, s_nreg - 1u);
}

/* Retiring the oldest region frees the head of the FIFO. Seal reservations
 * into the previous tail with one exchange. A worker that already reserved
 * its bytes can keep writing under its pin, even after this generation
 * changes. No later CAS can extend that sealed interval. */
static void egpu_advance_span(egpu_region *next, uint32_t g)
{
    egpu_region *prev=&s_reg[(g-1u)%PRESSURE_FRAMES];
    const uint64_t cursor=__atomic_exchange_n(&prev->span.cursor,UINT64_MAX,__ATOMIC_ACQ_REL);
    const uint32_t used=(uint32_t)cursor+(uint32_t)(cursor>>32);
    __atomic_store_n(&prev->used,used,__ATOMIC_RELAXED);
    uint32_t base=(uint32_t)__atomic_load_n(&prev->span.window,__ATOMIC_RELAXED)+used;
    if (base>=s_span) base-=s_span;

    /* Each prefix of the newest live spans must leave enough room for
     * the remaining turns, even if they all reach the floor. */
    uint32_t capacity=s_peak, free_space=s_span;
    for (unsigned age=1;age<PRESSURE_FRAMES;age++) {
        free_space-=__atomic_load_n(&s_reg[(g-age)%PRESSURE_FRAMES].used,__ATOMIC_RELAXED);
        const uint32_t available=free_space-(PRESSURE_FRAMES-1u-age)*s_floor;
        if (capacity>available) capacity=available;
    }
    if (capacity<s_region) __atomic_fetch_add(&s_pressure_stats.short_frames,1,__ATOMIC_RELAXED);
    __atomic_store_n(&next->span.window,((uint64_t)capacity<<32)|base,__ATOMIC_RELAXED);
    __atomic_store_n(&next->span.cursor,0,__ATOMIC_RELEASE);
}

/* Charge the tail exactly once when an item crosses the physical end.
 * The header and all inputs must remain contiguous for CPU reconstruction. */
static uint64_t egpu_plan_span(uint64_t window, uint64_t cursor, uint32_t bytes, uint32_t *at)
{
    if (cursor==UINT64_MAX || !bytes || bytes>s_peak) return UINT64_MAX;
    const uint32_t size=(bytes+15u)&~15u, payload=(uint32_t)cursor;
    uint32_t padding=(uint32_t)(cursor>>32);
    uint32_t offset=(uint32_t)window+payload+padding;
    if (offset>=s_span) offset-=s_span;
    if (size>s_span-offset) {
        padding+=s_span-offset;
        offset=0;
    }
    if (payload+padding+size>(window>>32)) return UINT64_MAX;
    *at=offset;
    return ((uint64_t)padding<<32)|(payload+size);
}

static int egpu_reserve_span(egpu_span *span,uint32_t bytes,uint32_t *at,int hint)
{
    uint64_t cursor=__atomic_load_n(&span->cursor,__ATOMIC_ACQUIRE);
    const uint64_t window=__atomic_load_n(&span->window,__ATOMIC_RELAXED);
    for (;;) {
        const uint64_t plan=egpu_plan_span(window,cursor,bytes,at);
        if (plan==UINT64_MAX) {
            if (bytes && bytes<=s_region && (uint32_t)cursor<=s_region-bytes)
                __atomic_fetch_add(hint ? &s_pressure_stats.short_hints : &s_pressure_stats.short_rejects,
                                   1,__ATOMIC_RELAXED);
            return 0;
        }
        if (hint) return 1;
        if (__atomic_compare_exchange_n(&span->cursor,&cursor,plan,1,__ATOMIC_RELAXED,__ATOMIC_RELAXED)) {
            if ((plan>>32)!=(cursor>>32))
                __atomic_fetch_add(&s_pressure_stats.wrap_bytes,plan>>32,__ATOMIC_RELAXED);
            if ((uint32_t)plan>s_region) {
                uint32_t lower=(uint32_t)cursor>s_region ? (uint32_t)cursor : s_region;
                __atomic_fetch_add(&s_pressure_stats.extra_jobs,1,__ATOMIC_RELAXED);
                __atomic_fetch_add(&s_pressure_stats.extra_bytes,(uint32_t)plan-lower,__ATOMIC_RELAXED);
            }
            return 1;
        }
    }
}

int spu_egpu_room(uint32_t bytes)
{
    if (!spu_egpu_ready()) return 0;
    egpu_region* R = &s_reg[spu_egpu_gen() % s_nreg];
    if (s_pressure) {
        uint32_t at;
        return egpu_reserve_span(&R->span,bytes,&at,1);
    }
    /* Both the region and its cursor are aligned. If the bytes fit so does
     * their rounded size. The reservation still has to win against writers. */
    return bytes && bytes <= s_region &&
           __atomic_load_n(&R->used, __ATOMIC_RELAXED) <= s_region - bytes;
}

uint8_t* spu_egpu_alloc(uint32_t bytes, uint32_t* word_off, uint32_t* gen)
{
    if (!spu_egpu_ready()) return NULL;
    const uint32_t g = spu_egpu_gen(), r = g % s_nreg;
    egpu_region* R = &s_reg[r];
    egpu_tslot* const pinning_slot = egpu_append_on() ? egpu_tslot_get() : NULL;
    if (egpu_append_on() && !pinning_slot) {   /* no memory for a slot: this thread publishes nothing */
        SPU_EGPU_ADD(no_room, 1);
        return NULL;
    }
    if (pinning_slot) egpu_append_pin(pinning_slot, r);
    else __atomic_fetch_add(&R->writers, 1u, __ATOMIC_SEQ_CST);
#define EGPU_ALLOC_UNPIN() \
    (pinning_slot ? egpu_append_unpin(pinning_slot, r) : (void)__atomic_fetch_sub(&R->writers, 1u, __ATOMIC_RELEASE))
    if (__atomic_load_n(&R->gen, __ATOMIC_SEQ_CST) != g) {   /* being emptied (this thread was held up for frames) */
        EGPU_ALLOC_UNPIN();
        SPU_EGPU_ADD(no_room, 1);
        return NULL;
    }
    if (s_pressure) {
        uint32_t at;
        if (!egpu_reserve_span(&R->span,bytes,&at,0)) {
            EGPU_ALLOC_UNPIN();
            SPU_EGPU_ADD(no_room,1);
            return NULL;
        }
        *word_off=at>>2;
        *gen=g;
        return s_upload.ring+at;
    }
    uint32_t off = __atomic_load_n(&R->used, __ATOMIC_RELAXED);
    do {
        if (!bytes || bytes > s_region || off > s_region - bytes) {
            EGPU_ALLOC_UNPIN();
            SPU_EGPU_ADD(no_room, 1);
            return NULL;
        }
        /* Commit only successful reservations. Publication still owns the
         * visibility of the payload, and the writer pin prevents an ABA. */
    } while (!__atomic_compare_exchange_n(&R->used, &off, (off + bytes + 15u) & ~15u,
                                           1, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    const uint32_t at = r * s_region + off;
    *word_off = at >> 2;
    *gen = g;
    return s_upload.ring + at;
#undef EGPU_ALLOC_UNPIN
}

/* A writer pin held outside spu_egpu_alloc (the bone pool writes into the current region), and the pin of an allocation whose item is
 * never published. It sits wherever spu_egpu_alloc puts it: on the calling thread's slot in append mode, in the region's counter
 * otherwise. 0 = the thread has no slot and cannot pin; nothing is held then. */
typedef struct { egpu_tslot* slot; uint32_t region; } egpu_region_pin;

static int egpu_pin_region(uint32_t region, egpu_region_pin* pin)
{
    pin->region = region;
    pin->slot = egpu_append_on() ? egpu_tslot_get() : NULL;
    if (egpu_append_on() && !pin->slot) return 0;
    if (pin->slot) egpu_append_pin(pin->slot, region);
    else __atomic_fetch_add(&s_reg[region].writers, 1u, __ATOMIC_SEQ_CST);
    return 1;
}

static void egpu_unpin_region(const egpu_region_pin* pin)
{
    if (pin->slot) egpu_append_unpin(pin->slot, pin->region);
    else __atomic_fetch_sub(&s_reg[pin->region].writers, 1u, __ATOMIC_RELEASE);
}

static void egpu_abandon_allocation(uint32_t generation)
{
    const egpu_region_pin held = { egpu_append_on() ? egpu_tslot_get() : NULL, generation % s_nreg };
    egpu_unpin_region(&held);
}

#include "spu_edge_record.inc"
#include "spu_edge_upload.inc"
#include "spu_edge_idx_payload.inc"   /* PS3_EDGE_IDX_SHARE */
#include "spu_edge_idx.inc"   /* PS3_EDGE_IDX_GPU */
#include "spu_edge_bones.inc"
#ifndef SPU_EMESH_EXTERNAL_STORE   /* a host test that links its own store */
#include "spu_edge_mesh.inc"   /* PS3_EDGE_NATIVE_JOB */
#endif

void spu_egpu_stamp(uint64_t seq, uint8_t out[16])
{
    const uint32_t m = 0x55504745u, nm = ~m;   /* 'EGPU' */
    memcpy(out, &m, 4);
    memcpy(out + 4, &seq, 8);
    memcpy(out + 12, &nm, 4);
}

static unsigned long long egpu_overwrite_locked(uint32_t lo, uint32_t hi, uint64_t keep, int publisher);

/* s_mu protects every ordered access. Retirement walks all physical slots
 * once, so it needs no indirection and never consults a retired index. */
static inline unsigned egpu_slot(const egpu_region* R, unsigned rank)
{
    return R->shifted ? R->order[rank] : rank;
}

/* Last start at or before ea. Inserting after it preserves duplicate order,
 * including tombstones, which also bound the read-reuse interval. */
static int egpu_search(const egpu_region* R, uint32_t ea)
{
    int lo = 0, hi = (int)R->n - 1, at = -1;
    while (lo <= hi) {
        const int m = (lo + hi) >> 1;
        if (R->it[egpu_slot(R,m)].ea0 <= ea) { at = m; lo = m + 1; } else hi = m - 1;
    }
    return at;
}

static void egpu_insert(egpu_region* R, const spu_egpu_item* it)
{
    /* A mostly ascending frame keeps the original layout. On the first
     * displacement of at least 1 KiB, switch once to moving 16-bit slots.
     * The sorted prefix makes the initial permutation the identity. */
    enum { MIN_SHIFT = 1024 / sizeof(spu_egpu_item) };
    const uint32_t n = R->n;
    uint32_t i = n;
    if (!R->shifted && !(s_registry_index && n >= MIN_SHIFT && R->it[n-MIN_SHIFT].ea0 > it->ea0)) {
        while (i > 0 && R->it[i - 1].ea0 > it->ea0) { R->it[i] = R->it[i - 1]; i--; }
        R->it[i] = *it;
    } else {
        if (!R->shifted)
            for (uint32_t j = 0; j < n; ++j) R->order[j] = (uint16_t)j;
        if (R->it[R->order[n-1]].ea0 > it->ea0) {
            i = (uint32_t)(egpu_search(R,it->ea0) + 1);
            memmove(&R->order[i+1], &R->order[i], (n-i) * sizeof R->order[0]);
            R->shifted += n-i;
        }
        R->order[i] = (uint16_t)n;
        R->it[n] = *it;
    }
    R->n = n + 1;
}

typedef enum {
    EGPU_INSERT_ASSIGN_SEQ,
    EGPU_INSERT_STAMPED,
    EGPU_INSERT_REFUSED
} egpu_insert_mode;

/* A rejected publication (the region is gone or full) still overwrites the PUT's range. */
static int egpu_publish_locked(egpu_region* R, spu_egpu_item* it, uint32_t lo, uint32_t hi, egpu_insert_mode insert_mode, int invalidate_now,
                               spu_egpu_commit_probe* probe, uint64_t* mark, unsigned long long* hits)
{
    int ok = 0;
    const int cells = s_live_cells;
    if (cells) egpu_cell_write_step();
    if (hi > lo) {
        const int cells_clear = cells && egpu_cells_clear(lo,hi);
        EGPU_LAP(probe, *mark, cells_wall);
        if (cells_clear) {
            __atomic_fetch_add(&s_cell_combined_skips, 1, __ATOMIC_RELAXED);
            if (probe) probe->cell_skips++;
        } else {
            *hits = egpu_overwrite_locked(lo,hi,0,1);
            EGPU_LAP(probe, *mark, overwrite_wall);
            if (probe) {
                probe->overwrites++;
                probe->overwrite_hits += *hits;
            }
        }
    }
    if (insert_mode != EGPU_INSERT_REFUSED && __atomic_load_n(&R->gen, __ATOMIC_SEQ_CST) == it->gen && R->n < EGPU_CAP) {
        if (__atomic_load_n(&s_page_filter,__ATOMIC_ACQUIRE)) egpu_tag_pages(it->ea0,it->need);
        EGPU_LAP(probe, *mark, tag_wall);
        if (insert_mode == EGPU_INSERT_ASSIGN_SEQ) it->seq = ++s_seq.value;
        egpu_insert(R,it);
        EGPU_LAP(probe, *mark, insert_wall);
        if (cells && it->need) {
            egpu_cell_change(it, 1);
            ++R->live;
        }
        EGPU_LAP(probe, *mark, cells_wall);
        if (it->need > R->maxneed) R->maxneed = it->need;
        const uint32_t end = it->ea0 + it->need;
        if (!R->hi || it->ea0 < R->lo) R->lo = it->ea0;
        if (end > R->hi) R->hi = end;
        if (it->ea0 < s_any_lo || end > s_any_hi) {
            if (it->ea0 < s_any_lo) __atomic_store_n(&s_any_lo, it->ea0, __ATOMIC_RELEASE);
            if (end > s_any_hi) __atomic_store_n(&s_any_hi, end, __ATOMIC_RELEASE);
            if (s_read_reuse) egpu_share_bounds(s_any_lo,s_any_hi);
        }
        EGPU_LAP(probe, *mark, bounds_wall);
        ok = 1;
    }
    if (invalidate_now && (ok || *hits)) egpu_invalidate_reads();
    EGPU_LAP(probe, *mark, invalidate_wall);
    if (cells) egpu_cell_write_step();
    return ok;
}

/* A staged item counts as published: every lock-free test that could skip s_mu reads the staging slots first, so no reader misses it. */
static inline int egpu_pub_fast(void) { return __atomic_load_n(&s_pub_fast, __ATOMIC_RELAXED); }
static inline uint64_t egpu_stage_ready_slots(void) { return __atomic_load_n(&s_stage_ready, __ATOMIC_ACQUIRE); }

/* 0 = a publisher was rewriting the slot meanwhile. */
static int egpu_stage_bounds(const egpu_stage_slot* slot, uint32_t out[4])
{
    const uint32_t before = __atomic_load_n(&slot->version, __ATOMIC_ACQUIRE);
    if (before & 1u) return 0;
    out[0] = __atomic_load_n(&slot->hull_lo, __ATOMIC_RELAXED);
    out[1] = __atomic_load_n(&slot->hull_hi, __ATOMIC_RELAXED);
    out[2] = __atomic_load_n(&slot->item_lo, __ATOMIC_RELAXED);
    out[3] = __atomic_load_n(&slot->item_hi, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return before == __atomic_load_n(&slot->version, __ATOMIC_RELAXED);
}

/* 1 = a staged item may overlap [lo, hi) or a slot was unreadable: the caller must take s_mu. */
static int egpu_stage_touches(uint64_t lo, uint64_t hi)
{
    for (uint64_t ready = egpu_stage_ready_slots(); ready; ready &= ready - 1u) {
        uint32_t bounds[4];
        if (!egpu_stage_bounds(&s_stage[__builtin_ctzll(ready)], bounds)) {
            __atomic_fetch_add(&s_pub_stats.unreadable, 1, __ATOMIC_RELAXED);
            return 1;
        }
        if (lo < bounds[1] && bounds[0] < hi) return 1;
    }
    return 0;
}

/* 0 = a slot was unreadable; *hi 0 means no bounds yet. */
static int egpu_stage_widen(uint32_t* lo, uint32_t* hi)
{
    for (uint64_t ready = egpu_stage_ready_slots(); ready; ready &= ready - 1u) {
        uint32_t bounds[4];
        if (!egpu_stage_bounds(&s_stage[__builtin_ctzll(ready)], bounds)) {
            __atomic_fetch_add(&s_pub_stats.unreadable, 1, __ATOMIC_RELAXED);
            return 0;
        }
        if (bounds[3] <= bounds[2]) continue;
        if (!*hi || bounds[2] < *lo) *lo = bounds[2];
        if (bounds[3] > *hi) *hi = bounds[3];
    }
    return 1;
}

/* Oldest stamp first, so items put in together keep the order their stamps give. */
static void egpu_apply_staged_locked(void)
{
    if (!egpu_stage_ready_slots()) return;
    egpu_stage_slot* batch[STAGE_SLOTS];
    unsigned count = 0;
    for (uint64_t ready = egpu_stage_ready_slots(); ready; ready &= ready - 1u) {
        egpu_stage_slot* slot = &s_stage[__builtin_ctzll(ready)];
        unsigned at = count++;
        while (at && batch[at - 1]->item.seq > slot->item.seq) { batch[at] = batch[at - 1]; at--; }
        batch[at] = slot;
    }
    for (unsigned i = 0; i < count; i++) {
        egpu_stage_slot* slot = batch[i];
        egpu_region* R = &s_reg[slot->item.gen % s_nreg];
        unsigned long long hits = 0;
        egpu_publish_locked(R, &slot->item, slot->put_lo, slot->put_hi, EGPU_INSERT_STAMPED, 0, NULL, NULL, &hits);
        if (hits) SPU_EGPU_ADD(overwritten, hits);
        __atomic_fetch_sub(&R->writers, 1u, __ATOMIC_RELEASE);
        const uint64_t bit = UINT64_C(1) << (slot - s_stage);
        __atomic_fetch_and(&s_stage_ready, ~bit, __ATOMIC_RELEASE);
        __atomic_fetch_and(&s_stage_claimed, ~bit, __ATOMIC_RELEASE);
    }
    __atomic_fetch_add(&s_pub_stats.drained, count, __ATOMIC_RELAXED);
}

static inline void egpu_lock(void)
{
    pthread_mutex_lock(&s_mu);
    if (egpu_pub_fast()) egpu_apply_staged_locked();
}

static inline void egpu_unlock(void)
{
    if (egpu_pub_fast()) egpu_apply_staged_locked();
    pthread_mutex_unlock(&s_mu);
}

/* For a thread that waits on a frame turnover: only the next lock holder would otherwise put staged items in. */
static void egpu_drain_if_free(void)
{
    if (!egpu_stage_ready_slots() || pthread_mutex_trylock(&s_mu)) return;
    egpu_unlock();
}

/* Without a reserved slot a staged item could find the table full once it is put in. */
static int egpu_reserve_slot(egpu_region* R)
{
    uint32_t reserved = __atomic_load_n(&R->reserved, __ATOMIC_RELAXED);
    do {
        if (reserved >= EGPU_CAP) return 0;
    } while (!__atomic_compare_exchange_n(&R->reserved, &reserved, reserved + 1u, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    return 1;
}

/* 0 = every slot is taken. */
static int egpu_stage_publish(const spu_egpu_item* it, uint32_t lo, uint32_t hi)
{
    uint64_t claimed = __atomic_load_n(&s_stage_claimed, __ATOMIC_RELAXED);
    unsigned index;
    for (;;) {
        if (!~claimed) return 0;
        index = (unsigned)__builtin_ctzll(~claimed);
        if (__atomic_compare_exchange_n(&s_stage_claimed, &claimed, claimed | (UINT64_C(1) << index), 1,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
    }
    egpu_stage_slot* slot = &s_stage[index];
    const uint32_t version = __atomic_load_n(&slot->version, __ATOMIC_RELAXED);
    __atomic_store_n(&slot->version, version + 1u, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    slot->item = *it;
    slot->put_lo = lo;
    slot->put_hi = hi;
    uint32_t item_lo = 0, item_hi = 0, hull_lo = 0, hull_hi = 0;
    if (it->need) {
        item_lo = hull_lo = it->ea0;
        item_hi = hull_hi = it->ea0 + it->need;
    }
    if (hi > lo) {
        if (hull_hi <= hull_lo || lo < hull_lo) hull_lo = lo;
        if (hi > hull_hi) hull_hi = hi;
    }
    __atomic_store_n(&slot->hull_lo, hull_lo, __ATOMIC_RELAXED);
    __atomic_store_n(&slot->hull_hi, hull_hi, __ATOMIC_RELAXED);
    __atomic_store_n(&slot->item_lo, item_lo, __ATOMIC_RELAXED);
    __atomic_store_n(&slot->item_hi, item_hi, __ATOMIC_RELAXED);
    __atomic_store_n(&slot->version, version + 2u, __ATOMIC_RELEASE);
    __atomic_fetch_or(&s_stage_ready, UINT64_C(1) << index, __ATOMIC_RELEASE);
    egpu_invalidate_reads();
    return 1;
}

/* Finish the writer pin once, including a rejected publication. Payload copies
 * precede this section. No guest PUT can run until its invalidation returns. */
static int egpu_commit(spu_egpu_item* it, uint32_t lo, uint32_t hi)
{
    if (egpu_append_on()) return egpu_commit_append(it, lo, hi);
    egpu_region* R = &s_reg[it->gen % s_nreg];
    int ok = 0;
    const int fast = egpu_pub_fast();
    const int combined = hi > lo;
    const uint64_t start = combined ? egpu_put_start() : 0;
    spu_egpu_commit_probe sampled_here;
    spu_egpu_commit_probe* probe = t_commit_probe;
    if (!probe && start) {
        memset(&sampled_here, 0, sizeof sampled_here);
        probe = &sampled_here;
    }
    uint64_t (*const cpu_clock)(void) = probe ? probe->cpu_clock : NULL;
    uint64_t mark = 0, cpu_before_lock = 0, cpu_at_lock = 0, locked_at = 0;
    if (probe) {
        cpu_before_lock = cpu_clock ? cpu_clock() : 0;
        mark = egpu_ns();
    }
    unsigned long long hits = 0;
    uint64_t locked = 0;
    int staged = 0, hold_lock = 1, has_reserved_slot = 0;
    if (fast) {
        hold_lock = 0;
        const int region_open = __atomic_load_n(&R->gen, __ATOMIC_SEQ_CST) == it->gen;
        if (region_open && egpu_reserve_slot(R)) {
            has_reserved_slot = 1;
            it->seq = __atomic_add_fetch(&s_seq.value, 1u, __ATOMIC_RELAXED);
            if (!pthread_mutex_trylock(&s_mu)) hold_lock = 1;
            else if (egpu_stage_publish(it, lo, hi)) staged = 1;
            else {
                __atomic_fetch_add(&s_pub_stats.stage_full, 1, __ATOMIC_RELAXED);
                pthread_mutex_lock(&s_mu);
                hold_lock = 1;
            }
        } else {
            if (region_open) __atomic_fetch_add(&s_pub_stats.reserve_full, 1, __ATOMIC_RELAXED);
            if (combined) {
                pthread_mutex_lock(&s_mu);
                hold_lock = 1;
            }
        }
    } else {
        pthread_mutex_lock(&s_mu);
    }
    if (staged) {
        __atomic_fetch_add(&s_pub_stats.staged, 1, __ATOMIC_RELAXED);
        if (probe) {
            probe->wait_wall += egpu_ns() - mark;
            probe->commits++;
            probe->staged++;
        }
        ok = 1;
        egpu_drain_if_free();
    } else if (hold_lock) {
        locked = start ? egpu_ns() : 0;
        if (probe) {
            locked_at = egpu_ns();
            probe->wait_wall += locked_at - mark;
            mark = locked_at;
            cpu_at_lock = cpu_clock ? cpu_clock() : 0;
            probe->wait_cpu += cpu_at_lock - cpu_before_lock;
            probe->commits++;
        }
        if (fast) {
            __atomic_fetch_add(&s_pub_stats.direct, 1, __ATOMIC_RELAXED);
            egpu_apply_staged_locked();
            ok = egpu_publish_locked(R, it, lo, hi, has_reserved_slot ? EGPU_INSERT_STAMPED : EGPU_INSERT_REFUSED, 1, probe, &mark, &hits);
            egpu_apply_staged_locked();
        } else {
            ok = egpu_publish_locked(R, it, lo, hi, EGPU_INSERT_ASSIGN_SEQ, 1, probe, &mark, &hits);
            if (egpu_check_on()) egpu_check_publish(R, it, lo, hi, ok, hits);
        }
        pthread_mutex_unlock(&s_mu);
        if (probe) {
            const uint64_t unlocked_at = egpu_ns();
            probe->hold_wall += unlocked_at - locked_at;
            mark = unlocked_at;
            probe->hold_cpu += (cpu_clock ? cpu_clock() : 0) - cpu_at_lock;
        }
        if (start) egpu_put_sample(start,locked,hits);
    }
    if (combined) __atomic_fetch_add(&s_put_stats.combined, 1, __ATOMIC_RELAXED);
    if (hits) SPU_EGPU_ADD(overwritten, hits);
    if (!staged) __atomic_fetch_sub(&R->writers, 1u, __ATOMIC_RELEASE);
    if (ok) SPU_EGPU_ADD(published, 1);
    else SPU_EGPU_ADD(table_full, 1);
    EGPU_LAP(probe, mark, after_wall);
    if (probe == &sampled_here) egpu_put_split_record(probe);
    if (fast) __atomic_thread_fence(__ATOMIC_RELEASE);
    return ok;
}

int spu_egpu_publish(spu_egpu_item* it) { return egpu_commit(it,0,0); }
int spu_egpu_publish_put(spu_egpu_item* it, uint32_t lo, uint32_t hi)
{
    return egpu_commit(it,lo,hi);
}

/* the region of the frame d back, while intact (d < R; s_mu held) */
static egpu_region* egpu_region_back(uint32_t cur, uint32_t d)
{
    /* With four pressure frames the generation wraps exactly on a
     * region boundary. A matching nonempty record from before wrap
     * remains live. The empty initial slots are rejected below. */
    if (d > cur && !s_pressure) return NULL;
    const uint32_t g = cur - d;
    egpu_region* R = &s_reg[g % s_nreg];
    return __atomic_load_n(&R->gen, __ATOMIC_ACQUIRE) == g && R->n ? R : NULL;
}

void spu_egpu_revoke(uint32_t ea0, uint64_t seq)
{
    if (egpu_append_on()) {
        egpu_append_revoke(ea0, seq);
        SPU_EGPU_ADD(revoked, 1);
        return;
    }
    egpu_lock();
    const int cells = s_live_cells;
    const uint32_t cur = s_gen;
    int done = 0;
    for (uint32_t d = 0; d < s_nreg && !done; d++) {
        egpu_region* R = egpu_region_back(cur, d);
        if (!R) continue;
        for (int j = egpu_search(R, ea0); j >= 0; j--) {
            spu_egpu_item* c = &R->it[egpu_slot(R,j)];
            if (c->ea0 != ea0) break;
            if (c->seq == seq) {
                if (cells) egpu_cell_write_step();
                egpu_cell_kill(R,c,cells);
                done = 1;
                break;
            }
        }
    }
    if (done) egpu_invalidate_reads();
    if (done && cells) egpu_cell_write_step();
    if (egpu_check_on()) egpu_append_revoke_core(ea0, seq);
    egpu_unlock();
    SPU_EGPU_ADD(revoked, 1);
}

static unsigned long long egpu_overwrite_locked(uint32_t lo, uint32_t hi, uint64_t keep, int publisher)
{
    unsigned long long n = 0;
    const int cells = s_live_cells;
    const uint32_t cur = s_gen;
    for (uint32_t d = 0; d < s_nreg; d++) {
        egpu_region* R = egpu_region_back(cur, d);
        if (!R || hi <= R->lo || lo >= R->hi || (cells && !R->live)) continue;
        for (int j = egpu_search(R, hi - 1u); j >= 0; j--) {
            spu_egpu_item* c = &R->it[egpu_slot(R,j)];
            if (c->ea0 + R->maxneed <= lo) break;
            if (c->need && c->ea0 + c->need > lo && c->seq != keep) {
                if (cells && !publisher && !n) egpu_cell_write_step();
                egpu_cell_kill(R,c,cells);
                n++;
            }
        }
    }
    if (!publisher && n) {
        egpu_invalidate_reads();
        if (cells) egpu_cell_write_step();
    }
    return n;
}

void spu_egpu_revoke_range(uint32_t lo, uint32_t hi, uint64_t keep)
{
    if (hi <= lo) return;
    if (egpu_append_on()) {
        egpu_tslot* const slot = egpu_tslot_get();
        const int trace = spu_egpu_put_batch();
        const uint64_t start = trace ? egpu_put_start() : 0;
        int reached = 0;
        const unsigned long long n = egpu_append_kill_range(slot, lo, hi, keep, &reached);
        if (start) egpu_put_sample(start, start, n);
        if (trace && reached && slot) egpu_count_thread(&slot->put_separate);
        if (n) SPU_EGPU_ADD(overwritten, n);
        return;
    }
    const int check = egpu_check_on();
    if (!check && !(egpu_pub_fast() && egpu_stage_touches(lo, hi))) {
        if (hi <= __atomic_load_n(&s_any_lo, __ATOMIC_ACQUIRE) || lo >= __atomic_load_n(&s_any_hi, __ATOMIC_ACQUIRE))
            return;
        if (__atomic_load_n(&s_page_filter,__ATOMIC_ACQUIRE) && egpu_gap(lo,hi-1u)) {
            __atomic_fetch_add(&s_page_revoke_skips,1,__ATOMIC_RELAXED);
            return;
        }
        if (s_live_cells && egpu_cell_gap(lo,hi)) {
            __atomic_fetch_add(&s_cell_skips, 1, __ATOMIC_RELAXED);
            return;
        }
    }
    const int trace = spu_egpu_put_batch();
    const uint64_t start = trace ? egpu_put_start() : 0;
    egpu_lock();
    const uint64_t locked = start ? egpu_ns() : 0;
    const unsigned long long n = egpu_overwrite_locked(lo,hi,keep,0);
    if (check) {
        int reached = 0;
        egpu_check_compare("overwritten by a PUT", lo, n, egpu_append_kill_core(lo, hi, keep, &reached));
    }
    egpu_unlock();
    if (start) egpu_put_sample(start,locked,n);
    if (trace) __atomic_fetch_add(&s_put_stats.separate, 1, __ATOMIC_RELAXED);
    if (n) SPU_EGPU_ADD(overwritten, n);
}

int spu_egpu_find(uint32_t ea, spu_egpu_item* out)
{
    SPU_EGPU_ADD(finds, 1);
    if (egpu_append_on()) {
        const int found = egpu_append_find(ea, out);
        if (found) SPU_EGPU_ADD(found, 1);
        return found;
    }
    const int reuse = s_read_reuse;
    if (reuse && ea >= t_read.first && ea < t_read.end &&
        t_read.epoch == __atomic_load_n(&s_read_epoch, __ATOMIC_ACQUIRE)) {
        *out = t_read.item;
        __atomic_fetch_add(&s_reused_reads,1,__ATOMIC_RELAXED);
        SPU_EGPU_ADD(found, 1);
        return 1;
    }
    /* Staged items first: one put into the table after this scan is already in the filters. */
    if (__atomic_load_n(&s_page_filter,__ATOMIC_ACQUIRE) && !(egpu_pub_fast() && egpu_stage_touches(ea, (uint64_t)ea + 1u)) &&
        egpu_gap(ea,ea)) {
        __atomic_fetch_add(&s_page_find_skips,1,__ATOMIC_RELAXED);
        return 0;
    }
    int found = 0;
    pthread_mutex_lock(&s_mu);
    /* Before the drain: a publisher bumps the epoch after it stages, so a bump this read misses leaves the copy below stale. */
    const uint64_t epoch = reuse ? __atomic_load_n(&s_read_epoch, __ATOMIC_ACQUIRE) : 1;
    if (egpu_pub_fast()) egpu_apply_staged_locked();
    uint32_t limit = UINT32_MAX;
    const uint32_t cur = s_gen;
    unsigned covering = 0;
    for (uint32_t d = 0; d < s_nreg && !found; d++) {
        const egpu_region* R = egpu_region_back(cur, d);
        if (!R || ea >= R->hi) continue;
        if (ea < R->lo) {
            if (reuse && R->lo < limit) limit = R->lo;
            continue;
        }
        /* Any interval starting at or before ea that lost here cannot
         * overtake the winner before it ends. A later start can, even
         * in a newer region which contained no match at ea. */
        const int last = egpu_search(R, ea);
        const uint32_t next = (uint32_t)(last + 1);
        if (reuse && next < R->n) {
            const uint32_t start = R->it[egpu_slot(R,next)].ea0;
            if (start < limit) limit = start;
        }
        uint64_t best = 0;
        covering = 0;
        for (int j = last; j >= 0; j--) {
            const spu_egpu_item* c = &R->it[egpu_slot(R,j)];
            if (c->ea0 + R->maxneed <= ea) break;
            if (ea - c->ea0 >= c->need) continue;
            covering++;
            if (c->seq > best) { best = c->seq; *out = *c; found = 1; }
        }
    }
    if (egpu_check_on()) {
        spu_egpu_item appended;
        unsigned appended_covering = 0;
        const int appended_found = egpu_append_find_core(ea, &appended, &appended_covering);
        egpu_check_compare_items("find", ea, found, out, covering, appended_found, &appended, appended_covering);
    }
    egpu_unlock();
    if (found && !(epoch & 1u)) {
        const uint32_t end = out->ea0 + out->need;
        t_read.item = *out;
        t_read.epoch = epoch;
        t_read.first = ea;
        t_read.end = end < limit ? end : limit;
    }
    if (found) SPU_EGPU_ADD(found, 1);
    return found;
}

/* Unfiltered lookup, also used as the reference for page-filter tests. */
int spu_egpu_peek(uint32_t ea, spu_egpu_item* out)
{
    if (egpu_append_on()) return egpu_append_find(ea, out);
    int found = 0;
    egpu_lock();
    const uint32_t cur = s_gen;
    unsigned covering = 0;
    for (uint32_t d = 0; d < s_nreg && !found; d++) {
        const egpu_region* R = egpu_region_back(cur, d);
        if (!R || ea < R->lo || ea >= R->hi) continue;
        uint64_t best = 0;
        covering = 0;
        for (int j = egpu_search(R, ea); j >= 0; j--) {
            const spu_egpu_item* c = &R->it[egpu_slot(R,j)];
            if (c->ea0 + R->maxneed <= ea) break;
            if (ea - c->ea0 >= c->need) continue;
            covering++;
            if (c->seq > best) { best = c->seq; *out = *c; found = 1; }
        }
    }
    if (egpu_check_on()) {
        spu_egpu_item appended;
        unsigned appended_covering = 0;
        const int appended_found = egpu_append_find_core(ea, &appended, &appended_covering);
        egpu_check_compare_items("peek", ea, found, out, covering, appended_found, &appended, appended_covering);
    }
    egpu_unlock();
    return found;
}

void spu_egpu_bounds(uint32_t* lo, uint32_t* hi)
{
    if (egpu_append_on()) {
        egpu_append_bounds(lo, hi);
        return;
    }
    if (s_read_reuse && !(__atomic_load_n(&s_read_epoch,__ATOMIC_ACQUIRE) & 1u)) {
        /* Staged items first: one put into the table after this scan is already in the bounds read below. */
        uint32_t staged_lo = ~0u, staged_hi = 0;
        if (!egpu_pub_fast() || egpu_stage_widen(&staged_lo, &staged_hi)) {
            const uint64_t pair = __atomic_load_n(&s_packed_bounds,__ATOMIC_ACQUIRE);
            uint32_t l = (uint32_t)pair, z = (uint32_t)(pair >> 32);
            if (staged_hi) {
                if (!z || staged_lo < l) l = staged_lo;
                if (staged_hi > z) z = staged_hi;
            }
            *lo = l;
            *hi = z;
            return;
        }
    }
    uint32_t l = 0, z = 0;
    egpu_lock();
    const uint32_t cur = s_gen;
    for (uint32_t d = 0; d < s_nreg; d++) {
        const egpu_region* R = egpu_region_back(cur, d);
        if (!R || !R->hi) continue;
        if (!z || R->lo < l) l = R->lo;
        if (R->hi > z) z = R->hi;
    }
    if (egpu_check_on()) {
        uint32_t appended_lo, appended_hi;
        egpu_append_bounds_core(&appended_lo, &appended_hi);
        egpu_check_compare("bounds low", l, l, appended_lo);
        egpu_check_compare("bounds high", z, z, appended_hi);
    }
    egpu_unlock();
    *lo = l; *hi = z;
}

int spu_egpu_stamp_ok(const spu_egpu_item* it, const uint8_t* host_ea0)
{
    uint8_t s[16];
    spu_egpu_stamp(it->seq, s);
    const int ok = !memcmp(s, host_ea0, 16);
    if (!ok) SPU_EGPU_ADD(stale_stamp, 1);
    return ok;
}

void spu_egpu_set_materializer(void (*fn)(const spu_egpu_item*, const uint8_t*, uint8_t*)) { s_mat = fn; }

int spu_egpu_materialize(const spu_egpu_item* it, uint8_t* host_ea0)
{
    if (!s_mat || !s_upload.ring) return 0;
    s_mat(it, s_upload.ring, host_ea0);
    spu_egpu_revoke(it->ea0, it->seq);
    SPU_EGPU_ADD(materialized, 1);
    return 1;
}

/* The turnover's first act: nothing may allocate in, publish into or look through the region of frame g - R any more. CHECK mode closes
 * it under s_mu: each of its comparisons asks both tables one question under one hold of the lock, and a region that closed between
 * the two answers (the locked table first) made them differ for no reason. The other modes close without the lock, on purpose: the
 * writers whose pins the turnover waits for need that lock to commit. */
static void egpu_close_region(egpu_region* R, uint32_t g)
{
    const uint32_t closed_gen = s_pressure ? g - 1u : ~0u;
    const int under_lock = egpu_check_on();
    if (under_lock) pthread_mutex_lock(&s_mu);
    __atomic_store_n(&R->gen, closed_gen, __ATOMIC_SEQ_CST);
    if (under_lock) pthread_mutex_unlock(&s_mu);
}

void spu_egpu_frame(void)
{
    if (!s_upload.ring) return;
    const uint32_t g = s_gen + 1u;
    egpu_region* R = &s_reg[g % s_nreg];
    /* the region frame g takes over held frame g - R's items: none may be taken any more, and the GPU work of the frames that
     * could (g - 2 at the latest) has completed (the caller waited for it). An SPU thread still writing into it (held up since
     * frame g - R) is waited for: it finds the region closed at its publish. */
    if (s_read_reuse) __atomic_fetch_add(&s_read_epoch,1u,__ATOMIC_ACQ_REL);
    /* A sealed pressure region must never accept a late publisher, even
     * when its old stamp is UINT32_MAX. g-1 belongs to another slot. */
    egpu_close_region(R, g);
    const int append = egpu_append_on();
    if (append) egpu_append_wait_for_pins(R, g % s_nreg);
    else while (__atomic_load_n(&R->writers, __ATOMIC_SEQ_CST)) {
        if (egpu_pub_fast()) egpu_drain_if_free();
        sched_yield();
    }
    egpu_lock();
    /* Writers have drained. The peak now counts only reserved bytes. */
    const uint32_t demand = __atomic_load_n(&R->used, __ATOMIC_RELAXED);
    if (demand > s_demand_peak) s_demand_peak = demand;
    const int retire_cells = s_live_cells && R->live;
    if (retire_cells) {
        egpu_cell_write_step();
        egpu_cell_retire(R);
    }
    if (R->shifted) {
        __atomic_fetch_add(&s_indexed_regions,1,__ATOMIC_RELAXED);
        __atomic_fetch_add(&s_indexed_shifts,R->shifted,__ATOMIC_RELAXED);
        R->shifted = 0;
    }
    R->n = R->maxneed = R->lo = R->hi = 0;
    if (append) egpu_append_rotate_arena(g % s_nreg);
    else if (egpu_check_on()) egpu_append_reset_region(g % s_nreg);
    if (s_pressure) egpu_advance_span(R,g);
    __atomic_store_n(&R->used, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&R->reserved, 0u, __ATOMIC_RELAXED);
    spu_edge_bones_retire(g);
    __atomic_store_n(&R->gen, g, __ATOMIC_SEQ_CST);
    __atomic_store_n(&s_gen, g, __ATOMIC_RELEASE);
    {   /* the quick test's bounds again, over the regions still intact */
        uint32_t l = ~0u, z = 0;
        for (uint32_t d = 0; d < s_nreg; d++) {
            const egpu_region* Q = egpu_region_back(g, d);
            if (!Q || !Q->hi) continue;
            if (Q->lo < l) l = Q->lo;
            if (Q->hi > z) z = Q->hi;
        }
        __atomic_store_n(&s_any_lo, l, __ATOMIC_RELEASE);
        __atomic_store_n(&s_any_hi, z, __ATOMIC_RELEASE);
        if (s_read_reuse) {
            egpu_share_bounds(l,z);
            __atomic_fetch_add(&s_read_epoch,1u,__ATOMIC_RELEASE);
        }
    }
    if (retire_cells) egpu_cell_write_step();
    egpu_unlock();
    SPU_EGPU_ADD(frames, 1);
    static uint32_t s_last_native;
    if (spu_emesh_get_settings()->mode && g - s_last_native >= EGPU_HOOK_REPORT_FRAMES) {
        s_last_native = g;
        spu_emesh_report();
    }
    static uint32_t s_last;
    static int s_log = -1;
    if (s_log < 0) { const char* e = getenv("PS3RECOMP_EDGE_GPUSKIN_LOG"); s_log = e && e[0] == '1'; }
    if (s_log && g - s_last >= 60u) { s_last = g; spu_egpu_report(); s_demand_peak = 0; }
    void (*const hook)(void) = __atomic_load_n(&s_report_hook, __ATOMIC_ACQUIRE);
    static uint32_t s_last_hook;
    if (hook && g - s_last_hook >= EGPU_HOOK_REPORT_FRAMES) { s_last_hook = g; hook(); spu_egpu_record_report(); }
}

void spu_egpu_report(void)
{
    spu_egpu_fold_stats();
    spu_egpu_counters_publish();
    eg_mesh_report(s_upload.cache,spu_egpu_gen());
    spu_edge_bones_report();
    if (s_pressure) {
        const uint32_t gen=spu_egpu_gen();
        const uint64_t window=__atomic_load_n(&s_reg[gen%PRESSURE_FRAMES].span.window,__ATOMIC_RELAXED);
#define PRESSURE_STAT(k) __atomic_load_n(&s_pressure_stats.k,__ATOMIC_RELAXED)
        fprintf(stderr,"[edge-pressure] frame=%u extra_jobs=%llu extra_bytes=%llu wrap_bytes=%llu short_frames=%llu short_hints=%llu short_rejects=%llu baseline=%u capacity=%u\n",
                gen,PRESSURE_STAT(extra_jobs),PRESSURE_STAT(extra_bytes),PRESSURE_STAT(wrap_bytes),
                PRESSURE_STAT(short_frames),PRESSURE_STAT(short_hints),PRESSURE_STAT(short_rejects),
                s_region,(uint32_t)(window>>32));
#undef PRESSURE_STAT
    }
    if (s_registry_index)
        fprintf(stderr, "[edge-registry] frame=%u indexed_regions=%llu shifted_slots=%llu\n",
                spu_egpu_gen(), (unsigned long long)__atomic_load_n(&s_indexed_regions,__ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&s_indexed_shifts,__ATOMIC_RELAXED));
    if (s_live_cells) fprintf(stderr,"[edge-cells] frame=%u separate_skipped=%llu combined_skipped=%llu\n",
            spu_egpu_gen(), (unsigned long long)__atomic_load_n(&s_cell_skips,__ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&s_cell_combined_skips,__ATOMIC_RELAXED));
    if (s_read_reuse) fprintf(stderr,"[edge-read] frame=%u reused=%llu\n",spu_egpu_gen(),
            (unsigned long long)__atomic_load_n(&s_reused_reads,__ATOMIC_RELAXED));
    if (__atomic_load_n(&s_page_filter,__ATOMIC_ACQUIRE))
        fprintf(stderr,"[edge-pages] frame=%u find_skipped=%llu revoke_skipped=%llu\n",spu_egpu_gen(),
            (unsigned long long)__atomic_load_n(&s_page_find_skips,__ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&s_page_revoke_skips,__ATOMIC_RELAXED));
#define PUT_STAT(k) (unsigned long long)__atomic_load_n(&s_put_stats.k, __ATOMIC_RELAXED)
    if (spu_egpu_put_batch())
        fprintf(stderr, "[edge-put] frame=%u combined=%llu separate=%llu copies_saved=%llu samples=%llu hits=%llu wait_ns=%llu hold_unlock_ns=%llu"
                " commit_samples=%llu commit_wait_ns=%llu commit_hold_ns=%llu commit_cells_ns=%llu commit_overwrite_ns=%llu commit_tag_ns=%llu"
                " commit_insert_ns=%llu commit_bounds_ns=%llu commit_invalidate_ns=%llu commit_after_ns=%llu\n",
                spu_egpu_gen(), PUT_STAT(combined) + egpu_put_thread_total(offsetof(egpu_tslot, put_combined)),
                PUT_STAT(separate) + egpu_put_thread_total(offsetof(egpu_tslot, put_separate)), PUT_STAT(copies_saved),
                PUT_STAT(samples), PUT_STAT(hits), PUT_STAT(wait_ns), PUT_STAT(hold_ns),
                PUT_STAT(split_commits), PUT_STAT(split_wait_ns), PUT_STAT(split_hold_ns), PUT_STAT(split_cells_ns),
                PUT_STAT(split_overwrite_ns), PUT_STAT(split_tag_ns), PUT_STAT(split_insert_ns), PUT_STAT(split_bounds_ns),
                PUT_STAT(split_invalidate_ns), PUT_STAT(split_after_ns));
#undef PUT_STAT
    if (egpu_pub_fast()) {
#define PUB_STAT(k) (unsigned long long)__atomic_load_n(&s_pub_stats.k, __ATOMIC_RELAXED)
        fprintf(stderr, "[edge-pub] frame=%u direct=%llu staged=%llu stage_full=%llu reserve_full=%llu drained=%llu unreadable=%llu\n",
                spu_egpu_gen(), PUB_STAT(direct), PUB_STAT(staged), PUB_STAT(stage_full), PUB_STAT(reserve_full), PUB_STAT(drained),
                PUB_STAT(unreadable));
#undef PUB_STAT
    }
    if (spu_egpu_publish_mode() != SPU_EGPU_PUB_LOCKED) egpu_append_report(spu_egpu_gen());
    const spu_egpu_stats* s = &g_spu_egpu_stats;
#define EG_STAT(field) __atomic_load_n(&s->field, __ATOMIC_RELAXED)
    fprintf(stderr, "[edge-blend] frame=%llu deferred=%llu published=%llu vertices=%llu bytes=%llu early_full=%llu materialized=%llu put_cpu=%llu retired_peak=%u capacity=%u\n",
            EG_STAT(frames), EG_STAT(blend_deferred), EG_STAT(blend_published), EG_STAT(blend_vertices),
            EG_STAT(blend_bytes), EG_STAT(blend_no_room), EG_STAT(blend_materialized),
            EG_STAT(blend_put_cpu), s_demand_peak, s_region);
#undef EG_STAT
    fprintf(stderr, "[edge-gpu] frames %llu: published %llu (no room %llu, not taken in %llu, revoked %llu, overwritten %llu); draws: finds %llu, "
                    "found %llu, stale stamp %llu, too old %llu, lost %llu; slots taken %llu in %llu jobs (frames back 0/1/2/3+: "
                    "%llu/%llu/%llu/%llu); materialized %llu (a slot the GPU cannot fill %llu)\n",
            s->frames, s->published, s->no_room, s->table_full, s->revoked, s->overwritten, s->finds, s->found, s->stale_stamp, s->too_old, s->lost,
            s->taken_slots, s->jobs, s->lag[0], s->lag[1], s->lag[2], s->lag[3], s->materialized, s->unfit);
}
