/* The Cheats tab of the in-game menu (R there, L back to the settings). Included by hz_menu.c.
 * The cheats are the PC port's own (cheats/cheats.cpp, credits in cheats/NOTES.md), in the program since the first lift with their
 * hook slots; they register themselves in ps3_cheats.h, whose page (vk_overlay_cheats.cpp) is not part of this build. This is that
 * page for the console: what each is called here, in the order shown. One this program does not have is left out.
 *
 * With "Lembrar cheats" on, what is on goes to cheats.txt beside env.txt as the menu closes and is set again at the next start;
 * one that writes itself into the save at once (XP, karma, powers) asks for A twice and is never repeated by itself. */
#include <ps3emu/ps3_cheats.h>
#define CHEATS_FILE "sdmc:/switch/infamous2-port/cheats.txt"
#define CHEATS_SPOTS "sdmc:/switch/infamous2-port/spots.ini"

enum { C_HEADER, C_PLAIN, C_ASK, C_PICK, C_PRESS, C_REMEMBER, C_ALL_OFF, C_CLOSE };
typedef struct { const char *id, *label, *hint, *choices; int kind; } cheat_row;   /* choices: as PS3_CHEAT_CHOICE has them, or a slider's text */
static const cheat_row s_cheat_rows[] = {
    {0, "COLE"},
    {"god", "Invencível", "A vida do Cole nunca cai", 0, C_PLAIN},
    {"energy", "Energia infinita", "A eletricidade se enche sozinha", 0, C_PLAIN},
    {"maxbat", "Bateria do Cole no máximo", "A barra de energia no maior tamanho", 0, C_PLAIN},
    {"ionic", "Cargas iônicas infinitas", "Precisa ter os poderes iônicos", 0, C_PLAIN},
    {"jump", "Super pulo", "A altura do pulo", "Normal|2x|3x|5x|10x", C_PLAIN},
    {"glide", "Planar por mais tempo", "Ao segurar R no ar", "Normal|Mais|2x|3x", C_PLAIN},
    {0, "INIMIGOS"},
    {"onehit", "Derrotar com um golpe", "Só vale para os golpes do Cole", 0, C_PLAIN},
    {"speed", "Velocidade dos inimigos", "Vale também para quem anda na rua", "Normal|Parados|25%|50%|200%", C_PLAIN},
    {"noattack", "Inimigos não atacam", "Torres e alguns de missão ainda atacam", 0, C_PLAIN},
    {0, "PODERES"},
    {"allpowers", "Liberar todos os poderes", "Fica no save. Copie o save antes", 0, C_ASK},
    {"bothkarma", "Poderes dos dois lados", "Herói e vilão juntos, com qualquer karma", 0, C_PLAIN},
    {"xp", "Ganhar XP", "Esq/Dir: quanto  A: ganhar. Fica no save", "+%d", C_PRESS},
    {0, "KARMA"},
    {"karmarank", "Nível de karma", "Escolha e aperte A. Fica no save", "Herói|Campeão|Guardião|Neutro|Bandido|Fora da lei|Infame", C_PICK},
    {"karmaside", "Travar o karma", "O karma só anda para o lado escolhido", "Desligado|Só herói|Só vilão", C_PLAIN},
    {"karmamult", "Multiplicar o karma", "Cada ação vale mais karma", "%dx", C_PLAIN},
    {"karmaxp", "XP por ponto de karma", "Ganhar karma também dá XP", "%d", C_PLAIN},
    {"karmablue", "Ganhar karma de herói", "Esq/Dir: quanto  A: ganhar. Fica no save", "+%d", C_PRESS},
    {"karmared", "Ganhar karma de vilão", "Esq/Dir: quanto  A: ganhar. Fica no save", "+%d", C_PRESS},
    {0, "RAIO E VOO (PATCHES DE L_)"},
    {"blacklight", "Raio preto", "Só muda a aparência do raio", 0, C_PLAIN},
    {"thrustfly", "Voar com os propulsores", "No ar, com R: o botão de pular sobe", "Desligado|Ligado|Rápido", C_PLAIN},
    {"thrustfast", "Velocidade ao planar", "Precisa da melhoria dos propulsores", "Normal|2000|3000", C_PLAIN},
    {0, "LOCAIS SALVOS"},
    {"spot", "Local", "Para onde ir", 0, C_PLAIN},
    {"spotgo", "Ir para o local", "Com o Cole em pé, fora de missão", 0, C_PRESS},
    {"spotsave", "Salvar este local", "Guarda onde o Cole está agora", 0, C_PRESS},
    {0, "OPÇÕES"},
    {"", "Lembrar cheats", "Liga de novo os mesmos na próxima vez", 0, C_REMEMBER},
    {"", "Desligar todos os cheats", "O que já foi para o save continua lá", 0, C_ALL_OFF},
    {"", "Fechar", "Ou aperte B", 0, C_CLOSE},
};
enum { N_CHEAT_ROWS = sizeof s_cheat_rows / sizeof s_cheat_rows[0] };
static ps3_cheat *s_cheat[N_CHEAT_ROWS];
static unsigned char s_cheat_shown[N_CHEAT_ROWS];   /* the rows this program has, in order */
static int s_cheats, s_cheat_sel, s_cheat_remember = 1, s_cheat_changed, s_cheat_picked = -1, s_cheat_start_on;
static int s_cheat_due = -1;                        /* a slider or a choice still moving */
static uint64_t s_cheat_due_at, s_cheat_sure_until;
static double s_cheat_pick;
static uint64_t s_cheat_said_until;

/* Read by cheats.cpp's constructor, which runs after this one (a C++ static has the lowest priority): without it the spots last
 * only for the session. */
__attribute__((constructor(200))) static void cheats_spots_file(void) { setenv("PS3_CHEATS_SPOTS", CHEATS_SPOTS, 0); }

static void cheats_refresh(void) { if (g_ps3_cheats.refresh) g_ps3_cheats.refresh(); }
static int cheat_steps(const ps3_cheat *c, const cheat_row *w)   /* a slider with its row's amounts */
{
    return (c->kind == PS3_CHEAT_INT || c->kind == PS3_CHEAT_FLOAT || c->kind == PS3_CHEAT_ACTION) && c->max > c->min && w->choices;
}
static int cheat_set(ps3_cheat *c, double v)
{
    const int ok = ps3_cheat_set(c, v);
    hz_diary_event("cheat %s=%g%s", c->id, c->value, ok ? "" : " (recusado)");
    hz_capture_event("cheat %s=%g", c->id, c->value);
    return ok;
}
static int cheats_on(void)
{
    int n = 0;
    for (int i = 0; i < ps3_cheats_count(); ++i)
        n += ps3_cheat_is_on(g_ps3_cheats.e[i]) && ps3_cheat_rememberable(g_ps3_cheats.e[i]);
    return n;
}

static void cheats_start(void)   /* hz_menu_start: the card is there, the game not yet in play */
{
    cheats_refresh();
    for (int i = 0; i < N_CHEAT_ROWS; ++i) {
        const cheat_row *w = &s_cheat_rows[i];
        if (w->id && *w->id && !(s_cheat[i] = ps3_cheat_find(w->id))) continue;
        s_cheat_shown[s_cheats++] = (unsigned char)i;
    }
    while (s_cheat_sel < s_cheats - 1 && !s_cheat_rows[s_cheat_shown[s_cheat_sel]].id) ++s_cheat_sel;
    FILE *f = fopen(CHEATS_FILE, "r");
    if (!f) return;
    char line[96];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq || *line == '#') continue;
        *eq = 0;
        if (!strcmp(line, "remember")) { s_cheat_remember = atoi(eq + 1) != 0; continue; }
        ps3_cheat *c = ps3_cheat_find(line);
        if (c && s_cheat_remember && ps3_cheat_rememberable(c)) cheat_set(c, atof(eq + 1));
    }
    fclose(f);
    s_cheat_start_on = cheats_on();
    fprintf(stderr, "[menu] cheats: %d on from the last time\n", s_cheat_start_on);
}
static void cheats_save(void)
{
    if (!s_cheat_changed) return;
    s_cheat_changed = 0;
    FILE *f = fopen(CHEATS_FILE ".tmp", "w");
    if (!f) return;
    fprintf(f, "# The Cheats tab of the in-game menu. Delete this file to start with every cheat off.\nremember=%d\n", s_cheat_remember);
    for (int i = 0; s_cheat_remember && i < ps3_cheats_count(); ++i) {
        const ps3_cheat *c = g_ps3_cheats.e[i];
        if (ps3_cheat_rememberable(c) && ps3_cheat_is_on(c)) fprintf(f, "%s=%g\n", c->id, c->value);
    }
    const int ok = !ferror(f);
    if (fclose(f) || !ok) { remove(CHEATS_FILE ".tmp"); return; }
    remove(CHEATS_FILE);
    rename(CHEATS_FILE ".tmp", CHEATS_FILE);
}
/* Once, as the game starts: cheats from the last time are on. 1 = say this */
static int cheats_banner(char *text, size_t size, uint64_t now)
{
    if (!s_cheat_start_on) return 0;
    if (!s_cheat_said_until) s_cheat_said_until = now + 7000;
    if (now >= s_cheat_said_until) { s_cheat_start_on = 0; return 0; }
    snprintf(text, size, hz_t("CHEATS LIGADOS: %d"), s_cheat_start_on);
    return 1;
}

static void cheat_flush(void)
{
    if (s_cheat_due < 0) return;
    ps3_cheat *c = s_cheat[s_cheat_due];
    s_cheat_due = -1;
    if (!cheat_set(c, c->value)) note("Não deu agora");
    s_cheat_changed = 1;
}
static void cheat_label(int i, char *out, size_t size)
{
    const cheat_row *w = &s_cheat_rows[i];
    const ps3_cheat *c = s_cheat[i];
    *out = 0;
    if (w->kind == C_REMEMBER) { snprintf(out, size, "%s", hz_t(s_cheat_remember ? "Ligado" : "Desligado")); return; }
    if (!c) return;
    const double v = w->kind == C_PICK && s_cheat_picked == i ? s_cheat_pick : c->value;
    if (c->unavailable) snprintf(out, size, "--");
    else if (c->kind == PS3_CHEAT_TOGGLE) snprintf(out, size, "%s", hz_t(v != 0 ? "Ligado" : "Desligado"));
    else if (c->kind == PS3_CHEAT_CHOICE) {
        char name[40] = "";
        if (w->choices) choice_name(w->choices, (int)v, name, sizeof name);
        else if (c->choices && (int)v >= 0 && (int)v < c->n_choices) snprintf(name, sizeof name, "%s", c->choices[(int)v]);
        if (!strcmp(name, "Cathedral spire")) snprintf(name, sizeof name, "Torre da catedral");   /* the two spots it comes with */
        else if (!strcmp(name, "Cathedral roof")) snprintf(name, sizeof name, "Telhado da catedral");
        const int known = w->choices && *name && !(*name >= '0' && *name <= '9');
        snprintf(out, size, "%s", known || !strncmp(name, "Torre da", 8) || !strncmp(name, "Telhado", 7) ? hz_t(name) : name);
    } else if (cheat_steps(c, w)) snprintf(out, size, w->choices, (int)v);
}

static void cheats_layout(void)
{
    hz_menu_view v;
    char value[80], shown[96];
    memset(&v, 0, sizeof v);
    v.open = s_open;
    cheats_refresh();
    tabs_row(&v);
    int r = 1;
    const int SHOWN = s_cheats < 22 ? s_cheats : 22;
    int first = s_cheat_sel - SHOWN / 2;
    if (first > s_cheats - SHOWN) first = s_cheats - SHOWN;
    if (first < 0) first = 0;
    for (int k = first; k < first + SHOWN; ++k, ++r) {
        const int i = s_cheat_shown[k];
        const cheat_row *w = &s_cheat_rows[i];
        if (!w->id) { row(&v, r, HZ_MENU_HEADER, 1, hz_t(w->label), NULL); continue; }
        cheat_label(i, value, sizeof value);
        if (k == s_cheat_sel && *value) snprintf(shown, sizeof shown, "< %s >", value);
        else snprintf(shown, sizeof shown, "%s%s", value, *value ? "  " : "");
        const int waits = w->kind == C_PICK && s_cheat_picked == i;
        row(&v, r, k == s_cheat_sel ? (waits ? HZ_MENU_EDITING : HZ_MENU_SELECTED) : HZ_MENU_NORMAL, 2, hz_t(w->label), shown);
    }
    if (s_cheats > SHOWN) { v.scroll_at = (uint8_t)(first * 100 / s_cheats); v.scroll_size = (uint8_t)(SHOWN * 100 / s_cheats); }
    const cheat_row *w = &s_cheat_rows[s_cheat_shown[s_cheat_sel]];
    const ps3_cheat *c = s_cheat[s_cheat_shown[s_cheat_sel]];
    const char *hint = c && c->unavailable ? !strcmp(c->unavailable, "only while playing") ? "Só com o Cole em jogo" : "Não existe nesta montagem" : w->hint;
    row(&v, r++, HZ_MENU_CALM, 1, now_ms() < s_note_until ? s_note : hz_t(hint), NULL);
    row(&v, r++, HZ_MENU_HINT, 1, hz_t("Esq/Dir: mudar  A: ligar  L: ajustes  B: sair"), NULL);
    v.rows = r;
    publish(&v);
}

static void cheats_move(int dir)
{
    cheat_flush();
    s_cheat_picked = -1;
    s_cheat_sure_until = s_note_until = 0;
    for (int n = 0; n < s_cheats; ++n) {
        s_cheat_sel = (s_cheat_sel + dir + s_cheats) % s_cheats;
        if (s_cheat_rows[s_cheat_shown[s_cheat_sel]].id) return;
    }
}
static int cheat_sure(void)   /* 1 = A was pressed a second time in time */
{
    if (now_ms() < s_cheat_sure_until) { s_cheat_sure_until = 0; return 1; }
    note("Fica no save. Aperte A de novo");
    s_cheat_sure_until = s_note_until;
    return 0;
}
static void cheats_change(int dir)
{
    const int i = s_cheat_shown[s_cheat_sel];
    const cheat_row *w = &s_cheat_rows[i];
    ps3_cheat *c = s_cheat[i];
    if (w->kind == C_REMEMBER) { s_cheat_remember = !s_cheat_remember; s_cheat_changed = 1; return; }
    if (!c || c->unavailable) return;
    if (c->kind == PS3_CHEAT_TOGGLE) {
        if (w->kind == C_ASK && c->value == 0 && !cheat_sure()) return;
        if (!cheat_set(c, c->value == 0)) note("Não deu agora");
        s_cheat_changed = 1;
    } else if (c->kind == PS3_CHEAT_CHOICE) {
        if (c->n_choices < 1) return;
        const int from = (int)(w->kind == C_PICK && s_cheat_picked == i ? s_cheat_pick : c->value), to = (from + dir + c->n_choices) % c->n_choices;
        if (w->kind == C_PICK) { s_cheat_picked = i; s_cheat_pick = to; s_cheat_sure_until = s_note_until = 0; return; }
        c->value = to;
        s_cheat_due = i; s_cheat_due_at = now_ms() + 250;
    } else if (cheat_steps(c, w)) {
        const double step = c->kind != PS3_CHEAT_ACTION ? 1 : c->min;   /* an amount goes by its smallest one */
        double v = c->value + dir * step;
        c->value = v < c->min ? c->min : v > c->max ? c->max : v;
        s_cheat_sure_until = 0;
        if (c->kind != PS3_CHEAT_ACTION) { s_cheat_due = i; s_cheat_due_at = now_ms() + 250; }
    }
}
static int cheats_press(void)   /* A; 1 = close the menu */
{
    const int i = s_cheat_shown[s_cheat_sel];
    const cheat_row *w = &s_cheat_rows[i];
    ps3_cheat *c = s_cheat[i];
    cheat_flush();
    if (w->kind == C_CLOSE) return 1;
    if (w->kind == C_ALL_OFF) {
        for (int k = 0; k < ps3_cheats_count(); ++k) {
            ps3_cheat *o = g_ps3_cheats.e[k];
            if (o->kind == PS3_CHEAT_ACTION || !ps3_cheat_is_on(o) || !strcmp(o->id, "karmarank") || !strcmp(o->id, "spot")) continue;
            cheat_set(o, o->kind == PS3_CHEAT_INT || o->kind == PS3_CHEAT_FLOAT ? o->min : 0);
        }
        s_cheat_changed = 1;
        note("Todos desligados");
        return 0;
    }
    if (w->kind == C_PICK && c && !c->unavailable) {
        if (s_cheat_picked != i || !cheat_sure()) return 0;
        const int ok = cheat_set(c, s_cheat_pick);
        s_cheat_picked = -1;
        note(ok ? "Feito" : "Não deu agora");
        return 0;
    }
    if (w->kind == C_PRESS && c && !c->unavailable) {
        if (c->flags & PS3_CHEAT_SAVES && !cheat_sure()) return 0;
        note(cheat_set(c, c->value) ? "Feito" : "Não deu agora");
        return 0;
    }
    cheats_change(+1);
    return 0;
}
