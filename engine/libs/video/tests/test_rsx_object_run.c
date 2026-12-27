/*
 * PS3_RSX_OBJECT_RUN (rsx_object_run.h): the matcher on lists with the game's packet shapes, cut short and with
 * foreign headers, the mesh key, the table's judgement and the run tally. Every list is matched from a heap block of
 * exactly the offered size, so a read past the end is a sanitizer report. Run by test_rsx_object_run.py.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rsx_object_run.h"

static int s_failed, s_checks;
#define CHECK(condition) do { s_checks++; if (!(condition)) { s_failed++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

typedef struct { uint32_t words[2048]; uint32_t n; } list;

static void put(list* l, uint32_t word) { l->words[l->n++] = __builtin_bswap32(word); }

static void put_constants(list* l, uint32_t slot, uint32_t vectors, uint32_t seed)
{
    put(l, ((1u + 4u * vectors) << 18) | 0x1EFCu);
    put(l, slot);
    for (uint32_t i = 0; i < 4u * vectors; i++) put(l, seed + i);
}

static void put_method(list* l, uint32_t method, uint32_t value) { put(l, 0x00040000u | method); put(l, value); }

static void put_index(list* l, uint32_t address) { put(l, 0x0008181Cu); put(l, address); put(l, 0x10u); }

static void put_batches(list* l, uint32_t count, uint32_t first)
{
    put(l, 0x40001824u | (count << 18));
    for (uint32_t i = 0; i < count; i++) put(l, first + i);
}

typedef struct { uint32_t constants, streams, format, batches, batch_words, first_batch; } shape;

static void put_object(list* l, const shape* s)
{
    for (uint32_t i = 0; i < s->constants; i++) put_constants(l, 8u * i, 4u, 100u * i);
    if (s->format) put_method(l, 0x1740u, 0x1232u);
    for (uint32_t i = 0; i < s->streams; i++) put_method(l, 0x1680u + 4u * i, 0x10000u + 64u * i);
    put_index(l, 0x20000u);
    put_method(l, 0x1808u, 5u);
    for (uint32_t i = 0; i < s->batches; i++) put_batches(l, s->batch_words, s->first_batch + i * s->batch_words);
    put_method(l, 0x1808u, 0u);
}

static objrun_reason match_exact(const list* l, uint32_t at, uint32_t n, objrun_match* m)
{
    uint32_t* exact = (uint32_t*)malloc(n ? (size_t)n * 4u : 1u);
    memcpy(exact, l->words + at, (size_t)n * 4u);
    const objrun_reason reason = objrun_match_object(exact, n, m);
    free(exact);
    return reason;
}

/* The game's shapes: matrix and position constants with streams (f_BDD8 / f_B010), streams and index only, bare index
 * and batches (the shadow lists), several batch headers. */
static const shape k_shapes[] = {
    { 2, 2, 0, 1, 3, 500 }, { 1, 1, 1, 1, 1, 7 }, { 0, 0, 0, 1, 2, 9 }, { 0, 3, 0, 3, 4, 11 }, { 3, 16, 1, 2, 8, 0 },
};
#define SHAPES (sizeof k_shapes / sizeof k_shapes[0])

static void test_match(void)
{
    for (uint32_t s = 0; s < SHAPES; s++) {
        list l = { .n = 0 };
        put_object(&l, &k_shapes[s]);
        const uint32_t length = l.n;
        objrun_match m;
        CHECK(match_exact(&l, 0, length, &m) == OBJRUN_OK);
        CHECK(m.words == length);
        CHECK(m.batch_words == k_shapes[s].batches * k_shapes[s].batch_words);
        CHECK(objrun_offer_kind(objrun_word(l.words, 0)));
        for (uint32_t cut = 0; cut < length; cut++) CHECK(match_exact(&l, 0, cut, &m) == OBJRUN_LIMIT);
        /* a second object behind it, and put between them: the matcher stops at the offered count */
        put_object(&l, &k_shapes[s]);
        for (uint32_t cut = 0; cut < length; cut++) CHECK(match_exact(&l, 0, cut, &m) == OBJRUN_LIMIT);
        CHECK(match_exact(&l, 0, l.n, &m) == OBJRUN_OK && m.words == length);
        for (uint32_t cut = 0; cut < length; cut++) CHECK(objrun_match_object(l.words, cut, &m) == OBJRUN_LIMIT);
    }
}

static void test_foreign(void)
{
    static const uint32_t foreign[] = { 0x00040330u, 0x00040350u, 0x00040A68u, 0x00040A78u, 0x00040110u, 0x00041FD8u,
                                        0x00201A00u, 0x000408E4u, 0x20001000u, 0x00020000u, 0x00001002u, 0x00043EFCu };
    for (uint32_t f = 0; f < sizeof foreign / sizeof foreign[0]; f++) {
        list l = { .n = 0 };
        put(&l, foreign[f]);
        put(&l, 0);
        put_object(&l, &k_shapes[0]);
        objrun_match m;
        CHECK(match_exact(&l, 0, l.n, &m) == OBJRUN_METHOD);
        CHECK(!objrun_offer_kind(foreign[f]));
        /* between the streams and the index address */
        list mid = { .n = 0 };
        put_method(&mid, 0x1680u, 1u);
        put(&mid, foreign[f]);
        put(&mid, 0);
        put_object(&mid, &k_shapes[2]);
        CHECK(match_exact(&mid, 0, mid.n, &m) == OBJRUN_METHOD);
    }
}

static void test_sizes(void)
{
    objrun_match m;
    list l = { .n = 0 };
    put(&l, (6u << 18) | 0x1EFCu);
    for (uint32_t i = 0; i < 6; i++) put(&l, 0);
    CHECK(match_exact(&l, 0, l.n, &m) == OBJRUN_SIZE);
    l.n = 0; put_constants(&l, 0, 9, 0); put_object(&l, &k_shapes[2]);
    CHECK(match_exact(&l, 0, l.n, &m) == OBJRUN_SIZE);
    l.n = 0; put_constants(&l, 512u - 4u + 1u, 4, 0); put_object(&l, &k_shapes[2]);
    CHECK(match_exact(&l, 0, l.n, &m) == OBJRUN_SIZE);
    l.n = 0; put_constants(&l, 512u - 4u, 4, 0); put_object(&l, &k_shapes[2]);
    CHECK(match_exact(&l, 0, l.n, &m) == OBJRUN_OK);
    l.n = 0; put_index(&l, 0); put_method(&l, 0x1808u, 5u); put(&l, 0x40001824u); put_method(&l, 0x1808u, 0u);
    CHECK(match_exact(&l, 0, l.n, &m) == OBJRUN_SIZE);
    l.n = 0; put_index(&l, 0); put_method(&l, 0x1808u, 8u); put_batches(&l, 1, 0); put_method(&l, 0x1808u, 0u);
    CHECK(match_exact(&l, 0, l.n, &m) == OBJRUN_METHOD);
    l.n = 0; put_index(&l, 0); put_method(&l, 0x1808u, 5u); put_method(&l, 0x1808u, 0u);
    CHECK(match_exact(&l, 0, l.n, &m) != OBJRUN_OK);
    l.n = 0; put(&l, 0x000C1680u); put(&l, 1); put(&l, 2); put(&l, 3); put_object(&l, &k_shapes[2]);
    CHECK(match_exact(&l, 0, l.n, &m) == OBJRUN_SIZE);
}

static uint32_t next_random(void)
{
    static uint32_t state = 12345u;
    state = state * 1103515245u + 12345u;
    return state >> 8;
}

static void test_random(void)
{
    for (int round = 0; round < 3000; round++) {
        list l = { .n = 0 };
        for (int i = 0; i < 3; i++) put_object(&l, &k_shapes[next_random() % SHAPES]);
        for (uint32_t i = next_random() % 4u; i; i--) {
            const uint32_t where = next_random() % l.n;
            l.words[where] = __builtin_bswap32(next_random() * 2654435761u);
        }
        const uint32_t at = next_random() % l.n, n = next_random() % (l.n - at + 1u);
        objrun_match m;
        if (match_exact(&l, at, n, &m) == OBJRUN_OK) CHECK(m.words <= n && m.batch_words);
    }
}

static void test_key(void)
{
    static uint32_t regs[0x2000 >> 2];
    for (uint32_t i = 0; i < 0x2000u >> 2; i++) regs[i] = i * 7u;
    const uint64_t base = objrun_mesh_key(regs, 5, 99, 3, 0xF, 16);
    for (uint32_t method = 0; method < 0x2000u; method += 4u) {
        const int in_key = method == 0x181Cu || method == 0x1820u || method == 0x1738u || method == 0x173Cu ||
                           (method >= 0x1680u && method <= 0x16BCu) || (method >= 0x1740u && method <= 0x177Cu);
        regs[method >> 2] ^= 1u;
        CHECK((objrun_mesh_key(regs, 5, 99, 3, 0xF, 16) != base) == in_key);
        regs[method >> 2] ^= 1u;
    }
    CHECK(objrun_mesh_key(regs, 6, 99, 3, 0xF, 16) != base);
    CHECK(objrun_mesh_key(regs, 5, 98, 3, 0xF, 16) != base);
    CHECK(objrun_mesh_key(regs, 5, 99, 2, 0xF, 16) != base);
    CHECK(objrun_mesh_key(regs, 5, 99, 3, 0xE, 16) != base);
    CHECK(objrun_mesh_key(regs, 5, 99, 3, 0xF, 12) != base);
    list a = { .n = 0 }, b = { .n = 0 };
    shape s = k_shapes[0];
    put_object(&a, &s);
    s.first_batch++;
    put_object(&b, &s);
    objrun_match ma, mb;
    CHECK(match_exact(&a, 0, a.n, &ma) == OBJRUN_OK && match_exact(&b, 0, b.n, &mb) == OBJRUN_OK);
    CHECK(objrun_mesh_key(regs, 5, ma.batch_hash, ma.batch_words, 0xF, 16) !=
          objrun_mesh_key(regs, 5, mb.batch_hash, mb.batch_words, 0xF, 16));
}

static void test_judge(void)
{
    static objrun_table table;
    memset(&table, 0, sizeof table);
    const objrun_identity first = { 1, 2, 3, 4, 5 };
    objrun_identity other = first;
    other.content++;
    CHECK(objrun_judge_object(&table, 10, 0, 1, 1, &first) == OBJRUN_STATE);
    CHECK(!objrun_find(&table, 10));
    CHECK(objrun_judge_object(&table, 10, 1, 1, 0, &first) == OBJRUN_TABLE_UNPROVEN);
    CHECK(!objrun_find(&table, 10));
    CHECK(objrun_judge_object(&table, 10, 1, 1, 1, &first) == OBJRUN_TABLE_NEW);
    CHECK(objrun_judge_object(&table, 10, 1, 1, 1, &first) == OBJRUN_OK);
    CHECK(objrun_judge_object(&table, 10, 0, 1, 1, &first) == OBJRUN_STATE);
    CHECK(objrun_judge_object(&table, 10, 1, 0, 1, &first) == OBJRUN_PROOF);
    CHECK(objrun_judge_object(&table, 10, 1, 1, 0, &first) == OBJRUN_PROOF);
    CHECK(objrun_judge_object(&table, 10, 1, 1, 1, &other) == OBJRUN_PROOF);
    CHECK(objrun_judge_object(&table, 10, 1, 1, 1, &other) == OBJRUN_OK);
    for (int field = 0; field < 5; field++) {
        objrun_identity changed = other;
        if (field == 0) changed.index_entry++;
        if (field == 1) changed.vertex_entry++;
        if (field == 2) changed.index_key++;
        if (field == 3) changed.content++;
        if (field == 4) changed.signature++;
        objrun_insert(&table, 10, &other);
        CHECK(objrun_judge_object(&table, 10, 1, 1, 1, &changed) == OBJRUN_PROOF);
    }
    uint64_t shared[OBJRUN_TABLE_WAYS + 1u];
    uint32_t found_keys = 0;
    for (uint64_t k = 1000; found_keys < OBJRUN_TABLE_WAYS + 1u; k++)
        if (objrun_set(k) == 7u) shared[found_keys++] = k;
    for (uint32_t i = 0; i < OBJRUN_TABLE_WAYS + 1u; i++) objrun_insert(&table, shared[i], &first);
    CHECK(!objrun_find(&table, shared[0]));
    CHECK(objrun_find(&table, shared[1]));
    CHECK(objrun_judge_object(&table, shared[0], 1, 1, 1, &first) == OBJRUN_TABLE_EVICTED);
    objrun_forget(&table);
    CHECK(objrun_judge_object(&table, 999999u, 1, 1, 1, &first) == OBJRUN_TABLE_NEW);
    CHECK(objrun_note_mesh(&table, 5) == 1);
    CHECK(objrun_note_mesh(&table, 5) == 0);
    objrun_new_frame(&table);
    CHECK(objrun_note_mesh(&table, 5) == 1);
}

/* Frames that draw the same meshes in the same order, as a steady view does. */
static void frames_of(objrun_table* table, uint32_t meshes, uint32_t* ok, uint32_t* evicted, uint32_t* never,
                      uint32_t* distinct)
{
    static uint32_t regs[0x2000 >> 2];
    const objrun_identity identity = { 1, 2, 3, 4, 5 };
    memset(table, 0, sizeof *table);
    for (int frame = 0; frame < 3; frame++) {
        *ok = *evicted = *never = *distinct = 0;
        objrun_new_frame(table);
        for (uint32_t mesh = 0; mesh < meshes; mesh++) {
            regs[0x1680u >> 2] = 0x10000u + 64u * mesh;
            regs[0x181Cu >> 2] = 0x800000u + 96u * mesh;
            const uint64_t key = objrun_mesh_key(regs, 5, 99, 3, 0xF, 32);
            *distinct += (uint32_t)objrun_note_mesh(table, key);
            const objrun_reason reason = objrun_judge_object(table, key, 1, 1, 1, &identity);
            *ok += reason == OBJRUN_OK;
            *evicted += reason == OBJRUN_TABLE_EVICTED;
            *never += reason == OBJRUN_TABLE_NEW;
        }
    }
}

static void test_many_meshes(void)
{
    static objrun_table table;
    uint32_t ok, evicted, never, distinct;
    frames_of(&table, 3000, &ok, &evicted, &never, &distinct);
    CHECK(ok >= 2970 && never == 0 && distinct >= 2980 && distinct <= 3000);
    frames_of(&table, 24000, &ok, &evicted, &never, &distinct);
    CHECK(ok < 12000 && evicted > 12000 && never == 0 && ok + evicted == 24000);
}

static void test_readable_words(void)
{
    CHECK(objrun_readable_words(0x1000, 0x1010, 100) == 4);
    CHECK(objrun_readable_words(0x1000, 0x1010, 3) == 3);
    CHECK(objrun_readable_words(0x000FFFF8, 0x00100400, 100) == 2);
    CHECK(objrun_readable_words(0x000FFFF8, 0x10, 100) == 2);
    CHECK(objrun_readable_words(0x1000, 0x1000, -1) == 0x3FC00);
}

static void test_tally(void)
{
    objrun_tally t;
    memset(&t, 0, sizeof t);
    list l = { .n = 0 };
    for (int i = 0; i < 3; i++) put_object(&l, &k_shapes[0]);
    put_method(&l, 0x0330u, 1u);
    put_object(&l, &k_shapes[0]);
    const uint32_t length = (l.n - 2u) / 4u;

    CHECK(objrun_offer(&t, l.words, l.n, OBJRUN_FROM_FIFO, 1) == 1);
    CHECK(objrun_offer(&t, l.words + 18, l.n - 18, OBJRUN_FROM_FIFO, 1) == 0);
    objrun_settle(&t, OBJRUN_OK, OBJRUN_PASS_SHADOW);
    CHECK(objrun_offer(&t, l.words + length, l.n - length, OBJRUN_FROM_FIFO, 2) == 1);
    objrun_settle(&t, OBJRUN_OK, OBJRUN_PASS_SHADOW);
    CHECK(objrun_offer(&t, l.words + 2 * length, l.n - 2 * length, OBJRUN_FROM_FIFO, 3) == 1);
    objrun_settle(&t, OBJRUN_OK, OBJRUN_PASS_SHADOW);
    CHECK(t.counts.offers[OBJRUN_FROM_FIFO] == 1);
    CHECK(t.counts.runs[OBJRUN_FROM_FIFO][OBJRUN_PASS_SHADOW] == 1);
    CHECK(t.counts.takeable[OBJRUN_FROM_FIFO][OBJRUN_PASS_SHADOW] == 3);
    CHECK(t.counts.ends[OBJRUN_METHOD] == 1 && !t.run_open);

    const uint32_t last = 3 * length + 2;
    CHECK(objrun_offer(&t, l.words + last, l.n - last, OBJRUN_FROM_HANDOVER, 4) == 1);
    objrun_settle(&t, OBJRUN_STATE, OBJRUN_PASS_OTHER);
    CHECK(t.counts.refused[OBJRUN_STATE] == 1);
    CHECK(t.counts.matched[OBJRUN_FROM_HANDOVER][OBJRUN_PASS_OTHER] == 1);
    CHECK(t.counts.takeable[OBJRUN_FROM_HANDOVER][OBJRUN_PASS_OTHER] == 0);

    CHECK(objrun_offer(&t, l.words, length, OBJRUN_FROM_HANDOVER, 5) == 1);
    objrun_settle(&t, OBJRUN_OK, OBJRUN_PASS_OTHER);
    CHECK(t.counts.ends[OBJRUN_LIMIT] == 1);

    CHECK(objrun_offer(&t, l.words, l.n, OBJRUN_FROM_FIFO, 6) == 1);
    objrun_settle(&t, OBJRUN_OK, OBJRUN_PASS_OTHER);
    CHECK(objrun_offer(&t, l.words + length, l.n - length, OBJRUN_FROM_FIFO, 7) == 1);
    objrun_settle(&t, OBJRUN_TABLE_NEW, OBJRUN_PASS_OTHER);
    CHECK(t.counts.ends[OBJRUN_TABLE_NEW] == 1);

    CHECK(objrun_offer(&t, l.words, l.n, OBJRUN_FROM_FIFO, 8) == 1);
    CHECK(objrun_offer(&t, l.words + length, l.n - length, OBJRUN_FROM_FIFO, 9) == 1);
    CHECK(t.counts.unjudged == 1);

    memset(&t, 0, sizeof t);
    CHECK(objrun_offer(&t, l.words, l.n, OBJRUN_FROM_FIFO, 1) == 1);
    objrun_settle(&t, OBJRUN_OK, OBJRUN_PASS_OTHER);
    CHECK(objrun_offer(&t, l.words + 2 * length, l.n - 2 * length, OBJRUN_FROM_FIFO, 2) == 1);
    CHECK(t.counts.gaps == 1 && t.counts.ends[OBJRUN_METHOD] == 1 && !t.run_open);
    objrun_settle(&t, OBJRUN_OK, OBJRUN_PASS_OTHER);
    CHECK(t.counts.runs[OBJRUN_FROM_FIFO][OBJRUN_PASS_OTHER] == 2);
    CHECK(t.counts.stop_method[0x0330u >> 2] == 1);
    CHECK(objrun_offer(&t, l.words + 3 * length, 2, OBJRUN_FROM_FIFO, 3) == 0);
    CHECK(t.counts.stop_method[0x0330u >> 2] == 2);
}

int main(void)
{
    test_match();
    test_foreign();
    test_sizes();
    test_random();
    test_key();
    test_judge();
    test_tally();
    test_many_meshes();
    test_readable_words();
    printf("object run: %d checks, %d failed\n", s_checks, s_failed);
    return s_failed != 0;
}
