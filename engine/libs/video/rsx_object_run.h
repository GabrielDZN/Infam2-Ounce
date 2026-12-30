/*
 * PS3_RSX_OBJECT_RUN: the word matcher for runs of simple objects, the mesh table and the run tally.
 * No engine state and no side effects on the guest: testable on the host.
 *
 * A simple object, big-endian words, all headers on subchannel 0:
 *   constants / vertex attribute 0 format / vertex stream headers (zero or more),
 *   index address, begin(triangles), one or more index batches, end.
 */
#ifndef PS3RECOMP_RSX_OBJECT_RUN_H
#define PS3RECOMP_RSX_OBJECT_RUN_H

#include <stdint.h>
#include <string.h>

#define OBJRUN_CONSTANT_SLOTS   512u
#define OBJRUN_CONSTANTS_MAX    8u
#define OBJRUN_HEADER_CONSTANTS 0x1EFCu
#define OBJRUN_HEADER_ATTR0_FMT 0x00041740u
#define OBJRUN_HEADER_STREAM0   0x00041680u
#define OBJRUN_HEADER_STREAM15  0x000416BCu
#define OBJRUN_HEADER_INDEX     0x0008181Cu
#define OBJRUN_HEADER_BEGIN_END 0x00041808u
#define OBJRUN_HEADER_BATCH     0x40001824u
#define OBJRUN_BATCH_COUNT_MASK (0x7FFu << 18)
#define OBJRUN_PRIM_TRIANGLES   5u
#define OBJRUN_HASH_SEED        0xCBF29CE484222325ull
#define OBJRUN_HASH_PRIME       0x100000001B3ull
#define OBJRUN_TABLE_SETS       4096u
#define OBJRUN_TABLE_WAYS       4u
#define OBJRUN_STORED_BITS      (1u << 20)
#define OBJRUN_FRAME_BITS       (1u << 18)
#define OBJRUN_METHODS          (0x2000u >> 2)

typedef enum objrun_reason {
    OBJRUN_OK = 0,
    OBJRUN_METHOD,
    OBJRUN_SIZE,
    OBJRUN_STATE,
    OBJRUN_PROOF,
    OBJRUN_TABLE_NEW,                    /* proven, and the key was never stored */
    OBJRUN_TABLE_EVICTED,                /* proven, and the key was stored and is gone: the table is too small */
    OBJRUN_TABLE_UNPROVEN,               /* not in the table, and today's draw gave no proof to store */
    OBJRUN_LIMIT,
    OBJRUN_REASONS
} objrun_reason;

typedef struct objrun_match {
    uint32_t words, headers, batch_words;
    uint64_t batch_hash;
    uint32_t stop;                       /* the last header read: what stopped a match that failed */
} objrun_match;

static inline uint32_t objrun_word(const uint32_t* be_words, uint32_t index)
{
    return __builtin_bswap32(be_words[index]);
}

static inline uint64_t objrun_mix(uint64_t hash, uint32_t word)
{
    return (hash ^ word) * OBJRUN_HASH_PRIME;
}

static inline int objrun_is_constants_method(uint32_t header)
{
    return (header & 0xE003FFFFu) == OBJRUN_HEADER_CONSTANTS;
}

static inline int objrun_is_stream(uint32_t header)
{
    return header >= OBJRUN_HEADER_STREAM0 && header <= OBJRUN_HEADER_STREAM15 && !(header & 3u);
}

/* The headers mode 1 would offer: an object can only start at one of these. */
static inline int objrun_offer_kind(uint32_t header)
{
    return objrun_is_constants_method(header) || header == OBJRUN_HEADER_ATTR0_FMT || objrun_is_stream(header) ||
           header == OBJRUN_HEADER_INDEX;
}

/* A method the pattern takes, with a count it does not take, is a size stop; anything else a method stop. */
static inline objrun_reason objrun_foreign(uint32_t header)
{
    const uint32_t method = header & 0xE003FFFFu;
    if (method == OBJRUN_HEADER_CONSTANTS || method == (OBJRUN_HEADER_ATTR0_FMT & 0x3FFFFu) ||
        (method >= (OBJRUN_HEADER_STREAM0 & 0x3FFFFu) && method <= (OBJRUN_HEADER_STREAM15 & 0x3FFFFu)) ||
        method == (OBJRUN_HEADER_INDEX & 0x3FFFFu) || method == (OBJRUN_HEADER_BEGIN_END & 0x3FFFFu))
        return OBJRUN_SIZE;
    return OBJRUN_METHOD;
}

/* The words from the header at byte address at to the lowest of its IO page's end, put and the remaining budget. */
static inline uint32_t objrun_readable_words(uint32_t at, uint32_t put, int budget)
{
    uint32_t n = (0x100000u - (at & 0xFFFFFu)) >> 2;
    if (put > at && (put - at) >> 2 < n) n = (put - at) >> 2;
    if (budget >= 0 && (uint32_t)budget < n) n = (uint32_t)budget;
    return n;
}

/* One whole object at be_words[0], reading nothing at or past be_words[n_words]. */
static inline objrun_reason objrun_match_object(const uint32_t* be_words, uint32_t n_words, objrun_match* out)
{
    uint32_t at = 0, headers = 0, batch_words = 0;
    uint64_t batch_hash = OBJRUN_HASH_SEED;
    out->stop = 0;
    for (;;) {
        if (at >= n_words) return OBJRUN_LIMIT;
        const uint32_t header = objrun_word(be_words, at);
        out->stop = header;
        if (objrun_is_constants_method(header)) {
            const uint32_t count = (header >> 18) & 0x7FFu;
            const uint32_t vectors = count / 4u;
            if (count % 4u != 1u || vectors < 1u || vectors > OBJRUN_CONSTANTS_MAX) return OBJRUN_SIZE;
            if (count >= n_words - at) return OBJRUN_LIMIT;
            const uint32_t slot = objrun_word(be_words, at + 1u);
            if (slot > OBJRUN_CONSTANT_SLOTS - vectors) return OBJRUN_SIZE;
            at += 1u + count;
        } else if (header == OBJRUN_HEADER_ATTR0_FMT || objrun_is_stream(header)) {
            if (n_words - at < 2u) return OBJRUN_LIMIT;
            at += 2u;
        } else break;
        headers++;
    }
    if (objrun_word(be_words, at) != OBJRUN_HEADER_INDEX) return objrun_foreign(objrun_word(be_words, at));
    if (n_words - at < 3u) return OBJRUN_LIMIT;
    at += 3u;
    headers++;
    if (n_words - at < 2u) return OBJRUN_LIMIT;
    out->stop = objrun_word(be_words, at);
    if (objrun_word(be_words, at) != OBJRUN_HEADER_BEGIN_END) return objrun_foreign(objrun_word(be_words, at));
    if (objrun_word(be_words, at + 1u) != OBJRUN_PRIM_TRIANGLES) return OBJRUN_METHOD;
    at += 2u;
    headers++;
    for (;;) {
        if (at >= n_words) return OBJRUN_LIMIT;
        const uint32_t header = objrun_word(be_words, at);
        out->stop = header;
        if ((header & ~OBJRUN_BATCH_COUNT_MASK) != OBJRUN_HEADER_BATCH) break;
        const uint32_t count = (header & OBJRUN_BATCH_COUNT_MASK) >> 18;
        if (!count) return OBJRUN_SIZE;
        if (count >= n_words - at) return OBJRUN_LIMIT;
        for (uint32_t i = 1; i <= count; i++) batch_hash = objrun_mix(batch_hash, objrun_word(be_words, at + i));
        batch_words += count;
        at += 1u + count;
        headers++;
    }
    if (!batch_words) return objrun_foreign(objrun_word(be_words, at));
    if (objrun_word(be_words, at) != OBJRUN_HEADER_BEGIN_END) return objrun_foreign(objrun_word(be_words, at));
    if (n_words - at < 2u) return OBJRUN_LIMIT;
    if (objrun_word(be_words, at + 1u) != 0u) return OBJRUN_METHOD;
    out->words = at + 2u;
    out->headers = headers + 1u;
    out->batch_words = batch_words;
    out->batch_hash = batch_hash;
    return OBJRUN_OK;
}

/* ---- mesh key and table ------------------------------------------------- */

typedef struct objrun_identity {
    uintptr_t index_entry, vertex_entry;
    uint64_t index_key, content, signature;
} objrun_identity;

typedef struct objrun_entry {
    uint64_t key;
    objrun_identity identity;
    int used;
} objrun_entry;

typedef struct objrun_table {
    objrun_entry entry[OBJRUN_TABLE_SETS][OBJRUN_TABLE_WAYS];
    uint8_t next_way[OBJRUN_TABLE_SETS];
    uint32_t stored[OBJRUN_STORED_BITS / 32u];   /* two bits a key ever inserted since the last forget */
    uint32_t seen_frame[OBJRUN_FRAME_BITS / 32u]; /* two bits a key judged this frame */
} objrun_table;

/* A two-probe bit filter over a mesh key. Returns whether both bits were set, and sets them. */
static inline int objrun_filter_add(uint32_t* bits, uint32_t n_bits, uint64_t key)
{
    const uint64_t mixed = key * 0x9E3779B97F4A7C15ull;
    const uint32_t probe[2] = { (uint32_t)(mixed >> 40) & (n_bits - 1u), (uint32_t)(mixed >> 12) & (n_bits - 1u) };
    int present = 1;
    for (int i = 0; i < 2; i++) {
        present &= (int)(bits[probe[i] / 32u] >> (probe[i] % 32u) & 1u);
        bits[probe[i] / 32u] |= 1u << (probe[i] % 32u);
    }
    return present;
}

static inline int objrun_filter_has(const uint32_t* bits, uint32_t n_bits, uint64_t key)
{
    const uint64_t mixed = key * 0x9E3779B97F4A7C15ull;
    const uint32_t probe[2] = { (uint32_t)(mixed >> 40) & (n_bits - 1u), (uint32_t)(mixed >> 12) & (n_bits - 1u) };
    return (bits[probe[0] / 32u] >> (probe[0] % 32u) & 1u) && (bits[probe[1] / 32u] >> (probe[1] % 32u) & 1u);
}

/* 1 the first time a key is seen since objrun_new_frame. */
static inline int objrun_note_mesh(objrun_table* table, uint64_t key)
{
    return !objrun_filter_add(table->seen_frame, OBJRUN_FRAME_BITS, key);
}

static inline void objrun_new_frame(objrun_table* table) { memset(table->seen_frame, 0, sizeof table->seen_frame); }

static inline void objrun_forget(objrun_table* table) { memset(table->stored, 0, sizeof table->stored); }

/* regs: the register file (method >> 2) as it stands after the object's stream words. */
static inline uint64_t objrun_mesh_key(const uint32_t* regs, uint32_t prim, uint64_t batch_hash, uint32_t batch_words,
                                       uint32_t layout_mask, uint32_t stride)
{
    uint64_t hash = objrun_mix(OBJRUN_HASH_SEED, prim);
    hash = objrun_mix(hash, regs[0x181Cu >> 2]);
    hash = objrun_mix(hash, regs[0x1820u >> 2]);
    hash = objrun_mix(hash, (uint32_t)batch_hash);
    hash = objrun_mix(hash, (uint32_t)(batch_hash >> 32));
    hash = objrun_mix(hash, batch_words);
    for (uint32_t method = 0x1680u; method <= 0x16BCu; method += 4u) hash = objrun_mix(hash, regs[method >> 2]);
    for (uint32_t method = 0x1740u; method <= 0x177Cu; method += 4u) hash = objrun_mix(hash, regs[method >> 2]);
    hash = objrun_mix(hash, regs[0x1738u >> 2]);
    hash = objrun_mix(hash, regs[0x173Cu >> 2]);
    hash = objrun_mix(hash, layout_mask);
    hash = objrun_mix(hash, stride);
    return hash ^ (hash >> 29);
}

/* The mesh key's words are evenly spaced addresses, so its bits are mixed again before they pick a set. */
static inline uint32_t objrun_set(uint64_t key)
{
    return (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 40) % OBJRUN_TABLE_SETS;
}

static inline objrun_entry* objrun_find(objrun_table* table, uint64_t key)
{
    const uint32_t set = objrun_set(key);
    for (uint32_t way = 0; way < OBJRUN_TABLE_WAYS; way++)
        if (table->entry[set][way].used && table->entry[set][way].key == key) return &table->entry[set][way];
    return NULL;
}

static inline void objrun_insert(objrun_table* table, uint64_t key, const objrun_identity* identity)
{
    objrun_entry* target = objrun_find(table, key);
    if (!target) {
        const uint32_t set = objrun_set(key);
        target = &table->entry[set][table->next_way[set]++ % OBJRUN_TABLE_WAYS];
    }
    target->key = key;
    target->identity = *identity;
    target->used = 1;
    objrun_filter_add(table->stored, OBJRUN_STORED_BITS, key);
}

static inline int objrun_identity_equal(const objrun_identity* left, const objrun_identity* right)
{
    return left->index_entry == right->index_entry && left->vertex_entry == right->vertex_entry &&
           left->index_key == right->index_key && left->content == right->content && left->signature == right->signature;
}

/* The answer mode 1 would have reached for a matched object, in its order: entry conditions, table lookup, proof.
 * resident: indexed and the short tail takes it. proven: today's draw ended as a cached draw with a passed proof.
 * A proven object that missed or failed is stored, as mode 1 does after today's path has drawn it. */
static inline objrun_reason objrun_judge_object(objrun_table* table, uint64_t key, int state_ok, int resident,
                                                int proven, const objrun_identity* identity)
{
    if (!state_ok) return OBJRUN_STATE;
    const objrun_entry* found = objrun_find(table, key);
    objrun_reason reason;
    if (found) reason = resident && proven && objrun_identity_equal(&found->identity, identity) ? OBJRUN_OK : OBJRUN_PROOF;
    else if (!proven) reason = OBJRUN_TABLE_UNPROVEN;
    else reason = objrun_filter_has(table->stored, OBJRUN_STORED_BITS, key) ? OBJRUN_TABLE_EVICTED : OBJRUN_TABLE_NEW;
    if (reason != OBJRUN_OK && proven) objrun_insert(table, key, identity);
    return reason;
}

/* ---- run tally ---------------------------------------------------------- */

enum { OBJRUN_FROM_FIFO, OBJRUN_FROM_HANDOVER, OBJRUN_SOURCES };
enum { OBJRUN_PASS_OTHER, OBJRUN_PASS_SHADOW, OBJRUN_PASSES };

typedef struct objrun_counts {
    uint64_t offers[OBJRUN_SOURCES];
    uint64_t runs[OBJRUN_SOURCES][OBJRUN_PASSES];
    uint64_t matched[OBJRUN_SOURCES][OBJRUN_PASSES];
    uint64_t takeable[OBJRUN_SOURCES][OBJRUN_PASSES];
    uint64_t ends[OBJRUN_REASONS];
    uint64_t refused[OBJRUN_REASONS];
    uint64_t unjudged;
    uint64_t meshes;                     /* different mesh keys, summed over frames */
    uint64_t gaps;                       /* runs ended because the next offer was not contiguous */
    uint32_t stop_method[OBJRUN_METHODS];
} objrun_counts;

typedef struct objrun_pending {
    const uint32_t* start;
    const uint32_t* end;
    uint64_t batch_hash;
    uint32_t batch_words, serial;
    int source;
    objrun_reason after;
    uint32_t after_stop;
} objrun_pending;

typedef struct objrun_tally {
    objrun_counts counts;
    objrun_pending pending;
    const uint32_t* run_end;
    int run_open;
} objrun_tally;

static inline void objrun_close(objrun_tally* tally, objrun_reason reason)
{
    if (!tally->run_open) return;
    tally->counts.ends[reason]++;
    tally->run_open = 0;
}

static inline void objrun_note_stop(objrun_tally* tally, objrun_reason reason, uint32_t header)
{
    if (reason == OBJRUN_METHOD) tally->counts.stop_method[(header >> 2) & (OBJRUN_METHODS - 1u)]++;
}

/* One header of an offer kind, with `serial` the engine's draw serial. Matches the object there and keeps it until
 * the draw it makes is judged. Returns 1 when an object is now pending. */
static inline int objrun_offer(objrun_tally* tally, const uint32_t* be_words, uint32_t n_words, int source,
                               uint32_t serial)
{
    objrun_pending* pending = &tally->pending;
    if (pending->start) {
        if (serial == pending->serial && be_words >= pending->start && be_words < pending->end) return 0;
        tally->counts.unjudged++;
        objrun_close(tally, OBJRUN_METHOD);
        pending->start = NULL;
    }
    if (tally->run_open && be_words != tally->run_end) {
        tally->counts.gaps++;
        objrun_close(tally, OBJRUN_METHOD);
    }
    if (!tally->run_open) tally->counts.offers[source]++;
    objrun_match match;
    const objrun_reason reason = objrun_match_object(be_words, n_words, &match);
    if (reason != OBJRUN_OK) {
        objrun_note_stop(tally, reason, match.stop);
        if (tally->run_open) objrun_close(tally, reason);
        else tally->counts.refused[reason]++;
        return 0;
    }
    objrun_match next;
    pending->start = be_words;
    pending->end = be_words + match.words;
    pending->batch_hash = match.batch_hash;
    pending->batch_words = match.batch_words;
    pending->serial = serial;
    pending->source = source;
    pending->after = objrun_match_object(pending->end, n_words - match.words, &next);
    pending->after_stop = next.stop;
    return 1;
}

/* The pending object's draw has been judged. */
static inline void objrun_settle(objrun_tally* tally, objrun_reason verdict, int pass)
{
    objrun_pending* pending = &tally->pending;
    if (!pending->start) return;
    const int source = pending->source;
    tally->counts.matched[source][pass]++;
    if (verdict == OBJRUN_OK) {
        tally->counts.takeable[source][pass]++;
        if (!tally->run_open) { tally->counts.runs[source][pass]++; tally->run_open = 1; }
        tally->run_end = pending->end;
        if (pending->after != OBJRUN_OK) {
            objrun_note_stop(tally, pending->after, pending->after_stop);
            objrun_close(tally, pending->after);
        }
    } else if (tally->run_open) objrun_close(tally, verdict);
    else tally->counts.refused[verdict]++;
    pending->start = NULL;
}

#endif
