/* Native skip over rejected objects in the translated object loop of job 204 (included by job204_native.c).
 *
 * The loop is a three stage pipeline over object numbers. Pass i fetches the two records of object i, inspects
 * object i - 1 and processes object i - 2. The hook is at the head of 0x139E8, between two passes: r96 = the
 * object just fetched (p), r87 = the verdict on object p - 1, r95 = the number of objects of the range.
 * While object p - 1 and the K objects from p on are rejected, the next K passes process nothing. All but the
 * last two of them leave no trace that the last two do not overwrite, so the kernel advances the counters,
 * fills the one record slot the last two passes read but do not fetch, and runs those two passes as the
 * translated statements do. The state is then that of the translated loop at the same head.
 *
 * The game may change a record at any time. The translated loop reads each record once, so its verdict and its data agree;
 * here the scan keeps the records it read, and everything after it uses those and never reads the guest's again.
 *
 * PS3_NATIVE_J204_SKIP: 0 off (default), 1 on, 2 check (PS3_NATIVE_J204_SKIP_CHECK_EVERY, default 64). */

#define J204S_HOOK 0x139E8u
#define J204S_MATERIALISED 2          /* passes run statement by statement */
#ifndef J204S_MAX_PASSES
#define J204S_MAX_PASSES 256          /* per call, so that the dispatcher is visited again soon */
#endif
#define J204S_EARLIEST_FETCHED 2      /* from here on all three slot tags have been used in this range */
#define J204S_PREFETCH_AHEAD 2
#define J204S_E_SIZE 16u
#define J204S_H_SIZE 48u
#define J204S_SLOTS 3u
#define J204S_SLOTS_END (640u + J204S_SLOTS * J204S_H_SIZE)     /* of the record slots, from r84 */

enum { J204S_SKIPPED, J204S_PASSING, J204S_PREVIOUS_PASSES, J204S_RANGE_END, J204S_EARLY, J204S_ADDRESS,
       J204S_EVENT, J204S_MODE, J204S_RANDOM, J204S_STATE, J204S_REASONS };
static const char* const k_j204s_reason[J204S_REASONS] = {
    "cap", "next_passes", "previous_passes", "range_end", "early", "address", "event", "mode", "random", "state" };

typedef struct {
    unsigned long long calls, runs, skipped, checks, differing, lost, raced, stops[J204S_REASONS];
    uint8_t record[J204S_SLOTS][J204S_E_SIZE + J204S_H_SIZE];     /* the last three objects as the scan read them: object % 3 */
    spu_context* copy;
    const spu_context* checked;       /* non-null: a check waits for the translated loop to reach check_target */
    uint32_t check_start, check_target, check_count, tick;
    int records_confirmed;
} j204s_thread;
static __thread j204s_thread t_j204s;

static int j204s_mode_setting(void)
{
    static int mode = -1;
    if (__builtin_expect(mode < 0, 0)) {
        const char* e = getenv("PS3_NATIVE_J204_SKIP");
        mode = e ? atoi(e) : 0;
        if (mode) fprintf(stderr, "[j204skip] rejected object skip: %s\n", mode == 2 ? "check" : "on");
    }
    return mode;
}
static uint32_t j204s_check_every(void)
{
    static int every = 0;
    if (__builtin_expect(!every, 0)) {
        const char* e = getenv("PS3_NATIVE_J204_SKIP_CHECK_EVERY");
        every = e && atoi(e) > 0 ? atoi(e) : 64;
    }
    return (uint32_t)every;
}

#ifdef J204_SKIP_TEST
/* host tests: a job replay serves and verifies every channel operation, so there they are all issued */
static __thread int t_j204s_on_copy;                 /* a check's copy must not consume the recording */
static int j204s_free_replay(void) { static int on = -1; if (on < 0) on = getenv("JR_FREE") != NULL; return on; }
static int j204s_replaying(void) { return g_spu_jobrec_mode == SPU_JOBREC_REPLAY && !j204s_free_replay() && !t_j204s_on_copy; }
static int j204s_jobrec_allowed(void) { return g_spu_jobrec_mode == SPU_JOBREC_REPLAY; }
static unsigned long long g_j204s_total[6];
static void j204s_total(int which, unsigned long long n) { __atomic_add_fetch(&g_j204s_total[which], n, __ATOMIC_RELAXED); }
__attribute__((destructor)) static void j204s_test_totals(void)
{
    if (g_j204s_total[0])
        fprintf(stderr, "[j204skip-total] calls %llu runs %llu skipped %llu checks %llu differ %llu lost %llu\n", g_j204s_total[0],
                g_j204s_total[1], g_j204s_total[2], g_j204s_total[3], g_j204s_total[4], g_j204s_total[5]);
}
static int g_j204s_fault = -1;
static int j204s_fault(int which)
{
    if (__builtin_expect(g_j204s_fault < 0, 0)) g_j204s_fault = getenv("J204S_FAULT") ? atoi(getenv("J204S_FAULT")) : 0;
    return g_j204s_fault == which;
}
#else
static int j204s_replaying(void) { return 0; }
static int j204s_jobrec_allowed(void) { return 0; }
static void j204s_total(int which, unsigned long long n) { (void)which; (void)n; }
static int j204s_fault(int which) { (void)which; return 0; }
#endif

static void j204s_wrch(spu_context* ctx, uint32_t channel, u128 value)
{
    if (j204s_replaying()) { spu_wrch(ctx, channel, value); return; }
    const uint32_t v = value._u32[0];
    switch (channel) {
    case MFC_LSA:       ctx->mfc_lsa = v; break;
    case MFC_EAL:       ctx->mfc_eal = v; break;
    case MFC_Size:      ctx->mfc_size = v; break;
    case MFC_TagID:     ctx->mfc_tag = v & 0x1F; break;
    case MFC_WrTagMask: ctx->mfc_tag_mask = v; break;
    default:            break;          /* the tag update: transfers are complete, see j204s_tag_status */
    }
}
/* r96 is the object whose records the pass fetches: the scan has read them */
static void j204s_get(spu_context* ctx, u128 command)
{
    if (j204s_replaying()) { spu_wrch(ctx, MFC_Cmd, command); return; }
    const uint8_t* record = t_j204s.record[ctx->gpr[96]._u32[0] % J204S_SLOTS] + (ctx->mfc_size == J204S_E_SIZE ? 0 : J204S_E_SIZE);
    if (j204s_fault(11)) record = vm_base + ctx->mfc_eal;
    memcpy(ctx->ls + (ctx->mfc_lsa & SPU_LS_MASK), record, ctx->mfc_size);
}
static u128 j204s_tag_status(spu_context* ctx)
{
    if (j204s_replaying()) return spu_rdch(ctx, MFC_RdTagStat);
    ctx->mfc_tag_status = ctx->mfc_tag_mask;
    return spu_make_preferred_u32(ctx->mfc_tag_status);
}

#define J204S_WRCH(channel, value) j204s_wrch(ctx, channel, value)
#define J204S_GET(context, command) j204s_get(context, command)
#define J204S_TAG_STATUS(context) j204s_tag_status(context)
#include "job204_skip_iter.inc"
#undef J204S_WRCH
#undef J204S_GET
#undef J204S_TAG_STATUS

static uint32_t j204s_ls32(const spu_context* ctx, uint32_t lsa) { return R32(ctx->ls + (lsa & SPU_LS_MASK)); }
static uint32_t j204s_slot_e(const spu_context* ctx, uint32_t object) { return (ctx->gpr[84]._u32[0] + 512 + 16 * (object % 3)) & SPU_LS_MASK; }
static uint32_t j204s_slot_h(const spu_context* ctx, uint32_t object) { return (ctx->gpr[84]._u32[0] + 640 + 48 * (object % 3)) & SPU_LS_MASK; }

/* the guest addresses of an object's two records, from the range's pointer list in the local store */
static int j204s_addresses(const spu_context* ctx, uint32_t object, uint32_t* e_ea, uint32_t* h_ea)
{
    const uint32_t entry = ctx->gpr[102]._u32[0] + 8 * object;
    *e_ea = j204s_ls32(ctx, entry);
    *h_ea = j204s_ls32(ctx, entry + 4);
    return !((*e_ea | *h_ea) & 15) && spu_native_ea_ok(*e_ea, J204S_E_SIZE) && spu_native_ea_ok(*h_ea, J204S_H_SIZE);
}

/* the reject tests of 0x13238 and 0x132A8 on the two records */
static int j204s_rejects(const spu_context* ctx, const uint8_t* e, const uint8_t* h)
{
    const uint8_t* job = ctx->ls + ctx->gpr[83]._u32[0];
    const uint32_t ew0 = R32(e), hw0 = R32(h);
    if (!j204s_fault(7) && (ew0 & 0x08000000)) return 1;
    if (j204s_fault(8) && (hw0 & 0x40000000)) return 1;
    return (hw0 & 0x80000000) || ((hw0 & 0x40000000) && job[0x151]) || (job[0x38A] && ((ew0 >> 5) & 7) != R32(job + 0x504));
}

/* How many passes from here process nothing and can be taken at once. */
static uint32_t j204s_plan(const spu_context* ctx, int* reason)
{
    const u128* g = ctx->gpr;
    *reason = J204S_MODE;
    if (g_spu_jobrec_mode && !j204s_jobrec_allowed()) return 0;
#if defined(__SWITCH__)
    if (job204_capture_may_be_active() || wws_job204_shadow != NULL) return 0;
#endif
    *reason = J204S_EVENT;
    if (ctx->stop_request || ctx->irq_saved || ctx->list_stall_mask || (ctx->event_mask & 1u) ||
        (spu_ev_get((spu_context*)ctx) & ctx->event_mask)) return 0;
    *reason = J204S_PREVIOUS_PASSES;
    if (!(g[87]._u32[0] & 0xFF)) return 0;
    const uint32_t fetched = g[96]._u32[0], count = g[95]._u32[0], job = g[83]._u32[0];
    *reason = J204S_STATE;
    if (((g[1]._u32[0] | g[83]._u32[0] | g[84]._u32[0]) & 15) || (g[102]._u32[0] & 7) || ctx->mfc_eah ||
        g[89]._u32[0] != fetched - 1 || job > SPU_LS_SIZE - 0x600 || g[84]._u32[0] > SPU_LS_SIZE - J204S_SLOTS_END || (int32_t)count < 0) return 0;
    *reason = J204S_RANGE_END;
    if (!g[97]._u32[0]) return 0;
    *reason = J204S_EARLY;
    if ((int32_t)fetched < J204S_EARLIEST_FETCHED) return 0;
    *reason = J204S_RANDOM;
    if (j204s_ls32(ctx, job + 0x50C)) return 0;
    *reason = J204S_RANGE_END;
    if ((int32_t)fetched >= (int32_t)count - 1) return 0;
    const uint32_t limit = count - 1 - fetched;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    int rejected = j204s_rejects(ctx, ctx->ls + j204s_slot_e(ctx, fetched), ctx->ls + j204s_slot_h(ctx, fetched));
    uint32_t passes = 0;
    *reason = J204S_PASSING;
    while (rejected) {
        if (passes == limit) { *reason = J204S_RANGE_END; break; }
        if (passes == J204S_MAX_PASSES) { *reason = J204S_SKIPPED; break; }
        const uint32_t next = fetched + passes + 1;
        uint32_t e_ea, h_ea;
        if (next + J204S_PREFETCH_AHEAD < count) {
            const uint32_t entry = g[102]._u32[0] + 8 * (next + J204S_PREFETCH_AHEAD);
            __builtin_prefetch(vm_base + j204s_ls32(ctx, entry));
            __builtin_prefetch(vm_base + j204s_ls32(ctx, entry + 4));
        }
        if (!j204s_addresses(ctx, next, &e_ea, &h_ea)) { *reason = J204S_ADDRESS; break; }
        uint8_t* record = t_j204s.record[next % J204S_SLOTS];
        memcpy(record, vm_base + e_ea, J204S_E_SIZE);
        memcpy(record + J204S_E_SIZE, vm_base + h_ea, J204S_H_SIZE);
        rejected = j204s_rejects(ctx, record, record + J204S_E_SIZE);
        passes++;
    }
    if (passes && j204s_fault(2) && passes < limit) passes++;
    if (passes && j204s_fault(9)) passes--;
    return passes;
}

#ifdef J204_SKIP_TEST
/* the channel operations of a pass the kernel does not run, for the replay to verify against the recording */
static void j204s_replay_pass(spu_context* ctx, uint32_t object)
{
    const uint32_t tags = ctx->gpr[1]._u32[0] + 32;
    uint32_t e_ea, h_ea;
    j204s_addresses(ctx, object, &e_ea, &h_ea);
    const uint32_t lsa[2] = { j204s_slot_e(ctx, object), j204s_slot_h(ctx, object) }, ea[2] = { e_ea, h_ea };
    const uint32_t size[2] = { J204S_E_SIZE, J204S_H_SIZE };
    for (int i = 0; i < 2; i++) {
        spu_wrch(ctx, MFC_LSA, spu_make_preferred_u32(lsa[i]));
        spu_wrch(ctx, MFC_EAL, spu_make_preferred_u32(ea[i]));
        spu_wrch(ctx, MFC_Size, spu_make_preferred_u32(size[i]));
        spu_wrch(ctx, MFC_TagID, spu_make_preferred_u32(j204s_ls32(ctx, tags + 4 * (object % 3))));
        spu_wrch(ctx, MFC_Cmd, spu_make_preferred_u32(MFC_GET_CMD));
    }
    spu_wrch(ctx, MFC_WrTagMask, spu_make_preferred_u32(1u << (j204s_ls32(ctx, tags + 4 * ((object - 1) % 3)) & 31)));
    spu_wrch(ctx, MFC_WrTagUpdate, spu_make_preferred_u32(1));
    (void)spu_rdch(ctx, MFC_RdTagStat);
}
/* faults 10 and 11: the game changes every record right after the scan, and changes it back after the kernel */
static void j204s_change_records(const spu_context* ctx, uint32_t from, uint32_t passes)
{
    for (uint32_t i = 1; i <= passes; i++) {
        uint32_t ea[2];
        j204s_addresses(ctx, from + i, &ea[0], &ea[1]);
        for (uint32_t k = 0; k < J204S_E_SIZE; k++) vm_base[ea[0] + k] ^= 0xFF;
        for (uint32_t k = 0; k < J204S_H_SIZE; k++) vm_base[ea[1] + k] ^= 0xFF;
    }
}
#endif

static void j204s_advance(spu_context* ctx, uint32_t passes)
{
    u128* g = ctx->gpr;
    const uint32_t run = passes < J204S_MATERIALISED ? passes : J204S_MATERIALISED, jumped = passes - run;
    if (jumped) {
        const uint32_t object = g[96]._u32[0] + jumped;
#ifdef J204_SKIP_TEST
        if (j204s_replaying()) for (uint32_t i = 1; i <= jumped; i++) j204s_replay_pass(ctx, g[96]._u32[0] + i);
#endif
        if (!j204s_fault(4)) {
            const uint8_t* record = t_j204s.record[object % J204S_SLOTS];
            memcpy(ctx->ls + j204s_slot_e(ctx, object), record, J204S_E_SIZE);
            memcpy(ctx->ls + j204s_slot_h(ctx, object), record + J204S_E_SIZE, J204S_H_SIZE);
        }
        g[96] = spu_a(g[96], spu_il((int32_t)jumped));
        g[89] = spu_a(g[89], spu_il((int32_t)jumped));
        if (j204s_fault(3)) g[96] = spu_a(g[96], spu_il(-1));
    }
#ifdef J204_SKIP_TEST
    const uint32_t first = g[96]._u32[0];
    const int change = j204s_fault(10) || j204s_fault(11);
    if (change) j204s_change_records(ctx, first, run);
#endif
    for (uint32_t i = 0; i < run; i++) j204s_pass(ctx);
#ifdef J204_SKIP_TEST
    if (change) j204s_change_records(ctx, first, run);
#endif
    if (j204s_fault(1)) g[112]._u32[0] ^= 0x10;
    if (j204s_fault(5)) ctx->mfc_tag_mask ^= 2;
}

static void j204s_print(const j204s_thread* t)
{
    fprintf(stderr, "[j204skip] calls %llu, runs %llu, objects skipped %llu, checks %llu differ %llu lost %llu raced %llu; stops",
            t->calls, t->runs, t->skipped, t->checks, t->differing, t->lost, t->raced);
    for (int i = 0; i < J204S_REASONS; i++) if (t->stops[i]) fprintf(stderr, " %s=%llu", k_j204s_reason[i], t->stops[i]);
    fprintf(stderr, "\n");
}

/* True when the game changed a record between the scan and the translated loop: the kernel's slots hold what the scan read, the
 * loop's do not. A kernel slot that differs from the scan's record is the kernel's own fault. */
static int j204s_records_changed(const j204s_thread* t, const spu_context* ctx)
{
    int changed = 0;
    for (uint32_t object = t->check_target; object > t->check_start && t->check_target - object < J204S_SLOTS; object--) {
        const uint32_t e = j204s_slot_e(ctx, object), h = j204s_slot_h(ctx, object);
        const uint8_t* record = t->record[object % J204S_SLOTS];
        if (memcmp(t->copy->ls + e, record, J204S_E_SIZE) || memcmp(t->copy->ls + h, record + J204S_E_SIZE, J204S_H_SIZE)) return 0;
        changed |= memcmp(ctx->ls + e, record, J204S_E_SIZE) || memcmp(ctx->ls + h, record + J204S_E_SIZE, J204S_H_SIZE);
    }
    return changed;
}

static void j204s_compare(j204s_thread* t, const spu_context* ctx)
{
    const spu_context* copy = t->copy;
    int reg = -1;
    for (int i = 0; i < 128 && reg < 0; i++) if (memcmp(&ctx->gpr[i], &copy->gpr[i], 16)) reg = i;
    int32_t at = -1;
    if (memcmp(ctx->ls, copy->ls, SPU_LS_SIZE)) for (uint32_t i = 0; i < SPU_LS_SIZE; i++) if (ctx->ls[i] != copy->ls[i]) { at = (int32_t)i; break; }
    const uint32_t real[8] = { ctx->mfc_lsa, ctx->mfc_eal, ctx->mfc_size, ctx->mfc_tag, ctx->mfc_tag_mask, ctx->mfc_tag_status, ctx->pc, (uint32_t)ctx->int_enable };
    const uint32_t mine[8] = { copy->mfc_lsa, copy->mfc_eal, copy->mfc_size, copy->mfc_tag, copy->mfc_tag_mask, copy->mfc_tag_status, copy->pc, (uint32_t)copy->int_enable };
    int field = -1;
    for (int i = 0; i < 8 && field < 0; i++) if (real[i] != mine[i]) field = i;
    t->checks++;
    j204s_total(3, 1);
    if (at >= 0 && t->records_confirmed && j204s_records_changed(t, ctx)) {
        if (!(++t->raced & (t->raced - 1)))
            fprintf(stderr, "[j204skip] check not usable: the game changed a record of objects %u..%u between the two reads (%llu)\n",
                    t->check_start, t->check_target, t->raced);
    } else if (reg >= 0 || at >= 0 || field >= 0) {
        t->differing++;
        j204s_total(4, 1);
        fprintf(stderr, "[j204skip] check DIFFER: objects %u..%u of %u: register %d, local store 0x%X, field %d",
                t->check_start, t->check_target, t->check_count, reg, (unsigned)at, field);
        if (reg >= 0) fprintf(stderr, ", translated %08X %08X %08X %08X kernel %08X %08X %08X %08X",
                              ctx->gpr[reg]._u32[0], ctx->gpr[reg]._u32[1], ctx->gpr[reg]._u32[2], ctx->gpr[reg]._u32[3],
                              copy->gpr[reg]._u32[0], copy->gpr[reg]._u32[1], copy->gpr[reg]._u32[2], copy->gpr[reg]._u32[3]);
        if (field >= 0) fprintf(stderr, ", translated 0x%X kernel 0x%X", real[field], mine[field]);
        fprintf(stderr, "\n");
    }
    if (!(t->checks & (t->checks - 1))) j204s_print(t);
}

/* run the kernel on a copy of the context; the translated loop then covers the same passes itself */
static int j204s_start_check(j204s_thread* t, const spu_context* ctx, uint32_t passes)
{
    if (!t->copy) t->copy = (spu_context*)calloc(1, sizeof(spu_context));
    if (!t->copy) return 0;
    spu_context* copy = t->copy;
    copy->ls = copy->ls_store;
    memcpy(copy->ls, ctx->ls, SPU_LS_SIZE);
    memcpy(copy->gpr, ctx->gpr, sizeof copy->gpr);
    copy->mfc_lsa = ctx->mfc_lsa; copy->mfc_eah = ctx->mfc_eah; copy->mfc_eal = ctx->mfc_eal; copy->mfc_size = ctx->mfc_size;
    copy->mfc_tag = ctx->mfc_tag; copy->mfc_tag_mask = ctx->mfc_tag_mask; copy->mfc_tag_status = ctx->mfc_tag_status;
    copy->pc = ctx->pc; copy->int_enable = ctx->int_enable;
    t->check_start = ctx->gpr[96]._u32[0];
    t->check_count = ctx->gpr[95]._u32[0];
#ifdef J204_SKIP_TEST
    t_j204s_on_copy = 1;
    j204s_advance(copy, passes);
    t_j204s_on_copy = 0;
#else
    j204s_advance(copy, passes);
#endif
    t->check_target = copy->gpr[96]._u32[0];
    /* Verify the ring independently before treating a later change as a race.
     * A bad scan and a slot copied from that same scan agree with each other. */
    t->records_confirmed = 1;
    for (uint32_t object = t->check_target; object > t->check_start && t->check_target - object < J204S_SLOTS; object--) {
        uint32_t e, h;
        if (!j204s_addresses(ctx, object, &e, &h) ||
            memcmp(copy->ls + j204s_slot_e(ctx, object), vm_base + e, J204S_E_SIZE) ||
            memcmp(copy->ls + j204s_slot_h(ctx, object), vm_base + h, J204S_H_SIZE)) {
            t->records_confirmed = 0;
            break;
        }
    }
    t->checked = ctx;
    return 1;
}

static int j204s_main(spu_context* ctx)
{
    const int mode = j204s_mode_setting();
    if (mode <= 0) return 0;
    j204s_thread* t = &t_j204s;
    if (t->checked) {
        const uint32_t fetched = ctx->gpr[96]._u32[0];
        if (ctx == t->checked && ctx->gpr[95]._u32[0] == t->check_count && fetched == t->check_target) j204s_compare(t, ctx);
        else if (ctx == t->checked && ctx->gpr[95]._u32[0] == t->check_count && fetched > t->check_start && fetched < t->check_target) return 0;
        else { t->lost++; j204s_total(5, 1); }
        t->checked = NULL;
    }
#ifdef J204_SKIP_TEST
    if (j204s_replaying()) (void)spu_native_replay_begin(ctx);       /* guest memory as recorded */
#endif
    t->calls++;
    j204s_total(0, 1);
    int reason;
    const uint32_t passes = j204s_plan(ctx, &reason);
    t->stops[reason]++;
    if (passes) {
        t->runs++;
        t->skipped += passes;
        j204s_total(1, 1);
        j204s_total(2, passes);
        if (!(mode == 2 && ++t->tick % j204s_check_every() == 0 && j204s_start_check(t, ctx, passes))) j204s_advance(ctx, passes);
    }
    if (!(t->calls & (t->calls - 1)) && t->calls >= 1024) j204s_print(t);
    return 0;                          /* the translated code goes on from the head of 0x139E8 */
}
