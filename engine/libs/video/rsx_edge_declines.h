/* Cumulative rejection counts on the renderer owner thread. No guest addresses or content. */
#ifndef RSX_EDGE_DECLINES_H
#define RSX_EDGE_DECLINES_H

#include <stdint.h>
#include <string.h>

enum rsx_edge_decline_reason {
    RSX_ED_ORDER, RSX_ED_READY, RSX_ED_TYPE, RSX_ED_STRIDE, RSX_ED_FREQUENCY,
    RSX_ED_ROWS, RSX_ED_EXTENT, RSX_ED_DIVIDER, RSX_ED_AGE, RSX_ED_STAMP, RSX_ED_REASONS
};

typedef struct {
    uint64_t attrs;
    uint32_t native, reason, fmt, count, owned, slot, type, size, stride, offset, frequency, modulo;
} rsx_edge_decline_key;
_Static_assert(sizeof(rsx_edge_decline_key) == sizeof(uint64_t) + 12 * sizeof(uint32_t),
               "decline key comparison requires a padding-free encoding");

typedef struct {
    rsx_edge_decline_key key;
    unsigned long long hits, rows;
} rsx_edge_decline_shape;

enum { RSX_EDGE_DECLINE_LIMIT = 32 };
typedef struct {
    int enabled;
    uint32_t count;
    unsigned long long slots, overflow;
    rsx_edge_decline_shape shapes[RSX_EDGE_DECLINE_LIMIT];
} rsx_edge_declines;

static inline void rsx_edge_decline_add(rsx_edge_declines* counts,
                                        const rsx_edge_decline_key* key, uint32_t rows)
{
    ++counts->slots;
    uint32_t i = 0;
    while (i < counts->count && memcmp(key, &counts->shapes[i].key, sizeof *key)) ++i;
    if (i == RSX_EDGE_DECLINE_LIMIT) {
        ++counts->overflow;
        return;
    }
    rsx_edge_decline_shape* shape = &counts->shapes[i];
    if (i == counts->count) {
        shape->key = *key;
        ++counts->count;
    }
    ++shape->hits;
    shape->rows += rows;
}

#endif
