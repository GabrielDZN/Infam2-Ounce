/* The characters' own clock: people_clock.h. How seldom a calm one thinks goes by its distance from Cole:
 *   leve    under 25 m every frame, to 50 m 30 a second, to 90 m 15, beyond 7.5
 *   forte   under 15 m every frame, to 30 m 30 a second, to 50 m 15, beyond 7.5
 * A rate is a whole number of frames, and each character's place in it comes from its address, so they take turns. Whoever is not
 * calm, was hit, has a new target or new orders is every frame (char_clock.cpp says so through people_busy). */
#include "../game_memory.h"
#include "../scene_nodes.h"
#include "people_clock.h"

extern "C" int hz_far_people __attribute__((weak));               /* hz_entry.c, read again about once a second */

using namespace game;

static const uint32_t kCole = 0x00A6E9E4;                         /* -> his entity */
static const uint32_t kPlace = 0xE0;                              /* an entity's place, cm */
static const uint32_t kLengths[3] = {kFrameClock + 0x08, kFrameClock + 0x18, kFrameClock + 0x28};   /* world, cameras, animation */

static struct { uint32_t entity; double until; } s_busy[1024];
static uint32_t s_frame, s_stamp[2];
static double s_time;
static float s_length, s_x, s_y, s_z;
static bool s_placed;                                             /* Cole's place is known */
static uint32_t s_was[3], s_set[3];
static bool s_inside;

static bool number(float f) { return f - f == 0.0f && f < 1.0e8f && f > -1.0e8f; }
static uint32_t turn(uint32_t entity) { return (entity >> 4) * 2654435761u >> 16; }

static void newFrame()
{
    const uint32_t hi = load32(kFrameClock + 0xE0), lo = load32(kFrameClock + 0xE4);
    if (hi == s_stamp[0] && lo == s_stamp[1]) return;
    s_stamp[0] = hi; s_stamp[1] = lo;
    s_frame++;
    const float length = loadFloat(kLengths[0]);
    s_length = length > 0.0f && length < 0.25f ? length : 1.0f / 30.0f;
    s_time += s_length;
    const uint32_t cole = load32(kCole);
    s_placed = false;
    if (cole < 0x10000u || (cole & 3u)) return;
    s_x = loadFloat(cole + kPlace); s_y = loadFloat(cole + kPlace + 4); s_z = loadFloat(cole + kPlace + 8);
    s_placed = number(s_x) && number(s_y) && number(s_z);
}

bool people_clock_on(void) { return &hz_far_people && __atomic_load_n(&hz_far_people, __ATOMIC_RELAXED) > 0; }

void people_busy(uint32_t entity, float seconds)
{
    newFrame();
    auto& b = s_busy[turn(entity) & 1023u];                       /* two at one place: the later one's time counts for both */
    const double until = s_time + seconds;
    if (b.entity != entity || b.until < until) { b.entity = entity; if (b.until < until) b.until = until; }
}

int people_due(uint32_t entity, float* dt)
{
    newFrame();
    if (dt) *dt = s_length;
    if (!s_placed || s_time < s_busy[turn(entity) & 1023u].until) return 1;
    const float x = loadFloat(entity + kPlace) - s_x, y = loadFloat(entity + kPlace + 4) - s_y, z = loadFloat(entity + kPlace + 8) - s_z;
    const float d2 = x * x + y * y + z * z;
    if (!(d2 < 1.0e12f)) return 1;
    static const float limits[2][3] = {{2500.0f, 5000.0f, 9000.0f}, {1500.0f, 3000.0f, 5000.0f}};
    const float* at = limits[__atomic_load_n(&hz_far_people, __ATOMIC_RELAXED) >= 2];
    if (d2 < at[0] * at[0]) return 1;
    const float every = d2 < at[1] * at[1] ? 1.0f / 30.0f : d2 < at[2] * at[2] ? 1.0f / 15.0f : 1.0f / 7.5f;
    const uint32_t frames = (uint32_t)(every / s_length + 0.5f);
    return frames <= 1u || (s_frame + turn(entity)) % frames == 0u;
}

void people_enter(float dt)
{
    if (s_inside) return;
    s_inside = true;
    const float length = loadFloat(kLengths[0]);
    const float by = length > 1.0e-6f && dt > 0.0f ? dt / length : 1.0f;   /* the three clocks keep their pace to each other */
    for (int k = 0; k < 3; k++) {
        s_was[k] = s_set[k] = load32(kLengths[k]);
        if (by == 1.0f) continue;
        storeFloat(kLengths[k], k ? loadFloat(kLengths[k]) * by : dt);
        s_set[k] = load32(kLengths[k]);
    }
}
void people_leave(void)
{
    if (!s_inside) return;
    s_inside = false;
    for (int k = 0; k < 3; k++)                                   /* (the game wrote it meanwhile: its value stays) */
        if (s_set[k] != s_was[k] && load32(kLengths[k]) == s_set[k]) store32(kLengths[k], s_was[k]);
}
