/* What was wrong with the last session (hz_crash.h). The verdict says only what the logs show. HOME > Close ends in the normal way
 * (hz_quit_title) also when the game stands still or has stopped on an error, so a diary with its end is looked at too.
 * What was told is marked, so that it is told once: the diary's name gets "-queda", and logs/visto.txt keeps what fault.log.prev
 * was (that file stays until a newer error takes its place). The report's text is Portuguese and holds no name, account, serial
 * number or path but the port's own. */
#include <hz_console.h>
#include <hz_crash.h>
#include <hz_diary.h>
#include <hz_menu.h>
#include <hz_qr.h>
#include <hz_ui.h>
#include <inf2_versao.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

const char *hz_t(const char *pt) __attribute__((weak));   /* hz_lang.c: the text in the console's language */
#define T(pt) (hz_t ? hz_t(pt) : (pt))
typedef struct { const char *key, *value; } hz_pair;
int hz_launcher_env_write(const char *path, const hz_pair *p, int n);

enum { PART = 64 * 1024, ROWS = 1200, KEEP = 10, STILL_CLOSED_S = 20, STILL_CUT_S = 15, DARK_CLOSED_S = 60, DARK_CUT_S = 30, HOT_C = 84, LOW_MB = 150, LAST_S = 60 };
#define EMPTY_PCT 3.0
enum { C_T, C_FPS, C_WORST, C_GPU, C_HEAT, C_BATTERY, C_FALLS, C_FREE, C_DOCK, C_D, COLUMNS };
static const char *const s_column[COLUMNS] = {"t_s", "fps", "ms_pior", "gpu_pct", "temp_c", "bateria", "caindo", "ram_livre_mb", "dock", "fonte"};
typedef struct { double v[COLUMNS]; } row;      /* -1 = the diary has no such column, or nothing in it */

static struct {
    int verdict, saved;
    char played[16], file[64], url[900];
} s_last;
static const char *const s_code[] = {"", "crash", "no picture", "froze", "battery empty", "too hot", "memory full", "no normal end"};
static const char *const s_says[] = {"", "O jogo deu um erro grave e parou.", "O jogo abriu, mas a imagem não apareceu.", "A imagem congelou e não voltou.",
    "O jogo fechou com a bateria quase no fim.", "O jogo fechou com o console muito quente.", "O jogo fechou com a memória quase cheia.",
    "O jogo fechou de um jeito fora do normal."};

/* ---- reading ---- */
static void path_of(char *out, size_t size, const char *file) { snprintf(out, size, HZ_DIARY_DIR "/%s", file); }
/* At most `most` bytes of a file from its start or up to its end; from the end it begins with a whole line. `to` holds most + 1. */
static size_t part(const char *file, long most, int end, char *to)
{
    char path[160];
    path_of(path, sizeof path, file);
    to[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f), from = end && size > most ? size - most : 0;
    size_t n = 0;
    if (size > 0 && !fseek(f, from, SEEK_SET)) n = fread(to, 1, (size_t)(size - from < most ? size - from : most), f);
    fclose(f);
    if (from) {
        const char *line = memchr(to, '\n', n);
        if (line) { n -= (size_t)(line + 1 - to); memmove(to, line + 1, n); }
    }
    for (size_t i = 0; i < n; ++i) if (!to[i]) to[i] = ' ';   /* a cut write can leave zeros */
    to[n] = 0;
    return n;
}
static uint64_t mark_of(const char *file)   /* a file's size and contents as one number, 0 = none or empty */
{
    static char text[PART + 1];
    char path[160];
    struct stat st;
    path_of(path, sizeof path, file);
    if (stat(path, &st) || st.st_size <= 0) return 0;
    uint64_t h = 1469598103934665603ull ^ (uint64_t)st.st_size;
    const size_t n = part(file, PART, 1, text);
    for (size_t i = 0; i < n; ++i) h = (h ^ (unsigned char)text[i]) * 1099511628211ull;
    return h ? h : 1;
}
/* 1 = fault.log.prev is another one than at the start before this. With nothing to compare it with it may be an old one: 0. */
static int new_fault(void)
{
    char text[64] = "", path[160];
    unsigned long long was = 0;
    const uint64_t now = mark_of("fault.log.prev");
    const int known = part("visto.txt", 40, 0, text) && sscanf(text, "erro %llx", &was) == 1;
    if (known && was == now) return 0;
    path_of(path, sizeof path, "visto.txt");
    FILE *f = fopen(path, known ? "r+b" : "wb");   /* over the old one: that needs no free space */
    if (f) { fprintf(f, "erro %016llx\n", (unsigned long long)now); fclose(f); }
    return known && now;
}
static int split(char *line, char **field, int max)   /* at the tabs; an empty field counts */
{
    int n = 0;
    for (char *p = line; p && n < max;) { field[n++] = p; p = strchr(p, '\t'); if (p) *p++ = 0; }
    return n;
}
static int rows(char *text, int *at, row *to, int max)   /* the lines of numbers; at[]: where each column is (from the line of names) */
{
    int n = 0;
    char *field[48];
    for (char *line = text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (!next) break;   /* a line without its end was being written */
        *next++ = 0;
        if (*line == '#' || !*line) continue;
        const int have = split(line, field, 48);
        if (!strcmp(field[0], "t_s")) {
            for (int c = 0; c < COLUMNS; ++c) { at[c] = -1; for (int i = 0; i < have; ++i) if (!strcmp(field[i], s_column[c])) at[c] = i; }
            continue;
        }
        if (at[C_T] < 0 || at[C_FPS] < 0 || have <= at[C_FPS] || *field[0] < '0' || *field[0] > '9') continue;
        if (n == max) { memmove(to, to + max / 4, (size_t)(max - max / 4) * sizeof *to); n = max - max / 4; }
        for (int c = 0; c < COLUMNS; ++c) to[n].v[c] = at[c] >= 0 && at[c] < have && *field[at[c]] ? atof(field[at[c]]) : -1;
        ++n;
    }
    return n;
}
static const char *line_with(const char *text, const char *with, char *out, size_t size)   /* what follows `with` at the start of a line; "" = none */
{
    out[0] = 0;
    const size_t k = strlen(with);
    for (const char *p = text; p && *p; p = strchr(p, '\n'), p = p ? p + 1 : p)
        if (!strncmp(p, with, k)) { snprintf(out, size, "%.*s", (int)strcspn(p + k, "\r\n"), p + k); break; }
    return out;
}
static void clock_of(char *out, size_t size, double s)
{
    const unsigned t = s > 0 && s < 1e8 ? (unsigned)s : 0;
    snprintf(out, size, "%u:%02u:%02u", t / 3600, t / 60 % 60, t % 60);
}

/* ---- the report on GitHub ---- */
static void add_url(char *out, size_t size, const char *format, ...) __attribute__((format(printf, 3, 4)));
static void add_url(char *out, size_t size, const char *format, ...)
{
    char text[400];
    va_list ap;
    va_start(ap, format);
    vsnprintf(text, sizeof text, format, ap);
    va_end(ap);
    size_t n = strlen(out);
    for (const unsigned char *p = (const unsigned char *)text; *p && n + 4 < size; ++p) {
        if ((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || strchr("-_.:/", *p)) out[n++] = (char)*p;
        else if (*p == ' ') out[n++] = '+';
        else n += (size_t)snprintf(out + n, size - n, "%%%02X", *p);
    }
    out[n] = 0;
}

/* ---- the verdict ---- */
typedef struct {
    char version[24], build[48], system[24], mode[24], error[200];
    int ended, no_gpu, fault, still_s, n;
    double played;
    int pictures;   /* at least one second had a new picture */
    row last;
} session;
static int judge(const session *s)
{
    if (s->fault) return HZ_CRASH_FAULT;
    if (!s->pictures && (s->no_gpu || s->played >= (s->ended ? DARK_CLOSED_S : DARK_CUT_S))) return HZ_CRASH_BLACK;
    if (s->pictures && s->still_s >= (s->ended ? STILL_CLOSED_S : STILL_CUT_S)) return HZ_CRASH_FROZE;
    if (s->ended) return HZ_CRASH_NONE;
    if (s->n && s->last.v[C_BATTERY] > 0 && s->last.v[C_BATTERY] <= EMPTY_PCT && s->last.v[C_FALLS] != 0) return HZ_CRASH_BATTERY;
    if (s->n && s->last.v[C_HEAT] >= HOT_C) return HZ_CRASH_HEAT;
    if (s->n && s->last.v[C_FREE] > 0 && s->last.v[C_FREE] < LOW_MB) return HZ_CRASH_MEMORY;
    return HZ_CRASH_OTHER;
}
/* The first line of the last error in fault.log.prev, as hz_entry.c writes it. */
static void read_fault(char *text, char *out, size_t size)
{
    char *last = NULL;
    for (char *p = text; (p = strstr(p, "*** ")); p += 4) if (!strncmp(p, "*** FAULT", 9) || !strncmp(p, "*** ABORT", 9)) last = p;
    if (!last) { snprintf(out, size, "erro sem detalhes"); return; }
    unsigned type = 0;
    unsigned long long pc = 0, base = 0;
    const char *b = strstr(last, "code base ref ");
    if (b) sscanf(b, "code base ref %llx", &base);
    if (sscanf(last, "*** FAULT type 0x%x pc %llx", &type, &pc) == 2) {
        static const struct { unsigned type; const char *what; } names[] = {{0x100, "instrucao em endereco invalido"}, {0x101, "acesso a memoria invalido"},
            {0x102, "endereco de codigo desalinhado"}, {0x103, "pilha desalinhada"}, {0x104, "instrucao proibida"}, {0x106, "erro do sistema"}, {0x301, "chamada invalida"}};
        const char *what = "outro";
        for (unsigned i = 0; i < sizeof names / sizeof names[0]; ++i) if (names[i].type == type) what = names[i].what;
        snprintf(out, size, "tipo 0x%x (%s), codigo %c0x%llx", type, what, pc >= base ? '+' : '-', pc >= base ? pc - base : base - pc);
    } else if (sscanf(last, "*** ABORT lr %llx", &pc) == 1) snprintf(out, size, "abort(), codigo %c0x%llx", pc >= base ? '+' : '-', pc >= base ? pc - base : base - pc);
    else snprintf(out, size, "erro sem detalhes");
}
static void in_words(FILE *f, const row *r, int n)   /* the last minute, ten seconds a line */
{
    const double end = r[n - 1].v[C_T];
    for (int i = 0; i < n;) {
        if (end - r[i].v[C_T] >= LAST_S) { ++i; continue; }
        const int slot = (int)((end - r[i].v[C_T]) / 10);
        double fps = 0, worst = 0;
        int k = 0;
        for (; i < n && (int)((end - r[i].v[C_T]) / 10) == slot; ++i, ++k) { fps += r[i].v[C_FPS]; if (r[i].v[C_WORST] > worst) worst = r[i].v[C_WORST]; }
        const row *l = &r[i - 1];
        fprintf(f, "  de %2d a %2d s antes do fim: %.0f fps, quadro mais lento %.0f ms", slot * 10 + 10, slot * 10, fps / k, worst);
        if (l->v[C_GPU] >= 0) fprintf(f, ", placa de video %.0f%%", l->v[C_GPU]);
        if (l->v[C_FREE] > 0) fprintf(f, ", %.0f MB livres", l->v[C_FREE]);
        if (l->v[C_HEAT] > 0) fprintf(f, ", %.0f C", l->v[C_HEAT]);
        if (l->v[C_BATTERY] > 0) fprintf(f, ", bateria %.1f%%", l->v[C_BATTERY]);
        fputc('\n', f);
    }
}
static int write_report(const session *s, const char *diary, const char *head, const row *r, char *text)
{
    enum { LAST = 256 * 1024 };
    char path[160];
    path_of(path, sizeof path, s_last.file);
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    char line[160];
    fprintf(f, "inFAMOUS 2 no Switch 2: o que aconteceu na ultima partida\n\nconclusao: %s\n", s_says[s_last.verdict]);
    if (s->error[0]) fprintf(f, "erro: %s\n", s->error);
    if (s->no_gpu) fprintf(f, "sinal: a placa de video recusou a abertura\n");
    if (s->still_s >= 5) fprintf(f, "sinal: nenhum quadro novo nos ultimos %d s\n", s->still_s);
    if (s->n && s->last.v[C_BATTERY] > 0 && s->last.v[C_BATTERY] <= EMPTY_PCT) fprintf(f, "sinal: bateria em %.1f%%\n", s->last.v[C_BATTERY]);
    if (s->n && s->last.v[C_HEAT] >= HOT_C) fprintf(f, "sinal: console a %.0f C\n", s->last.v[C_HEAT]);
    if (s->n && s->last.v[C_FREE] > 0 && s->last.v[C_FREE] < LOW_MB) fprintf(f, "sinal: so %.0f MB de memoria livres\n", s->last.v[C_FREE]);
    fprintf(f, "fim: %s\ntempo de jogo: %s\nversao: %s (%s)\nsistema: %s\n", s->ended ? "o programa fechou pelo caminho normal (menu ou HOME)" : "sem o fim normal: travou, fechou sozinho ou o console desligou",
            s_last.played, s->version[0] ? s->version : "?", s->build[0] ? s->build : "?", s->system[0] ? s->system : "?");
    fprintf(f, "\n== AJUSTES PRINCIPAIS\n");
    static const char *const keys[] = {"HZ_MODE", "HZ_MODE_OTHER", "HZ_DEV", "PS3RECOMP_FPS_CAP", "PS3RECOMP_RENDER_SCALE", "HZ_OUTPUT", "HZ_SCREEN_HZ", "HZ_BATTERY_540", "HZ_OPT", "HZ_MAIN",
        "HZ_DRAW_THREADS", "HZ_JOB_THREADS", "HZ_FAR_PEOPLE", "HZ_DETAIL_CULL", "HZ_CULL_NEAR", "HZ_SHADOW_SIZE_CULL", "HZ_DETAIL_SHADOWS", "HZ_PED_DENSITY", "HZ_TRAFFIC", "PS3RECOMP_AA", "PS3RECOMP_ENG_TEXCACHE"};
    for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; ++i) {
        char with[64], value[64];
        snprintf(with, sizeof with, "#a\t%s=", keys[i]);
        if (*line_with(head, with, value, sizeof value)) fprintf(f, "  %s=%s\n", keys[i], value);
    }
    fprintf(f, "\n== ULTIMO MINUTO\n");
    if (s->n) {
        in_words(f, r, s->n);
        fprintf(f, "  no fim: %s, fonte externa %s\n", s->last.v[C_DOCK] > 0 ? "no dock" : "portatil", s->last.v[C_D] > 0 ? "ligado" : "desligado");
    } else fprintf(f, "  (o diario nao tem nenhum segundo gravado)\n");
    if (diary && part(diary, PART, 1, text)) {
        fprintf(f, "\n== O QUE ACONTECEU (os ultimos avisos do diario)\n");
        const char *event[20];
        int n = 0;
        for (const char *p = text; p; p = strchr(p, '\n'), p = p ? p + 1 : p) if (!strncmp(p, "#e\t", 3)) event[n++ % 20] = p + 3;
        for (int i = n > 20 ? n - 20 : 0; i < n; ++i) { snprintf(line, sizeof line, "%.*s", (int)strcspn(event[i % 20], "\n"), event[i % 20]); fprintf(f, "  %s\n", line); }
        if (!n) fprintf(f, "  (nenhum)\n");
    }
    const struct { const char *file, *what; long most; } parts[] = {{s->fault ? "fault.log.prev" : NULL, "ERRO GRAVE (fault.log.prev)", 64 * 1024}, {diary, "FIM DO DIARIO", 24 * 1024},
        {"stderr.log.prev", "FIM DO REGISTRO (stderr.log.prev)", LAST}, {"saida.txt", "SAIDA (saida.txt)", 8 * 1024}};
    for (unsigned i = 0; i < sizeof parts / sizeof parts[0]; ++i) {
        if (!parts[i].file) continue;
        const size_t got = part(parts[i].file, parts[i].most, 1, text);
        fprintf(f, "\n==== %s\n", parts[i].what);
        if (got) fwrite(text, 1, got, f); else fputs("(vazio)\n", f);
    }
    const int bad = ferror(f);
    if (fclose(f) || bad) { remove(path); return 0; }   /* the card is full: half a file would mislead */
    return 1;
}

void hz_crash_look(void)
{
    enum { ROOM = 256 * 1024 + 1 };
    static int looked;
    if (looked) return;
    looked = 1;
    int fault = new_fault();
    char (*name)[64] = calloc(256, sizeof *name), *head = malloc(PART + 1), *text = malloc(ROOM);
    row *r = malloc(ROWS * sizeof *r);
    if (!name || !head || !text || !r) goto done;
    if (fault) { part("fault.log.prev", PART, 1, text); fault = strstr(text, "*** FAULT") || strstr(text, "*** ABORT"); }
    const int found = hz_diary_files("partida-", name, 256);
    const char *diary = found ? name[found - 1] : NULL;
    if (diary && strstr(diary, "-queda")) diary = NULL;   /* told already */
    if (!diary && !fault) goto done;                      /* the first start ever, or nothing since the last look */

    session s;
    memset(&s, 0, sizeof s);
    s.fault = fault;
    int at[COLUMNS];
    for (int c = 0; c < COLUMNS; ++c) at[c] = -1;
    if (diary) {
        part(diary, PART, 0, head);
        char both[80];
        line_with(head, "#versao\t", both, sizeof both);
        char *tab = strchr(both, '\t');
        if (tab) { *tab = 0; snprintf(s.build, sizeof s.build, "%s", tab + 1); }
        snprintf(s.version, sizeof s.version, "%.23s", both);
        line_with(head, "#sistema\t", s.system, sizeof s.system);
        line_with(head, "#a\tHZ_MODE=", s.mode, sizeof s.mode);
        memcpy(text, head, strlen(head) + 1);
        s.n = rows(text, at, r, ROWS);
        for (int i = 0; i < s.n; ++i) s.pictures |= r[i].v[C_FPS] > 0;
        part(diary, 400, 1, text);
        s.ended = strstr(text, "#fim") != NULL;
        part(diary, PART, 1, text);
        s.n = rows(text, at, r, ROWS);
        for (int i = 0; i < s.n; ++i) s.pictures |= r[i].v[C_FPS] > 0;
        if (s.n) {
            s.last = r[s.n - 1];
            s.played = s.last.v[C_T];
            int k = s.n - 1;
            while (k >= 0 && r[k].v[C_FPS] <= 0) --k;
            s.still_s = (int)(s.played - (k >= 0 ? r[k].v[C_T] : r[0].v[C_T]));
        }
    } else head[0] = 0;
    if (part("stderr.log.prev", ROOM - 1, 0, text) && !s.pictures && diary) {
        s.no_gpu = strstr(text, "vkEnumeratePhysicalDevices failed") || (strstr(text, "the GPU did not open") && !strstr(text, "the GPU opened at try"));
        if (strstr(text, "from the start menu")) s.no_gpu = 0;   /* that start never came to the game: not this diary's */
    }
    s_last.verdict = judge(&s);
    if (!s_last.verdict) goto done;
    if (s.fault) { part("fault.log.prev", PART, 1, text); read_fault(text, s.error, sizeof s.error); }
    clock_of(s_last.played, sizeof s_last.played, s.played);

    time_t now = time(NULL);
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    localtime_r(&now, &tm);
    strftime(s_last.file, sizeof s_last.file, "queda-%Y%m%d-%H%M%S.txt", &tm);
    s_last.saved = write_report(&s, diary, head, r, text);
    hz_diary_keep("queda-", KEEP);
    if (diary) {
        char from[160], to[176];
        path_of(from, sizeof from, diary);
        const size_t stem = strlen(from) - (strlen(from) > 4 && !strcmp(from + strlen(from) - 4, ".tsv") ? 4 : 0);
        snprintf(to, sizeof to, "%.*s-queda.tsv", (int)stem, from);
        rename(from, to);
    }
    fprintf(stderr, "[crash] the last session: %s, played %s, %s%s\n", s_code[s_last.verdict], s_last.played, s_last.saved ? s_last.file : "report NOT written", s.error[0] ? ", an error was logged" : "");

    if (HZ_ISSUES_URL[0]) {
        const char *v = s.version[0] ? s.version : INF2_VERSAO;
        char *u = s_last.url;
        const size_t z = sizeof s_last.url;
        snprintf(u, z, "%s?title=", HZ_ISSUES_URL);
        add_url(u, z, "[%s] %s after %s", v, s_code[s_last.verdict], s_last.played);
        snprintf(u + strlen(u), z - strlen(u), "&body=");
        add_url(u, z, "Version %s, system %s, mode %s\n", v, s.system[0] ? s.system : "?", s.mode[0] ? s.mode : "?");
        if (s.n) add_url(u, z, "Last: %.0f fps, GPU %.0f%%, %.0f MB free, %.0f C, battery %.0f%%, %s\n", s.last.v[C_FPS], s.last.v[C_GPU], s.last.v[C_FREE], s.last.v[C_HEAT], s.last.v[C_BATTERY],
                         s.last.v[C_DOCK] > 0 ? "docked" : "handheld");
        if (s.error[0]) {   /* "tipo 0x101 (...), codigo +0x..." or "abort(), codigo ..." */
            const char *code = strstr(s.error, "codigo "), *type = strstr(s.error, "tipo ");
            add_url(u, z, "Error: %.*s at %s\n", type ? (int)strcspn(type + 5, " ") : 5, type ? type + 5 : "abort", code ? code + 7 : "?");
        }
        add_url(u, z, "\nAttach the file %s (card: switch/infamous2-port/logs).\nWhat were you doing?\n", s_last.file);
    }
done:
    free(name); free(head); free(text); free(r);
}
int hz_crash_found(void)
{
    const char *e = getenv("HZ_CRASH_NOTICE");
    return e && !strcmp(e, "0") ? HZ_CRASH_NONE : s_last.verdict;
}

/* ---- on the screen ---- */
void hz_crash_notice(PadState *pad, int (*finger)(int *x, int *y))
{
    enum { DEAF_MS = 600 };   /* a press meant for hbmenu does not take it away unread */
    static uint8_t code[HZ_QR_MAX * HZ_QR_MAX];
    char where[128], played[64];
    snprintf(played, sizeof played, T("Tempo de jogo: %s"), s_last.played);
    snprintf(where, sizeof where, "switch/infamous2-port/logs/%s", s_last.file);
    hz_ui_crash v = {.title = T("Algo incomum aconteceu na última partida"), .says = T(s_says[s_last.verdict]), .played = played, .go_on = T("Continuar"), .never = T("Não mostrar mais")};
    if (s_last.saved) { v.where_is = T("O registro está no cartão:"); v.where = where; }
    else v.where_is = T("Não consegui gravar o registro. Veja se há espaço no cartão.");
    if (s_last.saved && s_last.url[0]) v.side = hz_qr_make(s_last.url, code);
    v.code = code;
    if (v.side) {
        v.help = T("Quer ajudar a corrigir?");
        v.step[0] = T("1. Aponte a câmera do celular para o código.");
        v.step[1] = T("2. Entre no GitHub e anexe o arquivo acima.");
        v.step[2] = T("Nada é enviado sozinho.");
    } else if (s_last.saved) v.help = T("Guarde este arquivo: ele ajuda a descobrir o motivo.");
    const u64 begin = armGetSystemTick(), per_ms = armGetSystemTickFreq() / 1000;
    int armed = 0, was = 0, x = 0, y = 0, on = HZ_UI_CRASH_GO_ON, never = 0;
    while (appletMainLoop()) {
        uint32_t stride, *pixels = hz_console_pixels(&stride);
        if (!pixels) return;
        padUpdate(pad);
        const u64 down = padGetButtonsDown(pad);
        const unsigned ms = (unsigned)((armGetSystemTick() - begin) / per_ms);
        const int touch = finger && finger(&x, &y);
        if (!armed) armed = ms >= DEAF_MS && !padGetButtons(pad) && !touch;
        else {
            if (touch) on = hz_ui_crash_find(x, y);
            else if (was) { never = on == HZ_UI_CRASH_NEVER; break; }   /* the finger is up again */
            if (down) { never = (down & HidNpadButton_X) != 0; break; }
            was = touch;
        }
        v.ms = ms; v.on = on;
        hz_ui_crash_draw(pixels, stride, &v);
        consoleUpdate(NULL);
        svcSleepThread(16000000ll);
    }
    if (never) {
        const hz_pair p = {"HZ_CRASH_NOTICE", "0"};
        setenv(p.key, p.value, 1);
        fprintf(stderr, "[crash] no more notices: %s\n", hz_launcher_env_write(HZ_ENV_FILE, &p, 1) ? "saved" : "NOT saved");
    }
    s_last.verdict = HZ_CRASH_NONE;   /* once */
}
