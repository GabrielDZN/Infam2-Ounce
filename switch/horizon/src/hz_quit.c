/* Closing the game in order (hz_quit.h).
 *
 * The port's threads (the game's own, the SPU workers, the renderer) have no way to end, so returning from main() would
 * give hbloader a process full of running threads: it ends the process then (ounce-hbloader, unloadImage). HOME > Close
 * without an exit lock ends it at any moment: a frame on the GPU, a save half written, the CPU clock still raised. Here
 * the parts that matter outside the process are put in order first, then the applet manager closes the title itself.
 * Each wait has a limit: the system gives 15 s after HOME > Close (appletLockExit, hz_entry.c), and a game that hangs
 * must still close. */
#include <hz_quit.h>
#include <switch.h>
#include <stdio.h>

enum { QUIT_NONE, QUIT_ASKED, QUIT_CLOSING };
static volatile int s_state, s_parked;

void hz_quit_request(void)
{
    int none = QUIT_NONE;
    __atomic_compare_exchange_n(&s_state, &none, QUIT_ASKED, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
int hz_quit_requested(void) { return __atomic_load_n(&s_state, __ATOMIC_ACQUIRE) != QUIT_NONE; }

void hz_quit_present_point(void (*idle)(void))
{
    if (__atomic_load_n(&s_state, __ATOMIC_RELAXED) != QUIT_CLOSING) return;
    idle();
    __atomic_store_n(&s_parked, 1, __ATOMIC_RELEASE);
    for (;;) svcSleepThread(1000000000ll);
}

int ps3_savedata_busy(void);   /* engine/libs/system/cellSaveData.c: save operations under way */
static int no_save(void) { return !ps3_savedata_busy(); }
static int gpu_idle(void) { return __atomic_load_n(&s_parked, __ATOMIC_ACQUIRE); }

/* Waits until ready(); at most ms. 1 = it is. */
static int wait_for(int (*ready)(void), int ms)
{
    for (int t = 0; !ready(); t += 10) {
        if (t >= ms) return 0;
        svcSleepThread(10000000ll);
    }
    return 1;
}

void hz_quit_title(void (*finish)(void))
{
    const int asked = hz_quit_requested();
    wait_for(no_save, 4000);
    __atomic_store_n(&s_state, QUIT_CLOSING, __ATOMIC_RELEASE);
    const int parked = wait_for(gpu_idle, 3000);
    const int saved = wait_for(no_save, 2000);   /* one that began meanwhile */
    fprintf(stderr, "[quit] %s: save %s, GPU %s\n", asked ? "from the menu" : "asked by the system",
            saved ? "finished" : "STILL BUSY", parked ? "idle" : "NOT idle after 3 s (no picture came)");
    finish();
    appletUnlockExit();
    const Result rc = serviceDispatch(appletGetServiceSession_SelfController(), 0);   /* ISelfController::Exit */
    if (R_SUCCEEDED(rc)) svcSleepThread(5000000000ll);   /* the system ends the process meanwhile */
    svcExitProcess();
    __builtin_unreachable();
}
