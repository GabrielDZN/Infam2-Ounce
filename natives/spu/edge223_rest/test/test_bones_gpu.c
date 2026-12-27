/* test_bones_gpu.c -- the Edge bone palette pool's SPU side (natives/spu/edge223_bones_gpu.h) against the native bone transform 0x5490.
 *
 *   test_bones_gpu [subtract-cases] [state-cases] [seed]        (defaults 40,000,000 / 200,000 / 1; exit 0 = no difference)
 *
 *   subtract   edge_bones_subtract (the C model of the shader's w word formula) against the SPU's exact fs (spu_fs_ref) and against the
 *              formula as the GPU runs it (round toward zero, denormals flushed, zero exponent result +0, here under MXCSR RZ + FTZ + DAZ)
 *              for every pair of words whose exponent is at most EDGE_BONES_MAX_EXPONENT: random words, zeros of both signs, denormals,
 *              neighbouring exponents (cancellation), equal operands.
 *   states     random local stores with the pointer chain 0x5490 follows: the capture (geometry, rest translation, matrix count, raw bytes,
 *              the runs found in a GET log), the model palette (translation subtraction, 3x3 repack) against the palette 0x5490 and the
 *              fixed repack leave, descriptor and ring expansion, the reach rule, every refusal of the capture and of the item preparation. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>

#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_edge_bones.h"

#define NOINL __attribute__((noinline))
#include "edge223_bones.h"

int g_spu_edge_get_image;
static unsigned long s_stub_links, s_stub_pieces;
static uint64_t s_stub_stats[EDGE_BONES_STAT_COUNT];
static int s_stub_refuse;
static uint32_t s_stub_generation = 7, s_stub_next_word = 4096;
static spu_edge_bones_piece s_stub_last_pieces[EDGE_BONES_MAX_PIECES];
static uint8_t s_stub_last_data[EDGE_BONES_MAX_PIECES][EDGE_BONES_MAX_MATRICES * EDGE_BONES_MATRIX_BYTES];
static unsigned s_stub_last_count;
static uint32_t s_stub_last_offsets[EDGE_BONES_MAX_PIECES];

void spu_edge_bones_stats_add(const uint64_t delta[EDGE_BONES_STAT_COUNT]) { for (unsigned i = 0; i < EDGE_BONES_STAT_COUNT; i++) s_stub_stats[i] += delta[i]; }
void spu_edge_bones_set_mode(int mode) { (void)mode; }
void spu_edge_bones_abandon(uint32_t generation) { (void)generation; }
int spu_edge_bones_link_pieces(const spu_edge_bones_piece* pieces, unsigned count, spu_edge_bones_link* link, spu_edge_bones_outcome* outcome)
{
    memset(link, 0, sizeof *link);
    memset(outcome, 0, sizeof *outcome);
    s_stub_links++;
    if (s_stub_refuse) { outcome->reason = EDGE_BONES_RING_FULL; return 0; }
    s_stub_last_count = count;
    for (unsigned i = 0; i < count; i++) {
        s_stub_pieces++;
        memcpy(s_stub_last_data[i], pieces[i].data, pieces[i].bytes);
        s_stub_last_pieces[i] = (spu_edge_bones_piece){ pieces[i].ea, pieces[i].bytes, s_stub_last_data[i] };
        link->matrices[i] = pieces[i].bytes / EDGE_BONES_MATRIX_BYTES;
        link->word_offset[i] = s_stub_last_offsets[i] = s_stub_next_word;
        link->shadow[i] = s_stub_last_data[i];
        s_stub_next_word += (pieces[i].bytes + 15u) / 4u;
        outcome->inserts++;
        outcome->bytes_inserted += pieces[i].bytes;
    }
    link->generation = s_stub_generation;
    return 1;
}

#include "edge223_bones_gpu.h"

static uint64_t s_rng = 0x2545F4914F6CDD1Dull;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (uint32_t)(s_rng >> 16); }
static long s_failures;
#define EXPECT(condition, ...) do { if (!(condition)) { if (s_failures++ < 20) { fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } } while (0)

static uint32_t draw_word_in_range(void)
{
    const uint32_t sign = (rnd() & 1u) << 31;
    switch (rnd() % 9) {
    case 0: return sign;
    case 1: return sign | (rnd() & 0x7FFFFFu);
    case 2: return sign | ((1u + rnd() % 8u) << 23) | (rnd() & 0x7FFFFFu);
    case 3: return sign | ((EDGE_BONES_MAX_EXPONENT - rnd() % 4u) << 23) | (rnd() & 0x7FFFFFu);
    case 4: return sign | ((1u + rnd() % EDGE_BONES_MAX_EXPONENT) << 23) | (rnd() & 0x7FFFFFu);
    case 5: return sign | ((100u + rnd() % 56u) << 23) | (rnd() & 0x7FFFFFu);
    case 6: return sign | (127u << 23) | ((rnd() & 3u) ? (rnd() & 0x7FFFFFu) : 0u);
    case 7: return sign | ((120u + rnd() % 16u) << 23) | ((rnd() & 1u) ? 0x7FFFFFu : 0u);
    default: return sign | ((1u + rnd() % EDGE_BONES_MAX_EXPONENT) << 23);
    }
}
static uint32_t draw_near(uint32_t reference)
{
    const int exponent = (int)((reference >> 23) & 0xFFu) + (int)(rnd() % 5u) - 2;
    const uint32_t clamped = exponent < 0 ? 0u : exponent > EDGE_BONES_MAX_EXPONENT ? EDGE_BONES_MAX_EXPONENT : (uint32_t)exponent;
    switch (rnd() % 4) {
    case 0: return (reference & 0x80000000u) | (clamped << 23) | (reference & 0x7FFFFFu);
    case 1: return ((reference ^ 0x80000000u) & 0x80000000u) | (clamped << 23) | ((reference + (rnd() % 7u) - 3u) & 0x7FFFFFu);
    case 2: return reference ^ 0x80000000u;
    default: return (rnd() & 0x80000000u) | (clamped << 23) | (rnd() & 0x7FFFFFu);
    }
}

static uint32_t gpu_formula(uint32_t minuend, uint32_t subtrahend)
{
    const uint32_t a = (minuend & 0x7F800000u) ? minuend : 0u, b = (subtrahend & 0x7F800000u) ? subtrahend : 0u;
    float fa, fb;
    memcpy(&fa, &a, 4); memcpy(&fb, &b, 4);
    volatile float difference = fa - fb;
    uint32_t result;
    float copy = difference;
    memcpy(&result, &copy, 4);
    return (result & 0x7F800000u) ? result : 0u;
}

static void test_subtract(long cases)
{
    const unsigned csr = _mm_getcsr();
    long checked = 0;
    for (long i = 0; i < cases; i++) {
        uint32_t a = draw_word_in_range(), b;
        switch (rnd() % 4) {
        case 0: b = draw_word_in_range(); break;
        case 1: b = draw_near(a); break;
        case 2: b = a; break;
        default: b = draw_near(a ^ 0x80000000u); break;
        }
        if (rnd() & 1u) { const uint32_t t = a; a = b; b = t; }
        u128 va, vb;
        memset(&va, 0, sizeof va); memset(&vb, 0, sizeof vb);
        va._u32[0] = a; vb._u32[0] = b;
        const uint32_t reference = spu_fs_ref(va, vb)._u32[0];
        const uint32_t model = edge_bones_subtract(a, b);
        _mm_setcsr(csr | 0x8000u | 0x0040u | 0x6000u);
        const uint32_t gpu = gpu_formula(a, b);
        _mm_setcsr(csr);
        EXPECT(model == reference, "subtract %08X - %08X: model %08X, spu fs %08X", a, b, model, reference);
        EXPECT(model == gpu || ((model & 0x7F800000u) == 0 && (gpu & 0x7F800000u) == 0), "subtract %08X - %08X: model %08X, rtz/ftz formula %08X", a, b, model, gpu);
        checked++;
    }
    printf("subtract: %ld pairs checked against spu_fs_ref and the RZ/FTZ formula\n", checked);
}

enum { PALETTE_BASE = 0x4000, POSE_BASE = 0x6000, TABLE_BASE = 0x7000, RECORD_BASE = 0x7100, DESCRIPTOR_BASE = 0x2000, CONSTANTS_BASE = 0x3000 };
static const unsigned k_repack_from_post[12] = { 0, 5, 10, 3, 1, 6, 8, 7, 2, 4, 9, 11 };

static void put_be32(spu_context* c, uint32_t a, uint32_t v) { edge_bones_store_be32(c->ls_store + (a & SPU_LS_MASK), v); }

static spu_edge_get_log s_log;
static spu_edge_get_log* log_of_thread(void) { return &s_log; }
static void log_get(uint32_t local, uint32_t ea, uint32_t bytes)
{
    s_log.record[s_log.count % SPU_EDGE_GET_LOG_ENTRIES] = (spu_edge_get_record){ local, ea, bytes };
    s_log.count++;
}

typedef struct { uint32_t matrices, rest[3], pose, first_run_matrices, ea[2], table_size_split; } StateShape;

static void build_state(spu_context* c, const StateShape* shape)
{
    memset(c, 0, sizeof *c);
    c->ls = c->ls_store;
    for (uint32_t a = 0; a < SPU_LS_SIZE; a += 4) put_be32(c, a, rnd());
    const uint32_t bytes = shape->matrices * EDGE_BONES_MATRIX_BYTES;
    const uint32_t first = shape->table_size_split;
    c->gpr[4]._u32[0] = RECORD_BASE;
    put_be32(c, RECORD_BASE + 0x34, ((rnd() & 0xFFFFu) << 16) | first);
    put_be32(c, RECORD_BASE + 0x38, ((bytes - first) << 16) | (rnd() & 0xFFFFu));
    c->gpr[5]._u32[0] = DESCRIPTOR_BASE;
    put_be32(c, DESCRIPTOR_BASE + 28, CONSTANTS_BASE);
    put_be32(c, DESCRIPTOR_BASE + 12, PALETTE_BASE);
    put_be32(c, DESCRIPTOR_BASE + 0x20, shape->pose ? POSE_BASE : 0);
    for (unsigned i = 0; i < 3; i++) put_be32(c, CONSTANTS_BASE + EDGE_BONES_REST_FIRST_OFFSET + 4 * i, shape->rest[i]);
    for (uint32_t i = 0; i < shape->matrices * 12; i++) put_be32(c, PALETTE_BASE + 4 * i, (i % 4 == 3) ? draw_word_in_range() : (rnd() ^ (rnd() << 16)));
    for (unsigned i = 0; i < 12; i++) put_be32(c, POSE_BASE + 4 * i, rnd());
    memset(&s_log, 0, sizeof s_log);
}

/* the runtime runs the SPU float code with the host FPU in round toward zero, flush to zero, denormals as zero */
static void run_bones_5490_as_the_runtime_does(spu_context* ctx)
{
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(csr | 0x8000u | 0x0040u | 0x6000u);
    EdgeBonesRegs regs;
    edge_bones_5490(ctx, ctx->gpr[4], ctx->gpr[5], &regs);
    _mm_setcsr(csr);
}

static void expect_final_matches_repack(const uint8_t* raw, const uint8_t* post_transform, const uint32_t rest[3], const uint8_t* model)
{
    for (unsigned w = 0; w < 12; w++) {
        const uint32_t expected = edge_bones_be32(post_transform + 4 * k_repack_from_post[w]);
        EXPECT(edge_bones_be32(model + 4 * w) == expected, "model word %u %08X, 0x5490 then repack %08X (raw %08X rest %08X)", w, edge_bones_be32(model + 4 * w), expected,
               edge_bones_be32(raw + 4 * k_repack_from_post[w]), rest[w / 4]);
    }
}

static void test_state_capture_and_model(long cases)
{
    spu_context* c = (spu_context*)aligned_alloc(64, (sizeof(spu_context) + 63) & ~63ull);
    spu_context* after = (spu_context*)aligned_alloc(64, (sizeof(spu_context) + 63) & ~63ull);
    edge_bones_get_log_fn = log_of_thread;
    long captured = 0, refused = 0, matrices_checked = 0;
    for (long i = 0; i < cases; i++) {
        StateShape shape;
        memset(&shape, 0, sizeof shape);
        shape.matrices = 1u + rnd() % 120u;
        for (unsigned k = 0; k < 3; k++) shape.rest[k] = (rnd() % 5u == 0) ? 0u : draw_word_in_range();
        shape.table_size_split = shape.matrices * EDGE_BONES_MATRIX_BYTES == 0 ? 0 : EDGE_BONES_MATRIX_BYTES * (rnd() % (shape.matrices + 1u));
        build_state(c, &shape);
        const int split_gets = rnd() & 1u;
        const uint32_t ea_base = 0x40000000u + 16u * (rnd() % 100000u);
        if (split_gets && shape.matrices > 1u) {
            const uint32_t cut = 1u + rnd() % (shape.matrices - 1u);
            log_get(PALETTE_BASE, ea_base, cut * EDGE_BONES_MATRIX_BYTES);
            log_get(PALETTE_BASE + cut * EDGE_BONES_MATRIX_BYTES, ea_base + 0x10000u, (shape.matrices - cut) * EDGE_BONES_MATRIX_BYTES);
        } else {
            log_get(PALETTE_BASE, ea_base, shape.matrices * EDGE_BONES_MATRIX_BYTES);
        }
        uint8_t raw[EDGE_BONES_MAX_MATRICES * EDGE_BONES_MATRIX_BYTES];
        memcpy(raw, c->ls_store + PALETTE_BASE, (size_t)shape.matrices * EDGE_BONES_MATRIX_BYTES);
        g_edge_bones_mode = EDGE_BONES_ON;
        edge_bones_capture(c, c->gpr[4], c->gpr[5]);
        const EdgeBonesCapture* cap = &t_edge_bones;
        EXPECT(cap->valid, "capture refused a plain state (%u matrices)", shape.matrices);
        if (!cap->valid) { refused++; continue; }
        captured++;
        EXPECT(cap->matrices == shape.matrices, "capture matrices %u, state %u", cap->matrices, shape.matrices);
        EXPECT(cap->palette == PALETTE_BASE, "capture palette %05X", cap->palette);
        EXPECT(!memcmp(cap->rest, shape.rest, sizeof shape.rest), "capture rest differs");
        EXPECT(!memcmp(cap->raw, raw, (size_t)shape.matrices * EDGE_BONES_MATRIX_BYTES), "capture raw bytes differ from the LS before the transform");
        unsigned covered = 0;
        for (unsigned p = 0; p < cap->piece_count; p++) {
            EXPECT(cap->piece[p].first == covered, "piece %u starts at %u, expected %u", p, cap->piece[p].first, covered);
            covered += cap->piece[p].matrices;
        }
        EXPECT(covered == shape.matrices, "pieces cover %u of %u matrices", covered, shape.matrices);

        memcpy(after, c, sizeof *c);
        after->ls = after->ls_store;
        run_bones_5490_as_the_runtime_does(after);
        for (uint32_t m = 0; m < shape.matrices; m++) {
            const uint8_t* post = after->ls_store + PALETTE_BASE + (size_t)EDGE_BONES_MATRIX_BYTES * m;
            uint8_t model[EDGE_BONES_MATRIX_BYTES];
            edge_bones_model_matrix(model, raw + (size_t)EDGE_BONES_MATRIX_BYTES * m, shape.rest);
            expect_final_matches_repack(raw + (size_t)EDGE_BONES_MATRIX_BYTES * m, post, shape.rest, model);
            matrices_checked++;
        }
    }
    free(c); free(after);
    printf("states: %ld captured (%ld refused), %ld matrices of the model checked against edge_bones_5490 + the repack\n", captured, refused, matrices_checked);
}

static void test_capture_refusals(void)
{
    spu_context* c = (spu_context*)aligned_alloc(64, (sizeof(spu_context) + 63) & ~63ull);
    StateShape shape;
    memset(&shape, 0, sizeof shape);
    shape.matrices = 5;
    shape.table_size_split = 96;
    edge_bones_get_log_fn = log_of_thread;
    g_edge_bones_mode = EDGE_BONES_ON;

    build_state(c, &shape); log_get(PALETTE_BASE, 0x40000000u, 5 * 48);
    edge_bones_capture(c, c->gpr[4], c->gpr[5]);
    EXPECT(t_edge_bones.valid, "baseline state refused");

    shape.pose = 1; build_state(c, &shape); log_get(PALETTE_BASE, 0x40000000u, 5 * 48);
    edge_bones_capture(c, c->gpr[4], c->gpr[5]);
    EXPECT(!t_edge_bones.valid, "a segment with a pose matrix was captured");
    shape.pose = 0;

    build_state(c, &shape);
    edge_bones_capture(c, c->gpr[4], c->gpr[5]);
    EXPECT(!t_edge_bones.valid, "a palette no GET covers was captured");

    build_state(c, &shape); log_get(PALETTE_BASE, 0x40000000u, 3 * 48);
    edge_bones_capture(c, c->gpr[4], c->gpr[5]);
    EXPECT(!t_edge_bones.valid, "a palette with a gap of two matrices was captured");

    build_state(c, &shape); log_get(PALETTE_BASE, 0x40000008u, 5 * 48);
    edge_bones_capture(c, c->gpr[4], c->gpr[5]);
    EXPECT(!t_edge_bones.valid, "a run at an address that is not 16-byte aligned was captured");

    build_state(c, &shape); log_get(PALETTE_BASE, 0x40000000u, 2 * 48); log_get(PALETTE_BASE + 96, 0x50000000u, 3 * 48);
    edge_bones_capture(c, c->gpr[4], c->gpr[5]);
    EXPECT(t_edge_bones.valid && t_edge_bones.piece_count == 2, "two runs were not found");

    build_state(c, &shape); log_get(PALETTE_BASE, 0x40000000u, 2 * 48); log_get(PALETTE_BASE + 96, 0x50000000u, 48); log_get(PALETTE_BASE + 144, 0x60000000u, 48);
    log_get(PALETTE_BASE + 192, 0x70000000u, 48);
    edge_bones_capture(c, c->gpr[4], c->gpr[5]);
    EXPECT(!t_edge_bones.valid, "a palette in four runs was captured (the descriptor holds two)");

    build_state(c, &shape); log_get(PALETTE_BASE, 0x40000000u, 5 * 48); log_get(PALETTE_BASE + 48, 0x50000000u, 48);
    edge_bones_capture(c, c->gpr[4], c->gpr[5]);
    EXPECT(!t_edge_bones.valid || t_edge_bones.piece_count == 3, "a newer GET inside an older one must win");
    if (t_edge_bones.valid) EXPECT(t_edge_bones.piece[1].ea == 0x50000000u, "the newest GET did not win");

    shape.rest[1] = (uint32_t)(EDGE_BONES_MAX_EXPONENT + 1u) << 23;
    build_state(c, &shape); log_get(PALETTE_BASE, 0x40000000u, 5 * 48);
    edge_bones_capture(c, c->gpr[4], c->gpr[5]);
    EXPECT(!t_edge_bones.valid, "a rest translation beyond the exponent limit was captured");
    shape.rest[1] = 0;

    build_state(c, &shape);
    put_be32(c, DESCRIPTOR_BASE + 12, PALETTE_BASE + 8);
    log_get(PALETTE_BASE, 0x40000000u, 5 * 48);
    edge_bones_capture(c, c->gpr[4], c->gpr[5]);
    EXPECT(!t_edge_bones.valid, "an unaligned palette was captured");

    shape.matrices = 0; shape.table_size_split = 0;
    build_state(c, &shape);
    edge_bones_capture(c, c->gpr[4], c->gpr[5]);
    EXPECT(!t_edge_bones.valid, "an empty palette was captured");
    free(c);
    printf("capture refusals: pose, gap, alignment, four runs, newest GET, exponent, unaligned palette, empty palette\n");
}

static void test_prepare_item(long cases)
{
    spu_context* c = (spu_context*)aligned_alloc(64, (sizeof(spu_context) + 63) & ~63ull);
    spu_context* after = (spu_context*)aligned_alloc(64, (sizeof(spu_context) + 63) & ~63ull);
    edge_bones_get_log_fn = log_of_thread;
    long linked = 0, reach_refused = 0, tamper_refused = 0, expanded = 0;
    static uint8_t final_palette[EDGE_BONES_MAX_MATRICES * EDGE_BONES_MATRIX_BYTES];
    static uint8_t bone_bytes[8 * 64];
    static uint8_t ring[1 << 20];
    for (long i = 0; i < cases; i++) {
        StateShape shape;
        memset(&shape, 0, sizeof shape);
        shape.matrices = 1u + rnd() % 100u;
        for (unsigned k = 0; k < 3; k++) shape.rest[k] = (rnd() % 4u == 0) ? 0u : draw_word_in_range();
        shape.table_size_split = EDGE_BONES_MATRIX_BYTES * (rnd() % (shape.matrices + 1u));
        build_state(c, &shape);
        const uint32_t ea_base = 0x40000000u + 16u * (rnd() % 100000u);
        const unsigned runs = shape.matrices > 1u && (rnd() & 1u) ? 2u : 1u;
        const uint32_t cut = runs == 2 ? 1u + rnd() % (shape.matrices - 1u) : shape.matrices;
        log_get(PALETTE_BASE, ea_base, cut * EDGE_BONES_MATRIX_BYTES);
        if (runs == 2) log_get(PALETTE_BASE + cut * EDGE_BONES_MATRIX_BYTES, ea_base + 0x20000u, (shape.matrices - cut) * EDGE_BONES_MATRIX_BYTES);
        g_edge_bones_mode = EDGE_BONES_ON;
        edge_bones_capture(c, c->gpr[4], c->gpr[5]);
        memcpy(after, c, sizeof *c);
        after->ls = after->ls_store;
        run_bones_5490_as_the_runtime_does(after);
        const uint32_t extra = rnd() % 3u == 0 ? 1u + rnd() % 40u : 0u;
        const uint32_t used = (rnd() % 3u == 0 && shape.matrices > 2u) ? 1u + rnd() % shape.matrices : shape.matrices + extra;
        for (uint32_t m = 0; m < used; m++) {
            uint8_t* destination = final_palette + (size_t)EDGE_BONES_MATRIX_BYTES * m;
            if (m < shape.matrices) {
                const uint8_t* post = after->ls_store + PALETTE_BASE + (size_t)EDGE_BONES_MATRIX_BYTES * m;
                for (unsigned w = 0; w < 12; w++) memcpy(destination + 4 * w, post + 4 * k_repack_from_post[w], 4);
            } else {
                for (unsigned w = 0; w < 12; w++) edge_bones_store_be32(destination + 4 * w, rnd());
            }
        }
        const int multi = rnd() & 1u;
        const uint32_t vertices = 1u + rnd() % 32u;
        const uint32_t limit = used > shape.matrices ? (rnd() & 1u ? shape.matrices : used) : used;
        for (uint32_t v = 0; v < vertices; v++) {
            if (multi) {
                for (unsigned influence = 0; influence < 4; influence++) {
                    const uint32_t index = rnd() % limit;
                    const uint8_t weight = (rnd() % 3u) ? (uint8_t)(1u + rnd() % 255u) : 0u;
                    bone_bytes[8u * v + 2u * influence] = weight;
                    bone_bytes[8u * v + 2u * influence + 1u] = (uint8_t)(weight ? index : (rnd() % 256u));
                }
            } else {
                bone_bytes[v] = (uint8_t)(rnd() % limit);
            }
        }
        const uint32_t reach = edge_bones_reach(bone_bytes, vertices, multi);
        EdgeBonesItem item;
        memset(&item, 0, sizeof item);
        s_stub_refuse = 0;
        s_stub_next_word = 4096;
        const unsigned long links_before = s_stub_links;
        const int tamper = rnd() % 11u == 0;
        uint8_t saved[4];
        const uint32_t tampered_matrix = (rnd() & 1u) ? 0u : (rnd() & 1u) ? shape.matrices - 1u : shape.matrices / 2u;
        const uint32_t tampered_word = 4u * (rnd() % 12u);
        if (tamper && tampered_matrix < used) {
            memcpy(saved, final_palette + (size_t)EDGE_BONES_MATRIX_BYTES * tampered_matrix + tampered_word, 4);
            final_palette[(size_t)EDGE_BONES_MATRIX_BYTES * tampered_matrix + tampered_word] ^= 0x40;
        }
        edge_bones_prepare_item(&item, PALETTE_BASE, used, final_palette, bone_bytes, vertices, multi);
        const uint32_t expected_matrices = used > shape.matrices ? shape.matrices : used;
        const int reach_ok = used <= shape.matrices || reach <= shape.matrices;
        const int tampered_probe = tamper && tampered_matrix < used && (tampered_matrix == 0 || tampered_matrix == expected_matrices / 2 || tampered_matrix == expected_matrices - 1);
        if (!reach_ok) {
            EXPECT(!item.linked, "an item with a bone past the captured matrices was linked (used %u, captured %u, reach %u)", used, shape.matrices, reach);
            reach_refused++;
        } else if (tampered_probe && tampered_matrix < expected_matrices) {
            EXPECT(!item.linked, "a tampered palette (matrix %u word %u) was linked", tampered_matrix, tampered_word / 4);
            tamper_refused++;
        } else if (!(tamper && tampered_matrix < expected_matrices)) {
            EXPECT(item.linked, "a plain item was refused (used %u captured %u reach %u)", used, shape.matrices, reach);
            if (item.linked) {
                linked++;
                EXPECT(s_stub_links == links_before + 1, "link called %lu times", s_stub_links - links_before);
                EXPECT(item.descriptor[0] == EDGE_BONES_DESCRIPTOR_MAGIC, "descriptor magic");
                EXPECT(item.descriptor[1] + item.descriptor[3] == expected_matrices, "descriptor holds %u + %u matrices, expected %u", item.descriptor[1], item.descriptor[3], expected_matrices);
                EXPECT(!memcmp(item.descriptor + 5, shape.rest, sizeof shape.rest), "descriptor rest");
                EXPECT(item.generation == s_stub_generation, "item generation");
                for (unsigned p = 0; p < s_stub_last_count; p++)
                    memcpy(ring + 4ull * s_stub_last_offsets[p], s_stub_last_data[p], s_stub_last_pieces[p].bytes);
                uint8_t expanded_palette[EDGE_BONES_MAX_MATRICES * EDGE_BONES_MATRIX_BYTES];
                edge_bones_expand_palette(expanded_palette, ring, item.descriptor);
                EXPECT(!memcmp(expanded_palette, final_palette, (size_t)EDGE_BONES_MATRIX_BYTES * expected_matrices),
                       "ring expansion differs from the palette (%u matrices)", expected_matrices);
                expanded++;
                EXPECT(edge_bones_item_usable(&item, s_stub_generation), "a linked item of the current generation is not usable");
                EXPECT(!edge_bones_item_usable(&item, s_stub_generation + 1), "a linked item of an older generation is usable");
            }
        }
        if (tamper && tampered_matrix < used) memcpy(final_palette + (size_t)EDGE_BONES_MATRIX_BYTES * tampered_matrix + tampered_word, saved, 4);
    }
    g_edge_bones_mode = EDGE_BONES_CHECK;
    EXPECT(!edge_bones_item_usable(&(EdgeBonesItem){ .linked = 1, .generation = 1 }, 1), "check mode must never publish a descriptor");
    g_edge_bones_mode = EDGE_BONES_OFF;
    EXPECT(!edge_bones_item_usable(&(EdgeBonesItem){ .linked = 1, .generation = 1 }, 1), "mode 0 must never publish a descriptor");
    free(c); free(after);
    printf("prepare: %ld linked and expanded from the ring (%ld expansions), %ld refused for reach, %ld refused for a tampered palette\n", linked, expanded, reach_refused, tamper_refused);
}

int main(int argc, char** argv)
{
    const long subtract_cases = argc > 1 ? atol(argv[1]) : 40000000L;
    const long state_cases = argc > 2 ? atol(argv[2]) : 200000L;
    if (argc > 3) s_rng ^= (uint64_t)strtoull(argv[3], NULL, 0) * 0x9E3779B97F4A7C15ull;
    test_subtract(subtract_cases);
    test_state_capture_and_model(state_cases);
    test_capture_refusals();
    test_prepare_item(state_cases);
    printf(s_failures ? "FAILED: %ld checks\n" : "PASS: no difference\n", s_failures);
    return s_failures ? 1 : 0;
}
