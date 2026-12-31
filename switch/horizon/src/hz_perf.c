/* The performance meter (hz_perf.h). */
#include <hz_perf.h>
#include <hz_lang.h>
#include <hz_diary.h>
#include <hz_capture.h>
#include <hz_fps_hud.h>
#include <hz_layer.h>
#include <hz_limit.h>
#include "hz_place_table.h"
#ifdef __SWITCH2__
#include "hz2_dock.h"
#endif
#include <switch.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __SWITCH2__
#include <switch2/memory/heap.h>
#endif

enum { BINS = 512 };   /* frame times in 0.5 ms steps, the last one = 255.5 ms and more */
static volatile uint32_t s_bin[BINS];
static volatile uint64_t s_gpu_ns, s_gpu_frames, s_gpu_draws;
static volatile unsigned s_draws;   /* the last finished frame's */
static volatile unsigned s_cpu_mhz, s_gpu_mhz;
static volatile int s_reset;
static volatile uint32_t s_worst_us;   /* the longest frame since it was last asked */
static Mutex s_lock;
static hz_menu_view s_view;

void hz_perf_reset(void) { __atomic_store_n(&s_reset, 1, __ATOMIC_RELEASE); }
void hz_perf_clocks(unsigned cpu, unsigned gpu) { s_cpu_mhz = cpu; s_gpu_mhz = gpu; }
void hz_perf_clocks_get(unsigned *cpu, unsigned *gpu) { *cpu = s_cpu_mhz; *gpu = s_gpu_mhz; }
hz_gpu_sum hz_perf_gpu_sum(void) { return (hz_gpu_sum){__atomic_load_n(&s_gpu_ns, __ATOMIC_RELAXED), __atomic_load_n(&s_gpu_frames, __ATOMIC_RELAXED), __atomic_load_n(&s_gpu_draws, __ATOMIC_RELAXED)}; }
void hz_perf_gpu_us(double us, unsigned draws)
{
    hz_capture_gpu(us, draws);
    hz_diary_gpu(us, draws);
    s_draws = draws;
    if (!(us > 0 && us < 1e6)) return;
    __atomic_add_fetch(&s_gpu_ns, (uint64_t)(us * 1000.0), __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_gpu_frames, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_gpu_draws, draws, __ATOMIC_RELAXED);
}
void hz_perf_frame(uint64_t ns, uint64_t guest)   /* one presenting thread */
{
    static uint64_t last_ns, last_guest;
    if (guest == last_guest) return;              /* the same game frame shown again */
    if (last_ns && ns > last_ns && guest > last_guest) {
        const uint32_t us = (uint32_t)((ns - last_ns) / (guest - last_guest) / 1000u);
        if (us > s_worst_us) s_worst_us = us;
        const uint64_t half_ms = (ns - last_ns) / (guest - last_guest) / 500000u;
        __atomic_add_fetch(&s_bin[half_ms < BINS ? half_ms : BINS - 1], (uint32_t)(guest - last_guest), __ATOMIC_RELAXED);
        hz_capture_frame(ns - last_ns, guest - last_guest);
        hz_diary_frame(ns - last_ns, guest - last_guest);
    }
    last_ns = ns; last_guest = guest;
}

static uint8_t bar(int pct) { return (uint8_t)(1 + (pct < 0 ? 0 : pct > 100 ? 100 : pct)); }

/* The busiest thread of each kind that can hold a frame back, in % of one core since the last call. */
uint32_t hz_thread_cpu_snapshot(uint64_t *ticks, uint8_t *cls, uint32_t max);   /* hz_tls.c */
void hz_perf_tasks(hz_task_times *k, int load[3])
{
    enum { SLOTS = HZ_TASK_SLOTS };
    int *const main_ = &load[0], *const draw = &load[1], *const record = &load[2];
    uint64_t *const was = k->was, at = k->at;
    const uint32_t known = k->known;
    uint64_t ticks[SLOTS];
    uint8_t cls[SLOTS];
    const uint32_t n = hz_thread_cpu_snapshot(ticks, cls, SLOTS);
    const uint64_t now = armGetSystemTick(), span = at ? now - at : 0;
    *main_ = *draw = *record = 0;
    for (uint32_t i = 0; i < n; ++i) {   /* UINT64_MAX = the thread has ended */
        int *const top = cls[i] == HZ_CLS_MAIN ? main_ : cls[i] == HZ_CLS_RSX ? draw : cls[i] == HZ_CLS_VKREC ? record : NULL;
        if (top && span && i < known && ticks[i] != UINT64_MAX && was[i] != UINT64_MAX && ticks[i] >= was[i]) {
            const uint64_t pct = ((ticks[i] - was[i]) * 100 + span / 2) / span;
            if ((int)pct > *top) *top = pct > 100 ? 100 : (int)pct;
        }
        was[i] = ticks[i];
    }
    k->known = n; k->at = now;
}

/* the share of the last window each core was not idle: the counter is readable only from the core itself */
void hz_perf_cores(hz_core_times *k, int busy[8])
{
    uint64_t *const idle_was = k->idle, *const at = k->at;
    for (int c = 0; c < 8; ++c) {
        u64 idle = 0;
        busy[c] = -1;
        if (!(hz_core_mask >> c & 1) || R_FAILED(svcSetThreadCoreMask(CUR_THREAD_HANDLE, c, 1u << c))) continue;
        const uint64_t now = armGetSystemTick();
        if (R_FAILED(svcGetInfo(&idle, InfoType_IdleTickCount, INVALID_HANDLE, (u64)-1))) continue;
        if (at[c] && now > at[c]) {
            const uint64_t span = now - at[c], rest = idle - idle_was[c];
            busy[c] = (int)(100 - (rest > span ? span : rest) * 100 / span);
        }
        idle_was[c] = idle; at[c] = now;
    }
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, -2, (u32)hz_core_mask);
}

/* How long this session has been played: from the game's first picture, without sleep and the HOME menu (the process stands still
 * then, so a gap between two looks counts as one look). */
static uint64_t s_played_ns;
static void played(char *out, size_t size)
{
    char before[24];
    hz_cells(before, sizeof before, hz_t("JOGANDO"));
    const unsigned s = (unsigned)(s_played_ns / 1000000000ull);
    if (s < 3600) snprintf(out, size, "%s %u:%02u", before, s / 60, s % 60);
    else snprintf(out, size, "%s %u:%02u:%02u", before, s / 3600, s / 60 % 60, s % 60);
}
static void place(hz_menu_view *v, int cols)
{
    const char *side = getenv("HZ_HUD_SIDE");   /* the game's energy bar is in the upper left corner */
    memset(v, 0, sizeof *v);
    v->open = 1; v->cols = cols; v->bar_at = 14;
    v->place = side && !strcmp(side, "esquerda") ? HZ_MENU_TOP_LEFT : HZ_MENU_TOP_RIGHT;
}
static void *perf_thread(void *unused)
{
    (void)unused;
    static hz_core_times core_times;
    svcSetThreadPriority(threadGetCurHandle(), 44);
    uint64_t t_was = armTicksToNs(armGetSystemTick()), f_was = hz_guest_frame_count(), t0 = t_was, f0 = f_was, gpu_was = 0, gf_was = 0;
    uint64_t looked = t_was;
    for (;;) {
        svcSleepThread(1000000000ll);
        const uint64_t t = armTicksToNs(armGetSystemTick()), f = hz_guest_frame_count();
        if (f) s_played_ns += t - looked < 3000000000ull ? t - looked : 1000000000ull;
        looked = t;
        const int level = hz_menu_hud_on();
        const uint32_t worst_us = __atomic_exchange_n(&s_worst_us, 0, __ATOMIC_RELAXED);
        if (level == HZ_HUD_OFF) continue;
        const double dt = (double)(t - t_was) / 1e9;
        const double fps = dt > 0 ? (double)(f - f_was) / dt : 0;
        if (__atomic_exchange_n(&s_reset, 0, __ATOMIC_ACQ_REL) || dt > 3.0) {   /* changed, or the console slept / the meter was off */
            t0 = t; f0 = f;
            for (int i = 0; i < BINS; ++i) __atomic_store_n(&s_bin[i], 0, __ATOMIC_RELAXED);
        }
        const uint64_t gn = __atomic_load_n(&s_gpu_ns, __ATOMIC_RELAXED), gf = __atomic_load_n(&s_gpu_frames, __ATOMIC_RELAXED);
        const int gpu = gf > gf_was && dt > 0 ? (int)((double)(gn - gpu_was) / 1e7 / dt + 0.5) : -1;
        const double gpu_ms = gf > gf_was ? (double)(gn - gpu_was) / 1e6 / (double)(gf - gf_was) : 0;
        gpu_was = gn; gf_was = gf; t_was = t; f_was = f;
        if (level != HZ_HUD_FULL) {   /* the two small ones: nothing else is measured for them */
            hz_menu_view v;
            place(&v, level == HZ_HUD_SIMPLE ? 7 : 18);
            const int end = snprintf(v.text[0], sizeof v.text[0], "%.0f FPS", fps);
            if (level == HZ_HUD_MEDIUM) {
                v.value_at[0] = 8;
                if (fps > 0 && end < 8) snprintf(v.text[0] + end, sizeof v.text[0] - (size_t)end, "%*s%6.1f ms", 8 - end, "", 1000.0 / fps);
                char worst[9];
                hz_cells(worst, sizeof worst, hz_t("PIOR"));
                snprintf(v.text[1], sizeof v.text[1], "%-8s%6.1f ms", worst, worst_us / 1000.0);
                played(v.text[2], sizeof v.text[2]);
                v.style[1] = v.style[2] = HZ_MENU_HINT;
            }
            v.rows = level == HZ_HUD_SIMPLE ? 1 : 3;
            mutexLock(&s_lock); s_view = v; mutexUnlock(&s_lock);
            continue;
        }
        uint64_t total = 0, slow = 0;
        double low = 0;
        for (int i = 0; i < BINS; ++i) total += __atomic_load_n(&s_bin[i], __ATOMIC_RELAXED);
        for (int i = BINS - 1; i > 0 && total >= 100; --i)
            if ((slow += __atomic_load_n(&s_bin[i], __ATOMIC_RELAXED)) * 100 >= total) { low = 2000.0 / (i + 0.5); break; }
        int busy[8], sum = 0, n = 0, top = 0;
        hz_perf_cores(&core_times, busy);
        for (int c = 0; c < 8; ++c) if (busy[c] >= 0) { sum += busy[c]; ++n; if (busy[c] > top) top = busy[c]; }

        int load[3];   /* the main task, the draw task, the Vulkan recorder */
        static hz_task_times task_times;
        hz_perf_tasks(&task_times, load);
        static hz_limit_hold hold;
        const char *cap = getenv("PS3RECOMP_FPS_CAP");
        const int limit = dt > 3.0 ? hold.shown : hz_limit_steady(&hold, hz_limit_of(fps, cap ? atof(cap) : 0, gpu, load[0], load[1], load[2]));

        hz_menu_view v;
        int r = 0;
        char mean[8], name[24], words[64];
        place(&v, 27);
        hz_cells(mean, sizeof mean, hz_t("méd"));
        int o = snprintf(v.text[r], sizeof v.text[r], "%4.1f FPS ", fps);
        v.value_at[r] = (uint8_t)o;
        if (t > t0) o += snprintf(v.text[r] + o, sizeof v.text[r] - (size_t)o, " %s %.1f", mean, (double)(f - f0) * 1e9 / (double)(t - t0));
        if (low > 0) snprintf(v.text[r] + o, sizeof v.text[r] - (size_t)o, " 1%% %.0f", low);
        v.style[r++] = HZ_MENU_TITLE;
        for (int c = 0; c < 8; ++c) if (busy[c] >= 0) {
            v.bar[r] = bar(busy[c]);
            snprintf(words, sizeof words, hz_t("Núcleo %d"), c);
            hz_cells(name, 10, words);
            snprintf(v.text[r++], sizeof v.text[0], "%-9s%3d%%", name, busy[c]);
        }
        if (gpu >= 0) { v.bar[r] = bar(gpu); snprintf(v.text[r++], sizeof v.text[0], "GPU      %3d%%", gpu > 100 ? 100 : gpu); }
        else snprintf(v.text[r++], sizeof v.text[0], "GPU       --");
        u64 all = 0;
        svcGetInfo(&all, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
#ifdef __SWITCH2__
        const u64 spare = heapGetFreeSize();   /* the process holds all of its memory from the start: what is not handed out */
#else
        u64 used = 0;
        svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
        const u64 spare = all > used ? all - used : 0;
#endif
        const u64 taken = all > spare ? all - spare : 0;
        if (all) { v.bar[r] = bar((int)(taken * 100 / all)); snprintf(v.text[r++], sizeof v.text[0], "RAM      %3d%%", (int)(taken * 100 / all)); }
        snprintf(v.text[r], sizeof v.text[r], "%.1f ms  %u MHz  %.1f GB", gpu_ms, s_cpu_mhz, (double)taken / 1073741824.0);
        v.style[r++] = HZ_MENU_HINT;
        played(v.text[r], sizeof v.text[r]);
        v.style[r++] = HZ_MENU_HINT;
        snprintf(words, sizeof words, hz_t("%u desenhos"), s_draws);
        hz_cells(v.text[r], 28, words);
        v.style[r++] = HZ_MENU_HINT;
#ifdef __SWITCH2__
        hz2_dock_info dock;
        hz2_dock_get(&dock);
        if (dock.state == HZ2_DOCK_ON) {   /* the CPU as measured: red when it runs well under its set rate */
            snprintf(v.text[r], sizeof v.text[r], "D  GPU %u  CPU %u  %uC", dock.gpu_mhz, dock.cpu_mhz, dock.celsius);
            v.style[r++] = dock.cpu_mhz * 4 < dock.cpu_set_mhz * 3 ? HZ_MENU_ALARM : HZ_MENU_CALM;
        } else if (dock.state != HZ2_DOCK_OFF) {
            snprintf(words, sizeof words, "%s%s", dock.state == HZ2_DOCK_ASKING ? "D?" : "D!  ", dock.state == HZ2_DOCK_ASKING ? "" : hz_t("RECUSADO"));
            hz_cells(v.text[r], 28, words);
            v.style[r++] = HZ_MENU_HINT;
        }
#endif

        static const struct { const char *verdict, *who; uint8_t style; } says[] = {
            [HZ_LIMIT_NONE] = {"SEM GARGALO", NULL, HZ_MENU_TITLE},
            [HZ_LIMIT_CPU_MAIN] = {"CPU GARGALANDO", "TAREFA PRINCIPAL", HZ_MENU_ALARM},
            [HZ_LIMIT_CPU_DRAW] = {"CPU GARGALANDO", "TAREFA DOS DESENHOS", HZ_MENU_ALARM},
            [HZ_LIMIT_CPU_RECORD] = {"CPU GARGALANDO", "TAREFA DO VULKAN", HZ_MENU_ALARM},
            [HZ_LIMIT_GPU] = {"GPU GARGALANDO", "GPU", HZ_MENU_ALARM},
            [HZ_LIMIT_CAP] = {"LIMITE DE FPS", NULL, HZ_MENU_CALM}};
        const int culprit = limit == HZ_LIMIT_GPU ? gpu > 100 ? 100 : gpu : limit >= HZ_LIMIT_CPU_MAIN && limit <= HZ_LIMIT_CPU_RECORD ? load[limit - HZ_LIMIT_CPU_MAIN] : 0;
        hz_cells(v.text[r], 28, hz_t(says[limit].verdict));
        v.style[r++] = says[limit].style;
        if (says[limit].who) {
            snprintf(words, sizeof words, "%s %d%%", hz_t(says[limit].who), culprit < 0 ? 0 : culprit);
            hz_cells(v.text[r], 28, words);
            v.style[r++] = HZ_MENU_HINT;
        }
        v.rows = r;
        mutexLock(&s_lock); s_view = v; mutexUnlock(&s_lock);
        static unsigned logged;
        if (++logged % 10 == 0)
            fprintf(stderr, "[perf] fps %.1f mean %.1f low1%% %.1f cpu %d%% top core %d%% gpu %d%% (%.1f ms) heap free %llu MiB limit: %s, main %d%% rsx %d%% vkrec %d%%\n", fps,
                    t > t0 ? (double)(f - f0) * 1e9 / (double)(t - t0) : 0.0, low, n ? sum / n : -1, top, gpu, gpu_ms, (unsigned long long)(spare >> 20), says[limit].verdict,
                    load[0], load[1], load[2]);
    }
    return NULL;
}

int hz_perf_view(hz_menu_view *view)
{
    if (hz_menu_hud_on() == HZ_HUD_OFF) return 0;
    mutexLock(&s_lock); *view = s_view; mutexUnlock(&s_lock);
    return view->rows > 0;
}

void hz_perf_start(void)
{
    static int started;
    pthread_t t;
    if (started) return;
    started = 1;
    mutexInit(&s_lock);
    if (pthread_create(&t, NULL, perf_thread, NULL) == 0) pthread_detach(t);
    else fprintf(stderr, "[perf] the meter's thread could not start\n");
}
