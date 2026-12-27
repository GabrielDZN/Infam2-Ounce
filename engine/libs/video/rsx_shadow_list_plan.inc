/*
 * Draws a decoded shadow list: which objects join an instanced group, which go
 * through the word path, and what the word path must see before and after.
 * Engine and backend are reached only through shadow_draw_hooks.
 */
#include <string.h>

#include "ps3emu/rsx_shadow_list.h"

enum {
    SHADOW_DRAW_GROUP_MAX = 64,
    SHADOW_DRAW_MESHES = 4096,
    SHADOW_DRAW_KEY_WORDS = RSX_SHADOW_MAX_STREAMS + 4,
};

/* Where a mesh lives in the persistent buffers. The includer defines shadow_proof: what `proven` needs to check it again. */
typedef struct {
    uint32_t vertex_buffer, index_buffer, stride, first_index, index_count;
    int32_t vertex_offset;
    shadow_proof proof;
} shadow_mesh;

typedef struct {
    uint64_t layout;
    uint32_t words[SHADOW_DRAW_KEY_WORDS];
} shadow_mesh_key;

typedef struct {
    shadow_mesh_key key;
    shadow_mesh mesh;
    bool used;
} shadow_mesh_entry;

typedef struct {
    shadow_mesh_entry entries[SHADOW_DRAW_MESHES];
} shadow_mesh_table;

/* Borrowed until group returns. Only word path draws learn entries and they
 * never run with a partially constructed group. The backend takes a value copy
 * of the draw fields, never the proof. */
typedef struct {
    const shadow_mesh* mesh;
    uint32_t first_instance, instances;
} shadow_command;

typedef struct {
    void* context;
    const uint32_t* registers; /* the live register file, indexed by method >> 2 */
    rsx_job204_burst burst;
    /* Sends spans [first, first + count) through the word path, which draws them. */
    void (*replay)(void* context, uint32_t first, uint32_t count);
    void (*events)(void* context, const rsx_shadow_events* events);
    /* After a word path draw: may later objects be batched against the state it left? */
    bool (*reusable)(void* context);
    uint64_t (*layout)(void* context);
    /* The proof the word path makes for every draw; false sends the object to the word path. */
    bool (*proven)(void* context, const rsx_shadow_draw* draw, const shadow_mesh* mesh);
    /* After a word path draw: where its mesh lives. false: do not remember it. */
    bool (*learn)(void* context, const rsx_shadow_draw* draw, shadow_mesh* mesh);
    /* Objects the next group may hold; 0 when there is no room. */
    uint32_t (*room)(void* context);
    /* `state` carries the polygon offset shared by the whole group. false: nothing was drawn. */
    bool (*group)(void* context, const rsx_shadow_draw* state, const uint32_t* const* matrices,
                  const shadow_command* commands, uint32_t command_count);
    bool can_rebind;
    bool two_way;
} shadow_draw_hooks;

typedef struct {
    uint32_t batched, instanced, groups, missed, no_room, bailed, alternate;
} shadow_draw_counters;

static shadow_mesh_key shadow_mesh_key_of(const rsx_shadow_draw* draw, uint64_t layout)
{
    shadow_mesh_key key = {.layout = layout};
    memcpy(key.words, draw->stream, sizeof draw->stream);
    key.words[RSX_SHADOW_MAX_STREAMS + 0] = draw->index_address;
    key.words[RSX_SHADOW_MAX_STREAMS + 1] = draw->index_format;
    key.words[RSX_SHADOW_MAX_STREAMS + 2] = draw->index_count;
    key.words[RSX_SHADOW_MAX_STREAMS + 3] = draw->vertex_format;
    return key;
}

static shadow_mesh_entry* shadow_mesh_slot(shadow_mesh_table* table, const shadow_mesh_key* key)
{
    uint64_t hash = key->layout;
    for (uint32_t i = 0; i < SHADOW_DRAW_KEY_WORDS; ++i) hash = (hash ^ key->words[i]) * 0x100000001B3ull;
    return &table->entries[(hash >> 32) % SHADOW_DRAW_MESHES];
}

static bool shadow_mesh_same_key(const shadow_mesh_key* a, const shadow_mesh_key* b)
{
    return a->layout == b->layout && !memcmp(a->words, b->words, sizeof a->words);
}

/* Paired mode partitions the original slots into disjoint sets of two. */
static shadow_mesh_entry* shadow_mesh_neighbour(shadow_mesh_table* table, const shadow_mesh_entry* entry)
{
    _Static_assert(SHADOW_DRAW_MESHES % 2 == 0, "mesh sets must have two slots");
    const uint32_t slot = (uint32_t)(entry - table->entries);
    return &table->entries[slot ^ 1u];
}

static bool shadow_mesh_matches(const shadow_mesh_entry* entry, const shadow_mesh_key* key)
{
    return entry->used && shadow_mesh_same_key(&entry->key, key);
}

static bool shadow_same_binding(const shadow_mesh* a, const shadow_mesh* b)
{
    return a->vertex_buffer == b->vertex_buffer && a->index_buffer == b->index_buffer && a->stride == b->stride;
}

typedef struct {
    const shadow_mesh* mesh;
    bool from_alternate, split;
} shadow_match;

static shadow_match shadow_mesh_find(shadow_mesh_table* table, const shadow_draw_hooks* hooks,
                                     const rsx_shadow_draw* draw, const shadow_mesh* first)
{
    const shadow_mesh_key key = shadow_mesh_key_of(draw, hooks->layout(hooks->context));
    const shadow_mesh_entry* entry = shadow_mesh_slot(table, &key);
    const bool from_alternate = !shadow_mesh_matches(entry, &key);
    if (from_alternate) {
        if (!hooks->two_way) return (shadow_match){0};
        entry = shadow_mesh_neighbour(table, entry);
        if (!shadow_mesh_matches(entry, &key)) return (shadow_match){0};
    }
    /* A different binding can close the preceding group. This object stays
     * pending and must pass a fresh lookup and proof in the next group. */
    if (first && !shadow_same_binding(first, &entry->mesh) &&
        (!hooks->can_rebind || first->stride != entry->mesh.stride))
        return (shadow_match){.split = true};
    if (!hooks->proven(hooks->context, draw, &entry->mesh)) return (shadow_match){0};
    return (shadow_match){.mesh = &entry->mesh, .from_alternate = from_alternate};
}

static void shadow_mesh_learn(shadow_mesh_table* table, const shadow_draw_hooks* hooks, const rsx_shadow_draw* draw)
{
    const shadow_mesh_key key = shadow_mesh_key_of(draw, hooks->layout(hooks->context));
    shadow_mesh_entry* entry = shadow_mesh_slot(table, &key);
    if (hooks->two_way && !shadow_mesh_matches(entry, &key)) {
        /* Update a matching neighbour even when a failed learn left a hole. */
        shadow_mesh_entry* other = shadow_mesh_neighbour(table, entry);
        if (shadow_mesh_matches(other, &key) || (entry->used && !other->used)) entry = other;
    }
    entry->used = hooks->learn(hooks->context, draw, &entry->mesh);
    entry->key = key;
}

/* The polygon offset and position format select pipeline and dynamic state, which only the word path sets. */
static bool shadow_same_state(const rsx_shadow_draw* a, const rsx_shadow_draw* b)
{
    return a->vertex_format == b->vertex_format && a->polygon_offset == b->polygon_offset &&
           a->polygon_factor == b->polygon_factor && a->polygon_units == b->polygon_units;
}

static bool shadow_same_mesh(const shadow_mesh* a, const shadow_mesh* b)
{
    return shadow_same_binding(a, b) && a->first_index == b->first_index && a->index_count == b->index_count &&
           a->vertex_offset == b->vertex_offset;
}

/* Brings registers and events to the state before `object`, then lets the word path draw the given spans. */
static void shadow_word_path(const rsx_shadow_list* list, const shadow_draw_hooks* hooks, uint32_t object,
                             uint32_t end_span)
{
    rsx_shadow_events events;
    rsx_shadow_list_registers(list, object, hooks->burst);
    if (rsx_shadow_list_events(list, object, &events)) hooks->events(hooks->context, &events);
    const uint32_t first = list->objects[object].begin_span;
    hooks->replay(hooks->context, first, end_span - first);
}

/*
 * The whole list is drawn when this returns. The first object always takes the
 * word path: it binds everything the groups then reuse.
 */
static void shadow_list_draw(const rsx_shadow_list* list, uint32_t span_count, shadow_mesh_table* table,
                             const shadow_draw_hooks* hooks, shadow_draw_counters* counters)
{
    const uint32_t count = list->object_count;
    rsx_shadow_draw today;
    hooks->replay(hooks->context, 0, list->objects[0].end_span + 1u);
    if (!hooks->reusable(hooks->context)) {
        const uint32_t done = list->objects[0].end_span + 1u;
        hooks->replay(hooks->context, done, span_count - done);
        ++counters->bailed;
        return;
    }
    rsx_shadow_list_resolve(list, 0, hooks->registers, &today);
    shadow_mesh_learn(table, hooks, &today);

    uint32_t object = 1, end = 0;
    while (object < count) {
        /* Capacity, binding and word-path splits do not change the immutable
         * range of equal encoded state. Live register checks still run below. */
        if (object >= end) end = rsx_shadow_list_group_end(list, object);
        const uint32_t room = hooks->room(hooks->context);
        const uint32_t limit = room < SHADOW_DRAW_GROUP_MAX ? room : SHADOW_DRAW_GROUP_MAX;
        const uint32_t* matrices[SHADOW_DRAW_GROUP_MAX];
        shadow_command commands[SHADOW_DRAW_GROUP_MAX];
        rsx_shadow_draw state;
        uint32_t held = 0, command_count = 0, alternate_objects = 0;
        bool word_path = !limit;
        counters->no_room += !limit;
        while (object < end && held < limit) {
            rsx_shadow_draw draw;
            rsx_shadow_list_resolve(list, object, hooks->registers, &draw);
            const shadow_match match = shadow_same_state(&draw, &today)
                ? shadow_mesh_find(table, hooks, &draw, command_count ? commands[0].mesh : NULL)
                : (shadow_match){0};
            if (match.split) break;
            const shadow_mesh* mesh = match.mesh;
            if (!mesh) {
                word_path = true;
                ++counters->missed;
                break;
            }
            if (command_count && shadow_same_mesh(commands[command_count - 1].mesh, mesh)) {
                ++commands[command_count - 1].instances;
                ++counters->instanced;
            } else {
                commands[command_count++] = (shadow_command){.mesh = mesh, .first_instance = held, .instances = 1};
            }
            alternate_objects += match.from_alternate;
            if (!held) state = draw;
            matrices[held++] = draw.matrix_be;
            ++object;
        }
        if (held) {
            if (!hooks->group(hooks->context, &state, matrices, commands, command_count)) {
                shadow_word_path(list, hooks, object - held, span_count);
                ++counters->bailed;
                return;
            }
            counters->batched += held;
            counters->alternate += alternate_objects;
            ++counters->groups;
        }
        if (!word_path) continue;
        shadow_word_path(list, hooks, object, list->objects[object].end_span + 1u);
        rsx_shadow_list_resolve(list, object, hooks->registers, &today);
        if (!hooks->reusable(hooks->context)) {
            const uint32_t done = list->objects[object].end_span + 1u;
            hooks->replay(hooks->context, done, span_count - done);
            ++counters->bailed;
            return;
        }
        shadow_mesh_learn(table, hooks, &today);
        ++object;
    }
    rsx_shadow_events events;
    rsx_shadow_list_registers(list, count, hooks->burst);
    if (rsx_shadow_list_events(list, count, &events)) hooks->events(hooks->context, &events);
}
