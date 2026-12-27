/* spu_edge_idx.inc: the store behind spu_edge_idx.h, included by spu_edge_gpu.c (a host test includes it after its own
 * spu_egpu_gen). Atomics are the compiler builtins; there is no lock on any per-PUT path.
 *
 * Slots belong to the thread that published them (its owner): one ring of slots per size class, each slot a fixed buffer, so
 * allocation is one index step and needs no lock. Any thread may kill a slot (a PUT that overlaps it, the renderer after
 * materializing it); only the owner rewrites one, and only once it is dead or past the aging limit. A slot's `meta` word holds
 * its state and id together, so a kill names exactly the slot it saw and a reader's validation covers state and identity at once.
 * The page table finds the slots that overlap a range without a scan: 4 KiB pages hash to a bucket of four words, each word
 * naming one slot that touches that page. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    IDX_OWNER_BITS = 4, IDX_CLASS_BITS = 3, IDX_GEN_BITS = 12, IDX_SLOT_BITS = 13,
    IDX_OWNERS = 1u << IDX_OWNER_BITS,
    IDX_SLOT_MAX = 1u << IDX_SLOT_BITS,
    IDX_GEN_MASK = (1u << IDX_GEN_BITS) - 1u,
    IDX_GEN_SHIFT = IDX_SLOT_BITS,
    IDX_CLASS_SHIFT = IDX_GEN_SHIFT + IDX_GEN_BITS,
    IDX_OWNER_SHIFT = IDX_CLASS_SHIFT + IDX_CLASS_BITS,
    IDX_CLASSES = 5,
    IDX_SHARED_CLASS = IDX_CLASSES,   /* slots that refer to a payload and hold no bytes of their own */
    IDX_CLASS_COUNT = IDX_CLASSES + 1,
    IDX_SHARED_SLOTS = 512,
    IDX_DEAD_SLOTS_SWEPT = 2,
    IDX_SMALLEST_CLASS_BYTES = 2048,
    IDX_FREE_SLOT_PROBES = 24,
    IDX_PAGE_SHIFT = 12, IDX_BUCKETS = 1u << 16, IDX_WAYS = 4,
    IDX_COUNTER_BLOCKS = 32,
    IDX_HASH_LANES_BYTES = 32,
    IDX_DEFAULT_PERCENT = 100,
};
#define IDX_STAMP_MAGIC 0x58444945u
#define IDX_STAMP_MAGIC_INVERSE (~IDX_STAMP_MAGIC)
enum { IDX_STATE_FREE = 0, IDX_STATE_LIVE = 1, IDX_STATE_DEAD = 2 };
#define IDX_META(state, id) (((uint64_t)(state) << 32) | (uint32_t)(id))
#define IDX_LD(field) __atomic_load_n(&(field), __ATOMIC_RELAXED)
#define IDX_ST(field, value) __atomic_store_n(&(field), (value), __ATOMIC_RELAXED)

/* lists up to 2, 4, 8, 16 and 32 KiB: how many slots an owner holds at the default size (7 KiB lists are the common case) */
static const uint32_t k_idx_default_slots[IDX_CLASSES] = { 128, 128, 192, 48, 16 };

typedef struct {
    uint64_t meta;
    uint32_t ea, size, count, stamped, gen, readers;
    uint64_t hash, serial;
    spu_eidx_payload* payload;
} idx_slot;
typedef struct {
    idx_slot* slot;
    uint8_t* bytes;
    uint32_t slots, bytes_per, cursor;
} idx_class;
typedef struct { idx_class cls[IDX_CLASS_COUNT]; uint32_t dead_sweep; } idx_owner;
typedef struct { spu_eidx_stats s; uint8_t pad[64]; } idx_counters;

static int g_eidx_mode;
static uint32_t g_eidx_percent = IDX_DEFAULT_PERCENT;
static uint64_t* g_eidx_pages;
static uint32_t g_eidx_live;
static idx_owner* g_eidx_owner[IDX_OWNERS];
static uint32_t g_eidx_owner_count;
static idx_counters g_eidx_counters[IDX_COUNTER_BLOCKS];
static uint32_t g_eidx_counter_count;
static _Thread_local int t_eidx_owner = -1;
static _Thread_local idx_counters* t_eidx_counters;

static idx_counters* idx_counters_get(void)
{
    if (__builtin_expect(t_eidx_counters != NULL, 1)) return t_eidx_counters;
    const uint32_t n = __atomic_fetch_add(&g_eidx_counter_count, 1u, __ATOMIC_RELAXED);
    t_eidx_counters = &g_eidx_counters[n < IDX_COUNTER_BLOCKS ? n : IDX_COUNTER_BLOCKS - 1u];
    return t_eidx_counters;
}
#define IDX_COUNT(field) do { unsigned long long* c_ = &idx_counters_get()->s.field; \
    __atomic_store_n(c_, __atomic_load_n(c_, __ATOMIC_RELAXED) + 1ull, __ATOMIC_RELAXED); } while (0)

void spu_eidx_stats_sum(spu_eidx_stats* out)
{
    memset(out, 0, sizeof *out);
    unsigned long long* sum = (unsigned long long*)out;
    const size_t fields = sizeof *out / sizeof *sum;
    for (uint32_t b = 0; b < IDX_COUNTER_BLOCKS; b++) {
        const unsigned long long* one = (const unsigned long long*)&g_eidx_counters[b].s;
        for (size_t f = 0; f < fields; f++) sum[f] += __atomic_load_n(&one[f], __ATOMIC_RELAXED);
    }
}

void spu_eidx_note_window_dropped(void) { IDX_COUNT(windows_dropped); }

void spu_eidx_configure(int mode, uint32_t slot_percent)
{
    if (mode < SPU_EIDX_OFF || mode >= SPU_EIDX_MODES) mode = SPU_EIDX_OFF;
    if (mode && !g_eidx_pages) {
        g_eidx_pages = (uint64_t*)calloc((size_t)IDX_BUCKETS * IDX_WAYS, sizeof(uint64_t));
        if (!g_eidx_pages) mode = SPU_EIDX_OFF;
    }
    if (slot_percent) g_eidx_percent = slot_percent;
    __atomic_store_n(&g_eidx_mode, mode, __ATOMIC_RELEASE);
}
int spu_eidx_mode(void) { return __atomic_load_n(&g_eidx_mode, __ATOMIC_RELAXED); }
int spu_eidx_any_live(void) { return __atomic_load_n(&g_eidx_live, __ATOMIC_RELAXED) != 0; }

/* Only the producer owns this slot until the release of its live metadata.
 * Store and key each group from the same words. PUT padding is copied but
 * never contributes to the renderer's resident list key. */
static uint64_t idx_copy_and_hash(uint8_t* dst, const uint8_t* source, uint32_t size, uint32_t n)
{
    const uint64_t k = 0x9E3779B97F4A7C15ull;
    uint64_t h[4] = { n, k, ~k, (uint64_t)n * k };
    uint32_t i = 0;
    const uint32_t whole = n - n % IDX_HASH_LANES_BYTES;
    for (; i < whole; i += IDX_HASH_LANES_BYTES) {
        uint64_t words[4];
        memcpy(words, source + i, sizeof words);
        memcpy(dst + i, words, sizeof words);
        for (int lane = 0; lane < 4; lane++) {
            h[lane] = (h[lane] ^ words[lane]) * k;
            h[lane] ^= h[lane] >> 29;
        }
    }
    if (i < size) memcpy(dst + i, source + i, size - i);
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, dst + i, sizeof w);
        h[0] = (h[0] ^ w) * k;
        h[0] ^= h[0] >> 29;
    }
    if (i < n) {   /* the last n mod 8 bytes as one zero-padded word: the length is in the state, so the padding is unambiguous */
        uint64_t w = 0;
        memcpy(&w, dst + i, n - i);
        h[0] = (h[0] ^ w) * k;
        h[0] ^= h[0] >> 29;
    }
    uint64_t r =h[0] ^ (h[1] << 17 | h[1] >> 47) ^ (h[2] << 31 | h[2] >> 33) ^ (h[3] << 47 | h[3] >> 17);
    r ^= r >> 32;
    r *= k;
    return r ^ (r >> 29);
}

static idx_slot* idx_resolve(uint32_t id)
{
    const uint32_t owner = id >> IDX_OWNER_SHIFT, cls = (id >> IDX_CLASS_SHIFT) & ((1u << IDX_CLASS_BITS) - 1u), slot = id & (IDX_SLOT_MAX - 1u);
    idx_owner* o = __atomic_load_n(&g_eidx_owner[owner], __ATOMIC_ACQUIRE);
    if (!o || cls >= IDX_CLASS_COUNT || slot >= __atomic_load_n(&o->cls[cls].slots, __ATOMIC_ACQUIRE)) return NULL;
    return &o->cls[cls].slot[slot];
}
static const uint8_t* idx_bytes_of(uint32_t id)
{
    const uint32_t owner = id >> IDX_OWNER_SHIFT, cls = (id >> IDX_CLASS_SHIFT) & ((1u << IDX_CLASS_BITS) - 1u), slot = id & (IDX_SLOT_MAX - 1u);
    idx_owner* o = __atomic_load_n(&g_eidx_owner[owner], __ATOMIC_ACQUIRE);
    if (cls == IDX_SHARED_CLASS) return __atomic_load_n(&o->cls[cls].slot[slot].payload, __ATOMIC_ACQUIRE)->bytes;
    return o->cls[cls].bytes + (size_t)slot * o->cls[cls].bytes_per;
}

static inline uint64_t* idx_bucket(uint32_t page) { return &g_eidx_pages[(size_t)(page & (IDX_BUCKETS - 1u)) * IDX_WAYS]; }
static inline uint64_t idx_word(uint32_t page, uint32_t id) { return (uint64_t)page << 32 | id; }

static void idx_pages_remove(uint32_t first_page, uint32_t end_page, uint32_t id)
{
    for (uint32_t page = first_page; page < end_page; page++) {
        uint64_t* bucket = idx_bucket(page);
        for (unsigned way = 0; way < IDX_WAYS; way++) {
            uint64_t expected = idx_word(page, id);
            if (__atomic_load_n(&bucket[way], __ATOMIC_RELAXED) == expected)
                __atomic_compare_exchange_n(&bucket[way], &expected, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        }
    }
}

static int idx_word_is_stale(uint64_t word)
{
    idx_slot* s = idx_resolve((uint32_t)word);
    return !s || __atomic_load_n(&s->meta, __ATOMIC_ACQUIRE) != IDX_META(IDX_STATE_LIVE, (uint32_t)word);
}

/* 0 = no room in one of the pages (those already taken are given back) */
static int idx_pages_insert(uint32_t ea, uint32_t size, uint32_t id)
{
    const uint32_t first = ea >> IDX_PAGE_SHIFT, end = ((ea + size - 1u) >> IDX_PAGE_SHIFT) + 1u;
    for (uint32_t page = first; page < end; page++) {
        uint64_t* bucket = idx_bucket(page);
        int placed = 0;
        for (int pass = 0; pass < 2 && !placed; pass++)
            for (unsigned way = 0; way < IDX_WAYS && !placed; way++) {
                uint64_t expected = __atomic_load_n(&bucket[way], __ATOMIC_RELAXED);
                if (expected && !(pass && idx_word_is_stale(expected))) continue;
                placed = __atomic_compare_exchange_n(&bucket[way], &expected, idx_word(page, id), 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
            }
        if (!placed) { idx_pages_remove(first, page, id); return 0; }
    }
    return 1;
}

/* the slot's range, read between two looks at its state: a slot that was live at both looks was not rewritten meanwhile */
static int idx_snapshot_range(idx_slot* s, uint32_t id, uint32_t* ea, uint32_t* size)
{
    const uint64_t before = __atomic_load_n(&s->meta, __ATOMIC_ACQUIRE);
    if (before != IDX_META(IDX_STATE_LIVE, id)) return 0;
    *ea = IDX_LD(s->ea);
    *size = IDX_LD(s->size);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return IDX_LD(s->meta) == before;
}

static int idx_kill(idx_slot* s, uint32_t id)
{
    uint32_t ea, size;
    if (!idx_snapshot_range(s, id, &ea, &size)) return 0;
    uint64_t expected = IDX_META(IDX_STATE_LIVE, id);
    if (!__atomic_compare_exchange_n(&s->meta, &expected, IDX_META(IDX_STATE_DEAD, id), 0, __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE))
        return 0;
    idx_pages_remove(ea >> IDX_PAGE_SHIFT, ((ea + size - 1u) >> IDX_PAGE_SHIFT) + 1u, id);
    __atomic_fetch_sub(&g_eidx_live, 1u, __ATOMIC_RELAXED);
    return 1;
}

/* a reader holds a slot's bytes still by counting itself in; the owner takes back only a slot nobody counts in on */
static int idx_pin(uint32_t id, spu_eidx_view* view)
{
    idx_slot* s = idx_resolve(id);
    if (!s || __atomic_load_n(&s->meta, __ATOMIC_SEQ_CST) != IDX_META(IDX_STATE_LIVE, id)) return 0;
    __atomic_fetch_add(&s->readers, 1u, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&s->meta, __ATOMIC_SEQ_CST) != IDX_META(IDX_STATE_LIVE, id)) {
        __atomic_fetch_sub(&s->readers, 1u, __ATOMIC_RELEASE);
        return 0;
    }
    view->id = id;
    view->ea = IDX_LD(s->ea); view->size = IDX_LD(s->size); view->count = IDX_LD(s->count);
    view->hash = IDX_LD(s->hash); view->stamped = (int)IDX_LD(s->stamped);
    view->bytes = idx_bytes_of(id);
    view->serial = IDX_LD(s->serial);
    return 1;
}

void spu_eidx_release(const spu_eidx_view* view)
{
    idx_slot* s = idx_resolve(view->id);
    if (s) __atomic_fetch_sub(&s->readers, 1u, __ATOMIC_RELEASE);
}

static idx_owner* idx_owner_get(void)
{
    if (__builtin_expect(t_eidx_owner >= 0, 1)) return g_eidx_owner[t_eidx_owner];
    if (t_eidx_owner == -2) return NULL;
    const uint32_t n = __atomic_fetch_add(&g_eidx_owner_count, 1u, __ATOMIC_RELAXED);
    idx_owner* o = n < IDX_OWNERS ? (idx_owner*)calloc(1, sizeof *o) : NULL;
    int ok = o != NULL;
    for (int c = 0; ok && c < IDX_CLASSES; c++) {
        idx_class* k = &o->cls[c];
        k->slots = k_idx_default_slots[c] * g_eidx_percent / 100u;
        if (!k->slots) k->slots = 1;
        if (k->slots > IDX_SLOT_MAX) k->slots = IDX_SLOT_MAX;
        k->bytes_per = (uint32_t)IDX_SMALLEST_CLASS_BYTES << c;
        k->slot = (idx_slot*)calloc(k->slots, sizeof *k->slot);
        k->bytes = (uint8_t*)calloc(k->slots, k->bytes_per);
        ok = k->slot && k->bytes;
    }
    if (!ok) {
        if (o) for (int c = 0; c < IDX_CLASSES; c++) { free(o->cls[c].slot); free(o->cls[c].bytes); }
        free(o);
        t_eidx_owner = -2;
        return NULL;
    }
    __atomic_store_n(&g_eidx_owner[n], o, __ATOMIC_RELEASE);
    t_eidx_owner = (int)n;
    return o;
}

static int idx_class_of(uint32_t size)
{
    int cls = 0;
    while (cls < IDX_CLASSES - 1 && size > ((uint32_t)IDX_SMALLEST_CLASS_BYTES << cls)) cls++;
    return cls;
}

/* the owner's next slot that is not live and that no reader holds, or -1 */
static int idx_free_slot(idx_class* k)
{
    const uint32_t probes = k->slots < IDX_FREE_SLOT_PROBES ? k->slots : IDX_FREE_SLOT_PROBES;
    for (uint32_t p = 0; p < probes; p++) {
        const uint32_t index = k->cursor;
        k->cursor = index + 1u == k->slots ? 0u : index + 1u;
        idx_slot* s = &k->slot[index];
        if ((__atomic_load_n(&s->meta, __ATOMIC_SEQ_CST) >> 32) != IDX_STATE_LIVE && __atomic_load_n(&s->readers, __ATOMIC_SEQ_CST) == 0)
            return (int)index;
    }
    return -1;
}

static int idx_put_refused(uint32_t ea, uint32_t size, uint32_t count)
{
    IDX_COUNT(offered);
    if (size < SPU_EIDX_MIN_PUT_BYTES || size > SPU_EIDX_MAX_PUT_BYTES || (size & 15u) || count > size / 2u) { IDX_COUNT(refused_size); return 1; }
    if ((ea & 15u) || ea + size < ea) { IDX_COUNT(refused_align); return 1; }
    return 0;
}

static uint32_t idx_take_id(idx_slot* s, int cls, int index)
{
    uint32_t gen = (s->gen + 1u) & IDX_GEN_MASK;
    if (!gen) gen = 1u;
    s->gen = gen;
    return ((uint32_t)t_eidx_owner << IDX_OWNER_SHIFT) | ((uint32_t)cls << IDX_CLASS_SHIFT) | (gen << IDX_GEN_SHIFT) | (uint32_t)index;
}

/* the slot's fields are in place: make it live, list its pages, give the stamp */
static uint32_t idx_go_live(idx_slot* s, uint32_t id, uint32_t ea, uint32_t size, uint32_t count, int stamped, uint64_t hash,
                            uint64_t serial, uint8_t stamp[SPU_EIDX_STAMP_BYTES])
{
    IDX_ST(s->ea, ea); IDX_ST(s->size, size); IDX_ST(s->count, count);
    IDX_ST(s->stamped, (uint32_t)(stamped != 0)); IDX_ST(s->hash, hash); IDX_ST(s->serial, serial);
    __atomic_store_n(&s->meta, IDX_META(IDX_STATE_LIVE, id), __ATOMIC_SEQ_CST);
    __atomic_fetch_add(&g_eidx_live, 1u, __ATOMIC_RELAXED);
    if (!idx_pages_insert(ea, size, id)) {
        idx_kill(s, id);
        IDX_COUNT(refused_no_page);
        return 0;
    }
    if (stamped) {
        const uint32_t words[4] = { IDX_STAMP_MAGIC, id, (uint32_t)hash, IDX_STAMP_MAGIC_INVERSE };
        memcpy(stamp, words, sizeof words);
    }
    IDX_COUNT(published);
    return id;
}

uint32_t spu_eidx_publish_serial(const uint8_t* source, uint32_t ea, uint32_t size, uint32_t count, int stamped,
                                 uint8_t stamp[SPU_EIDX_STAMP_BYTES], uint64_t serial)
{
    if (idx_put_refused(ea, size, count)) return 0;
    idx_owner* o = idx_owner_get();
    if (!o) { IDX_COUNT(refused_no_owner); return 0; }
    const int cls = idx_class_of(size);
    idx_class* k = &o->cls[cls];
    const int index = idx_free_slot(k);
    if (index < 0) { IDX_COUNT(refused_no_slot); return 0; }
    idx_slot* s = &k->slot[index];
    const uint32_t id = idx_take_id(s, cls, index);
    const uint64_t hash = idx_copy_and_hash(k->bytes + (size_t)index * k->bytes_per, source, size, count * 2u);
    return idx_go_live(s, id, ea, size, count, stamped, hash, serial, stamp);
}

uint32_t spu_eidx_publish(const uint8_t* source, uint32_t ea, uint32_t size, uint32_t count, int stamped,
                          uint8_t stamp[SPU_EIDX_STAMP_BYTES])
{
    return spu_eidx_publish_serial(source, ea, size, count, stamped, stamp, 0);
}

/* only the owner calls this, for a slot that is not live: no new pin can succeed, so no reader and no pin means nobody looks */
static void idx_slot_drop_payload(idx_slot* s)
{
    spu_eidx_payload* const p = s->payload;
    if (!p || (__atomic_load_n(&s->meta, __ATOMIC_SEQ_CST) >> 32) == IDX_STATE_LIVE || __atomic_load_n(&s->readers, __ATOMIC_SEQ_CST)) return;
    __atomic_store_n(&s->payload, NULL, __ATOMIC_RELEASE);
    eis_slot_ref_drop(p);
}

static void idx_sweep_dead_slots(idx_owner* o, const idx_slot* keep)
{
    idx_class* k = &o->cls[IDX_SHARED_CLASS];
    for (unsigned n = 0; n < IDX_DEAD_SLOTS_SWEPT; n++) {
        idx_slot* s = &k->slot[o->dead_sweep];
        o->dead_sweep = o->dead_sweep + 1u == k->slots ? 0u : o->dead_sweep + 1u;
        if (s != keep) idx_slot_drop_payload(s);
    }
}

static void idx_reclaim_dead_slots(void)
{
    idx_owner* const o = t_eidx_owner >= 0 ? g_eidx_owner[t_eidx_owner] : NULL;
    if (!o) return;
    idx_class* const k = &o->cls[IDX_SHARED_CLASS];
    if (!k->slot) return;
    for (uint32_t n = 0; n < k->slots; n++) idx_slot_drop_payload(&k->slot[n]);
}

uint32_t spu_eidx_publish_shared(spu_eidx_payload* p, uint32_t ea, uint32_t size, int stamped, uint8_t stamp[SPU_EIDX_STAMP_BYTES])
{
    if (size / 2u < p->count || size > p->list_bytes) return 0;
    if (idx_put_refused(ea, size, p->count)) return 0;
    idx_owner* o = idx_owner_get();
    if (!o) { IDX_COUNT(refused_no_owner); return 0; }
    idx_class* k = &o->cls[IDX_SHARED_CLASS];
    if (!k->slot) {
        k->slot = (idx_slot*)calloc(IDX_SHARED_SLOTS, sizeof *k->slot);
        if (!k->slot) { IDX_COUNT(refused_no_slot); return 0; }
        __atomic_store_n(&k->slots, IDX_SHARED_SLOTS, __ATOMIC_RELEASE);
    }
    const int index = idx_free_slot(k);
    if (index < 0) { IDX_COUNT(refused_no_slot); return 0; }
    idx_slot* s = &k->slot[index];
    idx_slot_drop_payload(s);
    const uint32_t id = idx_take_id(s, IDX_SHARED_CLASS, index);
    eis_slot_ref_take(p);
    __atomic_store_n(&s->payload, p, __ATOMIC_RELEASE);
    const uint32_t live = idx_go_live(s, id, ea, size, p->count, stamped, p->hash, p->serial, stamp);
    idx_sweep_dead_slots(o, s);
    return live;
}

void spu_eidx_revoke(uint32_t id)
{
    idx_slot* s = idx_resolve(id);
    if (s && idx_kill(s, id)) {
        IDX_COUNT(revoked);
#if defined(EDGE_IDX_SHARE_MUTATION) && EDGE_IDX_SHARE_MUTATION == 4
        if (s->payload) { spu_eidx_payload* const p = s->payload; s->payload = NULL; eis_slot_ref_drop(p); }
#endif
    }
}

void spu_eidx_revoke_range(uint32_t lo, uint32_t hi)
{
    if (hi <= lo || !spu_eidx_any_live()) return;
    IDX_COUNT(revoke_calls);
    for (uint32_t page = lo >> IDX_PAGE_SHIFT, last = (hi - 1u) >> IDX_PAGE_SHIFT; page <= last; page++) {
        uint64_t* bucket = idx_bucket(page);
        for (unsigned way = 0; way < IDX_WAYS; way++) {
            uint64_t word = __atomic_load_n(&bucket[way], __ATOMIC_RELAXED);
            if (!word || (uint32_t)(word >> 32) != page) continue;
            IDX_COUNT(revoke_scans);
            const uint32_t id = (uint32_t)word;
            idx_slot* s = idx_resolve(id);
            uint32_t ea, size;
            if (!s || __atomic_load_n(&s->meta, __ATOMIC_ACQUIRE) != IDX_META(IDX_STATE_LIVE, id)) {
                __atomic_compare_exchange_n(&bucket[way], &word, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
                continue;
            }
            if (idx_snapshot_range(s, id, &ea, &size) && ea < hi && lo < ea + size && idx_kill(s, id)) IDX_COUNT(revoked);
        }
    }
}

int spu_eidx_is_stamp(const uint8_t* head)
{
    uint32_t w[4];
    memcpy(w, head, sizeof w);
    return w[0] == IDX_STAMP_MAGIC && w[3] == IDX_STAMP_MAGIC_INVERSE;
}

int spu_eidx_stamp_view(const uint8_t* head, uint32_t ea, spu_eidx_view* view)
{
    uint32_t w[4];
    memcpy(w, head, sizeof w);
    if (w[0] != IDX_STAMP_MAGIC || w[3] != IDX_STAMP_MAGIC_INVERSE) return 0;
    IDX_COUNT(stamp_reads);
    if (!idx_pin(w[1], view)) { IDX_COUNT(stamp_stale); return 0; }
    if (!view->stamped || view->ea != ea || (uint32_t)view->hash != w[2]) {
        spu_eidx_release(view);
        IDX_COUNT(stamp_stale);
        return 0;
    }
    return 1;
}

int spu_eidx_still_live(const spu_eidx_view* view)
{
    idx_slot* s = idx_resolve(view->id);
    return s && __atomic_load_n(&s->meta, __ATOMIC_ACQUIRE) == IDX_META(IDX_STATE_LIVE, view->id);
}

unsigned spu_eidx_overlaps(uint32_t lo, uint32_t hi, spu_eidx_view* views, unsigned capacity)
{
    unsigned found = 0;
    if (hi <= lo || !capacity || !spu_eidx_any_live()) return 0;
    IDX_COUNT(overlap_queries);
    for (uint32_t page = lo >> IDX_PAGE_SHIFT, last = (hi - 1u) >> IDX_PAGE_SHIFT; page <= last; page++) {
        const uint64_t* bucket = idx_bucket(page);
        for (unsigned way = 0; way < IDX_WAYS; way++) {
            const uint64_t word = __atomic_load_n(&bucket[way], __ATOMIC_RELAXED);
            if (!word || (uint32_t)(word >> 32) != page) continue;
            unsigned at = 0;
            while (at < found && views[at].id != (uint32_t)word) at++;
            if (at < found || found == capacity) continue;
            spu_eidx_view v;
            if (!idx_pin((uint32_t)word, &v)) continue;
            if (!(v.ea < hi && lo < v.ea + v.size)) { spu_eidx_release(&v); continue; }
            at = found++;
            while (at && views[at - 1].ea > v.ea) { views[at] = views[at - 1]; at--; }
            views[at] = v;
        }
    }
    return found;
}

int spu_eidx_materialize(const spu_eidx_view* view, uint8_t* host_ea)
{
    if (!spu_eidx_still_live(view)) return 0;
    if (view->size > SPU_EIDX_STAMP_BYTES) memcpy(host_ea + SPU_EIDX_STAMP_BYTES, view->bytes + SPU_EIDX_STAMP_BYTES, view->size - SPU_EIDX_STAMP_BYTES);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    memcpy(host_ea, view->bytes, SPU_EIDX_STAMP_BYTES);
    if (!spu_eidx_still_live(view)) { IDX_COUNT(materialize_lost); return 0; }
    spu_eidx_revoke(view->id);
    IDX_COUNT(materialized);
    return 1;
}

unsigned spu_eidx_materialize_range(uint32_t lo, uint32_t hi, uint8_t* guest_base)
{
    unsigned done = 0;
    for (;;) {
        spu_eidx_view views[SPU_EIDX_MAX_VIEWS];
        const unsigned n = spu_eidx_overlaps(lo, hi, views, SPU_EIDX_MAX_VIEWS);
        unsigned progress = 0;
        for (unsigned i = 0; i < n; i++) {
            if (views[i].stamped && spu_eidx_materialize(&views[i], guest_base + views[i].ea)) progress++;
            spu_eidx_release(&views[i]);
        }
        if (!progress) return done;
        done += progress;
    }
}

void spu_eidx_report(void)
{
    spu_eidx_stats t;
    spu_eidx_stats_sum(&t);
    fprintf(stderr, "[edge-idx] mode %d: published %llu of %llu offered (refused: size %llu, alignment %llu, no owner %llu, no slot %llu, "
                    "no page room %llu); PUT range checks %llu, page scans %llu, slots revoked %llu; stamp reads %llu, "
                    "stale %llu (must be 0); materialized %llu, lost %llu (must be 0); live %u\n",
            spu_eidx_mode(), t.published, t.offered, t.refused_size, t.refused_align, t.refused_no_owner, t.refused_no_slot, t.refused_no_page,
            t.revoke_calls, t.revoke_scans, t.revoked, t.stamp_reads, t.stamp_stale, t.materialized, t.materialize_lost,
            __atomic_load_n(&g_eidx_live, __ATOMIC_RELAXED));
}
