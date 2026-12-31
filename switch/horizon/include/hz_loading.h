#pragma once
/* The loading picture between the start menu and the game's first Vulkan window (hz_loading.c, drawn by hz_ui.c). It lives on
 * the text console's screen and only the thread that owns the console may draw or end it. While it shows, the text meant for
 * the console is kept here, so that the console can come back with all of it: after a fault, an early end or a failed drawing. */
#include <stddef.h>
/* How far the start really is. The first ones are hz_entry.c's own steps, the rest are lines the game prints (hz_loading_line). */
enum { HZ_LOADING_BEGIN, HZ_LOADING_SETTINGS, HZ_LOADING_TEST_FLOAT, HZ_LOADING_TEST_SHUFFLE, HZ_LOADING_TEST_VECTOR, HZ_LOADING_GAME,
       HZ_LOADING_MEMORY, HZ_LOADING_PROGRAM, HZ_LOADING_SPU, HZ_LOADING_GRAPHICS, HZ_LOADING_FILES, HZ_LOADING_LAST, HZ_LOADING_STEPS };

void hz_loading_start(unsigned ms);             /* takes over the menu's open picture (hz_ui.h); ms: the storm's clock */
int  hz_loading_active(void);                   /* any thread */
void hz_loading_note(const char *note);         /* a line under the bar; not copied */
void hz_loading_step(int step);                 /* any thread; never goes back */
void hz_loading_line(const char *line);         /* any thread: a line the game printed */
int  hz_loading_hold(const char *text, size_t length);   /* 1 = kept, not to be written to the console now */
unsigned hz_loading_since(void);                /* ms since the start */
int  hz_loading_draw(void);                     /* the next frame, for consoleUpdate; 0 = it cannot be drawn */
const char *hz_loading_end(void);               /* frees the picture; the text kept, or NULL when it was not active */
