/* The loading picture's state (hz_loading.h): the bar follows the steps of the start that are really done. */
#include <hz_console.h>
#include <hz_loading.h>
#include <hz_ui.h>
#include <math.h>
#include <string.h>
#include <switch.h>

/* The bar's place once a step is done, by how long the steps take on the console: 1.5 to 2 s in all (logs of 2026-12-30/31),
 * a third of it the self-tests. It is never full: when the game is ready its own window takes the screen. */
static const float s_place[HZ_LOADING_STEPS] = {.03f, .12f, .24f, .32f, .50f, .54f, .64f, .69f, .76f, .84f, .90f, .95f};
static const struct { const char *text; int step; } s_lines[] = {
    {"[hz2-memory] guest window", HZ_LOADING_MEMORY}, {"[ppu] loaded ", HZ_LOADING_PROGRAM}, {"[SPU] thread_group_create", HZ_LOADING_SPU},
    {"_cellGcmInitBody", HZ_LOADING_GRAPHICS}, {"[fs] open '", HZ_LOADING_FILES}, {"patch4.psarc", HZ_LOADING_LAST},
};
static int s_active, s_step;
static unsigned s_ms, s_drawn;
static u64 s_begin;
static float s_part, s_step_at;
static int s_step_was;
static const char *s_note;
static char s_held[4096];
static size_t s_held_length;

int hz_loading_active(void) { return __atomic_load_n(&s_active, __ATOMIC_ACQUIRE); }
unsigned hz_loading_since(void) { return (unsigned)(armTicksToNs(armGetSystemTick() - s_begin) / 1000000ull); }
void hz_loading_note(const char *note) { s_note = note; }
void hz_loading_start(unsigned ms)
{
    s_ms = ms; s_begin = armGetSystemTick();
    s_step = s_step_was = 0; s_part = s_step_at = 0; s_drawn = 0;
    s_note = NULL; s_held_length = 0;
    __atomic_store_n(&s_active, 1, __ATOMIC_RELEASE);
}
void hz_loading_step(int step)
{
    int was = __atomic_load_n(&s_step, __ATOMIC_RELAXED);
    while (step > was && !__atomic_compare_exchange_n(&s_step, &was, step, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
}
void hz_loading_line(const char *line)
{
    for (size_t i = 0; i < sizeof s_lines / sizeof s_lines[0]; ++i)
        if (s_lines[i].step > __atomic_load_n(&s_step, __ATOMIC_RELAXED) && strstr(line, s_lines[i].text)) hz_loading_step(s_lines[i].step);
}
int hz_loading_hold(const char *text, size_t length)
{
    if (!hz_loading_active()) return 0;
    if (length < sizeof s_held - s_held_length) {   /* the start's lines take 1.5 KiB */
        memcpy(s_held + s_held_length, text, length);
        s_held_length += length;
    }
    return 1;
}
int hz_loading_draw(void)
{
    uint32_t stride, *pixels = hz_loading_active() ? hz_console_pixels(&stride) : NULL;
    if (!pixels) return 0;
    const unsigned since = hz_loading_since();
    const int step = __atomic_load_n(&s_step, __ATOMIC_ACQUIRE);
    if (step != s_step_was) { s_step_was = step; s_step_at = (float)since; }
    /* Between two steps it creeps, over some seconds, through less than half of the way to the next one. */
    const float next = step + 1 < HZ_LOADING_STEPS ? s_place[step + 1] : 1, wait = (float)since - s_step_at;
    const float real = s_place[step] + (next - s_place[step]) * .45f * wait / (wait + 1500);
    s_part += (real - s_part) * (1 - expf(-(float)(since - s_drawn) / 110));   /* what is shown runs after it */
    s_drawn = since;
    const hz_ui_boot v = {.ms = s_ms + since, .since = since, .part = s_part, .note = s_note};
    return hz_ui_loading(pixels, stride, &v);
}
const char *hz_loading_end(void)
{
    if (!hz_loading_active()) return NULL;
    __atomic_store_n(&s_active, 0, __ATOMIC_RELEASE);
    hz_ui_close();
    s_held[s_held_length] = 0;
    return s_held;
}
