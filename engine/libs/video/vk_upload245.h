#pragma once
#include <stdint.h>

enum upload245_part { UP245_RESERVE, UP245_SET, UP245_VERTEX, UP245_INDEX, UP245_CONST, UP245_N };
typedef struct {
    uint64_t ns[UP245_N], writes[UP245_N], peak, peak_bytes;
    unsigned count[UP245_N], kind;
} upload245;

static inline void upload245_charge(upload245 *s, uint64_t *stamp, uint64_t now,
                                    enum upload245_part part, uint64_t bytes)
{
    if (now < *stamp) return;
    uint64_t elapsed=now-*stamp;
    *stamp=now;
    s->ns[part]+=elapsed;
    s->count[part]++;
    s->writes[part]+=bytes;
    if (elapsed>s->peak) {
        s->peak=elapsed;
        s->kind=(unsigned)part;
        s->peak_bytes=bytes;
    }
}
