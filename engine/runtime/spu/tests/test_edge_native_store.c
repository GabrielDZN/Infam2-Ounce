/* Host test of the native Edge job's mesh store (spu_edge_mesh.inc) against a fake write tracker over a small guest memory:
 * configuration and refusals, the ring split, learn/use/change/relearn, replacement under concurrent readers and learners,
 * both stamp views, the rolling check, sharing and a store that is too small.
 *
 * Build (host), from the tree root; add -fsanitize=thread or -fsanitize=address,undefined for the sanitizer runs:
 *   cc -std=gnu17 -O1 -g -Wall -Wextra -pthread -Iengine/runtime/spu engine/runtime/spu/tests/test_edge_native_store.c -o t
 * Run: ./t   (exit 0 when every check passed).
 * -DEDGE_MESH_STORE_MUTATION=n (1..20) plants a fault in the store that the run must report. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct spu_emesh_entry;
static void test_acquire_gap(struct spu_emesh_entry* entry);
static int g_force_share_collision;
static void test_walk_gap(void);
#define EDGE_MESH_WALK_GAP() test_walk_gap()
#define EDGE_MESH_ACQUIRE_GAP(entry) test_acquire_gap(entry)
#define EDGE_MESH_SHARE_HASH(data, bytes, hash) ((void)(data), (void)(bytes), g_force_share_collision ? UINT64_C(1) : (hash))
#include "../spu_edge_gpu.c"

#define CHECK(condition) do { if (!(condition)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, #condition); } } while (0)
static int g_failed;

enum {
    GUEST_EA = 0x10000000u, GUEST_BYTES = 8 << 20, PAGE = 4096,
    RING_BYTES = 128u << 20,
    MESHES = 96, MESH_GUEST_BYTES = 0x8000, MESH_BASE = 0,
    THREADS_MAX = 8, SCRATCH_BASE = 0x400000, SCRATCH_BYTES = 0x20000,
    HEADER_AT = 0, FORMAT_AT = 0x100, WEIGHTS_AT = 0x1000, POSITIONS_AT = 0x2000, ATTR_AT = 0x4000, TAIL_AT = 0x6000,
    WEIGHTS_RAW = 0x800, POSITIONS_RAW = 0x1800, ATTR_RAW = 0x1000,
    INDEX_COUNT = 300, VERTICES = 128, VERTEX_DELTA = 0x400, INDEX_DELTA = 0, VERTEX_STRIDE = 20, DRAW_SPLIT = 256, SEGMENT_RING = 0x1000,
    RING_START = 0x300000, RING_IO = 0x00800000, RING_END = 0x3F0000,
    MATRICES = 20, READERS = 4, LEARNERS = 2, STRESS_FRAMES = 300
};

static uint8_t* g_guest;
static uint64_t g_page_version[GUEST_BYTES / PAGE];
static uint32_t g_distrusted;

static int fake_query(uint32_t ea, uint32_t bytes, uint64_t* stamp)
{
    if (ea < GUEST_EA || ea - GUEST_EA + bytes > GUEST_BYTES) return 0;
    for (uint32_t p = (ea - GUEST_EA) / PAGE; p <= (ea - GUEST_EA + bytes - 1) / PAGE; p++)
        *stamp += __atomic_load_n(&g_page_version[p], __ATOMIC_ACQUIRE);
    return 1;
}
static int fake_arm(uint32_t ea, uint32_t bytes, uint64_t* stamp) { return fake_query(ea, bytes, stamp); }
static const uint8_t* fake_guest(uint32_t ea, uint32_t bytes)
{
    return ea >= GUEST_EA && ea - GUEST_EA + (uint64_t)bytes <= GUEST_BYTES ? g_guest + (ea - GUEST_EA) : NULL;
}
static void fake_distrust(uint32_t ea, uint32_t bytes) { (void)ea; g_distrusted += bytes; }
static const spu_egpu_record_tracker k_tracker = { fake_arm, fake_query, fake_guest, fake_distrust };

static void note_write(uint32_t ea, uint32_t bytes)
{
    for (uint32_t p = (ea - GUEST_EA) / PAGE; p <= (ea - GUEST_EA + bytes - 1) / PAGE; p++)
        __atomic_fetch_add(&g_page_version[p], 1, __ATOMIC_RELEASE);
}

static void put_be32(uint8_t* p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void put_be16(uint8_t* p, uint32_t v) { p[0] = v >> 8; p[1] = v; }

typedef struct {
    uint32_t id, seed, weights_bytes, positions_bytes;
    spu_emesh_key key;
} mesh;

static uint32_t mesh_ea(const mesh* m) { return GUEST_EA + MESH_BASE + m->id * MESH_GUEST_BYTES; }

static void fill(uint8_t* p, uint32_t n, uint32_t seed)
{
    for (uint32_t i = 0; i < n; i++) p[i] = (uint8_t)(seed * 37u + i * 11u + (i >> 8));
}

/* a mesh in guest memory; `seed` decides the decoded streams and the index list the lifted path would publish */
static mesh make_mesh(uint32_t id, uint32_t seed, uint32_t variant)
{
    mesh m = { .id = id, .seed = seed, .weights_bytes = VERTICES, .positions_bytes = 16 * VERTICES };
    const uint32_t ea = mesh_ea(&m);
    uint8_t* g = g_guest + (ea - GUEST_EA);
    uint8_t* h = g + HEADER_AT;
    memset(h, 0, SPU_EMESH_HEADER_BYTES);
    put_be16(h + 0x0A, INDEX_COUNT);
    put_be32(h + 0x10, ea + WEIGHTS_AT);
    put_be32(h + 0x14, ea + POSITIONS_AT);
    put_be32(h + 0x18, ea + ATTR_AT);
    put_be16(h + 0x24, WEIGHTS_RAW);
    put_be16(h + 0x26, POSITIONS_RAW);
    put_be16(h + 0x28, ATTR_RAW);
    put_be32(h + 0x3C, ea + TAIL_AT);
    put_be16(h + 0x32, 0);
    put_be16(h + 0x36, MATRICES * 48);
    fill(g + FORMAT_AT, SPU_EMESH_FORMAT_BYTES, id);
    fill(g + WEIGHTS_AT, WEIGHTS_RAW, id + 1);
    fill(g + POSITIONS_AT, POSITIONS_RAW, id + 2);
    fill(g + ATTR_AT, ATTR_RAW, id + 3);
    fill(g + TAIL_AT, 16, id + 4);
    note_write(ea, MESH_GUEST_BYTES);
    m.key = (spu_emesh_key){ ea + HEADER_AT, ea + FORMAT_AT, variant };
    return m;
}

typedef struct {
    uint32_t cursor_before, cursor_after, hole_ea;
    spu_emesh_handover handover;
    spu_emesh_published published;
    uint8_t weights[VERTICES * 4];
    uint8_t* positions;
    uint8_t palette[MATRICES * 48];
} segment;

static uint32_t command(uint32_t method, uint32_t count) { return count << 18 | method; }

/* what the job's loop hands over before the lifted path runs */
static void segment_open(segment* s, const mesh* m, unsigned thread)
{
    const uint32_t scratch = GUEST_EA + SCRATCH_BASE + thread * SCRATCH_BYTES;
    s->cursor_before = GUEST_EA + RING_START + thread * 0x4000u;
    s->cursor_after = s->cursor_before + SEGMENT_RING;
    s->hole_ea = scratch;
    memset(&s->handover, 0, sizeof s->handover);
    uint8_t* r = s->handover.record;
    put_be32(r + SPU_EMESH_REC_HOLE, s->hole_ea);
    put_be32(r + SPU_EMESH_REC_HEADER, m->key.header_ea);
    put_be32(r + SPU_EMESH_REC_FORMAT, m->key.format_ea);
    put_be32(r + SPU_EMESH_REC_VARIANT, m->key.variant);
    s->handover.ring_start = GUEST_EA + RING_START;
    s->handover.ring_io_start = RING_IO;
    s->handover.ring_end = GUEST_EA + RING_END;
    s->handover.cursor_before = s->cursor_before;
}

static uint32_t format_word(uint32_t type, uint32_t size, uint32_t stride, uint32_t divider)
{
    return type | size << 4 | stride << 8 | divider << 16;
}

typedef struct {
    uint32_t method, value;
} hole_command;

enum { HOLE_COMMANDS = 16 };

/* the draw of one segment, as (method, value) pairs in the order the lifted path writes them; returns how many */
static unsigned hole_commands(const segment* s, hole_command* c)
{
    const uint32_t io = RING_IO + (s->cursor_before - (GUEST_EA + RING_START)), format = format_word(2, 3, VERTEX_STRIDE, 0);
    const hole_command good[] = {
        { 0x1740, format }, { 0x1744, format },
        { 0x1680, io + VERTEX_DELTA }, { 0x1684, io + VERTEX_DELTA + 12 },
        { 0x181C, io + INDEX_DELTA },
        { 0x1808, 5 },
        { 0x1824, (DRAW_SPLIT - 1u) << 24 }, { 0x1824, DRAW_SPLIT | (INDEX_COUNT - DRAW_SPLIT - 1u) << 24 },
        { 0x1808, 0 },
        { 0x1D6C, 0x800 }, { 0x1D74, s->cursor_after }
    };
    memcpy(c, good, sizeof good);
    return sizeof good / sizeof *good;
}

static void write_hole(const segment* s, const hole_command* c, unsigned n)
{
    uint8_t* hole = g_guest + (s->hole_ea - GUEST_EA);
    memset(hole, 0, 256);
    for (unsigned i = 0; i < n; i++) {
        put_be32(hole + 8 * i, command(c[i].method, 1));
        put_be32(hole + 8 * i + 4, c[i].value);
    }
    put_be32(hole + 8 * n, command(0x100, 7));
}

/* what the lifted path writes: the hole, the index list and the published item */
static void segment_lifted(segment* s, const mesh* m)
{
    hole_command c[HOLE_COMMANDS];
    write_hole(s, c, hole_commands(s, c));
    uint8_t* index = g_guest + (s->cursor_before + INDEX_DELTA - GUEST_EA);
    for (uint32_t i = 0; i < INDEX_COUNT; i++) put_be16(index + 2 * i, (m->seed + i) % VERTICES);

    spu_emesh_published* p = &s->published;
    memset(p, 0, sizeof *p);
    p->item = (spu_egpu_item){ .ea0 = s->cursor_before + VERTEX_DELTA, .need = 20 * VERTICES, .fmt = 1, .numv = VERTICES };
    p->header[0] = 1;
    p->header[1] = 1;   /* more than one bone a vertex */
    p->header[2] = VERTICES;
    p->header[7] = 1;
    p->header[8] = 1;
    fill(s->weights, m->weights_bytes, m->seed);
    fill(s->positions, m->positions_bytes, m->seed + 100);
    p->stream[7] = s->weights;
    p->stream_bytes[7] = m->weights_bytes;
    p->stream[8] = s->positions;
    p->stream_bytes[8] = m->positions_bytes;
    fill(s->palette, sizeof s->palette, m->seed);
    p->palette = s->palette;
    p->matrices = MATRICES;
}

static segment* segment_new(void)
{
    segment* s = (segment*)calloc(1, sizeof *s);
    s->positions = (uint8_t*)malloc(1 << 20);
    return s;
}
static void segment_free(segment* s)
{
    free(s->positions);
    free(s);
}

static int learn_as(const mesh* m, unsigned thread, segment* s)
{
    segment_open(s, m, thread);
    spu_emesh_learn_open(&s->handover);
    segment_lifted(s, m);
    if (spu_emesh_learning()) spu_emesh_learn_item(&s->published);
    return spu_emesh_learn_close(s->cursor_after);
}

static segment* g_segment;
static int learn(const mesh* m) { return learn_as(m, 0, g_segment); }

static spu_emesh_verdict use(const mesh* m)
{
    spu_emesh_verdict why;
    spu_emesh_entry* e = spu_emesh_acquire(&m->key, &why);
    if (!e) return why;
    const spu_emesh_verdict v = spu_emesh_current(e);
    spu_emesh_mark_used(e, spu_egpu_gen());
    spu_emesh_release(e);
    return v;
}

static unsigned long long counted(unsigned counter)
{
    unsigned long long total[SPU_EMESH_COUNTERS];
    spu_emesh_counters_sum(total);
    return total[counter];
}

static void frames(unsigned n)
{
    for (unsigned i = 0; i < n; i++) spu_egpu_frame();
}

static uint8_t* g_ring;

static const spu_emesh_settings k_on = { SPU_EMESH_ON, 0, 4, 32u << 20, 32u << 10 };

/* a fresh store of the given settings on a fresh ring */
static void start(spu_emesh_settings settings)
{
    spu_emesh_set_compare(NULL);
    CHECK(spu_emesh_configure(&settings, &k_tracker) == settings.mode);
    spu_egpu_set_ring(g_ring, RING_BYTES);
    CHECK(spu_emesh_active() == (settings.mode != 0));
}

static void prerequisites(void)
{
    setenv("PS3RECOMP_EDGE_GPUSKIN", "1", 1);
    setenv("PS3_EDGE_RESIDENT", "1", 1);
    setenv("PS3_EDGE_PRESSURE", "1", 1);
    unsetenv("PS3RECOMP_EDGE_GPUSKIN_TEST");
    unsetenv("HZ_POSE_LINK");
    spu_eidx_configure(SPU_EIDX_ON, 0);
    spu_egpu_record_configure(SPU_EGPU_RECORD_ON, 0, 0, &k_tracker);
    spu_edge_bones_set_mode(EDGE_BONES_ON);
}

static int refused(spu_emesh_settings settings) { return spu_emesh_configure(&settings, &k_tracker) == SPU_EMESH_OFF; }

static uint32_t compare_differs(const spu_emesh_dry* native, const spu_emesh_published* lifted, uint32_t cursor)
{
    (void)native; (void)cursor;
    return lifted->matrices == MATRICES ? SPU_EMESH_DIFF_VERTICES : 0;
}

static void test_configuration_refuses_each_missing_prerequisite(void)
{
    spu_emesh_settings off = k_on;
    off.mode = SPU_EMESH_OFF;
    CHECK(spu_emesh_configure(&off, &k_tracker) == SPU_EMESH_OFF && !spu_emesh_active());
    spu_emesh_settings wild = { SPU_EMESH_ON, 0, 99, 1u << 20, 4096u << 10 };
    CHECK(spu_emesh_configure(&wild, &k_tracker) == SPU_EMESH_ON);
    CHECK(spu_emesh_get_settings()->batch == SPU_EMESH_MAX_BATCH && spu_emesh_get_settings()->store_bytes == 8u << 20 &&
          spu_emesh_get_settings()->audit_bytes == 1024u << 10);
    setenv("PS3RECOMP_EDGE_GPUSKIN", "0", 1);
    CHECK(refused(k_on));
    prerequisites();
    setenv("PS3RECOMP_EDGE_GPUSKIN_TEST", "1", 1);
    CHECK(refused(k_on));
    prerequisites();
    spu_eidx_configure(SPU_EIDX_OFF, 0);
    CHECK(refused(k_on));
    prerequisites();
    spu_egpu_record_configure(SPU_EGPU_RECORD_OFF, 0, 0, &k_tracker);
    CHECK(refused(k_on));
    prerequisites();
    spu_edge_bones_set_mode(EDGE_BONES_CHECK);
    CHECK(refused(k_on));
    prerequisites();
    setenv("HZ_POSE_LINK", "1", 1);
    CHECK(refused(k_on));
    prerequisites();
    spu_emesh_settings checking = k_on;
    checking.mode = SPU_EMESH_CHECK;
    spu_emesh_set_compare(NULL);
    CHECK(refused(checking));
    checking.mode = SPU_EMESH_ON;
    checking.check_period = 64;
    CHECK(refused(checking));
    spu_emesh_set_compare(compare_differs);
    CHECK(spu_emesh_configure(&checking, &k_tracker) == SPU_EMESH_ON);
    spu_emesh_set_compare(NULL);
    CHECK(spu_emesh_configure(&k_on, NULL) == SPU_EMESH_OFF);
    setenv("PS3_EDGE_NATIVE_JOB", "0", 1);
    CHECK(spu_emesh_configure_from_env() == SPU_EMESH_OFF);
}

static void test_ring_split(void)
{
    spu_emesh_settings off = k_on;
    off.mode = SPU_EMESH_OFF;
    start(off);
    CHECK(s_span == 112u << 20 && s_floor == 24u << 20 && s_peak == 40u << 20 && s_region == 28u << 20);
    uint32_t at, bytes;
    CHECK(!spu_egpu_static_area(&at, &bytes) && !bytes && !s_emesh_settings.mode);
    start(k_on);
    CHECK(spu_egpu_static_area(&at, &bytes) && at == 80u << 20 && bytes == 32u << 20);
    const uint32_t floor = ((40u << 20) / 3) & ~15u;
    CHECK(s_span == 80u << 20 && s_floor == floor && s_peak == (80u << 20) - 3 * floor && s_region == 20u << 20);
    spu_egpu_set_ring(NULL, 0);
    CHECK(!spu_emesh_active());
    setenv("PS3_EDGE_PRESSURE", "0", 1);
    spu_egpu_set_ring(g_ring, RING_BYTES);
    CHECK(!spu_emesh_active() && !spu_egpu_static_area(&at, &bytes));
    setenv("PS3_EDGE_PRESSURE", "1", 1);
    spu_egpu_set_ring(g_ring, RING_BYTES);
    CHECK(spu_emesh_active());
    spu_egpu_set_ring(g_ring, 64u << 20);
    CHECK(!spu_emesh_active());
    spu_emesh_configure(&off, &k_tracker);
    spu_egpu_set_ring(g_ring, RING_BYTES);
    spu_emesh_configure(&k_on, &k_tracker);
    CHECK(spu_emesh_active() && s_span == 80u << 20);
}

static uint32_t stream_at(const spu_emesh_entry* e, unsigned word) { return word == 7 ? e->item[7] : 4 * e->item[word]; }

static void check_streams_in_area(const mesh* m)
{
    uint32_t at, bytes;
    CHECK(spu_egpu_static_area(&at, &bytes));
    spu_emesh_verdict why;
    spu_emesh_entry* e = spu_emesh_acquire(&m->key, &why);
    CHECK(e != NULL);
    if (!e) return;
    CHECK(stream_at(e, 7) >= at && stream_at(e, 7) + m->weights_bytes <= at + bytes);
    CHECK(stream_at(e, 8) >= at && stream_at(e, 8) + m->positions_bytes <= at + bytes);
    spu_emesh_release(e);
}

static void test_ring_items_never_reach_the_static_area(void)
{
    start(k_on);
    uint32_t at, bytes;
    spu_egpu_static_area(&at, &bytes);
    unsigned long long seed = 1;
    for (unsigned f = 0; f < 200; f++) {
        for (unsigned n = 0; n < 400; n++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            const uint32_t size = 16u + (uint32_t)(seed >> 40) % (f % 7 == 0 ? 1u << 20 : 1u << 17);
            uint32_t word, gen;
            uint8_t* p = spu_egpu_alloc(size, &word, &gen);
            if (!p) break;
            CHECK(4ull * word + size <= at);
            spu_edge_bones_abandon(gen);
        }
        const mesh m = make_mesh(f % MESHES, f % 13, 0);
        learn(&m);
        if (use(&m) == SPU_EMESH_OK) check_streams_in_area(&m);
        frames(1);
    }
    CHECK(at + bytes == RING_BYTES - (16u << 20));
}

static void test_learn_use_change_relearn(void)
{
    start(k_on);
    mesh m = make_mesh(0, 5, 7);
    CHECK(use(&m) == SPU_EMESH_UNKNOWN && !spu_emesh_known(&m.key));
    CHECK(learn(&m) == 1);
    CHECK(spu_emesh_known(&m.key) && use(&m) == SPU_EMESH_OK);
    spu_emesh_verdict why;
    spu_emesh_entry* e = spu_emesh_acquire(&m.key, &why);
    CHECK(e != NULL);
    if (!e) return;
    CHECK(e->ring_bytes == SEGMENT_RING && e->vertex_delta == VERTEX_DELTA && e->index_delta == INDEX_DELTA);
    CHECK(e->patches == 5 && e->hole_words == 23 && e->hole_skip == 7 && e->index_count == INDEX_COUNT);
    CHECK(e->pose_bytes[0] == MATRICES * 48 && !e->pose_bytes[1] && e->item[28] == SPU_EMESH_ITEM_BYTES);
    CHECK(e->item[EDGE_BONES_HEADER_WORD] == EDGE_BONES_DESCRIPTOR_MAGIC && !e->item[6] && !e->item[9]);
    CHECK(e->patch[0].kind == SPU_EMESH_PATCH_OFFSET && e->patch[0].delta == VERTEX_DELTA && e->patch[2].delta == INDEX_DELTA &&
          e->patch[3].kind == SPU_EMESH_PATCH_LABEL && e->patch[4].kind == SPU_EMESH_PATCH_CURSOR && e->patch[4].delta == SEGMENT_RING);
    CHECK(!memcmp(g_ring + stream_at(e, 8), g_segment->positions, m.positions_bytes));
    CHECK(e->index_bytes[1] == 5 && e->index_bytes[3] == 6);
    CHECK((e->index_serial & SPU_EMESH_LIST_SERIAL) != 0);
    spu_emesh_release(e);
    CHECK(learn(&m) == 0);

    /* a noted write in the middle of a stream */
    g_guest[mesh_ea(&m) - GUEST_EA + POSITIONS_AT + 100] ^= 1;
    note_write(mesh_ea(&m) + POSITIONS_AT + 100, 1);
    CHECK(use(&m) == SPU_EMESH_STAMP_MOVED);
    CHECK(use(&m) == SPU_EMESH_UNKNOWN);
    frames(1);
    CHECK(learn(&m) == 1 && use(&m) == SPU_EMESH_OK);

    g_guest[mesh_ea(&m) - GUEST_EA + FORMAT_AT + 3] ^= 1;
    CHECK(use(&m) == SPU_EMESH_HEADER);
    frames(1);
    CHECK(learn(&m) == 1);

    /* an unnoted write in a sentinel window */
    frames(1);
    g_guest[mesh_ea(&m) - GUEST_EA + POSITIONS_AT + 2] ^= 1;
    CHECK(use(&m) == SPU_EMESH_SENTINEL);
}

static void test_a_write_between_open_and_close_drops_the_learn(void)
{
    start(k_on);
    mesh m = make_mesh(1, 1, 0);
    segment* s = g_segment;
    segment_open(s, &m, 0);
    spu_emesh_learn_open(&s->handover);
    CHECK(spu_emesh_learning());
    note_write(mesh_ea(&m) + ATTR_AT + 200, 1);
    segment_lifted(s, &m);
    spu_emesh_learn_item(&s->published);
    CHECK(spu_emesh_learn_close(s->cursor_after) == 0);
    CHECK(use(&m) == SPU_EMESH_UNKNOWN);
    CHECK(counted(SPU_EMESH_C_LEARN_STAMP) == 1);
}

static void test_failures_strike_and_refuse(void)
{
    start(k_on);
    mesh m = make_mesh(2, 1, 0);
    segment* s = g_segment;
    for (unsigned i = 0; i < SPU_EMESH_LEARN_STRIKES; i++) {
        segment_open(s, &m, 0);
        spu_emesh_learn_open(&s->handover);
        CHECK(use(&m) == (i < SPU_EMESH_LEARN_STRIKES ? SPU_EMESH_BUSY : SPU_EMESH_OK));
        CHECK(spu_emesh_learn_close(s->cursor_after) == 0);
    }
    CHECK(counted(SPU_EMESH_C_LEARN_NOT_PUBLISHED) == SPU_EMESH_LEARN_STRIKES);
    CHECK(use(&m) == SPU_EMESH_NOT_LEARNABLE && learn(&m) == 0);
    frames(SPU_EMESH_RETRY_FRAMES);
    CHECK(learn(&m) == 1);

    /* a mesh whose page is written every frame stops being learned */
    mesh moving = make_mesh(3, 2, 0);
    unsigned learned = 0;
    for (unsigned i = 0; i < 10; i++) {
        learned += (unsigned)learn(&moving);
        note_write(mesh_ea(&moving), PAGE);
        use(&moving);
        frames(1);
    }
    CHECK(learned == SPU_EMESH_LEARN_STRIKES && use(&moving) == SPU_EMESH_NOT_LEARNABLE);

    mesh wrapped = make_mesh(4, 3, 0);
    segment_open(s, &wrapped, 0);
    spu_emesh_learn_open(&s->handover);
    segment_lifted(s, &wrapped);
    spu_emesh_learn_item(&s->published);
    CHECK(spu_emesh_learn_close(s->cursor_before) == 0 && use(&wrapped) == SPU_EMESH_UNKNOWN);

    mesh other_format = make_mesh(5, 3, 0);
    segment_open(s, &other_format, 0);
    spu_emesh_learn_open(&s->handover);
    segment_lifted(s, &other_format);
    s->published.item.fmt = 3;
    spu_emesh_learn_item(&s->published);
    CHECK(spu_emesh_learn_close(s->cursor_after) == 0 && use(&other_format) == SPU_EMESH_NOT_LEARNABLE);

    mesh halted = make_mesh(6, 3, 0);
    segment_open(s, &halted, 0);
    spu_emesh_learn_open(&s->handover);
    spu_emesh_learn_drop();
    CHECK(!spu_emesh_learning() && learn(&halted) == 1);
}

static void test_a_stamped_index_list_is_taken_from_the_store(void)
{
    start(k_on);
    mesh m = make_mesh(7, 9, 0);
    segment* s = g_segment;
    segment_open(s, &m, 0);
    spu_emesh_learn_open(&s->handover);
    segment_lifted(s, &m);
    uint8_t* index = g_guest + (s->cursor_before + INDEX_DELTA - GUEST_EA);
    uint8_t list[2 * INDEX_COUNT + 24] = { 0 };
    memcpy(list, index, 2 * INDEX_COUNT);
    uint8_t stamp[SPU_EIDX_STAMP_BYTES];
    CHECK(spu_eidx_publish(list, s->cursor_before + INDEX_DELTA, sizeof list, INDEX_COUNT, 1, stamp) != 0);
    memcpy(index, stamp, sizeof stamp);
    spu_emesh_learn_item(&s->published);
    CHECK(spu_emesh_learn_close(s->cursor_after) == 1);
    spu_emesh_verdict why;
    spu_emesh_entry* e = spu_emesh_acquire(&m.key, &why);
    CHECK(e && !memcmp(e->index_bytes, list, 2 * INDEX_COUNT));
    if (e) spu_emesh_release(e);
    spu_eidx_revoke_range(s->cursor_before + INDEX_DELTA, s->cursor_before + INDEX_DELTA + sizeof list);

    mesh lost = make_mesh(8, 9, 0);
    segment_open(s, &lost, 0);
    spu_emesh_learn_open(&s->handover);
    segment_lifted(s, &lost);
    memcpy(g_guest + (s->cursor_before + INDEX_DELTA - GUEST_EA), stamp, sizeof stamp);
    spu_emesh_learn_item(&s->published);
    CHECK(spu_emesh_learn_close(s->cursor_after) == 0 && counted(SPU_EMESH_C_LEARN_DROPPED) == 1);
}

/* the positions in hole_commands() of the words the faults below change */
enum { AT_FORMAT_0, AT_FORMAT_1, AT_ARRAY_0, AT_ARRAY_1, AT_INDEX, AT_BEGIN, AT_DRAW_0, AT_DRAW_1, AT_END, AT_LABEL, AT_CURSOR };

typedef enum { FAULT_VALUE, FAULT_DROP, FAULT_TWICE, FAULT_SWAP_NEXT, FAULT_METHOD, FAULT_INDEX_VALUE } fault_kind;

typedef struct {
    const char* rule;
    fault_kind kind;
    unsigned at;
    uint32_t value;   /* FAULT_VALUE: added to the word; FAULT_METHOD: the method; FAULT_INDEX_VALUE: the list's index */
} fault;

static unsigned apply_fault(const fault* f, hole_command* c, unsigned n)
{
    if (f->kind == FAULT_VALUE) c[f->at].value += f->value;
    else if (f->kind == FAULT_METHOD) c[f->at].method = f->value;
    else if (f->kind == FAULT_DROP) {
        memmove(c + f->at, c + f->at + 1, (n - f->at - 1) * sizeof *c);
        n--;
    } else if (f->kind == FAULT_TWICE) {
        memmove(c + f->at + 1, c + f->at, (n - f->at) * sizeof *c);
        n++;
    } else if (f->kind == FAULT_SWAP_NEXT) {
        const hole_command t = c[f->at];
        c[f->at] = c[f->at + 1];
        c[f->at + 1] = t;
    }
    return n;
}

static void test_a_hole_that_could_draw_unseen_is_refused(void)
{
    static const fault k_faults[] = {
        { "no index array word", FAULT_DROP, AT_INDEX, 0 },
        { "two index array words", FAULT_TWICE, AT_INDEX, 0 },
        { "indices start inside the ring range", FAULT_VALUE, AT_INDEX, 0x40 },
        { "register 0 never set", FAULT_DROP, AT_ARRAY_0, 0 },
        { "register 0 set twice", FAULT_TWICE, AT_ARRAY_0, 0 },
        { "register 0 past the first vertex", FAULT_VALUE, AT_ARRAY_0, VERTEX_STRIDE },
        { "register 0 inside the first vertex", FAULT_VALUE, AT_ARRAY_0, 4 },
        { "register 0 without a format word", FAULT_DROP, AT_FORMAT_0, 0 },
        { "register 0 of size 0", FAULT_VALUE, AT_FORMAT_0, 0u - (3u << 4) },
        { "register 0 of type 0", FAULT_VALUE, AT_FORMAT_0, 0u - 2u },
        { "another register starts past the first vertex", FAULT_VALUE, AT_ARRAY_1, VERTEX_STRIDE - 12 },
        { "another register starts before the first vertex", FAULT_VALUE, AT_ARRAY_1, 0u - 16u },
        { "another register set twice", FAULT_TWICE, AT_ARRAY_1, 0 },
        { "another register without a format word", FAULT_DROP, AT_FORMAT_1, 0 },
        { "a stride that is not the vertex size", FAULT_VALUE, AT_FORMAT_1, 4u << 8 },
        { "a divider", FAULT_VALUE, AT_FORMAT_0, 1u << 16 },
        { "no begin", FAULT_DROP, AT_BEGIN, 0 },
        { "two begins", FAULT_TWICE, AT_BEGIN, 0 },
        { "no end", FAULT_DROP, AT_END, 0 },
        { "two ends", FAULT_TWICE, AT_END, 0 },
        { "an array word after the begin", FAULT_SWAP_NEXT, AT_INDEX, 0 },
        { "a draw word after the end", FAULT_SWAP_NEXT, AT_DRAW_1, 0 },
        { "draws that do not start at index 0", FAULT_VALUE, AT_DRAW_0, 1 },
        { "a gap between the draws", FAULT_VALUE, AT_DRAW_1, 1 },
        { "draws short of the index count", FAULT_DROP, AT_DRAW_1, 0 },
        { "draws past the index count", FAULT_VALUE, AT_DRAW_1, 1u << 24 },
        { "a draw without the index list", FAULT_METHOD, AT_LABEL - 4, 0x1814 },
        { "an index equal to numv", FAULT_INDEX_VALUE, 0, VERTICES },
        { "an index of 256 over numv", FAULT_INDEX_VALUE, 0, 0x100 },
    };
    start(k_on);
    segment* s = g_segment;
    for (unsigned i = 0; i < sizeof k_faults / sizeof *k_faults; i++) {
        const fault* f = &k_faults[i];
        const mesh m = make_mesh(i, i, i);
        const unsigned long long before = counted(SPU_EMESH_C_LEARN_UNMARKED);
        segment_open(s, &m, 0);
        spu_emesh_learn_open(&s->handover);
        segment_lifted(s, &m);
        hole_command c[HOLE_COMMANDS];
        unsigned n = hole_commands(s, c);
        if (f->kind == FAULT_METHOD) c[n].method = f->value, c[n++].value = 0;
        else n = apply_fault(f, c, n);
        write_hole(s, c, n);
        if (f->kind == FAULT_INDEX_VALUE)
            put_be16(g_guest + (s->cursor_before + INDEX_DELTA - GUEST_EA) + 2 * (INDEX_COUNT - 1), f->value);
        spu_emesh_learn_item(&s->published);
        const int made = spu_emesh_learn_close(s->cursor_after);
        const int refused_and_counted =
            !made && use(&m) == SPU_EMESH_NOT_LEARNABLE && counted(SPU_EMESH_C_LEARN_UNMARKED) == before + 1;
        if (!refused_and_counted) printf("FAIL unmarked rule: %s\n", f->rule);
        CHECK(refused_and_counted);
        frames(1);
    }
    CHECK(!counted(SPU_EMESH_C_LEARNED) && !counted(SPU_EMESH_C_LEARN_SHAPE));
}

static struct spu_emesh_entry* g_gap_retires;
static void test_acquire_gap(struct spu_emesh_entry* entry)
{
    if (entry == g_gap_retires) spu_emesh_retire(entry);
}

static void test_acquire_looks_again_after_taking_the_reference(void)
{
    start(k_on);
    mesh m = make_mesh(9, 1, 0);
    CHECK(learn(&m) == 1);
    spu_emesh_verdict why;
    spu_emesh_entry* e = spu_emesh_acquire(&m.key, &why);
    if (!e) return;
    spu_emesh_release(e);
    g_gap_retires = e;
    CHECK(spu_emesh_acquire(&m.key, &why) == NULL);
    g_gap_retires = NULL;
    CHECK(e->readers == 0);
}

/* meshes whose keys share one set of the table */
static void colliding(mesh* out, unsigned n, uint32_t first_id)
{
    uint32_t variant = 0;
    spu_emesh_entry* set = NULL;
    for (unsigned i = 0; i < n; i++) {
        out[i] = make_mesh(first_id + i, first_id + i, 0);
        for (;; variant++) {
            out[i].key.variant = variant;
            if (!set) set = emesh_set_of(&out[i].key);
            if (emesh_set_of(&out[i].key) == set) break;
        }
        variant++;
    }
}

static void test_a_slot_is_reused_only_after_the_frames_the_contract_states(void)
{
    start(k_on);
    mesh m[SPU_EMESH_WAYS + 1];
    colliding(m, SPU_EMESH_WAYS + 1, 10);
    for (unsigned i = 0; i < SPU_EMESH_WAYS; i++) CHECK(learn(&m[i]) == 1);
    for (unsigned i = 0; i < SPU_EMESH_WAYS; i++) CHECK(use(&m[i]) == SPU_EMESH_OK);
    for (unsigned f = 1; f < SPU_EMESH_REUSE_FRAMES; f++) {
        frames(1);
        CHECK(learn(&m[SPU_EMESH_WAYS]) == 0);
    }
    frames(1);
    for (unsigned i = 1; i < SPU_EMESH_WAYS; i++) use(&m[i]);
    CHECK(learn(&m[SPU_EMESH_WAYS]) == 1);
    CHECK(use(&m[0]) == SPU_EMESH_UNKNOWN && use(&m[SPU_EMESH_WAYS]) == SPU_EMESH_OK);
    CHECK(counted(SPU_EMESH_C_REPLACED) == 1 && counted(SPU_EMESH_C_LEARN_NO_SLOT) >= 1);

    /* a held reference blocks reuse whatever the age */
    spu_emesh_verdict why;
    spu_emesh_entry* held = spu_emesh_acquire(&m[1].key, &why);
    CHECK(held != NULL);
    frames(2 * SPU_EMESH_REUSE_FRAMES);
    for (unsigned i = 2; i <= SPU_EMESH_WAYS; i++) use(&m[i]);
    CHECK(learn(&m[0]) == 0);
    if (held) spu_emesh_release(held);
    CHECK(learn(&m[0]) == 1);
}

static void test_learn_limit_per_frame(void)
{
    start(k_on);
    unsigned learned = 0;
    for (unsigned i = 0; i < SPU_EMESH_LEARN_PER_FRAME + 6; i++) {
        const mesh m = make_mesh(i, i, i);
        learned += (unsigned)learn(&m);
    }
    CHECK(learned == SPU_EMESH_LEARN_PER_FRAME && counted(SPU_EMESH_C_LEARN_LATER) == 6);
}

static spu_emesh_stamp vertex_stamp_of(const spu_emesh_entry* e, uint32_t ea0, uint32_t item_word, uint32_t gen)
{
    return spu_emesh_vertex_stamp(ea0, item_word, gen, e->slot, e->serial);
}

static int g_materializer_result = 1;
static int fake_materializer(const spu_egpu_item* item, const uint8_t* ring, uint8_t* host)
{
    CHECK(ring == g_ring);
    if (g_materializer_result) memset(host, (int)(item->numv & 0xFF), 16);
    return g_materializer_result;
}

static void test_views_of_both_stamps(void)
{
    start(k_on);
    mesh m[SPU_EMESH_WAYS + 1];
    colliding(m, SPU_EMESH_WAYS + 1, 10);
    for (unsigned i = 0; i < SPU_EMESH_WAYS; i++) CHECK(learn(&m[i]) == 1);
    spu_emesh_verdict why;
    spu_emesh_entry* e = spu_emesh_acquire(&m[0].key, &why);
    if (!e) return;
    spu_emesh_release(e);
    frames(5);
    const uint32_t ea0 = 0x20000100, iea = 0x20000500, item_word = 0x1234;
    const uint32_t made = spu_egpu_gen();
    const spu_emesh_stamp vs = vertex_stamp_of(e, ea0, item_word, made);
    const spu_emesh_stamp is = spu_emesh_index_stamp(iea, e->slot, e->index_count, e->serial);
    uint8_t vh[16], ih[16];
    memcpy(vh, vs.w, 16);
    memcpy(ih, is.w, 16);
    for (unsigned age = 0; age <= 5; age++) {
        spu_egpu_item item;
        const int found = spu_emesh_vertex_view(vh, ea0, &item);
        CHECK(found == (age < 4));
        if (found) {
            CHECK(item.ea0 == ea0 && item.hdr == item_word && item.gen == made && item.numv == VERTICES && item.need == 20 * VERTICES);
            CHECK(item.seq & SPU_EMESH_ITEM_SEQ);
            CHECK(spu_egpu_gpu_ok(&item) == (age <= 2));
            CHECK(e->last_used == spu_egpu_gen());
        }
        spu_eidx_view view;
        spu_emesh_entry* hold;
        CHECK(spu_emesh_index_view(ih, iea, &view, &hold) == 1);
        if (hold) {
            CHECK(view.ea == iea && view.count == INDEX_COUNT && view.size == 2 * INDEX_COUNT && view.stamped && view.bytes == e->index_bytes);
            CHECK(view.serial == e->index_serial && view.hash == e->index_hash && e->readers == 1);
            spu_emesh_index_release(hold);
        }
        frames(1);
    }
    CHECK(e->readers == 0);
    spu_egpu_item item;
    spu_eidx_view view;
    spu_emesh_entry* hold;
    spu_emesh_stamp aged = vertex_stamp_of(e, ea0, item_word, spu_egpu_gen() - 65536u);
    memcpy(vh, aged.w, 16);
    CHECK(!spu_emesh_vertex_view(vh, ea0, &item));
    aged = vertex_stamp_of(e, ea0, item_word, spu_egpu_gen());
    memcpy(vh, aged.w, 16);
    CHECK(spu_emesh_vertex_view(vh, ea0, &item));
    CHECK(!spu_emesh_vertex_view(vh, ea0 + 16, &item));
    CHECK(!spu_emesh_index_view(ih, iea + 16, &view, &hold) && !hold);

    spu_emesh_retire(e);
    CHECK(spu_emesh_vertex_view(vh, ea0, &item));
    CHECK(spu_emesh_index_view(ih, iea, &view, &hold));
    spu_emesh_index_release(hold);

    uint8_t real[2 * INDEX_COUNT];
    memset(real, 0, sizeof real);
    CHECK(spu_emesh_materialize_index(ih, iea, real) == 1 && real[1] == 10 && real[2 * INDEX_COUNT - 1] == (10 + INDEX_COUNT - 1) % VERTICES);
    spu_emesh_set_vertex_materializer(fake_materializer);
    CHECK(spu_emesh_materialize_vertices(&item, real) == 1 && real[0] == VERTICES);
    g_materializer_result = 0;
    CHECK(spu_emesh_materialize_vertices(&item, real) == 0);
    g_materializer_result = 1;

    /* the slot goes to another mesh: both stamps are of an entry that is gone */
    frames(SPU_EMESH_REUSE_FRAMES);
    for (unsigned i = 1; i < SPU_EMESH_WAYS; i++) use(&m[i]);
    CHECK(learn(&m[SPU_EMESH_WAYS]) == 1);
    aged = spu_emesh_vertex_stamp(ea0, item_word, spu_egpu_gen(), e->slot, e->serial - 9u);
    memcpy(vh, aged.w, 16);
    CHECK(!spu_emesh_vertex_view(vh, ea0, &item));
    CHECK(!spu_emesh_index_view(ih, iea, &view, &hold));
}

static void audit_laps(unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        frames(1);
        spu_emesh_audit_step();
    }
}

static void test_the_audit_outcomes(void)
{
    start(k_on);
    mesh clean = make_mesh(1, 1, 0), late = make_mesh(2, 2, 0), missed = make_mesh(3, 3, 0);
    CHECK(learn(&clean) == 1 && learn(&late) == 1 && learn(&missed) == 1);
    audit_laps(8);
    CHECK(counted(SPU_EMESH_C_AUDIT_LAPS) >= 1 && counted(SPU_EMESH_C_AUDIT_BYTES) >= 3 * 0x3000);
    CHECK(!counted(SPU_EMESH_C_AUDIT_LATE) && !counted(SPU_EMESH_C_AUDIT_MISSED));
    CHECK(use(&clean) == SPU_EMESH_OK && use(&late) == SPU_EMESH_OK);
    const unsigned long long one_frame = counted(SPU_EMESH_C_AUDIT_BYTES);
    frames(1);
    spu_emesh_audit_step();
    spu_emesh_audit_step();
    CHECK(counted(SPU_EMESH_C_AUDIT_BYTES) - one_frame <= 32u << 10);

    /* the tracker's note comes after the audit saw the change */
    g_guest[mesh_ea(&late) - GUEST_EA + POSITIONS_AT + 0x900] ^= 1;
    spu_emesh_verdict why;
    for (unsigned i = 0; i < 40; i++) {
        audit_laps(1);
        spu_emesh_entry* e = spu_emesh_acquire(&late.key, &why);
        if (!e) break;
        spu_emesh_release(e);
    }
    CHECK(use(&late) == SPU_EMESH_UNKNOWN);
    note_write(mesh_ea(&late) + POSITIONS_AT + 0x900, 1);
    audit_laps(1);
    CHECK(counted(SPU_EMESH_C_AUDIT_LATE) == 1 && !counted(SPU_EMESH_C_AUDIT_MISSED));

    g_distrusted = 0;
    g_guest[mesh_ea(&missed) - GUEST_EA + ATTR_AT + 0x900] ^= 1;
    audit_laps(40);
    CHECK(counted(SPU_EMESH_C_AUDIT_MISSED) == 1 && counted(SPU_EMESH_C_AUDIT_LATE) == 1);
    CHECK(g_distrusted == SPU_EMESH_AUDIT_BLOCK);
    CHECK(use(&missed) == SPU_EMESH_NOT_LEARNABLE);
    frames(2 * SPU_EMESH_RETRY_FRAMES);
    CHECK(learn(&missed) == 0 && use(&missed) == SPU_EMESH_NOT_LEARNABLE);
    CHECK(use(&clean) == SPU_EMESH_OK);
}

static void test_a_comparison_that_differs_refuses_the_mesh(void)
{
    spu_emesh_settings check = k_on;
    check.mode = SPU_EMESH_CHECK;
    spu_emesh_set_compare(compare_differs);
    CHECK(spu_emesh_configure(&check, &k_tracker) == SPU_EMESH_CHECK);
    spu_egpu_set_ring(g_ring, RING_BYTES);
    mesh m = make_mesh(1, 1, 0);
    CHECK(learn(&m) == 1);
    segment* s = g_segment;
    segment_open(s, &m, 0);
    spu_emesh_learn_open(&s->handover);
    CHECK(spu_emesh_learning());
    segment_lifted(s, &m);
    spu_emesh_dry dry;
    memset(&dry, 0, sizeof dry);
    spu_emesh_verdict why;
    dry.entry = spu_emesh_acquire(&m.key, &why);
    CHECK(spu_emesh_compare(&dry, 0) == SPU_EMESH_DIFF_NOT_PUBLISHED);
    spu_emesh_learn_item(&s->published);
    CHECK(spu_emesh_compare(&dry, s->cursor_after) == SPU_EMESH_DIFF_VERTICES);
    if (dry.entry) spu_emesh_release(dry.entry);
    CHECK(spu_emesh_learn_close(s->cursor_after) == 0);
    CHECK(use(&m) == SPU_EMESH_NOT_LEARNABLE && learn(&m) == 0);
    CHECK(counted(SPU_EMESH_C_COMPARED) == 1 && counted(SPU_EMESH_C_NOT_PUBLISHED) == 1 && counted(SPU_EMESH_C_DIFF + 2) == 1);
    spu_emesh_set_compare(NULL);
}

static uint32_t store_used(void)
{
    uint32_t ready, refused_count, store, host;
    spu_emesh_occupancy(&ready, &refused_count, &store, &host);
    return store;
}

static void test_streams_are_shared_and_outlive_one_user(void)
{
    start(k_on);
    mesh pair[SPU_EMESH_WAYS + 1];
    colliding(pair, SPU_EMESH_WAYS + 1, 20);
    for (unsigned i = 0; i < SPU_EMESH_WAYS; i++) pair[i].positions_bytes = 16 * VERTICES;
    pair[1].seed = pair[0].seed;
    CHECK(learn(&pair[0]) == 1);
    const uint32_t one = store_used();
    CHECK(learn(&pair[1]) == 1);
    CHECK(store_used() == one);
    spu_emesh_verdict why;
    spu_emesh_entry* b = spu_emesh_acquire(&pair[1].key, &why);
    if (!b) return;
    const uint32_t shared_at = stream_at(b, 8);
    spu_emesh_release(b);
    for (unsigned i = 2; i < SPU_EMESH_WAYS; i++) CHECK(learn(&pair[i]) == 1);
    frames(SPU_EMESH_REUSE_FRAMES);
    for (unsigned i = 1; i < SPU_EMESH_WAYS; i++) use(&pair[i]);
    CHECK(learn(&pair[SPU_EMESH_WAYS]) == 1);
    uint8_t expected[16 * VERTICES];
    fill(expected, sizeof expected, pair[1].seed + 100);
    CHECK(!memcmp(g_ring + shared_at, expected, sizeof expected));
}

static void test_equal_hashes_do_not_share_different_bytes(void)
{
    start(k_on);
    g_force_share_collision = 1;
    mesh a = make_mesh(1, 1, 0), b = make_mesh(2, 2, 0);
    CHECK(learn(&a) == 1 && learn(&b) == 1);
    g_force_share_collision = 0;
    spu_emesh_verdict why;
    spu_emesh_entry* ea = spu_emesh_acquire(&a.key, &why);
    spu_emesh_entry* eb = spu_emesh_acquire(&b.key, &why);
    if (!ea || !eb) return;
    CHECK(stream_at(ea, 8) != stream_at(eb, 8) && ea->index_bytes != eb->index_bytes);
    uint8_t expected[16 * VERTICES];
    fill(expected, sizeof expected, b.seed + 100);
    CHECK(!memcmp(g_ring + stream_at(eb, 8), expected, sizeof expected));
    CHECK(eb->index_bytes[1] == 2);
    spu_emesh_release(ea);
    spu_emesh_release(eb);
}

static void test_a_store_that_is_too_small(void)
{
    spu_emesh_settings small = k_on;
    small.store_bytes = 8u << 20;
    start(small);
    enum { BIG = 20 };
    mesh m[BIG + 1];
    unsigned learned = 0;
    for (unsigned i = 0; i < BIG + 1; i++) {
        m[i] = make_mesh(i, i, 0);
        m[i].positions_bytes = 512 << 10;
    }
    for (unsigned i = 0; i < BIG; i++) learned += (unsigned)learn(&m[i]);
    CHECK(learned == 15 && counted(SPU_EMESH_C_LEARN_NO_SPACE) == BIG - 15);
    CHECK(store_used() <= 8u << 20);
    for (unsigned i = 0; i < learned; i++) CHECK(use(&m[i]) == SPU_EMESH_OK);
    frames(29);
    for (unsigned i = 1; i < learned; i++) use(&m[i]);
    CHECK(learn(&m[BIG]) == 0);
    frames(1);
    for (unsigned i = 1; i < learned; i++) use(&m[i]);
    CHECK(learn(&m[BIG]) == 1);
    CHECK(use(&m[0]) == SPU_EMESH_UNKNOWN && use(&m[1]) == SPU_EMESH_OK);
    check_streams_in_area(&m[BIG]);
}

static void (*g_walk_gap)(void);
static void test_walk_gap(void)
{
    if (g_walk_gap) g_walk_gap();
}

/* the stamps the current frame has written; the lock stands for "no frame starts while a segment is being drawn" */
typedef struct {
    const mesh* m;
    uint8_t head[16];
    uint32_t ea0;
} drawn;
static pthread_mutex_t g_frame_lock = PTHREAD_MUTEX_INITIALIZER;
static drawn g_drawn[2 * SPU_EMESH_WAYS];
static unsigned g_drawn_count;
static unsigned long long g_drawn_checked, g_drawn_lost;

static void draw(const mesh* m, spu_emesh_entry* e)
{
    pthread_mutex_lock(&g_frame_lock);
    const uint32_t gen = spu_egpu_gen(), ea0 = 0x20000000u + m->id * 64u;
    spu_emesh_mark_used(e, gen);
    unsigned i = 0;
    while (i < g_drawn_count && g_drawn[i].m != m) i++;
    if (i == g_drawn_count && i < sizeof g_drawn / sizeof *g_drawn) {
        const spu_emesh_stamp stamp = spu_emesh_vertex_stamp(ea0, 0x40 + m->id, gen, e->slot, e->serial);
        g_drawn[i].m = m;
        g_drawn[i].ea0 = ea0;
        memcpy(g_drawn[i].head, stamp.w, sizeof g_drawn[i].head);
        g_drawn_count++;
    }
    pthread_mutex_unlock(&g_frame_lock);
}

static void end_frame(void)
{
    pthread_mutex_lock(&g_frame_lock);
    for (unsigned i = 0; i < g_drawn_count; i++) {
        spu_egpu_item item;
        g_drawn_checked++;
        g_drawn_lost += !spu_emesh_vertex_view(g_drawn[i].head, g_drawn[i].ea0, &item);
    }
    g_drawn_count = 0;
    frames(1);
    pthread_mutex_unlock(&g_frame_lock);
}

/* a writer that was slow between reading the frame number and walking the table */
static void slow_writer(void)
{
    static _Thread_local unsigned calls;
    const struct timespec pause = { 0, 1000000 * (long)(calls++ % 8) };
    nanosleep(&pause, NULL);
}

/* 4 readers hold entries while 2 learners replace them and the frames go by: what a reader holds must not change under it */
static mesh g_stress[2 * SPU_EMESH_WAYS];
static int g_stress_stop, g_stress_bad;
static unsigned long long g_stress_reads;

static void* stress_reader(void* argument)
{
    unsigned long long seed = (uintptr_t)argument + 1;
    while (!__atomic_load_n(&g_stress_stop, __ATOMIC_ACQUIRE)) {
        seed = seed * 6364136223846793005ull + 1;
        /* the meshes in use move on, so the ones left behind grow old enough to be replaced */
        const mesh* m = &g_stress[(spu_egpu_gen() / 16 + (seed >> 33) % 4) % (2 * SPU_EMESH_WAYS)];
        spu_emesh_verdict why;
        spu_emesh_entry* e = spu_emesh_acquire(&m->key, &why);
        if (!e) { spu_emesh_known(&m->key); continue; }
        draw(m, e);
        int bad = e->key.variant != m->key.variant || e->index_count != INDEX_COUNT || spu_emesh_current(e) != SPU_EMESH_OK;
        for (unsigned pass = 0; pass < 3 && !bad; pass++)
            for (uint32_t i = 0; i < INDEX_COUNT; i += 17)
                bad |= e->index_bytes[2 * i + 1] != (uint8_t)((m->seed + i) % VERTICES);
        const spu_emesh_stamp is = spu_emesh_index_stamp(0x20000000, e->slot, e->index_count, e->serial);
        uint8_t head[16];
        memcpy(head, is.w, 16);
        spu_eidx_view view;
        spu_emesh_entry* hold;
        if (spu_emesh_index_view(head, 0x20000000, &view, &hold)) spu_emesh_index_release(hold);
        else bad = 1;
        spu_emesh_release(e);
        if (bad) __atomic_store_n(&g_stress_bad, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_stress_reads, 1, __ATOMIC_RELAXED);
    }
    return NULL;
}

static void* stress_learner(void* argument)
{
    const unsigned thread = (unsigned)(uintptr_t)argument;
    segment* s = segment_new();
    unsigned long long seed = thread + 99;
    while (!__atomic_load_n(&g_stress_stop, __ATOMIC_ACQUIRE)) {
        seed = seed * 6364136223846793005ull + 1;
        learn_as(&g_stress[(spu_egpu_gen() / 16 + (seed >> 33) % 4) % (2 * SPU_EMESH_WAYS)], thread, s);
        spu_emesh_audit_step();
    }
    segment_free(s);
    return NULL;
}

static void test_replacement_under_concurrent_readers(void)
{
    start(k_on);
    colliding(g_stress, 2 * SPU_EMESH_WAYS, 40);
    pthread_t thread[READERS + LEARNERS];
    g_stress_stop = 0;
    g_walk_gap = slow_writer;
    for (unsigned i = 0; i < READERS; i++) pthread_create(&thread[i], NULL, stress_reader, (void*)(uintptr_t)i);
    for (unsigned i = 0; i < LEARNERS; i++) pthread_create(&thread[READERS + i], NULL, stress_learner, (void*)(uintptr_t)(i + 1));
    const struct timespec pause = { 0, 2000000 };
    for (unsigned f = 0; f < STRESS_FRAMES; f++) {
        nanosleep(&pause, NULL);
        end_frame();
    }
    __atomic_store_n(&g_stress_stop, 1, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < READERS + LEARNERS; i++) pthread_join(thread[i], NULL);
    g_walk_gap = NULL;
    CHECK(g_drawn_checked > STRESS_FRAMES && !g_drawn_lost);
    printf("stamps checked at frame ends %llu, lost %llu\n", g_drawn_checked, g_drawn_lost);
    CHECK(!g_stress_bad && g_stress_reads > 100);
    CHECK(counted(SPU_EMESH_C_LEARNED) > 2 * SPU_EMESH_WAYS && counted(SPU_EMESH_C_REPLACED) > 0);
    printf("stress: reads %llu learned %llu replaced %llu no_slot %llu\n", g_stress_reads, counted(SPU_EMESH_C_LEARNED),
           counted(SPU_EMESH_C_REPLACED), counted(SPU_EMESH_C_LEARN_NO_SLOT));
}

static const mesh* g_gap_meshes;
static unsigned g_gap_mesh_count;
static void use_in_a_new_frame(void)
{
    g_walk_gap = NULL;
    frames(1);
    for (unsigned i = 0; i < g_gap_mesh_count; i++) use(&g_gap_meshes[i]);
}

static void test_a_use_after_the_frame_number_was_read_keeps_the_entry(void)
{
    start(k_on);
    mesh one = make_mesh(0, 1, 0);
    CHECK(learn(&one) == 1);
    spu_emesh_verdict why;
    spu_emesh_entry* e = spu_emesh_acquire(&one.key, &why);
    if (!e) return;
    spu_emesh_release(e);
    frames(40);
    const uint32_t read = spu_egpu_gen();
    frames(1);
    use(&one);
    CHECK(!emesh_seize(e, read, SPU_EMESH_REUSE_FRAMES) && use(&one) == SPU_EMESH_OK);

    /* the search for room */
    frames(40);
    g_gap_meshes = &one;
    g_gap_mesh_count = 1;
    g_walk_gap = use_in_a_new_frame;
    pthread_mutex_lock(&s_emesh_mu);
    CHECK(emesh_evict_one() == 0);
    pthread_mutex_unlock(&s_emesh_mu);
    CHECK(use(&one) == SPU_EMESH_OK);

    /* the claim of a way in a full set */
    start(k_on);
    mesh m[SPU_EMESH_WAYS + 1];
    colliding(m, SPU_EMESH_WAYS + 1, 10);
    for (unsigned i = 0; i < SPU_EMESH_WAYS; i++) CHECK(learn(&m[i]) == 1);
    frames(SPU_EMESH_REUSE_FRAMES);
    g_gap_meshes = m;
    g_gap_mesh_count = SPU_EMESH_WAYS;
    g_walk_gap = use_in_a_new_frame;
    CHECK(learn(&m[SPU_EMESH_WAYS]) == 0);
    for (unsigned i = 0; i < SPU_EMESH_WAYS; i++) CHECK(use(&m[i]) == SPU_EMESH_OK);
}

/* a write without a note between the lifted path's read and learn_close: the hashes would describe bytes the streams do not hold */
static void test_an_unnoted_write_during_a_learn_refuses_it(void)
{
    start(k_on);
    mesh m = make_mesh(1, 1, 0);
    segment* s = g_segment;
    segment_open(s, &m, 0);
    spu_emesh_learn_open(&s->handover);
    segment_lifted(s, &m);
    spu_emesh_learn_item(&s->published);
    g_guest[mesh_ea(&m) - GUEST_EA + POSITIONS_AT + 0x900] ^= 1;
    CHECK(spu_emesh_learn_close(s->cursor_after) == 0 && use(&m) == SPU_EMESH_UNKNOWN);
    CHECK(counted(SPU_EMESH_C_LEARN_STAMP) == 1);
}

/* a proved stream is not read, except while what is decoded now goes into the store */
static void test_the_edge_record_compares_while_a_learn_is_open(void)
{
    start(k_on);
    enum { BYTES = 256, STALE_AT = 100 };
    const uint32_t ea = GUEST_EA + 0x300000;
    const uint8_t* live = g_guest + (ea - GUEST_EA);
    fill(g_guest + (ea - GUEST_EA), BYTES, 9);
    uint8_t copy[BYTES];
    memcpy(copy, live, BYTES);
    const spu_egpu_record_source source = { .valid = 1, .records = { ea, BYTES }, .records_live = live };
    spu_egpu_record_set_source(&source);
    spu_egpu_proof proof;
    memset(&proof, 0, sizeof proof);
    CHECK(spu_egpu_record_equal(&proof, SPU_EGPU_RECORD_STREAM_RECORDS, copy, live, BYTES));
    copy[STALE_AT] ^= 1;
    CHECK(spu_egpu_record_equal(&proof, SPU_EGPU_RECORD_STREAM_RECORDS, copy, live, BYTES));
    mesh m = make_mesh(2, 2, 0);
    segment_open(g_segment, &m, 0);
    spu_emesh_learn_open(&g_segment->handover);
    CHECK(!spu_egpu_record_equal(&proof, SPU_EGPU_RECORD_STREAM_RECORDS, copy, live, BYTES));
    spu_emesh_learn_drop();
    spu_egpu_record_set_source(NULL);
}

static void test_kinds_no_run_has_compared_stay_lifted(void)
{
    start(k_on);
    segment* s = g_segment;
    for (unsigned kind = 0; kind < 2; kind++) {
        mesh m = make_mesh(kind, kind, 0);
        segment_open(s, &m, 0);
        spu_emesh_learn_open(&s->handover);
        segment_lifted(s, &m);
        if (!kind) s->published.header[1] = 0;
        else {
            s->published.header[17] = 1;
            s->published.stream[17] = s->positions;
            s->published.stream_bytes[17] = 64;
        }
        spu_emesh_learn_item(&s->published);
        CHECK(spu_emesh_learn_close(s->cursor_after) == 0 && use(&m) == SPU_EMESH_NOT_LEARNABLE);
    }
    CHECK(counted(SPU_EMESH_C_LEARN_ONE_BONE) == 1 && counted(SPU_EMESH_C_LEARN_UNSKINNED) == 1);
    CHECK(counted(SPU_EMESH_C_LEARN_FORMAT) == 2);
}

static unsigned long long audit_one_lap(void)
{
    const unsigned long long laps = counted(SPU_EMESH_C_AUDIT_LAPS), bytes = counted(SPU_EMESH_C_AUDIT_BYTES);
    while (counted(SPU_EMESH_C_AUDIT_LAPS) == laps) audit_laps(1);
    return counted(SPU_EMESH_C_AUDIT_BYTES) - bytes;
}

static void test_the_audit_hashes_a_range_once_and_recent_entries_first(void)
{
    start(k_on);
    mesh a = make_mesh(1, 1, 0), b = a;
    b.key.variant = 1;
    CHECK(learn(&a) == 1);
    const unsigned long long alone = audit_one_lap();
    CHECK(learn(&b) == 1);
    audit_one_lap();
    CHECK(audit_one_lap() == alone);

    /* an entry whose hashes are of other bytes is still found, although the range was verified for another */
    g_guest[mesh_ea(&a) - GUEST_EA + POSITIONS_AT + 0x900] ^= 1;
    mesh c = a;
    c.key.variant = 2;
    CHECK(learn(&c) == 1);
    audit_one_lap();
    audit_one_lap();
    CHECK(counted(SPU_EMESH_C_AUDIT_MISSED) >= 1);
    CHECK(use(&a) == SPU_EMESH_NOT_LEARNABLE && use(&b) == SPU_EMESH_NOT_LEARNABLE && use(&c) == SPU_EMESH_OK);

    spu_emesh_settings small = k_on;
    small.audit_bytes = 16u << 10;
    start(small);
    mesh many[12];
    for (unsigned i = 0; i < 12; i++) {
        many[i] = make_mesh(20 + i, 20 + i, 0);
        CHECK(learn(&many[i]) == 1);
    }
    unsigned in_the_middle = 0;
    spu_emesh_verdict why;
    spu_emesh_entry* last = NULL;
    for (unsigned i = 0; i < 12; i++) {
        spu_emesh_entry* e = spu_emesh_acquire(&many[i].key, &why);
        if (!e) return;
        if (!last || e->slot > last->slot) last = e, in_the_middle = i;
        spu_emesh_release(e);
    }
    frames(40);
    use(&many[in_the_middle]);
    g_guest[mesh_ea(&many[in_the_middle]) - GUEST_EA + POSITIONS_AT + 0x100] ^= 1;
    spu_emesh_audit_step();
    CHECK(use(&many[in_the_middle]) == SPU_EMESH_UNKNOWN);
}

static void* learn_and_end(void* argument)
{
    segment* s = segment_new();
    segment_open(s, (const mesh*)argument, 1);
    spu_emesh_learn_open(&s->handover);
    segment_free(s);
    return NULL;
}

static void test_a_thread_that_ends_closes_its_learn(void)
{
    start(k_on);
    mesh m = make_mesh(1, 1, 0);
    pthread_t thread;
    pthread_create(&thread, NULL, learn_and_end, &m);
    pthread_join(thread, NULL);
    CHECK(use(&m) == SPU_EMESH_UNKNOWN && learn(&m) == 1);
}

static void test_a_ready_mesh_wants_the_item_only_when_something_compares(void)
{
    start(k_on);
    mesh m = make_mesh(1, 1, 0);
    CHECK(learn(&m) == 1);
    segment_open(g_segment, &m, 0);
    spu_emesh_learn_open(&g_segment->handover);
    CHECK(!spu_emesh_learning());
    spu_emesh_learn_drop();
}

static void test_an_entry_is_retaken_only_while_it_holds_the_same_mesh(void)
{
    start(k_on);
    mesh m = make_mesh(1, 1, 0);
    CHECK(learn(&m) == 1);
    spu_emesh_verdict why;
    spu_emesh_entry* e = spu_emesh_acquire(&m.key, &why);
    if (!e) return;
    const uint32_t serial = e->serial;
    spu_emesh_release(e);
    CHECK(spu_emesh_retake(e, serial) == 1 && e->readers == 1);
    spu_emesh_release(e);
    CHECK(spu_emesh_retake(e, serial + 1) == 0 && e->readers == 0);
}

static void test_learns_are_limited_while_room_is_being_made(void)
{
    start(k_on);
    for (unsigned i = 0; i < 4; i++) {
        const mesh m = make_mesh(i, i, i);
        CHECK(learn(&m) == 1);
    }
    frames(40);
    pthread_mutex_lock(&s_emesh_mu);
    CHECK(emesh_evict_one() == 1);
    pthread_mutex_unlock(&s_emesh_mu);
    unsigned learned = 0;
    for (unsigned i = 0; i < 2 * EMESH_LEARN_WHILE_EVICTING; i++) {
        const mesh m = make_mesh(10 + i, i, i);
        learned += (unsigned)learn(&m);
    }
    CHECK(learned == EMESH_LEARN_WHILE_EVICTING && counted(SPU_EMESH_C_EVICTED) == 1);
    frames(2);
    learned = 0;
    for (unsigned i = 0; i < 2 * EMESH_LEARN_WHILE_EVICTING; i++) {
        const mesh m = make_mesh(40 + i, i, i);
        learned += (unsigned)learn(&m);
    }
    CHECK(learned == 2 * EMESH_LEARN_WHILE_EVICTING);
}

int main(void)
{
    g_guest = (uint8_t*)calloc(GUEST_BYTES, 1);
    g_ring = (uint8_t*)aligned_alloc(4096, RING_BYTES);
    memset(g_ring, 0, RING_BYTES);
    g_segment = segment_new();
    for (uint32_t p = 0; p < GUEST_BYTES / PAGE; p++) g_page_version[p] = 1;
    prerequisites();

    test_configuration_refuses_each_missing_prerequisite();
    prerequisites();
    test_ring_split();
    test_ring_items_never_reach_the_static_area();
    test_learn_use_change_relearn();
    test_a_write_between_open_and_close_drops_the_learn();
    test_failures_strike_and_refuse();
    test_a_stamped_index_list_is_taken_from_the_store();
    test_a_hole_that_could_draw_unseen_is_refused();
    test_acquire_looks_again_after_taking_the_reference();
    test_a_slot_is_reused_only_after_the_frames_the_contract_states();
    test_learn_limit_per_frame();
    test_views_of_both_stamps();
    test_the_audit_outcomes();
    test_a_comparison_that_differs_refuses_the_mesh();
    test_streams_are_shared_and_outlive_one_user();
    test_equal_hashes_do_not_share_different_bytes();
    test_a_store_that_is_too_small();
    test_a_use_after_the_frame_number_was_read_keeps_the_entry();
    test_an_unnoted_write_during_a_learn_refuses_it();
    test_the_edge_record_compares_while_a_learn_is_open();
    test_kinds_no_run_has_compared_stay_lifted();
    test_the_audit_hashes_a_range_once_and_recent_entries_first();
    test_a_thread_that_ends_closes_its_learn();
    test_a_ready_mesh_wants_the_item_only_when_something_compares();
    test_learns_are_limited_while_room_is_being_made();
    test_an_entry_is_retaken_only_while_it_holds_the_same_mesh();
    test_replacement_under_concurrent_readers();
    spu_emesh_report();

    printf("sizeof(spu_emesh_entry)=%zu\n", sizeof(spu_emesh_entry));
    printf(g_failed ? "%d checks FAILED\n" : "all checks passed\n", g_failed);
    segment_free(g_segment);
    free(g_ring);
    free(g_guest);
    return g_failed != 0;
}
