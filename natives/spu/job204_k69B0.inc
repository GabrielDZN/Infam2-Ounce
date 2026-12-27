/* Native 0x69B0 of job 204 (included by job204_native.c): the function the translated draw lists of object types 1 and 3 call per item.
 *
 * Per call it GETs a list of 80 byte records and, for each, writes (method, offset) pairs into the command buffer (LS), reserves a
 * block of it filled with jumps to itself (0x5068), takes a 32 byte slot of a shared heap with GETLLAR / PUTLLC (0x4740) and PUTs
 * 32 bytes of the output item to the slot. A call it cannot prove is declined at the entry with nothing changed: the constants upload
 * path (flags bit 0x100 clear), a command buffer that would overflow (0x18568 calls a callback), unusual addresses or overlaps.
 *
 * Registers: r55, r59 and r61..r63 are the only volatile registers live after the return (tests/liveness.py), so they and the restored
 * r80..r106 are what the translated function and this one agree on.
 *
 * PS3_NATIVE_J204_K69B0: 0 off (default), 1 on, 2 check (PS3_NATIVE_J204_K69B0_CHECK_EVERY, default 64). */

#define K69_HOOK 0x69B0u
#define K69_RECORD_SIZE 80u
#define K69_SLOT_SIZE 32u
#define K69_LINE_SIZE 128u
#define K69_LINE_LSA 0x80u
#define K69_MAX_RECORDS 64u
#define K69_MAX_SEGMENT 1024u               /* segment number of the command buffer struct */
#define K69_FRAME 640u                      /* this function's stack frame */
#define K69_CALLEE_FRAME 96u                /* 0x5068's */
#define K69_BUFFERS 48u                     /* the two record buffers, from the new stack pointer */
#define K69_STATE_BYTES 0x590u              /* what is read of the job state */
#define K69_UPLOAD_DONE 0x100u
#define K69_METHOD_HEADER 0x40000u
#define K69_VERTEX_OFFSET_METHOD 5760u
#define K69_JUMP 0x20000000u
#define K69_LINK_5068 0x6F28u
#define K69_THIRD 0xAAAAAAABu
#define K69_CONSTANTS_FROM 0x197E0u
#define K69_CONSTANTS_TO 0x19840u

enum { K69_TAKEN, K69_MODE, K69_EVENT, K69_STATE, K69_UPLOAD, K69_COUNT, K69_ADDRESS, K69_OVERFLOW, K69_OVERLAP, K69_REASONS };
static const char* const k_k69_reason[K69_REASONS] = { "taken", "mode", "event", "state", "upload_path", "count", "address", "overflow",
                                                       "overlap" };

typedef struct {
    uint32_t sp, state, desc, flags_in, out, counter, cmd, item_tag, slot_tag;     /* r1, r3, r5, r6, r7, r8, r10, r9, r11 */
    uint32_t records, record_ea, line_ea, pairs;
} k69_plan_t;

typedef struct { uint32_t ea; uint8_t bytes[K69_SLOT_SIZE]; } k69_write_t;

typedef struct {
    int shadow;                                    /* a check's run: guest memory is only read */
    uint8_t line[K69_LINE_SIZE];
    k69_write_t write[K69_MAX_RECORDS];
    uint32_t writes;
    uint8_t record[K69_MAX_RECORDS][K69_RECORD_SIZE];
} k69_run_t;

typedef struct {
    unsigned long long calls, records, checks, differing, raced, stops[K69_REASONS];
    int bypass;                                    /* the check's own call of the translated function */
    uint32_t tick;
    spu_context* copy;
    k69_run_t run;
} k69_thread;
static __thread k69_thread t_k69;
static int s_k69_off;                              /* a check found a difference */

void jobmod_3af9ed8fe0d4_e14ff0_spu_func_000069B0(spu_context* ctx);

static int k69_mode_setting(void)
{
    static int mode = -1;
    if (__builtin_expect(mode < 0, 0)) {
        const char* e = getenv("PS3_NATIVE_J204_K69B0");
        mode = e ? atoi(e) : 0;
        if (mode) fprintf(stderr, "[j204k69] native 0x69B0: %s\n", mode == 2 ? "check" : "on");
    }
    return mode;
}
static uint32_t k69_check_every(void)
{
    static int every = 0;
    if (__builtin_expect(!every, 0)) {
        const char* e = getenv("PS3_NATIVE_J204_K69B0_CHECK_EVERY");
        every = e && atoi(e) > 0 ? atoi(e) : 64;
    }
    return (uint32_t)every;
}

#ifdef J204_K69B0_TEST
/* host tests: a job replay serves and verifies every channel operation, so there they are all issued. It does not apply what the
 * translated function writes to the guest, so the check mode is declined there. */
static int k69_replaying(void) { return g_spu_jobrec_mode == SPU_JOBREC_REPLAY; }
static int k69_jobrec_allowed(int mode) { return g_spu_jobrec_mode == SPU_JOBREC_REPLAY && mode == 1; }
static unsigned long long g_k69_total[K69_REASONS + 4];
static void k69_total(int which, unsigned long long n) { __atomic_add_fetch(&g_k69_total[which], n, __ATOMIC_RELAXED); }
__attribute__((destructor)) static void k69_test_totals(void)
{
    unsigned long long calls = 0;
    for (int i = 0; i < K69_REASONS; i++) calls += g_k69_total[i];
    if (!calls) return;
    fprintf(stderr, "[j204k69-total] calls %llu records %llu checks %llu differ %llu raced %llu;", calls, g_k69_total[K69_REASONS],
            g_k69_total[K69_REASONS + 1], g_k69_total[K69_REASONS + 2], g_k69_total[K69_REASONS + 3]);
    for (int i = 0; i < K69_REASONS; i++) if (g_k69_total[i]) fprintf(stderr, " %s=%llu", k_k69_reason[i], g_k69_total[i]);
    fprintf(stderr, "\n");
}
static int g_k69_fault = -1;
static int k69_fault(int which)
{
    if (__builtin_expect(g_k69_fault < 0, 0)) g_k69_fault = getenv("K69_FAULT") ? atoi(getenv("K69_FAULT")) : 0;
    return g_k69_fault == which;
}
#else
static int k69_replaying(void) { return 0; }
static int k69_jobrec_allowed(int mode) { (void)mode; return 0; }
static void k69_total(int which, unsigned long long n) { (void)which; (void)n; }
static int k69_fault(int which) { (void)which; return 0; }
#endif

/* ---------------- local store ---------------- */
static inline uint32_t k69_r32(const spu_context* ctx, uint32_t lsa) { return R32(ctx->ls + (lsa & SPU_LS_MASK)); }
static inline void k69_w32(spu_context* ctx, uint32_t lsa, uint32_t v) { P32(ctx->ls + (lsa & SPU_LS_MASK), v); }
static inline void k69_w16(spu_context* ctx, uint32_t lsa, uint32_t v) { uint8_t* p = ctx->ls + (lsa & SPU_LS_MASK); p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline u128 k69_lq(const spu_context* ctx, uint32_t lsa) { return LQ(ctx->ls + (lsa & SPU_LS_MASK & ~15u)); }
static inline void k69_sq(spu_context* ctx, uint32_t lsa, u128 v) { spu_ls_write128(ctx, lsa, v); }

/* ---------------- channel operations ---------------- */
static inline void k69_wrch(spu_context* ctx, uint32_t channel, uint32_t v) { spu_wrch(ctx, channel, spu_make_preferred_u32(v)); }

static inline void k69_addresses(spu_context* ctx, uint32_t lsa, uint32_t ea)
{
    if (k69_replaying()) { k69_wrch(ctx, MFC_LSA, lsa); k69_wrch(ctx, MFC_EAL, ea); return; }
    ctx->mfc_lsa = lsa; ctx->mfc_eal = ea;
}
static inline void k69_parameters(spu_context* ctx, uint32_t lsa, uint32_t ea, uint32_t size, uint32_t tag)
{
    k69_addresses(ctx, lsa, ea);
    if (k69_replaying()) { k69_wrch(ctx, MFC_Size, size); k69_wrch(ctx, MFC_TagID, tag); return; }
    ctx->mfc_size = size; ctx->mfc_tag = tag & 0x1F;
}
static void k69_get_record(spu_context* ctx, const k69_run_t* run, const k69_plan_t* p, uint32_t i, uint32_t lsa)
{
    k69_parameters(ctx, lsa, p->record_ea + K69_RECORD_SIZE * i, K69_RECORD_SIZE, p->item_tag);
    if (k69_replaying()) { k69_wrch(ctx, MFC_Cmd, MFC_GET_CMD); return; }
    memcpy(ctx->ls + lsa, run->record[i], K69_RECORD_SIZE);
}
/* every transfer of the job is complete when issued, and the entry test excludes a stalled list */
static void k69_wait(spu_context* ctx, uint32_t mask)
{
    if (k69_replaying()) {
        k69_wrch(ctx, MFC_WrTagMask, mask); k69_wrch(ctx, MFC_WrTagUpdate, 1);
        (void)spu_rdch(ctx, MFC_RdTagStat);
        return;
    }
    ctx->mfc_tag_mask = mask; ctx->mfc_tag_status = mask;
}
static void k69_put_slot(spu_context* ctx, k69_run_t* run, const k69_plan_t* p, uint32_t lsa, uint32_t ea)
{
    k69_parameters(ctx, lsa, ea, K69_SLOT_SIZE, p->slot_tag);
    if (k69_replaying()) { k69_wrch(ctx, MFC_Cmd, MFC_PUT_CMD); return; }
    if (run->shadow) {
        k69_write_t* w = &run->write[run->writes++];
        w->ea = ea;
        memcpy(w->bytes, ctx->ls + lsa, K69_SLOT_SIZE);
        return;
    }
    if (k69_fault(12)) lsa += 16;
    if (!k69_fault(13)) mfc_put_ls_hook(ctx, lsa, ea, K69_SLOT_SIZE, MFC_PUT_CMD);
#if PS3_SPU_XFER_LEAN
    (void)mfc_do_transfer_lean(ctx, lsa, ea, K69_SLOT_SIZE, MFC_PUT_CMD);
#else
    (void)mfc_do_transfer_raw(ctx, lsa, ea, K69_SLOT_SIZE, MFC_PUT_CMD);
#endif
}

/* 0x4740: a slot of the heap whose head is the line at p->line_ea, or 0 when it is full */
static uint32_t k69_take_slot(spu_context* ctx, k69_run_t* run, const k69_plan_t* p)
{
    for (;;) {
        uint8_t* held = ctx->ls + K69_LINE_LSA;
        if (run->shadow) {
            ctx->mfc_lsa = K69_LINE_LSA; ctx->mfc_eal = p->line_ea;
            memcpy(held, run->line, K69_LINE_SIZE);
        } else {
            k69_addresses(ctx, K69_LINE_LSA, p->line_ea);
            k69_wrch(ctx, MFC_Cmd, MFC_GETLLAR_CMD);
            (void)spu_rdch(ctx, MFC_RdAtomicStat);
        }
        const uint32_t index = R16(held), capacity = R16(held + 8), second = R16(held + 6);
        uint32_t slot = 0;
        if (capacity > index) {
            const uint32_t next = (index + 1) & 0xFFFF;
            slot = R32(held + 12) + K69_SLOT_SIZE * index;
            held[0] = (uint8_t)(next >> 8); held[1] = (uint8_t)next;
            if (!second && !k69_fault(1)) { held[2] = (uint8_t)(next >> 8); held[3] = (uint8_t)next; }
        }
        if (run->shadow) { memcpy(run->line, held, K69_LINE_SIZE); return slot; }
        k69_addresses(ctx, K69_LINE_LSA, p->line_ea);
        k69_wrch(ctx, MFC_Cmd, MFC_PUTLLC_CMD);
        if (!spu_rdch(ctx, MFC_RdAtomicStat)._u32[0]) return slot;
    }
}

/* ---------------- the function ---------------- */
static inline u128 k69_add(u128 v, uint32_t x) { return V4(v._u32[0] + x, v._u32[1] + x, v._u32[2] + x, v._u32[3] + x); }

/* 0x18F10 */
static uint32_t k69_half(const spu_context* ctx, u128 value)
{
    const u128 bias = k69_lq(ctx, 0x19830), sign = k69_lq(ctx, 0x197E0), limit = k69_lq(ctx, 0x19820), top = k69_lq(ctx, 0x19800);
    const u128 rebased = spu_sf(bias, value), magnitude = spu_andc(value, sign);
    const u128 shifted = spu_rotqbii(rebased, 3);
    const u128 clamped = spu_selb(top, shifted, spu_clgth(limit, magnitude));
    const u128 signed_ = spu_selb(clamped, value, sign);
    return spu_andc(signed_, spu_clgth(bias, magnitude))._u32[0] >> 16;
}

/* 0x5068 with 0x141E0: reserves words of the command buffer at a 16 byte boundary, fills a jump to itself at every 128 byte step and
 * returns the guest address. *before: the cursor before the padding. */
static uint32_t k69_reserve(spu_context* ctx, const k69_plan_t* p, uint32_t words, uint32_t delta, uint32_t* before)
{
    const uint32_t cmd = p->cmd;
    uint32_t cursor = k69_r32(ctx, cmd + 8);
    *before = cursor;
    k69_w32(ctx, p->sp - K69_FRAME + 32, cursor);
    if (cursor & 15) {
        do {
            if (!k69_fault(6) || (cursor & 15) != 12) k69_w32(ctx, cursor, 0);
            cursor += 4;
        } while (cursor & 15);
        k69_w32(ctx, cmd + 8, cursor);
    }
    const uint32_t segment = k69_r32(ctx, cmd + 0x2C);
    const uint32_t first = cursor - k69_r32(ctx, cmd + 0x30 + 4 * segment) + k69_r32(ctx, cmd + 0x24);
    const uint32_t end = first + 4 * words;
    if (end > first) {
        uint32_t ea = first;
        do {
            k69_w32(ctx, cursor + ((ea - first) & ~3u), (delta + (k69_fault(4) ? 0 : ea)) | K69_JUMP);
            ea = (ea + K69_LINE_SIZE) & ~(K69_LINE_SIZE - 1);
        } while (end > ea);
    }
    k69_w32(ctx, cmd + 8, k69_r32(ctx, cmd + 8) + 4 * words);
    return first;
}

static void k69_run(spu_context* ctx, k69_run_t* run, const k69_plan_t* p)
{
    u128* g = ctx->gpr;
    const uint32_t sp = p->sp, frame = sp - K69_FRAME, state = p->state, out = p->out, cmd = p->cmd, records = p->records;
    const u128 states = g[3], base_pairs = k69_add(g[3], 1112), item = g[10], stack = k69_add(g[1], 0u - K69_FRAME);

    static const struct { uint8_t r; int16_t at; } saves[] = {
        {87, -0x80}, {89, -0xA0}, {81, -0x20}, {82, -0x30}, {83, -0x40}, {84, -0x50}, {86, -0x70}, {90, -0xB0}, {101, -0x160},
        {0, 0x10}, {80, -0x10}, {85, -0x60}, {88, -0x90}, {91, -0xC0}, {92, -0xD0}, {93, -0xE0}, {94, -0xF0}, {95, -0x100},
        {96, -0x110}, {97, -0x120}, {98, -0x130}, {99, -0x140}, {100, -0x150}, {102, -0x170}, {103, -0x180}, {104, -0x190},
        {105, -0x1A0}, {106, -0x1B0}, {1, -0x280} };
    for (unsigned i = 0; i < sizeof saves / sizeof *saves; i++) k69_sq(ctx, sp + (uint32_t)saves[i].at, g[saves[i].r]);
    ctx->int_enable = 1;

    k69_get_record(ctx, run, p, 0, frame + K69_BUFFERS);
    k69_wait(ctx, 1u << p->slot_tag);

    k69_w32(ctx, out + 40, k69_r32(ctx, p->flags_in + 4));
    k69_w32(ctx, out + 44, 0);
    ctx->ls[out + 58] = 1;
    if (!(k69_r32(ctx, state + 916) & 1)) ctx->ls[out + 58] = ctx->ls[state + 0x150] ? 3 : 2;
    k69_w32(ctx, out + 52, k69_r32(ctx, state + 0x310));
    ctx->ls[out + 59] = ctx->ls[p->flags_in + 1];
    {
        const u128 kind = V4(k69_r32(ctx, state + 900), k69_r32(ctx, state + 904), k69_r32(ctx, state + 908), k69_r32(ctx, state + 896));
        const u128 value = V4(k69_r32(ctx, state + 780), k69_r32(ctx, state + 768), k69_r32(ctx, state + 772), k69_r32(ctx, state + 776));
        u128 input;
        for (int i = 0; i < 4; i++) input._u32[i] = kind._u32[i] == 3 ? value._u32[i] : 0;
        k69_w16(ctx, out + 56, k69_half(ctx, input));
    }
    k69_w32(ctx, out + 48, k69_r32(ctx, state + 920));

    for (uint32_t i = 0; i < records; i++) {
        const uint32_t toggle = i & 1, buf = frame + K69_BUFFERS + K69_RECORD_SIZE * toggle;
        k69_wait(ctx, 1u << p->item_tag);
        if (i + 1 < records) k69_get_record(ctx, run, p, i + 1, frame + K69_BUFFERS + K69_RECORD_SIZE * (toggle ^ 1));
        k69_w32(ctx, out + 8, k69_r32(ctx, out + 8) + 1);
        const u128 head = k69_lq(ctx, buf);
        k69_w32(ctx, out + 20, k69_r32(ctx, out + 20) + (head._u32[2] & 0xFFFF) / 3 + (k69_fault(8) ? 1 : 0));
        const uint32_t pairs = ctx->ls[state + 0x458];
        u128 frame_r80 = spu_cwd(item, 4), q55 = spu_cwd(item, 4);
        if (pairs) {
            uint32_t cursor = k69_r32(ctx, cmd + 8);
            for (uint32_t j = 0; j < pairs; j++) {
                const uint32_t pair = state + 0x458 + j;
                const uint32_t which = ctx->ls[pair + 17], stream = ctx->ls[pair + 1], add = ctx->ls[pair + 33];
                q55 = k69_lq(ctx, pair + 1);
                const uint32_t word = k69_r32(ctx, buf + 28 + 4 * which);
                k69_w32(ctx, cursor, (stream * 4 + K69_VERTEX_OFFSET_METHOD) | K69_METHOD_HEADER);
                if (!k69_fault(2) || j + 1 < pairs) k69_w32(ctx, cursor + 4, word + (k69_fault(3) ? 0 : add));
                cursor += 8;
            }
            k69_w32(ctx, cmd + 8, cursor);
            frame_r80 = k69_lq(ctx, cmd);
        }
        if (i) k69_wait(ctx, 1u << p->slot_tag);       /* the previous record's slot PUT */

        const uint32_t words = 4u * ctx->ls[buf + 1], delta = k69_r32(ctx, state + 12);
        const uint32_t callee = frame - K69_CALLEE_FRAME;
        k69_sq(ctx, frame - 64, states);
        k69_sq(ctx, frame - 16, frame_r80);
        k69_sq(ctx, frame - 48, base_pairs);
        k69_sq(ctx, frame - 32, item);
        k69_sq(ctx, frame + 16, V4(K69_LINK_5068, 0, 0, 0));
        k69_sq(ctx, callee, stack);
        uint32_t before;
        const uint32_t block = k69_reserve(ctx, p, words, delta, &before);

        k69_w32(ctx, out + 32, block);
        k69_w16(ctx, out + 60, k69_r32(ctx, state + 1288));
        const uint32_t serial = k69_r32(ctx, p->counter + 408) + 1;
        if (!k69_fault(11)) k69_w32(ctx, p->counter + 408, serial);
        k69_w16(ctx, out + 62, serial);
        k69_w32(ctx, out + 36, p->record_ea + K69_RECORD_SIZE * i);

        const uint32_t slot = k69_take_slot(ctx, run, p);
        if (slot) k69_put_slot(ctx, run, p, out + 32, slot);
        else if (!k69_fault(5)) k69_w32(ctx, cmd + 8, before);

        if (i + 1 == records) {                     /* the volatile registers live after the return */
            g[55] = q55;
            if (pairs) {
                g[59] = spu_il(33);
                g[61] = k69_add(base_pairs, pairs - 1 + 30 + (k69_fault(7) ? 1u : 0u));
                g[62] = spu_il(1);
                g[63] = k69_add(base_pairs, pairs - 1);
            } else {
                for (int w = 0; w < 4; w++) {
                    const uint64_t product = (uint64_t)(head._u32[(w + 2) & 3] & 0xFFFF) * K69_THIRD;
                    g[59]._u32[w] = (uint32_t)(product >> 32);
                    g[62]._u32[w] = (uint32_t)product;
                }
                g[61] = spu_il(k69_fault(7) ? 1 : 0);
                g[63] = spu_il(0);
            }
        }
    }
    if (k69_fault(10)) ctx->mfc_tag_mask ^= 2;
}

/* ---------------- entry ---------------- */
typedef struct { uint32_t from, to; } k69_range;
static int k69_disjoint(const k69_range* a, const k69_range* b) { return a->to <= b->from || b->to <= a->from || a->from == a->to || b->from == b->to; }

static int k69_inside(uint32_t at, uint32_t size) { return at <= SPU_LS_SIZE && size <= SPU_LS_SIZE - at; }

/* Proves the call and reads the records. Changes nothing. */
static int k69_prepare(const spu_context* ctx, int mode, k69_run_t* run, k69_plan_t* p)
{
    const u128* g = ctx->gpr;
    if (g_spu_jobrec_mode && !k69_jobrec_allowed(mode)) return K69_MODE;
#if defined(__SWITCH__)
    if (job204_capture_may_be_active() || wws_job204_shadow != NULL) return K69_MODE;
#endif
    if (ctx->stop_request || ctx->irq_saved || ctx->list_stall_mask || (ctx->event_mask & 1u) ||
        (spu_ev_get((spu_context*)ctx) & ctx->event_mask)) return K69_EVENT;
    p->sp = g[1]._u32[0]; p->state = g[3]._u32[0]; p->desc = g[5]._u32[0]; p->flags_in = g[6]._u32[0]; p->cmd = g[7]._u32[0];
    p->counter = g[8]._u32[0]; p->item_tag = g[9]._u32[0]; p->out = g[10]._u32[0]; p->slot_tag = g[11]._u32[0];
    if (((p->sp | p->state | p->desc | p->flags_in | p->cmd | p->counter | p->out) & 15) || ctx->mfc_eah || p->item_tag > 31 ||
        p->slot_tag > 31 || p->sp < K69_FRAME + K69_CALLEE_FRAME || !k69_inside(p->sp, 32) || !k69_inside(p->state, K69_STATE_BYTES) ||
        !k69_inside(p->desc, 64) || !k69_inside(p->flags_in, 16) || !k69_inside(p->cmd, 48) || !k69_inside(p->counter, 416) ||
        !k69_inside(p->out, 64)) return K69_STATE;
    if (!(k69_r32(ctx, p->desc + 4) & K69_UPLOAD_DONE)) return K69_UPLOAD;
    p->records = k69_r32(ctx, p->desc + 60);
    if (p->records - 1 >= K69_MAX_RECORDS) return K69_COUNT;
    p->record_ea = k69_r32(ctx, p->desc + 56);
    p->line_ea = k69_r32(ctx, p->state + 20);
    if ((p->record_ea & 15) || (p->line_ea & (K69_LINE_SIZE - 1)) || !spu_native_ea_ok(p->record_ea, K69_RECORD_SIZE * p->records) ||
        !spu_native_ea_ok(p->line_ea, K69_LINE_SIZE)) return K69_ADDRESS;
    p->pairs = ctx->ls[p->state + 0x458];

    const uint32_t segment = k69_r32(ctx, p->cmd + 0x2C);
    const uint32_t limit = k69_r32(ctx, p->cmd + 4), start = k69_r32(ctx, p->cmd + 8);
    if (segment >= K69_MAX_SEGMENT || !k69_inside(p->cmd, 0x34 + 4 * segment) || (start & 3) || start > limit || limit > SPU_LS_SIZE)
        return K69_STATE;
    /* The records are read at once here and one by one in the translated function: nothing this call writes may lie in them. */
    const uint8_t* heap = vm_base + p->line_ea;
    const uint64_t slots = R32(heap + 12), slots_end = slots + (uint64_t)K69_SLOT_SIZE * R16(heap + 8);
    const uint64_t records_end = (uint64_t)p->record_ea + K69_RECORD_SIZE * p->records;
    if ((p->line_ea < records_end && p->record_ea < p->line_ea + (uint64_t)K69_LINE_SIZE) || (slots < records_end && p->record_ea < slots_end))
        return K69_OVERLAP;
    memcpy(run->record, vm_base + p->record_ea, K69_RECORD_SIZE * p->records);
    /* The space, with every slot take succeeding: a failed one sets the cursor back, and the cursor after a record grows with the
     * cursor before it, so no real call reaches further. */
    uint32_t cursor = start, end = start;
    for (uint32_t i = 0; i < p->records; i++) {
        if (p->pairs) {
            if (cursor + 8 * p->pairs > limit) return K69_OVERFLOW;
            cursor += 8 * p->pairs;
        }
        const uint32_t words = 4u * run->record[i][1];
        if (cursor + 4 * (words + 3) > limit) return K69_OVERFLOW;
        cursor = ((cursor + 15) & ~15u) + 4 * words;
        if (cursor > end) end = cursor;
    }
    if (!k69_inside(start, end - start)) return K69_STATE;

    const k69_range written[] = {
        { p->sp - K69_FRAME - K69_CALLEE_FRAME, p->sp + 32 }, { p->out, p->out + 64 }, { p->cmd, p->cmd + 16 }, { start, (end + 15) & ~15u },
        { p->counter + 400, p->counter + 416 }, { K69_LINE_LSA, K69_LINE_LSA + K69_LINE_SIZE } };
    const k69_range read[] = {
        { p->state, p->state + K69_STATE_BYTES }, { p->desc, p->desc + 64 }, { p->flags_in, p->flags_in + 16 },
        { p->cmd + 16, p->cmd + 0x34 + 4 * segment }, { K69_CONSTANTS_FROM, K69_CONSTANTS_TO } };
    const unsigned writes = sizeof written / sizeof *written;
    for (unsigned i = 0; i < writes; i++) {
        for (unsigned j = i + 1; j < writes; j++) if (!k69_disjoint(&written[i], &written[j])) return K69_OVERLAP;
        for (unsigned j = 0; j < sizeof read / sizeof *read; j++) if (!k69_disjoint(&written[i], &read[j])) return K69_OVERLAP;
    }
    return K69_TAKEN;
}

/* ---------------- check ---------------- */
static void k69_print(const k69_thread* t)
{
    fprintf(stderr, "[j204k69] calls %llu, records %llu, checks %llu differ %llu raced %llu;", t->calls, t->records, t->checks,
            t->differing, t->raced);
    for (int i = 0; i < K69_REASONS; i++) if (t->stops[i]) fprintf(stderr, " %s=%llu", k_k69_reason[i], t->stops[i]);
    fprintf(stderr, "\n");
}

static const uint8_t k_k69_live[] = { 0, 1, 55, 59, 61, 62, 63 };
static int k69_register_counts(int r)
{
    if (r >= 80) return 1;
    for (unsigned i = 0; i < sizeof k_k69_live; i++) if (k_k69_live[i] == r) return 1;
    return 0;
}

/* the kernel on a copy of the context, then the translated function on the real one, then the comparison */
static int k69_check(k69_thread* t, spu_context* ctx, const k69_plan_t* p)
{
    if (!t->copy) t->copy = (spu_context*)calloc(1, sizeof(spu_context));
    if (!t->copy) return 0;
    spu_context* copy = t->copy;
    k69_run_t* run = &t->run;
    copy->ls = copy->ls_store;
    memcpy(copy->ls, ctx->ls, SPU_LS_SIZE);
    memcpy(copy->gpr, ctx->gpr, sizeof copy->gpr);
    copy->mfc_lsa = ctx->mfc_lsa; copy->mfc_eal = ctx->mfc_eal; copy->mfc_size = ctx->mfc_size; copy->mfc_tag = ctx->mfc_tag;
    copy->mfc_tag_mask = ctx->mfc_tag_mask; copy->mfc_tag_status = ctx->mfc_tag_status; copy->int_enable = ctx->int_enable;
    uint8_t before[K69_LINE_SIZE];
    memcpy(before, vm_base + p->line_ea, K69_LINE_SIZE);
    memcpy(run->line, before, K69_LINE_SIZE);
    run->shadow = 1;
    run->writes = 0;
    k69_run(copy, run, p);
    run->shadow = 0;

    const int32_t image = (int32_t)ctx->image_id;
    const uint32_t link = ctx->gpr[0]._u32[0];
    t->bypass = 1;
    ctx->host_depth++; jobmod_3af9ed8fe0d4_e14ff0_spu_func_000069B0(ctx); spu_drain_call(ctx, link); ctx->host_depth--;
    spu_img_restore(ctx, image);
    t->bypass = 0;
    t->checks++;
    k69_total(K69_REASONS + 1, 1);

    /* another core took slots, or the game changed a record, between the two runs */
    const uint32_t index = R16(before), capacity = R16(before + 8);
    const uint32_t room = capacity > index ? capacity - index : 0, expected = index + (p->records < room ? p->records : room);
    const uint32_t follower = !R16(before + 6) && expected != index ? expected : R16(before + 2);
    const uint8_t* held = ctx->ls + K69_LINE_LSA;
    if (R16(held) != (uint16_t)expected || R16(held + 2) != (uint16_t)follower || memcmp(held + 4, before + 4, K69_LINE_SIZE - 4) ||
        memcmp(run->record, vm_base + p->record_ea, K69_RECORD_SIZE * p->records)) {
        k69_total(K69_REASONS + 3, 1);
        if (!(++t->raced & (t->raced - 1))) fprintf(stderr, "[j204k69] check not usable: raced (%llu)\n", t->raced);
        return 1;
    }
    int what = 0;
    uint32_t where = 0, mine = 0, theirs = 0;
    for (int r = 0; r < 128 && !what; r++)
        if (k69_register_counts(r) && memcmp(&ctx->gpr[r], &copy->gpr[r], 16))
            for (int w = 0; w < 4 && !what; w++)
                if (ctx->gpr[r]._u32[w] != copy->gpr[r]._u32[w]) { what = 1; where = (uint32_t)r; mine = copy->gpr[r]._u32[w]; theirs = ctx->gpr[r]._u32[w]; }
    if (!what && memcmp(ctx->ls, copy->ls, SPU_LS_SIZE))
        for (uint32_t i = 0; i < SPU_LS_SIZE && !what; i++)
            if (ctx->ls[i] != copy->ls[i]) { what = 2; where = i; mine = copy->ls[i]; theirs = ctx->ls[i]; }
    for (uint32_t k = 0; k < run->writes && !what; k++)
        for (uint32_t i = 0; i < K69_SLOT_SIZE && !what && !(run->write[k].ea & 15) && spu_native_ea_ok(run->write[k].ea, K69_SLOT_SIZE); i++)
            if (vm_base[run->write[k].ea + i] != run->write[k].bytes[i]) { what = 3; where = run->write[k].ea + i; mine = run->write[k].bytes[i]; theirs = vm_base[where]; }
    const uint32_t real[7] = { ctx->mfc_lsa, ctx->mfc_eal, ctx->mfc_size, ctx->mfc_tag, ctx->mfc_tag_mask, ctx->mfc_tag_status, (uint32_t)ctx->int_enable };
    const uint32_t copied[7] = { copy->mfc_lsa, copy->mfc_eal, copy->mfc_size, copy->mfc_tag, copy->mfc_tag_mask, copy->mfc_tag_status, (uint32_t)copy->int_enable };
    for (uint32_t i = 0; i < 7 && !what; i++) if (real[i] != copied[i]) { what = 4; where = i; mine = copied[i]; theirs = real[i]; }
    if (what) {
        static const char* const name[] = { "", "register", "local store byte", "guest byte", "channel field" };
        t->differing++;
        k69_total(K69_REASONS + 2, 1);
        __atomic_store_n(&s_k69_off, 1, __ATOMIC_RELAXED);
        fprintf(stderr, "[j204k69] check DIFFER at call %llu (%u records, %u pairs): %s 0x%X, translated 0x%X kernel 0x%X; kernel off\n",
                t->calls, p->records, p->pairs, name[what], where, theirs, mine);
    }
    if (!(t->checks & (t->checks - 1))) k69_print(t);
    return 1;
}

static int k69_main(spu_context* ctx)
{
    const int mode = k69_mode_setting();
    k69_thread* t = &t_k69;
    if (mode <= 0 || t->bypass || __atomic_load_n(&s_k69_off, __ATOMIC_RELAXED)) return 0;
#ifdef J204_K69B0_TEST
    if (k69_replaying()) (void)spu_native_replay_begin(ctx);       /* guest memory as recorded */
#endif
    k69_plan_t plan;
    t->calls++;
    const int reason = k69_prepare(ctx, mode, &t->run, &plan);
    t->stops[reason]++;
    k69_total(reason, 1);
    if (!(t->calls & (t->calls - 1)) && t->calls >= 1024) k69_print(t);
    if (reason != K69_TAKEN) return 0;
    t->records += plan.records;
    k69_total(K69_REASONS, plan.records);
    if (mode == 2 && ++t->tick % k69_check_every() == 0 && k69_check(t, ctx, &plan)) return 1;
    t->run.shadow = 0;
    k69_run(ctx, &t->run, &plan);
    return 1;
}
