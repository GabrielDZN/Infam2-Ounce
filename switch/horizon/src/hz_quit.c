/* Closing the game in order (hz_quit.h).
 *
 * HOME > Close without an exit lock ends the process at any moment: a frame on the GPU, a save half written, the CPU
 * clock still raised. Here the parts that matter outside the process are put in order first. Then (Switch 2) every
 * thread is ended (hz_endall.c) and main() goes back to hbloader, which opens hbmenu again; closing the title instead left
 * kaiHEN deaf to R until a restart (user test, 2026-12-30). When that fails the applet manager closes the title.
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

#ifdef __SWITCH2__
/* ---- back to hbmenu ---------------------------------------------------------------------------------------------- */
#include <hz_endall.h>
#include <string.h>
extern u32 __nx_applet_exit_mode;
void NX_NORETURN __libnx_exit(int rc);
Result __real_threadCreate(Thread *, ThreadFunc, void *, void *, size_t, int, int);
Handle hz_quit_guard_handle = INVALID_HANDLE;
static Thread s_guard;
static char s_log[4096];
static FsFile s_file;
static int s_file_open;
static volatile int s_guard_up;
static int guard_up(void) { return __atomic_load_n(&s_guard_up, __ATOMIC_ACQUIRE); }

/* logs/saida.txt through a file of our own, opened before the threads end: stdio may be locked by one of them */
static void report_open(void)
{
    FsFileSystem *const sd = fsdevGetDeviceFileSystem("sdmc");
    static const char path[] = "/switch/infamous2-port/logs/saida.txt";
    if (!sd) return;
    fsFsDeleteFile(sd, path);
    if (R_SUCCEEDED(fsFsCreateFile(sd, path, 0, 0)))
        s_file_open = R_SUCCEEDED(fsFsOpenFile(sd, path, FsOpenMode_Write | FsOpenMode_Append, &s_file));
}
static void report_write(void) { if (s_file_open) fsFileWrite(&s_file, 0, s_log, strlen(s_log), FsWriteOption_Flush); }

/* every step is on the card before the next one begins */
static void step(const char *text)
{
    if (!s_file_open) return;
    strncat(s_log, text, sizeof s_log - strlen(s_log) - 1);
    report_write();
}
/* libounce's exit (init.c _closeDrivers) calls these two, in this order, before it closes the file system */
void __real___nx_gpu_exit(void) __attribute__((weak));
void __wrap___nx_gpu_exit(void);
void __wrap___nx_gpu_exit(void)
{
    step("liberando a placa de video\n");
    if (__real___nx_gpu_exit) __real___nx_gpu_exit();
    step("placa de video liberada\n");
}
void __real___nx_win_exit(void) __attribute__((weak));
void __wrap___nx_win_exit(void);
void __wrap___nx_win_exit(void)
{
    if (__real___nx_win_exit) __real___nx_win_exit();
    step("tela liberada, voltando ao carregador\n");
    if (s_file_open) { s_file_open = 0; fsFileClose(&s_file); }
}

/* What kaiHEN makes of the running title: phase 5 means it has given up on it, and R then does nothing until a restart. */
static void hen_status(void)
{
    struct { u32 phase, result, serial, mounts; u64 process_id; } st = {0};
    const u64 pid_placeholder = 0;
    Handle session = INVALID_HANDLE;
    Service ro = {0}, hen = {0};
    const size_t n = strlen(s_log);
    ro.session = smGetServiceOverride(smEncodeName("ldr:ro"));
    Result rc = ro.session == INVALID_HANDLE ? 1 : serviceDispatchIn(&ro, 65004, pid_placeholder, .in_send_pid = true,
        .out_handle_attrs = {SfOutHandleAttr_HipcCopy}, .out_handles = &session);
    if (R_SUCCEEDED(rc)) {
        serviceCreate(&hen, session);
        rc = serviceDispatchOut(&hen, 8, st);
        serviceClose(&hen);
    }
    snprintf(s_log + n, sizeof s_log - n, "kaiHEN: resposta 0x%x, fase %u (4 = normal, 5 = travado), resultado 0x%x, processo %llu\n", (unsigned)rc,
             (unsigned)st.phase, (unsigned)st.result, (unsigned long long)st.process_id);
}

/* If the way back hangs, the title closes as before instead of staying on a black screen. hbloader pauses this thread for
 * good once main() is back with it. */
static void guard(void *unused)
{
    (void)unused;
    hz_end_exempt();
    __atomic_store_n(&s_guard_up, 1, __ATOMIC_RELEASE);
    svcSleepThread(14000000000ll);
    svcExitProcess();
}

static void go_back(int to_home)
{
    Result rc = __real_threadCreate(&s_guard, guard, NULL, NULL, 0x4000, 0x2C, -2);
    if (R_FAILED(rc) || R_FAILED(threadStart(&s_guard))) return;
    hz_quit_guard_handle = s_guard.handle;
    if (!wait_for(guard_up, 1000)) return;   /* it must have marked itself as one that stays */
    hz_end_exempt();
    step("encerrando as tarefas\n");
    if (!hz_end_all_threads(6000, s_log, sizeof s_log)) return;
    step(to_home ? "destino: HOME\n" : "destino: hbmenu\n");
    appletUnlockExit();
    if (to_home) __nx_applet_exit_mode = 1;   /* the applet manager closes the title after the clean-up */
    __libnx_exit(0);   /* not exit(): destructors would talk to threads that are gone. Closes the GPU, window and services */
}
#endif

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
#ifdef __SWITCH2__
    snprintf(s_log, sizeof s_log, "pedido: %s\nsave: %s\nplaca de video: %s\n", asked ? "SAIR DO JOGO" : "fechado pelo HOME",
             saved ? "terminado" : "AINDA GRAVANDO", parked ? "parada" : "NAO parou em 3 s");
    report_open();
    hen_status();
    report_write();
    if (saved) go_back(!asked);   /* returns only when it could not */
    strncat(s_log, "nao deu para voltar: fechando o aplicativo\n", sizeof s_log - strlen(s_log) - 1);
    report_write();
#endif
    appletUnlockExit();
    const Result rc = serviceDispatch(appletGetServiceSession_SelfController(), 0);   /* ISelfController::Exit */
    if (R_SUCCEEDED(rc)) svcSleepThread(5000000000ll);   /* the system ends the process meanwhile */
    svcExitProcess();
    __builtin_unreachable();
}
