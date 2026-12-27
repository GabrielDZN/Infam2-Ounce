/* Engine side of PS3_EDGE_RECORD, included by spu_edge_gpu.c ahead of spu_edge_upload.inc. The proof logic is in
 * spu_edge_record.h; this file holds the configuration, the calling thread's segment source and the counters. */
#include "spu_edge_record.h"

#if !defined(_WIN32)
extern uint8_t *vm_base __attribute__((weak));
extern int rsx_wt_geometry_arm_guest(uint32_t, size_t, uint64_t *) __attribute__((weak));
extern int rsx_wt_geometry_query_guest(uint32_t, size_t, uint64_t *) __attribute__((weak));
extern void rsx_wt_geometry_distrust(const void *, size_t) __attribute__((weak));
#endif

enum {
    RECORD_FLUSH_MASK = 511,
    RECORD_LOG_LIMIT = 8,
    RECORD_TAIL_LIMIT = 16   /* the decoder reads up to a quad past the bytes the DMA brought; those are compared, not proved */
};
#define RECORD_GUEST_SPACE (UINT64_C(1) << 32)

static struct {
    int mode;
    unsigned audit_mask, trust_uses;
    const spu_egpu_record_tracker *tracker;
} s_record;

static _Thread_local struct {
    spu_egpu_record_source source;
    unsigned sequence;
    spu_egpu_record_stats stats;
} t_record;

static spu_egpu_record_stats s_record_totals;
static unsigned s_record_missed_logged;
/* 1 = the calling thread must compare, whatever is proved: what it decodes now is kept for longer than this use. NULL = never. */
static int (*s_record_compare_all)(void);

static const char *const k_record_stream_name[SPU_EGPU_RECORD_STREAMS] = {"records", "tangents", "weights", "index"};
static const char *const k_record_verdict_name[SPU_EGPU_PROOF_VERDICTS] = {
    "same", "untracked", "not_armed", "gave_up", "other_range", "uses_spent", "stamp_moved", "sentinel_differs"
};

#if !defined(_WIN32)
static const uint8_t *record_platform_guest(uint32_t ea, uint32_t bytes)
{
    if (!&vm_base || !vm_base || !ea || (uint64_t)ea + bytes > RECORD_GUEST_SPACE) return NULL;
    return vm_base + ea;
}
static int record_platform_arm(uint32_t ea, uint32_t bytes, uint64_t *stamp)
{
    return rsx_wt_geometry_arm_guest(ea, bytes, stamp);
}
static int record_platform_query(uint32_t ea, uint32_t bytes, uint64_t *stamp)
{
    return rsx_wt_geometry_query_guest(ea, bytes, stamp);
}
static void record_platform_distrust(uint32_t ea, uint32_t bytes)
{
    const uint8_t *const guest = record_platform_guest(ea, bytes);
    if (guest) rsx_wt_geometry_distrust(guest, bytes);
}
static const spu_egpu_record_tracker k_record_platform_tracker = {
    record_platform_arm, record_platform_query, record_platform_guest, record_platform_distrust
};
#endif

const spu_egpu_record_tracker *spu_egpu_record_platform_tracker(void)
{
#if !defined(_WIN32)
    if (&rsx_wt_geometry_arm_guest && &rsx_wt_geometry_query_guest && &rsx_wt_geometry_distrust && &vm_base)
        return &k_record_platform_tracker;
#endif
    return NULL;
}

void spu_egpu_record_configure(int mode, unsigned audit_period, unsigned trust_uses, const spu_egpu_record_tracker *tracker)
{
    if (!audit_period) audit_period = SPU_EGPU_RECORD_AUDIT_PERIOD;
    if (audit_period & (audit_period - 1)) audit_period = SPU_EGPU_RECORD_AUDIT_PERIOD;
    s_record.audit_mask = audit_period - 1;
    s_record.trust_uses = trust_uses ? trust_uses : SPU_EGPU_RECORD_TRUST_USES;
    s_record.tracker = tracker ? tracker : spu_egpu_record_platform_tracker();
    memset(&t_record.stats, 0, sizeof t_record.stats);
    memset(&s_record_totals, 0, sizeof s_record_totals);
    s_record_missed_logged = 0;
    spu_egpu_counters_publish();
    __atomic_store_n(&spu_egpu_counters_batched, mode != SPU_EGPU_RECORD_OFF, __ATOMIC_RELEASE);
    __atomic_store_n(&s_record.mode, mode, __ATOMIC_RELEASE);
}

int spu_egpu_record_mode(void) { return __atomic_load_n(&s_record.mode, __ATOMIC_ACQUIRE); }

void spu_egpu_record_set_source(const spu_egpu_record_source *source)
{
    if (source) t_record.source = *source;
    else t_record.source.valid = 0;
}

void spu_egpu_record_forget_index(void)
{
    t_record.source.index = (spu_egpu_record_range){0, 0};
    t_record.source.index_live = NULL;
}

static void record_flush_thread(void)
{
    unsigned long long *const from = (unsigned long long *)&t_record.stats;
    unsigned long long *const to = (unsigned long long *)&s_record_totals;
    for (size_t i = 0; i < sizeof t_record.stats / sizeof *from; i++) {
        if (!from[i]) continue;
        __atomic_fetch_add(&to[i], from[i], __ATOMIC_RELAXED);
        from[i] = 0;
    }
}

void spu_egpu_record_stats_snapshot(spu_egpu_record_stats *out)
{
    record_flush_thread();
    const unsigned long long *const from = (const unsigned long long *)&s_record_totals;
    unsigned long long *const to = (unsigned long long *)out;
    for (size_t i = 0; i < sizeof *out / sizeof *to; i++) to[i] = __atomic_load_n(&from[i], __ATOMIC_RELAXED);
}

int spu_egpu_counters_batched;

enum {
    COUNTER_TABLES = 32,        /* threads that batch; a later thread adds to the shared counters directly */
    COUNTER_SLOT_BITS = 7,
    COUNTER_SLOTS = 1 << COUNTER_SLOT_BITS,
    COUNTER_PROBES = 8,         /* a counter that finds no slot within this many probes is added to directly */
    COUNTER_ADDRESS_SHIFT = 3
};
#define COUNTER_HASH_MULTIPLIER 2654435761u

typedef struct {
    unsigned long long *target;      /* set by the owner, once per epoch */
    unsigned long long total;        /* everything the owner added; only the owner writes it */
    unsigned long long published;    /* the part of total already added to *target; only publishing writes it */
} counter_slot;

typedef struct {
    unsigned epoch;
    counter_slot slot[COUNTER_SLOTS];
} counter_table;

static counter_table s_counter_tables[COUNTER_TABLES];
static unsigned s_counter_tables_claimed;
unsigned spu_egpu_counters_epoch = 1;
static unsigned long long s_counter_unbatched_adds;
static pthread_mutex_t s_counter_lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local counter_table *t_counter_table;
static _Thread_local int t_counter_table_refused;

static void counter_publish_locked(void)
{
    const unsigned claimed = s_counter_tables_claimed < COUNTER_TABLES ? s_counter_tables_claimed : COUNTER_TABLES;
    for (unsigned t = 0; t < claimed; t++) {
        counter_table *const table = &s_counter_tables[t];
        if (table->epoch != spu_egpu_counters_epoch) continue;
        for (unsigned s = 0; s < COUNTER_SLOTS; s++) {
            counter_slot *const slot = &table->slot[s];
            unsigned long long *const target = __atomic_load_n(&slot->target, __ATOMIC_ACQUIRE);
            if (!target) continue;
            const unsigned long long total = __atomic_load_n(&slot->total, __ATOMIC_RELAXED);
            if (total == slot->published) continue;
            __atomic_fetch_add(target, total - slot->published, __ATOMIC_RELAXED);
            slot->published = total;
        }
    }
}

void spu_egpu_counters_publish(void)
{
    pthread_mutex_lock(&s_counter_lock);
    counter_publish_locked();
    pthread_mutex_unlock(&s_counter_lock);
}

void spu_egpu_counters_release_targets(void)
{
    pthread_mutex_lock(&s_counter_lock);
    counter_publish_locked();
    __atomic_add_fetch(&spu_egpu_counters_epoch, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&s_counter_lock);
}

unsigned long long spu_egpu_counters_unbatched_adds(void) { return __atomic_load_n(&s_counter_unbatched_adds, __ATOMIC_RELAXED); }

static counter_table *counter_enter_epoch(void)
{
    if (t_counter_table_refused) return NULL;
    pthread_mutex_lock(&s_counter_lock);
    counter_table *table = t_counter_table;
    if (!table) {
        if (s_counter_tables_claimed >= COUNTER_TABLES) {
            t_counter_table_refused = 1;
            pthread_mutex_unlock(&s_counter_lock);
            return NULL;
        }
        table = &s_counter_tables[s_counter_tables_claimed++];
        t_counter_table = table;
    }
    memset(table->slot, 0, sizeof table->slot);
    table->epoch = __atomic_load_n(&spu_egpu_counters_epoch, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&s_counter_lock);
    return table;
}

static counter_slot *counter_slot_of(unsigned long long *counter)
{
    counter_table *table = t_counter_table;
    if (__builtin_expect(!table || table->epoch != __atomic_load_n(&spu_egpu_counters_epoch, __ATOMIC_ACQUIRE), 0))
        table = counter_enter_epoch();
    if (!table) return NULL;
    unsigned index = (uint32_t)(((uintptr_t)counter >> COUNTER_ADDRESS_SHIFT) * COUNTER_HASH_MULTIPLIER) >>
                     (32 - COUNTER_SLOT_BITS);
    for (unsigned probe = 0; probe < COUNTER_PROBES; probe++, index++) {
        counter_slot *const slot = &table->slot[index & (COUNTER_SLOTS - 1)];
        if (slot->target == counter) return slot;
        if (!slot->target) {
            __atomic_store_n(&slot->total, 0, __ATOMIC_RELAXED);
            __atomic_store_n(&slot->target, counter, __ATOMIC_RELEASE);
            return slot;
        }
    }
    return NULL;
}

static counter_slot *counter_add_slot(unsigned long long *counter, unsigned long long amount)
{
    counter_slot *const slot = counter_slot_of(counter);
    if (slot) {
        __atomic_store_n(&slot->total, slot->total + amount, __ATOMIC_RELAXED);
        return slot;
    }
    __atomic_fetch_add(counter, amount, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_counter_unbatched_adds, 1, __ATOMIC_RELAXED);
    return NULL;
}

void spu_egpu_counter_add_batched(unsigned long long *counter, unsigned long long amount)
{
    counter_add_slot(counter, amount);
}

void spu_egpu_counter_bind_site(spu_egpu_counter_site *site, unsigned long long *counter, unsigned long long amount)
{
    counter_slot *const slot = counter_add_slot(counter, amount);
    site->target = slot ? counter : NULL;
    site->total = slot ? &slot->total : NULL;
    site->epoch = t_counter_table ? t_counter_table->epoch : 0;
}

static spu_egpu_record_range record_range_of(const spu_egpu_record_source *source, unsigned stream)
{
    return stream == SPU_EGPU_RECORD_STREAM_RECORDS ? source->records :
           stream == SPU_EGPU_RECORD_STREAM_TANGENTS ? source->tangents :
           stream == SPU_EGPU_RECORD_STREAM_WEIGHTS ? source->weights : source->index;
}

static const uint8_t *record_landing_of(const spu_egpu_record_source *source, unsigned stream)
{
    return stream == SPU_EGPU_RECORD_STREAM_RECORDS ? source->records_live :
           stream == SPU_EGPU_RECORD_STREAM_TANGENTS ? source->tangents_live :
           stream == SPU_EGPU_RECORD_STREAM_WEIGHTS ? source->weights_live : source->index_live;
}

static int record_compare(unsigned stream, const uint8_t *entry, const uint8_t *live, uint32_t bytes)
{
    t_record.stats.compared[stream]++;
    t_record.stats.compared_bytes[stream] += bytes;
    return !memcmp(entry, live, bytes);
}

static void record_note_missed_write(unsigned stream, int verdict, spu_egpu_record_range range)
{
    t_record.stats.missed_writes[stream] += verdict == SPU_EGPU_PROOF_SAME;
    if (__atomic_fetch_add(&s_record_missed_logged, 1u, __ATOMIC_RELAXED) < RECORD_LOG_LIMIT)
        fprintf(stderr, "[edge-record] stamp showed no write but the %s stream at 0x%08X (%u bytes) differs (%s)\n",
                k_record_stream_name[stream], range.ea, range.bytes,
                verdict == SPU_EGPU_PROOF_SAME ? "found by the audit" : "found by the sentinel");
}

/* Whether `entry` holds the bytes of the live stream. With PS3_EDGE_RECORD=1 a stream whose identity is proved is not read;
 * with =2 every stream is compared and the proof only counted. The result is always what a byte compare would say unless the
 * identity is proved and the decision is not an audit. */
static int spu_egpu_record_equal(spu_egpu_proof *proof, unsigned stream, const uint8_t *entry, const uint8_t *live, uint32_t bytes)
{
    const int mode = __atomic_load_n(&s_record.mode, __ATOMIC_ACQUIRE);
    if (__builtin_expect(!mode, 1)) return !memcmp(entry, live, bytes);
    const spu_egpu_record_source *const source = &t_record.source;
    spu_egpu_record_stats *const stats = &t_record.stats;
    const unsigned sequence = ++t_record.sequence;
    stats->decisions[stream]++;
    if (!(sequence & RECORD_FLUSH_MASK)) record_flush_thread();
    spu_egpu_record_range range = record_range_of(source, stream);
    const uint32_t tail = bytes > range.bytes ? bytes - range.bytes : 0;
    if (!source->valid || record_landing_of(source, stream) != live || !range.ea || tail > RECORD_TAIL_LIMIT) {
        stats->no_source[stream]++;
        return record_compare(stream, entry, live, bytes);
    }
    if (tail && memcmp(entry + range.bytes, live + range.bytes, tail)) return 0;
    range.bytes = bytes - tail;
    const int verdict = spu_egpu_proof_verdict(proof, s_record.tracker, range, s_record.trust_uses, entry, live);
    stats->verdicts[stream][verdict]++;
    int audit = mode == SPU_EGPU_RECORD_CHECK || !(sequence & s_record.audit_mask);
#if EDGE_MESH_STORE_MUTATION != 18
    audit = audit || (s_record_compare_all && s_record_compare_all());
#endif
    stats->same[stream] += verdict == SPU_EGPU_PROOF_SAME;
    if (verdict == SPU_EGPU_PROOF_SAME && !audit) {
        stats->skipped_bytes[stream] += range.bytes;
        return 1;
    }
    const int equal = record_compare(stream, entry, live, bytes);
    if (verdict == SPU_EGPU_PROOF_SAME) {
        if (equal) stats->agreed[stream]++;
        else {
            record_note_missed_write(stream, verdict, range);
            spu_egpu_proof_give_up(proof, s_record.tracker);
        }
        return equal;
    }
    if (verdict == SPU_EGPU_PROOF_SENTINEL_DIFFERS) record_note_missed_write(stream, verdict, range);
    if (!equal) return 0;
    stats->lost[stream]++;
    if (spu_egpu_proof_arm(proof, s_record.tracker, range, entry)) stats->armed[stream]++;
    else stats->arm_failed[stream]++;
    return 1;
}

static void spu_egpu_record_forget(spu_egpu_proof *proof) { memset(proof, 0, sizeof *proof); }

void spu_egpu_record_report(void)
{
    const int mode = spu_egpu_record_mode();
    if (!mode) return;
    spu_egpu_counters_publish();
    spu_egpu_record_stats s;
    spu_egpu_record_stats_snapshot(&s);
    for (unsigned k = 0; k < SPU_EGPU_RECORD_STREAMS; k++) {
        const unsigned long long decisions = s.decisions[k];
        const unsigned long long usable = decisions - s.no_source[k];
        const unsigned long long accepted = s.same[k] - s.missed_writes[k] + s.lost[k];
        fprintf(stderr, "[edge-record] mode %d %s: decisions %llu (no source %llu, with source %llu); identity proved %llu "
                        "(%.1f%% of the %llu a byte compare accepts), %llu KB not read; compared %llu (%llu KB; audited and agreed %llu, "
                        "equal but not provable %llu); missed writes: %llu found by audit, %llu by sentinel; armed %llu, arm failed %llu\n",
                mode, k_record_stream_name[k], decisions, s.no_source[k], usable, s.same[k],
                accepted ? 100.0 * (s.same[k] - s.missed_writes[k]) / accepted : 0.0, accepted, s.skipped_bytes[k] >> 10,
                s.compared[k], s.compared_bytes[k] >> 10, s.agreed[k], s.lost[k], s.missed_writes[k],
                s.verdicts[k][SPU_EGPU_PROOF_SENTINEL_DIFFERS], s.armed[k], s.arm_failed[k]);
        fprintf(stderr, "[edge-record]   %s verdicts:", k_record_stream_name[k]);
        for (unsigned v = 0; v < SPU_EGPU_PROOF_VERDICTS; v++) fprintf(stderr, " %s %llu;", k_record_verdict_name[v], s.verdicts[k][v]);
        fputc('\n', stderr);
    }
}
