/*
 * PS3_RSX_OBJECT_RUN, counting step: the engine's half. Included by rsx_draw_engine.c after rsx_draw_fast.inc.
 *
 *   0 / unset  nothing.
 *   2          the walker offers each header an object can start at; the object matched there is judged when
 *              today's path draws it. Nothing is consumed and no draw changes. A [objrun] report every 10 s.
 *   1          refused until the run loop exists.
 */
#define OBJRUN_REPORT_MS  10000ull
#define OBJRUN_TOP_METHODS 4u

static int s_or_mode = -1;
static int s_or_pending;
static objrun_table* s_or_table;
static objrun_tally s_or_tally;
static u32 s_or_report_frame;
static unsigned long long s_or_report_ms;

static int objrun_mode(void)
{
    if (s_or_mode >= 0) return s_or_mode;
    const char* e = getenv("PS3_RSX_OBJECT_RUN");
    const long value = e && *e ? atol(e) : 0;
    if (value == 1) fprintf(stderr, "[objrun] PS3_RSX_OBJECT_RUN=1 refused: only the counting mode (2) exists yet\n");
    s_or_mode = value == 2 ? 2 : 0;
    return s_or_mode;
}

static void objrun_refuse(const char* why)
{
    fprintf(stderr, "[objrun] PS3_RSX_OBJECT_RUN forced to 0: %s\n", why);
    s_or_mode = 0;
}

int rsx_draw_engine_object_run_counting(int split)
{
    if (objrun_mode() != 2) return 0;
    if (split) { objrun_refuse("the draw engine is on its own thread (PS3RECOMP_RSX_SPLIT)"); return 0; }
    return 1;
}

/* Once the first draw has read every switch this depends on. */
static int objrun_ready(void)
{
    if (s_or_table) return 1;
    if (s_fd_on < 0 && s_dl_on != 0) return 0;
    const char* why = s_dl_on <= 0 ? "PS3RECOMP_ENG_DELTA is off"
                    : s_fd_on <= 0 ? "PS3RECOMP_ENG_FASTDRAW is off"
                    : s_dl_verify ? "PS3RECOMP_ENG_DELTA_VERIFY is on"
                    : s_rr_on > 0 || s_replay_capture_enabled > 0 ? "replay or capture is on"
                    : s_eng_diag || getenv("RSX_EMPTY_DRAW_LOG") || getenv("RSX_CONST_LOG") ? "a draw diagnostic is on"
                    : NULL;
    if (why) { objrun_refuse(why); return 0; }
    s_or_table = (objrun_table*)calloc(1, sizeof *s_or_table);
    if (!s_or_table) { objrun_refuse("no memory for the mesh table"); return 0; }
    s_or_report_frame = g.frames;
    fprintf(stderr, "[objrun] mode 2: counting only, no draw changes\n");
    return 1;
}

void rsx_draw_engine_object_offer(const u32* be_words, u32 n_words, int handover)
{
    if (s_or_mode != 2 || !n_words || !objrun_offer_kind(objrun_word(be_words, 0)) || !objrun_ready()) return;
    if (!s_dl.valid || s_dl.ev != s_dl_ev || s_dl.frame != g.frames) return;
    objrun_offer(&s_or_tally, be_words, n_words, handover ? OBJRUN_FROM_HANDOVER : OBJRUN_FROM_FIFO, s_draw_serial);
    s_or_pending = s_or_tally.pending.start != NULL;
}

/* At the draw's short-tail decision, after its vertex and index work. */
static __attribute__((noinline)) void objrun_judge(u32 prim, u32 dl_use, int indexed, u32 n_draw)
{
    s_or_pending = 0;
    const objrun_pending* pending = &s_or_tally.pending;
    if (!pending->start || s_draw_serial != pending->serial + 1u) return;
    const int state_ok = (dl_use & DL_STATE) == DL_STATE && !(s_wide_box && s_hud_after);
    const dl_dcs* d = &s_dl.dcs;
    const int proven = d->ok && d->prim == prim;
    objrun_identity identity;
    memset(&identity, 0, sizeof identity);
    if (proven) {
        identity.index_entry = (uintptr_t)d->ic;
        identity.vertex_entry = (uintptr_t)d->pv;
        identity.index_key = d->ic_key;
        identity.content = d->ic_content;
        identity.signature = d->psig;
    }
    const u64 key = state_ok ? objrun_mesh_key(g.rsx.regs, prim, pending->batch_hash, pending->batch_words,
                                               s_dl.layout.mask, s_dl.layout.stride) : 0;
    if (state_ok) s_or_tally.counts.meshes += (u64)objrun_note_mesh(s_or_table, key);
    const objrun_reason verdict = objrun_judge_object(s_or_table, key, state_ok, indexed && fd_takes(n_draw),
                                                      proven, &identity);
    objrun_settle(&s_or_tally, verdict, eng_is_shadow_caster(&g.rsx) ? OBJRUN_PASS_SHADOW : OBJRUN_PASS_OTHER);
}

static void objrun_print_count(const char* name, uint64_t total, double frames)
{
    fprintf(stderr, " %s %llu (%.1f/frame)", name, (unsigned long long)total, (double)total / frames);
}

static void objrun_print_reasons(const char* name, const uint64_t* counts, double frames)
{
    static const char* const reason[OBJRUN_REASONS] = {
        "ok", "method", "size", "state", "proof", "table miss never seen", "table miss evicted",
        "table miss not proven", "limit" };
    fprintf(stderr, "[objrun] %s by reason:", name);
    for (int i = OBJRUN_METHOD; i < OBJRUN_REASONS; i++) objrun_print_count(reason[i], counts[i], frames);
    fputc('\n', stderr);
}

static void objrun_print_methods(const uint32_t* stops)
{
    uint32_t shown[OBJRUN_TOP_METHODS];
    for (u32 rank = 0; rank < OBJRUN_TOP_METHODS; rank++) {
        u32 best = OBJRUN_METHODS;
        for (u32 i = 0; i < OBJRUN_METHODS; i++) {
            u32 taken = 0;
            for (u32 r = 0; r < rank; r++) taken |= (u32)(shown[r] == i);
            if (!taken && stops[i] && (best == OBJRUN_METHODS || stops[i] > stops[best])) best = i;
        }
        if (best == OBJRUN_METHODS) break;
        shown[rank] = best;
        fprintf(stderr, " 0x%04X %u", best << 2, stops[best]);
    }
    fputc('\n', stderr);
}

static void objrun_report(u32 frames)
{
    static const char* const source[OBJRUN_SOURCES] = { "FIFO", "hand-over" };
    static const char* const pass[OBJRUN_PASSES] = { "other", "shadow" };
    const objrun_counts* c = &s_or_tally.counts;
    const double per = frames ? (double)frames : 1.0;
    uint64_t offers = 0, runs = 0, matched = 0, takeable = 0;
    for (int s = 0; s < OBJRUN_SOURCES; s++) {
        offers += c->offers[s];
        for (int p = 0; p < OBJRUN_PASSES; p++) {
            runs += c->runs[s][p]; matched += c->matched[s][p]; takeable += c->takeable[s][p];
        }
    }
    fprintf(stderr, "[objrun] mode 2: frames %u,", frames);
    objrun_print_count("header offers", offers, per);
    objrun_print_count("runs", runs, per);
    objrun_print_count("objects", matched, per);
    objrun_print_count("takeable", takeable, per);
    objrun_print_count("takeable plus table miss evicted",
                       takeable + c->ends[OBJRUN_TABLE_EVICTED] + c->refused[OBJRUN_TABLE_EVICTED], per);
    fprintf(stderr, " unjudged %llu, differences: not compared\n", (unsigned long long)c->unjudged);
    for (int s = 0; s < OBJRUN_SOURCES; s++) {
        fprintf(stderr, "[objrun] %s:", source[s]);
        objrun_print_count("header offers", c->offers[s], per);
        for (int p = 0; p < OBJRUN_PASSES; p++) {
            fprintf(stderr, "; %s pass:", pass[p]);
            objrun_print_count("runs", c->runs[s][p], per);
            objrun_print_count("objects", c->matched[s][p], per);
            objrun_print_count("takeable", c->takeable[s][p], per);
        }
        fputc('\n', stderr);
    }
    objrun_print_reasons("run ends", c->ends, per);
    objrun_print_reasons("headers refused outside a run", c->refused, per);
    fprintf(stderr, "[objrun] different meshes %.1f/frame; runs ended by a gap %llu; top method stops:",
            (double)c->meshes / per, (unsigned long long)c->gaps);
    objrun_print_methods(c->stop_method);
}

static void objrun_frame(void)
{
    if (s_or_mode != 2 || !s_or_table) return;
    objrun_new_frame(s_or_table);
    extern unsigned long long ps3_ms_now(void);
    const unsigned long long now = ps3_ms_now();
    if (!s_or_report_ms) s_or_report_ms = now;
    if (now - s_or_report_ms < OBJRUN_REPORT_MS) return;
    objrun_report(g.frames - s_or_report_frame);
    memset(&s_or_tally.counts, 0, sizeof s_or_tally.counts);
    objrun_forget(s_or_table);
    s_or_report_frame = g.frames;
    s_or_report_ms = now;
}
