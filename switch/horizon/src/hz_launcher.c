/* The menu before the game starts (Switch 2 port, 2026-12-30). Written in Portuguese, shown in the player's language
 * (hz_lang.h), drawn by hz_ui.c into the console's
 * screen (hz_console.h); HZ_LAUNCHER=text, or a screen that cannot be drawn on, gives the plain text menu.
 *
 * Everything it sets is an env.txt line, so the file, this menu and the in-game one (L+R+ZL+ZR) always agree. A choice
 * whose value is NULL removes the line (the port's default). HZ_LAUNCHER=0: no menu. It starts the game by itself after
 * HZ_LAUNCHER_SECONDS (10) when no button is pressed. The drawn one goes on as a loading picture (hz_loading.h) until the
 * game opens its window; HZ_LOADING=0: the text console shows the start instead, as after the text menu.
 *
 * HZ_OPT=<0|1|2>: the optimisations of the Switch 1 checkpoint 286, most of which are off unless asked for:
 * 0 = none, 1 = the CPU natives that check themselves, 2 = everything of its test profile that this port can use.
 * HZ_DRAW_THREADS=<0|1>: the Vulkan recording on a worker thread (engine/libs/video/vk_threaded_rec.h);
 * HZ_MAIN=<0|1|2>[c]: the main thread's functions rewritten by the PC port v0.7.0 (natives/main/switch/switch_rows.h);
 * c = each call also runs the game's version and is compared with it (slow; the table goes to stderr.log).
 * HZ_OPT's are applied under env.txt (a line there wins), in the constructor that reads it: a few are read before main(),
 * so a level changed in the menu is complete from the next start on. */
#include <hz_console.h>
#include <hz_crash.h>
#include <hz_lang.h>
#include <hz_launcher.h>
#include <hz_loading.h>
#include <hz_menu.h>
#include <hz_rumble.h>
#include <hz_storm.h>
#include <hz_ui.h>
#include <inf2_versao.h>
#include <switch.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ENV_FILE HZ_ENV_FILE

typedef struct { const char *key, *value; } hz_pair;
#include "hz_launcher_opt.inc"

typedef struct { const char *label, *value; } choice;
typedef struct {
    const char *label, *key;
    const choice *choices;
    int count, def;
    const char *hint;
    int dev;   /* only with HZ_DEV=1; else it is always at its default. Last in its section */
} item;

static const choice c_voice[] = {{"Do console", NULL}, {"Português (Brasil)", "brazilian"}, {"Inglês", "english"},
    {"Espanhol (latino)", "latino"}, {"Espanhol (Espanha)", "spanish"}, {"Francês", "french"}, {"Italiano", "italian"},
    {"Alemão", "german"}, {"Português (Portugal)", "portuguese"}, {"Japonês", "japanese"}};
static const choice c_cap[] = {{"30", "30"}, {"40", "40"}, {"60", "60"}, {"Sem limite", "0"}};
static const choice c_onoff[] = {{"Desligado", "0"}, {"Ligado", "1"}};
static const choice c_rumble[] = {{"Desligada", "0"}, {"Fraca", "50"}, {"Normal", "100"}, {"Forte", "150"}};
static const choice c_opt[] = {{"Desligadas", "0"}, {"Seguras", "1"}, {"Todas (padrão)", "2"}};
static const choice c_main[] = {{"Desligadas", "0"}, {"Seguras", "1"}, {"Todas (padrão)", "2"}};
static const choice c_draws[] = {{"1 núcleo (como antes)", "0"}, {"2 núcleos (padrão)", "1"}};
static const choice c_jobs[] = {{"3 núcleos (como antes)", "3"}, {"4 núcleos (padrão)", "4"}, {"5 núcleos (teste)", "5"}};
static const choice c_trim[] = {{"Desligado", "0"}, {"Ligado", "1"}};
static const choice c_peds[] = {{"100%", "1"}, {"75%", "0.75"}, {"50%", "0.5"}, {"25%", "0.25"}};
static const choice c_cars[] = {{"100%", "1"}, {"50%", "0.5"}, {"Sem carros", "0"}};
static const choice c_detail[] = {{"Nenhuma (padrão)", "0"}, {"Leve", "2"}, {"Média", "3"}, {"Alta", "5"}, {"Muito alta", "8"}};
static const choice c_shadow[] = {{"1 nível", "1"}, {"2 níveis", "2"}, {"Completas (padrão)", "-1"}};
static const choice c_scale[] = {{"540p (teste)", "0.75"}, {"720p", "1.0"}};
static const choice c_battery[] = {{"540p (padrão)", "1"}, {"A mesma", "0"}};
static const choice c_aa[] = {{"Desligada", "off"}, {"FXAA", "fxaa"}, {"SMAA", "smaa"}};
static const choice c_sharp[] = {{"Desligada", "0"}, {"Leve", "0.30"}, {"Forte", "0.60"}};
static const choice c_tex[] = {{"2048", "2048"}, {"4096 (padrão)", "4096"}};
static const choice c_hud[] = {{"Desligado", "desligado"}, {"Simples", "simples"}, {"Médio", "medio"}, {"Completo", "completo"}};
static const choice c_mode[] = {{"Desempenho", "desempenho"}, {"Avançado", "avancado"}};
/* Equilibrado and Qualidade (1080p) are not offered since 0.2.3: in both the GPU ran out of memory on the console (31/12/2026), which ended
 * one session and came 20 s before the console switched itself off in another. Their columns stay in s_modes for when that is solved. */
static const choice c_hz[] = {{"60 Hz", "60"}, {"120 Hz com VRR (padrão)", "120"}};
static const choice c_lang[] = {{"Automático", "auto"}, {"Português", "pt"}, {"English", "en"}, {"Русский", "ru"}, {"中文", "zh"}, {"Français", "fr"}, {"Español", "es"}};
#define C(x) x, (int)(sizeof x / sizeof x[0])

/* The picture modes, in the first section's row. A mode writes these keys, one column each, and moves the rows below that have one of
 * them; changing one of those by hand, here or in the game, leaves the modes ("Avançado"). The 0.1.3 configuration of 31/12/2026 is Desempenho. */
enum { FREE = -1, MODES = 3, CUSTOM = 1 };   /* CUSTOM: Avançado in c_mode */
static const struct { const char *key, *value[MODES]; } s_modes[] = {
    {"HZ_OPT",                 {"2",    "2",    "2"}},
    {"PS3RECOMP_FPS_CAP",      {"60",   "40",   "30"}},
    {"PS3RECOMP_RENDER_SCALE", {"1.0",  "1.5",  "1.5"}},
    {"HZ_BATTERY_540",         {"1",    "0",    "0"}},
    {"HZ_OUTPUT",              {"720",  "1080", "1080"}},
    {"HZ_SCREEN_HZ",           {"120",  "120",  "60"}},
    {"HZ_PED_DENSITY",         {"0.75", "0.75", "1"}},
    {"HZ_TRAFFIC",             {"0.5",  "0.5",  "1"}},
    {"PS3RECOMP_AA",           {"fxaa", "fxaa", "smaa"}},
    {"PS3RECOMP_SHARPEN",      {"0.30", "0.30", "0.30"}},
    {"PS3RECOMP_SOFT_SHADOWS", {"0",    "0",    "1"}},
    {"HZ_DETAIL_STEP",         {"0",    "0",    "0"}},
    {"HZ_DETAIL_SHADOWS",      {"-1",   "-1",   "-1"}},
    {"HZ_DETAIL_LOD",          {"0.95", "0.95", "-1"}},
    {"HZ_DETAIL_CULL",         {"0.10", "0.10", "0.04"}},
    {"HZ_CULL_NEAR",           {"30",   "30",   "30"}},
    {"HZ_SHADOW_SIZE_CULL",    {"0.10", "0.10", "0"}},
    {"HZ_FAR_PEOPLE",          {"sempre", "sempre", "leve"}},
    {"HZ_DETAIL_AUTO",         {"1",    "1",    "1"}},
    {"PS3RECOMP_LIGHT_DITHER", {"0",    "0",    "1"}},
};
enum { MODE_KEYS = sizeof s_modes / sizeof s_modes[0] };

/* To take an option away, delete its line. At most HZ_UI_TABS sections, each with a title line and an icon in hz_ui.c; a section
 * with more than HZ_UI_ROWS rows scrolls. */
static const item s_items[] = {
    {"GRÁFICOS", NULL, NULL, 0, 0, NULL},
    {"Modo gráfico", "HZ_MODE", C(c_mode), 0, NULL},
    {"Overlay", "HZ_FPS_HUD", C(c_hud), 3, "Simples: só fps. Médio: fps, tempo do quadro e tempo de jogo. Completo: tudo"},
    {"JOGO", NULL, NULL, 0, 0, NULL, 0},
    {"Idioma do menu", "HZ_LANG", C(c_lang), 0, "Automático segue o idioma do console. Vale para os menus do port"},
    {"Dublagem", "PS3_VOICE_LANG", C(c_voice), 0, "O idioma das vozes e das cutscenes"},
    {"Legendas e menus", "PS3_TEXT_LANG", C(c_voice), 0, "Pode ser diferente da dublagem"},
    {"Pular cutscenes com +", "PS3_MOVIE_SKIP", C(c_onoff), 1, "Segure + por um segundo durante um vídeo"},
    {"Vibração", "PS3_RUMBLE_STRENGTH", C(c_rumble), 2, "Força da vibração dos controles"},
    {"Som do menu", "HZ_MENU_SOUND", C(c_onoff), 1, "Chuva e trovões baixinhos aqui no menu inicial"},
    {"AVANÇADO", NULL, NULL, 0, 0, NULL},
    {"Limite de fps", "PS3RECOMP_FPS_CAP", C(c_cap), 2, "Mudar qualquer coisa nesta aba troca o modo gráfico para Avançado"},
    {"Resolução interna", "PS3RECOMP_RENDER_SCALE", C(c_scale), 1, "Menor = mais fps e menos nitidez"},
    {"Resolução na bateria", "HZ_BATTERY_540", C(c_battery), 0, "Sem fonte externa, o console segura a placa de vídeo. Vale para 720p"},
    {"Tela", "HZ_SCREEN_HZ", C(c_hz), 1, "Com VRR, a tela acompanha o fps do jogo. No dock, depende da sua TV"},
    {"Suavização", "PS3RECOMP_AA", C(c_aa), 1, "SMAA é melhor e um pouco mais pesada"},
    {"Nitidez", "PS3RECOMP_SHARPEN", C(c_sharp), 1, "Realça os contornos"},
    {"Sombras do sol", "HZ_DETAIL_SHADOWS", C(c_shadow), 2, "Completas deixam a luz no rosto do Cole certa, mas custam fps"},
    {"Redução de detalhes", "HZ_DETAIL_STEP", C(c_detail), 0, "Mais redução, mais fps e objetos mais simples ao longe"},
    {"Pedestres", "HZ_PED_DENSITY", C(c_peds), 1, "Menos gente na rua, mais fps"},
    {"Trânsito", "HZ_TRAFFIC", C(c_cars), 1, "Menos carros, mais fps"},
    {"Texturas na memória", "PS3RECOMP_ENG_TEXCACHE", C(c_tex), 1, "Mais RAM em uso, menos recarga de texturas"},
    {"Corte de triângulos", "PS3RECOMP_MESH_TRIM", C(c_trim), 0, "Ligado quebra o rosto do Cole ao longe", 1},
    {"Otimizações da 286", "HZ_OPT", C(c_opt), 2, "Se mudar, feche e abra o jogo de novo", 1},
    {"Funções refeitas (v0.7)", "HZ_MAIN", C(c_main), 2, "Alivia a tarefa principal", 1},
    {"Tarefa dos desenhos", "HZ_DRAW_THREADS", C(c_draws), 1, "Passa parte do preparo da imagem para um núcleo mais livre", 1},
    {"Tarefas auxiliares", "HZ_JOB_THREADS", C(c_jobs), 1, "Mais núcleos ajudando: a tarefa principal espera menos", 1},
};
enum { N = sizeof s_items / sizeof s_items[0], ROW_START = N, ROW_RESET, ROW_QUIT, ROWS };

/* ---- env.txt ------------------------------------------------------------------------------------------------- */
/* Rewrites `path`: the active KEY= line of each pair replaced (or dropped, value NULL), missing ones added at the end;
 * every other line stays. Written beside it, then renamed. 0 = the file is as it was. */
int hz_launcher_env_write(const char *path, const hz_pair *p, int n)
{
    char tmp[256], line[1024];
    unsigned char done[64] = {0};
    if (n > (int)sizeof done || snprintf(tmp, sizeof tmp, "%s.new", path) >= (int)sizeof tmp) return 0;
    FILE *out = fopen(tmp, "wb");
    if (!out) return 0;
    int ok = 1, newline = 1, keep = 1;
    FILE *in = fopen(path, "rb");
    while (in && fgets(line, sizeof line, in)) {
        const size_t len = strlen(line);
        if (newline) {   /* the start of a line; a longer one than the buffer goes on with the same verdict */
            keep = 1;
            for (int i = 0; i < n; ++i) {
                const size_t k = strlen(p[i].key);
                if (strncmp(line, p[i].key, k) || line[k] != '=') continue;
                keep = 0;
                if (!done[i] && p[i].value && fprintf(out, "%s=%s\n", p[i].key, p[i].value) < 0) ok = 0;
                done[i] = 1;
                break;
            }
        }
        newline = len && line[len - 1] == '\n';
        if (keep && fputs(line, out) < 0) ok = 0;
    }
    if (in) { if (ferror(in)) ok = 0; fclose(in); }
    if (!newline && keep) fputc('\n', out);
    for (int i = 0; i < n; ++i)
        if (!done[i] && p[i].value && fprintf(out, "%s=%s\n", p[i].key, p[i].value) < 0) ok = 0;
    if (fclose(out)) ok = 0;
    if (!ok) { remove(tmp); return 0; }
    remove(path);
    return rename(tmp, path) == 0;
}

int hz_dev(void)
{
    static int on = -1;   /* looked up once */
    if (on < 0) { const char *e = getenv("HZ_DEV"); on = e && *e ? !strcmp(e, "1") : !access("sdmc:/switch/infamous2-port/dev.txt", F_OK); }
    return on;
}
static int hidden(int i) { return s_items[i].dev && !hz_dev(); }
static int s_first_start = -1;   /* the file had no HZ_MAIN line: made by a build before that row */
void hz_launcher_early(void)
{
    const char *e = getenv("HZ_OPT");
    const int level = e && *e ? atoi(e) : 2;
    if (level >= 1) for (size_t i = 0; i < sizeof s_opt_safe / sizeof s_opt_safe[0]; ++i) setenv(s_opt_safe[i].key, s_opt_safe[i].value, 0);
    if (level >= 2) for (size_t i = 0; i < sizeof s_opt_all / sizeof s_opt_all[0]; ++i) setenv(s_opt_all[i].key, s_opt_all[i].value, 0);
    /* HZ_MAIN=1c and 2c run every rewritten function twice, to compare: far too slow to play, so the menu no longer has them
     * and a file that still does gets the plain level. HZ_MAIN_CHECK=1 keeps the check. */
    const char *m = getenv("HZ_MAIN");
    if (s_first_start < 0) s_first_start = !m;
    if (!m) { setenv("HZ_MAIN", "2", 1); m = "2"; }   /* all of them: 22 minutes with the check on, 0.0.18 on the console */
    if (m && m[0] && m[1] == 'c' && !getenv("HZ_MAIN_CHECK")) setenv("HZ_MAIN", (char[2]){m[0], 0}, 1);
    /* HZ_DRAW_THREADS: 1 = the driver's recording on a second thread. The backend's draw work there too (PS3RECOMP_VK_BT=1) turns
     * the GPU skinning off and the RSX thread skins every character itself: 11.7 fps, 54% of the thread in eg_vertex (0.0.17 on
     * the console), so it is not offered; a file that still says 2 gets 1. The present stays on the RSX thread: the meter's GPU time, LSFG and the exit are made for that. */
    setenv("HZ_DRAW_THREADS", "1", 0);   /* 39 fps against 37 in an average scene, 33 against 29 in a heavy one (0.0.19) */
    const char *d = getenv("HZ_DRAW_THREADS");
    if (d && *d) {
        const int draws = atoi(d);
        setenv("PS3RECOMP_VK_THREADED", draws >= 1 ? "1" : "0", 1);
        setenv("PS3RECOMP_VK_BT", "0", 1);
        setenv("PS3RECOMP_VK_PRESENT_ASYNC", "0", 1);
    }
    /* HZ_READY_LISTS: the draw lists job 204 left ready, used by the draw task when they match the guest's memory word for word
     * (rsx_job204_handoff.c), and with them the grouped sun shadows (PS3_SHADOW_LIST, level 2 of HZ_OPT). */
    setenv("HZ_READY_LISTS", "1", 0);
    setenv("PS3_RSX_JOB204_UNBOUND", atoi(getenv("HZ_READY_LISTS")) ? "1" : "0", 1);
    /* HZ_JOB_THREADS: the job runner's threads (wws_runner.c, level 2 of HZ_OPT). 3 was made for the Switch 1's three cores; in
     * the 0.1.2 profiles all three were busy together in 65% of the samples with about one of the six cores idle. */
    setenv("HZ_JOB_THREADS", "4", 0);
    const int jobs = atoi(getenv("HZ_JOB_THREADS"));
    if (jobs >= 3 && jobs <= 5) setenv("PS3_WWS_NATIVE_THREADS", (char[2]){(char)('0' + jobs), 0}, 1);
    {   /* until 0.1.4 the overlay's setting was a number */
        const char *h = getenv("HZ_FPS_HUD");
        static const char *const was[] = {"desligado", "simples", "completo"};
        if (h && h[0] >= '0' && h[0] <= '2' && !h[1]) setenv("HZ_FPS_HUD", was[h[0] - '0'], 1);
    }
    setenv("HZ_PROFILE_CHAINS", "1", 0);   /* the 60 s log's profile says which part of the game called what */
}

/* ---- the menu ------------------------------------------------------------------------------------------------- */
/* The stdout stream is a log file by now; descriptor 1 is still the console (hz_entry.c). */
static void out(const char *format, ...)
{
    char line[256];
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(line, sizeof line, format, args);
    va_end(args);
    if (n > 0) write(STDOUT_FILENO, line, (size_t)(n < (int)sizeof line ? n : (int)sizeof line - 1));
}

static int s_pick[N];             /* -1 = env.txt holds a value that is none of the choices: kept unless changed */
static char s_other[N][24];

static int same(const char *a, const char *b)
{
    char *ea, *eb;
    if (!strcmp(a, b)) return 1;
    const double x = strtod(a, &ea), y = strtod(b, &eb);
    return ea != a && eb != b && !*ea && !*eb && x == y;
}
static int row_of(const char *key)
{
    for (int i = 0; i < N; ++i) if (s_items[i].key && !strcmp(s_items[i].key, key)) return i;
    return -1;
}
static int s_apply;   /* env.txt has no mode yet (a new card, or a build before 0.1.5): it gets Desempenho, also when nobody touches the menu */
static int mode_now(void)   /* the column of s_modes, or FREE */
{
    const int m = s_pick[row_of("HZ_MODE")];
    return m == 0 ? 0 : FREE;
}
static void mode_rows(void)   /* the rows that have one of the mode's keys show what it writes */
{
    const int mode = mode_now();
    for (int k = 0; k < MODE_KEYS && mode != FREE; ++k) {
        const int i = row_of(s_modes[k].key);
        for (int c = 0; i >= 0 && c < s_items[i].count; ++c)
            if (s_items[i].choices[c].value && same(s_items[i].choices[c].value, s_modes[k].value[mode])) s_pick[i] = c;
    }
}
static int s_loaded;
static void load(void)
{
    s_loaded = 1;
    const int first = s_first_start > 0;   /* the triangle cut goes to its new default */
    if (!getenv("HZ_BATTERY_540")) setenv("HZ_BATTERY_540", "1", 1);   /* env.txt from before 0.1.7 */
    if (!getenv("PS3RECOMP_LIGHT_DITHER")) setenv("PS3RECOMP_LIGHT_DITHER", "0", 1);   /* ...and from before 0.2.2 */
    for (int i = 0; i < N; ++i) {
        const item *it = &s_items[i];
        const char *v = it->key ? getenv(it->key) : NULL;
        s_pick[i] = it->def;
        if (hidden(i) || !v || !*v || (first && it->key && !strcmp(it->key, "PS3RECOMP_MESH_TRIM"))) continue;
        s_pick[i] = -1;
        snprintf(s_other[i], sizeof s_other[i], "%s", v);
        for (int c = 0; c < it->count; ++c)
            if (it->choices[c].value && same(it->choices[c].value, v)) { s_pick[i] = c; break; }
    }
    const int m = row_of("HZ_MODE");
    const char *named = getenv("HZ_MODE"), *const other = getenv("HZ_MODE_OTHER");
    s_apply = !named || !*named;
    if (s_apply) { mode_rows(); return; }
    const char *const was = !strcmp(named, "avancado") && other ? other : named;
    if (!strcmp(was, "equilibrado") || !strcmp(was, "qualidade") || atof(getenv("PS3RECOMP_RENDER_SCALE") ? getenv("PS3RECOMP_RENDER_SCALE") : "1") > 1.01) {
        s_pick[m] = 0;   /* a file that asks for more than 720p: Desempenho, written down too */
        mode_rows();
        s_apply = 1;
        return;
    }
    if (s_pick[m] < 0) s_pick[m] = CUSTOM;
    const int mode = mode_now();
    /* HZ_MODES: which version of the modes wrote the file. One that did not say so (until 0.2.1) had Desempenho at 60 Hz: as it was
     * left by that mode, it follows the mode to what it is now. */
    const char *const made = getenv("HZ_MODES");
    if (mode == 0 && (!made || atoi(made) < 2)) {
        const char *const screen = getenv("HZ_SCREEN_HZ");
        if (screen && same(screen, "60")) { setenv("HZ_SCREEN_HZ", "120", 1); s_pick[row_of("HZ_SCREEN_HZ")] = 1; s_apply = 1; }
    }
    for (int k = 0; k < MODE_KEYS && mode != FREE; ++k) {   /* something was changed since, in the game's own menu or by hand in env.txt */
        const char *v = getenv(s_modes[k].key);
        if (!v || !same(s_modes[k].value[mode], v)) { s_pick[m] = CUSTOM; break; }
    }
}
static void changed(int row)   /* by hand: the mode's rows follow the mode, and the mode follows them */
{
    const int m = row_of("HZ_MODE");
    if (row == m) { mode_rows(); return; }
    for (int k = 0; k < MODE_KEYS; ++k)
        if (row == row_of(s_modes[k].key)) s_pick[m] = CUSTOM;
}
static int store(void)
{
    hz_pair p[N + MODE_KEYS + 2];
    int n = 0;
    p[n++] = (hz_pair){"HZ_MODES", "2"};
    p[n++] = (hz_pair){"HZ_MODE_OTHER", NULL};
    unsetenv("HZ_MODE_OTHER");
    for (int i = 0; i < N; ++i) {
        const item *it = &s_items[i];
        if (!it->key || s_pick[i] < 0) continue;
        const char *v = it->choices[s_pick[i]].value;
        if (v) setenv(it->key, v, 1); else unsetenv(it->key);
        p[n++] = (hz_pair){it->key, v};
    }
    const int mode = mode_now();
    for (int k = 0; k < MODE_KEYS && mode != FREE; ++k) {   /* what only the game's own menu shows */
        if (row_of(s_modes[k].key) >= 0) continue;
        p[n++] = (hz_pair){s_modes[k].key, s_modes[k].value[mode]};
        setenv(s_modes[k].key, s_modes[k].value[mode], 1);
    }
    hz_launcher_early();   /* the level just chosen, for this run too */
    return hz_launcher_env_write(ENV_FILE, p, n);
}
/* Equilibrado and Qualidade draw 1080p, which the handheld rates cannot: without external power this run, and only this run, has
 * Desempenho's settings. 1 = it was changed. After hz_launcher_run. */
int hz_launcher_on_battery(void)
{
    if (!s_loaded || mode_now() <= 0) return 0;
    for (int k = 0; k < MODE_KEYS; ++k) setenv(s_modes[k].key, s_modes[k].value[0], 1);
    hz_loading_note(hz_t("Sem carregador: abrindo no modo Desempenho"));
    fprintf(stderr, "[launcher] no external power: %s runs as desempenho this time\n", mode_now() == 1 ? "equilibrado" : "qualidade");
    return 1;
}
static const char *value_of(int i) { return s_pick[i] < 0 ? s_other[i] : s_items[i].choices[s_pick[i]].label; }
static const char *value_in(int lang, int i) { return s_pick[i] < 0 ? s_other[i] : hz_t_in(lang, value_of(i)); }
static const char *hint_of(int lang, int i)
{
    static const char *const modes[MODES] = {"Já vem pronto. É o mais leve e o mais testado", "1080p, 40 fps, com VRR. Sem carregador, abre em Desempenho",
        "1080p, 30 fps, a imagem mais bonita. Sem carregador, abre em Desempenho"};
    const int mode = mode_now();
    return hz_t_in(lang, i != row_of("HZ_MODE") ? s_items[i].hint : mode == FREE ? "O que você escolheu na aba Avançado ou no menu do jogo." : modes[mode]);
}
static void language(void)   /* the row's choice counts at once */
{
    const int i = row_of("HZ_LANG");
    static int was = -2;
    if (was == s_pick[i]) return;
    was = s_pick[i];
    hz_lang_set(was < 0 ? s_other[i] : c_lang[was].value);
}

/* ---- what a picture mode is, in words ---- */
/* The value a key will have when the game starts: its row's, else the mode's, else what env.txt holds ("" = the port's default). */
static const char *will_be(const char *key)
{
    const int i = row_of(key), mode = mode_now();
    if (i >= 0) return s_pick[i] < 0 ? s_other[i] : s_items[i].choices[s_pick[i]].value ? s_items[i].choices[s_pick[i]].value : "";
    for (int k = 0; k < MODE_KEYS && mode != FREE; ++k) if (!strcmp(s_modes[k].key, key)) return s_modes[k].value[mode];
    const char *e = getenv(key);
    return e ? e : "";
}
static double number_of(const char *key, double without) { const char *v = will_be(key); return *v ? atof(v) : without; }
static void about_mode(hz_ui_about *a)
{
    static const char *const best[MODES] = {"Melhor para jogar no dia a dia: a imagem mais fluida.",
        "Melhor para quem quer imagem nítida e movimento liso. Ainda em teste.", "Melhor para admirar a cidade, sem pressa. Ainda em teste."};
    const int mode = mode_now(), lines = (int)(number_of("PS3RECOMP_RENDER_SCALE", 1) * 720 + .5), shown = atoi(will_be("HZ_OUTPUT")) == 1080 ? 1080 : 720;
    const double cull = number_of("HZ_DETAIL_CULL", 0), far_ = number_of("HZ_DETAIL_LOD", -1), step = number_of("HZ_DETAIL_STEP", 0);
    const int people = (int)(number_of("HZ_PED_DENSITY", 1) * 100 + .5), cars = (int)(number_of("HZ_TRAFFIC", 1) * 100 + .5);
    const char *const cap = will_be("PS3RECOMP_FPS_CAP"), *const aa = will_be("PS3RECOMP_AA");
    memset(a, 0, sizeof *a);
    a->title = hz_t(mode == FREE ? "Seus ajustes" : c_mode[0].label);
    a->best = hz_t(mode == FREE ? "O que você escolheu na aba Avançado ou no menu do jogo." : best[mode]);
#define FACT(name_, ...) do { a->fact[a->count].name = hz_t(name_); snprintf(a->fact[a->count++].value, sizeof a->fact[0].value, __VA_ARGS__); } while (0)
    if (lines == 720 && shown == 720 && atoi(will_be("HZ_BATTERY_540"))) FACT("Resolução", "%s", hz_t("720p (540p na bateria)"));
    else if (mode > 0) FACT("Resolução", "%s", hz_t("1080p, com carregador"));
    else if (lines == shown) FACT("Resolução", hz_t("%dp"), lines);
    else FACT("Resolução", hz_t("%dp, na tela %sp"), lines, shown == 1080 ? "1080" : "720");
    FACT("Sombras", "%s", hz_t(atoi(will_be("HZ_DETAIL_SHADOWS")) >= 0 && *will_be("HZ_DETAIL_SHADOWS") ? "reduzidas" : atoi(will_be("PS3RECOMP_SOFT_SHADOWS")) > 0 ? "completas e suaves" : "completas"));
    if (atoi(cap) > 0) FACT("Quadros", hz_t("até %s fps"), cap); else FACT("Quadros", "%s", hz_t("sem limite"));
    FACT("Ao longe", "%s", hz_t(step > 0 ? "objetos mais simples" : cull >= .07 ? "objetos pequenos somem" : cull > 0 || far_ > 0 ? "quase tudo visível" : "detalhe total"));
    FACT("Tela", "%s", hz_t(atoi(will_be("HZ_SCREEN_HZ")) == 120 ? "120 Hz com VRR" : "60 Hz"));
    if (people == 100 && cars == 100) FACT("Pessoas e carros", "%s", hz_t("todos")); else FACT("Pessoas e carros", hz_t("%d%% e %d%%"), people, cars);
    if (!strcmp(aa, "off") || !*aa) FACT("Contornos", "%s", hz_t("sem suavização")); else FACT("Contornos", hz_t("suavizados (%s)"), !strcmp(aa, "smaa") ? "SMAA" : "FXAA");
    FACT("GPU", "%s", hz_t("docked com fonte externa"));
#undef FACT
    for (int i = 0; i < a->count; ++i) {
        const int w = hz_ui_small_width(a->fact[i].name) + 18;
        if (w > a->indent) a->indent = w;
    }
}

static void draw_text(int sel, int left, const char *note)
{
    char label[96], value[96], hint[256];   /* the console's letters have no accents, and are Latin only */
    const int lang = hz_lang() == HZ_RU || hz_lang() == HZ_ZH ? HZ_EN : hz_lang();
#define SAY(to, text) hz_ui_plain(to, sizeof to, hz_t_in(lang, text))
    SAY(label, "versão");
    out("\x1b[2;1H\x1b[36;1m   inFAMOUS 2 - Switch 2   %s " INF2_VERSAO "\x1b[0m\x1b[K\n\n", label);
    for (int i = 0; i < N; ++i) {
        const item *it = &s_items[i];
        if (hidden(i)) continue;
        SAY(label, it->label);
        if (!it->key) { out("\x1b[33;1m   %s\x1b[0m\x1b[K\n", label); continue; }
        hz_ui_plain(value, sizeof value, value_in(lang, i));
        out("%s   %s %-26s < %-20s >\x1b[0m\x1b[K\n", i == sel ? "\x1b[7m" : "", i == sel ? ">" : " ", label, value);
    }
    static const struct { int row; const char *what; } button[] = {{ROW_START, "INICIAR O JOGO"}, {ROW_RESET, "Restaurar o padrão"}, {ROW_QUIT, "Sair para o hbmenu"}};
    out("\x1b[K\n");
    for (int i = 0; i < 3; ++i) {
        SAY(label, button[i].what);
        out("%s   %s %s\x1b[0m\x1b[K\n", sel == button[i].row ? "\x1b[7m" : "", sel == button[i].row ? ">" : " ", label);
    }
    hz_ui_plain(hint, sizeof hint, note ? hz_t_in(lang, note) : sel < N ? hint_of(lang, sel) : "");
    out("\x1b[K\n   %s\x1b[K\n\x1b[K\n", hint);
    SAY(hint, "Cima/Baixo: escolher   Esquerda/Direita: mudar   L/R: abas   A: confirmar   +: iniciar");
    out("   %s\x1b[K\n", hint);
    if (left > 0) {
        snprintf(value, sizeof value, hz_t_in(lang, "começa sozinho em %d s"), left);
        hz_ui_plain(label, sizeof label, value);
        SAY(hint, "Aperte qualquer botão para ficar aqui.");
        out("   %s. %s\x1b[K\n", label, hint);
    } else out("\x1b[K\n");
#undef SAY
}
/* ---- the touch screen ---- */
/* 1280x720, like the picture. The range belongs to the game hbmenu took the place of (a Switch 2 one may have asked for
 * 1920x1080), so it is asked for here; when the system refuses, a finger past 1280x720 gives the larger one away. */
static int s_touch_big;
static void touch_open(void)
{
    const u64 user = appletGetAppletResourceUserId();
    const struct { s32 w, h; u64 user; } range = {HZ_UI_W, HZ_UI_H, user};
    const Result size = serviceDispatchIn(hidGetServiceSession(), 1004, range, .in_send_pid = true);   /* SetTouchScreenOutputRanges */
    const Result on = serviceDispatchIn(hidGetServiceSession(), 11, user, .in_send_pid = true);   /* hidInitializeTouchScreen, which aborts when refused */
    s_touch_big = 0;
    fprintf(stderr, "[launcher] touch screen: range 0x%x, on 0x%x\n", (unsigned)size, (unsigned)on);
}
static int finger_at(int *x, int *y)   /* 1 = one is down, there; else x and y stay */
{
    HidTouchScreenState t = {0};
    if (!hidGetTouchScreenStates(&t, 1) || t.count < 1) return 0;
    *x = (int)t.touches[0].x; *y = (int)t.touches[0].y;
    if (*x >= HZ_UI_W || *y >= HZ_UI_H) s_touch_big = 1;
    if (s_touch_big) { *x = *x * 2 / 3; *y = *y * 2 / 3; }
    return 1;
}
static int s_shown_tab;            /* the section on the screen: the one the cursor is in or was in last */
static int s_head, s_shown_rows;   /* the rows on the screen: the first one's place in s_items, and how many */
static int s_top;                  /* how many of the section's rows are above them */
static int first_of(int tab)       /* the first row of a section */
{
    for (int i = 0; i < N; ++i) if (!s_items[i].key && !tab--) return i + 1 < N ? i + 1 : i;
    return ROW_START;
}

static int next_tab(int sel, int by)   /* L and R: the first row of the section before or after, around the ends */
{
    int tabs = 0, here = -1;
    for (int i = 0; i < N; ++i) if (!s_items[i].key) { ++tabs; if (i <= sel && sel < N) here = tabs - 1; }
    if (here < 0) here = s_shown_tab;   /* on a button: from the section shown */
    return first_of(s_shown_tab = (here + tabs + by) % tabs);
}

/* A finger moved over the rows by `rows` since it came down, when `top` rows were above: the row the cursor is on now. */
static int drag_to(int sel, int top, int rows)
{
    const int first = first_of(s_shown_tab);
    int total = 0;
    while (first + total < N && s_items[first + total].key && !hidden(first + total)) ++total;
    s_top = top + rows > total - HZ_UI_ROWS ? total - HZ_UI_ROWS : top + rows;
    if (s_top < 0) s_top = 0;
    const int low = first + s_top, high = low + HZ_UI_ROWS - 1;
    return sel < low ? low : sel > high ? high : sel;
}
static int sound_wanted(void)
{
    for (int i = 0; i < N; ++i) if (s_items[i].key && !strcmp(s_items[i].key, "HZ_MENU_SOUND")) return s_pick[i] != 0;
    return 0;
}

/* The same, drawn: one section at a time, the one the cursor is in or was in last. 0 = the screen cannot be drawn on. */
static int draw_picture(int sel, int left, float left_part, const char *note, unsigned ms)
{
    static const char *const about[] = {"Abre o jogo com as opções escolhidas",
        "Volta todas as opções ao padrão do port", "Volta ao hbmenu sem abrir o jogo"};
    uint32_t stride, *pixels = hz_console_pixels(&stride);
    if (!pixels) return 0;
    hz_ui_view v = {.version = INF2_VERSAO, .row = -1, .action = sel >= N ? sel - N : HZ_UI_NONE, .left = left, .left_part = left_part,
                    .ms = ms, .notice = note != NULL, .hint = note ? hz_t(note) : sel < N ? hint_of(hz_lang(), sel) : hz_t(about[sel - N])};
    int tab = -1, head = 0;
    for (int i = 0; i <= sel && i < N; ++i) if (!s_items[i].key) ++tab;
    if (sel < N) s_shown_tab = tab;
    v.tab = s_shown_tab;
    tab = -1;
    for (int i = 0; i < N; ++i)
        if (!s_items[i].key && ++tab < HZ_UI_TABS) { v.tabs[tab] = hz_t(s_items[i].label); if (tab == s_shown_tab) head = i + 1; }
    static int tab_was;
    if (tab_was != s_shown_tab) { tab_was = s_shown_tab; s_top = 0; }
    while (head + v.total < N && s_items[head + v.total].key && !hidden(head + v.total)) ++v.total;
    if (sel < N && s_top > sel - head) s_top = sel - head;
    if (sel < N && s_top < sel - head - HZ_UI_ROWS + 1) s_top = sel - head - HZ_UI_ROWS + 1;
    v.top = s_top;
    head += s_top;
    for (int i = head; i < N && s_items[i].key && !hidden(i) && v.nrows < HZ_UI_ROWS; ++i) {
        if (i == sel) v.row = v.nrows;
        v.rows[v.nrows++] = (hz_ui_row){hz_t(s_items[i].label), value_in(hz_lang(), i), s_items[i].count, s_pick[i]};
    }
    s_head = head; s_shown_rows = v.nrows;
    if (!s_shown_tab) about_mode(&v.about);   /* the pictures' section, the first: its few rows leave room */
    hz_ui_draw(pixels, stride, &v);
    return 1;
}

/* The storm in the hands, as strong as the game's vibration is set and never more than a murmur (0, 0 = still). */
static void hands(float roll, float tick)
{
    const int strength = s_pick[row_of("PS3_RUMBLE_STRENGTH")];   /* 0 = off */
    const float by = !strength ? 0 : strength < 0 ? 1 : .5f + .25f * (float)strength;
    hz_rumble_feel(roll * by, 62.0f, tick * by, 180.0f);
}
/* Bolts strike the start button and the menu dissolves behind them, with their thunder: 0.56 s. 0 = the screen cannot be drawn on. */
static int strike(int sel, const char *note, unsigned ms)
{
    const char *e = getenv("HZ_LOADING");
    if (e && !strcmp(e, "0")) return 0;
    uint32_t stride, *pixels;
    if (!draw_picture(sel, 0, 0, note, ms) || !(pixels = hz_console_pixels(&stride))) return 0;
    hz_ui_hold(pixels, stride);
    hz_storm_sound_volley();
    hz_loading_start(ms);
    for (unsigned since; (since = hz_loading_since()) < HZ_STORM_VOLLEY_MS;) {
        float roll, tick;
        hz_storm_volley_touch(since, &roll, &tick);
        hands(roll, tick);
        if (!hz_loading_draw()) return 0;
        consoleUpdate(NULL);
        svcSleepThread(5000000ll);
    }
    return 1;
}

int hz_launcher_run(int wait)
{
    const char *e = getenv("HZ_LAUNCHER");
    if (!wait && e && !strcmp(e, "0")) return 1;
    int picture = !(e && !strcmp(e, "text")) && hz_ui_open();
    e = getenv("HZ_LAUNCHER_SECONDS");
    int seconds = wait ? 0 : e && *e ? atoi(e) : 10;
    PadState pad;
    padInitializeAny(&pad);
    load();
    language();
    if (picture) touch_open();
    if (picture && hz_crash_found()) hz_crash_notice(&pad, finger_at);   /* the last session did not end well: said once */
    int tx = 0, ty = 0, finger_was = 0, first_touch = 1;
    hz_ui_hit on = {0};   /* what the finger came down on */
    int down_y = 0, down_top = 0, dragged = 0;
    int sel = ROW_START, touched = seconds <= 0, start = 0, armed = 0, quit = 0, left_was = -1, sound = 0;
    const char *note = NULL;
    const u64 begin = armGetSystemTick(), freq = armGetSystemTickFreq();
    u64 repeat_at = 0, drawn_at = 0;
    const u64 up = HidNpadButton_AnyUp, down = HidNpadButton_AnyDown, l = HidNpadButton_AnyLeft, r = HidNpadButton_AnyRight;
    out("\x1b[2J");
    while (!start && !quit && appletMainLoop()) {
        padUpdate(&pad);
        u64 pressed = padGetButtonsDown(&pad);
        const u64 held = padGetButtons(&pad), now = armGetSystemTick();
        const int finger = picture && finger_at(&tx, &ty);
        int tap = 0, step_by = 0;   /* tap: A, by finger */
        if (!armed) { armed = !held && !finger; pressed = 0; }   /* the button (or finger) that launched the port is let go first */
        else if (finger != finger_was) {   /* down: chooses what is under it; up, still there: does it */
            const hz_ui_hit at = hz_ui_find(tx, ty, s_shown_rows);
            finger_was = finger;
            touched = 1;
            if (finger) {
                if (first_touch) { first_touch = 0; fprintf(stderr, "[launcher] first touch at %d, %d%s\n", tx, ty, s_touch_big ? " (from 1920x1080)" : ""); }
                on = at; note = NULL; down_y = ty; down_top = s_top; dragged = 0;
                if (at.kind == HZ_UI_HIT_TAB) sel = first_of(at.index);
                else if (at.kind == HZ_UI_HIT_ROW) sel = s_head + at.index;
                else if (at.kind == HZ_UI_HIT_ACTION) sel = N + at.index;
            } else if (!dragged && at.kind == on.kind && at.index == on.index && at.side == on.side) {
                if (at.kind == HZ_UI_HIT_ROW) step_by = at.side;
                else if (at.kind == HZ_UI_HIT_ACTION) tap = 1;
            }
            left_was = -1;   /* drawn at once */
        } else if (finger && on.kind == HZ_UI_HIT_ROW && sel < N) {   /* held and moved: the rows go with it */
            const int rows = (down_y - ty) / (HZ_UI_ROW_H * 2 / 3), top_was = s_top;
            if (rows || dragged) { dragged = 1; sel = drag_to(sel, down_top, rows); }
            if (s_top != top_was) left_was = -1;
        }
        if (pressed) { touched = 1; note = NULL; repeat_at = now + freq * 2 / 5; }
        else if (armed && (held & (up | down | l | r)) && now >= repeat_at) { pressed = held & (up | down | l | r); repeat_at = now + freq / 10; }
        if (pressed & (up | down)) {
            const int step = pressed & up ? ROWS - 1 : 1;
            do sel = (sel + step) % ROWS; while (sel < N && (!s_items[sel].key || hidden(sel)));
        }
        if (tap) pressed |= HidNpadButton_A;
        if (pressed & (l | r | HidNpadButton_A)) step_by = pressed & l ? -1 : 1;
        if (pressed & (HidNpadButton_L | HidNpadButton_R)) sel = next_tab(sel, pressed & HidNpadButton_L ? -1 : 1);
        else if (sel < N && step_by) {
            const int n = s_items[sel].count;
            s_pick[sel] = s_pick[sel] < 0 ? s_items[sel].def : (s_pick[sel] + n + step_by) % n;
            changed(sel);
        } else if (sel == ROW_RESET && (pressed & HidNpadButton_A)) {
            for (int i = 0; i < N; ++i) s_pick[i] = s_items[i].def;
            mode_rows();
            note = "Tudo no padrão. Escolha INICIAR para gravar.";
        } else if (sel == ROW_QUIT && (pressed & HidNpadButton_A)) quit = 1;
        else if (sel == ROW_START && (pressed & HidNpadButton_A)) start = 1;
        if (pressed & HidNpadButton_Plus) start = 1;
        const int left = touched ? 0 : seconds - (int)((now - begin) / freq);
        if (!touched && left <= 0) start = 1;
        language();
        if (sound != (picture && sound_wanted())) {   /* the storm's sound, with its picture */
            sound = !sound;
            if (sound) hz_storm_sound_on((unsigned)((now - begin) / (freq / 1000))); else hz_storm_sound_off();
        }
        if (picture) {
            float roll = 0, tick = 0;
            if (sound) hz_storm_touch((unsigned)((now - begin) / (freq / 1000)), &roll, &tick);
            hands(roll, tick);
        }
        if (picture) {   /* at once when something changed, else 30 times a second */
            if (!pressed && left == left_was && now - drawn_at < freq / 30) { svcSleepThread(5000000ll); continue; }
            left_was = left; drawn_at = now;
            const float part = touched ? 0 : 1 - (float)(now - begin) / ((float)freq * (float)seconds);
            if (!draw_picture(sel, left, part, note, (unsigned)((now - begin) / (freq / 1000)))) { picture = 0; hz_ui_close(); out("\x1b[2J"); }
        }
        if (!picture) draw_text(sel, left, note);
        consoleUpdate(NULL);
    }
    const int loading = picture && start && !quit && strike(sel, note, (unsigned)((armGetSystemTick() - begin) / (freq / 1000)));
    hz_storm_sound_off();   /* it fades out while the rest is put away */
    hands(0, 0);
    if (!loading) { hz_loading_end(); hz_ui_close(); }
    if (!start || quit) { hz_storm_sound_close(); return 0; }   /* "Sair", or HOME > Close while the menu was open */
    if (!loading) out("\x1b[2J\x1b[1;1H");
    if ((touched || s_apply) && seconds > 0) {
        const int ok = store();
        fprintf(stderr, "[launcher] settings %s\n", ok ? "saved to env.txt" : "NOT saved (env.txt cannot be written)");
        static const char failed[] = "Não consegui gravar: as escolhas valem só para esta vez";
        if (!ok) {   /* on the text screen too, which has only Latin letters */
            char plain[128];
            hz_ui_plain(plain, sizeof plain - 1, hz_t_in(hz_lang() == HZ_RU || hz_lang() == HZ_ZH ? HZ_EN : hz_lang(), failed));
            strcat(plain, "\n");
            if (!hz_loading_hold(plain, strlen(plain))) out("%s", plain);
        }
        if (!ok) hz_loading_note(hz_t(failed));
    } else if (touched || s_apply) store();
    for (int i = 0; i < N; ++i)
        if (s_items[i].key) { const char *v = getenv(s_items[i].key); fprintf(stderr, "[launcher] %s=%s\n", s_items[i].key, v ? v : "(default)"); }
    if (!loading) consoleUpdate(NULL);
    hz_storm_sound_close();   /* the game opens the same device later */
    return 1;
}
