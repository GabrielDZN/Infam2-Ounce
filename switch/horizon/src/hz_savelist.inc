/* The system's "choose a save" list (include/ps3emu/ps3_savedlg.h) in the graphics menu's panel. Included by hz_menu.c.
 * The game's thread waits in savelist_show; the menu thread reads the controller and lays the list out. If nothing
 * draws the panel for 8 s, show() answers "cannot", and cellSaveData.c picks by itself as it did without a list. */
#include <ps3emu/ps3_savedlg.h>
#include <time.h>

static Mutex s_sl_one, s_sl_lock;
static ps3_savedlg_request s_sl;       /* the caller's, valid while it waits */
static int s_sl_wait, s_sl_done, s_sl_action, s_sl_index;
static int s_sl_cur, s_sl_ask, s_sl_yes, s_sl_fresh;
static uint64_t s_sl_open_ms;

static int savelist_wanted(void) { return __atomic_load_n(&s_sl_wait, __ATOMIC_ACQUIRE); }

static void ascii(char *out, size_t cap, const char *in)   /* UTF-8 to plain letters: the panel's font has no accents */
{
    static const char latin[] = "AAAAAAACEEEEIIIIDNOOOOOXOUUUUYTSAAAAAAACEEEEIIIIDNOOOOO/OUUUUYTY";   /* U+00C0..U+00FF */
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && n + 1 < cap;) {
        if (*p < 0x80) { out[n++] = *p == '`' ? '\'' : (char)*p; ++p; }
        else if (*p == 0xC3 && (p[1] & 0xC0) == 0x80) { out[n++] = latin[p[1] & 63]; p += 2; }
        else if (p[0] == 0xE2 && p[1] == 0x80 && (p[2] == 0x98 || p[2] == 0x99)) { out[n++] = '\''; p += 3; }
        else { ++p; while ((*p & 0xC0) == 0x80) ++p; out[n++] = ' '; }
    }
    out[n] = 0;
}

static void savelist_layout(void)
{
    hz_menu_view v;
    char a[HZ_MENU_COLS + 1], b[HZ_MENU_COLS + 1], when[24];
    memset(&v, 0, sizeof v);
    v.open = 1;
    int r = 0;
    snprintf(v.text[r], sizeof v.text[r], s_sl.is_save ? " SALVAR JOGO" : " CARREGAR JOGO");
    v.style[r++] = HZ_MENU_TITLE;
    ++r;
    if (s_sl_ask) {
        snprintf(v.text[r], sizeof v.text[r], " SUBSTITUIR ESTE SAVE?"); v.style[r++] = HZ_MENU_HEADER;
        ascii(a, sizeof a, s_sl.entries[s_sl_cur].subtitle[0] ? s_sl.entries[s_sl_cur].subtitle : s_sl.entries[s_sl_cur].dir);
        snprintf(v.text[r++], sizeof v.text[0], "   %.42s", a);
        ++r;
        snprintf(v.text[r], sizeof v.text[r], "   NAO"); v.style[r++] = s_sl_yes ? HZ_MENU_NORMAL : HZ_MENU_SELECTED;
        snprintf(v.text[r], sizeof v.text[r], "   SIM, SUBSTITUIR"); v.style[r++] = s_sl_yes ? HZ_MENU_SELECTED : HZ_MENU_NORMAL;
    } else {
        enum { SHOWN = 8 };
        int first = s_sl_cur - SHOWN / 2;
        if (first > s_sl.n - SHOWN) first = s_sl.n - SHOWN;
        if (first < 0) first = 0;
        if (!s_sl.n) snprintf(v.text[r++], sizeof v.text[0], "   NENHUM SAVE ENCONTRADO");
        for (int i = first; i < s_sl.n && i < first + SHOWN; ++i) {
            const ps3_savedlg_entry *e = &s_sl.entries[i];
            const int style = i == s_sl_cur ? HZ_MENU_SELECTED : HZ_MENU_NORMAL;
            const size_t dl = strlen(e->dir);
            when[0] = 0;
            if (e->is_new) { snprintf(a, sizeof a, "+ NOVO SAVE"); b[0] = 0; }
            else {
                ascii(a, sizeof a, e->subtitle[0] ? e->subtitle : e->title[0] ? e->title : e->dir);
                char line[96];
                snprintf(line, sizeof line, "%.*s", (int)strcspn(e->detail, "\r\n"), e->detail);
                ascii(b, sizeof b, line);
                const time_t t = (time_t)e->mtime;
                struct tm tm;
                if (e->mtime > 0 && localtime_r(&t, &tm)) strftime(when, sizeof when, "%d/%m/%Y %H:%M", &tm);
            }
            snprintf(v.text[r], sizeof v.text[r], " %.43s", a); v.style[r++] = (uint8_t)style;
            snprintf(v.text[r], sizeof v.text[r], "   %-17s%s%.14s", when,
                     dl > 2 && !strcmp(e->dir + dl - 2, "_0") ? "AUTOMATICO " : "", b);
            v.style[r++] = (uint8_t)style;
        }
        if (s_sl.n > SHOWN) snprintf(v.text[r++], sizeof v.text[0], "   %d DE %d", s_sl_cur + 1, s_sl.n);
    }
    ++r;
    snprintf(v.text[r], sizeof v.text[r], " CIMA/BAIXO ESCOLHER   A CONFIRMAR   B VOLTAR"); v.style[r++] = HZ_MENU_HINT;
    v.rows = r;
    publish(&v);
}

static void savelist_answer(int action, int index)   /* s_sl_lock held */
{
    s_sl_action = action; s_sl_index = index;
    s_sl_ask = 0;
    s_sl_done = 1;
    __atomic_store_n(&s_visible, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&s_sl_wait, 0, __ATOMIC_RELEASE);
}

/* one 16 ms step of the menu thread; 1 = the list just closed */
static int savelist_step(int dir, int ok, int back, uint64_t now)
{
    int closed = 0;
    mutexLock(&s_sl_lock);
    if (s_sl_wait) {
        if (s_sl_fresh) { s_sl_fresh = 0; s_sl_open_ms = now; }
        g_pad_overlay_open = 1;
        if (now - s_sl_open_ms < 300) dir = ok = back = 0;   /* a press still held from the game's own menu */
        if (s_sl_ask) {
            if (dir) s_sl_yes = !s_sl_yes;
            if (back || (ok && !s_sl_yes)) s_sl_ask = 0;
            else if (ok) { savelist_answer(PS3_SAVEDLG_PICK, s_sl_cur); closed = 1; }
        } else {
            if (dir && s_sl.n) s_sl_cur = (s_sl_cur + dir + s_sl.n) % s_sl.n;
            if (back) { savelist_answer(PS3_SAVEDLG_CANCEL, -1); closed = 1; }
            else if (ok && s_sl.n) {
                if (s_sl.is_save && !s_sl.entries[s_sl_cur].is_new) { s_sl_ask = 1; s_sl_yes = 0; }
                else { savelist_answer(PS3_SAVEDLG_PICK, s_sl_cur); closed = 1; }
            }
        }
        if (!closed) { savelist_layout(); __atomic_store_n(&s_visible, 1, __ATOMIC_RELEASE); }
    } else closed = 1;   /* the caller gave up between the check and here */
    mutexUnlock(&s_sl_lock);
    return closed;
}

static int savelist_show(const ps3_savedlg_request *rq, int *action, int *index)   /* a game thread */
{
    if (!rq || !action || !index || rq->n < 0 || (rq->n && !rq->entries)) return 0;
    mutexLock(&s_sl_one);
    mutexLock(&s_sl_lock);
    s_sl = *rq;
    s_sl_cur = rq->focus < 0 || rq->focus >= rq->n ? 0 : rq->focus;
    s_sl_ask = s_sl_done = 0;
    s_sl_fresh = 1;
    __atomic_store_n(&s_sl_wait, 1, __ATOMIC_RELEASE);
    mutexUnlock(&s_sl_lock);
    fprintf(stderr, "[savelist] %s list, %d entries, cursor on %d\n", rq->is_save ? "save" : "load", rq->n, s_sl_cur);
    const unsigned copies = __atomic_load_n(&s_copies, __ATOMIC_RELAXED);
    const uint64_t t0 = now_ms();
    int r = 1, done = 0;
    while (!done) {
        svcSleepThread(16000000ull);
        mutexLock(&s_sl_lock);
        done = s_sl_done;
        if (!done && now_ms() - t0 > 8000 && __atomic_load_n(&s_copies, __ATOMIC_RELAXED) == copies) {
            savelist_answer(PS3_SAVEDLG_CANCEL, -1);
            g_pad_overlay_open = 0;
            r = 0; done = 1;
        }
        mutexUnlock(&s_sl_lock);
    }
    *action = s_sl_action; *index = s_sl_index;
    if (r) fprintf(stderr, "[savelist] the player: %s %d\n", *action == PS3_SAVEDLG_PICK ? "entry" : "back", *index);
    else fprintf(stderr, "[savelist] nothing drew the list for 8 s: the save is picked automatically\n");
    mutexUnlock(&s_sl_one);
    return r;
}

static void savelist_register(void)
{
    mutexInit(&s_sl_one);
    mutexInit(&s_sl_lock);
    g_ps3_savedlg.show = savelist_show;
}
