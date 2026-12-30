/* Draws lists twice, word by word and through shadow_list_draw over a fake backend, and compares what was drawn. */
#include <stdint.h>

typedef struct {
    uint32_t generation;
} shadow_proof;

#include "ps3emu/rsx_shadow_list.h"

static unsigned range_scans, proof_checks;
static uint32_t count_run(const rsx_shadow_list* decoded, uint32_t at)
{
    ++range_scans;
    return rsx_shadow_list_group_end(decoded, at);
}

#define rsx_shadow_list_group_end count_run
#include "rsx_shadow_list_plan.inc"
#undef rsx_shadow_list_group_end
#include "rsx_draw_engine.h"
#include "rsx_shadow_packet.inc"

#include <stdio.h>
#include <stdlib.h>

enum {
    REGISTERS = 0x2000 / 4,
    MAX_OBJECTS = 1024,
    MAX_WORDS = 16384,
    MAX_SPANS = 8192,
    MAX_MESHES = 1 << 16,
    UNLIMITED = 1 << 20,
};

static int failures;
#define CHECK(condition, ...)                                            \
    do {                                                                 \
        if (!(condition) && failures++ < 12) {                           \
            fprintf(stderr, "FAIL line %d: ", __LINE__);                 \
            fprintf(stderr, __VA_ARGS__);                                \
            fputc('\n', stderr);                                         \
        }                                                                \
    } while (0)

typedef struct {
    uint32_t mesh, version, matrix[16], offset, factor, units;
} drawn;

typedef struct {
    uint32_t regs[REGISTERS], matrix[16];
    uint32_t begin_end, index_batch, primitive, indices;
    drawn draws[MAX_OBJECTS];
    uint32_t draw_count;
} machine;

/* A mesh is the raw words that select it; its version stands for the guest bytes behind them. */
static struct {
    uint32_t words[SHADOW_DRAW_KEY_WORDS], version;
} meshes[MAX_MESHES];
static uint32_t mesh_count, buffer_epoch;

static machine by_word, by_list, *target;
static uint32_t words[MAX_WORDS];
static rsx_shadow_span spans[MAX_SPANS];
static uint32_t word_count, span_count;
static rsx_shadow_object objects[MAX_OBJECTS];
static rsx_shadow_list list;
static shadow_mesh_table table;
static shadow_draw_counters counters;
static uint32_t group_room, reusable_left, last_word_mesh;
static bool can_rebind, vary_stride, vary_index, decline_group, decline_learn, use_two_way;
static uint32_t changes, spanning;

static uint32_t mesh_of(const machine* m)
{
    uint32_t key[SHADOW_DRAW_KEY_WORDS] = {0};
    for (uint32_t k = 0; k < list.stream_count; ++k) key[k] = m->regs[list.stream_method[k] >> 2];
    key[4] = m->regs[0x181C >> 2];
    key[5] = m->regs[0x1820 >> 2];
    key[6] = m->indices;
    key[7] = m->regs[0x1740 >> 2];
    for (uint32_t i = 0; i < mesh_count; ++i)
        if (!memcmp(meshes[i].words, key, sizeof key)) return i;
    if (mesh_count == MAX_MESHES) exit(2);
    memcpy(meshes[mesh_count].words, key, sizeof key);
    return mesh_count++;
}

static void write_method(machine* m, uint32_t method, uint32_t value)
{
    if (method == 0x1808) {
        m->begin_end = value;
        if (value) {
            m->primitive = value;
            m->indices = 0;
        } else {
            drawn* d = &m->draws[m->draw_count++];
            last_word_mesh = mesh_of(m);
            *d = (drawn){.mesh = last_word_mesh, .version = meshes[last_word_mesh].version,
                         .offset = m->regs[0x0A68 >> 2], .factor = m->regs[0x0A78 >> 2], .units = m->regs[0x0A7C >> 2]};
            memcpy(d->matrix, m->matrix, sizeof d->matrix);
        }
    } else if (method == 0x1824) {
        m->index_batch = value;
        m->indices += (value >> 24) + 1u;
    } else {
        m->regs[method >> 2] = value;
    }
}

static void burst_into(uint32_t method, int increment, const uint32_t* be_words, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t value = __builtin_bswap32(be_words[i]);
        if (method == 0x1EFC) {
            if (i) target->matrix[i - 1] = value;
        } else {
            write_method(target, method + (increment ? 4u * i : 0u), value);
        }
    }
}

static void replay(void* context, uint32_t first, uint32_t count)
{
    (void)context;
    for (uint32_t i = first; i < first + count; ++i)
        burst_into(spans[i].method_and_increment & ~1u, spans[i].method_and_increment & 1u, words + spans[i].words,
                   spans[i].count);
}

static void set_events(void* context, const rsx_shadow_events* events)
{
    (void)context;
    target->begin_end = events->begin_end_register;
    target->index_batch = events->index_batch_register;
    target->primitive = events->current_primitive;
}

static bool reusable(void* context)
{
    (void)context;
    return reusable_left-- > 0;
}

static uint64_t layout(void* context)
{
    (void)context;
    return 7;
}

static uint32_t generation_of(uint32_t mesh)
{
    return (buffer_epoch << 16) | meshes[mesh].version;
}

/* The fake cache: vertex_offset names the mesh, the buffers follow from it, so meshes land in several buffers. */
static bool learn(void* context, const rsx_shadow_draw* draw, shadow_mesh* out)
{
    (void)context;
    if (decline_learn) return false;
    const uint32_t mesh = last_word_mesh;
    *out = (shadow_mesh){.vertex_buffer = 1 + (mesh / 3) % 3, .index_buffer = 9, .stride = 12, .first_index = mesh * 4,
                         .index_count = draw->index_count, .vertex_offset = (int32_t)mesh,
                         .proof = {generation_of(mesh)}};
    if (vary_index) out->index_buffer = 9 + mesh % 2;
    if (vary_stride && mesh % 3 == 2) out->stride = 16;
    return true;
}

static bool proven(void* context, const rsx_shadow_draw* draw, const shadow_mesh* mesh)
{
    (void)context;
    (void)draw;
    ++proof_checks;
    return mesh->proof.generation == generation_of((uint32_t)mesh->vertex_offset);
}

static uint32_t room(void* context)
{
    (void)context;
    return group_room;
}

static bool group(void* context, const rsx_shadow_draw* state, const uint32_t* const* matrices,
                  const shadow_command* commands, uint32_t command_count)
{
    (void)context;
    if (decline_group) return false;
    unsigned before = changes;
    shadow_packet storage;
    const rsx_be_shadow_group packed = shadow_make_group(&storage, matrices, commands, command_count);
    CHECK(packed.draw_count == command_count && packed.matrices == matrices, "wrong command projection");
    if (packed.draw_count != command_count || !packed.draws) return false;
    unsigned next = 0, v = packed.vertex_buffer, b = packed.index_buffer, held = 0;
    for (uint32_t c = 0; c < command_count; ++c) {
        const shadow_command* command = &commands[c];
        if (next < packed.change_count && packed.changes[next].first_draw == c) {
            v = packed.changes[next].vertex_buffer;
            b = packed.changes[next].index_buffer;
            ++next;
        }
        const rsx_be_shadow_draw* packet = &packed.draws[c];
        CHECK(v + 1 == command->mesh->vertex_buffer && b + 1 == command->mesh->index_buffer,
              "bound chunks differ at command %u", c);
        CHECK(packet->first_instance == held && packet->instances == command->instances &&
              packet->index_count == command->mesh->index_count && packet->first_index == command->mesh->first_index &&
              packet->vertex_offset == command->mesh->vertex_offset, "ordered draw mismatch at command %u", c);
        /* Fail a corrupt base before the reference driver can read past matrices. */
        if (command->first_instance != held || command->instances > packed.instances - held) {
            CHECK(false, "bad instance bounds at command %u", c);
            exit(1);
        }
        held += command->instances;
        CHECK(command->mesh->stride == commands[0].mesh->stride, "group crosses a stride change");
        if (c && (command->mesh->vertex_buffer != commands[c-1].mesh->vertex_buffer ||
                  command->mesh->index_buffer != commands[c-1].mesh->index_buffer)) {
            CHECK(can_rebind, "backend cannot change buffers here");
            ++changes;
        }
        for (uint32_t i = 0; i < command->instances; ++i) {
            uint32_t mesh = (uint32_t)command->mesh->vertex_offset;
            if (!can_rebind && !shadow_same_binding(command->mesh, commands[0].mesh)) mesh = UINT32_MAX;
            CHECK(mesh == UINT32_MAX || command->mesh->proof.generation == generation_of(mesh), "released or changed mesh drawn");
            drawn* d = &target->draws[target->draw_count++];
            *d = (drawn){.mesh = mesh, .version = command->mesh->proof.generation & 0xFFFF, .offset = state->polygon_offset,
                         .factor = state->polygon_factor, .units = state->polygon_units};
            for (uint32_t w = 0; w < 16; ++w)
                d->matrix[w] = __builtin_bswap32(matrices[command->first_instance + i][w]);
        }
    }
    spanning += changes > before;
    CHECK(held == packed.instances && next == packed.change_count && next == changes - before, "lost or extra binding change");
    return true;
}

/* Both machines keep their state from list to list, as the renderer does. */
static bool run_list(const char* what)
{
    list.objects = objects;
    list.capacity = MAX_OBJECTS;
    if (!rsx_shadow_list_decode(words, word_count, spans, span_count, &list)) return false;
    const shadow_draw_hooks hooks = {.registers = by_list.regs, .burst = burst_into, .replay = replay,
                                     .events = set_events, .reusable = reusable, .layout = layout, .proven = proven,
                                     .learn = learn, .room = room, .group = group, .can_rebind = can_rebind,
                                     .two_way = use_two_way};
    by_word.draw_count = by_list.draw_count = 0;
    target = &by_word;
    replay(NULL, 0, span_count);
    target = &by_list;
    shadow_list_draw(&list, span_count, &table, &hooks, &counters);
    CHECK(by_list.draw_count == by_word.draw_count, "%s: %u draws, want %u", what, by_list.draw_count,
          by_word.draw_count);
    for (uint32_t i = 0; i < by_word.draw_count && i < by_list.draw_count; ++i)
        CHECK(!memcmp(&by_list.draws[i], &by_word.draws[i], sizeof(drawn)), "%s: draw %u differs (mesh %u want %u)", what,
              i, by_list.draws[i].mesh, by_word.draws[i].mesh);
    CHECK(!memcmp(by_list.regs, by_word.regs, sizeof by_word.regs), "%s: final registers differ", what);
    CHECK(!memcmp(by_list.matrix, by_word.matrix, sizeof by_word.matrix), "%s: final constant rows differ", what);
    CHECK(by_list.begin_end == by_word.begin_end && by_list.index_batch == by_word.index_batch &&
              by_list.primitive == by_word.primitive, "%s: final events differ", what);
    return true;
}

/* ---- synthetic lists ---- */

static void emit(uint32_t method, bool increment, const uint32_t* values, uint32_t count)
{
    spans[span_count++] = (rsx_shadow_span){(uint16_t)word_count, (uint16_t)(method | increment), (uint16_t)count};
    for (uint32_t i = 0; i < count; ++i) words[word_count++] = __builtin_bswap32(values[i]);
}

static void emit_one(uint32_t method, uint32_t value)
{
    emit(method, true, &value, 1);
}

typedef struct {
    uint32_t mesh, matrix_seed;
    int polygon_offset; /* -1: not written */
    uint32_t format;    /* 0: not written */
    uint32_t other_indices; /* same vertices, another index buffer */
} item;

static void build(const item* items, uint32_t n)
{
    word_count = span_count = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t matrix[17] = {RSX_SHADOW_MATRIX_ROW};
        for (uint32_t w = 1; w < 17; ++w) matrix[w] = items[i].matrix_seed * 31u + w;
        emit(0x1EFC, true, matrix, 17);
        if (items[i].polygon_offset >= 0) {
            const uint32_t depth[2] = {(uint32_t)items[i].polygon_offset * 5u, 3};
            emit_one(0x0A68, (uint32_t)items[i].polygon_offset);
            emit(0x0A78, true, depth, 2);
        }
        if (items[i].format) emit_one(0x1740, items[i].format);
        emit_one(0x1680, 0x1000u * items[i].mesh);
        const uint32_t index_buffer[2] = {0x20000u + 0x100u * items[i].mesh + 0x40u * items[i].other_indices, 0x10};
        emit(0x181C, true, index_buffer, 2);
        emit_one(0x1808, RSX_SHADOW_PRIMITIVE_TRIANGLES);
        const uint32_t batch = (2u + items[i].mesh % 4u) << 24;
        emit(0x1824, false, &batch, 1);
        emit_one(0x1808, 0);
    }
}

static void synthetic(const item* items, uint32_t n, const char* what)
{
    build(items, n);
    CHECK(run_list(what), "%s: not decoded (verdict %d)", what, (int)list.verdict);
}

static void reset(void)
{
    memset(&table, 0, sizeof table);
    use_two_way = false;
    memset(&counters, 0, sizeof counters);
    memset(&by_word, 0, sizeof by_word);
    memset(&by_list, 0, sizeof by_list);
    group_room = UNLIMITED;
    reusable_left = UNLIMITED;
    buffer_epoch = 0;
    spanning = changes = 0;
    for (uint32_t i = 0; i < mesh_count; ++i) meshes[i].version = 0;
}

static void change_all_meshes(void)
{
    for (uint32_t i = 0; i < mesh_count; ++i) ++meshes[i].version;
}

static void split_tests(void)
{
    item items[192];
    for (uint32_t i = 0; i < 192; ++i)
        items[i] = (item){.mesh = i % 9, .matrix_seed = i + 1, .format = 0x32, .polygon_offset = 0};
    reset();
    mesh_count = 0;
    group_room = 5;
    synthetic(items, 192, "one state in the cold cache");
    memset(&counters, 0, sizeof counters);
    range_scans = proof_checks = 0;
    synthetic(items, 192, "one state across many chunks");
    CHECK(counters.batched == 191 && counters.groups >= 60, "expected many short warm groups");
    CHECK(range_scans == 1, "same state scanned %u times", range_scans);
    CHECK(proof_checks == 191, "warm objects proven %u times", proof_checks);
    group_room = 0;
    range_scans = proof_checks = 0;
    synthetic(items, 192, "no room within one state");
    CHECK(range_scans <= 1 && !proof_checks && counters.no_room == 191, "no-room scan or proof repeated");
    reset();
}

/* Deliberately alias two distinct, decoded keys at the end of the table. */
static void collision_tests(void)
{
    reset();
    list.objects = objects;
    list.capacity = MAX_OBJECTS;
    item samples[3];
    unsigned found = 0;
    for (uint32_t seed = 1; seed <= 131072 && found < 3; ++seed) {
        const item one = {.mesh = seed, .matrix_seed = seed, .format = 0x32, .polygon_offset = 0};
        build(&one, 1);
        rsx_shadow_draw draw;
        if (!rsx_shadow_list_decode(words, word_count, spans, span_count, &list)) break;
        rsx_shadow_list_resolve(&list, 0, by_list.regs, &draw);
        const shadow_mesh_key key = shadow_mesh_key_of(&draw, layout(NULL));
        if (shadow_mesh_slot(&table, &key) == &table.entries[SHADOW_DRAW_MESHES - 1]) samples[found++] = one;
    }
    CHECK(found == 3, "missing collision fixture");
    if (found != 3) return;
    item items[32];
    for (uint32_t i = 0; i < 32; ++i) {
        items[i] = samples[i % 2];
        items[i].matrix_seed = i + 1;
    }
    synthetic(items, 32, "direct collision");
    CHECK(counters.missed == 31 && !counters.batched, "expected direct conflict");
    reset();
    use_two_way = true;
    synthetic(items, 32, "paired collision");
    CHECK(counters.missed == 1 && counters.batched == 30, "cold pair misses %u", counters.missed);
    CHECK(counters.alternate == 15, "cold alternate hits %u", counters.alternate);
    synthetic(items, 32, "warm pair");
    CHECK(counters.missed == 1 && counters.batched == 61, "warm pair missed %u", counters.missed);
    CHECK(counters.alternate == 31, "warm alternate hits %u", counters.alternate);
    change_all_meshes();
    synthetic(items, 32, "paired content changed");
    CHECK(counters.missed == 2, "stale paired content reused");
    ++buffer_epoch;
    synthetic(items, 32, "paired chunks released");
    CHECK(counters.missed == 3, "released paired chunks reused");
    decline_group = true;
    synthetic(items, 32, "declined paired group");
    decline_group = false;
    CHECK(counters.bailed == 1 && counters.alternate == 61, "declined paired group counted or not replayed");
    for (uint32_t i = 0; i < 32; ++i) items[i] = samples[i % 3];
    synthetic(items, 32, "three keys for two slots");
    CHECK(counters.missed > 3, "full set accepted a wrong key");
    reset();
    use_two_way = true;
    synthetic(items, 2, "fresh pair after reset");
    CHECK(counters.missed == 1, "paired reset retained a mesh");
    ++buffer_epoch;
    decline_learn = true;
    synthetic(items, 2, "failed paired learn");
    decline_learn = false;
    --buffer_epoch;
    synthetic(items, 2, "failed learn invalidates both stale records");
    CHECK(counters.missed == 3 && !counters.batched, "used a record after failed learn");
    decline_learn = true;
    synthetic(items, 1, "failed primary relearn");
    decline_learn = false;
    synthetic(items + 1, 1, "alternate alone in pair");
    CHECK(!table.entries[SHADOW_DRAW_MESHES - 1].used && table.entries[SHADOW_DRAW_MESHES - 2].used,
          "duplicated the alternate into a hole");
    /* Deliberately keep an otherwise valid neighbour as the mode changes. */
    use_two_way = false;
    memset(&counters, 0, sizeof counters);
    synthetic(items, 2, "direct lookup ignores even a valid neighbour");
    CHECK(counters.missed == 1 && !counters.batched, "direct lookup crossed into a neighbour");
    reset();
}

static void synthetic_tests(void)
{
    static item items[200];
    for (uint32_t i = 0; i < 200; ++i)
        items[i] = (item){.mesh = i % 7, .matrix_seed = i + 1, .polygon_offset = -1};
    items[0].format = 0x32;
    items[0].polygon_offset = 0;

    reset();
    synthetic(items, 40, "cold");
    synthetic(items, 40, "warm");
    CHECK(counters.batched > 40, "warm list batched %u", counters.batched);

    change_all_meshes();
    synthetic(items, 40, "meshes changed between lists");
    ++buffer_epoch;
    synthetic(items, 40, "buffers released between lists");

    /* Same words, new bytes: only the per-draw proof can see it. */
    for (uint32_t i = 0; i < mesh_count; i += 2) ++meshes[i].version;
    synthetic(items, 40, "some meshes rewritten between lists");

    group_room = 3;
    synthetic(items, 40, "small groups");
    group_room = 0;
    synthetic(items, 40, "no room");
    CHECK(counters.no_room > 0, "no-room path not taken");
    group_room = UNLIMITED;

    items[20].polygon_offset = 1;
    items[30].polygon_offset = 0;
    synthetic(items, 40, "polygon offset on and off");
    items[25].format = 0x22;
    items[26].format = 0x32;
    synthetic(items, 40, "position format changes");

    items[10].mesh = 100;
    items[11].mesh = items[12].mesh = items[13].mesh = 100;
    synthetic(items, 40, "miss in the middle, then the same mesh");
    CHECK(counters.instanced > 0, "no instancing");

    items[3] = items[10];
    items[3].other_indices = 1;
    synthetic(items, 40, "same vertices with another index buffer");

    synthetic(items, 1, "one object");

    reusable_left = 0;
    synthetic(items, 40, "state never reusable");
    reusable_left = 1;
    synthetic(items, 40, "state lost at a fallback");
    reusable_left = UNLIMITED;
    CHECK(counters.bailed > 0, "bail path not taken");
}

/* ---- recorded lists ---- */

/* The method headers of one recorded list, as the hand-over replays them. */
static bool read_list(FILE* in)
{
    uint32_t head[2];
    if (fread(head, 4, 2, in) != 2) return false;
    word_count = span_count = 0;
    for (uint32_t b = 0; b < head[0]; ++b) {
        uint32_t block[2];
        static uint32_t raw[1024];
        if (fread(block, 4, 2, in) != 2 || block[1] > sizeof raw || fread(raw, 1, block[1], in) != block[1]) exit(2);
        for (uint32_t pos = 0; pos < block[1] / 4;) {
            const uint32_t header = __builtin_bswap32(raw[pos++]);
            if (header == 0x00020000u || (header >> 29) == 1) break;
            const uint32_t count = (header >> 18) & 0x7FF;
            if (!count) continue;
            spans[span_count++] = (rsx_shadow_span){(uint16_t)word_count,
                                                    (uint16_t)((header & 0x1FFC) | (header >> 29 != 2)), (uint16_t)count};
            memcpy(words + word_count, raw + pos, 4 * count);
            word_count += count;
            pos += count;
        }
    }
    return true;
}

static void recorded_tests(const char* path, bool paired)
{
    FILE* in = fopen(path, "rb");
    if (!in) exit(2);
    uint32_t taken = 0, draws = 0;
    reset();
    use_two_way = paired;
    mesh_count = 0;
    while (read_list(in)) {
        /* Twice: the first pass learns the meshes, the second batches them. */
        for (int pass = 0; pass < 2; ++pass) {
            if (!run_list("recorded") || list.object_count == 0) break;
            taken += pass;
            draws += pass * list.object_count;
        }
    }
    fclose(in);
    printf("recorded: %u lists, %u draws; batched %u, instanced %u, groups %u, missed %u (both passes)\n", taken, draws,
           counters.batched, counters.instanced, counters.groups, counters.missed);
    CHECK(taken > 0, "no recorded list decoded");
    if (paired) printf("alternate slot grouped %u\n", counters.alternate);
    else CHECK(!counters.alternate, "direct mode used an alternate slot");
}

static void binding_tests(void)
{
    shadow_mesh a = {.vertex_buffer=1, .index_buffer=2, .stride=12, .index_count=3}, b = a;
    b.vertex_buffer++;
    CHECK(!shadow_same_mesh(&a, &b), "vertex chunks merged as instances");
    b = a;
    b.index_buffer++;
    CHECK(!shadow_same_mesh(&a, &b), "index chunks merged as instances");
    item items[131];
    for (unsigned i = 0; i < 131; ++i)
        items[i] = (item){.mesh = i % 9, .matrix_seed = i+1, .polygon_offset = -1};
    items[0].format = 0x32;
    items[0].polygon_offset = 0;
    reset();
    mesh_count = 0;
    can_rebind = vary_index = true;
    synthetic(items, 131, "cold multi-buffer");
    unsigned old = counters.groups;
    changes = spanning = 0;
    synthetic(items, 131, "warm multi-buffer");
    CHECK(counters.groups == old + 3 && spanning == 3 && changes > 110,
          "expected three windows for 130 objects, got %u groups and %u changes", counters.groups-old, changes);
    ++buffer_epoch;
    synthetic(items, 131, "multi-buffer after release");
    decline_group = true;
    old = counters.bailed;
    synthetic(items, 131, "multi-buffer fallback before submission");
    CHECK(counters.bailed == old+1, "failed group did not replay its remaining words");
    decline_group = false;
    group_room = 0;
    synthetic(items, 131, "multi-buffer with no space");
    reset();
    vary_stride = true;
    synthetic(items, 131, "changed stride cold");
    synthetic(items, 131, "changed stride warm");
    items[42].polygon_offset = 1;
    items[43].polygon_offset = 0;
    synthetic(items, 131, "changed bias in multi-buffer list");
    vary_stride = vary_index = can_rebind = false;
}

int main(int argc, char** argv)
{
    synthetic_tests();
    binding_tests();
    split_tests();
    collision_tests();
    can_rebind = argc > 2;
    if (argc > 1) {
        recorded_tests(argv[1], false);
        recorded_tests(argv[1], true);
    }
    if (can_rebind) printf("spanning groups %u changes %u\n", spanning, changes);
    printf("%s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures != 0;
}
