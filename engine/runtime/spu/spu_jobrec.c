/* SPU job record / replay equivalence checker. See spu_jobrec.h for the modes.
 *
 * The unit of recording is one call of a WWS job module by the job manager
 * (pm_wwsjob, the lifted policy module): its `bisle` at LS 0x3214 branches to
 * the job's entry in the job code buffer (0x4000+, the resident job overlay)
 * with interrupts enabled and the return address 0x3218 in r0, and the job runs
 * until it returns there. Everything in between -- the job, the job-manager API
 * calls it makes, and the job manager's interrupt handler, which runs inside the
 * job whenever a DMA-list stall notification is pending -- is one record.
 *
 * What comes from outside the SPU while it runs is recorded and served back on
 * replay: the values of channel reads and counts that other processors or the
 * host clock feed (event status, signal notification, the decrementer, the
 * inbound mailbox, the outbound mailbox counts), the bytes each DMA GET
 * delivered, and each atomic's outcome. Everything else the runtime computes
 * again from the job's own state, and the result is compared with what it
 * computed in the recording. What the job writes out -- channel writes, DMA PUT
 * bytes, atomics' store data -- is compared as it happens; the final local
 * store, register file and runtime context are compared at the end.
 *
 * Interrupts. The handler's operations form their own stream (ctx->irq_saved is
 * set between the take and its iret); each stream is matched in order on its
 * own, so a build whose lifted code takes the same interrupt at another point of
 * the job (merged chunks have fewer interrupt check points) still lines up
 * operation for operation. */
#include "spu_context.h"
#include "spu_dma.h"
#include "spu_jobrec.h"
#include "spurs_native.h"        /* PS3_SPURS_NATIVE_JOBS probe: libs/spurs/spurs_native.c */
#include "spurs_pm_native.h"     /* PS3_SPURS_NATIVE_PM: the policy module's job-to-job window, natively (spurs_pm_native.c) */
#include "spu_edge_mesh.h"       /* the console-mode replay's counters and checks */
#include "ps3emu/ps3_ftrace.h"   /* PS3_FT_SPU_JOB: one span per job call (stats mode) */
#include "../platform/win32_compat.h"
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sched.h>
#include <dirent.h>   /* the replay's directory scan */
#include "../platform/msvc_compat.h"   /* _fseeki64/_ftelli64, _aligned_malloc/_aligned_free */
#endif

/* The path separator in the recording folder's file names. */
#ifdef _WIN32
#define JR_SEP   '\\'
#define JR_SEP_S "\\"
#else
#define JR_SEP   '/'
#define JR_SEP_S "/"
#endif

volatile int g_spu_jobrec_mode = 0;
volatile int g_spu_spursnat = 0;   /* PS3_SPURS_NATIVE_JOBS probe (spurs_native.c); see spu_jobrec.h */

extern void spu_indirect_branch(spu_context* ctx);
extern void spu_drain_call(spu_context* ctx, uint32_t return_pc);
extern int  spu_run_with_halt(void (*entry)(spu_context*), spu_context* ctx);
extern void spu_halt(spu_context* ctx);
extern void spu_mfc_release(spu_context* ctx);
extern void spu_overlay_note_get(spu_context*, uint32_t, const uint8_t*, uint32_t);
extern uint32_t spu_interp_run_until(spu_context* ctx, uint32_t start_lsa, uint32_t stop_lsa);

/* PS3_JOBREPLAY_INTERP=1: replay on the SPU interpreter (spu_interp.c) instead of
 * the lifted code -- a third opinion on the lifter (control flow, register use,
 * merged chunks), which shares only the instruction helpers with it. The
 * interpreter takes no interrupts, so only recordings that took none are run. */
static int s_interp = 0;

/* ------------------------------------------------------------------------- */
/* Recording format                                                          */
/* ------------------------------------------------------------------------- */
#define JR_MAGIC   "PS3JREC1"
#define JR_VERSION 1u
#define JR_CODE_SLOTS 16   /* recorded resident code slots: the format's own size, independent of SPU_RESIDENT_CODE_SLOTS */
_Static_assert(SPU_RESIDENT_CODE_SLOTS >= JR_CODE_SLOTS, "live slots must cover the recorded ones");
#define JR_MAX_OVL 512

enum { JR_SKIP_RDCH = 1, JR_SKIP_RCHCNT = 2, JR_SKIP_WRCH = 4, JR_SKIP_ATOM = 8, JR_SKIP_STOP = 16 };

enum { EV_RDCH = 1, EV_RCHCNT = 2, EV_WRCH = 3, EV_DMA = 4, EV_ATOM = 5, EV_STOP = 6, EV_IRQ = 7 };
static const char* const s_ev_name[] = { "?", "rdch", "rchcnt", "wrch", "dma", "atomic", "stop", "irq" };

/* One operation. stream: 0 = the job (and the job-manager code it calls),
 * 1 = inside the interrupt handler, 2 = information only (not matched). */
typedef struct jr_ev {
    uint8_t  type, stream;
    uint16_t ch;          /* channel, MFC command or stop code */
    uint32_t a, b, c, d;  /* per type, see the record functions */
    uint32_t len, off;    /* payload in the data blob */
} jr_ev;

/* The runtime context a job starts from / ends with (everything of
 * spu_context that dispatch, the MFC engine or the job can read, except the
 * register file and local store, which are stored beside it). */
typedef struct jr_state {
    uint32_t pc, status, stop_code, spu_id, spu_group_id;
    int32_t  image_id, resident_ovl, resident_task, module_img_a00, policy_mode, park_on_empty_inmbox;
    uint32_t decrementer, srr0, event_status, event_mask, int_enable, irq_saved, irq_resume_pc;
    uint32_t mfc_lsa, mfc_eah, mfc_eal, mfc_size, mfc_tag, mfc_tag_mask, mfc_tag_status, atomic_stat;
    uint32_t code_base, host_depth, sn_defer, drain_ret_pc, irq_frame_set, ls_is_store;
    uint64_t steps, resv_word;
    uint8_t  resv_line[128];
    /* JR_CODE_SLOTS stays 16 so existing recordings keep their layout; live contexts have
     * SPU_RESIDENT_CODE_SLOTS (32 since hz-0.131) and save their used slots compacted into these. */
    struct { uint32_t lsa, size, source_ea; int32_t image_id; uint32_t reloc; } resident_code[JR_CODE_SLOTS];
    uint32_t list_stall_mask, list_stall_stat;
    uint32_t list_stall_elem_lsa[32], list_stall_remaining[32], list_stall_dest_lsa[32], list_stall_cmd[32];
    uint64_t list_stall_ea_base[32];
    uint32_t rcv_evt[4];
    int32_t  rcv_evt_n, rcv_evt_i;
    uint32_t out_mbox_count, out_intr_mbox_count, mfc_bytes, pad0;
    uint8_t  mfc[1024];
} jr_state;

typedef struct jr_hdr {
    char     magic[8];
    uint32_t version, hdr_size, state_size, ev_size;
    int32_t  ovl;          /* resident job overlay image id (the module) */
    uint32_t entry_pc, ret_pc, seq, spu_id;
    uint32_t n_ev, data_len, n_end_lines;
    uint64_t t_ms;         /* ms since the process started */
    uint64_t dur_ns;       /* host time of the job call while recorded */
    uint32_t n_irq, n_irq_lr, n_get, n_put, n_atom, n_stop;
    uint64_t get_bytes, put_bytes;
    uint32_t reserved[8];
} jr_hdr;

/* ------------------------------------------------------------------------- */
/* Configuration                                                             */
/* ------------------------------------------------------------------------- */
static char     s_dir[1024];
const char* spu_jobrec_dir(void) { return s_dir; }   /* spu_patch.c: spu_patches.txt goes beside the jobs */
static uint32_t s_ret_pc = 0x3218;
static long     s_max = 8, s_every = 1;
static uint64_t s_after_ms = 0, s_gap_ms = 0;
static uint8_t  s_want[JR_MAX_OVL];      /* 1 = record this overlay id */
static int      s_stat_sec = 10;
static uint64_t s_qpf = 1, s_qpc0 = 0;

static volatile long long s_calls[JR_MAX_OVL], s_ns[JR_MAX_OVL], s_max_ns[JR_MAX_OVL];
static volatile long      s_recorded[JR_MAX_OVL], s_seen[JR_MAX_OVL];
static volatile long long s_last_rec_ms[JR_MAX_OVL];
static volatile long      s_aborted, s_overflow, s_skipped_nested;
static volatile long long s_last_stat_ms;
static volatile long long s_rec_ns;          /* host time spent recording (capture + file) */

/* PS3_POLICYREC (spu_policyrec.inc, included at the end of this file): the policy module's own windows */
static char     s_pm_dir[1024];
static long     s_pm_max = 8, s_pm_every = 1;
static uint64_t s_pm_after_ms = 0, s_pm_maxms = 50;
static uint32_t s_pm_maxev = 200000;
static void jr_pm_init(int* mode);

static uint64_t jr_qpc(void) { LARGE_INTEGER q; QueryPerformanceCounter(&q); return (uint64_t)q.QuadPart; }
static uint64_t jr_ns(uint64_t d) { return (uint64_t)((double)d * 1e9 / (double)s_qpf); }
static uint64_t jr_ms_now(void) { return (uint64_t)((double)(jr_qpc() - s_qpc0) * 1e3 / (double)s_qpf); }

static void jr_parse_ids(const char* e, uint8_t* set, uint8_t v)
{
    while (e && *e) {
        char* end;
        long id = strtol(e, &end, 0);
        if (end == e) { e++; continue; }
        if (id >= 0 && id < JR_MAX_OVL) set[id] = v;
        e = end;
    }
}

__attribute__((constructor)) static void jr_init(void)
{
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); s_qpf = (uint64_t)f.QuadPart;
    s_qpc0 = jr_qpc();
    const char* rec = getenv("PS3_JOBREC");
    const char* rep = getenv("PS3_JOBREPLAY");
    const char* st  = getenv("PS3_JOBSTAT");
    int mode = 0;
    if (rep && *rep) {
        mode = SPU_JOBREC_REPLAY;
        snprintf(s_dir, sizeof s_dir, "%s", rep);
    } else {
        if (rec && *rec) {
            mode |= SPU_JOBREC_RECORD | SPU_JOBREC_STATS;
            snprintf(s_dir, sizeof s_dir, "%s", rec);
            CreateDirectoryA(s_dir, NULL);
        }
        if (st && *st && *st != '0') mode |= SPU_JOBREC_STATS;
    }
    const char* e;
    if ((e = getenv("PS3_JOBREC_RET")))   s_ret_pc = (uint32_t)strtoul(e, 0, 0) & SPU_LS_MASK;
    if ((e = getenv("PS3_JOBREC_MAX")))   s_max = strtol(e, 0, 0);
    if ((e = getenv("PS3_JOBREC_EVERY"))) s_every = strtol(e, 0, 0) > 0 ? strtol(e, 0, 0) : 1;
    if ((e = getenv("PS3_JOBREC_AFTER"))) s_after_ms = (uint64_t)(atof(e) * 1000.0);
    if ((e = getenv("PS3_JOBREC_GAP_MS"))) s_gap_ms = (uint64_t)strtoull(e, 0, 0);
    if ((e = getenv("PS3_JOBSTAT_SEC")))  s_stat_sec = atoi(e) > 0 ? atoi(e) : 10;
    /* Module filter: ids of the resident job overlay (jobmods_register.c:
     * spu_begin_image(N) per module). Default every module except the two whose
     * work the port moves to the GPU (PS3RECOMP_ENG_GPU_LIGHT/SSAO replace a
     * function of the light job, 219, and of the SSAO job, 226, with host code
     * that reads guest memory directly -- not through DMA -- so a recording of
     * them cannot hold their inputs). PS3_JOBREC_SKIPMOD="" records them too. */
    if ((e = getenv("PS3_JOBREC_MOD")) && *e) jr_parse_ids(e, s_want, 1);
    else memset(s_want, 1, sizeof s_want);
    e = getenv("PS3_JOBREC_SKIPMOD");
    jr_parse_ids(e ? e : "219,226", s_want, 0);
    /* PS3_SPURS_NATIVE_JOBS: the job-window probe of libs/spurs/spurs_native.c (does not enable the per-operation hooks) */
    /* bit 2 (value 4) is PS3_SPURS_NATIVE_PM (spurs_pm_native.c sets it from its own constructor, in either order) */
    g_spu_spursnat = (g_spu_spursnat & 4) | (spurs_native_mode() ? 1 : 0);
    if (!(mode & SPU_JOBREC_REPLAY)) jr_pm_init(&mode);   /* PS3_POLICYREC: the policy module's windows between jobs */
    if (mode & SPU_JOBREC_RECORD)
        fprintf(stderr, "[jobrec] RECORD to %s: max %ld per module, every %ld, after %.1f s, gap %llu ms, ret 0x%X\n",
                s_dir, s_max, s_every, s_after_ms / 1000.0, (unsigned long long)s_gap_ms, s_ret_pc);
    else if (mode & SPU_JOBREC_STATS)
        fprintf(stderr, "[jobrec] STATS: job calls per module every %d s\n", s_stat_sec);
    g_spu_jobrec_mode = mode;
}

/* ------------------------------------------------------------------------- */
/* Per-thread state                                                          */
/* ------------------------------------------------------------------------- */
typedef struct jr_file {
    uint8_t*      buf;
    size_t        size;
    const jr_hdr* h;
    const jr_state *st0, *st1;
    const u128   *gpr0, *gpr1;
    const uint8_t* ls0;
    const jr_ev*  ev;
    const uint8_t* data;
    const uint8_t* end_lines;   /* n_end_lines x {u32 lsa; u8[16]} */
    const uint8_t* ranges;      /* policy-module window (hdr.reserved[0] == 1): n_ranges x {u32 ea, size, flags, nops} */
    uint32_t      n_ranges;
    uint32_t*     sidx[2];      /* per stream: indices into ev */
    uint32_t      ns[2];
    char          name[260];
} jr_file;

typedef struct jr_tls {
    int          active;      /* a job of `ctx` is being recorded / replayed / timed */
    unsigned     skip;        /* JR_SKIP_*: the recorder's own call of a hooked operation, consumed by its hook */
    uint32_t     depth0;      /* ctx->host_depth at the job call */
    int          recording, replaying;
    spu_context* ctx;
    /* recording */
    jr_ev*   ev;   uint32_t n_ev, cap_ev;
    uint8_t* data; uint32_t n_data, cap_data;
    uint8_t* ls0;
    u128     gpr0[128];
    jr_state st0, st1;
    int      overflow;
    uint32_t n_irq, n_irq_lr, n_get, n_put, n_atom, n_stop;
    uint64_t get_bytes, put_bytes;
    /* replay */
    const jr_file* f;
    uint32_t cur[2];
    int      failed;
    int      done;        /* the job call came back */
    int      guest_locked, native_ran;   /* a guest-memory native (spu_native_replay_begin) took part */
    uint32_t nat_atom;        /* global event index where the native's atomics are looked up from */
    uint64_t prime_ticks;     /* host time spent priming / checking for natives: not the native's own time */
    char     why[1024];
    /* policy-module window (spu_policyrec.inc): pm = recording one; pm_replay = replaying one */
    int      pm, pm_replay, pm_done, pm_pass;
    int32_t  pm_ovl, pm_si;
    uint64_t pm_q0, pm_t0_ms;
    uint8_t* pm_rec_ls;
    char     pm_why[1100];
} jr_tls;

static SPU_THREAD_LOCAL jr_tls* t_jr;

static jr_tls* jr_tls_get(void)
{
    if (!t_jr) {
        t_jr = (jr_tls*)calloc(1, sizeof(jr_tls));
        t_jr->ls0 = (uint8_t*)malloc(SPU_LS_SIZE);
    }
    return t_jr;
}

static inline jr_tls* jr_on(spu_context* ctx)
{
    jr_tls* t = t_jr;
    return (t && t->active && t->ctx == ctx && (t->recording || t->replaying)) ? t : NULL;
}

/* the policy module's windows (spu_policyrec.inc, at the end of this file) */
static void jr_pm_begin(jr_tls* t, spu_context* ctx, int ovl, int32_t img_call, uint64_t now_ms);
static void jr_pm_close(jr_tls* t, spu_context* ctx);
static void jr_pm_unwound(jr_tls* t);
static void jr_pm_replay_job(spu_context* ctx);
static void jr_pm_replay_entry(spu_context* ctx);

/* The operations themselves, with this thread's hooks bypassed: the hooked
 * functions are the only copies, so the hooks cost one load + branch when off. */
extern u128 spu_rdch(spu_context* ctx, uint32_t channel);
extern uint32_t spu_rchcnt(spu_context* ctx, uint32_t channel);
extern void spu_wrch(spu_context* ctx, uint32_t channel, u128 value);
extern void spu_stop(spu_context* ctx);
uint32_t spu_rdch_raw(spu_context* ctx, uint32_t ch)
{
    t_jr->skip |= JR_SKIP_RDCH; const u128 v = spu_rdch(ctx, ch);
    return v._u32[0];
}
uint32_t spu_rchcnt_raw(spu_context* ctx, uint32_t ch)
{
    t_jr->skip |= JR_SKIP_RCHCNT; const uint32_t v = spu_rchcnt(ctx, ch);
    return v;
}
void spu_wrch_raw(spu_context* ctx, uint32_t ch, uint32_t v)
{
    u128 x; memset(&x, 0, sizeof x); x._u32[0] = v;
    t_jr->skip |= JR_SKIP_WRCH; spu_wrch(ctx, ch, x);
}
void spu_stop_raw(spu_context* ctx)
{
    t_jr->skip |= JR_SKIP_STOP; spu_stop(ctx);
}

/* ------------------------------------------------------------------------- */
/* Context state capture / restore                                           */
/* ------------------------------------------------------------------------- */
static void jr_capture(spu_context* c, jr_state* s)
{
    memset(s, 0, sizeof *s);
    s->pc = c->pc; s->status = c->status; s->stop_code = c->stop_code;
    s->spu_id = c->spu_id; s->spu_group_id = c->spu_group_id;
    s->image_id = c->image_id; s->resident_ovl = c->resident_ovl; s->resident_task = c->resident_task;
    s->module_img_a00 = c->module_img_a00; s->policy_mode = c->policy_mode;
    s->park_on_empty_inmbox = c->park_on_empty_inmbox;
    s->decrementer = c->decrementer; s->srr0 = c->srr0;
    s->event_status = spu_ev_get(c); s->event_mask = c->event_mask;
    s->int_enable = c->int_enable; s->irq_saved = (uint32_t)c->irq_saved; s->irq_resume_pc = c->irq_resume_pc;
    s->mfc_lsa = c->mfc_lsa; s->mfc_eah = c->mfc_eah; s->mfc_eal = c->mfc_eal; s->mfc_size = c->mfc_size;
    s->mfc_tag = c->mfc_tag; s->mfc_tag_mask = c->mfc_tag_mask; s->mfc_tag_status = c->mfc_tag_status;
    s->atomic_stat = c->atomic_stat;
    s->code_base = c->code_base; s->host_depth = c->host_depth; s->sn_defer = c->sn_defer;
    s->drain_ret_pc = c->drain_ret_pc; s->irq_frame_set = c->irq_frame != NULL;
    s->ls_is_store = c->ls == c->ls_store;
    s->steps = c->steps; s->resv_word = SPU_RESV_LOAD(c);
    memcpy(s->resv_line, c->resv_line, 128);
    /* Slots 0..15 keep their positions (identical to the old format); a used live slot above 15
     * moves into the first free one below 16. s was zeroed by memset above. */
    for (int i = 0; i < SPU_RESIDENT_CODE_SLOTS; i++) {
        int d = i;
        if (i >= JR_CODE_SLOTS) {
            if (!c->resident_code[i].image_id) continue;
            for (d = 0; d < JR_CODE_SLOTS && s->resident_code[d].image_id; d++) {}
            if (d >= JR_CODE_SLOTS) {
                static int warned;
                if (!warned++) fprintf(stderr, "[jobrec] more than %d resident code slots in use: extra slots not recorded\n", JR_CODE_SLOTS);
                break;
            }
        }
        s->resident_code[d].lsa = c->resident_code[i].lsa;
        s->resident_code[d].size = c->resident_code[i].size;
        s->resident_code[d].source_ea = c->resident_code[i].source_ea;
        s->resident_code[d].image_id = c->resident_code[i].image_id;
        s->resident_code[d].reloc = c->resident_code[i].reloc;
    }
    s->list_stall_mask = c->list_stall_mask; s->list_stall_stat = c->list_stall_stat;
    memcpy(s->list_stall_elem_lsa, c->list_stall_elem_lsa, sizeof s->list_stall_elem_lsa);
    memcpy(s->list_stall_remaining, c->list_stall_remaining, sizeof s->list_stall_remaining);
    memcpy(s->list_stall_dest_lsa, c->list_stall_dest_lsa, sizeof s->list_stall_dest_lsa);
    memcpy(s->list_stall_cmd, c->list_stall_cmd, sizeof s->list_stall_cmd);
    memcpy(s->list_stall_ea_base, c->list_stall_ea_base, sizeof s->list_stall_ea_base);
    memcpy(s->rcv_evt, c->rcv_evt, sizeof s->rcv_evt);
    s->rcv_evt_n = c->rcv_evt_n; s->rcv_evt_i = c->rcv_evt_i;
    s->out_mbox_count = spu_channel_count(&c->ch_out_mbox);
    s->out_intr_mbox_count = spu_channel_count(&c->ch_out_intr_mbox);
    s->mfc_bytes = (uint32_t)sizeof(mfc_engine);
    memcpy(s->mfc, spu_jobrec_mfc_engine(c), sizeof(mfc_engine));
}

static void jr_restore(spu_context* c, const jr_state* s)
{
    c->pc = s->pc; c->status = s->status; c->stop_code = s->stop_code;
    c->spu_id = s->spu_id; c->spu_group_id = s->spu_group_id;
    c->image_id = s->image_id; c->resident_ovl = s->resident_ovl; c->resident_task = s->resident_task;
    c->module_img_a00 = s->module_img_a00; c->policy_mode = s->policy_mode;
    c->park_on_empty_inmbox = s->park_on_empty_inmbox;
    c->decrementer = s->decrementer; c->srr0 = s->srr0;
    c->event_status = s->event_status; c->event_mask = s->event_mask;
    c->int_enable = s->int_enable; c->irq_saved = (int)s->irq_saved; c->irq_resume_pc = s->irq_resume_pc;
    c->mfc_lsa = s->mfc_lsa; c->mfc_eah = s->mfc_eah; c->mfc_eal = s->mfc_eal; c->mfc_size = s->mfc_size;
    c->mfc_tag = s->mfc_tag; c->mfc_tag_mask = s->mfc_tag_mask; c->mfc_tag_status = s->mfc_tag_status;
    c->atomic_stat = s->atomic_stat;
    c->code_base = s->code_base; c->host_depth = s->host_depth; c->sn_defer = s->sn_defer;
    c->drain_ret_pc = s->drain_ret_pc; c->irq_frame = NULL;
    c->steps = s->steps; c->resv_word = s->resv_word;
    memcpy(c->resv_line, s->resv_line, 128);
    for (int i = JR_CODE_SLOTS; i < SPU_RESIDENT_CODE_SLOTS; i++) {
        c->resident_code[i].lsa = c->resident_code[i].size = c->resident_code[i].source_ea = 0;
        c->resident_code[i].image_id = 0; c->resident_code[i].reloc = 0;
    }
    for (int i = 0; i < JR_CODE_SLOTS; i++) {
        c->resident_code[i].lsa = s->resident_code[i].lsa;
        c->resident_code[i].size = s->resident_code[i].size;
        c->resident_code[i].source_ea = s->resident_code[i].source_ea;
        c->resident_code[i].image_id = s->resident_code[i].image_id;
        c->resident_code[i].reloc = s->resident_code[i].reloc;
    }
    spu_resident_box_update(c);   /* the span box over resident_code (spu_context.h) follows the slots */
    c->list_stall_mask = s->list_stall_mask; c->list_stall_stat = s->list_stall_stat;
    memcpy(c->list_stall_elem_lsa, s->list_stall_elem_lsa, sizeof s->list_stall_elem_lsa);
    memcpy(c->list_stall_remaining, s->list_stall_remaining, sizeof s->list_stall_remaining);
    memcpy(c->list_stall_dest_lsa, s->list_stall_dest_lsa, sizeof s->list_stall_dest_lsa);
    memcpy(c->list_stall_cmd, s->list_stall_cmd, sizeof s->list_stall_cmd);
    memcpy(c->list_stall_ea_base, s->list_stall_ea_base, sizeof s->list_stall_ea_base);
    memcpy(c->rcv_evt, s->rcv_evt, sizeof s->rcv_evt);
    c->rcv_evt_n = s->rcv_evt_n; c->rcv_evt_i = s->rcv_evt_i;
    memcpy(spu_jobrec_mfc_engine(c), s->mfc, sizeof(mfc_engine));
}

/* ------------------------------------------------------------------------- */
/* Recording                                                                 */
/* ------------------------------------------------------------------------- */
#define JR_MAX_DATA (64u << 20)   /* a job that moves more than this is not recorded */

static jr_ev* jr_push(jr_tls* t, int type, uint32_t ch, const void* p, uint32_t len)
{
    if (t->overflow) return NULL;
    if (t->pm && t->n_ev >= s_pm_maxev) { t->overflow = 1; return NULL; }   /* a policy-module window that does not end */
    if (t->n_ev == t->cap_ev) {
        uint32_t nc = t->cap_ev ? t->cap_ev * 2 : 4096;
        jr_ev* ne = (jr_ev*)realloc(t->ev, (size_t)nc * sizeof(jr_ev));
        if (!ne) { t->overflow = 1; return NULL; }
        t->ev = ne; t->cap_ev = nc;
    }
    if (len) {
        if (t->n_data + len > JR_MAX_DATA) { t->overflow = 1; return NULL; }
        if (t->n_data + len > t->cap_data) {
            uint32_t nc = t->cap_data ? t->cap_data : (1u << 20);
            while (nc < t->n_data + len) nc *= 2;
            uint8_t* nd = (uint8_t*)realloc(t->data, nc);
            if (!nd) { t->overflow = 1; return NULL; }
            t->data = nd; t->cap_data = nc;
        }
        memcpy(t->data + t->n_data, p, len);
    }
    jr_ev* e = &t->ev[t->n_ev++];
    memset(e, 0, sizeof *e);
    e->type = (uint8_t)type;
    e->stream = (uint8_t)(t->ctx->irq_saved ? 1 : 0);
    e->ch = (uint16_t)ch;
    e->len = len; e->off = len ? t->n_data : 0;
    t->n_data += len;
    return e;
}

static void jr_rec_begin(jr_tls* t, spu_context* ctx)
{
    t->n_ev = 0; t->n_data = 0; t->overflow = 0;
    t->n_irq = t->n_irq_lr = t->n_get = t->n_put = t->n_atom = t->n_stop = 0;
    t->get_bytes = t->put_bytes = 0;
    jr_capture(ctx, &t->st0);
    memcpy(t->gpr0, ctx->gpr, sizeof t->gpr0);
    memcpy(t->ls0, ctx->ls, SPU_LS_SIZE);
}

static int jr_write_all(FILE* f, const void* p, size_t n) { return fwrite(p, 1, n, f) == n; }

static void jr_rec_end(jr_tls* t, spu_context* ctx, int ovl, uint32_t entry, uint64_t dur_ns, uint64_t t_ms)
{
    if (t->overflow) { __atomic_add_fetch(&s_overflow, 1, __ATOMIC_RELAXED); return; }
    jr_capture(ctx, &t->st1);
    /* end local store: the 16-byte lines that differ from the start */
    uint32_t n_lines = 0;
    for (uint32_t a = 0; a < SPU_LS_SIZE; a += 16)
        if (memcmp(ctx->ls + a, t->ls0 + a, 16)) n_lines++;
    const long seq = __atomic_fetch_add(&s_recorded[ovl], 1, __ATOMIC_RELAXED);
    char path[1200];
    snprintf(path, sizeof path, "%s" JR_SEP_S "ovl%03d_%05X_%04ld_spu%X.jrec", s_dir, ovl, entry, seq, ctx->spu_id);
    FILE* f = fopen(path, "wb");
    if (!f) { static int _n; if (_n++ < 4) fprintf(stderr, "[jobrec] cannot write %s\n", path); return; }
    setvbuf(f, NULL, _IOFBF, 1 << 20);
    jr_hdr h; memset(&h, 0, sizeof h);
    memcpy(h.magic, JR_MAGIC, 8);
    h.version = JR_VERSION; h.hdr_size = sizeof h; h.state_size = sizeof(jr_state); h.ev_size = sizeof(jr_ev);
    h.ovl = ovl; h.entry_pc = entry; h.ret_pc = s_ret_pc; h.seq = (uint32_t)seq; h.spu_id = ctx->spu_id;
    h.n_ev = t->n_ev; h.data_len = t->n_data; h.n_end_lines = n_lines;
    h.t_ms = t_ms; h.dur_ns = dur_ns;
    h.n_irq = t->n_irq; h.n_irq_lr = t->n_irq_lr; h.n_get = t->n_get; h.n_put = t->n_put;
    h.n_atom = t->n_atom; h.n_stop = t->n_stop; h.get_bytes = t->get_bytes; h.put_bytes = t->put_bytes;
    int ok = jr_write_all(f, &h, sizeof h) && jr_write_all(f, &t->st0, sizeof t->st0) &&
             jr_write_all(f, t->gpr0, sizeof t->gpr0) && jr_write_all(f, t->ls0, SPU_LS_SIZE) &&
             jr_write_all(f, t->ev, (size_t)t->n_ev * sizeof(jr_ev)) &&
             (!t->n_data || jr_write_all(f, t->data, t->n_data)) &&
             jr_write_all(f, &t->st1, sizeof t->st1) && jr_write_all(f, ctx->gpr, sizeof t->gpr0);
    for (uint32_t a = 0; ok && a < SPU_LS_SIZE; a += 16)
        if (memcmp(ctx->ls + a, t->ls0 + a, 16))
            ok = jr_write_all(f, &a, 4) && jr_write_all(f, ctx->ls + a, 16);
    ok = ok && jr_write_all(f, "JEND", 4);
    if (fclose(f) != 0) ok = 0;
    if (!ok) { remove(path); fprintf(stderr, "[jobrec] write failed: %s\n", path); }
}

/* ------------------------------------------------------------------------- */
/* Statistics                                                                */
/* ------------------------------------------------------------------------- */
static void jr_stat_print(uint64_t now_ms)
{
    char path[1200];
    FILE* f = NULL;
    if (s_dir[0]) { snprintf(path, sizeof path, "%s" JR_SEP_S "jobstat.tsv", s_dir); f = fopen(path, "w"); }
    long long tot_ns = 0;
    for (int i = 0; i < JR_MAX_OVL; i++) tot_ns += s_ns[i];
    fprintf(stderr, "[jobstat] t=%.1fs job calls since start (ovl calls host_ms share%% avg_us max_us rec):",
            now_ms / 1000.0);
    if (f) fprintf(f, "t_s\t%.1f\nrec_ms\t%.1f\naborted\t%ld\noverflow\t%ld\n"
                      "ovl\tcalls\thost_ms\tshare_pct\tavg_us\tmax_us\trecorded\n",
                   now_ms / 1000.0, s_rec_ns / 1e6, s_aborted, s_overflow);
    for (int i = 0; i < JR_MAX_OVL; i++) {
        if (!s_calls[i]) continue;
        const double ms = s_ns[i] / 1e6, sh = tot_ns ? 100.0 * s_ns[i] / tot_ns : 0;
        const double avg = s_ns[i] / 1e3 / s_calls[i], mx = s_max_ns[i] / 1e3;
        fprintf(stderr, " | %d %lld %.0f %.1f%% %.1f %.0f %ld", i, s_calls[i], ms, sh, avg, mx, s_recorded[i]);
        if (f) fprintf(f, "%d\t%lld\t%.3f\t%.2f\t%.2f\t%.1f\t%ld\n", i, s_calls[i], ms, sh, avg, mx, s_recorded[i]);
    }
    fprintf(stderr, "\n");
    if (f) fclose(f);
}

/* ------------------------------------------------------------------------- */
/* The job call                                                              */
/* ------------------------------------------------------------------------- */
static void jr_call_job(spu_context* ctx, uint32_t ret)
{
    spu_indirect_branch(ctx);     /* the job's entry (this hook passes: t->active) */
    spu_drain_call(ctx, ret);     /* ... and on until it returns to the job manager */
}

int spu_jobrec_job_call(spu_context* ctx)
{
    const int mode = g_spu_jobrec_mode;
    const int nat = g_spu_spursnat & 3;            /* the PS3_SPURS_NATIVE_JOBS probe */
    const int pmn = (g_spu_spursnat & 4) != 0;     /* PS3_SPURS_NATIVE_PM */
    if (__builtin_expect(mode & SPU_JOBREC_REPLAY, 0)) { jr_pm_replay_job(ctx); return 0; }   /* the end of a replayed policy-module window */
    if (!(mode & (SPU_JOBREC_RECORD | SPU_JOBREC_STATS | SPU_JOBREC_POLICY)) && !nat && !pmn) return 0;
    const uint32_t pc = ctx->pc & SPU_LS_MASK;
    if ((ctx->gpr[0]._u32[0] & SPU_LS_MASK) != s_ret_pc || ctx->resident_ovl < 200 ||
        ctx->resident_ovl >= JR_MAX_OVL || pc < 0x4000u)
        return 0;
    /* an iret dispatch (irq_saved until its restore) is never a job call */
    if (ctx->irq_saved || ctx->ls != ctx->ls_store || ctx->tramp_fn) return 0;
    if (pmn && !mode && !nat) {   /* PS3_SPURS_NATIVE_PM alone: no recorder state, just the job and then the native window loop */
        if (!spurs_pm_native_enter()) {   /* inside this wrapper's own job call, or the driver's: the dispatch goes on to the job */
            /* PS3_MAIN_JOBWAIT_WHO: most jobs start here, from the driver loop (spurs_pm_native_after_job -> pm_job_call), which
             * notes their return (phase 3). For the wrapper's own job this repeats the note made below. */
            PS3_JOBWAIT_NOTE_JOB(0, ctx->resident_ovl, 0);
            return 0;
        }
        const int32_t img = ctx->image_id;
        const int who = PS3_JOBWAIT_WHO_ON();      /* PS3_MAIN_JOBWAIT_WHO (ps3_jobwait.h): which job this SPU thread runs */
        const int who_ovl = ctx->resident_ovl;
        const uint64_t who_q0 = who ? jr_qpc() : 0;
        if (who) PS3_JOBWAIT_NOTE_JOB(0, who_ovl, 0);
        jr_call_job(ctx, s_ret_pc);
        if (who) PS3_JOBWAIT_NOTE_JOB(1, who_ovl, jr_ns(jr_qpc() - who_q0));
        spurs_pm_native_after_job(ctx, img);
        spurs_pm_native_leave();
        return 1;
    }
    jr_tls* t = jr_tls_get();
    if (t->pm) jr_pm_close(t, ctx);   /* the policy-module window that ran since the last job ends at this job call */
    if (t->active) {
        if (t->ctx != ctx) { __atomic_add_fetch(&s_skipped_nested, 1, __ATOMIC_RELAXED); return 0; }
        /* An indirect branch inside the open job (a job may branch through a
         * register before it has changed r0) -- or the wrapper's own entry
         * dispatch. Only a call below the open job's depth means that job was
         * unwound without coming back (halts and restarts also say so through
         * spu_jobrec_unwound). */
        if (ctx->host_depth >= t->depth0) return 0;
        __atomic_add_fetch(&s_aborted, 1, __ATOMIC_RELAXED);
        t->active = 0;
    }
    const int ovl = ctx->resident_ovl;
    const int32_t img_call = ctx->image_id;   /* the caller's `_si`: what spu_img_restore puts back after the job */
    const uint64_t now_ms = jr_ms_now();
    int rec = 0;
    if ((mode & SPU_JOBREC_RECORD) && s_want[ovl] && now_ms >= s_after_ms &&
        (s_max <= 0 || s_recorded[ovl] < s_max)) {
        const long n = __atomic_fetch_add(&s_seen[ovl], 1, __ATOMIC_RELAXED);
        if (n % s_every == 0 &&
            (!s_gap_ms || now_ms - (uint64_t)s_last_rec_ms[ovl] >= s_gap_ms || !s_last_rec_ms[ovl])) {
            s_last_rec_ms[ovl] = (long long)now_ms;
            rec = 1;
        }
    }
    t->active = 1; t->ctx = ctx; t->recording = rec; t->replaying = 0; t->depth0 = ctx->host_depth; t->skip = 0;
    uint64_t r0 = 0, r1 = 0;
    if (rec) { r0 = jr_qpc(); jr_rec_begin(t, ctx); r1 = jr_qpc(); }
    const uint64_t q0 = jr_qpc();
    if (nat) spurs_native_note_job_begin(ctx, ovl, ctx->ls, jr_ns(q0));
    PS3_JOBWAIT_NOTE_JOB(0, ovl, 0);               /* PS3_MAIN_JOBWAIT_WHO (ps3_jobwait.h) */
    jr_call_job(ctx, s_ret_pc);
    const uint64_t q1 = jr_qpc();
    const uint64_t ns = jr_ns(q1 - q0);
    PS3_JOBWAIT_NOTE_JOB(1, ovl, ns);
    if (nat) spurs_native_note_job_end(ctx, ovl, jr_ns(q1));
    if (PS3_FT_ON() && ns >= ps3_ft_min_ns())   /* PS3_FTRACE + PS3_JOBSTAT: the job timeline */
        ps3_ft_span(PS3_FT_SPU_JOB, ctx->spu_id, (uint32_t)ovl, pc, jr_ns(q0), jr_ns(q1));
    if (rec && t->active) {
        const uint64_t w0 = jr_qpc();
        jr_rec_end(t, ctx, ovl, pc, ns, now_ms);
        __atomic_add_fetch(&s_rec_ns, (long long)jr_ns(jr_qpc() - w0 + (r1 - r0)), __ATOMIC_RELAXED);
    }
    t->active = 0; t->recording = 0;
    if (mode & SPU_JOBREC_POLICY) jr_pm_begin(t, ctx, ovl, img_call, now_ms);   /* the policy module runs on, until the next job call */
    __atomic_add_fetch(&s_calls[ovl], 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_ns[ovl], (long long)ns, __ATOMIC_RELAXED);
    if ((long long)ns > s_max_ns[ovl]) s_max_ns[ovl] = (long long)ns;
    const long long last = s_last_stat_ms;
    if ((mode & (SPU_JOBREC_RECORD | SPU_JOBREC_STATS)) &&   /* not for the PS3_SPURS_NATIVE_JOBS probe alone */
        now_ms - (uint64_t)last >= (uint64_t)s_stat_sec * 1000u &&
        __atomic_compare_exchange_n(&s_last_stat_ms, (long long*)&last, (long long)now_ms, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        jr_stat_print(now_ms);
    return 1;
}

void spu_jobrec_unwound(spu_context* ctx)
{
    spurs_pm_native_leave();   /* a halt / restart unwound the native driver's host frames */
    PS3_JOBWAIT_NOTE_JOB(2, 0, 0);   /* PS3_MAIN_JOBWAIT_WHO: no job runs on this thread any more */
    jr_tls* t = t_jr;
    if (t && t->pm && t->ctx == ctx) jr_pm_unwound(t);   /* a policy-module window cut short */
    if (t && t->active && t->ctx == ctx) {
        t->skip = 0;   /* an unwind out of a bypassed call (a stop that exits) */
        if (t->recording) __atomic_add_fetch(&s_aborted, 1, __ATOMIC_RELAXED);
        if (!t->replaying) t->active = 0;
    }
}

/* ------------------------------------------------------------------------- */
/* Replay: matching                                                          */
/* ------------------------------------------------------------------------- */
static __attribute__((noreturn)) void jr_fail(jr_tls* t, const char* fmt, ...);

static void jr_vfail(jr_tls* t, const char* fmt, va_list ap)
{
    if (!t->failed) {
        int s = t->ctx->irq_saved ? 1 : 0;
        int n = snprintf(t->why, sizeof t->why, "[stream %d op %u, pc 0x%05X] ", s, t->cur[s],
                         (uint32_t)t->ctx->pc & SPU_LS_MASK);
        vsnprintf(t->why + n, sizeof t->why - (size_t)n, fmt, ap);
        t->failed = 1;
    }
}

static void jr_fail(jr_tls* t, const char* fmt, ...)
{
    va_list ap; va_start(ap, fmt); jr_vfail(t, fmt, ap); va_end(ap);
    t->ctx->status = SPU_STATUS_STOPPED_BY_HALT;
    spu_halt(t->ctx);
    for (;;) abort();   /* spu_halt returns only when no landing pad is armed */
}

static const jr_ev* jr_next(jr_tls* t, int type, uint32_t ch)
{
    const int s = t->ctx->irq_saved ? 1 : 0;
    if (t->cur[s] >= t->f->ns[s])
        jr_fail(t, "extra %s ch/cmd 0x%X: the recording's stream %d has no more operations",
                s_ev_name[type], ch, s);
    const jr_ev* e = &t->f->ev[t->f->sidx[s][t->cur[s]]];
    if (e->type != type || e->ch != ch)
        jr_fail(t, "operation differs: replay %s 0x%X, recording %s 0x%X (a=0x%X b=0x%X)",
                s_ev_name[type], ch, s_ev_name[e->type < 8 ? e->type : 0], e->ch, e->a, e->b);
    t->cur[s]++;
    return e;
}

/* Channels whose value comes from outside the SPU: served from the recording. */
static int jr_served_rdch(uint32_t ch)
{
    return ch == SPU_RdEventStat || ch == SPU_RdSigNotify1 || ch == SPU_RdSigNotify2 ||
           ch == SPU_RdDec || ch == SPU_RdInMbox;
}
static int jr_served_rchcnt(uint32_t ch)
{
    return ch == SPU_RdEventStat || ch == SPU_RdSigNotify1 || ch == SPU_RdSigNotify2 ||
           ch == SPU_WrOutMbox || ch == SPU_RdInMbox || ch == SPU_WrOutIntrMbox;
}
/* Event bits the SPU raises itself (tag-status update, DMA-list stall-and-notify);
 * the rest (lock-line reservation lost) arrive from other processors. */
#define JR_EV_INTERNAL 0x3u

/* ------------------------------------------------------------------------- */
/* The hooks                                                                 */
/* ------------------------------------------------------------------------- */
int spu_jobrec_rdch(spu_context* ctx, uint32_t ch, uint32_t* out)
{
    jr_tls* t = jr_on(ctx);
    if (!t) return 0;
    if (t->skip & JR_SKIP_RDCH) { t->skip &= ~(unsigned)JR_SKIP_RDCH; return 0; }   /* the recorder's own call */
    if (t->recording) {
        const uint32_t v = spu_rdch_raw(ctx, ch);
        jr_ev* e = jr_push(t, EV_RDCH, ch, NULL, 0);
        if (e) { e->a = v; e->b = spu_ev_get(ctx); }
        *out = v;
        return 1;
    }
    const jr_ev* e = jr_next(t, EV_RDCH, ch);
    if (jr_served_rdch(ch)) {
        if (ch == SPU_RdEventStat) {
            const uint32_t mine = spu_ev_get(ctx);
            if ((mine ^ e->a) & JR_EV_INTERNAL)
                jr_fail(t, "rdch SPU_RdEventStat: own event bits 0x%X, recording 0x%X", mine & JR_EV_INTERNAL,
                        e->a & JR_EV_INTERNAL);
            spu_ev_raise(ctx, e->a & ~JR_EV_INTERNAL);   /* what other processors had raised */
        }
        *out = e->a;
        return 1;
    }
    const uint32_t v = spu_rdch_raw(ctx, ch);
    if (v != e->a) jr_fail(t, "rdch ch%u = 0x%08X, recording 0x%08X", ch, v, e->a);
    *out = v;
    return 1;
}

int spu_jobrec_rchcnt(spu_context* ctx, uint32_t ch, uint32_t* out)
{
    jr_tls* t = jr_on(ctx);
    if (!t) return 0;
    if (t->skip & JR_SKIP_RCHCNT) { t->skip &= ~(unsigned)JR_SKIP_RCHCNT; return 0; }   /* the recorder's own call */
    if (t->recording) {
        const uint32_t v = spu_rchcnt_raw(ctx, ch);
        jr_ev* e = jr_push(t, EV_RCHCNT, ch, NULL, 0);
        if (e) { e->a = v; e->b = spu_ev_get(ctx); }
        *out = v;
        return 1;
    }
    const jr_ev* e = jr_next(t, EV_RCHCNT, ch);
    if (jr_served_rchcnt(ch)) {
        if (ch == SPU_RdEventStat) {
            spu_ev_raise(ctx, e->b & ~JR_EV_INTERNAL);
            const uint32_t mine = (spu_ev_get(ctx) & ctx->event_mask) != 0;
            if (mine != e->a)
                jr_fail(t, "rchcnt SPU_RdEventStat = %u, recording %u (events 0x%X mask 0x%X, recorded events 0x%X)",
                        mine, e->a, spu_ev_get(ctx), ctx->event_mask, e->b);
        }
        *out = e->a;
        return 1;
    }
    const uint32_t v = spu_rchcnt_raw(ctx, ch);
    if (v != e->a) jr_fail(t, "rchcnt ch%u = %u, recording %u", ch, v, e->a);
    *out = v;
    return 1;
}

int spu_jobrec_wrch(spu_context* ctx, uint32_t ch, uint32_t v)
{
    jr_tls* t = jr_on(ctx);
    if (!t) return 0;
    if (t->skip & JR_SKIP_WRCH) { t->skip &= ~(unsigned)JR_SKIP_WRCH; return 0; }   /* the recorder's own call */
    if (t->recording) {
        jr_ev* e = jr_push(t, EV_WRCH, ch, NULL, 0);
        if (e) e->a = v;
        spu_wrch_raw(ctx, ch, v);
        return 1;
    }
    const jr_ev* e = jr_next(t, EV_WRCH, ch);
    if (v != e->a) jr_fail(t, "wrch ch%u value 0x%08X, recording 0x%08X", ch, v, e->a);
    /* The interrupt mailbox goes to the PPU (an event queue push): nothing to deliver it to. */
    if (ch != SPU_WrOutIntrMbox) spu_wrch_raw(ctx, ch, v);
    return 1;
}

/* mfc_do_transfer_raw's early outs, so the replay knows whether the recorded
 * transfer reached its copy (and the overlay note that follows a GET's copy). */
static int jr_dma_copies(uint32_t lsa, uint64_t ea, uint32_t size, uint32_t cmd, int rc)
{
    static int s_lax = -1;
    if (s_lax < 0) s_lax = getenv("SPU_DMA_LAX") ? 1 : 0;
    if (rc != 0 || size == 0) return 0;
    if (!s_lax && ((size > 0x4000) || (size >= 16 && (size & 15)) || (((lsa ^ (uint32_t)ea) & 15) != 0) ||
                   (mfc_is_put(cmd) && (uint32_t)ea < 0x10000u)))
        return 0;
    return mfc_is_get(cmd) || mfc_is_put(cmd);
}

int spu_jobrec_dma(spu_context* ctx, uint32_t lsa, uint64_t ea, uint32_t size, uint32_t cmd, int* rc)
{
    jr_tls* t = jr_on(ctx);
    if (!t) return 0;
    const uint32_t l = lsa & SPU_LS_MASK;
    const uint32_t n = size > SPU_LS_SIZE - l ? SPU_LS_SIZE - l : size;
    if (t->recording) {
        jr_ev* e;
        if (mfc_is_put(cmd)) {
            e = jr_push(t, EV_DMA, cmd & 0xFFFF, ctx->ls + l, n);
            *rc = mfc_do_transfer_raw(ctx, lsa, ea, size, cmd);
            t->n_put++; t->put_bytes += n;
        } else {
            *rc = mfc_do_transfer_raw(ctx, lsa, ea, size, cmd);
            const int copied = jr_dma_copies(lsa, ea, size, cmd, *rc);
            e = jr_push(t, EV_DMA, cmd & 0xFFFF, ctx->ls + l, copied ? n : 0);
            t->n_get++; t->get_bytes += n;
        }
        if (e) { e->a = lsa; e->b = (uint32_t)ea; e->c = size; e->d = (uint32_t)*rc; }
        return 1;
    }
    const jr_ev* e = jr_next(t, EV_DMA, cmd & 0xFFFF);
    if (e->a != lsa || e->b != (uint32_t)ea || e->c != size)
        jr_fail(t, "DMA cmd 0x%X request lsa=0x%05X ea=0x%08X size=0x%X, recording lsa=0x%05X ea=0x%08X size=0x%X",
                cmd, lsa, (uint32_t)ea, size, e->a, e->b, e->c);
    *rc = (int)e->d;
    if (mfc_is_put(cmd)) {
        const uint8_t* rec = t->f->data + e->off;
        if (e->len != n) jr_fail(t, "PUT size %u, recording %u", n, e->len);
        for (uint32_t i = 0; i < n; i++)
            if (ctx->ls[l + i] != rec[i])
                jr_fail(t, "PUT ea=0x%08X size=0x%X: byte +0x%X (LS 0x%05X) is %02X, recording %02X",
                        (uint32_t)ea, size, i, l + i, ctx->ls[l + i], rec[i]);
    } else if (e->len) {
        const spu_get_observer *observer = __atomic_load_n(&g_spu_get_observer, __ATOMIC_RELAXED);
        void *token = mfc_is_get(cmd) && e->len == size ?
            spu_get_before(observer, ctx, l, ea, size) : NULL;
        memcpy(ctx->ls + l, t->f->data + e->off, e->len);
        spu_get_after(observer, ctx, token);
        if (mfc_is_get(cmd))
            spu_overlay_note_get(ctx, (uint32_t)ea, ctx->ls + l, size);
    }
    return 1;
}

static int jr_is_atomic(uint32_t cmd)
{
    return cmd == MFC_GETLLAR_CMD || cmd == MFC_PUTLLC_CMD || cmd == MFC_PUTLLUC_CMD || cmd == MFC_PUTQLLUC_CMD;
}

/* payload: LS line before (128), LS line after (128), resv_line after (128), resv_word after (8) */
int spu_jobrec_atomic(spu_context* ctx, uint32_t cmd, int* handled)
{
    jr_tls* t = jr_on(ctx);
    if (!t) return 0;
    if (t->skip & JR_SKIP_ATOM) { t->skip &= ~(unsigned)JR_SKIP_ATOM; return 0; }   /* the recorder's own call */
    if (!jr_is_atomic(cmd)) { *handled = 0; return 1; }
    const uint32_t lsa = ctx->mfc_lsa & SPU_LS_MASK & ~127u;
    const uint32_t lin = ctx->mfc_lsa & SPU_LS_MASK;
    const uint32_t ea = ctx->mfc_eal & ~(uint32_t)(MFC_ATOMIC_LINE - 1);
    (void)lsa;
    if (t->recording) {
        uint8_t buf[392];
        memcpy(buf, ctx->ls + lin, 128);
        t->skip |= JR_SKIP_ATOM; *handled = spu_mfc_atomic_raw(ctx, cmd);
        memcpy(buf + 128, ctx->ls + lin, 128);
        memcpy(buf + 256, ctx->resv_line, 128);
        const uint64_t rw = SPU_RESV_LOAD(ctx);
        memcpy(buf + 384, &rw, 8);
        jr_ev* e = jr_push(t, EV_ATOM, cmd, buf, sizeof buf);
        if (e) { e->a = ctx->mfc_lsa; e->b = ea; e->c = ctx->atomic_stat; e->d = (uint32_t)*handled; }
        t->n_atom++;
        return 1;
    }
    const jr_ev* e = jr_next(t, EV_ATOM, cmd);
    if (e->a != ctx->mfc_lsa || e->b != ea)
        jr_fail(t, "atomic 0x%X lsa=0x%05X ea=0x%08X, recording lsa=0x%05X ea=0x%08X", cmd, ctx->mfc_lsa, ea, e->a, e->b);
    const uint8_t* p = t->f->data + e->off;
    if (cmd != MFC_GETLLAR_CMD)
        for (int i = 0; i < 128; i++)
            if (ctx->ls[lin + i] != p[i])
                jr_fail(t, "atomic 0x%X ea=0x%08X store data byte +0x%X is %02X, recording %02X",
                        cmd, ea, i, ctx->ls[lin + i], p[i]);
    memcpy(ctx->ls + lin, p + 128, 128);
    memcpy(ctx->resv_line, p + 256, 128);
    uint64_t rw; memcpy(&rw, p + 384, 8);
    ctx->resv_word = rw;
    ctx->atomic_stat = e->c;
    *handled = (int)e->d;
    return 1;
}

/* payload: status after, rcv_evt[4], rcv_evt_n, rcv_evt_i */
int spu_jobrec_stop(spu_context* ctx)
{
    jr_tls* t = jr_on(ctx);
    if (!t) return 0;
    if (t->skip & JR_SKIP_STOP) { t->skip &= ~(unsigned)JR_SKIP_STOP; return 0; }   /* the recorder's own call */
    if (t->recording) {
        jr_ev* e = jr_push(t, EV_STOP, ctx->stop_code & 0xFFFF, NULL, 0);
        const uint32_t idx = e ? (uint32_t)(e - t->ev) : 0;
        t->n_stop++;
        spu_stop_raw(ctx);   /* may unwind (exit stop): the recording is then abandoned */
        if (e) {
            e = &t->ev[idx];
            e->a = ctx->status;
            e->b = (uint32_t)ctx->rcv_evt_n; e->c = (uint32_t)ctx->rcv_evt_i;
            e->d = ctx->rcv_evt[0];
        }
        return 1;
    }
    const jr_ev* e = jr_next(t, EV_STOP, ctx->stop_code & 0xFFFF);
    if (e->b != (uint32_t)ctx->rcv_evt_n)   /* an lv2 stop that queued a reply: not modelled */
        jr_fail(t, "stop 0x%X queued a mailbox reply in the recording (not replayable)", ctx->stop_code);
    ctx->status = e->a;
    return 1;
}

int spu_jobrec_no_lifted(const spu_context* ctx)
{
    const jr_tls* t = t_jr;
    return s_interp && t && t->active && t->replaying && t->ctx == ctx;
}

void spu_jobrec_irq(spu_context* ctx, uint32_t pending)
{
    jr_tls* t = jr_on(ctx);
    if (!t || !t->recording) return;
    t->n_irq++;
    if (pending & ~JR_EV_INTERNAL) t->n_irq_lr++;
    jr_ev* e = jr_push(t, EV_IRQ, 0, NULL, 0);
    if (e) { e->stream = 2; e->a = ctx->pc; e->b = pending; }
}

/* ------------------------------------------------------------------------- */
/* Replay driver                                                             */
/* ------------------------------------------------------------------------- */
static void jr_file_free(jr_file* f)
{
    free(f->buf); free(f->sidx[0]); free(f->sidx[1]);
    memset(f, 0, sizeof *f);
}

static int jr_file_load(const char* path, jr_file* f, char* err, size_t errn)
{
    memset(f, 0, sizeof *f);
    FILE* fp = fopen(path, "rb");
    if (!fp) { snprintf(err, errn, "cannot open"); return 0; }
    _fseeki64(fp, 0, SEEK_END);
    const long long sz = _ftelli64(fp);
    _fseeki64(fp, 0, SEEK_SET);
    f->buf = (uint8_t*)malloc((size_t)sz);
    f->size = (size_t)sz;
    const int rd = f->buf && fread(f->buf, 1, (size_t)sz, fp) == (size_t)sz;
    fclose(fp);
    if (!rd) { snprintf(err, errn, "read failed"); return 0; }
    const jr_hdr* h = (const jr_hdr*)f->buf;
    if (sz < (long long)sizeof *h || memcmp(h->magic, JR_MAGIC, 8) || h->version != JR_VERSION ||
        h->hdr_size != sizeof *h || h->state_size != sizeof(jr_state) || h->ev_size != sizeof(jr_ev)) {
        snprintf(err, errn, "not a version-%u recording of this build's layout", JR_VERSION);
        return 0;
    }
    size_t o = sizeof *h;
    f->h = h;
    f->st0 = (const jr_state*)(f->buf + o); o += sizeof(jr_state);
    f->gpr0 = (const u128*)(f->buf + o);    o += 128 * sizeof(u128);
    f->ls0 = f->buf + o;                    o += SPU_LS_SIZE;
    f->ev = (const jr_ev*)(f->buf + o);     o += (size_t)h->n_ev * sizeof(jr_ev);
    f->data = f->buf + o;                   o += h->data_len;
    f->st1 = (const jr_state*)(f->buf + o); o += sizeof(jr_state);
    f->gpr1 = (const u128*)(f->buf + o);    o += 128 * sizeof(u128);
    f->end_lines = f->buf + o;              o += (size_t)h->n_end_lines * 20;
    if (h->reserved[0] == 1u) { f->ranges = f->buf + o; f->n_ranges = h->reserved[5]; o += (size_t)h->reserved[5] * 16; }   /* policy-module window */
    if (o + 4 != f->size || memcmp(f->buf + o, "JEND", 4)) { snprintf(err, errn, "truncated"); return 0; }
    for (int s = 0; s < 2; s++) f->sidx[s] = (uint32_t*)malloc(((size_t)h->n_ev + 1) * 4);
    for (uint32_t i = 0; i < h->n_ev; i++) {
        const int s = f->ev[i].stream;
        if (s < 2) f->sidx[s][f->ns[s]++] = i;
    }
    const char* b = strrchr(path, JR_SEP);
    snprintf(f->name, sizeof f->name, "%s", b ? b + 1 : path);
    return 1;
}

typedef struct jr_result {
    int  pass;       /* 1 pass, 0 fail, -1 not loadable */
    int  ovl;
    uint32_t entry;
    char name[260];
    char why[1100];
    double us;       /* replay host time */
    double rec_us;   /* recorded job time */
    uint64_t hash;   /* final-state hash (determinism across repeats) */
} jr_result;

static uint64_t jr_fnv(uint64_t h, const void* p, size_t n)
{
    const uint8_t* b = (const uint8_t*)p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001B3ull; }
    return h;
}

extern SPU_THREAD_LOCAL unsigned g_spu_native_ran;   /* spu_channels.c: calls a native rewrite took */
extern SPU_THREAD_LOCAL unsigned g_spu_pmnat_ran;    /* spurs_pm_native.c: windows the native policy module took (this thread) */

/* The end-of-job context fields that must match. */
typedef struct { const char* name; size_t off, size; uint32_t mask; int dispatch; } jr_field;
#define JRF(f, m) { #f, offsetof(jr_state, f), sizeof(((jr_state*)0)->f), m, 0 }
#define JRD(f, m) { #f, offsetof(jr_state, f), sizeof(((jr_state*)0)->f), m, 1 }   /* lifted dispatch state */
static const jr_field s_end_fields[] = {
    JRF(pc, 0xFFFFFFFFu), JRF(status, 0xFFFFFFFFu), JRF(stop_code, 0xFFFFFFFFu),
    JRD(image_id, 0xFFFFFFFFu), JRF(resident_ovl, 0xFFFFFFFFu), JRD(resident_task, 0xFFFFFFFFu),
    JRD(module_img_a00, 0xFFFFFFFFu), JRF(decrementer, 0xFFFFFFFFu), JRF(srr0, 0xFFFFFFFFu),
    JRF(event_status, JR_EV_INTERNAL), JRF(event_mask, 0xFFFFFFFFu), JRF(int_enable, 0xFFFFFFFFu),
    JRF(irq_saved, 0xFFFFFFFFu), JRF(mfc_lsa, 0xFFFFFFFFu), JRF(mfc_eah, 0xFFFFFFFFu), JRF(mfc_eal, 0xFFFFFFFFu),
    JRF(mfc_size, 0xFFFFFFFFu), JRF(mfc_tag, 0xFFFFFFFFu), JRF(mfc_tag_mask, 0xFFFFFFFFu),
    JRF(mfc_tag_status, 0xFFFFFFFFu), JRF(atomic_stat, 0xFFFFFFFFu), JRD(code_base, 0xFFFFFFFFu),
    JRD(host_depth, 0xFFFFFFFFu), JRF(resv_line, 0), JRF(resident_code, 0),
    JRF(list_stall_mask, 0xFFFFFFFFu), JRF(list_stall_stat, 0xFFFFFFFFu), JRF(list_stall_elem_lsa, 0),
    JRF(list_stall_remaining, 0), JRF(list_stall_dest_lsa, 0), JRF(list_stall_cmd, 0),
    JRF(list_stall_ea_base, 0), JRF(rcv_evt_n, 0xFFFFFFFFu), JRF(mfc, 0),
};


/* ------------------------------------------------------------------------- */
/* Natives in the replay (agent/native204)                                   */
/* A native rewrite of a job's main function (work/rewrites/spu) cannot leave the local store as the  */
/* lifted code does (the dead stack frames of its callees, scratch buffers) and it does not issue the  */
/* lifted code's channel operations: it reads the job's inputs from guest memory and PUTs through the  */
/* MFC engine. So, in a replay:                                                                        */
/*  - spu_native_dead_ls(lo, hi): the native declares local-store ranges that are dead after it; the   */
/*    end-of-job local-store compare skips them.                                                       */
/*  - spu_native_replay_begin(ctx): guest memory is primed from the recording (every recorded GET's    */
/*    bytes at its EA, each atomic's line, the PUT targets committed) and held until the job ends.     */
/*  - spu_native_replay_end(ctx, ran): if the native ran, the recorded operations from the point it    */
/*    was entered up to the wrapper's last 32-byte PUT are replaced by checks of its results: every     */
/*    recorded PUT's bytes against guest memory (a 4096-byte command block only up to and including    */
/*    its first JUMP/RETURN word: the RSX never reads past it), every recorded atomic store against     */
/*    the guest line. The recorded stream positions then continue after that point.                    */
/* ------------------------------------------------------------------------- */
extern uint8_t* vm_base;
static SRWLOCK s_guest_lock = SRWLOCK_INIT;
#define JR_DEAD_MAX 1024   /* (edge-gpu) the GPU skinning test declares up to eight ranges a segment, dozens of segments a job */
static SPU_THREAD_LOCAL struct { uint32_t lo, hi; } t_dead[JR_DEAD_MAX];
static SPU_THREAD_LOCAL unsigned t_dead_n;
static SPU_THREAD_LOCAL struct { uint32_t ea, size; } t_primed[4096];
static SPU_THREAD_LOCAL unsigned t_primed_n;
/* 64 KB chunks of guest memory committed for this job's native: what the native may read in a replay */
static SPU_THREAD_LOCAL uint32_t t_chunks[8192];
static SPU_THREAD_LOCAL unsigned t_chunks_n;

void spu_native_dead_ls(uint32_t lo, uint32_t hi)
{
    if (!(g_spu_jobrec_mode & SPU_JOBREC_REPLAY) || hi <= lo) return;
    if (t_dead_n >= JR_DEAD_MAX) {   /* a range not declared: the end compare reports it */
        static int s_warned;
        if (!__atomic_exchange_n(&s_warned, 1, __ATOMIC_RELAXED)) fprintf(stderr, "[jobrec] more than %d dead local-store ranges in a job\n", JR_DEAD_MAX);
        return;
    }
    t_dead[t_dead_n].lo = lo & ~15u; t_dead[t_dead_n].hi = (hi + 15u) & ~15u; t_dead_n++;
}

static int jr_ls_dead(uint32_t a)
{
    for (unsigned i = 0; i < t_dead_n; i++) if (a >= t_dead[i].lo && a < t_dead[i].hi) return 1;
    return 0;
}

static void jr_commit(uint32_t ea, uint32_t size)
{
    const uint32_t lo = ea & ~0xFFFFu, hi = (ea + size + 0xFFFFu) & ~0xFFFFu;
    VirtualAlloc(vm_base + lo, (SIZE_T)(hi - lo), MEM_COMMIT, PAGE_READWRITE);
    for (uint32_t c = lo >> 16; c < (hi >> 16) && t_chunks_n < 8192; c++) {
        unsigned k = 0; while (k < t_chunks_n && t_chunks[k] != c) k++;
        if (k == t_chunks_n) t_chunks[t_chunks_n++] = c;
    }
    if (t_primed_n < 4096) { t_primed[t_primed_n].ea = ea; t_primed[t_primed_n].size = size; t_primed_n++; }
}


/* PS3_NATIVE_EA_LEAF (default 1; 0 = every call goes through mfc_ea_range_committed's inlined body, as before):
 * the natives ask this before each guest read (the job's own GET and PUT addresses: 0.3% of the busy samples of
 * the console run 91 workers), and in the game the answer is two bit tests in the committed-page bitmap that
 * mfc_ea_range_committed keeps. The function used to carry that routine's whole body, the VirtualQuery path
 * included, so each call built a 128-byte frame with six saved registers before it looked at a bit. The two
 * tests are now made first, in a function that needs no frame, and a miss (a page not yet known to be
 * committed, no guest memory) takes the original body, out of line. Same answer on every input: the tests are
 * mfc_ea_range_committed's own for a nonzero size inside 4 GB and a mapped guest space. */
static __attribute__((noinline)) int spu_native_ea_ok_full(uint32_t ea, uint32_t size);
static int s_native_ea_leaf = -1;
static __attribute__((noinline, cold)) int spu_native_ea_leaf_init(void)
{
    const char* e = getenv("PS3_NATIVE_EA_LEAF");
#ifdef __SWITCH__
    const int on = !(e && e[0] == '0');           /* the Switch build: on unless =0 */
#else
    const int on = e && e[0] == '1';              /* the PC builds: off unless =1 */
#endif
    __atomic_store_n(&s_native_ea_leaf, on, __ATOMIC_RELAXED);
    return on;
}

static __attribute__((noinline)) int spu_native_ea_ok_slow(uint32_t ea, uint32_t size);

/* The answer the leaf above already gave in the game, in a function with no call but a tail call: the range is inside
 * the mapped 4 GB above the first 64 KB, the recorder is off, the leaf is switched on (decided by an earlier call),
 * and both ends' 64 KB pages are marked committed. This returns 1 only where spu_native_ea_ok_slow (the previous body
 * of this function, unchanged) returns 1 for the same arguments; every other case, including the first call, runs
 * that body. It needs no stack frame, which the previous body did (its first-call initialisation is a call). */
int spu_native_ea_ok(uint32_t ea, uint32_t size)
{
    if (__builtin_expect(g_spu_jobrec_mode == 0, 1) && size && ea >= 0x10000u && (uint64_t)ea + size <= 0xFFFFFFFFull &&
        __builtin_expect(__atomic_load_n(&s_native_ea_leaf, __ATOMIC_RELAXED) > 0, 1) && vm_base) {
        extern uint8_t g_vm_page_bitmap[65536 / 8];
        const uint32_t p0 = ea >> 16, p1 = (ea + size - 1) >> 16;
        if (((__atomic_load_n(&g_vm_page_bitmap[p0 >> 3], __ATOMIC_ACQUIRE) >> (p0 & 7)) & 1) &&
            (p0 == p1 || ((__atomic_load_n(&g_vm_page_bitmap[p1 >> 3], __ATOMIC_ACQUIRE) >> (p1 & 7)) & 1)))
            return 1;
    }
    return spu_native_ea_ok_slow(ea, size);
}

static int spu_native_ea_ok_slow(uint32_t ea, uint32_t size)
{
    if (ea < 0x10000u || (uint64_t)ea + size > 0xFFFFFFFFull) return 0;
    if (__builtin_expect(g_spu_jobrec_mode == 0, 1) && size) {
        /* the replay's own branch below needs a recorder: with the recorder off there is none (t_jr is only set
         * by the recorder's hooks), and in the game's other modes the full body decides */
        int on = __atomic_load_n(&s_native_ea_leaf, __ATOMIC_RELAXED);
        if (__builtin_expect(on < 0, 0)) on = spu_native_ea_leaf_init();
        if (on && vm_base) {
            extern uint8_t g_vm_page_bitmap[65536 / 8];
            const uint32_t p0 = ea >> 16, p1 = (ea + size - 1) >> 16;
            if (((__atomic_load_n(&g_vm_page_bitmap[p0 >> 3], __ATOMIC_ACQUIRE) >> (p0 & 7)) & 1) &&
                (p0 == p1 || ((__atomic_load_n(&g_vm_page_bitmap[p1 >> 3], __ATOMIC_ACQUIRE) >> (p1 & 7)) & 1)))
                return 1;
        }
    }
    return spu_native_ea_ok_full(ea, size);
}

static int spu_native_ea_ok_full(uint32_t ea, uint32_t size)
{
    if (ea < 0x10000u || (uint64_t)ea + size > 0xFFFFFFFFull) return 0;
    jr_tls* t = t_jr;
    if (!t || !t->replaying || !t->guest_locked) return mfc_ea_range_committed(ea, size);   /* in the game: the DMA engine's own guard (commits on demand) */
    for (uint32_t c = ea >> 16; c <= (ea + (size ? size - 1 : 0)) >> 16; c++) {
        int hit = 0;
        for (unsigned i = 0; i < t_chunks_n; i++) if (t_chunks[i] == c) { hit = 1; break; }
        if (!hit) return 0;
    }
    return 1;
}

uint32_t spu_native_atomic_add32(spu_context* ctx, uint32_t ea, uint32_t v)
{
    jr_tls* t = jr_on(ctx);
    if (t && t->replaying && t->guest_locked) {
        /* the recording's own outcome: the first GETLLAR of this line that its PUTLLC then stored */
        const jr_file* f = t->f;
        const uint32_t line = ea & ~127u;
        for (uint32_t i = t->nat_atom; i < f->h->n_ev; i++) {
            const jr_ev* g = &f->ev[i];
            if (g->type != EV_ATOM || g->ch != MFC_GETLLAR_CMD || g->b != line) continue;
            for (uint32_t j = i + 1; j < f->h->n_ev; j++) {
                const jr_ev* p = &f->ev[j];
                if (p->type != EV_ATOM || p->ch != MFC_PUTLLC_CMD || p->b != line) continue;
                if (p->c != 0) break;               /* that attempt failed: the next GETLLAR */
                uint32_t be; memcpy(&be, f->data + g->off + 128 + (ea & 127u), 4);
                const uint32_t old = __builtin_bswap32(be), nw = __builtin_bswap32(old + v);
                memcpy(vm_base + ea, &nw, 4);
                memcpy(ctx->resv_line, f->data + p->off + 256, 128);   /* the reservation state the job's own atomic leaves */
                { uint64_t rw; memcpy(&rw, f->data + p->off + 384, 8); ctx->resv_word = rw; }
                ctx->atomic_stat = p->c;
                t->nat_atom = j + 1;
                return old;
            }
        }
        jr_fail(t, "native atomic add on ea=0x%08X: the recording has no such stored atomic", ea);
    }
    for (;;) {   /* as the job's own 0x190D8: GETLLAR into LS 0x80, add, PUTLLC, again on failure */
        ctx->mfc_lsa = 0x80; ctx->mfc_eal = ea & ~127u;
        spu_mfc_atomic_raw(ctx, MFC_GETLLAR_CMD);
        uint32_t be; memcpy(&be, ctx->ls + 0x80 + (ea & 127u), 4);
        const uint32_t old = __builtin_bswap32(be), nw = __builtin_bswap32(old + v);
        memcpy(ctx->ls + 0x80 + (ea & 127u), &nw, 4);
        spu_mfc_atomic_raw(ctx, MFC_PUTLLC_CMD);
        if (ctx->atomic_stat == 0) return old;
    }
}

int spu_native_replay_begin(spu_context* ctx)
{
    jr_tls* t = jr_on(ctx);
    if (!t || !t->replaying) return 0;
    const uint64_t q0 = jr_qpc();
    if (!t->guest_locked) {
        AcquireSRWLockExclusive(&s_guest_lock); t->guest_locked = 1;
        const jr_file* f = t->f;
        t_dead_n = 0; t_primed_n = 0; t_chunks_n = 0;
        t->nat_atom = t->cur[0] < f->ns[0] ? f->sidx[0][t->cur[0]] : 0;
        for (uint32_t i = f->h->n_ev; i-- > 0; ) {      /* last first: the earliest write wins */
            const jr_ev* e = &f->ev[i];
            if (e->type == EV_DMA && e->len) {
                if (mfc_is_get(e->ch)) { jr_commit(e->b, e->len); memcpy(vm_base + e->b, f->data + e->off, e->len); }
                else if (mfc_is_put(e->ch)) jr_commit(e->b, e->len);
            } else if (e->type == EV_ATOM && e->ch == MFC_GETLLAR_CMD && e->len >= 256) {
                jr_commit(e->b, 128); memcpy(vm_base + e->b, f->data + e->off + 128, 128);
            }
        }
    }
    t->prime_ticks += jr_qpc() - q0;
    return 1;
}

static int jr_is_cmd_end(uint32_t w) { return w == 0x00020000u || (w & 0xE0000003u) == 0x20000000u || (w & 3u) == 2u; }

void spu_native_replay_end(spu_context* ctx, int ran)
{
    jr_tls* t = jr_on(ctx);
    if (!t || !t->replaying || !ran) return;
    const uint64_t q0 = jr_qpc();
    const jr_file* f = t->f;
    t->native_ran = 1;
    /* the wrapper's record PUT = the last 32-byte PUT of stream 0; its channel writes start at the LSA write before it */
    uint32_t rec_pos = f->ns[0];
    for (uint32_t k = f->ns[0]; k-- > t->cur[0]; ) {
        const jr_ev* e = &f->ev[f->sidx[0][k]];
        if (e->type == EV_DMA && mfc_is_put(e->ch) && e->c == 32) { rec_pos = k; break; }
    }
    if (rec_pos == f->ns[0]) jr_fail(t, "native ran but the recording has no 32-byte record PUT after it");
    uint32_t g1 = f->sidx[0][rec_pos];
    for (uint32_t k = rec_pos; k-- > t->cur[0]; ) {
        const jr_ev* e = &f->ev[f->sidx[0][k]];
        if (e->type == EV_WRCH && e->ch == 0x10) { g1 = f->sidx[0][k]; break; }   /* MFC_LSA */
        if (e->type == EV_DMA) break;
    }
    const uint32_t g0 = t->cur[0] < f->ns[0] ? f->sidx[0][t->cur[0]] : g1;
    for (uint32_t i = g0; i < g1; i++) {
        const jr_ev* e = &f->ev[i];
        if (e->type == EV_DMA && mfc_is_put(e->ch) && e->len) {
            const uint8_t* rec = f->data + e->off; const uint8_t* g = vm_base + e->b;
            uint32_t n = e->len;
            if (n == 4096) {   /* a command block: compare through its first JUMP/RETURN word */
                uint32_t k = 0;
                while (k < 4096 && !jr_is_cmd_end(((uint32_t)rec[k] << 24) | ((uint32_t)rec[k + 1] << 16) | ((uint32_t)rec[k + 2] << 8) | rec[k + 3])) k += 4;
                n = k + 4 > 4096 ? 4096 : k + 4;
            }
            if (memcmp(g, rec, n)) {
                uint32_t k = 0; while (g[k] == rec[k]) k++;
                jr_fail(t, "native PUT ea=0x%08X size=0x%X: byte +0x%X is %02X, recording %02X (compared %u bytes)", e->b, e->len, k, g[k], rec[k], n);
            }
        } else if (e->type == EV_ATOM && e->ch == MFC_PUTLLC_CMD && e->c == 0 && e->len >= 128) {
            uint32_t later = 0;     /* only the last successful store to a line is visible */
            for (uint32_t j = i + 1; j < g1; j++) { const jr_ev* x = &f->ev[j]; if (x->type == EV_ATOM && x->ch == MFC_PUTLLC_CMD && x->c == 0 && x->b == e->b) later = 1; }
            if (!later && memcmp(vm_base + e->b, f->data + e->off, 128))
                jr_fail(t, "native atomic store to ea=0x%08X differs from the recording", e->b);
        }
    }
    for (int s = 0; s < 2; s++) {
        uint32_t k = t->cur[s];
        while (k < f->ns[s] && f->sidx[s][k] < g1) k++;
        t->cur[s] = k;
    }
    t->prime_ticks += jr_qpc() - q0;
}

static void jr_guest_release(jr_tls* t)
{
    if (!t->guest_locked) return;
    for (unsigned i = 0; i < t_primed_n; i++) memset(vm_base + t_primed[i].ea, 0, t_primed[i].size);
    t_primed_n = 0; t->guest_locked = 0;
    ReleaseSRWLockExclusive(&s_guest_lock);
}

/* PS3_JOBREPLAY_RESIDENT=soft: a difference in the end state's resident_code table alone does not fail the replay (it is
 * reported as a PASS whose reason says so); every other field, the registers and the local store are still compared.
 * Without it resident_code is the first array compared and its difference hides all the later ones. */
static int s_resident_soft = 0;

/* 1 = equal; else describes the first difference into why */
static int jr_compare_end(const jr_file* f, spu_context* ctx, const uint8_t* rec_ls, char* why, size_t wn)
{
    jr_state now; jr_capture(ctx, &now);
    int rc_diff = 0;
    for (size_t i = 0; i < sizeof s_end_fields / sizeof s_end_fields[0]; i++) {
        const jr_field* d = &s_end_fields[i];
        if (d->dispatch && s_interp) continue;
        const uint8_t* a = (const uint8_t*)&now + d->off;
        const uint8_t* b = (const uint8_t*)f->st1 + d->off;
        size_t sz = d->size;
        if (d->off == offsetof(jr_state, mfc)) sz = f->st1->mfc_bytes;
        /* host_depth of a policy-module window is the host stack the lifted caller frames (0x2C00 -> 0x3148 -> the job call) build, which
         * a window replay (it enters at 0x3218 with no caller frame, and returns by an indirect branch) does not have: run 99 windows
         * recorded at depth 4 end at depth 2 in the replay, the synthetic ones (recorded from a harness-called job) 4 -> 5 both ways. Not a
         * guest-visible value; every operation, register, the local store and the other fields are compared. */
        if (f->h->reserved[0] == 1u && d->off == offsetof(jr_state, host_depth)) continue;
        if (d->mask && sz == 4) {
            uint32_t x, y; memcpy(&x, a, 4); memcpy(&y, b, 4);
            if ((x ^ y) & d->mask) {
                snprintf(why, wn, "end context %s = 0x%X, recording 0x%X", d->name, x & d->mask, y & d->mask);
                return 0;
            }
        } else if (memcmp(a, b, sz)) {
            if (s_resident_soft && d->off == offsetof(jr_state, resident_code)) { rc_diff = 1; continue; }
            size_t k = 0; while (a[k] == b[k]) k++;
            snprintf(why, wn, "end context %s differs at byte %zu (%02X, recording %02X)", d->name, k, a[k], b[k]);
            return 0;
        }
    }
    /* A native rewrite ran in this job (spu_native_entry): it leaves the volatile
     * registers r2, r4..r79 as the SPU ABI allows (no caller reads them), so only the
     * ABI-visible ones are compared -- the link, the stack pointer, r3, r80..r127. The
     * job's outputs (DMA, channels, atomics) and the local store are compared in full. */
    const int abi_only = g_spu_native_ran != 0;
    /* A window the native policy module took leaves r11..r79 as it likes: the job it calls gets r3..r10 (and r0, r1, r80..r127);
     * what the lifted code leaves there is the dead temporaries of the blocks the native does not run. */
    const int pm_nat = g_spu_pmnat_ran != 0;
    for (int r = 0; r < 128; r++)
        if (!(abi_only && (r == 2 || (r >= 4 && r < 80))) && !(pm_nat && r >= 11 && r <= 79) && memcmp(&ctx->gpr[r], &f->gpr1[r], 16)) {
            int nr = 0; for (int q = 0; q < 128; q++) nr += memcmp(&ctx->gpr[q], &f->gpr1[q], 16) != 0;
            snprintf(why, wn, "end register r%d = %08X %08X %08X %08X, recording %08X %08X %08X %08X (%d registers differ)",
                     r, ctx->gpr[r]._u32[0], ctx->gpr[r]._u32[1], ctx->gpr[r]._u32[2], ctx->gpr[r]._u32[3],
                     f->gpr1[r]._u32[0], f->gpr1[r]._u32[1], f->gpr1[r]._u32[2], f->gpr1[r]._u32[3], nr);
            return 0;
        }
    int ls_diff = 0;
    if (t_dead_n) {   /* a native ran: the ranges it declared dead are not compared */
        for (uint32_t a = 0; a < SPU_LS_SIZE && !ls_diff; a += 16)
            if (!jr_ls_dead(a) && memcmp(ctx->ls + a, rec_ls + a, 16)) ls_diff = 1;
    } else ls_diff = memcmp(ctx->ls, rec_ls, SPU_LS_SIZE) != 0;
    if (ls_diff) {
        uint32_t first = 0, lines = 0;
        for (uint32_t a = 0; a < SPU_LS_SIZE; a += 16)
            if (!jr_ls_dead(a) && memcmp(ctx->ls + a, rec_ls + a, 16)) { if (!lines) first = a; lines++; }
        uint32_t k = first; while (ctx->ls[k] == rec_ls[k]) k++;
        int n = snprintf(why, wn, "end local store: %u line(s) differ, first at LS 0x%05X; line 0x%05X replay/recording/start:",
                         lines, k, first);
        for (int row = 0; row < 3 && n < (int)wn - 60; row++) {
            const uint8_t* src = row == 0 ? ctx->ls : row == 1 ? rec_ls : f->ls0;
            n += snprintf(why + n, wn - (size_t)n, " ");
            for (int i = 0; i < 16; i++) n += snprintf(why + n, wn - (size_t)n, "%02X", src[first + i]);
        }
        return 0;
    }
    if (rc_diff) snprintf(why, wn, "resident_code differs (ignored: PS3_JOBREPLAY_RESIDENT=soft)");
    return 1;
}

static void jr_replay_entry(spu_context* ctx)
{
    jr_tls* t = t_jr;
    /* spu_run_with_halt zeroed these: the job runs at the depth it ran at */
    ctx->host_depth = t->f->st0->host_depth;
    ctx->steps = t->f->st0->steps;
    ctx->drain_ret_pc = t->f->st0->drain_ret_pc;
    if (t->pm_replay) { jr_pm_replay_entry(ctx); return; }   /* a policy-module window: runs until its next job call */
    if (s_interp) {
        spu_interp_run_until(ctx, ctx->pc, t->f->h->ret_pc);
        if ((ctx->pc & SPU_LS_MASK) != t->f->h->ret_pc || ctx->status != SPU_STATUS_RUNNING) return;
    } else {
        /* the PS3_SPURS_NATIVE_JOBS probe sees a replayed job window as it sees a live one */
        if (g_spu_spursnat & 3) spurs_native_note_job_begin(ctx, t->f->h->ovl, ctx->ls, jr_ns(jr_qpc()));
        jr_call_job(ctx, t->f->h->ret_pc);
        if (g_spu_spursnat & 3) spurs_native_note_job_end(ctx, t->f->h->ovl, jr_ns(jr_qpc()));
    }
    t->done = 1;
}

static volatile long s_native_jobs = 0;   /* replayed jobs in which a native rewrite ran */
static int s_break_get = 0;   /* PS3_JOBREPLAY_BREAK=get: corrupt one served GET byte (checker self-test) */

/* A replay that runs away (a broken build looping) is stopped by the
 * watchdog in spu_jobreplay_main: stop_request is checked at trampoline
 * transfers and channel waits. */
typedef struct jr_slot { SRWLOCK lock; spu_context* ctx; uint64_t t0_ms; } jr_slot;

static void jr_replay_one(const jr_file* f, jr_result* r, uint8_t* rec_ls, jr_slot* slot)
{
    jr_tls* t = jr_tls_get();
    spu_context* ctx = (spu_context*)_aligned_malloc(sizeof(spu_context), 64);
    spu_context_init(ctx, f->h->spu_id);
    jr_restore(ctx, f->st0);
    memcpy(ctx->gpr, f->gpr0, sizeof ctx->gpr);
    memcpy(ctx->ls, f->ls0, SPU_LS_SIZE);
    t->active = 1; t->ctx = ctx; t->recording = 0; t->replaying = 1; t->skip = 0;
    t->f = f; t->cur[0] = t->cur[1] = 0; t->failed = 0; t->done = 0; t->why[0] = 0;
    t->pm = 0; t->pm_replay = f->h->reserved[0] == 1u; t->pm_done = 0; t->pm_pass = 0; t->pm_why[0] = 0;
    AcquireSRWLockExclusive(&slot->lock); slot->ctx = ctx; slot->t0_ms = jr_ms_now(); ReleaseSRWLockExclusive(&slot->lock);
    const uint64_t q0 = jr_qpc();
    g_spu_native_ran = 0; g_spu_pmnat_ran = 0; t_dead_n = 0; t_primed_n = 0; t->guest_locked = 0; t->native_ran = 0; t->prime_ticks = 0; t->nat_atom = 0;
    const int halted = spu_run_with_halt(jr_replay_entry, ctx);
    if (g_spu_native_ran) __atomic_add_fetch(&s_native_jobs, 1, __ATOMIC_RELAXED);
    AcquireSRWLockExclusive(&slot->lock); slot->ctx = NULL; ReleaseSRWLockExclusive(&slot->lock);
    r->us = jr_ns(jr_qpc() - q0 - t->prime_ticks) / 1e3;
    t->active = 0; t->replaying = 0;
    r->rec_us = f->h->dur_ns / 1e3;
    if (t->failed) {
        r->pass = 0; snprintf(r->why, sizeof r->why, "%s", t->why);
    } else if (t->pm_replay) {   /* a policy-module window: compared at its next job call (jr_pm_replay_job) */
        if (!t->pm_done) {
            r->pass = 0;
            snprintf(r->why, sizeof r->why, "the window never reached its next job call (halted=%d stop_request=%u status=0x%X pc=0x%05X; "
                     "recorded end pc 0x%05X)", halted, ctx->stop_request, ctx->status, ctx->pc & SPU_LS_MASK, f->h->ret_pc);
        } else { r->pass = t->pm_pass; snprintf(r->why, sizeof r->why, "%s", t->pm_why); }
    } else if (halted || !t->done) {
        r->pass = 0;
        snprintf(r->why, sizeof r->why, "the job did not return (halted=%d stop_request=%u status=0x%X pc=0x%05X)",
                 halted, ctx->stop_request, ctx->status, ctx->pc & SPU_LS_MASK);
    } else if (t->cur[0] != f->ns[0] || t->cur[1] != f->ns[1]) {
        r->pass = 0;
        const int s = t->cur[0] != f->ns[0] ? 0 : 1;
        const jr_ev* e = &f->ev[f->sidx[s][t->cur[s]]];
        snprintf(r->why, sizeof r->why, "missing operations: stream %d replayed %u of %u; next recorded %s 0x%X a=0x%X b=0x%X",
                 s, t->cur[s], f->ns[s], s_ev_name[e->type < 8 ? e->type : 0], e->ch, e->a, e->b);
    } else {
        memcpy(rec_ls, f->ls0, SPU_LS_SIZE);
        for (uint32_t i = 0; i < f->h->n_end_lines; i++) {
            uint32_t a; memcpy(&a, f->end_lines + 20 * i, 4);
            memcpy(rec_ls + (a & SPU_LS_MASK & ~15u), f->end_lines + 20 * i + 4, 16);
        }
        r->pass = jr_compare_end(f, ctx, rec_ls, r->why, sizeof r->why);
    }
    uint64_t h = 0xCBF29CE484222325ull;
    h = jr_fnv(h, ctx->gpr, sizeof ctx->gpr); h = jr_fnv(h, ctx->ls, SPU_LS_SIZE);
    h = jr_fnv(h, &r->pass, sizeof r->pass); h = jr_fnv(h, r->why, strlen(r->why));
    r->hash = h;
    t->pm_replay = 0;
    jr_guest_release(t);
    t_dead_n = 0;
    spu_mfc_release(ctx);
    _aligned_free(ctx);
}

/* ---- console-mode replay (PS3_JOBREPLAY_LAX=1) ----------------------------------------------------------------------------
 * The job runs with the recorder off, on guest memory made from the recordings, so every channel, DMA, PUT hook and atomic takes the
 * path it takes in the game. The segments of a recording are laid out as one list (total = their number, next = 0), the job is run
 * again while records are unclaimed, as the game's submitter does, and a stand-in for the command reader follows the filled holes and
 * moves the labels. It checks that every record is finished once and no early stop is lost.
 *
 * PS3_JOBREPLAY_LAX_HOLE=1|2 unmarks one mesh's holes: a format word without type and size, or the index array moved by 16 onto a list of zeros.
 * PS3_JOBREPLAY_LAX_WARM=job prints the counters as they stood before that job ([lax-warm]).
 * Switches: PS3_JOBREPLAY_LAX_RING=bytes (size of each SPU's guest ring), _STALL=M:L (after every M finished records the labels stand
 * for L launches), _LIMIT=ticks (the job's time limit), _FRAME=segments (segments per renderer frame), _THREADS=1|2 (contexts on one
 * list), _HALT=M (every M-th job is halted inside a segment the lifted path took over), _CHANGE=segments:noted (one stream byte of a
 * mesh is changed after that many segments, with or without a write note), _LEARN=segments:noted (the same, but while that mesh is being
 * learned: after its lifted segment's hole is written and before the learn closes).
 * At the end of every renderer frame each stamp the native loop published in that frame, and that still stands, must resolve. */
extern void spu_egpu_set_ring(uint8_t* ring, uint32_t bytes) __attribute__((weak));
extern void spu_egpu_frame(void) __attribute__((weak));
extern uint32_t spu_egpu_gen(void) __attribute__((weak));
extern void spu_emesh_counters_sum(unsigned long long out[SPU_EMESH_COUNTERS]) __attribute__((weak));
extern void spu_emesh_occupancy(uint32_t* ready, uint32_t* refused, uint32_t* store_bytes, uint32_t* host_bytes) __attribute__((weak));
extern spu_emesh_entry* spu_emesh_acquire(const spu_emesh_key* key, spu_emesh_verdict* why) __attribute__((weak));
extern void spu_emesh_release(spu_emesh_entry* entry) __attribute__((weak));
extern int spu_emesh_known(const spu_emesh_key* key) __attribute__((weak));
extern int spu_emesh_vertex_view(const uint8_t* head, uint32_t ea0, spu_egpu_item* out) __attribute__((weak));
extern int spu_emesh_index_view(const uint8_t* head, uint32_t ea, spu_eidx_view* out, spu_emesh_entry** hold) __attribute__((weak));
extern void spu_emesh_index_release(spu_emesh_entry* hold) __attribute__((weak));
extern void (*g_spu_put_hook)(uint32_t ea, uint32_t size);

#ifndef EDGE_NATIVE_CHECK_MUTATION
#define EDGE_NATIVE_CHECK_MUTATION 0
#endif

enum {
    JR_LAX_SPUS = 5, JR_LAX_CONTEXTS = 2, JR_LAX_RECORDS = 512, JR_LAX_RING_BYTES = 128 << 20, JR_LAX_LINE = 128,
    JR_LAX_SPU_NUMBER_LS = 0x1330, JR_LAX_RING_START_METHOD = 0x1710, JR_LAX_FORMAT_METHOD = 0x1740,
    JR_LAX_INDEX_ARRAY_METHOD = 0x181C, JR_LAX_UNMARK_FORMAT = 1,
    JR_LAX_LOCATION_BIT = 1u << 31, JR_LAX_HEADER_INDEX_COUNT = 0x0A, JR_LAX_FRAME_SEGMENTS = 1700, JR_LAX_PARAM_SITES = 8, JR_LAX_PATCHES = 4, JR_LAX_KEYS = 4096,
    JR_LAX_HOLE_SCAN = 80, JR_LAX_LABEL_METHOD = 0x1D6C, JR_LAX_RELEASE_METHOD = 0x1D74, JR_LAX_SPARE_ROUNDS = 64,
    JR_LAX_LOGGED = 24, JR_LAX_STAMPS = 1 << 14, JR_LAX_VERTEX_ARRAY_METHOD = 0x1680, JR_LAX_VERTEX_ARRAYS = 16
};
#define JR_LAX_LABEL_BASE 0x20000000u
#define JR_LAX_JUMP 0x20000000u

typedef struct { int known; uint32_t ea; uint8_t line[JR_LAX_LINE]; uint32_t cursor; } jr_lax_ring;

typedef struct {
    spu_context* ctx;
    uint32_t spu;
    const jr_file* f;
    int halted;
} jr_lax_context;

typedef struct {
    uint32_t records, list_ea, counter_ea, stop_ea, ring_ctrl;
    uint8_t rec[JR_LAX_RECORDS][32];
    uint32_t hole[JR_LAX_RECORDS];
    uint32_t hole_puts[JR_LAX_RECORDS];
    uint32_t ls_param[JR_LAX_PARAM_SITES], ls_params;
} jr_lax_list;

typedef struct { uint32_t ea; uint8_t bytes[16]; } jr_lax_stamp;

/* allocated when the console mode is chosen: the file is in the game's binary too */
typedef struct {
    jr_lax_list list;
    spu_emesh_key keys[JR_LAX_KEYS];
    uint32_t key_uses[JR_LAX_KEYS];
    jr_lax_stamp stamps[JR_LAX_STAMPS];
} jr_lax_tables;

static jr_lax_tables* s_lax_t;
static uint32_t s_lax_stamp_count;
static int s_lax_learn_watch;
static int s_lax;
static struct {
    uint32_t ring_bytes, stall_every, stall_rounds, limit, frame, threads, halt_every, change_at, change_noted, learn_at, learn_noted, warm, unmark;
    int limit_set;
} s_lax_cfg;
static jr_lax_ring s_lax_ring[JR_LAX_SPUS];
static jr_lax_context s_lax_ctx[JR_LAX_CONTEXTS];
static struct { uint32_t ea; uint8_t value; } s_lax_patch[JR_LAX_PATCHES];
static unsigned s_lax_patches;
static spu_emesh_key s_lax_changed_key;
static unsigned long long s_lax_warm[SPU_EMESH_COUNTERS];
static unsigned s_lax_key_count;
static void (*s_lax_put_next)(uint32_t, uint32_t);
static uint32_t s_lax_go, s_lax_done;
static uint32_t s_lax_consumed, s_lax_stalled_for, s_lax_since_stall, s_lax_since_frame;
static uint32_t s_lax_last_release[JR_LAX_SPUS];
static uint8_t s_lax_releases[JR_LAX_SPUS], s_lax_cursor_released[JR_LAX_SPUS];
static int s_lax_halt_armed;
static unsigned long long s_lax_lifted_at_start;
static SPU_THREAD_LOCAL spu_context* t_lax_ctx;
static struct {
    unsigned long long jobs, records, launches, relaunches, stops, unfinished, double_put, halted, failed, changed, label_backwards,
        stamps_checked, stamps_lost, learn_changed, learned_changed;
} s_lax_sum;

static uint32_t jr_rd32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void jr_wr32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static void jr_lax_yield(void)
{
#ifdef _WIN32
    SwitchToThread();
#else
    sched_yield();
#endif
}

static unsigned long long jr_lax_counter(spu_emesh_counter c)
{
    if (!spu_emesh_counters_sum) return 0;
    unsigned long long sum[SPU_EMESH_COUNTERS];
    spu_emesh_counters_sum(sum);
    return sum[c];
}

/* The data word the hole in guest memory carries for a method, NULL if it has none */
static uint8_t* jr_lax_hole_word(uint8_t* hole, uint32_t wanted)
{
    for (uint32_t w = 0; w < JR_LAX_HOLE_SCAN; ) {
        const uint32_t x = jr_rd32(hole + 4 * w);
        if (!x) { w++; continue; }
        const uint32_t method = x & 0x1FFCu, count = (x >> 18) & 0x7FFu;
        if (method == 0x100) break;
        if (wanted >= method && wanted < method + 4 * count) return hole + 4 * (w + 1 + (wanted - method) / 4);
        w += 1 + count;
    }
    return NULL;
}

/* Guest memory behind an offset of one of the SPU rings, NULL if it is in none */
static uint8_t* jr_lax_ring_bytes(uint32_t offset, uint32_t bytes)
{
    for (int s = 0; s < JR_LAX_SPUS; s++) {
        if (!s_lax_ring[s].known) continue;
        const uint32_t start = jr_rd32(s_lax_ring[s].line), io = jr_rd32(s_lax_ring[s].line + 4), end = jr_rd32(s_lax_ring[s].line + 8);
        const uint32_t at = (offset & ~JR_LAX_LOCATION_BIT) - io;
        if (at < end - start && bytes <= end - start - at) return vm_base + start + at;
    }
    return NULL;
}

/* PS3_JOBREPLAY_LAX_HOLE: one mesh's hole loses the mark a stored hole must carry, after every PUT of it */
static void jr_lax_unmark(const uint8_t* record, uint8_t* hole)
{
    const spu_emesh_key key = spu_emesh_key_of(record);
    if (!s_lax_sum.changed) { s_lax_changed_key = key; s_lax_sum.changed = 1; }
    if (memcmp(&key, &s_lax_changed_key, sizeof key)) return;
    if (s_lax_cfg.unmark == JR_LAX_UNMARK_FORMAT) {
        uint8_t* const format = jr_lax_hole_word(hole, JR_LAX_FORMAT_METHOD);
        if (format) format[3] = 0;
    } else {
        /* what the moved array names are valid indices (all 0), so only the rule on its address can refuse the list */
        uint8_t* const array = jr_lax_hole_word(hole, JR_LAX_INDEX_ARRAY_METHOD);
        const uint8_t* const header = vm_base + jr_rd32(record + SPU_EMESH_REC_HEADER);
        const uint32_t bytes = 2u * ((uint32_t)header[JR_LAX_HEADER_INDEX_COUNT] << 8 | header[JR_LAX_HEADER_INDEX_COUNT + 1]);
        if (!array) return;
        jr_wr32(array, jr_rd32(array) + 16u);
        uint8_t* const list = jr_lax_ring_bytes(jr_rd32(array), bytes);
        if (list) memset(list, 0, bytes);
    }
}

/* Change one byte in the middle third of the largest vertex stream of a record's mesh; 1 = changed */
static int jr_lax_change(const uint8_t* record, int noted)
{
    const uint8_t* const header = vm_base + jr_rd32(record + SPU_EMESH_REC_HEADER);
    static const uint8_t k_ea[] = { 0x14, 0x18, 0x20 }, k_size[] = { 0x26, 0x28, 0x30 };
    uint32_t ea = 0, size = 0;
    for (unsigned i = 0; i < 3; i++) {
        const uint32_t n = (uint32_t)header[k_size[i]] << 8 | header[k_size[i] + 1];
        if (jr_rd32(header + k_ea[i]) && n > size) { ea = jr_rd32(header + k_ea[i]); size = n; }
    }
    if (!ea || size < 128 || s_lax_patches == JR_LAX_PATCHES) return 0;
    const uint32_t at = ea + (size / 3 & ~3u) + 3;
    vm_base[at] ^= 1;
    s_lax_patch[s_lax_patches].ea = at; s_lax_patch[s_lax_patches++].value = vm_base[at];
    if (noted && s_lax_put_next) s_lax_put_next(at, 1);
    s_lax_changed_key = spu_emesh_key_of(record);
    s_lax_sum.changed++;
    fprintf(stderr, "[lax] changed %s: mesh %08x variant %08x byte %08x of stream %08x+%u\n", noted ? "noted" : "silent",
            s_lax_changed_key.header_ea, s_lax_changed_key.variant, at, ea, size);
    return 1;
}

/* Another variant of the mesh may share its streams; one learned before an unnoted write is the audit's to find, not the learn's */
static int jr_lax_variant_learned(const spu_emesh_key* key)
{
    for (unsigned i = 0; i < s_lax_key_count; i++)
        if (s_lax_t->keys[i].header_ea == key->header_ea && spu_emesh_known(&s_lax_t->keys[i])) return 1;
    return 0;
}

/* PS3_JOBREPLAY_LAX_LEARN: a hole is written while its mesh is still being learned, so the streams change between the opening and the
 * closing of that learn. The learn must end refused: by the next hole, and at the job's end, the mesh is not in the store. */
static void jr_lax_learn_change(const uint8_t* record)
{
    const spu_emesh_key key = spu_emesh_key_of(record);
    spu_emesh_verdict why = SPU_EMESH_OK;
    spu_emesh_entry* const entry = spu_emesh_acquire(&key, &why);
    if (entry) spu_emesh_release(entry);
    else if (why == SPU_EMESH_BUSY && !jr_lax_variant_learned(&key) && jr_lax_change(record, (int)s_lax_cfg.learn_noted)) {
        s_lax_sum.learn_changed++;
        s_lax_learn_watch = 1;
    }
}

static void jr_lax_learn_verdict(void)
{
    if (!s_lax_learn_watch) return;
    s_lax_learn_watch = 0;
    spu_emesh_verdict why = SPU_EMESH_OK;
    spu_emesh_entry* const entry = spu_emesh_acquire(&s_lax_changed_key, &why);
    if (!entry) return;
    spu_emesh_release(entry);
    s_lax_sum.learned_changed++;
}

static void jr_lax_note_stamp(const uint8_t* head)
{
    const uint32_t i = __atomic_fetch_add(&s_lax_stamp_count, 1u, __ATOMIC_RELAXED);
    if (i >= JR_LAX_STAMPS) return;
    s_lax_t->stamps[i].ea = (uint32_t)(head - vm_base);
    memcpy(s_lax_t->stamps[i].bytes, head, sizeof s_lax_t->stamps[i].bytes);
}

static const uint8_t* jr_lax_hole_target(uint8_t* hole, uint32_t method)
{
    const uint8_t* const word = jr_lax_hole_word(hole, method);
    return word ? jr_lax_ring_bytes(jr_rd32(word), sizeof(spu_emesh_stamp)) : NULL;
}

/* A native segment's stamps, found as a reader finds them: at the addresses its hole's commands name. Only this frame's vertex stamp
 * says the segment is native: a native item writes 16 bytes of its vertex range, so an older frame's stamp can survive inside it. */
static void jr_lax_note_stamps(uint8_t* hole)
{
    if (!spu_egpu_gen) return;
    int native = 0;
    for (unsigned i = 0; i < JR_LAX_VERTEX_ARRAYS; i++) {
        const uint8_t* const head = jr_lax_hole_target(hole, JR_LAX_VERTEX_ARRAY_METHOD + 4 * i);
        if (!head || !spu_emesh_is_vertex_stamp(head)) continue;
        uint32_t w[4];
        memcpy(w, head, sizeof w);
        if (spu_emesh_stamp_gen(w[2], spu_egpu_gen()) != spu_egpu_gen()) continue;
        native = 1;
        jr_lax_note_stamp(head);
    }
    const uint8_t* const list = jr_lax_hole_target(hole, JR_LAX_INDEX_ARRAY_METHOD);
    if (native && list && spu_emesh_is_index_stamp(list)) jr_lax_note_stamp(list);
}

/* Before the frame advances: a published stamp nobody has written over since must still name data the renderer can take */
static void jr_lax_check_stamps(void)
{
    const uint32_t n = s_lax_stamp_count < JR_LAX_STAMPS ? s_lax_stamp_count : JR_LAX_STAMPS;
    s_lax_stamp_count = 0;
    if (!spu_emesh_vertex_view || !spu_emesh_index_view) return;
    for (uint32_t i = 0; i < n; i++) {
        const jr_lax_stamp* const stamp = &s_lax_t->stamps[i];
        const uint8_t* const head = vm_base + stamp->ea;
        if (memcmp(head, stamp->bytes, sizeof stamp->bytes)) continue;
        int resolves;
        if (spu_emesh_is_vertex_stamp(head)) {
            spu_egpu_item item;
            resolves = spu_emesh_vertex_view(head, stamp->ea, &item);
        } else {
            spu_eidx_view view;
            spu_emesh_entry* hold = NULL;
            resolves = spu_emesh_index_view(head, stamp->ea, &view, &hold);
            if (resolves) spu_emesh_index_release(hold);
        }
        s_lax_sum.stamps_checked++;
        if (!resolves && s_lax_sum.stamps_lost++ < JR_LAX_LOGGED) fprintf(stderr, "[lax] stamp at %08x no longer resolves\n", stamp->ea);
    }
}

/* Every PUT of the replayed job: counts the writes that fill each record's hole, notes published stamps and halts a job on request */
static void jr_lax_put(uint32_t ea, uint32_t size)
{
    for (uint32_t i = 0; i < s_lax_t->list.records; i++)
        if (s_lax_t->list.hole[i] >= ea && s_lax_t->list.hole[i] - ea < size) {
            __atomic_fetch_add(&s_lax_t->list.hole_puts[i], 1u, __ATOMIC_RELAXED);
            if (s_lax_cfg.unmark) jr_lax_unmark(s_lax_t->list.rec[i], vm_base + s_lax_t->list.hole[i]);
            jr_lax_note_stamps(vm_base + s_lax_t->list.hole[i]);
            jr_lax_learn_verdict();
            if (s_lax_cfg.learn_at && !s_lax_sum.learn_changed && s_lax_sum.records >= s_lax_cfg.learn_at)
                jr_lax_learn_change(s_lax_t->list.rec[i]);
        }
    if (s_lax_halt_armed && t_lax_ctx && jr_lax_counter(SPU_EMESH_C_LIFTED) > s_lax_lifted_at_start) {
        s_lax_halt_armed = 0;
        __atomic_store_n(&t_lax_ctx->stop_request, 1u, __ATOMIC_RELEASE);
    }
    if (s_lax_put_next) s_lax_put_next(ea, size);
}

static void jr_lax_apply_gets(const jr_file* f)
{
    for (uint32_t i = f->h->n_ev; i-- > 0; ) {      /* last first: what the job read first stays */
        const jr_ev* e = &f->ev[i];
        if (e->type == EV_DMA && e->len && mfc_is_get(e->ch)) memcpy(vm_base + e->b, f->data + e->off, e->len);
    }
}

static int jr_lax_line_excluded(uint32_t ea)
{
    if (ea == (s_lax_t->list.counter_ea & ~127u) || ea == (s_lax_t->list.stop_ea & ~127u)) return 1;
    for (int s = 0; s < JR_LAX_SPUS; s++)
        if (s_lax_ring[s].known && s_lax_ring[s].ea == ea) return 1;
    return 0;
}

static void jr_lax_apply_lines(const jr_file* f)
{
    for (uint32_t i = f->h->n_ev; i-- > 0; ) {
        const jr_ev* e = &f->ev[i];
        if (e->type == EV_ATOM && e->ch == MFC_GETLLAR_CMD && e->len >= 256 && !jr_lax_line_excluded(e->b))
            memcpy(vm_base + e->b, f->data + e->off + 128, 128);
    }
}

static void jr_lax_remember_key(const uint8_t* record)
{
    const spu_emesh_key k = spu_emesh_key_of(record);
    for (unsigned i = 0; i < s_lax_key_count; i++)
        if (!memcmp(&s_lax_t->keys[i], &k, sizeof k)) { s_lax_t->key_uses[i]++; return; }
    if (s_lax_key_count < JR_LAX_KEYS) { s_lax_t->key_uses[s_lax_key_count] = 1; s_lax_t->keys[s_lax_key_count++] = k; }
}

/* the records a job claimed: each 32-byte GET whose mesh header the job read next */
static uint32_t jr_lax_records(const jr_file* f, uint8_t rec[][32], uint32_t* ea_first)
{
    const jr_ev* prev = NULL;
    uint32_t n = 0;
    for (uint32_t i = 0; i < f->h->n_ev; i++) {
        const jr_ev* e = &f->ev[i];
        if (e->type != EV_DMA || !e->len || !mfc_is_get(e->ch)) continue;
        if (prev && prev->len == 32 && e->len == SPU_EMESH_HEADER_BYTES && jr_rd32(f->data + prev->off + SPU_EMESH_REC_HEADER) == e->b &&
            n < JR_LAX_RECORDS) {
            if (!n) *ea_first = prev->b;
            memcpy(rec[n++], f->data + prev->off, 32);
        }
        prev = e;
    }
    return n;
}

static const uint8_t* jr_lax_find_line(const jr_file* f, uint32_t ea)
{
    for (uint32_t i = 0; i < f->h->n_ev; i++) {
        const jr_ev* e = &f->ev[i];
        if (e->type == EV_ATOM && e->ch == MFC_GETLLAR_CMD && e->len >= 256 && e->b == ea) return f->data + e->off + 128;
    }
    return NULL;
}

/* a parameter block: ring control, counter line, stop counter, time limit; the three addresses lie in the job manager's own block */
static int jr_lax_is_param(const uint8_t* p, uint32_t counter_ea)
{
    const uint32_t ctrl = jr_rd32(p), stop = jr_rd32(p + 8);
    return jr_rd32(p + 4) == counter_ea && stop && ctrl && !(stop & 127u) && !(ctrl & 127u) &&
           ctrl >> 16 == counter_ea >> 16 && stop >> 16 == counter_ea >> 16;
}

static int jr_lax_read_list(const jr_file* f, char* why, size_t wn)
{
    jr_lax_list* const l = &s_lax_t->list;
    uint32_t first = 0;
    l->records = jr_lax_records(f, l->rec, &first);
    l->list_ea = l->counter_ea = l->stop_ea = l->ring_ctrl = l->ls_params = 0;
    memset(l->hole_puts, 0, sizeof l->hole_puts);
    if (!l->records) return 1;
    for (uint32_t i = 0; i < f->h->n_ev && !l->counter_ea; i++) {
        const jr_ev* e = &f->ev[i];
        if (e->type != EV_ATOM || e->ch != MFC_GETLLAR_CMD || e->len < 256 || (e->a & SPU_LS_MASK) != 0x80) continue;
        const uint8_t* g = f->data + e->off + 128;
        const uint32_t total = (uint32_t)g[2] << 8 | g[3], list = jr_rd32(g + 12);
        if (list && first >= list && !((first - list) & 31u) && first - list < 32u * total) { l->counter_ea = e->b; l->list_ea = list; }
    }
    if (!l->counter_ea) { snprintf(why, wn, "no counter line in the recording"); return 0; }
    for (uint32_t a = 0; a < SPU_LS_SIZE; a += 16)
        if (jr_lax_is_param(f->ls0 + a, l->counter_ea)) {
            l->ring_ctrl = jr_rd32(f->ls0 + a); l->stop_ea = jr_rd32(f->ls0 + a + 8);
            if (l->ls_params < JR_LAX_PARAM_SITES) l->ls_param[l->ls_params++] = a;
        }
    for (uint32_t i = 0; i < f->h->n_ev; i++) {
        const jr_ev* e = &f->ev[i];
        if (e->type == EV_DMA && mfc_is_get(e->ch) && e->len >= 16 && jr_lax_is_param(f->data + e->off, l->counter_ea)) {
            l->ring_ctrl = jr_rd32(f->data + e->off); l->stop_ea = jr_rd32(f->data + e->off + 8);
        }
    }
    if (!l->stop_ea) { snprintf(why, wn, "no parameter block in the recording"); return 0; }
    for (uint32_t i = 0; i < l->records; i++) l->hole[i] = jr_rd32(l->rec[i] + SPU_EMESH_REC_HOLE);
    return 1;
}

/* each SPU's ring line, as the first recording that used it read it */
static void jr_lax_learn_rings(const jr_file* f)
{
    char why[64];
    if (!jr_lax_read_list(f, why, sizeof why) || !s_lax_t->list.records) return;
    for (uint32_t i = 0; i < s_lax_t->list.records; i++) jr_lax_remember_key(s_lax_t->list.rec[i]);
    const uint32_t spu = jr_rd32(f->ls0 + JR_LAX_SPU_NUMBER_LS);
    if (spu >= JR_LAX_SPUS || s_lax_ring[spu].known) return;
    const uint32_t ea = s_lax_t->list.ring_ctrl + JR_LAX_LINE + JR_LAX_LINE * spu;
    const uint8_t* line = jr_lax_find_line(f, ea);
    if (!line) return;
    jr_lax_ring* const r = &s_lax_ring[spu];
    r->known = 1; r->ea = ea;
    memcpy(r->line, line, JR_LAX_LINE);
    if (s_lax_cfg.ring_bytes) jr_wr32(r->line + 8, jr_rd32(r->line) + s_lax_cfg.ring_bytes);
    r->cursor = s_lax_cfg.ring_bytes ? jr_rd32(r->line) : jr_rd32(r->line + 12);
}

static void jr_lax_apply_patches(void)
{
    for (unsigned i = 0; i < s_lax_patches; i++) vm_base[s_lax_patch[i].ea] = s_lax_patch[i].value;
}

static void jr_lax_prime(const jr_file* f)
{
    jr_lax_list* const l = &s_lax_t->list;
    jr_lax_apply_gets(f);
    jr_lax_apply_patches();
    jr_lax_apply_lines(f);
    if (!l->records) return;
    uint8_t* const counter = vm_base + l->counter_ea;
    const uint8_t* const recorded = jr_lax_find_line(f, l->counter_ea);
    if (recorded) memcpy(counter, recorded, 128);
    counter[2] = (uint8_t)(l->records >> 8); counter[3] = (uint8_t)l->records; counter[4] = counter[5] = 0;
    for (uint32_t i = 0; i < l->records; i++) {
        memcpy(vm_base + l->list_ea + 32u * i, l->rec[i], 32);
        jr_wr32(vm_base + l->hole[i], JR_LAX_JUMP | (l->hole[i] & 0x1FFFFFFCu));
    }
    jr_wr32(vm_base + l->stop_ea, 0);
    for (int s = 0; s < JR_LAX_SPUS; s++) {
        jr_lax_ring* const r = &s_lax_ring[s];
        if (!r->known) continue;
        if (!s_lax_cfg.ring_bytes) {
            const uint8_t* line = jr_lax_find_line(f, r->ea);
            if (line) r->cursor = jr_rd32(line + 12);
        }
        memcpy(vm_base + r->ea, r->line, JR_LAX_LINE);
        jr_wr32(vm_base + r->ea + 12, r->cursor);
        jr_wr32(vm_base + jr_rd32(r->line + 20), r->cursor);
        s_lax_last_release[s] = r->cursor;
        s_lax_releases[s] = s_lax_cursor_released[s] = 0;
    }
}

/* A label release, applied in list order as the command reader applies it. A release that moves a label back is counted unless its
 * segment starts the ring over: otherwise the label had run ahead of holes still to be executed. */
static void jr_lax_release(uint32_t label, uint32_t value, int starts_ring_over)
{
    jr_wr32(vm_base + JR_LAX_LABEL_BASE + label, value);
    for (int s = 0; s < JR_LAX_SPUS; s++) {
        const jr_lax_ring* const ring = &s_lax_ring[s];
        if (!ring->known || jr_rd32(ring->line + 20) - JR_LAX_LABEL_BASE != label) continue;
        if (s_lax_releases[s] && value < s_lax_last_release[s] && !starts_ring_over) s_lax_sum.label_backwards++;
        s_lax_last_release[s] = value;
        s_lax_releases[s] = 1;
        if (value == jr_rd32(vm_base + ring->ea + 12)) s_lax_cursor_released[s] = 1;
    }
}

/* the command reader: hole after hole in list order, up to the first one still unfilled; applies each label release */
static void jr_lax_read_commands(int skip_unfilled)
{
    const jr_lax_list* const l = &s_lax_t->list;
    for (; s_lax_consumed < l->records; s_lax_consumed++) {
        const uint8_t* const hole = vm_base + l->hole[s_lax_consumed];
        if (__atomic_load_n((const uint32_t*)hole, __ATOMIC_ACQUIRE) ==
            __builtin_bswap32(JR_LAX_JUMP | (l->hole[s_lax_consumed] & 0x1FFFFFFCu))) {
            if (skip_unfilled) continue;
            return;
        }
        uint32_t label = 0, value = 0, first_method = 0;
        for (uint32_t w = 0; w < JR_LAX_HOLE_SCAN; ) {
            const uint32_t x = jr_rd32(hole + 4 * w);
            if (!x) { w++; continue; }
            const uint32_t method = x & 0x1FFCu;
            if (!first_method) first_method = method;
            if (method == 0x100) break;
            if (method == JR_LAX_LABEL_METHOD) label = jr_rd32(hole + 4 * w + 4);
            if (method == JR_LAX_RELEASE_METHOD) value = jr_rd32(hole + 4 * w + 4);
            w += 1 + ((x >> 18) & 0x7FFu);
        }
        if (label) jr_lax_release(label, value, first_method == JR_LAX_RING_START_METHOD);
        s_lax_since_stall++;
    }
}

static void jr_lax_entry(spu_context* ctx)
{
    jr_tls* t = t_jr;
    ctx->host_depth = t->f->st0->host_depth; ctx->steps = t->f->st0->steps; ctx->drain_ret_pc = t->f->st0->drain_ret_pc;
    jr_call_job(ctx, t->f->h->ret_pc);
    t->done = 1;
}

static void jr_lax_launch(jr_lax_context* c)
{
    jr_tls* t = jr_tls_get();
    const jr_file* f = c->f;
    spu_context* const ctx = c->ctx;
    spu_context_init(ctx, (f->h->spu_id & ~15u) | c->spu);
    jr_restore(ctx, f->st0);
    ctx->spu_id = (f->h->spu_id & ~15u) | c->spu;
    memcpy(ctx->gpr, f->gpr0, sizeof ctx->gpr);
    memcpy(ctx->ls, f->ls0, SPU_LS_SIZE);
    jr_wr32(ctx->ls + JR_LAX_SPU_NUMBER_LS, c->spu);
    if (s_lax_cfg.limit_set)
        for (uint32_t i = 0; i < s_lax_t->list.ls_params; i++) jr_wr32(ctx->ls + s_lax_t->list.ls_param[i] + 12, s_lax_cfg.limit);
    t->f = f; t->active = 0; t->replaying = 0; t->done = 0; t->failed = 0;
    t_lax_ctx = ctx;
    const int halted = spu_run_with_halt(jr_lax_entry, ctx);
    t_lax_ctx = NULL;
    c->halted = halted || !t->done;
    spu_mfc_release(ctx);
}

static DWORD WINAPI jr_lax_helper(LPVOID arg)
{
    jr_lax_context* const c = (jr_lax_context*)arg;
    for (uint32_t seen = 0;;) {
        while (__atomic_load_n(&s_lax_go, __ATOMIC_ACQUIRE) == seen) jr_lax_yield();
        seen = __atomic_load_n(&s_lax_go, __ATOMIC_ACQUIRE);
        jr_lax_launch(c);
        __atomic_store_n(&s_lax_done, seen, __ATOMIC_RELEASE);
    }
    return 0;
}

static void jr_lax_round(const jr_file* f)
{
    const uint32_t spu = jr_rd32(f->ls0 + JR_LAX_SPU_NUMBER_LS);
    for (uint32_t i = 0; i < s_lax_cfg.threads; i++) {
        s_lax_ctx[i].f = f;
        s_lax_ctx[i].spu = s_lax_t->list.records ? (spu + i) % JR_LAX_SPUS : spu;
    }
    uint32_t go = 0;
    if (s_lax_cfg.threads > 1) go = __atomic_add_fetch(&s_lax_go, 1u, __ATOMIC_ACQ_REL);
    jr_lax_launch(&s_lax_ctx[0]);
    if (go)
        while (__atomic_load_n(&s_lax_done, __ATOMIC_ACQUIRE) != go) jr_lax_yield();
}

static void jr_lax_fail(jr_result* r, const char* fmt, ...)
{
    static unsigned shown;
    char why[512];
    va_list ap; va_start(ap, fmt); vsnprintf(why, sizeof why, fmt, ap); va_end(ap);
    if (r->pass) { r->pass = 0; snprintf(r->why, sizeof r->why, "%s", why); s_lax_sum.failed++; }
    if (shown++ < JR_LAX_LOGGED) fprintf(stderr, "[lax] FAIL %s: %s\n", r->name, why);
}

static void jr_replay_lax(const jr_file* f, jr_result* r, jr_slot* slot, int job)
{
    jr_lax_list* const l = &s_lax_t->list;
    r->pass = 1; r->hash = 0; r->rec_us = f->h->dur_ns / 1e3; r->why[0] = 0;
    char why[128];
    if (!jr_lax_read_list(f, why, sizeof why)) { jr_lax_fail(r, "%s", why); return; }
    for (uint32_t i = 0; i < l->records; i++) jr_lax_remember_key(l->rec[i]);
    jr_lax_prime(f);
    s_lax_sum.jobs++; s_lax_sum.records += l->records;
    if (s_lax_cfg.warm && (uint32_t)job == s_lax_cfg.warm && spu_emesh_counters_sum) spu_emesh_counters_sum(s_lax_warm);
    if (s_lax_cfg.change_at && !s_lax_sum.changed && l->records && s_lax_sum.records >= s_lax_cfg.change_at)
        jr_lax_change(l->rec[0], (int)s_lax_cfg.change_noted);
    s_lax_consumed = 0;
    s_lax_halt_armed = 0;
    if (s_lax_cfg.halt_every && l->records && job % (int)s_lax_cfg.halt_every == 0) {
        s_lax_lifted_at_start = jr_lax_counter(SPU_EMESH_C_LIFTED);
        s_lax_halt_armed = 1;
    }
    AcquireSRWLockExclusive(&slot->lock); slot->ctx = s_lax_ctx[0].ctx; slot->t0_ms = jr_ms_now(); ReleaseSRWLockExclusive(&slot->lock);
    const uint64_t q0 = jr_qpc();
    uint32_t stops_seen = 0, halted = 0;
    const uint32_t round_limit = 4 * l->records + s_lax_cfg.stall_rounds * (1 + l->records) + JR_LAX_SPARE_ROUNDS;
    for (uint32_t round = 0;; round++) {
        jr_lax_round(f);
        s_lax_sum.launches++;
        for (uint32_t i = 0; i < s_lax_cfg.threads; i++) halted += s_lax_ctx[i].halted != 0;
        if (halted && !(s_lax_cfg.halt_every)) { jr_lax_fail(r, "a job did not return (pc 0x%05X)", s_lax_ctx[0].ctx->pc & SPU_LS_MASK); break; }
        if (!l->records) break;
        const uint32_t stops = jr_rd32(vm_base + l->stop_ea), added = stops - stops_seen;
        const uint32_t next = (uint32_t)vm_base[l->counter_ea + 4] << 8 | vm_base[l->counter_ea + 5];
        stops_seen = stops;
        s_lax_sum.stops += added;
        for (uint32_t i = 0; i < s_lax_cfg.threads; i++) {
            const jr_lax_ring* const ring = &s_lax_ring[s_lax_ctx[i].spu];
            if (ring->known) s_lax_ring[s_lax_ctx[i].spu].cursor = jr_rd32(vm_base + ring->ea + 12);
        }
        if (added > s_lax_cfg.threads) jr_lax_fail(r, "%u early stops counted in %u launches", added, s_lax_cfg.threads);
        if (s_lax_stalled_for) s_lax_stalled_for--;
        else {
            jr_lax_read_commands((int)halted);
            if (s_lax_cfg.stall_every && s_lax_since_stall >= s_lax_cfg.stall_every) {
                s_lax_since_stall = 0;
                s_lax_stalled_for = s_lax_cfg.stall_rounds;
            }
        }
        if (halted || next >= l->records) break;
        if (!added) { jr_lax_fail(r, "%u of %u records unclaimed and no early stop counted: nobody would take them", l->records - next, l->records); break; }
        if (EDGE_NATIVE_CHECK_MUTATION == 7) break;
        if (round >= round_limit) { jr_lax_fail(r, "no end after %u launches (next %u of %u)", round, next, l->records); break; }
        s_lax_sum.relaunches++;
        jr_lax_apply_lines(f);
    }
    r->us = jr_ns(jr_qpc() - q0) / 1e3;
    AcquireSRWLockExclusive(&slot->lock); slot->ctx = NULL; ReleaseSRWLockExclusive(&slot->lock);
    s_lax_stalled_for = 0;
    s_lax_sum.halted += halted != 0;
    if (l->records && !halted) {
        jr_lax_read_commands(0);
        const uint32_t next = (uint32_t)vm_base[l->counter_ea + 4] << 8 | vm_base[l->counter_ea + 5];
        if (next != l->records) jr_lax_fail(r, "next %u, total %u", next, l->records);
        for (uint32_t i = 0; i < l->records; i++) {
            if (jr_rd32(vm_base + l->hole[i]) == (JR_LAX_JUMP | (l->hole[i] & 0x1FFFFFFCu))) {
                s_lax_sum.unfinished++;
                jr_lax_fail(r, "record %u was never finished (hole %08x)", i, l->hole[i]);
            }
            if (l->hole_puts[i] > 1) {
                s_lax_sum.double_put++;
                jr_lax_fail(r, "record %u was finished %u times", i, l->hole_puts[i]);
            }
        }
        for (uint32_t i = 0; i < s_lax_cfg.threads; i++) {
            const uint32_t s = s_lax_ctx[i].spu;
            if (s_lax_ring[s].known && s_lax_consumed == l->records && s_lax_releases[s] && !s_lax_cursor_released[s])
                jr_lax_fail(r, "SPU %u: no hole releases the ring cursor %08x (last release %08x)", s, s_lax_ring[s].cursor,
                            s_lax_last_release[s]);
        }
    }
    jr_lax_learn_verdict();
    s_lax_since_frame += l->records;
    l->records = 0;
    if (s_lax_since_frame >= s_lax_cfg.frame && spu_egpu_frame) {
        s_lax_since_frame = 0;
        jr_lax_check_stamps();
        spu_egpu_frame();
    }
}

static uint32_t jr_lax_env(const char* name, uint32_t fallback)
{
    const char* e = getenv(name);
    return e && *e ? (uint32_t)strtoul(e, 0, 0) : fallback;
}

/* before the first job: the switches, the GPU ring, and every byte any recording has for a guest address (a stream that one pass
 * does not read is otherwise all zero until another job reads it, which looks like a changed mesh) */
static int jr_lax_begin(char (*paths)[1200], int n)
{
    s_lax_t = (jr_lax_tables*)calloc(1, sizeof *s_lax_t);
    if (!s_lax_t) return 0;
    s_lax_cfg.ring_bytes = jr_lax_env("PS3_JOBREPLAY_LAX_RING", 0);
    s_lax_cfg.frame = jr_lax_env("PS3_JOBREPLAY_LAX_FRAME", JR_LAX_FRAME_SEGMENTS);
    s_lax_cfg.threads = jr_lax_env("PS3_JOBREPLAY_LAX_THREADS", 1) > 1 ? 2 : 1;
    s_lax_cfg.halt_every = jr_lax_env("PS3_JOBREPLAY_LAX_HALT", 0);
    s_lax_cfg.warm = jr_lax_env("PS3_JOBREPLAY_LAX_WARM", 0);
    s_lax_cfg.unmark = jr_lax_env("PS3_JOBREPLAY_LAX_HOLE", 0);
    s_lax_cfg.limit_set = getenv("PS3_JOBREPLAY_LAX_LIMIT") != NULL;
    s_lax_cfg.limit = jr_lax_env("PS3_JOBREPLAY_LAX_LIMIT", 0);
    const char* e = getenv("PS3_JOBREPLAY_LAX_STALL");
    if (e) sscanf(e, "%u:%u", &s_lax_cfg.stall_every, &s_lax_cfg.stall_rounds);
    if ((e = getenv("PS3_JOBREPLAY_LAX_CHANGE"))) sscanf(e, "%u:%u", &s_lax_cfg.change_at, &s_lax_cfg.change_noted);
    if ((e = getenv("PS3_JOBREPLAY_LAX_LEARN"))) sscanf(e, "%u:%u", &s_lax_cfg.learn_at, &s_lax_cfg.learn_noted);
    uint8_t* ring = NULL;
    if (spu_egpu_set_ring) {
        ring = (uint8_t*)_aligned_malloc(JR_LAX_RING_BYTES, 4096);
        if (!ring) return 0;
        memset(ring, 0, JR_LAX_RING_BYTES);
        spu_egpu_set_ring(ring, JR_LAX_RING_BYTES);
    }
    for (int i = n - 1; i >= 0; i--) {
        jr_file f; char err[256];
        if (jr_file_load(paths[i], &f, err, sizeof err)) jr_lax_apply_gets(&f);
        jr_file_free(&f);
    }
    for (int i = 0; i < n; i++) {
        jr_file f; char err[256];
        if (jr_file_load(paths[i], &f, err, sizeof err)) jr_lax_learn_rings(&f);
        jr_file_free(&f);
    }
    s_lax_t->list.records = 0;
    for (uint32_t i = 0; i < s_lax_cfg.threads; i++) {
        s_lax_ctx[i].ctx = (spu_context*)_aligned_malloc(sizeof(spu_context), 64);
        if (!s_lax_ctx[i].ctx) return 0;
    }
    s_lax_put_next = g_spu_put_hook;
    g_spu_put_hook = jr_lax_put;
    if (s_lax_cfg.threads > 1) CreateThread(NULL, 64u << 20, jr_lax_helper, &s_lax_ctx[1], STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    g_spu_jobrec_mode = 0;
    fprintf(stderr, "[lax] console mode: %u context(s), ring %u, frame %u segments, gpu ring %s\n", s_lax_cfg.threads,
            s_lax_cfg.ring_bytes, s_lax_cfg.frame, ring ? "set" : "absent");
    return 1;
}

/* defined by the natives' comparator when they are linked */
extern void edge_native_check_index_reads(uint32_t* stamped, uint32_t* raw) __attribute__((weak));
extern void edge_native_check_fallback_counts(uint64_t* compared, uint64_t* differ, uint64_t* ns) __attribute__((weak));

static int jr_lax_by_value(const void* a, const void* b) { return (int)*(const uint32_t*)a - (int)*(const uint32_t*)b; }

static void jr_lax_report(void)
{
    static const char* const k_names[SPU_EMESH_COUNTERS] = {
        "native", "lifted",
        "ref_ok", "ref_unknown", "ref_not_learnable", "ref_busy", "ref_header", "ref_stamp", "ref_sentinel", "ref_optional",
        "ref_rest_exponent", "ref_pose_exponent", "ref_wrap", "ref_gpu_room", "ref_memory", "ref_sampled",
        "jobs", "stop_list", "stop_time", "stop_ring", "resumed", "wraps", "atomics", "item_bytes",
        "cpu_ns", "cpu_segments", "cpu_mixed_ns", "cpu_mixed_segments",
        "learned", "replaced", "learn_format", "learn_shape", "learn_stamp", "learn_not_published", "learn_no_space",
        "learn_no_slot", "learn_later", "learn_dropped", "audit_bytes", "audit_laps", "audit_late", "audit_missed",
        "compared", "not_published", "diff_header", "diff_palette", "diff_vertices", "diff_index", "diff_hole", "diff_cursor",
        "draws", "lists", "lost", "too_old", "vertices_real", "lists_real",
        "learn_unmarked", "learn_unskinned", "learn_one_bone", "evicted" };
    _Static_assert(SPU_EMESH_C_EVICTED + 1 == SPU_EMESH_COUNTERS, "a name for every counter");
    fprintf(stderr, "[lax] jobs=%llu records=%llu launches=%llu relaunches=%llu stops=%llu unfinished=%llu double=%llu halted=%llu "
            "failed_jobs=%llu changed=%llu label_backwards=%llu\n", s_lax_sum.jobs, s_lax_sum.records, s_lax_sum.launches, s_lax_sum.relaunches,
            s_lax_sum.stops, s_lax_sum.unfinished, s_lax_sum.double_put, s_lax_sum.halted, s_lax_sum.failed, s_lax_sum.changed, s_lax_sum.label_backwards);
    jr_lax_check_stamps();
    fprintf(stderr, "[lax-stamps] checked=%llu lost=%llu learn_changed=%llu learned_changed=%llu\n", s_lax_sum.stamps_checked,
            s_lax_sum.stamps_lost, s_lax_sum.learn_changed, s_lax_sum.learned_changed);
    uint64_t compared = 0, differ = 0, ns = 0;
    if (edge_native_check_fallback_counts) edge_native_check_fallback_counts(&compared, &differ, &ns);
    fprintf(stderr, "[lax-fallback] compared=%llu differ=%llu ns_each=%llu\n", (unsigned long long)compared, (unsigned long long)differ,
            (unsigned long long)(compared ? ns / compared : 0));
    unsigned long long sum[SPU_EMESH_COUNTERS] = { 0 };
    if (spu_emesh_counters_sum) spu_emesh_counters_sum(sum);
    fprintf(stderr, "[lax-count]");
    for (int i = 0; i < SPU_EMESH_COUNTERS; i++) fprintf(stderr, " %s=%llu", k_names[i], sum[i]);
    fprintf(stderr, "\n");
    uint32_t ready = 0, refused = 0, store_bytes = 0, host_bytes = 0, references = 0;
    if (spu_emesh_occupancy) spu_emesh_occupancy(&ready, &refused, &store_bytes, &host_bytes);
    fprintf(stderr, "[lax-warm]");
    for (int i = 0; i < SPU_EMESH_COUNTERS; i++) fprintf(stderr, " %s=%llu", k_names[i], s_lax_warm[i]);
    fprintf(stderr, "\n");
    int changed_why = -1;
    uint32_t ring_bytes = 0, hole_words = 0, patches = 0, index_count = 0, stamped = 0, raw = 0;
    for (unsigned i = 0; spu_emesh_acquire && i < s_lax_key_count; i++) {
        spu_emesh_verdict verdict = SPU_EMESH_OK;
        spu_emesh_entry* const entry = spu_emesh_acquire(&s_lax_t->keys[i], &verdict);
        if (s_lax_sum.changed && !memcmp(&s_lax_t->keys[i], &s_lax_changed_key, sizeof s_lax_changed_key))
            changed_why = entry ? SPU_EMESH_OK : (int)verdict;
        if (!entry) continue;
        references += __atomic_load_n(&entry->readers, __ATOMIC_ACQUIRE) - 1u;
        if (entry->ring_bytes > ring_bytes) ring_bytes = entry->ring_bytes;
        if (entry->hole_words > hole_words) hole_words = entry->hole_words;
        if (entry->patches > patches) patches = entry->patches;
        if (entry->index_count > index_count) index_count = entry->index_count;
        spu_emesh_release(entry);
    }
    fprintf(stderr, "[lax-store] keys=%u ready=%u refused=%u static_bytes=%u host_bytes=%u references_held=%u changed_mesh=%d\n",
            s_lax_key_count, ready, refused, store_bytes, host_bytes, references, changed_why);
    if (edge_native_check_index_reads) edge_native_check_index_reads(&stamped, &raw);
    qsort(s_lax_t->key_uses, s_lax_key_count, sizeof s_lax_t->key_uses[0], jr_lax_by_value);
    fprintf(stderr, "[lax-entries] max_ring_bytes=%u max_hole_words=%u max_patches=%u max_index_count=%u index_compared_by_stamp=%u "
            "index_compared_raw=%u median_uses_per_key=%u max_uses_per_key=%u\n", ring_bytes, hole_words, patches, index_count, stamped,
            raw, s_lax_key_count ? s_lax_t->key_uses[s_lax_key_count / 2] : 0, s_lax_key_count ? s_lax_t->key_uses[s_lax_key_count - 1] : 0);
}

/* ---- worker pool ---- */
typedef struct {
    char (*paths)[1200];
    int n, repeat;
    jr_result* res;        /* n * repeat */
    volatile long next;
    volatile long done;
    volatile long nslot;
    jr_slot slot[64];
} jr_job_set;

static DWORD WINAPI jr_worker(LPVOID arg)
{
    jr_job_set* js = (jr_job_set*)arg;
    jr_slot* slot = &js->slot[__atomic_fetch_add(&js->nslot, 1, __ATOMIC_RELAXED) & 63];
    uint8_t* rec_ls = (uint8_t*)malloc(SPU_LS_SIZE);
    for (;;) {
        const long i = __atomic_fetch_add(&js->next, 1, __ATOMIC_RELAXED);
        if (i >= js->n) break;
        jr_file f; char err[256];
        if (!jr_file_load(js->paths[i], &f, err, sizeof err)) {
            for (int k = 0; k < js->repeat; k++) {
                jr_result* r = &js->res[(size_t)i * js->repeat + k];
                r->pass = -1; snprintf(r->why, sizeof r->why, "%s", err);
                const char* b = strrchr(js->paths[i], JR_SEP);
                snprintf(r->name, sizeof r->name, "%s", b ? b + 1 : js->paths[i]);
            }
            jr_file_free(&f);
            __atomic_add_fetch(&js->done, 1, __ATOMIC_RELAXED);
            continue;
        }
        if (s_break_get)   /* self-test: flip one bit in the middle of the first GET payload */
            for (uint32_t e = 0; e < f.h->n_ev; e++)
                if (f.ev[e].type == EV_DMA && f.ev[e].len && mfc_is_get(f.ev[e].ch)) {
                    ((uint8_t*)f.data)[f.ev[e].off + f.ev[e].len / 2] ^= 0x01;
                    break;
                }
        for (int k = 0; k < js->repeat; k++) {
            jr_result* r = &js->res[(size_t)i * js->repeat + k];
            r->ovl = f.h->ovl; r->entry = f.h->entry_pc;
            snprintf(r->name, sizeof r->name, "%s", f.name);
            if (s_interp && (f.h->n_irq || f.h->n_stop)) {
                r->pass = -2;
                snprintf(r->why, sizeof r->why, "skipped: %u interrupt(s), %u stop(s) (the interpreter takes no interrupts)",
                         f.h->n_irq, f.h->n_stop);
                continue;
            }
            if (s_lax) jr_replay_lax(&f, r, slot, (int)i);
            else jr_replay_one(&f, r, rec_ls, slot);
        }
        jr_file_free(&f);
        __atomic_add_fetch(&js->done, 1, __ATOMIC_RELAXED);
    }
    free(rec_ls);
    return 0;
}

static int jr_cmp_path(const void* a, const void* b) { return strcmp((const char*)a, (const char*)b); }

int spu_jobreplay_main(void)
{
    if (!(g_spu_jobrec_mode & SPU_JOBREC_REPLAY)) return -1;
    const char* e;
    int threads = (e = getenv("PS3_JOBREPLAY_THREADS")) ? atoi(e) : 2;
    int repeat = (e = getenv("PS3_JOBREPLAY_REPEAT")) ? atoi(e) : 1;
    const uint64_t timeout_ms = (e = getenv("PS3_JOBREPLAY_TIMEOUT_MS")) ? strtoull(e, 0, 0) : 20000;
    long per_mod = (e = getenv("PS3_JOBREPLAY_MAX")) ? strtol(e, 0, 0) : 0;
    s_break_get = (e = getenv("PS3_JOBREPLAY_BREAK")) && !strcmp(e, "get");
    s_interp = (e = getenv("PS3_JOBREPLAY_INTERP")) && *e == '1';
    s_resident_soft = (e = getenv("PS3_JOBREPLAY_RESIDENT")) && !strcmp(e, "soft");
    uint8_t want[JR_MAX_OVL];
    if ((e = getenv("PS3_JOBREPLAY_MOD")) && *e) { memset(want, 0, sizeof want); jr_parse_ids(e, want, 1); }
    else memset(want, 1, sizeof want);
    if (threads < 1) threads = 1;
    if (threads > 64) threads = 64;
    if (repeat < 1) repeat = 1;

    /* the recordings, sorted by name (= module, then sequence) */
#ifdef _WIN32
    char pat[1200]; snprintf(pat, sizeof pat, "%s\\*.jrec", s_dir);
    WIN32_FIND_DATAA fd; HANDLE fh = FindFirstFileA(pat, &fd);
    int cap = 1024, n = 0;
    char (*paths)[1200] = malloc((size_t)cap * sizeof *paths);
    if (fh != INVALID_HANDLE_VALUE) {
        do {
            if (n == cap) { cap *= 2; paths = realloc(paths, (size_t)cap * sizeof *paths); }
            snprintf(paths[n++], 1200, "%s\\%s", s_dir, fd.cFileName);
        } while (FindNextFileA(fh, &fd));
        FindClose(fh);
    }
#else
    /* the folder's files named *.jrec */
    int cap = 1024, n = 0;
    char (*paths)[1200] = malloc((size_t)cap * sizeof *paths);
    DIR* dh = opendir(s_dir);
    if (dh) {
        const struct dirent* de;
        while ((de = readdir(dh)) != NULL) {
            const size_t len = strlen(de->d_name);
            if (len <= 5 || strcmp(de->d_name + len - 5, ".jrec") != 0) continue;
            if (n == cap) { cap *= 2; paths = realloc(paths, (size_t)cap * sizeof *paths); }
            snprintf(paths[n++], 1200, "%s/%s", s_dir, de->d_name);
        }
        closedir(dh);
    }
#endif
    qsort(paths, (size_t)n, sizeof *paths, jr_cmp_path);
    /* module filter + per-module cap, by the ovl id in the file name */
    int m = 0; long per[JR_MAX_OVL]; memset(per, 0, sizeof per);
    for (int i = 0; i < n; i++) {
        const char* b = strrchr(paths[i], JR_SEP); b = b ? b + 1 : paths[i];
        int ovl = (!strncmp(b, "ovl", 3)) ? atoi(b + 3) : 0;
        if (ovl < 0 || ovl >= JR_MAX_OVL || !want[ovl]) continue;
        if (per_mod > 0 && per[ovl] >= per_mod) continue;
        per[ovl]++;
        if (m != i) memcpy(paths[m], paths[i], sizeof *paths);
        m++;
    }
    n = m;
    printf("[jobreplay] %d recording(s) in %s, %d thread(s), %d repeat(s)%s%s%s\n", n, s_dir, threads, repeat,
           s_break_get ? ", BREAK=get (self-test: every replay must fail)" : "",
           s_interp ? ", on the SPU INTERPRETER" : "",
           getenv("SPU_FLOAT_RZ") ? " (SPU_FLOAT_RZ set)" : "");
    fflush(stdout);
    if ((s_lax = (e = getenv("PS3_JOBREPLAY_LAX")) && *e == '1')) {
        threads = repeat = 1;   /* guest memory is one: the jobs run one after another (PS3_JOBREPLAY_LAX_THREADS = contexts) */
        if (!jr_lax_begin(paths, n)) { fprintf(stderr, "[lax] out of memory\n"); return 1; }
    }
    jr_job_set js; memset(&js, 0, sizeof js);
    js.paths = paths; js.n = n; js.repeat = repeat;
    js.res = (jr_result*)calloc((size_t)n * repeat + 1, sizeof(jr_result));
    for (int i = 0; i < 64; i++) InitializeSRWLock(&js.slot[i].lock);
    const uint64_t q0 = jr_qpc();
    HANDLE* th = (HANDLE*)calloc((size_t)threads, sizeof(HANDLE));
    for (int i = 0; i < threads; i++)
        th[i] = CreateThread(NULL, 64u << 20, jr_worker, &js, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    long last = -1;
    uint64_t last_print = 0;
    while (WaitForMultipleObjects((DWORD)threads, th, TRUE, 250) == WAIT_TIMEOUT) {
        const uint64_t now = jr_ms_now();
        for (int i = 0; i < threads; i++) {   /* watchdog */
            jr_slot* sl = &js.slot[i];
            AcquireSRWLockExclusive(&sl->lock);
            if (sl->ctx && now - sl->t0_ms > timeout_ms)
                __atomic_store_n(&sl->ctx->stop_request, 1u, __ATOMIC_RELEASE);
            ReleaseSRWLockExclusive(&sl->lock);
        }
        long d = js.done;
        if (d != last && now - last_print >= 2000) {
            printf("[jobreplay] %ld / %d\n", d, n); fflush(stdout); last = d; last_print = now;
        }
    }
    for (int i = 0; i < threads; i++) CloseHandle(th[i]);
    const double secs = jr_ns(jr_qpc() - q0) / 1e9;
    if (s_lax) jr_lax_report();

    /* report */
    char rp[1200];
    if ((e = getenv("PS3_JOBREPLAY_REPORT")) && *e) snprintf(rp, sizeof rp, "%s", e);
    else snprintf(rp, sizeof rp, "%s" JR_SEP_S "replay_report.txt", s_dir);
    FILE* out = fopen(rp, "w");
    long np = 0, nf = 0, nbad = 0, ndet = 0, nskip = 0;
    /* best = per recording the fastest of its repeats, averaged over the module's recordings:
     * the speed metric that other load on the machine disturbs least */
    struct { long n, pass, fail, nrec; double us, rec_us, best; int first_fail; uint32_t entry; } mod[JR_MAX_OVL];
    memset(mod, 0, sizeof mod);
    for (int i = 0; i < JR_MAX_OVL; i++) mod[i].first_fail = -1;
    for (int i = 0; i < n; i++) {
        const jr_result* r0 = &js.res[(size_t)i * repeat];
        for (int k = 1; k < repeat; k++)
            if (js.res[(size_t)i * repeat + k].hash != r0->hash || js.res[(size_t)i * repeat + k].pass != r0->pass) ndet++;
        { double b = -1; int o = 0;
          for (int k = 0; k < repeat; k++) {
              const jr_result* r = &js.res[(size_t)i * repeat + k];
              if (r->pass < 0) continue;
              o = r->ovl >= 0 && r->ovl < JR_MAX_OVL ? r->ovl : 0;
              if (b < 0 || r->us < b) b = r->us;
          }
          if (b >= 0) { mod[o].best += b; mod[o].nrec++; } }
        for (int k = 0; k < repeat; k++) {
            const jr_result* r = &js.res[(size_t)i * repeat + k];
            if (r->pass == -2) { nskip++; continue; }
            if (r->pass < 0) { nbad++; continue; }
            const int o = r->ovl >= 0 && r->ovl < JR_MAX_OVL ? r->ovl : 0;
            mod[o].n++; mod[o].entry = r->entry;
            mod[o].us += r->us; mod[o].rec_us += r->rec_us;
            if (r->pass) { mod[o].pass++; np++; }
            else { mod[o].fail++; nf++; if (mod[o].first_fail < 0) mod[o].first_fail = i * repeat + k; }
        }
    }
    for (int pass = 0; pass < 2; pass++) {
        FILE* w = pass ? out : stdout;
        if (!w) continue;
        fprintf(w, "== job replay: %d recording(s) x %d, %.1f s, %d thread(s)%s%s\n", n, repeat, secs, threads,
                getenv("SPU_FLOAT_RZ") ? " [SPU_FLOAT_RZ set]" : "", s_interp ? " [SPU interpreter]" : "");
        fprintf(w, "%-6s %-8s %6s %6s %6s %10s %10s %10s\n", "ovl", "entry", "jobs", "pass", "FAIL", "rec_us", "replay_us", "best_us");
        for (int o = 0; o < JR_MAX_OVL; o++) {
            if (!mod[o].n) continue;
            fprintf(w, "%-6d 0x%05X  %6ld %6ld %6ld %10.1f %10.1f %10.1f\n", o, mod[o].entry, mod[o].n, mod[o].pass,
                    mod[o].fail, mod[o].rec_us / mod[o].n, mod[o].us / mod[o].n, mod[o].nrec ? mod[o].best / mod[o].nrec : 0.0);
        }
        fprintf(w, "TOTAL: %ld passed, %ld FAILED, %ld unreadable, %ld nondeterministic (repeat differs), %ld skipped\n",
                np, nf, nbad, ndet, nskip);
        if (s_native_jobs)
            fprintf(w, "native rewrites ran in %ld replayed job(s) (end registers compared: r0 r1 r3 r80..r127)\n",
                    s_native_jobs);
        for (int o = 0; o < JR_MAX_OVL; o++) {
            if (mod[o].first_fail < 0) continue;
            const jr_result* r = &js.res[mod[o].first_fail];
            fprintf(w, "first FAIL of ovl %d: %s: %s\n", o, r->name, r->why);
        }
        if (pass) {   /* the file gets every result */
            for (int i = 0; i < n * repeat; i++) {
                const jr_result* r = &js.res[i];
                fprintf(w, "%s\t%s\t%.1f\t%.1f\t%016llX\t%s\n",
                        r->pass > 0 ? "PASS" : r->pass == 0 ? "FAIL" : r->pass == -2 ? "SKIP" : "BAD",
                        r->name, r->rec_us, r->us, (unsigned long long)r->hash, r->why);
            }
        }
        fflush(w);
    }
    if (out) fclose(out);
    printf("[jobreplay] report: %s\n", rp);
    fflush(stdout);
    return (nf || nbad || ndet || n == 0) ? 1 : 0;
}

/* PS3_POLICYREC: the policy module's windows between two job calls; recorded, written and replayed here. */
#include "spu_policyrec.inc"
