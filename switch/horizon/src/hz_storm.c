/* The start menu's storm: its schedule and its sound (hz_storm.h). */
#include <hz_storm.h>
#include <math.h>
#include <string.h>

/* ---- the schedule ------------------------------------------------------------------------------------------------ */
/* Most of the screen is under the panels, so the paths go through the header, the gaps between the panels and the margins. */
const hz_storm_path hz_storm_bolts[HZ_STORM_BOLTS] = {
    {930, -10, 1258, 520}, {590, -10, 342, 545}, {1262, -10, 1257, 560}, {760, -10, 620, 500}, {480, 24, 1085, 88},
    {430, -10, 200, 480}, {1050, -10, 860, 520}, {40, -10, 22, 600}, {1080, 34, 390, 82}, {660, -10, 1010, 540},
};
/* One round. Never four in one second: each lights the whole sky, and more than three flashes a second can harm. */
static const struct { unsigned short at; signed char bolt, second; float power; } s_round[] = {
    {500, 0, -1, .95f}, {1250, 1, -1, .8f}, {2050, 9, -1, .85f}, {2800, 2, -1, .8f},
    {3600, 4, 1, 1}, {4120, 0, -1, 1}, {4640, 8, 7, 1}, {5160, 3, 2, 1}, {5680, 6, 5, 1}, {6200, 4, 9, 1}, {6720, 1, 0, 1},
    {7750, 5, -1, .8f},
};
enum { ROUND = sizeof s_round / sizeof s_round[0], RED_FROM = 3300, RED_TO = 6950, TURN = 500, GLOW = 760 };

static float ramp(float v) { v = v < 0 ? 0 : v > 1 ? 1 : v; return v * v * (3 - 2 * v); }
float hz_storm_mood(unsigned ms)
{
    const float t = (float)(ms % HZ_STORM_CYCLE);
    return ramp((t - RED_FROM) / TURN) * (1 - ramp((t - RED_TO) / TURN));
}
hz_storm_strike hz_storm_nth(unsigned n)
{
    const unsigned round = n / ROUND, i = n % ROUND, turn = round * 3;   /* the next rounds use other bolts */
    hz_storm_strike s = {round * HZ_STORM_CYCLE + s_round[i].at, 0, (int)((unsigned)s_round[i].bolt + turn) % HZ_STORM_BOLTS, -1, s_round[i].power};
    if (s_round[i].second >= 0) s.second = (int)((unsigned)s_round[i].second + turn) % HZ_STORM_BOLTS;
    s.thunder = s.at + (hz_storm_mood(s.at) > .3f ? 150 : 240) + n * 37 % 60;
    return s;
}
void hz_storm_glow(unsigned since, float power, float *bolt_light, float *sky_light)
{
    *bolt_light = *sky_light = 0;
    if (since >= GLOW) return;
    const float t = (float)since, fade = 1 - t / GLOW;
    /* The bolt itself flickers once; the sky, which is large, only swells and fades. */
    const float dip = t > 70 && t < 150 ? .45f : 1;
    *bolt_light = power * dip * (t < 150 ? 1 : fade * fade * 1.5f > 1 ? 1 : fade * fade * 1.5f);
    *sky_light = power * (t < 50 ? .3f + .7f * t / 50 : fade * fade * (GLOW / (GLOW - 50.f)) * (GLOW / (GLOW - 50.f)));
}
hz_storm hz_storm_at(unsigned ms, unsigned from)
{
    hz_storm s = {.mood = hz_storm_mood(ms)};
    unsigned n = ms / HZ_STORM_CYCLE * ROUND;
    if (n) --n;   /* the last one of the round before may still glow */
    for (int active = 0; active < HZ_STORM_ACTIVE; ++n) {
        const hz_storm_strike k = hz_storm_nth(n);
        if (k.at > ms) break;
        if (ms - k.at >= GLOW || k.at < from) continue;
        hz_storm_lit l = {.bolt = k.bolt};
        hz_storm_glow(ms - k.at, k.power, &l.bolt_light, &l.sky_light);
        s.lit[s.count++] = l;
        if (k.second >= 0) { l.bolt = k.second; l.sky_light *= .5f; s.lit[s.count++] = l; }
        ++active;
    }
    return s;
}

void hz_storm_touch(unsigned ms, float *roll, float *tick)
{
    *roll = *tick = 0;
    unsigned n = ms / HZ_STORM_CYCLE * ROUND;
    if (n) --n;
    for (;; ++n) {
        const hz_storm_strike k = hz_storm_nth(n);
        if (k.at > ms) return;
        if (ms - k.at < 45 && k.power > .9f) *tick = .10f * k.power;   /* the strong ones only */
        if (ms < k.thunder || ms - k.thunder > 620) continue;
        const float t = (float)(ms - k.thunder) / 620, v = .20f * k.power * (t < .16f ? t / .16f : (1 - t) * (1 - t) * 1.42f) * (.8f + .2f * sinf(t * 31));
        if (v > *roll) *roll = v;
    }
}

/* Uneven, as real ones are. */
const unsigned short hz_storm_volley_at[HZ_STORM_VOLLEY] = {0, 80, 150, 245, 330};
void hz_storm_volley_touch(unsigned since, float *roll, float *tick)
{
    *roll = *tick = 0;
    if (since >= HZ_STORM_VOLLEY_MS - 40) return;
    const float left = 1 - (float)since / (HZ_STORM_VOLLEY_MS - 40);
    for (int i = 0; i < HZ_STORM_VOLLEY; ++i) {
        if (since < hz_storm_volley_at[i]) break;
        const float t = (float)(since - hz_storm_volley_at[i]), hit = expf(-t / 60);
        *tick = fmaxf(*tick, .20f * hit * (.5f + .5f * left));
        *roll = fmaxf(*roll, .36f * left * (.45f + .55f * hit));
    }
}

/* ---- the sound --------------------------------------------------------------------------------------------------- */
/* Rain far away that is mostly single drops over a dull, uneven murmur (an even hiss sounds like a radio between stations),
 * some wind, and thunder that stands well over them, rolling in without a crack. */
static float noise(hz_storm_synth *s)   /* -1..1 */
{
    s->seed ^= s->seed << 13; s->seed ^= s->seed >> 17; s->seed ^= s->seed << 5;
    return (float)(int32_t)s->seed * (1 / 2147483648.0f);
}
void hz_storm_seek(hz_storm_synth *s, unsigned ms)
{
    memset(s, 0, sizeof *s);
    s->seed = 0x2B7E1516;
    s->frame = (unsigned long long)ms * (HZ_STORM_RATE / 1000);
    s->mood = hz_storm_mood(ms);
    s->fade_to = 1; s->gust = s->gust_to = .6f;
    s->shower[0] = s->shower[1] = s->shower_to[0] = s->shower_to[1] = .7f;
    while (hz_storm_nth(s->next).thunder < ms) ++s->next;
}
static void fall(hz_storm_synth *s)   /* one drop: a tiny tone that is gone in a few ms */
{
    for (int i = 0; i < HZ_STORM_DROPS; ++i) {
        if (s->drop[i].left_for > 0) continue;
        const float a = .5f + .5f * noise(s), big = a * a * a, side = .7f * noise(s);
        const float w = 6.2832f * (3000 - 2100 * big + 500 * noise(s)) / HZ_STORM_RATE;      /* the big ones are lower */
        const float r = 1 - 1 / ((.0016f + .0045f * big) * HZ_STORM_RATE);
        s->drop[i].a1 = 2 * r * cosf(w); s->drop[i].a2 = r * r;
        s->drop[i].y2 = 0; s->drop[i].y1 = (.0050f + .030f * big) * sinf(w);
        s->drop[i].left = 1 - side; s->drop[i].right = 1 + side;
        s->drop[i].left_for = (int)((.008f + .022f * big) * HZ_STORM_RATE);
        return;
    }
}
static hz_storm_voice *thunder(hz_storm_synth *s, const hz_storm_strike *k)
{
    hz_storm_voice *v = &s->voice[0];
    for (int i = 1; i < 6; ++i) if (s->voice[i].level < v->level) v = &s->voice[i];   /* the quietest gives way */
    const float mood = hz_storm_mood(k->at), side = (float)(hz_storm_bolts[k->bolt].x1 - 640) / 640 * .35f;
    memset(v, 0, sizeof *v);
    v->level = k->power * (1 - .3f * mood);         /* they overlap in the red storm: each a little softer */
    v->fall = 1 - 1 / ((.80f + .1f * mood) * HZ_STORM_RATE);
    v->deep = 1 - .35f * mood;                     /* lower */
    v->left = 1 - side; v->right = 1 + side;
    v->roll = v->roll_to = 1; v->soft = 5760;       /* 120 ms: no crack */
    return v;
}
void hz_storm_render(hz_storm_synth *s, int16_t *out, int frames)
{
    for (int i = 0; i < frames; ++i, ++s->frame, out += 2) {
        if (s->frame % 48 == 0) {   /* every ms: what changes slowly */
            const unsigned ms = (unsigned)(s->frame / 48);
            s->mood = hz_storm_mood(ms);
            const hz_storm_strike k = hz_storm_nth(s->next);
            if (!s->volley && ms >= k.thunder) { thunder(s, &k); ++s->next; }
            if (s->volley) {   /* a hit with every other bolt, then the way out */
                const int since = s->volley++ - 1;
                for (int i = 0; i < HZ_STORM_VOLLEY; i += 2)
                    if (since == hz_storm_volley_at[i]) {
                        const hz_storm_strike hit = {ms, ms, 7 - i, -1, i ? .6f : .8f};   /* bolts of its side of the screen */
                        thunder(s, &hit)->soft = 1100;
                    }
                if (since == 290) s->fade_to = 0;
            }
            if (ms % 700 == 0) s->gust_to = .6f + .4f * noise(s);
            s->gust += (s->gust_to - s->gust) * .0016f;
            for (int c = 0; c < 2; ++c) {
                if ((ms + (unsigned)c * 210) % 430 == 0) s->shower_to[c] = .7f + .3f * noise(s);
                s->shower[c] += (s->shower_to[c] - s->shower[c]) * .004f;
            }
            if (noise(s) > .76f - .10f * s->mood) fall(s);        /* some 120 a second */
            for (int j = 0; j < 6; ++j) {
                hz_storm_voice *v = &s->voice[j];
                if (v->level > .0005f && --v->wait <= 0) { v->roll_to = .55f + .45f * noise(s); v->wait = 90 + (int)(70 * noise(s)); }
            }
        }
        const float n[2] = {noise(s), noise(s)}, both = n[0] + n[1];
        float lr[2];
        /* wind: a narrow band of noise that wanders with the gusts */
        const float f = .022f + .02f * s->gust;
        s->wind[0] += f * s->wind[1];
        s->wind[1] += f * (both - s->wind[0] - .5f * s->wind[1]);
        const float wind = s->wind[1] * (.0018f + .0022f * s->gust) * (1 + .5f * s->mood);
        for (int c = 0; c < 2; ++c) {   /* the rain's murmur: noise under some 900 Hz, without its lows */
            s->rain[c] += .11f * (n[c] - s->rain[c]);
            s->rain[2 + c] += .11f * (s->rain[c] - s->rain[2 + c]);
            s->rain[4 + c] += .025f * (s->rain[2 + c] - s->rain[4 + c]);
            lr[c] = (s->rain[2 + c] - s->rain[4 + c]) * .072f * s->shower[c] * (1 + .15f * s->mood) + wind;
        }
        for (int j = 0; j < HZ_STORM_DROPS; ++j) {
            if (s->drop[j].left_for <= 0) continue;
            --s->drop[j].left_for;
            const float y = s->drop[j].a1 * s->drop[j].y1 - s->drop[j].a2 * s->drop[j].y2;
            s->drop[j].y2 = s->drop[j].y1; s->drop[j].y1 = y;
            lr[0] += y * s->drop[j].left; lr[1] += y * s->drop[j].right;
        }
        for (int j = 0; j < 6; ++j) {   /* thunder: two bands of low noise that swell, roll and die away */
            hz_storm_voice *v = &s->voice[j];
            if (v->level <= .0005f) continue;
            const float rise = v->rise < (unsigned)v->soft ? (float)v->rise / (float)v->soft : 1;
            v->rise++;
            v->level *= v->fall;
            v->roll += (v->roll_to - v->roll) * .0006f;
            v->low[0] += .022f * v->deep * (both - v->low[0]);
            v->low[1] += .022f * v->deep * (v->low[0] - v->low[1]);
            v->mid[0] += .042f * v->deep * (both - v->mid[0]);
            v->mid[1] += .042f * v->deep * (v->mid[0] - v->mid[1]);
            const float b = 1.7f * v->level * rise * rise * v->roll * (v->low[1] + (v->mid[1] - v->low[1]) * (.45f + .55f * fminf(v->level, 1)));   /* (a small speaker plays the higher band only) */
            lr[0] += b * v->left; lr[1] += b * v->right;
        }
        const float step = s->volley ? 1.0f / 13440 : 1.0f / 1920;   /* 40 ms from silence to full and back; 280 after the volley */
        if (s->fade < s->fade_to) { s->fade += step; if (s->fade > 1) s->fade = 1; }
        else if (s->fade > s->fade_to) { s->fade -= step; if (s->fade < 0) s->fade = 0; }
        for (int c = 0; c < 2; ++c) {   /* no offset, and never past a level nobody would mind */
            s->out[c] = lr[c] - s->in[c] + .9965f * s->out[c];
            s->in[c] = lr[c];
            float v = s->out[c];
            const float over = fabsf(v) - .17f;
            if (over > 0) v = copysignf(.17f + .05f * over / (over + .05f), v);
            out[c] = (int16_t)lrintf(v * s->fade * s->fade * 32767);
        }
    }
}

/* ---- the console's output ---------------------------------------------------------------------------------------- */
#ifdef __SWITCH__
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <switch.h>

enum { FRAMES = 1024, BYTES = FRAMES * 4, BUFFERS = 3 };   /* a buffer is one 4 KiB page, as in hz_audio.c; 64 ms queued */
Result __real_threadCreate(Thread *t, ThreadFunc entry, void *arg, void *stack_mem, size_t stack_sz, int prio, int cpuid);   /* hz_tls.c wraps it for the game's */
static Thread s_thread;
static int s_running;                       /* the thread exists: only the menu's thread looks at it */
static int s_leave, s_volley;
static unsigned char *s_memory;
static AudioOutBuffer s_buffers[BUFFERS];
static hz_storm_synth s_synth;
static unsigned s_from_ms;
static u64 s_from_tick;
static Result s_result;                     /* why there was no sound; written before the thread ends */

static unsigned now_ms(void) { return s_from_ms + (unsigned)(armTicksToNs(armGetSystemTick() - s_from_tick) / 1000000ull); }
static void take_back(int *mine)            /* the buffers audout is done with */
{
    AudioOutBuffer *released = NULL;
    u32 count = 0;
    while (R_SUCCEEDED(audoutGetReleasedAudioOutBuffer(&released, &count)) && count && released) {
        for (int i = 0; i < BUFFERS; ++i) if (&s_buffers[i] == released) mine[i] = 1;
        released = NULL; count = 0;
    }
}
static void play(void *unused)
{
    (void)unused;
    int mine[BUFFERS], ending = 0, late = 0;
    Result rc = audoutInitialize();
    if (R_FAILED(rc)) { s_result = rc; return; }
    rc = audoutStartAudioOut();
    for (int i = 0; i < BUFFERS; ++i) {
        s_buffers[i] = (AudioOutBuffer){.buffer = s_memory + i * BYTES, .buffer_size = BYTES, .data_size = BYTES};
        mine[i] = 1;
    }
    hz_storm_seek(&s_synth, now_ms());
    while (R_SUCCEEDED(rc) && ending < 2) {   /* the fade out takes two buffers */
        if (__atomic_load_n(&s_leave, __ATOMIC_ACQUIRE) && ++late > 20) break;   /* 100 ms and it takes nothing: the device is stuck */
        take_back(mine);
        int queued = 0;
        for (int i = 0; i < BUFFERS; ++i) queued += !mine[i];
        for (int i = 0; i < BUFFERS && ending < 2; ++i) {
            if (!mine[i]) continue;
            if (!s_synth.volley && __atomic_load_n(&s_volley, __ATOMIC_ACQUIRE)) s_synth.volley = 1;
            if (__atomic_load_n(&s_leave, __ATOMIC_ACQUIRE)) { s_synth.fade_to = 0; s_synth.volley = 0; ++ending; }
            else if (s_synth.volley) { if (s_synth.fade <= 0) ending = 2; }   /* silent by now: it need not be asked */
            else {   /* after HOME, or a long wait for the processor: back to where the picture is */
                const int heard = (int)(s_synth.frame / 48), due = (int)now_ms() + queued * FRAMES / 48;
                if (abs(heard - due) > 120) hz_storm_seek(&s_synth, (unsigned)due);
            }
            hz_storm_render(&s_synth, s_buffers[i].buffer, FRAMES);
            rc = audoutAppendAudioOutBuffer(&s_buffers[i]);
            if (R_FAILED(rc)) break;
            mine[i] = 0; ++queued;
        }
        svcSleepThread(5000000ll);
    }
    for (int tries = 0; tries < 20; ++tries) {   /* 100 ms at most: what is queued is heard to its end */
        int left = 0;
        take_back(mine);
        for (int i = 0; i < BUFFERS; ++i) left += !mine[i];
        if (!left) break;
        if (tries == 19) { bool flushed; audoutFlushAudioOutBuffers(&flushed); }
        svcSleepThread(5000000ll);
    }
    audoutStopAudioOut();
    audoutExit();
    s_result = rc;
}
void hz_storm_sound_volley(void) { __atomic_store_n(&s_volley, 1, __ATOMIC_RELEASE); }
void hz_storm_sound_off(void) { __atomic_store_n(&s_leave, 1, __ATOMIC_RELEASE); }
void hz_storm_sound_close(void)
{
    if (!s_running) return;
    hz_storm_sound_off();
    threadWaitForExit(&s_thread);
    threadClose(&s_thread);
    free(s_memory);
    s_memory = NULL; s_running = 0;
    fprintf(stderr, "[launcher] menu sound closed (result 0x%x)\n", (unsigned)s_result);
}
void hz_storm_sound_on(unsigned ms)
{
    hz_storm_sound_close();   /* one that is still fading out */
    s_leave = s_volley = 0; s_result = 0;
    s_from_ms = ms; s_from_tick = armGetSystemTick();
    Result rc = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    s_memory = memalign(0x1000, BUFFERS * BYTES);
    if (s_memory) {
        rc = __real_threadCreate(&s_thread, play, NULL, NULL, 0x8000, 0x2B, -2);   /* just before the menu, which draws all the time */
        if (R_FAILED(rc)) rc = __real_threadCreate(&s_thread, play, NULL, NULL, 0x8000, 0x2C, -2);   /* the menu's own: always allowed */
        if (R_SUCCEEDED(rc) && R_FAILED(rc = threadStart(&s_thread))) threadClose(&s_thread);
    }
    s_running = R_SUCCEEDED(rc);
    if (s_running) return;
    free(s_memory);
    s_memory = NULL;
    fprintf(stderr, "[launcher] no menu sound (result 0x%x)\n", (unsigned)rc);
}
#endif
