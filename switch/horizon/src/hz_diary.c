/* The session diary (hz_diary.h). Other threads only add numbers to memory; a low thread of its own makes a line of them each
 * second and writes to the card every WRITE_S seconds, so a crash loses at most those. No name, serial number, account or path
 * of the player goes in: the files are made to be shared. Text in Portuguese, UTF-8. */
#include <hz_diary.h>
#include <hz_build.h>
#include <hz_fps_hud.h>
#include <hz_layer.h>
#include <hz_limit.h>
#include <hz_perf.h>
#include <inf2_versao.h>
#include "hz_place_table.h"
#include <switch.h>
#include <dirent.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __SWITCH2__
#include <switch2/memory/heap.h>
#include "hz2_dock.h"
#endif

#ifndef HZ_DIARY_DIR
#define HZ_DIARY_DIR "sdmc:/switch/infamous2-port/logs"
#endif
extern char **environ;
extern unsigned hz_battery_milli;   /* hz_tls.c */
unsigned hz_window_hz(void);        /* hz_window.c */

enum { WRITE_S = 5, CHAPTER_S = 300, BINS = 512, SLICE_S = 15, SLICES = CHAPTER_S / SLICE_S, PLACES = 3, TASKS = 8, KEEP = 20, SLOW_US = 34500, STUCK_US = 100000, TEXT = 48 * 1024, SAID = 8 * 1024, LEVELS = 5 };
static const uint32_t s_level_us[LEVELS] = {17500, 26000, 34500, 51000, UINT32_MAX};
static FILE *s_out;
static uint64_t s_boot_ns;
static volatile int s_on, s_stop, s_over;
static volatile uint64_t s_frames, s_frame_us, s_gpu_ns, s_gpu_n, s_draws;
static volatile uint32_t s_worst_us, s_slow, s_stuck, s_level[LEVELS];
static volatile uint32_t s_bin[BINS];   /* this chapter's frame times in 0.5 ms steps, the last = 255.5 ms and more */
static Mutex s_lock;                /* s_said (all zero = unlocked) */
static char s_said[SAID];
static size_t s_said_n;
static char s_text[TEXT];
static size_t s_text_n;

static uint64_t now_ns(void) { return armTicksToNs(armGetSystemTick()); }
static double since(void) { return (double)(now_ns() - s_boot_ns) / 1e9; }

void hz_diary_frame(uint64_t ns, uint64_t game_frames)   /* one presenting thread */
{
    if (!s_on || !game_frames) return;
    const uint32_t us = (uint32_t)(ns / game_frames / 1000u);
    __atomic_add_fetch(&s_frames, game_frames, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_frame_us, ns / 1000u, __ATOMIC_RELAXED);
    if (us > s_worst_us) __atomic_store_n(&s_worst_us, us, __ATOMIC_RELAXED);
    if (us > SLOW_US) __atomic_add_fetch(&s_slow, 1, __ATOMIC_RELAXED);
    for (int i = 0; i < LEVELS; ++i) if (us <= s_level_us[i]) { __atomic_add_fetch(&s_level[i], (uint32_t)game_frames, __ATOMIC_RELAXED); break; }
    const uint32_t half = us / 500u;
    __atomic_add_fetch(&s_bin[half < BINS ? half : BINS - 1], (uint32_t)game_frames, __ATOMIC_RELAXED);
    if (us >= STUCK_US) __atomic_add_fetch(&s_stuck, 1, __ATOMIC_RELAXED);
}
void hz_diary_gpu(double us, unsigned draws)
{
    if (!s_on || !(us > 0 && us < 1e6)) return;
    __atomic_add_fetch(&s_gpu_ns, (uint64_t)(us * 1000.0), __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_draws, draws, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_gpu_n, 1, __ATOMIC_RELAXED);
}
void hz_diary_event(const char *format, ...)
{
    if (!s_on) return;
    char line[200];
    const int n = snprintf(line, sizeof line, "#e\t%.1f\t", since());
    va_list ap;
    va_start(ap, format);
    vsnprintf(line + n, sizeof line - (size_t)n - 1, format, ap);
    va_end(ap);
    strcat(line, "\n");
    const size_t len = strlen(line);
    mutexLock(&s_lock);
    if (s_said_n + len < SAID) { memcpy(s_said + s_said_n, line, len + 1); s_said_n += len; }
    mutexUnlock(&s_lock);
}

static void put(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    const int n = vsnprintf(s_text + s_text_n, TEXT - s_text_n, format, ap);
    va_end(ap);
    if (n > 0) s_text_n = s_text_n + (size_t)n < TEXT ? s_text_n + (size_t)n : TEXT - 1;
}
static void flush(void)
{
    mutexLock(&s_lock);
    if (s_said_n && s_text_n + s_said_n < TEXT) { memcpy(s_text + s_text_n, s_said, s_said_n + 1); s_text_n += s_said_n; s_said_n = 0; }
    mutexUnlock(&s_lock);
    if (!s_text_n || !s_out) return;
    fwrite(s_text, 1, s_text_n, s_out);
    fflush(s_out);
    fsync(fileno(s_out));
    s_text_n = 0;
}

/* ---- the files ---- */
static int older_first(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }
/* The names in the folder that start with `with`, oldest first (they hold the date). */
static int files(const char *with, char (*name)[64], int max)
{
    DIR *d = opendir(HZ_DIARY_DIR);
    if (!d) return 0;
    int n = 0;
    for (struct dirent *e; n < max && (e = readdir(d));)
        if (!strncmp(e->d_name, with, strlen(with)) && strlen(e->d_name) < 64) strcpy(name[n++], e->d_name);
    closedir(d);
    qsort(name, (size_t)n, sizeof name[0], older_first);
    return n;
}
static void keep_newest(const char *with, int keep)
{
    static char name[256][64];
    char path[160];
    const int n = files(with, name, 256);
    for (int i = 0; i < n - keep; ++i) { snprintf(path, sizeof path, HZ_DIARY_DIR "/%s", name[i]); remove(path); }
}
/* The end of a file, at most `most` bytes from the start of a line, into `to`. Returns how many. */
static size_t tail(const char *file, long most, char *to)
{
    char path[160];
    snprintf(path, sizeof path, HZ_DIARY_DIR "/%s", file);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f), from = size > most ? size - most : 0;
    fseek(f, from, SEEK_SET);
    size_t n = fread(to, 1, (size_t)(size - from), f);
    fclose(f);
    if (from) {   /* the first line is a part of one */
        const char *line = memchr(to, '\n', n);
        if (line) { n -= (size_t)(line + 1 - to); memmove(to, line + 1, n); }
    }
    to[n] = 0;
    return n;
}
/* The session before this one has no end: what it left is put aside before anything writes over it. */
static void look_back(const char *stamp)
{
    enum { LAST = 256 * 1024 };
    static char name[256][64];
    const int n = files("partida-", name, 256);
    char *was = n ? malloc(LAST + 1) : NULL;
    if (!was) return;
    if (tail(name[n - 1], 400, was) && !strstr(was, "#fim")) {
        char path[160];
        snprintf(path, sizeof path, HZ_DIARY_DIR "/queda-%s.txt", stamp);
        FILE *f = fopen(path, "wb");
        if (f) {
            fprintf(f, "A partida %s acabou sem o fim normal: o jogo travou, fechou sozinho, ou foi fechado pelo HOME.\n", name[n - 1]);
            static const struct { const char *file, *what; long most; } parts[] = {
                {NULL, "ULTIMOS MINUTOS DO DIARIO", 24 * 1024}, {"fault.log.prev", "ERRO GRAVE (fault.log.prev)", 64 * 1024},
                {"stderr.log.prev", "FIM DO REGISTRO (stderr.log.prev)", LAST}, {"saida.txt", "SAIDA (saida.txt)", 8 * 1024}};
            for (unsigned i = 0; i < sizeof parts / sizeof parts[0]; ++i) {
                const size_t got = tail(parts[i].file ? parts[i].file : name[n - 1], parts[i].most, was);
                fprintf(f, "\n==== %s\n", parts[i].what);
                if (got) fwrite(was, 1, got, f); else fputs("(vazio)\n", f);
            }
            fclose(f);
            fprintf(stderr, "[diary] %s has no end: its last minutes are in queda-%s.txt\n", name[n - 1], stamp);
        }
    }
    free(was);
}

/* ---- one line a second ---- */
/* Where Cole stands, in metres: 0 = not known. Read from the game's memory while it runs, so each address is asked about first. */
extern uint8_t *vm_base;
static int guest_words(uint32_t at, uint32_t *to, int n)
{
    MemoryInfo m;
    u32 page;
    const u64 host = (u64)(uintptr_t)vm_base + at;
    if (!vm_base || (at & 3u) || R_FAILED(svcQueryMemory(&m, &page, host)) || !(m.perm & Perm_R) || host + (u64)n * 4 > m.addr + m.size) return 0;
    for (int i = 0; i < n; ++i) to[i] = __builtin_bswap32(((const volatile uint32_t *)(uintptr_t)host)[i]);
    return 1;
}
static int cole_at(float place[3])
{
    enum { COLE = 0x00A6E9E4, PLACE = 0xE0 };   /* natives/main/switch/people_clock.cpp */
    uint32_t who;
    if (!guest_words(COLE, &who, 1) || who < 0x10000u || !guest_words(who + PLACE, (uint32_t *)place, 3)) return 0;
    for (int i = 0; i < 3; ++i) { place[i] /= 100.0f; if (!(place[i] < 1.0e5f && place[i] > -1.0e5f)) return 0; }
    return 1;
}
static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static void head(const char *stamp)
{
    put("#inFAMOUS 2 no Switch 2: diario da partida, formato 1\n#versao\t%s\t%s\n#inicio\t%s\n", INF2_VERSAO, HZ_VERSION, stamp);
    const u32 os = hosversionGet();
    put("#sistema\t%u.%u.%u\n", HOSVER_MAJOR(os), HOSVER_MINOR(os), HOSVER_MICRO(os));
    static char *sorted[1024];
    unsigned e = 0;
    for (char **p = environ; p && *p && e < 1024; ++p)
        if (!strncmp(*p, "PS3", 3) || !strncmp(*p, "HZ", 2) || !strncmp(*p, "GCM_", 4) || !strncmp(*p, "AUDIO_", 6)) sorted[e++] = *p;
    qsort(sorted, e, sizeof sorted[0], by_name);
    for (unsigned i = 0; i < e; ++i) put("#a\t%s\n", sorted[i]);
    put("t_s\tfps\tms_medio\tms_pior\tlentos\ttravadas\tgpu_ms\tgpu_pct\tdesenhos\tn0\tn1\tn2\tn3\tn4\tn5\tprincipal\tdesenho\tvulkan\tcpu_mhz\tgpu_mhz\ttemp_c\tbateria\tcaindo\tmodo_d\tdock\tram_livre_mb\tx\ty\tz\n");
}

/* ---- every five minutes, and at the end ---- */
/* What a stretch of play was like, in words: logs/resumo-<date>-<time>.txt, one part after the other, each on the card at once. */
const char *hz_thread_label(uint32_t slot);                                     /* hz_tls.c */
uint32_t hz_thread_cpu_snapshot(uint64_t *ticks, uint8_t *cls, uint32_t max);
typedef struct { float fps, at[3]; int second, placed; } slow_second;
static struct {
    int secs, limit[HZ_LIMIT_CAP + 1], hot;
    double from_s, busy[6];
    uint64_t frames, frame_us, gpu_ns, gpu_n, ticks;
    unsigned worst_us, stuck, battery, least_mb;
    slow_second slow[SLICES + 1];   /* the slowest second of each 15 s; fps 0 = none */
    uint64_t was[HZ_TASK_SLOTS];
} s_part;
static char s_part_path[160];
static void chapter_begin(void)
{
    uint8_t cls[HZ_TASK_SLOTS];
    memset(&s_part, 0, sizeof s_part);
    s_part.from_s = since();
    s_part.battery = __atomic_load_n(&hz_battery_milli, __ATOMIC_RELAXED);
    s_part.ticks = armGetSystemTick();
    for (int i = 0; i < HZ_TASK_SLOTS; ++i) s_part.was[i] = UINT64_MAX;
    hz_thread_cpu_snapshot(s_part.was, cls, HZ_TASK_SLOTS);
    for (int i = 0; i < BINS; ++i) __atomic_store_n(&s_bin[i], 0, __ATOMIC_RELAXED);
}
static void chapter_second(float fps, int limit, const int *busy, unsigned heat, unsigned free_mb, const float *place)
{
    if (fps <= 0) return;   /* the picture stands still: loading, or a pause */
    ++s_part.secs; ++s_part.limit[limit];
    for (int i = 0, n = 0; i < 8 && n < 6; ++i) if (busy[i] >= 0) s_part.busy[n++] += busy[i];
    if ((int)heat > s_part.hot) s_part.hot = (int)heat;
    if (free_mb && (!s_part.least_mb || free_mb < s_part.least_mb)) s_part.least_mb = free_mb;
    const int slice = (int)((since() - s_part.from_s) / SLICE_S);
    slow_second *const k = &s_part.slow[slice < 0 ? 0 : slice > SLICES ? SLICES : slice];
    if (k->fps > 0 && k->fps <= fps) return;
    k->fps = fps; k->second = (int)since(); k->placed = place != NULL;
    if (place) memcpy(k->at, place, sizeof k->at);
}
static void clock_of(char *out, size_t size, double s) { snprintf(out, size, "%d:%02d:%02d", (int)s / 3600, (int)s / 60 % 60, (int)s % 60); }
static void chapter_end(void)
{
    if (s_part.secs < 10) return;
    FILE *f = fopen(s_part_path, "ab");
    if (!f) return;
    char a[16], b[16];
    clock_of(a, sizeof a, s_part.from_s); clock_of(b, sizeof b, since());
    uint64_t total = 0, slow = 0;
    double low = 0;
    for (int i = 0; i < BINS; ++i) total += s_bin[i];
    for (int i = BINS - 1; i > 0 && total >= 100; --i) if ((slow += s_bin[i]) * 100 >= total) { low = 2000.0 / (i + 0.5); break; }
    const double fps = s_part.frame_us ? (double)s_part.frames * 1e6 / (double)s_part.frame_us : 0;
    fprintf(f, "\n== DE %s A %s\nfps: media %.1f | pior 1%% %.1f | quadro mais lento %.0f ms | travadas de 0,1 s ou mais: %u\n", a, b, fps, low, s_part.worst_us / 1000.0, s_part.stuck);
    static const char *const who[] = {"nada", "tarefa principal", "tarefa dos desenhos", "tarefa do Vulkan", "placa de video", "limite de fps"};
    fprintf(f, "o que segurou o fps:");
    for (int i = 0; i <= HZ_LIMIT_CAP; ++i) if (s_part.limit[i]) fprintf(f, " %s %d%%;", who[i], s_part.limit[i] * 100 / s_part.secs);
    fprintf(f, "\nplaca de video: %.1f ms por quadro | nucleos:", s_part.gpu_n ? (double)s_part.gpu_ns / 1e6 / (double)s_part.gpu_n : 0.0);
    for (int i = 0; i < 6; ++i) fprintf(f, " %.0f%%", s_part.busy[i] / s_part.secs);
    fprintf(f, "\nmemoria: no minimo %u MB livres | temperatura maxima: %d C", s_part.least_mb, s_part.hot);
    const unsigned now = __atomic_load_n(&hz_battery_milli, __ATOMIC_RELAXED);
    const double hours = (since() - s_part.from_s) / 3600.0;
    if (now && s_part.battery) {
        fprintf(f, " | bateria: %.1f%%", now / 1000.0);
        if (now + 200 < s_part.battery && hours > 0.02) fprintf(f, ", gastando %.0f%% por hora", (s_part.battery - now) / 1000.0 / hours);
    }
    fprintf(f, "\nmais lento:");
    for (int n = 0; n < PLACES; ++n) {
        slow_second *k = NULL;
        for (int i = 0; i <= SLICES; ++i) if (s_part.slow[i].fps > 0 && (!k || s_part.slow[i].fps < k->fps)) k = &s_part.slow[i];
        if (!k) break;
        clock_of(a, sizeof a, k->second);
        fprintf(f, " %.0f fps em %s", k->fps, a);
        if (k->placed) fprintf(f, " (lugar %.0f, %.0f, %.0f)", k->at[0], k->at[1], k->at[2]);
        fputc(';', f);
        k->fps = 0;
    }
    static uint64_t ticks[HZ_TASK_SLOTS];
    uint8_t cls[HZ_TASK_SLOTS];
    double share[HZ_TASK_SLOTS] = {0};
    const uint32_t n = hz_thread_cpu_snapshot(ticks, cls, HZ_TASK_SLOTS);
    const double span = (double)(armGetSystemTick() - s_part.ticks);
    for (uint32_t i = 0; i < n && span > 0; ++i)
        if (ticks[i] != UINT64_MAX && s_part.was[i] != UINT64_MAX && ticks[i] >= s_part.was[i]) share[i] = 100.0 * (double)(ticks[i] - s_part.was[i]) / span;
    fprintf(f, "\ntarefas que mais usaram o processador (100%% = um nucleo):");
    for (int k = 0; k < TASKS; ++k) {
        int best = -1;
        for (uint32_t i = 0; i < n; ++i) if (share[i] >= 1 && (best < 0 || share[i] > share[best])) best = (int)i;
        if (best < 0) break;
        const char *name = hz_thread_label((uint32_t)best);
        fprintf(f, " %s %.0f%%;", name && *name ? name : hz_class_label(cls[best]), share[best]);
        share[best] = 0;
    }
    fputc('\n', f);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
}

static void *diary_thread(void *unused)
{
    (void)unused;
    static hz_core_times cores;
    static hz_task_times tasks;
    svcSetThreadPriority(threadGetCurHandle(), 44);
    int busy[8], load[3], dock_was = -1, d_was = -1, low_said = 0, tight_said = 0;
    hz_perf_cores(&cores, busy);
    hz_perf_tasks(&tasks, load);
#ifdef __SWITCH2__
    TsSession heat;
    const int heat_open = R_SUCCEEDED(tsInitialize()) && R_SUCCEEDED(tsOpenSession(&heat, TsDeviceCode_LocationExternal));
#endif
    const char *cap_text;
    chapter_begin();
    uint64_t was = now_ns(), fr = 0, fu = 0, gn = 0, gc = 0, dr = 0;
    for (unsigned turn = 1; !s_stop; ++turn) {
        for (int i = 0; i < 10 && !s_stop; ++i) svcSleepThread(100000000ll);
        const uint64_t t = now_ns();
        const double dt = (double)(t - was) / 1e9;
        if (dt < 0.2) continue;
        was = t;
        if (dt > 4.0) hz_diary_event("pausa de %.0f s (repouso ou menu HOME)", dt);
        const uint64_t fr1 = __atomic_load_n(&s_frames, __ATOMIC_RELAXED), fu1 = __atomic_load_n(&s_frame_us, __ATOMIC_RELAXED), gn1 = __atomic_load_n(&s_gpu_ns, __ATOMIC_RELAXED),
                       gc1 = __atomic_load_n(&s_gpu_n, __ATOMIC_RELAXED), dr1 = __atomic_load_n(&s_draws, __ATOMIC_RELAXED);
        const uint32_t worst = __atomic_exchange_n(&s_worst_us, 0, __ATOMIC_RELAXED), slow = __atomic_exchange_n(&s_slow, 0, __ATOMIC_RELAXED),
                       stuck = __atomic_exchange_n(&s_stuck, 0, __ATOMIC_RELAXED);
        hz_perf_cores(&cores, busy);
        hz_perf_tasks(&tasks, load);
        unsigned cpu, gpu, free_mb = 0, c = 0;
        int d_on = 0, falls = -1;
        hz_perf_clocks_get(&cpu, &gpu);
#ifdef __SWITCH2__
        float hot = 0;
        if (heat_open && R_SUCCEEDED(tsSessionGetTemperature(&heat, &hot)) && hot > 0) c = (unsigned)(hot + .5f);
        hz2_dock_info dock;
        hz2_dock_get(&dock);
        d_on = dock.state == HZ2_DOCK_ON;
        if (dock.charging >= 0) falls = !dock.charging;
        free_mb = (unsigned)(heapGetFreeSize() >> 20);
#endif
        const int docked = appletGetOperationMode() == AppletOperationMode_Console;
        if (docked != dock_was) { if (dock_was >= 0 || docked) hz_diary_event(docked ? "no dock" : "portatil"); dock_was = docked; }
        if (d_on != d_was) { if (d_was >= 0 || d_on) hz_diary_event(d_on ? "modo D ligado" : "modo D desligado"); d_was = d_on; }
        if (free_mb && free_mb < 200 && !tight_said) { tight_said = 1; hz_diary_event("pouca memoria: %u MB livres", free_mb); }
        const unsigned battery = __atomic_load_n(&hz_battery_milli, __ATOMIC_RELAXED);
        if (battery && battery < 15000 && !low_said) { low_said = 1; hz_diary_event("bateria baixa: %u%%", battery / 1000u); }
        const uint64_t frames = fr1 - fr, shown = gc1 - gc;
        put("%.0f\t%.1f\t%.1f\t%.1f\t%u\t%u\t%.1f\t%.0f\t%u", since(), (double)frames / dt, frames ? (double)(fu1 - fu) / 1000.0 / (double)frames : 0.0, worst / 1000.0, slow, stuck,
            shown ? (double)(gn1 - gn) / 1e6 / (double)shown : 0.0, (double)(gn1 - gn) / 1e7 / dt, shown ? (unsigned)((dr1 - dr) / shown) : 0u);
        for (int i = 0, n = 0; i < 8 && n < 6; ++i) if (busy[i] >= 0 || 8 - i <= 6 - n) { put("\t%d", busy[i]); ++n; }
        put("\t%d\t%d\t%d\t%u\t%u\t%u\t%.2f\t%d\t%d\t%d\t%u", load[0], load[1], load[2], cpu, gpu, c, battery / 1000.0, falls, d_on, docked, free_mb);
        float at[3];
        const int placed = cole_at(at);
        if (placed) put("\t%.0f\t%.0f\t%.0f\n", at[0], at[1], at[2]); else put("\t\t\t\n");
        if (dt < 4.0) {
            cap_text = getenv("PS3RECOMP_FPS_CAP");
            const double fps = (double)frames / dt;
            s_part.frames += frames; s_part.frame_us += fu1 - fu; s_part.gpu_ns += gn1 - gn; s_part.gpu_n += shown; s_part.stuck += stuck;
            if (worst > s_part.worst_us) s_part.worst_us = worst;
            chapter_second((float)fps, hz_limit_of(fps, cap_text ? atof(cap_text) : 0, shown ? (int)((double)(gn1 - gn) / 1e7 / dt) : -1, load[0], load[1], load[2]), busy, c, free_mb, placed ? at : NULL);
        }
        if (since() - s_part.from_s >= CHAPTER_S) { chapter_end(); chapter_begin(); }
        fr = fr1; fu = fu1; gn = gn1; gc = gc1; dr = dr1;
        if (turn % WRITE_S == 0) flush();
    }
    chapter_end();
    const uint32_t all = s_level[0] + s_level[1] + s_level[2] + s_level[3] + s_level[4];
    put("#quadros");
    for (int i = 0; i < LEVELS; ++i) put("\t%u", s_level[i]);
    flush();
    put("\n#fim\t%.0f\t%u quadros\n", since(), all);
    flush();
    __atomic_store_n(&s_over, 1, __ATOMIC_RELEASE);
    return NULL;
}

void hz_diary_start(void)
{
    const char *e = getenv("HZ_DIARY");
    if (s_on || (e && !strcmp(e, "0"))) return;
    s_boot_ns = now_ns();
    time_t now = time(NULL);
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    localtime_r(&now, &tm);
    char stamp[32], path[160];
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
    look_back(stamp);
    keep_newest("partida-", KEEP - 1);
    keep_newest("queda-", KEEP);
    keep_newest("resumo-", KEEP - 1);
    snprintf(s_part_path, sizeof s_part_path, HZ_DIARY_DIR "/resumo-%s.txt", stamp);
    FILE *part = fopen(s_part_path, "wb");
    if (part) { fprintf(part, "inFAMOUS 2 no Switch 2, versao " INF2_VERSAO ": resumo da partida, a cada 5 minutos\n"); fclose(part); }
    snprintf(path, sizeof path, HZ_DIARY_DIR "/partida-%s.tsv", stamp);
    s_out = fopen(path, "wb");
    if (!s_out) { fprintf(stderr, "[diary] cannot write %s\n", path); return; }
    head(stamp);
    flush();
    pthread_t t;
    s_on = 1;
    if (pthread_create(&t, NULL, diary_thread, NULL) == 0) pthread_detach(t);
    else { s_on = 0; fprintf(stderr, "[diary] its thread could not start\n"); }
}
void hz_diary_stop(void)
{
    if (!s_on) return;
    s_stop = 1;
    for (int i = 0; i < 150 && !__atomic_load_n(&s_over, __ATOMIC_ACQUIRE); ++i) svcSleepThread(10000000ll);
    s_on = 0;
}
