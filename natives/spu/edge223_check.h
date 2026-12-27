/* PS3_EDGE_NATIVE_JOB, the comparator (spu_edge_mesh.h, spu_emesh_compare_fn). Included by edge223_native.c, after edge223_gpu.h and
 * before edge223_loop.h, whose registration calls edge_native_check_register.
 *
 * The two results are compared by what a reader would make of them, not by their bytes: the header's words that are not addresses,
 * the palette as the shader expands it, the vertexes of both items through the CPU model of the shader, the index list, the hole as a
 * list of commands, and the ring cursor. Neither argument is changed; everything is worked on in buffers of the calling thread.
 * The native item is also turned into real vertexes by the fallback the renderer uses (eg_native_materialize), into a private buffer,
 * and compared with the lifted item's vertexes up to the last one; the padding behind it is not read by any index.
 * EDGE_NATIVE_CHECK_MUTATION=n plants a bug in one of these copies, to show that the tests notice. */
#ifndef EDGE223_CHECK_H
#define EDGE223_CHECK_H
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include "spu_edge_mesh.h"

extern uint8_t* vm_base;

#ifndef EDGE_NATIVE_CHECK_MUTATION
#define EDGE_NATIVE_CHECK_MUTATION 0
#endif
#define EDGE_CHECK_SCALE_WORD 20
#define EDGE_CHECK_SCALE_END 28

enum {
    EDGE_CHECK_MAX_ITEM_AGE = 1,        /* frames; an older item's ring region may have been emptied */
    EDGE_CHECK_LOGGED = 24,
    EDGE_CHECK_REPORT_FRAMES = 60,
    EDGE_CHECK_PALETTE_BYTES = EDGE_BONES_MAX_MATRICES * EDGE_BONES_MATRIX_BYTES + EDGE_BONES_MATRIX_BYTES,
    EDGE_CHECK_MAX_STREAM = 1u << 22,
    EDGE_CHECK_COMMANDS = 4 * SPU_EMESH_HOLE_WORDS,
    EDGE_CHECK_SKIP_METHOD = 0x100,
    EDGE_CHECK_LABEL_METHOD = 0x1D6C,
    EDGE_CHECK_PACKED = 1,
    EDGE_CHECK_PALETTE_WORD = 6,
    EDGE_CHECK_LABEL_STRIDE = 16
};

/* The header words that hold no address: counts, flags, sources, scale, bias, blend. Scale and bias are read by the packed format
 * only; for the others they keep what the last packed item left there. */
static const uint8_t k_edge_check_words[] = { 0, 1, 2, 3, 4, 5, 14, 15, 16, 20, 21, 22, 23, 24, 25, 26, 27, 30, 31 };
/* The header words that hold a stream */
static const uint8_t k_edge_check_streams[] = { 7, 8, 9, 10, 11, 12, 17, 18, 19 };

typedef struct {
    const uint32_t* header;
    const uint8_t* stream[SPU_EGPU_HDR_WORDS];
    uint32_t bytes[SPU_EGPU_HDR_WORDS];
    const uint8_t* palette;
    uint32_t palette_bytes, numv, need;
} edge_check_side;

typedef struct { uint8_t* data; size_t cap; } edge_check_buffer;

typedef struct {
    EgItem model[2];
    edge_check_buffer gather[2], index, fallback;
    uint8_t palette[EDGE_CHECK_PALETTE_BYTES];
} edge_check_scratch;

static _Thread_local edge_check_scratch t_edge_check;

static uint8_t* edge_check_reserve(edge_check_buffer* b, size_t bytes)
{
    if (b->cap < bytes) {
        uint8_t* const grown = (uint8_t*)realloc(b->data, bytes + 4096);
        if (!grown) return NULL;
        b->data = grown;
        b->cap = bytes + 4096;
    }
    return b->data;
}

static void edge_check_note(const char* what, const spu_emesh_dry* n, uint32_t a, uint32_t b, uint32_t c)
{
    static unsigned shown;
    if (__atomic_fetch_add(&shown, 1u, __ATOMIC_RELAXED) < EDGE_CHECK_LOGGED)
        fprintf(stderr, "[edge-native-check] differs: %s (mesh %08x format %08x variant %08x: %x %x %x)\n",
                what, n->entry->key.header_ea, n->entry->key.format_ea, n->entry->key.variant, a, b, c);
}

/* The fallback works in buffers of its own that only the renderer's thread was meant to use: the comparator runs it on SPU threads */
static pthread_mutex_t s_edge_check_materialize_mu = PTHREAD_MUTEX_INITIALIZER;

static void edge_check_unlock(pthread_mutex_t** held) { pthread_mutex_unlock(*held); }

static int edge_check_materialize(const spu_egpu_item* item, const uint8_t* ring, uint8_t* host)
{
    pthread_mutex_t* held __attribute__((cleanup(edge_check_unlock))) = &s_edge_check_materialize_mu;
    pthread_mutex_lock(held);
    return eg_native_materialize(item, ring, host);
}

static uint64_t s_edge_check_fallback_compared, s_edge_check_fallback_differ, s_edge_check_fallback_ns;
static uint32_t s_edge_check_fallback_reported;

void edge_native_check_fallback_counts(uint64_t* compared, uint64_t* differ, uint64_t* ns)
{
    *compared = __atomic_load_n(&s_edge_check_fallback_compared, __ATOMIC_RELAXED);
    *differ = __atomic_load_n(&s_edge_check_fallback_differ, __ATOMIC_RELAXED);
    *ns = __atomic_load_n(&s_edge_check_fallback_ns, __ATOMIC_RELAXED);
}

static void edge_check_fallback_report(uint32_t generation)
{
    uint32_t last = __atomic_load_n(&s_edge_check_fallback_reported, __ATOMIC_RELAXED);
    if (last && generation + 1u - last < EDGE_CHECK_REPORT_FRAMES) return;
    if (!__atomic_compare_exchange_n(&s_edge_check_fallback_reported, &last, generation + 1u, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return;
    uint64_t compared, differ, ns;
    edge_native_check_fallback_counts(&compared, &differ, &ns);
    fprintf(stderr, "[edge-native-check] fallback_compared=%llu fallback_differ=%llu (must be 0) us_each=%.1f\n",
            (unsigned long long)compared, (unsigned long long)differ, compared ? ns / 1e3 / compared : 0.0);
}

/* lifted: the model's vertexes of the lifted item, e->need bytes; live: the bytes up to the end of the last vertex */
static uint32_t edge_check_fallback(const spu_emesh_dry* n, const uint8_t* lifted, uint32_t live)
{
    const spu_emesh_entry* const e = n->entry;
    uint8_t* const own = edge_check_reserve(&t_edge_check.fallback, e->need);
    if (!own) return SPU_EMESH_DIFF_VERTICES;
    /* the complement, so a byte the fallback does not write can never look equal */
    for (uint32_t i = 0; i < e->need; i++) own[i] = (uint8_t)~lifted[i];
    const spu_egpu_item item = { .ea0 = n->vertex_ea, .need = e->need, .fmt = e->fmt, .numv = e->numv, .hdr = n->item_word,
                                 .gen = n->generation };
    const uint64_t start = edge254_native_cpu_ns();
    edge_check_materialize(&item, spu_egpu_ring(), own);
    __atomic_add_fetch(&s_edge_check_fallback_ns, edge254_native_cpu_ns() - start, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_edge_check_fallback_compared, 1u, __ATOMIC_RELAXED);
    if (!memcmp(own, lifted, live)) return 0;
    __atomic_add_fetch(&s_edge_check_fallback_differ, 1u, __ATOMIC_RELAXED);
    uint32_t at = 0;
    while (own[at] == lifted[at]) at++;
    edge_check_note("fallback vertexes", n, at, e->numv, e->need);
    return SPU_EMESH_DIFF_VERTICES;
}

/* The model's output for one side; NULL = the sizes cannot be modelled */
static const uint8_t* edge_check_model(const edge_check_side* s, edge_check_buffer* gather, EgItem* m)
{
    const uint32_t* h = s->header;
    size_t total = EDGE_CHECK_PALETTE_BYTES;
    for (unsigned i = 0; i < sizeof k_edge_check_streams; i++) {
        const unsigned w = k_edge_check_streams[i];
        if (s->bytes[w] > EDGE_CHECK_MAX_STREAM) return NULL;
        total += (s->bytes[w] + 15u) & ~15u;
    }
    uint8_t* const b = edge_check_reserve(gather, total);
    if (!b) return NULL;
    memset(b, 0, EDGE_CHECK_PALETTE_BYTES);
    memcpy(b, s->palette, s->palette_bytes < EDGE_CHECK_PALETTE_BYTES ? s->palette_bytes : EDGE_CHECK_PALETTE_BYTES);
    uint32_t at[SPU_EGPU_HDR_WORDS] = { 0 }, end = EDGE_CHECK_PALETTE_BYTES;
    for (unsigned i = 0; i < sizeof k_edge_check_streams; i++) {
        const unsigned w = k_edge_check_streams[i];
        if (!s->bytes[w]) continue;
        memcpy(b + end, s->stream[w], s->bytes[w]);
        at[w] = end;
        end += (s->bytes[w] + 15u) & ~15u;
    }
    m->buf = b;
    m->fmt = h[0]; m->multi = h[1] & 1; m->renorm = (h[1] >> 1) & 1; m->r105 = (h[1] >> 2) & 1; m->nst = (h[1] >> 4) & 3;
    m->n4 = h[2]; m->nn = h[3]; m->n8 = h[4]; m->numv = s->numv;
    m->o_pal = 0;
    m->o_iw = at[7];
    for (int i = 0; i < 5; i++) m->o_in[i] = at[8 + i];
    for (int i = 0; i < 3; i++) { m->src[i] = (int)h[14 + i]; m->o_static[i] = at[17 + i]; }
    m->blend_count = h[EDGE_BLEND_COUNT_WORD];
    m->blend_weight = h[EDGE_BLEND_WEIGHT_WORD];
    for (int i = 0; i < 4; i++) { m->scale[i] = h[20 + i]; m->bias[i] = h[24 + i]; }
    m->O = 0;
    m->need = s->need;
    if (m->fmt == EDGE_CHECK_PACKED) { m->nout = h[5]; m->end = ENC_OUT_QUADS(0, m->nout); }
    else { m->nout = s->numv; m->end = 12 * h[5]; }
    if (m->end < s->need) m->end = s->need;
    eg_out_alloc(m);
    eg_model_range(m, 0, s->need);
    return m->gpu;
}

/* The commands of a hole as (method, value) pairs, however they are packed; *end = the word its final jump-over lands on */
static uint32_t edge_check_commands(const uint8_t* hole, uint32_t words, uint32_t out[EDGE_CHECK_COMMANDS], uint32_t* end)
{
    uint32_t n = 0, i = 0;
    *end = ~0u;
    while (i < words) {
        const uint32_t x = eg_be(hole + 4 * i);
        if (!x) { i++; continue; }
        const uint32_t count = (x >> 18) & 0x7FFu, method = x & 0x1FFCu;
        if (method == EDGE_CHECK_SKIP_METHOD) { *end = i + 1 + count; break; }
        for (uint32_t k = 0; k < count && i + 1 + k < words && n + 2 <= EDGE_CHECK_COMMANDS; k++) {
            out[n++] = method + ((x & 0x40000000u) ? 0 : 4 * k);
            out[n++] = eg_be(hole + 4 * (i + 1 + k));
        }
        i += 1 + count;
    }
    return n;
}

static void edge_check_plant_label(uint8_t* hole, uint32_t words)
{
    for (uint32_t i = 0; i + 1 < words; i++)
        if ((eg_be(hole + 4 * i) & 0x1FFCu) == EDGE_CHECK_LABEL_METHOD) {
            eg_wbe(hole + 4 * (i + 1), eg_be(hole + 4 * (i + 1)) + EDGE_CHECK_LABEL_STRIDE);
            return;
        }
}

static uint32_t edge_check_header(const spu_emesh_dry* n, const uint32_t* native, const uint32_t* lifted)
{
    for (unsigned i = 0; i < sizeof k_edge_check_words; i++) {
        const unsigned w = k_edge_check_words[i];
        const int packed_only = w >= EDGE_CHECK_SCALE_WORD && w < EDGE_CHECK_SCALE_END;
        if (packed_only && lifted[0] != EDGE_CHECK_PACKED && EDGE_NATIVE_CHECK_MUTATION != 8) continue;
        if (native[w] != lifted[w]) {
            edge_check_note("header word", n, w, native[w], lifted[w]);
            return SPU_EMESH_DIFF_HEADER;
        }
    }
    return 0;
}

static int edge_check_streams_match(const spu_emesh_dry* n, const uint32_t* native, const uint32_t* lifted)
{
    for (unsigned i = 0; i < sizeof k_edge_check_streams; i++) {
        const unsigned w = k_edge_check_streams[i];
        if (!native[w] != !lifted[w]) {
            edge_check_note("stream presence", n, w, native[w], lifted[w]);
            return 0;
        }
    }
    return 1;
}

static uint32_t edge_check_stream_length(const uint32_t* h, unsigned w)
{
    if (!h[w]) return 0;
    if (w == 7) return (h[1] & 1 ? 8u : 1u) * h[2];
    if (w == 8) return 16u * h[2];
    if (w < 17) return 16u * h[3];
    return 16u * h[5];
}

static uint32_t edge_check_item(const spu_emesh_dry* n, const spu_emesh_published* lifted)
{
    edge_check_scratch* const scratch = &t_edge_check;
    const uint8_t* const ring = spu_egpu_ring();
    uint32_t h[SPU_EGPU_HDR_WORDS], descriptor[EDGE_BONES_DESCRIPTOR_WORDS];
    memcpy(h, ring + 4ull * n->item_word, sizeof h);
    if (EDGE_NATIVE_CHECK_MUTATION == 5) h[24] ^= 1u << 22;
    uint32_t diff = edge_check_header(n, h, lifted->header);
    const int streams = edge_check_streams_match(n, h, lifted->header);
    if (!streams) diff |= SPU_EMESH_DIFF_HEADER;

    memcpy(descriptor, ring + 4ull * h[EDGE_CHECK_PALETTE_WORD], sizeof descriptor);
    uint32_t matrices = descriptor[1] + descriptor[3];
    if (h[EDGE_BONES_HEADER_WORD] != EDGE_BONES_DESCRIPTOR_MAGIC || descriptor[0] != EDGE_BONES_DESCRIPTOR_MAGIC ||
        matrices > EDGE_BONES_MAX_MATRICES) {
        edge_check_note("descriptor", n, h[EDGE_BONES_HEADER_WORD], descriptor[0], matrices);
        return diff | SPU_EMESH_DIFF_PALETTE | SPU_EMESH_DIFF_VERTICES;
    }
    memset(scratch->palette, 0, sizeof scratch->palette);
    edge_bones_expand_palette(scratch->palette, ring, descriptor);
    if (EDGE_NATIVE_CHECK_MUTATION == 1) scratch->palette[0] ^= 0x80u;
    const uint32_t compared = matrices < lifted->matrices ? matrices : lifted->matrices;
    if (memcmp(scratch->palette, lifted->palette, (size_t)EDGE_BONES_MATRIX_BYTES * compared)) {
        edge_check_note("palette", n, compared, matrices, lifted->matrices);
        diff |= SPU_EMESH_DIFF_PALETTE;
    }
    if (!streams) return diff | SPU_EMESH_DIFF_VERTICES;

    const spu_emesh_entry* const e = n->entry;
    if (e->need != lifted->item.need || e->numv != lifted->item.numv || e->fmt != lifted->item.fmt) {
        edge_check_note("item size", n, e->need, lifted->item.need, e->numv << 16 | lifted->item.numv);
        return diff | SPU_EMESH_DIFF_VERTICES;
    }
    edge_check_side native_side = { .header = h, .palette = scratch->palette,
                                    .palette_bytes = EDGE_BONES_MATRIX_BYTES * matrices, .numv = e->numv, .need = e->need };
    edge_check_side lifted_side = { .header = lifted->header, .palette = lifted->palette,
                                    .palette_bytes = EDGE_BONES_MATRIX_BYTES * lifted->matrices,
                                    .numv = lifted->item.numv, .need = lifted->item.need };
    for (unsigned i = 0; i < sizeof k_edge_check_streams; i++) {
        const unsigned w = k_edge_check_streams[i];
        native_side.bytes[w] = edge_check_stream_length(h, w);
        native_side.stream[w] = native_side.bytes[w] ? ring + (w == 7 ? (size_t)h[w] : 4ull * h[w]) : NULL;
        lifted_side.bytes[w] = lifted->header[w] ? lifted->stream_bytes[w] : 0;
        lifted_side.stream[w] = lifted->stream[w];
    }
    const uint8_t* const a = edge_check_model(&native_side, &scratch->gather[0], &scratch->model[0]);
    const uint8_t* const b = edge_check_model(&lifted_side, &scratch->gather[1], &scratch->model[1]);
    const uint32_t stride = e->fmt == EDGE_CHECK_PACKED ? 20u : 12u;
    const uint32_t live = stride * e->numv < e->need ? stride * e->numv : e->need;
    if (!a || !b || memcmp(a, b, live)) {
        uint32_t at = 0;
        while (a && b && at < live && a[at] == b[at]) at++;
        edge_check_note("vertexes", n, at, e->numv, e->need);
        diff |= SPU_EMESH_DIFF_VERTICES;
    }
    if (b) diff |= edge_check_fallback(n, b, live);
    return diff;
}

static uint32_t s_edge_check_index_stamped, s_edge_check_index_raw;

void edge_native_check_index_reads(uint32_t* stamped, uint32_t* raw)
{
    *stamped = __atomic_load_n(&s_edge_check_index_stamped, __ATOMIC_RELAXED);
    *raw = __atomic_load_n(&s_edge_check_index_raw, __ATOMIC_RELAXED);
}

static uint32_t edge_check_index(const spu_emesh_dry* n)
{
    const spu_emesh_entry* const e = n->entry;
    const uint32_t bytes = 2u * e->index_count;
    uint8_t* const native = edge_check_reserve(&t_edge_check.index, bytes);
    if (!native) return SPU_EMESH_DIFF_INDEX;
    memcpy(native, e->index_bytes, bytes);
    if (EDGE_NATIVE_CHECK_MUTATION == 2 && bytes) native[bytes / 2] ^= 1u;
    const uint8_t* const head = vm_base + n->index_ea;
    spu_eidx_view view;
    int differ;
    const int stamped = spu_eidx_stamp_view(head, n->index_ea, &view);
    __atomic_add_fetch(stamped ? &s_edge_check_index_stamped : &s_edge_check_index_raw, 1u, __ATOMIC_RELAXED);
    if (stamped) {
        differ = view.count != e->index_count || memcmp(view.bytes, native, bytes);
        spu_eidx_release(&view);
    } else
        differ = memcmp(head, native, bytes) != 0;
    if (differ) edge_check_note("index list", n, n->index_ea, e->index_count, 0);
    return differ ? SPU_EMESH_DIFF_INDEX : 0;
}

static uint32_t edge_check_hole(const spu_emesh_dry* n)
{
    uint8_t native_hole[4 * SPU_EMESH_HOLE_WORDS];
    const uint32_t words = n->hole_words <= SPU_EMESH_HOLE_WORDS ? n->hole_words : SPU_EMESH_HOLE_WORDS;
    memcpy(native_hole, n->hole, 4 * words);
    if (EDGE_NATIVE_CHECK_MUTATION == 3) edge_check_plant_label(native_hole, words);
    uint32_t a[EDGE_CHECK_COMMANDS], b[EDGE_CHECK_COMMANDS], native_end, lifted_end;
    const uint32_t na = edge_check_commands(native_hole, words, a, &native_end);
    const uint32_t nb = edge_check_commands(vm_base + spu_emesh_be32(n->record + SPU_EMESH_REC_HOLE), SPU_EMESH_HOLE_WORDS,
                                            b, &lifted_end);
    if (na == nb && native_end == lifted_end && !memcmp(a, b, 4ull * na)) return 0;
    uint32_t w = 0;
    while (w < na && w < nb && a[w] == b[w]) w++;
    edge_check_note("hole commands", n, w, w < na ? a[w] : ~0u, w < nb ? b[w] : ~0u);
    return SPU_EMESH_DIFF_HOLE;
}

static uint32_t edge_native_compare(const spu_emesh_dry* n, const spu_emesh_published* lifted, uint32_t cursor_lifted)
{
    if (!lifted || spu_egpu_gen() - n->generation > EDGE_CHECK_MAX_ITEM_AGE) return SPU_EMESH_DIFF_NOT_PUBLISHED;
    uint32_t diff = edge_check_item(n, lifted) | edge_check_index(n) | edge_check_hole(n);
    const uint32_t cursor_native = n->cursor_after - (EDGE_NATIVE_CHECK_MUTATION == 4 ? 16u : 0u);
    if (cursor_native != cursor_lifted) {
        edge_check_note("ring cursor", n, cursor_native, cursor_lifted, n->cursor_before);
        diff |= SPU_EMESH_DIFF_CURSOR;
    }
    edge_check_fallback_report(spu_egpu_gen());
    return diff;
}

static void edge_native_check_register(void)
{
    spu_emesh_set_compare(edge_native_compare);
    /* the renderer's calls then take the same lock as the comparator's */
    if (g_eg_mode == 1 && !g_eg_test) spu_emesh_set_vertex_materializer(edge_check_materialize);
}
#endif
