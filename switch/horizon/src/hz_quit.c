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
#include <string.h>

enum { QUIT_NONE, QUIT_ASKED, QUIT_CLOSING };
static volatile int s_state, s_parked, s_restart;
static char s_self[512];   /* "sdmc:/switch/..." */

void hz_quit_request(void)
{
    int none = QUIT_NONE;
    __atomic_compare_exchange_n(&s_state, &none, QUIT_ASKED, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
int hz_quit_requested(void) { return __atomic_load_n(&s_state, __ATOMIC_ACQUIRE) != QUIT_NONE; }

void hz_quit_self(const char *path)
{
    if (path && *path && strlen(path) < sizeof s_self) strcpy(s_self, path);
}
int hz_quit_restart(void)
{
#ifdef __SWITCH2__
    if (!s_self[0] || !envHasNextLoad()) return 0;
    if (hz_quit_requested()) return 1;   /* closing already */
    __atomic_store_n(&s_restart, 1, __ATOMIC_RELEASE);
    hz_quit_request();
    return 1;
#else
    return 0;
#endif
}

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
extern u32 __nx_applet_exit_mode;
void NX_NORETURN __libnx_exit(int rc);
Result __real_threadCreate(Thread *, ThreadFunc, void *, void *, size_t, int, int);
Handle hz_quit_guard_handle = INVALID_HANDLE;
static Thread s_guard;
static char s_log[8192];
static FsFile s_file;
static int s_file_open;
static volatile int s_guard_up;
static int guard_up(void) { return __atomic_load_n(&s_guard_up, __ATOMIC_ACQUIRE); }

/* logs/saida.txt through a file system session of its own, outside libounce's service list: stdio may be locked by a thread
 * that ended, and this one still answers after every other service is closed. */
static Service s_fs;
static FsFileSystem s_sd;
Result __real_fsFsCreateFile(FsFileSystem *fs, const char *path, s64 size, u32 option);
Result __real_fsFsDeleteFile(FsFileSystem *fs, const char *path);
Result __real_fsFsOpenFile(FsFileSystem *fs, const char *path, u32 mode, FsFile *out);
Result __real_fsFileWrite(FsFile *f, s64 off, const void *buf, u64 n, u32 option);
void __real_fsFileClose(FsFile *f);
static void report_open(void)
{
    static const char path[] = "/switch/infamous2-port/logs/saida.txt";
    Result hz_fs_own_session(Service *srv, FsFileSystem *sd);   /* hz_tls.c */
    if (R_FAILED(hz_fs_own_session(&s_fs, &s_sd))) return;
    __real_fsFsDeleteFile(&s_sd, path);
    if (R_SUCCEEDED(__real_fsFsCreateFile(&s_sd, path, 0, 0)))
        s_file_open = R_SUCCEEDED(__real_fsFsOpenFile(&s_sd, path, FsOpenMode_Write | FsOpenMode_Append, &s_file));
}
static void report_write(void) { if (s_file_open) __real_fsFileWrite(&s_file, 0, s_log, strlen(s_log), FsWriteOption_Flush); }
static void report_close(void)
{
    if (s_file_open) { s_file_open = 0; __real_fsFileClose(&s_file); }
    serviceClose(&s_sd.s);
    serviceClose(&s_fs);
}
/* every step is on the card before the next one begins */
static void step(const char *text)
{
    if (!s_file_open) return;
    strncat(s_log, text, sizeof s_log - strlen(s_log) - 1);
    report_write();
}

unsigned long long hz_memory_plain(unsigned long long *left)
{
    unsigned long long was = 0, still = 0;
    for (u64 at = 0;;) {
        MemoryInfo m;
        u32 page;
        if (R_FAILED(svcQueryMemory(&m, &page, at))) break;
        if (m.type == MemType_Heap && (m.attr & MemAttr_IsUncached)) {
            was += m.size;
            if (m.device_refcount || m.ipc_refcount || R_FAILED(svcSetMemoryAttribute((void *)m.addr, m.size, MemAttr_IsUncached, 0))) still += m.size;
        }
        if (m.addr + m.size <= at) break;
        at = m.addr + m.size;
    }
    if (left) *left = still;
    return was;
}

/* Memory that a service or the GPU still holds, or whose attributes are not plain: hbloader cannot take the program out from
 * under such a block, and hbmenu gets the same heap. */
static void odd_memory(void)
{
    unsigned odd = 0;
    unsigned long long left = 0;
    const unsigned long long was = hz_memory_plain(&left);
    snprintf(s_log + strlen(s_log), sizeof s_log - strlen(s_log), "memoria da placa de video devolvida: %llu KB de %llu KB\n", (was - left) >> 10, was >> 10);
    for (u64 at = 0;;) {
        MemoryInfo m;
        u32 page;
        if (R_FAILED(svcQueryMemory(&m, &page, at))) break;
        if (m.type != MemType_Unmapped && m.type != 0x10 && (m.ipc_refcount || m.device_refcount || (m.attr & ~0x20u) ||
            (m.type == MemType_Heap && m.perm != Perm_Rw))) {
            const size_t n = strlen(s_log);
            if (++odd <= 24) snprintf(s_log + n, sizeof s_log - n, "  presa: %010llx + %llx tipo %x atr %x perm %x ipc %u gpu %u\n", (unsigned long long)m.addr,
                (unsigned long long)m.size, m.type, m.attr, m.perm, m.ipc_refcount, m.device_refcount);
        }
        if (m.addr + m.size <= at) break;
        at = m.addr + m.size;
    }
    const size_t n = strlen(s_log);
    snprintf(s_log + n, sizeof s_log - n, "blocos de memoria presos: %u\n", odd);
    report_write();
}

/* libounce's exit (runtime/init.c __libnx_exit) step by step. Its __appExit is weak; the two driver hooks are called once more
 * after it, which must then do nothing. */
void __real___nx_gpu_exit(void) __attribute__((weak));
void __wrap___nx_gpu_exit(void);
void __wrap___nx_gpu_exit(void)
{
    static int done;
    if (done++) return;
    step("liberando a placa de video\n");
    if (__real___nx_gpu_exit) __real___nx_gpu_exit();
    step("placa de video liberada\n");
}
void __real___nx_win_exit(void) __attribute__((weak));
void __wrap___nx_win_exit(void);
void __wrap___nx_win_exit(void)
{
    static int done;
    if (done++) return;
    if (__real___nx_win_exit) __real___nx_win_exit();
    step("tela liberada\n");
}
void __appExit(void);
void __appExit(void)
{
    __wrap___nx_gpu_exit();
    __wrap___nx_win_exit();
    fsdevUnmountAll();
    step("cartao solto\n");
    fsExit();
    timeExit();
    hidExit();
    step("controles soltos\n");
    appletExit();
    step("aplicativo solto\n");
    smExit();
}
void __real___nx_exit(Result rc, LoaderReturnFn back) NX_NORETURN;
void __wrap___nx_exit(Result rc, LoaderReturnFn back) NX_NORETURN;
void __wrap___nx_exit(Result rc, LoaderReturnFn back)   /* the last thing the program does */
{
    if (s_file_open) {
        step("servicos fechados\n");
        odd_memory();
        step("entregando ao carregador (daqui em diante e com ele)\n");
        report_close();
    }
    __asm__ volatile("msr fpcr, %0" : : "r"((u64)0));   /* the SPU code's rounding mode is not hbmenu's */
    __real___nx_exit(rc, back);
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

/* The program hbloader opens once main() is back with it: this one instead of hbmenu. It only fills hbloader's two buffers. */
static void open_self_next(void)
{
    char args[sizeof s_self + 16];   /* the command line, with the path in quotes, as hbmenu writes it */
    snprintf(args, sizeof args, "\"%s\" --menu", s_self);   /* hz_entry.c: the menu waits instead of counting down */
    if (R_FAILED(envSetNextLoad(s_self, args))) s_restart = 0;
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
    void hz_fsw_close(void);   /* hz_tls.c */
    hz_fsw_close();
    step(to_home ? "destino: HOME\n" : s_restart ? "destino: menu inicial\n" : "destino: hbmenu\n");
    appletUnlockExit();
    if (to_home) __nx_applet_exit_mode = 1;   /* the applet manager closes the title after the clean-up */
    __libnx_exit(0);   /* not exit(): destructors would talk to threads that are gone. Closes the GPU, window and services */
}
#endif

void hz_quit_title(void (*finish)(void))
{
    const int asked = hz_quit_requested();
#ifdef __SWITCH2__
    if (s_restart) open_self_next();
#endif
    wait_for(no_save, 4000);
    __atomic_store_n(&s_state, QUIT_CLOSING, __ATOMIC_RELEASE);
    const int parked = wait_for(gpu_idle, 3000);
    const int saved = wait_for(no_save, 2000);   /* one that began meanwhile */
    fprintf(stderr, "[quit] %s: save %s, GPU %s\n", asked ? "from the menu" : "asked by the system",
            saved ? "finished" : "STILL BUSY", parked ? "idle" : "NOT idle after 3 s (no picture came)");
    finish();
#ifdef __SWITCH2__
    snprintf(s_log, sizeof s_log, "pedido: %s\nsave: %s\nplaca de video: %s\n", s_restart ? "VOLTAR AO MENU INICIAL" : asked ? "SAIR DO JOGO" : "fechado pelo HOME",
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
