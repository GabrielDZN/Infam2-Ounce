"""Exercise the Horizon fault handler and abort() before any background drain or exit hooks can run."""
from pathlib import Path
import subprocess
import tempfile

src = Path(__file__).resolve().parents[1] / "horizon/src"
entry = (src / "hz_entry.c").read_text()
handler = entry[entry.index("static int s_fault_fd"):entry.index("void hz_thread_report(")]
host = r"""
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdbool.h>
#include <pthread.h>
#include <unistd.h>
#include "hz_log_batch.h"
#include "hz_log_retention.h"
#define HZ_APP "fixture"
typedef struct { uintptr_t x; } reg;
typedef struct { unsigned error_desc; reg pc,lr,far,sp,fp,cpu_gprs[29]; } ThreadExceptionDump;
static uint64_t hz_mman_stats[3];
static int sync_fd = -1;
static int hz_mman_query(const void *p, int *committed) { (void)p; *committed = 1; return 1; }
static bool s_quiet;
static int finished, flushes;
static _Thread_local bool writer;
static pthread_barrier_t ready;
typedef uint32_t u32;
typedef struct { uintptr_t addr, size; } MemoryInfo;
#define R_SUCCEEDED(rc) ((rc) == 0)
static void svcSleepThread(uint64_t ns)
{
    (void)ns;
    if (writer) _exit(sync_fd >= 0 && finished == flushes ? 42 : 1);
    for (;;) pause();
}
static u32 threadGetCurHandle(void) { writer = true; finished = 1; return 0xabcd; }
static void flush_logs(void) { ++flushes; }
static int svcQueryMemory(MemoryInfo *info, u32 *page, uintptr_t at)
{
    /* Linux may show both pthread stacks as one mapping, including an
     * unreadable guard page. Use the actual stack for the stack query. */
    pthread_attr_t attr;
    void *base;
    size_t size;
    assert(!pthread_getattr_np(pthread_self(), &attr));
    assert(!pthread_attr_getstack(&attr, &base, &size));
    pthread_attr_destroy(&attr);
    *page = 0;
    if (at - (uintptr_t)base < size) {
        *info = (MemoryInfo){ (uintptr_t)base, size };
        return 0;
    }
    unsigned long first, last;
    char line[512];
    FILE *maps = fopen("/proc/self/maps", "r");
    assert(maps);
    while (fgets(line, sizeof line, maps)) {
        if (sscanf(line, "%lx-%lx", &first, &last) != 2 || at < first || at >= last) continue;
        *info = (MemoryInfo){ first, last - first };
        fclose(maps);
        return 0;
    }
    fclose(maps);
    return 1;
}
int __real_fsync(int fd);
int __wrap_fsync(int fd) { int rc = __real_fsync(fd); if (!rc) sync_fd = fd; return rc; }
""" + handler + r"""
__attribute__((noinline)) static void give_up(void) { abort(); }
static void *abort_thread(void *unused)
{
    /* Finish creating both stacks before reading the process memory map. */
    pthread_barrier_wait(&ready);
    give_up();
    return unused;
}
int main(int argc, char **argv) {
    (void)argc;
    writer = true;
    if (atoi(argv[1]) >= 2) {
        s_quiet = atoi(argv[1]) == 3;
        pthread_t threads[2];
        assert(!pthread_barrier_init(&ready, NULL, 2));
        for (int i = 0; i < 2; ++i) assert(!pthread_create(&threads[i], NULL, abort_thread, NULL));
        pthread_join(threads[0], NULL);
    }
    s_fault_fd = open("fault.log", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert(s_fault_fd >= 0);
    if (atoi(argv[1])) {
        int fd = open("routine.log", O_WRONLY | O_CREAT | O_TRUNC, 0600);
        assert(fd >= 0);
        hz_log_sink *sink = hz_log_create(fd);
        assert(sink);
        hz_log_append(sink, "still in RAM", 12);
    }
    ThreadExceptionDump ctx = {.error_desc=7, .pc={0x1234}, .lr={0x5678}};
    __libnx_exception_handler(&ctx);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    folder = Path(tmp)
    exe = folder / "fault-test"
    subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", "-pthread", "-I", src,
                    "-x", "c", "-", src / "hz_log_batch.c", "-Wl,--wrap=fsync", "-o", exe],
                   input=host, text=True, check=True)
    for logged in (0, 1):
        run = subprocess.run([exe, str(logged)], cwd=folder, stdout=subprocess.DEVNULL)
        assert run.returncode == 42, run.returncode
        fault = (folder / "fault.log").read_text()
        assert "FAULT type 0x00000007" in fault and "0000000000001234" in fault and "x28" in fault
        assert "Press HOME" in fault
        routine = folder / "routine.log"
        if logged:
            assert routine.read_bytes() == b""
        else:
            assert not routine.exists()
    fault_file = folder / "fixture/logs/fault.log"
    fault_file.parent.mkdir(parents=True)
    for quiet in (0, 1):
        fault_file.write_text("previous crash")
        run = subprocess.run([exe, str(2 + quiet)], cwd=folder, stdout=subprocess.DEVNULL, timeout=20)
        assert run.returncode == 42, run.returncode
        report = fault_file.read_text()
        assert report.count("*** ABORT lr ") == 1 and "thread 0000abcd" in report
        assert report.count("    sp+") >= 1 and "minus 4" in report
        assert ("keeps no logs" in report) == bool(quiet) and report.endswith("Press HOME to leave.\n")
        assert (folder / "fixture/logs/fault.log.prev").read_text() == "previous crash"
print("Fault and abort reports written and synced before termination in both modes")
