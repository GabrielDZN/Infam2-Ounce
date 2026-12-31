/* The hand-over replay offers each method header with the words left in its block. */
#include <stdio.h>
#include <stdlib.h>

#include "ps3emu/rsx_job204_handoff.h"

static int s_offers, s_bad;
static uint32_t s_words_offered[8];

static const void* mirror(void* memory, uint32_t io, uint32_t ea, uint32_t size)
{
    (void)io; (void)ea; (void)size;
    return memory;
}

static void burst(uint32_t method, int incr, const uint32_t* data, uint32_t n)
{
    (void)method; (void)incr; (void)data; (void)n;
}

static void offer(const uint32_t* words, uint32_t n_words, int handover)
{
    if (handover != 1 || !(__builtin_bswap32(words[0]) >> 18)) s_bad++;
    s_words_offered[s_offers++ & 7] = n_words;
}

int main(int argc, char** argv)
{
    const int unbound = argc > 1 && argv[1][0] == 'u';   /* nobody binds the list: PS3_RSX_JOB204_UNBOUND=1 */
    if (unbound) { setenv("PS3_RSX_JOB204_UNBOUND", "1", 1); setenv("PS3_RSX_JOB204_TABLE", "1", 1); }
    static uint32_t words[6];
    words[0] = __builtin_bswap32(0x00040100u);
    words[1] = 1;
    words[2] = __builtin_bswap32(0x00080104u);
    words[5] = __builtin_bswap32(0x00020000u);
    rsx_job204_block block = { 0 };
    block.ea = 0x10000;
    block.bytes = (const void*)words;
    block.used = sizeof words;
    setenv("PS3_RSX_JOB204_HANDOFF", "1", 1);
    if (!rsx_job204_register(&block, 1, 0)) { puts("register failed"); return 1; }
    if (!unbound) rsx_job204_bind_call(0x20000, 0x10000, 0x10000);
    rsx_job204_replay replay;
    int used = 0;
    for (int i = 0; i < 300; i++)
        used += rsx_job204_call(0x20000, 0x10000, 0x10000, 0, 100000, mirror, words, burst, i & 1 ? offer : NULL, &replay);
    printf("hand-over offers: used %d offers %d bad %d words %u %u\n", used, s_offers, s_bad,
           s_words_offered[0], s_words_offered[1]);
    if (unbound) {   /* the guest rewrote the list after it was made ready: not used */
        words[1] ^= 0x01000000u;
        const int stale = rsx_job204_call(0x20000, 0x10000, 0x10000, 0, 100000, mirror, words, burst, NULL, &replay);
        printf("unbound: rewritten list used %d\n", stale);
        if (stale) return 1;
    }
    return !(used == 44 && s_offers == 44 && !s_bad && s_words_offered[0] == 6 && s_words_offered[1] == 4);
}
