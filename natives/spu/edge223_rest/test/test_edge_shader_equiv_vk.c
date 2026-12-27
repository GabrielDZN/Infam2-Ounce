/* test_edge_shader_equiv_vk.c -- the Edge slots compute shader of this tree against the reference shader, bit for bit, on a Vulkan device.
 *
 *   test_edge_shader_equiv_vk [seed] [scene-sets]      (defaults 1 / 8; exit 0 = no difference, 1 = a difference, 2 = no suitable device or a Vulkan failure)
 *
 * The reference module is the shader this tree started from (REFERENCE_SPV_HEADER), the candidate the one in engine/libs/video/edge_slots_spv.h.
 * Both run over the same ring, jobs, lookup table and pre-filled vertex arena, and every word of the two arenas must be equal. A scene holds
 * every kind of item the ring carries while the bone pool is off (header word 13 is written as 0, as eg_ring_pieces does):
 *   float3     fmt 2: one bone per vertex, four weighted bones per vertex, and the blended float3 that takes a normal delta
 *   packed     fmt 1: every combination of multi, renorm, r105 and 0..3 normal streams, each of the three sources a skinned stream or a
 *              static copy, with the slot layouts of a draw and random ones
 *   decode     the in-row format tags 1..15 of a draw, and the second skin spec ("aux") that expands a value from the job buffer
 *   noise13    items of the kinds above whose header word 13 holds a random word other than the pool descriptor's magic
 * and one kind that must NOT be equal, so that the comparison is shown able to fail:
 *   control    a pooled item (word 13 = the magic, word 6 a descriptor): the reference reads the descriptor as a palette
 * Only devices that report round-toward-zero and flush-to-zero for 32-bit floats take part, as both shaders require them. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "spu_edge_bones.h"

#define k_edge_slots_spv k_reference_spv
#include REFERENCE_SPV_HEADER
#undef k_edge_slots_spv
#define k_edge_slots_spv k_candidate_spv
#include "edge_slots_spv.h"
#undef k_edge_slots_spv

enum {
    RING_BYTES = 4u << 20, LUT_WORDS = 3072, LUT_XY_ENTRIES = 2048,
    JOB_WORDS = 8, JOB_AREA_WORDS = 1u << 16, HEADER_WORDS = 32, GROUP_LANES = 64,
    MAX_JOBS = 200, MAX_ITEMS = MAX_JOBS, ARENA_ROW_BYTES = 64, DECODE_ROW_BYTES = 96, DECODE_SLOTS = 6,
    FORMAT_PACKED = 1, FORMAT_FLOAT3 = 2,
    KIND_FLOAT3 = 0, KIND_PACKED, KIND_DECODE, KIND_NOISE13, KIND_CONTROL, KIND_COUNT,
    SLOT_FLOAT3_WORD0 = (3u << 4), SLOT_CMP32_WORD3 = (1u << 8) | (5u << 4) | 3u, SLOT_CMP32_WORD4 = (2u << 8) | (5u << 4) | 4u,
    SLOT_KIND_COUNT = 6, SLOT_INDEX_COUNT = 4,
    HEADER_FORMAT = 0, HEADER_FLAGS = 1, HEADER_N4 = 2, HEADER_NN = 3, HEADER_N8 = 4, HEADER_NOUT = 5, HEADER_PALETTE = 6, HEADER_BONE_BYTES = 7,
    HEADER_STREAMS = 8, HEADER_NORMAL_DELTA_STREAM = 12, HEADER_SOURCES = 14, HEADER_STATIC_COPIES = 17, HEADER_SCALE = 20, HEADER_BIAS = 24,
    HEADER_BLEND_COUNT = 30, HEADER_BLEND_WEIGHT = 31,
    FLAG_MULTI = 1, FLAG_RENORM = 2, FLAG_R105 = 4, FLAG_STREAM_SHIFT = 4,
    MAX_BONES = 64, MATRIX_WORDS = 12, MAX_VERTICES = 96, MAX_PADDING = 8,
    AUX_MODULO_BIT = 12, AUX_STEP_SHIFT = 10, AUX_SLOT_SHIFT = 4, AUX_DIVISOR_SHIFT = 13, AUX_CONTROL_MAX_ELEMENTS = 8, AUX_BASE_SHIFT = 12,
    DEFAULT_SCENE_SETS = 8, NO_DEVICE_EXIT = 2, DIFFERENCE_EXIT = 1,
    FLOAT_ONE = 0x3F800000u, STATIC_SOURCE = -1
};

static uint64_t s_rng = 0x2545F4914F6CDD1Dull;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (uint32_t)(s_rng >> 16); }
#define VK_CHECK(call) do { const VkResult result_ = (call); if (result_ != VK_SUCCESS) { fprintf(stderr, "%s:%d: %s returned %d\n", __FILE__, __LINE__, #call, (int)result_); exit(NO_DEVICE_EXIT); } } while (0)

static void put_be32(uint8_t* at, uint32_t word) { at[0] = (uint8_t)(word >> 24); at[1] = (uint8_t)(word >> 16); at[2] = (uint8_t)(word >> 8); at[3] = (uint8_t)word; }

static uint32_t float_bits(float value) { uint32_t bits; memcpy(&bits, &value, sizeof bits); return bits; }

/* mostly ordinary values of the given magnitude; zeros of both signs, denormals and very large values now and then */
static uint32_t random_float_bits(float magnitude)
{
    switch (rnd() % 40) {
    case 0: return 0u;
    case 1: return 0x80000000u;
    case 2: return rnd() & 0x007FFFFFu;
    case 3: return 0x80000000u | (rnd() & 0x007FFFFFu);
    case 4: return (rnd() & 0x80000000u) | (0xFDu << 23) | (rnd() & 0x007FFFFFu);
    default: return float_bits(((int)(rnd() % 2000001u) - 1000000) / 1000000.0f * magnitude);
    }
}

typedef struct { VkBuffer buffer; VkDeviceMemory memory; void* mapped; VkDeviceSize bytes; } mapped_buffer;

typedef struct {
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue queue;
    uint32_t family;
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout pipeline_layout;
    VkPipeline reference_pipeline, candidate_pipeline;
    VkCommandPool pool;
} context;

static mapped_buffer make_buffer(const context* c, VkDeviceSize bytes)
{
    mapped_buffer b = { .bytes = bytes };
    const VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bytes, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                      .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VK_CHECK(vkCreateBuffer(c->device, &info, NULL, &b.buffer));
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(c->device, b.buffer, &requirements);
    VkPhysicalDeviceMemoryProperties properties;
    vkGetPhysicalDeviceMemoryProperties(c->physical, &properties);
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < properties.memoryTypeCount && type == UINT32_MAX; i++)
        if ((requirements.memoryTypeBits >> i & 1u) && (properties.memoryTypes[i].propertyFlags & wanted) == wanted) type = i;
    if (type == UINT32_MAX) { fprintf(stderr, "no host visible coherent memory\n"); exit(NO_DEVICE_EXIT); }
    const VkMemoryAllocateInfo allocation = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = requirements.size, .memoryTypeIndex = type };
    VK_CHECK(vkAllocateMemory(c->device, &allocation, NULL, &b.memory));
    VK_CHECK(vkBindBufferMemory(c->device, b.buffer, b.memory, 0));
    VK_CHECK(vkMapMemory(c->device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped));
    memset(b.mapped, 0, bytes);
    return b;
}

static void destroy_buffer(const context* c, mapped_buffer* b)
{
    vkUnmapMemory(c->device, b->memory);
    vkDestroyBuffer(c->device, b->buffer, NULL);
    vkFreeMemory(c->device, b->memory, NULL);
}

typedef struct {
    uint32_t first_job, job_count, first_arena_word, arena_words, kind, vertices;
} item_record;

typedef struct {
    uint8_t* ring;
    uint32_t ring_words_used;
    uint32_t jobs[JOB_AREA_WORDS];
    uint32_t job_words_used;
    uint32_t job_count;
    uint32_t job_vertices[MAX_JOBS];
    uint32_t arena_bytes;
    uint32_t item_count;
    item_record item[MAX_ITEMS];
    uint32_t prefill_words;
    uint32_t* prefill;
} scene;

static uint32_t take_words(scene* s, uint32_t words)
{
    const uint32_t at = (s->ring_words_used + 3u) & ~3u;
    s->ring_words_used = at + words;
    if (4ull * s->ring_words_used > RING_BYTES) { fprintf(stderr, "the scene does not fit the ring\n"); exit(1); }
    return at;
}

static uint32_t* header_of(scene* s, uint32_t header_word) { return (uint32_t*)(void*)(s->ring + 4ull * header_word); }

static void fill_stream(scene* s, uint32_t word, uint32_t vectors, float magnitude)
{
    for (uint32_t v = 0; v < vectors; v++)
        for (unsigned axis = 0; axis < 4; axis++)
            put_be32(s->ring + 4ull * (word + 4u * v + axis), axis == 3 ? (rnd() & 1u ? FLOAT_ONE : random_float_bits(magnitude)) : random_float_bits(magnitude));
}

/* normal vectors of very different lengths: the renormalisation has to meet zero, tiny and huge vectors */
static void fill_normals(scene* s, uint32_t word, uint32_t vectors)
{
    static const float magnitudes[] = { 1.0f, 1.0f, 0.001f, 1.0e-20f, 1.0e20f, 300.0f };
    for (uint32_t v = 0; v < vectors; v++) {
        const float magnitude = magnitudes[rnd() % (sizeof magnitudes / sizeof magnitudes[0])];
        for (unsigned axis = 0; axis < 4; axis++) put_be32(s->ring + 4ull * (word + 4u * v + axis), axis == 3 ? 0u : random_float_bits(magnitude));
    }
}

static void fill_palette(scene* s, uint32_t word, uint32_t matrices)
{
    for (uint32_t m = 0; m < matrices; m++)
        for (unsigned w = 0; w < MATRIX_WORDS; w++)
            put_be32(s->ring + 4ull * (word + MATRIX_WORDS * m + w), random_float_bits(w % 4 == 3 ? 50.0f : 2.0f));
}

static void fill_bone_bytes(uint8_t* bytes, uint32_t vertices, uint32_t multi, uint32_t max_index)
{
    for (uint32_t v = 0; v < vertices; v++) {
        if (!multi) { bytes[v] = (uint8_t)(rnd() % (max_index + 1u)); continue; }
        for (unsigned influence = 0; influence < 4; influence++) {
            bytes[8u * v + 2u * influence] = (uint8_t)(influence == 0 ? 1u + rnd() % 255u : (rnd() & 1u ? rnd() % 256u : 0u));
            bytes[8u * v + 2u * influence + 1u] = (uint8_t)(rnd() % (max_index + 1u));
        }
    }
}

static uint32_t add_job(scene* s, uint32_t header_word, uint32_t vertices, uint32_t format_stride, const uint32_t slot[3], uint32_t aux_word)
{
    const uint32_t stride = format_stride <= 256u ? format_stride : (format_stride & 255u);
    const uint32_t job = s->job_count++;
    if (job >= MAX_JOBS) { fprintf(stderr, "too many jobs\n"); exit(1); }
    uint32_t* j = &s->jobs[JOB_WORDS * job];
    j[0] = header_word; j[1] = 0; j[2] = vertices; j[3] = s->arena_bytes; j[4] = format_stride;
    j[5] = slot[0]; j[6] = slot[1] | (aux_word << AUX_BASE_SHIFT); j[7] = slot[2];
    s->job_vertices[job] = vertices;
    s->arena_bytes += vertices * stride;
    return job;
}

static void begin_item(scene* s, uint32_t kind, uint32_t vertices, uint32_t stride)
{
    item_record* r = &s->item[s->item_count++];
    r->kind = kind;
    r->vertices = vertices;
    r->first_job = s->job_count;
    r->job_count = 1;
    r->first_arena_word = s->arena_bytes / 4u;
    r->arena_words = vertices * stride / 4u;
}

typedef struct {
    uint32_t format, multi, renorm, r105, streams;
    uint32_t n4, nn, n8, nout, max_bone;
    int32_t source[3];
    uint32_t blend_count, blend_weight, word13;
} item_spec;

static void random_slots(uint32_t format, uint32_t slot[3])
{
    if (format == FORMAT_PACKED) { slot[0] = SLOT_FLOAT3_WORD0; slot[1] = SLOT_CMP32_WORD3; slot[2] = SLOT_CMP32_WORD4; }
    else { slot[0] = SLOT_FLOAT3_WORD0; slot[1] = 0; slot[2] = 0; }
    if (rnd() % 4) return;
    for (unsigned k = 0; k < 3; k++) {
        const uint32_t kind = rnd() % SLOT_KIND_COUNT;
        const uint32_t word = kind == 5u ? rnd() % 5u : rnd() % 12u;
        slot[k] = ((rnd() % SLOT_INDEX_COUNT) << 8) | (kind << 4) | word;
    }
    if (!((slot[0] | slot[1] | slot[2]) & 0xF0u)) slot[0] = SLOT_FLOAT3_WORD0;
}

static void build_item(scene* s, const item_spec* spec, uint32_t kind)
{
    const uint32_t packed = spec->format == FORMAT_PACKED;
    const uint32_t vertices = spec->nout;
    const uint32_t header = take_words(s, HEADER_WORDS);
    const uint32_t palette = take_words(s, MATRIX_WORDS * (spec->max_bone + 1u));
    fill_palette(s, palette, spec->max_bone + 1u);
    const uint32_t bone_words = ((spec->multi ? 8u : 1u) * spec->n4 + 3u) / 4u + 1u;
    const uint32_t bones = take_words(s, bone_words);
    fill_bone_bytes(s->ring + 4ull * bones, spec->n4, spec->multi, spec->max_bone);
    const uint32_t position = take_words(s, 4u * spec->n4);
    fill_stream(s, position, spec->n4, 50.0f);
    uint32_t stream_word[3] = { 0, 0, 0 };
    for (uint32_t i = 0; packed && i < spec->streams; i++) {
        stream_word[i] = take_words(s, 4u * spec->nn);
        fill_normals(s, stream_word[i], spec->nn);
    }
    uint32_t normal_delta = 0;
    if (spec->r105 || spec->blend_count) {
        normal_delta = take_words(s, 4u * spec->nn);
        fill_normals(s, normal_delta, spec->nn);
    }
    uint32_t static_copy[3] = { 0, 0, 0 };
    for (unsigned i = 0; packed && i < 3; i++)
        if (spec->source[i] == STATIC_SOURCE) {
            static_copy[i] = take_words(s, 4u * spec->nout);
            fill_stream(s, static_copy[i], spec->nout, 4.0f);
        }

    uint32_t* h = header_of(s, header);
    h[HEADER_FORMAT] = spec->format;
    h[HEADER_FLAGS] = spec->multi | (packed || spec->blend_count ? (spec->renorm * FLAG_RENORM) | (spec->r105 * FLAG_R105) : 0u) |
                      (packed ? spec->streams << FLAG_STREAM_SHIFT : 0u);
    h[HEADER_N4] = spec->n4; h[HEADER_NN] = spec->nn; h[HEADER_N8] = spec->n8; h[HEADER_NOUT] = spec->nout;
    h[HEADER_PALETTE] = palette;
    h[HEADER_BONE_BYTES] = 4u * bones;
    h[HEADER_STREAMS] = position;
    for (uint32_t i = 0; packed && i < spec->streams; i++) h[HEADER_STREAMS + 1u + i] = stream_word[i];
    if (spec->r105 || spec->blend_count) h[HEADER_NORMAL_DELTA_STREAM] = normal_delta;
    h[13] = spec->word13;
    for (unsigned i = 0; packed && i < 3; i++) {
        h[HEADER_SOURCES + i] = (uint32_t)spec->source[i];
        if (spec->source[i] == STATIC_SOURCE) h[HEADER_STATIC_COPIES + i] = static_copy[i];
    }
    for (unsigned i = 0; i < 4; i++) { h[HEADER_SCALE + i] = random_float_bits(0.02f); h[HEADER_BIAS + i] = random_float_bits(0.5f); }
    h[HEADER_BLEND_COUNT] = spec->blend_count;
    h[HEADER_BLEND_WEIGHT] = spec->blend_weight;

    uint32_t slot[3];
    random_slots(spec->format, slot);
    begin_item(s, kind, vertices, ARENA_ROW_BYTES);
    add_job(s, header, vertices, ARENA_ROW_BYTES, slot, 0u);
}

static uint32_t noise_word13(void)
{
    uint32_t word;
    do word = rnd() ^ (rnd() << 16); while (word == EDGE_BONES_DESCRIPTOR_MAGIC);
    return word;
}

static uint32_t between(uint32_t low, uint32_t high) { return low + rnd() % (high - low + 1u); }

static item_spec random_spec(uint32_t format, uint32_t multi, uint32_t renorm, uint32_t r105, uint32_t streams, uint32_t blended)
{
    item_spec spec = { .format = format, .multi = multi, .renorm = renorm, .r105 = r105, .streams = streams };
    spec.n4 = between(1, MAX_VERTICES);
    spec.nn = between(0, spec.n4 + 4u);
    spec.n8 = between(0, spec.nn);
    spec.nout = spec.n4 + between(0, MAX_PADDING);
    spec.max_bone = between(0, MAX_BONES - 1u);
    for (unsigned i = 0; i < 3; i++) spec.source[i] = rnd() % 3 ? (int32_t)(rnd() % 5u) : STATIC_SOURCE;
    if (blended) {
        spec.blend_count = between(1, spec.nout);
        spec.blend_weight = random_float_bits(1.0f);
    }
    return spec;
}

static void add_decode_item(scene* s, uint32_t with_aux)
{
    const uint32_t vertices = between(1, 70);
    item_spec spec = random_spec(FORMAT_FLOAT3, rnd() & 1u, 0, 0, 0, 0);
    spec.nout = vertices;
    spec.n4 = vertices;
    spec.nn = 0;
    spec.n8 = 0;
    const uint32_t header = take_words(s, HEADER_WORDS);
    const uint32_t palette = take_words(s, MATRIX_WORDS * (spec.max_bone + 1u));
    fill_palette(s, palette, spec.max_bone + 1u);
    const uint32_t bones = take_words(s, ((spec.multi ? 8u : 1u) * vertices + 3u) / 4u + 1u);
    fill_bone_bytes(s->ring + 4ull * bones, vertices, spec.multi, spec.max_bone);
    const uint32_t position = take_words(s, 4u * vertices);
    fill_stream(s, position, vertices, 50.0f);
    uint32_t* h = header_of(s, header);
    h[HEADER_FORMAT] = FORMAT_FLOAT3; h[HEADER_FLAGS] = spec.multi; h[HEADER_N4] = vertices; h[HEADER_NOUT] = vertices;
    h[HEADER_PALETTE] = palette; h[HEADER_BONE_BYTES] = 4u * bones; h[HEADER_STREAMS] = position;

    uint32_t formats = 0;
    for (unsigned i = 0; i < DECODE_SLOTS; i++) formats |= (rnd() % 4 ? 1u + rnd() % 15u : 0u) << (4u * i);
    if (!formats) formats = 3u;
    const uint32_t format_stride = (formats << 8) | DECODE_ROW_BYTES;
    uint32_t aux_word = 0;
    if (with_aux) {
        const uint32_t step_words = between(1, 4), modulo = rnd() & 1u, divisor = between(1, AUX_CONTROL_MAX_ELEMENTS);
        const uint32_t phase = between(0, 5);
        const uint32_t elements = modulo ? divisor : (phase + vertices) / divisor + 1u;
        aux_word = s->job_words_used = (s->job_words_used + 3u) & ~3u;
        s->jobs[aux_word] = between(1, 15) | (between(0, 5) << AUX_SLOT_SHIFT) | (rnd() % 4u << 8) | ((step_words - 1u) << AUX_STEP_SHIFT) |
                            (modulo << AUX_MODULO_BIT) | (divisor << AUX_DIVISOR_SHIFT);
        s->jobs[aux_word + 1u] = phase;
        for (uint32_t w = 0; w < step_words * elements; w++) s->jobs[aux_word + 2u + w] = rnd() ^ (rnd() << 16);
        s->job_words_used = aux_word + 2u + step_words * elements;
    }
    const uint32_t no_slots[3] = { 0, 0, 0 };
    begin_item(s, KIND_DECODE, vertices, DECODE_ROW_BYTES);
    add_job(s, header, vertices, format_stride, no_slots, aux_word);
}

/* the pooled item the reference cannot understand: a descriptor over one run of matrices, as the pool writes it */
static void add_control_item(scene* s)
{
    item_spec spec = random_spec(FORMAT_FLOAT3, 1, 0, 0, 0, 0);
    spec.max_bone = between(1, MAX_BONES - 1u);
    spec.word13 = 0;
    const uint32_t matrices = spec.max_bone + 1u;
    const uint32_t run = take_words(s, MATRIX_WORDS * matrices);
    fill_palette(s, run, matrices);
    const uint32_t descriptor = take_words(s, EDGE_BONES_DESCRIPTOR_WORDS);
    const uint32_t rest[3] = { random_float_bits(1.0f), random_float_bits(1.0f), random_float_bits(1.0f) };
    const uint32_t words[EDGE_BONES_DESCRIPTOR_WORDS] = { EDGE_BONES_DESCRIPTOR_MAGIC, matrices, run, 0u, 0u, rest[0], rest[1], rest[2] };
    memcpy(s->ring + 4ull * descriptor, words, sizeof words);
    const uint32_t bones = take_words(s, 8u * spec.n4 / 4u + 1u);
    fill_bone_bytes(s->ring + 4ull * bones, spec.n4, 1, spec.max_bone);
    const uint32_t position = take_words(s, 4u * spec.n4);
    fill_stream(s, position, spec.n4, 50.0f);
    const uint32_t header = take_words(s, HEADER_WORDS);
    uint32_t* h = header_of(s, header);
    h[HEADER_FORMAT] = FORMAT_FLOAT3; h[HEADER_FLAGS] = FLAG_MULTI; h[HEADER_N4] = spec.n4; h[HEADER_NOUT] = spec.nout;
    h[HEADER_PALETTE] = descriptor; h[HEADER_BONE_BYTES] = 4u * bones; h[HEADER_STREAMS] = position;
    h[EDGE_BONES_HEADER_WORD] = EDGE_BONES_DESCRIPTOR_MAGIC;
    const uint32_t slot[3] = { SLOT_FLOAT3_WORD0, 0, 0 };
    begin_item(s, KIND_CONTROL, spec.nout, ARENA_ROW_BYTES);
    add_job(s, header, spec.nout, ARENA_ROW_BYTES, slot, 0u);
}

/* the work of one scene for one set number: every flag combination of both formats, the blended float3, the decode items, the control items */
static void build_scene(scene* s, int include_control)
{
    s->job_words_used = MAX_JOBS * JOB_WORDS;
    for (uint32_t multi = 0; multi < 2; multi++)
        for (uint32_t renorm = 0; renorm < 2; renorm++)
            for (uint32_t r105 = 0; r105 < 2; r105++)
                for (uint32_t streams = 0; streams < 4; streams++) {
                    const item_spec packed = random_spec(FORMAT_PACKED, multi, renorm, r105, streams, 0);
                    build_item(s, &packed, KIND_PACKED);
                }
    for (uint32_t multi = 0; multi < 2; multi++) {
        item_spec plain = random_spec(FORMAT_FLOAT3, multi, 0, 0, 0, 0);
        build_item(s, &plain, KIND_FLOAT3);
        for (uint32_t renorm = 0; renorm < 2; renorm++)
            for (uint32_t r105 = 0; r105 < 2; r105++) {
                item_spec blended = random_spec(FORMAT_FLOAT3, multi, renorm, r105, 0, 1);
                blended.r105 = 1;
                build_item(s, &blended, KIND_FLOAT3);
            }
    }
    for (unsigned i = 0; i < 6; i++) {
        item_spec spec = i & 1u ? random_spec(FORMAT_FLOAT3, rnd() & 1u, 0, 0, 0, 0) : random_spec(FORMAT_PACKED, rnd() & 1u, rnd() & 1u, rnd() & 1u, rnd() % 4u, 0);
        spec.word13 = noise_word13();
        build_item(s, &spec, KIND_NOISE13);
    }
    for (unsigned i = 0; i < 8; i++) add_decode_item(s, i & 1u);
    if (include_control)
        for (unsigned i = 0; i < 4; i++) add_control_item(s);
}

static void prefill_arena(scene* s)
{
    s->prefill_words = s->arena_bytes / 4u;
    s->prefill = malloc(4ull * s->prefill_words);
    for (uint32_t w = 0; w < s->prefill_words; w++) s->prefill[w] = rnd() ^ (rnd() << 16);
}

static void fill_lut(uint32_t* lut)
{
    for (uint32_t i = 0; i < LUT_XY_ENTRIES; i++) lut[i] = float_bits((float)((int)(i << 21) >> 21) / 1023.0f);
    for (uint32_t i = 0; i < LUT_WORDS - LUT_XY_ENTRIES; i++) lut[LUT_XY_ENTRIES + i] = float_bits((float)((int)(i << 22) >> 22) / 511.0f);
}

static VkPipeline make_pipeline(const context* c, const uint32_t* code, size_t bytes)
{
    const VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = bytes, .pCode = code };
    VkShaderModule module;
    VK_CHECK(vkCreateShaderModule(c->device, &module_info, NULL, &module));
    const VkComputePipelineCreateInfo pipeline_info = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = c->pipeline_layout,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main" } };
    VkPipeline pipeline;
    VK_CHECK(vkCreateComputePipelines(c->device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline));
    vkDestroyShaderModule(c->device, module, NULL);
    return pipeline;
}

static int create_context(context* c, VkPhysicalDevice physical)
{
    VkPhysicalDeviceVulkan12Properties p12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
    VkPhysicalDeviceProperties2 properties = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12 };
    vkGetPhysicalDeviceProperties2(physical, &properties);
    printf("device %s (%s): RTZ fp32 %d, flush-to-zero fp32 %d\n", properties.properties.deviceName, p12.driverName, (int)p12.shaderRoundingModeRTZFloat32,
           (int)p12.shaderDenormFlushToZeroFloat32);
    if (!p12.shaderRoundingModeRTZFloat32 || !p12.shaderDenormFlushToZeroFloat32) { printf("  skipped: the shaders need both\n"); return 0; }
    uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, NULL);
    VkQueueFamilyProperties family_properties[16];
    if (families > 16) families = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, family_properties);
    c->family = UINT32_MAX;
    for (uint32_t i = 0; i < families && c->family == UINT32_MAX; i++) if (family_properties[i].queueFlags & VK_QUEUE_COMPUTE_BIT) c->family = i;
    if (c->family == UINT32_MAX) return 0;
    c->physical = physical;
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = c->family, .queueCount = 1, .pQueuePriorities = &priority };
    const VkDeviceCreateInfo device = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue };
    VK_CHECK(vkCreateDevice(physical, &device, NULL, &c->device));
    vkGetDeviceQueue(c->device, c->family, 0, &c->queue);
    VkDescriptorSetLayoutBinding bindings[5];
    for (uint32_t i = 0; i < 5; i++)
        bindings[i] = (VkDescriptorSetLayoutBinding){ .binding = i, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
    const VkDescriptorSetLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 5, .pBindings = bindings };
    VK_CHECK(vkCreateDescriptorSetLayout(c->device, &layout, NULL, &c->set_layout));
    const VkPushConstantRange push = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = 8 };
    const VkPipelineLayoutCreateInfo pipeline_layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &c->set_layout,
                                                         .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
    VK_CHECK(vkCreatePipelineLayout(c->device, &pipeline_layout, NULL, &c->pipeline_layout));
    c->reference_pipeline = make_pipeline(c, k_reference_spv, sizeof k_reference_spv);
    c->candidate_pipeline = make_pipeline(c, k_candidate_spv, sizeof k_candidate_spv);
    const VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = c->family };
    VK_CHECK(vkCreateCommandPool(c->device, &pool, NULL, &c->pool));
    return 1;
}

static void destroy_context(context* c)
{
    vkDestroyCommandPool(c->device, c->pool, NULL);
    vkDestroyPipeline(c->device, c->reference_pipeline, NULL);
    vkDestroyPipeline(c->device, c->candidate_pipeline, NULL);
    vkDestroyPipelineLayout(c->device, c->pipeline_layout, NULL);
    vkDestroyDescriptorSetLayout(c->device, c->set_layout, NULL);
    vkDestroyDevice(c->device, NULL);
}

static void run_scene(const context* c, VkPipeline pipeline, const scene* s, const mapped_buffer* ring, const mapped_buffer* jobs, const mapped_buffer* groups,
                      const mapped_buffer* lut, uint32_t group_count, uint32_t* arena_out)
{
    mapped_buffer arena = make_buffer(c, 4ull * s->prefill_words);
    memcpy(arena.mapped, s->prefill, 4ull * s->prefill_words);
    const VkDescriptorPoolSize size = { .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 5 };
    const VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &size };
    VkDescriptorPool pool;
    VK_CHECK(vkCreateDescriptorPool(c->device, &pool_info, NULL, &pool));
    const VkDescriptorSetAllocateInfo set_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = pool, .descriptorSetCount = 1, .pSetLayouts = &c->set_layout };
    VkDescriptorSet set;
    VK_CHECK(vkAllocateDescriptorSets(c->device, &set_info, &set));
    const mapped_buffer* const all[5] = { ring, jobs, groups, &arena, lut };
    VkDescriptorBufferInfo infos[5];
    VkWriteDescriptorSet writes[5];
    for (uint32_t i = 0; i < 5; i++) {
        infos[i] = (VkDescriptorBufferInfo){ .buffer = all[i]->buffer, .offset = 0, .range = VK_WHOLE_SIZE };
        writes[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = i, .descriptorCount = 1,
                                           .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &infos[i] };
    }
    vkUpdateDescriptorSets(c->device, 5, writes, 0, NULL);
    const VkCommandBufferAllocateInfo command_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = c->pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer command;
    VK_CHECK(vkAllocateCommandBuffers(c->device, &command_info, &command));
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VK_CHECK(vkBeginCommandBuffer(command, &begin));
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, c->pipeline_layout, 0, 1, &set, 0, NULL);
    const uint32_t constants[2] = { 0, group_count };
    vkCmdPushConstants(command, c->pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof constants, constants);
    vkCmdDispatch(command, group_count, 1, 1);
    VK_CHECK(vkEndCommandBuffer(command));
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &command };
    VK_CHECK(vkQueueSubmit(c->queue, 1, &submit, VK_NULL_HANDLE));
    VK_CHECK(vkQueueWaitIdle(c->queue));
    memcpy(arena_out, arena.mapped, 4ull * s->prefill_words);
    vkDestroyDescriptorPool(c->device, pool, NULL);
    destroy_buffer(c, &arena);
}

typedef struct {
    uint64_t items, words_compared, words_written, words_different, items_different, items_unwritten;
} kind_tally;

static const char* const k_kind_name[KIND_COUNT] = { "float3", "packed", "decode", "noise13", "control" };

static void run_device(const context* c, uint32_t scene_sets, kind_tally tally[KIND_COUNT])
{
    for (uint32_t set_number = 0; set_number < scene_sets; set_number++) {
        scene* s = calloc(1, sizeof *s);
        s->ring = calloc(1, RING_BYTES);
        build_scene(s, 1);
        prefill_arena(s);
        mapped_buffer ring = make_buffer(c, RING_BYTES), jobs = make_buffer(c, sizeof s->jobs), groups = make_buffer(c, 4u * MAX_JOBS * 2u * 4u),
                      lut = make_buffer(c, 4u * LUT_WORDS);
        memcpy(ring.mapped, s->ring, RING_BYTES);
        memcpy(jobs.mapped, s->jobs, sizeof s->jobs);
        fill_lut(lut.mapped);
        uint32_t* group = groups.mapped;
        uint32_t group_count = 0;
        for (uint32_t job = 0; job < s->job_count; job++)
            for (uint32_t first = 0; first < s->job_vertices[job]; first += GROUP_LANES) { group[2u * group_count] = job; group[2u * group_count + 1u] = first; group_count++; }
        uint32_t* reference = malloc(4ull * s->prefill_words);
        uint32_t* candidate = malloc(4ull * s->prefill_words);
        run_scene(c, c->reference_pipeline, s, &ring, &jobs, &groups, &lut, group_count, reference);
        run_scene(c, c->candidate_pipeline, s, &ring, &jobs, &groups, &lut, group_count, candidate);
        for (uint32_t i = 0; i < s->item_count; i++) {
            const item_record* r = &s->item[i];
            kind_tally* t = &tally[r->kind];
            uint64_t different = 0, written = 0;
            for (uint32_t w = r->first_arena_word; w < r->first_arena_word + r->arena_words; w++) {
                different += reference[w] != candidate[w];
                written += candidate[w] != s->prefill[w];
            }
            t->items++; t->words_compared += r->arena_words; t->words_written += written; t->words_different += different;
            t->items_different += different != 0;
            t->items_unwritten += written == 0;
        }
        uint32_t arena_words_in_items = 0;
        for (uint32_t i = 0; i < s->item_count; i++) arena_words_in_items += s->item[i].arena_words;
        if (arena_words_in_items != s->prefill_words) { fprintf(stderr, "the items do not tile the arena\n"); exit(1); }
        free(reference); free(candidate);
        destroy_buffer(c, &ring); destroy_buffer(c, &jobs); destroy_buffer(c, &groups); destroy_buffer(c, &lut);
        free(s->prefill); free(s->ring); free(s);
    }
}

int main(int argc, char** argv)
{
    if (argc > 1) s_rng ^= (uint64_t)strtoull(argv[1], NULL, 0) * 0x9E3779B97F4A7C15ull;
    if (!s_rng) s_rng = 1;
    const uint32_t scene_sets = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : DEFAULT_SCENE_SETS;
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_2 };
    const VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance instance;
    VK_CHECK(vkCreateInstance(&instance_info, NULL, &instance));
    uint32_t count = 0;
    VK_CHECK(vkEnumeratePhysicalDevices(instance, &count, NULL));
    VkPhysicalDevice devices[16];
    if (count > 16) count = 16;
    VK_CHECK(vkEnumeratePhysicalDevices(instance, &count, devices));
    unsigned tested = 0;
    int failed = 0;
    for (uint32_t i = 0; i < count; i++) {
        context c = { 0 };
        if (!create_context(&c, devices[i])) continue;
        kind_tally tally[KIND_COUNT] = { { 0 } };
        run_device(&c, scene_sets, tally);
        destroy_context(&c);
        tested++;
        for (unsigned k = 0; k < KIND_COUNT; k++) {
            const int is_control = k == KIND_CONTROL;
            const int item_failure = is_control ? tally[k].items_different != tally[k].items : tally[k].words_different != 0;
            printf("  %-8s items %5llu  words compared %9llu  written %9llu  different %9llu  items with a difference %5llu  items nothing was written for %llu%s\n",
                   k_kind_name[k], (unsigned long long)tally[k].items, (unsigned long long)tally[k].words_compared, (unsigned long long)tally[k].words_written,
                   (unsigned long long)tally[k].words_different, (unsigned long long)tally[k].items_different, (unsigned long long)tally[k].items_unwritten,
                   item_failure ? (is_control ? "  FAIL: the control did not differ" : "  FAIL") : (is_control ? "  (control: every item differs, as it must)" : ""));
            failed |= item_failure || (!is_control && tally[k].items_unwritten);
        }
    }
    vkDestroyInstance(instance, NULL);
    if (!tested) { fprintf(stderr, "no Vulkan device with round-toward-zero and flush-to-zero fp32\n"); return NO_DEVICE_EXIT; }
    if (failed) { printf("FAILED\n"); return DIFFERENCE_EXIT; }
    printf("PASS: %u device(s), the two shaders give bit-identical arenas for every item kind\n", tested);
    return 0;
}
