#pragma once
#include "spu_helpers.h"

static inline u128 job204_all_words(uint32_t x)
{
    u128 r;
    for (unsigned lane=0;lane<4;lane++) r._u32[lane]=x;
    return r;
}

/* The slot loop uses unsigned subtraction with a bit mask descending
 * from b to one. Until the last shift both operands are even in every
 * lane, so the 128-bit shifts cannot carry between lanes. Replicate
 * the last shift itself to preserve those cross-lane bits. */
static inline __attribute__((always_inline)) int job204_slot_complete(
        u128* value, u128* bit, u128* divisor, u128* quotient,
        u128* trial, u128* borrow, u128* difference)
{
    const uint32_t b=bit->_u32[0];
    if (b<2u || b>(1u<<30) || (b&(b-1u))) return 0;
    const uint32_t x=value->_u32[0];
    const u128 diff=spu_or(spu_xor(*value,job204_all_words(x)),
                    spu_or(spu_xor(*bit,job204_all_words(b)),
                           spu_xor(*divisor,job204_all_words(3u*b))));
    if (diff._u64[0] | diff._u64[1]) return 0;

    /* Only bits through b are available, even on a mid-loop entry.
     * The old quotient is ORed in and does not affect the comparisons. */
    const uint32_t q=x/3u;
    const uint32_t selected=q<2u*b ? q : 2u*b-1u;
    const uint32_t remainder=x-3u*selected;
    const u128 result=spu_or(*quotient,job204_all_words(selected));
    *quotient=result;
    *trial=spu_or(result,spu_il(1));
    *value=job204_all_words(remainder);
    *bit=spu_rotqmbii(spu_il(1),-1);
    *divisor=spu_rotqmbii(spu_il(3),-1);
    /* If the last bit was rejected, the trial difference was negative. */
    *borrow=job204_all_words((selected&1u)-1u);
    *difference=job204_all_words((selected&1u) ? remainder : remainder-3u);
    return 1;
}
