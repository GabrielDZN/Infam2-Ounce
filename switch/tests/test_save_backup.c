/* The second copy of the saves (engine/libs/system/save_backup.h), with real folders. gcc -Wall -o t test_save_backup.c && ./t */
#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#define HOST_STAT stat
#define HOST_STAT_T struct stat
static char saves[] = "port/savedata";
static int dir_exists(const char *p) { struct stat s; return !stat(p, &s) && S_ISDIR(s.st_mode); }
static int dir_has_save(const char *p) { char b[1400]; struct stat s; snprintf(b, sizeof b, "%s/PARAM.SFO", p); return dir_exists(p) && !stat(b, &s); }
static void ensure_dirs(const char *p) { char c[1500]; snprintf(c, sizeof c, "mkdir -p '%s'", p); assert(!system(c)); }
static void build_save_path(char *b, size_t n, const char *d) { snprintf(b, n, "%s/%s", saves, d); }
#include "../../engine/libs/system/save_backup.h"

static void sh(const char *c) { if (system(c)) { printf("FAILED: %s\n", c); exit(1); } }
static void save(const char *d, const char *what)
{
    char c[600];
    snprintf(c, sizeof c, "mkdir -p port/savedata/%s && cd port/savedata/%s && printf %s > A.DAT && head -c 900000 /dev/zero > B.DAT && printf sfo > PARAM.SFO", d, d, what);
    sh(c);
}
int main(void)
{
    char t[] = "/tmp/savebackupXXXXXX";
    assert(mkdtemp(t) && !chdir(t));
    save("S1", "one");
    backup_keep("S1");                                                    /* no folder named: nothing is kept */
    assert(!dir_exists("bk"));
    setenv("PS3_SAVE_BACKUP", "bk", 1);
    backup_start(saves);                                                  /* a save from before this version gets its copy */
    sh("diff -r port/savedata/S1 bk/S1");
    save("S1", "two"); save("S2", "other");
    backup_keep("S1"); backup_keep("S2");
    sh("diff -r port/savedata/S1 bk/S1 && grep -q one bk/S1.old/A.DAT && test ! -e bk/S1.new");
    save("S1", "three"); backup_keep("S1");
    sh("grep -q three bk/S1/A.DAT && grep -q two bk/S1.old/A.DAT");
    sh("rm -r port"); ensure_dirs(saves); backup_start(saves);            /* installed again: both come back, no .old does */
    sh("diff -r port/savedata/S1 bk/S1 && diff -r port/savedata/S2 bk/S2 && test $(ls port/savedata | wc -l) = 2");
    sh("rm -r port/savedata/S2"); backup_forget("S2"); backup_forget("S3");   /* deleted in the game */
    sh("rm -r port/savedata/S1"); backup_forget("S1");
    backup_start(saves);
    sh("test $(ls port/savedata | wc -l) = 0 && test -e bk/S1.old/PARAM.SFO && test -e bk/S2.old/PARAM.SFO");
    save("S1", "four"); backup_keep("S1");
    sh("mv bk/S1 bk/S1.new && rm -r port/savedata/S1"); backup_start(saves);  /* ended between the two renames */
    sh("grep -q four port/savedata/S1/A.DAT");
    sh("rm -r port/savedata/S1 bk/S1.new; mkdir -p bk/S4.new; echo x > bk/S4.new/A.DAT"); backup_start(saves);  /* half a copy is no save */
    sh("test ! -e port/savedata/S4");
    save("S5", "five"); sh("chmod 000 port/savedata/S5/A.DAT");
    if (getuid()) { backup_keep("S5"); sh("test ! -e bk/S5"); }           /* (root reads it all the same) */
    sh("rm -rf port bk");
    printf("ok\n");
    return 0;
}
