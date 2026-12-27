/* The layout and guards of the Edge index decompression stage (0xC7B8), shared by the decoder and by the shared index lists
 * (edge223_idx_share.h), so that a list is only taken from a payload where the decoder itself would run. */
#ifndef EDGE223_IDX_SHAPE_H
#define EDGE223_IDX_SHAPE_H
#include <stdint.h>
#include "spu_context.h"

#define IDX_MAXL 4096u                       /* flag bytes: up to 16 * 2048 list entries */
#define IDX_MAXT 8192u                       /* triangles: 1024 groups */

/* Why the index kernel left a call to the lifted code (the stats line). */
enum { IDX_FB_SHAPE, IDX_FB_OVERLAP, IDX_FB_TABLES, IDX_FB_N };
#define IDX_SHAPE_OK (-1)

typedef struct {
    uint32_t T, N0, bias, L, c, CB, BS, OUT, nb, LIST, it, nl, CODES, q3, CSRC, G, END, v_end;
} IdxShape;

static inline int idx_disjoint(uint32_t alo, uint32_t ahi, uint32_t blo, uint32_t bhi) { return ahi <= blo || bhi <= alo; }

/* k holds T, N0, bias, L and c; fills the rest. Every span inside the LS, and nothing the job writes may reach S's quad at 0x50,
 * the stack or the module. */
static inline int idx_shape_guards(IdxShape* k, uint32_t S, uint32_t B, uint32_t sp)
{
    const uint32_t T = k->T, N0 = k->N0, L = k->L, c = k->c;
    /* The unpack loop keeps its byte offset in 16-bit products (mpy), which
     * wrap past N0 = 32 * 32768 / (4c); real segments have a few hundred. */
    if (!T || !L || c > 15 || (c && !N0) || N0 > 8192 || L > IDX_MAXL || T > IDX_MAXT) return IDX_FB_SHAPE;
    k->CB = (2 * T + 7) >> 3;
    k->BS = B + 8 + L + k->CB;
    k->OUT = B + ((8 + L + k->CB + 15) & ~15u);
    k->nb = (N0 + 31) >> 5;
    k->LIST = B + ((6 * T + 15) & ~15u);
    k->it = (8 * L + 15) >> 4;
    k->nl = 16 * k->it;
    k->CODES = k->LIST + 32 * k->it;
    k->q3 = (k->CB + 15) >> 4;
    k->CSRC = B + 8 + L;
    k->G = (T + 7) >> 3;
    k->END = B + 48 * k->G;
    k->v_end = k->OUT + 64 * k->nb;          /* c = 0 zeroes ceil(N0 / 8) <= 4 nb quads of it */
    if (k->v_end + 64 > SPU_LS_SIZE || k->BS + 4 * c * k->nb + 32 > SPU_LS_SIZE || k->CODES + 16 * k->q3 + 64 > SPU_LS_SIZE ||
        k->END > SPU_LS_SIZE)
        return IDX_FB_SHAPE;
    const uint32_t whi = k->v_end > k->CODES + 16 * k->q3 ? k->v_end : k->CODES + 16 * k->q3;
    const uint32_t wend = whi > k->END ? whi : k->END;
    if (!idx_disjoint(B, wend, S + 0x50, S + 0x60) || !idx_disjoint(B, wend, S + 0x1A0, S + 0x1B0) ||
        !idx_disjoint(B, wend, 0x4000, 0xF6B0) || !idx_disjoint(B, wend, sp - 0x400, sp + 0x40))
        return IDX_FB_OVERLAP;
    return IDX_SHAPE_OK;
}

/* The guards of loops 2-4 need the flag count and the list positions; both come from bytes no earlier loop writes (the flags
 * and codes lie before OUT), so they are taken first and the call can still fall back having written nothing. */
static inline int idx_shape_flag_guards(const IdxShape* k, uint32_t B, uint32_t nflag)
{
    /* loop 2 reads the values (two quads past where it is, ahead) and the flags while it stores the list */
    if (!idx_disjoint(k->OUT, k->OUT + 2 * nflag + 48, k->LIST, k->LIST + 2 * k->nl) ||
        !idx_disjoint(B, B + 8 + 2 * k->it + 16, k->LIST, k->LIST + 2 * k->nl))
        return IDX_FB_OVERLAP;
    /* loop 3 reads a quad ahead of the one it stores */
    if (!idx_disjoint(k->CSRC & ~15u, ((k->CSRC + 16 * k->q3) & ~15u) + 32, k->CODES, k->CODES + 16 * k->q3)) return IDX_FB_OVERLAP;
    /* Loop 4 loads group g's codes and entries after storing the groups up
     * to g - 2 and the pipeline's first, garbage, group at B. Each triangle
     * takes at least one entry, so group g reads from LIST + 16g or later,
     * and the codes lie past the list. That is past B + 48 * max(1, g - 1)
     * for every 1 <= g < G: G >= 2 means T >= 9, so LIST - B >= 6T >= 54,
     * and 32(G - 1) - 48 < 4T. So no call needs a check here. The entries
     * read stay inside the LS (at most 24 per group), and so do the values
     * loop 2 reads. */
    if (k->LIST + 48 * k->G + 64 > SPU_LS_SIZE || k->OUT + 2 * nflag + 64 > SPU_LS_SIZE) return IDX_FB_SHAPE;
    return IDX_SHAPE_OK;
}

/* Whether the list [B, END) is a function of the bytes [B, B + *key_bytes) alone (the rest of what the stage writes, up to
 * *stop, is scratch above the job's own cursor at END). */
static inline int idx_shape_cacheable(const IdxShape* k, uint32_t B, uint32_t nflag, uint32_t* key_bytes, uint32_t* stop)
{
    *stop = k->CODES + 16 * k->q3;
    if (!(k->c && k->nb && nflag <= 32 * k->nb && k->v_end <= k->LIST && k->END >= k->LIST && k->END <= *stop &&
          k->CSRC + 16 * k->q3 <= k->OUT + 16 && 2 * k->G <= 16 * k->q3))
        return 0;
    const uint32_t count = nflag < 8 ? 8 : nflag;
    const uint32_t bits_end = k->BS + (count * k->c + 7) / 8;
    *key_bytes = (bits_end > k->OUT ? bits_end : k->OUT) - B;
    return 1;
}

#endif
