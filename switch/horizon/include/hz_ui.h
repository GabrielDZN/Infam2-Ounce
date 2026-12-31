#pragma once
/* The start menu's picture (hz_ui.c), drawn by the CPU into a 1280x720 buffer of 0x00BBGGRR values. Plain C, no console
 * calls: it also builds on a PC, to look at the menu without the console. All text is UTF-8, in the
 * player's language (hz_lang.h). */
#include <stddef.h>
#include <stdint.h>

enum { HZ_UI_W = 1280, HZ_UI_H = 720, HZ_UI_TABS = 3, HZ_UI_ROWS = 8, HZ_UI_ROW_H = 48 };
enum { HZ_UI_NONE = -1, HZ_UI_START, HZ_UI_RESET, HZ_UI_QUIT };

typedef struct { const char *label, *value; int count, pick; } hz_ui_row;   /* pick: which of the `count` choices, or -1 */
typedef struct {   /* what the picture mode is, in the player's language already; title NULL = not shown */
    const char *title, *best;
    int count, indent;              /* indent: where the values start, from their names */
    struct { const char *name; char value[64]; } fact[8];
} hz_ui_about;
int hz_ui_small_width(const char *text);   /* in the letters of those facts */
typedef struct {
    const char *version;
    const char *tabs[HZ_UI_TABS];
    int tab;                        /* the section shown */
    hz_ui_row rows[HZ_UI_ROWS];
    int nrows, row;                 /* row: the selected one, or -1 */
    int top, total;                 /* of the section's `total` rows, `top` are above the ones shown */
    int action;                     /* the selected one of HZ_UI_START.., or HZ_UI_NONE */
    const char *hint;
    hz_ui_about about;              /* under the rows, when they leave room */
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

/* The notice about the last session, before the menu (hz_crash.c, drawn by hz_ui_crash.inc). Any pointer but the first two may be NULL. */
enum { HZ_UI_CRASH_GO_ON, HZ_UI_CRASH_NEVER };
typedef struct {
    const char *title, *says, *played, *where_is, *where, *help, *step[3], *go_on, *never;
    const uint8_t *code;            /* a QR code of side x side modules, 1 = dark; side 0 = none */
    int side, on;                   /* on: the button that is lit */
    unsigned ms;
} hz_ui_crash;
void hz_ui_crash_draw(uint32_t *pixels, uint32_t stride, const hz_ui_crash *v);
int  hz_ui_crash_find(int x, int y);

/* After the menu, on the same storm: a bolt strikes it, the panels vanish in the flash, and a bar fills near the bottom. */
enum { HZ_UI_VANISH = 80, HZ_UI_STRIKE = 400 };   /* ms after the strike: the menu is gone; the strike is over */
typedef struct {
    unsigned ms, since;             /* the storm's clock, and the ms since the strike */
    float part;                     /* how full the bar is, 0..1 */
    const char *note;               /* a line under the bar, or NULL */
} hz_ui_boot;
void hz_ui_strike(uint32_t *pixels, uint32_t stride, unsigned since);   /* over a menu just drawn, until HZ_UI_VANISH */
int  hz_ui_loading(uint32_t *pixels, uint32_t stride, const hz_ui_boot *v);   /* from then on; 0 = no picture is open */
void hz_ui_plain(char *out, size_t size, const char *utf8);   /* without accents, for the text console */
