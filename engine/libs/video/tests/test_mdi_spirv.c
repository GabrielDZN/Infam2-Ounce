/* The multi-draw SPIR-V rewriter on the generated-shape test stages: what it accepts, what it refuses, and the modules it writes
 * (the written files are checked by spirv-val in test_mdi.py). Usage: test_mdi_spirv <output directory> */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../vk_mdi_spirv.h"
#include "mdi_test_spv.h"

enum { BINDING_VPCONST = 0, BINDING_PSCONST = 1, SLOT_LOCATION = 3 };

static void write_words(const char *directory, const char *name, const uint32_t *words, size_t count)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", directory, name);
    FILE *file = fopen(path, "wb");
    assert(file);
    assert(fwrite(words, 4, count, file) == count);
    fclose(file);
}

static mdi_spirv_status rewrite(const uint32_t *words, size_t length, int fragment, uint32_t binding, int carries,
                                uint32_t **out, size_t *out_length)
{
    const mdi_spirv_request request = { .is_fragment = fragment, .constants_binding = binding,
                                        .flat_location = SLOT_LOCATION, .carries_slot = carries };
    return mdi_rewrite_spirv(words, length, &request, out, out_length);
}

enum { MODULE_CAPACITY_WORDS = 256, SPIRV_BOUND_OF_LOCATION_MODULES = 32, DECORATION_INVARIANT = 18, OP_TYPE_FLOAT_32 = 32,
       OP_VARIABLE_OUTPUT = 3, ARRAY_LENGTH = 3, MATRIX_COLUMNS = 4, VARIABLE_LOCATION = 2, SPIRV_GENERATOR = 0 };

typedef struct { uint32_t words[MODULE_CAPACITY_WORDS]; size_t length; } module;

static void module_begin(module *m)
{
    const uint32_t header[5] = { MDI_SPIRV_MAGIC, MDI_SPIRV_VERSION_1_0, SPIRV_GENERATOR, SPIRV_BOUND_OF_LOCATION_MODULES, 0 };
    memcpy(m->words, header, sizeof header);
    m->length = MDI_HEADER_WORDS;
}
static void module_emit(module *m, uint32_t op, size_t operands, ...)
{
    __builtin_va_list list;
    __builtin_va_start(list, operands);
    m->words[m->length++] = (uint32_t)((operands + 1) << 16) | op;
    for (size_t i = 0; i < operands; i++) m->words[m->length++] = __builtin_va_arg(list, uint32_t);
    __builtin_va_end(list);
    assert(m->length < MODULE_CAPACITY_WORDS);
}

/* Interface locations of arrays, matrices, structs and blocks, counted the way the driver assigns them. */
static void check_location_counting(void)
{
    enum { FLOAT = 1, VEC4 = 2, UINT = 3, THREE = 4, ARRAY = 5, MATRIX = 6, STRUCT = 7, POINTER = 8, VARIABLE = 9,
           BLOCK_STRUCT = 10, BLOCK_POINTER = 11, BLOCK_VARIABLE = 12, DOUBLE = 13, DVEC3 = 14, DVEC_POINTER = 15, DVEC_VARIABLE = 16 };
    module m;
    module_begin(&m);
    module_emit(&m, MDI_OP_FLOAT, 2, FLOAT, 32);
    module_emit(&m, MDI_OP_VECTOR, 3, VEC4, FLOAT, 4);
    module_emit(&m, MDI_OP_INT, 3, UINT, 32, 0);
    module_emit(&m, MDI_OP_CONSTANT, 3, UINT, THREE, ARRAY_LENGTH);
    module_emit(&m, MDI_OP_ARRAY, 3, ARRAY, VEC4, THREE);
    module_emit(&m, MDI_OP_MATRIX, 3, MATRIX, VEC4, MATRIX_COLUMNS);
    module_emit(&m, MDI_OP_STRUCT, 4, STRUCT, VEC4, ARRAY, MATRIX);
    module_emit(&m, MDI_OP_POINTER, 3, POINTER, MDI_STORAGE_OUTPUT, STRUCT);
    module_emit(&m, MDI_OP_VARIABLE, 3, POINTER, VARIABLE, MDI_STORAGE_OUTPUT);
    module_emit(&m, MDI_OP_STRUCT, 3, BLOCK_STRUCT, VEC4, ARRAY);
    module_emit(&m, MDI_OP_POINTER, 3, BLOCK_POINTER, MDI_STORAGE_OUTPUT, BLOCK_STRUCT);
    module_emit(&m, MDI_OP_VARIABLE, 3, BLOCK_POINTER, BLOCK_VARIABLE, MDI_STORAGE_OUTPUT);
    const size_t declarations_end = m.length;
    module_emit(&m, MDI_OP_DECORATE, 3, VARIABLE, MDI_DEC_LOCATION, VARIABLE_LOCATION);
    module_emit(&m, MDI_OP_MEMBER_DECORATE, 4, BLOCK_STRUCT, 0, MDI_DEC_LOCATION, 0);
    module_emit(&m, MDI_OP_MEMBER_DECORATE, 4, BLOCK_STRUCT, 1, MDI_DEC_LOCATION, 1);
    const uint32_t struct_slots = 1 + ARRAY_LENGTH + MATRIX_COLUMNS, block_slots = 1 + ARRAY_LENGTH;
    assert(mdi_spirv_location_end(m.words, m.length, MDI_STORAGE_OUTPUT) == VARIABLE_LOCATION + struct_slots);
    assert(mdi_spirv_location_end(m.words, m.length, MDI_STORAGE_INPUT) == 0);

    module blocks_only = m;
    blocks_only.length = declarations_end;
    module_emit(&blocks_only, MDI_OP_MEMBER_DECORATE, 4, BLOCK_STRUCT, 0, MDI_DEC_LOCATION, 0);
    module_emit(&blocks_only, MDI_OP_MEMBER_DECORATE, 4, BLOCK_STRUCT, 1, MDI_DEC_LOCATION, 1);
    assert(mdi_spirv_location_end(blocks_only.words, blocks_only.length, MDI_STORAGE_OUTPUT) == block_slots);

    module doubles;
    module_begin(&doubles);
    module_emit(&doubles, MDI_OP_FLOAT, 2, DOUBLE, 64);
    module_emit(&doubles, MDI_OP_VECTOR, 3, DVEC3, DOUBLE, 3);
    module_emit(&doubles, MDI_OP_POINTER, 3, DVEC_POINTER, MDI_STORAGE_OUTPUT, DVEC3);
    module_emit(&doubles, MDI_OP_VARIABLE, 3, DVEC_POINTER, DVEC_VARIABLE, MDI_STORAGE_OUTPUT);
    module_emit(&doubles, MDI_OP_DECORATE, 3, DVEC_VARIABLE, MDI_DEC_LOCATION, 0);
    assert(mdi_spirv_location_end(doubles.words, doubles.length, MDI_STORAGE_OUTPUT) == 2);
}

/* The index of an access chain on the constants block, removed: the rewriter must refuse what it cannot place a row for. */
static size_t drop_first_block_index(const uint32_t *words, size_t length, uint32_t binding, uint32_t *out)
{
    uint32_t block_variable = 0;
    for (size_t i = MDI_HEADER_WORDS; i < length; i += words[i] >> 16)
        if ((words[i] & 65535u) == MDI_OP_DECORATE && words[i + 2] == MDI_DEC_BINDING && words[i + 3] == binding) block_variable = words[i + 1];
    assert(block_variable);
    for (size_t i = MDI_HEADER_WORDS; i < length; i += words[i] >> 16) {
        const unsigned n = words[i] >> 16;
        if ((words[i] & 65535u) != MDI_OP_ACCESS_CHAIN || n < 5 || words[i + 3] != block_variable) continue;
        memcpy(out, words, i * 4);
        out[i] = (uint32_t)((n - 1) << 16) | MDI_OP_ACCESS_CHAIN;
        memcpy(out + i + 1, words + i + 1, 3 * 4);
        memcpy(out + i + 4, words + i + 5, (length - i - 5) * 4);
        return length - 1;
    }
    assert(!"no access chain on the constants block");
    return 0;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    check_location_counting();
    const size_t vs_length = sizeof k_mdi_test_vs_spv / 4, ps_length = sizeof k_mdi_test_ps_spv / 4,
                 plain_length = sizeof k_mdi_test_ps_plain_spv / 4;
    uint32_t *out = NULL;
    size_t out_length = 0;

    assert(mdi_spirv_location_end(k_mdi_test_vs_spv, vs_length, MDI_STORAGE_OUTPUT) == 2);
    assert(mdi_spirv_location_end(k_mdi_test_ps_spv, ps_length, MDI_STORAGE_INPUT) == 2);

    assert(rewrite(k_mdi_test_vs_spv, vs_length, 0, BINDING_VPCONST, 1, &out, &out_length) == MDI_SPIRV_OK);
    assert(out && out_length > vs_length);
    write_words(argv[1], "vs_slot.spv", out, out_length);
    free(out);
    assert(rewrite(k_mdi_test_vs_spv, vs_length, 0, BINDING_VPCONST, 0, &out, &out_length) == MDI_SPIRV_OK);
    write_words(argv[1], "vs_plain_fs.spv", out, out_length);
    free(out);
    assert(rewrite(k_mdi_test_ps_spv, ps_length, 1, BINDING_PSCONST, 1, &out, &out_length) == MDI_SPIRV_OK);
    write_words(argv[1], "ps_slot.spv", out, out_length);
    free(out);

    assert(rewrite(k_mdi_test_ps_plain_spv, plain_length, 1, BINDING_PSCONST, 1, &out, &out_length) == MDI_SPIRV_NO_BLOCK);
    assert(!out && !out_length);
    assert(rewrite(k_mdi_test_ps_odd_spv, sizeof k_mdi_test_ps_odd_spv / 4, 1, BINDING_PSCONST, 1, &out, &out_length) == MDI_SPIRV_BAD_BLOCK);
    assert(rewrite(k_mdi_test_vs_spv, vs_length, 0, BINDING_PSCONST, 1, &out, &out_length) == MDI_SPIRV_NO_BLOCK);
    assert(rewrite(k_mdi_test_vs_spv, vs_length, 1, BINDING_VPCONST, 1, &out, &out_length) == MDI_SPIRV_BAD_MODULE);
    assert(rewrite(k_mdi_test_vs_spv, 5, 0, BINDING_VPCONST, 1, &out, &out_length) == MDI_SPIRV_BAD_MODULE);

    uint32_t *edited = malloc((vs_length + 8) * 4);
    assert(edited);
    memcpy(edited, k_mdi_test_vs_spv, vs_length * 4);
    edited[1] = 0x10300;
    assert(rewrite(edited, vs_length, 0, BINDING_VPCONST, 1, &out, &out_length) == MDI_SPIRV_BAD_MODULE);
    memcpy(edited, k_mdi_test_vs_spv, vs_length * 4);
    const uint32_t instance_index[4] = { (4u << 16) | MDI_OP_DECORATE, 1u, MDI_DEC_BUILTIN, MDI_BUILTIN_INSTANCE_INDEX };
    memcpy(edited + vs_length, instance_index, sizeof instance_index);
    assert(rewrite(edited, vs_length + 4, 0, BINDING_VPCONST, 1, &out, &out_length) == MDI_SPIRV_BUILTIN);
    const uint32_t vertex_index[4] = { (4u << 16) | MDI_OP_DECORATE, 1u, MDI_DEC_BUILTIN, MDI_BUILTIN_VERTEX_INDEX };
    memcpy(edited + vs_length, vertex_index, sizeof vertex_index);
    assert(rewrite(edited, vs_length + 4, 0, BINDING_VPCONST, 1, &out, &out_length) == MDI_SPIRV_BUILTIN);
    static const uint32_t refused_builtins[] = { MDI_BUILTIN_BASE_VERTEX, MDI_BUILTIN_BASE_INSTANCE, MDI_BUILTIN_DRAW_INDEX,
                                                 MDI_BUILTIN_VERTEX_ID, MDI_BUILTIN_INSTANCE_ID };
    for (size_t b = 0; b < sizeof refused_builtins / sizeof *refused_builtins; b++) {
        const uint32_t decoration[4] = { (4u << 16) | MDI_OP_DECORATE, 1u, MDI_DEC_BUILTIN, refused_builtins[b] };
        memcpy(edited + vs_length, decoration, sizeof decoration);
        assert(rewrite(edited, vs_length + 4, 0, BINDING_VPCONST, 1, &out, &out_length) == MDI_SPIRV_BUILTIN);
        const uint32_t member[5] = { (5u << 16) | MDI_OP_MEMBER_DECORATE, 1u, 0u, MDI_DEC_BUILTIN, refused_builtins[b] };
        memcpy(edited + vs_length, member, sizeof member);
        assert(rewrite(edited, vs_length + 5, 0, BINDING_VPCONST, 1, &out, &out_length) == MDI_SPIRV_BUILTIN);
    }
    free(edited);

    uint32_t *indexless = malloc(vs_length * 4);
    assert(indexless);
    const size_t indexless_length = drop_first_block_index(k_mdi_test_vs_spv, vs_length, BINDING_VPCONST, indexless);
    assert(rewrite(indexless, indexless_length, 0, BINDING_VPCONST, 1, &out, &out_length) == MDI_SPIRV_BAD_ACCESS);
    assert(!out && !out_length);
    free(indexless);
    uint32_t *indexless_ps = malloc(ps_length * 4);
    assert(indexless_ps);
    const size_t indexless_ps_length = drop_first_block_index(k_mdi_test_ps_spv, ps_length, BINDING_PSCONST, indexless_ps);
    assert(rewrite(indexless_ps, indexless_ps_length, 1, BINDING_PSCONST, 1, &out, &out_length) == MDI_SPIRV_BAD_ACCESS);
    free(indexless_ps);

    uint32_t *invariant = malloc((vs_length + 4) * 4);
    assert(invariant);
    size_t first_decoration = MDI_HEADER_WORDS;
    while ((k_mdi_test_vs_spv[first_decoration] & 65535u) != MDI_OP_DECORATE) first_decoration += k_mdi_test_vs_spv[first_decoration] >> 16;
    memcpy(invariant, k_mdi_test_vs_spv, first_decoration * 4);
    const uint32_t invariant_position[3] = { (3u << 16) | MDI_OP_DECORATE, k_mdi_test_vs_spv[first_decoration + 1], DECORATION_INVARIANT };
    memcpy(invariant + first_decoration, invariant_position, sizeof invariant_position);
    memcpy(invariant + first_decoration + 3, k_mdi_test_vs_spv + first_decoration, (vs_length - first_decoration) * 4);
    assert(rewrite(invariant, vs_length + 3, 0, BINDING_VPCONST, 1, &out, &out_length) == MDI_SPIRV_OK);
    unsigned invariant_decorations = 0;
    for (size_t i = MDI_HEADER_WORDS; i < out_length; i += out[i] >> 16)
        invariant_decorations += (out[i] & 65535u) == MDI_OP_DECORATE && out[i + 2] == DECORATION_INVARIANT;
    assert(invariant_decorations == 1);
    free(out);
    free(invariant);
    puts("MDI_SPIRV_OK");
    return 0;
}
