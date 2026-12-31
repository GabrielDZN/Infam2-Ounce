#pragma once
/* The start menu's storm (hz_storm.c): when each bolt strikes, how red it is, and what it sounds like. One schedule, a pure
 * function of the milliseconds since the menu opened, so the picture (hz_ui.c) and the thunder always agree. Plain C except
 * the sound's output: it also builds on a PC. */
#include <stdint.h>

enum { HZ_STORM_CYCLE = 8500, HZ_STORM_BOLTS = 10, HZ_STORM_ACTIVE = 4, HZ_STORM_RATE = 48000, HZ_STORM_DROPS = 10 };

typedef struct { short x0, y0, x1, y1; } hz_storm_path;   /* from the clouds to where it strikes, of 1280x720 */
extern const hz_storm_path hz_storm_bolts[HZ_STORM_BOLTS];

typedef struct {
    unsigned at, thunder;           /* ms: the light, and its thunder a little later */
    int bolt, second;               /* which of the bolts; second: another one with it, or -1 */
    float power;
} hz_storm_strike;
hz_storm_strike hz_storm_nth(unsigned n);   /* the n-th strike since the menu opened */

typedef struct { int bolt; float bolt_light, sky_light; } hz_storm_lit;
typedef struct {
    float mood;                     /* 0 = the blue storm (good karma), 1 = the red, stronger one (bad karma) */
    int count;
    hz_storm_lit lit[HZ_STORM_ACTIVE * 2];
} hz_storm;
float hz_storm_mood(unsigned ms);
hz_storm hz_storm_at(unsigned ms, unsigned from);   /* from: strikes before that moment are left out */
void hz_storm_glow(unsigned since, float power, float *bolt_light, float *sky_light);   /* `since` ms after a strike */

/* What a hand feels at that moment, 0..1: a short tick with a near bolt, then its thunder rolling away. Zero most of the time. */
void hz_storm_touch(unsigned ms, float *roll, float *tick);

/* The game starts: a volley of bolts on the start button, `since` ms after the press (hz_ui.c draws it, over in HZ_STORM_VOLLEY_MS). */
enum { HZ_STORM_VOLLEY = 5, HZ_STORM_VOLLEY_MS = 560 };
extern const unsigned short hz_storm_volley_at[HZ_STORM_VOLLEY];
void hz_storm_volley_touch(unsigned since, float *roll, float *tick);

/* The sound, made here from filtered noise: s16 stereo, 48 kHz. */
typedef struct { float level, fall, deep, left, right, low[2], mid[2], roll, roll_to; int wait, soft; unsigned long long rise; } hz_storm_voice;   /* soft: frames until it is at its loudest */
typedef struct {
    unsigned long long frame;       /* since the menu opened */
    unsigned next;                  /* the next strike to be heard */
    uint32_t seed;
    float mood, fade, fade_to, rain[6], wind[2], gust, gust_to, out[2], in[2];
    float shower[2], shower_to[2];  /* how hard it rains on each side: it comes and goes */
    hz_storm_voice voice[6];
    int volley;                     /* 0 = none; else 1 + the ms since it began */
    struct { float y1, y2, a1, a2, left, right; int left_for; } drop[HZ_STORM_DROPS];
} hz_storm_synth;
void hz_storm_seek(hz_storm_synth *s, unsigned ms);   /* starts there, silent, and fades in */
void hz_storm_render(hz_storm_synth *s, int16_t *out, int frames);   /* goes on from the last call; any block size */

/* The console's sound output (audout), on a thread of its own. Nothing here can stop the menu: refused = no sound. */
void hz_storm_sound_on(unsigned ms);
void hz_storm_sound_volley(void);   /* its thunder now, and then the whole storm fades away by itself */
void hz_storm_sound_off(void);      /* asks for the fade out and returns at once */
void hz_storm_sound_close(void);    /* the same, and waits until the device is given back: before the game opens it */
