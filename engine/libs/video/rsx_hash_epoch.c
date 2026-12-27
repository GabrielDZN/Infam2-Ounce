/* rsx_hash_epoch.c -- see rsx_hash_epoch.h. */
#include "rsx_hash_epoch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

uint32_t g_rsx_he_epoch = 1u;
int      g_rsx_he_mode = -1;
uint64_t g_rsx_he_checks, g_rsx_he_skips, g_rsx_he_skip_bytes, g_rsx_he_mismatches;

static uint32_t s_bumps[RSX_HE_REASONS];
static int      s_last_why = -1;
static const char* const s_why_name[RSX_HE_REASONS] = { "word", "sema", "flip", "publish", "split", "frame", "write" };

int rsx_he_init(void)
{
    int m = __atomic_load_n(&g_rsx_he_mode, __ATOMIC_ACQUIRE);
    if (m >= 0) return m;
    const char* e = getenv("PS3RECOMP_ENG_HASH_EPOCH");
    m = e && *e ? atoi(e) : 0;
    if (m < 0 || m > 2) m = 0;
    const char* split = getenv("PS3RECOMP_RSX_SPLIT");
    const int forced_off = m && split && *split && *split != '0';
    if (forced_off) m = 0;
    fprintf(stderr, "[rhash] one byte proof per epoch (PS3RECOMP_ENG_HASH_EPOCH): %s%s\n",
            m == 2 ? "CHECK (skippable proofs are hashed anyway; the fresh hash is used)" : m ? "on" : "off",
            forced_off ? " (forced off: PS3RECOMP_RSX_SPLIT)" : "");
    __atomic_store_n(&g_rsx_he_mode, m, __ATOMIC_RELEASE);
    return m;
}

void rsx_hash_epoch_bump_slow(int why)
{
    const int m = rsx_he_init();
    if (m <= 0) return;
    if ((unsigned)why >= RSX_HE_REASONS) why = RSX_HE_WORD;
    __atomic_add_fetch(&g_rsx_he_epoch, 1u, __ATOMIC_SEQ_CST);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);   /* visible before the value the caller publishes next with a plain store */
    __atomic_fetch_add(&s_bumps[why], 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&s_last_why, why, __ATOMIC_RELAXED);
}

void rsx_he_note_mismatch(uint32_t guest_ea, uint64_t bytes, uint64_t proven, uint64_t fresh)
{
    const uint64_t k = ++g_rsx_he_mismatches;
    if (k <= 32u)
        fprintf(stderr, "[rhash] EPOCH PROOF MISMATCH #%llu: guest 0x%08X +%llu proven %016llX fresh %016llX "
                "(epoch %u, last bump: %s) -- bytes changed with no sync in between\n",
                (unsigned long long)k, (unsigned)guest_ea, (unsigned long long)bytes,
                (unsigned long long)proven, (unsigned long long)fresh,
                (unsigned)g_rsx_he_epoch, s_last_why >= 0 ? s_why_name[s_last_why] : "none");
}

void rsx_he_report(const char* tag)
{
    if (g_rsx_he_mode <= 0) return;
    uint32_t epochs = 0;
    for (int i = 0; i < RSX_HE_REASONS; i++) epochs += __atomic_load_n(&s_bumps[i], __ATOMIC_RELAXED);
    fprintf(stderr, "[rhash] epoch proof totals (%s): mode %d, epochs %u, proofs asked %llu, skippable %llu (%.1f%%), "
            "bytes not hashed %llu KB, mismatches %llu\n", tag ? tag : "", g_rsx_he_mode, (unsigned)epochs,
            (unsigned long long)g_rsx_he_checks, (unsigned long long)g_rsx_he_skips,
            g_rsx_he_checks ? 100.0 * (double)g_rsx_he_skips / (double)g_rsx_he_checks : 0.0,
            (unsigned long long)(g_rsx_he_skip_bytes >> 10), (unsigned long long)g_rsx_he_mismatches);
}

static uint64_t he_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* The frame boundary is a sync point too (the flip word moved the epoch
 * already; this covers an engine that presents without one). Every 10 s: the
 * stats line. */
void rsx_he_frame(uint32_t frame)
{
    const int m = g_rsx_he_mode;
    if (m <= 0) return;
    rsx_hash_epoch_bump(RSX_HE_FRAME);
    static uint64_t t0, c0, s0, b0; static uint32_t f0; static uint32_t bk0[RSX_HE_REASONS];
    const uint64_t now = he_ms();
    if (!t0) { t0 = now; f0 = frame; return; }
    if (now - t0 < 10000u) return;
    uint32_t dtot = 0;
    char bs[192]; bs[0] = 0;
    for (int i = 0; i < RSX_HE_REASONS; i++) {
        const uint32_t n = __atomic_load_n(&s_bumps[i], __ATOMIC_RELAXED);
        const uint32_t d = n - bk0[i]; dtot += d;
        char one[32]; snprintf(one, sizeof one, "%s%s %u", i ? ", " : "", s_why_name[i], d);
        strncat(bs, one, sizeof bs - strlen(bs) - 1);
        bk0[i] = n;
    }
    const uint64_t dc = g_rsx_he_checks - c0, ds = g_rsx_he_skips - s0, db = g_rsx_he_skip_bytes - b0;
    const uint32_t df = frame - f0 ? frame - f0 : 1u;
    fprintf(stderr, "[rhash] epoch proof %s: %u frames in %llu ms; epochs %u (%.1f/frame: %s); proofs asked %llu, "
            "skippable %llu (%.1f%%), bytes not hashed %llu KB (%.0f KB/frame); mismatches %llu\n",
            m == 2 ? "CHECK" : "on", (unsigned)df, (unsigned long long)(now - t0), (unsigned)dtot, (double)dtot / df, bs,
            (unsigned long long)dc, (unsigned long long)ds, dc ? 100.0 * (double)ds / (double)dc : 0.0,
            (unsigned long long)(db >> 10), (double)(db >> 10) / df, (unsigned long long)g_rsx_he_mismatches);
    t0 = now; f0 = frame; c0 = g_rsx_he_checks; s0 = g_rsx_he_skips; b0 = g_rsx_he_skip_bytes;
}
