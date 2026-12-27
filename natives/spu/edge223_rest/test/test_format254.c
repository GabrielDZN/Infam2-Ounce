/* test_format254.c -- the in-place form of the vertex format stride switch (0x83C8, edge_format_83C8 in natives/spu/edge223_lean.h) against the lifted code.
 *
 *   test_format254 <5740 capture file> <count> <seed>
 *
 * The lifted function has two ways out. Above the table (r4 > 4) it continues in 0x8400, which the reference copy runs: r3 comes out of it, or, when
 * the record holds a callback pointer, the function branches to that pointer (the in-place form must decline then). Within the table (r4 <= 4) it
 * branches through the five-entry table at 0x83EC to one of four instruction pairs in the module's code, "il r3, <n>" and "bi $lr"; the constants are read
 * here from the instruction words in the captured local store (opcode, target register, 16-bit immediate), not from the header, and a table entry
 * that points anywhere else must be declined. Every case compares all four lanes of r3. Exit status 0 only if no case differs. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "spu_context.h"
#include "spu_helpers.h"

#define NOINL __attribute__((noinline))
#include "edge223_lean.h"

extern void ref_00008400(spu_context* ctx);
uint32_t g_rl[16384];
int g_rl_n, g_rl_on;

enum {
    TABLE_ADDRESS = 0x83EC, TABLE_ENTRIES = 5, CODE_START = 0x8400, CODE_END = 0x8460,
    IL_OPCODE = 0x081, IL_OPCODE_SHIFT = 23, IL_IMMEDIATE_SHIFT = 7, IL_IMMEDIATE_MASK = 0xFFFF, IL_REGISTER_MASK = 0x7F, RETURN_BRANCH_WORD = 0x35000000,
    RECORD_WRITE_START = 0x80, RECORD_WRITE_END = 0xB0, RESULT_REGISTER = 3, CAPTURE_HEADER_BYTES = 8 + 8 * 4 + 128 * 16
};

static uint64_t rs = 0x2545F4914F6CDD1Dull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }
static void put_be32(spu_context* c, uint32_t a, uint32_t v) { c->ls_store[a & SPU_LS_MASK] = v >> 24; c->ls_store[(a + 1) & SPU_LS_MASK] = v >> 16; c->ls_store[(a + 2) & SPU_LS_MASK] = v >> 8; c->ls_store[(a + 3) & SPU_LS_MASK] = v; }
static uint32_t get_be32(const spu_context* c, uint32_t a) { return ((uint32_t)c->ls_store[a & SPU_LS_MASK] << 24) | (c->ls_store[(a + 1) & SPU_LS_MASK] << 16) | (c->ls_store[(a + 2) & SPU_LS_MASK] << 8) | c->ls_store[(a + 3) & SPU_LS_MASK]; }

static spu_context* alloc_ctx(void)
{
    spu_context* c = (spu_context*)aligned_alloc(64, (sizeof(spu_context) + 63) & ~63ull);
    if (!c) { fprintf(stderr, "out of memory\n"); exit(2); }
    memset(c, 0, sizeof *c);
    return c;
}

static int decode_case_from_code(const uint8_t* store, uint32_t target, int32_t* constant)
{
    if (target < CODE_START || target + 8 > CODE_END) return 0;
    const uint32_t word = ((uint32_t)store[target] << 24) | (store[target + 1] << 16) | (store[target + 2] << 8) | store[target + 3];
    const uint32_t next = ((uint32_t)store[target + 4] << 24) | (store[target + 5] << 16) | (store[target + 6] << 8) | store[target + 7];
    if ((word >> IL_OPCODE_SHIFT) != IL_OPCODE || (word & IL_REGISTER_MASK) != RESULT_REGISTER || next != RETURN_BRANCH_WORD) return 0;
    *constant = (int16_t)((word >> IL_IMMEDIATE_SHIFT) & IL_IMMEDIATE_MASK);
    return 1;
}

int main(int argc, char** argv)
{
    if (argc < 4) { fprintf(stderr, "usage: %s <5740 capture> <count> <seed>\n", argv[0]); return 2; }
    const int count = atoi(argv[2]);
    rs ^= (uint64_t)strtoull(argv[3], NULL, 0) * 0x9E3779B97F4A7C15ull;
    static uint8_t captured_store[SPU_LS_SIZE];
    FILE* f = fopen(argv[1], "rb");
    if (!f || fseek(f, CAPTURE_HEADER_BYTES, SEEK_SET) || fread(captured_store, 1, SPU_LS_SIZE, f) != SPU_LS_SIZE) { fprintf(stderr, "unreadable capture %s\n", argv[1]); return 2; }
    fclose(f);

    for (int i = 0; i < TABLE_ENTRIES; i++) {
        const uint32_t target = ((uint32_t)captured_store[TABLE_ADDRESS + 4 * i] << 24) | (captured_store[TABLE_ADDRESS + 4 * i + 1] << 16) | (captured_store[TABLE_ADDRESS + 4 * i + 2] << 8) | captured_store[TABLE_ADDRESS + 4 * i + 3];
        int32_t constant;
        if (!decode_case_from_code(captured_store, target, &constant)) { fprintf(stderr, "table entry %d (0x%X) does not point at \"il r3\" + \"bi $lr\"\n", i, target); return 2; }
    }

    spu_context* state = alloc_ctx();
    spu_context* reference = alloc_ctx();
    unsigned long cases = 0, differ = 0, declined = 0, table_cases = 0, callback_cases = 0, pointer_cases = 0, null_pointer_cases = 0;
    state->ls = state->ls_store;
    state->host_depth = 1;
    for (uint32_t a = 0; a < SPU_LS_SIZE; a += 4) put_be32(state, a, rnd());
    for (int n = 0; n < count; n++) {
        memcpy(state->ls_store + CODE_START, captured_store + CODE_START, CODE_END - CODE_START);
        memcpy(state->ls_store + TABLE_ADDRESS, captured_store + TABLE_ADDRESS, 4 * TABLE_ENTRIES);

        const int fuzz_table = rnd() % 8 == 0;
        if (fuzz_table) put_be32(state, TABLE_ADDRESS + 4 * (rnd() % TABLE_ENTRIES), rnd() % 2 ? CODE_START + 4 * (rnd() % 24) : rnd());
        uint32_t table_index;
        switch (rnd() % 6) {
        case 0: case 1: case 2: table_index = rnd() % (TABLE_ENTRIES + 1); break;
        case 3: table_index = TABLE_ENTRIES + rnd() % 300; break;
        case 4: table_index = 0x80000000u | rnd(); break;
        default: table_index = rnd(); break;
        }
        uint32_t record;
        do record = 0x1000 + 16 * (rnd() % 0x2000) + (rnd() % 2 ? 0 : rnd() % 16);
        while (record + RECORD_WRITE_END > TABLE_ADDRESS - 16 && (record & ~15u) + RECORD_WRITE_START < CODE_END);
        memset(state->gpr, 0, sizeof state->gpr);
        state->gpr[3]._u32[0] = record;
        state->gpr[4]._u32[0] = table_index;
        for (int lane = 1; lane < 4; lane++) { state->gpr[3]._u32[lane] = rnd(); state->gpr[4]._u32[lane] = rnd(); }
        const int has_callback = rnd() % 4 == 0;
        put_be32(state, (record & ~15u) + 0xA0, has_callback ? (rnd() | 1u) : 0);
        const int has_pointer = rnd() % 4 != 0;
        if (!has_pointer) put_be32(state, (record & ~15u) + 0x80 + 12, 0);
        else put_be32(state, (record & ~15u) + 0x80 + 12, 0x1000 + rnd() % 0x20000);
        put_be32(state, (record & ~15u) + 0xA0 + 4, rnd());
        if (has_pointer) {
            const uint32_t quad_address = (get_be32(state, (record & ~15u) + 0x80 + 12) + 1) & ~15u & SPU_LS_MASK;
            const int overlaps_record = quad_address + 16 > (record & ~15u) + RECORD_WRITE_START && quad_address < (record & ~15u) + RECORD_WRITE_END;
            if (!overlaps_record && (quad_address + 16 <= TABLE_ADDRESS - 16 || quad_address >= CODE_END)) for (int w = 0; w < 4; w++) put_be32(state, quad_address + 4 * w, rnd());
        }

        u128 native_result;
        const int accepted = edge_format_83C8(state, state->gpr[3], state->gpr[4], &native_result);
        cases++;
        if (table_index < TABLE_ENTRIES) {
            table_cases++;
            const uint32_t target = get_be32(state, TABLE_ADDRESS + 4 * table_index);
            int32_t constant = 0;
            const int is_known = decode_case_from_code(state->ls_store, target, &constant);
            if (is_known != accepted) { differ++; fprintf(stderr, "table index %u target 0x%X: lifted %s, native %s\n", table_index, target, is_known ? "returns a constant" : "branches elsewhere", accepted ? "accepted" : "declined"); continue; }
            if (accepted) {
                u128 expected = spu_il(constant);
                if (memcmp(&expected, &native_result, sizeof expected)) { differ++; fprintf(stderr, "table index %u: r3 differs (lifted constant %d)\n", table_index, constant); }
            } else declined++;
            continue;
        }
        else {
            memcpy(reference, state, sizeof *state);
            reference->ls = reference->ls_store;
            reference->tramp_fn = 0;
            ref_00008400(reference);
            const int lifted_branches_away = reference->tramp_fn != 0;
            if (has_callback) callback_cases++;
            if (has_callback != lifted_branches_away) { differ++; fprintf(stderr, "the test's model of the callback differs from the lifted function (callback %d, branches %d)\n", has_callback, lifted_branches_away); continue; }
            if (accepted == lifted_branches_away) { differ++; fprintf(stderr, "above the table, record 0x%X: lifted %s, native %s\n", record, lifted_branches_away ? "branches to the callback" : "returns r3", accepted ? "accepted" : "declined"); continue; }
            if (accepted) {
                if (has_pointer) pointer_cases++; else null_pointer_cases++;
                if (memcmp(&reference->gpr[3], &native_result, sizeof native_result)) { differ++; fprintf(stderr, "above the table, record 0x%X: r3 differs\n", record); }
            } else declined++;
        }
    }
    printf("test_format254: %lu cases (%lu in the table, %lu with a callback, %lu with a pointer, %lu with a null pointer), %lu declined, %lu differ\n", cases, table_cases, callback_cases, pointer_cases, null_pointer_cases, declined, differ);
    return differ ? 1 : 0;
}
