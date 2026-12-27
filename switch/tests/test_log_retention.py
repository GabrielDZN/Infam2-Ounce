"""Use the launcher's actual file openers on a temporary filesystem."""
from pathlib import Path
import subprocess
import tempfile


src = Path(__file__).resolve().parents[1] / "horizon/src"
entry = (src / "hz_entry.c").read_text()
tls = (src / "hz_tls.c").read_text()


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


host = r"""
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "hz_log_batch.h"
#include "hz_log_retention.h"
#define HZ_APP "."
enum { LOG_OUT, LOG_ERR, LOG_PLAY, LOG_COUNT };
static hz_log_sink *s_logs[LOG_COUNT];
static int s_quiet, s_fault_fd = -1, s_append_fault;
static char s_hb_dir[128] = "./logs";
int __real_rename(const char *, const char *);
int __wrap_rename(const char *old, const char *new_name)
{
    if (getenv("FAIL_MOVE")) { errno = EIO; return -1; }
    if (getenv("NO_REPLACE") && !access(new_name, F_OK)) { errno = EEXIST; return -1; }
    return __real_rename(old, new_name);
}
"""
host += "\n".join([function(entry, "static int open_log_sink("),
                   function(entry, "static void fault_write("),
                   function(entry, "static void open_fault_log("),
                   function(tls, "static int hz_hb_open(")])
host += r"""
static void record(int fd, const char *text, int expected)
{
    assert((fd >= 0) == expected);
    if (fd < 0) return;
    assert(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
    close(fd);
}
int main(int argc, char **argv)
{
    assert(argc == 4);
    s_quiet = atoi(argv[1]);
    int logging = !s_quiet && !getenv("FAIL_MOVE");
    int fd = open_log_sink(LOG_ERR, HZ_APP "/logs/stderr.log");
    record(fd, argv[2], logging);
    if (s_logs[LOG_ERR]) hz_log_destroy(s_logs[LOG_ERR]);
    if (!s_quiet) record(hz_hb_open("hb.log"), argv[2], logging);
    open_fault_log();
    open_fault_log();
    assert(s_fault_fd >= 0);
    if (*argv[3]) fault_write(argv[3], strlen(argv[3]));
    close(s_fault_fd);
}
"""

with tempfile.TemporaryDirectory() as tmp:
    directory = Path(tmp)
    logs = directory / "logs"
    logs.mkdir()
    exe = directory / "open-test"
    subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", "-pthread", "-I", src,
                    "-fsanitize=undefined", "-Wl,--wrap=rename", "-x", "c", "-",
                    src / "hz_log_batch.c", "-o", exe], input=host, text=True, check=True)

    def launch(text, fault="", quiet=False, **env):
        subprocess.run([exe, str(int(quiet)), text, fault], env=env, cwd=directory,
                       check=True, timeout=5)

    def expect(name, current, previous):
        assert (logs / name).read_text() == current, name
        backup = logs / (name + ".prev")
        if previous is None:
            assert not backup.exists(), name
        else:
            assert backup.read_text() == previous, name

    launch("first", "crash")
    expect("fault.log", "crash", None)
    launch("unused", quiet=True)
    expect("fault.log", "", "crash")
    launch("second")
    for name in ("stderr.log", "hb.log"):
        expect(name, "second", "first")
    expect("fault.log", "", "crash")
    launch("third", "abort", NO_REPLACE="1")
    for name in ("stderr.log", "hb.log"):
        expect(name, "third", "second")
    launch("lost", "+another", FAIL_MOVE="1")
    for name in ("stderr.log", "hb.log"):
        expect(name, "third", "second")
    combined = "abort\n--- new launch, previous fault retained in place ---\n+another"
    expect("fault.log", combined, "crash")
    launch("")
    launch("last")
    for name in ("stderr.log", "hb.log"):
        expect(name, "last", "third")
    expect("fault.log", "", combined)
    assert len(list(logs.iterdir())) == 6
print("Previous diagnostics survive quiet starts, empty logs, repeated launches and failed renames")
