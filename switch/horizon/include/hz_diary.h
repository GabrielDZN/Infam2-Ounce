#pragma once
/* The session diary (hz_diary.c): logs/partida-<date>-<time>.tsv, one line a second for as long as the game runs, with what
 * happened in between (settings, pauses, dock, external power) and the settings in force at its top; and logs/resumo-<date>-<time>.txt, the
 * same in words, a part every five minutes.
 * On by itself; HZ_DIARY=0 turns it off. switch2/tools/logs.py reads them. */
#include <stdint.h>
#ifndef HZ_DIARY_DIR
#define HZ_DIARY_DIR "sdmc:/switch/infamous2-port/logs"
#endif
void hz_diary_start(void);                        /* once, when the game starts */
void hz_diary_stop(void);                         /* the game closes in the normal way */
void hz_diary_frame(uint64_t ns, uint64_t game_frames);   /* hz_perf.c: a new game frame was shown */
void hz_diary_gpu(double us, unsigned draws);     /* the renderer: a finished frame */
void hz_diary_event(const char *format, ...) __attribute__((format(printf, 1, 2)));   /* any thread */
int  hz_diary_files(const char *with, char (*name)[64], int max);   /* the names in the folder that start so, oldest first */
void hz_diary_keep(const char *with, int keep);   /* deletes the oldest of them */
