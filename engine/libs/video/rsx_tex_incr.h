/*
 * (texincr) PS3RECOMP_ENG_TEX_INCR: a per-frame memo of what a texture unit's registers resolved to.
 *
 * The memo is keyed on the fifteen register words of a unit that its resolve reads (every word of rsx_dsp_texture but `enabled`),
 * and not on the unit's number: the resolve of a guest texture reads nothing but those words, the cache and the environment, so a
 * unit that is given the registers another unit resolved earlier in the frame gets the same handle, cache entry and sampler. What it
 * holds is the result of a full resolve; an entry is served while the environment is the one it was made in.
 *
 * The environment is captured once a draw. Any difference from the draw before starts a new epoch, which ends every entry at once
 * (an entry is live only in the epoch that wrote it, so nothing is ever cleared). The frame number is part of the environment: the
 * first touch of a texture in a frame must always reach the cache's freshness checks, so no entry outlives its frame. Only
 * guest-texture results are stored (never a render-target view, depth copy, framebuffer fetch or GPU effect output): those depend on
 * state that moves with every draw.
 *
 * Two things move inside a draw or a frame and are checked by the engine for every unit, beside the environment: the texture
 * generation (a miss earlier in the draw inserts, evicts or drops cache entries) and the cache entry the memo entry points at (still
 * the same texture, and checked this frame: a texture-pack reload marks entries unchecked without a new frame).
 *
 * The table is open-addressed with a short probe window. A key that finds no free slot in its window replaces the entry at the end of
 * the window; a lost entry costs one full resolve, never a wrong result.
 */
#ifndef PS3RECOMP_RSX_TEX_INCR_H
#define PS3RECOMP_RSX_TEX_INCR_H

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#include "rsx_dispatch.h"
#include "rsx_draw_engine.h"

typedef enum texincr_mode {
    TEXINCR_OFF = 0,
    TEXINCR_ON = 1,
    TEXINCR_VERIFY = 2
} texincr_mode;

#define TEXINCR_UNITS          RSX_BE_MAX_TEXTURES
#define TEXINCR_REPORT_FRAMES  600u
#define TEXINCR_REASON_NONE    "none"
#define TEXINCR_TABLE_ENTRIES  1024u
#define TEXINCR_TABLE_MINIMUM  8u
#define TEXINCR_PROBES         4u
#define TEXINCR_KEY_WORDS      15u
#define TEXINCR_KEY_QWORDS     8u
#define TEXINCR_HINTS          2048u

typedef struct texincr_environment {
    u32 frame;
    u32 texture_generation;
    u32 surface_generation;
    u32 zdepth_generation;
    u32 cube_guest;
    u32 ssao_half_width;
    u32 ssao_half_height;
} texincr_environment;

/* What a full resolve of a unit's registers ended on. */
typedef struct texincr_result {
    u32 handle;
    u32 cache_entry;
    rsx_be_sampler_desc sampler;
} texincr_result;

/* The registers a resolve reads, as eight 64-bit words (the last holds one 32-bit word), and their hash. */
typedef struct texincr_key {
    u64 qword[TEXINCR_KEY_QWORDS];
    u32 hash;
} texincr_key;

typedef struct texincr_entry {
    u32 epoch;
    u32 hash;
    u64 qword[TEXINCR_KEY_QWORDS];
    texincr_result result;
} texincr_entry;

typedef struct texincr_counters {
    u64 draws, reused, misses, ineligible, inserts, collisions, evictions, mismatched_units;
    u32 first_mismatch_unit;
    const char* first_mismatch_reason;
} texincr_counters;

typedef struct texincr_state {
    texincr_mode mode;
    texincr_environment environment;
    u32 environment_serial;
    u32 last_report_frame;
    u32 predicted_units;
    u32 table_mask;
    int key_ready;
    texincr_key key;
    texincr_result predicted[TEXINCR_UNITS];
    texincr_counters counters;
    texincr_entry table[TEXINCR_TABLE_ENTRIES];
    texincr_mode hint_mode;
    u64 hint_hits, hint_errors;
    u16 hint[TEXINCR_HINTS];
} texincr_state;

_Static_assert(TEXINCR_TABLE_ENTRIES < 65536u && TEXINCR_HINTS > 0u && !(TEXINCR_HINTS & (TEXINCR_HINTS-1u)),
               "hint index must fit and the hint table must be a power of two");
_Static_assert(TEXINCR_UNITS <= 8u * sizeof(((texincr_state*)0)->predicted_units), "predicted_units holds one bit per unit");
_Static_assert((TEXINCR_TABLE_ENTRIES & (TEXINCR_TABLE_ENTRIES - 1u)) == 0 && TEXINCR_TABLE_MINIMUM <= TEXINCR_TABLE_ENTRIES &&
               (TEXINCR_TABLE_MINIMUM & (TEXINCR_TABLE_MINIMUM - 1u)) == 0, "the table's size is a power of two");
_Static_assert(TEXINCR_PROBES <= TEXINCR_TABLE_MINIMUM, "a probe window must fit the smallest table");
_Static_assert(TEXINCR_KEY_WORDS * sizeof(u32) <= TEXINCR_KEY_QWORDS * sizeof(u64) &&
               (TEXINCR_KEY_WORDS + 1u) * sizeof(u32) > (TEXINCR_KEY_QWORDS - 1u) * sizeof(u64),
               "the key's 64-bit words are the fifteen register words and nothing else");
_Static_assert(sizeof(rsx_dsp_texture) == (TEXINCR_KEY_WORDS + 1u) * sizeof(u32),
               "a register word was added: the key must hold it");
_Static_assert(offsetof(rsx_dsp_texture, enabled) == 0 && offsetof(rsx_dsp_texture, offset) == sizeof(u32) &&
               offsetof(rsx_dsp_texture, border_color) == TEXINCR_KEY_WORDS * sizeof(u32),
               "the key is every register word after `enabled`, as one run of memory");

#define TEXINCR_MIX_A 0x9E3779B97F4A7C15ull
#define TEXINCR_MIX_B 0xC2B2AE3D27D4EB4Full
#define TEXINCR_MIX_C 0x165667B19E3779F9ull
#define TEXINCR_MIX_D 0x27D4EB2F165667C5ull

static inline u64 texincr_fold(u64 left, u64 right)
{
#ifdef __SIZEOF_INT128__
    const unsigned __int128 product = (unsigned __int128)left * right;
    return (u64)product ^ (u64)(product >> 64);
#else
    const u64 mixed = (left ^ (left >> 29)) * (right | 1u);
    return mixed ^ (mixed >> 32);
#endif
}

/* The enabled word is not part of the key: a disabled unit never reaches the memo. */
static inline void texincr_make_key(texincr_key* key, const rsx_dsp_texture* registers)
{
    key->qword[TEXINCR_KEY_QWORDS - 1u] = 0;
    memcpy(key->qword, &registers->offset, TEXINCR_KEY_WORDS * sizeof(u32));
    const u64 first = texincr_fold(key->qword[0] ^ TEXINCR_MIX_A, key->qword[1] ^ TEXINCR_MIX_B);
    const u64 second = texincr_fold(key->qword[2] ^ TEXINCR_MIX_C, key->qword[3] ^ TEXINCR_MIX_D);
    const u64 third = texincr_fold(key->qword[4] ^ TEXINCR_MIX_B, key->qword[5] ^ TEXINCR_MIX_A);
    const u64 fourth = texincr_fold(key->qword[6] ^ TEXINCR_MIX_D, key->qword[7] ^ TEXINCR_MIX_C);
    const u64 mixed = texincr_fold(first ^ third ^ TEXINCR_MIX_A, second ^ fourth ^ TEXINCR_MIX_C);
    key->hash = (u32)(mixed ^ (mixed >> 32));
}

static inline int texincr_key_equal(const u64* left, const u64* right)
{
    return ((left[0] ^ right[0]) | (left[1] ^ right[1]) | (left[2] ^ right[2]) | (left[3] ^ right[3]) |
            (left[4] ^ right[4]) | (left[5] ^ right[5]) | (left[6] ^ right[6]) | (left[7] ^ right[7])) == 0;
}

/* The size is a power of two between the minimum and TEXINCR_TABLE_ENTRIES; anything else is rounded down into that range. */
static inline void texincr_set_table_size(texincr_state* state, u32 entries)
{
    u32 size = TEXINCR_TABLE_MINIMUM;
    while (size < TEXINCR_TABLE_ENTRIES && (size << 1) <= entries) size <<= 1;
    state->table_mask = size - 1u;
    memset(state->hint, 0, sizeof state->hint);
}

static inline void texincr_begin_draw(texincr_state* state, const texincr_environment* environment)
{
    if (!state->environment_serial || memcmp(&state->environment, environment, sizeof *environment) != 0) {
        state->environment = *environment;
        if (++state->environment_serial == 0) {
            memset(state->table, 0, sizeof state->table);
            state->environment_serial = 1;
        }
    }
    state->predicted_units = 0;
    state->counters.draws++;
}

/* The entry made in this environment for these registers, or NULL. */
static inline const texincr_entry* texincr_find(const texincr_state* state, const texincr_key* key)
{
    for (u32 probe = 0; probe < TEXINCR_PROBES; probe++) {
        const texincr_entry* entry = &state->table[(key->hash + probe) & state->table_mask];
        if (entry->epoch != state->environment_serial) return NULL;
        if (entry->hash == key->hash && texincr_key_equal(entry->qword, key->qword)) return entry;
    }
    return NULL;
}

/* A hint names an existing slot, never a saved result. Fold high bits so
 * page-aligned textures are spread across the table as well as small ones. */
static inline u32 texincr_hint_slot(u32 offset, u32 filter)
{
    const u32 page = (offset >> 6) ^ (offset >> 16) ^ (offset >> 25);
    /* Different sampler choices for one image should not replace each other. */
    const u32 choice = (filter ^ (filter >> 16)) * 0x9E3779B9u;
    return (page ^ (choice >> 16)) & (TEXINCR_HINTS-1u);
}

static inline u16 texincr_hint_tag(u32 epoch)
{
    /* Reserve the top bit so a zero-filled index never means slot zero. */
    return (u16)(0x8000u | (epoch * TEXINCR_TABLE_ENTRIES));
}

static inline int texincr_hint_equal(const texincr_entry* entry, const rsx_dsp_texture* registers)
{
#if defined(__aarch64__) && defined(__ARM_NEON)
    const u8* a = (const u8*)entry->qword;
    const u8* b = (const u8*)registers + offsetof(rsx_dsp_texture,offset);
    /* Overlap the last load by four bytes to stay inside the 60-byte key. */
    _Static_assert(TEXINCR_KEY_WORDS * sizeof(u32) == 60u, "expected a 60-byte key");
    const uint8x16_t d0 = veorq_u8(vld1q_u8(a), vld1q_u8(b));
    const uint8x16_t d1 = veorq_u8(vld1q_u8(a+16), vld1q_u8(b+16));
    const uint8x16_t d2 = veorq_u8(vld1q_u8(a+32), vld1q_u8(b+32));
    const uint8x16_t d3 = veorq_u8(vld1q_u8(a+44), vld1q_u8(b+44));
    return !vmaxvq_u8(vorrq_u8(vorrq_u8(d0,d1), vorrq_u8(d2,d3)));
#else
    return !memcmp(entry->qword, &registers->offset, TEXINCR_KEY_WORDS * sizeof(u32));
#endif
}

static inline const texincr_entry* texincr_hint_match(texincr_state* state, const rsx_dsp_texture* registers)
{
    const u32 slot = texincr_hint_slot(registers->offset, registers->filter);
    /* The spare bits let us decline most old hints before reading a cold
     * cache line. The full epoch below still decides, including at wrap. */
    const u32 index = state->hint[slot] ^ texincr_hint_tag(state->environment_serial);
    if (index > state->table_mask) return NULL;
    const texincr_entry* found = &state->table[index];
    if (found->epoch != state->environment_serial || !texincr_hint_equal(found, registers)) return NULL;
    state->hint_hits++;
    return found;
}

/* Made in this environment: the entry of the same key if there is one (the one the lookup found unusable), else the first free
 * slot of the window, else the last slot of it. */
static inline void texincr_store(texincr_state* state, const texincr_key* key, const texincr_result* result)
{
    texincr_counters* counters = &state->counters;
    texincr_entry* target = NULL;
    u32 probe = 0;
    for (; probe < TEXINCR_PROBES; probe++) {
        texincr_entry* entry = &state->table[(key->hash + probe) & state->table_mask];
        if (entry->epoch != state->environment_serial) { target = entry; break; }
        if (entry->hash == key->hash && texincr_key_equal(entry->qword, key->qword)) { target = entry; break; }
    }
    if (!target) {
        target = &state->table[(key->hash + TEXINCR_PROBES - 1u) & state->table_mask];
        counters->evictions++;
    }
    if (probe) counters->collisions++;
    counters->inserts++;
    target->epoch = state->environment_serial;
    target->hash = key->hash;
    memcpy(target->qword, key->qword, sizeof target->qword);
    target->result = *result;
    if (state->hint_mode) {
        u32 offset, filter;
        const size_t filter_byte = offsetof(rsx_dsp_texture, filter) - offsetof(rsx_dsp_texture, offset);
        memcpy(&offset, key->qword, sizeof offset);
        memcpy(&filter, (const u8*)key->qword + filter_byte, sizeof filter);
        const u32 index = (u32)(target - state->table);
        state->hint[texincr_hint_slot(offset, filter)] = (u16)(texincr_hint_tag(state->environment_serial) | index);
    }
}

static inline void texincr_note_mismatch(texincr_state* state, u32 unit, const char* reason)
{
    if (!state->counters.mismatched_units++) {
        state->counters.first_mismatch_unit = unit;
        state->counters.first_mismatch_reason = reason;
    }
}

static inline void texincr_format_report(char* text, size_t size, const texincr_state* state, u32 frame)
{
    const texincr_counters* counters = &state->counters;
    const u64 redone = counters->misses + counters->ineligible;
    int used = snprintf(text, size,
                        "[texincr] frame=%u draws=%llu units=%llu reused=%llu redone=%llu hit=%llu miss=%llu insert=%llu collision=%llu evict=%llu",
                        frame, (unsigned long long)counters->draws, (unsigned long long)(counters->reused + redone),
                        (unsigned long long)counters->reused, (unsigned long long)redone, (unsigned long long)counters->reused,
                        (unsigned long long)counters->misses, (unsigned long long)counters->inserts,
                        (unsigned long long)counters->collisions, (unsigned long long)counters->evictions);
    if (used < 0 || (size_t)used >= size) return;
    if (state->mode != TEXINCR_VERIFY) {
        snprintf(text + used, size - (size_t)used, " mismatched_units=n/a first_mismatch=n/a");
        return;
    }
    if (counters->mismatched_units)
        snprintf(text + used, size - (size_t)used, " mismatched_units=%llu first_mismatch=%u,%s",
                 (unsigned long long)counters->mismatched_units, counters->first_mismatch_unit,
                 counters->first_mismatch_reason);
    else
        snprintf(text + used, size - (size_t)used, " mismatched_units=0 first_mismatch=%s", TEXINCR_REASON_NONE);
}

#endif
