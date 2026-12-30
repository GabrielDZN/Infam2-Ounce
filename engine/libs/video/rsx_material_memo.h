/*
 * PS3_RSX_MATERIAL_MEMO: the key, the table, the validity and store rules and the comparison of a whole draw's
 * textures and pipeline, kept for the frame. No engine state: testable on the host.
 */
#ifndef PS3RECOMP_RSX_MATERIAL_MEMO_H
#define PS3RECOMP_RSX_MATERIAL_MEMO_H

#include <stdint.h>
#include <string.h>

#include "rsx_dispatch.h"
#include "rsx_draw_engine.h"

#define MM_SETS      256u
#define MM_WAYS      4u
#define MM_KEY_WORDS 448u
#define MM_KNOBS     20u
#define MM_UNITS     (RSX_BE_MAX_TEXTURES + RSX_BE_MAX_VERTEX_TEXTURES)
#define MM_SEEN      4096u

_Static_assert(sizeof(rsx_dsp_texture) == 16u * sizeof(uint32_t), "a fragment unit's register words changed");
_Static_assert(sizeof(rsx_dsp_vertex_texture) == 15u * sizeof(uint32_t), "a vertex unit's register words changed");
_Static_assert(sizeof(rsx_be_render_state) % sizeof(uint32_t) == 0, "the render state is hashed as words");

typedef struct mm_key {
    uint64_t hash, material;             /* the whole key; the key without its programs */
    uint32_t n_words;
    uint32_t words[MM_KEY_WORDS];
} mm_key;

/* A program pair by content, never by the slot it is loaded in: what the pipeline is keyed on, and what the
 * fragment program's analyses said, so that two programs the structural hash cannot tell apart still differ here.
 * Inline constant values are left out: they are no part of the pipeline and a hit takes them from the current
 * program. All zero when there is no resident pair. */
typedef struct mm_programs {
    uint64_t vp_hash, fp_structural;
    uint32_t vp_instrs, fp_texture_mask, fp_sampled_units, fp_gamma_units, fp_expand_units, fp_constants;
} mm_programs;

#define MM_PROGRAM_WORDS ((uint32_t)(sizeof(mm_programs) / sizeof(uint32_t)))
_Static_assert(sizeof(mm_programs) == 10u * sizeof(uint32_t), "the program identity is hashed as words, unpadded");

typedef struct mm_key_inputs {
    mm_programs programs;
    uint32_t unit_mask;                  /* units whose registers are keyed: enabled, and read or sampled */
    const rsx_dsp_texture* units;        /* all of them */
    uint32_t vtex_mask;
    const rsx_dsp_vertex_texture* vunits; /* all of them; only the masked ones are read */
    const rsx_be_render_state* rs;       /* zeroed before it was filled */
    const uint32_t* targets;
    uint32_t n_targets, zslot, colour_format;
    uint32_t layout_mask, layout_stride, layout_count, topology;
    const uint8_t* layout_attrs;
    const uint32_t* pipe_registers;
    uint32_t n_pipe_registers;
    uint32_t depth_bounds_enable;
    uint32_t cube_volume_units;          /* cube units, and volume units << 16, over every enabled unit */
} mm_key_inputs;

static inline void mm_key_add(mm_key* key, const void* source, uint32_t n_words)
{
    if (key->n_words + n_words > MM_KEY_WORDS) { key->n_words = MM_KEY_WORDS + 1u; return; }
    memcpy(key->words + key->n_words, source, (size_t)n_words * sizeof(uint32_t));
    key->n_words += n_words;
}

static inline void mm_key_word(mm_key* key, uint32_t word) { mm_key_add(key, &word, 1u); }

static inline uint64_t mm_hash(const uint32_t* words, uint32_t n_words)
{
    uint64_t hash = 0x9E3779B97F4A7C15ull ^ n_words;
    uint32_t i = 0;
    for (; i + 2u <= n_words; i += 2u) {
        uint64_t pair;
        memcpy(&pair, words + i, sizeof pair);
        hash = (hash ^ pair) * 0xC2B2AE3D27D4EB4Full;
        hash ^= hash >> 31;
    }
    if (i < n_words) hash = (hash ^ words[i]) * 0x165667B19E3779F9ull;
    return hash ^ (hash >> 29);
}

/* 0 when the inputs do not fit a key: such a draw is neither looked up nor stored. */
static inline int mm_key_build(mm_key* key, const mm_key_inputs* in)
{
    key->n_words = 0;
    mm_key_add(key, &in->programs, MM_PROGRAM_WORDS);
    mm_key_word(key, in->unit_mask);
    for (uint32_t u = 0; u < RSX_BE_MAX_TEXTURES; u++)
        if (in->unit_mask >> u & 1u) mm_key_add(key, &in->units[u].offset, 15u);
    mm_key_word(key, in->vtex_mask);
    for (uint32_t u = 0; u < RSX_BE_MAX_VERTEX_TEXTURES; u++)
        if (in->vtex_mask >> u & 1u) mm_key_add(key, &in->vunits[u], 15u);
    mm_key_add(key, in->rs, (uint32_t)(sizeof *in->rs / sizeof(uint32_t)));
    mm_key_word(key, in->n_targets);
    mm_key_add(key, in->targets, in->n_targets);
    mm_key_word(key, in->zslot);
    mm_key_word(key, in->colour_format);
    mm_key_word(key, in->layout_mask);
    mm_key_word(key, in->layout_stride);
    mm_key_word(key, in->layout_count);
    for (uint32_t i = 0; i < in->layout_count; i++) mm_key_word(key, in->layout_attrs[i]);
    mm_key_word(key, in->topology);
    mm_key_add(key, in->pipe_registers, in->n_pipe_registers);
    mm_key_word(key, in->depth_bounds_enable);
    mm_key_word(key, in->cube_volume_units);
    if (key->n_words > MM_KEY_WORDS) return 0;
    key->material = mm_hash(key->words + MM_PROGRAM_WORDS, key->n_words - MM_PROGRAM_WORDS);
    key->hash = mm_hash(key->words, MM_PROGRAM_WORDS) ^ (key->material * 0x9DDFEA08EB382D69ull);
    return 1;
}

/* ---- validity ------------------------------------------------------------ */

typedef struct mm_validity {
    uint32_t frame, environment_serial, texture_generation, surface_generation, zdepth_generation, event, icon_generation;
    int knobs[MM_KNOBS];
} mm_validity;

typedef enum mm_outcome {
    MM_HIT = 0,
    MM_MISS_NEW,                         /* this material was never stored */
    MM_MISS_NEW_PROGRAM,                 /* stored before, with other program content only */
    MM_MISS_FRAME,
    MM_MISS_TEXTURE_GENERATION,
    MM_MISS_TARGET_GENERATION,
    MM_MISS_EVENT,
    MM_MISS_COLLISION,                   /* stored this frame and pushed out of the table */
    MM_MISS_ENVIRONMENT,
    MM_MISS_UNIT,
    MM_OUTCOMES
} mm_outcome;

static inline mm_outcome mm_validity_outcome(const mm_validity* stored, const mm_validity* now)
{
    if (stored->frame != now->frame) return MM_MISS_FRAME;
    if (stored->texture_generation != now->texture_generation) return MM_MISS_TEXTURE_GENERATION;
    if (stored->surface_generation != now->surface_generation || stored->zdepth_generation != now->zdepth_generation)
        return MM_MISS_TARGET_GENERATION;
    if (stored->event != now->event) return MM_MISS_EVENT;
    if (stored->environment_serial != now->environment_serial || stored->icon_generation != now->icon_generation ||
        memcmp(stored->knobs, now->knobs, sizeof stored->knobs))
        return MM_MISS_ENVIRONMENT;
    return MM_HIT;
}

/* ---- value and table ----------------------------------------------------- */

typedef struct mm_unit {
    uint32_t cache_entry, handle, levels;
} mm_unit;

/* Where the programs were loaded: no part of the key, kept to tell a hit that a key by slot would have missed. */
typedef struct mm_slots {
    const void* vp;
    const void* fp;
    uint32_t vp_gen;
} mm_slots;

typedef struct mm_value {
    uint32_t textures[RSX_BE_MAX_TEXTURES];
    rsx_be_sampler_desc samplers[RSX_BE_MAX_TEXTURES];
    uint32_t vtextures[RSX_BE_MAX_VERTEX_TEXTURES];
    rsx_be_sampler_desc vsamplers[RSX_BE_MAX_VERTEX_TEXTURES];
    uint32_t tex_mask, vtex_mask, pipeline, fbf_applied;
    const void* fp_constants;
    mm_slots loaded;
    uint32_t n_units;
    mm_unit units[MM_UNITS];             /* in the order the resolve touches the cache */
} mm_value;

typedef struct mm_entry {
    int used;
    mm_validity at;
    mm_key key;
    mm_value value;
} mm_entry;

typedef struct mm_table {
    mm_entry entry[MM_SETS][MM_WAYS];
    uint8_t next_way[MM_SETS];
    /* what was ever stored, direct mapped, only to name a miss */
    struct { uint64_t key; uint32_t frame; } stored[MM_SEEN];
    uint64_t materials[MM_SEEN];
} mm_table;

static inline int mm_key_equal(const mm_key* left, const mm_key* right)
{
    return left->hash == right->hash && left->n_words == right->n_words &&
           !memcmp(left->words, right->words, (size_t)left->n_words * sizeof(uint32_t));
}

static inline mm_entry* mm_find(mm_table* table, const mm_key* key)
{
    mm_entry* set = table->entry[key->hash % MM_SETS];
    for (uint32_t way = 0; way < MM_WAYS; way++)
        if (set[way].used && mm_key_equal(&set[way].key, key)) return &set[way];
    return NULL;
}

static inline mm_outcome mm_lookup(mm_table* table, const mm_key* key, const mm_validity* now, mm_entry** found)
{
    *found = NULL;
    mm_entry* entry = mm_find(table, key);
    if (entry) {
        const mm_outcome outcome = mm_validity_outcome(&entry->at, now);
        if (outcome == MM_HIT) *found = entry;
        return outcome;
    }
    if (table->stored[key->hash % MM_SEEN].key == key->hash)
        return table->stored[key->hash % MM_SEEN].frame == now->frame ? MM_MISS_COLLISION : MM_MISS_FRAME;
    return table->materials[key->material % MM_SEEN] == key->material ? MM_MISS_NEW_PROGRAM : MM_MISS_NEW;
}

/* Whether the programs are loaded where they were at this material's last use, and remembers where they are now. */
static inline int mm_same_slots(mm_entry* entry, const mm_slots* now)
{
    mm_slots* last = &entry->value.loaded;
    const int same = last->vp == now->vp && last->fp == now->fp && last->vp_gen == now->vp_gen;
    *last = *now;
    return same;
}

static inline void mm_store(mm_table* table, const mm_key* key, const mm_validity* now, const mm_value* value)
{
    mm_entry* target = mm_find(table, key);
    const uint32_t index = (uint32_t)(key->hash % MM_SETS);
    mm_entry* set = table->entry[index];
    for (uint32_t way = 0; !target && way < MM_WAYS; way++)
        if (!set[way].used || set[way].at.frame != now->frame) target = &set[way];
    if (!target) target = &set[table->next_way[index]++ % MM_WAYS];
    target->used = 1;
    target->at = *now;
    table->stored[key->hash % MM_SEEN].key = key->hash;
    table->stored[key->hash % MM_SEEN].frame = now->frame;
    table->materials[key->material % MM_SEEN] = key->material;
    target->key.hash = key->hash;
    target->key.material = key->material;
    target->key.n_words = key->n_words;
    memcpy(target->key.words, key->words, (size_t)key->n_words * sizeof(uint32_t));
    target->value = *value;
}

/* ---- store rules --------------------------------------------------------- */

typedef enum mm_refusal {
    MM_STORE_OK = 0,
    MM_REFUSED_PIPELINE_NONE,
    MM_REFUSED_PIPELINE_FIXED,
    MM_REFUSED_TEXTURES_MOVED,
    MM_REFUSED_DEPTH_BOUNDS,
    MM_REFUSED_FRAMEBUFFER_FETCH,
    MM_REFUSED_SHARES_TARGET,
    MM_REFUSED_GPU_EFFECT,
    MM_REFUSED_NOT_PLAIN,
    MM_REFUSED_TEXTURES_NOT_REUSABLE,
    MM_REFUSALS
} mm_refusal;

typedef struct mm_store_facts {
    int textures_reusable;               /* the delta engine's own judgement of this draw's textures */
    int every_unit_plain, unit_shares_target, unit_gpu_effect;
    int depth_bounds, framebuffer_fetch;
    int pipeline_none, pipeline_fixed, textures_moved;
} mm_store_facts;

static inline mm_refusal mm_store_refusal(const mm_store_facts* facts)
{
    if (facts->pipeline_none) return MM_REFUSED_PIPELINE_NONE;
    if (facts->pipeline_fixed) return MM_REFUSED_PIPELINE_FIXED;
    if (facts->textures_moved) return MM_REFUSED_TEXTURES_MOVED;
    if (facts->depth_bounds) return MM_REFUSED_DEPTH_BOUNDS;
    if (facts->framebuffer_fetch) return MM_REFUSED_FRAMEBUFFER_FETCH;
    if (facts->unit_shares_target) return MM_REFUSED_SHARES_TARGET;
    if (facts->unit_gpu_effect) return MM_REFUSED_GPU_EFFECT;
    if (!facts->every_unit_plain) return MM_REFUSED_NOT_PLAIN;
    if (!facts->textures_reusable) return MM_REFUSED_TEXTURES_NOT_REUSABLE;
    return MM_STORE_OK;
}

/* ---- comparison ---------------------------------------------------------- */

typedef enum mm_field {
    MM_FIELD_TEXTURES,
    MM_FIELD_SAMPLERS,
    MM_FIELD_TEXTURE_MASK,
    MM_FIELD_VERTEX_TEXTURES,
    MM_FIELD_VERTEX_SAMPLERS,
    MM_FIELD_VERTEX_TEXTURE_MASK,
    MM_FIELD_PIPELINE,
    MM_FIELD_FRAMEBUFFER_FETCH,
    MM_FIELD_FP_CONSTANTS,
    MM_FIELD_UNITS,
    MM_FIELD_USE_SERIAL,
    MM_FIELD_SIDE_FLAGS,
    MM_FIELDS
} mm_field;

/* current_constants: the constants block of the program loaded now, which is where a hit takes them from. */
static inline uint32_t mm_compare(const mm_value* memo, const mm_value* actual, const void* current_constants)
{
    uint32_t differ = 0;
#define MM_DIFFERS(field, condition) do { if (condition) differ |= 1u << (field); } while (0)
    MM_DIFFERS(MM_FIELD_TEXTURES, memcmp(memo->textures, actual->textures, sizeof memo->textures));
    MM_DIFFERS(MM_FIELD_SAMPLERS, memcmp(memo->samplers, actual->samplers, sizeof memo->samplers));
    MM_DIFFERS(MM_FIELD_TEXTURE_MASK, memo->tex_mask != actual->tex_mask);
    MM_DIFFERS(MM_FIELD_VERTEX_TEXTURES, memcmp(memo->vtextures, actual->vtextures, sizeof memo->vtextures));
    MM_DIFFERS(MM_FIELD_VERTEX_SAMPLERS, memcmp(memo->vsamplers, actual->vsamplers, sizeof memo->vsamplers));
    MM_DIFFERS(MM_FIELD_VERTEX_TEXTURE_MASK, memo->vtex_mask != actual->vtex_mask);
    MM_DIFFERS(MM_FIELD_PIPELINE, memo->pipeline != actual->pipeline);
    MM_DIFFERS(MM_FIELD_FRAMEBUFFER_FETCH, memo->fbf_applied != actual->fbf_applied);
    MM_DIFFERS(MM_FIELD_FP_CONSTANTS, actual->fp_constants != current_constants);
    MM_DIFFERS(MM_FIELD_UNITS, memo->n_units != actual->n_units ||
                              memcmp(memo->units, actual->units, (size_t)memo->n_units * sizeof memo->units[0]));
#undef MM_DIFFERS
    return differ;
}

/* A hit would raise the use serial once per unit, in order. last_use[i] is what the resolve left on unit i's cache
 * entry; units that share an entry leave the later one's serial. */
static inline int mm_use_serials_match(const mm_value* memo, uint32_t before, uint32_t after, const uint32_t* last_use)
{
    if (after - before != memo->n_units) return 0;
    for (uint32_t i = 0; i < memo->n_units; i++) {
        uint32_t last = i;
        for (uint32_t j = i + 1u; j < memo->n_units; j++)
            if (memo->units[j].cache_entry == memo->units[i].cache_entry) last = j;
        if (last_use[i] != before + 1u + last) return 0;
    }
    return 1;
}

typedef struct mm_counts {
    uint64_t lookups, registers_changed, registers_changed_hits, registers_changed_collisions;
    uint64_t same_slot_hits, registers_changed_same_slot_hits;
    uint64_t outcome[MM_OUTCOMES];
    uint64_t stores, refused[MM_REFUSALS];
    uint64_t differences[MM_FIELDS];
    uint64_t unkeyable;
} mm_counts;

#endif
