/* rsx_hash_epoch -- (rhash) prove a mesh's bytes once per RSX sync epoch.
 *
 * The draw engine hashes the guest bytes behind a cached vertex or index range
 * on every draw that uses it (the vertex-cache probe, the index probe, the pair
 * memo, the delta engine's index check), to learn that they are unchanged. The
 * same range is typically hashed again by the next pass of the same mesh, with
 * nothing in between that could have told the guest it may rewrite those bytes.
 *
 * The guest only rewrites memory the RSX has read after it has seen something
 * the RSX did: a label or semaphore release, a reference (fence) value, the
 * GET pointer, a report, a flip, a user command, or a transfer's result. Every
 * such effect is made on the RSX side (the walker, the 2D engine), so the
 * walker bumps a counter, the "epoch", before it makes one. The draw engine's
 * own writes into guest memory (write-back, materialized SPU output) bump it
 * too. While the epoch has not moved, a cache entry that was proven to hold
 * the bytes in this epoch still holds them: the entry records the epoch of its
 * last proof and the hash is skipped.
 *
 * This needs no list of the guest's writers (SPU DMA, PPU stores, natives, file
 * reads): it relies on the guest's own synchronisation with the RSX. A guest
 * that rewrites bytes the RSX may still read, without any sync, is racing the
 * real hardware too.
 *
 * The shortcut is off with PS3RECOMP_RSX_SPLIT (the walker publishes GET while
 * the engine thread is still behind it), and per draw while a guest reader, a
 * replay check or a write tracker is active.
 *
 * PS3RECOMP_ENG_HASH_EPOCH: 0 = off (default), 1 = on, 2 = check: every proof
 * that would be skipped is re-verified by hashing, the fresh hash is what the
 * engine uses, and each disagreement is counted and printed (the gate for 1).
 *
 * Threading: bumps may come from any thread; proofs belong to the engine
 * thread. */
#ifndef RSX_HASH_EPOCH_H
#define RSX_HASH_EPOCH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Why the epoch moved (the stats line breaks the bumps down by these). */
enum {
    RSX_HE_WORD = 0,     /* a FIFO word the walker acts on (semaphore/label, reference, report, 2D, user command) */
    RSX_HE_SEMA,         /* an NV406E semaphore method (release or acquire) */
    RSX_HE_FLIP,         /* a flip word */
    RSX_HE_PUBLISH,      /* GET or reference published to the guest */
    RSX_HE_SPLIT,        /* a split exec-thread action */
    RSX_HE_FRAME,        /* the engine's frame boundary */
    RSX_HE_GUEST_WRITE,  /* the engine or an HLE call wrote guest memory the guest or a draw may read */
    RSX_HE_REASONS
};

extern uint32_t g_rsx_he_epoch;   /* starts at 1; a proof of 0 is no proof */
extern int      g_rsx_he_mode;    /* -1 = not read yet, 0 off, 1 on, 2 check */

/* Reads the toggle (once) and says so on stderr. Returns the mode. */
int  rsx_he_init(void);
void rsx_hash_epoch_bump_slow(int why);
/* Engine side. */
extern uint64_t g_rsx_he_checks, g_rsx_he_skips, g_rsx_he_skip_bytes, g_rsx_he_mismatches;
void rsx_he_note_mismatch(uint32_t guest_ea, uint64_t bytes, uint64_t proven, uint64_t fresh);
void rsx_he_frame(uint32_t frame);    /* frame boundary: bump + the 10 s stats line */
void rsx_he_report(const char* tag);  /* cumulative totals line (tests, shutdown) */

/* Before every guest-visible RSX-thread effect. Costs one load when off. */
static inline void rsx_hash_epoch_bump(int why)
{
    if (__builtin_expect(g_rsx_he_mode != 0, 0)) rsx_hash_epoch_bump_slow(why);
}

/* 0 off, 1 on, 2 check (first call reads the environment). */
static inline int rsx_he_mode(void)
{
    const int m = g_rsx_he_mode;
    return __builtin_expect(m >= 0, 1) ? m : rsx_he_init();
}

#ifdef __cplusplus
}
#endif

#endif
