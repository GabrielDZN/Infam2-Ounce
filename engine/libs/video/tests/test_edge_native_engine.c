/* PS3_EDGE_NATIVE_JOB in the draw engine (rsx_edge_native.inc): draws whose vertexes and index list are a native segment's stamps.
 *
 * Runs the real engine against the stub backend of test_rsx_draw_engine.c and the real Edge item table, with a store of its own: the
 * GPU item and the list live here, guest memory holds only the two 16-byte stamps and garbage. What is checked is what the draw sends
 * the backend (the job, the indices), what was written over the ring, and which calls reached the item table and the store. */
#define main edge_native_harness_main
#include "test_rsx_draw_engine.c"
#undef main

#include "spu_edge_gpu.h"
#include "spu_edge_mesh.h"
#include <assert.h>

enum {
    LIST_COUNT = 192,
    SHORT_LIST_COUNT = 96,
    VERTEX_COUNT = 64,
    VERTEX_BYTES = 20,
    VERTEX_RANGE_BYTES = VERTEX_COUNT * VERTEX_BYTES,
    FMT_POSITION_TWO_WORDS = 1,
    ITEM_HEADER_BYTES = 512,
    VERTEX_EA = 0x50000,
    OTHER_VERTEX_EA = 0x58000,
    LIST_EA = 0x60000,
    LIST_EA_STEP = 0x1000,
    OLD_ITEM_FIRST_VERTEX = 40,
    OLD_ITEM_EA = VERTEX_EA + OLD_ITEM_FIRST_VERTEX * VERTEX_BYTES,
    OLD_ITEM_VERTEX_BYTES = 12,
    OLD_ITEM_VERTICES = (VERTEX_RANGE_BYTES - OLD_ITEM_FIRST_VERTEX * VERTEX_BYTES) / OLD_ITEM_VERTEX_BYTES,   /* to the range's end */
    GARBAGE_BYTE = 0xEE,
    RING_BYTES = 1 << 20,
    FAKE_SLOT = 7,
    FAKE_SERIAL = 41,
    ATTR_NORMAL = 2,
    ATTR_TANGENT = 9,
    OFFSET_NORMAL = 12,
    OFFSET_TANGENT = 16,
    FIRST_INDEX_SHIFT = 3,
    DRAWS_UNTIL_RESIDENT = 5,
    MAX_JOBS_SEEN = 8,
    ABSENT_RESTART_INDEX = 0x7FFF,
    SPEC_POSITION = 0 << 8 | 3 << 4 | 0,   /* slot << 8 | kind << 4 | word */
    SPEC_NORMAL = ATTR_NORMAL << 8 | 5 << 4 | OFFSET_NORMAL / 4,
    SPEC_TANGENT = ATTR_TANGENT << 8 | 5 << 4 | OFFSET_TANGENT / 4,
    FRAMES_STILL_TAKEN = 2,
    FRAMES_TOO_OLD = 3,
    M_RESTART_ENABLE = 0x1DAC,
    M_RESTART_VALUE = 0x1DB0,
    IDX_FORMAT_U16_MAIN = 0x11,
    IDX_FORMAT_U32_MAIN = 0x01,
    PROGRAM_EA = 0x20000,
    FP_LOCATION_MAIN = 2,
    M_FP_ADDRESS = 0x08E4,
    M_VP_WORDS = 0x0B80,
    M_VP_LOAD_FROM = 0x1E9C,
    M_VP_START = 0x1EA0,
    VP_OP_MOV = 1,
    VP_SOURCE_INPUT = 2,
    VP_WRITE_ALL = 0xF,
    SPEC_NORMAL_ALONE = 0 << 8 | 5 << 4 | OFFSET_NORMAL / 4,
    ELSEWHERE_BELOW_EA = VERTEX_EA - 0x8000,
    BEHIND_BYTES = 64,
    BEHIND_BYTE = 0x5A,
    VERTICES_PAST_THE_ITEM = 8,
    UNPLACED_ATTRIBUTE = 3,
    PACKED_VERTEX_BYTES = 12,
    GAP_ITEM_VERTICES = 32,
    GAP_LOWER_EA = VERTEX_EA,
    GAP_UPPER_EA = VERTEX_EA + 0x1000,
    VERTICES_IN_THE_GAP = 4,
    VERTICES_OF_THE_GAP_DRAW = 16,
};

/* ---- the fake store ---------------------------------------------------------------------------------------------------------- */
static struct {
    spu_emesh_settings settings;
    spu_egpu_item item, old;
    int old_alive;
    int item_alive, list_alive, materialize_fails;
    u32 list_count;
    u8 vertices[VERTEX_RANGE_BYTES];
    u8 list[LIST_COUNT * 2], held[LIST_COUNT * 2];
    int holds;
    unsigned vertex_views, index_views, vertex_writes, index_writes;
    unsigned long long counter[SPU_EMESH_COUNTERS];
} f;
static spu_emesh_entry g_entry;

#ifndef EDGE_NATIVE_REAL_STORE
int spu_emesh_configure_from_env(void) { return f.settings.mode; }
int spu_emesh_configure(const spu_emesh_settings* s, const spu_egpu_record_tracker* t) { (void)t; f.settings = *s; return s->mode; }
const spu_emesh_settings* spu_emesh_get_settings(void) { return &f.settings; }
int spu_emesh_active(void) { return f.settings.mode != SPU_EMESH_OFF; }
void spu_emesh_reset(void) {}
int spu_egpu_static_area(uint32_t* at, uint32_t* bytes) { *at = *bytes = 0; return 0; }
int spu_emesh_known(const spu_emesh_key* k) { (void)k; return 0; }
spu_emesh_entry* spu_emesh_acquire(const spu_emesh_key* k, spu_emesh_verdict* why) { (void)k; *why = SPU_EMESH_UNKNOWN; return NULL; }
spu_emesh_verdict spu_emesh_current(spu_emesh_entry* e) { (void)e; return SPU_EMESH_HEADER; }
void spu_emesh_retire(spu_emesh_entry* e) { (void)e; }
void spu_emesh_release(spu_emesh_entry* e) { (void)e; }
void spu_emesh_learn_open(const spu_emesh_handover* h) { (void)h; }
void spu_emesh_learn_item(const spu_emesh_published* p) { (void)p; }
const spu_emesh_published* spu_emesh_learn_published(void) { return NULL; }
int spu_emesh_learn_close(uint32_t c) { (void)c; return 0; }
void spu_emesh_learn_drop(void) {}
int spu_emesh_learning(void) { return 0; }
void spu_emesh_set_compare(spu_emesh_compare_fn c) { (void)c; }
uint32_t spu_emesh_compare(const spu_emesh_dry* n, uint32_t c) { (void)n; (void)c; return SPU_EMESH_DIFF_NOT_PUBLISHED; }
void spu_emesh_audit_step(void) {}
void spu_emesh_set_vertex_materializer(int (*fn)(const spu_egpu_item*, const uint8_t*, uint8_t*)) { (void)fn; }
void spu_emesh_count(unsigned c, unsigned long long n) { f.counter[c] += n; }
void spu_emesh_counters_sum(unsigned long long out[SPU_EMESH_COUNTERS]) { memcpy(out, f.counter, sizeof f.counter); }
void spu_emesh_occupancy(uint32_t* a, uint32_t* b, uint32_t* c, uint32_t* d) { *a = *b = *c = *d = 0; }
void spu_emesh_report(void) {}

int spu_emesh_vertex_view(const uint8_t* head, uint32_t ea0, spu_egpu_item* out)
{
    f.vertex_views++;
    if (f.old_alive && ea0 == f.old.ea0) {
        const spu_emesh_stamp older = spu_emesh_vertex_stamp(ea0, f.old.hdr, f.old.gen, FAKE_SLOT, FAKE_SERIAL);
        if (memcmp(head, &older, sizeof older)) return 0;
        *out = f.old;
        return 1;
    }
    const spu_emesh_stamp want = spu_emesh_vertex_stamp(ea0, f.item.hdr, f.item.gen, FAKE_SLOT, FAKE_SERIAL);
    if (!f.item_alive || ea0 != f.item.ea0 || memcmp(head, &want, sizeof want)) return 0;
    *out = f.item;
    return 1;
}

int spu_emesh_index_view(const uint8_t* head, uint32_t ea, spu_eidx_view* out, spu_emesh_entry** hold)
{
    f.index_views++;
    *hold = NULL;
    const spu_emesh_stamp want = spu_emesh_index_stamp(ea, FAKE_SLOT, f.list_count, FAKE_SERIAL);
    if (!f.list_alive || memcmp(head, &want, sizeof want)) return 0;
    memset(f.held, 0, sizeof f.held);
    memcpy(f.held, f.list, f.list_count * 2u);
    u64 hash = 1469598103934665603ull;
    for (u32 i = 0; i < f.list_count * 2u; i++) hash = (hash ^ f.list[i]) * 1099511628211ull;
    memset(out, 0, sizeof *out);
    out->ea = ea;
    out->size = f.list_count * 2u;
    out->count = f.list_count;
    out->hash = hash;
    out->stamped = 1;
    out->bytes = f.held;
    out->serial = SPU_EMESH_LIST_SERIAL | 1u;
    *hold = &g_entry;
    f.holds++;
    return 1;
}

/* a released list is scrambled: a reader that kept the pointer sees it */
void spu_emesh_index_release(spu_emesh_entry* hold)
{
    assert(hold == &g_entry);
    f.holds--;
    memset(f.held, 0, sizeof f.held);
}

int spu_emesh_materialize_vertices(const spu_egpu_item* item, uint8_t* host_ea0)
{
    if (f.materialize_fails) return 0;
    f.vertex_writes++;
    memcpy(host_ea0, f.vertices, item->need);
    return 1;
}

int spu_emesh_materialize_index(const uint8_t* head, uint32_t ea, uint8_t* host_ea)
{
    (void)head; (void)ea;
    if (f.materialize_fails || !f.list_alive) return 0;
    f.index_writes++;
    memcpy(host_ea, f.list, f.list_count * 2u);
    return 1;
}
#endif

/* ---- backend ------------------------------------------------------------------------------------------------------------------ */
static u8 g_ring[RING_BYTES] __attribute__((aligned(4096)));
static u16 g_list[LIST_COUNT];
static rsx_be_edge_job g_job[MAX_JOBS_SEEN];
static unsigned g_jobs_taken, g_lifted_writes, g_index_buffer_draws;
static int g_reject_jobs;

static int stub_edge_jobs(void* user, const rsx_be_edge_job* jobs, u32 count)
{
    (void)user;
    if (!jobs) return 1;
    if (g_reject_jobs) return 0;
    assert(count <= MAX_JOBS_SEEN);
    memcpy(g_job, jobs, count * sizeof *jobs);
    g_jobs_taken += count;
    return 1;
}

static void stub_draw_with_index_buffer(void* user, rsx_topology topology, const void* vertices, u32 vertex_count, u32 stride,
                                        u32 index_buffer, u32 index_count)
{
    g_index_buffer_draws++;
    const u32* indices = index_buffer && index_buffer <= stub_vb_n ? (const u32*)stub_vb[index_buffer] : NULL;
    stub_draw(user, topology, vertices, vertex_count, stride, indices, index_count);
}

static void count_lifted_write(const spu_egpu_item* it, const uint8_t* ring, uint8_t* host_ea0)
{
    (void)it; (void)ring; (void)host_ea0;
    g_lifted_writes++;
}

/* ---- the scene ----------------------------------------------------------------------------------------------------------------- */
static void put_be32(u8* at, u32 v)
{
    at[0] = (u8)(v >> 24); at[1] = (u8)(v >> 16); at[2] = (u8)(v >> 8); at[3] = (u8)v;
}

static float position_of(u32 vertex, u32 axis) { return (float)((vertex + 1u) * (axis + 1u)); }

static void build_scene(u32 first_vertex_used)
{
    for (u32 v = 0; v < VERTEX_COUNT; v++) {
        u8* at = f.vertices + v * VERTEX_BYTES;
        for (u32 a = 0; a < 3; a++) {
            const float value = position_of(v, a);
            u32 bits;
            memcpy(&bits, &value, sizeof bits);
            put_be32(at + 4 * a, bits);
        }
        put_be32(at + OFFSET_NORMAL, 0x00012345u + v);
        put_be32(at + OFFSET_TANGENT, 0x00054321u + v);
    }
    const u32 span = VERTEX_COUNT - first_vertex_used;
    for (u32 i = 0; i < LIST_COUNT; i++) {
        g_list[i] = (u16)(first_vertex_used + (i < span ? i : (i * 7u + 3u) % span));
        f.list[2 * i] = (u8)(g_list[i] >> 8);
        f.list[2 * i + 1] = (u8)g_list[i];
    }
}

static void native_vertices_at(u32 ea0, u32 frames_old)
{
    uint32_t word, generation;
    uint8_t* header = spu_egpu_alloc(ITEM_HEADER_BYTES, &word, &generation);
    assert(header);
    f.item = (spu_egpu_item){ .ea0 = ea0, .need = VERTEX_RANGE_BYTES, .fmt = FMT_POSITION_TWO_WORDS, .numv = VERTEX_COUNT, .hdr = word,
                              .gen = generation - frames_old, .seq = SPU_EMESH_ITEM_SEQ | FAKE_SERIAL };
    f.item_alive = 1;
    memset(vm_base + ea0, GARBAGE_BYTE, VERTEX_RANGE_BYTES);
    const spu_emesh_stamp stamp = spu_emesh_vertex_stamp(ea0, f.item.hdr, f.item.gen, FAKE_SLOT, FAKE_SERIAL);
    memcpy(vm_base + ea0, &stamp, sizeof stamp);
}

static void native_list_at(u32 ea, u32 count)
{
    f.list_count = count;
    f.list_alive = 1;
    memset(vm_base + ea, GARBAGE_BYTE, LIST_COUNT * 2);
    const spu_emesh_stamp stamp = spu_emesh_index_stamp(ea, FAKE_SLOT, count, FAKE_SERIAL);
    memcpy(vm_base + ea, &stamp, sizeof stamp);
}

static void lifted_item_at(u32 ea0, u32 vertices)
{
    spu_egpu_item item = { .ea0 = ea0, .need = vertices * OLD_ITEM_VERTEX_BYTES, .fmt = 2, .numv = vertices };
    uint32_t word, generation;
    uint8_t* header = spu_egpu_alloc(ITEM_HEADER_BYTES, &word, &generation);
    assert(header);
    item.hdr = word;
    item.gen = generation;
    const int published = spu_egpu_publish(&item);
    assert(published);
    spu_egpu_stamp(item.seq, vm_base + ea0);
}

static void engine_with_native_backend(int mode)
{
    static rsx_draw_backend backend;
    backend = g_stub_backend;
    backend.vbuf_create = stub_vbuf_create;
    backend.vbuf_release = stub_vbuf_release;
    backend.draw_vbuf = stub_draw_vbuf;
    backend.draw_vbuf_ib = stub_draw_vbuf_ib;
    backend.draw_vertices_ib = stub_draw_with_index_buffer;
    backend.edge_jobs = stub_edge_jobs;
    memset(&stub, 0, sizeof stub);
    memset(stub_vb, 0, sizeof stub_vb);
    stub_vb_n = 0;
    memset(&f, 0, sizeof f);
    f.settings.mode = mode;
    g_jobs_taken = g_lifted_writes = g_index_buffer_draws = 0;
    g_reject_jobs = 0;
    memset(vm_base, 0, GUEST_BYTES);
    spu_egpu_set_ring(g_ring, RING_BYTES);
    spu_egpu_set_materializer(count_lifted_write);
    spu_eidx_configure(SPU_EIDX_ON, 100);
    rsx_draw_engine_set_backend(&backend);
    CHECK(rsx_draw_engine_init(1280, 720) == 0, "engine up (native mode %d)", mode);
    m(M_CONTEXT_DMA_COLOR_A, DMA_LOCAL);
    m(M_SURFACE_CLIP_H, 256u << 16);
    m(M_SURFACE_CLIP_V, 256u << 16);
    m(M_COLOR_A_OFFSET, 0x40000u);
    m(M_RESTART_ENABLE, 0);
    build_scene(0);
}

static void attribute(u32 index, u32 type, u32 size, u32 stride, u32 ea)
{
    m(M_VTXFMT + 4 * index, type | (size << 4) | (stride << 8));
    m(M_VTXBUF_OFFSET + 4 * index, 0x80000000u | ea);
}

static void bind_vertices(u32 ea0)
{
    attribute(0, RSX_VTX_TYPE_FLOAT, 3, VERTEX_BYTES, ea0);
    attribute(ATTR_NORMAL, RSX_VTX_TYPE_CMP32, 1, VERTEX_BYTES, ea0 + OFFSET_NORMAL);
    attribute(ATTR_TANGENT, RSX_VTX_TYPE_CMP32, 1, VERTEX_BYTES, ea0 + OFFSET_TANGENT);
}

static void draw_indexed(u32 format, u32 list_ea, u32 first, u32 count)
{
    m(M_IDXBUF_OFFSET, list_ea);
    m(M_IDXBUF_FORMAT, format);
    m(M_BEGIN_END, RSX_PRIMITIVE_TRIANGLES);
    m(M_VB_ELEMENT_BASE, 0u);
    m(M_DRAW_INDEX_ARRAY, first | (count - 1u) << 24);
    m(M_BEGIN_END, 0u);
}

static void draw_all(u32 vertex_ea, u32 list_ea)
{
    bind_vertices(vertex_ea);
    draw_indexed(IDX_FORMAT_U16_MAIN, list_ea, 0, LIST_COUNT);
    rsx_draw_engine_present();
}

/* the indices sent are the list's values from `first`, rebased to the lowest vertex they use */
static int indices_are(u32 first, u32 count)
{
    u32 lowest = ~0u;
    for (u32 i = first; i < first + count; i++) lowest = g_list[i] < lowest ? g_list[i] : lowest;
    if (stub.draw_indices != count) return 0;
    for (u32 i = 0; i < count; i++)
        if (stub_indices[i] != (u32)g_list[first + i] - lowest) return 0;
    return 1;
}

static int sent_positions_are_the_vertices(void)
{
    for (u32 i = 0; i < stub.draw_vertices && i < STUB_KEEP_VERTS; i++)
        for (u32 a = 0; a < 3; a++)
            if (stub_verts[i][0][a] != position_of(i, a)) return 0;
    return stub.draw_vertices > 0;
}

static int is_stamp_then_garbage(u32 ea, u32 bytes)
{
    for (u32 i = SPU_EMESH_STAMP_BYTES; i < bytes; i++)
        if (vm_base[ea + i] != GARBAGE_BYTE) return 0;
    return 1;
}

static int job_is_the_native_item(u32 first_vertex, u32 vertex_count)
{
    return g_job[0].hdr == f.item.hdr && g_job[0].v0 == first_vertex && g_job[0].count == vertex_count && g_job[0].row0 == 0 &&
           g_job[0].spec[0] == SPEC_POSITION && g_job[0].spec[1] == SPEC_NORMAL && g_job[0].spec[2] == SPEC_TANGENT;
}

/* ---- the cases ----------------------------------------------------------------------------------------------------------------- */
static void test_a_native_draw_is_taken(int with_a_lifted_item)
{
    printf("-- a native draw, %s\n", with_a_lifted_item ? "with a lifted item live elsewhere" : "no lifted item live");
    engine_with_native_backend(SPU_EMESH_ON);
    if (with_a_lifted_item) lifted_item_at(OTHER_VERTEX_EA, VERTEX_COUNT);
    native_vertices_at(VERTEX_EA, 0);
    for (u32 draw = 0; draw < DRAWS_UNTIL_RESIDENT; draw++) {
        const u32 list_ea = LIST_EA + draw * LIST_EA_STEP;
        native_list_at(list_ea, LIST_COUNT);
        const int before = stub.n_draw;
        const unsigned jobs_before = g_jobs_taken;
        draw_all(VERTEX_EA, list_ea);
        CHECK(stub.n_draw == before + 1 && indices_are(0, LIST_COUNT), "draw %u: the backend gets the list's indices", draw);
        CHECK(g_jobs_taken == jobs_before + 1 && job_is_the_native_item(0, VERTEX_COUNT),
              "draw %u: one job, the native header, first vertex, count and attribute words", draw);
        CHECK(is_stamp_then_garbage(list_ea, LIST_COUNT * 2) && is_stamp_then_garbage(VERTEX_EA, VERTEX_RANGE_BYTES),
              "draw %u: the ring still holds the stamps and nothing past them", draw);
    }
    CHECK(g_index_buffer_draws > 0, "a resident index buffer is bound for the repeated native list (%u draws)", g_index_buffer_draws);
    CHECK(f.counter[SPU_EMESH_C_DRAWS] == DRAWS_UNTIL_RESIDENT && f.counter[SPU_EMESH_C_LISTS] == DRAWS_UNTIL_RESIDENT,
          "draws and lists counted once each (%llu, %llu)", f.counter[SPU_EMESH_C_DRAWS], f.counter[SPU_EMESH_C_LISTS]);
    CHECK(f.holds == 0, "every list hold released (%d left)", f.holds);
    CHECK(!f.vertex_writes && !f.index_writes && !g_lifted_writes, "nothing made real");
    engine_down();
}

static void test_an_old_lifted_item_inside_the_native_range_is_left_alone(u32 first_vertex_used)
{
    printf("-- an old lifted item inside the native range, draw from vertex %u\n", first_vertex_used);
    engine_with_native_backend(SPU_EMESH_ON);
    build_scene(first_vertex_used);
    native_vertices_at(VERTEX_EA, 0);
    lifted_item_at(OLD_ITEM_EA, OLD_ITEM_VERTICES);
    u8 old_stamp[SPU_EMESH_STAMP_BYTES];
    memcpy(old_stamp, vm_base + OLD_ITEM_EA, sizeof old_stamp);
    native_list_at(LIST_EA, LIST_COUNT);
    draw_all(VERTEX_EA, LIST_EA);
    CHECK(stub.n_draw == 1 && indices_are(0, LIST_COUNT), "the draw is sent");
    CHECK(job_is_the_native_item(first_vertex_used, VERTEX_COUNT - first_vertex_used),
          "taken from the native item from vertex %u (got v0 %u count %u)", first_vertex_used, g_job[0].v0, g_job[0].count);
    CHECK(!g_lifted_writes && !f.vertex_writes, "the old item is not made real (%u)", g_lifted_writes);
    CHECK(!memcmp(vm_base + OLD_ITEM_EA, old_stamp, sizeof old_stamp), "its stamp is untouched");
    engine_down();
}

static void test_a_failed_view_drops_the_draw(void)
{
    printf("-- a vertex stamp whose segment is gone\n");
    engine_with_native_backend(SPU_EMESH_ON);
    lifted_item_at(VERTEX_EA, VERTEX_COUNT);
    native_vertices_at(VERTEX_EA, 0);
    native_list_at(LIST_EA, LIST_COUNT);
    f.item_alive = 0;
    draw_all(VERTEX_EA, LIST_EA);
    spu_egpu_item found;
    CHECK(stub.n_draw == 0, "the draw is dropped");
    CHECK(f.counter[SPU_EMESH_C_LOST] == 1, "and counted once (%llu)", f.counter[SPU_EMESH_C_LOST]);
    CHECK(spu_egpu_peek(VERTEX_EA, &found) && !g_lifted_writes, "the item table is not asked to deal with the address");
    CHECK(f.holds == 0, "no list held");
    engine_down();

    printf("-- an index stamp whose segment is gone\n");
    engine_with_native_backend(SPU_EMESH_ON);
    native_vertices_at(VERTEX_EA, 0);
    native_list_at(LIST_EA, LIST_COUNT);
    f.list_alive = 0;
    draw_all(VERTEX_EA, LIST_EA);
    CHECK(stub.n_draw == 0 && f.counter[SPU_EMESH_C_LOST] == 1 && f.holds == 0, "the draw is dropped and counted");
    engine_down();
}

static void test_an_item_too_old_is_made_real(void)
{
    printf("-- the age limit\n");
    for (u32 age = FRAMES_STILL_TAKEN; age <= FRAMES_TOO_OLD; age++) {
        engine_with_native_backend(SPU_EMESH_ON);
        native_vertices_at(VERTEX_EA, age);
        native_list_at(LIST_EA, LIST_COUNT);
        draw_all(VERTEX_EA, LIST_EA);
        if (age == FRAMES_STILL_TAKEN) {
            CHECK(g_jobs_taken == 1 && !f.vertex_writes && !f.counter[SPU_EMESH_C_TOO_OLD], "%u frames old: still taken", age);
        } else {
            CHECK(!g_jobs_taken && f.vertex_writes == 1 && f.counter[SPU_EMESH_C_TOO_OLD] == 1 &&
                      f.counter[SPU_EMESH_C_VERTICES_REAL] == 1,
                  "%u frames old: made real once and counted once (%u writes, %llu too old)", age, f.vertex_writes,
                  f.counter[SPU_EMESH_C_TOO_OLD]);
            CHECK(stub.n_draw == 1 && sent_positions_are_the_vertices(), "and the backend gets the real vertexes");
        }
        engine_down();
    }
}

typedef enum { FORM_U32, FORM_RESTART, FORM_FIRST_INDEX, FORM_PAST_THE_LIST } draw_form;

static void test_a_form_that_cannot_claim_gets_the_real_list(draw_form form)
{
    static const char* const names[] = { "32-bit indices", "a restart index", "a first index past 0", "a count above the list's" };
    printf("-- %s\n", names[form]);
    engine_with_native_backend(SPU_EMESH_ON);
    native_vertices_at(VERTEX_EA, 0);
    u32 listed = LIST_COUNT;
    if (form == FORM_U32) {
        for (u32 i = 0; i < LIST_COUNT; i += 2) {
            g_list[i] = 0;
            f.list[2 * i] = f.list[2 * i + 1] = 0;
        }
    }
    if (form == FORM_PAST_THE_LIST) listed = SHORT_LIST_COUNT;
    native_list_at(LIST_EA, listed);
    if (form == FORM_PAST_THE_LIST)
        memcpy(vm_base + LIST_EA + SHORT_LIST_COUNT * 2, f.list + SHORT_LIST_COUNT * 2, (LIST_COUNT - SHORT_LIST_COUNT) * 2);
    if (form == FORM_RESTART) {
        m(M_RESTART_ENABLE, 1);
        m(M_RESTART_VALUE, ABSENT_RESTART_INDEX);
    }
    bind_vertices(VERTEX_EA);
    if (form == FORM_U32) draw_indexed(IDX_FORMAT_U32_MAIN, LIST_EA, 0, LIST_COUNT / 2);
    else if (form == FORM_FIRST_INDEX) draw_indexed(IDX_FORMAT_U16_MAIN, LIST_EA, FIRST_INDEX_SHIFT, LIST_COUNT - FIRST_INDEX_SHIFT);
    else draw_indexed(IDX_FORMAT_U16_MAIN, LIST_EA, 0, LIST_COUNT);
    rsx_draw_engine_present();
    CHECK(f.index_writes == 1 && f.counter[SPU_EMESH_C_LISTS_REAL] == 1 && !f.counter[SPU_EMESH_C_LISTS],
          "the list is written, not claimed (%u writes, %llu claimed)", f.index_writes, f.counter[SPU_EMESH_C_LISTS]);
    int right = stub.n_draw == 1;
    if (form == FORM_U32) {
        u32 lowest = ~0u;
        for (u32 i = 1; i < LIST_COUNT; i += 2) lowest = g_list[i] < lowest ? g_list[i] : lowest;
        right = right && stub.draw_indices == LIST_COUNT / 2;
        for (u32 i = 0; right && i < LIST_COUNT / 2; i++) right = stub_indices[i] == g_list[2 * i + 1] - lowest;
    } else if (form == FORM_FIRST_INDEX) {
        right = right && indices_are(FIRST_INDEX_SHIFT, LIST_COUNT - FIRST_INDEX_SHIFT);
    } else {
        right = right && indices_are(0, LIST_COUNT);
    }
    CHECK(right, "the backend gets the real indices");
    CHECK(f.holds == 0, "no list held");
    engine_down();
}

static void test_native_list_with_ordinary_vertices_and_the_reverse(void)
{
    printf("-- a native list with ordinary vertexes\n");
    engine_with_native_backend(SPU_EMESH_ON);
    memcpy(vm_base + OTHER_VERTEX_EA, f.vertices, VERTEX_RANGE_BYTES);
    native_list_at(LIST_EA, LIST_COUNT);
    draw_all(OTHER_VERTEX_EA, LIST_EA);
    CHECK(f.index_writes == 1 && stub.n_draw == 1 && indices_are(0, LIST_COUNT), "the list is written and drawn");
    engine_down();

    printf("-- native vertexes with an ordinary list\n");
    engine_with_native_backend(SPU_EMESH_ON);
    native_vertices_at(VERTEX_EA, 0);
    memcpy(vm_base + LIST_EA, f.list, LIST_COUNT * 2);
    draw_all(VERTEX_EA, LIST_EA);
    CHECK(stub.n_draw == 1 && g_jobs_taken == 1 && job_is_the_native_item(0, VERTEX_COUNT) && !f.vertex_writes, "the item is taken");
    engine_down();
}

static void test_a_format_the_item_cannot_give_is_made_real(void)
{
    printf("-- an attribute the item has no words for\n");
    engine_with_native_backend(SPU_EMESH_ON);
    native_vertices_at(VERTEX_EA, 0);
    native_list_at(LIST_EA, LIST_COUNT);
    bind_vertices(VERTEX_EA);
    attribute(ATTR_TANGENT, RSX_VTX_TYPE_UNORM8, 4, VERTEX_BYTES, VERTEX_EA + OFFSET_TANGENT);
    draw_indexed(IDX_FORMAT_U16_MAIN, LIST_EA, 0, LIST_COUNT);
    rsx_draw_engine_present();
    CHECK(f.vertex_writes == 1 && !g_lifted_writes, "made real once (%u)", f.vertex_writes);
    CHECK(stub.n_draw == 1, "the draw is sent");
    attribute(ATTR_TANGENT, 0, 0, 0, 0);
    engine_down();
}

static void test_lifted_and_native_draws_in_one_frame(void)
{
    printf("-- lifted and native draws in one frame\n");
    engine_with_native_backend(SPU_EMESH_ON);
    native_vertices_at(VERTEX_EA, 0);
    memcpy(vm_base + LIST_EA + LIST_EA_STEP, f.list, LIST_COUNT * 2);
    lifted_item_at(OTHER_VERTEX_EA, VERTEX_COUNT);
    spu_egpu_item lifted;
    CHECK(spu_egpu_peek(OTHER_VERTEX_EA, &lifted) != 0, "lifted item published");
    native_list_at(LIST_EA, LIST_COUNT);
    bind_vertices(VERTEX_EA);
    draw_indexed(IDX_FORMAT_U16_MAIN, LIST_EA, 0, LIST_COUNT);
    CHECK(g_jobs_taken == 1 && job_is_the_native_item(0, VERTEX_COUNT), "the native draw takes the native item");
    attribute(ATTR_NORMAL, 0, 0, 0, 0);
    attribute(ATTR_TANGENT, 0, 0, 0, 0);
    attribute(0, RSX_VTX_TYPE_FLOAT, 3, OLD_ITEM_VERTEX_BYTES, OTHER_VERTEX_EA);
    draw_indexed(IDX_FORMAT_U16_MAIN, LIST_EA + LIST_EA_STEP, 0, LIST_COUNT);
    CHECK(g_jobs_taken == 2 && g_job[0].hdr == lifted.hdr, "the lifted draw takes the lifted item");
    bind_vertices(VERTEX_EA);
    draw_indexed(IDX_FORMAT_U16_MAIN, LIST_EA, 0, LIST_COUNT);
    CHECK(g_jobs_taken == 3 && job_is_the_native_item(0, VERTEX_COUNT), "and the next native draw the native one again");
    rsx_draw_engine_present();
    CHECK(stub.n_draw == 3 && !f.vertex_writes && !g_lifted_writes, "three draws, nothing made real");
    CHECK(f.counter[SPU_EMESH_C_DRAWS] == 2 && f.holds == 0, "two native draws counted");
    engine_down();
}

static void test_the_backend_refusing_the_job_makes_the_native_item_real(void)
{
    printf("-- the backend refuses the job\n");
    engine_with_native_backend(SPU_EMESH_ON);
    native_vertices_at(VERTEX_EA, 0);
    native_list_at(LIST_EA, LIST_COUNT);
    g_reject_jobs = 1;
    draw_all(VERTEX_EA, LIST_EA);
    CHECK(f.vertex_writes == 1 && !g_lifted_writes, "written by the native materializer (%u native, %u lifted)", f.vertex_writes,
          g_lifted_writes);
    CHECK(stub.n_draw == 1 && sent_positions_are_the_vertices(), "the backend gets the real vertexes");
    engine_down();

    printf("-- the backend refuses the job and the bytes cannot be written\n");
    engine_with_native_backend(SPU_EMESH_ON);
    native_vertices_at(VERTEX_EA, 0);
    native_list_at(LIST_EA, LIST_COUNT);
    g_reject_jobs = 1;
    f.materialize_fails = 1;
    draw_all(VERTEX_EA, LIST_EA);
    CHECK(stub.n_draw == 0 && f.counter[SPU_EMESH_C_LOST] == 1 && !f.counter[SPU_EMESH_C_VERTICES_REAL],
          "the draw is dropped, not sent with stale bytes");
    engine_down();
}

/* a vertex program that moves one input to the position, and the shortest fragment program: the layout is that input alone */
static void load_programs_reading(u32 attribute_index)
{
    const u32 word[4] = { 0, (u32)VP_OP_MOV << 22 | attribute_index << 8, (u32)VP_SOURCE_INPUT << 23, (u32)VP_WRITE_ALL << 13 | 1u };
    m(M_VP_LOAD_FROM, 0);
    for (u32 i = 0; i < 4; i++) m(M_VP_WORDS + 4 * i, word[i]);
    m(M_VP_START, 0);
    static const u8 fragment_end[16] = { 0x00, 0x01 };
    memcpy(vm_base + PROGRAM_EA, fragment_end, sizeof fragment_end);
    m(M_FP_ADDRESS, PROGRAM_EA | FP_LOCATION_MAIN);
}

static void test_a_program_that_does_not_read_register_0(int item_can_give_the_attribute)
{
    printf("-- a program that reads only register 2, %s\n", item_can_give_the_attribute ? "a word of the item" : "a format it has not");
    engine_with_native_backend(SPU_EMESH_ON);
    load_programs_reading(ATTR_NORMAL);
    native_vertices_at(VERTEX_EA, 0);
    native_list_at(LIST_EA, LIST_COUNT);
    bind_vertices(VERTEX_EA);
    if (!item_can_give_the_attribute) attribute(ATTR_NORMAL, RSX_VTX_TYPE_UNORM8, 4, VERTEX_BYTES, VERTEX_EA + OFFSET_NORMAL);
    draw_indexed(IDX_FORMAT_U16_MAIN, LIST_EA, 0, LIST_COUNT);
    rsx_draw_engine_present();
    CHECK(stub.n_draw == 1 && stub.draw_stride == 16 && indices_are(0, LIST_COUNT), "the draw is sent with one input (stride %u)",
          stub.draw_stride);
    if (item_can_give_the_attribute)
        CHECK(g_jobs_taken == 1 && g_job[0].hdr == f.item.hdr && g_job[0].count == VERTEX_COUNT && g_job[0].spec[0] == SPEC_NORMAL_ALONE &&
                  !g_job[0].spec[1] && !f.vertex_writes && is_stamp_then_garbage(VERTEX_EA, VERTEX_RANGE_BYTES),
              "taken with the word of the attribute (%u jobs, spec %x)", g_jobs_taken, g_job[0].spec[0]);
    else
        CHECK(f.vertex_writes == 1 && !g_jobs_taken, "made real before the fetch (%u writes)", f.vertex_writes);
    engine_down();
}

static void test_a_left_over_register_0_at_a_lost_stamp_does_not_drop_the_draw(u32 array_ea)
{
    printf("-- register 0 left over at a lost stamp, the program reads an array at 0x%X\n", array_ea);
    engine_with_native_backend(SPU_EMESH_ON);
    load_programs_reading(ATTR_NORMAL);
    native_vertices_at(VERTEX_EA, 0);
    f.item_alive = 0;
    memcpy(vm_base + LIST_EA, f.list, LIST_COUNT * 2);
    attribute(0, RSX_VTX_TYPE_FLOAT, 3, VERTEX_BYTES, VERTEX_EA);
    attribute(ATTR_NORMAL, RSX_VTX_TYPE_CMP32, 1, VERTEX_BYTES, array_ea);
    draw_indexed(IDX_FORMAT_U16_MAIN, LIST_EA, 0, LIST_COUNT);
    rsx_draw_engine_present();
    CHECK(stub.n_draw == 1 && !f.counter[SPU_EMESH_C_LOST] && !f.vertex_views,
          "drawn, nothing lost, register 0 not looked at (%llu lost, %u views)", f.counter[SPU_EMESH_C_LOST], f.vertex_views);
    engine_down();
}

/* an earlier segment's vertex stamp, left in the ring under the array at +16 */
static void old_native_stamp_under_the_tangent(int live)
{
    uint32_t word, generation;
    uint8_t* header = spu_egpu_alloc(ITEM_HEADER_BYTES, &word, &generation);
    assert(header);
    const u32 ea0 = VERTEX_EA + OFFSET_TANGENT;
    f.old = (spu_egpu_item){ .ea0 = ea0, .need = VERTEX_RANGE_BYTES, .fmt = FMT_POSITION_TWO_WORDS, .numv = VERTEX_COUNT, .hdr = word,
                             .gen = generation, .seq = SPU_EMESH_ITEM_SEQ | (FAKE_SERIAL + 1) };
    f.old_alive = live;
    const spu_emesh_stamp stamp = spu_emesh_vertex_stamp(ea0, word, generation, FAKE_SLOT, FAKE_SERIAL);
    memcpy(vm_base + ea0, &stamp, sizeof stamp);
}

static void lifted_two_word_item_at(u32 ea0)
{
    spu_egpu_item item = { .ea0 = ea0, .need = VERTEX_RANGE_BYTES, .fmt = FMT_POSITION_TWO_WORDS, .numv = VERTEX_COUNT };
    uint32_t word, generation;
    uint8_t* header = spu_egpu_alloc(ITEM_HEADER_BYTES, &word, &generation);
    assert(header);
    item.hdr = word;
    item.gen = generation;
    const int published = spu_egpu_publish(&item);
    assert(published);
    memset(vm_base + ea0, GARBAGE_BYTE, VERTEX_RANGE_BYTES);
    spu_egpu_stamp(item.seq, vm_base + ea0);
}

static void test_an_old_native_stamp_inside_the_vertex_is_not_looked_at(int lifted, int live)
{
    printf("-- an old native stamp at +16, %s, under a %s draw\n", live ? "live" : "expired", lifted ? "lifted" : "native");
    engine_with_native_backend(SPU_EMESH_ON);
    if (lifted) {
        lifted_two_word_item_at(VERTEX_EA);
        memcpy(vm_base + LIST_EA, f.list, LIST_COUNT * 2);
    } else {
        native_vertices_at(VERTEX_EA, 0);
        native_list_at(LIST_EA, LIST_COUNT);
    }
    old_native_stamp_under_the_tangent(live);
    memset(vm_base + VERTEX_EA + VERTEX_RANGE_BYTES, BEHIND_BYTE, BEHIND_BYTES);
    static u8 before[VERTEX_RANGE_BYTES + BEHIND_BYTES];
    memcpy(before, vm_base + VERTEX_EA, sizeof before);
    draw_all(VERTEX_EA, LIST_EA);
    CHECK(stub.n_draw == 1 && g_jobs_taken == 1, "one draw, taken (%u draws, %u jobs)", stub.n_draw, g_jobs_taken);
    CHECK(!f.counter[SPU_EMESH_C_LOST] && !f.counter[SPU_EMESH_C_VERTICES_REAL] && !f.vertex_writes && !g_lifted_writes,
          "nothing lost, nothing made real (%llu lost, %llu real)", f.counter[SPU_EMESH_C_LOST], f.counter[SPU_EMESH_C_VERTICES_REAL]);
    CHECK(!memcmp(before, vm_base + VERTEX_EA, sizeof before), "the ring under and behind the segment is as it was");
    engine_down();
}

static void test_a_slot_the_engine_cannot_place_makes_the_item_real(void)
{
    printf("-- an array without a contiguous guest span\n");
    engine_with_native_backend(SPU_EMESH_ON);
    native_vertices_at(VERTEX_EA, 0);
    native_list_at(LIST_EA, LIST_COUNT);
    attribute(UNPLACED_ATTRIBUTE, RSX_VTX_TYPE_FLOAT, 3, VERTEX_BYTES, GUEST_BYTES - VERTEX_BYTES);
    draw_all(VERTEX_EA, LIST_EA);
    CHECK(f.vertex_writes == 1 && stub.n_draw == 1 && !f.counter[SPU_EMESH_C_LOST], "made real once and drawn (%u writes, %u draws)",
          f.vertex_writes, stub.n_draw);
    engine_down();
}

static void test_a_span_past_the_item_end_makes_it_real(void)
{
    printf("-- an ordinary list that runs past the native item\n");
    engine_with_native_backend(SPU_EMESH_ON);
    native_vertices_at(VERTEX_EA, 0);
    for (u32 i = 0; i < LIST_COUNT; i++) {
        vm_base[LIST_EA + 2 * i] = 0;
        vm_base[LIST_EA + 2 * i + 1] = (u8)(i % (VERTEX_COUNT + VERTICES_PAST_THE_ITEM));
    }
    draw_all(VERTEX_EA, LIST_EA);
    CHECK(f.vertex_writes == 1 && !g_jobs_taken, "made real, not taken (%u writes, %u jobs)", f.vertex_writes, g_jobs_taken);
    CHECK(stub.n_draw == 1 && !f.counter[SPU_EMESH_C_LOST], "and drawn");
    engine_down();
}

static void test_a_lost_draw_writes_no_list(void)
{
    printf("-- a lost vertex stamp with a list that could not be claimed\n");
    engine_with_native_backend(SPU_EMESH_ON);
    native_vertices_at(VERTEX_EA, 0);
    native_list_at(LIST_EA, LIST_COUNT);
    f.item_alive = 0;
    bind_vertices(VERTEX_EA);
    draw_indexed(IDX_FORMAT_U16_MAIN, LIST_EA, FIRST_INDEX_SHIFT, LIST_COUNT - FIRST_INDEX_SHIFT);
    rsx_draw_engine_present();
    CHECK(!stub.n_draw && !f.index_writes, "dropped, no list written (%u writes)", f.index_writes);
    engine_down();
}

static void put_packed_position(u8* at, u32 vertex)
{
    for (u32 a = 0; a < 3; a++) {
        const float value = position_of(vertex, a);
        u32 bits;
        memcpy(&bits, &value, sizeof bits);
        put_be32(at + 4 * a, bits);
    }
}

static void write_the_upper_item(const spu_egpu_item* it, const uint8_t* ring, uint8_t* host_ea0)
{
    (void)ring;
    g_lifted_writes++;
    for (u32 v = 0; v < it->numv; v++) put_packed_position(host_ea0 + v * PACKED_VERTEX_BYTES, VERTICES_IN_THE_GAP + v);
}

static void publish_packed_item(u32 ea0)
{
    spu_egpu_item item = { .ea0 = ea0, .need = GAP_ITEM_VERTICES * PACKED_VERTEX_BYTES, .fmt = 2, .numv = GAP_ITEM_VERTICES };
    uint32_t word, generation;
    uint8_t* header = spu_egpu_alloc(ITEM_HEADER_BYTES, &word, &generation);
    assert(header);
    item.hdr = word;
    item.gen = generation;
    const int published = spu_egpu_publish(&item);
    assert(published);
    memset(vm_base + ea0, GARBAGE_BYTE, item.need);
    spu_egpu_stamp(item.seq, vm_base + ea0);
}

/* what the original path without native segments does with this draw: the upper item is written once and the backend gets its vertexes */
static void test_an_array_that_ends_inside_a_lifted_item_makes_it_real(int mode)
{
    printf("-- an array from below the items into one, switch %s\n", mode == SPU_EMESH_OFF ? "off" : "on");
    engine_with_native_backend(mode);
    spu_egpu_set_materializer(write_the_upper_item);
    publish_packed_item(GAP_LOWER_EA);
    publish_packed_item(GAP_UPPER_EA);
    const u32 array_ea = GAP_UPPER_EA - VERTICES_IN_THE_GAP * PACKED_VERTEX_BYTES;
    for (u32 v = 0; v < VERTICES_IN_THE_GAP; v++) put_packed_position(vm_base + array_ea + v * PACKED_VERTEX_BYTES, v);
    for (u32 i = 0; i < LIST_COUNT; i++) {
        vm_base[LIST_EA + 2 * i] = 0;
        vm_base[LIST_EA + 2 * i + 1] = (u8)(i % VERTICES_OF_THE_GAP_DRAW);
    }
    attribute(0, RSX_VTX_TYPE_FLOAT, 3, PACKED_VERTEX_BYTES, array_ea);
    draw_indexed(IDX_FORMAT_U16_MAIN, LIST_EA, 0, LIST_COUNT);
    rsx_draw_engine_present();
    CHECK(g_lifted_writes == 1 && !g_jobs_taken, "the upper item is made real once (%u writes, %u jobs)", g_lifted_writes, g_jobs_taken);
    CHECK(stub.n_draw == 1 && stub.draw_vertices == VERTICES_OF_THE_GAP_DRAW && sent_positions_are_the_vertices(),
          "the backend gets the real positions (%u draws, %u vertexes)", stub.n_draw, stub.draw_vertices);
    engine_down();
}

typedef enum { WRITE_TOO_OLD, WRITE_UNFIT, WRITE_PAST_THE_END, WRITE_UNPLACED } write_reason;

static void test_vertexes_that_cannot_be_written_drop_the_draw(write_reason why)
{
    static const char* const name[] = { "an item too old", "a format the item cannot give", "a list past the item", "an unplaced array" };
    printf("-- the bytes cannot be written: %s\n", name[why]);
    engine_with_native_backend(SPU_EMESH_ON);
    native_vertices_at(VERTEX_EA, why == WRITE_TOO_OLD ? FRAMES_TOO_OLD : 0);
    native_list_at(LIST_EA, LIST_COUNT);
    f.materialize_fails = 1;
    bind_vertices(VERTEX_EA);
    if (why == WRITE_UNFIT) attribute(ATTR_NORMAL, RSX_VTX_TYPE_UNORM8, 4, VERTEX_BYTES, VERTEX_EA + OFFSET_NORMAL);
    if (why == WRITE_UNPLACED) attribute(UNPLACED_ATTRIBUTE, RSX_VTX_TYPE_FLOAT, 3, VERTEX_BYTES, GUEST_BYTES - VERTEX_BYTES);
    if (why == WRITE_PAST_THE_END) {
        for (u32 i = 0; i < LIST_COUNT; i++) {
            vm_base[LIST_EA + 2 * i] = 0;
            vm_base[LIST_EA + 2 * i + 1] = (u8)(i % (VERTEX_COUNT + VERTICES_PAST_THE_ITEM));
        }
    }
    draw_indexed(IDX_FORMAT_U16_MAIN, LIST_EA, 0, LIST_COUNT);
    rsx_draw_engine_present();
    CHECK(!stub.n_draw && !g_jobs_taken, "the draw is dropped (%u draws, %u jobs)", stub.n_draw, g_jobs_taken);
    CHECK(f.counter[SPU_EMESH_C_LOST] == 1 && !f.counter[SPU_EMESH_C_VERTICES_REAL], "counted lost, not made real (%llu lost, %llu real)",
          f.counter[SPU_EMESH_C_LOST], f.counter[SPU_EMESH_C_VERTICES_REAL]);
    engine_down();
}

static void test_mode_off_looks_for_no_stamp(int mode)
{
    printf("-- switch %s\n", mode == SPU_EMESH_OFF ? "off" : "check");
    engine_with_native_backend(mode);
    native_vertices_at(VERTEX_EA, 0);
    memcpy(vm_base + VERTEX_EA + SPU_EMESH_STAMP_BYTES, f.vertices + SPU_EMESH_STAMP_BYTES,
           VERTEX_RANGE_BYTES - SPU_EMESH_STAMP_BYTES);
    memcpy(vm_base + LIST_EA, f.list, LIST_COUNT * 2);
    draw_all(VERTEX_EA, LIST_EA);
    CHECK(!f.vertex_views && !f.index_views && !f.vertex_writes && !f.index_writes, "the store is not asked (%u vertex views)",
          f.vertex_views);
    CHECK(stub.n_draw == 1 && indices_are(0, LIST_COUNT), "the draw goes as ever");
    native_list_at(LIST_EA + LIST_EA_STEP, LIST_COUNT);
    draw_all(OTHER_VERTEX_EA, LIST_EA + LIST_EA_STEP);
    CHECK(!f.index_views && !f.index_writes, "an index stamp is read as data");
    engine_down();
}

#ifdef EDGE_NATIVE_REAL_STORE
/* ---- the same engine against spu_edge_mesh.inc: a mesh is learnt from a hole as the lifted path writes it, and its stamps are
 * written as the emitting loop writes them. ------------------------------------------------------------------------------------ */
#include "spu_edge_bones.h"
#include "spu_edge_idx.h"
#include "spu_edge_record.h"

enum {
    MESH_HEADER_EA = 0x100000,
    MESH_FORMAT_EA = 0x100400,
    MESH_WEIGHTS_EA = 0x101000,
    MESH_POSITIONS_EA = 0x102000,
    MESH_ATTRIBUTES_EA = 0x103000,
    MESH_TAIL_EA = 0x104000,
    MESH_STREAM_BYTES = 512,
    HOLE_EA = 0x200000,
    GUEST_RING_EA = 0x300000,
    GUEST_RING_END_EA = 0x3F0000,
    GUEST_RING_IO = 0x00800000,
    SEGMENT_RING_BYTES = 0x1000,
    HOLE_VERTEX_DELTA = 0x400,
    PALETTE_MATRICES = 20,
    SPLIT = 128,
};

#define REAL_RING_BYTES (128u << 20)
static u8 g_real_ring[REAL_RING_BYTES] __attribute__((aligned(4096)));
static spu_emesh_entry* g_learnt;

static int tracker_query(uint32_t ea, uint32_t bytes, uint64_t* stamp) { (void)ea; (void)bytes; (void)stamp; return 1; }
static const uint8_t* tracker_guest(uint32_t ea, uint32_t bytes) { return (uint64_t)ea + bytes <= GUEST_BYTES ? vm_base + ea : NULL; }
static void tracker_distrust(uint32_t ea, uint32_t bytes) { (void)ea; (void)bytes; }
static const spu_egpu_record_tracker k_tracker = { tracker_query, tracker_query, tracker_guest, tracker_distrust };

static void put_be16(u8* at, u32 v) { at[0] = (u8)(v >> 8); at[1] = (u8)v; }

static void write_the_lifted_hole(void)
{
    const u32 io = GUEST_RING_IO, format = RSX_VTX_TYPE_FLOAT | 3u << 4 | VERTEX_BYTES << 8;
    const u32 command[][2] = {
        { 0x1740, format }, { 0x1744, format }, { 0x1680, io + HOLE_VERTEX_DELTA }, { 0x1684, io + HOLE_VERTEX_DELTA + 12 },
        { 0x181C, io }, { 0x1808, 5 }, { 0x1824, (SPLIT - 1u) << 24 }, { 0x1824, SPLIT | (LIST_COUNT - SPLIT - 1u) << 24 },
        { 0x1808, 0 }, { 0x1D6C, 0x800 }, { 0x1D74, GUEST_RING_EA + SEGMENT_RING_BYTES },
    };
    const u32 commands = sizeof command / sizeof *command;
    memset(vm_base + HOLE_EA, 0, 256);
    for (u32 i = 0; i < commands; i++) {
        put_be32(vm_base + HOLE_EA + 8 * i, 1u << 18 | command[i][0]);
        put_be32(vm_base + HOLE_EA + 8 * i + 4, command[i][1]);
    }
    put_be32(vm_base + HOLE_EA + 8 * commands, 7u << 18 | 0x100u);
}

static int learn_the_mesh(void)
{
    static u8 weights[VERTEX_COUNT], positions[16 * VERTEX_COUNT], palette[PALETTE_MATRICES * 48];
    u8* header = vm_base + MESH_HEADER_EA;
    put_be16(header + 0x0A, LIST_COUNT);
    put_be32(header + 0x10, MESH_WEIGHTS_EA);
    put_be32(header + 0x14, MESH_POSITIONS_EA);
    put_be32(header + 0x18, MESH_ATTRIBUTES_EA);
    put_be16(header + 0x24, MESH_STREAM_BYTES);
    put_be16(header + 0x26, MESH_STREAM_BYTES);
    put_be16(header + 0x28, MESH_STREAM_BYTES);
    put_be32(header + 0x3C, MESH_TAIL_EA);
    put_be16(header + 0x36, PALETTE_MATRICES * 48);

    spu_emesh_handover handover;
    memset(&handover, 0, sizeof handover);
    put_be32(handover.record + SPU_EMESH_REC_HOLE, HOLE_EA);
    put_be32(handover.record + SPU_EMESH_REC_HEADER, MESH_HEADER_EA);
    put_be32(handover.record + SPU_EMESH_REC_FORMAT, MESH_FORMAT_EA);
    handover.ring_start = handover.cursor_before = GUEST_RING_EA;
    handover.ring_io_start = GUEST_RING_IO;
    handover.ring_end = GUEST_RING_END_EA;
    spu_emesh_learn_open(&handover);

    write_the_lifted_hole();
    for (u32 i = 0; i < LIST_COUNT; i++) put_be16(vm_base + GUEST_RING_EA + 2 * i, g_list[i]);
    spu_emesh_published published;
    memset(&published, 0, sizeof published);
    published.item = (spu_egpu_item){ .ea0 = GUEST_RING_EA + HOLE_VERTEX_DELTA, .need = VERTEX_RANGE_BYTES,
                                      .fmt = FMT_POSITION_TWO_WORDS, .numv = VERTEX_COUNT };
    published.header[0] = 1;
    published.header[1] = 1;   /* more than one bone a vertex */
    published.header[2] = VERTEX_COUNT;
    published.header[7] = published.header[8] = 1;
    published.stream[7] = weights;
    published.stream_bytes[7] = sizeof weights;
    published.stream[8] = positions;
    published.stream_bytes[8] = sizeof positions;
    published.palette = palette;
    published.matrices = PALETTE_MATRICES;
    if (spu_emesh_learning()) spu_emesh_learn_item(&published);
    return spu_emesh_learn_close(GUEST_RING_EA + SEGMENT_RING_BYTES);
}

static int materialize_the_scene(const spu_egpu_item* item, const uint8_t* ring, uint8_t* host_ea0)
{
    CHECK(ring == g_real_ring, "the materializer gets the ring");
    f.vertex_writes++;
    memcpy(host_ea0, f.vertices, item->need);
    return 1;
}

static void engine_with_real_store(void)
{
    unsetenv("PS3RECOMP_EDGE_GPUSKIN_TEST");
    unsetenv("HZ_POSE_LINK");
    setenv("PS3_EDGE_RESIDENT", "1", 1);
    setenv("PS3_EDGE_PRESSURE", "1", 1);
    engine_with_native_backend(SPU_EMESH_ON);
    spu_egpu_record_configure(SPU_EGPU_RECORD_ON, 0, 0, &k_tracker);
    spu_edge_bones_set_mode(EDGE_BONES_ON);
    const spu_emesh_settings on = { SPU_EMESH_ON, 0, 4, 32u << 20, 32u << 10 };
    const int mode = spu_emesh_configure(&on, &k_tracker);
    spu_egpu_set_ring(g_real_ring, REAL_RING_BYTES);
    spu_emesh_set_vertex_materializer(materialize_the_scene);
    CHECK(mode == SPU_EMESH_ON && spu_emesh_active(), "the real store is on");
    CHECK(learn_the_mesh() == 1, "the mesh is learnt");
    const spu_emesh_key key = { MESH_HEADER_EA, MESH_FORMAT_EA, 0 };
    spu_emesh_verdict why;
    g_learnt = spu_emesh_acquire(&key, &why);
    CHECK(g_learnt != NULL, "the entry is there (verdict %d)", (int)why);
    if (g_learnt) spu_emesh_release(g_learnt);
}

/* what the emitting loop leaves for one segment: an item in the ring and the two stamps over garbage; returns the item's word */
static u32 real_segment_at(u32 ea0, u32 list_ea, u32 frames_old)
{
    uint32_t word, generation;
    uint8_t* header = spu_egpu_alloc(SPU_EMESH_ITEM_BYTES, &word, &generation);
    assert(header);
    memcpy(header, g_learnt->item, sizeof g_learnt->item);
    memset(vm_base + ea0, GARBAGE_BYTE, VERTEX_RANGE_BYTES);
    memset(vm_base + list_ea, GARBAGE_BYTE, LIST_COUNT * 2);
    const spu_emesh_stamp vertex = spu_emesh_vertex_stamp(ea0, word, generation - frames_old, g_learnt->slot, g_learnt->serial);
    const spu_emesh_stamp index = spu_emesh_index_stamp(list_ea, g_learnt->slot, g_learnt->index_count, g_learnt->serial);
    memcpy(vm_base + ea0, &vertex, sizeof vertex);
    memcpy(vm_base + list_ea, &index, sizeof index);
    return word;
}

static unsigned long long real_counted(unsigned counter)
{
    unsigned long long total[SPU_EMESH_COUNTERS];
    spu_emesh_counters_sum(total);
    return total[counter];
}

static void real_draw(int only_register_2, u32 first, u32 frames_old, int break_the_stamp)
{
    printf("-- real store: %s, first index %u, %u frames old%s\n", only_register_2 ? "register 2 only" : "three arrays", first,
           frames_old, break_the_stamp ? ", stamp not the entry's" : "");
    engine_with_real_store();
    if (!g_learnt) return;
    if (only_register_2) load_programs_reading(ATTR_NORMAL);
    const u32 word = real_segment_at(VERTEX_EA, LIST_EA, frames_old);
    if (break_the_stamp) vm_base[VERTEX_EA + 12] ^= 1;
    bind_vertices(VERTEX_EA);
    draw_indexed(IDX_FORMAT_U16_MAIN, LIST_EA, first, LIST_COUNT - first);
    rsx_draw_engine_present();
    if (break_the_stamp) {
        CHECK(!stub.n_draw && !g_jobs_taken && real_counted(SPU_EMESH_C_LOST) == 1, "dropped and counted (%u draws, %llu lost)",
              stub.n_draw, real_counted(SPU_EMESH_C_LOST));
    } else {
        CHECK(stub.n_draw == 1 && indices_are(first, LIST_COUNT - first) && !real_counted(SPU_EMESH_C_LOST),
              "drawn with the list's indices (%u draws, %u indices)", stub.n_draw, stub.draw_indices);
        if (frames_old >= FRAMES_TOO_OLD)
            CHECK(f.vertex_writes == 1 && !g_jobs_taken && real_counted(SPU_EMESH_C_TOO_OLD) == 1, "too old: made real (%u writes)",
                  f.vertex_writes);
        else
            CHECK(g_jobs_taken == 1 && g_job[0].hdr == word && g_job[0].count == VERTEX_COUNT && !f.vertex_writes &&
                      g_job[0].spec[0] == (only_register_2 ? SPEC_NORMAL_ALONE : SPEC_POSITION),
                  "taken: one job with the item (%u jobs, spec %x)", g_jobs_taken, g_job[0].spec[0]);
        CHECK(real_counted(first ? SPU_EMESH_C_LISTS_REAL : SPU_EMESH_C_LISTS) == 1, "the list is %s", first ? "made real" : "claimed");
    }
    engine_down();
}

static void real_store_tests(void)
{
    real_draw(0, 0, 0, 0);
    real_draw(1, 0, 0, 0);
    real_draw(0, FIRST_INDEX_SHIFT, 0, 0);
    real_draw(0, 0, FRAMES_TOO_OLD, 0);
    real_draw(0, 0, 0, 1);
}
#endif

int main(void)
{
    setenv("PS3RECOMP_EDGE_GPUSKIN", "1", 1);
    setenv("PS3RECOMP_ENG_DIRECT_REMAP", "1", 1);
    setenv("PS3RECOMP_ENG_IMPLICIT_RANGE", "1", 1);
    setenv("PS3RECOMP_WTRACK", "0", 1);
    vm_base = (u8*)calloc(1, GUEST_BYTES);
    if (!vm_base) { printf("[FAIL] guest memory\n"); return 1; }
    ppu_vm_size = GUEST_BYTES;
#ifdef EDGE_NATIVE_REAL_STORE
    real_store_tests();
#else
    test_a_native_draw_is_taken(0);
    test_a_native_draw_is_taken(1);
    test_an_old_lifted_item_inside_the_native_range_is_left_alone(0);
    test_an_old_lifted_item_inside_the_native_range_is_left_alone(OLD_ITEM_FIRST_VERTEX);
    test_a_failed_view_drops_the_draw();
    test_an_item_too_old_is_made_real();
    for (draw_form form = FORM_U32; form <= FORM_PAST_THE_LIST; form++) test_a_form_that_cannot_claim_gets_the_real_list(form);
    test_native_list_with_ordinary_vertices_and_the_reverse();
    test_a_format_the_item_cannot_give_is_made_real();
    test_lifted_and_native_draws_in_one_frame();
    test_the_backend_refusing_the_job_makes_the_native_item_real();
    test_a_program_that_does_not_read_register_0(1);
    test_a_program_that_does_not_read_register_0(0);
    test_a_left_over_register_0_at_a_lost_stamp_does_not_drop_the_draw(OTHER_VERTEX_EA + OFFSET_NORMAL);
    test_a_left_over_register_0_at_a_lost_stamp_does_not_drop_the_draw(ELSEWHERE_BELOW_EA);
    test_a_left_over_register_0_at_a_lost_stamp_does_not_drop_the_draw(VERTEX_EA + VERTEX_BYTES);
    test_mode_off_looks_for_no_stamp(SPU_EMESH_OFF);
    test_mode_off_looks_for_no_stamp(SPU_EMESH_CHECK);
    for (int lifted = 0; lifted < 2; lifted++)
        for (int live = 0; live < 2; live++) test_an_old_native_stamp_inside_the_vertex_is_not_looked_at(lifted, live);
    test_a_slot_the_engine_cannot_place_makes_the_item_real();
    test_a_span_past_the_item_end_makes_it_real();
    test_a_lost_draw_writes_no_list();
    for (write_reason why = WRITE_TOO_OLD; why <= WRITE_UNPLACED; why++) test_vertexes_that_cannot_be_written_drop_the_draw(why);
    test_an_array_that_ends_inside_a_lifted_item_makes_it_real(SPU_EMESH_OFF);
    test_an_array_that_ends_inside_a_lifted_item_makes_it_real(SPU_EMESH_ON);
#endif
    free(vm_base);
    printf(g_failures ? "\n%d check(s) FAILED\n" : "\nall checks passed\n", g_failures);
    return g_failures ? 1 : 0;
}
