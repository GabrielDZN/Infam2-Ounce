/* PS3_EDGE_NATIVE_JOB, the claim loop (natives/spu/edge223_loop.h) against a fake mesh store, fake atomics, decrementer and GPU ring,
 * a C model of the lifted steps around it (0x5FD0, 0x6020, 0x6060, 0x6138, 0x61BC, 0x61D8) and a renderer thread that executes the
 * command-buffer holes in list order.
 *
 * Each executed hole releases its own segment's end in the ring label, whatever the label held before, and a write that touches bytes
 * of a segment whose hole has not run is a failure.
 *
 * Build (host), from the tree root:
 *   cc -std=gnu17 -O1 -g -Wall -Wextra -pthread -D_GNU_SOURCE -I natives/spu -I engine/runtime/spu -I engine/include \
 *      switch/tests/test_edge_native_loop.c -o t
 * Run: ./t   (exit 0 when every check passed). -DEDGE_NATIVE_LOOP_MUTATION=1..12 plants a bug the run must report. */
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "spu_context.h"
#include "spu_edge_mesh.h"

enum {
    VM_BYTES = 24 << 20, LINE_BYTES = 128, MAX_RECORDS = 400, MAX_SPUS = 3,
    PARAM_LS = 0x1000, RECORD_LS = 0x1100, KERNEL_PTR_LS = 0xF6B0, KERNEL_LS = 0x2000,
    RING_CONTROL_EA = 0x10000, COUNTER_EA = 0x20000, STOP_EA = 0x20100, LABEL_EA = 0x30000,
    LIST_EA = 0x40000, HOLE_EA = 0x50000, CONSTANTS_EA = 0x80000, POSE_EA = 0x100000, RING_EA = 0x400000,
    CONSTANTS_BYTES = 128, POSE_STRIDE = 0x2000, RING_SPAN = 6 * SPU_EMESH_SEGMENT_RING_BYTES, IO_BASE = 0x01000000,
    HOLE_BYTES = 4 * SPU_EMESH_HOLE_WORDS, GPU_BYTES = 32 << 20, GPU_GENERATION = 7
};
#define HOLE_JUMP_SELF 0x20000000u
#define LIFTED_HOLE_HEADER 0x00041D90u
#define BOGUS_LABEL 0x00ABCDE0u

enum { MESH_SMALL, MESH_TWO_PIECES, MESH_LARGE, MESH_PLAIN, MESH_UNKNOWN, MESH_STALE, MESH_NO_SKIP, MESH_LONG_HOLE, MESHES };

typedef struct {
    int mesh;
    int bad_rest, bad_pose_first, bad_pose_second, optional, uncommitted_constants;
} RecordPlan;

typedef struct {
    unsigned threads, records, batch, check_period;
    int mode;
    uint32_t time_limit, clock_step;
    unsigned optional_percent, rest_percent, pose_percent, memory_percent, no_gpu_percent, busy_percent, halt_percent;
    unsigned uniform_mesh;          /* 1 + the only mesh used; 0 = a random mix */
    unsigned seed;
} Scenario;

uint8_t* vm_base;
void (*g_spu_put_hook)(uint32_t ea, uint32_t size);

static Scenario g_scenario;
static RecordPlan g_plan[MAX_RECORDS];
static spu_emesh_entry g_mesh[MESHES];
static uint8_t* g_gpu;
static uint32_t g_gpu_used;
static int g_writer_pins;
static unsigned long long g_counters[SPU_EMESH_COUNTERS];
static unsigned g_finished[MAX_RECORDS];
static unsigned g_model_stops, g_launched, g_running, g_jobs_done, g_compared, g_host_writes, g_learn_drops, g_audits;
static unsigned g_native_registered, g_failures;
static int g_workers_done, g_refuse_registration, g_mode_reported = SPU_EMESH_ON, g_trim_off = 1;
static uint32_t g_registered[8];

#define FAIL(...) do { if (__atomic_add_fetch(&g_failures, 1, __ATOMIC_RELAXED) <= 12) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define CHECK(condition) do { if (!(condition)) FAIL("%s", #condition); } while (0)

static _Thread_local uint32_t t_random = 1;
static uint32_t random_next(void)
{
    t_random ^= t_random << 13; t_random ^= t_random >> 17; t_random ^= t_random << 5;
    return t_random;
}
static int chance(unsigned percent) { return random_next() % 100 < percent; }

static uint32_t be32(const uint8_t* p) { return spu_emesh_be32(p); }
static void put_be32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static uint32_t record_ea(unsigned i) { return LIST_EA + 32 * i; }
static uint32_t hole_ea(unsigned i) { return HOLE_EA + HOLE_BYTES * i; }
static uint32_t ring_start(unsigned spu) { return RING_EA + (RING_SPAN + 0x1000) * spu; }
static uint32_t ring_line(unsigned spu) { return RING_CONTROL_EA + LINE_BYTES + LINE_BYTES * spu; }

/* ---------------------------------------------------------------- the guest ring as the renderer sees it */
typedef struct { uint32_t from, to; } Emission;
typedef struct { Emission at[MAX_RECORDS]; unsigned count; uint32_t cursor; int newest_record; } Ring;
static Ring g_rings[MAX_SPUS];
static pthread_mutex_t g_ring_lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local unsigned t_spu;
static _Thread_local struct { uint32_t ea, bytes; } t_last_ring_note;

static void ring_emit(unsigned spu, uint32_t from, uint32_t bytes)
{
    pthread_mutex_lock(&g_ring_lock);
    Ring* r = &g_rings[spu];
    for (unsigned i = 0; i < r->count; i++)
        if (from < r->at[i].to && r->at[i].from < from + bytes)
            FAIL("spu %u writes [%x,%x) over [%x,%x) whose hole has not run", spu, from, from + bytes, r->at[i].from, r->at[i].to);
    r->at[r->count++] = (Emission){ from, from + bytes };
    r->cursor = from + bytes;
    pthread_mutex_unlock(&g_ring_lock);
}
/* a job's segments lie in its ring in the order of their records */
static void ring_order(unsigned spu, int record)
{
    if (record <= g_rings[spu].newest_record) FAIL("spu %u places record %d behind record %d", spu, record, g_rings[spu].newest_record);
    g_rings[spu].newest_record = record;
}
/* the hole of the segment that ends at `end` has run */
static void ring_release(unsigned spu, uint32_t end)
{
    pthread_mutex_lock(&g_ring_lock);
    Ring* r = &g_rings[spu];
    unsigned i = 0;
    while (i < r->count && r->at[i].to != end) i++;
    if (i < r->count) r->at[i] = r->at[--r->count];
    else FAIL("spu %u: a hole releases %x, the end of no segment in flight", spu, end);
    __atomic_store_n((uint32_t*)(vm_base + LABEL_EA + 16 * spu), __builtin_bswap32(end), __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_ring_lock);
}

/* ---------------------------------------------------------------- what the runtime gives the loop */
static pthread_mutex_t g_atomic_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_line_version[VM_BYTES / LINE_BYTES];
static _Thread_local uint32_t t_reserved_line, t_reserved_version;

int spu_mfc_atomic_raw(spu_context* ctx, uint32_t cmd)
{
    const uint32_t line = ctx->mfc_eal / LINE_BYTES;
    pthread_mutex_lock(&g_atomic_lock);
    if (cmd == MFC_GETLLAR_CMD) {
        memcpy(ctx->ls + ctx->mfc_lsa, vm_base + ctx->mfc_eal, LINE_BYTES);
        t_reserved_line = line;
        t_reserved_version = g_line_version[line];
        ctx->atomic_stat = 0;
    } else if (t_reserved_line == line && t_reserved_version == g_line_version[line] && !chance(5)) {
        memcpy(vm_base + ctx->mfc_eal, ctx->ls + ctx->mfc_lsa, LINE_BYTES);
        g_line_version[line]++;
        ctx->atomic_stat = 0;
    } else {
        ctx->atomic_stat = 1;
    }
    pthread_mutex_unlock(&g_atomic_lock);
    return 0;
}
uint32_t spu_native_atomic_add32(spu_context* ctx, uint32_t ea, uint32_t v)
{
    (void)ctx;
    pthread_mutex_lock(&g_atomic_lock);
    const uint32_t old = be32(vm_base + ea);
    put_be32(vm_base + ea, old + v);
    g_line_version[ea / LINE_BYTES]++;
    pthread_mutex_unlock(&g_atomic_lock);
    return old;
}
int spu_native_ea_ok(uint32_t ea, uint32_t size)
{
    if (ea < 0x1000 || (uint64_t)ea + size > VM_BYTES) return 0;
    if (ea >= CONSTANTS_EA && ea < CONSTANTS_EA + CONSTANTS_BYTES * MAX_RECORDS)
        return !g_plan[(ea - CONSTANTS_EA) / CONSTANTS_BYTES].uncommitted_constants;
    return 1;
}
static _Thread_local uint32_t t_decrementer;
static uint32_t decrementer_read(void) { return t_decrementer -= random_next() % (g_scenario.clock_step + 1); }
#define EDGE_LOOP_DECREMENTER(ctx) ((void)(ctx), decrementer_read())

static void edge_native_check_register(void) {}
static int edge_cull_trim_off(void) { return g_trim_off; }
static void eix_host_write(uint32_t ea, uint32_t size) { (void)ea; (void)size; __atomic_add_fetch(&g_host_writes, 1, __ATOMIC_RELAXED); }
static uint64_t edge254_native_cpu_ns(void) { static _Thread_local uint64_t ns; return ns += 100; }

int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*))
{
    (void)image_id; (void)fn;
    if ((int)addr == g_refuse_registration) return -1;
    g_registered[g_native_registered++] = addr;
    return 0;
}

uint8_t* spu_egpu_alloc(uint32_t bytes, uint32_t* word_off, uint32_t* gen)
{
    CHECK(bytes % 16 == 0);
    if (chance(g_scenario.no_gpu_percent)) return NULL;
    const uint32_t at = __atomic_fetch_add(&g_gpu_used, bytes, __ATOMIC_RELAXED);
    if (at + bytes > GPU_BYTES) { FAIL("fake GPU ring exhausted"); return NULL; }
    __atomic_add_fetch(&g_writer_pins, 1, __ATOMIC_RELAXED);
    *word_off = at / 4;
    *gen = GPU_GENERATION;
    return g_gpu + at;
}
void spu_edge_bones_abandon(uint32_t generation)
{
    CHECK(generation == GPU_GENERATION);
    __atomic_sub_fetch(&g_writer_pins, 1, __ATOMIC_RELAXED);
}
uint32_t spu_egpu_gen(void) { return GPU_GENERATION; }

/* ---------------------------------------------------------------- the store */
static const spu_emesh_settings* fake_settings(void)
{
    static _Thread_local spu_emesh_settings s;
    s = (spu_emesh_settings){ g_scenario.mode, g_scenario.check_period, g_scenario.batch, 0, 0 };
    return &s;
}
int spu_emesh_configure_from_env(void) { return g_mode_reported; }
const spu_emesh_settings* spu_emesh_get_settings(void) { return fake_settings(); }
int spu_emesh_active(void) { return 1; }
static int mesh_of_key(const spu_emesh_key* key) { return (int)key->variant; }
int spu_emesh_known(const spu_emesh_key* key) { return mesh_of_key(key) != MESH_UNKNOWN; }
spu_emesh_entry* spu_emesh_acquire(const spu_emesh_key* key, spu_emesh_verdict* why)
{
    const int mesh = mesh_of_key(key);
    if (mesh == MESH_UNKNOWN) { *why = SPU_EMESH_UNKNOWN; return NULL; }
    if (chance(g_scenario.busy_percent)) { *why = SPU_EMESH_BUSY; return NULL; }
    __atomic_add_fetch(&g_mesh[mesh].readers, 1, __ATOMIC_SEQ_CST);
    *why = SPU_EMESH_OK;
    return &g_mesh[mesh];
}
spu_emesh_verdict spu_emesh_current(spu_emesh_entry* entry) { return entry == &g_mesh[MESH_STALE] ? SPU_EMESH_HEADER : SPU_EMESH_OK; }
void spu_emesh_release(spu_emesh_entry* entry) { __atomic_sub_fetch(&entry->readers, 1, __ATOMIC_SEQ_CST); }
void spu_emesh_audit_step(void) { __atomic_add_fetch(&g_audits, 1, __ATOMIC_RELAXED); }
void spu_emesh_count(unsigned counter, unsigned long long amount) { __atomic_add_fetch(&g_counters[counter], amount, __ATOMIC_RELAXED); }

static _Thread_local struct { int open; spu_emesh_handover handover; } t_learn;
void spu_emesh_learn_open(const spu_emesh_handover* handover)
{
    CHECK(!t_learn.open);
    t_learn.open = 1;
    t_learn.handover = *handover;
    const uint32_t guest_cursor = be32(vm_base + ring_line(t_spu) + 12);
    if (handover->cursor_before != guest_cursor || guest_cursor != g_rings[t_spu].cursor)
        FAIL("hand-over with cursor %x, guest ring line %x, last emission ended at %x", handover->cursor_before, guest_cursor, g_rings[t_spu].cursor);
    CHECK(handover->ring_start == ring_start(t_spu) && handover->ring_end == ring_start(t_spu) + RING_SPAN);
}
int spu_emesh_learn_close(uint32_t cursor_after)
{
    CHECK(t_learn.open);
    CHECK(cursor_after == be32(vm_base + ring_line(t_spu) + 12));
    t_learn.open = 0;
    return 0;
}
void spu_emesh_learn_drop(void) { t_learn.open = 0; __atomic_add_fetch(&g_learn_drops, 1, __ATOMIC_RELAXED); }

/* ---------------------------------------------------------------- what a native hole, item and stamp must look like */
static uint32_t pose_ea_of(unsigned record) { return POSE_EA + POSE_STRIDE * record; }
static uint32_t rest_word(unsigned record, unsigned axis) { return 0x3F800000u + record * 16 + axis; }

static uint32_t expected_hole(const spu_emesh_entry* mesh, unsigned spu, uint32_t cursor, int wrapped, uint32_t out[SPU_EMESH_HOLE_WORDS])
{
    uint32_t words = 0;
    static const uint32_t wrap[8] = { 0x00041710u, 0, 0x00041714u, 0, 0x00041714u, 0, 0x00041714u, 0 };
    if (wrapped) for (unsigned i = 0; i < 8; i++) out[words++] = __builtin_bswap32(wrap[i]);
    const unsigned shift = words;
    memcpy(out + words, mesh->hole, 4 * mesh->hole_words);
    words += mesh->hole_words;
    const uint32_t io = IO_BASE + (cursor - ring_start(spu));
    out[shift + 1] = __builtin_bswap32(io + mesh->vertex_delta);
    out[shift + 3] = __builtin_bswap32(io + mesh->index_delta);
    out[shift + 5] = __builtin_bswap32(LABEL_EA + 16 * spu - 0x20000000u);
    out[shift + 7] = __builtin_bswap32(cursor + mesh->ring_bytes);
    if (wrapped) out[words - 1] = __builtin_bswap32(__builtin_bswap32(out[words - 1]) - (8u << 18));
    return words;
}

static void check_item(unsigned record, const spu_emesh_entry* mesh, uint32_t item_word)
{
    uint32_t header[SPU_EGPU_HDR_WORDS], descriptor[EDGE_BONES_DESCRIPTOR_WORDS];
    const uint8_t* item = g_gpu + 4ull * item_word;
    memcpy(header, item, sizeof header);
    memcpy(descriptor, item + sizeof header, sizeof descriptor);
    for (unsigned i = 0; i < SPU_EGPU_HDR_WORDS; i++) CHECK(header[i] == (i == 6 ? item_word + SPU_EGPU_HDR_WORDS : mesh->item[i]));
    CHECK(descriptor[0] == EDGE_BONES_DESCRIPTOR_MAGIC);
    CHECK(descriptor[1] == mesh->pose_bytes[0] / 48 && descriptor[3] == mesh->pose_bytes[1] / 48);
    CHECK(descriptor[2] == item_word + SPU_EMESH_ITEM_BYTES / 4 && descriptor[4] == descriptor[2] + mesh->pose_bytes[0] / 4);
    for (unsigned axis = 0; axis < 3; axis++) CHECK(descriptor[5 + axis] == rest_word(record, axis));
    const uint8_t* pose = item + SPU_EMESH_ITEM_BYTES;
    for (unsigned piece = 0; piece < 2; piece++) {
        CHECK(!memcmp(pose, vm_base + pose_ea_of(record) + mesh->pose_offset[piece], mesh->pose_bytes[piece]));
        pose += mesh->pose_bytes[piece];
    }
}

/* the loop notes the ring range, then the hole: both notes of one segment come from the thread that wrote it */
static void note_write(uint32_t ea, uint32_t bytes)
{
    if (ea >= RING_EA) {
        t_last_ring_note.ea = ea;
        t_last_ring_note.bytes = bytes;
        ring_emit(t_spu, ea, bytes);
        return;
    }
    const unsigned record = (ea - HOLE_EA) / HOLE_BYTES;
    const RecordPlan* plan = &g_plan[record];
    const spu_emesh_entry* mesh = &g_mesh[plan->mesh];
    const uint32_t cursor = t_last_ring_note.ea;
    CHECK(t_last_ring_note.bytes == mesh->ring_bytes);
    CHECK(!plan->optional && !plan->bad_rest && !plan->uncommitted_constants && !plan->bad_pose_first && !plan->bad_pose_second);
    CHECK(plan->mesh != MESH_UNKNOWN && plan->mesh != MESH_STALE);
    spu_emesh_stamp vertex, index;
    memcpy(&vertex, vm_base + cursor + mesh->vertex_delta, sizeof vertex);
    memcpy(&index, vm_base + cursor + mesh->index_delta, sizeof index);
    const spu_emesh_stamp vertex_expected =
        spu_emesh_vertex_stamp(cursor + mesh->vertex_delta, vertex.w[1], GPU_GENERATION, mesh->slot, mesh->serial);
    const spu_emesh_stamp index_expected = spu_emesh_index_stamp(cursor + mesh->index_delta, mesh->slot, mesh->index_count, mesh->serial);
    CHECK(!memcmp(&vertex, &vertex_expected, sizeof vertex));
    CHECK(!memcmp(&index, &index_expected, sizeof index));
    check_item(record, mesh, vertex.w[1]);
    CHECK(bytes == 4 * mesh->hole_words || bytes == 4 * (mesh->hole_words + 8));
    CHECK(__atomic_load_n(&mesh->last_used, __ATOMIC_RELAXED) == GPU_GENERATION);
    __atomic_add_fetch(&g_finished[record], 1, __ATOMIC_RELAXED);
    ring_order(t_spu, (int)record);
}

uint32_t spu_emesh_compare(const spu_emesh_dry* native, uint32_t cursor_lifted)
{
    const unsigned record = (spu_emesh_be32(native->record) - HOLE_EA) / HOLE_BYTES;
    const spu_emesh_entry* mesh = native->entry;
    CHECK(record < MAX_RECORDS && __atomic_load_n(&mesh->readers, __ATOMIC_RELAXED) > 0);
    CHECK(native->cursor_before == t_learn.handover.cursor_before);
    const uint32_t cursor = native->wrapped ? ring_start(t_spu) : native->cursor_before;
    CHECK(native->cursor_after == cursor + mesh->ring_bytes);
    CHECK(native->vertex_ea == cursor + mesh->vertex_delta && native->index_ea == cursor + mesh->index_delta);
    uint32_t hole[SPU_EMESH_HOLE_WORDS];
    const uint32_t words = expected_hole(mesh, t_spu, cursor, (int)native->wrapped, hole);
    CHECK(native->hole_words == words && !memcmp(native->hole, hole, 4 * words));
    check_item(record, mesh, native->item_word);
    CHECK(cursor_lifted == be32(vm_base + ring_line(t_spu) + 12));
    __atomic_add_fetch(&g_compared, 1, __ATOMIC_RELAXED);
    return 0;
}

#include "edge223_loop.h"

/* ---------------------------------------------------------------- the renderer: executes holes in list order */
static void renderer_check(unsigned record)
{
    const uint8_t* hole = vm_base + hole_ea(record);
    uint32_t words[SPU_EMESH_HOLE_WORDS];
    memcpy(words, hole, sizeof words);
    const uint32_t first = __builtin_bswap32(words[0]);
    if (first == LIFTED_HOLE_HEADER) {
        ring_release(__builtin_bswap32(words[2]), __builtin_bswap32(words[1]));
        return;
    }
    const spu_emesh_entry* mesh = &g_mesh[g_plan[record].mesh];
    const int wrapped = first == 0x00041710u;
    const unsigned shift = wrapped ? 8 : 0;
    const uint32_t label = __builtin_bswap32(words[shift + 5]) + 0x20000000u;
    const unsigned spu = (label - LABEL_EA) / 16;
    if (spu >= g_scenario.threads) { FAIL("record %u releases label %x, no SPU's", record, label); return; }
    const uint32_t cursor = __builtin_bswap32(words[shift + 7]) - mesh->ring_bytes;
    uint32_t expected[SPU_EMESH_HOLE_WORDS];
    const uint32_t count = expected_hole(mesh, spu, cursor, wrapped, expected);
    if (memcmp(words, expected, 4 * count)) FAIL("record %u: hole differs when its first word is visible", record);
    if (wrapped) CHECK(cursor == ring_start(spu));
    ring_release(spu, cursor + mesh->ring_bytes);
}

static void* renderer_thread(void* argument)
{
    (void)argument;
    t_random = g_scenario.seed * 31 + 5;
    for (unsigned record = 0; record < g_scenario.records;) {
        const uint32_t word = __atomic_load_n((const uint32_t*)(vm_base + hole_ea(record)), __ATOMIC_ACQUIRE);
        if (__builtin_bswap32(word) == (HOLE_JUMP_SELF | hole_ea(record))) {
            if (__atomic_load_n(&g_workers_done, __ATOMIC_ACQUIRE) &&
                __builtin_bswap32(__atomic_load_n((const uint32_t*)(vm_base + hole_ea(record)), __ATOMIC_ACQUIRE)) ==
                    (HOLE_JUMP_SELF | hole_ea(record))) {
                record++;
                continue;
            }
            sched_yield();
            continue;
        }
        if (chance(20)) usleep(random_next() % 200);
        renderer_check(record);
        record++;
    }
    return NULL;
}

/* ---------------------------------------------------------------- the lifted steps around the loop */
static uint32_t lifted_room(unsigned spu)
{
    const uint8_t* line = vm_base + ring_line(spu);
    const uint32_t start = be32(line), end = be32(line + 8), cursor = be32(line + 12);
    const uint32_t label = __builtin_bswap32(__atomic_load_n((const uint32_t*)(vm_base + LABEL_EA + 16 * spu), __ATOMIC_ACQUIRE));
    if (label > cursor) return label - cursor;
    return end - cursor > label - start ? end - cursor : label - start;
}

/* the segment driver: takes its bytes of the ring, writes its hole, returns 0 when it cannot go on */
static uint32_t lifted_segment(spu_context* ctx, unsigned spu, int* driver_ok)
{
    const uint8_t* record = ctx->ls + RECORD_LS;
    const unsigned i = (be32(record) - HOLE_EA) / HOLE_BYTES;
    CHECK(i < g_scenario.records && !memcmp(record, vm_base + record_ea(i), 32));
    uint8_t* line = vm_base + ring_line(spu);
    const uint32_t bytes = 16 * (1 + random_next() % ((SPU_EMESH_SEGMENT_RING_BYTES - 32) / 16));
    uint32_t cursor = be32(line + 12);
    if (be32(line + 8) - cursor < bytes) cursor = be32(line);
    ring_emit(spu, cursor, bytes);
    ring_order(spu, (int)i);
    pthread_mutex_lock(&g_atomic_lock);
    put_be32(line + 12, cursor + bytes);
    g_line_version[ring_line(spu) / LINE_BYTES]++;
    pthread_mutex_unlock(&g_atomic_lock);
    uint8_t* hole = vm_base + hole_ea(i);
    memset(hole + 4, 0, HOLE_BYTES - 4);
    put_be32(hole + 4, cursor + bytes);
    put_be32(hole + 8, spu);
    __atomic_add_fetch(&g_finished[i], 1, __ATOMIC_RELAXED);
    __atomic_store_n((uint32_t*)hole, __builtin_bswap32(LIFTED_HOLE_HEADER), __ATOMIC_RELEASE);
    *driver_ok = !chance(g_scenario.halt_percent);
    return bytes;
}

static void run_job(spu_context* ctx, unsigned spu)
{
    memset(ctx->gpr, 0, sizeof ctx->gpr);
    uint8_t* param = ctx->ls + PARAM_LS;
    put_be32(param, RING_CONTROL_EA);
    put_be32(param + 4, COUNTER_EA);
    put_be32(param + 8, STOP_EA);
    put_be32(param + 12, g_scenario.time_limit);
    put_be32(ctx->ls + KERNEL_PTR_LS, KERNEL_LS);
    put_be32(ctx->ls + KERNEL_LS, spu);

    CHECK(edge_loop_job_start(ctx) == 0);
    ctx->gpr[96]._u32[0] = ~decrementer_read();
    uint32_t budget = 0;
    unsigned steps = 0;
    for (;;) {
        for (;;) {
            if (++steps > 100000) { FAIL("job does not end"); return; }
            if (budget <= 0xBFFF) {
                budget = lifted_room(spu);
                if (budget <= 0xBFFF) break;
            }
            edge_loop_set_register(ctx, 3, PARAM_LS);
            edge_loop_set_register(ctx, 4, RECORD_LS);
            ctx->gpr[84]._u32[0] = budget;
            if (!edge_loop_claim(ctx)) { FAIL("the native claim declined"); return; }
            budget = ctx->gpr[84]._u32[0];
            if (!ctx->gpr[3]._u32[0]) goto job_end;
            int driver_ok;
            const uint32_t used = lifted_segment(ctx, spu, &driver_ok);
            budget = budget >= used ? budget - used : 0;
            if (!driver_ok) break;
            const uint32_t limit = be32(ctx->ls + PARAM_LS + 12);
            if (limit && ~decrementer_read() - ctx->gpr[96]._u32[0] >= limit) break;
        }
        __atomic_add_fetch(&g_model_stops, 1, __ATOMIC_RELAXED);
        spu_native_atomic_add32(ctx, STOP_EA, 1);
    job_end:
        ctx->gpr[84]._u32[0] = budget;
        if (!edge_loop_job_end(ctx)) break;
        budget = ctx->gpr[84]._u32[0];
    }
    __atomic_add_fetch(&g_jobs_done, 1, __ATOMIC_RELAXED);
}

/* the submitter: as many jobs as threads at first, one more for every early stop */
static int launch_job(void)
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    int launched = -1;
    pthread_mutex_lock(&lock);
    pthread_mutex_lock(&g_atomic_lock);
    const unsigned due = g_scenario.threads + be32(vm_base + STOP_EA);
    pthread_mutex_unlock(&g_atomic_lock);
    if (g_launched < due && g_launched < 100000) {
        g_launched++;
        __atomic_add_fetch(&g_running, 1, __ATOMIC_SEQ_CST);
        launched = 1;
    } else if (__atomic_load_n(&g_running, __ATOMIC_SEQ_CST)) {
        launched = 0;
    }
    pthread_mutex_unlock(&lock);
    return launched;
}
static void job_finished(void)
{
    __atomic_sub_fetch(&g_running, 1, __ATOMIC_SEQ_CST);
}

static spu_context* context_new(void)
{
    spu_context* ctx = aligned_alloc(128, (sizeof *ctx + 127) & ~(size_t)127);
    if (!ctx) abort();
    memset(ctx, 0, sizeof *ctx);
    ctx->ls = ctx->ls_store;
    return ctx;
}

static void* worker_thread(void* argument)
{
    t_spu = (unsigned)(uintptr_t)argument;
    t_random = g_scenario.seed * 101 + t_spu + 1;
    t_decrementer = 0xF0000000u;
    spu_context* ctx = context_new();
    for (;;) {
        const int launched = launch_job();
        if (launched < 0) break;
        if (!launched) { sched_yield(); continue; }
        run_job(ctx, t_spu);
        job_finished();
        usleep(20);
    }
    free(ctx);
    return NULL;
}

/* ---------------------------------------------------------------- setting up a world */
static void build_mesh(int id, uint32_t ring_bytes, uint32_t piece0, uint32_t piece1, uint32_t hole_words, uint32_t hole_skip)
{
    spu_emesh_entry* m = &g_mesh[id];
    memset(m, 0, sizeof *m);
    m->slot = (uint32_t)id * 9 + 1;
    m->serial = 1000u + (uint32_t)id;
    m->state = SPU_EMESH_READY;
    for (unsigned i = 0; i < SPU_EGPU_HDR_WORDS; i++) m->item[i] = 0x5000u + (uint32_t)id * 64 + i;
    m->item[13] = EDGE_BONES_DESCRIPTOR_MAGIC;
    m->item[28] = SPU_EMESH_ITEM_BYTES;
    m->item[29] = 0;
    m->ring_bytes = ring_bytes;
    m->vertex_delta = 0x40;
    m->index_delta = ring_bytes - 0x80;
    m->pose_offset[0] = 0x100;
    m->pose_offset[1] = 0x1000;
    m->pose_bytes[0] = piece0;
    m->pose_bytes[1] = piece1;
    m->hole_words = hole_words;
    m->hole_skip = hole_skip;
    m->index_count = 300u + (uint32_t)id;
    static const uint32_t methods[4] = { 0x00041680u, 0x0004181Cu, 0x00041D6Cu, 0x00041D74u };
    for (unsigned i = 0; i < 4; i++) {
        m->hole[2 * i] = __builtin_bswap32(methods[i]);
        m->hole[2 * i + 1] = __builtin_bswap32(i == 2 ? BOGUS_LABEL : 0xAAAA0000u + i);
    }
    m->hole[hole_words - 1] = __builtin_bswap32(0x100u | hole_skip << 18);
    m->patches = 4;
    m->patch[0] = (spu_emesh_patch){ 1, SPU_EMESH_PATCH_OFFSET, m->vertex_delta };
    m->patch[1] = (spu_emesh_patch){ 3, SPU_EMESH_PATCH_OFFSET, m->index_delta };
    m->patch[2] = (spu_emesh_patch){ 5, SPU_EMESH_PATCH_LABEL, 0 };
    m->patch[3] = (spu_emesh_patch){ 7, SPU_EMESH_PATCH_CURSOR, ring_bytes };
}

static void build_meshes(void)
{
    build_mesh(MESH_SMALL, 0x2000, 48 * 4, 0, 10, 20);
    build_mesh(MESH_TWO_PIECES, 0x6000, 48 * 7, 48 * 5, 12, 12);
    build_mesh(MESH_LARGE, 0xBFF0, 48 * 40, 48 * 3, 10, 30);
    build_mesh(MESH_PLAIN, 0x9000, 48 * 2, 0, 10, 8);
    build_mesh(MESH_UNKNOWN, 0x3000, 48 * 4, 0, 10, 20);
    build_mesh(MESH_STALE, 0x3000, 48 * 4, 0, 10, 20);
    build_mesh(MESH_NO_SKIP, 0x7000, 48 * 4, 0, 10, 4);
    build_mesh(MESH_LONG_HOLE, 0x5000, 48 * 4, 0, 60, 20);
}

static void world_reset(const Scenario* scenario)
{
    g_scenario = *scenario;
    memset(vm_base, 0, VM_BYTES);
    memset(g_counters, 0, sizeof g_counters);
    memset(g_finished, 0, sizeof g_finished);
    memset(g_rings, 0, sizeof g_rings);
    memset(g_line_version, 0, sizeof g_line_version);
    g_model_stops = g_launched = g_running = g_jobs_done = g_compared = g_host_writes = g_gpu_used = 0;
    g_workers_done = 0;
    build_meshes();
    t_random = scenario->seed * 977 + 13;
    t_learn.open = 0;
    for (unsigned spu = 0; spu < MAX_SPUS; spu++) {
        uint8_t* line = vm_base + ring_line(spu);
        put_be32(line, ring_start(spu));
        put_be32(line + 4, IO_BASE);
        put_be32(line + 8, ring_start(spu) + RING_SPAN);
        put_be32(line + 12, ring_start(spu));
        put_be32(line + 20, LABEL_EA + 16 * spu);
        put_be32(vm_base + LABEL_EA + 16 * spu, ring_start(spu));
        g_rings[spu].cursor = ring_start(spu);
        g_rings[spu].newest_record = -1;
    }
    uint8_t* counter = vm_base + COUNTER_EA;
    counter[2] = (uint8_t)(scenario->records >> 8);
    counter[3] = (uint8_t)scenario->records;
    put_be32(counter + 12, LIST_EA);
    for (unsigned i = 0; i < scenario->records; i++) {
        RecordPlan* plan = &g_plan[i];
        memset(plan, 0, sizeof *plan);
        plan->mesh = scenario->uniform_mesh ? (int)scenario->uniform_mesh - 1 : (int)(random_next() % MESHES);
        plan->optional = chance(scenario->optional_percent);
        plan->bad_rest = chance(scenario->rest_percent);
        plan->bad_pose_first = chance(scenario->pose_percent);
        plan->bad_pose_second = g_mesh[plan->mesh].pose_bytes[1] && chance(scenario->pose_percent);
        plan->uncommitted_constants = chance(scenario->memory_percent);
        uint8_t* record = vm_base + record_ea(i);
        put_be32(record, hole_ea(i));
        put_be32(record + 4, 0x1000u + 64u * (uint32_t)plan->mesh);
        put_be32(record + 8, pose_ea_of(i));
        put_be32(record + 12, plan->optional ? 0x1234u : 0);
        put_be32(record + 16, 0x2000u);
        put_be32(record + 20, CONSTANTS_EA + CONSTANTS_BYTES * i);
        put_be32(record + 24, (uint32_t)plan->mesh);
        for (unsigned axis = 0; axis < 3; axis++)
            put_be32(vm_base + CONSTANTS_EA + CONSTANTS_BYTES * i + 116 + 4 * axis,
                     plan->bad_rest && axis == 2 ? 0x7F000000u : rest_word(i, axis));
        uint8_t* pose = vm_base + pose_ea_of(i);
        for (unsigned at = 0; at < POSE_STRIDE; at++) pose[at] = (uint8_t)(i + at * 7) & 0x3F;
        if (plan->bad_pose_first) put_be32(pose + g_mesh[plan->mesh].pose_offset[0] + 48 + 12, 0x7E800000u);
        if (plan->bad_pose_second) put_be32(pose + g_mesh[plan->mesh].pose_offset[1] + 2 * 16 + 12, 0xFF000000u);
        uint8_t* hole = vm_base + hole_ea(i);
        for (unsigned at = 0; at < HOLE_BYTES; at += 4) put_be32(hole + at, 0xDEADBEEFu);
        put_be32(hole, HOLE_JUMP_SELF | hole_ea(i));
    }
}

static unsigned long long counter(spu_emesh_counter c) { return g_counters[c]; }
static unsigned long long refused(spu_emesh_verdict v) { return g_counters[SPU_EMESH_C_REFUSED + v]; }

static void run_world(const Scenario* scenario)
{
    world_reset(scenario);
    pthread_t renderer, workers[MAX_SPUS];
    pthread_create(&renderer, NULL, renderer_thread, NULL);
    for (unsigned i = 0; i < scenario->threads; i++) pthread_create(&workers[i], NULL, worker_thread, (void*)(uintptr_t)i);
    for (unsigned i = 0; i < scenario->threads; i++) pthread_join(workers[i], NULL);
    __atomic_store_n(&g_workers_done, 1, __ATOMIC_RELEASE);
    pthread_join(renderer, NULL);

    for (unsigned i = 0; i < scenario->records; i++)
        if (g_finished[i] != 1) FAIL("seed %u: record %u (mesh %d) finished %u times", scenario->seed, i, g_plan[i].mesh, g_finished[i]);
    const unsigned next = (unsigned)vm_base[COUNTER_EA + 4] << 8 | vm_base[COUNTER_EA + 5];
    if (next != scenario->records) FAIL("seed %u: %u of %u records claimed when no job is left", scenario->seed, next, scenario->records);
    const unsigned long long stops = g_model_stops + counter(SPU_EMESH_C_STOP_TIME) + counter(SPU_EMESH_C_STOP_RING);
    if (be32(vm_base + STOP_EA) != stops) FAIL("seed %u: stop counter %u, early stops %llu", scenario->seed, be32(vm_base + STOP_EA), stops);
    for (unsigned spu = 0; spu < scenario->threads; spu++) CHECK(be32(vm_base + ring_line(spu) + 12) == g_rings[spu].cursor);
    for (int m = 0; m < MESHES; m++)
        if (g_mesh[m].readers) FAIL("seed %u: %u references left on mesh %d", scenario->seed, g_mesh[m].readers, m);
    CHECK(g_writer_pins == 0);
    CHECK(counter(SPU_EMESH_C_NATIVE) + counter(SPU_EMESH_C_LIFTED) == scenario->records);
    if (!scenario->halt_percent && counter(SPU_EMESH_C_RESUMED))
        FAIL("seed %u: a job ended with a claimed record waiting (%llu times)", scenario->seed, counter(SPU_EMESH_C_RESUMED));
    g_writer_pins = 0;
}

static const Scenario k_quiet = { .threads = 1, .records = 24, .batch = 4, .mode = SPU_EMESH_ON, .clock_step = 40, .uniform_mesh = 1 + MESH_SMALL, .seed = 1 };

static void test_random_lists_finish_every_record_once(void)
{
    static const unsigned threads[2] = { 1, 3 };
    for (unsigned round = 0; round < 40; round++) {
        t_random = round * 2654435761u + 7;
        Scenario s = { .threads = threads[round & 1], .records = 40 + random_next() % 200, .batch = 1 + random_next() % 4,
                       .mode = SPU_EMESH_ON, .time_limit = chance(50) ? 1 + random_next() % 400 : 0, .clock_step = 60,
                       .optional_percent = 4, .rest_percent = 4, .pose_percent = 6, .memory_percent = 4, .no_gpu_percent = 3,
                       .busy_percent = 3, .halt_percent = round % 5 == 4 ? 30 : 0, .check_period = round % 7 == 3 ? 3 : 0,
                       .uniform_mesh = round % 6 == 2 ? 1 + MESH_LARGE : 0, .seed = round + 1 };
        if (round % 8 == 5) s.mode = SPU_EMESH_CHECK;
        run_world(&s);
        if (s.mode == SPU_EMESH_CHECK) CHECK(counter(SPU_EMESH_C_NATIVE) == 0);
        if (g_failures) return;
    }
}

static void test_every_reason_is_counted_and_sent_to_the_lifted_path(void)
{
    static const struct { spu_emesh_verdict verdict; Scenario change; } cases[] = {
        { SPU_EMESH_UNKNOWN, { .uniform_mesh = 1 + MESH_UNKNOWN } },
        { SPU_EMESH_HEADER, { .uniform_mesh = 1 + MESH_STALE } },
        { SPU_EMESH_OPTIONAL, { .optional_percent = 100 } },
        { SPU_EMESH_REST_EXPONENT, { .rest_percent = 100 } },
        { SPU_EMESH_POSE_EXPONENT, { .pose_percent = 100 } },
        { SPU_EMESH_MEMORY, { .memory_percent = 100 } },
        { SPU_EMESH_NO_GPU_ROOM, { .no_gpu_percent = 100 } },
        { SPU_EMESH_BUSY, { .busy_percent = 100 } },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Scenario s = k_quiet;
        if (cases[i].change.uniform_mesh) s.uniform_mesh = cases[i].change.uniform_mesh;
        s.optional_percent = cases[i].change.optional_percent;
        s.rest_percent = cases[i].change.rest_percent;
        s.pose_percent = cases[i].change.pose_percent;
        s.memory_percent = cases[i].change.memory_percent;
        s.no_gpu_percent = cases[i].change.no_gpu_percent;
        s.busy_percent = cases[i].change.busy_percent;
        run_world(&s);
        if (refused(cases[i].verdict) != s.records)
            FAIL("case %u: verdict %d counted %llu of %u", i, cases[i].verdict, refused(cases[i].verdict), s.records);
    }
}

static void test_a_wrap_is_refused_when_the_hole_has_no_room_for_it(void)
{
    for (unsigned mesh = MESH_NO_SKIP; mesh <= MESH_LONG_HOLE; mesh++) {
        Scenario s = k_quiet;
        s.records = 200;
        s.uniform_mesh = 1 + mesh;
        run_world(&s);
        CHECK(refused(SPU_EMESH_WRAP) > 0 && counter(SPU_EMESH_C_NATIVE) > 0 && counter(SPU_EMESH_C_WRAPS) == 0);
    }
    Scenario s = k_quiet;
    s.records = 200;
    s.uniform_mesh = 1 + MESH_PLAIN;
    run_world(&s);
    CHECK(counter(SPU_EMESH_C_WRAPS) > 0 && counter(SPU_EMESH_C_NATIVE) == s.records);
}

static void test_the_second_pose_piece_is_tested_too(void)
{
    Scenario s = k_quiet;
    s.uniform_mesh = 1 + MESH_TWO_PIECES;
    s.records = 8;
    world_reset(&s);
    for (unsigned i = 0; i < s.records; i++) {
        g_plan[i].bad_pose_second = 1;
        put_be32(vm_base + pose_ea_of(i) + g_mesh[MESH_TWO_PIECES].pose_offset[1] + 12, 0x7F000000u);
    }
    spu_context* ctx = context_new();
    t_spu = 0;
    run_job(ctx, 0);
    CHECK(counter(SPU_EMESH_C_NATIVE) == 0 && refused(SPU_EMESH_POSE_EXPONENT) == s.records);
    free(ctx);
}

static void test_a_time_limit_stops_the_job_with_one_more_to_launch(void)
{
    Scenario s = k_quiet;
    s.records = 24;
    s.time_limit = 1;
    s.clock_step = 1000;
    run_world(&s);
    CHECK(counter(SPU_EMESH_C_STOP_TIME) >= 2 && counter(SPU_EMESH_C_NATIVE) == s.records);
    CHECK(g_jobs_done >= 6 && counter(SPU_EMESH_C_STOP_LIST) >= 1);
}

static void test_records_waiting_behind_a_handover_survive_the_time_limit(void)
{
    Scenario s = k_quiet;
    s.records = 32;
    s.time_limit = 1;
    s.clock_step = 1000;
    s.optional_percent = 60;
    run_world(&s);
    CHECK(counter(SPU_EMESH_C_LIFTED) > 0 && counter(SPU_EMESH_C_RESUMED) == 0);
}

static void test_a_batch_left_over_is_emitted_in_order_and_then_the_time_is_tested(void)
{
    Scenario s = k_quiet;
    s.records = 12;
    s.time_limit = 1;
    s.clock_step = 1000;
    world_reset(&s);
    g_plan[0].optional = 1;
    put_be32(vm_base + record_ea(0) + 12, 0x1234u);
    spu_context* ctx = context_new();
    t_spu = 0;
    uint8_t* param = ctx->ls + PARAM_LS;
    put_be32(param, RING_CONTROL_EA);
    put_be32(param + 4, COUNTER_EA);
    put_be32(param + 8, STOP_EA);
    put_be32(param + 12, s.time_limit);
    put_be32(ctx->ls + KERNEL_PTR_LS, KERNEL_LS);
    edge_loop_job_start(ctx);
    ctx->gpr[96]._u32[0] = ~decrementer_read();
    edge_loop_set_register(ctx, 3, PARAM_LS);
    edge_loop_set_register(ctx, 4, RECORD_LS);
    CHECK(edge_loop_claim(ctx) == 1 && ctx->gpr[3]._u32[0] == 1);
    CHECK(counter(SPU_EMESH_C_NATIVE) == 0 && be32(param + 12) == 0);
    int driver_ok;
    lifted_segment(ctx, 0, &driver_ok);
    edge_loop_set_register(ctx, 3, PARAM_LS);
    CHECK(edge_loop_claim(ctx) == 1 && ctx->gpr[3]._u32[0] == 0);
    CHECK(counter(SPU_EMESH_C_NATIVE) == 3 && counter(SPU_EMESH_C_STOP_TIME) == 1 && vm_base[COUNTER_EA + 5] == 4);
    CHECK(be32(param + 12) == s.time_limit && be32(vm_base + STOP_EA) == 1);
    CHECK(edge_loop_job_end(ctx) == 0);
    free(ctx);
}

static void test_a_segment_driver_that_gives_up_leaves_no_record_behind(void)
{
    Scenario s = k_quiet;
    s.records = 32;
    s.optional_percent = 100;
    s.halt_percent = 100;
    run_world(&s);
    CHECK(counter(SPU_EMESH_C_RESUMED) > 0);
}

static void test_a_full_ring_stops_the_job_without_claiming(void)
{
    Scenario s = k_quiet;
    world_reset(&s);
    put_be32(vm_base + LABEL_EA, ring_start(0) + 0x8000);
    put_be32(vm_base + ring_line(0) + 12, ring_start(0) + 0x4000);
    g_rings[0].cursor = ring_start(0) + 0x4000;
    spu_context* ctx = context_new();
    t_spu = 0;
    uint8_t* param = ctx->ls + PARAM_LS;
    put_be32(param, RING_CONTROL_EA);
    put_be32(param + 4, COUNTER_EA);
    put_be32(param + 8, STOP_EA);
    put_be32(ctx->ls + KERNEL_PTR_LS, KERNEL_LS);
    edge_loop_job_start(ctx);
    edge_loop_set_register(ctx, 3, PARAM_LS);
    edge_loop_set_register(ctx, 4, RECORD_LS);
    CHECK(edge_loop_claim(ctx) == 1 && ctx->gpr[3]._u32[0] == 0);
    CHECK(be32(vm_base + STOP_EA) == 1 && counter(SPU_EMESH_C_STOP_RING) == 1);
    CHECK(vm_base[COUNTER_EA + 5] == 0);
    free(ctx);
}

static void test_check_mode_and_sampled_segments_are_compared_and_change_nothing(void)
{
    Scenario s = k_quiet;
    s.mode = SPU_EMESH_CHECK;
    run_world(&s);
    CHECK(g_compared == s.records && counter(SPU_EMESH_C_NATIVE) == 0 && g_host_writes == 0);
    s.mode = SPU_EMESH_ON;
    s.check_period = 3;
    t_edge_loop_candidates = 0;
    run_world(&s);
    CHECK(g_compared == refused(SPU_EMESH_SAMPLED) && g_compared >= s.records / 4 && g_compared <= s.records / 2);
}

static void test_a_halted_job_is_cleaned_up_by_the_next(void)
{
    Scenario s = k_quiet;
    s.mode = SPU_EMESH_CHECK;
    world_reset(&s);
    spu_context* ctx = context_new();
    t_spu = 0;
    uint8_t* param = ctx->ls + PARAM_LS;
    put_be32(param, RING_CONTROL_EA);
    put_be32(param + 4, COUNTER_EA);
    put_be32(param + 8, STOP_EA);
    put_be32(ctx->ls + KERNEL_PTR_LS, KERNEL_LS);
    edge_loop_job_start(ctx);
    edge_loop_set_register(ctx, 3, PARAM_LS);
    edge_loop_set_register(ctx, 4, RECORD_LS);
    CHECK(edge_loop_claim(ctx) == 1 && g_mesh[MESH_SMALL].readers == 0);
    const unsigned drops = g_learn_drops;
    edge_loop_job_start(ctx);
    CHECK(g_mesh[MESH_SMALL].readers == 0 && g_learn_drops == drops + 1 && !t_learn.open);
    g_trim_off = 0;
    edge_loop_job_start(ctx);
    CHECK(edge_loop_claim(ctx) == 0 && edge_loop_job_end(ctx) == 0);
    g_trim_off = 1;
    free(ctx);
}

static void test_hooks_register_only_with_the_mode_on_and_claim_only_with_the_other_two(void)
{
    g_native_registered = 0;
    g_mode_reported = SPU_EMESH_OFF;
    edge_loop_register(223);
    CHECK(g_native_registered == 0);
    g_mode_reported = SPU_EMESH_ON;
    edge_loop_register(223);
    CHECK(g_native_registered == 3 && g_registered[0] == 0x5FD0 && g_registered[1] == 0x61D8 && g_registered[2] == 0x5428);
    for (int refused_entry = 0x5FD0; refused_entry <= 0x61D8; refused_entry += 0x61D8 - 0x5FD0) {
        g_native_registered = 0;
        g_refuse_registration = refused_entry;
        edge_loop_register(223);
        CHECK(g_native_registered == 1 && g_registered[0] != 0x5428);
    }
    g_refuse_registration = 0;
}

int main(void)
{
    alarm(45);
    setvbuf(stdout, NULL, _IOLBF, 0);
    vm_base = aligned_alloc(4096, VM_BYTES);
    g_gpu = aligned_alloc(4096, GPU_BYTES);
    if (!vm_base || !g_gpu) return 2;
    g_spu_put_hook = note_write;
    test_hooks_register_only_with_the_mode_on_and_claim_only_with_the_other_two();
    test_the_second_pose_piece_is_tested_too();
    test_every_reason_is_counted_and_sent_to_the_lifted_path();
    test_a_wrap_is_refused_when_the_hole_has_no_room_for_it();
    test_a_time_limit_stops_the_job_with_one_more_to_launch();
    test_records_waiting_behind_a_handover_survive_the_time_limit();
    test_a_batch_left_over_is_emitted_in_order_and_then_the_time_is_tested();
    test_a_segment_driver_that_gives_up_leaves_no_record_behind();
    test_a_full_ring_stops_the_job_without_claiming();
    test_check_mode_and_sampled_segments_are_compared_and_change_nothing();
    test_a_halted_job_is_cleaned_up_by_the_next();
    if (!g_failures) test_random_lists_finish_every_record_once();
    free(vm_base);
    free(g_gpu);
    if (g_failures) { printf("%u check(s) FAILED\n", g_failures); return 1; }
    printf("test_edge_native_loop: ALL PASS\n");
    return 0;
}
