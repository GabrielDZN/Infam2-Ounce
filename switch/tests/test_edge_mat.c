/* PS3_EDGE_MAT_SKIN: a deferred segment skinned again by the skinning's kernels on a private LS leaves the same live stream rows as
 * the scalar model, over random palettes, weights and streams, with and without a borrowed snapshot, whatever the real LS holds
 * by then; the check run counts live and padding rows apart; without memory for the private LS the model skins instead.
 *
 * Build and run (host x86-64), from the tree root:
 *   cc -std=gnu11 -O2 -mavx2 -mfma -msse4.1 -DSPU_LS_FASTPATH=1 -DSPU_FLOAT_RZ_ONLY=1 -fno-strict-aliasing -fwrapv \
 *      -ffp-contract=off -ffunction-sections -fdata-sections -pthread -no-pie -w -Inatives/spu -Iengine/runtime/spu \
 *      -Iengine/include -Iengine/runtime/ppu -Iengine/runtime/memory -Iengine/runtime/syscalls -Iengine/runtime/platform \
 *      -Iengine/libs/video switch/tests/test_edge_mat.c engine/runtime/spu/spu_edge_gpu.c -Wl,--gc-sections \
 *      -Wl,--unresolved-symbols=ignore-all -o t -lm && ./t */
#include <stdio.h>
#include <stdlib.h>

static int s_allocations_fail;
static void* test_aligned_malloc(size_t bytes, size_t alignment)
{
    return s_allocations_fail ? NULL : aligned_alloc(alignment, bytes);
}
#define _aligned_malloc(bytes, alignment) test_aligned_malloc((bytes), (alignment))
#include "edge223_native.c"

/* the constructor of the natives registers them with the toolkit, which is not linked */
int spu_native_register(int image_id, uint32_t address, int (*native)(spu_context*)) { (void)image_id; (void)address; (void)native; return 0; }

enum { SEGMENT = 0x100, PALETTE = 0x2000, WEIGHTS = 0x8000, STREAM0 = 0x10000, STREAM_STEP = 0x4000, SCRATCH = 0x28000,
       MATRICES = 32, TRIALS = 400 };

static uint32_t s_random = 0x12345678u;
static uint32_t random_u32(void)
{
    s_random ^= s_random << 13; s_random ^= s_random >> 17; s_random ^= s_random << 5;
    return s_random;
}
static float random_float(void) { return (float)(int32_t)(random_u32() % 4001u - 2000) / 1000.0f; }
static void put_random_floats(uint8_t* p, uint32_t bytes)
{
    for (uint32_t i = 0; i < bytes; i += 4) eg_wbe(p + i, eg_u(random_float()));
}

static void build_item(EgItem* it, uint8_t* ls, uint32_t numv, int renorm, int r105, int nst)
{
    memset(&it->k, 0, sizeof it->k);
    const uint32_t n4 = (numv + 3) & ~3u, n8 = (numv + 7) & ~7u, nn = renorm ? n8 : n4;
    it->numv = numv; it->n4 = n4; it->n8 = n8; it->nn = nn; it->S = SEGMENT; it->IW = WEIGHTS; it->maxi = MATRICES - 1;
    it->multi = 1; it->renorm = (uint32_t)renorm; it->r105 = (uint32_t)r105; it->nst = (uint32_t)nst; it->neon = 0;
    it->k.multi = 1; it->k.renorm = renorm; it->k.r105 = r105; it->k.nst = nst; it->k.maxi = MATRICES - 1;
    it->k.M = PALETTE; it->k.IW = WEIGHTS; it->k.pos = STREAM0; it->k.scr = SCRATCH;
    it->blend_count = 0; it->blend_candidate = 0; it->snapshot.data = NULL;
    memset(it->ls_in, 0, sizeof it->ls_in);
    it->ls_in[0] = STREAM0;
    for (int i = 0; i < nst; i++) it->ls_in[1 + i] = it->k.st[i] = STREAM0 + STREAM_STEP * (1 + i);
    if (r105) it->ls_in[4] = it->k.s60 = STREAM0 + STREAM_STEP * 4;
    it->chunk = n4 > 11 ? (uint32_t)(((uint64_t)n4 * 0xAAAAAAABull) >> 33) & ~3u : 4;

    put_random_floats(ls + PALETTE, 48 * MATRICES);
    for (uint32_t v = 0; v < n4; v++)
        for (int j = 0; j < 4; j++) {
            ls[WEIGHTS + 8 * v + 2 * j] = (uint8_t)(j && random_u32() % 3 == 0 ? 0 : random_u32() % 120);
            ls[WEIGHTS + 8 * v + 2 * j + 1] = (uint8_t)(random_u32() % MATRICES);
        }
    for (int i = 0; i < 5; i++)
        if (it->ls_in[i]) put_random_floats(ls + it->ls_in[i], 16 * nn);
    eg_wbe(ls + SEGMENT + 8, numv << 16);

    it->len = 0;
    it->o_pal = it->len; eg_append(it, ls + PALETTE, 48 * MATRICES);
    it->o_iw = it->len; eg_append(it, ls + WEIGHTS, 8 * n4);
    for (int i = 0; i < 5; i++) {
        it->o_in[i] = it->len;
        if (it->ls_in[i]) eg_append(it, ls + it->ls_in[i], 16 * (i == 0 ? n4 : nn));
    }
}

static int fail(const char* what)
{
    printf("test_edge_mat: FAIL %s\n", what);
    return 1;
}

int main(void)
{
    eg_wt_init();
    rsq_init();   /* the kernels' own tables, filled by the first native call in the game */
    wtab_init();
    static EgItem item;
    static uint8_t model[SPU_LS_SIZE];
    uint8_t* const ls = aligned_alloc(64, SPU_LS_SIZE);
    uint8_t* const snapshot = aligned_alloc(64, 1 << 20);

    memset(ls, 0, SPU_LS_SIZE);
    build_item(&item, ls, 37, 1, 0, 1);
    memcpy(model, ls, SPU_LS_SIZE);
    eg_model_streams(model, &item);
    s_allocations_fail = 1;
    eg_check_kernel_streams(ls, &item);
    if (memcmp(ls, model, SPU_LS_SIZE)) return fail("without scratch the check run must leave the model's bytes");
    if (g_eg_mat_no_scratch != 1 || g_eg_mat_check_segments || g_eg_mat_kernel_segments) return fail("counts without scratch");
    if (eg_kernel_streams(ls, &item)) return fail("the kernels must say they did not run");
    s_allocations_fail = 0;

    unsigned long long live_rows = 0, pad_rows = 0;
    for (int trial = 0; trial < TRIALS; trial++) {
        const uint32_t numv = 1 + random_u32() % 700;
        const int r105 = (int)(random_u32() & 1), renorm = r105 || (random_u32() & 1),   /* only the non-uniform types carry s60, and they renormalise */
                  nst = (int)(random_u32() % 3);
        memset(ls, 0, SPU_LS_SIZE);
        build_item(&item, ls, numv, renorm, r105, nst);
        for (int i = 0; i < 5; i++) {
            if (!item.ls_in[i]) continue;
            live_rows += numv;
            pad_rows += eg_stream_bytes(&item, i) / 16 - numv;
        }
        if (trial & 1) {   /* the live rows come from a borrowed mirror, the buffered copies of them are junk */
            memcpy(snapshot, item.buf + item.o_iw, item.len - item.o_iw);
            memset(item.buf + item.o_iw, 0xEE, 8 * numv);
            for (int i = 0; i < 5; i++)
                if (item.ls_in[i]) memset(item.buf + item.o_in[i], 0xEE, 16 * numv);
            item.snapshot.data = snapshot;
        }
        /* later guest code reused the local store */
        for (uint32_t a = 0; a < SPU_LS_SIZE; a += 4) eg_wbe(ls + a, random_u32());
        eg_check_kernel_streams(ls, &item);
    }
    eg_report_mat();
    if (g_eg_mat_check_segments != TRIALS || g_eg_mat_kernel_segments != TRIALS) return fail("every segment checked");
    if (g_eg_mat_live_rows != live_rows || g_eg_mat_pad_rows != pad_rows) return fail("live and padding rows counted apart");
    if (g_eg_mat_live_differ || g_eg_mat_check_differ) return fail("live rows differ");
    printf("test_edge_mat: ALL PASS\n");
    return 0;
}
