/* The player's screenshot: hz_shot.h. The renderer copies one picture in passing; it is made into a PNG here, on a low thread,
 * which takes a second or so and does not stop the game. */
#include <hz_shot.h>
#include <hz_diary.h>
#include <hz_lang.h>
#include <hz_rumble.h>
#include <switch.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define HZ_SHOT_DIR "sdmc:/switch/infamous2-port/prints"
int rsx_vk_shot(const char *path);                 /* engine/libs/video/rsx_vulkan_backend.c: 1 = it is on the card */
static volatile int s_busy, s_ok;
static volatile uint64_t s_banner_until;

static uint64_t now_ns(void) { return armTicksToNs(armGetSystemTick()); }
static void *shot_thread(void *unused)
{
    (void)unused;
    svcSetThreadPriority(threadGetCurHandle(), 44);
    time_t now = time(NULL);
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    localtime_r(&now, &tm);
    char stamp[32], path[160];
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
    const char *mode = getenv("HZ_MODE"), *other = getenv("HZ_MODE_OTHER");
    if (mode && !strcmp(mode, "avancado")) mode = other && strcmp(other, "livre") ? other : "ajustes";
    mkdir(HZ_SHOT_DIR, 0777);
    snprintf(path, sizeof path, HZ_SHOT_DIR "/%s-%s.png", stamp, mode && *mode ? mode : "ajustes");
    s_ok = rsx_vk_shot(path);
    fprintf(stderr, "[shot] %s %s\n", path, s_ok ? "saved" : "NOT saved");
    hz_diary_event("print %s", s_ok ? strrchr(path, '/') + 1 : "nao gravado");
    if (s_ok) {
        const char *e = getenv("PS3_RUMBLE_STRENGTH");
        if (!e || atoi(e) > 0) hz_rumble_set(0, 30000, 20000, 120);
    }
    s_banner_until = now_ns() + 3000000000ull;
    __atomic_store_n(&s_busy, 0, __ATOMIC_RELEASE);
    return NULL;
}
void hz_shot_take(void)
{
    pthread_t t;
    if (__atomic_exchange_n(&s_busy, 1, __ATOMIC_ACQ_REL)) return;
    s_banner_until = 0;                            /* the last one's words are not in this one */
    if (pthread_create(&t, NULL, shot_thread, NULL) == 0) pthread_detach(t);
    else __atomic_store_n(&s_busy, 0, __ATOMIC_RELEASE);
}
int hz_shot_banner(char *text, unsigned size)      /* nothing while the picture is taken: it would be in it */
{
    if (__atomic_load_n(&s_busy, __ATOMIC_ACQUIRE) || now_ns() >= s_banner_until) return 0;
    snprintf(text, size, "%s", hz_t(s_ok ? "PRINT SALVO" : "NÃO CONSEGUI SALVAR O PRINT"));
    return 2;
}
