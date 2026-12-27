/* PS3_EDGE_NATIVE_JOB, the mesh store (spu_edge_mesh.h). Included by spu_edge_gpu.c.
 *
 * Writers (claim, fill, fail, evict, ban, reset) take s_emesh_mu; known, acquire, current, the views, the releases and the report
 * never do.
 * The table and everything else the store owns is allocated by the first configure with a mode, so that with the switch off
 * the store costs a few bytes of static data. */
#include "spu_edge_mesh.h"
#ifdef __SWITCH__
#include <malloc.h>
#endif

#ifndef EDGE_MESH_STORE_MUTATION
#define EDGE_MESH_STORE_MUTATION 0
#endif
/* host test hooks: the hash that decides which blobs are compared for sharing, the gap between an acquire's two state loads, and
 * the gap between a writer reading the frame number and walking the table */
#ifndef EDGE_MESH_WALK_GAP
#define EDGE_MESH_WALK_GAP() ((void)0)
#endif
#ifndef EDGE_MESH_SHARE_HASH
#define EDGE_MESH_SHARE_HASH(data, bytes, hash) (hash)
#endif
#ifndef EDGE_MESH_ACQUIRE_GAP
#define EDGE_MESH_ACQUIRE_GAP(entry) ((void)0)
#endif

enum {
    EMESH_BATCH_DEFAULT = SPU_EMESH_MAX_BATCH,
    EMESH_STORE_MB_MIN = 8, EMESH_STORE_MB_MAX = 48, EMESH_STORE_MB_DEFAULT = 32,
    EMESH_AUDIT_KB_MAX = 1024, EMESH_AUDIT_KB_DEFAULT = 32,
    EMESH_EVICT_IDLE_FRAMES = 30,
    EMESH_EVICT_TRIES = 8,
    EMESH_LEARN_WHILE_EVICTING = 8,   /* learns a frame while room is being made: each one walks the table under the writers' lock */
    EMESH_AUDIT_HOT_FRAMES = SPU_EMESH_REUSE_FRAMES,
    EMESH_AUDIT_SEEN = 4096,
    EMESH_BLOCKS_MAX = (EMESH_STORE_MB_MAX << 20) / SPU_EMESH_STORE_BLOCK,
    EMESH_BLOCK_WORDS = (EMESH_BLOCKS_MAX + 63) / 64,
    EMESH_BLOB_BUCKETS = 4096,
    EMESH_BLOBS_PER_ENTRY = 10,
    EMESH_BANNED_MAX = 256,
    EMESH_SUSPECTS = 8,
    EMESH_LOG_LIMIT = 8,
    EMESH_COUNTER_BLOCKS = 32,
    EMESH_HOLE_BYTES = 4 * SPU_EMESH_HOLE_WORDS,
    EMESH_METHOD_ARRAY_FIRST = 0x1680, EMESH_METHOD_ARRAY_END = 0x16C0,
    EMESH_METHOD_INDEX_ARRAY = 0x181C, EMESH_METHOD_LABEL_OFFSET = 0x1D6C, EMESH_METHOD_LABEL_VALUE = 0x1D74,
    EMESH_METHOD_NOP = 0x100,
    EMESH_METHOD_FORMAT_FIRST = 0x1740, EMESH_METHOD_FORMAT_END = 0x1780, EMESH_METHOD_BEGIN_END = 0x1808,
    EMESH_METHOD_DRAW_ARRAYS = 0x1814, EMESH_METHOD_DRAW_INLINE = 0x1818, EMESH_METHOD_DRAW_INDEXED = 0x1824,
    EMESH_ATTRIBUTES = (EMESH_METHOD_ARRAY_END - EMESH_METHOD_ARRAY_FIRST) / 4,
    EMESH_HEADER_INDEX_COUNT = 0x0A, EMESH_HEADER_POSE_OFFSETS = 0x32, EMESH_HEADER_POSE_BYTES = 0x36,
    EMESH_MATRIX_BYTES = EDGE_BONES_MATRIX_BYTES,
    EMESH_POSE_MAX_BYTES = EDGE_BONES_MAX_MATRICES * EDGE_BONES_MATRIX_BYTES,
    EMESH_INDEX_MAX_BYTES = SPU_EIDX_MAX_PUT_BYTES,
    EMESH_PUBLISHED_MAX_BYTES = 8 << 20,
    EMESH_VIEW_BYTES_MIN = SPU_EMESH_STAMP_BYTES
};
/* host memory a stream's copy for sharing may fill; the rest stays free for index lists and block hashes */
#define EMESH_HOST_SHADOW_LIMIT ((uint32_t)SPU_EMESH_HOST_BYTES / 4u * 3u)

static const uint32_t k_emesh_stream_word[] = { 7, 8, 9, 10, 11, 12, 17, 18, 19 };
enum { EMESH_STREAM_WORDS = sizeof k_emesh_stream_word / sizeof k_emesh_stream_word[0] };

/* One stored byte string, shared by every entry that has it: a stream in the static area or an index list in host memory. */
typedef struct emesh_blob {
    struct emesh_blob* next;
    uint32_t bytes, refs, is_list;
    uint64_t hash;
    uint8_t* data;              /* host copy: the list itself, or a stream's compare copy (NULL = not shareable) */
    uint32_t block, blocks;     /* streams: where in the static area */
    uint64_t serial;            /* lists */
} emesh_blob;

typedef struct {
    emesh_blob* blob[EMESH_BLOBS_PER_ENTRY];
    uint32_t blobs;
    uint32_t hash_bytes;        /* host bytes behind entry->block_hash */
    uint32_t strikes;
    uint32_t refused_at;
} emesh_slot_meta;

typedef struct {
    int valid;
    uint32_t frame, block;
    spu_emesh_key key;
    uint32_t ranges;
    spu_emesh_range range[SPU_EMESH_RANGES];
    spu_emesh_range differing;
    uint64_t stamp;
} emesh_suspect;

typedef struct { unsigned long long value[SPU_EMESH_COUNTERS]; } emesh_counter_block;

/* a guest range the audit has already found unchanged in lap `lap`: `digest` is over the block hashes it matched */
typedef struct { uint32_t ea, bytes, lap; uint64_t digest; } emesh_seen;

typedef struct {
    spu_emesh_entry* table;
    emesh_slot_meta meta[SPU_EMESH_SLOTS];
    emesh_blob* bucket[EMESH_BLOB_BUCKETS];
    uint64_t used[EMESH_BLOCK_WORDS];
    uint32_t blocks_used, host_used;
    uint32_t block_hint;        /* no free block is wanted below it: where the block search starts */
    uint32_t evicted_frame, evicted_any, fill_logged;
    uint32_t serial;
    uint64_t list_serial;
    uint32_t learn_frame, learn_count;
    spu_emesh_key banned[EMESH_BANNED_MAX];
    uint32_t banned_count, banned_overflow;
    uint32_t audit_frame, audit_busy, audit_slot, audit_range, audit_offset, audit_serial, audit_pass, audit_lap;
    emesh_seen seen[EMESH_AUDIT_SEEN];
    emesh_suspect suspect[EMESH_SUSPECTS];
    uint32_t missed_logged, diff_logged;
    emesh_counter_block counters[EMESH_COUNTER_BLOCKS];
    uint32_t counter_threads;
    unsigned long long reported[SPU_EMESH_COUNTERS];
    uint32_t reported_frame;
} emesh_state;

typedef struct {
    uint32_t epoch, slot;
    int learning, armed, published_valid, replaced;
    spu_emesh_handover handover;
    uint8_t header[SPU_EMESH_HEADER_BYTES], format[SPU_EMESH_FORMAT_BYTES];
    uint32_t ranges;
    spu_emesh_range range[SPU_EMESH_RANGES];
    uint64_t stamp;
    spu_emesh_published published;
    uint8_t* buffer;
    size_t buffer_bytes;
    uint8_t* list;
    uint64_t* open_hash;        /* the ranges' block hashes as they were at learn_open */
    uint32_t open_blocks, open_capacity;
} emesh_learn;

static spu_emesh_settings s_emesh_settings = { SPU_EMESH_OFF, 0, EMESH_BATCH_DEFAULT, 0, 0 };
static const spu_egpu_record_tracker* s_emesh_tracker;
static emesh_state* s_emesh;
static uint32_t s_emesh_epoch = 1;
static pthread_mutex_t s_emesh_mu = PTHREAD_MUTEX_INITIALIZER;
static spu_emesh_compare_fn s_emesh_compare;
static int (*s_emesh_materializer)(const spu_egpu_item*, const uint8_t*, uint8_t*);
static _Thread_local emesh_learn* t_emesh_learn;
static _Thread_local emesh_counter_block* t_emesh_counters;

#define EMESH_LOAD(p, order) __atomic_load_n((p), order)
#define EMESH_STORE(p, v, order) __atomic_store_n((p), (v), order)

/* ------------------------------------------------------------------ counters */
void spu_emesh_count(unsigned counter, unsigned long long amount)
{
    if (!s_emesh || counter >= SPU_EMESH_COUNTERS) return;
    emesh_counter_block* block = t_emesh_counters;
    if (__builtin_expect(!block, 0)) {
        const uint32_t n = __atomic_fetch_add(&s_emesh->counter_threads, 1u, __ATOMIC_RELAXED);
        block = t_emesh_counters = &s_emesh->counters[n < EMESH_COUNTER_BLOCKS ? n : EMESH_COUNTER_BLOCKS - 1u];
    }
    __atomic_fetch_add(&block->value[counter], amount, __ATOMIC_RELAXED);
}

void spu_emesh_counters_sum(unsigned long long out[SPU_EMESH_COUNTERS])
{
    memset(out, 0, SPU_EMESH_COUNTERS * sizeof *out);
    if (!s_emesh) return;
    for (unsigned b = 0; b < EMESH_COUNTER_BLOCKS; b++)
        for (unsigned c = 0; c < SPU_EMESH_COUNTERS; c++) out[c] += EMESH_LOAD(&s_emesh->counters[b].value[c], __ATOMIC_RELAXED);
}

/* ------------------------------------------------------------------ keys */
static void emesh_key_write(spu_emesh_entry* entry, spu_emesh_key key)
{
    EMESH_STORE(&entry->key.header_ea, key.header_ea, __ATOMIC_RELAXED);
    EMESH_STORE(&entry->key.format_ea, key.format_ea, __ATOMIC_RELAXED);
    EMESH_STORE(&entry->key.variant, key.variant, __ATOMIC_RELAXED);
}

static int emesh_key_is(const spu_emesh_entry* entry, const spu_emesh_key* key)
{
    return EMESH_LOAD(&entry->key.header_ea, __ATOMIC_RELAXED) == key->header_ea &&
           EMESH_LOAD(&entry->key.format_ea, __ATOMIC_RELAXED) == key->format_ea &&
           EMESH_LOAD(&entry->key.variant, __ATOMIC_RELAXED) == key->variant;
}

static spu_emesh_entry* emesh_set_of(const spu_emesh_key* key)
{
    const uint32_t h = spu_emesh_mix(spu_emesh_mix(spu_emesh_mix(0x811C9DC5u, key->header_ea), key->format_ea), key->variant);
    return &s_emesh->table[(h % SPU_EMESH_SETS) * SPU_EMESH_WAYS];
}

static int emesh_banned(const spu_emesh_key* key)
{
    const uint32_t n = EMESH_LOAD(&s_emesh->banned_count, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++) {
        const spu_emesh_key* b = &s_emesh->banned[i];
        if (b->header_ea == key->header_ea && b->format_ea == key->format_ea && b->variant == key->variant) return 1;
    }
    return EMESH_LOAD(&s_emesh->banned_overflow, __ATOMIC_RELAXED) != 0;
}

/* ------------------------------------------------------------------ references */
/* Frames from `then` to `gen`, 0 when `then` is the later one: the renderer advances the frame number while writers walk the table,
 * so an entry can be used in a frame that began after `gen` was read. */
static uint32_t emesh_frames_since(uint32_t then, uint32_t gen)
{
#if EDGE_MESH_STORE_MUTATION == 16
    return gen - then;
#else
    const int32_t frames = (int32_t)(gen - then);
    return frames > 0 ? (uint32_t)frames : 0u;
#endif
}

static int emesh_reusable(const spu_emesh_entry* entry, uint32_t gen, uint32_t frames)
{
#if EDGE_MESH_STORE_MUTATION == 3
    if (frames == SPU_EMESH_REUSE_FRAMES) frames = 2;
#endif
    return !EMESH_LOAD(&entry->readers, __ATOMIC_SEQ_CST) && emesh_frames_since(EMESH_LOAD(&entry->last_used, __ATOMIC_RELAXED), gen) >= frames;
}

static void emesh_unref(spu_emesh_entry* entry) { __atomic_fetch_sub(&entry->readers, 1u, __ATOMIC_RELEASE); }

/* A reference to the entry while it is in one of the wanted states (a bit per state), else 0 */
static int emesh_ref(spu_emesh_entry* entry, unsigned wanted)
{
    if (!(wanted >> EMESH_LOAD(&entry->state, __ATOMIC_ACQUIRE) & 1u)) return 0;
    EDGE_MESH_ACQUIRE_GAP(entry);
    __atomic_fetch_add(&entry->readers, 1u, __ATOMIC_SEQ_CST);
#if EDGE_MESH_STORE_MUTATION != 2
    if (!(wanted >> EMESH_LOAD(&entry->state, __ATOMIC_SEQ_CST) & 1u)) {
        emesh_unref(entry);
        return 0;
    }
#endif
    return 1;
}

int spu_emesh_known(const spu_emesh_key* key)
{
    if (!s_emesh) return 0;
    const spu_emesh_entry* set = emesh_set_of(key);
    for (unsigned way = 0; way < SPU_EMESH_WAYS; way++)
        if (emesh_key_is(&set[way], key) && EMESH_LOAD(&set[way].state, __ATOMIC_RELAXED) == SPU_EMESH_READY) return 1;
    return 0;
}

spu_emesh_entry* spu_emesh_acquire(const spu_emesh_key* key, spu_emesh_verdict* why)
{
    *why = SPU_EMESH_UNKNOWN;
    if (!s_emesh) return NULL;
    spu_emesh_entry* set = emesh_set_of(key);
    int busy = 0, refused = emesh_banned(key);
    for (unsigned way = 0; way < SPU_EMESH_WAYS; way++) {
        spu_emesh_entry* e = &set[way];
        if (!emesh_key_is(e, key)) continue;
        const uint32_t state = EMESH_LOAD(&e->state, __ATOMIC_ACQUIRE);
        if (state == SPU_EMESH_READY) {
            if (!emesh_ref(e, 1u << SPU_EMESH_READY)) continue;
            if (emesh_key_is(e, key)) { *why = SPU_EMESH_OK; return e; }
            emesh_unref(e);
        } else if (state == SPU_EMESH_LEARNING) busy = 1;
        else if (state == SPU_EMESH_REFUSED) refused = 1;
    }
    *why = busy ? SPU_EMESH_BUSY : refused ? SPU_EMESH_NOT_LEARNABLE : SPU_EMESH_UNKNOWN;
    return NULL;
}

void spu_emesh_release(spu_emesh_entry* entry) { emesh_unref(entry); }

/* 1 = this call retired it */
static int emesh_retire_once(spu_emesh_entry* entry)
{
    uint32_t ready = SPU_EMESH_READY;
    return __atomic_compare_exchange_n(&entry->state, &ready, SPU_EMESH_RETIRED, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

void spu_emesh_retire(spu_emesh_entry* entry) { emesh_retire_once(entry); }

static void emesh_retire_moved(spu_emesh_entry* entry)
{
    if (emesh_retire_once(entry)) __atomic_fetch_add(&s_emesh->meta[entry->slot].strikes, 1u, __ATOMIC_RELAXED);
}

/* ------------------------------------------------------------------ the guest's bytes */
static int emesh_query(const spu_emesh_range* range, uint32_t ranges, uint64_t* stamp)
{
    *stamp = 0;
    for (uint32_t r = 0; r < ranges; r++)
        if (!s_emesh_tracker->query(range[r].ea, range[r].bytes, stamp)) return 0;
    return 1;
}

static int emesh_guest_equals(uint32_t ea, const uint8_t* bytes, uint32_t n)
{
    const uint8_t* live = s_emesh_tracker->guest(ea, n);
    return live && !memcmp(live, bytes, n);
}

spu_emesh_verdict spu_emesh_current(spu_emesh_entry* entry)
{
    if (!emesh_guest_equals(entry->key.header_ea, entry->header, SPU_EMESH_HEADER_BYTES) ||
        !emesh_guest_equals(entry->key.format_ea, entry->format, SPU_EMESH_FORMAT_BYTES)) {
        spu_emesh_retire(entry);
        return SPU_EMESH_HEADER;
    }
    uint64_t stamp;
    if (!emesh_query(entry->range, entry->ranges, &stamp) || stamp != entry->stamp) {
        emesh_retire_moved(entry);
        return SPU_EMESH_STAMP_MOVED;
    }
    const uint32_t frame = spu_egpu_gen() + 1u;
    if (EMESH_LOAD(&entry->checked, __ATOMIC_RELAXED) == frame) return SPU_EMESH_OK;
#if EDGE_MESH_STORE_MUTATION != 4
    for (uint32_t i = 0; i < entry->sentinels; i++)
        if (!emesh_guest_equals(entry->sentinel[i].ea, entry->sentinel[i].bytes, sizeof entry->sentinel[i].bytes)) {
            spu_emesh_retire(entry);
            return SPU_EMESH_SENTINEL;
        }
#endif
    EMESH_STORE(&entry->checked, frame, __ATOMIC_RELAXED);
    return SPU_EMESH_OK;
}

static uint64_t emesh_hash(const uint8_t* bytes, uint32_t n)
{
    const uint64_t k = 0x9E3779B97F4A7C15ull;
    uint64_t h = n * k;
    uint32_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, bytes + i, 8);
        h = (h ^ w) * k;
        h ^= h >> 29;
    }
    if (i < n) {
        uint64_t w = 0;
        memcpy(&w, bytes + i, n - i);
        h = (h ^ w) * k;
        h ^= h >> 29;
    }
    return h ^ h >> 32;
}

/* ------------------------------------------------------------------ storage (s_emesh_mu held) */
static void emesh_host_add(uint32_t bytes) { __atomic_add_fetch(&s_emesh->host_used, bytes, __ATOMIC_RELAXED); }

static uint32_t emesh_area_blocks(void) { return s_emesh_settings.store_bytes / SPU_EMESH_STORE_BLOCK; }

static int emesh_block_used(uint32_t b) { return (int)(s_emesh->used[b / 64] >> (b % 64) & 1u); }

static void emesh_blocks_mark(uint32_t first, uint32_t n, int used)
{
    for (uint32_t b = first; b < first + n; b++) {
        if (used) s_emesh->used[b / 64] |= UINT64_C(1) << (b % 64);
        else s_emesh->used[b / 64] &= ~(UINT64_C(1) << (b % 64));
    }
    __atomic_add_fetch(&s_emesh->blocks_used, used ? n : 0u - n, __ATOMIC_RELAXED);
    if (!used && first < s_emesh->block_hint) s_emesh->block_hint = first;
}

static int emesh_blocks_find(uint32_t from, uint32_t n, uint32_t* first)
{
    const uint32_t total = emesh_area_blocks();
    uint32_t run = 0;
    for (uint32_t b = from; b < total; b++) {
        if (!(b % 64) && s_emesh->used[b / 64] == ~UINT64_C(0)) {
            run = 0;
            b += 63;
            continue;
        }
        run = emesh_block_used(b) ? 0 : run + 1u;
        if (run == n) {
            *first = b + 1u - n;
            return 1;
        }
    }
    return 0;
}

static int emesh_blocks_take(uint32_t n, uint32_t* first)
{
    if (!emesh_blocks_find(s_emesh->block_hint, n, first) && !emesh_blocks_find(0, n, first)) return 0;
    emesh_blocks_mark(*first, n, 1);
    s_emesh->block_hint = *first + n;
    return 1;
}

static void emesh_blob_release(emesh_blob* blob)
{
#if EDGE_MESH_STORE_MUTATION == 9
    if (!blob->is_list && blob->refs > 1) emesh_blocks_mark(blob->block, blob->blocks, 0);
#endif
    if (--blob->refs) return;
    emesh_blob** link = &s_emesh->bucket[blob->hash % EMESH_BLOB_BUCKETS];
    while (*link && *link != blob) link = &(*link)->next;
    if (*link) *link = blob->next;
    if (!blob->is_list) emesh_blocks_mark(blob->block, blob->blocks, 0);
    if (blob->data) {
        emesh_host_add(0u - blob->bytes);
        free(blob->data);
    }
    free(blob);
}

static void emesh_free_storage(spu_emesh_entry* entry)
{
    emesh_slot_meta* m = &s_emesh->meta[entry->slot];
    for (uint32_t i = 0; i < m->blobs; i++) emesh_blob_release(m->blob[i]);
    m->blobs = 0;
    emesh_host_add(0u - m->hash_bytes);
    m->hash_bytes = 0;
    free(entry->block_hash);
    entry->block_hash = NULL;
    entry->index_bytes = NULL;
    entry->store_at = entry->store_bytes = 0;
}

/* Takes the entry out of use and makes it LEARNING: no reader can get it after this, and none holds it. 0 = it is still in use. */
static int emesh_seize(spu_emesh_entry* entry, uint32_t gen, uint32_t idle_frames)
{
    uint32_t state = EMESH_LOAD(&entry->state, __ATOMIC_SEQ_CST);
    if (state == SPU_EMESH_LEARNING) return 0;
    if (state == SPU_EMESH_READY || state == SPU_EMESH_RETIRED) {
        if (!emesh_reusable(entry, gen, state == SPU_EMESH_READY ? idle_frames : SPU_EMESH_REUSE_FRAMES)) return 0;
        if (state == SPU_EMESH_READY) {
            emesh_retire_once(entry);
            state = SPU_EMESH_RETIRED;
        }
    }
    if (!__atomic_compare_exchange_n(&entry->state, &state, SPU_EMESH_LEARNING, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return 0;
    if (state == SPU_EMESH_RETIRED && !emesh_reusable(entry, gen, SPU_EMESH_REUSE_FRAMES)) {
        EMESH_STORE(&entry->state, state, __ATOMIC_SEQ_CST);
        return 0;
    }
    return 1;
}

static void emesh_note_eviction(void)
{
    s_emesh->evicted_any = 1;
    s_emesh->evicted_frame = spu_egpu_gen();
    spu_emesh_count(SPU_EMESH_C_EVICTED, 1);
}

/* a retired entry that may be reused, else the longest unused READY one that has been idle long enough; `skipped` slots left out */
static spu_emesh_entry* emesh_victim(uint32_t gen, const uint32_t* skipped, unsigned skips)
{
    spu_emesh_entry* oldest = NULL;
    uint32_t oldest_age = 0;
    for (uint32_t s = 0; s < SPU_EMESH_SLOTS; s++) {
        spu_emesh_entry* e = &s_emesh->table[s];
        if (!s_emesh->meta[s].blobs && !s_emesh->meta[s].hash_bytes) continue;
        unsigned skip = 0;
        while (skip < skips && skipped[skip] != s) skip++;
        if (skip < skips) continue;
        const uint32_t state = EMESH_LOAD(&e->state, __ATOMIC_RELAXED);
        if (state == SPU_EMESH_RETIRED && emesh_reusable(e, gen, SPU_EMESH_REUSE_FRAMES)) return e;
        const uint32_t age = emesh_frames_since(EMESH_LOAD(&e->last_used, __ATOMIC_RELAXED), gen);
        if (state == SPU_EMESH_READY && age >= EMESH_EVICT_IDLE_FRAMES && age > oldest_age &&
            emesh_reusable(e, gen, EMESH_EVICT_IDLE_FRAMES)) {
            oldest = e;
            oldest_age = age;
        }
    }
    return oldest;
}

/* One step of making room. A candidate a reader takes meanwhile is passed over for the next. */
static int emesh_evict_one(void)
{
    const uint32_t gen = spu_egpu_gen();
    uint32_t skipped[EMESH_EVICT_TRIES];
    EDGE_MESH_WALK_GAP();
    for (unsigned skips = 0; skips < EMESH_EVICT_TRIES; skips++) {
        spu_emesh_entry* e = emesh_victim(gen, skipped, skips);
        if (!e) return 0;
        if (emesh_seize(e, gen, EMESH_EVICT_IDLE_FRAMES)) {
            emesh_free_storage(e);
            EMESH_STORE(&e->state, SPU_EMESH_EMPTY, __ATOMIC_SEQ_CST);
            emesh_note_eviction();
            return 1;
        }
        skipped[skips] = e->slot;
    }
    return 0;
}

static int emesh_host_room(uint32_t bytes)
{
    while (s_emesh->host_used + bytes > SPU_EMESH_HOST_BYTES)
        if (!emesh_evict_one()) return 0;
    return 1;
}

static uint8_t* emesh_host_copy(const uint8_t* bytes, uint32_t n)
{
    uint8_t* copy = (uint8_t*)malloc(n);
    if (copy) {
        memcpy(copy, bytes, n);
        emesh_host_add(n);
    }
    return copy;
}

static emesh_blob* emesh_blob_find(const uint8_t* bytes, uint32_t n, uint64_t hash, int is_list)
{
    for (emesh_blob* b = s_emesh->bucket[hash % EMESH_BLOB_BUCKETS]; b; b = b->next) {
        if (b->is_list != (uint32_t)is_list || b->bytes != n || b->hash != hash || !b->data) continue;
#if EDGE_MESH_STORE_MUTATION != 10
        if (memcmp(b->data, bytes, n)) continue;
#else
        (void)bytes;
#endif
        return b;
    }
    return NULL;
}

/* A referenced blob holding the bytes; NULL = no room. */
static emesh_blob* emesh_blob_take(const uint8_t* bytes, uint32_t n, uint64_t real_hash, int is_list)
{
    const uint64_t hash = EDGE_MESH_SHARE_HASH(bytes, n, real_hash);
    emesh_blob* blob = emesh_blob_find(bytes, n, hash, is_list);
    if (blob) {
        blob->refs++;
        return blob;
    }
    if (!(blob = (emesh_blob*)calloc(1, sizeof *blob))) return NULL;
    blob->bytes = n;
    blob->refs = 1;
    blob->is_list = (uint32_t)is_list;
    blob->hash = hash;
    if (is_list) {
        if (!emesh_host_room(n) || !(blob->data = emesh_host_copy(bytes, n))) goto fail;
        blob->serial = SPU_EMESH_LIST_SERIAL | ++s_emesh->list_serial;
    } else {
        blob->blocks = (n + SPU_EMESH_STORE_BLOCK - 1u) / SPU_EMESH_STORE_BLOCK;
        while (!emesh_blocks_take(blob->blocks, &blob->block))
            if (!emesh_evict_one()) goto fail;
        uint32_t at = s_egpu_static_at + blob->block * SPU_EMESH_STORE_BLOCK;
#if EDGE_MESH_STORE_MUTATION == 11
        at -= SPU_EMESH_STORE_BLOCK;
#endif
        memcpy(s_upload.ring + at, bytes, n);
        if (s_emesh->host_used + n <= EMESH_HOST_SHADOW_LIMIT) blob->data = emesh_host_copy(bytes, n);
    }
    blob->next = s_emesh->bucket[hash % EMESH_BLOB_BUCKETS];
    s_emesh->bucket[hash % EMESH_BLOB_BUCKETS] = blob;
    return blob;
fail:
    free(blob);
    return NULL;
}

static uint32_t emesh_blob_at(const emesh_blob* blob)
{
    uint32_t at = s_egpu_static_at + blob->block * SPU_EMESH_STORE_BLOCK;
#if EDGE_MESH_STORE_MUTATION == 11
    at -= SPU_EMESH_STORE_BLOCK;
#endif
    return at;
}

/* ------------------------------------------------------------------ claiming a slot */
static void emesh_refuse(spu_emesh_entry* entry)
{
    emesh_slot_meta* m = &s_emesh->meta[entry->slot];
    m->refused_at = spu_egpu_gen();
    EMESH_STORE(&m->strikes, 0u, __ATOMIC_RELAXED);
    EMESH_STORE(&entry->state, SPU_EMESH_REFUSED, __ATOMIC_SEQ_CST);
}

/* A learn that will not finish: the slot stays with its key and strikes (acquire calls it unknown), or is refused. */
static void emesh_give_up(spu_emesh_entry* entry, int structural, int strike)
{
    emesh_slot_meta* m = &s_emesh->meta[entry->slot];
    entry->serial = 0;
    const uint32_t strikes = EMESH_LOAD(&m->strikes, __ATOMIC_RELAXED) + (strike ? 1u : 0u);
    EMESH_STORE(&m->strikes, strikes, __ATOMIC_RELAXED);
    if (structural || strikes >= SPU_EMESH_LEARN_STRIKES) {
        emesh_refuse(entry);
        return;
    }
    EMESH_STORE(&entry->last_used, spu_egpu_gen() - SPU_EMESH_REUSE_FRAMES, __ATOMIC_RELAXED);
    EMESH_STORE(&entry->state, SPU_EMESH_RETIRED, __ATOMIC_SEQ_CST);
}

static int emesh_refusal_over(const spu_emesh_entry* entry, uint32_t gen)
{
    return emesh_frames_since(s_emesh->meta[entry->slot].refused_at, gen) >= SPU_EMESH_RETRY_FRAMES;
}

/* The slot to learn `key` into, seized; NULL = none. *wants_item: the lifted item is worth keeping (the mesh is learned, or
 * there is an entry to compare with). */
static spu_emesh_entry* emesh_claim(const spu_emesh_key* key, int* replaced, int* wants_item)
{
    spu_emesh_entry* set = emesh_set_of(key);
    const uint32_t gen = spu_egpu_gen();
    uint32_t strikes = 0;
    *wants_item = 0;
    EDGE_MESH_WALK_GAP();
    if (emesh_banned(key)) return NULL;
    for (unsigned way = 0; way < SPU_EMESH_WAYS; way++) {
        spu_emesh_entry* e = &set[way];
        const uint32_t state = EMESH_LOAD(&e->state, __ATOMIC_SEQ_CST);
        if (state == SPU_EMESH_EMPTY || !emesh_key_is(e, key)) continue;
        if (state == SPU_EMESH_READY) *wants_item = s_emesh_settings.mode == SPU_EMESH_CHECK || s_emesh_settings.check_period;
        if (state == SPU_EMESH_READY || state == SPU_EMESH_LEARNING) return NULL;
        if (state == SPU_EMESH_REFUSED && !emesh_refusal_over(e, gen)) return NULL;
        if (state == SPU_EMESH_RETIRED) {
            const uint32_t s = EMESH_LOAD(&s_emesh->meta[e->slot].strikes, __ATOMIC_RELAXED);
            if (s > strikes) strikes = s;
        }
    }
    if ((int32_t)(gen - s_emesh->learn_frame) > 0) {
        s_emesh->learn_frame = gen;
        s_emesh->learn_count = 0;
    }
    const int evicting = s_emesh->evicted_any && emesh_frames_since(s_emesh->evicted_frame, gen) <= 1;
    if (s_emesh->learn_count >= (evicting ? EMESH_LEARN_WHILE_EVICTING : SPU_EMESH_LEARN_PER_FRAME)) {
        spu_emesh_count(SPU_EMESH_C_LEARN_LATER, 1);
        return NULL;
    }
    spu_emesh_entry* victim = NULL;
    uint32_t best_rank = 0, best_age = 0;
    for (unsigned way = 0; way < SPU_EMESH_WAYS; way++) {
        spu_emesh_entry* e = &set[way];
        const uint32_t state = EMESH_LOAD(&e->state, __ATOMIC_SEQ_CST);
        const uint32_t age = emesh_frames_since(EMESH_LOAD(&e->last_used, __ATOMIC_RELAXED), gen);
        const int own = state != SPU_EMESH_EMPTY && emesh_key_is(e, key);
        uint32_t rank = 0;
        if (state == SPU_EMESH_EMPTY) rank = 5;
        else if (state == SPU_EMESH_RETIRED && emesh_reusable(e, gen, SPU_EMESH_REUSE_FRAMES)) rank = own ? 6 : 4;
        else if (state == SPU_EMESH_REFUSED && emesh_refusal_over(e, gen)) rank = own ? 6 : 3;
        else if (state == SPU_EMESH_READY && emesh_reusable(e, gen, SPU_EMESH_REUSE_FRAMES)) rank = 2;
        if (rank > best_rank || (rank == best_rank && rank && age > best_age)) {
            victim = e;
            best_rank = rank;
            best_age = age;
        }
    }
    const uint32_t before = victim ? EMESH_LOAD(&victim->state, __ATOMIC_SEQ_CST) : 0u;
    if (!victim || !emesh_seize(victim, gen, SPU_EMESH_REUSE_FRAMES)) {
        spu_emesh_count(SPU_EMESH_C_LEARN_NO_SLOT, 1);
        return NULL;
    }
    emesh_free_storage(victim);
    if (before == SPU_EMESH_READY) emesh_note_eviction();
    for (unsigned way = 0; way < SPU_EMESH_WAYS; way++)
        if (&set[way] != victim && emesh_key_is(&set[way], key))
            EMESH_STORE(&s_emesh->meta[set[way].slot].strikes, 0u, __ATOMIC_RELAXED);
    EMESH_STORE(&s_emesh->meta[victim->slot].strikes, strikes, __ATOMIC_RELAXED);
    emesh_key_write(victim, *key);
    victim->serial = 0;
    *replaced = before != SPU_EMESH_EMPTY;
    if (strikes >= SPU_EMESH_LEARN_STRIKES) {
        emesh_refuse(victim);
        return NULL;
    }
    s_emesh->learn_count++;
    *wants_item = 1;
    return victim;
}

/* ------------------------------------------------------------------ learning */
static pthread_key_t s_emesh_learn_key;
static pthread_once_t s_emesh_learn_once = PTHREAD_ONCE_INIT;

static void emesh_learn_free(void* pointer)
{
    emesh_learn* t = (emesh_learn*)pointer;
    /* a thread that ends with a learn open would leave the slot LEARNING for good */
    if (s_emesh && t->armed && t->epoch == EMESH_LOAD(&s_emesh_epoch, __ATOMIC_ACQUIRE)) {
        pthread_mutex_lock(&s_emesh_mu);
        emesh_give_up(&s_emesh->table[t->slot], 0, 0);
        pthread_mutex_unlock(&s_emesh_mu);
        spu_emesh_count(SPU_EMESH_C_LEARN_DROPPED, 1);
    }
    t_emesh_learn = NULL;
    free(t->open_hash);
    free(t->buffer);
    free(t->list);
    free(t);
}

static void emesh_learn_key_make(void) { pthread_key_create(&s_emesh_learn_key, emesh_learn_free); }

static emesh_learn* emesh_thread_learn(void)
{
    emesh_learn* t = t_emesh_learn;
    if (!t) {
        t = (emesh_learn*)calloc(1, sizeof *t);
        if (t && !(t->list = (uint8_t*)malloc(EMESH_INDEX_MAX_BYTES + EMESH_VIEW_BYTES_MIN))) {
            free(t);
            t = NULL;
        }
        if (t) {
            pthread_once(&s_emesh_learn_once, emesh_learn_key_make);
            pthread_setspecific(s_emesh_learn_key, t);
        }
        t_emesh_learn = t;
    }
    return t;
}

/* the thread's learn, when it belongs to the table as it is now */
static emesh_learn* emesh_live_learn(void)
{
    emesh_learn* t = t_emesh_learn;
    if (t && t->epoch != EMESH_LOAD(&s_emesh_epoch, __ATOMIC_ACQUIRE)) t->learning = t->armed = t->published_valid = 0;
    return t;
}

static void emesh_learn_end(emesh_learn* t) { t->learning = t->armed = t->published_valid = 0; }

static void emesh_fail(emesh_learn* t, spu_emesh_counter why, int structural, int strike)
{
    pthread_mutex_lock(&s_emesh_mu);
    emesh_give_up(&s_emesh->table[t->slot], structural, strike);
    pthread_mutex_unlock(&s_emesh_mu);
    spu_emesh_count(why, 1);
    emesh_learn_end(t);
}

static int emesh_add_range(emesh_learn* t, uint32_t ea, uint32_t bytes)
{
    if (!ea || !bytes) return 1;
    if (t->ranges == SPU_EMESH_RANGES || (uint64_t)ea + bytes > UINT64_C(1) << 32) return 0;
    t->range[t->ranges++] = (spu_emesh_range){ ea, bytes };
    return 1;
}

static uint32_t emesh_be16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }

/* the mesh's static ranges from its header: header, format descriptor, the streams */
static int emesh_build_ranges(emesh_learn* t, const spu_emesh_key* key)
{
    static const uint8_t k_stream_word[] = { 0x10, 0x14, 0x18, 0x20 }, k_size_at[] = { 0x24, 0x26, 0x28, 0x30 };
    enum { EMESH_TAIL_WORD = 0x3C, EMESH_TAIL_BYTES = 16 };
    const uint8_t* header = s_emesh_tracker->guest(key->header_ea, SPU_EMESH_HEADER_BYTES);
    const uint8_t* format = s_emesh_tracker->guest(key->format_ea, SPU_EMESH_FORMAT_BYTES);
    if (!header || !format) return 0;
    memcpy(t->header, header, SPU_EMESH_HEADER_BYTES);
    memcpy(t->format, format, SPU_EMESH_FORMAT_BYTES);
    t->ranges = 0;
    int ok = emesh_add_range(t, key->header_ea, SPU_EMESH_HEADER_BYTES) && emesh_add_range(t, key->format_ea, SPU_EMESH_FORMAT_BYTES);
    for (unsigned i = 0; i < sizeof k_stream_word; i++)
        ok = ok && emesh_add_range(t, spu_emesh_be32(t->header + k_stream_word[i]), emesh_be16(t->header + k_size_at[i]));
    return ok && emesh_add_range(t, spu_emesh_be32(t->header + EMESH_TAIL_WORD), EMESH_TAIL_BYTES);
}

static int emesh_arm(emesh_learn* t)
{
    t->stamp = 0;
    for (uint32_t r = 0; r < t->ranges; r++)
        if (!s_emesh_tracker->arm(t->range[r].ea, t->range[r].bytes, &t->stamp)) return 0;
    return 1;
}

static uint32_t emesh_range_blocks(const emesh_learn* t)
{
    uint32_t n = 0;
    for (uint32_t r = 0; r < t->ranges; r++) n += (t->range[r].bytes + SPU_EMESH_AUDIT_BLOCK - 1u) / SPU_EMESH_AUDIT_BLOCK;
    return n;
}

static uint32_t emesh_block_bytes(uint32_t left) { return left < SPU_EMESH_AUDIT_BLOCK ? left : SPU_EMESH_AUDIT_BLOCK; }

/* The bytes as they are before the lifted path reads them: a write without a note until learn_close would otherwise give the entry
 * old streams and new hashes, which no later check could tell apart. 0 = not readable. */
static int emesh_open_hashes(emesh_learn* t)
{
    const uint32_t blocks = emesh_range_blocks(t);
    if (blocks > t->open_capacity) {
        uint64_t* grown = (uint64_t*)realloc(t->open_hash, blocks * sizeof *grown);
        if (!grown) return 0;
        t->open_hash = grown;
        t->open_capacity = blocks;
    }
    t->open_blocks = 0;
    for (uint32_t r = 0; r < t->ranges; r++) {
        const uint8_t* live = s_emesh_tracker->guest(t->range[r].ea, t->range[r].bytes);
        if (!live) return 0;
        for (uint32_t at = 0; at < t->range[r].bytes; at += SPU_EMESH_AUDIT_BLOCK)
            t->open_hash[t->open_blocks++] = emesh_hash(live + at, emesh_block_bytes(t->range[r].bytes - at));
    }
    return 1;
}

void spu_emesh_learn_open(const spu_emesh_handover* handover)
{
    if (!spu_emesh_active()) return;
    spu_emesh_learn_drop();
    emesh_learn* t = emesh_thread_learn();
    if (!t) return;
    t->handover = *handover;
    t->epoch = EMESH_LOAD(&s_emesh_epoch, __ATOMIC_ACQUIRE);
    emesh_learn_end(t);
    const spu_emesh_key key = spu_emesh_key_of(handover->record);
    if (spu_emesh_be32(handover->record + SPU_EMESH_REC_OPTIONAL)) return;
    int replaced = 0, wants_item = 0;
    pthread_mutex_lock(&s_emesh_mu);
    spu_emesh_entry* e = emesh_claim(&key, &replaced, &wants_item);
    pthread_mutex_unlock(&s_emesh_mu);
    t->learning = wants_item;
    if (!e) return;
    t->slot = e->slot;
    t->replaced = replaced;
    t->armed = 1;
    if (!emesh_build_ranges(t, &key)) {
        emesh_fail(t, SPU_EMESH_C_LEARN_SHAPE, 1, 0);
        return;
    }
#if EDGE_MESH_STORE_MUTATION != 1
    if (!emesh_arm(t)) {
        emesh_fail(t, SPU_EMESH_C_LEARN_STAMP, 0, 1);
        return;
    }
#endif
    if (!emesh_open_hashes(t)) emesh_fail(t, SPU_EMESH_C_LEARN_STAMP, 0, 1);
}

int spu_emesh_learning(void)
{
    const emesh_learn* t = emesh_live_learn();
    return t && t->learning && !t->published_valid;
}

static size_t emesh_aligned(size_t n) { return (n + 15u) & ~(size_t)15u; }

void spu_emesh_learn_item(const spu_emesh_published* published)
{
    emesh_learn* t = emesh_live_learn();
    if (!t || !t->learning) return;
    size_t bytes = emesh_aligned((size_t)published->matrices * EMESH_MATRIX_BYTES);
    if (published->matrices > EDGE_BONES_MAX_MATRICES) return;
    for (unsigned i = 0; i < EMESH_STREAM_WORDS; i++) {
        const uint32_t w = k_emesh_stream_word[i];
        if (published->stream[w]) bytes += emesh_aligned(published->stream_bytes[w]);
        if (bytes > EMESH_PUBLISHED_MAX_BYTES) return;
    }
    if (bytes > t->buffer_bytes) {
        uint8_t* grown = (uint8_t*)realloc(t->buffer, bytes);
        if (!grown) return;
        t->buffer = grown;
        t->buffer_bytes = bytes;
    }
    t->published = *published;
    size_t at = 0;
    for (uint32_t w = 0; w < SPU_EGPU_HDR_WORDS; w++) t->published.stream[w] = NULL;
    for (unsigned i = 0; i < EMESH_STREAM_WORDS; i++) {
        const uint32_t w = k_emesh_stream_word[i];
        if (!published->stream[w]) {
            t->published.stream_bytes[w] = 0;
            continue;
        }
        memcpy(t->buffer + at, published->stream[w], published->stream_bytes[w]);
        t->published.stream[w] = t->buffer + at;
        at += emesh_aligned(published->stream_bytes[w]);
    }
    if (published->matrices) memcpy(t->buffer + at, published->palette, (size_t)published->matrices * EMESH_MATRIX_BYTES);
    t->published.palette = t->buffer + at;
    t->published_valid = 1;
}

const spu_emesh_published* spu_emesh_learn_published(void)
{
    const emesh_learn* t = emesh_live_learn();
    return t && t->published_valid ? &t->published : NULL;
}

typedef struct {
    uint32_t words, skip, patches, labels, index_delta;
    /* what the rules of RECOGNISABLE SEGMENTS are judged on */
    uint32_t index_words, begins, ends, drawn, unrecognisable;
    uint32_t array_sets[EMESH_ATTRIBUTES], array_delta[EMESH_ATTRIBUTES];
    uint32_t format_sets[EMESH_ATTRIBUTES], format[EMESH_ATTRIBUTES];
    uint32_t hole[SPU_EMESH_HOLE_WORDS];
    spu_emesh_patch patch[SPU_EMESH_PATCHES];
} emesh_hole;

static int emesh_add_patch(emesh_hole* h, uint32_t word, spu_emesh_patch_kind kind, uint32_t delta)
{
    if (h->patches == SPU_EMESH_PATCHES) return 0;
    h->patch[h->patches++] = (spu_emesh_patch){ (uint16_t)word, (uint16_t)kind, delta };
    return 1;
}

/* the words that decide whether a draw of the hole can be recognised by its stamps; the array offsets and the index address are
 * noted with their patches */
static void emesh_note_draw_word(emesh_hole* h, uint32_t method, uint32_t value)
{
    enum { EMESH_DRAW_FIRST_MASK = 0xFFFFFF, EMESH_DRAW_COUNT_SHIFT = 24 };
    const int inside = h->begins == 1 && !h->ends;
    if (method >= EMESH_METHOD_FORMAT_FIRST && method < EMESH_METHOD_FORMAT_END) {
        const uint32_t a = (method - EMESH_METHOD_FORMAT_FIRST) / 4u;
        h->format_sets[a]++;
        h->format[a] = value;
        if (h->begins) h->unrecognisable = 1;
    } else if (method == EMESH_METHOD_BEGIN_END) {
        if (value) h->begins++;
        else if (inside) h->ends++;
        else h->unrecognisable = 1;
    } else if (method == EMESH_METHOD_DRAW_INDEXED) {
        if (!inside || (value & EMESH_DRAW_FIRST_MASK) != h->drawn) h->unrecognisable = 1;
        h->drawn += (value >> EMESH_DRAW_COUNT_SHIFT) + 1u;
    } else if (method == EMESH_METHOD_DRAW_ARRAYS || method == EMESH_METHOD_DRAW_INLINE) h->unrecognisable = 1;
}

static int emesh_format_covers(const emesh_hole* h, uint32_t a, uint32_t stride)
{
    const uint32_t f = h->format[a], type = f & 0xFu, size = f >> 4 & 0xFu, step = f >> 8 & 0xFFu, divider = f >> 16;
    return h->format_sets[a] == 1 && type && size && step == stride && !divider;
}

/* every rule of RECOGNISABLE SEGMENTS but the one on the list's indices */
static int emesh_hole_recognisable(const emesh_hole* h, uint32_t vertex_delta, uint32_t stride, uint32_t index_count)
{
    if (h->unrecognisable || h->begins != 1 || h->ends != 1 || h->drawn != index_count) return 0;
#if EDGE_MESH_STORE_MUTATION != 14
    if (h->index_words != 1 || h->index_delta) return 0;
#endif
#if EDGE_MESH_STORE_MUTATION != 13
    if (h->array_sets[0] != 1 || h->array_delta[0] != vertex_delta || !emesh_format_covers(h, 0, stride)) return 0;
#endif
    for (uint32_t a = 1; a < EMESH_ATTRIBUTES; a++) {
        if (!h->array_sets[a]) continue;
        if (h->array_sets[a] != 1 || h->array_delta[a] - vertex_delta >= stride || !emesh_format_covers(h, a, stride)) return 0;
    }
    return 1;
}

static int emesh_indices_below(const uint8_t* list, uint32_t count, uint32_t vertices)
{
#if EDGE_MESH_STORE_MUTATION != 15
    for (uint32_t i = 0; i < count; i++)
        if (((uint32_t)list[2 * i] << 8 | list[2 * i + 1]) >= vertices) return 0;
#else
    (void)list, (void)count, (void)vertices;
#endif
    return 1;
}

/* The commands of the hole the lifted path wrote, and which of their words depend on where the segment landed. 0 = not coverable. */
static int emesh_hole_parse(const uint8_t* guest, const spu_emesh_handover* handover, uint32_t cursor_after, emesh_hole* h)
{
    enum { EMESH_NONINCREMENT = 0x40000000u, EMESH_FLOW_BITS = 0xA0030003u, EMESH_LOCATION_BIT = 0x80000000u };
    const uint32_t before = handover->cursor_before, ring_bytes = cursor_after - before;
    const uint32_t io = handover->ring_io_start + (before - handover->ring_start);
    memset(h, 0, sizeof *h);
    memcpy(h->hole, guest, EMESH_HOLE_BYTES);
    for (uint32_t i = 0; i < SPU_EMESH_HOLE_WORDS;) {
        const uint32_t x = spu_emesh_be32(guest + 4 * i);
        if (!x) { i++; continue; }
        if (x & EMESH_FLOW_BITS) return 0;
        const uint32_t count = x >> 18 & 0x7FFu, method = x & 0x1FFCu;
        if (method == EMESH_METHOD_NOP) {
            h->words = i + 1u;
            h->skip = count;
            return h->labels == 1;
        }
        if (count > SPU_EMESH_HOLE_WORDS - 1u - i) return 0;
        for (uint32_t k = 0; k < count; k++) {
            const uint32_t word = i + 1u + k;
            const uint32_t m = method + ((x & EMESH_NONINCREMENT) ? 0u : 4u * k);
            const uint32_t v = spu_emesh_be32(guest + 4 * word);
            if ((m >= EMESH_METHOD_ARRAY_FIRST && m < EMESH_METHOD_ARRAY_END) || m == EMESH_METHOD_INDEX_ARRAY) {
                const uint32_t delta = v - io;
                if ((delta & ~EMESH_LOCATION_BIT) >= ring_bytes || !emesh_add_patch(h, word, SPU_EMESH_PATCH_OFFSET, delta)) return 0;
                if (h->begins) h->unrecognisable = 1;
                if (m == EMESH_METHOD_INDEX_ARRAY) {
                    h->index_delta = delta & ~EMESH_LOCATION_BIT;
                    h->index_words++;
                } else {
                    const uint32_t a = (m - EMESH_METHOD_ARRAY_FIRST) / 4u;
                    h->array_delta[a] = delta & ~EMESH_LOCATION_BIT;
                    h->array_sets[a]++;
                }
            } else if (m == EMESH_METHOD_LABEL_VALUE) {
                if (v != cursor_after || !emesh_add_patch(h, word, SPU_EMESH_PATCH_CURSOR, ring_bytes)) return 0;
            } else if (m == EMESH_METHOD_LABEL_OFFSET) {
                h->labels++;
                if (!emesh_add_patch(h, word, SPU_EMESH_PATCH_LABEL, 0)) return 0;
            } else emesh_note_draw_word(h, m, v);
        }
        i += 1u + count;
    }
    return 0;
}

static void emesh_add_sentinel(spu_emesh_entry* e, uint32_t ea, const uint8_t* bytes)
{
    e->sentinel[e->sentinels].ea = ea;
    memcpy(e->sentinel[e->sentinels].bytes, bytes, sizeof e->sentinel[0].bytes);
    e->sentinels++;
}

/* Sentinels and block hashes from the raw guest bytes. 0 = a range cannot be read, or the header or format is not what it was. */
static int emesh_hash_ranges(const emesh_learn* t, spu_emesh_entry* e, uint64_t* hashes)
{
    enum { EMESH_WINDOW = SPU_EGPU_RECORD_SENTINEL_BYTES, EMESH_FIRST_STREAM_RANGE = 2 };
    e->sentinels = e->blocks = 0;
    for (uint32_t r = 0; r < t->ranges; r++) {
        const uint32_t ea = t->range[r].ea, bytes = t->range[r].bytes;
        const uint8_t* live = s_emesh_tracker->guest(ea, bytes);
        if (!live) return 0;
        if (r == 0 && memcmp(live, t->header, SPU_EMESH_HEADER_BYTES)) return 0;
        if (r == 1 && memcmp(live, t->format, SPU_EMESH_FORMAT_BYTES)) return 0;
        for (uint32_t at = 0; at < bytes; at += SPU_EMESH_AUDIT_BLOCK)
            hashes[e->blocks++] = emesh_hash(live + at, emesh_block_bytes(bytes - at));
        if (r >= EMESH_FIRST_STREAM_RANGE && bytes >= EMESH_WINDOW) {
            const uint32_t at[] = { 0, bytes / 2 - EMESH_WINDOW / 2, bytes - EMESH_WINDOW };
            for (unsigned i = 0; i < 3; i++) emesh_add_sentinel(e, ea + at[i], live + at[i]);
        }
    }
    return 1;
}

/* the streams into the static area and the list into host memory, then the description; 0 = no room */
static int emesh_fill(emesh_learn* t, spu_emesh_entry* e, const emesh_hole* hole, uint32_t index_bytes, uint64_t index_hash,
                      uint64_t* hashes, uint32_t hash_bytes)
{
    emesh_slot_meta* m = &s_emesh->meta[e->slot];
    const spu_emesh_published* pub = &t->published;
    if (!emesh_host_room(hash_bytes)) return 0;
    emesh_host_add(hash_bytes);
    m->hash_bytes = hash_bytes;
    e->block_hash = hashes;
    emesh_blob* list = emesh_blob_take(t->list, index_bytes, index_hash, 1);
    if (!list) return 0;
    m->blob[m->blobs++] = list;
    memcpy(e->item, pub->header, sizeof e->item);
    e->store_at = e->store_bytes = 0;
    for (unsigned i = 0; i < EMESH_STREAM_WORDS; i++) {
        const uint32_t w = k_emesh_stream_word[i];
        e->item[w] = 0;
        if (!pub->stream[w] || !pub->stream_bytes[w]) continue;
        emesh_blob* b = emesh_blob_take(pub->stream[w], pub->stream_bytes[w], emesh_hash(pub->stream[w], pub->stream_bytes[w]), 0);
        if (!b) return 0;
        m->blob[m->blobs++] = b;
        if (b->refs == 1) {
            if (!e->store_bytes) e->store_at = emesh_blob_at(b);
            e->store_bytes += b->blocks * SPU_EMESH_STORE_BLOCK;
        }
        const uint32_t at = emesh_blob_at(b);
        e->item[w] = w == 7 ? at : at / 4u;
    }
    e->item[6] = 0;
    e->item[EDGE_BONES_HEADER_WORD] = EDGE_BONES_DESCRIPTOR_MAGIC;
    e->item[28] = SPU_EMESH_ITEM_BYTES;
    e->item[29] = 0;
    e->index_bytes = list->data;
    e->index_count = index_bytes / 2u;
    e->index_hash = index_hash;
    e->index_serial = list->serial;
    memcpy(e->hole, hole->hole, sizeof e->hole);
    e->hole_words = hole->words;
    e->hole_skip = hole->skip;
    e->patches = hole->patches;
    memcpy(e->patch, hole->patch, sizeof e->patch);
    return 1;
}

int spu_emesh_learn_close(uint32_t cursor_after)
{
    emesh_learn* t = emesh_live_learn();
    if (!t) return 0;
    if (!t->armed) {
        emesh_learn_end(t);
        return 0;
    }
    spu_emesh_entry* e = &s_emesh->table[t->slot];
    const spu_emesh_handover* h = &t->handover;
    const uint32_t before = h->cursor_before;
    if (!t->published_valid) {
        emesh_fail(t, SPU_EMESH_C_LEARN_NOT_PUBLISHED, 0, 1);
        return 0;
    }
    const spu_egpu_item* gi = &t->published.item;
    if (gi->fmt != 1 && gi->fmt != 2) {
        emesh_fail(t, SPU_EMESH_C_LEARN_FORMAT, 1, 0);
        return 0;
    }
#if EDGE_MESH_STORE_MUTATION != 20
    /* kinds no run has compared with the lifted path */
    const uint32_t* header = t->published.header;
    const int unskinned = header[17] || header[18] || header[19], one_bone = !(header[1] & 1u);
    if (unskinned || one_bone) {
        spu_emesh_count(unskinned ? SPU_EMESH_C_LEARN_UNSKINNED : SPU_EMESH_C_LEARN_ONE_BONE, 1);
        emesh_fail(t, SPU_EMESH_C_LEARN_FORMAT, 1, 0);
        return 0;
    }
#endif
    if (cursor_after <= before) {
        emesh_fail(t, SPU_EMESH_C_LEARN_SHAPE, 0, 1);
        return 0;
    }
    const uint32_t ring_bytes = cursor_after - before, vertex_delta = gi->ea0 - before;
    const uint8_t* guest_hole = s_emesh_tracker->guest(spu_emesh_be32(h->record + SPU_EMESH_REC_HOLE), EMESH_HOLE_BYTES);
    const uint32_t count = emesh_be16(t->header + EMESH_HEADER_INDEX_COUNT), index_bytes = 2u * count;
    const uint32_t pose_offset[] = { emesh_be16(t->header + EMESH_HEADER_POSE_OFFSETS), emesh_be16(t->header + EMESH_HEADER_POSE_OFFSETS + 2) };
    const uint32_t pose_bytes[] = { emesh_be16(t->header + EMESH_HEADER_POSE_BYTES), emesh_be16(t->header + EMESH_HEADER_POSE_BYTES + 2) };
    emesh_hole hole;
    if (ring_bytes >= SPU_EMESH_SEGMENT_RING_BYTES || vertex_delta >= ring_bytes || (vertex_delta & 15u) || !guest_hole ||
        !emesh_hole_parse(guest_hole, h, cursor_after, &hole) || !count ||
        index_bytes > EMESH_INDEX_MAX_BYTES || !pose_bytes[0] || pose_bytes[0] % EMESH_MATRIX_BYTES ||
        pose_bytes[1] % EMESH_MATRIX_BYTES || pose_bytes[0] + pose_bytes[1] > EMESH_POSE_MAX_BYTES) {
        emesh_fail(t, SPU_EMESH_C_LEARN_SHAPE, 1, 0);
        return 0;
    }
    if (!emesh_hole_recognisable(&hole, vertex_delta, gi->fmt == 1 ? 20u : 12u, count)) {
        emesh_fail(t, SPU_EMESH_C_LEARN_UNMARKED, 1, 0);
        return 0;
    }
    if (hole.index_delta & 15u) {
        emesh_fail(t, SPU_EMESH_C_LEARN_SHAPE, 1, 0);
        return 0;
    }
    const uint32_t index_ea = before + hole.index_delta;
    const uint32_t index_guest_bytes = index_bytes < EMESH_VIEW_BYTES_MIN ? EMESH_VIEW_BYTES_MIN : index_bytes;
    const uint8_t* index_guest = s_emesh_tracker->guest(index_ea, index_guest_bytes);
    if (!index_guest) {
        emesh_fail(t, SPU_EMESH_C_LEARN_SHAPE, 0, 1);
        return 0;
    }
    memset(t->list, 0, EMESH_VIEW_BYTES_MIN);
    uint64_t index_hash;
    if (spu_eidx_is_stamp(index_guest)) {
        spu_eidx_view view;
        int ok = spu_eidx_stamp_view(index_guest, index_ea, &view);
        if (ok && view.size < index_bytes) {
            spu_eidx_release(&view);
            ok = 0;
        }
        if (!ok) {
            emesh_fail(t, SPU_EMESH_C_LEARN_DROPPED, 0, 0);
            return 0;
        }
        index_hash = idx_copy_and_hash(t->list, view.bytes, index_bytes, index_bytes);
        spu_eidx_release(&view);
    } else index_hash = idx_copy_and_hash(t->list, index_guest, index_bytes, index_bytes);
    if (!emesh_indices_below(t->list, count, gi->numv)) {
        emesh_fail(t, SPU_EMESH_C_LEARN_UNMARKED, 1, 0);
        return 0;
    }
#if EDGE_MESH_STORE_MUTATION == 1
    if (!emesh_arm(t)) {
        emesh_fail(t, SPU_EMESH_C_LEARN_STAMP, 0, 1);
        return 0;
    }
#endif
    const uint32_t hash_bytes = emesh_range_blocks(t) * (uint32_t)sizeof(uint64_t);
    uint64_t* hashes = (uint64_t*)malloc(hash_bytes);
    uint64_t stamp = 0;
    if (!hashes) {
        emesh_fail(t, SPU_EMESH_C_LEARN_NO_SPACE, 0, 1);
        return 0;
    }
    if (!emesh_hash_ranges(t, e, hashes) || !emesh_query(t->range, t->ranges, &stamp)
#if EDGE_MESH_STORE_MUTATION != 17
        || e->blocks != t->open_blocks || memcmp(hashes, t->open_hash, hash_bytes)
#endif
#if EDGE_MESH_STORE_MUTATION != 12
        || stamp != t->stamp
#endif
    ) {
        free(hashes);
        emesh_fail(t, SPU_EMESH_C_LEARN_STAMP, 0, 1);
        return 0;
    }
    pthread_mutex_lock(&s_emesh_mu);
    if (!emesh_fill(t, e, &hole, index_bytes, index_hash, hashes, hash_bytes)) {
        if (!e->block_hash) free(hashes);
        emesh_free_storage(e);
        pthread_mutex_unlock(&s_emesh_mu);
        emesh_fail(t, SPU_EMESH_C_LEARN_NO_SPACE, 0, 1);
        return 0;
    }
    e->fmt = gi->fmt;
    e->numv = gi->numv;
    e->need = gi->need;
    e->ring_bytes = ring_bytes;
    e->vertex_delta = vertex_delta;
    e->index_delta = hole.index_delta;
    for (unsigned i = 0; i < SPU_EMESH_POSE_PIECES; i++) {
        e->pose_offset[i] = pose_offset[i];
        e->pose_bytes[i] = pose_bytes[i];
    }
    memcpy(e->header, t->header, sizeof e->header);
    memcpy(e->format, t->format, sizeof e->format);
    e->ranges = t->ranges;
    memcpy(e->range, t->range, t->ranges * sizeof e->range[0]);
    e->stamp = t->stamp;
    if (!++s_emesh->serial) ++s_emesh->serial;
    e->serial = s_emesh->serial;
    EMESH_STORE(&e->checked, 0u, __ATOMIC_RELAXED);
    EMESH_STORE(&e->last_used, spu_egpu_gen(), __ATOMIC_RELAXED);
    EMESH_STORE(&e->state, SPU_EMESH_READY, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&s_emesh_mu);
    spu_emesh_count(SPU_EMESH_C_LEARNED, 1);
    if (t->replaced) spu_emesh_count(SPU_EMESH_C_REPLACED, 1);
    emesh_learn_end(t);
    return 1;
}

void spu_emesh_learn_drop(void)
{
    emesh_learn* t = emesh_live_learn();
    if (!t) return;
    if (t->armed) emesh_fail(t, SPU_EMESH_C_LEARN_DROPPED, 0, 0);
    else emesh_learn_end(t);
}

/* ------------------------------------------------------------------ comparing and banning */
static void emesh_ban(const spu_emesh_key* key)
{
    pthread_mutex_lock(&s_emesh_mu);
    if (!emesh_banned(key)) {
        const uint32_t n = s_emesh->banned_count;
        if (n < EMESH_BANNED_MAX) {
            s_emesh->banned[n] = *key;
            EMESH_STORE(&s_emesh->banned_count, n + 1u, __ATOMIC_RELEASE);
        } else EMESH_STORE(&s_emesh->banned_overflow, 1u, __ATOMIC_RELAXED);
    }
    spu_emesh_entry* set = emesh_set_of(key);
    for (unsigned way = 0; way < SPU_EMESH_WAYS; way++)
        if (emesh_key_is(&set[way], key)) emesh_retire_once(&set[way]);
    pthread_mutex_unlock(&s_emesh_mu);
}

void spu_emesh_set_compare(spu_emesh_compare_fn compare) { s_emesh_compare = compare; }

uint32_t spu_emesh_compare(const spu_emesh_dry* native, uint32_t cursor_lifted)
{
    const spu_emesh_published* lifted = spu_emesh_learn_published();
    const uint32_t diff = lifted && s_emesh_compare ? s_emesh_compare(native, lifted, cursor_lifted) : (uint32_t)SPU_EMESH_DIFF_NOT_PUBLISHED;
    if (diff & SPU_EMESH_DIFF_NOT_PUBLISHED) {
        spu_emesh_count(SPU_EMESH_C_NOT_PUBLISHED, 1);
        return diff;
    }
    spu_emesh_count(SPU_EMESH_C_COMPARED, 1);
    if (!diff) return 0;
    for (unsigned bit = 0; bit < SPU_EMESH_DIFF_KINDS; bit++)
        if (diff >> bit & 1u) spu_emesh_count(SPU_EMESH_C_DIFF + bit, 1);
    const spu_emesh_key key = native->entry->key;
    if (__atomic_fetch_add(&s_emesh->diff_logged, 1u, __ATOMIC_RELAXED) < EMESH_LOG_LIMIT)
        fprintf(stderr, "[edge-native-check] differs: bits 0x%02X header 0x%08X format 0x%08X variant 0x%08X\n", diff, key.header_ea,
                key.format_ea, key.variant);
    emesh_ban(&key);
    return diff;
}

/* ------------------------------------------------------------------ the rolling check */
static void emesh_judge_suspects(uint32_t frame)
{
    for (unsigned i = 0; i < EMESH_SUSPECTS; i++) {
        emesh_suspect* s = &s_emesh->suspect[i];
        if (!s->valid || (int32_t)(frame - s->frame) <= 0) continue;
        s->valid = 0;
        uint64_t stamp;
        int late = !emesh_query(s->range, s->ranges, &stamp) || stamp != s->stamp;
#if EDGE_MESH_STORE_MUTATION == 6
        late = 1;
#endif
        if (late) {
            spu_emesh_count(SPU_EMESH_C_AUDIT_LATE, 1);
            continue;
        }
        spu_emesh_count(SPU_EMESH_C_AUDIT_MISSED, 1);
        if (s_emesh->missed_logged < EMESH_LOG_LIMIT) {
            s_emesh->missed_logged++;
            fprintf(stderr, "[edge-native] missed change: address 0x%08X block %u of header 0x%08X variant 0x%08X\n",
                    s->differing.ea, s->block, s->key.header_ea, s->key.variant);
        }
        s_emesh_tracker->distrust(s->differing.ea, s->differing.bytes);
        emesh_ban(&s->key);
    }
}

static void emesh_suspect_add(const spu_emesh_entry* e, uint32_t frame, spu_emesh_range differing, uint32_t block)
{
    for (unsigned i = 0; i < EMESH_SUSPECTS; i++) {
        emesh_suspect* s = &s_emesh->suspect[i];
        if (s->valid) continue;
        *s = (emesh_suspect){ .valid = 1, .frame = frame, .block = block, .key = e->key, .ranges = e->ranges,
                              .differing = differing, .stamp = e->stamp };
        memcpy(s->range, e->range, sizeof s->range);
        return;
    }
}

/* Hashes the referenced entry from where the last step stopped. 1 = the entry is finished with. */
static int emesh_audit_entry(spu_emesh_entry* e, uint32_t frame, uint32_t budget, uint32_t* hashed)
{
    if (e->serial != s_emesh->audit_serial) {
        s_emesh->audit_serial = e->serial;
        s_emesh->audit_range = s_emesh->audit_offset = 0;
    }
    uint32_t block = 0;
    for (uint32_t r = 0; r < s_emesh->audit_range; r++) block += (e->range[r].bytes + SPU_EMESH_AUDIT_BLOCK - 1u) / SPU_EMESH_AUDIT_BLOCK;
    block += s_emesh->audit_offset / SPU_EMESH_AUDIT_BLOCK;
    while (s_emesh->audit_range < e->ranges) {
        const spu_emesh_range range = e->range[s_emesh->audit_range];
        const uint32_t at = s_emesh->audit_offset, left = range.bytes - at;
        const uint32_t n = emesh_block_bytes(left);
        const uint32_t blocks = (range.bytes + SPU_EMESH_AUDIT_BLOCK - 1u) / SPU_EMESH_AUDIT_BLOCK;
        emesh_seen* seen = &s_emesh->seen[spu_emesh_mix(range.ea, range.bytes) % EMESH_AUDIT_SEEN];
        /* a range another entry had verified against the same hashes in this lap is not hashed again */
        if (!at && seen->ea == range.ea && seen->bytes == range.bytes && seen->lap == s_emesh->audit_lap &&
            seen->digest == emesh_hash((const uint8_t*)(e->block_hash + block), blocks * (uint32_t)sizeof *e->block_hash)) {
            block += blocks;
            s_emesh->audit_range++;
            continue;
        }
        if (*hashed && *hashed + n > budget) return 0;
        const uint8_t* live = s_emesh_tracker->guest(range.ea + at, n);
        const uint64_t hash = live ? emesh_hash(live, n) : 0;
        *hashed += n;
        spu_emesh_count(SPU_EMESH_C_AUDIT_BYTES, n);
#if EDGE_MESH_STORE_MUTATION == 5
        const int differs = !live && hash;
#else
        const int differs = !live || hash != e->block_hash[block];
#endif
        if (differs) {
            emesh_suspect_add(e, frame, (spu_emesh_range){ range.ea + at, n }, block);
            emesh_retire_once(e);
            return 1;
        }
        block++;
        s_emesh->audit_offset += n;
        if (s_emesh->audit_offset >= range.bytes) {
            const uint64_t digest = emesh_hash((const uint8_t*)(e->block_hash + block - blocks), blocks * (uint32_t)sizeof *e->block_hash);
            *seen = (emesh_seen){ range.ea, range.bytes, s_emesh->audit_lap, digest };
            s_emesh->audit_range++;
            s_emesh->audit_offset = 0;
        }
    }
    return 1;
}

void spu_emesh_audit_step(void)
{
    if (!s_emesh || !s_emesh_settings.mode || !s_emesh_settings.audit_bytes) return;
    const uint32_t frame = spu_egpu_gen() + 1u;
    uint32_t seen = EMESH_LOAD(&s_emesh->audit_frame, __ATOMIC_RELAXED);
    if ((seen && (int32_t)(frame - seen) <= 0) || !__atomic_compare_exchange_n(&s_emesh->audit_frame, &seen, frame, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        return;
    if (__atomic_exchange_n(&s_emesh->audit_busy, 1u, __ATOMIC_ACQUIRE)) return;
    emesh_judge_suspects(frame);
    const uint32_t budget = s_emesh_settings.audit_bytes;
    uint32_t hashed = 0;
    /* a lap is two passes: the entries the last frames drew, then all of them */
    for (uint32_t visited = 0; visited < 2u * SPU_EMESH_SLOTS && hashed < budget; visited++) {
        spu_emesh_entry* e = &s_emesh->table[s_emesh->audit_slot];
        const int due = s_emesh->audit_pass || s_emesh->audit_serial ||
                        emesh_frames_since(EMESH_LOAD(&e->last_used, __ATOMIC_RELAXED), spu_egpu_gen()) <= EMESH_AUDIT_HOT_FRAMES;
        if (due && emesh_ref(e, 1u << SPU_EMESH_READY)) {
            const int finished = emesh_audit_entry(e, frame, budget, &hashed);
            emesh_unref(e);
            if (!finished) break;
        }
        s_emesh->audit_range = s_emesh->audit_offset = s_emesh->audit_serial = 0;
        if (++s_emesh->audit_slot == SPU_EMESH_SLOTS) {
            s_emesh->audit_slot = 0;
            s_emesh->audit_pass ^= 1u;
            if (!s_emesh->audit_pass) {
                s_emesh->audit_lap++;
                spu_emesh_count(SPU_EMESH_C_AUDIT_LAPS, 1);
            }
        }
    }
    EMESH_STORE(&s_emesh->audit_busy, 0u, __ATOMIC_RELEASE);
}

/* ------------------------------------------------------------------ the renderer */
/* a reference to the entry a stamp names, READY or RETIRED */
static spu_emesh_entry* emesh_stamped(uint32_t slot)
{
    if (!s_emesh || slot >= SPU_EMESH_SLOTS) return NULL;
    spu_emesh_entry* e = &s_emesh->table[slot];
    return emesh_ref(e, 1u << SPU_EMESH_READY | 1u << SPU_EMESH_RETIRED) ? e : NULL;
}

int spu_emesh_vertex_view(const uint8_t* head, uint32_t ea0, spu_egpu_item* out)
{
    uint32_t w[4];
    memcpy(w, head, sizeof w);
    if (w[0] != SPU_EMESH_VERTEX_MAGIC) return 0;
    const uint32_t item_word = w[1], slot = w[2] >> 16, now = spu_egpu_gen();
    spu_emesh_entry* e = emesh_stamped(slot);
    if (!e) return 0;
    const uint32_t gen = spu_emesh_stamp_gen(w[2], now);
    int ok = e->serial != 0 && now - gen < s_nreg;
#if EDGE_MESH_STORE_MUTATION != 7 && EDGE_MESH_STORE_MUTATION != 8
    ok = ok && w[3] == spu_emesh_check(SPU_EMESH_VERTEX_MAGIC, ea0, item_word, gen, e->serial ^ slot << 16);
#else
    (void)ea0;
#endif
    if (ok) {
        spu_emesh_mark_used(e, now);
        *out = (spu_egpu_item){ .ea0 = ea0, .need = e->need, .fmt = e->fmt, .numv = e->numv, .hdr = item_word, .gen = gen,
                                .seq = SPU_EMESH_ITEM_SEQ | (uint64_t)slot << 41 | (uint64_t)(gen & 0xFFFFu) << 25 | item_word };
    }
    emesh_unref(e);
    return ok;
}

int spu_emesh_index_view(const uint8_t* head, uint32_t ea, spu_eidx_view* out, spu_emesh_entry** hold)
{
    uint32_t w[4];
    memcpy(w, head, sizeof w);
    *hold = NULL;
    if (w[0] != SPU_EMESH_INDEX_MAGIC) return 0;
    spu_emesh_entry* e = emesh_stamped(w[1] >> 16);
    if (!e) return 0;
    const uint32_t count = w[1] & 0xFFFFu;
    int ok = e->serial != 0 && count == (e->index_count & 0xFFFFu) && w[3] == spu_emesh_check(SPU_EMESH_INDEX_MAGIC, ea, w[1], 0, w[2]);
#if EDGE_MESH_STORE_MUTATION != 7
    ok = ok && w[2] == e->serial;
#endif
    if (!ok) {
        emesh_unref(e);
        return 0;
    }
    spu_emesh_mark_used(e, spu_egpu_gen());
    *out = (spu_eidx_view){ .id = 0, .ea = ea, .size = 2u * e->index_count, .count = e->index_count, .hash = e->index_hash,
                            .stamped = 1, .bytes = e->index_bytes, .serial = e->index_serial };
    *hold = e;
    return 1;
}

void spu_emesh_index_release(spu_emesh_entry* hold)
{
    if (hold) emesh_unref(hold);
}

void spu_emesh_set_vertex_materializer(int (*fn)(const spu_egpu_item* item, const uint8_t* ring, uint8_t* host_ea0))
{
    s_emesh_materializer = fn;
}

int spu_emesh_materialize_vertices(const spu_egpu_item* item, uint8_t* host_ea0)
{
    if (!s_emesh_materializer || !s_upload.ring) return 0;
#if EDGE_MESH_STORE_MUTATION == 19
    s_emesh_materializer(item, s_upload.ring, host_ea0);
    return 1;
#else
    return s_emesh_materializer(item, s_upload.ring, host_ea0);
#endif
}

int spu_emesh_materialize_index(const uint8_t* head, uint32_t ea, uint8_t* host_ea)
{
    spu_eidx_view view;
    spu_emesh_entry* hold;
    if (!spu_emesh_index_view(head, ea, &view, &hold)) return 0;
    uint8_t first[EMESH_VIEW_BYTES_MIN] = { 0 };
    memcpy(first, view.bytes, view.size < sizeof first ? view.size : sizeof first);
    if (view.size > sizeof first) memcpy(host_ea + sizeof first, view.bytes + sizeof first, view.size - sizeof first);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    memcpy(host_ea, first, sizeof first);
    spu_emesh_index_release(hold);
    return 1;
}

/* ------------------------------------------------------------------ start-up */
const spu_emesh_settings* spu_emesh_get_settings(void) { return &s_emesh_settings; }

static uint32_t emesh_clamp(long v, long lo, long hi) { return (uint32_t)(v < lo ? lo : v > hi ? hi : v); }

static const char* emesh_refusal(const spu_emesh_settings* settings, const spu_egpu_record_tracker* tracker)
{
    const char* gpuskin = getenv("PS3RECOMP_EDGE_GPUSKIN");
    if (!gpuskin || gpuskin[0] != '1') return "PS3RECOMP_EDGE_GPUSKIN=1 is needed";
    const char* test = getenv("PS3RECOMP_EDGE_GPUSKIN_TEST");
    if (test && test[0] >= '1' && test[0] <= '3') return "PS3RECOMP_EDGE_GPUSKIN_TEST must be unset";
    if (spu_eidx_mode() != SPU_EIDX_ON) return "PS3_EDGE_IDX_GPU=1 is needed";
    if (spu_egpu_record_mode() == SPU_EGPU_RECORD_OFF) return "PS3_EDGE_RECORD must not be 0 (it switches the write stamps on)";
    if (__atomic_load_n(&s_bones_mode, __ATOMIC_ACQUIRE) != EDGE_BONES_ON) return "PS3_EDGE_BONES_GPU=1 is needed";
    const char* link = getenv("HZ_POSE_LINK");
    if (link && link[0] == '1') return "HZ_POSE_LINK=1 is not supported";
    if ((settings->mode == SPU_EMESH_CHECK || settings->check_period) && !s_emesh_compare) return "no comparator is registered";
    if (!tracker || !tracker->arm || !tracker->query || !tracker->guest || !tracker->distrust) return "there is no write tracker";
    return NULL;
}

static int emesh_allocate(void)
{
    if (s_emesh) return 1;
    emesh_state* state = (emesh_state*)calloc(1, sizeof *state);
    uint8_t* raw = state ? (uint8_t*)calloc(1, (size_t)SPU_EMESH_SLOTS * sizeof(spu_emesh_entry) + 63u) : NULL;
    if (!raw) {
        free(state);
        return 0;
    }
    state->audit_lap = 1;
    state->table = (spu_emesh_entry*)(void*)(((uintptr_t)raw + 63u) & ~(uintptr_t)63u);
    for (uint32_t s = 0; s < SPU_EMESH_SLOTS; s++) state->table[s].slot = s;
    s_emesh = state;
    return 1;
}

void spu_emesh_reset(void)
{
    if (!s_emesh) return;
    pthread_mutex_lock(&s_emesh_mu);
    __atomic_add_fetch(&s_emesh_epoch, 1u, __ATOMIC_RELEASE);
    for (uint32_t s = 0; s < SPU_EMESH_SLOTS; s++) {
        spu_emesh_entry* e = &s_emesh->table[s];
        emesh_free_storage(e);
        memset(&s_emesh->meta[s], 0, sizeof s_emesh->meta[s]);
        e->serial = 0;
        EMESH_STORE(&e->readers, 0u, __ATOMIC_RELAXED);
        EMESH_STORE(&e->last_used, 0u, __ATOMIC_RELAXED);
        EMESH_STORE(&e->checked, 0u, __ATOMIC_RELAXED);
        emesh_key_write(e, (spu_emesh_key){ 0, 0, 0 });
        EMESH_STORE(&e->state, SPU_EMESH_EMPTY, __ATOMIC_SEQ_CST);
    }
    s_emesh->learn_count = s_emesh->learn_frame = 0;
    s_emesh->banned_count = s_emesh->banned_overflow = 0;
    s_emesh->audit_frame = s_emesh->audit_busy = s_emesh->audit_slot = 0;
    s_emesh->audit_range = s_emesh->audit_offset = s_emesh->audit_serial = s_emesh->audit_pass = 0;
    s_emesh->audit_lap = 1;
    memset(s_emesh->seen, 0, sizeof s_emesh->seen);
    s_emesh->block_hint = s_emesh->evicted_any = s_emesh->evicted_frame = s_emesh->fill_logged = 0;
    memset(s_emesh->suspect, 0, sizeof s_emesh->suspect);
    s_emesh->missed_logged = s_emesh->diff_logged = 0;
    for (unsigned b = 0; b < EMESH_COUNTER_BLOCKS; b++)
        for (unsigned c = 0; c < SPU_EMESH_COUNTERS; c++) EMESH_STORE(&s_emesh->counters[b].value[c], 0ull, __ATOMIC_RELAXED);
    memset(s_emesh->reported, 0, sizeof s_emesh->reported);
    s_emesh->reported_frame = spu_egpu_gen();
    pthread_mutex_unlock(&s_emesh_mu);
}

int spu_egpu_static_area(uint32_t* at, uint32_t* bytes)
{
    const int exists = s_emesh_settings.mode && s_upload.ring && s_pressure && s_nreg == PRESSURE_FRAMES;
    *bytes = exists ? s_emesh_settings.store_bytes : 0u;
    *at = exists ? PRESSURE_SPAN - *bytes : 0u;
    return exists;
}

int spu_emesh_active(void)
{
    uint32_t at, bytes;
    return s_emesh_settings.mode && spu_egpu_ready() && spu_egpu_static_area(&at, &bytes) && s_egpu_static_at == at;
}

int spu_emesh_configure(const spu_emesh_settings* settings, const spu_egpu_record_tracker* tracker)
{
    spu_emesh_reset();
    spu_emesh_settings s = *settings;
    if (s.mode < SPU_EMESH_OFF || s.mode >= SPU_EMESH_MODES) s.mode = SPU_EMESH_OFF;
    s.batch = emesh_clamp(s.batch, 1, SPU_EMESH_MAX_BATCH);
    s.store_bytes = emesh_clamp((long)(s.store_bytes >> 20), EMESH_STORE_MB_MIN, EMESH_STORE_MB_MAX) << 20;
    s.audit_bytes = emesh_clamp(s.audit_bytes, 0, (long)EMESH_AUDIT_KB_MAX << 10);
    const int asked = s.mode;
    const char* refused = NULL;
    if (asked) {
        if (!tracker) tracker = spu_egpu_record_platform_tracker();
        refused = emesh_refusal(&s, tracker);
        if (!refused && !emesh_allocate()) refused = "no memory for the mesh table";
        if (refused) s.mode = SPU_EMESH_OFF;
    }
    s_emesh_tracker = tracker;
    s_emesh_settings = s;
    s_record_compare_all = s.mode ? spu_emesh_learning : NULL;
    if (spu_egpu_ready()) egpu_apply_split();
    if (refused) fprintf(stderr, "[edge-native] PS3_EDGE_NATIVE_JOB=%d off: %s\n", asked, refused);
    else if (asked)
        fprintf(stderr, "[edge-native] PS3_EDGE_NATIVE_JOB=%d check=%u batch=%u store_mb=%u audit_kb=%u\n", s.mode, s.check_period,
                s.batch, s.store_bytes >> 20, s.audit_bytes >> 10);
    return s.mode;
}

static long emesh_env(const char* name, long fallback)
{
    const char* v = getenv(name);
    return v && *v ? strtol(v, NULL, 10) : fallback;
}

int spu_emesh_configure_from_env(void)
{
    const long mode = emesh_env("PS3_EDGE_NATIVE_JOB", SPU_EMESH_OFF);
    if (mode <= SPU_EMESH_OFF || mode >= SPU_EMESH_MODES) return SPU_EMESH_OFF;
    const long check = emesh_env("PS3_EDGE_NATIVE_CHECK", 0);
    const spu_emesh_settings s = {
        .mode = (int)mode,
        .check_period = check > 0 ? (uint32_t)check : 0u,
        .batch = emesh_clamp(emesh_env("PS3_EDGE_NATIVE_BATCH", EMESH_BATCH_DEFAULT), 1, SPU_EMESH_MAX_BATCH),
        .store_bytes = emesh_clamp(emesh_env("PS3_EDGE_NATIVE_STORE_MB", EMESH_STORE_MB_DEFAULT), EMESH_STORE_MB_MIN, EMESH_STORE_MB_MAX) << 20,
        .audit_bytes = emesh_clamp(emesh_env("PS3_EDGE_NATIVE_AUDIT_KB", EMESH_AUDIT_KB_DEFAULT), 0, EMESH_AUDIT_KB_MAX) << 10
    };
    return spu_emesh_configure(&s, NULL);
}

/* ------------------------------------------------------------------ the report */
void spu_emesh_occupancy(uint32_t* ready, uint32_t* refused, uint32_t* store_bytes, uint32_t* host_bytes)
{
    *ready = *refused = *store_bytes = *host_bytes = 0;
    if (!s_emesh) return;
    for (uint32_t s = 0; s < SPU_EMESH_SLOTS; s++) {
        const uint32_t state = EMESH_LOAD(&s_emesh->table[s].state, __ATOMIC_RELAXED);
        *ready += state == SPU_EMESH_READY;
        *refused += state == SPU_EMESH_REFUSED;
    }
    *store_bytes = EMESH_LOAD(&s_emesh->blocks_used, __ATOMIC_RELAXED) * SPU_EMESH_STORE_BLOCK;
    *host_bytes = EMESH_LOAD(&s_emesh->host_used, __ATOMIC_RELAXED);
}

/* once, when the store stops growing or first has to make room: what it costs, and what the console's heap has left */
static void emesh_log_fill(uint32_t ready, uint32_t store_bytes, uint32_t host_bytes, const unsigned long long* delta)
{
    if (s_emesh->fill_logged || !ready || (delta[SPU_EMESH_C_LEARNED] && !delta[SPU_EMESH_C_EVICTED])) return;
    s_emesh->fill_logged = 1;
    size_t used = 0, free_bytes = 0, top = 0;
#ifdef __SWITCH__
    const struct mallinfo heap = mallinfo();
    used = heap.uordblks, free_bytes = heap.fordblks, top = heap.keepcost;
#endif
    fprintf(stderr, "[edge-native-store] filled: entries=%u static_kb=%u host_kb=%u table_kb=%zu heap_used=%zu heap_free=%zu heap_top=%zu\n",
            ready, store_bytes >> 10, host_bytes >> 10,
            (sizeof(emesh_state) + (size_t)SPU_EMESH_SLOTS * sizeof(spu_emesh_entry)) >> 10, used, free_bytes, top);
}

void spu_emesh_report(void)
{
    if (!s_emesh || !s_emesh_settings.mode) return;
    unsigned long long total[SPU_EMESH_COUNTERS], delta[SPU_EMESH_COUNTERS];
    spu_emesh_counters_sum(total);
    const uint32_t gen = spu_egpu_gen();
    const uint32_t passed = emesh_frames_since(s_emesh->reported_frame, gen);
    const double frames = passed ? (double)passed : 1.0;
    for (unsigned c = 0; c < SPU_EMESH_COUNTERS; c++) delta[c] = total[c] - s_emesh->reported[c];
    memcpy(s_emesh->reported, total, sizeof total);
    s_emesh->reported_frame = gen;
    uint32_t ready, refused, store_bytes, host_bytes;
    spu_emesh_occupancy(&ready, &refused, &store_bytes, &host_bytes);
    emesh_log_fill(ready, store_bytes, host_bytes, delta);
#define PF(c) (delta[c] / frames)
#define WHY(v) PF(SPU_EMESH_C_REFUSED + (v))
#define US_PER_SEGMENT(ns, n) (delta[n] ? delta[ns] / 1000.0 / delta[n] : 0.0)
    fprintf(stderr,
            "[edge-native] frame=%u mode=%d per frame: native=%.1f lifted=%.1f jobs=%.1f; refused: unknown=%.1f not_learnable=%.1f "
            "busy=%.1f header=%.1f stamp=%.1f sentinel=%.1f optional=%.1f rest_exp=%.1f pose_exp=%.1f wrap=%.1f gpu_room=%.1f "
            "memory=%.1f sampled=%.1f; stops: list=%.1f time=%.1f ring=%.1f, RESUMED total=%llu (must be 0); "
            "cpu_us_per_segment native=%.1f (%llu) mixed=%.1f (%llu)\n",
            gen, s_emesh_settings.mode, PF(SPU_EMESH_C_NATIVE), PF(SPU_EMESH_C_LIFTED), PF(SPU_EMESH_C_JOBS),
            WHY(SPU_EMESH_UNKNOWN), WHY(SPU_EMESH_NOT_LEARNABLE), WHY(SPU_EMESH_BUSY), WHY(SPU_EMESH_HEADER),
            WHY(SPU_EMESH_STAMP_MOVED), WHY(SPU_EMESH_SENTINEL), WHY(SPU_EMESH_OPTIONAL), WHY(SPU_EMESH_REST_EXPONENT),
            WHY(SPU_EMESH_POSE_EXPONENT), WHY(SPU_EMESH_WRAP), WHY(SPU_EMESH_NO_GPU_ROOM), WHY(SPU_EMESH_MEMORY),
            WHY(SPU_EMESH_SAMPLED), PF(SPU_EMESH_C_STOP_LIST), PF(SPU_EMESH_C_STOP_TIME), PF(SPU_EMESH_C_STOP_RING),
            total[SPU_EMESH_C_RESUMED], US_PER_SEGMENT(SPU_EMESH_C_CPU_NS, SPU_EMESH_C_CPU_SEGMENTS),
            delta[SPU_EMESH_C_CPU_SEGMENTS], US_PER_SEGMENT(SPU_EMESH_C_CPU_MIXED_NS, SPU_EMESH_C_CPU_MIXED_SEGMENTS),
            delta[SPU_EMESH_C_CPU_MIXED_SEGMENTS]);
    fprintf(stderr,
            "[edge-native-store] entries=%u refused=%u static_kb=%u/%u host_kb=%u learned=%llu replaced=%llu evicted=%llu banned=%u "
            "learning_off=%u; not learned total: format=%llu shape=%llu stamp=%llu not_published=%llu space=%llu slot=%llu later=%llu "
            "dropped=%llu unmarked=%llu unskinned=%llu one_bone=%llu; audit: "
            "kb_per_frame=%.1f laps=%llu late=%llu MISSED=%llu (must be 0)\n",
            ready, refused, store_bytes >> 10, s_emesh_settings.store_bytes >> 10, host_bytes >> 10,
            total[SPU_EMESH_C_LEARNED], total[SPU_EMESH_C_REPLACED], total[SPU_EMESH_C_EVICTED],
            EMESH_LOAD(&s_emesh->banned_count, __ATOMIC_RELAXED), EMESH_LOAD(&s_emesh->banned_overflow, __ATOMIC_RELAXED),
            total[SPU_EMESH_C_LEARN_FORMAT],
            total[SPU_EMESH_C_LEARN_SHAPE], total[SPU_EMESH_C_LEARN_STAMP], total[SPU_EMESH_C_LEARN_NOT_PUBLISHED],
            total[SPU_EMESH_C_LEARN_NO_SPACE], total[SPU_EMESH_C_LEARN_NO_SLOT], total[SPU_EMESH_C_LEARN_LATER],
            total[SPU_EMESH_C_LEARN_DROPPED], total[SPU_EMESH_C_LEARN_UNMARKED],
            total[SPU_EMESH_C_LEARN_UNSKINNED], total[SPU_EMESH_C_LEARN_ONE_BONE], PF(SPU_EMESH_C_AUDIT_BYTES) / 1024.0, total[SPU_EMESH_C_AUDIT_LAPS],
            total[SPU_EMESH_C_AUDIT_LATE], total[SPU_EMESH_C_AUDIT_MISSED]);
    fprintf(stderr,
            "[edge-native-check] compared=%llu not_published=%llu DIFFER header=%llu palette=%llu vertices=%llu index=%llu hole=%llu "
            "cursor=%llu (must be 0); renderer total: draws=%llu lists=%llu lost=%llu too_old=%llu vertices_real=%llu "
            "lists_real=%llu\n",
            total[SPU_EMESH_C_COMPARED], total[SPU_EMESH_C_NOT_PUBLISHED], total[SPU_EMESH_C_DIFF + 0],
            total[SPU_EMESH_C_DIFF + 1], total[SPU_EMESH_C_DIFF + 2], total[SPU_EMESH_C_DIFF + 3], total[SPU_EMESH_C_DIFF + 4],
            total[SPU_EMESH_C_DIFF + 5], total[SPU_EMESH_C_DRAWS], total[SPU_EMESH_C_LISTS], total[SPU_EMESH_C_LOST],
            total[SPU_EMESH_C_TOO_OLD], total[SPU_EMESH_C_VERTICES_REAL], total[SPU_EMESH_C_LISTS_REAL]);
#undef PF
#undef WHY
#undef US_PER_SEGMENT
}
