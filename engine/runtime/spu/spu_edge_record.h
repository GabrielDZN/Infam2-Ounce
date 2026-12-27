/* Identity proofs for the resident mesh cache (PS3_EDGE_RECORD).
 *
 * A cache entry holds a copy of the guest bytes it was made from. Comparing the copy with the bytes a segment brought into
 * its local store costs a pass over the stream for every segment. An identity proof replaces that pass: the entry
 * remembers the guest address range it was verified against and a write stamp of the pages under that range. While the
 * stamp is unchanged, a later segment that names the same range and shows the same sentinel bytes holds the same bytes.
 *
 * What the proof does not see: a writer the tracker is not told about (stores made by the PS3 program itself, or by native
 * code). Three guards bound that gap: the sentinel bytes catch a changed stream almost always, an entry's proof lapses after
 * a fixed number of uses, and every Nth decision is compared byte for byte in any case. A guard that disagrees with the
 * proof ends the proof for that entry and distrusts the pages.
 *
 * This header is self-contained so that the logic can be tested without the cache. */
#ifndef SPU_EDGE_RECORD_H
#define SPU_EDGE_RECORD_H
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { SPU_EGPU_RECORD_OFF, SPU_EGPU_RECORD_ON, SPU_EGPU_RECORD_CHECK };

enum {
    SPU_EGPU_RECORD_AUDIT_PERIOD = 256,   /* one decision in this many is compared byte for byte (a power of two) */
    SPU_EGPU_RECORD_TRUST_USES = 64,      /* proofs an armed entry may give before it is verified again */
    SPU_EGPU_RECORD_STRIKE_LIMIT = 4,     /* failed or invalidated proofs after which an entry stops trying */
    SPU_EGPU_RECORD_SENTINEL_BYTES = 16,
    SPU_EGPU_RECORD_SENTINEL_WINDOWS = 3
};

/* The source of write stamps. Every function may be called from any thread. */
typedef struct {
    int (*arm)(uint32_t ea, uint32_t bytes, uint64_t *stamp);     /* starts tracking the pages; adds their version sum to *stamp; 1 = tracked */
    int (*query)(uint32_t ea, uint32_t bytes, uint64_t *stamp);   /* adds the version sum to *stamp; 1 = every page is tracked */
    const uint8_t *(*guest)(uint32_t ea, uint32_t bytes);         /* the guest bytes, NULL when they cannot be read directly */
    void (*distrust)(uint32_t ea, uint32_t bytes);                /* the pages hold writes the stamps did not show */
} spu_egpu_record_tracker;

typedef struct { uint32_t ea, bytes; } spu_egpu_record_range;

/* What one segment says about the guest origin of the streams it brought into its local store. A range is only named
 * together with the local store bytes it was delivered to, so a lookup can tell that it is looking at those bytes. */
typedef struct {
    spu_egpu_record_range records, tangents, weights, index;
    const uint8_t *records_live, *tangents_live, *weights_live, *index_live;
    uint32_t valid;
} spu_egpu_record_source;

enum { SPU_EGPU_PROOF_UNARMED, SPU_EGPU_PROOF_ARMED, SPU_EGPU_PROOF_GIVEN_UP };
typedef struct {
    uint64_t stamp;
    uint32_t ea, bytes, uses;
    uint8_t state, strikes;
} spu_egpu_proof;

enum {
    SPU_EGPU_PROOF_SAME,
    SPU_EGPU_PROOF_UNTRACKED,         /* no tracker, no range, or the tracker cannot query these pages */
    SPU_EGPU_PROOF_NOT_ARMED,
    SPU_EGPU_PROOF_GAVE_UP,
    SPU_EGPU_PROOF_OTHER_RANGE,       /* the segment's stream is not at the address the proof was made for */
    SPU_EGPU_PROOF_USES_SPENT,
    SPU_EGPU_PROOF_STAMP_MOVED,       /* a noted write touched the pages */
    SPU_EGPU_PROOF_SENTINEL_DIFFERS,  /* the stamp says unchanged and the sentinel bytes say otherwise: a missed write */
    SPU_EGPU_PROOF_VERDICTS
};

static inline int spu_egpu_record_sentinel_equal(const uint8_t *entry, const uint8_t *live, uint32_t bytes)
{
    const uint32_t window = SPU_EGPU_RECORD_SENTINEL_BYTES;
    if (bytes <= window * SPU_EGPU_RECORD_SENTINEL_WINDOWS) return !memcmp(entry, live, bytes);
    const uint32_t middle = bytes / 2 - window / 2, last = bytes - window;
    return !memcmp(entry, live, window) && !memcmp(entry + middle, live + middle, window) &&
           !memcmp(entry + last, live + last, window);
}

static inline void spu_egpu_proof_strike(spu_egpu_proof *proof)
{
    proof->state = ++proof->strikes >= SPU_EGPU_RECORD_STRIKE_LIMIT ? SPU_EGPU_PROOF_GIVEN_UP : SPU_EGPU_PROOF_UNARMED;
}

static inline void spu_egpu_proof_give_up(spu_egpu_proof *proof, const spu_egpu_record_tracker *tracker)
{
    if (proof->state == SPU_EGPU_PROOF_ARMED && tracker && tracker->distrust) tracker->distrust(proof->ea, proof->bytes);
    proof->state = SPU_EGPU_PROOF_GIVEN_UP;
}

/* Whether the entry's bytes are those of the live stream, without reading them in full. `entry` and `live` are only
 * touched in the sentinel windows. The caller owns the entry exclusively. */
static inline int spu_egpu_proof_verdict(spu_egpu_proof *proof, const spu_egpu_record_tracker *tracker,
                                         spu_egpu_record_range range, uint32_t trust_uses, const uint8_t *entry,
                                         const uint8_t *live)
{
    if (!tracker || !tracker->query || !range.bytes || !range.ea) return SPU_EGPU_PROOF_UNTRACKED;
    if (proof->state == SPU_EGPU_PROOF_GIVEN_UP) return SPU_EGPU_PROOF_GAVE_UP;
    if (proof->state != SPU_EGPU_PROOF_ARMED) return SPU_EGPU_PROOF_NOT_ARMED;
    if (proof->ea != range.ea || proof->bytes != range.bytes) return SPU_EGPU_PROOF_OTHER_RANGE;
    if (proof->uses >= trust_uses) {
        proof->state = SPU_EGPU_PROOF_UNARMED;
        return SPU_EGPU_PROOF_USES_SPENT;
    }
    uint64_t stamp = 0;
    if (!tracker->query(range.ea, range.bytes, &stamp)) {
        proof->state = SPU_EGPU_PROOF_UNARMED;
        return SPU_EGPU_PROOF_UNTRACKED;
    }
#if defined(EDGE_IDX_SHARE_MUTATION) && EDGE_IDX_SHARE_MUTATION == 1
    if (0) {
#else
    if (stamp != proof->stamp) {
#endif
        spu_egpu_proof_strike(proof);
        return SPU_EGPU_PROOF_STAMP_MOVED;
    }
#if defined(EDGE_IDX_SHARE_MUTATION) && EDGE_IDX_SHARE_MUTATION == 2
    if (0) {
#else
    if (!spu_egpu_record_sentinel_equal(entry, live, range.bytes)) {
#endif
        spu_egpu_proof_give_up(proof, tracker);
        return SPU_EGPU_PROOF_SENTINEL_DIFFERS;
    }
    proof->uses++;
    return SPU_EGPU_PROOF_SAME;
}

/* After the entry's bytes were found equal to the live stream's: make them a proof for the guest range. The pages are
 * stamped first and the guest bytes read second, so a noted write cannot slip between the two. Returns 1 when armed. */
static inline int spu_egpu_proof_arm(spu_egpu_proof *proof, const spu_egpu_record_tracker *tracker,
                                     spu_egpu_record_range range, const uint8_t *entry)
{
    if (!tracker || !tracker->arm || !tracker->guest || !range.bytes || !range.ea) return 0;
    if (proof->state == SPU_EGPU_PROOF_GIVEN_UP) return 0;
    uint64_t stamp = 0;
    if (!tracker->arm(range.ea, range.bytes, &stamp)) {
        spu_egpu_proof_strike(proof);
        return 0;
    }
    const uint8_t *const guest = tracker->guest(range.ea, range.bytes);
    if (!guest) {
        spu_egpu_proof_strike(proof);
        return 0;
    }
    if (memcmp(entry, guest, range.bytes)) {
        spu_egpu_proof_strike(proof);
        return 0;
    }
    proof->stamp = stamp;
    proof->ea = range.ea;
    proof->bytes = range.bytes;
    proof->uses = 0;
    proof->state = SPU_EGPU_PROOF_ARMED;
    return 1;
}

/* Public interface of the engine side (spu_edge_record.inc) */
enum { SPU_EGPU_RECORD_STREAM_RECORDS, SPU_EGPU_RECORD_STREAM_TANGENTS, SPU_EGPU_RECORD_STREAM_WEIGHTS, SPU_EGPU_RECORD_STREAM_INDEX,
       SPU_EGPU_RECORD_STREAMS };

typedef struct {
    unsigned long long decisions[SPU_EGPU_RECORD_STREAMS];
    unsigned long long same[SPU_EGPU_RECORD_STREAMS];            /* decisions the identity proof settled */
    unsigned long long skipped_bytes[SPU_EGPU_RECORD_STREAMS];   /* bytes not read because of it (PS3_EDGE_RECORD=1 only) */
    unsigned long long compared[SPU_EGPU_RECORD_STREAMS];        /* streams compared byte for byte (not proved, or audited) */
    unsigned long long compared_bytes[SPU_EGPU_RECORD_STREAMS];
    unsigned long long agreed[SPU_EGPU_RECORD_STREAMS];          /* proved and compared: equal */
    unsigned long long missed_writes[SPU_EGPU_RECORD_STREAMS];   /* proved, and the audit's compare found a difference */
    unsigned long long lost[SPU_EGPU_RECORD_STREAMS];            /* not proved, compared equal: a hit the proof could not give */
    unsigned long long armed[SPU_EGPU_RECORD_STREAMS];
    unsigned long long arm_failed[SPU_EGPU_RECORD_STREAMS];
    unsigned long long no_source[SPU_EGPU_RECORD_STREAMS];       /* no usable source named for the stream */
    unsigned long long verdicts[SPU_EGPU_RECORD_STREAMS][SPU_EGPU_PROOF_VERDICTS];
} spu_egpu_record_stats;

/* mode: SPU_EGPU_RECORD_*; audit_period: a power of two, 0 = default; trust_uses: 0 = default; tracker NULL = the platform's */
void spu_egpu_record_configure(int mode, unsigned audit_period, unsigned trust_uses, const spu_egpu_record_tracker *tracker);
int spu_egpu_record_mode(void);
const spu_egpu_record_tracker *spu_egpu_record_platform_tracker(void);
/* The calling thread's segment: set at the segment's start, valid until the next call. NULL source = none. */
void spu_egpu_record_set_source(const spu_egpu_record_source *source);
/* the source's index stream is good for one index decode: it is dropped after it, and at the start of a vertex decode */
void spu_egpu_record_forget_index(void);
void spu_egpu_record_stats_snapshot(spu_egpu_record_stats *out);
void spu_egpu_record_report(void);

/* Statistics counters of the per-segment path. With PS3_EDGE_RECORD on, a thread adds to a table of its own instead of to the
 * shared counter, so the workers stop trading the counters' cache lines. The shared counter catches up when
 * spu_egpu_counters_publish() runs; every report calls it. Until then a shared counter lags by what the threads hold. A counter
 * that decides anything, or whose previous value is used, must stay a plain atomic add. */
extern int spu_egpu_counters_batched;
void spu_egpu_counter_add_batched(unsigned long long *counter, unsigned long long amount);
void spu_egpu_counters_publish(void);
/* Publishes, then forgets every table entry: call before freeing or reusing memory that held a batched counter. */
void spu_egpu_counters_release_targets(void);
unsigned long long spu_egpu_counters_unbatched_adds(void);

/* One call site's remembered slot in its thread's table: valid while it names the same counter in the same epoch. */
typedef struct {
    const unsigned long long *target;
    unsigned long long *total;
    unsigned epoch;
} spu_egpu_counter_site;
extern unsigned spu_egpu_counters_epoch;
void spu_egpu_counter_bind_site(spu_egpu_counter_site *site, unsigned long long *counter, unsigned long long amount);

static inline void spu_egpu_counter_add_at(spu_egpu_counter_site *site, unsigned long long *counter, unsigned long long amount)
{
    if (__builtin_expect(!__atomic_load_n(&spu_egpu_counters_batched, __ATOMIC_RELAXED), 1)) {
        __atomic_fetch_add(counter, amount, __ATOMIC_RELAXED);
        return;
    }
    if (__builtin_expect(site->target == counter &&
                         site->epoch == __atomic_load_n(&spu_egpu_counters_epoch, __ATOMIC_ACQUIRE), 1)) {
        __atomic_store_n(site->total, *site->total + amount, __ATOMIC_RELAXED);
        return;
    }
    spu_egpu_counter_bind_site(site, counter, amount);
}

#define SPU_EGPU_COUNT(counter, amount)                              \
    do {                                                             \
        static _Thread_local spu_egpu_counter_site counter_site_;    \
        spu_egpu_counter_add_at(&counter_site_, (counter), (amount)); \
    } while (0)

static inline void spu_egpu_counter_add(unsigned long long *counter, unsigned long long amount)
{
    if (__builtin_expect(!__atomic_load_n(&spu_egpu_counters_batched, __ATOMIC_RELAXED), 1)) {
        __atomic_fetch_add(counter, amount, __ATOMIC_RELAXED);
        return;
    }
    spu_egpu_counter_add_batched(counter, amount);
}

#ifdef __cplusplus
}
#endif
#endif
