/* Going back to hbmenu from a running game (Switch 2, kaiHEN).
 *
 * hbloader runs the menu and the programs in one process. It takes a program back only when that has left at most 32
 * threads behind; else it ends the process (ounce-hbloader clean_main.cpp, unloadImage). The port has far more, and
 * none of them was made to stop. There is no call that ends another thread, and a fault cannot be used for it: the
 * kernel does not hand an NRO its exceptions (switch2/probe hz2_fault.c). So each thread ends itself: the calls in
 * which a thread waits or locks are wrapped at link time, and once hz_ending is set they do not return, they exit the
 * thread. A thread that waits without a limit is woken: it has written down what it waits for (in its own
 * thread-local memory, read here through its thread pointer).
 *
 * A thread that ends this way keeps its locks. Two rules make that harmless: the kernel lets go of a lock's waiters
 * when the ended owner's handle is closed, and a lock whose owner is gone is given to the closing thread
 * (svcArbitrateLock below). No stack is released before every thread has ended: a job can live on its waiter's stack. */
#ifdef __SWITCH2__
#include <hz_endall.h>
#include <switch.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct { uint32_t magic; Handle handle; Thread *thread; void *reent; char *tp; } thread_vars;   /* libounce internal.h, TLS + 0x1E0 */
enum { VARS_MAGIC = 0x21545624, TLS_SLOT = 0x200, MAX_THREADS = 512 };
enum { W_NONE, W_KEY, W_ADDRESS };
typedef struct { volatile int kind; void *volatile address; } wait_note;

volatile int hz_ending;
static __thread wait_note t_wait;
static __thread int t_exempt;
static struct { Handle handle; void *mirror, *mem; } s_ended[MAX_THREADS];
static unsigned s_ended_n;
static u64 s_threads_free_at_start;

void hz_end_exempt(void) { t_exempt = 1; }
void hz_end_leave(void) { if (!t_exempt) svcExitThread(); }

/* before anything of the port starts a thread: as many as hbloader counted (its InfoType 24 too) */
__attribute__((constructor(101))) static void count_at_start(void)
{
    if (R_FAILED(svcGetInfo(&s_threads_free_at_start, InfoType_FreeThreadCount, CUR_PROCESS_HANDLE, 0))) s_threads_free_at_start = 0;
}

/* ---- the wrapped waits (link.sh: --wrap) ------------------------------------------------------------------------ */
Result __real_svcWaitProcessWideKeyAtomic(u32 *mutex, u32 *key, u32 self, u64 timeout);
Result __wrap_svcWaitProcessWideKeyAtomic(u32 *mutex, u32 *key, u32 self, u64 timeout)
{
    t_wait.address = key;
    __atomic_store_n(&t_wait.kind, W_KEY, __ATOMIC_SEQ_CST);
    hz_end_point();
    const Result rc = __real_svcWaitProcessWideKeyAtomic(mutex, key, self, timeout);
    hz_end_point();
    __atomic_store_n(&t_wait.kind, W_NONE, __ATOMIC_RELEASE);
    return rc;
}
Result __real_svcWaitForAddress(void *address, u32 type, s64 value, s64 timeout);
Result __wrap_svcWaitForAddress(void *address, u32 type, s64 value, s64 timeout)
{
    t_wait.address = address;
    __atomic_store_n(&t_wait.kind, W_ADDRESS, __ATOMIC_SEQ_CST);
    hz_end_point();
    const Result rc = __real_svcWaitForAddress(address, type, value, timeout);
    hz_end_point();
    __atomic_store_n(&t_wait.kind, W_NONE, __ATOMIC_RELEASE);
    return rc;
}
Result __real_svcWaitSynchronization(s32 *index, const Handle *handles, s32 count, u64 timeout);
Result __wrap_svcWaitSynchronization(s32 *index, const Handle *handles, s32 count, u64 timeout)
{
    hz_end_point();
    const Result rc = __real_svcWaitSynchronization(index, handles, count, timeout);
    hz_end_point();
    return rc;
}
void __real_svcSleepThread(s64 ns);
void __wrap_svcSleepThread(s64 ns)
{
    hz_end_point();
    __real_svcSleepThread(ns);
    hz_end_point();
}
Result __real_svcArbitrateLock(u32 owner, u32 *word, u32 self);
Result __wrap_svcArbitrateLock(u32 owner, u32 *word, u32 self)
{
    hz_end_point();
    const Result rc = __real_svcArbitrateLock(owner, word, self);
    if (__builtin_expect(__atomic_load_n(&hz_ending, __ATOMIC_ACQUIRE), 0)) {
        hz_end_leave();
        if (R_FAILED(rc)) { __atomic_store_n(word, self, __ATOMIC_SEQ_CST); return 0; }   /* the owner has ended: ours */
    }
    return rc;
}

/* ---- ending them ------------------------------------------------------------------------------------------------- */
static void say(char *log, unsigned size, const char *format, ...)
{
    const size_t n = strlen(log);
    va_list ap;
    if (n + 1 >= size) return;
    va_start(ap, format);
    vsnprintf(log + n, size - n, format, ap);
    va_end(ap);
}
static int readable(uintptr_t at, size_t size)
{
    MemoryInfo m;
    u32 page;
    return at && !(at & 7) && R_SUCCEEDED(svcQueryMemory(&m, &page, at)) && m.type != MemType_Unmapped && (m.perm & Perm_R) &&
           m.addr + m.size >= at + size;
}
static int ended(Handle h) { s32 i; return R_SUCCEEDED(__real_svcWaitSynchronization(&i, &h, 1, 0)); }

/* One pass over every thread of the process: ended ones are written down and let go, the others woken. Returns how many live. */
static int one_pass(ptrdiff_t note_at, uintptr_t own_slot, Handle keep, Handle *left, int max_left)
{
    static Handle closing[MAX_THREADS];
    int alive = 0, n = 0;
    for (uintptr_t at = 0;;) {
        MemoryInfo m;
        u32 page;
        if (R_FAILED(svcQueryMemory(&m, &page, at))) break;
        if (m.type == MemType_ThreadLocal && (m.perm & Perm_R))
            for (uintptr_t slot = m.addr; slot + TLS_SLOT <= m.addr + m.size; slot += TLS_SLOT) {
                thread_vars v;
                u64 id;
                if (slot == own_slot) continue;
                memcpy(&v, (const void *)(slot + TLS_SLOT - sizeof v), sizeof v);
                if (v.magic != VARS_MAGIC || v.handle == INVALID_HANDLE || v.handle == keep || R_FAILED(svcGetThreadId(&id, v.handle))) continue;
                if (ended(v.handle)) {
                    if (n >= MAX_THREADS) continue;
                    if (s_ended_n < MAX_THREADS) {
                        void *mirror = NULL, *mem = NULL;
                        if (readable((uintptr_t)v.thread, sizeof(Thread)) && v.thread->handle == v.handle) { mirror = v.thread->stack_mirror; mem = v.thread->stack_mem; }
                        s_ended[s_ended_n].handle = v.handle; s_ended[s_ended_n].mirror = mirror; s_ended[s_ended_n++].mem = mem;
                    }
                    closing[n++] = v.handle;
                    continue;
                }
                if (alive < max_left) left[alive] = v.handle;
                ++alive;
                svcCancelSynchronization(v.handle);
                const wait_note *note = (const wait_note *)(v.tp + note_at);
                if (v.tp && readable((uintptr_t)note & ~(uintptr_t)7, sizeof *note)) {
                    const int kind = __atomic_load_n(&note->kind, __ATOMIC_ACQUIRE);
                    void *const address = note->address;
                    if (kind == W_KEY) svcSignalProcessWideKey(address, -1);
                    else if (kind == W_ADDRESS) svcSignalToAddress(address, SignalType_Signal, 0, -1);
                }
            }
        if (m.addr + m.size <= at) break;
        at = m.addr + m.size;
    }
    /* After the scan, not in it: this is a thread's last handle, so the kernel drops it (and lets go of its locks' waiters),
     * and takes back the page of 8 thread slots once all 8 are gone. Reading the next slot of that page crashed the game. */
    for (int i = 0; i < n; ++i) svcCloseHandle(closing[i]);
    return alive;
}

int hz_end_all_threads(int max_ms, char *log, unsigned size)
{
    const char *hz_thread_label_of(Handle handle);   /* hz_tls.c */
    const thread_vars *const own = (const thread_vars *)((char *)armGetTls() + TLS_SLOT - sizeof(thread_vars));
    const ptrdiff_t note_at = (char *)&t_wait - own->tp;
    const uintptr_t own_slot = (uintptr_t)armGetTls() & ~(uintptr_t)(TLS_SLOT - 1);
    extern Handle hz_quit_guard_handle;
    Handle left[24];
    int alive = 0, ms = 0, unmapped = 0, kept = 0;
    s_ended_n = 0;
    __atomic_store_n(&hz_ending, 1, __ATOMIC_SEQ_CST);
    for (;; ms += 10) {
        alive = one_pass(note_at, own_slot, hz_quit_guard_handle, left, 24);
        if (!alive || ms >= max_ms) break;
        __real_svcSleepThread(10000000ll);
    }
    say(log, size, "tarefas encerradas: %u em %d ms, ainda rodando: %d\n", s_ended_n, ms, alive);
    for (int i = 0; i < alive && i < 24; ++i) say(log, size, "  nao encerrou: %s\n", hz_thread_label_of(left[i]));
    if (alive) return 0;
    for (unsigned i = 0; i < s_ended_n; ++i) {   /* nothing runs on them any more */
        MemoryInfo m;
        u32 page;
        if (!s_ended[i].mirror) { ++kept; continue; }
        if (R_SUCCEEDED(svcQueryMemory(&m, &page, (u64)s_ended[i].mirror)) && m.type == MemType_MappedMemory && m.addr == (u64)s_ended[i].mirror) {
            if (R_SUCCEEDED(svcUnmapMemory(s_ended[i].mirror, s_ended[i].mem, m.size))) ++unmapped; else ++kept;
        }
    }
    u64 now = 0;
    for (int i = 0; i < 100; ++i) {   /* the kernel drops a closed thread a moment later; the guard is one more */
        if (R_FAILED(svcGetInfo(&now, InfoType_FreeThreadCount, CUR_PROCESS_HANDLE, 0)) || now + 1 >= s_threads_free_at_start) break;
        __real_svcSleepThread(10000000ll);
    }
    say(log, size, "pilhas devolvidas: %d, presas: %d, vagas de tarefa: %llu agora, %llu no inicio\n", unmapped, kept, (unsigned long long)now,
        (unsigned long long)s_threads_free_at_start);
    return !s_threads_free_at_start || now + 1 >= s_threads_free_at_start;
}
#endif
