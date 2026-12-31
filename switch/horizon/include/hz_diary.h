#pragma once
/* The session diary (hz_diary.c): logs/partida-<date>-<time>.tsv, one line a second for as long as the game runs, with what
 * happened in between (settings, pauses, dock, D mode) and the settings in force at its top; and logs/resumo-<date>-<time>.txt, the
 * same in words, a part every five minutes. A session that did
 * not end the normal way is found at the next start and its last minutes are put aside in logs/queda-<date>-<time>.txt.
 * On by itself; HZ_DIARY=0 turns it off. switch2/tools/logs.py reads them. */
#include <stdint.h>
void hz_diary_start(void);                        /* once, when the game starts */
void hz_diary_stop(void);                         /* the game closes in the normal way */
void hz_diary_frame(uint64_t ns, uint64_t game_frames);   /* hz_perf.c: a new game frame was shown */
void hz_diary_gpu(double us, unsigned draws);     /* the renderer: a finished frame */
void hz_diary_event(const char *format, ...) __attribute__((format(printf, 1, 2)));   /* any thread */
