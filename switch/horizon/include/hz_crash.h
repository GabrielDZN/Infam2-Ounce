#pragma once
/* What was wrong with the last session (hz_crash.c). Before the start menu the last diary (hz_diary.h) and the logs beside it are
 * read; when it did not end well, logs/queda-<date>-<time>.txt says why as far as they show it, and the start menu says so once,
 * with a QR code that opens a report on GitHub. Nothing is sent from the console. HZ_CRASH_NOTICE=0: the file only. */
#include <stddef.h>
#include <switch.h>

#define HZ_ISSUES_URL "https://github.com/GabrielDZN/Infam2-Ounce/issues/new"   /* "" = no QR code, only where the file is */

enum { HZ_CRASH_NONE, HZ_CRASH_FAULT, HZ_CRASH_BLACK, HZ_CRASH_FROZE, HZ_CRASH_BATTERY, HZ_CRASH_HEAT, HZ_CRASH_MEMORY, HZ_CRASH_OTHER };
void hz_crash_look(void);                         /* once, before the menu, when stderr.log.prev and fault.log.prev are in place */
int  hz_crash_found(void);                        /* HZ_CRASH_*: something to say to the player */
/* The notice, until a button or a finger; `finger` tells where one is (1 = down). */
void hz_crash_notice(PadState *pad, int (*finger)(int *x, int *y));
