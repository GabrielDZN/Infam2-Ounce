/* "Modo D" (hz2_dock.h): the GPU at the dock's rate, 1007 MHz instead of 561, while the console is in the hands.
 *
 * Nothing goes above what the console itself uses in the dock. The CPU keeps the rate of hz2_clocks.c, but its real speed is
 * measured and shown: the notes that file goes by say that the firmware may then run the CPU at half its set rate, and
 * clkrst does not report that. The memory is only raised if it is below the dock's rate (it already read 3200 MHz in hand).
 *
 * It goes off by itself at HOT degrees and at LOW percent of a falling battery, and waits while the console is in the real dock,
 * where the system sets the rates. Whether the console is on its charger is told by the charge itself: psmGetChargerType went on
 * saying "charging" with the charger pulled out and the charge falling (console, 0.1.3).
 * The rate outlives the process, so it is put back on every orderly way out (hz_quit.c, atexit). */
#include "hz2_dock.h"
#include "hz2_clocks.h"
#include <hz_lang.h>
#include <hz_launcher.h>
#include <hz_perf.h>
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { GPU, EMC, MODULES, HOT = 80, COOL = 70, LOW = 20, ENOUGH = 25, JUDGE_LOOKS = 15, FELL = 50, LOOK_MS = 250, FULL_LOOK = 8, SAY_LOOKS = 40, HAND_GPU_HZ = 561000000 };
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

/* 1 = both are at the dock's rate (or were above it) */
static int raise(void)
{
    mutexLock(&s_lock);
    for (int m = 0; m < MODULES; ++m) {
        const u32 was = rate_of(m);
        if (!was || was + 2000000u >= s_dock_hz[m]) continue;
        const Result rc = rate_set(m, s_dock_hz[m]);
        if (R_SUCCEEDED(rc) && !s_hand_hz[m]) s_hand_hz[m] = was;
        fprintf(stderr, "[hz2-dock] %s %u -> %u MHz: rc 0x%X, now %u\n", m == GPU ? "GPU" : "memory", (unsigned)(was / 1000000u),
                (unsigned)(s_dock_hz[m] / 1000000u), (unsigned)rc, (unsigned)(rate_of(m) / 1000000u));
    }
    const int ok = rate_of(GPU) + 2000000u >= s_dock_hz[GPU];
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
    int on = 0, told = 0;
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
        if (may && (!on || turn % FULL_LOOK == 0)) {   /* again now and then: sleep and the HOME menu may have lowered it */
            const int ok = raise();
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
