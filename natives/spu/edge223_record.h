/* Included by edge223_native.c after edge223_predec.h. PS3_EDGE_RECORD: the resident mesh cache proves that a segment's input
 * streams are the ones it already holds from where they came from in guest memory, instead of comparing them byte for byte
 * (engine/runtime/spu/spu_edge_record.h). This file tells the engine, when the decoder starts on a segment, which guest ranges
 * the segment's streams were fetched from.
 *
 *   PS3_EDGE_RECORD         0 off (default), 1 proofs replace the compares, 2 check: compare as before and count every
 *                           decision where the proof would have disagreed
 *   PS3_EDGE_RECORD_AUDIT   one decision in this many is compared byte for byte in mode 1 (a power of two, default 256)
 *   PS3_EDGE_RECORD_TRUST   decisions an armed proof may settle before it is verified again (default 64)
 *   PS3_EDGE_RECORD_SHADOW  1 on a host without the console's tracker: track guest writes from the DMA GETs themselves
 *
 * It acts on the decoder-input cache of PS3_EDGE_PREDEC, so that must be on. */
#ifndef EDGE223_RECORD_H
#define EDGE223_RECORD_H
#if !defined(EDGE_HARNESS) && !defined(_WIN32) && !defined(__SWITCH__)
#include "edge223_record_shadow.h"
#endif

/* The segment's descriptor (the decoder's argument D) and the configuration block that follows it, as the job lays them out:
 * the descriptor block is 0x100 bytes, the 80-byte configuration at +0x40 ends where the second DMA list starts at +0x90 */
enum {
    ER_CONFIG_AFTER_DESCRIPTOR = 0x40,
    ER_CONFIG_BYTES = 80,
    ER_CONFIG_INDEX_EA = 16,
    ER_DESCRIPTOR_INDEX_LS = 8,
    ER_CONFIG_VERTEX1_EA = 20,
    ER_CONFIG_VERTEX2_EA = 24,
    ER_CONFIG_WEIGHTS_EA = 32,
    ER_CONFIG_INDEX_AND_VERTEX1_BYTES = 36,
    ER_CONFIG_VERTEX2_BYTES = 40,
    ER_DESCRIPTOR_BYTES = 28,
    ER_DESCRIPTOR_WEIGHTS_LS = 16,
    ER_DESCRIPTOR_VERTEX1_LS = 20,
    ER_DESCRIPTOR_VERTEX2_LS = 24,
    ER_HALF_SHIFT = 16,
    ER_HALF_MASK = 0xFFFF
};

static int g_record_mode;

static const char *const k_record_mode_name[] = { "off", "on", "check" };

static inline int edge_record_ls_range_ok(uint32_t address, uint32_t length)
{
    return address <= SPU_LS_SIZE && length <= SPU_LS_SIZE - address;
}

static void edge_record_describe_segment(const uint8_t *ls, uint32_t descriptor)
{
    spu_egpu_record_source source;
    memset(&source, 0, sizeof source);
    const uint32_t configuration = descriptor + ER_CONFIG_AFTER_DESCRIPTOR;
    if (edge_record_ls_range_ok(configuration, ER_CONFIG_BYTES) && edge_record_ls_range_ok(descriptor, ER_DESCRIPTOR_BYTES)) {
        const uint32_t weights_ls = be32(ls + descriptor + ER_DESCRIPTOR_WEIGHTS_LS) & LSQ;
        const uint32_t vertex1_ls = be32(ls + descriptor + ER_DESCRIPTOR_VERTEX1_LS) & LSQ;
        const uint32_t vertex2_ls = be32(ls + descriptor + ER_DESCRIPTOR_VERTEX2_LS) & LSQ;
        const uint32_t first_bytes = be32(ls + configuration + ER_CONFIG_INDEX_AND_VERTEX1_BYTES) & ER_HALF_MASK;
        const uint32_t second_bytes = be32(ls + configuration + ER_CONFIG_VERTEX2_BYTES) >> ER_HALF_SHIFT;
        const uint32_t index_ls = be32(ls + descriptor + ER_DESCRIPTOR_INDEX_LS) & LSQ;
        const uint32_t index_bytes = be32(ls + configuration + ER_CONFIG_INDEX_AND_VERTEX1_BYTES) >> ER_HALF_SHIFT;
        if (index_ls && index_bytes && edge_record_ls_range_ok(index_ls, index_bytes)) {
            source.index = (spu_egpu_record_range){ be32(ls + configuration + ER_CONFIG_INDEX_EA), index_bytes };
            source.index_live = ls + index_ls;
        }
        if (vertex1_ls && first_bytes && edge_record_ls_range_ok(vertex1_ls, first_bytes)) {
            source.records = (spu_egpu_record_range){ be32(ls + configuration + ER_CONFIG_VERTEX1_EA), first_bytes };
            source.records_live = ls + vertex1_ls;
        }
        if (vertex2_ls && second_bytes && edge_record_ls_range_ok(vertex2_ls, second_bytes)) {
            source.tangents = (spu_egpu_record_range){ be32(ls + configuration + ER_CONFIG_VERTEX2_EA), second_bytes };
            source.tangents_live = ls + vertex2_ls;
        }
        if (weights_ls && vertex1_ls > weights_ls && edge_record_ls_range_ok(weights_ls, vertex1_ls - weights_ls)) {
            source.weights = (spu_egpu_record_range){ be32(ls + configuration + ER_CONFIG_WEIGHTS_EA), vertex1_ls - weights_ls };
            source.weights_live = ls + weights_ls;
        }
        source.valid = 1;
    }
    spu_egpu_record_set_source(&source);
}

/* Called when the decoder starts on a segment, before the lookup that compares the segment's streams */
static inline void edge_record_segment_begin(const uint8_t *ls, uint32_t descriptor)
{
    if (__builtin_expect(!g_record_mode, 1)) return;
    edge_record_describe_segment(ls, descriptor);
}

static unsigned edge_record_env_number(const char *name)
{
    const char *const value = getenv(name);
    return value ? (unsigned)strtoul(value, NULL, 10) : 0;
}

static void edge_record_configure(int predec_mode)
{
    const char *const setting = getenv("PS3_EDGE_RECORD");
    int mode = setting ? atoi(setting) : SPU_EGPU_RECORD_OFF;
    if (mode < SPU_EGPU_RECORD_OFF || mode > SPU_EGPU_RECORD_CHECK) mode = SPU_EGPU_RECORD_OFF;
    if (!mode) {
        if (setting) fprintf(stderr, "[edge-record] PS3_EDGE_RECORD=0 (%s)\n", k_record_mode_name[SPU_EGPU_RECORD_OFF]);
        return;
    }
    if (!predec_mode) {
        fprintf(stderr, "[edge-record] PS3_EDGE_RECORD=%d needs PS3_EDGE_PREDEC to be on: off\n", mode);
        return;
    }
    const spu_egpu_record_tracker *tracker = NULL;
#if !defined(EDGE_HARNESS) && !defined(_WIN32) && !defined(__SWITCH__)
    if (edge_record_env_number("PS3_EDGE_RECORD_SHADOW") == 1) tracker = edge_record_shadow_install();
#endif
    if (!tracker) tracker = spu_egpu_record_platform_tracker();
    spu_egpu_record_configure(mode, edge_record_env_number("PS3_EDGE_RECORD_AUDIT"), edge_record_env_number("PS3_EDGE_RECORD_TRUST"),
                              tracker);
    g_record_mode = mode;
    fprintf(stderr, "[edge-record] PS3_EDGE_RECORD=%d (%s)%s\n", mode, k_record_mode_name[mode],
            tracker ? "" : ": no write tracker here, every stream is compared");
}
#endif
