/* The 60 s log on demand (hz_capture.h). While it records it only adds numbers to memory: the file is written after the
 * last second, so the card does not disturb what is measured. Then it asks the main loop for the REPORT (every thread's
 * place and a 20 s sampling profile, hz_entry.c), which does slow the game a little. Text in Portuguese, ASCII. */
#include <hz_capture.h>
#include <hz_lang.h>
#include <hz_diary.h>
#include <hz_build.h>
#include <inf2_versao.h>
#include <hz_fps_hud.h>
#include <hz_layer.h>
#include <hz_perf.h>
#include <hz_rumble.h>
#include "hz_place_table.h"
#include <switch.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __SWITCH2__
#include <switch2/memory/heap.h>
#include "hz2_dock.h"
#endif

#define HZ_CAPTURE_DIR "sdmc:/switch/infamous2-port/logs"
extern char **environ;
extern volatile int hz_report_request, hz_report_running;          /* hz_menu.c, hz_entry.c */
uint32_t hz_thread_cpu_snapshot(uint64_t *ticks, uint8_t *cls, uint32_t max);   /* hz_tls.c */
const char *hz_thread_label(uint32_t slot);

enum { SECONDS = 60, PROFILE_SECONDS = 20, FRAMES = 16384, EVENTS = 24, SLOTS = 160, TEXT = 192 * 1024 };
enum { IDLE, WAITING, RECORDING, WRITING, PROFILING };
typedef struct {
    float fps, worst_ms, gpu_ms, gpu_pct;
    unsigned slow, draws, cpu_mhz, gpu_mhz, free_mib;
    int busy[8], gap;
} second;
static volatile int s_state, s_stop;
static uint64_t s_due_ns, s_begin_ns, s_boot_ns;
static char s_how[16];
static uint32_t s_ms100[FRAMES], s_at_ms[FRAMES];      /* a frame's time in 1/100 ms, and when in the capture */
static volatile uint32_t s_frames;
static volatile uint64_t s_gpu_ns, s_gpu_n, s_draws, s_gpu_max_ns;
static second s_sec[SECONDS];
static volatile int s_secs;
static char s_events[EVENTS][96];
static volatile uint32_t s_event_n;
static char s_file[64];
static volatile uint64_t s_banner_until, s_profile_ns;
static char *s_text;
static size_t s_len;

static uint64_t now_ns(void) { return armTicksToNs(armGetSystemTick()); }
static int state(void) { return __atomic_load_n(&s_state, __ATOMIC_ACQUIRE); }
static void to(int v) { __atomic_store_n(&s_state, v, __ATOMIC_RELEASE); }

void hz_capture_frame(uint64_t ns, uint64_t game_frames)
{
    if (state() != RECORDING || !game_frames) return;
    const uint32_t n = s_frames;                /* one presenting thread */
    if (n >= FRAMES) return;
    s_ms100[n] = (uint32_t)(ns / game_frames / 10000u);
    s_at_ms[n] = (uint32_t)((now_ns() - s_begin_ns) / 1000000u);
    __atomic_store_n(&s_frames, n + 1, __ATOMIC_RELEASE);
}
void hz_capture_gpu(double us, unsigned draws)
{
    if (state() != RECORDING || !(us > 0 && us < 1e6)) return;
    const uint64_t ns = (uint64_t)(us * 1000.0);
    __atomic_add_fetch(&s_gpu_ns, ns, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_gpu_n, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_draws, draws, __ATOMIC_RELAXED);
    if (ns > s_gpu_max_ns) s_gpu_max_ns = ns;
}
void hz_capture_event(const char *format, ...)
{
    if (state() != RECORDING) return;
    const uint32_t i = __atomic_fetch_add(&s_event_n, 1, __ATOMIC_RELAXED);
    if (i >= EVENTS) return;
    const int n = snprintf(s_events[i], sizeof s_events[i], "%5.1f s  ", (double)(now_ns() - s_begin_ns) / 1e9);
    va_list ap;
    va_start(ap, format);
    vsnprintf(s_events[i] + n, sizeof s_events[i] - (size_t)n, format, ap);
    va_end(ap);
}

int hz_capture_start(const char *how, int delay_ms)
{
    if (state() != IDLE || !s_text) return 0;
    snprintf(s_how, sizeof s_how, "%s", how);
    s_due_ns = now_ns() + (uint64_t)delay_ms * 1000000ull;
    to(WAITING);
    return 1;
}
int hz_capture_left(void)
{
    if (state() != RECORDING) return -1;
    const uint64_t s = (now_ns() - s_begin_ns) / 1000000000ull;
    return s < SECONDS ? (int)(SECONDS - s) : 0;
}
/* On screen all the time: yellow with the time left while it works, then blue for 6 s when it is over. */
int hz_capture_banner(char *text, unsigned size)
{
    const int st = state();
    const uint64_t now = now_ns();
    if (st == PROFILING) {
        const uint64_t s = (now - s_profile_ns) / 1000000000ull;
        snprintf(text, size, hz_t("LOG 2/2: ANALISANDO, FALTAM %2d S"), s < PROFILE_SECONDS ? (int)(PROFILE_SECONDS - s) : 0);
        return 1;
    }
    if (st == IDLE) {
        if (now >= s_banner_until) return 0;
        snprintf(text, size, "%s", hz_t(s_file[0] ? "LOG PRONTO! JÁ PODE PARAR" : "LOG: NÃO CONSEGUI GRAVAR"));
        return 2;
    }
    if (st == RECORDING) snprintf(text, size, hz_t("LOG 1/2: GRAVANDO, FALTAM %2d S"), hz_capture_left());
    else snprintf(text, size, "%s", hz_t(st == WAITING ? "LOG: VAI COMEÇAR" : "LOG: SALVANDO..."));
    return 1;
}

static void put(const char *format, ...)
{
    va_list ap;
    if (s_len + 1 >= TEXT) return;
    va_start(ap, format);
    const int n = vsnprintf(s_text + s_len, TEXT - s_len, format, ap);
    va_end(ap);
    if (n > 0) s_len = s_len + (size_t)n < TEXT ? s_len + (size_t)n : TEXT - 1;
}
static int slower_first(const void *a, const void *b)
{
    const uint32_t x = s_ms100[*(const uint16_t *)a], y = s_ms100[*(const uint16_t *)b];
    return x < y ? 1 : x > y ? -1 : 0;
}
static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static const char *env_or(const char *k, const char *d) { const char *e = getenv(k); return e && *e ? e : d; }

static const char *limit_of(const second *s, double cap)
{
    if (s->gap) return "pausa";
    if (cap > 0 && s->fps >= cap - 1.0) return "limite de fps";
    if (s->gpu_pct >= 88) return "GPU";
    return s->gpu_pct > 0 ? "CPU" : "?";
}

extern unsigned hz_battery_milli;   /* hz_tls.c */
unsigned hz_window_hz(void);        /* hz_window.c */
static unsigned s_battery;          /* the charge when the capture began */
static void write_file(uint64_t elapsed_ns, const uint64_t *t0, const uint64_t *t1, const uint8_t *cls, uint32_t threads)
{
    static uint16_t order[FRAMES];
    const uint32_t n = s_frames;
    const int secs = s_secs;
    const double wall = (double)elapsed_ns / 1e9, cap = atof(env_or("PS3RECOMP_FPS_CAP", "0"));
    s_len = 0;
    time_t now = time(NULL);
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    localtime_r(&now, &tm);
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);

    put("inFAMOUS 2 no Switch 2: captura de desempenho\n");
    put("versao " INF2_VERSAO " (%s) | gravada em %04d-%02d-%02d %02d:%02d:%02d | %.0f s depois de abrir | iniciada por %s | %.1f s\n", HZ_VERSION,
        tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, (double)(s_begin_ns - s_boot_ns) / 1e9, s_how, wall);
    put("console: %s\n", appletGetOperationMode() == AppletOperationMode_Console ? "no dock" : "portatil");
#ifdef __SWITCH2__
    {
        hz2_dock_info d;
        hz2_dock_get(&d);
        put("fonte externa: %s | modo docked: %s\n", d.cable < 0 ? "nao sei" : d.cable ? "sim" : "nao", d.state == HZ2_DOCK_ON && d.cable ? "ligado" : d.state == HZ2_DOCK_REFUSED ? "recusado" : "desligado");
        if (d.state != HZ2_DOCK_OFF) put("GPU %u MHz | CPU pedida %u MHz, medida %u MHz | %u C | %s\n",
                 d.gpu_mhz, d.cpu_set_mhz, d.cpu_mhz, d.celsius, d.charging < 0 ? "bateria ainda nao medida" : d.charging ? "bateria segurando" : "na bateria");
    }
#endif
    {
        const unsigned from = s_battery, to = __atomic_load_n(&hz_battery_milli, __ATOMIC_RELAXED);
        if (from && to) {
            put("bateria: %.2f%% no comeco, %.2f%% no fim", from / 1000.0, to / 1000.0);
            if (from > to && wall > 20) {
                const double per_hour = (from - to) / 1000.0 / wall * 3600.0, hours = 100.0 / per_hour;
                put(" | gasta %.0f%% por hora | cheia duraria %d h %02d min", per_hour, (int)hours, (int)((hours - (int)hours) * 60));
            }
            put("\n");
        }
        const unsigned hz = hz_window_hz();
        put("tela: %s", env_or("HZ_OUTPUT", "720"));
        if (hz) put(" | %u Hz", hz);
        put("\n\n");
    }

    uint64_t sum = 0;
    for (uint32_t i = 0; i < n; ++i) { order[i] = (uint16_t)i; sum += s_ms100[i]; }
    qsort(order, n, sizeof order[0], slower_first);
    put("== RESUMO\n");
    if (n >= 2 && sum) {
        const uint32_t k1 = n / 100 ? n / 100 : 1, k01 = n / 1000 ? n / 1000 : 1;
        put("fps: media %.1f | mediana %.1f | pior 1%% %.1f | pior 0,1%% %.1f | quadro mais lento %.1f ms | %u quadros\n",
            100000.0 * n / (double)sum, 100000.0 / (s_ms100[order[n / 2]] + 0.001), 100000.0 / (s_ms100[order[k1 - 1]] + 0.001),
            100000.0 / (s_ms100[order[k01 - 1]] + 0.001), s_ms100[order[0]] / 100.0, n);
        static const struct { unsigned below; const char *name; } g[] = {{1750, "ate 17,5 ms (60 fps)"}, {2600, "ate 26 ms (40 fps)"},
            {3450, "ate 34,5 ms (30 fps)"}, {5100, "ate 51 ms (20 fps)"}, {UINT32_MAX, "mais de 51 ms"}};
        unsigned c[5] = {0};
        for (uint32_t i = 0; i < n; ++i) for (int b = 0; b < 5; ++b) if (s_ms100[i] <= g[b].below) { ++c[b]; break; }
        for (int b = 0; b < 5; ++b) put("  quadros %-22s %5.1f%%\n", g[b].name, 100.0 * c[b] / n);
    } else put("nenhum quadro novo do jogo na captura\n");
    if (s_gpu_n) put("GPU: %.1f ms por quadro em media, %.1f no pior | %.0f comandos de desenho por quadro\n", (double)s_gpu_ns / 1e6 / (double)s_gpu_n,
                     (double)s_gpu_max_ns / 1e6, (double)s_draws / (double)s_gpu_n);
    static const char *const lim[] = {"CPU", "GPU", "limite de fps", "pausa"};
    put("o que segurou o fps (estimativa, em segundos):");
    for (int l = 0; l < 4; ++l) {
        int m = 0;
        for (int i = 0; i < secs; ++i) m += !strcmp(limit_of(&s_sec[i], cap), lim[l]);
        put(" %s %d%s", lim[l], m, l < 3 ? " |" : "\n\n");
    }

    put("== SEGUNDO A SEGUNDO\n");
    put("  s    fps  pior_ms lentos | gpu_ms  gpu%%  desenhos | nucleos da CPU (%%)               | cpu_mhz gpu_mhz ram_livre | limite\n");
    for (int i = 0; i < secs; ++i) {
        const second *s = &s_sec[i];
        char cores[48];
        int o = 0;
        cores[0] = 0;
        for (int c = 0; c < 8; ++c) if (s->busy[c] >= 0) o += snprintf(cores + o, sizeof cores - (size_t)o, "%4d", s->busy[c]);
        put("%3d  %5.1f  %7.1f %6u | %6.1f  %4.0f  %8u | %-32s | %7u %7u %6u MB | %s\n", i + 1, s->fps, s->worst_ms, s->slow, s->gpu_ms, s->gpu_pct,
            s->draws, cores, s->cpu_mhz, s->gpu_mhz, s->free_mib, limit_of(s, cap));
    }
    put("lentos = quadros acima de 34,5 ms. limite: GPU quando ela passa de 88%%; senao, CPU.\n\n");

    put("== QUADROS MAIS LENTOS\n");
    for (uint32_t i = 0; i < n && i < 20; ++i) put("  aos %5.1f s: %6.1f ms\n", s_at_ms[order[i]] / 1000.0, s_ms100[order[i]] / 100.0);

    put("\n== CPU POR GRUPO (100%% = um nucleo inteiro)\n");
    const double ticks = wall * (double)armGetSystemTickFreq();
    double group[HZ_CLS_COUNT] = {0}, share[SLOTS] = {0}, all = 0;
    for (uint32_t i = 0; i < threads; ++i) {
        if (t0[i] == UINT64_MAX || t1[i] == UINT64_MAX || t1[i] < t0[i] || ticks <= 0) continue;
        share[i] = 100.0 * (double)(t1[i] - t0[i]) / ticks;
        group[cls[i] < HZ_CLS_COUNT ? cls[i] : HZ_CLS_OTHER] += share[i];
        all += share[i];
    }
    for (int c = 0; c < HZ_CLS_COUNT; ++c) if (group[c] >= 0.05) put("  %-10s %6.1f%%\n", hz_class_label(c), group[c]);
    put("  %-10s %6.1f%%\n\n== TAREFAS QUE MAIS USARAM A CPU\n", "total", all);
    for (int k = 0; k < 25; ++k) {
        int best = -1;
        for (uint32_t i = 0; i < threads; ++i) if (share[i] >= 0.1 && (best < 0 || share[i] > share[best])) best = (int)i;
        if (best < 0) break;
        const char *name = hz_thread_label((uint32_t)best);
        put("  %6.1f%%  %-10s %s (n. %d)\n", share[best], hz_class_label(cls[best]), name && *name ? name : "sem nome", best);
        share[best] = 0;
    }

    put("\n== MUDANCAS DURANTE A CAPTURA\n");
    const uint32_t ev = s_event_n < EVENTS ? s_event_n : EVENTS;
    if (!ev) put("  nenhuma\n");
    for (uint32_t i = 0; i < ev; ++i) put("  %s\n", s_events[i]);

    put("\n== AJUSTES PRINCIPAIS\n");
    static const char *const main_keys[] = {"HZ_MODE", "HZ_SCREEN_HZ", "HZ_BATTERY_540", "HZ_OPT", "HZ_MAIN", "HZ_DRAW_THREADS", "HZ_READY_LISTS", "HZ_JOB_THREADS", "HZ_FAR_PEOPLE", "HZ_DETAIL_CULL", "HZ_CULL_NEAR", "HZ_SHADOW_SIZE_CULL", "PS3RECOMP_FPS_CAP", "PS3RECOMP_RENDER_SCALE", "HZ_OUTPUT", "PS3RECOMP_AA", "PS3RECOMP_SHARPEN", "PS3RECOMP_ANISO",
        "HZ_DETAIL_SHADOWS", "PS3RECOMP_SOFT_SHADOWS", "PS3RECOMP_SSAO", "HZ_DETAIL_STEP", "HZ_DETAIL_LOD", "HZ_DETAIL_AUTO", "HZ_PED_DENSITY",
        "HZ_TRAFFIC", "PS3RECOMP_ENG_TEXCACHE", "PS3RECOMP_MESH_TRIM", "PS3RECOMP_ENG_GEOM_SPARSE", "PS3RECOMP_ENG_TEXHASH_EVERY", "HZ2_CPU_MHZ", "HZ_FPS_HUD"};
    for (unsigned i = 0; i < sizeof main_keys / sizeof main_keys[0]; ++i) put("  %s=%s\n", main_keys[i], env_or(main_keys[i], "(padrao)"));
    put("RENDER_SCALE, TEXCACHE, PED_DENSITY, TRAFFIC, HZ_OPT, HZ_MAIN e HZ_DRAW_THREADS so valem depois de reabrir o jogo.\n");
    put("\n== TODOS OS AJUSTES EM VIGOR\n");
    static char *sorted[1024];
    unsigned e = 0;
    for (char **p = environ; p && *p && e < 1024; ++p)
        if (!strncmp(*p, "PS3", 3) || !strncmp(*p, "HZ", 2) || !strncmp(*p, "GCM_", 4) || !strncmp(*p, "AUDIO_", 6)) sorted[e++] = *p;
    qsort(sorted, e, sizeof sorted[0], by_name);
    for (unsigned i = 0; i < e; ++i) put("  %s\n", sorted[i]);

    char path[128];
    snprintf(s_file, sizeof s_file, "captura-%s.txt", stamp);
    snprintf(path, sizeof path, HZ_CAPTURE_DIR "/%s", s_file);
    FILE *f = fopen(path, "wb");
    const int ok = f && fwrite(s_text, 1, s_len, f) == s_len;
    if (!f || fclose(f) || !ok) s_file[0] = 0;
    hz_diary_event("log de 60 s: %s", s_file[0] ? s_file : "nao gravado");
    fprintf(stderr, "[capture] end: %s, %u frames, mean %.1f fps\n", s_file[0] ? s_file : "NOT WRITTEN", n, sum ? 100000.0 * n / (double)sum : 0.0);
}

static void record(void)
{
    static uint64_t t0[SLOTS], t1[SLOTS];
    static uint8_t cls[SLOTS];
    static hz_core_times cores;
    int busy[8];
    s_frames = 0; s_gpu_ns = s_gpu_n = s_draws = s_gpu_max_ns = 0; s_secs = 0; s_event_n = 0;
    for (int i = 0; i < SLOTS; ++i) t0[i] = t1[i] = UINT64_MAX;
    hz_perf_cores(&cores, busy);
    hz_thread_cpu_snapshot(t0, cls, SLOTS);
    s_begin_ns = now_ns();
    s_battery = __atomic_load_n(&hz_battery_milli, __ATOMIC_RELAXED);
    fprintf(stderr, "[capture] begin (%s): %d s\n", s_how, SECONDS);
    to(RECORDING);
    uint64_t was = s_begin_ns, gn = 0, gf = 0, dr = 0, frames = hz_guest_frame_count();
    uint32_t done = 0;
    while (s_secs < SECONDS && !s_stop) {
        const uint64_t due = was + 1000000000ull;
        for (uint64_t t; (t = now_ns()) < due && !s_stop;) svcSleepThread((int64_t)(due - t < 100000000ull ? due - t : 100000000ull));
        if (s_stop) break;
        second *s = &s_sec[s_secs];
        memset(s, 0, sizeof *s);
        const uint64_t t = now_ns(), f = hz_guest_frame_count(), n = __atomic_load_n(&s_frames, __ATOMIC_ACQUIRE);
        const double dt = (double)(t - was) / 1e9;
        s->gap = dt > 3.0;                                   /* the HOME menu or sleep: the process did not run */
        s->fps = (float)((double)(f - frames) / dt);
        for (; done < n; ++done) {
            if (s_ms100[done] / 100.0f > s->worst_ms) s->worst_ms = s_ms100[done] / 100.0f;
            s->slow += s_ms100[done] > 3450;
        }
        const uint64_t gn1 = __atomic_load_n(&s_gpu_ns, __ATOMIC_RELAXED), gf1 = __atomic_load_n(&s_gpu_n, __ATOMIC_RELAXED), dr1 = __atomic_load_n(&s_draws, __ATOMIC_RELAXED);
        if (gf1 > gf) {
            s->gpu_ms = (float)((double)(gn1 - gn) / 1e6 / (double)(gf1 - gf));
            s->gpu_pct = (float)((double)(gn1 - gn) / 1e7 / dt);
            if (s->gpu_pct > 100) s->gpu_pct = 100;
            s->draws = (unsigned)((dr1 - dr) / (gf1 - gf));
        }
        hz_perf_cores(&cores, s->busy);
        hz_perf_clocks_get(&s->cpu_mhz, &s->gpu_mhz);
#ifdef __SWITCH2__
        s->free_mib = (unsigned)(heapGetFreeSize() >> 20);
#endif
        was = t; frames = f; gn = gn1; gf = gf1; dr = dr1;
        ++s_secs;
    }
    const uint64_t end = now_ns();
    const uint32_t threads = hz_thread_cpu_snapshot(t1, cls, SLOTS);
    to(WRITING);
    write_file(end - s_begin_ns, t0, t1, cls, threads);
}

static void *capture_thread(void *unused)
{
    (void)unused;
    for (;;) {
        svcSleepThread(50000000ll);
        if (state() != WAITING || now_ns() < s_due_ns) continue;
        record();
        if (!s_stop) {   /* then where the time goes: the REPORT and its 20 s profile */
            s_profile_ns = now_ns();
            to(PROFILING);
            __atomic_store_n(&hz_report_request, 1, __ATOMIC_RELEASE);
            for (int i = 0; i < 20 && !__atomic_load_n(&hz_report_running, __ATOMIC_ACQUIRE); ++i) svcSleepThread(50000000ll);
            for (int i = 0; i < 800 && __atomic_load_n(&hz_report_running, __ATOMIC_ACQUIRE) && !s_stop; ++i) svcSleepThread(50000000ll);
        }
        s_banner_until = now_ns() + 6000000000ull;
        if (atoi(env_or("PS3_RUMBLE_STRENGTH", "100")) > 0) hz_rumble_set(0, 45000, 30000, 350);   /* felt without looking */
        to(IDLE);
    }
    return NULL;
}

void hz_capture_stop(void)
{
    s_stop = 1;
    for (int i = 0; i < 200 && (state() == RECORDING || state() == WRITING); ++i) svcSleepThread(10000000ll);
}

void hz_capture_init(void)
{
    pthread_t t;
    s_boot_ns = now_ns();
    s_text = malloc(TEXT);
    if (!s_text) return;
    if (pthread_create(&t, NULL, capture_thread, NULL) == 0) pthread_detach(t);
    else { free(s_text); s_text = NULL; fprintf(stderr, "[capture] its thread could not start\n"); }
}
