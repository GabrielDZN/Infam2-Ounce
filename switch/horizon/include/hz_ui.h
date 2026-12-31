#pragma once
/* The start menu's picture (hz_ui.c), drawn by the CPU into a 1280x720 buffer of 0x00BBGGRR values. Plain C, no console
 * calls: it also builds on a PC, to look at the menu without the console. All text is UTF-8 (Portuguese letters). */
#include <stddef.h>
#include <stdint.h>

enum { HZ_UI_W = 1280, HZ_UI_H = 720, HZ_UI_TABS = 3, HZ_UI_ROWS = 8 };
enum { HZ_UI_NONE = -1, HZ_UI_START, HZ_UI_RESET, HZ_UI_QUIT };

typedef struct { const char *label, *value; int count, pick; } hz_ui_row;   /* pick: which of the `count` choices, or -1 */
typedef struct {
    const char *version;
    const char *tabs[HZ_UI_TABS];
    int tab;                        /* the section shown */
    hz_ui_row rows[HZ_UI_ROWS];
    int nrows, row;                 /* row: the selected one, or -1 */
    int action;                     /* the selected one of HZ_UI_START.., or HZ_UI_NONE */
    const char *hint;
    int notice;                     /* the hint is an answer to something just done */
    int left;                       /* seconds to the automatic start; 0 = it waits */
    float left_part;                /* the same as a share of the whole wait, 1..0 */
    unsigned ms;                    /* for the slow animations */
} hz_ui_view;

/* What a finger at x, y (of 1280x720) is on: a section, one of the `nrows` rows shown (side -1 / 1: the half of its value with
 * that arrow, 0: its name) or one of HZ_UI_START... */
enum { HZ_UI_HIT_NOTHING, HZ_UI_HIT_TAB, HZ_UI_HIT_ROW, HZ_UI_HIT_ACTION };
typedef struct { int kind, index, side; } hz_ui_hit;
hz_ui_hit hz_ui_find(int x, int y, int nrows);

int  hz_ui_open(void);              /* paints the background; 0 = no memory */
void hz_ui_draw(uint32_t *pixels, uint32_t stride, const hz_ui_view *v);
void hz_ui_close(void);
void hz_ui_plain(char *out, size_t size, const char *utf8);   /* without accents, for the text console */
