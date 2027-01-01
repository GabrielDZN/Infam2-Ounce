/* The in-game graphics menu (hz_menu.h), written in Portuguese and shown in the player's language (hz_lang.h). PLUS and MINUS together (or L+R+ZL+ZR) open and close it.
 *
 *   Up / Down      move between settings
 *   A              on/off settings flip; number and choice settings start editing (value in yellow):
 *                  then Up / Down change it by one step, Left / Right by a big step, A or B ends editing
 *   Left / Right   (not editing) change the selected setting directly
 *   B              close (or end editing)
 *   R / L          the Cheats tab (hz_cheats.inc) and back
 *
 * Every change is applied while the game runs: through the engine's live setter where it registered one
 * (ps3_settings.h, the same path as logs/cmd.txt), else into the environment for the code that reads it on
 * its next pass (the detail ladder each second, for instance). Number edits apply 250 ms after the last
 * press so holding a direction does not restart frame generation on every step. "Save to env.txt" writes the
 * menu's values into env.txt, so they hold on the next start too. */
#include <inf2_versao.h>
#include <hz_menu.h>
#include <hz_lang.h>
#include <hz_capture.h>
#include <hz_launcher.h>
#include <hz_shot.h>
#include <hz_diary.h>
#include <hz_fps_hud.h>
#include <hz_perf.h>
#include <hz_quit.h>
#ifdef __SWITCH2__
#include "hz2_dock.h"
#endif
#include <hz_rumble.h>
#include <switch.h>
#include <ps3emu/ps3_settings.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define HZ_MENU_ENV HZ_ENV_FILE

extern volatile int g_pad_overlay_open;   /* engine/libs/input/cellPad.c: the game sees a neutral pad */

int inf2_movie_skip_ring(float *fill, float *alpha, int *glyph);   /* engine/libs/input/inf2_movie_skip.c */

enum { K_HEADER, K_INT, K_FLOAT, K_TOGGLE, K_CHOICE, K_ACTION };
enum { OFF_NONE, OFF_AT_MIN, OFF_AT_MAX };
enum { ACT_SAVE = 1, ACT_CLOSE, ACT_UNDO, ACT_SHOT, ACT_REPORT, ACT_RESTART, ACT_QUIT };
volatile int hz_report_request;   /* hz_entry.c's main loop: write a REPORT and a profile */

typedef struct {
    const char *label, *key;
    int kind;
    double min, max, step, big;
    const char *def;        /* when the environment does not have it */
    int off_at;             /* which end of the range means "the feature off" */
    const char *off_text;   /* shown there, e.g. OFF / FULL */
    const char *off_value;  /* written there, e.g. 0 / -1 */
    const char *choices;    /* K_CHOICE: "off|fxaa|smaa"; K_INT/K_FLOAT: a unit suffix */
    const char *hint;
    int action;
} hz_menu_item;

/* To take an option away, delete its lines here: nothing else counts on their number or order. */
static const hz_menu_item s_items[] = {
    {"QUALIDADE", 0, K_HEADER},
    {"Resolução interna *", "PS3RECOMP_RENDER_SCALE", K_CHOICE, 0, 2, 1, 1, "1.0", 0, 0, 0, "0.75|1.0|1.5",
     "* 1.0=720p 1.5=1080p. Salve e reabra o jogo"},
    {"Antisserrilhamento", "PS3RECOMP_AA", K_CHOICE, 0, 2, 1, 1, "off", 0, 0, 0, "off|fxaa|smaa", "SMAA é melhor e mais pesado que FXAA"},
    {"Filtro de texturas", "PS3RECOMP_ANISO", K_CHOICE, 0, 4, 1, 1, "16", 0, 0, 0, "1|2|4|8|16", "Nitidez do chão e das ruas ao longe"},
    {"Nitidez", "PS3RECOMP_SHARPEN", K_FLOAT, 0, 1, 0.1, 0.5, "0", OFF_AT_MIN, "Desligada", "0", "", "Realça os contornos"},
    {"MUNDO", 0, K_HEADER},
    {"Redução de detalhes", "HZ_DETAIL_STEP", K_INT, 0, 20, 1, 5, "0", OFF_AT_MIN, "Nenhuma", "0", "",
     "Maior = mais fps e objetos mais simples"},
    {"Distância de detalhe", "HZ_DETAIL_LOD", K_FLOAT, 0.1, 1.05, 0.05, 0.25, "-1", OFF_AT_MAX, "Total", "-1", "",
     "Menor = objetos simplificam mais perto"},
    {"Sumir objetos pequenos", "HZ_DETAIL_CULL", K_FLOAT, 0, 0.20, 0.01, 0.05, "0", OFF_AT_MIN, "Desligado", "0", "",
     "Maior = o que é pequeno e longe some antes"},
    {"Manter perto do Cole", "HZ_CULL_NEAR", K_INT, 0, 40, 5, 10, "15", OFF_AT_MIN, "Desligado", "0", " m",
     "Maior = menos coisas surgindo do nada"},
    {"Pessoas distantes", "HZ_FAR_PEOPLE", K_CHOICE, 0, 2, 1, 1, "leve", 0, 0, 0, "sempre|leve|forte",
     "Quem está longe e calmo pensa menos (CPU)"},
    {"Redução automática até", "HZ_DETAIL_AUTO", K_INT, 0, 20, 1, 5, "0", OFF_AT_MIN, "Desligada", "0", "",
     "Só reduz enquanto o fps estiver baixo"},
    {"Reduzir abaixo de", "HZ_DETAIL_AUTO_LOW", K_INT, 15, 60, 1, 5, "27", 0, 0, 0, " fps", "Usado pela redução automática"},
    {"Corte de triângulos", "PS3RECOMP_MESH_TRIM", K_TOGGLE, 0, 1, 1, 1, "0", 0, 0, 0, 0, "Ligado quebra o rosto do Cole ao longe"},
    {"LUZ E EFEITOS", 0, K_HEADER},
    {"Sombras do sol", "HZ_DETAIL_SHADOWS", K_INT, 0, 3, 1, 1, "-1", OFF_AT_MAX, "Completas", "-1", "",
     "Níveis de sombra; completas custa fps"},
    {"Sombra só dos maiores", "HZ_SHADOW_SIZE_CULL", K_FLOAT, 0, 0.30, 0.01, 0.05, "0", OFF_AT_MIN, "Todos", "0", "",
     "Só faz efeito acima do Sumir objetos pequenos"},
    {"Sombras suaves", "PS3RECOMP_SOFT_SHADOWS", K_INT, 0, 3, 1, 1, "0", OFF_AT_MIN, "Desligadas", "0", "",
     "Borda da sombra menos serrilhada (GPU)"},
    {"Oclusão de ambiente", "PS3RECOMP_SSAO", K_INT, 0, 2, 1, 1, "0", OFF_AT_MIN, "PS3", "0", "",
     "Sombra de contato: rosto, cantos (GPU)"},
    {"Força da oclusão", "PS3RECOMP_SSAO_STRENGTH", K_INT, 0, 300, 10, 50, "100", 0, 0, 0, "%",
     "100 é o original; mais deixa mais escuro"},
    {"Luzes sem faixas", "PS3RECOMP_LIGHT_DITHER", K_TOGGLE, 0, 1, 1, 1, "0", 0, 0, 0, 0, "Degradê mais liso à noite"},
    {"Tom das sombras", "PS3RECOMP_TONE_SHADOWS", K_INT, -100, 100, 5, 25, "0", 0, 0, 0, "%", "Negativo escurece as sombras"},
    {"Tom dos meios", "PS3RECOMP_TONE_MIDTONES", K_INT, -100, 100, 5, 25, "0", 0, 0, 0, "%", "Negativo escurece"},
    {"Tom das luzes", "PS3RECOMP_TONE_HIGHLIGHTS", K_INT, -100, 100, 5, 25, "0", 0, 0, 0, "%", "Positivo clareia"},
    {"Contraste local", "PS3RECOMP_CLARITY", K_INT, -100, 100, 5, 25, "0", 0, 0, 0, "%", "Realça volume e textura"},
    {"DESEMPENHO", 0, K_HEADER},
    {"Limite de fps", "PS3RECOMP_FPS_CAP", K_INT, 0, 60, 1, 5, "30", OFF_AT_MIN, "Sem limite", "0", "",
     "Sem limite mostra o fps real"},
    {"Overlay", "HZ_FPS_HUD", K_CHOICE, 0, 3, 1, 1, "completo", 0, 0, 0, "desligado|simples|medio|completo",
     "Médio: fps, tempo do quadro e de jogo"},
    {"Lado do overlay", "HZ_HUD_SIDE", K_CHOICE, 0, 1, 1, 1, "direita", 0, 0, 0, "direita|esquerda", "À esquerda ele cobre a barra de energia"},
    {"Conferir geometria a cada", "PS3RECOMP_ENG_GEOM_SPARSE", K_INT, 0, 32, 1, 4, "8", OFF_AT_MIN, "Sempre", "0", " quadros",
     "Mais quadros = menos CPU"},
    {"Conferir texturas a cada", "PS3RECOMP_ENG_TEXHASH_EVERY", K_INT, 1, 30, 1, 5, "4", OFF_AT_MIN, "Sempre", "1", " quadros",
     "Mais quadros = menos CPU"},
    {"AÇÕES", 0, K_HEADER},
    {"Salvar estes ajustes", 0, K_ACTION, 0, 0, 0, 0, 0, 0, 0, 0, 0, "Valem também na próxima vez", ACT_SAVE},
    {"Desfazer tudo", 0, K_ACTION, 0, 0, 0, 0, 0, 0, 0, 0, 0, "Volta ao que era quando o jogo abriu", ACT_UNDO},
    {"Tirar print", 0, K_ACTION, 0, 0, 0, 0, 0, 0, 0, 0, 0, "Ou, jogando, aperte L3 e R3 juntos", ACT_SHOT},
    {"Fechar", 0, K_ACTION, 0, 0, 0, 0, 0, 0, 0, 0, 0, "Ou aperte B", ACT_CLOSE},
    {"Sair do jogo", 0, K_ACTION, 0, 0, 0, 0, 0, 0, 0, 0, 0, "Volta para o hbmenu. Salve a partida antes", ACT_QUIT},
    /* with HZ_DEV=1 only (s_n leaves them out). To open the game again in the same process is what went before every failure above 720p
     * (hz_entry.c), so players close it: for our own builds. */
    {"Voltar ao menu inicial", 0, K_ACTION, 0, 0, 0, 0, 0, 0, 0, 0, 0, "Reabre o jogo no menu. Salve a partida antes", ACT_RESTART},
    {"Gravar log de 60 s", 0, K_ACTION, 0, 0, 0, 0, 0, 0, 0, 0, 0, "Desempenho detalhado e onde o tempo vai", ACT_REPORT},
#ifdef __SWITCH2__
#endif
};
enum { N_ITEMS = sizeof s_items / sizeof s_items[0] };
static int s_n = N_ITEMS;   /* how many of them this player sees (hz_menu_start) */

static double s_value[N_ITEMS], s_boot[N_ITEMS];
static int s_sel = 1, s_editing, s_open, s_tab, s_hud_on = 2, s_pending = -1;
static uint64_t s_pending_due, s_note_until, s_quit_until;   /* s_quit_until: a second A before it closes the game */
static char s_note[4 * HZ_MENU_COLS];
static double s_fps = -1;
static Mutex s_view_lock;
static hz_menu_view s_view;
static volatile int s_visible;

int hz_menu_visible(void) { return __atomic_load_n(&s_visible, __ATOMIC_RELAXED); }
int hz_menu_hud_on(void) { return __atomic_load_n(&s_hud_on, __ATOMIC_RELAXED); }

static volatile unsigned s_copies;   /* times a visible view was taken to be drawn (hz_savelist.inc) */
int hz_menu_copy(hz_menu_view *view)
{
    if (!hz_menu_visible()) { view->open = 0; return 0; }
    mutexLock(&s_view_lock);
    memcpy(view, &s_view, sizeof *view);
    __atomic_add_fetch(&s_copies, 1, __ATOMIC_RELAXED);
    mutexUnlock(&s_view_lock);
    return view->open;
}

static uint64_t now_ms(void) { return armTicksToNs(armGetSystemTick()) / 1000000ull; }

static int choice_count(const char *c)
{
    int n = 1;
    for (; *c; ++c) n += *c == '|';
    return n;
}
static void choice_name(const char *c, int index, char *out, size_t size)
{
    for (int i = 0; i < index && c; ++i) { c = strchr(c, '|'); if (c) ++c; }
    size_t n = 0;
    if (c) while (c[n] && c[n] != '|') ++n;
    if (n >= size) n = size - 1;
    memcpy(out, c ? c : "", n);
    out[n] = 0;
}

static int is_off(const hz_menu_item *it, double v)
{
    return (it->off_at == OFF_AT_MIN && v <= it->min + 1e-6) || (it->off_at == OFF_AT_MAX && v >= it->max - 1e-6);
}

/* The value the environment holds now (or the item's default) as a menu position. */
static double read_value(const hz_menu_item *it)
{
    const char *e = getenv(it->key);
    if (!e || !*e) e = it->def;
    if (it->kind == K_CHOICE) {
        const int n = choice_count(it->choices);
        for (int i = 0; i < n; ++i) {
            char name[16];
            choice_name(it->choices, i, name, sizeof name);
            if (!strcasecmp(name, e)) return i;
        }
        return 0;
    }
    if (it->kind == K_TOGGLE) return strcmp(e, "0") != 0 && *e ? 1 : 0;
    double v = strtod(e, NULL);
    if (it->off_value && it->off_at && !strcmp(e, it->off_value))
        return it->off_at == OFF_AT_MIN ? it->min : it->max;
    if (it->off_at == OFF_AT_MAX && v < 0) return it->max;   /* -1 and friends: the feature off */
    if (v < it->min) v = it->min;
    if (v > it->max) v = it->max;
    return v;
}

/* The string the setting gets for a menu position. */
static void value_string(const hz_menu_item *it, double v, char *out, size_t size)
{
    if (it->kind == K_CHOICE) { choice_name(it->choices, (int)(v + 0.5), out, size); return; }
    if (it->kind == K_TOGGLE) { snprintf(out, size, "%d", v >= 0.5); return; }
    if (it->off_at && is_off(it, v)) { snprintf(out, size, "%s", it->off_value); return; }
    if (it->kind == K_INT) snprintf(out, size, "%d", (int)(v + (v >= 0 ? 0.5 : -0.5)));
    else snprintf(out, size, "%.2f", v);
}

/* What the menu shows for a value, in the player's language. */
static void value_label(const hz_menu_item *it, double v, char *out, size_t size)
{
    if (it->kind == K_CHOICE) {
        static const struct { const char *value, *shown; } names[] = {{"off", "Desligado"}, {"desligado", "Desligado"}, {"simples", "Simples"}, {"medio", "Médio"},
            {"completo", "Completo"}, {"sempre", "Sempre"}, {"leve", "Leve"}, {"forte", "Forte"}, {"direita", "Direita"}, {"esquerda", "Esquerda"}};
        choice_name(it->choices, (int)(v + 0.5), out, size);
        for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
            if (!strcmp(out, names[i].value)) { snprintf(out, size, "%s", hz_t(names[i].shown)); return; }
        for (char *c = out; *c; ++c) if (*c >= 'a' && *c <= 'z') *c -= 32;
        return;
    }
    const char *unit = it->choices ? it->choices : "";
    if (*unit == ' ') unit = hz_t(unit);
    if (it->kind == K_TOGGLE) { snprintf(out, size, "%s", hz_t(v >= 0.5 ? "Ligado" : "Desligado")); return; }
    if (it->off_at && is_off(it, v)) { snprintf(out, size, "%s", hz_t(it->off_text)); return; }
    if (it->kind == K_INT) snprintf(out, size, "%d%s", (int)(v + (v >= 0 ? 0.5 : -0.5)), unit);
    else snprintf(out, size, "%.2f%s", v, unit);
}

static void apply_item(int i)
{
    const hz_menu_item *it = &s_items[i];
    char v[32];
    if (!it->key) return;
    value_string(it, s_value[i], v, sizeof v);
    if (!strcmp(it->key, "HZ_FPS_HUD")) __atomic_store_n(&s_hud_on, (int)(s_value[i] + 0.5), __ATOMIC_RELAXED);
    const int live = ps3_setting_applier(it->key) ? ps3_setting_apply(it->key, v) : (setenv(it->key, v, 1), 0);
    hz_perf_reset();
    hz_capture_event("%s=%s", it->key, v);
    hz_diary_event("ajuste %s=%s", it->key, v);
    fprintf(stderr, "[menu] %s=%s (%s)\n", it->key, v, live ? "applied now" : "set");
}

static void flush_pending(void)
{
    if (s_pending >= 0) { apply_item(s_pending); s_pending = -1; }
}

static void note(const char *text)
{
    snprintf(s_note, sizeof s_note, "%s", hz_t(text));
    s_note_until = now_ms() + 3000;
}

/* env.txt: each menu setting's line replaced (an active KEY= line first, else a commented #KEY= line),
 * the rest added at the end. Written beside it and renamed over it. */
static void save_env(void)
{
    static char in[96 * 1024], out[112 * 1024];
    size_t n = 0, o = 0;
    unsigned char done[N_ITEMS] = {0};
    FILE *f = fopen(HZ_MENU_ENV, "rb");
    if (f) { n = fread(in, 1, sizeof in - 1, f); fclose(f); }
    in[n] = 0;
    for (int pass = 0; pass < 2; ++pass) {   /* pass 0: active lines; pass 1: commented ones */
        char *line = in;
        while (*line) {
            char *end = strchr(line, '\n');
            const size_t len = end ? (size_t)(end - line) : strlen(line);
            const char *p = line + (pass && *line == '#' ? 1 : 0);
            for (int i = 0; i < s_n; ++i) {
                const hz_menu_item *it = &s_items[i];
                const size_t kl = it->key ? strlen(it->key) : 0;
                if (!kl || done[i] || strncmp(p, it->key, kl) || p[kl] != '=') continue;
                if (!pass && *line == '#') continue;
                char v[32], repl[96];
                value_string(it, s_value[i], v, sizeof v);
                const int rl = snprintf(repl, sizeof repl, "%s=%s", it->key, v);
                /* the line is rewritten in place: shift the rest of the buffer */
                const size_t tail = strlen(line + len);
                if (n - len + (size_t)rl >= sizeof in) break;
                memmove(line + rl, line + len, tail + 1);
                memcpy(line, repl, (size_t)rl);
                n = n - len + (size_t)rl;
                done[i] = 1;
                end = strchr(line, '\n');
                break;
            }
            if (!end) break;
            line = end + 1;
        }
    }
    memcpy(out, in, n); o = n;
    int added = 0;
    for (int i = 0; i < s_n; ++i) {
        const hz_menu_item *it = &s_items[i];
        char v[32];
        if (!it->key || done[i] || o + 128 >= sizeof out) continue;
        if (!added++) o += (size_t)snprintf(out + o, sizeof out - o, "%s# Saved from the in-game menu (L+R+ZL+ZR)\n",
                                            o && out[o - 1] != '\n' ? "\n" : "");
        value_string(it, s_value[i], v, sizeof v);
        o += (size_t)snprintf(out + o, sizeof out - o, "%s=%s\n", it->key, v);
    }
    f = fopen(HZ_MENU_ENV ".tmp", "wb");
    if (!f) { note("Não consegui salvar"); return; }
    int ok = fwrite(out, 1, o, f) == o;
    if (fclose(f)) ok = 0;
    if (ok) { remove(HZ_MENU_ENV); ok = rename(HZ_MENU_ENV ".tmp", HZ_MENU_ENV) == 0; }
    fprintf(stderr, "[menu] env.txt saved (%zu bytes, %d line(s) added)\n", o, added);
    note(ok ? "Salvo" : "Não consegui salvar");
}

/* One line: `left` from column `at`, `right` (or NULL) against the right edge; both UTF-8, as they are to be read. */
static void row(hz_menu_view *v, int r, int style, int at, const char *left, const char *right)
{
    const int cols = v->cols > 0 && v->cols < HZ_MENU_COLS ? v->cols : HZ_MENU_COLS;
    char value[HZ_MENU_COLS + 1], *t = v->text[r];
    memset(t, ' ', (size_t)cols);
    t[cols] = 0;
    hz_cells(value, (size_t)(cols - at) + 1, left);
    const int n = (int)strlen(value);
    memcpy(t + at, value, (size_t)n);
    v->style[r] = (uint8_t)style;
    if (!right || !*right) return;
    hz_cells(value, sizeof value, right);
    const int m = (int)strlen(value), x = cols - 1 - m;
    if (x <= at) return;
    memcpy(t + x, value, (size_t)m);
    v->value_at[r] = (uint8_t)x;
}
static void publish(hz_menu_view *v)
{
    mutexLock(&s_view_lock);
    s_view = *v;
    mutexUnlock(&s_view_lock);
}

/* The two tabs, with the chosen one between brackets, and the frame rate. */
static void tabs_row(hz_menu_view *v)
{
    char left[96], right[24] = "";
    snprintf(left, sizeof left, s_tab ? "L  %s  [%s]" : "[%s]  %s  R", hz_t("AJUSTES"), hz_t("CHEATS"));
    if (s_fps >= 0) snprintf(right, sizeof right, INF2_VERSAO "  %.1f fps", s_fps);
    row(v, 0, HZ_MENU_TITLE, 1, left, right);
}

#include "hz_savelist.inc"
#include "hz_cheats.inc"

static void layout(void)
{
    if (s_tab) { cheats_layout(); return; }
    hz_menu_view v;
    char value[80], shown[96];
    memset(&v, 0, sizeof v);
    v.open = s_open;
    tabs_row(&v);
    int r = 1;
    const int SHOWN = s_n < 22 ? s_n : 22;   /* the list scrolls: the selected line stays inside */
    int first = s_sel - SHOWN / 2;
    if (first > s_n - SHOWN) first = s_n - SHOWN;
    if (first < 0) first = 0;
    for (int i = first; i < first + SHOWN; ++i, ++r) {
        const hz_menu_item *it = &s_items[i];
        if (it->kind == K_HEADER) { row(&v, r, HZ_MENU_HEADER, 1, hz_t(it->label), NULL); continue; }
        if (it->kind == K_ACTION) value[0] = 0;
        else value_label(it, s_value[i], value, sizeof value);
        if (i == s_sel && value[0]) snprintf(shown, sizeof shown, "< %s >", value);
        else snprintf(shown, sizeof shown, "%s%s", value, value[0] ? "  " : "");   /* the value does not move when it is chosen */
        row(&v, r, i == s_sel ? (s_editing ? HZ_MENU_EDITING : HZ_MENU_SELECTED) : HZ_MENU_NORMAL, 2, hz_t(it->label), shown);
    }
    if (s_n > SHOWN) { v.scroll_at = (uint8_t)(first * 100 / s_n); v.scroll_size = (uint8_t)(SHOWN * 100 / s_n); }
    row(&v, r++, HZ_MENU_CALM, 1, now_ms() < s_note_until ? s_note : hz_t(s_items[s_sel].hint), NULL);
    row(&v, r++, HZ_MENU_HINT, 1, hz_t(s_editing ? "Cima/Baixo: pouco  Esq/Dir: muito  A: pronto"
                                                 : "Cima/Baixo: mover  Esq/Dir: mudar  B: fechar"), NULL);
    v.rows = r;
    publish(&v);
}

static void change(int i, int dir, int big)
{
    const hz_menu_item *it = &s_items[i];
    if (it->kind == K_HEADER || it->kind == K_ACTION) return;
    if (it->kind == K_TOGGLE) { s_value[i] = s_value[i] >= 0.5 ? 0 : 1; apply_item(i); return; }
    if (it->kind == K_CHOICE) {
        const int n = choice_count(it->choices);
        s_value[i] = (double)((((int)(s_value[i] + 0.5) + dir) % n + n) % n);
    } else {
        double v = s_value[i] + dir * (big ? it->big : it->step);
        if (v < it->min) v = it->min;
        if (v > it->max) v = it->max;
        if (it->kind == K_INT) v = (double)(long)(v + (v >= 0 ? 0.5 : -0.5));
        else v = (double)(long)(v / it->step + 0.5) * it->step;   /* no drift from repeated float steps */
        if (v == s_value[i]) return;
        s_value[i] = v;
    }
    if (s_pending >= 0 && s_pending != i) flush_pending();
    s_pending = i;
    s_pending_due = now_ms() + 250;
}

static void move(int dir)
{
    int i = s_sel;
    for (int k = 0; k < s_n; ++k) {
        i = (i + dir + s_n) % s_n;
        if (s_items[i].kind != K_HEADER) { s_sel = i; s_quit_until = s_note_until = 0; return; }
    }
}

static void open_menu(void)
{
    static int seen;
    s_quit_until = 0;
    for (int i = 0; i < s_n; ++i)
        if (s_items[i].key) { s_value[i] = read_value(&s_items[i]); if (!seen) s_boot[i] = s_value[i]; }
    seen = 1;
    s_editing = 0;
    s_open = 1;
    g_pad_overlay_open = 1;
    layout();
    __atomic_store_n(&s_visible, 1, __ATOMIC_RELEASE);
    fprintf(stderr, "[menu] opened\n");
}

static void undo_all(void)
{
    s_pending = -1;
    for (int i = 0; i < s_n; ++i)
        if (s_items[i].key && s_value[i] != s_boot[i]) { s_value[i] = s_boot[i]; apply_item(i); }
    note("Tudo como no início");
}

static void close_menu(void)
{
    flush_pending();
    cheat_flush();
    cheats_save();
    s_cheat_picked = -1;
    s_cheat_sure_until = 0;
    for (int i = 0; i < s_n; ++i)   /* what the player is about to judge, with the frame rate the menu showed */
        if (s_items[i].key && s_value[i] != s_boot[i]) {
            char v[32];
            value_string(&s_items[i], s_value[i], v, sizeof v);
            fprintf(stderr, "[menu] in use: %s=%s (%.1f fps)\n", s_items[i].key, v, s_fps);
        }
    s_editing = 0;
    s_open = 0;
    __atomic_store_n(&s_visible, 0, __ATOMIC_RELEASE);
    layout();
    fprintf(stderr, "[menu] closed\n");
}

static void *menu_thread(void *unused)
{
    (void)unused;
    PadState pad;
    padInitializeAny(&pad);
    svcSetThreadPriority(threadGetCurHandle(), 44);   /* it sleeps 16 ms at a time: answer at once when it wakes */
    const u64 plus_minus = HidNpadButton_Plus | HidNpadButton_Minus;
    const u64 combo = HidNpadButton_L | HidNpadButton_R | HidNpadButton_ZL | HidNpadButton_ZR;
    const u64 dirs[4] = {HidNpadButton_Up | HidNpadButton_StickLUp, HidNpadButton_Down | HidNpadButton_StickLDown,
                         HidNpadButton_Left | HidNpadButton_StickLLeft, HidNpadButton_Right | HidNpadButton_StickLRight};
    uint64_t dir_since[4] = {0}, dir_next[4] = {0}, release_by = 0, fps_tick = 0, fps_frames = 0, fps_at = 0;
    uint64_t shot_at = 0;
    int combo_was = 0, releasing = 0, bar = 0;
    const char *menu_env = getenv("HZ_MENU");
    const int dev = hz_dev();
    const int menu_on = !(menu_env && !strcmp(menu_env, "0"));
    u64 held_was = 0;
    for (;;) {
        svcSleepThread(16000000ull);
        padUpdate(&pad);
        const u64 held = padGetButtons(&pad);
        const u64 down = held & ~held_was;
        held_was = held;
        const uint64_t now = now_ms();
        hz_rumble_tick();
        const int c = menu_on && ((held & combo) == combo || (held & plus_minus) == plus_minus);
        if (savelist_wanted()) {   /* the game asks which save: its list comes before the graphics menu */
            if (s_open) close_menu();
            bar = 0; releasing = 0; combo_was = c;
            const int up = held & dirs[0] ? 1 : 0, dn = held & dirs[1] ? 1 : 0;
            int fire = 0;
            for (int d = 0; d < 2; ++d) {
                if (!(d ? dn : up)) { dir_since[d] = 0; continue; }
                if (!dir_since[d]) { dir_since[d] = now; dir_next[d] = now + 350; fire = d ? 1 : -1; }
                else if (now >= dir_next[d]) { dir_next[d] = now + 100; fire = d ? 1 : -1; }
            }
            if (savelist_step(fire, (down & HidNpadButton_A) != 0, (down & HidNpadButton_B) != 0, now)) {
                releasing = 1; release_by = now + 1500;
            }
            continue;
        }
        if (c && !combo_was) {
            if (s_open) { close_menu(); releasing = 1; release_by = now + 1500; }
            else { releasing = 0; open_menu(); }
        }
        combo_was = c;
        if (shot_at && now >= shot_at) { shot_at = 0; hz_shot_take(); }   /* the menu is off the picture by then */
        /* closed: the game gets the pad back once the buttons that closed the menu are up */
        if (releasing && (!held || now >= release_by)) { releasing = 0; if (!s_open) g_pad_overlay_open = 0; }
        {   /* both sticks pressed in: a screenshot (hz_shot.c). ZL and ZR would aim, and be in the picture aiming */
            static uint64_t since;
            static int fired;
            const int both = (held & (HidNpadButton_StickL | HidNpadButton_StickR)) == (HidNpadButton_StickL | HidNpadButton_StickR);
            if (!both || s_open) { since = 0; fired = 0; }
            else if (!since) since = now;
            else if (!fired && now - since >= 250) { fired = 1; hz_shot_take(); }
        }
#ifdef __SWITCH2__
        {   /* 5 s after the renderer is up: the battery has been read by then */
            static uint64_t first;
            if (!first) first = now;
            else if (now - first >= 5000) hz2_dock_start();
        }
#endif
        if (!s_open) {   /* a cutscene movie: "hold + to skip" at the bottom, filling up while it is held */
            float fill = 0, alpha = 0;
            int glyph = -1;
            char log_note[160];
            const int movie = inf2_movie_skip_ring(&fill, &alpha, &glyph) && alpha > 0;
            int log = !movie && hz_capture_banner(log_note, sizeof log_note);
            if (!movie && !log) log = hz_shot_banner(log_note, sizeof log_note);
#ifdef __SWITCH2__
            if (!movie && !log && hz2_dock_banner(log_note, sizeof log_note)) log = 2;
#endif
            if (!movie && !log && cheats_banner(log_note, sizeof log_note, now)) log = 2;
            const int want = movie || log;
            if (log) {
                hz_menu_view v;
                memset(&v, 0, sizeof v);
                v.open = 1; v.rows = 1; v.place = HZ_MENU_BOTTOM; v.cols = 40;
                row(&v, 0, log == 2 ? HZ_MENU_SELECTED : HZ_MENU_EDITING, 1, log_note, NULL);
                publish(&v);
            } else if (want) {
                hz_menu_view v;
                memset(&v, 0, sizeof v);
                v.open = 1; v.rows = 1; v.place = HZ_MENU_BOTTOM; v.cols = 38;
                row(&v, 0, fill > 0 ? HZ_MENU_EDITING : HZ_MENU_HINT, 1, hz_t("Segure + para pular"), NULL);
                v.bar_at = 23;
                v.bar[0] = (uint8_t)(1 + (fill > 1 ? 1 : fill < 0 ? 0 : fill) * 100);
                publish(&v);
            }
            if (want != bar) { bar = want; __atomic_store_n(&s_visible, want, __ATOMIC_RELEASE); }
            continue;
        }
        bar = 0;
        if (now - fps_tick >= 500) {   /* the game's own frames a second, for the title line */
            const uint64_t f = hz_guest_frame_count();
            if (fps_tick && now > fps_at) s_fps = (double)(f - fps_frames) * 1000.0 / (double)(now - fps_at);
            fps_tick = now; fps_frames = f; fps_at = now;
        }
        int fire[4] = {0};
        for (int d = 0; d < 4; ++d) {
            if (!(held & dirs[d])) { dir_since[d] = 0; continue; }
            if (!dir_since[d]) { dir_since[d] = now; dir_next[d] = now + 350; fire[d] = 1; }
            else if (now >= dir_next[d]) { dir_next[d] = now + 70; fire[d] = 1; }
        }
        if (c) memset(fire, 0, sizeof fire);
        if (down & (HidNpadButton_L | HidNpadButton_R) && !c && !(held & (HidNpadButton_ZL | HidNpadButton_ZR))) {
            const int to = (down & HidNpadButton_R) != 0;
            if (to != s_tab) { flush_pending(); cheat_flush(); s_editing = 0; s_note_until = s_quit_until = s_cheat_sure_until = 0; s_cheat_picked = -1; s_tab = to; }
        }
        if (s_tab) {
            if (fire[0]) cheats_move(-1);
            if (fire[1]) cheats_move(+1);
            if (fire[2]) cheats_change(-1);
            if (fire[3]) cheats_change(+1);
            if ((down & HidNpadButton_B) || (down & HidNpadButton_A && cheats_press())) { close_menu(); releasing = 1; release_by = now + 1500; continue; }
            if (s_cheat_due >= 0 && now >= s_cheat_due_at) cheat_flush();
            layout();
            continue;
        }
        const hz_menu_item *it = &s_items[s_sel];
        if (s_editing) {
            if (fire[0]) change(s_sel, +1, 0);
            if (fire[1]) change(s_sel, -1, 0);
            if (fire[2]) change(s_sel, -1, 1);
            if (fire[3]) change(s_sel, +1, 1);
            if (down & (HidNpadButton_A | HidNpadButton_B)) { s_editing = 0; flush_pending(); }
        } else {
            if (fire[0]) { flush_pending(); move(-1); }
            if (fire[1]) { flush_pending(); move(+1); }
            if (fire[2]) change(s_sel, -1, 0);
            if (fire[3]) change(s_sel, +1, 0);
            if (down & HidNpadButton_A) {
                if (it->kind == K_TOGGLE) change(s_sel, +1, 0);
                else if (it->kind == K_INT || it->kind == K_FLOAT || it->kind == K_CHOICE) s_editing = 1;
                else if (it->action == ACT_SAVE) { flush_pending(); save_env(); }
                else if (it->action == ACT_UNDO) undo_all();
                else if (it->action == ACT_SHOT) { close_menu(); releasing = 1; release_by = now + 1500; shot_at = now + 400; continue; }
                else if (it->action == ACT_REPORT) {
                    if (hz_capture_start("menu", 1500)) { close_menu(); releasing = 1; release_by = now + 1500; continue; }
                    note("Já estou gravando um log");
                }
                else if (it->action == ACT_RESTART) {
                    if (now >= s_quit_until) { note("Aperte A de novo para reabrir no menu inicial"); s_quit_until = s_note_until; }
                    else if (hz_quit_restart()) { note("Voltando ao menu inicial..."); layout(); }
                    else note("Aberto deste jeito, não dá para voltar");
                }
                else if (it->action == ACT_QUIT) {
                    if (now < s_quit_until) { note("Fechando..."); layout(); hz_quit_request(); }
                    else { note("Aperte A de novo para voltar ao hbmenu"); s_quit_until = s_note_until; }
                }
                else if (it->action == ACT_CLOSE) { close_menu(); releasing = 1; release_by = now + 1500; continue; }
            } else if (down & HidNpadButton_B) {
                close_menu(); releasing = 1; release_by = now + 1500; continue;
            }
        }
        if (s_pending >= 0 && now >= s_pending_due) flush_pending();
        layout();
    }
    return NULL;
}

/* cellPad.c: port 0's buttons on their way to the game. START and SELECT wait 90 ms for each other, so that opening
 * the menu with PLUS and MINUS does not also open the game's pause menu or map; a shorter tap is passed on after it. */
uint16_t hz_menu_pad(uint16_t b)
{
    static const uint16_t bit[2] = {0x0008, 0x0001};   /* START, SELECT */
    static uint64_t since[2], tap_until[2];
    static int was[2], both;
    const uint64_t now = now_ms();
    if ((b & 9) == 9) both = 1;
    else if (!(b & 9) && both) { both = 0; was[0] = was[1] = 0; tap_until[0] = tap_until[1] = 0; }
    uint16_t out = b & (uint16_t)~9u;
    if (both) return out;
    for (int i = 0; i < 2; ++i) {
        const int held = (b & bit[i]) != 0;
        if (held && !was[i]) since[i] = now;
        if (!held && was[i] && now - since[i] < 90) tap_until[i] = now + 70;
        was[i] = held;
        if ((held && now - since[i] >= 90) || now < tap_until[i]) out |= bit[i];
    }
    return out;
}

void hz_menu_start(void)
{
    static int started;
    pthread_t t;
    if (started) return;
    started = 1;
    mutexInit(&s_view_lock);
    while (!hz_dev() && s_n > 0 && (s_items[s_n - 1].action == ACT_REPORT || s_items[s_n - 1].action == ACT_RESTART)) --s_n;
    { const char *e = getenv("HZ_FPS_HUD"); s_hud_on = !e || !*e ? HZ_HUD_FULL : !strcmp(e, "desligado") ? HZ_HUD_OFF : !strcmp(e, "simples") ? HZ_HUD_SIMPLE : !strcmp(e, "medio") ? HZ_HUD_MEDIUM : HZ_HUD_FULL;
      hz_perf_start(); }
    cheats_start();
    if (pthread_create(&t, NULL, menu_thread, NULL) == 0) {
        pthread_detach(t);
        savelist_register();
        hz_capture_init();
        hz_diary_start();
        fprintf(stderr, "[menu] graphics menu ready: press PLUS and MINUS together, or L+R+ZL+ZR\n");
    } else {
        fprintf(stderr, "[menu] could not start the menu thread\n");
    }
}
