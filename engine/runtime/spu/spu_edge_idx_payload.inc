/* PS3_EDGE_IDX_SHARE: one immutable, reference-counted copy of each decoded Edge index list, keyed by the packed stream it
 * was decoded from. Included by spu_edge_gpu.c ahead of spu_edge_idx.inc and after spu_edge_record.inc (the identity proof).
 *
 * A payload never changes once linked, so invalidation only affects which payload the next lookup finds. Whoever holds a
 * reference (the table while linked, a slot, a segment in flight) keeps the bytes alive. References are taken only while
 * holding the set's busy flag or from a reference already held, so a payload cannot reach zero under a taker. */
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t idx_copy_and_hash(uint8_t* dst, const uint8_t* source, uint32_t size, uint32_t n);

enum {
    EIS_SETS = 1024, EIS_WAYS = 4,
    EIS_CAP_BYTES = 8 << 20,
    EIS_HASH_WINDOW = 16,
    EIS_SWEEP_SETS = 32,
    EIS_COUNTER_BLOCKS = 32,
    EIS_REPORT_PERIOD_SECONDS = 10,
};
#define EIS_LINKED 0x80000000u

typedef struct {
    uint32_t busy, victim;
    spu_eidx_payload* way[EIS_WAYS];
} eidx_payload_set;

typedef struct { spu_eidx_share_stats s; uint8_t pad[64]; } eis_counters;

static int g_eis_share_mode;
static eidx_payload_set* g_eis_sets;
static uint64_t g_eis_serial;
static uint64_t g_eis_heap_bytes, g_eis_table_bytes, g_eis_slot_only_bytes;
static uint32_t g_eis_sweep;
static eis_counters g_eis_counters[EIS_COUNTER_BLOCKS];
static uint32_t g_eis_counter_count;
static int64_t g_eis_report_due;
static _Thread_local eis_counters* t_eis_counters;

static eis_counters* eis_counters_get(void)
{
    if (__builtin_expect(t_eis_counters != NULL, 1)) return t_eis_counters;
    const uint32_t n = __atomic_fetch_add(&g_eis_counter_count, 1u, __ATOMIC_RELAXED);
    t_eis_counters = &g_eis_counters[n < EIS_COUNTER_BLOCKS ? n : EIS_COUNTER_BLOCKS - 1u];
    return t_eis_counters;
}

void spu_eidx_share_count(spu_eidx_share_counter which, unsigned long long amount)
{
    unsigned long long* c = &eis_counters_get()->s.value[which];
    __atomic_store_n(c, __atomic_load_n(c, __ATOMIC_RELAXED) + amount, __ATOMIC_RELAXED);
}
#define EIS_COUNT(which) spu_eidx_share_count(which, 1ull)

void spu_eidx_share_stats_sum(spu_eidx_share_stats* out)
{
    memset(out, 0, sizeof *out);
    for (uint32_t b = 0; b < EIS_COUNTER_BLOCKS; b++)
        for (int c = 0; c < SPU_EIS_C_N; c++) out->value[c] += __atomic_load_n(&g_eis_counters[b].s.value[c], __ATOMIC_RELAXED);
}

uint64_t spu_eidx_share_slot_only_bytes(void) { return __atomic_load_n(&g_eis_slot_only_bytes, __ATOMIC_RELAXED); }
uint64_t spu_eidx_share_table_bytes(void) { return __atomic_load_n(&g_eis_table_bytes, __ATOMIC_RELAXED); }
uint64_t spu_eidx_share_heap_bytes(void) { return __atomic_load_n(&g_eis_heap_bytes, __ATOMIC_RELAXED); }

void spu_eidx_share_configure(int mode)
{
    if (mode < SPU_EIDX_OFF || mode >= SPU_EIDX_MODES) mode = SPU_EIDX_OFF;
    if (mode && !g_eis_sets) {
        g_eis_sets = (eidx_payload_set*)calloc(EIS_SETS, sizeof *g_eis_sets);
        if (!g_eis_sets) mode = SPU_EIDX_OFF;
    }
    __atomic_store_n(&g_eis_share_mode, mode, __ATOMIC_RELEASE);
}
int spu_eidx_share_mode(void) { return __atomic_load_n(&g_eis_share_mode, __ATOMIC_RELAXED); }

static uint32_t eis_payload_bytes(const spu_eidx_payload* p) { return (uint32_t)sizeof *p + p->result_bytes + p->key_bytes; }

static void idx_reclaim_dead_slots(void);

static int eis_reserve(uint64_t bytes)
{
    uint64_t used = spu_eidx_share_heap_bytes();
    do {
        if (used + bytes > EIS_CAP_BYTES) return 0;
    } while (!__atomic_compare_exchange_n(&g_eis_heap_bytes, &used, used + bytes, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    return 1;
}

static void eis_unreserve(uint64_t bytes) { __atomic_fetch_sub(&g_eis_heap_bytes, bytes, __ATOMIC_RELAXED); }

static void eis_free(spu_eidx_payload* p)
{
    if (__atomic_load_n(&p->holders, __ATOMIC_RELAXED) != 0u) EIS_COUNT(SPU_EIS_C_FREED_WITH_REFERENCES);
    eis_unreserve(eis_payload_bytes(p));
    free(p);
}

void spu_eidx_payload_addref(spu_eidx_payload* p) { __atomic_fetch_add(&p->refs, 1u, __ATOMIC_RELAXED); }

void spu_eidx_payload_release(spu_eidx_payload* p)
{
    if (__atomic_sub_fetch(&p->refs, 1u, __ATOMIC_ACQ_REL) == 0u) eis_free(p);
}

static void eis_slot_ref_take(spu_eidx_payload* p)
{
    spu_eidx_payload_addref(p);
    const uint32_t before = __atomic_fetch_add(&p->holders, 1u, __ATOMIC_ACQ_REL);
    if (before == 0u) __atomic_fetch_add(&g_eis_slot_only_bytes, eis_payload_bytes(p), __ATOMIC_RELAXED);
}

static void eis_slot_ref_drop(spu_eidx_payload* p)
{
    const uint32_t before = __atomic_fetch_sub(&p->holders, 1u, __ATOMIC_ACQ_REL);
    if (before == 1u) __atomic_fetch_sub(&g_eis_slot_only_bytes, eis_payload_bytes(p), __ATOMIC_RELAXED);
    spu_eidx_payload_release(p);
}

/* the table gives up its reference; the set's busy flag is held by the caller */
static void eis_unlink(spu_eidx_payload* p)
{
    __atomic_fetch_sub(&g_eis_table_bytes, eis_payload_bytes(p), __ATOMIC_RELAXED);
    const uint32_t before = __atomic_fetch_and(&p->holders, ~EIS_LINKED, __ATOMIC_ACQ_REL);
    if (before != EIS_LINKED) __atomic_fetch_add(&g_eis_slot_only_bytes, eis_payload_bytes(p), __ATOMIC_RELAXED);
    EIS_COUNT(SPU_EIS_C_EVICTED);
    spu_eidx_payload_release(p);
}

/* where the stream's key ends, as the header and flags say: the bytes the decoder can read, at most `limit` */
static uint32_t eis_key_end(uint32_t triangles, const uint8_t* packed, uint32_t limit)
{
    const uint32_t flag_bytes = (uint32_t)packed[4] << 8 | packed[5], value_bits = packed[6];
    const uint32_t code_end = 8u + flag_bytes + ((2u * triangles + 7u) >> 3);
    const uint32_t counted = 2u * ((8u * flag_bytes + 15u) >> 4);
    uint32_t flags = 0;
    uint32_t at = 0;
    for (uint64_t word; at + sizeof word <= counted && 8u + at + sizeof word <= limit; at += sizeof word) {
        memcpy(&word, packed + 8u + at, sizeof word);
        flags += (uint32_t)__builtin_popcountll(word);
    }
    for (; at < counted && 8u + at < limit; at++) flags += (uint32_t)__builtin_popcount(packed[8u + at]);
    const uint32_t values_end = code_end + ((flags < 8u ? 8u : flags) * value_bits + 7u) / 8u;
    const uint32_t aligned = (code_end + 15u) & ~15u;
    const uint32_t end = values_end > aligned ? values_end : aligned;
    return end < limit ? end : limit;
}

/* the start and the last two windows of the key: lists of one mesh shape differ in their values, at the end */
static uint32_t eis_set_of(uint32_t triangles, const uint8_t* packed, uint32_t limit)
{
    const uint32_t end = eis_key_end(triangles, packed, limit);
    const uint32_t offsets[3] = { 0u, end >= 2u * EIS_HASH_WINDOW ? end - 2u * EIS_HASH_WINDOW : 0u, end - EIS_HASH_WINDOW };
    uint64_t h = 0x9E3779B97F4A7C15ull * ((uint64_t)triangles << 32 | end);
    for (int w = 0; w < 3; w++) {
        uint64_t two[2];
        memcpy(two, packed + offsets[w], sizeof two);
        h = (h ^ two[0]) * 0xBF58476D1CE4E5B9ull;
        h = (h ^ two[1]) * 0x94D049BB133111EBull;
        h ^= h >> 29;
    }
    return (uint32_t)(h >> 32) & (EIS_SETS - 1u);
}

static int eis_set_enter(eidx_payload_set* set) { return !__atomic_exchange_n(&set->busy, 1u, __ATOMIC_ACQUIRE); }
static void eis_set_leave(eidx_payload_set* set) { __atomic_store_n(&set->busy, 0u, __ATOMIC_RELEASE); }

static int eis_report_is_due(void)
{
    struct timespec now;
#if defined(_WIN32)
    timespec_get(&now, TIME_UTC);
#else
    clock_gettime(CLOCK_MONOTONIC, &now);
#endif
    int64_t due = __atomic_load_n(&g_eis_report_due, __ATOMIC_RELAXED);
    if (!due) {
        __atomic_compare_exchange_n(&g_eis_report_due, &due, (int64_t)now.tv_sec + EIS_REPORT_PERIOD_SECONDS, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        return 0;
    }
    return (int64_t)now.tv_sec >= due &&
           __atomic_compare_exchange_n(&g_eis_report_due, &due, (int64_t)now.tv_sec + EIS_REPORT_PERIOD_SECONDS, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
}

/* `entry` holds the packed bytes of the payload; `live` is where the stream lies in the local store */
static int eis_payload_equal(spu_eidx_payload* p, const uint8_t* live)
{
    const unsigned long long compared_before = t_record.stats.compared[SPU_EGPU_RECORD_STREAM_INDEX];
    const spu_egpu_record_range range = t_record.source.index;
    const uint8_t* const entry = p->bytes + p->result_bytes;
    const int equal = spu_egpu_record_equal(&p->proof, SPU_EGPU_RECORD_STREAM_INDEX, entry, live, p->key_bytes);
    if (equal)
        EIS_COUNT(t_record.stats.compared[SPU_EGPU_RECORD_STREAM_INDEX] != compared_before ? SPU_EIS_C_HITS_COMPARED : SPU_EIS_C_HITS_PROVED);
    else if (t_record.source.valid && range.ea && p->key_bytes > range.bytes && p->key_bytes - range.bytes <= RECORD_TAIL_LIMIT &&
             memcmp(entry + range.bytes, live + range.bytes, p->key_bytes - range.bytes))
        EIS_COUNT(SPU_EIS_C_TAIL_MISMATCHES);
    return equal;
}

spu_eidx_payload* spu_eidx_payload_find(uint32_t triangles, const uint8_t* live, uint32_t live_limit)
{
    if (!g_eis_sets || live_limit < EIS_HASH_WINDOW) return NULL;
    EIS_COUNT(SPU_EIS_C_LOOKUPS);
    if (!(eis_counters_get()->s.value[SPU_EIS_C_LOOKUPS] & 255u) && eis_report_is_due()) spu_eidx_share_report();
    if (8u + ((uint32_t)live[4] << 8 | live[5]) + ((2u * triangles + 7u) >> 3) > live_limit) return NULL;
    eidx_payload_set* const set = &g_eis_sets[eis_set_of(triangles, live, live_limit)];
    if (!eis_set_enter(set)) { EIS_COUNT(SPU_EIS_C_BUSY); return NULL; }
    spu_eidx_payload* found = NULL;
    for (unsigned w = 0; w < EIS_WAYS && !found; w++) {
        spu_eidx_payload* const p = set->way[w];
        if (!p || p->triangles != triangles || p->key_bytes > live_limit || memcmp(p->bytes + p->result_bytes, live, 8u)) continue;
        if (!eis_payload_equal(p, live)) continue;
        spu_eidx_payload_addref(p);
        found = p;
    }
    eis_set_leave(set);
    if (!found) EIS_COUNT(SPU_EIS_C_MISSES);
    return found;
}

int spu_eidx_payload_verify(spu_eidx_payload* p, const uint8_t* live, uint32_t live_limit)
{
    if (p->key_bytes > live_limit) return 0;
    eidx_payload_set* const set = &g_eis_sets[eis_set_of(p->triangles, p->bytes + p->result_bytes, p->key_bytes)];
    if (!eis_set_enter(set)) { EIS_COUNT(SPU_EIS_C_BUSY); return 0; }
    const int equal = eis_payload_equal(p, live);
    eis_set_leave(set);
    return equal;
}

/* evicts one linked payload that no slot refers to, so that its bytes come free; 0 = none in the sets looked at */
static int eis_sweep_one(void)
{
    for (unsigned n = 0; n < EIS_SWEEP_SETS; n++) {
        eidx_payload_set* const set = &g_eis_sets[__atomic_fetch_add(&g_eis_sweep, 1u, __ATOMIC_RELAXED) & (EIS_SETS - 1u)];
        if (!eis_set_enter(set)) continue;
        for (unsigned w = 0; w < EIS_WAYS; w++) {
            if (!set->way[w] || __atomic_load_n(&set->way[w]->holders, __ATOMIC_ACQUIRE) != EIS_LINKED) continue;
            eis_unlink(set->way[w]);
            set->way[w] = NULL;
            eis_set_leave(set);
            return 1;
        }
        eis_set_leave(set);
    }
    return 0;
}

/* every allocated payload counts against the one cap, wherever it is held, until it is freed */
static int eis_make_room(uint64_t bytes)
{
    if (eis_reserve(bytes)) return 1;
    idx_reclaim_dead_slots();
    while (!eis_reserve(bytes))
        if (!eis_sweep_one()) return 0;
    return 1;
}

spu_eidx_payload* spu_eidx_payload_store(uint32_t triangles, const uint8_t* packed, uint32_t key_bytes, const uint8_t* result,
                                         uint32_t list_bytes, uint32_t result_bytes, uint32_t nflag)
{
    if (!g_eis_sets || key_bytes < EIS_HASH_WINDOW || !list_bytes || (list_bytes & 15u) || 6u * triangles > list_bytes ||
        result_bytes < list_bytes)
        return NULL;
    const size_t total = sizeof(spu_eidx_payload) + result_bytes + key_bytes;
    if (!eis_make_room(total)) { EIS_COUNT(SPU_EIS_C_OVER_BUDGET); return NULL; }
    spu_eidx_payload* const p = (spu_eidx_payload*)malloc(total);
    if (!p) { eis_unreserve(total); return NULL; }
    memset(p, 0, sizeof *p);
    p->serial = __atomic_add_fetch(&g_eis_serial, 1u, __ATOMIC_RELAXED);
#if defined(EDGE_IDX_SHARE_MUTATION) && EDGE_IDX_SHARE_MUTATION == 3
    p->serial = 1u + (p->serial & 0u);
#endif
    p->triangles = triangles;
#if defined(EDGE_IDX_SHARE_MUTATION) && EDGE_IDX_SHARE_MUTATION == 7
    p->count = 3u * (triangles - 1u);
#else
    p->count = 3u * triangles;
#endif
    p->key_bytes = key_bytes;
    p->list_bytes = list_bytes;
    p->result_bytes = result_bytes;
    p->nflag = nflag;
    p->refs = 2u;
    p->holders = EIS_LINKED;
    p->hash = idx_copy_and_hash(p->bytes, result, result_bytes, 2u * p->count);
    memcpy(p->bytes + result_bytes, packed, key_bytes);
    eidx_payload_set* const set = &g_eis_sets[eis_set_of(triangles, p->bytes + result_bytes, key_bytes)];
    if (!eis_set_enter(set)) { EIS_COUNT(SPU_EIS_C_BUSY); eis_unreserve(total); free(p); return NULL; }
    unsigned victim = EIS_WAYS;
    spu_eidx_payload* same = NULL;
    for (unsigned w = 0; w < EIS_WAYS; w++) {
        spu_eidx_payload* const q = set->way[w];
        if (!q) { if (victim == EIS_WAYS) victim = w; continue; }
        if (q->triangles == triangles && q->key_bytes == key_bytes && !memcmp(q->bytes + q->result_bytes, packed, key_bytes)) { same = q; break; }
    }
    if (same) {
        spu_eidx_payload_addref(same);
        eis_set_leave(set);
        eis_unreserve(total);
        free(p);
        return same;
    }
    if (victim == EIS_WAYS) {
        victim = set->victim;
        set->victim = (victim + 1u) % EIS_WAYS;
        eis_unlink(set->way[victim]);
    }
    set->way[victim] = p;
    __atomic_fetch_add(&g_eis_table_bytes, total, __ATOMIC_RELAXED);
    eis_set_leave(set);
    EIS_COUNT(SPU_EIS_C_CREATED);
    return p;
}

/* host tests only: drop every linked payload */
void spu_eidx_share_clear(void)
{
    if (!g_eis_sets) return;
    for (unsigned s = 0; s < EIS_SETS; s++) {
        eidx_payload_set* const set = &g_eis_sets[s];
        while (!eis_set_enter(set)) sched_yield();
        for (unsigned w = 0; w < EIS_WAYS; w++)
            if (set->way[w]) { eis_unlink(set->way[w]); set->way[w] = NULL; }
        eis_set_leave(set);
    }
}

void spu_eidx_share_report(void)
{
    const int mode = spu_eidx_share_mode();
    if (!mode) return;
    spu_eidx_share_stats t;
    spu_eidx_share_stats_sum(&t);
    fprintf(stderr, "[edge-idx-share] mode %d:", mode);
    static const char* const k_name[SPU_EIS_C_N] = {
        "lookups", "hits proved", "hits compared", "misses", "busy", "guards declined", "created", "evicted", "over budget",
        "published shared", "copied: not eligible", "copied: not stored shared", "copied: recording or other", "fills: list put", "fills: other put",
        "fills: kernel", "fills: custom encode", "fills: cull declined", "fills: replay segment end", "fills: check run",
        "tail mismatches", "check differ (must be 0)", "freed with references (must be 0)", "dropped at job end", "PUTs over an unwritten list after its PUT"
    };
    for (int c = 0; c < SPU_EIS_C_N; c++) fprintf(stderr, " %s %llu;", k_name[c], t.value[c]);
    fprintf(stderr, " heap bytes %llu of %d; linked %llu; held by slots only %llu\n", (unsigned long long)spu_eidx_share_heap_bytes(), EIS_CAP_BYTES,
            (unsigned long long)spu_eidx_share_table_bytes(), (unsigned long long)spu_eidx_share_slot_only_bytes());
}
