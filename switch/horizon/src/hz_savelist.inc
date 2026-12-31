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

static void savelist_layout(void)
{
    hz_menu_view v;
    char a[HZ_MENU_COLS + 1], b[HZ_MENU_COLS + 1], when[48], line[160];
    memset(&v, 0, sizeof v);
    v.open = 1;
    int r = 0;
    row(&v, r++, HZ_MENU_TITLE, 1, hz_t(s_sl.is_save ? "SALVAR JOGO" : "CARREGAR JOGO"), NULL);
    ++r;
    if (s_sl_ask) {
        row(&v, r++, HZ_MENU_HEADER, 1, hz_t("Substituir este save?"), NULL);
        row(&v, r++, HZ_MENU_NORMAL, 3, s_sl.entries[s_sl_cur].subtitle[0] ? s_sl.entries[s_sl_cur].subtitle : s_sl.entries[s_sl_cur].dir, NULL);
        ++r;
        row(&v, r++, s_sl_yes ? HZ_MENU_NORMAL : HZ_MENU_SELECTED, 3, hz_t("Não"), NULL);
        row(&v, r++, s_sl_yes ? HZ_MENU_SELECTED : HZ_MENU_NORMAL, 3, hz_t("Sim, substituir"), NULL);
    } else {
        enum { SHOWN = 8 };
        int first = s_sl_cur - SHOWN / 2;
        if (first > s_sl.n - SHOWN) first = s_sl.n - SHOWN;
        if (first < 0) first = 0;
        if (!s_sl.n) row(&v, r++, HZ_MENU_NORMAL, 3, hz_t("Nenhum save encontrado"), NULL);
        for (int i = first; i < s_sl.n && i < first + SHOWN; ++i) {
            const ps3_savedlg_entry *e = &s_sl.entries[i];
            const int style = i == s_sl_cur ? HZ_MENU_SELECTED : HZ_MENU_NORMAL;
            const size_t dl = strlen(e->dir);
            when[0] = a[0] = b[0] = 0;
            row(&v, r++, style, 1, e->is_new ? hz_t("+ Novo save") : e->subtitle[0] ? e->subtitle : e->title[0] ? e->title : e->dir, NULL);
            if (!e->is_new) {
                snprintf(line, sizeof line, "%.*s", (int)strcspn(e->detail, "\r\n"), e->detail);
                hz_cells(b, 15, line);
                const time_t t = (time_t)e->mtime;
                struct tm tm;
                if (e->mtime > 0 && localtime_r(&t, &tm)) strftime(when, sizeof when, hz_t("%d/%m/%Y %H:%M"), &tm);
                if (dl > 2 && !strcmp(e->dir + dl - 2, "_0")) hz_cells(a, sizeof a, hz_t("Automático "));
            }
            snprintf(v.text[r], sizeof v.text[r], "   %-17s%s%s", when, a, b);
            v.style[r++] = (uint8_t)style;
        }
        if (s_sl.n > SHOWN) { snprintf(line, sizeof line, hz_t("%d de %d"), s_sl_cur + 1, s_sl.n); row(&v, r++, HZ_MENU_NORMAL, 3, line, NULL); }
    }
    ++r;
    row(&v, r++, HZ_MENU_HINT, 1, hz_t("Cima/Baixo: escolher  A: confirmar  B: voltar"), NULL);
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
