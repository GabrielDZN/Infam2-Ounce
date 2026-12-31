#include "ps3emu/rsx_job204_handoff.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    SLOT_COUNT = 128,
    MAX_IO = 0x20000000,
    WORDS_PER_BLOCK = RSX_JOB204_BLOCK_BYTES / 4,
    MAX_METHODS = RSX_JOB204_MAX_BLOCKS * WORDS_PER_BLOCK / 2,
    SHADOW_CALLS = 256,
    TABLE_LISTS = 1024,
    MAP_BITS = 12,
    MAP_ENTRIES = 1 << MAP_BITS,
    MAP_PROBES = 8,
    ARENA_BYTES = 7 << 20,
    ARENA_CHUNK = 256,
    ARENA_CHUNKS = ARENA_BYTES / ARENA_CHUNK,
    RECORD_ALIGN = 8,
    HISTORY_ENTRIES = 8192,
};

typedef enum { TABLE_SLOTS = 0, TABLE_HASHED = 1, TABLE_COMPARE = 2 } table_setting;

/* Why a CALL or a bind did not get its list. */
typedef enum {
    MISS_NEVER_REGISTERED,
    MISS_UNSUPPORTED,
    MISS_OVERWRITTEN,
    MISS_STALE,
    MISS_BUSY,
    MISS_NEVER_BOUND,
    MISS_OTHER_CALLER,
    MISS_REFUSED,
    MISS_REASONS,
    LIST_READY = MISS_REASONS,
} list_verdict;

typedef enum { HISTORY_NONE, HISTORY_REGISTERED, HISTORY_UNSUPPORTED, HISTORY_STALE, HISTORY_BUSY } history_state;

typedef enum { STORE_DONE, STORE_UNSUPPORTED, STORE_BUSY, STORE_NO_ROOM } store_result;

typedef struct {
    uint32_t ea, io, size, last_header, first_word;
} block_span;

typedef struct {
    bool valid, consumed;
    uint32_t caller_ea, block_count, method_count, method_bytes, steps, record_bytes;
    block_span blocks[RSX_JOB204_MAX_BLOCKS];
    rsx_job204_trace* trace;
    rsx_job204_span* methods;
    uint32_t* words;
    const void* records;
} list_body;

typedef struct {
    atomic_bool busy;
    list_body body;
    rsx_job204_trace trace[RSX_JOB204_TRACE_COUNT];
    rsx_job204_span methods[MAX_METHODS];
    uint32_t words[RSX_JOB204_MAX_BLOCKS * WORDS_PER_BLOCK];
} slot_list;

/* pins holds the arena span and the descriptor for the writer or a reader; a generation change drops the map's reference.
 * Everything but the body and the arena bytes is guarded by table_lock. The body is written by the pinning writer while
 * ready is false, and afterwards only caller_ea and consumed change, under the lock. */
typedef struct {
    list_body body;
    uint32_t ea, generation, pins, offset, bytes;
    bool current, ready;
} table_list;

typedef struct {
    uint32_t ea, generation, list;
} map_entry;

typedef struct {
    slot_list* slot;
    table_list* entry;
    list_body* body;
    uint32_t caller_ea;
} list_hold;

static slot_list* slots;
static table_list* table;
static uint8_t* arena;
static map_entry map[MAP_ENTRIES];
static uint16_t chunk_owner[ARENA_CHUNKS];
static uint32_t next_list, arena_cursor;
static pthread_mutex_t table_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t init_once = PTHREAD_ONCE_INIT;
static int handoff, table_mode;
static _Atomic(const rsx_job204_consumer*) list_consumer;
static atomic_uint_fast64_t history[HISTORY_ENTRIES];
static atomic_uint_fast64_t offered, prepared, bound, matched, dispatched, stale, refused, busy;
static atomic_uint_fast64_t call_misses[MISS_REASONS], bind_misses[MISS_REASONS];
static atomic_uint_fast64_t slot_evicted_unused, table_evicted_unused, table_no_room, drawn_by_consumer;
static atomic_uint_fast64_t compare_same, compare_different, compare_missing, compare_gained;

static void count_one(atomic_uint_fast64_t* counter)
{
    atomic_fetch_add_explicit(counter, 1, memory_order_relaxed);
}

static uint_fast64_t read_count(atomic_uint_fast64_t* counter)
{
    return atomic_load_explicit(counter, memory_order_relaxed);
}

static int numeric_setting(const char* name)
{
    const char* setting = getenv(name);
    return setting && !strcmp(setting, "1") ? 1 : setting && !strcmp(setting, "2") ? 2 : 0;
}

static void init(void)
{
    const int mode = numeric_setting("PS3_RSX_JOB204_HANDOFF");
    if (!mode) return;
    table_mode = numeric_setting("PS3_RSX_JOB204_TABLE");
    if (table_mode != TABLE_SLOTS) {
        table = (table_list*)calloc(TABLE_LISTS, sizeof *table);
        arena = (uint8_t*)malloc(ARENA_BYTES);
        if (!table || !arena) {
            fprintf(stderr, "[j204-rsx] no memory for the hashed table, using the slots\n");
            free(table);
            free(arena);
            table = NULL;
            arena = NULL;
            table_mode = TABLE_SLOTS;
        }
    }
    if (table_mode != TABLE_HASHED) {
        slots = (slot_list*)calloc(SLOT_COUNT, sizeof *slots);
        if (!slots) {
            fprintf(stderr, "[j204-rsx] no memory for the slots, hand-over off\n");
            return;
        }
    }
    handoff = mode;
    fprintf(stderr, "[j204-rsx] mode %d (%s), table %d\n", mode, mode == 1 ? "host after shadow warmup" : "shadow only",
            table_mode);
}

static int handoff_mode(void)
{
    pthread_once(&init_once, init);
    return handoff;
}

bool rsx_job204_enabled(void)
{
    return handoff_mode() != 0;
}

void rsx_job204_set_consumer(const rsx_job204_consumer* consumer)
{
    atomic_store_explicit(&list_consumer, consumer, memory_order_release);
}

static const rsx_job204_consumer* current_consumer(void)
{
    if (table_mode != TABLE_HASHED) return NULL;
    return atomic_load_explicit(&list_consumer, memory_order_acquire);
}

static atomic_uint_fast64_t* history_of(uint32_t ea)
{
    return &history[(ea / RSX_JOB204_BLOCK_BYTES) % HISTORY_ENTRIES];
}

static void history_record(uint32_t ea, history_state state)
{
    atomic_store_explicit(history_of(ea), (uint_fast64_t)ea << 8 | (uint_fast64_t)state, memory_order_relaxed);
}

static list_verdict absent_reason(uint32_t ea)
{
    const uint_fast64_t record = read_count(history_of(ea));
    if ((uint32_t)(record >> 8) != ea) return MISS_NEVER_REGISTERED;
    switch ((history_state)(record & 0xFFu)) {
    case HISTORY_REGISTERED: return MISS_OVERWRITTEN;
    case HISTORY_UNSUPPORTED: return MISS_UNSUPPORTED;
    case HISTORY_STALE: return MISS_STALE;
    case HISTORY_BUSY: return MISS_BUSY;
    default: return MISS_NEVER_REGISTERED;
    }
}

static slot_list* try_lock(uint32_t ea)
{
    slot_list* slot = &slots[(ea / RSX_JOB204_BLOCK_BYTES) % SLOT_COUNT];
    bool unlocked = false;
    if (atomic_compare_exchange_strong_explicit(&slot->busy, &unlocked, true, memory_order_acquire, memory_order_relaxed))
        return slot;
    count_one(&busy);
    return NULL;
}

static void unlock(slot_list* slot)
{
    atomic_store_explicit(&slot->busy, false, memory_order_release);
}

static bool supported_method(uint32_t method, uint32_t high)
{
    /* The FIFO fast path handles these outside its ordinary burst consumer. */
    return high <= 0x1FFCu && !(method <= 0x50 && high >= 0x50) &&
           !(method <= 0x6C && high >= 0x64) && !(method <= 0x1800 && high >= 0x1800) &&
           !(method <= 0x1D74 && high >= 0x1D6C);
}

static uint32_t load_word(const uint8_t* bytes, uint32_t index)
{
    uint32_t word;
    memcpy(&word, bytes + (size_t)index * 4, sizeof word);
    return __builtin_bswap32(word);
}

/* Fills the counts, and the methods and trace when the body has room for them. */
static bool decode(list_body* list, const uint8_t* const* block_bytes, uint32_t method_capacity)
{
    list->method_count = list->method_bytes = list->steps = 0;
    for (uint32_t k = 0; k < list->block_count; ++k) {
        block_span* block = &list->blocks[k];
        const uint32_t words = block->size / 4;
        const bool last_block = k + 1 == list->block_count;
        uint32_t pos = 0;
        for (; pos < words; ++pos) {
            const uint32_t header = load_word(block_bytes[k], pos);
            const uint32_t io = block->io + pos * 4;
            if (list->trace) list->trace[list->steps % RSX_JOB204_TRACE_COUNT] = (rsx_job204_trace){io, header};
            list->steps++;
            block->last_header = io;
            if (header == 0x00020000u) return last_block && pos + 1 == words;
            if ((header & 0xE0000003u) == 0x20000000u) {
                if (last_block || pos + 1 != words || (header & 0x1FFFFFFCu) != list->blocks[k + 1].io)
                    return false;
                break;
            }
            const uint32_t type = header >> 29;
            if ((type != 0 && type != 2) || (header & 3u) || ((header >> 13) & 7u)) return false;
            const uint32_t count = (header >> 18) & 0x7FFu;
            list->method_bytes += 4 + count * 4;
            if (!count) continue;
            const uint32_t method = header & 0x1FFCu;
            const uint32_t high = type == 0 ? method + (count - 1) * 4 : method;
            if (count >= words - pos || (io >> 20) != ((io + count * 4) >> 20) ||
                !supported_method(method, high) ||
                list->method_count == method_capacity) return false;
            if (list->methods)
                list->methods[list->method_count] =
                    (rsx_job204_span){block->first_word + pos + 1, method | (type == 0), count};
            list->method_count++;
            pos += count;
        }
        if (pos == words &&
            (last_block || block->size != RSX_JOB204_BLOCK_BYTES || block->io + block->size != list->blocks[k + 1].io))
            return false;
    }
    return false;
}

static bool describe_blocks(list_body* list, const rsx_job204_block* blocks, uint32_t count, uint32_t io_delta)
{
    uint32_t first_word = 0;
    list->block_count = count;
    for (uint32_t k = 0; k < count; ++k) {
        const rsx_job204_block* in = &blocks[k];
        const uint32_t io = in->ea + io_delta;
        if (!in->bytes || !in->used || in->used > RSX_JOB204_BLOCK_BYTES ||
            ((in->ea | in->used | io) & 3u) ||
            io > MAX_IO - in->used || in->ea > UINT32_MAX - RSX_JOB204_BLOCK_BYTES) return false;
        for (uint32_t j = 0; j < k; ++j) {
            const block_span* prior = &list->blocks[j];
            if (prior->ea < in->ea + RSX_JOB204_BLOCK_BYTES && in->ea < prior->ea + RSX_JOB204_BLOCK_BYTES)
                return false;
        }
        list->blocks[k] = (block_span){in->ea, io, in->used, 0, first_word};
        first_word += in->used / 4;
    }
    return true;
}

static uint32_t total_words(const list_body* list)
{
    const block_span* last = &list->blocks[list->block_count - 1];
    return last->first_word + last->size / 4;
}

static void copy_words(list_body* list, const rsx_job204_block* blocks, const uint8_t** copies)
{
    for (uint32_t k = 0; k < list->block_count; ++k) {
        uint32_t* copy = list->words + list->blocks[k].first_word;
        memcpy(copy, blocks[k].bytes, list->blocks[k].size);
        copies[k] = (const uint8_t*)copy;
    }
}

static rsx_job204_view view_of(const list_body* list)
{
    rsx_job204_view view = {
        .words = list->words,
        .word_count = total_words(list),
        .spans = list->methods,
        .span_count = list->method_count,
        .block_count = list->block_count,
        .records = list->records,
        .record_bytes = list->record_bytes,
    };
    for (uint32_t k = 0; k < list->block_count; ++k)
        view.block_end[k] = (uint16_t)(list->blocks[k].first_word + list->blocks[k].size / 4);
    return view;
}

static void count_eviction(const list_body* body, atomic_uint_fast64_t* counter)
{
    if (body->valid && !body->consumed) count_one(counter);
}

static store_result slot_register(const rsx_job204_block* blocks, uint32_t count, uint32_t io_delta)
{
    const uint32_t ea = blocks[0].ea;
    slot_list* slot = try_lock(ea);
    if (!slot) return STORE_BUSY;
    if (slot->body.valid && slot->body.blocks[0].ea != ea) count_eviction(&slot->body, &slot_evicted_unused);
    slot->body = (list_body){.trace = slot->trace, .methods = slot->methods, .words = slot->words};
    bool valid = describe_blocks(&slot->body, blocks, count, io_delta);
    if (valid) {
        const uint8_t* copies[RSX_JOB204_MAX_BLOCKS];
        copy_words(&slot->body, blocks, copies);
        valid = decode(&slot->body, copies, MAX_METHODS) && slot->body.method_count != 0;
    }
    slot->body.valid = valid;
    unlock(slot);
    return valid ? STORE_DONE : STORE_UNSUPPORTED;
}

static uint32_t map_home(uint32_t ea)
{
    return (ea >> 2) * 2654435761u >> (32 - MAP_BITS);
}

static bool map_entry_live(const map_entry* entry)
{
    return entry->generation && table[entry->list].generation == entry->generation;
}

static table_list* map_find(uint32_t ea)
{
    for (uint32_t probe = 0; probe < MAP_PROBES; ++probe) {
        const map_entry* entry = &map[(map_home(ea) + probe) % MAP_ENTRIES];
        if (entry->ea == ea && map_entry_live(entry)) return &table[entry->list];
    }
    return NULL;
}

/* The list can no longer be found; its memory stays until the ring reaches it and nobody pins it. */
static void retire(table_list* list)
{
    if (!list->current) return;
    list->current = false;
    list->generation++;
}

static void reclaim(table_list* list)
{
    if (list->current) count_eviction(&list->body, &table_evicted_unused);
    retire(list);
    list->ready = false;
    list->bytes = 0;
}

static void map_insert(table_list* list)
{
    map_entry* chosen = NULL;
    for (uint32_t probe = 0; probe < MAP_PROBES; ++probe) {
        map_entry* entry = &map[(map_home(list->ea) + probe) % MAP_ENTRIES];
        if (entry->ea == list->ea) {
            chosen = entry;
            break;
        }
        if (!chosen && !map_entry_live(entry)) chosen = entry;
    }
    if (!chosen) {
        chosen = &map[map_home(list->ea)];
        table_list* displaced = &table[chosen->list];
        if (displaced->ready) count_eviction(&displaced->body, &table_evicted_unused);
        retire(displaced);
    }
    *chosen = (map_entry){list->ea, list->generation, (uint32_t)(list - table)};
}

static uint32_t align_up(uint32_t bytes, uint32_t alignment)
{
    return (bytes + alignment - 1u) & ~(alignment - 1u);
}

static bool spans_overlap(const table_list* list, uint32_t offset, uint32_t bytes)
{
    return list->bytes && list->offset < offset + bytes && offset < list->offset + list->bytes;
}

/* The newest list written to a chunk; NULL when that list no longer lies over [offset, offset + bytes). */
static table_list* list_over_chunk(uint32_t chunk, uint32_t offset, uint32_t bytes)
{
    if (!chunk_owner[chunk]) return NULL;
    table_list* list = &table[chunk_owner[chunk] - 1u];
    return spans_overlap(list, offset, bytes) ? list : NULL;
}

static const table_list* pinned_list_over(uint32_t offset, uint32_t bytes)
{
    for (uint32_t chunk = offset / ARENA_CHUNK; chunk < (offset + bytes) / ARENA_CHUNK; ++chunk) {
        const table_list* list = list_over_chunk(chunk, offset, bytes);
        if (list && list->pins) return list;
    }
    return NULL;
}

/* bytes is a whole number of chunks. Gives the span to `owner` and drops every list that was in it. */
static bool arena_claim(table_list* owner, uint32_t bytes, uint32_t* out_offset)
{
    uint32_t offset = arena_cursor;
    uint32_t wraps = 0;
    for (;;) {
        if (offset + bytes > ARENA_BYTES) {
            if (++wraps > 1) return false;
            offset = 0;
        }
        const table_list* pinned = pinned_list_over(offset, bytes);
        if (!pinned) break;
        offset = pinned->offset + pinned->bytes;
    }
    for (uint32_t chunk = offset / ARENA_CHUNK; chunk < (offset + bytes) / ARENA_CHUNK; ++chunk) {
        table_list* list = list_over_chunk(chunk, offset, bytes);
        if (list) reclaim(list);
        chunk_owner[chunk] = (uint16_t)(owner - table + 1);
    }
    *out_offset = offset;
    return true;
}

static table_list* free_descriptor(void)
{
    for (uint32_t i = 0; i < TABLE_LISTS; ++i) {
        table_list* list = &table[next_list];
        next_list = (next_list + 1u) % TABLE_LISTS;
        if (!list->pins) return list;
    }
    return NULL;
}

/* Drops the list at `ea`. Returns a pinned, not yet ready descriptor that owns `bytes` of the arena, or NULL. */
static table_list* table_reserve(uint32_t ea, uint32_t bytes)
{
    pthread_mutex_lock(&table_lock);
    table_list* previous = map_find(ea);
    if (previous) retire(previous);
    table_list* list = bytes ? free_descriptor() : NULL;
    uint32_t offset = 0;
    if (list) reclaim(list);
    if (list && arena_claim(list, bytes, &offset)) {
        list->ea = ea;
        list->generation++;
        list->current = true;
        list->pins = 1;
        list->offset = offset;
        list->bytes = bytes;
        list->body.valid = false;
        arena_cursor = offset + bytes;
        map_insert(list);
    } else {
        if (bytes) count_one(&table_no_room);
        list = NULL;
    }
    pthread_mutex_unlock(&table_lock);
    return list;
}

static void publish_reserved(table_list* list, bool usable)
{
    pthread_mutex_lock(&table_lock);
    if (usable) list->ready = true;
    else retire(list);
    list->pins--;
    pthread_mutex_unlock(&table_lock);
}

typedef struct {
    rsx_job204_trace trace[RSX_JOB204_TRACE_COUNT];
    rsx_job204_span methods[MAX_METHODS];
} decoded_list;

/* A list is decoded into its thread's own memory first: how much of the arena it needs is known only afterwards. */
static decoded_list* thread_decode_buffer(void)
{
    static _Thread_local decoded_list* buffer;
    if (!buffer) buffer = (decoded_list*)malloc(sizeof *buffer);
    return buffer;
}

static store_result table_register(const rsx_job204_block* blocks, uint32_t count, uint32_t io_delta)
{
    decoded_list* const decoded = thread_decode_buffer();
    list_body probe;
    memset(&probe, 0, sizeof probe);
    bool valid = decoded && describe_blocks(&probe, blocks, count, io_delta);
    if (valid) {
        probe.trace = decoded->trace;
        probe.methods = decoded->methods;
        const uint8_t* sources[RSX_JOB204_MAX_BLOCKS];
        for (uint32_t k = 0; k < count; ++k) sources[k] = (const uint8_t*)blocks[k].bytes;
        valid = decode(&probe, sources, MAX_METHODS) && probe.method_count != 0;
    }
    if (!valid) {
        table_reserve(blocks[0].ea, 0);
        return STORE_UNSUPPORTED;
    }

    const rsx_job204_consumer* consumer = current_consumer();
    uint32_t record_bound = 0;
    if (consumer && consumer->record_bytes && consumer->record) {
        const rsx_job204_view counts = view_of(&probe);
        record_bound = consumer->record_bytes(&counts);
        if (record_bound > RSX_JOB204_MAX_RECORD_BYTES) record_bound = 0;
    }
    const uint32_t word_bytes = total_words(&probe) * 4;
    const uint32_t trace_bytes = RSX_JOB204_TRACE_COUNT * (uint32_t)sizeof(rsx_job204_trace);
    const uint32_t method_bytes = probe.method_count * (uint32_t)sizeof(rsx_job204_span);
    const uint32_t records_at = align_up(word_bytes + trace_bytes + method_bytes, RECORD_ALIGN);

    table_list* list = table_reserve(blocks[0].ea, align_up(records_at + record_bound, ARENA_CHUNK));
    if (!list) return STORE_NO_ROOM;
    uint8_t* span = arena + list->offset;
    list->body = probe;
    list->body.words = (uint32_t*)span;
    list->body.trace = (rsx_job204_trace*)(span + word_bytes);
    list->body.methods = (rsx_job204_span*)(span + word_bytes + trace_bytes);
    const uint8_t* copies[RSX_JOB204_MAX_BLOCKS];
    copy_words(&list->body, blocks, copies);
    memcpy(list->body.trace, decoded->trace, trace_bytes);
    memcpy(list->body.methods, decoded->methods, method_bytes);
    list->body.valid = true;
    if (record_bound) {
        const rsx_job204_view view = view_of(&list->body);
        const uint32_t written = consumer->record(&view, span + records_at, record_bound);
        if (written && written <= record_bound) {
            list->body.records = span + records_at;
            list->body.record_bytes = written;
        }
    }
    publish_reserved(list, true);
    return STORE_DONE;
}

static history_state history_for(store_result result)
{
    switch (result) {
    case STORE_UNSUPPORTED: return HISTORY_UNSUPPORTED;
    case STORE_BUSY: return HISTORY_BUSY;
    default: return HISTORY_REGISTERED;
    }
}

bool rsx_job204_register(const rsx_job204_block* blocks, uint32_t count, uint32_t io_delta)
{
    if (!count || count > RSX_JOB204_MAX_BLOCKS || !handoff_mode()) return false;
    count_one(&offered);
    store_result result = STORE_UNSUPPORTED;
    if (table_mode != TABLE_HASHED) result = slot_register(blocks, count, io_delta);
    if (table_mode != TABLE_SLOTS) {
        const store_result hashed = table_register(blocks, count, io_delta);
        if (table_mode == TABLE_HASHED) result = hashed;
    }
    history_record(blocks[0].ea, history_for(result));
    if (result != STORE_DONE) return false;
    count_one(&prepared);
    return true;
}

static list_verdict slot_acquire(uint32_t ea, list_hold* hold)
{
    slot_list* slot = try_lock(ea);
    if (!slot) return MISS_BUSY;
    if (!slot->body.valid || slot->body.blocks[0].ea != ea) {
        unlock(slot);
        return absent_reason(ea);
    }
    *hold = (list_hold){slot, NULL, &slot->body, slot->body.caller_ea};
    return LIST_READY;
}

static list_verdict table_acquire(uint32_t ea, list_hold* hold)
{
    pthread_mutex_lock(&table_lock);
    table_list* list = map_find(ea);
    list_verdict verdict = LIST_READY;
    if (!list) verdict = absent_reason(ea);
    else if (!list->ready) verdict = MISS_BUSY;
    else {
        list->pins++;
        *hold = (list_hold){NULL, list, &list->body, list->body.caller_ea};
    }
    pthread_mutex_unlock(&table_lock);
    return verdict;
}

static void release(list_hold* hold, list_verdict verdict)
{
    if (hold->slot) {
        if (verdict == LIST_READY) hold->body->consumed = true;
        if (verdict == MISS_STALE) hold->body->valid = false;
        unlock(hold->slot);
        return;
    }
    pthread_mutex_lock(&table_lock);
    if (verdict == LIST_READY) hold->body->consumed = true;
    if (verdict == MISS_STALE) retire(hold->entry);
    hold->entry->pins--;
    pthread_mutex_unlock(&table_lock);
}

static list_verdict slot_bind(uint32_t caller_ea, uint32_t ea, uint32_t target_io)
{
    list_hold hold;
    const list_verdict verdict = slot_acquire(ea, &hold);
    if (verdict != LIST_READY) return verdict;
    const bool target_matches = hold.body->blocks[0].io == target_io;
    if (target_matches) hold.body->caller_ea = caller_ea;
    unlock(hold.slot);
    return target_matches ? LIST_READY : MISS_OTHER_CALLER;
}

static list_verdict table_bind(uint32_t caller_ea, uint32_t ea, uint32_t target_io)
{
    pthread_mutex_lock(&table_lock);
    table_list* list = map_find(ea);
    list_verdict verdict = LIST_READY;
    if (!list) verdict = absent_reason(ea);
    else if (!list->ready) verdict = MISS_BUSY;
    else if (list->body.blocks[0].io != target_io) verdict = MISS_OTHER_CALLER;
    else list->body.caller_ea = caller_ea;
    pthread_mutex_unlock(&table_lock);
    return verdict;
}

void rsx_job204_bind_call(uint32_t caller_ea, uint32_t first_block_ea, uint32_t target_io)
{
    if (!caller_ea || (caller_ea & 3u) || !handoff_mode()) return;
    list_verdict verdict = MISS_NEVER_REGISTERED;
    if (table_mode != TABLE_HASHED) verdict = slot_bind(caller_ea, first_block_ea, target_io);
    if (table_mode != TABLE_SLOTS) {
        const list_verdict hashed = table_bind(caller_ea, first_block_ea, target_io);
        if (table_mode == TABLE_HASHED) verdict = hashed;
    }
    if (verdict == LIST_READY) count_one(&bound);
    else count_one(&bind_misses[verdict]);
}

typedef struct {
    uint32_t caller_ea, io, ea, put, budget;
    rsx_job204_mirror mirror;
    void* memory;
} call_site;

/* PS3_RSX_JOB204_UNBOUND=1: a list nobody bound may be used as well. rsx_job204_bind_call belongs in the game's own job 204
 * drain, in translated code that the public tree does not patch, so there no list was ever bound and each one was prepared
 * for nothing (518,885 of them in a 5 minute run on the console, 2026-12-31). The bind only names the caller early: what
 * makes a list safe to use is below, its words compared with the guest's memory at the CALL itself. */
static bool unbound_allowed(void)
{
    static atomic_int allowed = -1;
    int is = atomic_load_explicit(&allowed, memory_order_relaxed);
    if (is < 0) {
        const char* e = getenv("PS3_RSX_JOB204_UNBOUND");
        is = e && *e == '1';
        atomic_store_explicit(&allowed, is, memory_order_relaxed);
    }
    return is;
}

static list_verdict check_list(const list_body* list, uint32_t bound_caller, const call_site* site,
                               uint32_t* last_ring_offset)
{
    if (!bound_caller && !unbound_allowed()) return MISS_NEVER_BOUND;
    if ((bound_caller && (!site->caller_ea || bound_caller != site->caller_ea)) || list->blocks[0].ea != site->ea ||
        list->blocks[0].io != site->io) return MISS_OTHER_CALLER;
    /* Leave room for the original walk's outer-loop checks at block boundaries. */
    if (site->budget < list->steps + 2 * list->block_count) return MISS_REFUSED;
    *last_ring_offset = 0;
    for (uint32_t k = 0; k < list->block_count; ++k) {
        const block_span* block = &list->blocks[k];
        if (site->put >= block->io && site->put - block->io < block->size) return MISS_REFUSED;
        const void* source = site->mirror(site->memory, block->io, block->ea, block->size);
        if (!source || memcmp(source, list->words + block->first_word, block->size) != 0) return MISS_STALE;
        if (block->io < site->put) *last_ring_offset = block->last_header + 4;
    }
    return LIST_READY;
}

static bool same_words(const list_body* a, const list_body* b)
{
    if (a->block_count != b->block_count || a->method_count != b->method_count ||
        a->method_bytes != b->method_bytes || a->steps != b->steps) return false;
    for (uint32_t k = 0; k < a->block_count; ++k)
        if (a->blocks[k].size != b->blocks[k].size || a->blocks[k].io != b->blocks[k].io ||
            memcmp(a->words + a->blocks[k].first_word, b->words + b->blocks[k].first_word, a->blocks[k].size) != 0)
            return false;
    return true;
}

/* `served` is the slot table's list when it matched this CALL, otherwise NULL. */
static void compare_tables(const list_body* served, const call_site* site)
{
    list_hold hold;
    uint32_t last_ring_offset;
    list_verdict verdict = table_acquire(site->ea, &hold);
    if (verdict == LIST_READY) verdict = check_list(hold.body, hold.caller_ea, site, &last_ring_offset);
    else hold.body = NULL;
    if (served && verdict != LIST_READY) count_one(&compare_missing);
    else if (served) count_one(same_words(served, hold.body) ? &compare_same : &compare_different);
    else if (verdict == LIST_READY) count_one(&compare_gained);
    if (hold.body) release(&hold, verdict);
}

void rsx_job204_replay_spans(const rsx_job204_view* list, uint32_t first, uint32_t count, rsx_job204_burst burst,
                             rsx_job204_offer offer)
{
    if (first >= list->span_count) return;
    if (count > list->span_count - first) count = list->span_count - first;
    uint32_t block = 0;
    for (uint32_t i = first; i < first + count; ++i) {
        const rsx_job204_span* method = &list->spans[i];
        if (__builtin_expect(offer != NULL, 0)) {
            const uint32_t header = method->words - 1u;
            while (header >= list->block_end[block]) block++;
            offer(list->words + header, list->block_end[block] - header, 1);
        }
        burst(method->method_and_increment & ~1u, method->method_and_increment & 1u,
              list->words + method->words, method->count);
    }
}

static void serve_list(const list_body* list, rsx_job204_burst burst, rsx_job204_offer offer)
{
    const rsx_job204_view view = view_of(list);
    const rsx_job204_consumer* consumer = current_consumer();
    if (consumer && consumer->draw && consumer->draw(&view, burst, offer)) {
        count_one(&drawn_by_consumer);
        return;
    }
    rsx_job204_replay_spans(&view, 0, view.span_count, burst, offer);
}

bool rsx_job204_call(uint32_t caller_ea, uint32_t io, uint32_t ea, uint32_t put, uint32_t budget,
                    rsx_job204_mirror mirror, void* memory, rsx_job204_burst burst,
                    rsx_job204_offer offer, rsx_job204_replay* replay)
{
    const int current = handoff_mode();
    if (!current) return false;
    const call_site site = {caller_ea, io, ea, put, budget, mirror, memory};
    list_hold hold;
    uint32_t last_ring_offset = 0;
    list_verdict verdict = table_mode == TABLE_HASHED ? table_acquire(ea, &hold) : slot_acquire(ea, &hold);
    const bool held = verdict == LIST_READY;
    if (held) verdict = check_list(hold.body, hold.caller_ea, &site, &last_ring_offset);
    if (table_mode == TABLE_COMPARE) compare_tables(verdict == LIST_READY ? hold.body : NULL, &site);
    bool used = false;
    if (verdict != LIST_READY) {
        count_one(&call_misses[verdict]);
        if (verdict == MISS_REFUSED) count_one(&refused);
        if (verdict == MISS_STALE && held) {
            count_one(&stale);
            history_record(ea, HISTORY_STALE);
        }
    } else {
        const uint64_t previous_matches = atomic_fetch_add_explicit(&matched, 1, memory_order_relaxed);
        if (current != 2 && previous_matches >= SHADOW_CALLS) {
            const list_body* list = hold.body;
            serve_list(list, burst, offer);
            replay->steps = list->steps;
            replay->method_bytes = list->method_bytes;
            replay->last_ring_offset = last_ring_offset;
            const uint32_t trace_count = list->steps < RSX_JOB204_TRACE_COUNT ? list->steps : RSX_JOB204_TRACE_COUNT;
            memcpy(replay->trace, list->trace, trace_count * sizeof replay->trace[0]);
            used = true;
            count_one(&dispatched);
        }
    }
    if (held) release(&hold, verdict);
    return used;
}

static void report_misses(const char* where, atomic_uint_fast64_t* misses)
{
    fprintf(stderr, "[j204-rsx] %s misses: never-registered %" PRIuFAST64 " unsupported %" PRIuFAST64
                    " overwritten %" PRIuFAST64 " stale %" PRIuFAST64 " busy %" PRIuFAST64 " never-bound %" PRIuFAST64
                    " other-caller %" PRIuFAST64 " refused %" PRIuFAST64 "\n",
            where, read_count(&misses[MISS_NEVER_REGISTERED]), read_count(&misses[MISS_UNSUPPORTED]),
            read_count(&misses[MISS_OVERWRITTEN]), read_count(&misses[MISS_STALE]), read_count(&misses[MISS_BUSY]),
            read_count(&misses[MISS_NEVER_BOUND]), read_count(&misses[MISS_OTHER_CALLER]),
            read_count(&misses[MISS_REFUSED]));
}

void rsx_job204_report(uint64_t now_ms)
{
    static uint64_t last_report;
    if (!rsx_job204_enabled() || now_ms - last_report < 10000) return;
    last_report = now_ms;
    fprintf(stderr, "[j204-rsx] offered %" PRIuFAST64 " prepared %" PRIuFAST64 " bound %" PRIuFAST64 " matched %" PRIuFAST64
                    " dispatched %" PRIuFAST64 " stale %" PRIuFAST64 " refused %" PRIuFAST64 " busy %" PRIuFAST64 "\n",
            atomic_load_explicit(&offered, memory_order_relaxed),
            atomic_load_explicit(&prepared, memory_order_relaxed),
            atomic_load_explicit(&bound, memory_order_relaxed),
            atomic_load_explicit(&matched, memory_order_relaxed),
            atomic_load_explicit(&dispatched, memory_order_relaxed),
            atomic_load_explicit(&stale, memory_order_relaxed),
            atomic_load_explicit(&refused, memory_order_relaxed),
            atomic_load_explicit(&busy, memory_order_relaxed));
    report_misses("bind", bind_misses);
    report_misses("call", call_misses);
    fprintf(stderr, "[j204-rsx] lists evicted before any match: slots %" PRIuFAST64 " hashed %" PRIuFAST64
                    ", hashed no room %" PRIuFAST64 ", drawn by consumer %" PRIuFAST64 "\n",
            read_count(&slot_evicted_unused), read_count(&table_evicted_unused), read_count(&table_no_room),
            read_count(&drawn_by_consumer));
    if (table_mode == TABLE_COMPARE)
        fprintf(stderr, "[j204-rsx] table compare: same %" PRIuFAST64 " different %" PRIuFAST64 " missing %" PRIuFAST64
                        " gained %" PRIuFAST64 "\n",
                read_count(&compare_same), read_count(&compare_different), read_count(&compare_missing),
                read_count(&compare_gained));
}
