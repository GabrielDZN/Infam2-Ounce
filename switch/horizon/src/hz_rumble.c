/* The PS3 pad's two motors on the Switch's linear actuators. Port 0 only: whichever of handheld and player 1 is in use.
 * cellPad.c stores a level (and renews it while it polls); the menu thread sends it, so no game thread waits on the
 * controller service. A level that is not renewed within hold_ms stops by itself. */
#include <hz_rumble.h>
#include <switch.h>
#include <stdio.h>

static volatile uint32_t s_level;      /* lo | hi << 16 */
static volatile uint64_t s_until;      /* system tick */

void hz_rumble_set(int port, uint16_t lo, uint16_t hi, unsigned hold_ms)
{
    if (port) return;
    __atomic_store_n(&s_until, armGetSystemTick() + armGetSystemTickFreq() * hold_ms / 1000u, __ATOMIC_RELAXED);
    __atomic_store_n(&s_level, lo | (uint32_t)hi << 16, __ATOMIC_RELEASE);
}

static void send(uint32_t level, HidVibrationValue *v);
/* The actuators' own two bands with a pitch each, which the PS3's motors do not have. The menu's thread only, before the game. */
void hz_rumble_feel(float low, float low_hz, float high, float high_hz)
{
    HidVibrationValue v[2];
    for (int i = 0; i < 2; ++i) v[i] = (HidVibrationValue){low, low_hz, high, high_hz};
    send(low > 0 || high > 0, v);
}
void hz_rumble_tick(void)
{
    uint32_t level = __atomic_load_n(&s_level, __ATOMIC_ACQUIRE);
    if (level && armGetSystemTick() >= __atomic_load_n(&s_until, __ATOMIC_RELAXED)) level = 0;
    HidVibrationValue v[2];
    for (int i = 0; i < 2; ++i)   /* the PS3's small motor is the weaker one */
        v[i] = (HidVibrationValue){(float)(level & 0xFFFFu) / 65535.0f, 160.0f, (float)(level >> 16) / 65535.0f * 0.6f, 320.0f};
    send(level, v);
}
static void send(uint32_t level, HidVibrationValue *v)   /* level: a number for these values, 0 = still */
{
    static const struct { HidNpadIdType id; HidNpadStyleTag style; int n; } k[] = {
        {HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld, 2}, {HidNpadIdType_No1, HidNpadStyleTag_NpadFullKey, 2},
        {HidNpadIdType_No1, HidNpadStyleTag_NpadJoyDual, 2}, {HidNpadIdType_No1, HidNpadStyleTag_NpadJoyLeft, 1},
        {HidNpadIdType_No1, HidNpadStyleTag_NpadJoyRight, 1},
    };
    enum { K = sizeof k / sizeof k[0] };
    static HidVibrationDeviceHandle h[K][2];
    static signed char state[K];       /* 0 = not asked, 1 = ready, -1 = refused */
    static uint32_t sent;
    static int on = -1;                /* the entry that vibrates now */
    static HidVibrationValue still[2] = {{0, 160.0f, 0, 320.0f}, {0, 160.0f, 0, 320.0f}};
    static float was;
    if (!level && !sent) return;
    int now = -1;
    for (int i = 0; i < K && now < 0; ++i)
        if (hidGetNpadStyleSet(k[i].id) & k[i].style) now = i;
    if (level == sent && now == on && v[0].amp_low == was) return;
    was = v[0].amp_low;
    if (on >= 0 && on != now) hidSendVibrationValues(h[on], still, k[on].n);   /* the controller changed: stop the old one */
    on = -1;
    sent = level;
    if (now < 0) return;
    if (!state[now]) {
        const Result rc = hidInitializeVibrationDevices(h[now], k[now].n, k[now].id, k[now].style);
        state[now] = R_SUCCEEDED(rc) ? 1 : -1;
        fprintf(stderr, "[rumble] controller id %d style 0x%x: %s (0x%x)\n", (int)k[now].id, (unsigned)k[now].style,
                R_SUCCEEDED(rc) ? "ready" : "refused", (unsigned)rc);
    }
    if (state[now] < 0) return;
    hidSendVibrationValues(h[now], v, k[now].n);
    on = now;
}
