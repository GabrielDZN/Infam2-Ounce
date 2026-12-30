/* Rewrites the generated VS (VPConst, binding 0) and FS (PSConstants, binding 1) to read their constants from the whole
 * uniform arena as a storage buffer (set 1), at a base row looked up per draw in a table by gl_InstanceIndex, because a
 * multi-draw has one dynamic offset for all its draws. Modules it does not fully understand are refused. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    MDI_SPIRV_OK = 0,
    MDI_SPIRV_NO_BLOCK,       /* the stage has no constants block: nothing to index */
    MDI_SPIRV_BAD_MODULE,     /* not a module this rewriter reads */
    MDI_SPIRV_BAD_BLOCK,      /* the constants block has a shape this rewriter does not know */
    MDI_SPIRV_BAD_ACCESS,     /* the block is used by something but a plain access chain */
    MDI_SPIRV_BUILTIN,        /* the stage reads the instance or vertex index */
    MDI_SPIRV_STATUS_COUNT
} mdi_spirv_status;

enum {
    MDI_OP_ENTRY = 15, MDI_OP_INT = 21, MDI_OP_FLOAT = 22, MDI_OP_VECTOR = 23, MDI_OP_MATRIX = 24,
    MDI_OP_ARRAY = 28, MDI_OP_RUNTIME_ARRAY = 29, MDI_OP_STRUCT = 30, MDI_OP_POINTER = 32,
    MDI_OP_CONSTANT = 43, MDI_OP_FUNCTION = 54, MDI_OP_VARIABLE = 59, MDI_OP_LOAD = 61, MDI_OP_STORE = 62,
    MDI_OP_ACCESS_CHAIN = 65, MDI_OP_DECORATE = 71, MDI_OP_MEMBER_DECORATE = 72, MDI_OP_IADD = 128,
    MDI_OP_LABEL = 248, MDI_OP_FIRST_TYPE = 19, MDI_OP_LAST_TYPE = 38
};
enum {
    MDI_DEC_BLOCK = 2, MDI_DEC_BUFFER_BLOCK = 3, MDI_DEC_ARRAY_STRIDE = 6, MDI_DEC_BUILTIN = 11, MDI_DEC_FLAT = 14,
    MDI_DEC_NON_WRITABLE = 24, MDI_DEC_LOCATION = 30, MDI_DEC_BINDING = 33, MDI_DEC_DESCRIPTOR_SET = 34,
    MDI_DEC_OFFSET = 35
};
enum {
    MDI_BUILTIN_VERTEX_ID = 5, MDI_BUILTIN_INSTANCE_ID = 6, MDI_BUILTIN_VERTEX_INDEX = 42, MDI_BUILTIN_INSTANCE_INDEX = 43,
    MDI_BUILTIN_BASE_VERTEX = 4424, MDI_BUILTIN_BASE_INSTANCE = 4425, MDI_BUILTIN_DRAW_INDEX = 4426
};
enum { MDI_STORAGE_INPUT = 1, MDI_STORAGE_UNIFORM = 2, MDI_STORAGE_OUTPUT = 3, MDI_STORAGE_PRIVATE = 6 };
enum {
    MDI_SET_FIRST_SET = 1, MDI_BINDING_ROWS = 0, MDI_BINDING_TABLE = 1,
    MDI_MODEL_VERTEX = 0, MDI_MODEL_FRAGMENT = 4,
    MDI_MAX_WORDS = 262144, MDI_MAX_BOUND = 1048576, MDI_MAX_MEMBERS = 8,
    MDI_ROW_BYTES = 16, MDI_TABLE_ENTRY_BYTES = 8, MDI_SPIRV_VERSION_1_0 = 0x10000, MDI_COMPONENTS_PER_LOCATION = 4,
    MDI_SPIRV_MAGIC = 0x07230203, MDI_HEADER_WORDS = 5, MDI_FIXED_EXTRA_WORDS = 400, MDI_WORDS_PER_ACCESS = 20
};

static inline const uint32_t **mdi_collect_defs(const uint32_t *words, size_t length, uint32_t bound)
{
    const uint32_t **defs = calloc(bound, sizeof *defs);
    if (!defs) return NULL;
    for (size_t i = MDI_HEADER_WORDS; i < length;) {
        const uint32_t *p = words + i;
        const unsigned n = p[0] >> 16, op = p[0] & 65535u;
        if (!n || n > length - i) { free(defs); return NULL; }
        uint32_t id = 0;
        if (op >= MDI_OP_FIRST_TYPE && op <= MDI_OP_LAST_TYPE && n >= 2) id = p[1];
        else if ((op == MDI_OP_CONSTANT || op == 44 || op == MDI_OP_VARIABLE || op == MDI_OP_FUNCTION) && n >= 3) id = p[2];
        if (id) {
            if (id >= bound || defs[id]) { free(defs); return NULL; }
            defs[id] = p;
        }
        i += n;
    }
    return defs;
}
static inline const uint32_t *mdi_def(const uint32_t **defs, uint32_t bound, uint32_t id, unsigned op)
{
    return id && id < bound && defs[id] && (defs[id][0] & 65535u) == op ? defs[id] : NULL;
}
static inline int mdi_uint_constant(const uint32_t **defs, uint32_t bound, uint32_t id, uint32_t *value)
{
    const uint32_t *c = mdi_def(defs, bound, id, MDI_OP_CONSTANT);
    if (!c || c[0] >> 16 != 4) return 0;
    const uint32_t *type = mdi_def(defs, bound, c[1], MDI_OP_INT);
    if (!type || type[2] != 32) return 0;
    *value = c[3];
    return 1;
}
static inline int mdi_is_vec4_float(const uint32_t **defs, uint32_t bound, uint32_t id)
{
    const uint32_t *v = mdi_def(defs, bound, id, MDI_OP_VECTOR);
    if (!v || v[3] != 4) return 0;
    const uint32_t *f = mdi_def(defs, bound, v[2], MDI_OP_FLOAT);
    return f && f[2] == 32;
}
static inline int mdi_find_decoration(const uint32_t *words, size_t length, uint32_t target, uint32_t decoration, uint32_t *value)
{
    for (size_t i = MDI_HEADER_WORDS; i < length;) {
        const uint32_t *p = words + i;
        const unsigned n = p[0] >> 16, op = p[0] & 65535u;
        if (!n || n > length - i) return 0;
        if (op == MDI_OP_DECORATE && n >= 3 && p[1] == target && p[2] == decoration) {
            if (value) *value = n >= 4 ? p[3] : 0;
            return 1;
        }
        i += n;
    }
    return 0;
}
static inline int mdi_find_member_decoration(const uint32_t *words, size_t length, uint32_t target, uint32_t member,
                                      uint32_t decoration, uint32_t *value)
{
    for (size_t i = MDI_HEADER_WORDS; i < length;) {
        const uint32_t *p = words + i;
        const unsigned n = p[0] >> 16, op = p[0] & 65535u;
        if (!n || n > length - i) return 0;
        if (op == MDI_OP_MEMBER_DECORATE && n >= 4 && p[1] == target && p[2] == member && p[3] == decoration) {
            if (value) *value = n >= 5 ? p[4] : 0;
            return 1;
        }
        i += n;
    }
    return 0;
}

/* Locations a value of `type` takes at an interface: arrays multiply, a matrix is its columns, a 64-bit vector of three or four
 * components takes two, a struct the sum of its members. */
static inline uint32_t mdi_location_slots(const uint32_t **defs, uint32_t bound, uint32_t type, unsigned depth)
{
    if (depth > 4) return 1;
    const uint32_t *t = mdi_def(defs, bound, type, MDI_OP_ARRAY);
    if (t) {
        uint32_t length = 1;
        mdi_uint_constant(defs, bound, t[3], &length);
        return length * mdi_location_slots(defs, bound, t[2], depth + 1);
    }
    t = mdi_def(defs, bound, type, MDI_OP_MATRIX);
    if (t) return t[3] * mdi_location_slots(defs, bound, t[2], depth + 1);
    t = mdi_def(defs, bound, type, MDI_OP_VECTOR);
    if (t) {
        const uint32_t *component = mdi_def(defs, bound, t[2], MDI_OP_FLOAT);
        return component && component[2] == 64 && t[3] > 2 ? 2u : 1u;
    }
    t = mdi_def(defs, bound, type, MDI_OP_STRUCT);
    if (t) {
        uint32_t total = 0;
        for (unsigned m = 2; m < (t[0] >> 16); m++) total += mdi_location_slots(defs, bound, t[m], depth + 1);
        return total ? total : 1u;
    }
    return 1u;
}
/* One past the highest Location any variable of `storage_class` (Input or Output) takes, from the variable's own Location or,
 * for a block, from its members'; 0 when none has one. */
static inline uint32_t mdi_spirv_location_end(const uint32_t *words, size_t length, uint32_t storage_class)
{
    if (length < 6 || length > MDI_MAX_WORDS || words[0] != MDI_SPIRV_MAGIC || !words[3] || words[3] > MDI_MAX_BOUND) return 0;
    const uint32_t bound = words[3];
    const uint32_t **defs = mdi_collect_defs(words, length, bound);
    if (!defs) return 0;
    uint32_t end = 0;
    for (size_t i = MDI_HEADER_WORDS; i < length;) {
        const uint32_t *p = words + i;
        const unsigned n = p[0] >> 16, op = p[0] & 65535u;
        if (op == MDI_OP_VARIABLE && n >= 4 && p[3] == storage_class) {
            const uint32_t *pointer = mdi_def(defs, bound, p[1], MDI_OP_POINTER);
            uint32_t at = 0;
            if (pointer && mdi_find_decoration(words, length, p[2], MDI_DEC_LOCATION, &at)) {
                const uint32_t last = at + mdi_location_slots(defs, bound, pointer[3], 0);
                if (last > end) end = last;
            } else if (pointer) {
                uint32_t block_type = pointer[3];
                const uint32_t *wrapper;
                while ((wrapper = mdi_def(defs, bound, block_type, MDI_OP_ARRAY)) != NULL) block_type = wrapper[2];
                const uint32_t *block = mdi_def(defs, bound, block_type, MDI_OP_STRUCT);
                for (unsigned m = 0; block && m + 2 < (block[0] >> 16); m++) {
                    if (!mdi_find_member_decoration(words, length, block_type, m, MDI_DEC_LOCATION, &at)) continue;
                    const uint32_t last = at + mdi_location_slots(defs, bound, block[2 + m], 0);
                    if (last > end) end = last;
                }
            }
        }
        i += n;
    }
    free(defs);
    return end;
}

/* What a draw's firstInstance, firstVertex or draw number would change: the rewritten stage uses the instance index itself. */
static inline int mdi_is_index_builtin(uint32_t builtin)
{
    return builtin == MDI_BUILTIN_VERTEX_ID || builtin == MDI_BUILTIN_VERTEX_INDEX || builtin == MDI_BUILTIN_INSTANCE_ID ||
           builtin == MDI_BUILTIN_INSTANCE_INDEX || builtin == MDI_BUILTIN_BASE_VERTEX || builtin == MDI_BUILTIN_BASE_INSTANCE ||
           builtin == MDI_BUILTIN_DRAW_INDEX;
}

typedef struct {
    uint32_t is_array[MDI_MAX_MEMBERS];
    uint32_t first_row[MDI_MAX_MEMBERS];
    uint32_t members;
} mdi_block_layout;

typedef struct {
    int is_fragment;
    uint32_t constants_binding;
    uint32_t flat_location;
    int carries_slot;          /* vertex: also writes the slot to the flat output; fragment: always reads it */
} mdi_spirv_request;

static inline uint32_t mdi_find_pointer(const uint32_t **defs, uint32_t bound, uint32_t storage_class, uint32_t pointee)
{
    for (uint32_t id = 1; id < bound; id++)
        if (defs[id] && (defs[id][0] & 65535u) == MDI_OP_POINTER && defs[id][2] == storage_class && defs[id][3] == pointee)
            return id;
    return 0;
}

/* 0 and *out set (out_length words, free() it) on success. */
static inline mdi_spirv_status mdi_rewrite_spirv(const uint32_t *words, size_t length, const mdi_spirv_request *request,
                                          uint32_t **out_words, size_t *out_length)
{
    *out_words = NULL;
    *out_length = 0;
    if (length < 6 || length > MDI_MAX_WORDS || words[0] != MDI_SPIRV_MAGIC || words[1] != MDI_SPIRV_VERSION_1_0 ||
        !words[3] || words[3] > MDI_MAX_BOUND) return MDI_SPIRV_BAD_MODULE;
    const uint32_t bound = words[3];
    const uint32_t **defs = mdi_collect_defs(words, length, bound);
    uint32_t *out = NULL;
    mdi_spirv_status status = MDI_SPIRV_BAD_MODULE;
    if (!defs) return status;

    uint32_t entry_function = 0, entries = 0, block_var = 0;
    for (size_t i = MDI_HEADER_WORDS; i < length;) {
        const uint32_t *p = words + i;
        const unsigned n = p[0] >> 16, op = p[0] & 65535u;
        if (op == MDI_OP_ENTRY) {
            if (n < 4 || p[1] != (request->is_fragment ? MDI_MODEL_FRAGMENT : MDI_MODEL_VERTEX) || ++entries != 1) goto done;
            entry_function = p[2];
        }
        if (op == MDI_OP_DECORATE && n == 4 && p[2] == MDI_DEC_BINDING && p[3] == request->constants_binding) {
            uint32_t set = 1;
            const uint32_t *var = mdi_def(defs, bound, p[1], MDI_OP_VARIABLE);
            if (var && var[3] == MDI_STORAGE_UNIFORM && mdi_find_decoration(words, length, p[1], MDI_DEC_DESCRIPTOR_SET, &set) &&
                set == 0) {
                if (block_var) goto done;
                block_var = p[1];
            }
        }
        if (!request->is_fragment && ((op == MDI_OP_DECORATE && n >= 4 && p[2] == MDI_DEC_BUILTIN && mdi_is_index_builtin(p[3])) ||
                                      (op == MDI_OP_MEMBER_DECORATE && n >= 5 && p[3] == MDI_DEC_BUILTIN && mdi_is_index_builtin(p[4])))) {
            status = MDI_SPIRV_BUILTIN;
            goto done;
        }
        i += n;
    }
    if (entries != 1) goto done;
    if (!block_var) { status = MDI_SPIRV_NO_BLOCK; goto done; }

    status = MDI_SPIRV_BAD_BLOCK;
    const uint32_t *var = mdi_def(defs, bound, block_var, MDI_OP_VARIABLE);
    const uint32_t *pointer = var ? mdi_def(defs, bound, var[1], MDI_OP_POINTER) : NULL;
    const uint32_t *block = pointer ? mdi_def(defs, bound, pointer[3], MDI_OP_STRUCT) : NULL;
    if (!block || !mdi_find_decoration(words, length, block[1], MDI_DEC_BLOCK, NULL)) goto done;
    mdi_block_layout layout;
    memset(&layout, 0, sizeof layout);
    layout.members = (block[0] >> 16) - 2u;
    if (!layout.members || layout.members > MDI_MAX_MEMBERS) goto done;
    uint32_t vec4_type = 0;
    for (uint32_t m = 0; m < layout.members; m++) {
        uint32_t offset = 0, stride = 0;
        uint32_t element = block[2 + m];
        const uint32_t *array = mdi_def(defs, bound, element, MDI_OP_ARRAY);
        if (array) {
            uint32_t count = 0;
            if (!mdi_uint_constant(defs, bound, array[3], &count) || !count ||
                !mdi_find_decoration(words, length, array[1], MDI_DEC_ARRAY_STRIDE, &stride) || stride != MDI_ROW_BYTES) goto done;
            element = array[2];
            layout.is_array[m] = 1;
        }
        if (!mdi_is_vec4_float(defs, bound, element) || (vec4_type && vec4_type != element)) goto done;
        vec4_type = element;
        if (!mdi_find_member_decoration(words, length, block[1], m, MDI_DEC_OFFSET, &offset) || offset % MDI_ROW_BYTES) goto done;
        layout.first_row[m] = offset / MDI_ROW_BYTES;
    }

    uint32_t uint_type = 0;
    for (uint32_t id = 1; id < bound; id++)
        if (defs[id] && (defs[id][0] & 65535u) == MDI_OP_INT && defs[id][2] == 32 && defs[id][3] == 0) { uint_type = id; break; }

    unsigned accesses = 0;
    int in_function = 0;
    status = MDI_SPIRV_BAD_ACCESS;
    for (size_t i = MDI_HEADER_WORDS; i < length;) {
        const uint32_t *p = words + i;
        const unsigned n = p[0] >> 16, op = p[0] & 65535u;
        if (op == MDI_OP_FUNCTION) in_function = 1;
        if (in_function) {
            for (unsigned j = 1; j < n; j++)
                if (p[j] == block_var && !(op == MDI_OP_ACCESS_CHAIN && j == 3)) goto done;
            if (op == MDI_OP_ACCESS_CHAIN && n >= 4 && p[3] == block_var && n < 5) goto done;
            if (op == MDI_OP_ACCESS_CHAIN && n >= 5 && p[3] == block_var) {
                uint32_t member = 0;
                if (!mdi_uint_constant(defs, bound, p[4], &member) || member >= layout.members ||
                    (layout.is_array[member] && n < 6)) goto done;
                accesses++;
            }
        }
        i += n;
    }
    if (!accesses) { status = MDI_SPIRV_NO_BLOCK; goto done; }

    out = malloc((length + (size_t)MDI_WORDS_PER_ACCESS * accesses + MDI_FIXED_EXTRA_WORDS) * sizeof *out);
    if (!out) { status = MDI_SPIRV_BAD_MODULE; goto done; }

    uint32_t next = bound;
    const int new_uint = !uint_type;
    if (new_uint) uint_type = next++;
    uint32_t pointer_uniform_uint = mdi_find_pointer(defs, bound, MDI_STORAGE_UNIFORM, uint_type);
    uint32_t pointer_private_uint = mdi_find_pointer(defs, bound, MDI_STORAGE_PRIVATE, uint_type);
    uint32_t pointer_input_uint = mdi_find_pointer(defs, bound, MDI_STORAGE_INPUT, uint_type);
    uint32_t pointer_output_uint = mdi_find_pointer(defs, bound, MDI_STORAGE_OUTPUT, uint_type);
    const int new_uniform_uint = !pointer_uniform_uint, new_private_uint = !pointer_private_uint;
    const int new_input_uint = !pointer_input_uint;
    const int vertex_writes_slot = !request->is_fragment && request->carries_slot;
    const int new_output_uint = vertex_writes_slot && !pointer_output_uint;
    if (new_uniform_uint) pointer_uniform_uint = next++;
    if (new_private_uint) pointer_private_uint = next++;
    if (new_input_uint) pointer_input_uint = next++;
    if (new_output_uint) pointer_output_uint = next++;
    const uint32_t rows_array = next++, rows_struct = next++, rows_pointer = next++, rows_var = next++;
    const uint32_t entry_struct = next++, entry_array = next++, table_struct = next++, table_pointer = next++, table_var = next++;
    const uint32_t base_var = next++, input_var = next++;
    const uint32_t output_var = vertex_writes_slot ? next++ : 0;
    const uint32_t zero = next++, one = next++;
    uint32_t first_row_constant[MDI_MAX_MEMBERS];
    for (uint32_t m = 0; m < layout.members; m++) first_row_constant[m] = layout.first_row[m] ? next++ : 0;

    uint32_t *q = out;
    memcpy(q, words, MDI_HEADER_WORDS * sizeof *q);
    q += MDI_HEADER_WORDS;
#define MDI_EMIT(op, ...) do { const uint32_t emit_args[] = { __VA_ARGS__ }; *q++ = ((1u + sizeof(emit_args) / 4u) << 16) | (op); \
        memcpy(q, emit_args, sizeof(emit_args)); q += sizeof(emit_args) / 4u; } while (0)
    int decorated = 0, declared = 0;
    unsigned function_state = 0;
    int entry_initialised = 0;
    for (size_t i = MDI_HEADER_WORDS; i < length;) {
        const uint32_t *p = words + i;
        const unsigned n = p[0] >> 16, op = p[0] & 65535u;
        if (!decorated && op >= MDI_OP_FIRST_TYPE && op <= MDI_OP_LAST_TYPE) {
            MDI_EMIT(MDI_OP_DECORATE, rows_array, MDI_DEC_ARRAY_STRIDE, MDI_ROW_BYTES);
            MDI_EMIT(MDI_OP_DECORATE, rows_struct, MDI_DEC_BUFFER_BLOCK);
            MDI_EMIT(MDI_OP_MEMBER_DECORATE, rows_struct, 0, MDI_DEC_OFFSET, 0);
            MDI_EMIT(MDI_OP_MEMBER_DECORATE, rows_struct, 0, MDI_DEC_NON_WRITABLE);
            MDI_EMIT(MDI_OP_DECORATE, rows_var, MDI_DEC_DESCRIPTOR_SET, MDI_SET_FIRST_SET);
            MDI_EMIT(MDI_OP_DECORATE, rows_var, MDI_DEC_BINDING, MDI_BINDING_ROWS);
            MDI_EMIT(MDI_OP_MEMBER_DECORATE, entry_struct, 0, MDI_DEC_OFFSET, 0);
            MDI_EMIT(MDI_OP_MEMBER_DECORATE, entry_struct, 1, MDI_DEC_OFFSET, 4);
            MDI_EMIT(MDI_OP_DECORATE, entry_array, MDI_DEC_ARRAY_STRIDE, MDI_TABLE_ENTRY_BYTES);
            MDI_EMIT(MDI_OP_DECORATE, table_struct, MDI_DEC_BUFFER_BLOCK);
            MDI_EMIT(MDI_OP_MEMBER_DECORATE, table_struct, 0, MDI_DEC_OFFSET, 0);
            MDI_EMIT(MDI_OP_MEMBER_DECORATE, table_struct, 0, MDI_DEC_NON_WRITABLE);
            MDI_EMIT(MDI_OP_DECORATE, table_var, MDI_DEC_DESCRIPTOR_SET, MDI_SET_FIRST_SET);
            MDI_EMIT(MDI_OP_DECORATE, table_var, MDI_DEC_BINDING, MDI_BINDING_TABLE);
            if (request->is_fragment) {
                MDI_EMIT(MDI_OP_DECORATE, input_var, MDI_DEC_LOCATION, request->flat_location);
                MDI_EMIT(MDI_OP_DECORATE, input_var, MDI_DEC_FLAT);
            } else {
                MDI_EMIT(MDI_OP_DECORATE, input_var, MDI_DEC_BUILTIN, MDI_BUILTIN_INSTANCE_INDEX);
                if (output_var) {
                    MDI_EMIT(MDI_OP_DECORATE, output_var, MDI_DEC_LOCATION, request->flat_location);
                    MDI_EMIT(MDI_OP_DECORATE, output_var, MDI_DEC_FLAT);
                }
            }
            decorated = 1;
        }
        if (!declared && op == MDI_OP_FUNCTION) {
            if (new_uint) MDI_EMIT(MDI_OP_INT, uint_type, 32, 0);
            if (new_uniform_uint) MDI_EMIT(MDI_OP_POINTER, pointer_uniform_uint, MDI_STORAGE_UNIFORM, uint_type);
            if (new_private_uint) MDI_EMIT(MDI_OP_POINTER, pointer_private_uint, MDI_STORAGE_PRIVATE, uint_type);
            if (new_input_uint) MDI_EMIT(MDI_OP_POINTER, pointer_input_uint, MDI_STORAGE_INPUT, uint_type);
            if (new_output_uint) MDI_EMIT(MDI_OP_POINTER, pointer_output_uint, MDI_STORAGE_OUTPUT, uint_type);
            MDI_EMIT(MDI_OP_RUNTIME_ARRAY, rows_array, vec4_type);
            MDI_EMIT(MDI_OP_STRUCT, rows_struct, rows_array);
            MDI_EMIT(MDI_OP_POINTER, rows_pointer, MDI_STORAGE_UNIFORM, rows_struct);
            MDI_EMIT(MDI_OP_VARIABLE, rows_pointer, rows_var, MDI_STORAGE_UNIFORM);
            MDI_EMIT(MDI_OP_STRUCT, entry_struct, uint_type, uint_type);
            MDI_EMIT(MDI_OP_RUNTIME_ARRAY, entry_array, entry_struct);
            MDI_EMIT(MDI_OP_STRUCT, table_struct, entry_array);
            MDI_EMIT(MDI_OP_POINTER, table_pointer, MDI_STORAGE_UNIFORM, table_struct);
            MDI_EMIT(MDI_OP_VARIABLE, table_pointer, table_var, MDI_STORAGE_UNIFORM);
            MDI_EMIT(MDI_OP_VARIABLE, pointer_private_uint, base_var, MDI_STORAGE_PRIVATE);
            MDI_EMIT(MDI_OP_VARIABLE, pointer_input_uint, input_var, MDI_STORAGE_INPUT);
            if (output_var) MDI_EMIT(MDI_OP_VARIABLE, pointer_output_uint, output_var, MDI_STORAGE_OUTPUT);
            MDI_EMIT(MDI_OP_CONSTANT, uint_type, zero, 0);
            MDI_EMIT(MDI_OP_CONSTANT, uint_type, one, 1);
            for (uint32_t m = 0; m < layout.members; m++)
                if (first_row_constant[m]) MDI_EMIT(MDI_OP_CONSTANT, uint_type, first_row_constant[m], layout.first_row[m]);
            declared = 1;
        }
        if (op == MDI_OP_FUNCTION) function_state = p[2] == entry_function ? 1u : 0u;
        if (function_state == 1 && op == MDI_OP_LABEL) function_state = 2;
        else if (function_state == 2 && op != MDI_OP_VARIABLE) {
            const uint32_t slot = next++, entry_pointer = next++, base = next++;
            MDI_EMIT(MDI_OP_LOAD, uint_type, slot, input_var);
            MDI_EMIT(MDI_OP_ACCESS_CHAIN, pointer_uniform_uint, entry_pointer, table_var, zero, slot, request->is_fragment ? one : zero);
            MDI_EMIT(MDI_OP_LOAD, uint_type, base, entry_pointer);
            MDI_EMIT(MDI_OP_STORE, base_var, base);
            if (output_var) MDI_EMIT(MDI_OP_STORE, output_var, slot);
            function_state = 3;
            entry_initialised = 1;
        }
        if (op == MDI_OP_ENTRY) {
            const unsigned extra = request->is_fragment ? 1u : (output_var ? 2u : 1u);
            *q++ = ((n + extra) << 16) | op;
            memcpy(q, p + 1, 4u * (n - 1u));
            q += n - 1u;
            *q++ = input_var;
            if (output_var) *q++ = output_var;
        } else if (op == MDI_OP_ACCESS_CHAIN && n >= 5 && p[3] == block_var && declared) {
            uint32_t member = 0;
            mdi_uint_constant(defs, bound, p[4], &member);
            const unsigned rest_from = layout.is_array[member] ? 6u : 5u;
            const uint32_t base = next++, summed = next++;
            MDI_EMIT(MDI_OP_LOAD, uint_type, base, base_var);
            uint32_t row = summed;
            if (layout.is_array[member]) {
                MDI_EMIT(MDI_OP_IADD, uint_type, summed, base, p[5]);
                if (first_row_constant[member]) {
                    row = next++;
                    MDI_EMIT(MDI_OP_IADD, uint_type, row, summed, first_row_constant[member]);
                }
            } else {
                MDI_EMIT(MDI_OP_IADD, uint_type, summed, base, first_row_constant[member] ? first_row_constant[member] : zero);
            }
            *q++ = ((6u + n - rest_from) << 16) | MDI_OP_ACCESS_CHAIN;
            *q++ = p[1];
            *q++ = p[2];
            *q++ = rows_var;
            *q++ = zero;
            *q++ = row;
            memcpy(q, p + rest_from, 4u * (n - rest_from));
            q += n - rest_from;
        } else {
            memcpy(q, p, 4u * n);
            q += n;
        }
        i += n;
    }
#undef MDI_EMIT
    if (!decorated || !declared || !entry_initialised) { status = MDI_SPIRV_BAD_MODULE; goto done; }
    out[3] = next;
    *out_words = out;
    *out_length = (size_t)(q - out);
    out = NULL;
    status = MDI_SPIRV_OK;
done:
    free(defs);
    free(out);
    return status;
}
