#pragma once
/* The in-game graphics menu (hz_menu.c): L+R+ZL+ZR opens and closes it. Its own thread reads the
 * controller, changes settings live (ps3_settings.h appliers, else the environment) and lays out the
 * text; the renderer (engine/libs/video/vk_switch_fps.inc) draws that text over the picture. While it
 * is open the game gets a neutral pad (cellPad's g_pad_overlay_open) and frame generation pauses. */
#include <stddef.h>
#include <stdint.h>

#define HZ_ENV_FILE "sdmc:/switch/infamous2-port/env-286.txt"   /* this build's own settings; copied from env.txt at first */

enum { HZ_MENU_COLS = 46, HZ_MENU_ROWS = 30 };
enum { HZ_MENU_CENTER, HZ_MENU_BOTTOM, HZ_MENU_TOP_LEFT, HZ_MENU_TOP_RIGHT };
enum { HZ_MENU_NORMAL, HZ_MENU_HEADER, HZ_MENU_SELECTED, HZ_MENU_EDITING, HZ_MENU_TITLE, HZ_MENU_HINT,
       HZ_MENU_ALARM, HZ_MENU_CALM };   /* a filled red line and a filled blue one: the meter's verdict */

typedef struct {
    int open;                                   /* 0 = nothing to draw */
    int rows;                                   /* lines in use */
    int cols, place;                            /* width when not HZ_MENU_COLS (0); HZ_MENU_CENTER... */
    char text[HZ_MENU_ROWS][HZ_MENU_COLS + 1];  /* Latin-1; what the font lacks is drawn without its accent */
    uint8_t style[HZ_MENU_ROWS];
    uint8_t value_at[HZ_MENU_ROWS];             /* the column where the line's value starts (another colour); 0 = none */
    uint8_t bar[HZ_MENU_ROWS];                  /* 1..101: a bar 0..100 % full from column bar_at to the right edge; 0 = none */
    uint8_t bar_at;
    uint8_t scroll_at, scroll_size;             /* the scroll mark in % of the list; size 0 = none */
} hz_menu_view;

void hz_menu_start(void);
/* Copies the current text (a consistent snapshot). Returns view->open. */
int hz_menu_copy(hz_menu_view *view);
/* UTF-8 to the panel's Latin-1. */
void hz_menu_latin(char *out, size_t size, const char *utf8);
/* Nonzero while the menu is on screen: frame generation holds off. */
int hz_menu_visible(void);
/* The meter in an upper corner (hz_perf.c; HZ_HUD_SIDE: which one). HZ_FPS_HUD = desligado|simples|medio|completo, in this order. */
enum { HZ_HUD_OFF, HZ_HUD_SIMPLE, HZ_HUD_MEDIUM, HZ_HUD_FULL };
int hz_menu_hud_on(void);
