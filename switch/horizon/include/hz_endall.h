#pragma once
/* Ending every thread of the game, so that main() can go back to hbloader (hz_endall.c). Switch 2 only. */
#include <stdint.h>
extern volatile int hz_ending;             /* 1 = each thread leaves at its next wait or lock */
void hz_end_leave(void);                   /* ends the calling thread, unless it is one that does the closing */
static inline void hz_end_point(void) { if (__builtin_expect(__atomic_load_n(&hz_ending, __ATOMIC_RELAXED), 0)) hz_end_leave(); }
void hz_end_exempt(void);                  /* the calling thread stays */
/* From the main thread, exempt: 1 = all of them have ended and their stacks are released. log: what happened. */
int hz_end_all_threads(int max_ms, char *log, unsigned size);
