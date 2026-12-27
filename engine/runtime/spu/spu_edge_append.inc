/* spu_edge_append.inc: the lock-free item table of spu_edge_gpu.c (PS3_EDGE_PUB_APPEND). Private to that file.
 *
 * Why. With the mutex table every publish pays for the lock, a sorted insert, the prefilters and about fifteen read-modify-write
 * operations on cache lines the other workers and the renderer write as well. Here a publish needs a stamp number, one
 * compare-and-swap on a bucket head and little else; everything else it touches belongs to its own thread.
 *
 * Shape. A region (the items of one renderer frame) owns an arena of records and an array of bucket heads. An item is homed in
 * the bucket of the 2 KiB page its output starts in; a bucket is a singly linked stack of record indexes, newest first. A record
 * is complete before its index is pushed with a release compare-and-swap and never changes afterwards but for its `dead` flag,
 * so a reader that loaded a head with acquire sees whole records. Items that are too large to bound a lookback, or that wrap the
 * address space, go on a single wide list that every walk also visits. A lookup of `ea` walks the buckets from the page of `ea`
 * back by the region's reach (its largest bucketed item, in pages); a revoke of [lo, hi) walks the pages of the range plus the
 * reach. Nothing is sorted and no filter is needed: an empty bucket costs one load.
 *
 * Which item wins. Every item takes its stamp number from one global counter at publication, so the numbers follow the order
 * the publications happened in, as under the mutex. Among live items that hold the same address the lookup returns the one with
 * the highest number. The guest's own protocol normally leaves one live item per address (a PUT that overwrites an item revokes
 * it, and the ring never hands out bytes that are live), but nothing here relies on that: the lookup counts the lookups that
 * found two or more live items in the winning region (`ambiguous`) so a run shows whether the case occurs. In CHECK mode the
 * records carry a second number, `order`, taken from the append table's own counter, and the lookup picks by `order` while the
 * locked table picks by its stamp number; the comparison of the two answers therefore tests the append table's rule.
 *
 * Ownership. A thread that publishes or looks up registers a slot (a block only that thread writes, apart from readers that sum
 * its counters). The slot holds the writer pins (alloc to commit, per region: the frame turnover waits for them, as the locked
 * table always did, because the ring bytes of the region are reused at once), the thread's block of record indexes in each
 * region and its counters. A lookup or revoke brackets its walk with the slot's operation counter (odd while inside).
 *
 * Turnover without waiting for walks. The renderer must never wait for a worker thread that is only walking the table: the
 * worker may be a lower priority thread that cannot run on the renderer's core until the renderer yields it. So the frame turnover
 * closes the region's gen, waits for the writer pins only (see above), and retires the region's arena instead of rewriting it: it
 * records which slots were inside a walk at that moment (the odd operation counters it saw) and hands the region a different,
 * clean arena. A retired arena is reused only after every one of those walks has ended, which a later turnover finds out by
 * comparing counters (one load a slot). There are APPEND_SPARE_ARENAS more arenas than regions. If a walker is held up for so many
 * frames that none is clean, the region starts without an arena and refuses its publications (they take the CPU path, as a full
 * region does); the counters `arena_deferrals` and `arena_starved` show how often that happens.
 *
 * Memory ordering (ARMv8 is weakly ordered; the pairs below are what the code relies on, `->` is "is visible to"):
 *   1. A record's bytes -> every walk that reaches it. The record is written with plain stores, then pushed with a release
 *      compare-and-swap (STLXR); a walk loads the bucket head with acquire (LDAR) and follows the `next` links. A later push is
 *      an exclusive read-modify-write of the same word, so a reader that acquires the newest head also sees the older pushes.
 *   2. The commit -> the guest bytes that tell another thread to look. The commit ends with a release fence (DMB ISH) after the
 *      push; the stamp and the PUT's bytes are stored after it. A thread that has read those bytes then starts a walk with a
 *      store-release of its operation counter (it orders the thread's earlier loads first), followed by acquire loads of the
 *      pointer, the gen and the heads. So an item whose stamp has been seen is found.
 *   3. A kill -> what the killer stores next. The kill exchanges `dead` (release); when it took anything it ends with a release
 *      fence, so the guest bytes of the PUT, or a flag stored after the call, cannot be seen before the kill. The reader orders
 *      as in 2, and its load of `dead` follows its acquire loads.
 *   4. Writer pin against the turnover (Dekker). The writer stores its pin and then loads the region's gen; the turnover stores
 *      the closed gen and then loads every pin. All four are sequentially consistent (STLR and LDAR are RCsc on ARMv8), so one
 *      side sees the other: either the writer sees the closed gen and drops out, or the turnover sees the pin and waits.
 *   5. Walk against the turnover (Dekker). A walk stores its operation counter, then loads the region's arena pointer and gen; the
 *      turnover stores the closed gen, then loads every operation counter. Either the walk sees the closed gen and skips the
 *      region, or the turnover sees the odd counter and does not reuse the arena until the counter has changed.
 *   6. The end of a walk -> the reuse of its arena. The last store of a walk is a release of the operation counter; the
 *      turnover reads it with acquire before it rewrites the arena, so no load of the walk can see the rewrite.
 *   7. The new arena -> the walks that use it. The turnover clears the arena, stores the region's arena pointer with release and
 *      then opens the gen (sequentially consistent). A walk loads the pointer with acquire and then the gen: it uses the pointer
 *      only when the gen is the one it wants, and a pointer read before a close cannot be one stored after it.
 *
 * What the table does not make atomic. A kill walk is not linearizable against an insert that runs at the same time: a kill can
 * see a short record a thread inserted and miss a longer one it inserted before, when the longer one's home page lies outside a
 * reach computed from a `maxneed` that is not up to date yet. A serial order that explains this does not exist. It needs two
 * threads that write the same guest bytes with nothing ordering them, which the guest's ring and label protocol excludes (the
 * lookup that races a kill linearizes before it, which the locked table also permits).
 *
 * Remaining shared read-modify-writes per published item: the ring reservation (alloc), the stamp counter, the bucket head, the
 * region's extent when the item widens it, and the mesh cache's set flag. */
#include <stddef.h>
#include <time.h>

enum {
    APPEND_PAGE_SHIFT = 11,
    APPEND_BUCKETS = 4096,
    APPEND_BUCKET_MASK = APPEND_BUCKETS - 1,
    APPEND_BLOCK_RECORDS = 64,
    APPEND_WIDE_NEED = 1u << 18,
    APPEND_CACHE_LINE = 64,
    APPEND_CHECK_LOG_LIMIT = 8,
    APPEND_SPARE_ARENAS = 3,
    APPEND_MAX_ARENAS = SPU_EGPU_MAX_REGIONS + APPEND_SPARE_ARENAS,
    APPEND_PIN_SPINS = 32,
    APPEND_PIN_SLEEP_NS = 100000
};
enum { APPEND_ARENA_FREE = 0, APPEND_ARENA_ATTACHED, APPEND_ARENA_DRAINING };
_Static_assert(EGPU_CAP % APPEND_BLOCK_RECORDS == 0, "the arena is whole blocks");
_Static_assert((APPEND_BUCKETS & (APPEND_BUCKETS - 1)) == 0, "the bucket count is a power of two");
_Static_assert((APPEND_WIDE_NEED >> APPEND_PAGE_SHIFT) < APPEND_BUCKETS, "a lookback never wraps onto itself");
_Static_assert(sizeof(spu_egpu_stats) % sizeof(unsigned long long) == 0, "every counter is one word");

typedef struct {
    spu_egpu_item item;
    uint64_t order;  /* the lookup's tie-break: the item's stamp number, or the append table's own count in CHECK mode */
    uint32_t next;   /* index (1-based) of the next older record of the bucket; 0 ends the list; written before the push */
    uint32_t dead;   /* 1 once revoked or overwritten */
} egpu_arec;

typedef struct {
    _Alignas(APPEND_CACHE_LINE) uint64_t extent;   /* hi << 32 | lo over every item published; 0 = none */
    uint32_t maxneed;                              /* the largest need of a bucketed item: the lookback of a walk */
    uint32_t cursor;                               /* records handed out to threads, a multiple of the block size */
    uint32_t wide_head;
    uint32_t pool_index;                           /* this arena's place in s_arena_pool */
    _Alignas(APPEND_CACHE_LINE) uint32_t heads[APPEND_BUCKETS];
    egpu_arec rec[EGPU_CAP];
} egpu_append_region;
/* The arena of each region: stored by the turnover (and set_ring) only; a walk loads it with acquire. NULL = none was clean. */
static egpu_append_region* s_app[SPU_EGPU_MAX_REGIONS];
static egpu_append_region* s_arena_pool[APPEND_MAX_ARENAS];
static uint8_t s_arena_state[APPEND_MAX_ARENAS];   /* APPEND_ARENA_*; the turnover's, under s_mu */
/* The turnover's own counts (report: [edge-pub]). */
static unsigned long long s_turnover_waits, s_turnover_wait_ns, s_arena_deferrals, s_arena_starved;

typedef struct egpu_tslot {
    uint32_t op;                                   /* odd while this thread walks the table */
    int32_t pins[SPU_EGPU_MAX_REGIONS];            /* writer pins by region, alloc to commit */
    struct { uint32_t gen, next, end; } block[SPU_EGPU_MAX_REGIONS];   /* the records still free, per region */
    unsigned long long put_combined, put_separate, ambiguous;
    spu_egpu_stats stats, stats_folded;
    eg_mesh_counts mesh;
    _Alignas(APPEND_CACHE_LINE) uint32_t drain_seen[APPEND_MAX_ARENAS];   /* the odd counter the turnover saw per retired arena; its own */
    struct egpu_tslot* next;
} __attribute__((aligned(APPEND_CACHE_LINE))) egpu_tslot;

static egpu_tslot* s_tslots;                       /* every registered slot, pushed once, never removed */
static _Thread_local egpu_tslot* t_tslot;
static _Thread_local int t_tslot_refused;
__thread spu_egpu_stats* t_spu_egpu_stats;
int g_spu_egpu_thread_stats;
static int s_append;                               /* SPU_EGPU_PUB_* */
static pthread_mutex_t s_fold_mu = PTHREAD_MUTEX_INITIALIZER;
static unsigned long long s_check_compares, s_check_mismatches, s_check_logged, s_check_ambiguous;
static uint64_t s_check_order;                     /* CHECK mode's own publication count (see `order`) */

static inline int egpu_append_on(void) { return __atomic_load_n(&s_append, __ATOMIC_RELAXED) == SPU_EGPU_PUB_APPEND; }
static inline int egpu_check_on(void) { return __atomic_load_n(&s_append, __ATOMIC_RELAXED) == SPU_EGPU_PUB_CHECK; }
int spu_egpu_publish_mode(void) { return __atomic_load_n(&s_append, __ATOMIC_RELAXED); }
const char* spu_egpu_publish_mode_name(void)
{
    switch (spu_egpu_publish_mode()) {
    case SPU_EGPU_PUB_APPEND: return "append";
    case SPU_EGPU_PUB_CHECK: return "check";
    default: return __atomic_load_n(&s_pub_fast, __ATOMIC_RELAXED) ? "locked+staged" : "locked";
    }
}
unsigned long long spu_egpu_check_mismatches(void) { return __atomic_load_n(&s_check_mismatches, __ATOMIC_RELAXED); }

/* Zeroed, cache-line aligned, never freed: workers that outlive a ring change may still hold a pointer. */
static void* egpu_append_zeroed(size_t bytes)
{
    unsigned char* const raw = (unsigned char*)calloc(1, bytes + APPEND_CACHE_LINE);
    if (!raw) return NULL;
    return (void*)(((uintptr_t)raw + APPEND_CACHE_LINE - 1) & ~(uintptr_t)(APPEND_CACHE_LINE - 1));
}

/* Where a thread's slot comes from (a test swaps it to fail). */
static void* (*s_tslot_allocator)(size_t bytes) = egpu_append_zeroed;
static int s_tslot_failure_logged;

/* NULL when no slot can be had: the thread then counts in the shared counters, its allocations are refused and its lookups find
 * nothing. It never retries (a thread that failed once keeps failing). */
static egpu_tslot* egpu_tslot_register(void)
{
    if (t_tslot_refused) return NULL;
    egpu_tslot* const slot = (egpu_tslot*)s_tslot_allocator(sizeof(egpu_tslot));
    if (!slot) {
        t_tslot_refused = 1;
        if (!__atomic_exchange_n(&s_tslot_failure_logged, 1, __ATOMIC_RELAXED))
            fprintf(stderr, "[edge-pub] no memory for a thread slot: such a thread counts in shared counters, publishes nothing and finds nothing\n");
        return NULL;
    }
    egpu_tslot* head = __atomic_load_n(&s_tslots, __ATOMIC_RELAXED);
    do { slot->next = head; } while (!__atomic_compare_exchange_n(&s_tslots, &head, slot, 1, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED));
    t_tslot = slot;
    t_spu_egpu_stats = &slot->stats;
    return slot;
}

static inline egpu_tslot* egpu_tslot_get(void)
{
    egpu_tslot* const slot = t_tslot;
    return slot ? slot : egpu_tslot_register();
}

spu_egpu_stats* spu_egpu_thread_stats_register(void)
{
    egpu_tslot* const slot = egpu_tslot_get();
    return slot ? &slot->stats : NULL;
}

static eg_mesh_counts* egpu_mesh_thread_counts(void)
{
    if (!egpu_append_on()) return NULL;
    egpu_tslot* const slot = egpu_tslot_get();
    return slot ? &slot->mesh : NULL;
}

static void egpu_mesh_counts_total(const eg_mesh_cache* cache, eg_mesh_counts* total)
{
#define MESH_SUM(field) total->field = __atomic_load_n(&cache->field, __ATOMIC_RELAXED)
    MESH_SUM(borrowed); MESH_SUM(reused); MESH_SUM(saved); MESH_SUM(hits); MESH_SUM(inserts); MESH_SUM(declines);
    MESH_SUM(contention); MESH_SUM(original_bytes); MESH_SUM(upload_bytes); MESH_SUM(rechecks_saved); MESH_SUM(full_skips);
    MESH_SUM(comparisons);
#undef MESH_SUM
    for (const egpu_tslot* slot = __atomic_load_n(&s_tslots, __ATOMIC_ACQUIRE); slot; slot = slot->next) {
#define MESH_ADD_SLOT(field) total->field += __atomic_load_n(&slot->mesh.field, __ATOMIC_RELAXED)
        MESH_ADD_SLOT(borrowed); MESH_ADD_SLOT(reused); MESH_ADD_SLOT(saved); MESH_ADD_SLOT(hits); MESH_ADD_SLOT(inserts);
        MESH_ADD_SLOT(declines); MESH_ADD_SLOT(contention); MESH_ADD_SLOT(original_bytes); MESH_ADD_SLOT(upload_bytes);
        MESH_ADD_SLOT(rechecks_saved); MESH_ADD_SLOT(full_skips); MESH_ADD_SLOT(comparisons);
#undef MESH_ADD_SLOT
    }
}

/* A new cache binding starts its counts from zero, the per-thread ones too (quiescent workers). */
static void egpu_mesh_counts_reset(void)
{
    for (egpu_tslot* slot = __atomic_load_n(&s_tslots, __ATOMIC_ACQUIRE); slot; slot = slot->next) memset(&slot->mesh, 0, sizeof slot->mesh);
}

/* Adds what each thread counted since the last call to g_spu_egpu_stats. Safe while the threads run. */
void spu_egpu_fold_stats(void)
{
    enum { WORDS = sizeof(spu_egpu_stats) / sizeof(unsigned long long) };
    pthread_mutex_lock(&s_fold_mu);
    unsigned long long* const total = (unsigned long long*)&g_spu_egpu_stats;
    for (egpu_tslot* slot = __atomic_load_n(&s_tslots, __ATOMIC_ACQUIRE); slot; slot = slot->next) {
        const unsigned long long* const counted = (const unsigned long long*)&slot->stats;
        unsigned long long* const folded = (unsigned long long*)&slot->stats_folded;
        for (unsigned i = 0; i < WORDS; i++) {
            const unsigned long long now = __atomic_load_n(&counted[i], __ATOMIC_RELAXED);
            if (now == folded[i]) continue;
            __atomic_fetch_add(&total[i], now - folded[i], __ATOMIC_RELAXED);
            folded[i] = now;
        }
    }
    pthread_mutex_unlock(&s_fold_mu);
}

static unsigned long long egpu_put_thread_total(size_t field_offset)
{
    unsigned long long sum = 0;
    for (const egpu_tslot* slot = __atomic_load_n(&s_tslots, __ATOMIC_ACQUIRE); slot; slot = slot->next)
        sum += __atomic_load_n((const unsigned long long*)((const char*)slot + field_offset), __ATOMIC_RELAXED);
    return sum;
}

static inline void egpu_count_thread(unsigned long long* counter)
{
    __atomic_store_n(counter, *counter + 1u, __ATOMIC_RELAXED);
}

/* Lookups that found two or more live items in the winning region, over every thread (APPEND) and the locked loop (CHECK). */
static unsigned long long egpu_append_ambiguous_total(void)
{
    return egpu_put_thread_total(offsetof(egpu_tslot, ambiguous)) + __atomic_load_n(&s_check_ambiguous, __ATOMIC_RELAXED);
}

/* Stamp numbers and tie-break. One global counter, taken at publication: the number follows the order of the publications, and an
 * item published after another has seen it (the lookup that found it, the ring that handed out its bytes) has the higher number.
 * Number 0 is never handed out. CHECK mode's records take `order` from a counter of the append table's own, so the number the
 * locked table gave an item and the number the append table ranks it by are independent. */
static inline uint64_t egpu_append_next_order(void)
{
    uint64_t* const counter = egpu_check_on() ? &s_check_order : &s_seq.value;
    return __atomic_add_fetch(counter, 1u, __ATOMIC_RELAXED);
}

/* Writer pins. Dekker pair with the frame turnover: a writer raises its pin, then reads the region's gen; the turnover closes the
 * gen, then reads every pin. Sequentially consistent on both sides, so one of them sees the other. */
static inline void egpu_append_pin(egpu_tslot* slot, uint32_t region)
{
    __atomic_store_n(&slot->pins[region], slot->pins[region] + 1, __ATOMIC_SEQ_CST);
}
static inline void egpu_append_unpin(egpu_tslot* slot, uint32_t region)
{
    __atomic_store_n(&slot->pins[region], slot->pins[region] - 1, __ATOMIC_RELEASE);
}
static int64_t egpu_append_pinned(uint32_t region)
{
    int64_t pinned = 0;
    for (const egpu_tslot* slot = __atomic_load_n(&s_tslots, __ATOMIC_SEQ_CST); slot; slot = slot->next)
        pinned += __atomic_load_n(&slot->pins[region], __ATOMIC_SEQ_CST);
    return pinned;
}

/* The frame turnover, after it closed the region's gen: waits until no writer holds a pin on the region (a pin lasts from the
 * allocation of the item's bytes to its commit, and the region's bytes are reused as soon as the turnover ends). It yields a few times and
 * then sleeps, so a lower priority thread can run on this core. The waits and their time are counted. */
static void egpu_append_wait_for_pins(const egpu_region* R, uint32_t region)
{
    unsigned spins = 0;
    uint64_t waiting_since = 0;
    while (__atomic_load_n(&R->writers, __ATOMIC_SEQ_CST) || egpu_append_pinned(region)) {
        if (!waiting_since) {
            waiting_since = egpu_ns();
            __atomic_store_n(&s_turnover_waits, s_turnover_waits + 1u, __ATOMIC_RELAXED);
        }
        if (spins < APPEND_PIN_SPINS) {
            spins++;
            sched_yield();
        } else {
            const struct timespec pause = { 0, APPEND_PIN_SLEEP_NS };
            nanosleep(&pause, NULL);
        }
    }
    if (waiting_since) __atomic_store_n(&s_turnover_wait_ns, s_turnover_wait_ns + (egpu_ns() - waiting_since), __ATOMIC_RELAXED);
}

/* Walks bracket themselves with the operation counter. The store is sequentially consistent and followed by the loads of the
 * region's arena pointer and gen so the turnover, which closes the gen and then reads the counters, either sees this walk or is
 * seen by it. The store also orders what the thread read before (the guest's stamp) ahead of the walk's loads. */
static inline void egpu_append_enter(egpu_tslot* slot) { __atomic_store_n(&slot->op, slot->op + 1u, __ATOMIC_SEQ_CST); }
static inline void egpu_append_leave(egpu_tslot* slot) { __atomic_store_n(&slot->op, slot->op + 1u, __ATOMIC_RELEASE); }

static inline egpu_arec* egpu_append_record(egpu_append_region* A, uint32_t index) { return &A->rec[index - 1u]; }

/* the arena of the frame d back, while its region is intact; the same rule as egpu_region_back. The pointer is read before the
 * gen: a pointer stored after a close is not seen by a thread that then reads the gen it wants (item 7 above). */
static inline egpu_append_region* egpu_append_region_back(uint32_t cur, uint32_t d)
{
    if (d > cur && !s_pressure) return NULL;
    const uint32_t g = cur - d;
    const uint32_t region = g % s_nreg;
    egpu_append_region* const arena = __atomic_load_n(&s_app[region], __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&s_reg[region].gen, __ATOMIC_SEQ_CST) != g) return NULL;
    return arena;
}

static inline uint32_t egpu_append_extent_lo(uint64_t extent) { return (uint32_t)extent; }
static inline uint32_t egpu_append_extent_hi(uint64_t extent) { return (uint32_t)(extent >> 32); }

static inline int egpu_append_is_wide(const spu_egpu_item* it)
{
    return it->need >= APPEND_WIDE_NEED || (uint64_t)it->ea0 + it->need > UINT32_MAX;
}

/* Same rule as the locked table: lo is the least start, hi the greatest end (computed in 32 bits), 0 = nothing yet. */
static void egpu_append_widen_extent(egpu_append_region* A, uint32_t ea0, uint32_t end)
{
    uint64_t seen = __atomic_load_n(&A->extent, __ATOMIC_RELAXED);
    for (;;) {
        const uint32_t lo = egpu_append_extent_lo(seen), hi = egpu_append_extent_hi(seen);
        const uint32_t new_lo = (!hi || ea0 < lo) ? ea0 : lo;
        const uint32_t new_hi = end > hi ? end : hi;
        if (new_lo == lo && new_hi == hi) return;
        if (__atomic_compare_exchange_n(&A->extent, &seen, ((uint64_t)new_hi << 32) | new_lo, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            return;
    }
}

static void egpu_append_raise_maxneed(egpu_append_region* A, uint32_t need)
{
    uint32_t seen = __atomic_load_n(&A->maxneed, __ATOMIC_RELAXED);
    while (need > seen &&
           !__atomic_compare_exchange_n(&A->maxneed, &seen, need, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

/* Pages an item that starts before `ea` can be homed in front of it (a lookback). */
static inline uint32_t egpu_append_reach(const egpu_append_region* A)
{
    return (__atomic_load_n(&A->maxneed, __ATOMIC_RELAXED) + (1u << APPEND_PAGE_SHIFT) - 2u) >> APPEND_PAGE_SHIFT;
}

/* A record slot of the region for this thread: from its block, else the next block. The exact mode (CHECK) hands out one at a time so
 * its capacity equals the locked table's (and needs no slot). 0 = the arena is full. */
static uint32_t egpu_append_take_record(egpu_tslot* slot, uint32_t region, egpu_append_region* A, uint32_t gen)
{
    if (egpu_check_on()) {
        if (__atomic_load_n(&A->cursor, __ATOMIC_RELAXED) >= EGPU_CAP) return 0;
        return __atomic_fetch_add(&A->cursor, 1u, __ATOMIC_RELAXED) + 1u;
    }
    __typeof__(slot->block[0])* const block = &slot->block[region];
    if (block->gen != gen || block->next == block->end) {
        if (__atomic_load_n(&A->cursor, __ATOMIC_RELAXED) >= EGPU_CAP) return 0;
        const uint32_t base = __atomic_fetch_add(&A->cursor, APPEND_BLOCK_RECORDS, __ATOMIC_RELAXED);
        if (base >= EGPU_CAP) return 0;
        block->gen = gen;
        block->next = base;
        block->end = base + APPEND_BLOCK_RECORDS;
    }
    return ++block->next;
}

/* The item becomes visible to every walk that starts after this returns. 0 = the arena is full (or the region has none).
 * `assign_sequence` gives the item the next stamp number; CHECK mode passes the locked table's number in `it->seq` instead and
 * ranks the record by a number of its own. The region must be pinned by the caller (or the table locked). */
static int egpu_append_insert(egpu_tslot* slot, uint32_t region, spu_egpu_item* it, int assign_sequence)
{
    egpu_append_region* const A = __atomic_load_n(&s_app[region], __ATOMIC_ACQUIRE);
    if (!A) return 0;
    const uint32_t index = egpu_append_take_record(slot, region, A, it->gen);
    if (!index) return 0;
    const uint64_t order = egpu_append_next_order();
    if (assign_sequence) it->seq = order;
    egpu_arec* const rec = egpu_append_record(A, index);
    rec->item = *it;
    rec->order = order;
    __atomic_store_n(&rec->dead, 0u, __ATOMIC_RELAXED);
    egpu_append_widen_extent(A, it->ea0, it->ea0 + it->need);
    uint32_t* head = &A->wide_head;
    if (!egpu_append_is_wide(it)) {
        egpu_append_raise_maxneed(A, it->need);
        head = &A->heads[(it->ea0 >> APPEND_PAGE_SHIFT) & APPEND_BUCKET_MASK];
    }
    uint32_t seen = __atomic_load_n(head, __ATOMIC_RELAXED);
    do { rec->next = seen; } while (!__atomic_compare_exchange_n(head, &seen, index, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
    return 1;
}

/* The records of one list that hold `ea`: the live one with the highest `order` wins; *covering counts the live ones. */
static int egpu_append_find_list(egpu_append_region* A, uint32_t index, uint32_t ea, uint64_t* best, unsigned* covering,
                                 spu_egpu_item* out)
{
    int found = 0;
    while (index) {
        const egpu_arec* const rec = egpu_append_record(A, index);
        index = rec->next;
        if (ea - rec->item.ea0 >= rec->item.need) continue;
        if (__atomic_load_n(&rec->dead, __ATOMIC_RELAXED)) continue;
        ++*covering;
        if (rec->order <= *best) continue;
        *best = rec->order;
        *out = rec->item;
        found = 1;
    }
    return found;
}

static int egpu_append_find_region(egpu_append_region* A, uint32_t ea, spu_egpu_item* out, unsigned* covering)
{
    const uint64_t extent = __atomic_load_n(&A->extent, __ATOMIC_ACQUIRE);
    const uint32_t hi = egpu_append_extent_hi(extent);
    if (!hi || ea >= hi || ea < egpu_append_extent_lo(extent)) return 0;
    uint64_t best = 0;
    int found = egpu_append_find_list(A, __atomic_load_n(&A->wide_head, __ATOMIC_ACQUIRE), ea, &best, covering, out);
    const uint32_t page = ea >> APPEND_PAGE_SHIFT, reach = egpu_append_reach(A);
    const uint32_t first = page >= reach ? page - reach : 0;
    for (uint32_t p = page + 1u; p-- > first;)
        found |= egpu_append_find_list(A, __atomic_load_n(&A->heads[p & APPEND_BUCKET_MASK], __ATOMIC_ACQUIRE), ea, &best, covering, out);
    return found;
}

/* The newest region that holds `ea` answers. *covering = the live items of that region that hold it (0 when none does). */
static int egpu_append_find_core(uint32_t ea, spu_egpu_item* out, unsigned* covering)
{
    const uint32_t cur = __atomic_load_n(&s_gen, __ATOMIC_ACQUIRE);
    *covering = 0;
    for (uint32_t d = 0; d < s_nreg; d++) {
        egpu_append_region* const A = egpu_append_region_back(cur, d);
        if (A && egpu_append_find_region(A, ea, out, covering)) return 1;
    }
    return 0;
}

static unsigned long long egpu_append_kill_list(egpu_append_region* A, uint32_t index, uint32_t lo, uint32_t hi, uint64_t keep)
{
    unsigned long long killed = 0;
    while (index) {
        egpu_arec* const rec = egpu_append_record(A, index);
        index = rec->next;
        const spu_egpu_item* const it = &rec->item;
        if (!it->need || it->seq == keep || (uint64_t)it->ea0 >= hi || (uint64_t)it->ea0 + it->need <= lo) continue;
        if (!__atomic_load_n(&rec->dead, __ATOMIC_RELAXED) && !__atomic_exchange_n(&rec->dead, 1u, __ATOMIC_ACQ_REL)) killed++;
    }
    return killed;
}

/* Every item of the region that overlaps [lo, hi) and is not `keep` is found no more. *reached = 1 when the region's extent meets
 * the range (the locked table's quick test). */
static unsigned long long egpu_append_kill_region(egpu_append_region* A, uint32_t lo, uint32_t hi, uint64_t keep, int* reached)
{
    const uint64_t extent = __atomic_load_n(&A->extent, __ATOMIC_ACQUIRE);
    if (hi <= egpu_append_extent_lo(extent) || lo >= egpu_append_extent_hi(extent)) return 0;
    *reached = 1;
    unsigned long long killed = egpu_append_kill_list(A, __atomic_load_n(&A->wide_head, __ATOMIC_ACQUIRE), lo, hi, keep);
    const uint32_t reach = egpu_append_reach(A);
    const uint32_t first_page = lo >> APPEND_PAGE_SHIFT, last_page = (hi - 1u) >> APPEND_PAGE_SHIFT;
    const uint32_t first = first_page >= reach ? first_page - reach : 0;
    if (last_page - first + 1u >= APPEND_BUCKETS) {
        for (uint32_t b = 0; b < APPEND_BUCKETS; b++)
            killed += egpu_append_kill_list(A, __atomic_load_n(&A->heads[b], __ATOMIC_ACQUIRE), lo, hi, keep);
        return killed;
    }
    for (uint32_t p = first; p <= last_page; p++)
        killed += egpu_append_kill_list(A, __atomic_load_n(&A->heads[p & APPEND_BUCKET_MASK], __ATOMIC_ACQUIRE), lo, hi, keep);
    return killed;
}

static unsigned long long egpu_append_kill_core(uint32_t lo, uint32_t hi, uint64_t keep, int* reached)
{
    unsigned long long killed = 0;
    const uint32_t cur = __atomic_load_n(&s_gen, __ATOMIC_ACQUIRE);
    for (uint32_t d = 0; d < s_nreg; d++) {
        egpu_append_region* const A = egpu_append_region_back(cur, d);
        if (A) killed += egpu_append_kill_region(A, lo, hi, keep, reached);
    }
    return killed;
}

/* The item of this address and stamp number, in the first region that holds it. Returns 1 when it was found. */
static int egpu_append_revoke_core(uint32_t ea0, uint64_t seq)
{
    const uint32_t cur = __atomic_load_n(&s_gen, __ATOMIC_ACQUIRE);
    for (uint32_t d = 0; d < s_nreg; d++) {
        egpu_append_region* const A = egpu_append_region_back(cur, d);
        if (!A) continue;
        int done = 0;
        const uint32_t lists[2] = { __atomic_load_n(&A->wide_head, __ATOMIC_ACQUIRE),
                                    __atomic_load_n(&A->heads[(ea0 >> APPEND_PAGE_SHIFT) & APPEND_BUCKET_MASK], __ATOMIC_ACQUIRE) };
        for (unsigned list = 0; list < 2; list++) {
            for (uint32_t index = lists[list]; index;) {
                egpu_arec* const rec = egpu_append_record(A, index);
                index = rec->next;
                if (rec->item.ea0 != ea0 || rec->item.seq != seq) continue;
                __atomic_store_n(&rec->dead, 1u, __ATOMIC_RELEASE);
                done = 1;
            }
        }
        if (done) return 1;
    }
    return 0;
}

static void egpu_append_bounds_core(uint32_t* lo, uint32_t* hi)
{
    uint32_t l = 0, z = 0;
    const uint32_t cur = __atomic_load_n(&s_gen, __ATOMIC_ACQUIRE);
    for (uint32_t d = 0; d < s_nreg; d++) {
        egpu_append_region* const A = egpu_append_region_back(cur, d);
        if (!A) continue;
        const uint64_t extent = __atomic_load_n(&A->extent, __ATOMIC_ACQUIRE);
        const uint32_t region_lo = egpu_append_extent_lo(extent), region_hi = egpu_append_extent_hi(extent);
        if (!region_hi) continue;
        if (!z || region_lo < l) l = region_lo;
        if (region_hi > z) z = region_hi;
    }
    *lo = l;
    *hi = z;
}

/* The walks every thread may start at any time. A thread without a slot (no memory) finds nothing and kills nothing. */
static int egpu_append_find(uint32_t ea, spu_egpu_item* out)
{
    egpu_tslot* const slot = egpu_tslot_get();
    if (!slot) return 0;
    unsigned covering = 0;
    egpu_append_enter(slot);
    const int found = egpu_append_find_core(ea, out, &covering);
    egpu_append_leave(slot);
    if (covering > 1u) egpu_count_thread(&slot->ambiguous);
    return found;
}

static unsigned long long egpu_append_kill_range(egpu_tslot* slot, uint32_t lo, uint32_t hi, uint64_t keep, int* reached)
{
    if (!slot) return 0;
    egpu_append_enter(slot);
    const unsigned long long killed = egpu_append_kill_core(lo, hi, keep, reached);
    egpu_append_leave(slot);
    if (killed) __atomic_thread_fence(__ATOMIC_RELEASE);   /* item 3 above */
    return killed;
}

static void egpu_append_revoke(uint32_t ea0, uint64_t seq)
{
    egpu_tslot* const slot = egpu_tslot_get();
    if (!slot) return;
    egpu_append_enter(slot);
    const int killed = egpu_append_revoke_core(ea0, seq);
    egpu_append_leave(slot);
    if (killed) __atomic_thread_fence(__ATOMIC_RELEASE);
}

static void egpu_append_bounds(uint32_t* lo, uint32_t* hi)
{
    egpu_tslot* const slot = egpu_tslot_get();
    if (!slot) {
        *lo = *hi = 0;
        return;
    }
    egpu_append_enter(slot);
    egpu_append_bounds_core(lo, hi);
    egpu_append_leave(slot);
}

/* An arena that nobody walks or writes: empty. */
static void egpu_append_clear_arena(egpu_append_region* A)
{
    memset(A->heads, 0, sizeof A->heads);
    A->wide_head = 0;
    A->cursor = 0;
    A->extent = 0;
    A->maxneed = 0;
}

/* CHECK mode empties a region in place: every access to the append table is under s_mu there. */
static void egpu_append_reset_region(uint32_t region)
{
    egpu_append_region* const A = s_app[region];
    if (A) egpu_append_clear_arena(A);
}

/* The frame turnover, region closed and writers drained, s_mu held: the region's arena is retired. A slot that is inside a walk
 * at this moment may still read the arena, so the odd counter seen is noted and the arena is reused only once every such
 * counter has moved on (egpu_append_collect_drained). A walk that starts later reads the closed gen and never reaches it. */
static void egpu_append_retire_arena(uint32_t region)
{
    egpu_append_region* const old = s_app[region];
    if (!old) return;
    const uint32_t index = old->pool_index;
    unsigned in_flight = 0;
    for (egpu_tslot* slot = __atomic_load_n(&s_tslots, __ATOMIC_SEQ_CST); slot; slot = slot->next) {
        const uint32_t seen = __atomic_load_n(&slot->op, __ATOMIC_SEQ_CST);
        slot->drain_seen[index] = (seen & 1u) ? seen : 0u;
        in_flight += seen & 1u;
    }
    s_arena_state[index] = in_flight ? APPEND_ARENA_DRAINING : APPEND_ARENA_FREE;
    if (in_flight) __atomic_store_n(&s_arena_deferrals, s_arena_deferrals + 1u, __ATOMIC_RELAXED);
}

/* Returns every retired arena whose walks have all ended to the free pool. Never waits. */
static void egpu_append_collect_drained(void)
{
    for (uint32_t index = 0; index < APPEND_MAX_ARENAS; index++) {
        if (s_arena_state[index] != APPEND_ARENA_DRAINING) continue;
        int busy = 0;
        for (egpu_tslot* slot = __atomic_load_n(&s_tslots, __ATOMIC_ACQUIRE); slot && !busy; slot = slot->next) {
            const uint32_t seen = slot->drain_seen[index];
            busy = seen && __atomic_load_n(&slot->op, __ATOMIC_ACQUIRE) == seen;
        }
        if (busy) continue;
        for (egpu_tslot* slot = __atomic_load_n(&s_tslots, __ATOMIC_ACQUIRE); slot; slot = slot->next) slot->drain_seen[index] = 0;
        s_arena_state[index] = APPEND_ARENA_FREE;
    }
}

/* Gives the region a clean arena before its gen opens again, or none when every spare is still being walked. */
static void egpu_append_attach_arena(uint32_t region)
{
    egpu_append_collect_drained();
    egpu_append_region* fresh = NULL;
    for (uint32_t index = 0; index < APPEND_MAX_ARENAS && !fresh; index++) {
        if (!s_arena_pool[index] || s_arena_state[index] != APPEND_ARENA_FREE) continue;
        fresh = s_arena_pool[index];
        s_arena_state[index] = APPEND_ARENA_ATTACHED;
    }
    if (fresh) egpu_append_clear_arena(fresh);
    else __atomic_store_n(&s_arena_starved, s_arena_starved + 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&s_app[region], fresh, __ATOMIC_RELEASE);
}

static void egpu_append_rotate_arena(uint32_t region)
{
    egpu_append_retire_arena(region);
    egpu_append_attach_arena(region);
}

/* A ring change: quiescent workers. Every region gets an arena, every thread's blocks restart, the counts start again. */
static void egpu_append_reset_all(void)
{
    for (egpu_tslot* slot = __atomic_load_n(&s_tslots, __ATOMIC_ACQUIRE); slot; slot = slot->next) {
        memset(slot->block, 0, sizeof slot->block);
        memset(slot->drain_seen, 0, sizeof slot->drain_seen);
        slot->ambiguous = 0;
    }
    for (uint32_t index = 0; index < APPEND_MAX_ARENAS; index++) {
        s_arena_state[index] = APPEND_ARENA_FREE;
        if (s_arena_pool[index]) egpu_append_clear_arena(s_arena_pool[index]);
    }
    for (uint32_t region = 0; region < SPU_EGPU_MAX_REGIONS; region++) {
        egpu_append_region* const arena = region < s_nreg ? s_arena_pool[region] : NULL;
        if (arena) s_arena_state[region] = APPEND_ARENA_ATTACHED;
        __atomic_store_n(&s_app[region], arena, __ATOMIC_RELEASE);
    }
    s_turnover_waits = s_turnover_wait_ns = s_arena_deferrals = s_arena_starved = 0;
    s_check_ambiguous = 0;
}

/* Reads PS3_EDGE_PUB_APPEND and prepares the table; returns the mode in force (LOCKED when the arenas cannot be had). */
static int egpu_append_configure(const char* text)
{
    int mode = SPU_EGPU_PUB_LOCKED;
    if (text && !strcmp(text, "1")) mode = SPU_EGPU_PUB_APPEND;
    else if (text && !strcmp(text, "2")) mode = SPU_EGPU_PUB_CHECK;
    else if (text && text[0] && strcmp(text, "0")) fprintf(stderr, "[edge-pub] PS3_EDGE_PUB_APPEND=%s is not 0, 1 or 2: ignored\n", text);
    if (mode == SPU_EGPU_PUB_LOCKED) return mode;
    for (uint32_t index = 0; index < s_nreg + APPEND_SPARE_ARENAS; index++) {
        if (s_arena_pool[index]) continue;
        egpu_append_region* const arena = (egpu_append_region*)egpu_append_zeroed(sizeof(egpu_append_region));
        if (!arena) {
            fprintf(stderr, "[edge-pub] PS3_EDGE_PUB_APPEND: no memory for the record arenas, using the locked table\n");
            return SPU_EGPU_PUB_LOCKED;
        }
        arena->pool_index = index;
        s_arena_pool[index] = arena;
    }
    return mode;
}

/* The [edge-pub] line of the report: the arena of the current frame, the check counts, the lookups that found two live items,
 * and what the turnover had to wait or defer. */
static void egpu_append_report(uint32_t gen)
{
    const egpu_append_region* const current = __atomic_load_n(&s_app[gen % s_nreg], __ATOMIC_ACQUIRE);
    fprintf(stderr,
            "[edge-pub] frame=%u mode=%s records=%u/%u checks=%llu mismatches=%llu ambiguous=%llu turnover_waits=%llu turnover_wait_ns=%llu"
            " arena_deferrals=%llu arena_starved=%llu\n",
            gen, spu_egpu_publish_mode_name(), current ? __atomic_load_n(&current->cursor, __ATOMIC_RELAXED) : 0u, (unsigned)EGPU_CAP,
            __atomic_load_n(&s_check_compares, __ATOMIC_RELAXED), spu_egpu_check_mismatches(), egpu_append_ambiguous_total(),
            __atomic_load_n(&s_turnover_waits, __ATOMIC_RELAXED), __atomic_load_n(&s_turnover_wait_ns, __ATOMIC_RELAXED),
            __atomic_load_n(&s_arena_deferrals, __ATOMIC_RELAXED), __atomic_load_n(&s_arena_starved, __ATOMIC_RELAXED));
}

/* CHECK mode: the locked table answered under its mutex; the append table answers the same question and the two are compared. */
static void egpu_check_note(const char* what, uint32_t ea, unsigned long long locked, unsigned long long appended)
{
    __atomic_fetch_add(&s_check_mismatches, 1, __ATOMIC_RELAXED);
    if (__atomic_fetch_add(&s_check_logged, 1, __ATOMIC_RELAXED) < APPEND_CHECK_LOG_LIMIT)
        fprintf(stderr, "[edge-pub] check mismatch: %s at 0x%08X: locked table %llu, append table %llu\n", what, ea, locked, appended);
}

static inline void egpu_check_compare(const char* what, uint32_t ea, unsigned long long locked, unsigned long long appended)
{
    __atomic_fetch_add(&s_check_compares, 1, __ATOMIC_RELAXED);
    if (locked != appended) egpu_check_note(what, ea, locked, appended);
}

/* The two answers must be the same item (its stamp number, the locked table's, tells which) and the same number of live items must
 * hold the address. The append table ranked its items by its own count, so a different winner shows up here. */
static void egpu_check_compare_items(const char* what, uint32_t ea, int locked_found, const spu_egpu_item* locked,
                                     unsigned locked_covering, int appended_found, const spu_egpu_item* appended,
                                     unsigned appended_covering)
{
    egpu_check_compare(what, ea, (unsigned long long)locked_found, (unsigned long long)appended_found);
    egpu_check_compare("live items holding the address", ea, locked_covering, appended_covering);
    if (locked_covering > 1u) __atomic_fetch_add(&s_check_ambiguous, 1, __ATOMIC_RELAXED);
    if (!locked_found || !appended_found) return;
    egpu_check_compare("item stamp", ea, locked->seq, appended->seq);
    egpu_check_compare("item address", ea, locked->ea0, appended->ea0);
    egpu_check_compare("item bytes", ea, locked->need, appended->need);
    egpu_check_compare("item header", ea, locked->hdr, appended->hdr);
    egpu_check_compare("item frame", ea, locked->gen, appended->gen);
}

/* Under the locked table's mutex, after it published `it` (its stamp number is in it). Needs no slot: CHECK mode hands out one
 * record at a time and takes no pin. */
static void egpu_check_publish(const egpu_region* R, spu_egpu_item* it, uint32_t lo, uint32_t hi, int locked_ok,
                               unsigned long long locked_hits)
{
    if (hi > lo) {
        int reached = 0;
        egpu_check_compare("overwritten by a combined PUT", lo, locked_hits, egpu_append_kill_core(lo, hi, 0, &reached));
    }
    /* The frame turnover may close the region between the locked table's test and this one; the writer's pin keeps the arena
     * intact either way, so an accepted publication is mirrored without looking at the gen again. */
    int appended_ok = 0;
    if (locked_ok || __atomic_load_n(&R->gen, __ATOMIC_SEQ_CST) == it->gen) appended_ok = egpu_append_insert(NULL, it->gen % s_nreg, it, 0);
    egpu_check_compare("publication accepted", it->ea0, (unsigned long long)locked_ok, (unsigned long long)appended_ok);
}

/* Mode APPEND's commit: kill what the PUT overwrites, insert, release the pin. No lock. */
static int egpu_commit_append(spu_egpu_item* it, uint32_t lo, uint32_t hi)
{
    egpu_tslot* const slot = egpu_tslot_get();
    if (!slot) {   /* the allocation that led here needed a slot, so this cannot happen on the thread that made it */
        SPU_EGPU_ADD(table_full, 1);
        return 0;
    }
    const uint32_t region = it->gen % s_nreg;
    const int combined = hi > lo;
    const uint64_t start = combined ? egpu_put_start() : 0;
    spu_egpu_commit_probe sampled_here;
    spu_egpu_commit_probe* probe = t_commit_probe;
    if (!probe && start) {
        memset(&sampled_here, 0, sizeof sampled_here);
        probe = &sampled_here;
    }
    uint64_t (*const cpu_clock)(void) = probe ? probe->cpu_clock : NULL;
    uint64_t mark = 0, began = 0, cpu_began = 0;
    if (probe) {
        cpu_began = cpu_clock ? cpu_clock() : 0;
        began = mark = egpu_ns();
    }
    unsigned long long hits = 0;
    int ok = 0;
    if (combined) {
        int reached = 0;
        hits = egpu_append_kill_range(slot, lo, hi, 0, &reached);
        EGPU_LAP(probe, mark, overwrite_wall);
        if (probe) {
            probe->overwrites++;
            probe->overwrite_hits += hits;
        }
    }
    if (__atomic_load_n(&s_reg[region].gen, __ATOMIC_SEQ_CST) == it->gen) ok = egpu_append_insert(slot, region, it, 1);
    EGPU_LAP(probe, mark, insert_wall);
    egpu_append_unpin(slot, region);
    if (probe) {
        probe->commits++;
        probe->hold_wall += mark - began;
        probe->hold_cpu += (cpu_clock ? cpu_clock() : 0) - cpu_began;
    }
    if (start) egpu_put_sample(start, start, hits);
    if (combined) egpu_count_thread(&slot->put_combined);
    if (hits) SPU_EGPU_ADD(overwritten, hits);
    if (ok) SPU_EGPU_ADD(published, 1);
    else SPU_EGPU_ADD(table_full, 1);
    EGPU_LAP(probe, mark, after_wall);
    if (probe == &sampled_here) egpu_put_split_record(probe);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    return ok;
}
