/* The docked mode in the hands (hz2_dock.h), on by itself with external power: the GPU as fast as the console lets it run while it is
 * handheld, where 561 MHz is the usual rate. Nothing to choose, no button (HZ_DOCKED=0 in env.txt leaves the rates alone).
 *
 * With external power: the dock's rates, GPU 1007 and memory 3200 MHz, nothing above them; even a PC's USB port is enough.
 * On battery the firmware runs the CPU at exactly half its set rate, which clkrst does not report, as soon as the GPU or the
 * memory is above the handheld rate (561 and 2133 MHz): fastcars-recomp-nx2 measured it with the memory alone at 3200, and KaiKart
 * keeps both down on battery for it. Here it cost 0.0.18 and 0.1.7 half of the CPU: the memory was at 3200 when the port opened
 * (the rates outlive the program that set them) and nothing put it down. So both go to the handheld rates as the port opens
 * (hz2_dock_calm), when the power goes and on the way out, and the CPU's real speed is measured all along. On battery the GPU
 * stays there too: one step up, 612 MHz, was enough to halve the CPU (0.1.8).
 *
 * External power: psm's input current limit is 100 mA with a PC's port but 0 with a wall charger (0.1.7), so the charger's type and
 * "enough power" are asked too, a battery that goes up says it whatever psm says, and a CPU at half its speed says the opposite.
 *
 * It goes off by itself at HOT degrees and at LOW percent of a falling battery, and waits while the console is in the real dock,
 * where the system sets the rates. The rates are put back on every orderly way out (hz_quit.c, atexit). */
#include "hz2_dock.h"
#include "hz2_clocks.h"
#include <hz_diary.h>
#include <hz_lang.h>
#include <hz_perf.h>
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { GPU, EMC, MODULES, HOT = 80, COOL = 70, LOW = 20, ENOUGH = 25, JUDGE_LOOKS = 15, FELL = 50, LOOK_MS = 250, FULL_LOOK = 8, SAY_LOOKS = 40, STEPS = 24, STEP_LOOKS = 10, ROSE = 60, AGAIN_LOOKS = 120 };
#define HAND_GPU_HZ 561000000u
#define HAND_EMC_HZ 2133000000u
#define BATTERY_TOP_HZ 770000000u   /* the highest rate tried on battery */
#define NEAR 2000000u
static const PcvModuleId s_module[MODULES] = {PcvModuleId_GPU, PcvModuleId_EMC};
static const u32 s_dock_hz[MODULES] = {1007250000u, 3200000000u};
static const u32 s_hand_hz[MODULES] = {HAND_GPU_HZ, HAND_EMC_HZ};
static int s_wanted, s_running;
static int s_rests;                 /* it went off by itself, over the battery or the heat, and is to come back when that is over */
static Mutex s_lock;                /* the rates, s_info and s_text (all zero = unlocked) */
static hz2_dock_info s_info = {.charging = -1, .cable = -1};
static char s_text[160];           /* in the player's language */
static u64 s_text_until;
static TsSession s_heat;
static int s_heat_open;
extern unsigned hz_battery_milli;   /* hz_tls.c */
static u32 s_step_hz[STEPS];        /* the GPU's rates from the hand's to the dock's */
static int s_steps;

/* What psm says about the power, as bits; every change goes to the log with all there is. -1 = it does not answer. */
static int power_signs(void)
{
    static int open_, last = -2;
    if (!open_) open_ = R_SUCCEEDED(psmInitialize()) ? 1 : -1;
    PsmBatteryChargeInfoFields f;
    PsmChargerType type = PsmChargerType_Unconnected;
    bool enough = false;
    memset(&f, 0, sizeof f);
    if (open_ < 0) return -1;
    const Result fields = psmGetBatteryChargeInfoFields(&f), typed = psmGetChargerType(&type), told = psmIsEnoughPowerSupplied(&enough);
    if (R_FAILED(fields) && R_FAILED(typed) && R_FAILED(told)) return -1;
    const int signs = (f.charger_input_current_limit > 0) | (f.charger_type != PsmChargerType_Unconnected) << 1 |
                      (R_SUCCEEDED(typed) && type != PsmChargerType_Unconnected) << 2 | (R_SUCCEEDED(told) && enough) << 3;
    const int all = signs | f.battery_charging << 4 | (int)(f.usb_charger_type & 255) << 8 | (int)(f.usb_power_role & 15) << 16 | (int)(f.vdd50_state & 15) << 20;
    if (all != __atomic_exchange_n(&last, all, __ATOMIC_ACQ_REL))
        fprintf(stderr, "[hz2-dock] power: signs %X (limit %u mA at %u mV, type %d, asked type %d, enough %d), charging %d, usb type %u role %u, vdd50 %d, in %u fast %u mA, rc 0x%X 0x%X 0x%X\n",
                signs, (unsigned)f.charger_input_current_limit, (unsigned)f.charger_input_voltage_limit, (int)f.charger_type, (int)type, enough, f.battery_charging, (unsigned)f.usb_charger_type,
                (unsigned)f.usb_power_role, (int)f.vdd50_state, (unsigned)f.input_current_limit, (unsigned)f.fast_charge_current_limit, (unsigned)fields, (unsigned)typed, (unsigned)told);
    return signs;
}
int hz2_dock_cable(void) { const int signs = power_signs(); return signs < 0 ? -1 : signs != 0; }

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
static int heavy(void) { const char *e = getenv("PS3RECOMP_RENDER_SCALE"); return e && atof(e) > 1.1; }   /* 1080p, chosen with the charger in */
static void say(const char *text)
{
    mutexLock(&s_lock);
    snprintf(s_text, sizeof s_text, "%s", hz_t(text));
    s_text_until = now_ns() + 5000000000ull;
    mutexUnlock(&s_lock);
}

/* 1 = the GPU is at gpu_hz (or was above it); the memory goes with it only at the dock's rate */
static int raise(u32 gpu_hz)
{
    const u32 to[MODULES] = {gpu_hz, gpu_hz == s_dock_hz[GPU] ? s_dock_hz[EMC] : 0};
    mutexLock(&s_lock);
    for (int m = 0; m < MODULES && __atomic_load_n(&s_wanted, __ATOMIC_ACQUIRE); ++m) {   /* not after hz2_dock_restore */
        const u32 was = rate_of(m);
        if (!was || was + NEAR >= to[m]) continue;
        const Result rc = rate_set(m, to[m]);
        fprintf(stderr, "[hz2-dock] %s %u -> %u MHz: rc 0x%X, now %u\n", m == GPU ? "GPU" : "memory", (unsigned)(was / 1000000u),
                (unsigned)(to[m] / 1000000u), (unsigned)rc, (unsigned)(rate_of(m) / 1000000u));
    }
    const int ok = rate_of(GPU) + NEAR >= gpu_hz;
    mutexUnlock(&s_lock);
    return ok;
}
/* Down to the handheld rates, whoever raised them: 1 = something was above */
static int lower(void)
{
    int found = 0;
    mutexLock(&s_lock);
    for (int m = MODULES; m--;) {
        const u32 was = rate_of(m);
        if (was <= s_hand_hz[m] + NEAR) continue;
        const Result rc = rate_set(m, s_hand_hz[m]);
        fprintf(stderr, "[hz2-dock] %s %u -> %u MHz (handheld): rc 0x%X, now %u\n", m == GPU ? "GPU" : "memory", (unsigned)(was / 1000000u),
                (unsigned)(s_hand_hz[m] / 1000000u), (unsigned)rc, (unsigned)(rate_of(m) / 1000000u));
        found = 1;
    }
    mutexUnlock(&s_lock);
    return found;
}
void hz2_dock_calm(void)
{
    if (appletGetOperationMode() == AppletOperationMode_Console || R_FAILED(clkrstInitialize())) return;
    unsigned set = 0;
    const unsigned gpu = rate_of(GPU) / 1000000u, emc = rate_of(EMC) / 1000000u, before = hz2_clocks_measure(&set);
    const int found = lower();
    if (found) svcSleepThread(300000000ll);
    fprintf(stderr, "[hz2-dock] at start: GPU %u, memory %u MHz, CPU measured %u; %s", gpu, emc, before, found ? "" : "nothing above the handheld rates\n");
    if (found) fprintf(stderr, "with the handheld rates it measures %u\n", hz2_clocks_measure(&set));
    power_signs();
    clkrstExit();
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
            if (rates[i] > s_step_hz[s_steps - 1] + NEAR && rates[i] + NEAR < s_dock_hz[GPU]) s_step_hz[s_steps++] = rates[i];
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
/* On battery: the GPU on step n, the memory at the handheld rate. */
static void go_to(int n)
{
    if (!n || rate_of(EMC) > HAND_EMC_HZ + NEAR) lower();
    if (!n) return;
    mutexLock(&s_lock);
    if (rate_of(GPU) > s_step_hz[n] + NEAR) rate_set(GPU, s_step_hz[n]);
    mutexUnlock(&s_lock);
    raise(s_step_hz[n]);
    const u32 now = rate_of(GPU);   /* what it snapped to */
    if (now > HAND_GPU_HZ + NEAR && now < s_step_hz[n]) s_step_hz[n] = now;
}
/* Without a cable: the climb, a look at a time. top: the highest step the CPU allowed (or may still allow). What each step took a
 * frame is kept: should a rate past the firmware's own limit make the GPU slower than a lower one, the lower one stays. */
static struct { int step, top, looks, bad, settled, stuck; hz_gpu_sum was; float ms[STEPS], draws[STEPS]; } s_climb;
static int s_battery_top = 0;       /* the highest step on battery: none. 612 MHz, the first one above 561, already halved the CPU at every start
                                     * of 0.1.8; -1 = look for it again, a step at a time */
static void climb_start(const char *why)
{
    memset(&s_climb, 0, sizeof s_climb);
    if (s_battery_top >= 0) s_climb.top = s_battery_top;   /* no second try at what halved it */
    else while (s_climb.top < s_steps - 1 && s_step_hz[s_climb.top + 1] <= BATTERY_TOP_HZ) ++s_climb.top;
    go_to(0);
    fprintf(stderr, "[hz2-dock] no external power (%s): GPU to %u MHz\n", why, (unsigned)(rate_of(GPU) / 1000000u));
    if (!cpu_back()) s_climb.stuck = s_climb.settled = 1;   /* halved by something else: no climb on top of it */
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
    if (s_climb.stuck) {   /* halved at the handheld rates: looked at now and then, said once */
        if (s_climb.looks % AGAIN_LOOKS) return 0;
        go_to(0);
        if (cpu_halved()) return 0;
        fprintf(stderr, "[hz2-dock] the CPU has its own speed again\n");
        hz_diary_event("CPU inteira de novo");
        s_climb.stuck = s_climb.settled = s_climb.looks = 0;
        s_climb.was = hz_perf_gpu_sum();
        return 0;
    }
    if (cpu_halved()) {
        if (++s_climb.bad < 2) return 0;
        const int was = s_climb.step, emc_down = rate_of(EMC) <= HAND_EMC_HZ + NEAR;
        s_climb.top = s_climb.settled || !was ? 0 : was - 1;   /* it held for a while and no longer does: all the way down */
        if (!s_climb.settled && emc_down) s_battery_top = s_climb.top;
        s_climb.step = s_climb.top;
        const unsigned at = rate_of(GPU) / 1000000u, emc = rate_of(EMC) / 1000000u;
        go_to(s_climb.step);
        fprintf(stderr, "[hz2-dock] with the GPU at %u and the memory at %u MHz the console halves the CPU: back to %u and %u MHz\n", at, emc, (unsigned)(rate_of(GPU) / 1000000u), (unsigned)(rate_of(EMC) / 1000000u));
        int back = cpu_back();
        if (!back && s_climb.step) { s_climb.step = s_climb.top = 0; go_to(0); back = cpu_back(); }
        hz_diary_event("CPU pela metade com a GPU em %u e a memoria em %u MHz; %s", at, emc, back ? "voltou" : "nao voltou");
        s_climb.bad = s_climb.looks = 0;
        s_climb.was = hz_perf_gpu_sum();
        s_climb.settled = 1;
        s_climb.stuck = !back;
        return 1;
    }
    s_climb.bad = 0;
    if (s_climb.settled) {
        if (rate_of(GPU) + NEAR < s_step_hz[s_climb.step] || rate_of(EMC) > HAND_EMC_HZ + NEAR || rate_of(GPU) > s_step_hz[s_climb.step] + NEAR) go_to(s_climb.step);   /* sleep or the HOME menu lowered it */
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
/* 1 = the battery goes up: there is external power, whatever psm says. Until it falls again, or the CPU is halved (forget). */
static int s_rising;
static unsigned s_low_milli, s_high_milli;
static void rising_look(unsigned now_milli)
{
    if (!now_milli) return;
    if (!s_low_milli || now_milli < s_low_milli) s_low_milli = now_milli;
    if (now_milli > s_high_milli) s_high_milli = now_milli;
    if (!s_rising && now_milli >= s_low_milli + ROSE) { s_rising = 1; s_high_milli = now_milli; fprintf(stderr, "[hz2-dock] the battery goes up (%u -> %u): external power\n", s_low_milli, now_milli); }
    else if (s_rising && now_milli + FELL <= s_high_milli) { s_rising = 0; s_low_milli = now_milli; }
}
static void rising_forget(void) { s_rising = 0; s_low_milli = s_high_milli = 0; }

static int s_cable;                 /* external power, all told (keeper) */
static void look(int state)
{
    hz2_dock_info i = {.state = state, .charging = -1, .cable = s_cable};
    float heat = 0;
    i.battery = __atomic_load_n(&hz_battery_milli, __ATOMIC_RELAXED);
    i.charging = judge_battery(i.battery);
    rising_look(i.battery);
    if (s_heat_open && R_SUCCEEDED(tsSessionGetTemperature(&s_heat, &heat)) && heat > 0) i.celsius = (unsigned)(heat + .5f);
    i.gpu_mhz = rate_of(GPU) / 1000000u;
    i.cpu_mhz = hz2_clocks_measure(&i.cpu_set_mhz);
    hz_perf_clocks(i.cpu_mhz && i.cpu_mhz * 4 < i.cpu_set_mhz * 3 ? i.cpu_mhz : i.cpu_set_mhz, i.gpu_mhz);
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
static void give_up(void) { __atomic_store_n(&s_wanted, 0, __ATOMIC_RELEASE); }
static void rest(const char *text)
{
    s_rests = 1;
    give_up();
    say(text);
}

static void keeper(void *unused)
{
    (void)unused;
    if (R_FAILED(clkrstInitialize())) {
        mutexLock(&s_lock); s_info.state = HZ2_DOCK_REFUSED; mutexUnlock(&s_lock);
        give_up();
        fprintf(stderr, "[hz2-dock] the console refuses the rates\n");
        for (;;) svcSleepThread(1000000000ll);
    }
    s_heat_open = R_SUCCEEDED(tsInitialize()) && R_SUCCEEDED(tsOpenSession(&s_heat, TsDeviceCode_LocationExternal));
    look(HZ2_DOCK_ASKING);
    log_info("before");
    find_steps();
    int on = 0, cable = 1, lied = -2, halves = 0;   /* lied: what psm said when the CPU was halved all the same */
    for (unsigned turn = 0;; ++turn, svcSleepThread(LOOK_MS * 1000000ll)) {
        int want = __atomic_load_n(&s_wanted, __ATOMIC_ACQUIRE);
        if (want && (!on || turn % FULL_LOOK == 0)) {
            look(on ? HZ2_DOCK_ON : HZ2_DOCK_ASKING);
            if (s_info.charging == 0 && s_info.battery < LOW * 1000u) { rest("BATERIA BAIXA: DESEMPENHO REDUZIDO"); want = 0; }
            else if (s_info.celsius >= HOT) { rest("CONSOLE QUENTE: DESEMPENHO REDUZIDO"); want = 0; }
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
        const int had = cable;
        if (may) {
            const int signs = power_signs();
            if (on && had && turn % 2) ;
            else if (on && had && cpu_halved()) {
                if (++halves >= 2) {
                    halves = 0;
                    lied = signs;
                    rising_forget();
                    fprintf(stderr, "[hz2-dock] the CPU is halved at the dock's rates: no external power, psm says %X\n", (unsigned)signs);
                    hz_diary_event("CPU pela metade no modo docked: energia tratada como desligada");
                }
            } else halves = 0;
            if (lied != -2 && (signs != lied || s_rising)) lied = -2;
            cable = lied != -2 ? 0 : s_rising || signs > 0 ? 1 : signs < 0 ? had : 0;
            s_cable = cable;
        }
        if (may && !cable) {
            const int first = !on || had, settled = first ? 0 : climb_look();
            if (first) { if (on) say(heavy() ? "SEM CARREGADOR: ABRA DE NOVO PARA MAIS FPS" : "SEM FONTE EXTERNA: MODO PORTÁTIL"); climb_start(on ? "it was pulled" : "the start"); on = 1; }
            if (first || settled || turn % FULL_LOOK == 0) look(HZ2_DOCK_ON);
            if (settled) log_info("settled");
        } else if (may && (!on || !had || turn % FULL_LOOK == 0)) {   /* again now and then: sleep and the HOME menu may have lowered it */
            if (on && !had) { fprintf(stderr, "[hz2-dock] external power: the dock's rate\n"); say("FONTE EXTERNA: MODO DOCKED LIGADO"); }
            const int ok = raise(s_dock_hz[GPU]);
            if (!on && !ok) {
                lower();
                give_up();
                look(HZ2_DOCK_REFUSED); log_info("refused");
                continue;
            }
            if (!on) {
                on = 1;
                svcSleepThread(300000000ll);   /* the firmware settles before the CPU is timed */
                look(HZ2_DOCK_ON); log_info("on");
            }
        } else if (!may && on) {
            on = 0;
            if (!docked) lower();   /* in the dock: the system's own rates now */
            look(want ? HZ2_DOCK_ASKING : HZ2_DOCK_OFF); log_info("off");
        } else if (!want && !on && s_info.state != HZ2_DOCK_REFUSED && s_info.state != HZ2_DOCK_OFF) look(HZ2_DOCK_OFF);
        if (on && turn % SAY_LOOKS == 0) log_info("still on");
    }
}

void hz2_dock_start(void)
{
    static Thread t;
    const char *e = getenv("HZ_DOCKED");
    if (__atomic_load_n(&s_running, __ATOMIC_ACQUIRE) || (e && !strcmp(e, "0"))) return;
    s_info.state = HZ2_DOCK_ASKING;
    __atomic_store_n(&s_wanted, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&s_running, 1, __ATOMIC_RELEASE);
    if (R_SUCCEEDED(threadCreate(&t, keeper, NULL, NULL, 0x8000, 0x2C, -2)) && R_SUCCEEDED(threadStart(&t))) return;
    __atomic_store_n(&s_running, 0, __ATOMIC_RELEASE);
    fprintf(stderr, "[hz2-dock] no thread\n");
}
void hz2_dock_get(hz2_dock_info *out)
{
    if (!__atomic_load_n(&s_running, __ATOMIC_ACQUIRE)) { *out = (hz2_dock_info){.charging = -1, .cable = -1}; return; }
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
    if (appletGetOperationMode() != AppletOperationMode_Console) lower();
}
