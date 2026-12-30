/* bink_spu_native.c -- inFAMOUS 2 (BCES01143 v1.04): the Bink video frame decode of the RADG5 SPU thread, natively.
 * Switch build only (switch/natives/); written for this port, on top of engine/libs/video/bink_native.{c,h} (libavcodec's
 * Bink decoder with the coded-percent patch, the same C interface the inFAMOUS 1 port uses).
 *
 * What it replaces. The game statically links RAD's Bink; its video decode runs on one SPU thread group, "RADG5", whose
 * image (spu_0001_at_008BCE00, image id 2, ps3_retail/bink.spu.elf) the lift translates instruction by instruction. The
 * job entry (LS 0x758) copies the movie's HBINK header (344 bytes, r81), the BINKFRAMEBUFFERS descriptor (r3, 120
 * bytes), sets up a stream window over the compressed frame, runs the audio part and then, at its only call site (LS
 * 0xA94, link 0xA98), calls the frame decoder at LS 0xB490. This file takes over that function, and only that one: the
 * job entry, the audio and every hand-off with the PPU stay the lifted code. Per frame the guest decoder
 *   - reads the compressed packet (EA = HBINK+0xE8, size = HBINK+0x11C, every 32-bit word byte-reversed in memory),
 *   - reads the previous picture (the frame set desc[5]) when the frame is not a key frame and writes the new picture
 *     into the set desc[5]^1 (Y, then cR = V, then cB = U, pitch = plane width here),
 *   - takes HBINK+0xDC (r4). The game passes 0, and the decoder then counts every skipped block and returns in r3 the coded
 *     share of the blocks, the largest of the planes (libavcodec's patched coded-percent; frames 2..9 returned
 *     19 70 74 64 65 69 77 72). With a nonzero r4 it returns something else (100 in the host harness): not modelled.
 * The native does the same from the same inputs: libavcodec reconstructs the picture, the planes are written with the
 * SPU's own MFC PUT, r3 = that percentage. The registers r0, r1 and r80..r127 stay as they are, the volatile ones
 * (r2, r4..r79) are left alone as the SPU ABI allows (spu_native_register's contract), and no local-store byte the
 * caller reads afterwards is touched (only dead stack space below r1 is used as the DMA staging buffer).
 *
 * Exactness. A frame is decoded natively only when every input is one the model knows; anything else declines and the
 * lifted function runs, per call. Declines: a caller other than LS 0xA98, a descriptor or HBINK that is not the layout
 * above, a nonzero HBINK+0xDC, flags (HBINK+0x20 as passed in r10, BinkType r11) outside the verified sets, planes that are not 16-byte
 * aligned, tightly pitched and disjoint, a packet that is not a whole number of words, a previous picture in guest
 * memory that is not byte for byte what the native decoder wrote last (anything else wrote it; printed), an HBINK+0x130 block that
 * is not the modelled one (hz-0.138), and any libavcodec error. The decoder is always opened as BIKi: all 128 movies on the
 * disc are BIKi (RESULT.md); the revision is not read from the stream here. A key frame starts a fresh decoder (key frames never read the previous picture,
 * checked on every key frame of every game movie, RESULT.md); a movie can only be taken over at a key frame.
 *
 * Resuming. A frame depends on the previous picture only. When the native's own picture is stale (a declined frame, a mismatch)
 * and this frame's number follows the last one seen for the movie, the previous picture in guest memory (the lifted decoder
 * wrote it) is loaded as the decoder's reference and the frame is decoded natively. Otherwise the frame declines.
 *
 * PS3_NATIVE_BINK: 1 (default) native with the declines above, 0 the lifted decoder only, 2 a check run: every call
 * the model takes runs natively, then the state from before it is restored and the lifted function runs on it; the
 * pictures in guest memory, r3, the live local store (static data, the back-chain quad at r1, the register save area
 * under the job's caller's r1) and the registers a caller sees (r0, r1, r80..r127) are compared (the lifted result is
 * what stays; mismatches are counted and the first ones printed). The stats line (every 2048 calls) counts the calls
 * taken and, per reason, the ones declined.
 *
 * PS3_NATIVE_BINK_REAL_AREA: 0 (default) = the declines above, unchanged. 1 also accepts the HBINK+0x130 block the game really
 * passes for the 256x192 TV feed (k_game_area; run 190 printed it, the model's block is not what the game passes, so every TV
 * frame ran the lifted decoder on the RADG5 thread). With it on, the first declined call of each reason is also printed once
 * (the registers, the descriptor and HBINK words) and the stats line counts the frames that used the game's block. First run
 * it together with PS3_NATIVE_BINK=2 (every call is checked against the lifted decoder), then with PS3_NATIVE_BINK=1.
 *
 * Switch 2 port, 2026-12-30: with REAL_AREA on, a block that is neither the model's nor in k_game_area is taken on trial, and so
 * are the 1280x720 cutscene movies (PS3_NATIVE_BINK_FILM=0: not these). The block holds the decoder's own buffer sizes, which do
 * not enter the picture. On trial, the first TRIAL_FRAMES frames of a movie's buffers run both decoders as in the check run (the
 * lifted result stays); any difference gives that movie back to the lifted decoder for good, no difference takes it over. */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bink_native.h"
#include "spu_context.h"
#include "spu_helpers.h"

int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*));
/* the lifted function this file hooks (spu_0001_at_008BCE00, spu_lifter.py), called in the check run */
void spu_0001_at_008BCE00_spu_func_0000B490(spu_context* ctx);

enum {
    BINK_IMAGE = 2, FN_FRAME = 0xB490, CALL_LINK = 0xA98,
    MAX_SESSIONS = 8, MAX_W = 1280, MAX_H = 720, TV_W = 512, TV_H = 384, TRIAL_FRAMES = 4, MAX_SURFACE = MAX_W * MAX_H * 3 / 2, MAX_PACKET = 1 << 20, STAGE_BYTES = 16384, DMA_TAG = 29,
    HB_WIDTH = 0x00, HB_HEIGHT = 0x04, HB_FRAMENUM = 0x0C, HB_FLAGS = 0x20, HB_TYPE = 0x24, HB_TRACKS = 0x38,
    HB_DESC = 0xD0, HB_WORK = 0xDC, HB_DATA = 0xE8, HB_LSBUDGET = 0xF0, HB_SIZE = 0x11C, HB_KEY = 0x120, HB_AREA = 0x130,
    HB_BYTES = 344, DESC_BYTES = 120
};

/* The OpenFlags (HBINK+0x20, r10) and BinkType (HBINK+0x24, r11) values the game really passes are not known from the host
 * side. The model takes the bits the host harness showed (single-bit sweep, the whole set and 60 random subsets, on real
 * movies: RESULT.md) change neither the lifted picture nor its returned percentage, and declines every other bit:
 *   OpenFlags 0x200 (the guest then also tests r10 for the per-plane block count path), 0x8000 (that per-plane path:
 *   the returned percentage then is the coded share, not modelled), 0x20000 (luma only);
 *   BinkType 0x100000 (alpha plane).
 * That sweep ran with a nonzero HBINK+0xDC, where the lifted function returns 100 whatever the picture. */
#ifndef BINK_FLAGS_OK
#define BINK_FLAGS_OK 0xFFFD7DFFu
#endif
#ifndef BINK_TYPE_OK
#define BINK_TYPE_OK 0xFFEFFFFFu
#endif

enum Reason {
    R_CALLER, R_ARGS, R_DESC, R_FLAGS, R_PLANES, R_PACKET, R_NO_SESSION, R_SEQUENCE, R_PREV, R_BUDGET, R_OPEN, R_DECODE, R_STAGE,
    R_AREA, R_MEMORY, R_WORK, R_REFERENCE, R_COUNT
};
static const char* const k_reason[R_COUNT] = { "caller", "args", "descriptor", "flags", "planes", "packet", "no-session",
                                               "sequence", "previous-picture", "ls-budget", "open", "decode", "staging",
                                               "area-block", "memory", "work-buffer", "reference" };
static int s_area_logged;

/* The HBINK+0x130 block the game really passes, per movie size: the words at +0x00..+0x20 (the word at +0x24 is a pointer the
 * decoder does not read). Only the 256x192 TV feed is known (stderr of console run 190); the lifted decoder with exactly these
 * words gives libavcodec's picture on every frame of both feed movies (round5/bink/test/real_block.py). */
enum { AREA_WORDS = 9 };
static const struct { uint32_t w, h, word[AREA_WORDS]; } k_game_area[] = {
    { 256, 192, { 0x220, 0x210, 0xA40, 0x308, 0x220, 0x220, 0x440, 0x440, 0x840 } },
};
static int s_film = 1;                                    /* PS3_NATIVE_BINK_FILM */
static int s_real_area;                                   /* PS3_NATIVE_BINK_REAL_AREA, read once with s_mode */
static unsigned char s_decline_logged[R_COUNT];

typedef struct {
    int used;
    uint32_t id[8];                  /* width, height, the six plane buffers of both frame sets */
    BinkNative* nat;
    uint32_t last_fn;                /* HBINK frame number of the last picture decoded natively */
    uint32_t seen_fn;                /* HBINK frame number of the last call for this movie, taken or declined */
    int poisoned;
    int proved, rejected;            /* on trial: frames both decoders agreed on; 1 = they differed */
    size_t surf;
    uint8_t *last, *out, *pkt;
    size_t pkt_cap;
    uint64_t stamp, frames;
} Session;

static Session s_sess[MAX_SESSIONS];
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t s_stamp;
static int s_mode = -1;                                  /* PS3_NATIVE_BINK */
static unsigned long long s_calls, s_native, s_declined[R_COUNT], s_cmp, s_bad, s_sessions_opened, s_game_area_frames, s_resumed;
static _Thread_local int t_in_check;
static int s_logged_first;

#define ADD(f, n) __atomic_fetch_add(&(f), (n), __ATOMIC_RELAXED)

/* ---------------------------------------------------------------- local store and MFC helpers */
static inline uint32_t ls32(const spu_context* ctx, uint32_t a) { return spu_ls_read32(ctx, a); }
static inline uint32_t reg(const spu_context* ctx, int r) { return ctx->gpr[r]._u32[0]; }
static inline int ls_ok(uint32_t a, uint32_t n) { return !(a & 15u) && (uint64_t)a + n <= SPU_LS_SIZE; }

/* one MFC transfer of up to STAGE_BYTES through the staging buffer, then wait for its tag */
static void mfc_move(spu_context* ctx, uint32_t cmd, uint32_t lsa, uint32_t ea, uint32_t size)
{
    spu_wrch(ctx, MFC_LSA, spu_make_preferred_u32(lsa));
    spu_wrch(ctx, MFC_EAH, spu_make_preferred_u32(0));
    spu_wrch(ctx, MFC_EAL, spu_make_preferred_u32(ea));
    spu_wrch(ctx, MFC_Size, spu_make_preferred_u32(size));
    spu_wrch(ctx, MFC_TagID, spu_make_preferred_u32(DMA_TAG));
    spu_wrch(ctx, MFC_Cmd, spu_make_preferred_u32(cmd));
    spu_wrch(ctx, MFC_WrTagMask, spu_make_preferred_u32(1u << DMA_TAG));
    spu_wrch(ctx, MFC_WrTagUpdate, spu_make_preferred_u32(2));
    (void)spu_rdch(ctx, MFC_RdTagStat);
}

/* guest memory <-> buffer, EA 16-byte aligned, size a multiple of 16, through the staging buffer at LS `stage` */
static void guest_read(spu_context* ctx, uint32_t stage, uint32_t ea, uint8_t* dst, uint32_t size)
{
    for (uint32_t done = 0; done < size; done += STAGE_BYTES) {
        const uint32_t n = size - done < STAGE_BYTES ? size - done : STAGE_BYTES;
        mfc_move(ctx, MFC_GET_CMD, stage, ea + done, n);
        memcpy(dst + done, ctx->ls + stage, n);
    }
}
static void guest_write(spu_context* ctx, uint32_t stage, uint32_t ea, const uint8_t* src, uint32_t size)
{
    for (uint32_t done = 0; done < size; done += STAGE_BYTES) {
        const uint32_t n = size - done < STAGE_BYTES ? size - done : STAGE_BYTES;
        memcpy(ctx->ls + stage, src + done, n);
        mfc_move(ctx, MFC_PUT_CMD, stage, ea + done, n);
    }
}

/* ---------------------------------------------------------------- sessions */
static void session_free(Session* s)
{
    if (s->nat) bink_native_close(s->nat);
    free(s->last); free(s->out); free(s->pkt);
    memset(s, 0, sizeof *s);
}

static Session* session_find(const uint32_t id[8])
{
    for (int i = 0; i < MAX_SESSIONS; i++)
        if (s_sess[i].used && !memcmp(s_sess[i].id, id, sizeof s_sess[i].id)) return &s_sess[i];
    return NULL;
}

static Session* session_new(const uint32_t id[8], size_t surf)
{
    Session* v = NULL;
    for (int i = 0; i < MAX_SESSIONS && !v; i++)
        if (!s_sess[i].used) v = &s_sess[i];
    if (!v) {                                           /* all taken: drop the least recently used */
        v = &s_sess[0];
        for (int i = 1; i < MAX_SESSIONS; i++)
            if (s_sess[i].stamp < v->stamp) v = &s_sess[i];
        session_free(v);
    }
    memcpy(v->id, id, sizeof v->id);
    v->used = 1;
    v->surf = surf;
    v->last = malloc(surf);
    v->out = malloc(surf);
    if (!v->last || !v->out) { session_free(v); return NULL; }
    return v;
}

/* ---------------------------------------------------------------- the model */
typedef struct {
    uint32_t w, h, bank, dst, other, tracks, fn, key, pkt_ea, pkt_size;
    uint32_t dst_ea[3], prev_ea[3];       /* Y, V (cR), U (cB) */
    uint32_t id[8];
    size_t surf, ysz, csz;
    int trial;                            /* a block or a size not verified yet */
    int game_area;                        /* the HBINK+0x130 block was the game's own (k_game_area), not the model's */
} Job;

/* 1 when the block at `area` is the one the game passes for a w x h movie (k_game_area) and PS3_NATIVE_BINK_REAL_AREA is on */
static int area_is_game_block(const spu_context* ctx, uint32_t area, uint32_t w, uint32_t h)
{
    if (!s_real_area) return 0;
    for (size_t i = 0; i < sizeof k_game_area / sizeof k_game_area[0]; i++) {
        if (k_game_area[i].w != w || k_game_area[i].h != h) continue;
        for (uint32_t k = 0; k < AREA_WORDS; k++)
            if (ls32(ctx, area + 4 * k) != k_game_area[i].word[k]) return 0;
        return 1;
    }
    return 0;
}

/* what the call is: 0 = the model takes it, else the decline reason + 1 */
static int parse_job(spu_context* ctx, Job* j)
{
    j->game_area = j->trial = 0;
    if (reg(ctx, 0) != CALL_LINK) return R_CALLER + 1;
    const uint32_t desc = reg(ctx, 3), cmd = reg(ctx, 81);
    if (!ls_ok(desc, DESC_BYTES) || !ls_ok(cmd, HB_BYTES)) return R_ARGS + 1;
    if (reg(ctx, 9) != cmd + HB_AREA || reg(ctx, 4) != ls32(ctx, cmd + HB_WORK) || reg(ctx, 5) != ls32(ctx, cmd + HB_LSBUDGET) ||
        reg(ctx, 7) != ls32(ctx, cmd + HB_KEY) || reg(ctx, 11) != ls32(ctx, cmd + HB_TYPE))
        return R_ARGS + 1;
    const uint32_t flags = reg(ctx, 10), type = reg(ctx, 11);
    uint32_t flags_ok = BINK_FLAGS_OK, type_ok = BINK_TYPE_OK;
#ifdef BINK_TEST_MUTATION     /* host tests: the accepted bit sets from the environment, to measure which bits matter */
    if (getenv("BINK_FLAGS_OKMASK")) flags_ok = (uint32_t)strtoul(getenv("BINK_FLAGS_OKMASK"), 0, 0);
    if (getenv("BINK_TYPE_OKMASK")) type_ok = (uint32_t)strtoul(getenv("BINK_TYPE_OKMASK"), 0, 0);
#endif
    /* r10 already carries the job flags: the job entry ORs 0x200 into it when the job's bit 0 is clear and 0x20000 when its
     * bit 1 is clear (job flags 1, 2 and 0 give pictures that are not the full decode), both outside the accepted set */
    if ((flags & ~flags_ok) || (type & ~type_ok)) return R_FLAGS + 1;
    if (reg(ctx, 4)) return R_WORK + 1;          /* HBINK+0xDC: the returned percentage is modelled for 0 only */
    j->w = ls32(ctx, desc + 4);
    j->h = ls32(ctx, desc + 8);
    /* sizes: every gameplay movie is 128x96, 256x144 or 256x192; the cutscene movies are 1280x720 (on trial: the host harness
     * could not reproduce the PPU's inputs for them) */
    if ((j->w > TV_W || j->h > TV_H) && (!s_real_area || !s_film)) return R_DESC + 1;
    if (!j->w || !j->h || (j->w & 15u) || (j->h & 15u) || j->w > MAX_W || j->h > MAX_H || j->w != ls32(ctx, cmd + HB_WIDTH) ||
        j->h != ls32(ctx, cmd + HB_HEIGHT) || ls32(ctx, desc) != 2 || ls32(ctx, desc + 12) != j->w / 2 ||
        ls32(ctx, desc + 16) != j->h / 2)
        return R_DESC + 1;
    {   /* hz-0.138 (review M1): the block at HBINK+0x130 (r9) that the lifted decoder reads. The host harness could only make the
         * lifted picture equal libavcodec's with +0x130 = 2*width, +0x134 = height, +0x138..+0x14C = width*height/4; the values the
         * game really passes are not known, so any other block declines (and the first one is printed, to learn them). */
        const uint32_t a = cmd + HB_AREA, q = j->w * j->h / 4;
        int bad = ls32(ctx, a) != 2 * j->w || ls32(ctx, a + 4) != j->h;
        for (uint32_t o = 8; o <= 0x1C && !bad; o += 4) bad = ls32(ctx, a + o) != q;
        if (bad && area_is_game_block(ctx, a, j->w, j->h)) { bad = 0; j->game_area = 1; }
        if (bad && s_real_area) {
            int sizes = 1;                               /* nine buffer sizes: whole quadwords inside the local store */
            for (uint32_t k = 0; k < AREA_WORDS && sizes; k++) {
                const uint32_t v = ls32(ctx, a + 4 * k);
                sizes = v && !(v & 7u) && v < SPU_LS_SIZE;
            }
            if (sizes) { bad = 0; j->game_area = 1; j->trial = 1; }
        }
        if (j->w > TV_W || j->h > TV_H) j->trial = 1;
        if (bad) {
            if (!__atomic_exchange_n(&s_area_logged, 1, __ATOMIC_RELAXED)) {
                fprintf(stderr, "[bink-native] HBINK+0x130 block not the modelled one (%ux%u), declined:", j->w, j->h);
                for (uint32_t o = 0; o < 0x28; o += 4) fprintf(stderr, " %08X", ls32(ctx, a + o));
                fputc('\n', stderr);
            }
            return R_AREA + 1;
        }
    }
    j->bank = ls32(ctx, desc + 20);
    if (j->bank > 1) return R_DESC + 1;
    j->dst = j->bank ^ 1u;
    j->other = j->bank;
    j->ysz = (size_t)j->w * j->h;
    j->csz = j->ysz / 4;
    j->surf = j->ysz + 2 * j->csz;
    if (j->surf > MAX_SURFACE || (j->ysz >> 6) < 100) return R_DESC + 1;
    for (uint32_t s = 0; s < 2; s++) {
        const uint32_t p = 24 + 48 * s;            /* BINKFRAMEPLANESET: Y, cR, cB, A; {Allocate, Buffer, Pitch} */
        const uint32_t ea[3] = { ls32(ctx, desc + p + 4), ls32(ctx, desc + p + 16), ls32(ctx, desc + p + 28) };
        const uint32_t pitch[3] = { ls32(ctx, desc + p + 8), ls32(ctx, desc + p + 20), ls32(ctx, desc + p + 32) };
        if (pitch[0] != j->w || pitch[1] != j->w / 2 || pitch[2] != j->w / 2) return R_PLANES + 1;
        for (int k = 0; k < 3; k++) {
            if (!ea[k] || (ea[k] & 15u)) return R_PLANES + 1;
            j->id[2 + 3 * s + k] = ea[k];
            if (s == j->dst) j->dst_ea[k] = ea[k]; else j->prev_ea[k] = ea[k];
        }
    }
    j->id[0] = j->w; j->id[1] = j->h;
    /* the six planes may not overlap each other */
    {
        uint64_t lo[6], hi[6];
        for (int k = 0; k < 3; k++) {
            const uint64_t n = k ? j->csz : j->ysz;
            lo[k] = j->dst_ea[k]; hi[k] = lo[k] + n;
            lo[3 + k] = j->prev_ea[k]; hi[3 + k] = lo[3 + k] + n;
        }
        for (int a = 0; a < 6; a++)
            for (int b = a + 1; b < 6; b++)
                if (lo[a] < hi[b] && lo[b] < hi[a]) return R_PLANES + 1;
        for (int a = 0; a < 6; a++)
            if (hi[a] > 0xFFFFFFF0ull) return R_PLANES + 1;
    }
    j->pkt_ea = ls32(ctx, cmd + HB_DATA);
    j->pkt_size = ls32(ctx, cmd + HB_SIZE);
    j->tracks = ls32(ctx, cmd + HB_TRACKS);
    j->fn = ls32(ctx, cmd + HB_FRAMENUM);
    j->key = ls32(ctx, cmd + HB_KEY) & 1u;
    if (!j->pkt_ea || (j->pkt_ea & 3u) || !j->pkt_size || j->pkt_size > MAX_PACKET || (j->pkt_size & 3u) || j->tracks > 255 ||
        (uint64_t)j->pkt_ea + j->pkt_size + 16 > 0xFFFFFFF0ull)
        return R_PACKET + 1;
    /* the staging buffer: dead stack below r1, 16 KB, and the lifted decoder's own frames would use that space */
    if (ctx->gpr[1]._u32[0] < 0x1A000u + 0x8000u || ctx->gpr[1]._u32[0] > SPU_LS_SIZE) return R_BUDGET + 1;
    /* the lifted frame function returns at once without decoding when 2*r5 + 1408 + 16*(a plane block count) exceeds the
     * stack budget in r1's second word (0x4820 prologue); the model declines instead of reproducing that edge */
    if ((uint64_t)reg(ctx, 5) * 2 + 4096 > ctx->gpr[1]._u32[1]) return R_BUDGET + 1;
    return 0;
}

static inline uint32_t stage_lsa(const spu_context* ctx) { return (ctx->gpr[1]._u32[0] - 0x6000u) & ~127u; }

static void read_previous(spu_context* ctx, uint32_t stage, const Job* j, uint8_t* dst)
{
    guest_read(ctx, stage, j->prev_ea[0], dst, (uint32_t)j->ysz);
    guest_read(ctx, stage, j->prev_ea[1], dst + j->ysz, (uint32_t)j->csz);
    guest_read(ctx, stage, j->prev_ea[2], dst + j->ysz + j->csz, (uint32_t)j->csz);
}

enum { MISMATCH_LINES = 16 };

/* the previous picture in guest memory is not the one the native wrote: where, and in which buffer */
static void log_mismatch(const Job* j, const uint8_t* guest, const uint8_t* ours, uint32_t last_fn)
{
    static unsigned long long logged;
    if (ADD(logged, 1) >= MISMATCH_LINES) return;
    size_t first = 0, count = 0;
    for (size_t i = 0; i < j->surf; i++)
        if (guest[i] != ours[i] && !count++) first = i;
    const int plane = first < j->ysz ? 0 : first < j->ysz + j->csz ? 1 : 2;
    const size_t at = first - (plane ? j->ysz + (size_t)(plane - 1) * j->csz : 0);
    const uint32_t width = plane ? j->w / 2 : j->w, x = (uint32_t)(at % width), y = (uint32_t)(at / width);
    fprintf(stderr, "[bink-native] previous picture differs: frame %u (last native %u), plane %s, first 8x8 block (%u,%u), pixel (%u,%u) "
            "guest %02X native %02X, %zu bytes differ; guest buffer set %u (desc[5]) at EA %08X, this frame writes set %u\n",
            j->fn, last_fn, plane == 0 ? "Y" : plane == 1 ? "V" : "U", x / 8, y / 8, x, y, guest[first], ours[first], count,
            j->other, j->prev_ea[plane], j->dst);
}

#ifdef BINK_TEST_MUTATION
/* host tests: BINK_BREAK="frame:len,..." len > 0 declines len frames from `frame` on; len 0 changes a byte of the native's
 * remembered picture at `frame`, which must show as a previous-picture mismatch */
static int test_break(uint32_t fn)
{
    for (const char* p = getenv("BINK_BREAK"); p && *p; ) {
        char* end;
        const uint32_t at = (uint32_t)strtoul(p, &end, 10);
        const uint32_t len = *end == ':' ? (uint32_t)strtoul(end + 1, &end, 10) : 0;
        if (len ? fn >= at && fn < at + len : fn == at) return (int)len ? 1 : 2;
        p = *end ? end + 1 : end;
    }
    return 0;
}
#endif

/* decode into s->out: returns 0 and the percentage in *pct, or a decline reason + 1. s is locked by the caller. */
static int decode_job(spu_context* ctx, Job* j, Session** out_s, int* pct)
{
    Session* s = session_find(j->id);
    const uint32_t stage = stage_lsa(ctx);
    if (!s) {
        if (!j->key) return R_NO_SESSION + 1;
        if (!(s = session_new(j->id, j->surf))) return R_OPEN + 1;
    } else if (j->key) {
        if (s->nat) { bink_native_close(s->nat); s->nat = NULL; }      /* a fresh decoder at every key frame */
        s->poisoned = 0;
    }
    if (s->rejected) return R_AREA + 1;
    s->stamp = ++s_stamp;
    const uint32_t seen = s->seen_fn;
    s->seen_fn = j->fn;
    if (!s->nat) {
        if (!j->key) return R_NO_SESSION + 1;
        s->nat = bink_native_open(0x694b4942u, j->w, j->h, 0);
        if (!s->nat) { session_free(s); return R_OPEN + 1; }
        ADD(s_sessions_opened, 1);
    }
    if (s->poisoned) return R_SEQUENCE + 1;
#ifdef BINK_TEST_MUTATION
    const int broken = test_break(j->fn);
    if (broken == 1) return R_SEQUENCE + 1;
    if (broken == 2) s->last[j->ysz / 2] ^= 1;
#endif
    if (!j->key && j->fn == s->last_fn + 1) {
        /* the previous picture the guest would read must be what this decoder wrote */
        uint8_t* tmp = s->out;                                   /* scratch: overwritten by the decode below */
        read_previous(ctx, stage, j, tmp);
        if (memcmp(tmp, s->last, j->surf)) {
            log_mismatch(j, tmp, s->last, s->last_fn);
            s->last_fn = j->fn - 2;                              /* stale: the next frame loads the guest's picture */
            return R_PREV + 1;
        }
    } else if (!j->key) {
        if (j->fn != seen + 1) return R_SEQUENCE + 1;
        read_previous(ctx, stage, j, s->last);
#ifdef BINK_TEST_MUTATION     /* negative control: the picture before the previous one (the buffer this frame will overwrite) */
        if (getenv("BINK_RESUME_WRONG"))
            guest_read(ctx, stage, j->dst_ea[0], s->last, (uint32_t)j->ysz);
#endif
        if (bink_native_set_reference(s->nat, s->last, s->surf)) return R_REFERENCE + 1;
        ADD(s_resumed, 1);
    }
    if (s->pkt_cap < j->pkt_size + 16) {
        uint8_t* p = realloc(s->pkt, j->pkt_size + 16);
        if (!p) return R_PACKET + 1;
        s->pkt = p; s->pkt_cap = j->pkt_size + 16;
    }
    {   /* the packet: every 32-bit word is byte-reversed in guest memory (a little-endian file read by a big-endian PPU/SPU) */
        const uint32_t a0 = j->pkt_ea & ~15u, lead = j->pkt_ea - a0;
        const uint32_t span = (lead + j->pkt_size + 15u) & ~15u;
        uint32_t done = 0;
        while (done < span) {
            const uint32_t n = span - done < STAGE_BYTES ? span - done : STAGE_BYTES;
            mfc_move(ctx, MFC_GET_CMD, stage, a0 + done, n);
            for (uint32_t i = 0; i < n; i++) {
                const int64_t pos = (int64_t)done + i - lead;           /* byte index in the packet */
                if (pos >= 0 && pos < (int64_t)j->pkt_size) s->pkt[(pos & ~3) + 3 - (pos & 3)] = ctx->ls[stage + i];
            }
            done += n;
        }
    }
    int percent = bink_native_decode(s->nat, s->pkt, j->pkt_size, j->tracks, s->out, s->surf);
    if (percent < 0 || percent > 100) { s->poisoned = 1; return R_DECODE + 1; }
#ifdef BINK_TEST_MUTATION     /* host tests only: a seeded bug the comparison must catch (BINK_MUT=<frame>:<what>) */
    {
        const char* m = getenv("BINK_MUT");
        if (m && (uint32_t)atoi(m) == j->fn) {
            const char* what = strchr(m, ':');
            if (what && what[1] == 'p') s->out[17] ^= 1;               /* one bit of one luma pixel */
            else if (what && what[1] == 'c') { s->out[j->ysz + 5] += 1; }   /* a chroma sample */
        }
    }
#endif
    *pct = percent;
#ifdef BINK_TEST_MUTATION
    { const char* m = getenv("BINK_MUT"); const char* c = m ? strchr(m, ':') : NULL;
      if (c && c[1] == 'r' && (uint32_t)atoi(m) == j->fn) *pct += 1; }          /* the returned percentage off by one */
#endif
    *out_s = s;
    return 0;
}

static void commit(spu_context* ctx, Job* j, Session* s, int pct, int write)
{
    if (write) {
        const uint32_t stage = stage_lsa(ctx);
        guest_write(ctx, stage, j->dst_ea[0], s->out, (uint32_t)j->ysz);
        guest_write(ctx, stage, j->dst_ea[1], s->out + j->ysz, (uint32_t)j->csz);
        guest_write(ctx, stage, j->dst_ea[2], s->out + j->ysz + j->csz, (uint32_t)j->csz);
    }
    uint8_t* t = s->last; s->last = s->out; s->out = t;
    s->last_fn = j->fn;
    s->frames++;
    memset(&ctx->gpr[3], 0, sizeof ctx->gpr[3]);
    ctx->gpr[3]._u32[0] = (uint32_t)pct;
}

/* ---------------------------------------------------------------- entry */
static void stats(void)
{
    fprintf(stderr, "[bink-native] %llu calls: %llu native (%llu key-frame decoder opens, %llu resumed from the guest's picture)",
            s_calls, s_native, s_sessions_opened, s_resumed);
    if (s_real_area) fprintf(stderr, ", %llu with the game's HBINK+0x130 block", s_game_area_frames);
    for (int r = 0; r < R_COUNT; r++)
        if (s_declined[r]) fprintf(stderr, ", declined %s %llu", k_reason[r], s_declined[r]);
    if (s_mode == 2) fprintf(stderr, "; check run: %llu compared, %llu differ", s_cmp, s_bad);
    fputc('\n', stderr);
}

/* PS3_NATIVE_BINK_REAL_AREA only: the first declined call of each reason with the words the model looked at, so one console
 * run names every remaining mismatch. The area block has its own line in parse_job. */
static void log_first_decline(const spu_context* ctx, int reason)
{
    if (!s_real_area || reason == R_AREA || __atomic_exchange_n(&s_decline_logged[reason], 1, __ATOMIC_RELAXED)) return;
    const uint32_t desc = reg(ctx, 3), cmd = reg(ctx, 81);
    fprintf(stderr, "[bink-native] first decline (%s): r0 %08X r1 %08X/%08X r3 %08X r4 %08X r5 %08X r7 %08X r9 %08X r10 %08X r11 %08X r81 %08X\n",
            k_reason[reason], reg(ctx, 0), reg(ctx, 1), ctx->gpr[1]._u32[1], desc, reg(ctx, 4), reg(ctx, 5), reg(ctx, 7),
            reg(ctx, 9), reg(ctx, 10), reg(ctx, 11), cmd);
    if (ls_ok(desc, DESC_BYTES)) {
        fprintf(stderr, "[bink-native]   descriptor:");
        for (uint32_t o = 0; o < DESC_BYTES; o += 4) fprintf(stderr, " %08X", ls32(ctx, desc + o));
        fputc('\n', stderr);
    }
    if (ls_ok(cmd, HB_BYTES)) {
        static const uint32_t k_word[] = { HB_WIDTH, HB_HEIGHT, HB_FRAMENUM, HB_FLAGS, HB_TYPE, HB_TRACKS, HB_DESC, HB_WORK, HB_DATA,
                                           HB_LSBUDGET, HB_SIZE, HB_KEY };
        fprintf(stderr, "[bink-native]   HBINK (+offset:word):");
        for (size_t i = 0; i < sizeof k_word / sizeof k_word[0]; i++) fprintf(stderr, " +%X:%08X", k_word[i], ls32(ctx, cmd + k_word[i]));
        fputc('\n', stderr);
    }
}

static int bink_entry(spu_context* ctx)
{
    if (__builtin_expect(__atomic_load_n(&s_mode, __ATOMIC_ACQUIRE) < 0, 0)) {
        const char* area = getenv("PS3_NATIVE_BINK_REAL_AREA");
        const char* film = getenv("PS3_NATIVE_BINK_FILM");
        __atomic_store_n(&s_film, !(film && film[0] == '0'), __ATOMIC_RELAXED);
        __atomic_store_n(&s_real_area, area && area[0] == '1', __ATOMIC_RELAXED);      /* published by the s_mode exchange below */
        const char* e = getenv("PS3_NATIVE_BINK");
        int m = e && e[0] ? (e[0] == '2' ? 2 : e[0] != '0') : 1, unset = -1;
        if (__atomic_compare_exchange_n(&s_mode, &unset, m, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            fprintf(stderr, "[bink-native] RADG5 frame decode 0x%X: %s%s\n", FN_FRAME,
                    m == 2 ? "check run against the lifted decoder" : m ? "native (declines to the lifted decoder)" : "off",
                    s_real_area ? ", the game's HBINK+0x130 block of the TV feeds accepted, others and the films on trial" : "");
    }
    if (!s_mode || t_in_check) return 0;
    const unsigned long long n = ADD(s_calls, 1) + 1;
    Job j;
    int why = parse_job(ctx, &j);
    int ok = 0, pct = 0;
    Session* s = NULL;
    const uint32_t tag_mask0 = ctx->mfc_tag_mask;   /* hz-0.138 (review M2): a decline after the model's DMAs leaves the mask as it was */
    pthread_mutex_lock(&s_lock);
    if (!why) {
        why = decode_job(ctx, &j, &s, &pct);
        ok = !why;
        if (!ok) ctx->mfc_tag_mask = tag_mask0;
    }
    const int trial = ok && s_mode == 1 && j.trial && s->proved < TRIAL_FRAMES;
    if (ok && s_mode == 1 && !trial) {
        commit(ctx, &j, s, pct, 1);
        ADD(s_native, 1);
        if (j.game_area) ADD(s_game_area_frames, 1);
        if (!s_logged_first) { s_logged_first = 1; fprintf(stderr, "[bink-native] first native frame: %ux%u, %u byte packet\n", j.w, j.h, j.pkt_size); }
    } else if (ok) {
        /* check run. The model runs for real (planes written, the staging buffer used) and its local store and registers are
         * kept; the state from before it is restored and the lifted function runs on that; then the pictures, r3, the live
         * local store (the static data below 0x1A000 and everything from r1 up: the caller's frames) and the registers a
         * caller sees (r0, r1, r80..r127) are compared. Everything below r1 is dead stack on return. */
        uint8_t* ls0 = malloc(SPU_LS_SIZE);
        uint8_t* ls1 = malloc(SPU_LS_SIZE);
        uint8_t* nat = malloc(j.surf);
        uint8_t* g = malloc(j.surf);
        if (!ls0 || !ls1 || !nat || !g) {   /* hz-0.138 (review): no memory for the check: the lifted function runs alone */
            free(ls0); free(ls1); free(nat); free(g);
            ctx->mfc_tag_mask = tag_mask0;
            ADD(s_declined[R_MEMORY], 1);
            pthread_mutex_unlock(&s_lock);
            if (!(n & 2047)) stats();
            return 0;
        }
        u128 g0[128], g1[128];
        const uint32_t r1_entry = ctx->gpr[1]._u32[0];
        memcpy(ls0, ctx->ls, SPU_LS_SIZE);
        memcpy(g0, ctx->gpr, sizeof g0);
        commit(ctx, &j, s, pct, 1);                          /* s->last is now the native picture */
        memcpy(nat, s->last, j.surf);
        memcpy(ls1, ctx->ls, SPU_LS_SIZE);
        memcpy(g1, ctx->gpr, sizeof g1);
        memcpy(ctx->ls, ls0, SPU_LS_SIZE);
        memcpy(ctx->gpr, g0, sizeof g0);
        const uint32_t saved_r0 = ctx->gpr[0]._u32[0];
        const int32_t saved_img = (int32_t)ctx->image_id;
        t_in_check = 1;
        ctx->host_depth++;
        spu_0001_at_008BCE00_spu_func_0000B490(ctx);
        spu_drain_call(ctx, saved_r0);
        ctx->host_depth--;
        spu_img_restore(ctx, saved_img);
        t_in_check = 0;
        const uint32_t guest_pct = ctx->gpr[3]._u32[0];
        const uint32_t stage = stage_lsa(ctx);
        guest_read(ctx, stage, j.dst_ea[0], g, (uint32_t)j.ysz);
        guest_read(ctx, stage, j.dst_ea[1], g + j.ysz, (uint32_t)j.csz);
        guest_read(ctx, stage, j.dst_ea[2], g + j.ysz + j.csz, (uint32_t)j.csz);
        const int bad_pix = memcmp(g, nat, j.surf) != 0, bad_pct = guest_pct != (uint32_t)pct;
        int bad_state = 0;
        long first_ls = -1;
        {
            /* What the job entry reads after the call returns (lifted 0xA98..0xB44): the static data, the back-chain quad at
             * r1 (it holds the job's own caller's r1, main_r1), and the register save area under main_r1 and the frame
             * above it. The window frame the lifted function consumes (its buffer, the stream state, the descriptor and
             * HBINK copies) and the LR save slot at r1+0x10 are dead from the return on. */
            const uint32_t a1 = r1_entry & ~15u;
            const uint32_t main_r1 = ls32(ctx, a1);
            const uint32_t live_lo = main_r1 > 0xC0 && main_r1 < SPU_LS_SIZE ? main_r1 - 0xC0 : a1;   /* r80..r127 saved at -0x10..-0xC0 */
            for (uint32_t a = 0; a < SPU_LS_SIZE && first_ls < 0; a++)
                if ((a < 0x1A000u || (a >= a1 && a < a1 + 0x10u) || a >= live_lo) && ls1[a] != ctx->ls[a]) first_ls = a;
        }
        if (first_ls >= 0) bad_state = 1;
        for (int r = 0; r < 128; r++) {
            if (r == 3 || (r > 1 && r < 80)) continue;
            if (memcmp(&g1[r], &ctx->gpr[r], sizeof g1[r])) { bad_state = 2 + r; break; }
        }
        ADD(s_cmp, 1);
#ifdef BINK_TEST_MUTATION
        if (getenv("BINK_VERBOSE")) fprintf(stderr, "[bink-native] frame %u key %u packet %u: percent native %d lifted %u %s\n", j.fn, j.key, j.pkt_size, pct, guest_pct, bad_pix ? "PICTURE DIFFERS" : "");
#endif
        if (bad_pix || bad_pct || bad_state) {
            const unsigned long long nb = ADD(s_bad, 1) + 1;
            if (nb <= 8)
                fprintf(stderr, "[bink-native] check DIFFER #%llu: frame %u %ux%u key %u: picture %s, percent native %d lifted %u, "
                        "live local store %s (first byte %#lx), callee-saved registers %s (r%d)\n", nb, j.fn, j.w, j.h, j.key,
                        bad_pix ? "differs" : "same", pct, guest_pct, first_ls >= 0 ? "differs" : "same", first_ls < 0 ? 0L : first_ls,
                        bad_state > 1 ? "differ" : "same", bad_state > 1 ? bad_state - 2 : 0);
            if (trial) {
                s->rejected = 1;
                fprintf(stderr, "[bink-native] %ux%u: the decoders differ, this movie stays with the lifted one\n", j.w, j.h);
            }
            if (bad_pix) s->last_fn = j.fn - 1u;          /* stale: the next call loads the guest's picture */
        } else {
            ADD(s_native, 1);
            if (j.game_area) ADD(s_game_area_frames, 1);
            if (trial && ++s->proved == TRIAL_FRAMES) {
                fprintf(stderr, "[bink-native] %ux%u: %d frames equal to the lifted decoder's, native from here on (block", j.w, j.h, TRIAL_FRAMES);
                for (uint32_t o = 0; o < 4 * AREA_WORDS; o += 4) fprintf(stderr, " %X", ls32(ctx, reg(ctx, 81) + HB_AREA + o));
                fprintf(stderr, ")\n");
            }
        }
        free(nat); free(g); free(ls0); free(ls1);
        pthread_mutex_unlock(&s_lock);
        if (!(n & 2047)) stats();
        return 1;                                            /* the lifted function already did the call's work */
    } else {
        ADD(s_declined[why - 1], 1);
        log_first_decline(ctx, why - 1);
    }
    pthread_mutex_unlock(&s_lock);
    if (!(n & 2047)) stats();
    return ok;
}

__attribute__((constructor)) static void bink_register(void)
{
    spu_native_register(BINK_IMAGE, FN_FRAME, bink_entry);
}

#ifdef BINK_TEST_MUTATION      /* host tests: the totals when the process ends */
__attribute__((destructor)) static void bink_final_stats(void)
{
    if (s_calls) stats();
}
#endif
