/* A second copy of every save, outside the port's own folder: $PS3_SAVE_BACKUP/<save>/ (unset: none is kept).
 * Included by cellSaveData.c alone. After a save is finished its folder is copied whole beside the last copy and only then
 * takes its place; the copy before it stays as <save>.old. A save that is deleted in the game leaves only its .old.
 * At the first use: with no save at all in the port's folder (it was deleted, or the port was installed again) the copies
 * come back; a save that has no copy yet gets one. PARAM.SFO, which makes a folder a save, is always copied last. */
#ifndef _WIN32
static const char* backup_root(void)
{
    const char* e = getenv("PS3_SAVE_BACKUP");
    return e && *e ? e : NULL;
}

static int backup_dots(const char* n) { return !strcmp(n, ".") || !strcmp(n, ".."); }

static int backup_aside(const char* n)   /* <save>.old, <save>.new */
{
    const size_t k = strlen(n);
    return k > 4 && (!strcmp(n + k - 4, ".old") || !strcmp(n + k - 4, ".new"));
}

static void backup_drop(const char* dir)
{
    DIR* dp = opendir(dir);
    if (!dp) return;
    struct dirent* de;
    while ((de = readdir(dp)) != NULL) {
        if (backup_dots(de->d_name)) continue;
        char f[1400];
        snprintf(f, sizeof f, "%s/%s", dir, de->d_name);
        remove(f);
    }
    closedir(dp);
    rmdir(dir);
}

static long backup_file(const char* from, const char* to)   /* its bytes, or -1 */
{
    static char buf[256 << 10];   /* one save operation at a time */
    FILE* a = fopen(from, "rb");
    if (!a) return -1;
    FILE* b = fopen(to, "wb");
    long all = 0;
    int ok = b != NULL;
    while (ok) {
        const size_t n = fread(buf, 1, sizeof buf, a);
        if (!n) { ok = !ferror(a); break; }
        ok = fwrite(buf, 1, n, b) == n;
        all += (long)n;
    }
    fclose(a);
    if (b && fclose(b) != 0) ok = 0;
    HOST_STAT_T st;
    return ok && HOST_STAT(to, &st) == 0 && (long)st.st_size == all ? all : -1;
}

static long backup_copy(const char* from, const char* to)   /* a save's folder into an empty one; its bytes, or -1 */
{
    backup_drop(to);
    ensure_dirs(to);
    DIR* dp = opendir(from);
    if (!dp) return -1;
    long all = 0;
    struct dirent* de;
    char a[1400], b[1400];
    while (all >= 0 && (de = readdir(dp)) != NULL) {
        const size_t k = strlen(de->d_name);
        if (backup_dots(de->d_name) || !strcmp(de->d_name, "PARAM.SFO") || (k > 4 && !strcmp(de->d_name + k - 4, ".tmp"))) continue;
        snprintf(a, sizeof a, "%s/%s", from, de->d_name);
        snprintf(b, sizeof b, "%s/%s", to, de->d_name);
        const long n = backup_file(a, b);
        all = n < 0 ? -1 : all + n;
    }
    closedir(dp);
    if (all < 0) return -1;
    snprintf(a, sizeof a, "%s/PARAM.SFO", from);
    snprintf(b, sizeof b, "%s/PARAM.SFO", to);
    const long n = backup_file(a, b);
    return n < 0 ? -1 : all + n;
}

static void backup_keep(const char* name)   /* the save was written: its copy */
{
    const char* root = backup_root();
    char from[1024], at[1024], fresh[1100], old[1100];
    if (!root || !name || !*name || strchr(name, '/')) return;
    build_save_path(from, sizeof from, name);
    if (!dir_has_save(from)) return;
    snprintf(at, sizeof at, "%s/%s", root, name);
    snprintf(fresh, sizeof fresh, "%s.new", at);
    snprintf(old, sizeof old, "%s.old", at);
    const long n = backup_copy(from, fresh);
    int ok = n >= 0;
    if (!ok) backup_drop(fresh);
    if (ok && dir_exists(at)) {
        backup_drop(old);
        ok = rename(at, old) == 0;
    }
    ok = ok && rename(fresh, at) == 0;
    printf("[savebackup] '%s': %s, %ld bytes\n", name, ok ? "copied" : "NOT copied", n);
}

static void backup_forget(const char* name)   /* the player deleted the save: it must not come back by itself */
{
    const char* root = backup_root();
    char at[1024], old[1100], fresh[1100];
    if (!root) return;
    snprintf(at, sizeof at, "%s/%s", root, name);
    snprintf(old, sizeof old, "%s.old", at);
    snprintf(fresh, sizeof fresh, "%s.new", at);
    backup_drop(fresh);
    if (!dir_exists(at)) return;
    backup_drop(old);
    if (rename(at, old) != 0) backup_drop(at);
}

static void backup_start(const char* saves)   /* `saves`: the port's own folder of saves */
{
    const char* root = backup_root();
    if (!root) return;
    char a[1400], b[1400];
    struct dirent* de;
    int have = 0;
    DIR* dp = opendir(saves);
    while (dp && (de = readdir(dp)) != NULL) {
        snprintf(a, sizeof a, "%s/%s", saves, de->d_name);
        if (backup_dots(de->d_name) || !dir_has_save(a)) continue;
        have++;
        snprintf(b, sizeof b, "%s/%s", root, de->d_name);
        if (!dir_has_save(b)) backup_keep(de->d_name);
    }
    if (dp) closedir(dp);
    if (have) return;
    dp = opendir(root);
    while (dp && (de = readdir(dp)) != NULL) {
        char name[256];
        snprintf(name, sizeof name, "%s", de->d_name);
        const size_t k = strlen(name);
        if (backup_dots(name) || (k > 4 && !strcmp(name + k - 4, ".old"))) continue;
        snprintf(a, sizeof a, "%s/%s", root, name);
        if (backup_aside(name)) {   /* the game ended between the two renames: only the new one is there */
            name[k - 4] = 0;
            snprintf(b, sizeof b, "%s/%s", root, name);
            if (dir_has_save(b)) continue;
        }
        if (!dir_has_save(a)) continue;
        snprintf(b, sizeof b, "%s/%s", saves, name);
        const long n = backup_copy(a, b);
        if (n < 0) backup_drop(b);
        printf("[savebackup] '%s': %s, %ld bytes\n", name, n < 0 ? "could NOT be brought back" : "brought back", n);
    }
    if (dp) closedir(dp);
}
#else
static void backup_keep(const char* name) { (void)name; }
static void backup_forget(const char* name) { (void)name; }
static void backup_start(const char* saves) { (void)saves; }
#endif
