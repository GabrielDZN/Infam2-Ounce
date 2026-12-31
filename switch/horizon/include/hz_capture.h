#pragma once
/* A 60 s log on demand (hz_capture.c): ZL+ZR held 1.5 s, or the in-game menu. One readable file per capture,
 * logs/captura-<date>-<time>.txt: summary, settings in force, second by second, slowest frames, CPU by thread. */
#include <stdint.h>
void hz_capture_init(void);                       /* once, with the menu */
int  hz_capture_start(const char *how, int delay_ms);   /* 0 = one is running already */
void hz_capture_stop(void);                       /* the game closes: writes what there is; waits at most 2 s */
void hz_capture_event(const char *format, ...) __attribute__((format(printf, 1, 2)));   /* a setting changed... */
int  hz_capture_banner(char *text, unsigned size);   /* for the bottom of the screen, UTF-8 in the player's language: 0 = nothing, 1 = at work, 2 = done */
int  hz_capture_left(void);                       /* seconds still to record, -1 = not recording */
void hz_capture_frame(uint64_t ns, uint64_t game_frames);   /* hz_perf.c: a new game frame was shown */
void hz_capture_gpu(double us, unsigned draws);   /* the renderer: a finished frame */
