/* edge223_cmd.h -- native recorder of the vertex-format part of the Edge geometry job's command block (image 223, lifted function 0x6A40).
 *
 * Every segment of the job writes, ahead of the draw methods, one pair of RSX methods per vertex attribute into the command buffer in local
 * store: SET_VERTEX_DATA_ARRAY_FORMAT (0x1740 + 4 * attribute) and SET_VERTEX_DATA_ARRAY_OFFSET (0x1680 + 4 * attribute). The lifted function
 * 0x6A40 builds those quadwords one attribute at a time through 0x6528 (a register round trip through the context, a dispatch and a
 * read-modify-write of two local-store lines per attribute). This header computes the same quadwords from the same inputs in one pass.
 *
 *   PS3_EDGE_CMD_NATIVE   0 (default) the lifted function runs.
 *                         1 the native builder runs in place of the call out; a call it cannot take exactly is declined and the lifted function runs.
 *                         2 a check run: the lifted function runs and the builder, on the state before the call, predicts what it writes (the
 *                           command quadwords, the cursor of the command stream, the spilled registers, the registers it returns); a count of
 *                           differences is kept (it must stay 0) and the first few are logged. Nothing is written by the builder in this mode.
 *
 * What the builder reproduces (all of it is visible to the rest of the driver or to the job loop afterwards):
 *   - the nine register spills of the callee's prologue below the stack pointer of the caller (and the one at sp + 0x10),
 *   - the 16 bytes per attribute at the cursor of the command stream, in the byte order of the local store,
 *   - the cursor word of the command stream state (state + 8), advanced by 16 per attribute,
 *   - r0, r1 and r80..r86 as the callee's epilogue restores them (the builder leaves them alone, which is the same).
 * Registers r2..r79 are scratch of the callee and not read by the caller afterwards (the call-site proof of edge223_rest/gen/callsites.py; the
 * driver reloads r2 after the call, but its next use of r2 is a definition); the host job replay poisons them to prove it.
 *
 * The format byte of the record (byte 4 of its first quadword) selects what the callee emits: 0..4 go through a jump table (five attribute
 * layouts of fixed shape; the strides come from a second table read by 0x83C8) and anything above 4 walks the attribute list the record
 * points at (one pair of methods per entry). Both forms are built here. The captured entry states of the differential test (test/test_k223.c)
 * carry the table layouts, the job replays (6,003 recorded jobs, and samples of two more recording sets) carry attribute lists. The five
 * layouts were read off the lifted function (a probe on a captured local store) and are checked against it by the differential tests.
 *
 * Declined (the lifted function runs): a call whose jump table or stride table in local store does not hold the words the lifted module
 * dispatches on, a record that names a custom stride function or a custom builder (list form), a command stream or stack pointer that is
 * not quadword aligned, a cursor that is outside the local store or whose 16-byte writes would reach it, an attribute list with more than
 * EDGE_CMD_MAX_EMITS entries, and any call whose writes or reads overlap each other (so that the lifted code's order of reads and writes
 * could matter). */
#ifndef EDGE223_CMD_H
#define EDGE223_CMD_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { EDGE_CMD_OFF = 0, EDGE_CMD_NATIVE = 1, EDGE_CMD_CHECK = 2, EDGE_CMD_UNSET = -1 };

#define EDGE_CMD_LS_SIZE 0x40000u
#define EDGE_CMD_LS_MASK (EDGE_CMD_LS_SIZE - 1u)
#define EDGE_CMD_QUAD_MASK (EDGE_CMD_LS_MASK & ~15u)
#define EDGE_CMD_QUAD_BYTES 16u
#define EDGE_CMD_WORD_BYTES 4u
#define EDGE_CMD_MAX_EMITS 32u
#define EDGE_CMD_SAVED_REGISTERS 7u
#define EDGE_CMD_FIRST_SAVED_REGISTER 80u

#define EDGE_CMD_FORMAT_METHOD_BASE 0x1740u
#define EDGE_CMD_OFFSET_METHOD_BASE 0x1680u
#define EDGE_CMD_ONE_ARGUMENT_HEADER 0x00040000u
#define EDGE_CMD_LOCATION_FLAG_SHIFT 31u
#define EDGE_CMD_STRIDE_SHIFT 8u
#define EDGE_CMD_COMPONENTS_SHIFT 4u
#define EDGE_CMD_METHOD_STEP_SHIFT 2u

#define EDGE_CMD_RECORD_FORMAT_BYTE 4u
#define EDGE_CMD_RECORD_STRIDE_FUNCTION_QUAD 0xA0u
#define EDGE_CMD_RECORD_STRIDE_FUNCTION_WORD 0u
#define EDGE_CMD_RECORD_BUILDER_WORD 2u
#define EDGE_CMD_RECORD_LIST_QUAD 0x80u
#define EDGE_CMD_RECORD_LIST_WORD 3u
#define EDGE_CMD_RING_OFFSET_WORD 1u
#define EDGE_CMD_RING_FLAG_WORD 2u
#define EDGE_CMD_STATE_CURSOR_BYTE 8u

#define EDGE_CMD_LIST_COUNT_BYTE 0u
#define EDGE_CMD_LIST_STRIDE_BYTE 1u
#define EDGE_CMD_LIST_ENTRY_BYTES 8u
#define EDGE_CMD_ENTRY_OFFSET_BYTE 8u
#define EDGE_CMD_ENTRY_TYPE_BYTE 9u
#define EDGE_CMD_ENTRY_COMPONENTS_BYTE 10u
#define EDGE_CMD_ENTRY_ATTRIBUTE_BYTE 13u

#define EDGE_CMD_TABLE_FORMATS 5u
#define EDGE_CMD_JUMP_TABLE_ADDRESS 0x6ACCu
#define EDGE_CMD_STRIDE_TABLE_ADDRESS 0x83ECu
#define EDGE_CMD_SPILL_BELOW_BYTES 0x90u
#define EDGE_CMD_SPILL_ABOVE_BYTES 0x20u

#define EDGE_CMD_REPORT_INTERVAL_NS 10000000000ull
#define EDGE_CMD_REPORT_CALL_MASK 0xFFu
#define EDGE_CMD_MISMATCH_LOG_LIMIT 8u
#define EDGE_CMD_SLOTS 64u
#define EDGE_CMD_LIST_VARIANTS 4u
#define EDGE_CMD_VARIANTS (EDGE_CMD_TABLE_FORMATS + EDGE_CMD_LIST_VARIANTS)

typedef enum {
    EDGE_CMD_OK = 0,
    EDGE_CMD_DECLINE_ALIGNMENT,
    EDGE_CMD_DECLINE_TABLES,
    EDGE_CMD_DECLINE_CUSTOM_STRIDE,
    EDGE_CMD_DECLINE_CUSTOM_BUILDER,
    EDGE_CMD_DECLINE_TOO_MANY,
    EDGE_CMD_DECLINE_CURSOR_RANGE,
    EDGE_CMD_DECLINE_OVERLAP,
    EDGE_CMD_DECLINE_REASONS
} edge_cmd_status;

static const char* const kEdgeCmdDeclineNames[EDGE_CMD_DECLINE_REASONS] = {
    "none", "alignment", "tables", "custom stride", "custom builder", "too many attributes", "cursor range", "overlap"
};

typedef struct {
    u128 r0, r1;
    uint32_t r3, r4, r5;
    u128 saved[EDGE_CMD_SAVED_REGISTERS];
} edge_cmd_args;

typedef struct {
    uint32_t variant;
    uint32_t format;
    uint32_t count;
    uint32_t cursor;
    uint32_t state_cursor_address;
    uint32_t words[EDGE_CMD_MAX_EMITS][4];
} edge_cmd_plan;

typedef struct {
    unsigned long long calls, native, checked, mismatched;
    unsigned long long declined[EDGE_CMD_DECLINE_REASONS];
    unsigned long long variant[EDGE_CMD_VARIANTS];
} __attribute__((aligned(128))) edge_cmd_stat;

static int s_edge_cmd_mode = EDGE_CMD_UNSET;
static edge_cmd_stat s_edge_cmd_stat[EDGE_CMD_SLOTS];
static int s_edge_cmd_slots_used;
static unsigned s_edge_cmd_mismatch_logged;
static _Thread_local int t_edge_cmd_slot = -1;
static _Thread_local unsigned long long t_edge_cmd_next_report_ns;
static _Thread_local int t_edge_cmd_check_pending;
static _Thread_local edge_cmd_plan t_edge_cmd_plan;
static _Thread_local edge_cmd_args t_edge_cmd_args;

#define EDGE_CMD_BUMP(counter) __atomic_store_n(&(counter), __atomic_load_n(&(counter), __ATOMIC_RELAXED) + 1u, __ATOMIC_RELAXED)

static inline int edge_cmd_mode_fast(void) { return __atomic_load_n(&s_edge_cmd_mode, __ATOMIC_RELAXED); }

static inline uint32_t edge_cmd_quad_of(uint32_t address) { return address & EDGE_CMD_QUAD_MASK; }

static inline uint32_t edge_cmd_byte(const uint8_t* ls, uint32_t address) { return ls[address & EDGE_CMD_LS_MASK]; }

static inline uint32_t edge_cmd_word_at(const uint8_t* ls, uint32_t address)
{
    const uint8_t* p = ls + (address & EDGE_CMD_LS_MASK);
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline uint32_t edge_cmd_word(const uint8_t* ls, uint32_t quad_address, uint32_t word_index)
{
    return edge_cmd_word_at(ls, edge_cmd_quad_of(quad_address) + word_index * EDGE_CMD_WORD_BYTES);
}

static inline void edge_cmd_store_word(uint8_t* p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

typedef struct {
    uint32_t begin;
    uint32_t end;
} edge_cmd_range;

static inline int edge_cmd_ranges_meet(edge_cmd_range a, edge_cmd_range b) { return a.begin < b.end && b.begin < a.end; }

static inline edge_cmd_range edge_cmd_quad_range(uint32_t address)
{
    const uint32_t begin = edge_cmd_quad_of(address);
    return (edge_cmd_range){ begin, begin + EDGE_CMD_QUAD_BYTES };
}

typedef struct {
    uint8_t attribute;
    uint8_t components;
    uint8_t type;
    uint8_t offset;
} edge_cmd_table_entry;

typedef struct {
    uint8_t stride;
    uint8_t count;
    const edge_cmd_table_entry* entries;
} edge_cmd_table_format;

static const edge_cmd_table_entry kEdgeCmdFormatZero[] = { { 0, 3, 2, 0 } };
static const edge_cmd_table_entry kEdgeCmdFormatOne[] = { { 0, 3, 2, 0 }, { 2, 1, 6, 12 }, { 14, 1, 6, 16 } };
static const edge_cmd_table_entry kEdgeCmdFormatTwo[] = { { 0, 3, 2, 0 }, { 2, 1, 6, 12 }, { 14, 4, 1, 16 } };
static const edge_cmd_table_entry kEdgeCmdFormatThree[] = { { 0, 3, 2, 0 }, { 2, 1, 6, 12 }, { 14, 1, 6, 16 }, { 15, 1, 6, 20 } };
static const edge_cmd_table_format kEdgeCmdTableFormats[EDGE_CMD_TABLE_FORMATS] = {
    { 12, 1, kEdgeCmdFormatZero }, { 20, 3, kEdgeCmdFormatOne }, { 24, 3, kEdgeCmdFormatTwo }, { 24, 4, kEdgeCmdFormatThree }, { 0, 0, NULL }
};

/* The words of the two tables the lifted code dispatches on (the layout selector of 0x6A40 and the stride selector of 0x83C8): code addresses of
 * the five layouts. The builder takes a table format only while local store holds exactly these. */
static const uint32_t kEdgeCmdJumpTableWords[EDGE_CMD_TABLE_FORMATS] = { 0x6DDC, 0x6CC4, 0x6C20, 0x6D3C, 0x6BF4 };
static const uint32_t kEdgeCmdStrideTableWords[EDGE_CMD_TABLE_FORMATS] = { 0x844C, 0x8444, 0x843C, 0x843C, 0x8434 };

static int edge_cmd_tables_hold_expected_words(const uint8_t* ls)
{
    for (uint32_t i = 0; i < EDGE_CMD_TABLE_FORMATS; i++)
        if (edge_cmd_word_at(ls, EDGE_CMD_JUMP_TABLE_ADDRESS + i * EDGE_CMD_WORD_BYTES) != kEdgeCmdJumpTableWords[i] ||
            edge_cmd_word_at(ls, EDGE_CMD_STRIDE_TABLE_ADDRESS + i * EDGE_CMD_WORD_BYTES) != kEdgeCmdStrideTableWords[i])
            return 0;
    return 1;
}

static void edge_cmd_set_entry_words(edge_cmd_plan* plan, uint32_t slot, uint32_t attribute, uint32_t stride, uint32_t components,
                                     uint32_t type, uint32_t ring_offset, uint32_t location_flag)
{
    const uint32_t method_step = (attribute & 0xFFu) << EDGE_CMD_METHOD_STEP_SHIFT;
    plan->words[slot][0] = EDGE_CMD_ONE_ARGUMENT_HEADER | (method_step + EDGE_CMD_FORMAT_METHOD_BASE);
    plan->words[slot][1] = ((stride & 0xFFu) << EDGE_CMD_STRIDE_SHIFT) | ((components & 0xFFu) << EDGE_CMD_COMPONENTS_SHIFT) | (type & 0xFFu);
    plan->words[slot][2] = EDGE_CMD_ONE_ARGUMENT_HEADER | (method_step + EDGE_CMD_OFFSET_METHOD_BASE);
    plan->words[slot][3] = ring_offset | (location_flag << EDGE_CMD_LOCATION_FLAG_SHIFT);
}

/* The quadwords the lifted function would write, from the local store before the call; EDGE_CMD_OK when the builder can take the call exactly. */
static edge_cmd_status edge_cmd_plan_build(const uint8_t* ls, const edge_cmd_args* args, edge_cmd_plan* plan)
{
    const uint32_t stack = args->r1._u32[0], record = args->r3, state = args->r4, ring = args->r5;
    if ((stack | state) & (EDGE_CMD_QUAD_BYTES - 1u)) return EDGE_CMD_DECLINE_ALIGNMENT;
    if (stack < EDGE_CMD_SPILL_BELOW_BYTES || stack + EDGE_CMD_SPILL_ABOVE_BYTES > EDGE_CMD_LS_SIZE) return EDGE_CMD_DECLINE_ALIGNMENT;
    const uint32_t format = edge_cmd_byte(ls, edge_cmd_quad_of(record) + EDGE_CMD_RECORD_FORMAT_BYTE);
    const uint32_t ring_offset = edge_cmd_word(ls, ring, EDGE_CMD_RING_OFFSET_WORD);
    const uint32_t location_flag = edge_cmd_word(ls, ring, EDGE_CMD_RING_FLAG_WORD) & 1u;
    const uint32_t state_cursor_address = edge_cmd_quad_of(state) + EDGE_CMD_STATE_CURSOR_BYTE;
    plan->cursor = edge_cmd_word_at(ls, state_cursor_address);
    plan->state_cursor_address = state_cursor_address;
    plan->count = 0;
    plan->format = format;
    edge_cmd_range read_set[8] = { edge_cmd_quad_range(record), edge_cmd_quad_range(ring), edge_cmd_quad_range(state) };
    uint32_t read_ranges = 3;
    if (format < EDGE_CMD_TABLE_FORMATS) {
        if (!edge_cmd_tables_hold_expected_words(ls)) return EDGE_CMD_DECLINE_TABLES;
        read_set[read_ranges++] = (edge_cmd_range){ EDGE_CMD_JUMP_TABLE_ADDRESS, EDGE_CMD_JUMP_TABLE_ADDRESS + EDGE_CMD_TABLE_FORMATS * EDGE_CMD_WORD_BYTES };
        read_set[read_ranges++] = (edge_cmd_range){ EDGE_CMD_STRIDE_TABLE_ADDRESS, EDGE_CMD_STRIDE_TABLE_ADDRESS + EDGE_CMD_TABLE_FORMATS * EDGE_CMD_WORD_BYTES };
        const edge_cmd_table_format* layout = &kEdgeCmdTableFormats[format];
        for (uint32_t i = 0; i < layout->count; i++) {
            const edge_cmd_table_entry* entry = &layout->entries[i];
            edge_cmd_set_entry_words(plan, i, entry->attribute, layout->stride, entry->components, entry->type, ring_offset + entry->offset, location_flag);
        }
        plan->count = layout->count;
        plan->variant = format;
    } else {
        const uint32_t stride_quad = record + EDGE_CMD_RECORD_STRIDE_FUNCTION_QUAD;
        if (edge_cmd_word(ls, stride_quad, EDGE_CMD_RECORD_STRIDE_FUNCTION_WORD) != 0) return EDGE_CMD_DECLINE_CUSTOM_STRIDE;
        if (edge_cmd_word(ls, stride_quad, EDGE_CMD_RECORD_BUILDER_WORD) != 0) return EDGE_CMD_DECLINE_CUSTOM_BUILDER;
        read_set[read_ranges++] = edge_cmd_quad_range(stride_quad);
        const uint32_t list_quad = record + EDGE_CMD_RECORD_LIST_QUAD;
        read_set[read_ranges++] = edge_cmd_quad_range(list_quad);
        const uint32_t list = edge_cmd_word(ls, list_quad, EDGE_CMD_RECORD_LIST_WORD);
        uint32_t entries = 0;
        if (list != 0) {
            const uint32_t header = edge_cmd_quad_of(list);
            entries = edge_cmd_byte(ls, header + EDGE_CMD_LIST_COUNT_BYTE);
            if (entries > EDGE_CMD_MAX_EMITS) return EDGE_CMD_DECLINE_TOO_MANY;
            const uint32_t stride = edge_cmd_byte(ls, header + EDGE_CMD_LIST_STRIDE_BYTE);
            for (uint32_t i = 0; i < entries; i++) {
                const uint32_t entry = list + i * EDGE_CMD_LIST_ENTRY_BYTES;
                edge_cmd_set_entry_words(plan, i, edge_cmd_byte(ls, entry + EDGE_CMD_ENTRY_ATTRIBUTE_BYTE), stride,
                                         edge_cmd_byte(ls, entry + EDGE_CMD_ENTRY_COMPONENTS_BYTE), edge_cmd_byte(ls, entry + EDGE_CMD_ENTRY_TYPE_BYTE),
                                         ring_offset + edge_cmd_byte(ls, entry + EDGE_CMD_ENTRY_OFFSET_BYTE), location_flag);
            }
            read_set[read_ranges++] = (edge_cmd_range){ header, list + entries * EDGE_CMD_LIST_ENTRY_BYTES + EDGE_CMD_QUAD_BYTES + EDGE_CMD_QUAD_BYTES };
        }
        plan->count = entries;
        plan->variant = EDGE_CMD_TABLE_FORMATS + (entries < EDGE_CMD_LIST_VARIANTS ? (entries ? entries - 1u : 0u) : EDGE_CMD_LIST_VARIANTS - 1u);
    }
    const edge_cmd_range spilled = { stack - EDGE_CMD_SPILL_BELOW_BYTES, stack + EDGE_CMD_SPILL_ABOVE_BYTES };
    for (uint32_t i = 0; i < read_ranges; i++)
        if (edge_cmd_ranges_meet(spilled, read_set[i])) return EDGE_CMD_DECLINE_OVERLAP;
    if (plan->count == 0) return EDGE_CMD_OK;
    const uint32_t bytes = plan->count * EDGE_CMD_QUAD_BYTES;
    if (plan->cursor >= EDGE_CMD_LS_SIZE || plan->cursor + bytes + EDGE_CMD_QUAD_BYTES > EDGE_CMD_LS_SIZE) return EDGE_CMD_DECLINE_CURSOR_RANGE;
    const edge_cmd_range written = { edge_cmd_quad_of(plan->cursor), edge_cmd_quad_of(plan->cursor + bytes) + EDGE_CMD_QUAD_BYTES };
    if (edge_cmd_ranges_meet(written, spilled)) return EDGE_CMD_DECLINE_OVERLAP;
    for (uint32_t i = 0; i < read_ranges; i++)
        if (edge_cmd_ranges_meet(written, read_set[i])) return EDGE_CMD_DECLINE_OVERLAP;
    return EDGE_CMD_OK;
}

/* The callee's prologue spills, in its order: r80..r85, r0 (above the stack pointer), r86, and the caller's stack pointer. */
static inline void edge_cmd_write_spills(spu_context* ctx, const edge_cmd_args* args)
{
    const uint32_t sp = args->r1._u32[0];
    spu_ls_write128(ctx, sp - 0x10u, args->saved[0]);
    spu_ls_write128(ctx, sp - 0x20u, args->saved[1]);
    spu_ls_write128(ctx, sp - 0x30u, args->saved[2]);
    spu_ls_write128(ctx, sp - 0x40u, args->saved[3]);
    spu_ls_write128(ctx, sp - 0x50u, args->saved[4]);
    spu_ls_write128(ctx, sp - 0x60u, args->saved[5]);
    spu_ls_write128(ctx, sp + 0x10u, args->r0);
    spu_ls_write128(ctx, sp - 0x70u, args->saved[6]);
    spu_ls_write128(ctx, sp - 0x90u, args->r1);
}

static void edge_cmd_apply(spu_context* ctx, const edge_cmd_args* args, const edge_cmd_plan* plan)
{
    uint8_t* ls = SPU_LS_BASE(ctx);
    edge_cmd_write_spills(ctx, args);
    for (uint32_t i = 0; i < plan->count; i++) {
        uint8_t* p = ls + plan->cursor + i * EDGE_CMD_QUAD_BYTES;
        for (uint32_t w = 0; w < 4; w++) edge_cmd_store_word(p + w * EDGE_CMD_WORD_BYTES, plan->words[i][w]);
    }
    if (plan->count) edge_cmd_store_word(ls + plan->state_cursor_address, plan->cursor + plan->count * EDGE_CMD_QUAD_BYTES);
}

static unsigned long long edge_cmd_now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long long)t.tv_sec * 1000000000ull + (unsigned long long)t.tv_nsec;
}

static const char* edge_cmd_mode_name(int mode)
{
    return mode == EDGE_CMD_CHECK ? "check run against the lifted code" : mode == EDGE_CMD_NATIVE ? "native builder on" : "off (lifted code)";
}

static void edge_cmd_print_stat(const char* who, const edge_cmd_stat* s, int mode)
{
    unsigned long long declined = 0;
    for (unsigned r = 1; r < EDGE_CMD_DECLINE_REASONS; r++) declined += s->declined[r];
    fprintf(stderr, "[edge-cmd] %s: mode %d, calls %llu, native %llu, declined %llu (", who, mode, s->calls, s->native, declined);
    for (unsigned r = 1; r < EDGE_CMD_DECLINE_REASONS; r++) fprintf(stderr, "%s%s %llu", r > 1 ? ", " : "", kEdgeCmdDeclineNames[r], s->declined[r]);
    fprintf(stderr, "), table formats 0/1/2/3/4 %llu/%llu/%llu/%llu/%llu, attribute lists of 0-1/2/3/4+ entries %llu/%llu/%llu/%llu", s->variant[0], s->variant[1],
            s->variant[2], s->variant[3], s->variant[4], s->variant[5], s->variant[6], s->variant[7], s->variant[8]);
    if (mode == EDGE_CMD_CHECK) fprintf(stderr, ", checked %llu, differ %llu", s->checked, s->mismatched);
    fputc('\n', stderr);
}

static void edge_cmd_init_mode(void)
{
    const char* all = getenv("PS3_NATIVE_EDGE");
    const char* e = getenv("PS3_EDGE_CMD_NATIVE");
    int mode = e && e[0] ? (e[0] == '2' ? EDGE_CMD_CHECK : e[0] != '0' ? EDGE_CMD_NATIVE : EDGE_CMD_OFF) : EDGE_CMD_OFF;
    if (all && all[0] == '0') mode = EDGE_CMD_OFF;
    fprintf(stderr, "[edge-cmd] Edge command block recorder (PS3_EDGE_CMD_NATIVE): %s\n", edge_cmd_mode_name(mode));
    __atomic_store_n(&s_edge_cmd_mode, mode, __ATOMIC_RELEASE);
}

static inline edge_cmd_stat* edge_cmd_my_stat(void)
{
    if (__builtin_expect(t_edge_cmd_slot < 0, 0)) {
        const int s = __atomic_fetch_add(&s_edge_cmd_slots_used, 1, __ATOMIC_RELAXED);
        t_edge_cmd_slot = s < (int)EDGE_CMD_SLOTS ? s : (int)EDGE_CMD_SLOTS - 1;
    }
    return &s_edge_cmd_stat[t_edge_cmd_slot];
}

static void edge_cmd_maybe_report(const edge_cmd_stat* s)
{
    if (s->calls & EDGE_CMD_REPORT_CALL_MASK) return;
    const unsigned long long now = edge_cmd_now_ns();
    if (!t_edge_cmd_next_report_ns) { t_edge_cmd_next_report_ns = now + EDGE_CMD_REPORT_INTERVAL_NS; return; }
    if (now < t_edge_cmd_next_report_ns) return;
    t_edge_cmd_next_report_ns = now + EDGE_CMD_REPORT_INTERVAL_NS;
    edge_cmd_print_stat("(this SPU thread)", s, edge_cmd_mode_fast());
}

/* The call-out site's entry: 1 when the command quadwords were written natively (the lifted call is skipped), 0 when the lifted function must run
 * (mode off, a declined call, or a check run, whose prediction is kept for edge_cmd_leave). */
static int edge_cmd_enter(spu_context* ctx, const edge_cmd_args* args)
{
    if (__builtin_expect(edge_cmd_mode_fast() == EDGE_CMD_UNSET, 0)) edge_cmd_init_mode();
    const int mode = edge_cmd_mode_fast();
    t_edge_cmd_check_pending = 0;
    if (mode == EDGE_CMD_OFF) return 0;
    edge_cmd_stat* stat = edge_cmd_my_stat();
    EDGE_CMD_BUMP(stat->calls);
    edge_cmd_maybe_report(stat);
    edge_cmd_plan* plan = &t_edge_cmd_plan;
    const edge_cmd_status why = edge_cmd_plan_build(SPU_LS_BASE(ctx), args, plan);
    if (why != EDGE_CMD_OK) {
        EDGE_CMD_BUMP(stat->declined[why]);
        return 0;
    }
    EDGE_CMD_BUMP(stat->variant[plan->variant]);
    if (mode == EDGE_CMD_NATIVE) {
        edge_cmd_apply(ctx, args, plan);
        EDGE_CMD_BUMP(stat->native);
        return 1;
    }
    t_edge_cmd_args = *args;
    t_edge_cmd_check_pending = 1;
    return 0;
}

static void edge_cmd_log_mismatch(const char* what, uint32_t where, uint32_t lifted, uint32_t predicted, const edge_cmd_plan* plan)
{
    const unsigned n = __atomic_fetch_add(&s_edge_cmd_mismatch_logged, 1, __ATOMIC_RELAXED);
    if (n < EDGE_CMD_MISMATCH_LOG_LIMIT)
        fprintf(stderr, "[edge-cmd] check DIFFER #%u (%s at 0x%05X; format byte %u, variant %u, %u quads at cursor 0x%05X): lifted %08X, predicted %08X\n",
                n + 1, what, where, plan->format, plan->variant, plan->count, plan->cursor, lifted, predicted);
}

static int edge_cmd_compare_word(const uint8_t* ls, uint32_t address, uint32_t predicted, const char* what, const edge_cmd_plan* plan)
{
    const uint32_t lifted = edge_cmd_word_at(ls, address);
    if (lifted == predicted) return 0;
    edge_cmd_log_mismatch(what, address, lifted, predicted, plan);
    return 1;
}

static int edge_cmd_compare_spill(const uint8_t* ls, uint32_t address, const u128* predicted, const edge_cmd_plan* plan)
{
    int differ = 0;
    for (uint32_t w = 0; w < 4; w++)
        differ |= edge_cmd_compare_word(ls, address + w * EDGE_CMD_WORD_BYTES, predicted->_u32[w], "spilled register", plan);
    return differ;
}

/* After the lifted call of a check run: what it left in the local store and in the registers against the prediction made before it. */
static void edge_cmd_leave(spu_context* ctx)
{
    if (!t_edge_cmd_check_pending) return;
    t_edge_cmd_check_pending = 0;
    const edge_cmd_plan* plan = &t_edge_cmd_plan;
    const edge_cmd_args* args = &t_edge_cmd_args;
    const uint8_t* ls = SPU_LS_BASE(ctx);
    int differ = 0;
    for (uint32_t i = 0; i < plan->count; i++)
        for (uint32_t w = 0; w < 4; w++)
            differ |= edge_cmd_compare_word(ls, plan->cursor + i * EDGE_CMD_QUAD_BYTES + w * EDGE_CMD_WORD_BYTES, plan->words[i][w], "command word", plan);
    differ |= edge_cmd_compare_word(ls, plan->state_cursor_address, plan->cursor + plan->count * EDGE_CMD_QUAD_BYTES, "stream cursor", plan);
    const uint32_t sp = args->r1._u32[0];
    for (uint32_t i = 0; i < EDGE_CMD_SAVED_REGISTERS; i++) {
        static const uint32_t kSpillBelow[EDGE_CMD_SAVED_REGISTERS] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70 };
        differ |= edge_cmd_compare_spill(ls, sp - kSpillBelow[i], &args->saved[i], plan);
    }
    differ |= edge_cmd_compare_spill(ls, sp + 0x10u, &args->r0, plan);
    differ |= edge_cmd_compare_spill(ls, sp - 0x90u, &args->r1, plan);
    if (memcmp(&ctx->gpr[1], &args->r1, sizeof(u128))) { edge_cmd_log_mismatch("register r1", 1, ctx->gpr[1]._u32[0], args->r1._u32[0], plan); differ = 1; }
    for (uint32_t i = 0; i < EDGE_CMD_SAVED_REGISTERS; i++) {
        const uint32_t r = EDGE_CMD_FIRST_SAVED_REGISTER + i;
        if (memcmp(&ctx->gpr[r], &args->saved[i], sizeof(u128))) { edge_cmd_log_mismatch("register", r, ctx->gpr[r]._u32[0], args->saved[i]._u32[0], plan); differ = 1; }
    }
    edge_cmd_stat* stat = edge_cmd_my_stat();
    EDGE_CMD_BUMP(stat->checked);
    if (differ) EDGE_CMD_BUMP(stat->mismatched);
}

static void edge_cmd_total_stat(edge_cmd_stat* total)
{
    memset(total, 0, sizeof *total);
    const int used = __atomic_load_n(&s_edge_cmd_slots_used, __ATOMIC_RELAXED);
    const int slots = used < (int)EDGE_CMD_SLOTS ? used : (int)EDGE_CMD_SLOTS;
    for (int s = 0; s < slots; s++) {
        const edge_cmd_stat* t = &s_edge_cmd_stat[s];
        total->calls += __atomic_load_n(&t->calls, __ATOMIC_RELAXED);
        total->native += __atomic_load_n(&t->native, __ATOMIC_RELAXED);
        total->checked += __atomic_load_n(&t->checked, __ATOMIC_RELAXED);
        total->mismatched += __atomic_load_n(&t->mismatched, __ATOMIC_RELAXED);
        for (unsigned r = 0; r < EDGE_CMD_DECLINE_REASONS; r++) total->declined[r] += __atomic_load_n(&t->declined[r], __ATOMIC_RELAXED);
        for (unsigned v = 0; v < EDGE_CMD_VARIANTS; v++) total->variant[v] += __atomic_load_n(&t->variant[v], __ATOMIC_RELAXED);
    }
}

__attribute__((destructor)) static void edge_cmd_exit_report(void)
{
    const int mode = edge_cmd_mode_fast();
    if (mode <= EDGE_CMD_OFF) return;
    edge_cmd_stat total;
    edge_cmd_total_stat(&total);
    edge_cmd_print_stat("totals (all SPU threads)", &total, mode);
}

#endif /* EDGE223_CMD_H */
