#ifndef EDGE223_WEIGHTS_H
#define EDGE223_WEIGHTS_H
#include <stdint.h>
#include <string.h>

/* Each little-endian halfword ranks by index, then by weight. A zero
 * weight cancels the entire pair. Keeping the weight distinguishes an
 * active matrix 0 from a mesh with no active matrix at all. */
static inline uint32_t edge_weight_reach(const uint8_t *pairs, uint32_t count)
{
    uint32_t reach = 0;
#if (defined(__aarch64__) || defined(__SSE4_1__)) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    typedef uint16_t WeightPairs __attribute__((vector_size(16)));
    WeightPairs a = {0}, b = {0};
    for (; count >= 4; count -= 4, pairs += 32) {
        WeightPairs x, y;
        memcpy(&x, pairs, 16);
        memcpy(&y, pairs+16, 16);
        x &= (x & 255) != 0;
        y &= (y & 255) != 0;
        a ^= (x ^ a) & (x > a);
        b ^= (y ^ b) & (y > b);
    }
    const WeightPairs both = b ^ ((a ^ b) & (a > b));
    uint16_t highest = 0;
    for (unsigned i = 0; i < 8; ++i)
        if (highest < both[i]) highest = both[i];
    reach = (highest >> 8) + (highest != 0);
#endif
    for (uint32_t i = 0; i < 4*count; ++i)
        if (pairs[2*i] && pairs[2*i+1] >= reach) reach = pairs[2*i+1] + 1u;
    return reach;
}
#endif
