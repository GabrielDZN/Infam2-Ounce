/* "Modo D" (hz2_dock.h): the GPU as fast as the console lets it run while it is in the hands; 561 MHz is the usual rate there.
 *
 * With a power cable in, the dock's 1007 MHz, nothing above it: even a PC's USB port is enough, though the battery goes on giving
 * nearly all of the power (0.1.6: 100 mA in, 0.9% a minute out). Without a cable the firmware holds the GPU back whatever clkrst
 * says (the same view, 0.1.6: 17.4 ms a frame with the cable, 28 without, "1007 MHz" both times), and pulling the cable with the
 * GPU at 1007 left the CPU at exactly half its set rate, 844 MHz. So the rate comes down the moment the cable goes, the CPU is
 * brought back, and then the GPU climbs step by step for as long as the CPU, whose real speed is measured, keeps its own.
 * Each step's GPU time goes to the log: it shows where the firmware's own limit is.
 *
 * It goes off by itself at HOT degrees and at LOW percent of a falling battery, and waits while the console is in the real dock,
 * where the system sets the rates. The cable is told by the input current psm allows, 0 without one; the charger's type is
 * "none" for a PC's port too. The rate outlives the process, so it is put back on every orderly way out (hz_quit.c, atexit). */
#include "hz2_dock.h"
#include "hz2_clocks.h"
#include <hz_lang.h>
#include <hz_launcher.h>
#include <hz_perf.h>
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { GPU, EMC, MODULES, HOT = 80, COOL = 70, LOW = 20, ENOUGH = 25, JUDGE_LOOKS = 15, FELL = 50, LOOK_MS = 250, FULL_LOOK = 8, SAY_LOOKS = 40, HAND_GPU_HZ = 561000000, STEPS = 24, STEP_LOOKS = 10 };
static const PcvModuleId s_module[MODULES] = {PcvModuleId_GPU, PcvModuleId_EMC};
static const u32 s_dock_hz[MODULES] = {1007250000u, 3200000000u};
static u32 s_hand_hz[MODULES];      /* what each had before; 0 = not raised */
static int s_wanted, s_running;
static int s_rests;                 /* it went off by itself, over the battery or the heat, and is to come back when that is over */
static Mutex s_lock;                /* the rates, s_info and s_text (all zero = unlocked) */
static hz2_dock_info s_info = {.charging = -1};
static char s_text[160];           /* in the player's language */
static u64 s_text_until;
static TsSession s_heat;
static int s_heat_open;
extern unsigned hz_battery_milli;   /* hz_tls.c */
static u32 s_step_hz[STEPS];        /* the GPU's rates from the hand's to the dock's */
static int s_steps;

int hz2_dock_cable(void)
{
    static int open_;
    if (!open_) open_ = R_SUCCEEDED(psmInitialize()) ? 1 : -1;
    PsmBatteryChargeInfoFields f = {0};
    if (open_ < 0 || R_FAILED(psmGetBatteryChargeInfoFields(&f))) return -1;
    return f.charger_input_current_limit > 0 || f.charger_type != PsmChargerType_Unconnected;
}

static u64 now_ns(void) { return armTicksToNs(armGetSystemTick()); }
static u32 rate_of(int m)
{
    ClkrstSession s;
    u32 hz = 0;
    if (R_FAILED(clkrstOpenSession(&s, s_module[m], 3))) return 0;
    if (R_FAILED(clkrstGetClockRate(&s, &hz))) hz = 0;
    clkrstCloseSession(&s);
    return hz;
}
static Result rate_set(int m, u32 hz)
{
    ClkrstSession s;
    Result rc = clkrstOpenSession(&s, s_module[m], 3);
    if (R_FAILED(rc)) return rc;
    rc = clkrstSetClockRate(&s, hz);
    clkrstCloseSession(&s);
    return rc;
}
static void say_as_it_is(const char *text)
{
    mutexLock(&s_lock);
    snprintf(s_text, sizeof s_text, "%s", text);
    s_text_until = now_ns() + 5000000000ull;
    mutexUnlock(&s_lock);
}
static void say(const char *text) { say_as_it_is(hz_t(text)); }

/* 1 = the GPU is at gpu_hz (or was above it); the memory goes with it only at the dock's rate */
static int raise(u32 gpu_hz)
{
    const u32 to[MODULES] = {gpu_hz, gpu_hz == s_dock_hz[GPU] ? s_dock_hz[EMC] : 0};
    mutexLock(&s_lock);
    for (int m = 0; m < MODULES; ++m) {
        const u32 was = rate_of(m);
        if (!was || was + 2000000u >= to[m]) continue;
        const Result rc = rate_set(m, to[m]);
        if (R_SUCCEEDED(rc) && !s_hand_hz[m]) s_hand_hz[m] = was;
        fprintf(stderr, "[hz2-dock] %s %u -> %u MHz: rc 0x%X, now %u\n", m == GPU ? "GPU" : "memory", (unsigned)(was / 1000000u),
                (unsigned)(to[m] / 1000000u), (unsigned)rc, (unsigned)(rate_of(m) / 1000000u));
    }
    const int ok = rate_of(GPU) + 2000000u >= gpu_hz;
    /* Already there at the first look: left over from a run that ended badly, so it still has to come down at the end. */
    if (ok && !s_hand_hz[GPU]) s_hand_hz[GPU] = HAND_GPU_HZ;
    mutexUnlock(&s_lock);
    return ok;
}
static void lower(void)
{
    mutexLock(&s_lock);
    for (int m = 0; m < MODULES; ++m) {
        if (!s_hand_hz[m]) continue;
        const Result rc = rate_set(m, s_hand_hz[m]);
        fprintf(stderr, "[hz2-dock] %s back to %u MHz: rc 0x%X\n", m == GPU ? "GPU" : "memory", (unsigned)(s_hand_hz[m] / 1000000u), (unsigned)rc);
        s_hand_hz[m] = 0;
    }
    mutexUnlock(&s_lock);
}

static void find_steps(void)
{
    u32 rates[64] = {0};
    s32 count = 0;
    PcvClockRatesListType type = PcvClockRatesListType_Invalid;
    ClkrstSession s;
    Result rc = clkrstOpenSession(&s, s_module[GPU], 3);
    if (R_SUCCEEDED(rc)) { rc = clkrstGetPossibleClockRates(&s, rates, 64, &type, &count); clkrstCloseSession(&s); }
    s_steps = 0;
    s_step_hz[s_steps++] = HAND_GPU_HZ;
    if (R_SUCCEEDED(rc) && type != PcvClockRatesListType_Range)
        for (s32 i = 0; i < count && s_steps < STEPS - 1; ++i)
            if (rates[i] > s_step_hz[s_steps - 1] + 2000000u && rates[i] + 2000000u < s_dock_hz[GPU]) s_step_hz[s_steps++] = rates[i];
    if (s_steps == 1) for (u32 hz = 600000000u; hz < s_dock_hz[GPU] - 20000000u; hz += 40000000u) s_step_hz[s_steps++] = hz;   /* a range: it snaps to its own */
    s_step_hz[s_steps++] = s_dock_hz[GPU];
    char list[256];
    int at = snprintf(list, sizeof list, "%s", R_FAILED(rc) ? "not told" : type == PcvClockRatesListType_Range ? "range" : "list");
    for (s32 i = 0; i < count && at < (int)sizeof list - 8; ++i) at += snprintf(list + at, sizeof list - at, " %u", (unsigned)(rates[i] / 1000000u));
    fprintf(stderr, "[hz2-dock] GPU rates: %s; %d steps\n", list, s_steps);
}
static int cpu_halved(void)
{
    unsigned set = 0;
    const unsigned real = hz2_clocks_measure(&set);
    return real && set && real * 4 < set * 3;
}
/* The CPU at its own rate again, after the GPU came down: 1 = it is */
static int cpu_back(void)
{
    for (int i = 0; i < 4; ++i) {
        svcSleepThread(200000000ll);
        if (!cpu_halved()) { if (i) fprintf(stderr, "[hz2-dock] the CPU has its own speed again (%d)\n", i); return 1; }
        if (i) hz2_clocks_again();
    }
    fprintf(stderr, "[hz2-dock] the CPU stays at half its speed\n");
    return 0;
}
/* The GPU on step n and nothing above it. */
static void go_to(int n)
{
    if (rate_of(GPU) > s_step_hz[n] + 2000000u || rate_of(EMC) + 2000000u >= s_dock_hz[EMC]) {
        mutexLock(&s_lock);
        if (!s_hand_hz[GPU]) s_hand_hz[GPU] = HAND_GPU_HZ;
        rate_set(GPU, s_step_hz[n]);
        if (s_hand_hz[EMC]) { rate_set(EMC, s_hand_hz[EMC]); s_hand_hz[EMC] = 0; }
        mutexUnlock(&s_lock);
    }
    if (n) raise(s_step_hz[n]);
    const u32 now = rate_of(GPU);   /* what it snapped to */
    if (now && now < s_step_hz[n]) s_step_hz[n] = now;
}
/* Without a cable: the climb, a look at a time. top: the highest step the CPU allowed (or may still allow). What each step took a
 * frame is kept: should a rate past the firmware's own limit make the GPU slower than a lower one, the lower one stays. */
static struct { int step, top, looks, bad, settled; hz_gpu_sum was; float ms[STEPS], draws[STEPS]; } s_climb;
static void climb_start(const char *why)
{
    memset(&s_climb, 0, sizeof s_climb);
    s_climb.top = s_steps - 1;
    go_to(0);
    fprintf(stderr, "[hz2-dock] no cable (%s): GPU to %u MHz\n", why, (unsigned)(rate_of(GPU) / 1000000u));
    cpu_back();
    s_climb.was = hz_perf_gpu_sum();
}
static int best_step(void)   /* of the ones climbed, if the picture was about the same all the while; else the top */
{
    int best = s_climb.top;
    for (int i = 0; i <= s_climb.top; ++i) {
        if (s_climb.ms[i] <= 0 || s_climb.draws[i] < 500 || s_climb.draws[i] < s_climb.draws[s_climb.top] * .95f || s_climb.draws[i] > s_climb.draws[s_climb.top] * 1.05f) return s_climb.top;
        if (s_climb.ms[i] < s_climb.ms[best]) best = i;
    }
    for (int i = 0; i < best; ++i) if (s_climb.ms[i] < s_climb.ms[best] * 1.03f) return i;   /* as good with less power */
    return best;
}
static int climb_look(void)   /* 1 = it has just settled */
{
    static unsigned said;
    if (s_climb.settled && ++s_climb.looks % 4) return 0;   /* the climb is over: once a second is enough */
    if (cpu_halved()) {
        if (++s_climb.bad < 2) return 0;
        const int was = s_climb.step;
        s_climb.top = was ? was - 1 : 0;
        s_climb.step = s_climb.top;
        go_to(s_climb.step);
        fprintf(stderr, "[hz2-dock] at %u MHz the console halves the CPU: back to %u MHz\n", (unsigned)(s_step_hz[was] / 1000000u), (unsigned)(rate_of(GPU) / 1000000u));
        const int back = cpu_back();
        s_climb.bad = s_climb.looks = 0;
        s_climb.was = hz_perf_gpu_sum();
        s_climb.settled = back || !s_climb.step;
        return s_climb.settled;
    }
    s_climb.bad = 0;
    if (s_climb.settled) {
        if (rate_of(GPU) + 2000000u < s_step_hz[s_climb.step]) go_to(s_climb.step);   /* sleep or the HOME menu lowered it */
        if (s_climb.looks < 40) return 0;
    } else if (++s_climb.looks < STEP_LOOKS) return 0;
    const hz_gpu_sum now = hz_perf_gpu_sum();
    const uint64_t frames = now.frames - s_climb.was.frames;
    const float ms = frames ? (float)((double)(now.ns - s_climb.was.ns) / 1e6 / (double)frames) : 0, draws = frames ? (float)(now.draws - s_climb.was.draws) / (float)frames : 0;
    if (!s_climb.settled || said++ % 6 == 0)
        fprintf(stderr, "[hz2-dock] %s %u MHz (step %u): CPU whole, GPU %.1f ms a frame, %.0f draws, %.1f fps\n", s_climb.settled ? "holding" : "step", (unsigned)(rate_of(GPU) / 1000000u),
                (unsigned)s_climb.step, (double)ms, (double)draws, (double)frames * 1000 / (s_climb.looks * LOOK_MS));
    s_climb.looks = 0;
    if (s_climb.settled) { s_climb.was = now; return 0; }
    s_climb.ms[s_climb.step] = ms; s_climb.draws[s_climb.step] = draws;
    if (s_climb.step < s_climb.top) go_to(++s_climb.step);
    else {
        s_climb.settled = 1;
        const int best = best_step();
        if (best != s_climb.step) { s_climb.step = best; go_to(best); }
    }
    svcSleepThread(100000000ll);
    s_climb.was = hz_perf_gpu_sum();
    return s_climb.settled;
}

/* Called with every look, 2 s apart: 1 = the charge holds or rises, 0 = it falls, -1 = not known yet. Judged over 30 s; the
 * console in full use loses some 0.4% in that time (0.1.3: 0.23% in 18 s). */
static int judge_battery(unsigned now_milli)
{
    static unsigned from, looks;
    static int verdict = -1;
    static u64 last;
    const u64 now = now_ns();
    if (!now_milli || now - last > 10000000000ull) { from = 0; verdict = -1; }   /* no reading, or a pause: from the start */
    last = now;
    if (!now_milli) return -1;
    if (!from || now_milli > from) { if (from) verdict = 1; from = now_milli; looks = 0; }
    else if (from - now_milli >= FELL) { verdict = 0; from = now_milli; looks = 0; }
    else if (++looks >= JUDGE_LOOKS) { verdict = 1; from = now_milli; looks = 0; }
    return verdict;
}
static void look(int state)
{
    hz2_dock_info i = {.state = state, .charging = -1};
    float heat = 0;
    i.battery = __atomic_load_n(&hz_battery_milli, __ATOMIC_RELAXED);
    i.charging = judge_battery(i.battery);
    if (s_heat_open && R_SUCCEEDED(tsSessionGetTemperature(&s_heat, &heat)) && heat > 0) i.celsius = (unsigned)(heat + .5f);
    i.gpu_mhz = rate_of(GPU) / 1000000u;
    i.cpu_mhz = hz2_clocks_measure(&i.cpu_set_mhz);
    hz_perf_clocks(i.cpu_set_mhz, i.gpu_mhz);
    mutexLock(&s_lock); s_info = i; mutexUnlock(&s_lock);
}
static void log_info(const char *when)
{
    hz2_dock_info i;
    hz2_dock_get(&i);
    fprintf(stderr, "[hz2-dock] %s: GPU %u MHz, memory %u MHz, CPU %u MHz (measured %u), %u C, battery %u.%02u%% %s\n", when, i.gpu_mhz, (unsigned)(rate_of(EMC) / 1000000u),
            i.cpu_set_mhz, i.cpu_mhz, i.celsius, i.battery / 1000u, i.battery % 1000u / 10u,
            i.charging < 0 ? "(not judged yet)" : i.charging ? "holding" : "falling");
}
static void give_up(const char *text)
{
    __atomic_store_n(&s_wanted, 0, __ATOMIC_RELEASE);
    say(text);
}
static void rest(const char *text, const char *plain)   /* a player who never turned it on is told what it means */
{
    s_rests = !hz_dev();
    give_up(s_rests ? plain : text);
}

static void keeper(void *unused)
{
    (void)unused;
    if (R_FAILED(clkrstInitialize())) {
        mutexLock(&s_lock); s_info.state = HZ2_DOCK_REFUSED; mutexUnlock(&s_lock);
        give_up("MODO D: O CONSOLE RECUSOU");
        for (;;) svcSleepThread(1000000000ll);
    }
    s_heat_open = R_SUCCEEDED(tsInitialize()) && R_SUCCEEDED(tsOpenSession(&s_heat, TsDeviceCode_LocationExternal));
    look(HZ2_DOCK_ASKING);
    log_info("before");
    find_steps();
    int on = 0, told = 0, cable = 1;
    for (unsigned turn = 0;; ++turn, svcSleepThread(LOOK_MS * 1000000ll)) {
        int want = __atomic_load_n(&s_wanted, __ATOMIC_ACQUIRE);
        if (want && (!on || turn % FULL_LOOK == 0)) {
            look(on ? HZ2_DOCK_ON : HZ2_DOCK_ASKING);
            if (s_info.charging == 0 && s_info.battery < LOW * 1000u) { rest("MODO D DESLIGADO: BATERIA BAIXA", "BATERIA BAIXA: DESEMPENHO REDUZIDO"); want = 0; }
            else if (s_info.celsius >= HOT) { rest("MODO D DESLIGADO: CONSOLE QUENTE", "CONSOLE QUENTE: DESEMPENHO REDUZIDO"); want = 0; }
        }
        if (s_rests && !want && !on && turn % (4 * FULL_LOOK) == 0) {
            look(HZ2_DOCK_OFF);
            if (s_info.celsius <= COOL && (s_info.charging == 1 || s_info.battery >= ENOUGH * 1000u)) {
                s_rests = 0; want = 1;
                __atomic_store_n(&s_wanted, 1, __ATOMIC_RELEASE);
                fprintf(stderr, "[hz2-dock] back after a rest\n");
            }
        }
        const int docked = appletGetOperationMode() == AppletOperationMode_Console;
        const int may = want && !docked;
        if (!want || !docked) told = 0;
        else if (!told) { told = 1; if (hz_dev()) say("MODO D: JÁ ESTÁ NO DOCK"); }
        const int had = cable;
        if (may) { cable = hz2_dock_cable(); if (cable < 0) cable = had; }
        if (may && !cable) {
            const int first = !on || had, settled = first ? 0 : climb_look();
            if (first) { climb_start(on ? "it was pulled" : "the start"); on = 1; }
            if (first || settled || turn % FULL_LOOK == 0) look(HZ2_DOCK_ON);
            if (settled) {
                log_info("settled");
                char text[160];
                snprintf(text, sizeof text, hz_t("MODO D LIGADO: GPU %u, CPU %u MHZ"), s_info.gpu_mhz, s_info.cpu_mhz);
                if (hz_dev()) say_as_it_is(text);
            }
        } else if (may && (!on || !had || turn % FULL_LOOK == 0)) {   /* again now and then: sleep and the HOME menu may have lowered it */
            if (on && !had) fprintf(stderr, "[hz2-dock] a cable: the dock's rate\n");
            const int ok = raise(s_dock_hz[GPU]);
            if (!on && !ok) {
                lower();
                give_up("MODO D: O CONSOLE RECUSOU");
                look(HZ2_DOCK_REFUSED); log_info("refused");
                continue;
            }
            if (!on) {
                on = 1;
                svcSleepThread(300000000ll);   /* the firmware settles before the CPU is timed */
                look(HZ2_DOCK_ON); log_info("on");
                char text[160];
                snprintf(text, sizeof text, hz_t("MODO D LIGADO: GPU %u, CPU %u MHZ"), s_info.gpu_mhz, s_info.cpu_mhz);
                if (hz_dev()) say_as_it_is(text);
            }
        } else if (!may && on) {
            on = 0;
            if (docked) { mutexLock(&s_lock); memset(s_hand_hz, 0, sizeof s_hand_hz); mutexUnlock(&s_lock); }   /* the system's own rates now */
            else lower();
            if (!want && now_ns() >= s_text_until && hz_dev()) say("MODO D DESLIGADO");
            look(want ? HZ2_DOCK_ASKING : HZ2_DOCK_OFF); log_info("off");
        } else if (!want && !on && s_info.state != HZ2_DOCK_REFUSED && s_info.state != HZ2_DOCK_OFF) look(HZ2_DOCK_OFF);
        if (on && turn % SAY_LOOKS == 0) log_info("still on");
    }
}

void hz2_dock_toggle(void)
{
    static Thread t;
    if (!__atomic_exchange_n(&s_running, 1, __ATOMIC_ACQ_REL)) {
        if (R_FAILED(threadCreate(&t, keeper, NULL, NULL, 0x8000, 0x2C, -2)) || R_FAILED(threadStart(&t))) {
            __atomic_store_n(&s_running, 0, __ATOMIC_RELEASE);
            fprintf(stderr, "[hz2-dock] no thread\n");
            return;
        }
    }
    const int on = !__atomic_load_n(&s_wanted, __ATOMIC_ACQUIRE);
    if (on) { mutexLock(&s_lock); s_info.state = HZ2_DOCK_ASKING; mutexUnlock(&s_lock); }
    s_rests = 0;
    if (hz_dev()) say(on ? "MODO D: LIGANDO..." : "MODO D: DESLIGANDO...");
    if (!on) s_text_until = 0;
    __atomic_store_n(&s_wanted, on, __ATOMIC_RELEASE);
}
void hz2_dock_auto(void)
{
    static int done;
    const char *e = getenv("HZ_DOCK_AUTO");
    if (done || !e || strcmp(e, "1")) return;
    done = 1;
    if (!__atomic_load_n(&s_wanted, __ATOMIC_ACQUIRE)) hz2_dock_toggle();
}
void hz2_dock_get(hz2_dock_info *out)
{
    if (!__atomic_load_n(&s_running, __ATOMIC_ACQUIRE)) { *out = (hz2_dock_info){.charging = -1}; return; }
    mutexLock(&s_lock); *out = s_info; mutexUnlock(&s_lock);
}
int hz2_dock_banner(char *text, unsigned size)
{
    if (!__atomic_load_n(&s_running, __ATOMIC_ACQUIRE) || now_ns() >= s_text_until) return 0;
    mutexLock(&s_lock); snprintf(text, size, "%s", s_text); mutexUnlock(&s_lock);
    return 1;
}
void hz2_dock_restore(void)
{
    if (!__atomic_load_n(&s_running, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&s_wanted, 0, __ATOMIC_RELEASE);
    lower();
}
